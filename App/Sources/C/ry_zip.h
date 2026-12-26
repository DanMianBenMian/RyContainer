#ifndef RY_ZIP_H
#define RY_ZIP_H

#include <stdint.h>

/* Minimal in-memory ZIP reader for IPA files. Self-contained raw-DEFLATE
 * decoder (no zlib dependency) so the exact same code runs in the host app
 * and in the Windows local regression harness. */
typedef struct RyZip RyZip;

RyZip *ry_zip_open(const uint8_t *data, uint64_t len);
void   ry_zip_close(RyZip *z);
uint32_t ry_zip_count(const RyZip *z);
const char *ry_zip_name(const RyZip *z, uint32_t index);
uint64_t ry_zip_uncompressed_size(const RyZip *z, uint32_t index);

/* Finds an entry whose name starts with `prefix` and ends with `suffix`.
 * Either may be NULL. Returns the entry index or -1 when not found. */
int ry_zip_find(const RyZip *z, const char *prefix, const char *suffix);

/* Decompresses one entry into `out`. Returns 0 on success, negative on error. */
int ry_zip_read(const RyZip *z, uint32_t index, uint8_t *out,
                uint64_t cap, uint64_t *out_len);

/* Raw DEFLATE decoder (also used by dyld compressed symbol tables). */
int ry_inflate_raw(const uint8_t *src, uint64_t src_len,
                   uint8_t *dst, uint64_t dst_cap, uint64_t *dst_len);

#endif
