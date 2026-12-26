/*
 * Minimal host-side Mach-O loader for imported IPA executables.
 *
 * This is the EL0 counterpart of ry_macho.c (which loads the EL1 kernelcache).
 * It extracts Payload/<name>.app/<CFBundleExecutable> from the IPA, selects the
 * arm64 slice of a thin or fat Mach-O, maps its segments into guest RAM,
 * applies dyld chained fixups, and prepares an EL0 stack and entry point.
 *
 * External dylib dependencies are recorded so that when dyld/libSystem is not
 * yet provided by the minimal host, the diagnostic names the exact missing
 * libraries instead of silently failing.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ry_app_loader.h"
#include "ry_zip.h"

/* Mach-O magic constants. On a little-endian host, the on-disk big-endian
 * fat header `ca fe ba be` reads as 0xbebafeca (FAT_CIGAM), and `ca fe ba bf`
 * reads as 0xbfbafeca (FAT_CIGAM_64). */
#define FAT_MAGIC      0xcafebabeu
#define FAT_MAGIC_64   0xcafebabfu
#define FAT_CIGAM      0xbebafecau
#define FAT_CIGAM_64   0xbfbafecau
#define MH_MAGIC_64    0xfeedfacfu
#define MH_CIGAM_64    0xcffaedfeu
#define CPU_TYPE_ARM64 0x0100000cu

#define MH_EXECUTE                  2u
#define LC_REQ_DYLD                 0x80000000u
#define LC_SEGMENT_64               0x19u
#define LC_MAIN                     (0x28u | LC_REQ_DYLD)
#define LC_ENCRYPTION_INFO_64       0x22u
#define LC_LOAD_DYLIB               0xcu
#define LC_LOAD_WEAK_DYLIB          (0x18u | LC_REQ_DYLD)
#define LC_REEXPORT_DYLIB           (0x1fu | LC_REQ_DYLD)
#define LC_LOAD_UPWARD_DYLIB        (0x23u | LC_REQ_DYLD)
#define LC_DYLD_CHAINED_FIXUPS      (0x34u | LC_REQ_DYLD)

#define RY_APP_MAX_FILE 1024ull * 1024 * 1024

typedef struct {
    uint32_t magic, cputype, cpusubtype, filetype;
    uint32_t ncmds, sizeofcmds, flags, reserved;
} MachHeader64;

typedef struct {
    uint32_t cmd, cmdsize;
    char segname[16];
    uint64_t vmaddr, vmsize, fileoff, filesize;
    uint32_t maxprot, initprot, nsects, flags;
} SegmentCommand64;

typedef struct {
    uint32_t cputype, cpusubtype, offset, size, align;
} FatArch;
typedef struct {
    uint32_t cputype, cpusubtype;
    uint64_t offset, size;
    uint32_t align, reserved;
} FatArch64;

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t rd64(const uint8_t *p) {
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}
static uint32_t rd32be(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
         | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}
static uint64_t rd64be(const uint8_t *p) {
    return ((uint64_t)rd32be(p) << 32) | (uint64_t)rd32be(p + 4);
}
static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}
static void wr64(uint8_t *p, uint64_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
    p[4] = (uint8_t)(v >> 32); p[5] = (uint8_t)(v >> 40);
    p[6] = (uint8_t)(v >> 48); p[7] = (uint8_t)(v >> 56);
}

static void set_diag(char *diag, size_t cap, const char *s) {
    if (!diag || !cap || !s) return;
    size_t n = strlen(s);
    if (n >= cap) n = cap - 1;
    memcpy(diag, s, n);
    diag[n] = 0;
}

/* Select the arm64 slice from a thin or fat (32/64-bit) Mach-O. */
static uint64_t select_macho(const uint8_t *data, uint64_t len,
                             uint64_t *size_out, int *is_fat) {
    *is_fat = 0;
    if (len < 8) return (uint64_t)-1;
    uint32_t m = rd32(data);
    if (m == MH_MAGIC_64) {
        if (len < sizeof(MachHeader64)) return (uint64_t)-1;
        if ((int32_t)rd32(data + 4) != CPU_TYPE_ARM64) return (uint64_t)-1;
        *size_out = len;
        return 0;
    }
    int is64 = (m == FAT_MAGIC_64 || m == FAT_CIGAM_64);
    if (m != FAT_MAGIC && m != FAT_MAGIC_64 && m != FAT_CIGAM && m != FAT_CIGAM_64)
        return (uint64_t)-1;
    *is_fat = 1;
    uint32_t n = rd32be(data + 4);
    uint64_t arch_sz = is64 ? sizeof(FatArch64) : sizeof(FatArch);
    if (n == 0 || n > 16 || 8 + (uint64_t)n * arch_sz > len) return (uint64_t)-1;
    uint64_t fallback = 0, fallback_size = 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *p = data + 8 + i * arch_sz;
        uint32_t cputype = rd32be(p), cpusubtype = rd32be(p + 4);
        uint64_t off, sz;
        if (is64) {
            off = rd64be(p + 8);
            sz = rd64be(p + 16);
        } else {
            off = rd32be(p + 8);
            sz = rd32be(p + 12);
        }
        if (off + sz > len || sz < sizeof(MachHeader64) || off + sizeof(MachHeader64) > len) continue;
        uint32_t sm = rd32(data + off);
        if (sm != MH_MAGIC_64) continue;
        if ((int32_t)rd32(data + off + 4) != CPU_TYPE_ARM64) continue;
        if ((int32_t)cputype == CPU_TYPE_ARM64) {
            /* Prefer plain arm64 (subtype 0) over arm64e when both exist. */
            if ((cpusubtype & 0xff) == 0) {
                *size_out = sz;
                return off;
            }
            if (!fallback) { fallback = off; fallback_size = sz; }
        }
    }
    if (fallback) { *size_out = fallback_size; return fallback; }
    return (uint64_t)-1;
}

static int is_dylib_cmd(uint32_t c) {
    return c == LC_LOAD_DYLIB || c == LC_LOAD_WEAK_DYLIB ||
           c == LC_REEXPORT_DYLIB || c == LC_LOAD_UPWARD_DYLIB;
}

/* Scans load commands common to inspect and load. */
static int scan_macho(const uint8_t *macho, uint64_t len, RyAppInfo *info,
                      uint64_t *fixoff_out, uint64_t *fixsize_out,
                      SegmentCommand64 *segs, int max_segs, int *seg_count_out) {
    if (len < sizeof(MachHeader64)) return -1;
    const MachHeader64 *mh = (const MachHeader64 *)macho;
    if (mh->magic != MH_MAGIC_64 && mh->magic != MH_CIGAM_64) return -2;
    info->cpu_type = (int)mh->cputype;
    info->cpu_subtype = (int)mh->cpusubtype;
    info->filetype = (int)mh->filetype;
    info->macho_size = len;
    info->valid = 1;
    int seg_count = 0;

    uint64_t off = sizeof(MachHeader64);
    for (uint32_t i = 0; i < mh->ncmds && off + 8 <= len; i++) {
        const uint8_t *cmd = macho + off;
        uint32_t c = rd32(cmd), cs = rd32(cmd + 4);
        if (cs < 8 || off + cs > len) break;
        if (c == LC_SEGMENT_64 && cs >= sizeof(SegmentCommand64)) {
            SegmentCommand64 sg;
            memcpy(&sg, cmd, sizeof(sg));
            if (seg_count < max_segs) segs[seg_count] = sg;
            seg_count++;
            if (strcmp(sg.segname, "__TEXT") == 0) {
                info->text_vmaddr = sg.vmaddr;
                info->text_size = sg.vmsize;
            } else if (strcmp(sg.segname, "__DATA") == 0) {
                info->data_size = sg.vmsize;
            }
        } else if (c == LC_MAIN && cs >= 24) {
            info->entryoff = rd64(cmd + 8);
        } else if (c == LC_ENCRYPTION_INFO_64 && cs >= 24) {
            info->encrypted = (int)rd32(cmd + 20);
        } else if (is_dylib_cmd(c) && cs >= 24) {
            uint32_t noff = rd32(cmd + 8);
            if (noff < cs && info->dylib_count < RY_APP_MAX_DYLIBS) {
                const char *name = (const char *)(cmd + noff);
                size_t avail = cs - noff;
                size_t n = 0;
                while (n + 1 < avail && n + 1 < sizeof(info->dylibs[0]) && name[n]) n++;
                memcpy(info->dylibs[info->dylib_count], name, n);
                info->dylibs[info->dylib_count][n] = 0;
                info->dylib_count++;
            }
        } else if (c == LC_DYLD_CHAINED_FIXUPS && cs >= 16) {
            info->has_chained_fixups = 1;
            *fixoff_out = rd32(cmd + 8);
            *fixsize_out = rd32(cmd + 12);
        }
        off += cs;
    }
    info->segments = seg_count;
    *seg_count_out = seg_count;
    return 0;
}

/* Locate the segment owning a file offset (for chained fixup target VAs). */
static const SegmentCommand64 *seg_for_fileoff(const SegmentCommand64 *segs, int n,
                                               uint64_t fo) {
    for (int i = 0; i < n; i++) {
        if (fo >= segs[i].fileoff && fo < segs[i].fileoff + segs[i].filesize)
            return &segs[i];
    }
    return NULL;
}

/* ---------------- dyld chained-fixups import table ---------------- */

typedef struct {
    const uint8_t *fx;          /* LC_DYLD_CHAINED_FIXUPS payload */
    uint64_t fx_size;
    uint32_t imports_offset;
    uint32_t imports_count;
    uint32_t imports_format;
    uint32_t symbols_offset;
    uint32_t symbols_format;
    uint8_t *sym_owned;         /* decompressed symbol pool, if any */
    const uint8_t *symbols;
    uint64_t symbols_len;
    char dylibs[RY_APP_MAX_DYLIBS][192];
    int dylib_count;
} DyldImports;

static void dyld_imports_free(DyldImports *imp) {
    if (imp->sym_owned) { free(imp->sym_owned); imp->sym_owned = NULL; }
}

static int dyld_imports_init(DyldImports *imp, const uint8_t *macho, uint64_t len,
                             uint64_t fixoff, uint64_t fixsize, const RyAppInfo *info) {
    memset(imp, 0, sizeof(*imp));
    if (fixoff + 28 > len || fixsize < 28 || fixoff + fixsize > len) return -1;
    imp->fx = macho + fixoff;
    imp->fx_size = fixsize;
    imp->imports_offset = rd32(imp->fx + 8);
    imp->symbols_offset = rd32(imp->fx + 12);
    imp->imports_count  = rd32(imp->fx + 16);
    imp->imports_format = rd32(imp->fx + 20);
    imp->symbols_format = rd32(imp->fx + 24);
    if (imp->symbols_offset > fixsize || imp->imports_offset > fixsize) return -2;
    imp->symbols_len = fixsize - imp->symbols_offset;
    imp->symbols = imp->fx + imp->symbols_offset;
    if (imp->symbols_format == 1 && imp->symbols_len > 8) {
        /* zlib stream: 2-byte header + raw deflate + 4-byte adler32. */
        uint64_t cap = (uint64_t)imp->imports_count * 96 + 65536;
        if (cap > 128ull * 1024 * 1024) cap = 128ull * 1024 * 1024;
        uint8_t *buf = (uint8_t *)calloc(1, (size_t)cap);
        uint64_t got = 0;
        if (buf && ry_inflate_raw(imp->symbols + 2, imp->symbols_len - 6,
                                  buf, cap, &got) == 0) {
            imp->sym_owned = buf;
            imp->symbols = buf;
            imp->symbols_len = got;
        } else {
            free(buf);
        }
    }
    if (info) {
        imp->dylib_count = info->dylib_count;
        memcpy(imp->dylibs, info->dylibs, sizeof(imp->dylibs));
    }
    return 0;
}

static int dyld_import_resolve(const DyldImports *imp, uint32_t ordinal,
                               char *name_out, size_t name_cap,
                               char *dylib_out, size_t dylib_cap,
                               int32_t *addend_out, int *weak_out) {
    if (name_out && name_cap) name_out[0] = 0;
    if (dylib_out && dylib_cap) dylib_out[0] = 0;
    if (addend_out) *addend_out = 0;
    if (weak_out) *weak_out = 0;
    if (!imp || !imp->fx || ordinal >= imp->imports_count) return -1;

    uint32_t lib = 0, noff = 0;
    int32_t addend = 0;
    int weak = 0;
    const uint8_t *ent = imp->fx + imp->imports_offset;
    switch (imp->imports_format) {
    case 1: {                       /* DYLD_CHAINED_IMPORT */
        uint32_t w = rd32(ent + (uint64_t)ordinal * 4);
        lib = w & 0xffu; weak = (int)((w >> 8) & 1u); noff = w >> 9;
        break;
    }
    case 2: {                       /* DYLD_CHAINED_IMPORT_ADDEND */
        const uint8_t *p = ent + (uint64_t)ordinal * 8;
        uint32_t w = rd32(p);
        lib = w & 0xffu; weak = (int)((w >> 8) & 1u); noff = w >> 9;
        addend = (int32_t)rd32(p + 4);
        break;
    }
    case 3: {                       /* DYLD_CHAINED_IMPORT_ADDEND64 */
        const uint8_t *p = ent + (uint64_t)ordinal * 16;
        uint64_t w = rd64(p);
        lib = (uint32_t)(w & 0xffffu);
        weak = (int)((w >> 16) & 1u);
        noff = (uint32_t)(w >> 32);
        addend = (int32_t)rd32(p + 8);
        break;
    }
    default:
        return -2;
    }
    if (noff >= imp->symbols_len) return -3;
    if (name_out && name_cap) {
        size_t n = 0;
        while (n + 1 < name_cap && noff + n < imp->symbols_len &&
               imp->symbols[noff + n] && imp->symbols[noff + n] >= 0x20) {
            name_out[n] = (char)imp->symbols[noff + n];
            n++;
        }
        name_out[n] = 0;
    }
    int lib_ordinal = (lib > 0xf0u) ? (int)(int8_t)lib : (int)lib;
    if (dylib_out && dylib_cap && lib_ordinal >= 1 && lib_ordinal <= imp->dylib_count)
        snprintf(dylib_out, dylib_cap, "%s", imp->dylibs[lib_ordinal - 1]);
    if (addend_out) *addend_out = addend;
    if (weak_out) *weak_out = weak;
    return 0;
}

int ry_app_import_symbol(const uint8_t *macho, uint64_t len, uint32_t ordinal,
                         char *name_out, size_t name_cap,
                         char *dylib_out, size_t dylib_cap,
                         int32_t *addend_out) {
    if (!macho || len < sizeof(MachHeader64)) return -1;
    uint64_t size = 0; int is_fat = 0;
    uint64_t off = select_macho(macho, len, &size, &is_fat);
    if (off == (uint64_t)-1) return -2;
    const uint8_t *slice = macho + off;
    SegmentCommand64 segs[64]; int sc = 0;
    RyAppInfo info; memset(&info, 0, sizeof(info));
    uint64_t fixoff = 0, fixsize = 0;
    if (scan_macho(slice, size, &info, &fixoff, &fixsize, segs, 64, &sc)) return -3;
    DyldImports imp;
    if (dyld_imports_init(&imp, slice, size, fixoff, fixsize, &info)) return -4;
    int rc = dyld_import_resolve(&imp, ordinal, name_out, name_cap,
                                 dylib_out, dylib_cap, addend_out, NULL);
    dyld_imports_free(&imp);
    return rc;
}

/* Applies dyld chained fixups using Apple's bit layouts (fixup-chains.h):
 *
 *   DYLD_CHAINED_PTR_64 (2) / _64_OFFSET (6), stride 4:
 *     rebase: target:36 | high8:8 | reserved:7 | next:12 | bind:1
 *     bind:   ordinal:24 | addend:8 | reserved:19 | next:12 | bind:1
 *   DYLD_CHAINED_PTR_ARM64E (1) / _USERLAND (9) / _USERLAND24 (12), stride 8:
 *     plain rebase: target:43 | high8:8 | next:11 | bind:0 | auth:0
 *     auth  rebase: target:32 | diversity:16 | addrDiv:1 | key:2 | next:11 | bind:0 | auth:1
 *     bind / auth bind: ordinal:16(24) | ... | next:11 | bind:1 | auth:0/1
 *
 * Only bind pointers (plain or authenticated) are left untouched and counted
 * so the caller can report how many dyld symbols remain unresolved.  Both
 * plain and authenticated rebases MUST be written back to guest RAM. */
static const SegmentCommand64 *seg_for_runtime_offset(const SegmentCommand64 *segs, int n,
                                                      uint64_t text_vmaddr, uint64_t roff) {
    for (int i = 0; i < n; i++) {
        uint64_t vmoff = segs[i].vmaddr - text_vmaddr;
        if (roff >= vmoff && roff < vmoff + segs[i].filesize) return &segs[i];
    }
    return seg_for_fileoff(segs, n, roff);
}

/* Returns a stable synthetic guest VA for an imported symbol, assigning a new
 * thunk entry on first sight.  Thunks are dispatched by the interpreter. */
static uint64_t bind_thunk_for(DyldImports *imp, RyAppLoad *load, uint32_t ordinal,
                               uint64_t slot_va) {
    if (!load || !load->thunks || !load->thunk_cap) return 0;
    char name[160], dylib[192]; int32_t addend = 0; int weak = 0;
    if (dyld_import_resolve(imp, ordinal, name, sizeof(name), dylib, sizeof(dylib),
                            &addend, &weak) != 0) {
        snprintf(name, sizeof(name), "ordinal_%u", ordinal);
    }
    /* Direct resolution against the dyld_shared_cache export index: returns
     * the real guest VA of the system implementation, so the interpreter
     * executes native libSystem/Foundation/UIKit code instead of a stub. */
    if (load->symbol_resolver) {
        char sym[160];
        snprintf(sym, sizeof(sym), "%s", name);
        uint64_t real = load->symbol_resolver(load->symbol_resolver_ctx,
                                              sym, dylib, addend);
        if (!real && sym[0] == '_')
            real = load->symbol_resolver(load->symbol_resolver_ctx,
                                         sym + 1, dylib, addend);
        if (real) {
            load->dsc_resolved++;
            return real + (uint64_t)addend;
        }
    }
    for (uint32_t i = 0; i < load->thunk_count; i++) {
        RyDyldThunk *t = &load->thunks[i];
        if (t->lib_ordinal == (int32_t)ordinal && strcmp(t->name, name) == 0)
            return RY_THUNK_BASE + (uint64_t)i * RY_THUNK_STRIDE;
    }
    if (load->thunk_count >= load->thunk_cap) return 0;
    uint32_t idx = load->thunk_count++;
    RyDyldThunk *t = &load->thunks[idx];
    memset(t, 0, sizeof(*t));
    snprintf(t->name, sizeof(t->name), "%s", name);
    t->lib_ordinal = (int32_t)ordinal;
    t->addend = addend;
    t->used = 1;
    if (idx == 0) {
        snprintf(load->first_symbol, sizeof(load->first_symbol), "%s", name);
        load->first_lib_ordinal = (int32_t)ordinal;
        load->first_bind_va = slot_va;
    }
    return RY_THUNK_BASE + (uint64_t)idx * RY_THUNK_STRIDE;
}

static void apply_app_fixups(const uint8_t *data, uint64_t len,
                             const SegmentCommand64 *segs, int seg_count,
                             uint64_t fixoff, uint64_t fixsize,
                             uint64_t slide, uint64_t load_base,
                             uint8_t *ram, uint64_t ram_size, RyAppInfo *info,
                             DyldImports *imp, RyAppLoad *load) {
    if (!fixoff || fixoff + 28 > len || fixoff + fixsize > len) return;
    const uint8_t *fx = data + fixoff;
    if (rd32(fx) != 0) return;               /* fixups_version */
    uint32_t starts_off = rd32(fx + 4);
    if (starts_off + 4 > fixsize || starts_off + 4 > len) return;
    const uint8_t *starts = fx + starts_off;
    uint32_t seg_n = rd32(starts);
    if (seg_n > 64 || starts_off + 4 + 4 * (uint64_t)seg_n > fixsize) return;

    for (uint32_t s = 0; s < seg_n; s++) {
        uint32_t sio = rd32(starts + 4 + 4 * s);
        if (!sio || starts_off + sio + 22 > fixsize) continue;
        const uint8_t *seg = starts + sio;
        uint16_t page_size = rd16(seg + 4);
        uint16_t fmt = rd16(seg + 6);
        uint64_t seg_off = rd64(seg + 8);
        uint16_t page_count = rd16(seg + 20);
        if (!page_size || page_count > 4096 ||
            starts_off + sio + 22 + 2 * (uint64_t)page_count > fixsize) continue;
        if (fmt != 1 && fmt != 2 && fmt != 6 && fmt != 9 && fmt != 12) {
            info->chained_unsupported += page_count;
            continue;
        }
        int arm64e = (fmt == 1 || fmt == 9 || fmt == 12);
        uint32_t stride = arm64e ? 8 : 4;
        const SegmentCommand64 *owner = seg_for_runtime_offset(segs, seg_count,
                                                              info->text_vmaddr, seg_off);
        uint64_t seg_fileoff = owner ? (owner->fileoff + (seg_off - (owner->vmaddr - info->text_vmaddr)))
                                     : seg_off;

        for (uint32_t p = 0; p < page_count; p++) {
            uint16_t pstart = rd16(seg + 22 + 2 * p);
            if (pstart == 0xffff || (pstart & 0x8000)) continue;
            uint64_t fo = seg_fileoff + (uint64_t)p * page_size + pstart;
            for (uint32_t guard = 0; guard < 65536; guard++) {
                if (fo + 8 > len) break;
                uint64_t w = rd64(data + fo);
                uint64_t next = 0, guest = 0;
                int is_bind = 0, is_auth = 0;
                if (arm64e) {
                    /* fixup-chains.h: auth=63, bind=62, next=51..61 (11 bits) */
                    is_auth = (int)((w >> 63) & 1u);
                    is_bind = (int)((w >> 62) & 1u);
                    next = (w >> 51) & 0x7ffu;
                    if (!is_auth && !is_bind) {
                        uint64_t target = (w & 0x7ffffffffffull) |
                                          (((w >> 43) & 0xffull) << 56);
                        guest = (fmt == 1) ? (load_base + (target - info->text_vmaddr))
                                           : (load_base + target);
                    } else if (is_auth && !is_bind) {
                        /* dyld_chained_ptr_arm64e_auth_rebase.target is a
                         * 32-bit runtimeOffset from the image base. */
                        guest = load_base + (w & 0xffffffffull);
                    }
                } else {
                    /* DYLD_CHAINED_PTR_64 / _64_OFFSET */
                    is_bind = (int)(w >> 63);
                    next = (w >> 51) & 0xfffu;
                    if (!is_bind) {
                        uint64_t target = (w & 0xfffffffffull) |
                                          (((w >> 36) & 0xffull) << 56);
                        guest = (fmt == 6) ? (load_base + target)
                                           : (load_base + (target - info->text_vmaddr));
                    }
                }
                info->chained_pointers++;
                uint64_t va = owner ? (owner->vmaddr + (fo - owner->fileoff) + slide)
                                    : (load_base + fo);
                if (is_bind) {
                    info->chained_binds++;
                    uint32_t ordinal;
                    if (arm64e)
                        ordinal = (uint32_t)(w & ((fmt == 12) ? 0xffffffu : 0xffffu));
                    else
                        ordinal = (uint32_t)(w & 0xffffffu);
                    guest = bind_thunk_for(imp, load, ordinal, va);
                    if (guest && va + 8 <= ram_size) {
                        memcpy(ram + va, &guest, 8);
                    }
                } else {
                    /* Both plain rebase and auth rebase are local pointers.
                     * Guest EL0 addresses are identity-mapped into flat RAM
                     * while the minimal host's MMU is off. */
                    if (va + 8 <= ram_size) {
                        memcpy(ram + va, &guest, 8);
                    }
                }
                if (!next) break;
                fo += next * stride;
            }
        }
    }
}

int ry_app_inspect(const uint8_t *macho, uint64_t len, RyAppInfo *out) {
    if (!macho || !out) return -1;
    memset(out, 0, sizeof(*out));
    uint64_t size = 0;
    int is_fat = 0;
    uint64_t off = select_macho(macho, len, &size, &is_fat);
    if (off == (uint64_t)-1) return -2;
    out->is_fat = is_fat;
    const uint8_t *slice = macho + off;
    SegmentCommand64 segs[64];
    int seg_count = 0;
    uint64_t fixoff = 0, fixsize = 0;
    int rc = scan_macho(slice, size, out, &fixoff, &fixsize, segs, 64, &seg_count);
    if (rc) return rc;
    /* Count chained fixup entries in inspect mode as well. */
    if (out->has_chained_fixups) {
        uint8_t *scratch = (uint8_t *)calloc(1, 1024 * 1024);
        RyAppInfo tmp = *out;
        if (scratch) {
            apply_app_fixups(slice, size, segs, seg_count, fixoff, fixsize,
                             0, 0, scratch, 1024 * 1024, &tmp, NULL, NULL);
            out->chained_pointers = tmp.chained_pointers;
            out->chained_binds = tmp.chained_binds;
            out->chained_unsupported = tmp.chained_unsupported;
            free(scratch);
        }
        /* Read the pointer_format from the first segment for diagnostics. */
        if (fixoff + 28 <= size) {
            uint32_t so = rd32(slice + fixoff + 4);
            if (fixoff + so + 4 <= size) {
                uint32_t sn = rd32(slice + fixoff + so);
                if (sn >= 1 && fixoff + so + 4 + 4 <= size) {
                    uint32_t sio = rd32(slice + fixoff + so + 4);
                    if (fixoff + so + sio + 8 <= size)
                        out->chained_format = rd16(slice + fixoff + so + sio + 6);
                }
            }
        }
    }
    return 0;
}

int ry_app_load(const uint8_t *macho, uint64_t len, uint8_t *ram, uint64_t ram_size,
                uint64_t load_base, RyAppLoad *out, char *diag, size_t diag_cap) {
    if (!macho || !ram || !out) return -1;
    RyDyldThunk *thunks = out->thunks;
    uint32_t thunk_cap = out->thunk_cap;
    uint64_t (*resolver)(void *, const char *, const char *, int32_t) = out->symbol_resolver;
    void *resolver_ctx = out->symbol_resolver_ctx;
    uint64_t want_stack = out->requested_stack_top;
    memset(out, 0, sizeof(*out));
    out->requested_stack_top = want_stack;
    out->thunks = thunks;
    out->thunk_cap = thunk_cap;
    out->symbol_resolver = resolver;
    out->symbol_resolver_ctx = resolver_ctx;
    uint64_t size = 0;
    int is_fat = 0;
    uint64_t off = select_macho(macho, len, &size, &is_fat);
    if (off == (uint64_t)-1) { set_diag(diag, diag_cap, "未找到 arm64 Mach-O slice"); return -2; }
    const uint8_t *slice = macho + off;

    RyAppInfo info;
    memset(&info, 0, sizeof(info));
    SegmentCommand64 segs[64];
    int seg_count = 0;
    uint64_t fixoff = 0, fixsize = 0;
    int rc = scan_macho(slice, size, &info, &fixoff, &fixsize, segs, 64, &seg_count);
    if (rc) { set_diag(diag, diag_cap, "Mach-O 头解析失败"); return -3; }
    if (info.filetype != MH_EXECUTE) {
        set_diag(diag, diag_cap, "Mach-O 不是 MH_EXECUTE");
        return -4;
    }
    if (info.encrypted) {
        set_diag(diag, diag_cap, "IPA 的 Mach-O 受 FairPlay 加密（cryptid!=0），需要设备 FairPlay key 解密");
        return -5;
    }

    uint64_t slide = load_base - info.text_vmaddr;
    int copied = 0;
    for (int i = 0; i < seg_count; i++) {
        const SegmentCommand64 *sg = &segs[i];
        if (!sg->filesize) continue;
        uint64_t dst = sg->vmaddr + slide;
        if (dst >= ram_size || sg->fileoff + sg->filesize > size) continue;
        uint64_t n = sg->filesize;
        if (dst + n > ram_size) n = ram_size - dst;
        memcpy(ram + dst, slice + sg->fileoff, (size_t)n);
        /* Zero the bss tail of this segment. */
        if (sg->vmsize > sg->filesize) {
            uint64_t bss = sg->vmsize - sg->filesize;
            uint64_t bd = dst + sg->filesize;
            if (bd < ram_size) {
                if (bd + bss > ram_size) bss = ram_size - bd;
                memset(ram + bd, 0, (size_t)bss);
            }
        }
        copied++;
    }
    if (!copied) { set_diag(diag, diag_cap, "没有可用的 LC_SEGMENT_64 段"); return -6; }

    DyldImports imp;
    int imp_ok = (info.has_chained_fixups &&
                  dyld_imports_init(&imp, slice, size, fixoff, fixsize, &info) == 0);
    if (info.has_chained_fixups)
        apply_app_fixups(slice, size, segs, seg_count, fixoff, fixsize,
                         slide, load_base, ram, ram_size, &info,
                         imp_ok ? &imp : NULL, out);
    if (imp_ok) {
        out->imports_count = imp.imports_count;
        out->imports_format = imp.imports_format;
        out->symbols_format = imp.symbols_format;
        dyld_imports_free(&imp);
    }

    /* Minimal EL0 stack: argc=1, argv={"app", NULL}, envp={NULL}. */
    uint64_t stack_top = want_stack ? want_stack : 0x50000000ull;
    if (stack_top > ram_size) stack_top = ram_size;
    uint64_t stack_base = stack_top > (1ull << 20) ? stack_top - (1ull << 20) : 0;
    memset(ram + stack_base, 0, (size_t)(stack_top - stack_base));
    uint64_t sp = stack_top - 64;
    uint64_t argv0 = sp - 128;
    memcpy(ram + argv0, "app", 4);
    wr64(ram + sp + 0, 1);             /* argc */
    wr64(ram + sp + 8, argv0);         /* argv[0] */
    wr64(ram + sp + 16, 0);            /* argv[1] = NULL */
    wr64(ram + sp + 24, 0);            /* envp[0] = NULL */

    out->load_base = load_base;
    out->entry = load_base + info.entryoff;
    out->stack_top = sp;
    out->text_size = info.text_size;
    out->data_size = info.data_size;
    out->segments = copied;
    out->fixups = (int)info.chained_pointers;
    out->unsupported_fixups = (int)info.chained_unsupported;

    if (diag && diag_cap) {
        snprintf(diag, diag_cap,
                 "MH_EXECUTE arm64%s segs=%d entry=0x%llx fixups=%u(bind=%u,unsup=%u) dylibs=%d imports=%u thunks=%u first=%s",
                 is_fat ? " (fat)" : "", copied,
                 (unsigned long long)out->entry,
                 info.chained_pointers, info.chained_binds,
                 info.chained_unsupported, info.dylib_count,
                 out->imports_count, out->thunk_count,
                 out->first_symbol[0] ? out->first_symbol : "-");
    }
    return 0;
}

/* ---------------- minimal bplist00 reader ----------------
 * Real IPAs produced by Xcode almost always ship a binary Info.plist
 * ("bplist00"), not XML. This reader resolves top-level and nested string
 * values so CFBundleExecutable / CFBundleDisplayName work without Foundation. */
typedef struct {
    const uint8_t *data;
    uint64_t len;
    uint32_t offsz, refsz;
    uint64_t count, offtab;
} BPlist;

static uint64_t bp_be(const uint8_t *p, unsigned n) {
    uint64_t v = 0;
    for (unsigned i = 0; i < n && i < 8; i++) v = (v << 8) | p[i];
    return v;
}

static int bp_open(BPlist *b, const uint8_t *data, uint64_t len) {
    memset(b, 0, sizeof(*b));
    if (!data || len < 40 || memcmp(data, "bplist00", 8) != 0) return -1;
    const uint8_t *tr = data + len - 32;
    b->offsz = tr[6]; b->refsz = tr[7];
    b->count = bp_be(tr + 8, 8);
    b->offtab = bp_be(tr + 24, 8);
    b->data = data; b->len = len;
    if (b->offsz == 0 || b->offsz > 8 || b->refsz == 0 || b->refsz > 8 ||
        b->count == 0 || b->count > 65536 ||
        b->offtab + b->count * (uint64_t)b->offsz > len) return -1;
    return 0;
}

static const uint8_t *bp_obj(const BPlist *b, uint64_t ref) {
    if (ref >= b->count) return NULL;
    uint64_t off = bp_be(b->data + b->offtab + ref * (uint64_t)b->offsz, b->offsz);
    if (off >= b->offtab || off >= b->len) return NULL;
    return b->data + off;
}

static int bp_uint(const BPlist *b, const uint8_t *o, uint64_t *v) {
    (void)b;
    if (((*o >> 4) & 0xf) != 1) return -1;
    unsigned k = (*o & 0xf) + 1;
    if (k > 8) return -1;
    *v = bp_be(o + 1, k);
    return 0;
}

static uint64_t bp_count(const BPlist *b, const uint8_t *o) {
    uint64_t n = (uint64_t)(*o & 0xf);
    if (n == 0xf) {
        uint64_t v = 0;
        if (bp_uint(b, o + 1, &v)) return 0;
        return v;
    }
    return n;
}

/* Number of bytes before the object's content (keys, values, string bytes...). */
static uint64_t bp_hdr_len(const BPlist *b, const uint8_t *o) {
    uint8_t t = (uint8_t)((*o >> 4) & 0xf);
    if ((*o & 0xf) == 0xf &&
        (t == 4 || t == 5 || t == 6 || t == 8 || t == 0xa || t == 0xd)) {
        if ((uint64_t)(o - b->data) + 2 > b->len) return 0;
        /* int object at o+1 is 0x1n with (n+1) payload bytes */
        return 3u + (uint64_t)(o[1] & 0xf);
    }
    return 1;
}

static int bp_str(const BPlist *b, const uint8_t *o, char *out, size_t cap) {
    if (!o || !out || !cap) return -1;
    uint8_t t = (uint8_t)((*o >> 4) & 0xf);
    if (t != 5 && t != 6) return -1;
    uint64_t n = bp_count(b, o), h = bp_hdr_len(b, o);
    if (!h || !n || n > 4096 || (uint64_t)(o - b->data) + h + n > b->len) return -1;
    const uint8_t *p = o + h;
    size_t w = 0;
    if (t == 5) {
        for (uint64_t i = 0; i < n && w + 1 < cap; i++)
            out[w++] = (p[i] < 0x80) ? (char)p[i] : '?';
    } else {
        for (uint64_t i = 0; i + 1 < n && w + 1 < cap; i += 2) {
            uint16_t c = (uint16_t)((p[i] << 8) | p[i + 1]);
            out[w++] = (c < 0x80) ? (char)c : '?';
        }
    }
    out[w] = 0;
    return (int)w;
}

/* Finds any dictionary key `key` whose value is a string (dicts may be nested). */
static int bp_find_key_string(const BPlist *b, const char *key,
                              char *out, size_t cap) {
    if (!b || !key || !out || !cap) return -1;
    for (uint64_t i = 0; i < b->count; i++) {
        const uint8_t *o = bp_obj(b, i);
        if (!o || (((*o >> 4) & 0xf) != 0xd)) continue;   /* dict */
        uint64_t n = bp_count(b, o), h = bp_hdr_len(b, o);
        if (!h || !n || n > 4096 ||
            (uint64_t)(o - b->data) + h + 2 * n * (uint64_t)b->refsz > b->len) continue;
        const uint8_t *kp = o + h;
        const uint8_t *vp = kp + n * (uint64_t)b->refsz;
        for (uint64_t k = 0; k < n; k++) {
            const uint8_t *ko = bp_obj(b, bp_be(kp + k * (uint64_t)b->refsz, (unsigned)b->refsz));
            if (!ko) continue;
            char ks[256];
            if (bp_str(b, ko, ks, sizeof(ks)) <= 0 || strcmp(ks, key) != 0) continue;
            const uint8_t *vo = bp_obj(b, bp_be(vp + k * (uint64_t)b->refsz, (unsigned)b->refsz));
            if (vo && bp_str(b, vo, out, cap) > 0) return 0;
        }
    }
    return -1;
}

/* ---------------- IPA extraction ---------------- */

/* Find the ".app/" directory prefix of the first Payload/<name>.app/Info.plist. */
static int find_app_prefix(const RyZip *z, char *prefix, size_t cap) {
    for (uint32_t i = 0; i < ry_zip_count(z); i++) {
        const char *n = ry_zip_name(z, i);
        if (!n || strncmp(n, "Payload/", 8) != 0) continue;
        const char *dot = strstr(n, ".app/");
        if (!dot) continue;
        size_t len = (size_t)(dot + 5 - n);
        if (len >= cap) continue;
        memcpy(prefix, n, len);
        prefix[len] = 0;
        return 0;
    }
    return -1;
}

/* XML plist string lookup for a given <key>. */
static int xml_plist_string(const uint8_t *buf, uint64_t len,
                            const char *key, char *out, size_t cap) {
    if (!buf || !key || !out || !cap) return -1;
    const char *s = (const char *)buf;
    size_t kl = strlen(key);
    char ktag[128];
    if (kl + 13 >= sizeof(ktag)) return -1;
    memcpy(ktag, "<key>", 5);
    memcpy(ktag + 5, key, kl);
    memcpy(ktag + 5 + kl, "</key>", 7);
    ktag[5 + kl + 7] = 0;
    size_t tl = strlen(ktag);
    for (uint64_t i = 0; i + tl < len; i++) {
        if (memcmp(s + i, ktag, tl) != 0) continue;
        uint64_t p = i + tl;
        const char *tag = "<string>";
        while (p + 8 < len && memcmp(s + p, tag, 8) != 0) p++;
        if (p + 8 >= len) return -1;
        p += 8;
        uint64_t q = p;
        while (q < len && s[q] != '<') q++;
        size_t n = (size_t)(q - p);
        if (n && n < cap) {
            memcpy(out, s + p, n);
            out[n] = 0;
            return 0;
        }
    }
    return -1;
}

/* Reads a string value from either a binary or XML Info.plist. */
static int plist_string(const uint8_t *buf, uint64_t len,
                        const char *key, char *out, size_t cap) {
    BPlist b;
    if (bp_open(&b, buf, len) == 0) {
        if (bp_find_key_string(&b, key, out, cap) == 0) return 0;
    }
    return xml_plist_string(buf, len, key, out, cap);
}

static uint8_t *read_entry(const RyZip *z, uint32_t index, uint64_t *out_len) {
    uint64_t us = ry_zip_uncompressed_size(z, index);
    if (!us || us > RY_APP_MAX_FILE) return NULL;
    uint8_t *buf = (uint8_t *)malloc((size_t)us + 1);
    if (!buf) return NULL;
    uint64_t got = 0;
    if (ry_zip_read(z, index, buf, us, &got) != 0) { free(buf); return NULL; }
    buf[got] = 0;
    *out_len = got;
    return buf;
}

static int looks_like_macho(const uint8_t *m, uint64_t len) {
    if (!m || len < 8) return 0;
    uint32_t magic = rd32(m);
    return magic == MH_MAGIC_64 || magic == MH_CIGAM_64 ||
           magic == FAT_MAGIC || magic == FAT_MAGIC_64 ||
           magic == FAT_CIGAM || magic == FAT_CIGAM_64;
}

static int find_executable(const RyZip *z, const char *prefix,
                           uint8_t **macho_out, uint64_t *len_out,
                           char *exec_name, size_t exec_cap) {
    char plist_path[512];
    if (snprintf(plist_path, sizeof(plist_path), "%sInfo.plist", prefix) < (int)sizeof(plist_path)) {
        int pi = ry_zip_find(z, plist_path, NULL);
        if (pi >= 0) {
            uint64_t plen = 0;
            uint8_t *pl = read_entry(z, (uint32_t)pi, &plen);
            if (pl) {
                char want[128];
                memset(want, 0, sizeof(want));
                plist_string(pl, plen, "CFBundleExecutable", want, sizeof(want));
                free(pl);
                if (want[0]) {
                    char full[640];
                    if (snprintf(full, sizeof(full), "%s%s", prefix, want) < (int)sizeof(full)) {
                        int ei = ry_zip_find(z, full, NULL);
                        if (ei >= 0) {
                            uint8_t *m = read_entry(z, (uint32_t)ei, len_out);
                            if (m && looks_like_macho(m, *len_out)) {
                                *macho_out = m;
                                if (exec_name && exec_cap) {
                                    size_t n = strlen(want);
                                    if (n >= exec_cap) n = exec_cap - 1;
                                    memcpy(exec_name, want, n);
                                    exec_name[n] = 0;
                                }
                                return 0;
                            }
                            free(m);
                        }
                    }
                }
            }
        }
    }

    /* Fallback: probe top-level files inside the .app directory for Mach-O. */
    size_t plen = strlen(prefix);
    for (uint32_t i = 0; i < ry_zip_count(z); i++) {
        const char *n = ry_zip_name(z, i);
        if (!n || strncmp(n, prefix, plen) != 0) continue;
        const char *rel = n + plen;
        if (!*rel || strchr(rel, '/')) continue;
        uint8_t *m = read_entry(z, i, len_out);
        if (!m) continue;
        if (looks_like_macho(m, *len_out)) {
            *macho_out = m;
            if (exec_name && exec_cap) {
                size_t k = strlen(rel);
                if (k >= exec_cap) k = exec_cap - 1;
                memcpy(exec_name, rel, k);
                exec_name[k] = 0;
            }
            return 0;
        }
        free(m);
    }
    return -1;
}

static int ipa_extract_macho(const uint8_t *ipa, uint64_t len,
                             uint8_t **macho_out, uint64_t *len_out,
                             char *exec_name, size_t exec_cap,
                             char *diag, size_t diag_cap) {
    *macho_out = NULL;
    RyZip *z = ry_zip_open(ipa, len);
    if (!z) { set_diag(diag, diag_cap, "IPA 不是有效的 zip 容器"); return -1; }
    char prefix[512];
    int rc = find_app_prefix(z, prefix, sizeof(prefix));
    if (rc) { set_diag(diag, diag_cap, "IPA 中未找到 Payload/*.app/Info.plist"); ry_zip_close(z); return -2; }
    rc = find_executable(z, prefix, macho_out, len_out, exec_name, exec_cap);
    if (rc) set_diag(diag, diag_cap, "未找到可执行的 arm64 Mach-O");
    ry_zip_close(z);
    return rc;
}

int ry_app_inspect_ipa(const uint8_t *ipa, uint64_t len, RyAppInfo *out,
                       char *exec_name, size_t exec_cap,
                       char *diag, size_t diag_cap) {
    uint8_t *m = NULL;
    uint64_t mlen = 0;
    int rc = ipa_extract_macho(ipa, len, &m, &mlen, exec_name, exec_cap, diag, diag_cap);
    if (rc) return rc;
    rc = ry_app_inspect(m, mlen, out);
    if (rc && diag && diag_cap) {
        char msg[160];
        snprintf(msg, sizeof(msg), "可执行文件不是有效的 arm64 Mach-O（magic=0x%08x, exec=%s, size=%llu）",
                 mlen >= 4 ? rd32(m) : 0u,
                 exec_name && exec_cap ? exec_name : "?",
                 (unsigned long long)mlen);
        set_diag(diag, diag_cap, msg);
    }
    free(m);
    return rc;
}

int ry_app_load_ipa(const uint8_t *ipa, uint64_t len, uint8_t *ram, uint64_t ram_size,
                    uint64_t load_base, RyAppLoad *out, char *exec_name, size_t exec_cap,
                    char *diag, size_t diag_cap) {
    uint8_t *m = NULL;
    uint64_t mlen = 0;
    int rc = ipa_extract_macho(ipa, len, &m, &mlen, exec_name, exec_cap, diag, diag_cap);
    if (rc) return rc;
    rc = ry_app_load(m, mlen, ram, ram_size, load_base, out, diag, diag_cap);
    free(m);
    return rc;
}

/* Reads display name and bundle ID from the app's Info.plist (XML or binary). */
int ry_app_meta_from_ipa(const uint8_t *ipa, uint64_t len,
                         char *display_name, size_t name_cap,
                         char *bundle_id, size_t id_cap) {
    if (display_name && name_cap) display_name[0] = 0;
    if (bundle_id && id_cap) bundle_id[0] = 0;
    if (!ipa || !display_name || !name_cap) return -1;
    RyZip *z = ry_zip_open(ipa, len);
    if (!z) return -1;
    char prefix[512];
    int rc = find_app_prefix(z, prefix, sizeof(prefix));
    if (rc) { ry_zip_close(z); return -1; }
    char plist_path[512];
    if (snprintf(plist_path, sizeof(plist_path), "%sInfo.plist", prefix) >= (int)sizeof(plist_path)) {
        ry_zip_close(z); return -1;
    }
    int pi = ry_zip_find(z, plist_path, NULL);
    if (pi < 0) { ry_zip_close(z); return -1; }
    uint64_t plen = 0;
    uint8_t *pl = read_entry(z, (uint32_t)pi, &plen);
    ry_zip_close(z);
    if (!pl) return -1;
    const char *keys[] = { "CFBundleDisplayName", "CFBundleName", "CFBundleExecutable" };
    for (uint32_t i = 0; i < 3; i++) {
        if (plist_string(pl, plen, keys[i], display_name, name_cap) == 0 &&
            display_name[0]) break;
    }
    if (bundle_id && id_cap)
        plist_string(pl, plen, "CFBundleIdentifier", bundle_id, id_cap);
    free(pl);
    return display_name[0] ? 0 : -1;
}

/* ---------------- App icon extraction ---------------- */

/* Xcode-compiled IPAs use Apple's CgBI PNG layout: a private 4-byte "CgBI"
 * chunk precedes IHDR. iOS UIImage decodes it natively, so locate IHDR by
 * scanning the leading chunks and return the PNG bytes untouched. */
static int is_png(const uint8_t *d, uint64_t n) {
    return d && n >= 32 && memcmp(d, "\x89PNG\r\n\x1a\n", 8) == 0;
}

static uint32_t png_square_dim(const uint8_t *d) {
    if (!is_png(d, 64)) return 0;
    for (uint64_t p = 8; p + 16 <= 64; p += 4) {
        if (memcmp(d + p, "IHDR", 4) == 0) {
            uint32_t w = rd32be(d + p + 4), h = rd32be(d + p + 8);
            return (w == h) ? w : 0;
        }
    }
    return 0;
}

static int icon_score(const char *name, uint32_t dim, int from_car) {
    if (!dim || dim < 40 || dim > 1024) return -1;
    int known = (dim == 60 || dim == 76 || dim == 83 || dim == 120 ||
                 dim == 152 || dim == 167 || dim == 180 || dim == 1024 ||
                 dim == 128 || dim == 256 || dim == 512);
    if (!known) return -1;
    const char *base = name;
    for (const char *p = name; *p; p++) if (*p == '/') base = p + 1;
    int named = (strstr(base, "AppIcon") || strstr(base, "appicon") ||
                 strstr(base, "Icon") || strstr(base, "icon") ||
                 strstr(name, ".appiconset/"));
    if (!named && !from_car) return -1;
    int s = from_car ? 40 : 100;
    if (strstr(base, "~ipad")) s += 30;
    if (strstr(base, "@3x")) s += 25;
    else if (strstr(base, "@2x")) s += 15;
    if (dim == 167 || dim == 152 || dim == 180 || dim == 120) s += 20;
    if (dim == 1024) s -= 20;
    if (strstr(base, "60x60") || strstr(base, "76x76") || strstr(base, "83.5x83.5")) s += 10;
    if (strstr(base, "marketing")) s -= 30;
    return s;
}

/* Extracts the best app icon PNG from the IPA. *png_out is malloc'd; caller
 * must free it. Returns 0 on success, -1 when no icon was found. */
int ry_app_icon_from_ipa(const uint8_t *ipa, uint64_t len,
                         uint8_t **png_out, uint64_t *png_len,
                         char *name_out, size_t name_cap) {
    if (png_out) *png_out = NULL;
    if (png_len) *png_len = 0;
    if (name_out && name_cap) name_out[0] = 0;
    if (!ipa || !png_out || !png_len) return -1;
    RyZip *z = ry_zip_open(ipa, len);
    if (!z) return -1;
    char prefix[512];
    if (find_app_prefix(z, prefix, sizeof(prefix))) { ry_zip_close(z); return -1; }

    int best = -1, best_score = -1;
    uint32_t best_dim = 0;
    uint8_t *best_buf = NULL;
    uint64_t best_len = 0;
    int car_index = -1;
    size_t plen = strlen(prefix);

    for (uint32_t i = 0; i < ry_zip_count(z); i++) {
        const char *n = ry_zip_name(z, i);
        if (!n || strncmp(n, prefix, plen) != 0) continue;
        uint64_t us = ry_zip_uncompressed_size(z, i);
        if (strstr(n + plen, "Assets.car") && us <= 32ull * 1024 * 1024) {
            car_index = (int)i;
            continue;
        }
        const char *rel = n + plen;
        if (strstr(rel, "/") && !strstr(rel, ".appiconset/")) continue;
        if (us < 24 || us > 8ull * 1024 * 1024) continue;
        uint8_t *buf = read_entry(z, i, &us);
        if (!buf) continue;
        if (is_png(buf, us)) {
            uint32_t dim = png_square_dim(buf);
            int sc = icon_score(n, dim, 0);
            if (sc > best_score || (sc == best_score && sc > 0 && dim > best_dim)) {
                free(best_buf);
                best_buf = buf; best_len = us; best = (int)i;
                best_score = sc; best_dim = dim;
            } else {
                free(buf);
            }
        } else {
            free(buf);
        }
    }

    /* Fallback: compiled asset catalogs sometimes carry the app icon as a
     * standalone PNG chunk inside Assets.car. */
    if (best_score < 0 && car_index >= 0) {
        uint64_t us = ry_zip_uncompressed_size(z, (uint32_t)car_index);
        uint8_t *car = read_entry(z, (uint32_t)car_index, &us);
        if (car) {
            for (uint64_t off = 0; off + 24 <= us; off += 4) {
                if (!is_png(car + off, us - off)) continue;
                uint32_t dim = png_square_dim(car + off);
                int sc = icon_score("Assets.car/AppIcon", dim, 1);
                if (sc > best_score || (sc == best_score && sc > 0 && dim > best_dim)) {
                    uint64_t tail = us - off;
                    for (uint64_t q = off + 8; q + 8 <= us; q++) {
                        if (memcmp(car + q, "IEND", 4) == 0) { tail = q + 8 - off; break; }
                    }
                    if (tail > 4ull * 1024 * 1024) tail = 4ull * 1024 * 1024;
                    uint8_t *copy = (uint8_t *)malloc((size_t)tail);
                    if (copy) {
                        memcpy(copy, car + off, (size_t)tail);
                        free(best_buf);
                        best_buf = copy; best_len = tail; best = car_index;
                        best_score = sc; best_dim = dim;
                    }
                }
            }
            free(car);
        }
    }
    ry_zip_close(z);
    if (best_score < 0 || !best_buf) { free(best_buf); return -1; }
    *png_out = best_buf;
    *png_len = best_len;
    if (name_out && name_cap) snprintf(name_out, name_cap, "Icon.png");
    (void)best;
    return 0;
}
