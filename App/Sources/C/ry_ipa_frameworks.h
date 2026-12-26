#ifndef RY_IPA_FRAMEWORKS_H
#define RY_IPA_FRAMEWORKS_H

#include <stdint.h>
#include <stddef.h>
#include "ry_app_loader.h"

#define RY_IPA_FW_MAX      64u
#define RY_IPA_FW_SYM_CAP  65536u

typedef struct {
    char     path[256];       /* ZIP entry path */
    char     dylib[192];      /* install name / @rpath basename */
    uint8_t *macho;           /* extracted arm64 Mach-O slice (malloc'd) */
    uint64_t macho_len;
    uint64_t load_va;         /* assigned guest VA */
    uint32_t sym_count;
} RyIpaFwItem;

typedef struct {
    char     name[160];
    char     dylib[96];
    uint64_t va;
    uint32_t fw_index;
} RyIpaFwSym;

typedef struct {
    uint32_t count;
    uint32_t sym_mask;
    RyIpaFwItem items[RY_IPA_FW_MAX];
    RyIpaFwSym *syms;
    uint32_t sym_count;
} RyIpaFrameworks;

/* Scan an IPA for embedded framework Mach-O binaries, extract the arm64
 * slice, and build their exported-symbol index at sequential guest VAs
 * starting at base_va. Call ry_ipa_fw_free() before reusing. */
int ry_ipa_fw_scan(RyIpaFrameworks *fw, const uint8_t *ipa, uint64_t ipa_len,
                   uint64_t base_va);

/* Resolve an imported symbol against embedded framework exports.
 * Returns 1 and sets *va_out on hit; prefers a symbol from `dylib` when given. */
int ry_ipa_fw_resolve(const RyIpaFrameworks *fw, const char *name,
                      const char *dylib, uint64_t *va_out);

/* Load and chained-fixup one framework Mach-O into guest RAM. */
int ry_ipa_fw_load(const RyIpaFrameworks *fw, uint32_t index,
                   uint8_t *ram, uint64_t ram_size, RyAppLoad *app,
                   char *diag, size_t diag_cap);

void ry_ipa_fw_free(RyIpaFrameworks *fw);

#endif
