/* MainHigh (stream 102) RTCP UDP control endpoint for wireless CarPlay.
 * Generation-bound worker thread: receives RTCP Sync (PT 0x54/0xD4) and
 * Retransmit Response (PT 0x56/0xD6) packets, tracks NTP<->RTP clock mapping,
 * and sends bounded RTCP Retransmit Requests (PT 0x55/0xD5) on demand. */
#include "mainhigh_rtcp.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define RTCP_PT_SYNC          0x54u
#define RTCP_PT_RETRANSMIT_RQ 0x55u
#define RTCP_PT_RETRANSMIT_RS 0x56u
#define RTCP_MAX_RETRANSMIT   32u
#define RTCP_RECV_BUF_SIZE    2304u
#define RTCP_REPAIR_SLOTS     32u

struct cp_mainhigh_rtcp {
    int fd;
    uint16_t local_port;
    uint16_t peer_control_port;
    uint64_t generation;
    pthread_t thread;
    int thread_started;
    pthread_mutex_t lock;
    int stop;
    int peer_known;
    struct sockaddr_in peer_addr;
    struct { uint16_t seq; uint8_t pending; } requested[64];
    struct {
        size_t len;
        uint8_t data[RTCP_RECV_BUF_SIZE-4];
    } repairs[RTCP_REPAIR_SLOTS];
    unsigned repair_head, repair_count;
    cp_mainhigh_rtcp_stats_t stats;
};

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

int cp_mainhigh_rtcp_parse_sync(const uint8_t *buf, size_t len,
                                uint32_t *rtp_now, uint64_t *ntp, uint32_t *rtp_next)
{
    uint8_t pt;
    if (!buf || len < 20u) return -1;
    if ((buf[0] & 0xC0u) != 0x80u) return -1;
    pt = (uint8_t)(buf[1] & 0x7Fu);
    if (pt != RTCP_PT_SYNC) return -1;
    if (rtp_now) *rtp_now = read_be32(buf + 4);
    if (ntp) {
        uint64_t sec = read_be32(buf + 8);
        uint64_t frac = read_be32(buf + 12);
        *ntp = (sec << 32) | frac;
    }
    if (rtp_next) *rtp_next = read_be32(buf + 16);
    return 0;
}

size_t cp_mainhigh_rtcp_build_retransmit(uint8_t out[8], uint16_t first_seq, uint16_t count)
{
    if (!out || count == 0u) return 0u;
    if (count > RTCP_MAX_RETRANSMIT) count = RTCP_MAX_RETRANSMIT;
    out[0] = 0x80u;
    out[1] = (uint8_t)(0x80u | RTCP_PT_RETRANSMIT_RQ); /* 0xD5 */
    out[2] = 0x00u;
    out[3] = 0x01u;
    out[4] = (uint8_t)(first_seq >> 8);
    out[5] = (uint8_t)(first_seq & 0xFFu);
    out[6] = (uint8_t)(count >> 8);
    out[7] = (uint8_t)(count & 0xFFu);
    return 8u;
}

static void *rtcp_worker(void *arg)
{
    cp_mainhigh_rtcp_t *r = (cp_mainhigh_rtcp_t *)arg;
    uint8_t buf[RTCP_RECV_BUF_SIZE];

    for (;;) {
        struct sockaddr_in from;
        socklen_t from_len = (socklen_t)sizeof(from);
        int should_stop;
        ssize_t n;

        pthread_mutex_lock(&r->lock);
        should_stop = r->stop;
        pthread_mutex_unlock(&r->lock);
        if (should_stop) break;

        n = recvfrom(r->fd, buf, sizeof(buf), 0, (struct sockaddr *)&from, &from_len);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue;
            break;
        }
        if (n < 4 || (buf[0] & 0xC0u) != 0x80u) {
            pthread_mutex_lock(&r->lock);
            r->stats.bad_packets++;
            pthread_mutex_unlock(&r->lock);
            continue;
        }

        uint8_t pt = (uint8_t)(buf[1] & 0x7Fu);
        if (pt == RTCP_PT_SYNC) {
            uint32_t rtp_now = 0, rtp_next = 0;
            uint64_t ntp = 0;
            if (cp_mainhigh_rtcp_parse_sync(buf, (size_t)n, &rtp_now, &ntp, &rtp_next) == 0) {
                pthread_mutex_lock(&r->lock);
                r->stats.sync_packets++;
                r->stats.last_rtp_now = rtp_now;
                r->stats.last_rtp_next = rtp_next;
                r->stats.last_ntp = ntp;
                r->stats.have_sync = 1;
                pthread_mutex_unlock(&r->lock);
            } else {
                pthread_mutex_lock(&r->lock);
                r->stats.bad_packets++;
                pthread_mutex_unlock(&r->lock);
            }
        } else if (pt == RTCP_PT_RETRANSMIT_RS) {
            pthread_mutex_lock(&r->lock);
            if (r->peer_known && from.sin_addr.s_addr == r->peer_addr.sin_addr.s_addr &&
                from.sin_port == r->peer_addr.sin_port && n > 40 && buf[4] == 0x80) {
                uint16_t seq = (uint16_t)((buf[6] << 8) | buf[7]);
                unsigned entry = seq % 64;
                if (r->requested[entry].pending && r->requested[entry].seq == seq &&
                    r->repair_count < RTCP_REPAIR_SLOTS) {
                    unsigned slot = (r->repair_head + r->repair_count) % RTCP_REPAIR_SLOTS;
                    r->repairs[slot].len = (size_t)n - 4;
                    memcpy(r->repairs[slot].data, buf + 4, (size_t)n - 4);
                    r->requested[entry].pending = 0;
                    r->repair_count++;
                    r->stats.retransmit_responses_rx++;
                }
            }
            pthread_mutex_unlock(&r->lock);
        } else {
            pthread_mutex_lock(&r->lock);
            r->stats.bad_packets++;
            pthread_mutex_unlock(&r->lock);
        }
    }
    return NULL;
}

cp_mainhigh_rtcp_t *cp_mainhigh_rtcp_start(uint64_t generation, uint16_t peer_control_port)
{
    cp_mainhigh_rtcp_t *r = (cp_mainhigh_rtcp_t *)calloc(1, sizeof(*r));
    struct sockaddr_in addr;
    socklen_t addr_len = (socklen_t)sizeof(addr);
    struct timeval tv;

    if (!r) return NULL;
    r->fd = -1;
    r->generation = generation;
    r->peer_control_port = peer_control_port;
    r->stats.generation = generation;
    if (pthread_mutex_init(&r->lock, NULL) != 0) {
        free(r);
        return NULL;
    }

    r->fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (r->fd < 0) goto fail;
    { int fl = fcntl(r->fd, F_GETFD); if (fl >= 0) (void)fcntl(r->fd, F_SETFD, fl | FD_CLOEXEC); }

    /* Only one live endpoint may own a preferred port. */
    tv.tv_sec = 0;
    tv.tv_usec = 100000; /* 100 ms poll timeout for prompt clean shutdown */
    (void)setsockopt(r->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, (socklen_t)sizeof(tv));

    /* Prefer PF-allowed wireless CarPlay UDP ports on uap0 before falling back to ephemeral. */
    static const uint16_t pf_ports[] = { 5020u, 7011u, 6002u, 0u };
    int bound = 0;
    for (size_t pi = 0; pi < sizeof(pf_ports) / sizeof(pf_ports[0]); ++pi) {
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = htons(pf_ports[pi]);
        if (bind(r->fd, (struct sockaddr *)&addr, (socklen_t)sizeof(addr)) == 0) {
            bound = 1;
            break;
        }
    }
    if (!bound) goto fail;

    if (getsockname(r->fd, (struct sockaddr *)&addr, &addr_len) != 0) goto fail;
    r->local_port = ntohs(addr.sin_port);
    r->stats.local_port = r->local_port;

    if (pthread_create(&r->thread, NULL, rtcp_worker, r) != 0) goto fail;
    r->thread_started = 1;
    return r;

fail:
    if (r->fd >= 0) close(r->fd);
    pthread_mutex_destroy(&r->lock);
    free(r);
    return NULL;
}

uint16_t cp_mainhigh_rtcp_local_port(const cp_mainhigh_rtcp_t *r)
{
    return r ? r->local_port : 0u;
}

void cp_mainhigh_rtcp_get_stats(const cp_mainhigh_rtcp_t *r, cp_mainhigh_rtcp_stats_t *out)
{
    if (!r || !out) return;
    pthread_mutex_lock((pthread_mutex_t *)&r->lock);
    *out = r->stats;
    pthread_mutex_unlock((pthread_mutex_t *)&r->lock);
}

void cp_mainhigh_rtcp_set_peer(cp_mainhigh_rtcp_t *r, const struct sockaddr_in *peer)
{
    if (!r || !peer || peer->sin_family != AF_INET) return;
    pthread_mutex_lock(&r->lock);
    if (!r->peer_known && r->peer_control_port) {
        r->peer_addr = *peer;
        r->peer_addr.sin_port = htons(r->peer_control_port);
        r->peer_known = r->stats.peer_known = 1;
    }
    pthread_mutex_unlock(&r->lock);
}

size_t cp_mainhigh_rtcp_take_retransmit(cp_mainhigh_rtcp_t *r, void *packet, size_t capacity)
{
    size_t length = 0;
    if (!r || !packet) return 0;
    pthread_mutex_lock(&r->lock);
    if (r->repair_count) {
        unsigned slot = r->repair_head;
        if (r->repairs[slot].len <= capacity) {
            length = r->repairs[slot].len;
            memcpy(packet, r->repairs[slot].data, length);
        }
        r->repair_head = (slot + 1) % RTCP_REPAIR_SLOTS;
        r->repair_count--;
    }
    pthread_mutex_unlock(&r->lock);
    return length;
}

int cp_mainhigh_rtcp_request_retransmit(cp_mainhigh_rtcp_t *r, uint16_t first_seq, uint16_t count)
{
    uint8_t pkt[8];
    size_t len;
    struct sockaddr_in dst;
    int known;
    ssize_t sent;

    if (!r) return -1;
    len = cp_mainhigh_rtcp_build_retransmit(pkt, first_seq, count);
    if (len == 0u) return -1;

    pthread_mutex_lock(&r->lock);
    known = r->peer_known && !r->stop;
    dst = r->peer_addr;
    sent = known ? sendto(r->fd, pkt, len, MSG_DONTWAIT, (struct sockaddr *)&dst,
                         (socklen_t)sizeof(dst)) : -1;
    if (sent == (ssize_t)len) {
        unsigned requested = ((unsigned)pkt[6] << 8) | pkt[7];
        for (unsigned i = 0; i < requested; ++i) {
            uint16_t seq = (uint16_t)(first_seq + i);
            r->requested[seq % 64].seq = seq;
            r->requested[seq % 64].pending = 1;
        }
        r->stats.retransmit_requests_sent++;
    }
    pthread_mutex_unlock(&r->lock);
    return sent == (ssize_t)len ? 0 : -1;
}

void cp_mainhigh_rtcp_stop(cp_mainhigh_rtcp_t *r)
{
    if (!r) return;
    pthread_mutex_lock(&r->lock);
    r->stop = 1;
    pthread_mutex_unlock(&r->lock);

    if (r->thread_started) {
        (void)pthread_join(r->thread, NULL);
        r->thread_started = 0;
    }
    if (r->fd >= 0) {
        close(r->fd);
        r->fd = -1;
    }
    pthread_mutex_destroy(&r->lock);
    free(r);
}
