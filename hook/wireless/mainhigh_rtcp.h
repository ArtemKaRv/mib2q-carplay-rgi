/* MainHigh (stream 102) RTCP UDP control endpoint for wireless CarPlay.
 * Clean-room C99, POSIX sockets + pthreads only. No __thread/emutls, no
 * eager constructors/destructors, bounded queues/retries. */
#ifndef HOOK_WIRELESS_MAINHIGH_RTCP_H
#define HOOK_WIRELESS_MAINHIGH_RTCP_H

#include <stddef.h>
#include <stdint.h>
#include <netinet/in.h>

typedef struct cp_mainhigh_rtcp cp_mainhigh_rtcp_t;

typedef struct {
    uint64_t generation;
    uint64_t sync_packets;
    uint64_t retransmit_requests_sent;
    uint64_t retransmit_responses_rx;
    uint64_t bad_packets;
    uint32_t last_rtp_now;
    uint32_t last_rtp_next;
    uint64_t last_ntp;
    uint16_t local_port;
    int      have_sync;
    int      peer_known;
} cp_mainhigh_rtcp_stats_t;

cp_mainhigh_rtcp_t *cp_mainhigh_rtcp_start(uint64_t generation, uint16_t peer_control_port);
void cp_mainhigh_rtcp_set_peer(cp_mainhigh_rtcp_t *r, const struct sockaddr_in *peer);
size_t cp_mainhigh_rtcp_take_retransmit(cp_mainhigh_rtcp_t *r, void *packet, size_t capacity);
uint16_t cp_mainhigh_rtcp_local_port(const cp_mainhigh_rtcp_t *r);
void cp_mainhigh_rtcp_get_stats(const cp_mainhigh_rtcp_t *r, cp_mainhigh_rtcp_stats_t *out);
int cp_mainhigh_rtcp_request_retransmit(cp_mainhigh_rtcp_t *r, uint16_t first_seq, uint16_t count);
void cp_mainhigh_rtcp_stop(cp_mainhigh_rtcp_t *r);

/* Protocol helpers exposed for unit testing. */
int cp_mainhigh_rtcp_parse_sync(const uint8_t *buf, size_t len,
                                uint32_t *rtp_now, uint64_t *ntp, uint32_t *rtp_next);
size_t cp_mainhigh_rtcp_build_retransmit(uint8_t out[8], uint16_t first_seq, uint16_t count);

#endif
