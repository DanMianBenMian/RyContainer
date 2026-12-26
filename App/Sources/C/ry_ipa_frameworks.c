/* Embedded IPA framework loader: resolves symbols defined by bundled framework
 * binaries (e.g. ProtobufLite.framework) so dyld binds do not fall back to
 * host thunks. Uses the real Mach-O export trie. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ry_ipa_frameworks.h"
#include "ry_zip.h"
#include "ry_app_loader.h"

static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t rd64(const uint8_t *p) {
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}
static uint32_t hash_name(const char *s) {
    uint32_t h = 2166136261u;
    for (; *s; s++) { h ^= (uint8_t)*s; h *= 16777619u; }
    return h ? h : 1u;
}
static const char *base_name(const char *p) {
    const char *s = p;
    while (*p) { if (*p == '/') s = p + 1; p++; }
    return s;
}
static int has_suffix(const char *s, const char *suf) {
    size_t n = strlen(s), m = strlen(suf);
    return n >= m && strcmp(s + n - m, suf) == 0;
}

typedef struct {
    char name[160];
    uint64_t value;
} FwExport;

static int uleb(const uint8_t *d, uint64_t len, uint64_t *pos, uint64_t *out) {
    uint64_t r = 0, sh = 0;
    while (*pos < len) {
        uint8_t b = d[(*pos)++];
        r |= (uint64_t)(b & 0x7f) << sh;
        if (!(b & 0x80)) { *out = r; return 1; }
        sh += 7;
        if (sh > 63) return 0;
    }
    return 0;
}

static void walk_trie(const uint8_t *t, uint64_t len, uint64_t pos,
                      char *name, size_t nlen, FwExport *out, uint32_t *cnt,
                      uint32_t cap, int depth) {
    if (pos >= len || depth > 64 || *cnt >= cap) return;
    uint64_t ts = 0, cc = 0;
    if (!uleb(t, len, &pos, &ts) || ts > len - pos) return;
    uint64_t end = pos + ts;
    if (ts) {
        uint64_t p = pos, flags = 0, value = 0;
        if (uleb(t, end, &p, &flags) && uleb(t, end, &p, &value)) {
            uint32_t kind = (uint32_t)(flags & 0x03);
            if (kind != 1 && !(flags & 0x08)) {
                FwExport *e = &out[(*cnt)++];
                snprintf(e->name, sizeof(e->name), "%s", name);
                e->value = value;
            }
        }
    }
    if (end >= len) return;
    cc = t[end];
    pos = end + 1;
    for (uint64_t i = 0; i < cc && pos < len; i++) {
        uint64_t start = pos;
        while (pos < len && t[pos] != 0) pos++;
        if (pos >= len) return;
        size_t elen = (size_t)(pos - start);
        if (nlen + elen >= sizeof(out[0].name)) return;
        memcpy(name + nlen, t + start, elen);
        name[nlen + elen] = 0;
        pos++;
        uint64_t coff = 0;
        if (!uleb(t, len, &pos, &coff) || coff == 0 || coff >= len) return;
        walk_trie(t, len, coff, name, nlen + elen, out, cnt, cap, depth + 1);
    }
}

/* Select the arm64 (0x0100000c) slice from a thin or FAT Mach-O. */
static const uint8_t *select_arm64(const uint8_t *d, uint64_t len, uint64_t *out_len) {
    if (len < 32) return NULL;
    uint32_t magic = rd32(d);
    if (magic == 0xfeedfacf || magic == 0xcffaedfe) { *out_len = len; return d; }
    if (magic == 0xcafebabe || magic == 0xbebafeca) {
        uint32_t nfat = rd32(d + 4);
        uint64_t off = 8;
        if (nfat > 32 || off + (uint64_t)nfat * 20 > len) return NULL;
        for (uint32_t i = 0; i < nfat; i++) {
            const uint8_t *a = d + off + i * 20;
            uint32_t ct = rd32(a), st = rd32(a + 4);
            uint64_t fo = rd64(a + 8), sz = rd64(a + 16);
            if (ct == 0x0100000c && fo + sz <= len && sz >= 32) {
                *out_len = sz;
                return d + fo;
            }
        }
    }
    return NULL;
}

static void fw_sym_add(RyIpaFrameworks *fw, const char *name, uint64_t va,
                       uint32_t fi, const char *dylib) {
    if (!fw->syms || !name || !*name) return;
    uint32_t mask = fw->sym_mask;
    uint32_t pos = hash_name(name) & mask;
    for (uint32_t step = 0; step <= mask; step++) {
        RyIpaFwSym *s = &fw->syms[pos];
        if (s->va == 0) {
            size_t nl = strlen(name);
            if (nl >= sizeof(s->name)) return;
            memcpy(s->name, name, nl + 1);
            snprintf(s->dylib, sizeof(s->dylib), "%s", dylib);
            s->va = va;
            s->fw_index = fi;
            fw->sym_count++;
            return;
        }
        if (s->va == va && strcmp(s->name, name) == 0) return;
        pos = (pos + 1) & mask;
    }
}

static void collect_exports(RyIpaFrameworks *fw, const uint8_t *m, uint64_t mlen,
                            uint64_t load_va, uint32_t fi, const char *dylib) {
    if (mlen < 32 || rd32(m) != 0xfeedfacf) return;
    uint32_t ncmds = rd32(m + 16), sizeofcmds = rd32(m + 20);
    if (32ull + sizeofcmds > mlen) return;
    const uint8_t *lc = m + 32;
    uint64_t ledit_va = 0, ledit_off = 0, ex_off = 0, ex_size = 0;
    uint64_t text_vmaddr = 0;
    uint32_t off = 0;
    for (uint32_t i = 0; i < ncmds && off + 8 <= sizeofcmds; i++) {
        uint32_t cmd = rd32(lc + off), cs = rd32(lc + off + 4);
        if (cs < 8 || off + cs > sizeofcmds) break;
        if (cmd == 0x19 && cs >= 72) {
            const char *sn = (const char *)(lc + off + 8);
            if (strncmp(sn, "__LINKEDIT", 16) == 0) {
                ledit_va = rd64(lc + off + 24);
                ledit_off = rd64(lc + off + 40);
            } else if (strncmp(sn, "__TEXT", 16) == 0) {
                text_vmaddr = rd64(lc + off + 24);
            }
        } else if (cmd == 0x80000033 && cs >= 16) {
            ex_off = rd32(lc + off + 8);
            ex_size = rd32(lc + off + 12);
        } else if (cmd == 0x80000022 && cs >= 48) {
            ex_off = rd32(lc + off + 40);
            ex_size = rd32(lc + off + 44);
        }
        off += cs;
    }
    if (!ex_off || !ex_size) return;
    /* In a standalone Mach-O, dataoff is a file offset; in the DSC it is
     * __LINKEDIT.vmaddr-relative.  Detect which one points inside the slice. */
    const uint8_t *trie = NULL;
    if (ex_off + ex_size <= mlen) trie = m + ex_off;
    else if (ledit_off <= ex_off && ex_off - ledit_off + ex_size <= mlen)
        trie = m + (ex_off - ledit_off);
    if (!trie) return;

    static FwExport exps[16384];
    uint32_t cnt = 0;
    char name[160] = {0};
    walk_trie(trie, ex_size, 0, name, 0, exps, &cnt, 16384, 0);
    for (uint32_t i = 0; i < cnt; i++) {
        uint64_t va = load_va + (exps[i].value - text_vmaddr);
        if (va >= load_va && va < load_va + 0x04000000ull)
            fw_sym_add(fw, exps[i].name, va, fi, dylib);
    }
    fw->items[fi].sym_count = cnt;
}

int ry_ipa_fw_scan(RyIpaFrameworks *fw, const uint8_t *ipa, uint64_t ipa_len,
                   uint64_t base_va) {
    if (!fw || !ipa || ipa_len < 64) return 0;
    memset(fw, 0, sizeof(*fw));
    fw->sym_mask = RY_IPA_FW_SYM_CAP - 1;
    fw->syms = (RyIpaFwSym *)calloc(RY_IPA_FW_SYM_CAP, sizeof(RyIpaFwSym));
    if (!fw->syms) return 0;

    RyZip *z = ry_zip_open(ipa, ipa_len);
    if (!z) return 0;
    uint32_t n = ry_zip_count(z);
    for (uint32_t i = 0; i < n && fw->count < RY_IPA_FW_MAX; i++) {
        const char *path = ry_zip_name(z, i);
        if (!path || !strstr(path, ".framework/")) continue;
        const char *bn = base_name(path);
        if (!bn || !*bn || strchr(bn, '/')) continue;
        /* Skip Info.plist, resources, code signature, and nib files. */
        if (has_suffix(bn, ".plist") || has_suffix(bn, ".nib") ||
            has_suffix(bn, ".strings") || has_suffix(bn, ".json") ||
            has_suffix(bn, ".dat") || has_suffix(bn, ".png") ||
            has_suffix(bn, ".car") || has_suffix(bn, ".xcassets") ||
            strcmp(bn, "CodeResources") == 0) continue;
        uint64_t usize = ry_zip_uncompressed_size(z, i);
        if (usize < 32 || usize > 128ull * 1024 * 1024) continue;
        uint8_t *buf = (uint8_t *)malloc((size_t)usize);
        if (!buf) continue;
        uint64_t got = 0;
        if (ry_zip_read(z, i, buf, usize, &got) != 0 || got < 32) {
            free(buf); continue;
        }
        uint64_t mlen = 0;
        const uint8_t *m = select_arm64(buf, got, &mlen);
        if (!m || rd32(m) != 0xfeedfacf) { free(buf); continue; }

        uint32_t fi = fw->count++;
        RyIpaFwItem *it = &fw->items[fi];
        snprintf(it->path, sizeof(it->path), "%s", path);
        snprintf(it->dylib, sizeof(it->dylib), "%s", bn);
        it->load_va = base_va + (uint64_t)fi * 0x04000000ull;
        it->macho_len = got;
        it->macho = buf;
        /* Copy the arm64 slice to the front of the buffer so ry_app_load can
         * consume it as a thin Mach-O. */
        if (m != buf) memmove(buf, m, (size_t)mlen);
        it->macho_len = mlen;
        collect_exports(fw, buf, mlen, it->load_va, fi, bn);
    }
    ry_zip_close(z);
    return (int)fw->count;
}

int ry_ipa_fw_resolve(const RyIpaFrameworks *fw, const char *name,
                      const char *dylib, uint64_t *va_out) {
    if (!fw || !fw->syms || !name || !*name) return 0;
    uint32_t mask = fw->sym_mask;
    uint32_t pos = hash_name(name) & mask;
    const char *want = dylib ? base_name(dylib) : NULL;
    size_t want_len = want ? strlen(want) : 0;
    int hit = 0;
    uint64_t best = 0;
    for (uint32_t step = 0; step <= mask; step++) {
        const RyIpaFwSym *s = &fw->syms[pos];
        if (s->va == 0) break;
        if (strcmp(s->name, name) == 0) {
            if (want && want_len >= 4 &&
                strncmp(s->dylib, want, want_len) == 0) {
                best = s->va; hit = 1; break;
            }
            if (!hit) { best = s->va; hit = 1; }
        }
        pos = (pos + 1) & mask;
    }
    if (hit && va_out) *va_out = best;
    return hit;
}

int ry_ipa_fw_load(const RyIpaFrameworks *fw, uint32_t index,
                   uint8_t *ram, uint64_t ram_size, RyAppLoad *app,
                   char *diag, size_t diag_cap) {
    if (!fw || index >= fw->count) return -1;
    const RyIpaFwItem *it = &fw->items[index];
    if (!it->macho) return -2;
    /* Reuse the main app's symbol_resolver and thunk allocator so thunk
     * indices stay unique across all images. */
    RyAppLoad sub;
    memcpy(&sub, app, sizeof(sub));
    sub.load_base = it->load_va;
    sub.entry = 0;
    sub.thunk_count = app->thunk_count;
    sub.dsc_resolved = 0;
    int rc = ry_app_load(it->macho, it->macho_len, ram, ram_size,
                         it->load_va, &sub, diag, diag_cap);
    app->thunk_count = sub.thunk_count;
    app->dsc_resolved += sub.dsc_resolved;
    return rc;
}

void ry_ipa_fw_free(RyIpaFrameworks *fw) {
    if (!fw) return;
    for (uint32_t i = 0; i < fw->count; i++) {
        free(fw->items[i].macho);
        fw->items[i].macho = NULL;
    }
    free(fw->syms);
    memset(fw, 0, sizeof(*fw));
}
