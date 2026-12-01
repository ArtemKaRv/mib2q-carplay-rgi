#include "mainhigh_rtcp.h"
#include <arpa/inet.h>
#include <assert.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* Stub cp_pair_open for host unit test: rejects packets whose tag[0] == 0xFF
 * so we verify AEAD authentication runs BEFORE sequence tracker mutation. */
int cp_pair_open(const uint8_t key[32], const uint8_t nonce[8],
                 const void *aad, size_t aad_len, const void *cipher, size_t length,
                 const uint8_t tag[16], void *plain)
{
    (void)key; (void)nonce; (void)aad; (void)aad_len;
    if (tag[0] == 0xFF) return -1;
    memcpy(plain, cipher, length);
    return 0;
}

struct deliver_state {
    volatile int count;
    uint16_t last_seq;
    uint32_t last_ts;
    size_t last_len;
};

static int test_deliver(void *ctx, uint16_t seq, uint32_t rtp_ts,
                        const uint8_t *au, size_t au_len)
{
    struct deliver_state *st = (struct deliver_state *)ctx;
    (void)au;
    st->last_seq = seq;
    st->last_ts = rtp_ts;
    st->last_len = au_len;
    __sync_fetch_and_add(&st->count, 1);
    return 0;
}

int main(void)
{
    struct cp_rtcp_tracker t;
    cp_rtcp_tracker_init(&t);

    /* 1. Normal progression + 16-bit wrap */
    assert(cp_rtcp_observe_seq(&t, 0xFFFE, 1000) == 1);
    assert(cp_rtcp_observe_seq(&t, 0xFFFE, 1001) == 0); /* duplicate */
    assert(cp_rtcp_observe_seq(&t, 0xFFFF, 2000) == 1);
    assert(cp_rtcp_observe_seq(&t, 0x0002, 3000) == 1); /* gap: 0x0000, 0x0001 missing */
    assert(t.gap_events == 1);

    /* 2. NACK coalescing across wrap */
    uint16_t first = 0, count = 0;
    assert(cp_rtcp_next_nack(&t, 3000, &first, &count) == 1);
    assert(first == 0x0000 && count == 2);
    uint8_t nack[8];
    assert(cp_rtcp_build_nack(first, count, nack) == 8);
    assert(nack[0] == 0x80 && nack[1] == 0xD5 && nack[4] == 0x00 && nack[5] == 0x00 && nack[7] == 0x02);

    /* 3. Retransmit recovery clears missing slot & suppresses second duplicate */
    assert(cp_rtcp_observe_seq(&t, 0x0000, 4000) == 1);
    assert(cp_rtcp_observe_seq(&t, 0x0000, 4001) == 0);
    /* Retry pacing: not due before 25ms, due at 25ms for remaining 0x0001 only */
    assert(cp_rtcp_next_nack(&t, 20000000ULL, &first, &count) == 0);
    assert(cp_rtcp_next_nack(&t, 30000000ULL, &first, &count) == 1);
    assert(first == 0x0001 && count == 1);

    /* 4. PT=212 Sync clock offset & drift */
    uint8_t sync1[20] = {0x80, 0xD4, 0, 4,  0,0,0,0,  0,0,0,10, 0,0,0,0,  0,0,0xBB,0x80};
    assert(cp_rtcp_parse_sync(&t, sync1, sizeof(sync1), 1000000000ULL, 48000) == 0);
    assert(t.sync.valid == 1);
    /* 1 second later, 48000 RTP samples */
    uint8_t sync2[20] = {0x80, 0xD4, 0, 4,  0,0,0xBB,0x80,  0,0,0,11, 0,0,0,0,  0,1,0x77,0x00};
    assert(cp_rtcp_parse_sync(&t, sync2, sizeof(sync2), 2000000000ULL, 48000) == 0);
    assert(t.sync.drift_ppm == 0);
    /* 0x54 (missing high bit) must be rejected as non-PT=212 */
    uint8_t bad_sync[20] = {0x80, 0x54, 0, 4,  0,0,0,0,  0,0,0,12, 0,0,0,0,  0,0,0xBB,0x80};
    assert(cp_rtcp_parse_sync(&t, bad_sync, sizeof(bad_sync), 2500000000ULL, 48000) == -1);

    /* 5. PT=214 Retransmit Response unwrap */
    uint8_t rs[4 + 40] = {0};
    rs[0] = 0x80; rs[1] = 0xD6; rs[4] = 0x80;
    const uint8_t *inner = NULL; size_t inner_len = 0;
    assert(cp_rtcp_unwrap_retransmit(rs, sizeof(rs), &inner, &inner_len) == 0);
    assert(inner == rs + 4 && inner_len == 40);
    /* 0x56 (missing high bit) must be rejected as non-PT=214 */
    uint8_t bad_rs[4 + 40] = {0};
    bad_rs[0] = 0x80; bad_rs[1] = 0x56; bad_rs[4] = 0x80;
    assert(cp_rtcp_unwrap_retransmit(bad_rs, sizeof(bad_rs), &inner, &inner_len) == -1);

    /* 6. Live UDP endpoint binds a PF-allowed port and authenticates PT=214 before observe_seq */
    uint8_t key[32] = {1};
    uint16_t local_port = 0;
    struct deliver_state ds = {0, 0, 0, 0};
    cp_rtcp_endpoint *ep = cp_rtcp_endpoint_start(1, key, 0, 48000, test_deliver, &ds, &local_port);
    assert(ep != NULL);
    assert(local_port != 0);
    assert(cp_rtcp_endpoint_on_rtp(ep, 10, 0) == 1);
    assert(cp_rtcp_endpoint_on_rtp(ep, 12, 0) == 1); /* seq 11 missing */

    int tx = socket(AF_INET, SOCK_DGRAM, 0);
    assert(tx >= 0);
    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    dst.sin_port = htons(local_port);

    /* Send forged PT=214 (tag[0] == 0xFF) for seq 11: must NOT be delivered or poison seq 11 */
    uint8_t pkt[4 + 40];
    memset(pkt, 0, sizeof(pkt));
    pkt[0] = 0x80; pkt[1] = 0xD6;
    pkt[4] = 0x80; pkt[6] = 0x00; pkt[7] = 11;
    pkt[4 + 40 - 24] = 0xFF; /* bad tag */
    assert(sendto(tx, pkt, sizeof(pkt), 0, (struct sockaddr *)&dst, sizeof(dst)) == (ssize_t)sizeof(pkt));
    usleep(40000);
    assert(ds.count == 0);

    /* Now send valid PT=214 for seq 11: must still be accepted & delivered once */
    pkt[4 + 40 - 24] = 0x00; /* valid tag */
    assert(sendto(tx, pkt, sizeof(pkt), 0, (struct sockaddr *)&dst, sizeof(dst)) == (ssize_t)sizeof(pkt));
    for (int i = 0; i < 20 && ds.count == 0; ++i) usleep(10000);
    assert(ds.count == 1 && ds.last_seq == 11 && ds.last_len == 4);

    /* Duplicate valid PT=214 for seq 11 must now be dropped */
    assert(sendto(tx, pkt, sizeof(pkt), 0, (struct sockaddr *)&dst, sizeof(dst)) == (ssize_t)sizeof(pkt));
    usleep(40000);
    assert(ds.count == 1);

    /* 7. Live PT=212 Sync UDP packet populates cp_rtcp_endpoint_get_sync; 0x54 is ignored */
    struct cp_rtcp_sync live_sync;
    memset(&live_sync, 0, sizeof(live_sync));
    assert(cp_rtcp_endpoint_get_sync(ep, &live_sync) == 0 && live_sync.valid == 0);
    assert(sendto(tx, bad_sync, sizeof(bad_sync), 0, (struct sockaddr *)&dst, sizeof(dst)) == (ssize_t)sizeof(bad_sync));
    usleep(40000);
    assert(cp_rtcp_endpoint_get_sync(ep, &live_sync) == 0 && live_sync.valid == 0);
    assert(sendto(tx, sync1, sizeof(sync1), 0, (struct sockaddr *)&dst, sizeof(dst)) == (ssize_t)sizeof(sync1));
    int got_sync = 0;
    for (int i = 0; i < 20; ++i) {
        if (cp_rtcp_endpoint_get_sync(ep, &live_sync) == 1) {
            got_sync = 1;
            break;
        }
        usleep(10000);
    }
    assert(got_sync == 1 && live_sync.valid == 1 && live_sync.ntp_sec == 10u && live_sync.rtp_next == 48000u);

    close(tx);
    cp_rtcp_endpoint_stop(ep);

    puts("test_mainhigh_rtcp: ALL PASS");
    return 0;
}
