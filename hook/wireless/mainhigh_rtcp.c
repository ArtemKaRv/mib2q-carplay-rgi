/* MainHigh (type 102) UDP RTCP control: wrap-safe sequence tracking, bounded
 * PT=213 NACK retransmission, PT=214 AEAD unwrap, and PT=212 clock sync. */
#include "mainhigh_rtcp.h"
#include "pairing.h"
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static uint64_t rtcp_now_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static void rtcp_erase(void *p, size_t n)
{
    volatile uint8_t *b = (volatile uint8_t *)p;
    while (n--) *b++ = 0;
}

void cp_rtcp_tracker_init(struct cp_rtcp_tracker *t)
{
    if (!t) return;
    memset(t, 0, sizeof(*t));
}

static void mark_missing(struct cp_rtcp_tracker *t, uint16_t seq, uint64_t now_ns)
{
    unsigned i, free_slot = CP_RTCP_MAX_MISSING, oldest_slot = 0;
    uint64_t oldest_ns = UINT64_MAX;
    for (i = 0; i < CP_RTCP_MAX_MISSING; ++i) {
        if (t->missing[i].active) {
            if (t->missing[i].seq == seq) return;
            if (t->missing[i].first_ns < oldest_ns) {
                oldest_ns = t->missing[i].first_ns;
                oldest_slot = i;
            }
        } else if (free_slot == CP_RTCP_MAX_MISSING) {
            free_slot = i;
        }
    }
    unsigned slot = (free_slot < CP_RTCP_MAX_MISSING) ? free_slot : oldest_slot;
    t->missing[slot].seq = seq;
    t->missing[slot].retries = 0;
    t->missing[slot].active = 1;
    t->missing[slot].first_ns = now_ns;
    t->missing[slot].next_try_ns = now_ns;
}

static void clear_missing(struct cp_rtcp_tracker *t, uint16_t seq)
{
    for (unsigned i = 0; i < CP_RTCP_MAX_MISSING; ++i) {
        if (t->missing[i].active && t->missing[i].seq == seq) {
            t->missing[i].active = 0;
            return;
        }
    }
}

int cp_rtcp_observe_seq(struct cp_rtcp_tracker *t, uint16_t seq, uint64_t now_ns)
{
    if (!t) return 1;
    t->rx_packets++;
    if (!t->initialized) {
        t->initialized = 1;
        t->highest_seq = seq;
        t->seen_mask = 1ULL;
        return 1;
    }
    int16_t delta = (int16_t)(seq - t->highest_seq);
    if (delta == 0) {
        t->dup_packets++;
        return 0;
    }
    if (delta > 0) {
        if (delta > (int16_t)CP_RTCP_MAX_MISSING) {
            /* Large discontinuity (pause/seek/wrap reset): resync without NACK storm. */
            memset(t->missing, 0, sizeof(t->missing));
            t->highest_seq = seq;
            t->seen_mask = 1ULL;
            return 1;
        }
        if (delta > 1) {
            t->gap_events++;
            for (int16_t step = 1; step < delta; ++step)
                mark_missing(t, (uint16_t)(t->highest_seq + (uint16_t)step), now_ns);
        }
        t->seen_mask = (delta >= 64) ? 1ULL : ((t->seen_mask << (unsigned)delta) | 1ULL);
        t->highest_seq = seq;
        return 1;
    }
    /* Late / out-of-order / retransmitted packet (delta < 0). */
    unsigned age = (unsigned)(-delta);
    if (age >= 64u) {
        t->dup_packets++;
        return 0;
    }
    uint64_t bit = 1ULL << age;
    if (t->seen_mask & bit) {
        t->dup_packets++;
        return 0;
    }
    t->seen_mask |= bit;
    clear_missing(t, seq);
    return 1;
}

int cp_rtcp_next_nack(struct cp_rtcp_tracker *t, uint64_t now_ns,
                      uint16_t *first_seq, uint16_t *count)
{
    if (!t || !first_seq || !count) return 0;
    const uint64_t max_age_ns = (uint64_t)CP_RTCP_MAX_AGE_MS * 1000000ULL;
    const uint64_t retry_ns = (uint64_t)CP_RTCP_RETRY_MS * 1000000ULL;
    int found = 0;
    uint16_t base = 0;

    /* Expire stale missing entries and find earliest due sequence. */
    for (unsigned i = 0; i < CP_RTCP_MAX_MISSING; ++i) {
        struct cp_rtcp_missing *m = &t->missing[i];
        if (!m->active) continue;
        if (m->retries >= CP_RTCP_MAX_RETRIES ||
            (now_ns >= m->first_ns && (now_ns - m->first_ns) > max_age_ns)) {
            m->active = 0;
            continue;
        }
        if (now_ns >= m->next_try_ns) {
            if (!found || (int16_t)(m->seq - base) < 0) {
                base = m->seq;
                found = 1;
            }
        }
    }
    if (!found) return 0;

    /* Coalesce contiguous due sequences starting at base. */
    uint16_t span = 0;
    for (uint16_t k = 0; k < 16u; ++k) {
        uint16_t want = (uint16_t)(base + k);
        int hit = 0;
        for (unsigned i = 0; i < CP_RTCP_MAX_MISSING; ++i) {
            struct cp_rtcp_missing *m = &t->missing[i];
            if (m->active && m->seq == want && now_ns >= m->next_try_ns) {
                m->retries++;
                m->next_try_ns = now_ns + retry_ns;
                hit = 1;
                break;
            }
        }
        if (!hit) break;
        span++;
    }
    if (!span) return 0;
    *first_seq = base;
    *count = span;
    t->nacks_sent++;
    return 1;
}

size_t cp_rtcp_build_nack(uint16_t first_seq, uint16_t count, uint8_t out[8])
{
    if (!out || !count) return 0;
    out[0] = 0x80;
    out[1] = (uint8_t)CP_RTCP_PT_RETRANS_RQ;
    out[2] = 0x00;
    out[3] = 0x01;
    out[4] = (uint8_t)(first_seq >> 8);
    out[5] = (uint8_t)(first_seq & 0xFFu);
    out[6] = (uint8_t)(count >> 8);
    out[7] = (uint8_t)(count & 0xFFu);
    return 8;
}

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

int cp_rtcp_parse_sync(struct cp_rtcp_tracker *t, const uint8_t *pkt, size_t len,
                       uint64_t now_ns, uint32_t sample_rate)
{
    if (!t || !pkt || len < 20) return -1;
    if ((pkt[0] & 0xC0u) != 0x80u || pkt[1] != (uint8_t)CP_RTCP_PT_SYNC)
        return -1;
    uint32_t rtp_now = be32(pkt + 4);
    uint32_t ntp_sec = be32(pkt + 8);
    uint32_t ntp_frac = be32(pkt + 12);
    uint32_t rtp_next = be32(pkt + 16);
    uint64_t ntp_ns = (uint64_t)ntp_sec * 1000000000ULL +
                      (((uint64_t)ntp_frac * 1000000000ULL) >> 32);
    int64_t raw_offset = (int64_t)(ntp_ns - now_ns);

    if (t->sync.valid && now_ns > t->sync.local_ns && sample_rate > 0) {
        uint64_t dt_ns = now_ns - t->sync.local_ns;
        if (dt_ns >= 100000000ULL) { /* >= 100 ms */
            int32_t drtp = (int32_t)(rtp_now - t->sync.rtp_now);
            int64_t expected_ns = ((int64_t)drtp * 1000000000LL) / (int64_t)sample_rate;
            int64_t err_ns = expected_ns - (int64_t)dt_ns;
            int64_t ppm = (err_ns * 1000000LL) / (int64_t)dt_ns;
            if (ppm > -5000 && ppm < 5000)
                t->sync.drift_ppm = (int32_t)((t->sync.drift_ppm * 3 + ppm) / 4);
        }
        /* Exponential smoothing for offset (7/8 old + 1/8 new) unless step > 50 ms. */
        int64_t diff = raw_offset - t->sync.offset_ns;
        if (diff > 50000000LL || diff < -50000000LL)
            t->sync.offset_ns = raw_offset;
        else
            t->sync.offset_ns += diff / 8;
    } else {
        t->sync.offset_ns = raw_offset;
        t->sync.drift_ppm = 0;
    }
    t->sync.rtp_now = rtp_now;
    t->sync.ntp_sec = ntp_sec;
    t->sync.ntp_frac = ntp_frac;
    t->sync.rtp_next = rtp_next;
    t->sync.local_ns = now_ns;
    t->sync.valid = 1;
    return 0;
}

int cp_rtcp_unwrap_retransmit(const uint8_t *pkt, size_t len,
                              const uint8_t **rtp_out, size_t *rtp_len)
{
    if (!pkt || !rtp_out || !rtp_len || len < 4 + 36) return -1;
    if ((pkt[0] & 0xC0u) != 0x80u || pkt[1] != (uint8_t)CP_RTCP_PT_RETRANS_RS)
        return -1;
    const uint8_t *inner = pkt + 4;
    size_t inner_len = len - 4;
    if ((inner[0] & 0xC0u) != 0x80u) return -1;
    *rtp_out = inner;
    *rtp_len = inner_len;
    return 0;
}

struct cp_rtcp_endpoint {
    uint64_t generation;
    int fd;
    volatile int stop;
    pthread_t thread;
    int thread_started;
    pthread_mutex_t lock;
    uint8_t read_key[32];
    uint16_t peer_port;
    struct sockaddr_storage peer_addr;
    socklen_t peer_len;
    int peer_valid;
    uint32_t sample_rate;
    cp_rtcp_deliver_fn deliver;
    void *user_ctx;
    struct cp_rtcp_tracker tracker;
};

static void send_due_nacks(cp_rtcp_endpoint *ep, uint64_t now_ns)
{
    struct sockaddr_storage dst;
    socklen_t dst_len = 0;
    uint8_t nack[8];
    int fd;

    for (;;) {
        uint16_t first = 0, count = 0;
        int send_it = 0;
        pthread_mutex_lock(&ep->lock);
        fd = ep->fd;
        if (!ep->stop && fd >= 0 && ep->peer_valid &&
            cp_rtcp_next_nack(&ep->tracker, now_ns, &first, &count)) {
            dst = ep->peer_addr;
            dst_len = ep->peer_len;
            send_it = 1;
        }
        pthread_mutex_unlock(&ep->lock);
        if (!send_it) break;
        cp_rtcp_build_nack(first, count, nack);
        (void)sendto(fd, nack, sizeof(nack), 0, (const struct sockaddr *)&dst, dst_len);
    }
}

static void *rtcp_worker(void *arg)
{
    cp_rtcp_endpoint *ep = (cp_rtcp_endpoint *)arg;
    uint8_t buf[2048];
    uint8_t plain[2048];

    while (!ep->stop) {
        struct sockaddr_storage from;
        socklen_t from_len = sizeof(from);
        ssize_t n = recvfrom(ep->fd, buf, sizeof(buf), 0,
                             (struct sockaddr *)&from, &from_len);
        uint64_t now = rtcp_now_ns();
        if (n > 0) {
            uint8_t pt = (n >= 2) ? buf[1] : 0u;
            if (pt == (uint8_t)CP_RTCP_PT_SYNC) {
                pthread_mutex_lock(&ep->lock);
                if (!ep->peer_valid && ep->peer_port && from.ss_family == AF_INET) {
                    struct sockaddr_in sin;
                    memcpy(&sin, &from, sizeof(sin));
                    sin.sin_port = htons(ep->peer_port);
                    memcpy(&ep->peer_addr, &sin, sizeof(sin));
                    ep->peer_len = sizeof(sin);
                    ep->peer_valid = 1;
                }
                (void)cp_rtcp_parse_sync(&ep->tracker, buf, (size_t)n, now, ep->sample_rate);
                pthread_mutex_unlock(&ep->lock);
            } else if (pt == (uint8_t)CP_RTCP_PT_RETRANS_RS) {
                const uint8_t *rtp = NULL;
                size_t rtp_len = 0;
                if (cp_rtcp_unwrap_retransmit(buf, (size_t)n, &rtp, &rtp_len) == 0 &&
                    rtp_len > 36 && rtp_len <= sizeof(plain)) {
                    uint8_t key[32];
                    cp_rtcp_deliver_fn deliver;
                    void *uctx;
                    uint16_t seq = (uint16_t)(((uint16_t)rtp[2] << 8) | rtp[3]);
                    uint32_t stamp = be32(rtp + 4);
                    int fresh = 0;

                    pthread_mutex_lock(&ep->lock);
                    memcpy(key, ep->read_key, 32);
                    deliver = ep->deliver;
                    uctx = ep->user_ctx;
                    pthread_mutex_unlock(&ep->lock);

                    /* Authenticate AEAD BEFORE updating sequence tracker so forged/corrupt
                     * packets can never poison seen_mask or cancel pending NACKs. */
                    size_t cipher_len = rtp_len - 36;
                    if (cp_pair_open(key, rtp + rtp_len - 8, rtp + 4, 8,
                                     rtp + 12, cipher_len, rtp + rtp_len - 24,
                                     plain) == 0) {
                        pthread_mutex_lock(&ep->lock);
                        fresh = cp_rtcp_observe_seq(&ep->tracker, seq, now);
                        if (fresh) ep->tracker.retrans_recovered++;
                        pthread_mutex_unlock(&ep->lock);
                        if (fresh && deliver) {
                            (void)deliver(uctx, seq, stamp, plain, cipher_len);
                        }
                    }
                    rtcp_erase(key, sizeof(key));
                    rtcp_erase(plain, sizeof(plain));
                }
            }
        } else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            if (ep->stop) break;
        }
        send_due_nacks(ep, now);
    }
    return NULL;
}

cp_rtcp_endpoint *cp_rtcp_endpoint_start(uint64_t generation,
                                         const uint8_t read_key[32],
                                         uint16_t peer_control_port,
                                         uint32_t sample_rate,
                                         cp_rtcp_deliver_fn deliver,
                                         void *user_ctx,
                                         uint16_t *local_port_out)
{
    if (!read_key || !local_port_out) return NULL;
    cp_rtcp_endpoint *ep = (cp_rtcp_endpoint *)calloc(1, sizeof(*ep));
    if (!ep) return NULL;
    ep->generation = generation;
    ep->fd = -1;
    ep->peer_port = peer_control_port;
    ep->sample_rate = sample_rate ? sample_rate : 48000u;
    ep->deliver = deliver;
    ep->user_ctx = user_ctx;
    memcpy(ep->read_key, read_key, 32);
    cp_rtcp_tracker_init(&ep->tracker);
    if (pthread_mutex_init(&ep->lock, NULL) != 0) {
        rtcp_erase(ep, sizeof(*ep));
        free(ep);
        return NULL;
    }

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) goto fail;
    struct timeval tv = {0, 25000}; /* 25 ms poll for timely NACK pacing */
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    /* Prefer UDP ports explicitly allowed by uap0 PF rules before falling back
     * to ephemeral port 0 (which PF blocks for inbound PT=212 Sync packets). */
    static const uint16_t preferred_ports[] = { 6001u, 6011u, 6021u, 7011u, 7071u, 5020u, 0u };
    struct sockaddr_in addr;
    socklen_t alen = sizeof(addr);
    int bound = 0;
    for (unsigned i = 0; i < sizeof(preferred_ports) / sizeof(preferred_ports[0]); ++i) {
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = htons(preferred_ports[i]);
        alen = sizeof(addr);
        if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0 &&
            getsockname(fd, (struct sockaddr *)&addr, &alen) == 0) {
            bound = 1;
            break;
        }
    }
    if (!bound) {
        close(fd);
        goto fail;
    }
    ep->fd = fd;
    *local_port_out = ntohs(addr.sin_port);
    if (pthread_create(&ep->thread, NULL, rtcp_worker, ep) != 0) {
        close(fd);
        ep->fd = -1;
        goto fail;
    }
    ep->thread_started = 1;
    return ep;

fail:
    pthread_mutex_destroy(&ep->lock);
    rtcp_erase(ep, sizeof(*ep));
    free(ep);
    return NULL;
}

void cp_rtcp_endpoint_set_peer(cp_rtcp_endpoint *ep, const struct sockaddr *from,
                               socklen_t from_len)
{
    if (!ep || !from || from_len < (socklen_t)sizeof(struct sockaddr_in)) return;
    if (from->sa_family != AF_INET) return;
    pthread_mutex_lock(&ep->lock);
    if (ep->peer_port && !ep->peer_valid) {
        struct sockaddr_in sin;
        memcpy(&sin, from, sizeof(sin));
        sin.sin_port = htons(ep->peer_port);
        memcpy(&ep->peer_addr, &sin, sizeof(sin));
        ep->peer_len = sizeof(sin);
        ep->peer_valid = 1;
    }
    pthread_mutex_unlock(&ep->lock);
}

int cp_rtcp_endpoint_on_rtp(cp_rtcp_endpoint *ep, uint16_t seq, uint64_t now_ns)
{
    if (!ep) return 1;
    uint64_t now = now_ns ? now_ns : rtcp_now_ns();
    pthread_mutex_lock(&ep->lock);
    uint64_t gaps_before = ep->tracker.gap_events;
    int fresh = cp_rtcp_observe_seq(&ep->tracker, seq, now);
    int new_gap = (ep->tracker.gap_events > gaps_before);
    pthread_mutex_unlock(&ep->lock);
    if (new_gap) send_due_nacks(ep, now);
    return fresh;
}

int cp_rtcp_endpoint_get_sync(cp_rtcp_endpoint *ep, struct cp_rtcp_sync *out)
{
    if (!ep || !out) return 0;
    pthread_mutex_lock(&ep->lock);
    int valid = ep->tracker.sync.valid ? 1 : 0;
    if (valid) *out = ep->tracker.sync;
    else memset(out, 0, sizeof(*out));
    pthread_mutex_unlock(&ep->lock);
    return valid;
}

void cp_rtcp_endpoint_stop(cp_rtcp_endpoint *ep)
{
    if (!ep) return;
    ep->stop = 1;
    if (ep->fd >= 0) {
        shutdown(ep->fd, SHUT_RDWR);
    }
    if (ep->thread_started) {
        pthread_join(ep->thread, NULL);
        ep->thread_started = 0;
    }
    if (ep->fd >= 0) {
        close(ep->fd);
        ep->fd = -1;
    }
    pthread_mutex_destroy(&ep->lock);
    rtcp_erase(ep, sizeof(*ep));
    free(ep);
}
