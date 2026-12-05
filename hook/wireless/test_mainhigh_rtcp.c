/* Host unit tests for MainHigh (stream 102) RTCP control endpoint. */
#include "mainhigh_rtcp.h"

#include <arpa/inet.h>
#include <assert.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

static void test_parse_sync(void)
{
    uint8_t pkt[20] = {
        0x90, 0xD4, 0x00, 0x07,
        0x11, 0x22, 0x33, 0x44, /* rtp_now */
        0xAA, 0xBB, 0xCC, 0xDD, /* ntp sec */
        0x01, 0x02, 0x03, 0x04, /* ntp frac */
        0x55, 0x66, 0x77, 0x88  /* rtp_next */
    };
    uint32_t rtp_now = 0, rtp_next = 0;
    uint64_t ntp = 0;

    assert(cp_mainhigh_rtcp_parse_sync(pkt, sizeof(pkt), &rtp_now, &ntp, &rtp_next) == 0);
    assert(rtp_now == 0x11223344u);
    assert(ntp == 0xAABBCCDD01020304ULL);
    assert(rtp_next == 0x55667788u);

    /* Too short */
    assert(cp_mainhigh_rtcp_parse_sync(pkt, 19, &rtp_now, &ntp, &rtp_next) != 0);
    /* Bad RTCP version */
    pkt[0] = 0x40;
    assert(cp_mainhigh_rtcp_parse_sync(pkt, sizeof(pkt), &rtp_now, &ntp, &rtp_next) != 0);
    /* Bad payload type */
    pkt[0] = 0x80;
    pkt[1] = 0xD5;
    assert(cp_mainhigh_rtcp_parse_sync(pkt, sizeof(pkt), &rtp_now, &ntp, &rtp_next) != 0);
}

static void test_build_retransmit(void)
{
    uint8_t out[8];
    assert(cp_mainhigh_rtcp_build_retransmit(out, 100, 0) == 0);
    assert(cp_mainhigh_rtcp_build_retransmit(NULL, 100, 1) == 0);

    assert(cp_mainhigh_rtcp_build_retransmit(out, 0xFFFEu, 4u) == 8u);
    assert(out[0] == 0x80u && out[1] == 0xD5u && out[2] == 0x00u && out[3] == 0x01u);
    assert(out[4] == 0xFFu && out[5] == 0xFEu && out[6] == 0x00u && out[7] == 0x04u);

    /* Count clamped to 32 */
    assert(cp_mainhigh_rtcp_build_retransmit(out, 42u, 999u) == 8u);
    assert(out[6] == 0x00u && out[7] == 32u);
}

static void test_loopback_lifecycle(void)
{
    int peer = socket(AF_INET, SOCK_DGRAM, 0);
    assert(peer >= 0);
    struct timeval tv = { 1, 0 };
    assert(setsockopt(peer, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) == 0);
    struct sockaddr_in dst, source;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    assert(bind(peer, (struct sockaddr *)&dst, sizeof(dst)) == 0);
    socklen_t source_len = sizeof(source);
    assert(getsockname(peer, (struct sockaddr *)&source, &source_len) == 0);
    cp_mainhigh_rtcp_t *r = cp_mainhigh_rtcp_start(77u, ntohs(source.sin_port));
    assert(r != NULL && cp_mainhigh_rtcp_local_port(r) != 0u);
    dst.sin_port = htons(cp_mainhigh_rtcp_local_port(r));

    /* 1. Send garbage packet -> bad_packets increments, worker stays alive */
    uint8_t bad[3] = { 0x00, 0x01, 0x02 };
    assert(sendto(peer, bad, sizeof(bad), 0, (struct sockaddr *)&dst, sizeof(dst)) == 3);

    /* 2. Send valid 20-byte RTCP Sync packet */
    uint8_t sync_pkt[20] = {
        0x90, 0xD4, 0x00, 0x07,
        0x00, 0x01, 0x00, 0x00,
        0x12, 0x34, 0x56, 0x78,
        0x9A, 0xBC, 0xDE, 0xF0,
        0x00, 0x01, 0x04, 0x00
    };
    assert(sendto(peer, sync_pkt, sizeof(sync_pkt), 0, (struct sockaddr *)&dst, sizeof(dst)) == 20);

    cp_mainhigh_rtcp_stats_t st;
    int tries = 0;
    do {
        usleep(20000);
        cp_mainhigh_rtcp_get_stats(r, &st);
    } while (!st.have_sync && ++tries < 50);

    assert(st.generation == 77u);
    assert(st.have_sync == 1);
    assert(st.peer_known == 0);
    assert(st.sync_packets == 1u);
    assert(st.bad_packets == 1u);
    assert(st.last_rtp_now == 0x00010000u);
    assert(st.last_ntp == 0x123456789ABCDEF0ULL);
    assert(st.last_rtp_next == 0x00010400u);

    /* A sync packet must not authorize a peer. */
    assert(cp_mainhigh_rtcp_request_retransmit(r, 1u, 1u) != 0);
    cp_mainhigh_rtcp_set_peer(r, &source);
    assert(cp_mainhigh_rtcp_request_retransmit(r, 0xFFFEu, 5u) == 0);
    uint8_t rx[16];
    ssize_t n = recvfrom(peer, rx, sizeof(rx), 0, NULL, NULL);
    assert(n == 8);
    assert(rx[0] == 0x80u && rx[1] == 0xD5u && rx[4] == 0xFFu && rx[5] == 0xFEu && rx[7] == 5u);

    /* No unsolicited/duplicate repair. A solicited wrapped sequence is accepted once. */
    uint8_t response[41] = { 0x80, 0xd6, 0, 1, 0x80, 0x60, 0, 3 };
    assert(sendto(peer, response, sizeof(response), 0, (struct sockaddr *)&dst, sizeof(dst)) == 41);
    response[7] = 0;
    assert(sendto(peer, response, sizeof(response), 0, (struct sockaddr *)&dst, sizeof(dst)) == 41);
    assert(sendto(peer, response, sizeof(response), 0, (struct sockaddr *)&dst, sizeof(dst)) == 41);
    uint8_t repaired[64];
    size_t length = 0;
    for (tries = 0; tries < 50 && !length; ++tries) {
        usleep(20000);
        length = cp_mainhigh_rtcp_take_retransmit(r, repaired, sizeof(repaired));
    }
    assert(length == sizeof(response) - 4 && memcmp(repaired, response + 4, length) == 0);
    assert(cp_mainhigh_rtcp_take_retransmit(r, repaired, sizeof(repaired)) == 0);
    cp_mainhigh_rtcp_get_stats(r, &st);
    assert(st.retransmit_requests_sent == 1u && st.retransmit_responses_rx == 1u);

    close(peer);
    cp_mainhigh_rtcp_stop(r);
}

int main(void)
{
    test_parse_sync();
    test_build_retransmit();
    test_loopback_lifecycle();
    printf("test_mainhigh_rtcp: ALL PASS\n");
    return 0;
}
