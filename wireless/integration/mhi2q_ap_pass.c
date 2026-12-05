/* Read and PBKDF2-HMAC-SHA1 verify the live MHI2Q AP plaintext password from
 * /mnt/persist/var/fw/persistence.sqlite against /tmp/uaputl.cfg.
 *
 * Self-contained C11, read-only (O_RDONLY, never mutates the database), zero
 * external library dependencies (runs on stock QNX 6.5 without Python/sqlite3).
 *
 * Usage: mhi2q_ap_pass [sqlite_path] [uaputl_cfg_path] [extra_candidate]
 * Prints the verified plaintext passphrase on stdout and exits 0, or exits 1.
 */
#define _POSIX_C_SOURCE 200809L
#include <ctype.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define TARGET_PARTITION INT64_C(0x01B800E1)
#define TARGET_KEY       INT64_C(39)
#define MAX_DB_PAGES     16384u
#define MAX_STACK        1024u
#define MAX_PIDS         32u
#define MAX_CANDS        32u
#define MAX_COLS         32u

/* ── Minimal RFC 3174 SHA-1 ──────────────────────────────────────────────── */
typedef struct {
    uint32_t h[5];
    uint64_t bits;
    uint8_t buf[64];
    size_t idx;
} sha1_ctx_t;

static uint32_t rol32(uint32_t v, unsigned n)
{
    return (v << n) | (v >> (32u - n));
}

static uint32_t rd_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static uint16_t rd_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static void sha1_block(sha1_ctx_t *c, const uint8_t blk[64])
{
    uint32_t w[80];
    for (int i = 0; i < 16; ++i)
        w[i] = rd_be32(blk + i * 4);
    for (int i = 16; i < 80; ++i)
        w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);

    uint32_t a = c->h[0], b = c->h[1], cc = c->h[2], d = c->h[3], e = c->h[4];
    for (int i = 0; i < 80; ++i) {
        uint32_t f, k;
        if (i < 20)      { f = (b & cc) | ((~b) & d); k = 0x5A827999u; }
        else if (i < 40) { f = b ^ cc ^ d;            k = 0x6ED9EBA1u; }
        else if (i < 60) { f = (b & cc) | (b & d) | (cc & d); k = 0x8F1BBCDCu; }
        else             { f = b ^ cc ^ d;            k = 0xCA62C1D6u; }
        uint32_t tmp = rol32(a, 5) + f + e + k + w[i];
        e = d; d = cc; cc = rol32(b, 30); b = a; a = tmp;
    }
    c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d; c->h[4] += e;
}

static void sha1_init(sha1_ctx_t *c)
{
    c->h[0] = 0x67452301u;
    c->h[1] = 0xEFCDAB89u;
    c->h[2] = 0x98BADCFEu;
    c->h[3] = 0x10325476u;
    c->h[4] = 0xC3D2E1F0u;
    c->bits = 0;
    c->idx = 0;
}

static void sha1_update(sha1_ctx_t *c, const uint8_t *data, size_t len)
{
    c->bits += (uint64_t)len * 8u;
    while (len > 0) {
        size_t take = 64u - c->idx;
        if (take > len) take = len;
        memcpy(c->buf + c->idx, data, take);
        c->idx += take;
        data += take;
        len -= take;
        if (c->idx == 64u) {
            sha1_block(c, c->buf);
            c->idx = 0;
        }
    }
}

static void sha1_final(sha1_ctx_t *c, uint8_t out[20])
{
    uint64_t bits = c->bits;
    uint8_t pad = 0x80u;
    sha1_update(c, &pad, 1);
    pad = 0x00u;
    while (c->idx != 56u)
        sha1_update(c, &pad, 1);
    uint8_t len_be[8];
    for (int i = 0; i < 8; ++i)
        len_be[i] = (uint8_t)(bits >> (56 - i * 8));
    sha1_update(c, len_be, 8);
    for (int i = 0; i < 5; ++i) {
        out[i * 4 + 0] = (uint8_t)(c->h[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(c->h[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(c->h[i] >> 8);
        out[i * 4 + 3] = (uint8_t)(c->h[i]);
    }
}

/* ── PBKDF2-HMAC-SHA1 (WPA2 PSK: 4096 iterations, 32 bytes) ─────────────── */
static void hmac_sha1_pre(const sha1_ctx_t *ipad_ctx, const sha1_ctx_t *opad_ctx,
                          const uint8_t *msg, size_t len, uint8_t out[20])
{
    sha1_ctx_t c = *ipad_ctx;
    uint8_t inner[20];
    sha1_update(&c, msg, len);
    sha1_final(&c, inner);
    c = *opad_ctx;
    sha1_update(&c, inner, 20);
    sha1_final(&c, out);
}

static void pbkdf2_wpa2(const char *pass, const char *ssid, uint8_t out[32])
{
    uint8_t key[64];
    uint8_t ipad[64], opad[64];
    size_t plen = strlen(pass);
    size_t slen = strlen(ssid);
    memset(key, 0, sizeof(key));
    if (plen > 64u) {
        sha1_ctx_t kc;
        sha1_init(&kc);
        sha1_update(&kc, (const uint8_t *)pass, plen);
        sha1_final(&kc, key);
    } else {
        memcpy(key, pass, plen);
    }
    for (size_t i = 0; i < 64u; ++i) {
        ipad[i] = key[i] ^ 0x36u;
        opad[i] = key[i] ^ 0x5Cu;
    }
    sha1_ctx_t ipad_ctx, opad_ctx;
    sha1_init(&ipad_ctx); sha1_update(&ipad_ctx, ipad, 64);
    sha1_init(&opad_ctx); sha1_update(&opad_ctx, opad, 64);

    uint8_t salt_blk[68];
    if (slen > 64u) slen = 64u;
    memcpy(salt_blk, ssid, slen);
    uint8_t derived[40];
    for (uint32_t blk = 1; blk <= 2; ++blk) {
        salt_blk[slen + 0] = 0;
        salt_blk[slen + 1] = 0;
        salt_blk[slen + 2] = 0;
        salt_blk[slen + 3] = (uint8_t)blk;
        uint8_t u[20], acc[20];
        hmac_sha1_pre(&ipad_ctx, &opad_ctx, salt_blk, slen + 4u, u);
        memcpy(acc, u, 20);
        for (unsigned iter = 1; iter < 4096u; ++iter) {
            hmac_sha1_pre(&ipad_ctx, &opad_ctx, u, 20, u);
            for (int j = 0; j < 20; ++j)
                acc[j] ^= u[j];
        }
        memcpy(derived + (blk - 1u) * 20u, acc, 20);
    }
    memcpy(out, derived, 32);
}

static int hex_to_bytes32(const char *hex, uint8_t out[32])
{
    if (strlen(hex) != 64u) return -1;
    for (size_t i = 0; i < 32u; ++i) {
        unsigned hi, lo;
        char c1 = hex[i * 2], c2 = hex[i * 2 + 1];
        if (c1 >= '0' && c1 <= '9') hi = (unsigned)(c1 - '0');
        else if (c1 >= 'a' && c1 <= 'f') hi = (unsigned)(c1 - 'a' + 10);
        else if (c1 >= 'A' && c1 <= 'F') hi = (unsigned)(c1 - 'A' + 10);
        else return -1;
        if (c2 >= '0' && c2 <= '9') lo = (unsigned)(c2 - '0');
        else if (c2 >= 'a' && c2 <= 'f') lo = (unsigned)(c2 - 'a' + 10);
        else if (c2 >= 'A' && c2 <= 'F') lo = (unsigned)(c2 - 'A' + 10);
        else return -1;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return 0;
}

static int ct_equal32(const uint8_t a[32], const uint8_t b[32])
{
    uint8_t diff = 0;
    for (size_t i = 0; i < 32u; ++i)
        diff |= (uint8_t)(a[i] ^ b[i]);
    return diff == 0;
}

/* ── Parse /tmp/uaputl.cfg (preserves '=' inside SSID/PSK) ───────────────── */
static void trim_val(char *s)
{
    char *p = s;
    while (*p == ' ' || *p == '\t') ++p;
    size_t n = strlen(p);
    while (n > 0 && (p[n - 1] == '\n' || p[n - 1] == '\r' || p[n - 1] == ' ' || p[n - 1] == '\t'))
        --n;
    p[n] = '\0';
    if (n >= 2 && p[0] == '"' && p[n - 1] == '"') {
        ++p;
        p[n - 2] = '\0';
    }
    if (p != s)
        memmove(s, p, strlen(p) + 1u);
}

static int parse_uap_cfg(const char *path, char ssid[64], char psk[128])
{
    FILE *fp = fopen(path, "r");
    if (!fp) return -1;
    ssid[0] = '\0';
    psk[0] = '\0';
    char line[512];
    while (fgets(line, sizeof(line), fp)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p == '#' || *p == '\0' || *p == '\n' || *p == '\r') continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = p;
        size_t kn = strlen(k);
        while (kn > 0 && (k[kn - 1] == ' ' || k[kn - 1] == '\t')) k[--kn] = '\0';
        char *v = eq + 1;
        trim_val(v);
        if (strcmp(k, "SSID") == 0 && !ssid[0]) {
            snprintf(ssid, 64, "%s", v);
        } else if (strcmp(k, "PSK") == 0 && !psk[0]) {
            snprintf(psk, 128, "%s", v);
        }
    }
    fclose(fp);
    return (ssid[0] && psk[0]) ? 0 : -1;
}

/* ── Read-only SQLite3 B-tree reader (zero external dependencies) ────────── */
typedef struct {
    int kind; /* 0=null, 1=int, 2=blob, 3=text */
    int64_t ival;
    const uint8_t *ptr;
    size_t len;
} sq_val_t;

static int read_varint(const uint8_t *buf, size_t limit, size_t *pos, uint64_t *out)
{
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        if (*pos >= limit) return -1;
        uint8_t b = buf[(*pos)++];
        v = (v << 7) | (uint64_t)(b & 0x7Fu);
        if (!(b & 0x80u)) { *out = v; return 0; }
    }
    if (*pos >= limit) return -1;
    v = (v << 8) | (uint64_t)buf[(*pos)++];
    *out = v;
    return 0;
}

static int decode_record(const uint8_t *payload, size_t plen, sq_val_t cols[MAX_COLS], size_t *ncols)
{
    size_t pos = 0;
    uint64_t hdr_len = 0;
    if (read_varint(payload, plen, &pos, &hdr_len) != 0 || hdr_len > plen || hdr_len < pos)
        return -1;
    uint64_t stypes[MAX_COLS];
    size_t cnt = 0;
    while (pos < (size_t)hdr_len && cnt < MAX_COLS) {
        if (read_varint(payload, (size_t)hdr_len, &pos, &stypes[cnt]) != 0) return -1;
        ++cnt;
    }
    size_t dpos = (size_t)hdr_len;
    for (size_t i = 0; i < cnt; ++i) {
        uint64_t st = stypes[i];
        cols[i].kind = 0; cols[i].ival = 0; cols[i].ptr = NULL; cols[i].len = 0;
        if (st == 0) {
            cols[i].kind = 0;
        } else if (st == 1) {
            if (dpos + 1 > plen) return -1;
            cols[i].kind = 1; cols[i].ival = (int8_t)payload[dpos]; dpos += 1;
        } else if (st == 2) {
            if (dpos + 2 > plen) return -1;
            cols[i].kind = 1; cols[i].ival = (int16_t)rd_be16(payload + dpos); dpos += 2;
        } else if (st == 3) {
            if (dpos + 3 > plen) return -1;
            int32_t v = ((int32_t)payload[dpos] << 16) | ((int32_t)payload[dpos + 1] << 8) | (int32_t)payload[dpos + 2];
            if (v & 0x800000) v -= 0x1000000;
            cols[i].kind = 1; cols[i].ival = v; dpos += 3;
        } else if (st == 4) {
            if (dpos + 4 > plen) return -1;
            cols[i].kind = 1; cols[i].ival = (int32_t)rd_be32(payload + dpos); dpos += 4;
        } else if (st == 5) {
            if (dpos + 6 > plen) return -1;
            int64_t v = 0;
            for (int k = 0; k < 6; ++k) v = (v << 8) | (int64_t)payload[dpos + k];
            if (v & (INT64_C(1) << 47)) v -= (INT64_C(1) << 48);
            cols[i].kind = 1; cols[i].ival = v; dpos += 6;
        } else if (st == 6) {
            if (dpos + 8 > plen) return -1;
            uint64_t u = ((uint64_t)rd_be32(payload + dpos) << 32) | (uint64_t)rd_be32(payload + dpos + 4);
            cols[i].kind = 1; cols[i].ival = (int64_t)u; dpos += 8;
        } else if (st == 7) {
            if (dpos + 8 > plen) return -1;
            dpos += 8;
        } else if (st == 8) {
            cols[i].kind = 1; cols[i].ival = 0;
        } else if (st == 9) {
            cols[i].kind = 1; cols[i].ival = 1;
        } else if (st >= 12) {
            size_t n = (size_t)((st - 12u) / 2u);
            if (dpos + n > plen) return -1;
            cols[i].kind = (st & 1u) ? 3 : 2;
            cols[i].ptr = payload + dpos;
            cols[i].len = n;
            dpos += n;
        }
    }
    *ncols = cnt;
    return 0;
}

typedef void (*row_cb_t)(int64_t rowid, const sq_val_t *cols, size_t ncols, void *ctx);

static void walk_table(int fd, uint32_t page_size, uint32_t usable, uint32_t root_pg,
                       uint8_t *page_buf, row_cb_t cb, void *ctx)
{
    uint32_t stack[MAX_STACK];
    size_t sp = 0;
    uint8_t visited[MAX_DB_PAGES / 8u];
    memset(visited, 0, sizeof(visited));
    if (root_pg == 0 || root_pg >= MAX_DB_PAGES) return;
    stack[sp++] = root_pg;
    while (sp > 0) {
        uint32_t pg = stack[--sp];
        if (pg == 0 || pg >= MAX_DB_PAGES) continue;
        if (visited[pg >> 3] & (uint8_t)(1u << (pg & 7u))) continue;
        visited[pg >> 3] |= (uint8_t)(1u << (pg & 7u));

        off_t off = (off_t)(pg - 1u) * (off_t)page_size;
        if (pread(fd, page_buf, page_size, off) != (ssize_t)page_size) continue;
        size_t h = (pg == 1u) ? 100u : 0u;
        if (h + 12u > usable) continue;
        uint8_t ptype = page_buf[h];
        uint16_t ncells = rd_be16(page_buf + h + 3u);
        if (ptype == 0x05u) {
            uint32_t right_pg = rd_be32(page_buf + h + 8u);
            if (sp < MAX_STACK) stack[sp++] = right_pg;
            size_t ptr_off = h + 12u;
            for (uint16_t i = 0; i < ncells; ++i) {
                if (ptr_off + 2u * i + 2u > usable) break;
                uint16_t cpos = rd_be16(page_buf + ptr_off + 2u * i);
                if ((size_t)cpos + 4u > usable) continue;
                uint32_t left_pg = rd_be32(page_buf + cpos);
                if (sp < MAX_STACK) stack[sp++] = left_pg;
            }
        } else if (ptype == 0x0Du) {
            size_t ptr_off = h + 8u;
            uint32_t max_local = (usable > 35u) ? (usable - 35u) : 0u;
            for (uint16_t i = 0; i < ncells; ++i) {
                if (ptr_off + 2u * i + 2u > usable) break;
                uint16_t cpos = rd_be16(page_buf + ptr_off + 2u * i);
                size_t p = cpos;
                uint64_t plen = 0, rowid = 0;
                if (read_varint(page_buf, usable, &p, &plen) != 0) continue;
                if (read_varint(page_buf, usable, &p, &rowid) != 0) continue;
                if (plen > max_local || p + plen > usable) continue;
                sq_val_t cols[MAX_COLS];
                size_t ncols = 0;
                if (decode_record(page_buf + p, (size_t)plen, cols, &ncols) == 0)
                    cb((int64_t)rowid, cols, ncols, ctx);
            }
        }
    }
}

typedef struct {
    uint32_t part_root;
    uint32_t data_root;
} master_ctx_t;

static void on_master_row(int64_t rowid, const sq_val_t *cols, size_t ncols, void *opaque)
{
    (void)rowid;
    master_ctx_t *m = (master_ctx_t *)opaque;
    if (ncols < 4 || cols[0].kind != 3 || cols[1].kind != 3 || cols[3].kind != 1) return;
    if (cols[0].len != 5 || memcmp(cols[0].ptr, "table", 5) != 0) return;
    if (cols[1].len == 22 && memcmp(cols[1].ptr, "persistence-partitions", 22) == 0)
        m->part_root = (uint32_t)cols[3].ival;
    else if (cols[1].len == 16 && memcmp(cols[1].ptr, "persistence-data", 16) == 0)
        m->data_root = (uint32_t)cols[3].ival;
}

typedef struct {
    int64_t pids[MAX_PIDS];
    size_t count;
} part_ctx_t;

static void add_pid(part_ctx_t *pc, int64_t pid)
{
    for (size_t i = 0; i < pc->count; ++i)
        if (pc->pids[i] == pid) return;
    if (pc->count < MAX_PIDS)
        pc->pids[pc->count++] = pid;
}

static void on_part_row(int64_t rowid, const sq_val_t *cols, size_t ncols, void *opaque)
{
    part_ctx_t *pc = (part_ctx_t *)opaque;
    int hit = 0;
    for (size_t i = 0; i < ncols; ++i)
        if (cols[i].kind == 1 && cols[i].ival == TARGET_PARTITION) { hit = 1; break; }
    if (!hit) return;
    add_pid(pc, rowid);
    if (ncols > 0 && cols[0].kind == 1) add_pid(pc, cols[0].ival);
}

typedef struct {
    const part_ctx_t *parts;
    char cands[MAX_CANDS][64];
    size_t count;
} data_ctx_t;

static void add_cand(data_ctx_t *dc, const char *s, size_t n)
{
    if (n < 8u || n > 63u) return;
    for (size_t i = 0; i < n; ++i)
        if (s[i] == '\0') return;
    for (size_t i = 0; i < dc->count; ++i)
        if (strlen(dc->cands[i]) == n && memcmp(dc->cands[i], s, n) == 0) return;
    if (dc->count < MAX_CANDS) {
        memcpy(dc->cands[dc->count], s, n);
        dc->cands[dc->count][n] = '\0';
        dc->count++;
    }
}

static void on_data_row(int64_t rowid, const sq_val_t *cols, size_t ncols, void *opaque)
{
    (void)rowid;
    data_ctx_t *dc = (data_ctx_t *)opaque;
    int has_part = 0, has_key = 0;
    for (size_t i = 0; i < ncols; ++i) {
        if (cols[i].kind != 1) continue;
        if (cols[i].ival == TARGET_KEY) has_key = 1;
        for (size_t p = 0; p < dc->parts->count; ++p)
            if (cols[i].ival == dc->parts->pids[p]) has_part = 1;
    }
    if (!has_part || !has_key) return;
    for (size_t i = 0; i < ncols; ++i) {
        if (cols[i].kind != 2 || cols[i].len < 11u || cols[i].ptr[0] != 0u) continue;
        uint16_t slen = rd_be16(cols[i].ptr + 1u);
        if ((size_t)slen == cols[i].len - 3u && slen >= 8u && slen <= 63u)
            add_cand(dc, (const char *)(cols[i].ptr + 3u), (size_t)slen);
    }
}

int main(int argc, char **argv)
{
    const char *db_path = (argc >= 2 && argv[1][0]) ? argv[1] : "/mnt/persist/var/fw/persistence.sqlite";
    const char *cfg_path = (argc >= 3 && argv[2][0]) ? argv[2] : "/tmp/uaputl.cfg";
    const char *extra = (argc >= 4 && argv[3][0]) ? argv[3] : NULL;

    char ssid[64], psk[128];
    if (parse_uap_cfg(cfg_path, ssid, psk) != 0)
        return 1;
    size_t psk_len = strlen(psk);
    if (psk_len >= 8u && psk_len <= 63u) {
        printf("%s\n", psk);
        return 0;
    }
    uint8_t want_psk[32];
    if (hex_to_bytes32(psk, want_psk) != 0)
        return 1;

    /* Fast path: check extra candidate (e.g. cached env passphrase) first. */
    if (extra) {
        size_t elen = strlen(extra);
        if (elen >= 8u && elen <= 63u) {
            uint8_t got[32];
            pbkdf2_wpa2(extra, ssid, got);
            if (ct_equal32(got, want_psk)) {
                printf("%s\n", extra);
                return 0;
            }
        }
    }

    int fd = open(db_path, O_RDONLY);
    if (fd < 0) return 1;

    uint8_t hdr[100];
    if (pread(fd, hdr, sizeof(hdr), 0) != (ssize_t)sizeof(hdr) ||
        memcmp(hdr, "SQLite format 3\0", 16) != 0) {
        close(fd);
        return 1;
    }
    uint32_t page_size = rd_be16(hdr + 16);
    if (page_size == 1u) page_size = 65536u;
    if (page_size < 512u || page_size > 65536u || (page_size & (page_size - 1u)) != 0u) {
        close(fd);
        return 1;
    }
    uint32_t reserved = hdr[20];
    if (reserved >= page_size) { close(fd); return 1; }
    uint32_t usable = page_size - reserved;

    uint8_t *page_buf = (uint8_t *)malloc(page_size);
    if (!page_buf) { close(fd); return 1; }

    master_ctx_t mctx = { 0, 0 };
    walk_table(fd, page_size, usable, 1u, page_buf, on_master_row, &mctx);

    int found = 0;
    if (mctx.part_root && mctx.data_root) {
        part_ctx_t pctx;
        memset(&pctx, 0, sizeof(pctx));
        walk_table(fd, page_size, usable, mctx.part_root, page_buf, on_part_row, &pctx);
        if (pctx.count > 0) {
            data_ctx_t dctx;
            memset(&dctx, 0, sizeof(dctx));
            dctx.parts = &pctx;
            walk_table(fd, page_size, usable, mctx.data_root, page_buf, on_data_row, &dctx);
            for (size_t i = 0; i < dctx.count; ++i) {
                uint8_t got[32];
                pbkdf2_wpa2(dctx.cands[i], ssid, got);
                if (ct_equal32(got, want_psk)) {
                    printf("%s\n", dctx.cands[i]);
                    found = 1;
                    break;
                }
            }
        }
    }

    free(page_buf);
    close(fd);
    return found ? 0 : 1;
}
