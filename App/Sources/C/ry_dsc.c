/*
 * dyld_shared_cache_arm64e split-cache reader -- iOS 27b2 (24A5370h).
 *
 * Format facts verified against /e/b2_analysis/dsc_b2:
 *   header[0..15]  = "dyld_v1  arm64e\0"
 *   header[0x10]   = mappingOffset (u32)
 *   header[0x14]   = mappingCount  (u32)
 *   header[0x88]   = imagesTextOffset (u64)
 *   header[0x90]   = imagesTextCount  (u64)
 *   mapping[i]     = address(u64) size(u64) fileOffset(u64) maxProt(u32) initProt(u32)
 *   imagesText[i]  = uuid[16] loadAddress(u64) textSize(u32) pathFileOffset(u32)
 *   path strings are NUL-terminated at base-file absolute offsets.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "ry_dsc.h"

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

void ry_dsc_init(RyDsc *d, ry_dsc_read_fn read_file, void *ctx) {
    memset(d, 0, sizeof(*d));
    d->read_file = read_file;
    d->ctx = ctx;
    d->min_va = ~0ull;
}

int ry_dsc_add_file(RyDsc *d, const uint8_t *head, uint32_t head_len,
                    uint32_t *out_index) {
    if (!head || head_len < 0x100 || d->file_count >= RY_DSC_MAX_FILES) return 0;
    if (memcmp(head, "dyld_v1", 7) != 0) return 0;
    uint32_t mo = rd32(head + 0x10), mc = rd32(head + 0x14);
    if (mc == 0 || mc > 64 || (uint64_t)mo + (uint64_t)mc * 32u > head_len) return 0;

    uint32_t idx = d->file_count++;
    if (idx == 0) {
        d->base_images_text_off = rd64(head + 0x88);
        d->base_images_text_count = rd64(head + 0x90);
    }
    for (uint32_t i = 0; i < mc; i++) {
        if (d->map_count >= RY_DSC_MAX_MAPS) break;
        const uint8_t *m = head + mo + i * 32u;
        uint64_t va = rd64(m), size = rd64(m + 8), foff = rd64(m + 16);
        if (size == 0) continue;
        RyDscMap *dm = &d->maps[d->map_count++];
        dm->va = va; dm->size = size; dm->file_off = foff; dm->file_index = idx;
        if (va < d->min_va) d->min_va = va;
        if (va + size > d->max_va) d->max_va = va + size;
    }
    if (out_index) *out_index = idx;
    return 1;
}

int ry_dsc_finalize(RyDsc *d) {
    if (!d->read_file || d->base_images_text_count == 0 ||
        d->base_images_text_count >= RY_DSC_MAX_IMAGES) return 0;
    uint64_t off = d->base_images_text_off;
    uint64_t count = d->base_images_text_count;
    /* Read the image text table in chunks and resolve each path string from
     * the base file.  Each entry is 32 bytes: uuid[16], loadAddr(8),
     * textSize(4), pathOff(4). */
    uint8_t chunk[32 * 64];
    for (uint64_t base = 0; base < count; base += 64) {
        uint32_t n = (uint32_t)((count - base < 64) ? (count - base) : 64);
        uint32_t bytes = n * 32u;
        if (!d->read_file(d->ctx, 0, off + base * 32u, chunk, bytes)) return 0;
        for (uint32_t i = 0; i < n; i++) {
            const uint8_t *e = chunk + i * 32u;
            uint64_t load_addr = rd64(e + 16);
            uint32_t path_off = rd32(e + 28);
            RyDscImage *im = &d->images[d->image_count++];
            im->load_addr = load_addr;
            im->text_size = rd32(e + 24);
            /* Read path string byte-by-byte in 64-byte blocks. */
            uint32_t p = 0;
            for (;;) {
                uint8_t tmp[64];
                if (!d->read_file(d->ctx, 0, (uint64_t)path_off + p, tmp, 64)) break;
                for (uint32_t k = 0; k < 64; k++) {
                    if (p + k >= sizeof(im->path) - 1) { im->path[p + k] = 0; break; }
                    im->path[p + k] = (char)tmp[k];
                    if (tmp[k] == 0) { p = 0xFFFFFFFFu; break; }
                }
                if (p == 0xFFFFFFFFu) break;
                p += 64;
            }
            im->path[sizeof(im->path) - 1] = 0;
        }
    }
    return d->image_count > 0;
}

int ry_dsc_resolve(const RyDsc *d, uint64_t va,
                   uint32_t *file_index, uint64_t *file_off) {
    for (uint32_t i = 0; i < d->map_count; i++) {
        const RyDscMap *m = &d->maps[i];
        if (va >= m->va && va - m->va < m->size) {
            if (file_index) *file_index = m->file_index;
            if (file_off) *file_off = m->file_off + (va - m->va);
            return 1;
        }
    }
    return 0;
}

int ry_dsc_read(const RyDsc *d, uint64_t va, void *buf, uint32_t len) {
    uint8_t *out = (uint8_t *)buf;
    uint32_t done = 0;
    while (done < len) {
        uint32_t fi; uint64_t fo;
        if (!ry_dsc_resolve(d, va + done, &fi, &fo)) return 0;
        uint32_t chunk = len - done;
        /* Do not cross past the end of the current mapping. */
        for (uint32_t i = 0; i < d->map_count; i++) {
            const RyDscMap *m = &d->maps[i];
            if (va + done >= m->va && va + done - m->va < m->size) {
                uint64_t left = m->size - (va + done - m->va);
                if (chunk > left) chunk = (uint32_t)left;
                break;
            }
        }
        if (!d->read_file(d->ctx, fi, fo, out + done, chunk)) return 0;
        done += chunk;
    }
    return 1;
}

const RyDscImage *ry_dsc_find_image(const RyDsc *d, const char *suffix) {
    size_t n = strlen(suffix);
    for (uint32_t i = 0; i < d->image_count; i++) {
        size_t l = strlen(d->images[i].path);
        if (l >= n && strcmp(d->images[i].path + (l - n), suffix) == 0)
            return &d->images[i];
    }
    return NULL;
}

/* ---------------- symbol hash index ---------------- */

int ry_dsc_symbols_init(RyDsc *d, uint32_t cap) {
    if (cap < 1024) cap = 1024;
    /* keep load factor <= 0.5 */
    cap |= cap - 1;
    if (cap > RY_DSC_MAX_SYMS) cap = RY_DSC_MAX_SYMS;
    d->syms = (RyDscSym *)calloc(cap, sizeof(RyDscSym));
    if (!d->syms) return 0;
    d->sym_cap = cap;
    d->sym_count = 0;
    return 1;
}

void ry_dsc_symbols_free(RyDsc *d) {
    if (d->syms) { free(d->syms); d->syms = NULL; }
    d->sym_cap = 0; d->sym_count = 0;
}

int ry_dsc_symbol_add(RyDsc *d, const char *name, uint64_t va) {
    if (!d->syms || d->sym_cap == 0 || !name || !*name) return 0;
    if (strlen(name) >= RY_DSC_SYM_NAME) return 0;
    uint32_t mask = d->sym_cap - 1;
    uint32_t h = hash_name(name);
    uint32_t pos = h & mask;
    for (uint32_t step = 0; step < d->sym_cap; step++) {
        RyDscSym *s = &d->syms[pos];
        if (s->va == 0) {
            strcpy(s->name, name);
            s->va = va;
            s->hash = h;
            d->sym_count++;
            return 1;
        }
        if (s->hash == h && strcmp(s->name, name) == 0) return 1;
        pos = (pos + 1) & mask;
    }
    return 0;
}

/* ---------------- compact exported-symbol hash index ---------------- */

static uint64_t hash_name64(const char *s) {
    uint64_t h = 14695981039346656037ull;
    for (; *s; s++) { h ^= (uint8_t)*s; h *= 1099511628211ull; }
    return h;
}

int ry_dsc_load_exports(RyDsc *d, const uint8_t *buf, uint32_t len) {
    if (!d || !buf || len < 12 || memcmp(buf, "RYEH0001", 8) != 0) return 0;
    uint32_t count = rd32(buf + 8);
    if (count == 0 || (uint64_t)12 + (uint64_t)count * 12u != len) return 0;
    uint8_t *copy = (uint8_t *)malloc(len);
    if (!copy) return 0;
    memcpy(copy, buf, len);
    ry_dsc_exports_free(d);
    d->exports = copy;
    d->export_count = count;
    return 1;
}

void ry_dsc_exports_free(RyDsc *d) {
    if (!d) return;
    if (d->exports) { free(d->exports); d->exports = NULL; }
    d->export_count = 0;
}

static int ry_dsc_export_lookup(const RyDsc *d, const char *name, uint64_t *va_out) {
    if (!d->exports || d->export_count == 0 || !name || !*name) return 0;
    uint64_t h = hash_name64(name);
    uint32_t lo = 0, hi = d->export_count;
    const uint8_t *base = d->exports + 12;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        uint64_t mh = rd64(base + (uint64_t)mid * 12u);
        if (mh < h) lo = mid + 1;
        else hi = mid;
    }
    if (lo >= d->export_count || rd64(base + (uint64_t)lo * 12u) != h) return 0;
    uint32_t vq = rd32(base + (uint64_t)lo * 12u + 8);
    if (va_out) *va_out = 0x180000000ull + ((uint64_t)vq << 2);
    return 1;
}

int ry_dsc_symbol(const RyDsc *d, const char *name, uint64_t *va_out) {
    if (!d || !name) return 0;
    if (ry_dsc_export_lookup(d, name, va_out)) return 1;
    if (!d->syms || d->sym_cap == 0) return 0;
    uint32_t mask = d->sym_cap - 1;
    uint32_t pos = hash_name(name) & mask;
    for (uint32_t step = 0; step < d->sym_cap; step++) {
        const RyDscSym *s = &d->syms[pos];
        if (s->va == 0) return 0;
        if (strcmp(s->name, name) == 0) {
            if (va_out) *va_out = s->va;
            return 1;
        }
        pos = (pos + 1) & mask;
    }
    return 0;
}

/* nlist_64: n_strx(u32) n_type(u8) n_sect(u8) n_desc(u16) n_value(u64) */
int ry_dsc_load_nlists(RyDsc *d, const uint8_t *nlists, uint32_t nlist_count,
                       const uint8_t *strtab, uint32_t strtab_size) {
    if (!nlists || !strtab) return 0;
    for (uint32_t i = 0; i < nlist_count; i++) {
        const uint8_t *nl = nlists + (uint64_t)i * 16u;
        uint32_t strx = rd32(nl);
        uint8_t type = nl[4];
        uint64_t value = rd64(nl + 8);
        /* N_STAB = 0xe0, N_EXT = 0x01; only external defined symbols. */
        if ((type & 0xe0) != 0 || !(type & 0x01) || value == 0) continue;
        if (strx >= strtab_size) continue;
        uint32_t end = strx;
        while (end < strtab_size && strtab[end] != 0) {
            if (end - strx >= RY_DSC_SYM_NAME - 1) break;
            end++;
        }
        if (end == strx || end >= strtab_size) continue;
        char name[RY_DSC_SYM_NAME];
        uint32_t len = end - strx;
        memcpy(name, strtab + strx, len);
        name[len] = 0;
        ry_dsc_symbol_add(d, name, value);
    }
    return 1;
}
