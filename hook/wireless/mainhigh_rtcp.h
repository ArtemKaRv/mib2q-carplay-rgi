/* Generation-bound MainHigh (type 102) UDP RTCP control endpoint:
 *   - PT 212 (0xD4): AirPlay Sync (NTP <-> RTP clock mapping & drift)
 *   - PT 213 (0xD5): Retransmit Request (bounded NACKs on 16-bit seq gaps)
 *   - PT 214 (0xD6): Retransmit Response (ChaCha20-Poly1305 unwrap -> audio_stream)
 *
 * Lock discipline: never calls back into media_lock from its worker thread.
 * Socket I/O runs outside media_rx_lock / media_tx_lock. */
#ifndef CP_WIRELESS_MAINHIGH_RTCP_H
#define CP_WIRELESS_MAINHIGH_RTCP_H

#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>

#define CP_RTCP_PT_SYNC       212u /* 0xD4 */
#define CP_RTCP_PT_RETRANS_RQ 213u /* 0xD5 */
#define CP_RTCP_PT_RETRANS_RS 214u /* 0xD6 */
#define CP_RTCP_MAX_MISSING   32u
#define CP_RTCP_MAX_RETRIES   3u
#define CP_RTCP_RETRY_MS      25u
#define CP_RTCP_MAX_AGE_MS    250u

struct cp_rtcp_missing {
    uint16_t seq;
    uint8_t retries;
    uint8_t active;
    uint64_t first_ns;
    uint64_t next_try_ns;
};

struct cp_rtcp_sync {
    uint32_t rtp_now;
    uint32_t ntp_sec;
    uint32_t ntp_frac;
    uint32_t rtp_next;
    uint64_t local_ns;
    int valid;
    int64_t offset_ns;
    int32_t drift_ppm;
};

struct cp_rtcp_tracker {
    int initialized;
    uint16_t highest_seq;
    uint64_t seen_mask; /* bit 0 = highest_seq, bit k = highest_seq - k */
    struct cp_rtcp_missing missing[CP_RTCP_MAX_MISSING];
    struct cp_rtcp_sync sync;
    uint64_t rx_packets;
    uint64_t dup_packets;
    uint64_t gap_events;
    uint64_t nacks_sent;
    uint64_t retrans_recovered;
};

/* Pure protocol helpers (host-testable without sockets or QNX). */
void cp_rtcp_tracker_init(struct cp_rtcp_tracker *t);
/* Returns 1 if packet is fresh, 0 if duplicate (should be dropped). */
int cp_rtcp_observe_seq(struct cp_rtcp_tracker *t, uint16_t seq, uint64_t now_ns);
/* Collects due NACK (first_seq, count) and marks retries; returns 1 if a NACK should be sent. */
int cp_rtcp_next_nack(struct cp_rtcp_tracker *t, uint64_t now_ns,
                      uint16_t *first_seq, uint16_t *count);
/* Encodes an 8-byte AirPlay RTCP Retransmit Request (PT=213). */
size_t cp_rtcp_build_nack(uint16_t first_seq, uint16_t count, uint8_t out[8]);
/* Parses a 20-byte AirPlay RTCP Sync packet (PT=212) and updates clock offset/drift. */
int cp_rtcp_parse_sync(struct cp_rtcp_tracker *t, const uint8_t *pkt, size_t len,
                       uint64_t now_ns, uint32_t sample_rate);
/* Validates a PT=214 Retransmit Response and returns pointer+length to inner RTP packet. */
int cp_rtcp_unwrap_retransmit(const uint8_t *pkt, size_t len,
                              const uint8_t **rtp_out, size_t *rtp_len);

/* Live UDP endpoint bound to one MainHigh stream generation. */
typedef struct cp_rtcp_endpoint cp_rtcp_endpoint;
typedef int (*cp_rtcp_deliver_fn)(void *user_ctx, uint16_t seq, uint32_t rtp_ts,
                                  const uint8_t *au, size_t au_len);

cp_rtcp_endpoint *cp_rtcp_endpoint_start(uint64_t generation,
                                         const uint8_t read_key[32],
                                         uint16_t peer_control_port,
                                         uint32_t sample_rate,
                                         cp_rtcp_deliver_fn deliver,
                                         void *user_ctx,
                                         uint16_t *local_port_out);
void cp_rtcp_endpoint_set_peer(cp_rtcp_endpoint *ep, const struct sockaddr *from,
                               socklen_t from_len);
/* Returns 1 if fresh, 0 if duplicate. Triggers immediate NACK wake on gap. */
int cp_rtcp_endpoint_on_rtp(cp_rtcp_endpoint *ep, uint16_t seq, uint64_t now_ns);
/* Copies the latest PT=212 clock sync snapshot; returns 1 if valid, 0 otherwise. */
int cp_rtcp_endpoint_get_sync(cp_rtcp_endpoint *ep, struct cp_rtcp_sync *out);
void cp_rtcp_endpoint_stop(cp_rtcp_endpoint *ep);

#endif
