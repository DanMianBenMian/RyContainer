/*
 * dyld_shared_cache_arm64e (iOS 27 split-cache) reader.
 *
 * The 27b2 cache is split into ~79 subcache files, each with its own
 * dyld_cache_header + mapping table.  All system frameworks (4620 images,
 * 5.23 GiB of VA 0x180000000..0x2d3bc0000) live in those mappings.
 *
 * The host supplies a random-access reader per subcache file so the same C
 * code works in the Windows local harness (CreateFile/ReadFile) and on iPad
 * (file-backed demand paging from Documents/DSC/).
 */
#ifndef RY_DSC_H
#define RY_DSC_H

#include <stdint.h>
#include <stddef.h>

#define RY_DSC_MAX_FILES   128u
#define RY_DSC_MAX_MAPS    2048u
#define RY_DSC_MAX_IMAGES  8192u
#define RY_DSC_MAX_SYMS    400000u
#define RY_DSC_SYM_NAME    128u

/* Return 1 on success, 0 on short read / error. */
typedef int (*ry_dsc_read_fn)(void *ctx, uint32_t file_index,
                              uint64_t offset, void *buf, uint32_t len);

typedef struct {
    uint64_t va;
    uint64_t size;
    uint64_t file_off;
    uint32_t file_index;
} RyDscMap;

typedef struct {
    char     path[256];
    uint64_t load_addr;
    uint32_t text_size;
} RyDscImage;

typedef struct {
    char     name[RY_DSC_SYM_NAME];
    uint64_t va;
    uint32_t hash;
} RyDscSym;

typedef struct {
    uint32_t file_count;
    uint32_t map_count;
    uint32_t image_count;
    uint32_t sym_count;
    uint32_t sym_cap;
    RyDscMap   maps[RY_DSC_MAX_MAPS];
    RyDscImage images[RY_DSC_MAX_IMAGES];
    RyDscSym  *syms;                 /* open-addressing hash table */
    uint8_t   *exports;              /* RYEH0001 sorted hash table */
    uint32_t   export_count;
    ry_dsc_read_fn read_file;
    void *ctx;
    uint64_t min_va, max_va;
    uint64_t base_images_text_off;
    uint64_t base_images_text_count;
} RyDsc;

/* Initialize an empty DSC index. */
void ry_dsc_init(RyDsc *d, ry_dsc_read_fn read_file, void *ctx);

/* Register one subcache file using its first >= 0x1000 bytes.
 * index 0 MUST be the base cache (dyld_shared_cache_arm64e). */
int ry_dsc_add_file(RyDsc *d, const uint8_t *head, uint32_t head_len,
                    uint32_t *out_index);

/* Parse base file imagesText list (4620 images) and compute VA bounds. */
int ry_dsc_finalize(RyDsc *d);

/* Resolve a guest VA to a subcache file + file offset. Returns 1 on hit. */
int ry_dsc_resolve(const RyDsc *d, uint64_t va,
                   uint32_t *file_index, uint64_t *file_off);

/* Read `len` bytes starting at guest VA (may span adjacent mappings). */
int ry_dsc_read(const RyDsc *d, uint64_t va, void *buf, uint32_t len);

/* Find an image by exact path suffix, e.g. "/usr/lib/libobjc.A.dylib". */
const RyDscImage *ry_dsc_find_image(const RyDsc *d, const char *suffix);

/* --- symbol index (built from the .symbols subcache nlist/strtab) --- */
int  ry_dsc_symbols_init(RyDsc *d, uint32_t cap);
int  ry_dsc_symbol_add(RyDsc *d, const char *name, uint64_t va);
int  ry_dsc_symbol(const RyDsc *d, const char *name, uint64_t *va_out);
void ry_dsc_symbols_free(RyDsc *d);

/* Populate the symbol index from a pair of flat buffers (nlist[] + strtab)
 * parsed out of the .symbols subcache. */
int ry_dsc_load_nlists(RyDsc *d, const uint8_t *nlists, uint32_t nlist_count,
                       const uint8_t *strtab, uint32_t strtab_size);

/* Compact exported-symbol hash index (built from all 4620 image export tries).
 * Format: "RYEH0001", u32 count, then count sorted entries of
 * (u64 fnv1a64(name), u32 ((va - 0x180000000) >> 2)).
 * Copies the buffer; caller may free its own copy afterwards. */
int  ry_dsc_load_exports(RyDsc *d, const uint8_t *buf, uint32_t len);
void ry_dsc_exports_free(RyDsc *d);

#endif
