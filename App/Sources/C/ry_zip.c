/*
 * Minimal in-memory ZIP reader for IPA files.
 *
 * Reads the central directory from the tail (with zip64 support), then pulls
 * individual entries by their local header. Includes a self-contained raw
 * DEFLATE decoder so the exact same translation unit can be regression-tested
 * on Windows without zlib.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "ry_zip.h"

#define EOCD_SIG       0x06054b50u
#define EOCD64_SIG     0x06064b50u
#define EOCD64_LOC_SIG 0x07064b50u
#define CEN_SIG        0x02014b50u
#define LOC_SIG        0x04034b50u

typedef struct {
    char *name;
    uint16_t method;
    uint32_t flags;
    uint64_t comp_size;
    uint64_t uncomp_size;
    uint64_t local_off;
} ZipEntry;

struct RyZip {
    const uint8_t *data;
    uint64_t len;
    ZipEntry *entries;
    uint32_t count;
};

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t rd64(const uint8_t *p) {
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}
static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}

/* ---------------- raw DEFLATE ---------------- */

typedef struct {
    const uint8_t *in;
    uint64_t in_len, in_pos;
    uint32_t bitbuf;
    int bitcnt;
    uint8_t *out;
    uint64_t out_len, out_cap;
} Inf;

typedef struct {
    uint16_t count[16];
    uint16_t sym[288];
} Huff;

static int inf_bits(Inf *s, int n) {
    while (s->bitcnt < n) {
        if (s->in_pos >= s->in_len) return -1;
        s->bitbuf |= (uint32_t)s->in[s->in_pos++] << s->bitcnt;
        s->bitcnt += 8;
    }
    int v = (int)(s->bitbuf & ((1u << n) - 1u));
    s->bitbuf >>= n;
    s->bitcnt -= n;
    return v;
}

static void huff_build(Huff *h, const uint8_t *lens, int n) {
    memset(h->count, 0, sizeof(h->count));
    for (int i = 0; i < n; i++) if (lens[i] < 16) h->count[lens[i]]++;
    h->count[0] = 0;
    uint16_t offs[16];
    int off = 0;
    for (int b = 1; b < 16; b++) { offs[b] = (uint16_t)off; off += h->count[b]; }
    for (int i = 0; i < n; i++)
        if (lens[i] && lens[i] < 16) h->sym[offs[lens[i]]++] = (uint16_t)i;
}

static int huff_sym(Inf *s, const Huff *h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= 15; len++) {
        int b = inf_bits(s, 1);
        if (b < 0) return -1;
        code |= b;
        int count = h->count[len];
        if (code - count < first) return h->sym[index + (code - first)];
        index += count;
        first = (first + count) << 1;
        code <<= 1;
    }
    return -1;
}

static const uint16_t LBASE[29] = {
    3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258
};
static const uint8_t LEXT[29] = {
    0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0
};
static const uint16_t DBASE[30] = {
    1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,
    1025,1537,2049,3073,4097,6145,8193,12289,16385,24577
};
static const uint8_t DEXT[30] = {
    0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13
};
static const uint8_t CL_ORDER[19] = {
    16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15
};

static int inf_emit(Inf *s, uint8_t b) {
    if (s->out_len >= s->out_cap) return -1;
    s->out[s->out_len++] = b;
    return 0;
}

static int inf_block(Inf *s, const Huff *ll, const Huff *dl) {
    for (;;) {
        int sym = huff_sym(s, ll);
        if (sym < 0) return -1;
        if (sym < 256) {
            if (inf_emit(s, (uint8_t)sym)) return -1;
        } else if (sym == 256) {
            return 0;
        } else {
            int li = sym - 257;
            if (li < 0 || li >= 29) return -1;
            int e = inf_bits(s, LEXT[li]);
            if (e < 0) return -1;
            uint32_t length = LBASE[li] + (uint32_t)e;
            int ds = huff_sym(s, dl);
            if (ds < 0 || ds >= 30) return -1;
            int de = inf_bits(s, DEXT[ds]);
            if (de < 0) return -1;
            uint32_t dist = DBASE[ds] + (uint32_t)de;
            if (dist == 0 || dist > s->out_len) return -1;
            for (uint32_t k = 0; k < length; k++) {
                if (inf_emit(s, s->out[s->out_len - dist])) return -1;
            }
        }
    }
}

static int inflate_raw(const uint8_t *src, uint64_t src_len,
                       uint8_t *dst, uint64_t dst_cap, uint64_t *dst_len) {
    Inf s;
    memset(&s, 0, sizeof(s));
    s.in = src; s.in_len = src_len; s.out = dst; s.out_cap = dst_cap;
    int final;
    do {
        final = inf_bits(&s, 1);
        int type = inf_bits(&s, 2);
        if (final < 0 || type < 0) return -1;
        if (type == 0) {
            s.bitbuf = 0; s.bitcnt = 0;   /* align to byte boundary */
            int len = inf_bits(&s, 16);
            int nlen = inf_bits(&s, 16);
            if (len < 0 || nlen < 0 || ((uint16_t)len != (uint16_t)(~nlen))) return -1;
            if (s.in_pos + (uint64_t)len > s.in_len || s.out_len + (uint64_t)len > s.out_cap) return -1;
            memcpy(s.out + s.out_len, s.in + s.in_pos, (size_t)len);
            s.in_pos += (uint64_t)len;
            s.out_len += (uint64_t)len;
        } else if (type == 1 || type == 2) {
            Huff ll, dl;
            if (type == 1) {
                uint8_t l[288], d[32];
                for (int i = 0; i < 288; i++) l[i] = (uint8_t)(i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8);
                for (int i = 0; i < 32; i++) d[i] = 5;
                huff_build(&ll, l, 288);
                huff_build(&dl, d, 32);
            } else {
                int hlit = inf_bits(&s, 5);
                int hdist = inf_bits(&s, 5);
                int hclen = inf_bits(&s, 4);
                if (hlit < 0 || hdist < 0 || hclen < 0) return -1;
                hlit += 257; hdist += 1; hclen += 4;
                uint8_t cl[19];
                memset(cl, 0, sizeof(cl));
                for (int i = 0; i < hclen; i++) {
                    int v = inf_bits(&s, 3);
                    if (v < 0) return -1;
                    cl[CL_ORDER[i]] = (uint8_t)v;
                }
                Huff ch;
                huff_build(&ch, cl, 19);
                uint8_t lens[288 + 32];
                int total = hlit + hdist;
                for (int i = 0; i < total; ) {
                    int sym = huff_sym(&s, &ch);
                    if (sym < 0) return -1;
                    if (sym < 16) {
                        lens[i++] = (uint8_t)sym;
                    } else {
                        int rep = 0, val = 0;
                        if (sym == 16) {
                            int e = inf_bits(&s, 2);
                            if (e < 0 || i == 0) return -1;
                            rep = 3 + e; val = lens[i - 1];
                        } else if (sym == 17) {
                            int e = inf_bits(&s, 3);
                            if (e < 0) return -1;
                            rep = 3 + e; val = 0;
                        } else if (sym == 18) {
                            int e = inf_bits(&s, 7);
                            if (e < 0) return -1;
                            rep = 11 + e; val = 0;
                        } else return -1;
                        if (i + rep > total) return -1;
                        while (rep--) lens[i++] = (uint8_t)val;
                    }
                }
                huff_build(&ll, lens, hlit);
                huff_build(&dl, lens + hlit, hdist);
            }
            if (inf_block(&s, &ll, &dl)) return -1;
        } else {
            return -1;
        }
    } while (!final);
    *dst_len = s.out_len;
    return 0;
}

/* ---------------- central directory ---------------- */

RyZip *ry_zip_open(const uint8_t *data, uint64_t len) {
    if (!data || len < 22) return NULL;
    uint64_t tail = len < 65557 ? len : 65557;
    uint64_t base = len - tail;
    int64_t eocd = -1;
    for (int64_t i = (int64_t)tail - 22; i >= 0; i--) {
        if (rd32(data + base + (uint64_t)i) == EOCD_SIG) { eocd = (int64_t)base + i; break; }
    }
    if (eocd < 0) return NULL;

    uint64_t cd_off = rd32(data + eocd + 16);
    uint64_t cd_size = rd32(data + eocd + 12);
    uint64_t count = rd16(data + eocd + 10);

    if (eocd >= 20 && rd32(data + eocd - 20) == EOCD64_LOC_SIG) {
        uint64_t z64 = rd64(data + eocd - 20 + 8);
        if (z64 + 56 <= len && rd32(data + z64) == EOCD64_SIG) {
            count = rd64(data + z64 + 32);
            cd_size = rd64(data + z64 + 40);
            cd_off = rd64(data + z64 + 48);
        }
    }
    if (count > 65536 || cd_off + cd_size > len) return NULL;

    RyZip *z = (RyZip *)calloc(1, sizeof(RyZip));
    if (!z) return NULL;
    z->data = data; z->len = len;
    z->count = (uint32_t)count;
    if (count) {
        z->entries = (ZipEntry *)calloc((size_t)count, sizeof(ZipEntry));
        if (!z->entries) { free(z); return NULL; }
    }

    uint64_t off = cd_off;
    for (uint64_t i = 0; i < count; i++) {
        if (off + 46 > len || rd32(data + off) != CEN_SIG) { ry_zip_close(z); return NULL; }
        const uint8_t *h = data + off;
        ZipEntry *e = &z->entries[i];
        e->flags = rd16(h + 8);
        e->method = rd16(h + 10);
        e->comp_size = rd32(h + 20);
        e->uncomp_size = rd32(h + 24);
        uint16_t nlen = rd16(h + 28), elen = rd16(h + 30), clen = rd16(h + 32);
        e->local_off = rd32(h + 42);
        off += 46;

        if (off + nlen + elen + clen > len) { ry_zip_close(z); return NULL; }
        e->name = (char *)malloc((size_t)nlen + 1);
        if (!e->name) { ry_zip_close(z); return NULL; }
        memcpy(e->name, data + off, nlen);
        e->name[nlen] = 0;
        uint64_t extra_off = off + nlen;
        if (e->uncomp_size == 0xffffffffu || e->comp_size == 0xffffffffu ||
            e->local_off == 0xffffffffu) {
            uint64_t q = extra_off;
            while (q + 4 <= extra_off + elen) {
                uint16_t id = rd16(data + q), sz = rd16(data + q + 2);
                q += 4;
                if (q + sz > extra_off + elen) break;
                if (id == 0x0001) {
                    uint64_t p = q;
                    if (e->uncomp_size == 0xffffffffu && p + 8 <= q + sz) { e->uncomp_size = rd64(data + p); p += 8; }
                    if (e->comp_size == 0xffffffffu && p + 8 <= q + sz) { e->comp_size = rd64(data + p); p += 8; }
                    if (e->local_off == 0xffffffffu && p + 8 <= q + sz) { e->local_off = rd64(data + p); p += 8; }
                    break;
                }
                q += sz;
            }
        }
        off += (uint64_t)nlen + elen + clen;
    }
    return z;
}

void ry_zip_close(RyZip *z) {
    if (!z) return;
    for (uint32_t i = 0; i < z->count; i++) free(z->entries[i].name);
    free(z->entries);
    free(z);
}

uint32_t ry_zip_count(const RyZip *z) { return z ? z->count : 0; }
const char *ry_zip_name(const RyZip *z, uint32_t index) {
    return (z && index < z->count) ? z->entries[index].name : NULL;
}
uint64_t ry_zip_uncompressed_size(const RyZip *z, uint32_t index) {
    return (z && index < z->count) ? z->entries[index].uncomp_size : 0;
}

int ry_zip_find(const RyZip *z, const char *prefix, const char *suffix) {
    if (!z) return -1;
    for (uint32_t i = 0; i < z->count; i++) {
        const char *n = z->entries[i].name;
        if (prefix && strncmp(n, prefix, strlen(prefix)) != 0) continue;
        if (suffix) {
            size_t nl = strlen(n), sl = strlen(suffix);
            if (nl < sl || strcmp(n + nl - sl, suffix) != 0) continue;
        }
        return (int)i;
    }
    return -1;
}

int ry_zip_read(const RyZip *z, uint32_t index, uint8_t *out,
                uint64_t cap, uint64_t *out_len) {
    if (!z || index >= z->count || !out) return -1;
    const ZipEntry *e = &z->entries[index];
    if (e->flags & 1) return -2;                 /* encrypted entry */
    if (e->uncomp_size > cap) return -3;
    if (e->local_off + 30 > z->len) return -4;
    const uint8_t *lh = z->data + e->local_off;
    if (rd32(lh) != LOC_SIG) return -4;
    uint16_t nlen = rd16(lh + 26), elen = rd16(lh + 28);
    uint64_t start = e->local_off + 30 + nlen + elen;
    if (start + e->comp_size > z->len) return -4;

    if (e->method == 0) {
        memcpy(out, z->data + start, (size_t)e->comp_size);
        *out_len = e->comp_size;
        return 0;
    }
    if (e->method == 8) {
        uint64_t got = 0;
        if (inflate_raw(z->data + start, e->comp_size, out, cap, &got) != 0) return -5;
        *out_len = got;
        return 0;
    }
    return -6;
}
