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

#define FAT_MAGIC      0xcafebau
#define FAT_MAGIC_64   0xcafebabfu
#define FAT_CIGAM      0xbebafecau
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

#define RY_APP_MAX_FILE 256ull * 1024 * 1024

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

/* Select the arm64 slice from a thin or fat Mach-O. */
static uint64_t select_macho(const uint8_t *data, uint64_t len,
                             uint64_t *size_out, int *is_fat) {
    *is_fat = 0;
    if (len < 8) return (uint64_t)-1;
    uint32_t m = rd32(data);
    if (m == MH_MAGIC_64 || m == MH_CIGAM_64) {
        *size_out = len;
        return 0;
    }
    if (m != FAT_MAGIC && m != FAT_MAGIC_64 && m != FAT_CIGAM) return (uint64_t)-1;
    *is_fat = 1;
    uint32_t n = rd32be(data + 4);
    if (n == 0 || n > 16 || 8 + (uint64_t)n * sizeof(FatArch) > len) return (uint64_t)-1;
    uint64_t fallback = 0, fallback_size = 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *p = data + 8 + i * sizeof(FatArch);
        FatArch a;
        a.cputype = rd32be(p);
        a.cpusubtype = rd32be(p + 4);
        a.offset = rd32be(p + 8);
        a.size = rd32be(p + 12);
        if (a.offset + a.size > len || a.size < sizeof(MachHeader64)) continue;
        uint32_t sm = rd32(data + a.offset);
        if (sm != MH_MAGIC_64 && sm != MH_CIGAM_64) continue;
        if ((int32_t)a.cputype == CPU_TYPE_ARM64) {
            /* Prefer plain arm64 (subtype 0) over arm64e when both exist. */
            if ((a.cpusubtype & 0xff) == 0) {
                *size_out = a.size;
                return a.offset;
            }
            if (!fallback) { fallback = a.offset; fallback_size = a.size; }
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

/* Applies dyld chained fixups using Apple's bit layouts (fixup-chains.h):
 *
 *   DYLD_CHAINED_PTR_64 (2) / _64_OFFSET (6), stride 4:
 *     rebase: target:36 | high8:8 | reserved:7 | next:12 | bind:1
 *     bind:   ordinal:24 | addend:8 | reserved:19 | next:12 | bind:1
 *   DYLD_CHAINED_PTR_ARM64E (1), stride 8:
 *     target:24 | high8:8 | next:12 | bind:1 | auth:1 | order:2 | ...
 *
 * Bind / authenticated pointers are left zero and counted so the caller can
 * report exactly how many dyld symbols remain unresolved. */
static void apply_app_fixups(const uint8_t *data, uint64_t len,
                             const SegmentCommand64 *segs, int seg_count,
                             uint64_t fixoff, uint64_t fixsize,
                             uint64_t slide, uint64_t load_base,
                             uint8_t *ram, uint64_t ram_size, RyAppInfo *info) {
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
        if (fmt != 1 && fmt != 2 && fmt != 6) {
            info->chained_unsupported += page_count;
            continue;
        }
        uint32_t stride = (fmt == 1) ? 8 : 4;
        const SegmentCommand64 *owner = seg_for_fileoff(segs, seg_count, seg_off);

        for (uint32_t p = 0; p < page_count; p++) {
            uint16_t pstart = rd16(seg + 22 + 2 * p);
            if (pstart == 0xffff || (pstart & 0x8000)) continue;
            uint64_t fo = seg_off + (uint64_t)p * page_size + pstart;
            for (uint32_t guard = 0; guard < 65536; guard++) {
                if (fo + 8 > len) break;
                uint64_t w = rd64(data + fo);
                uint64_t bind, next, target, guest = 0;
                if (fmt == 1) {
                    /* DYLD_CHAINED_PTR_ARM64E */
                    bind = (w >> 44) & 1u;
                    next = (w >> 32) & 0xfffu;
                    target = (w & 0xffffffull) | (((w >> 24) & 0xffull) << 56);
                    if (!bind)
                        guest = load_base + (target - info->text_vmaddr);
                } else {
                    /* DYLD_CHAINED_PTR_64 / DYLD_CHAINED_PTR_64_OFFSET */
                    bind = w >> 63;
                    next = (w >> 51) & 0xfffu;
                    target = (w & 0xfffffffffull) | (((w >> 36) & 0xffull) << 56);
                    if (!bind)
                        guest = (fmt == 6) ? (load_base + target)
                                           : (load_base + (target - info->text_vmaddr));
                }
                info->chained_pointers++;
                if (bind || ((fmt == 1) && ((w >> 45) & 1u))) {
                    info->chained_binds++;
                } else {
                    uint64_t va = owner ? (owner->vmaddr + (fo - owner->fileoff) + slide)
                                        : (load_base + fo);
                    /* Guest EL0 addresses are identity-mapped into flat RAM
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
                             0, 0, scratch, 1024 * 1024, &tmp);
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
    memset(out, 0, sizeof(*out));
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

    if (info.has_chained_fixups)
        apply_app_fixups(slice, size, segs, seg_count, fixoff, fixsize,
                         slide, load_base, ram, ram_size, &info);

    /* Minimal EL0 stack: argc=1, argv={"app", NULL}, envp={NULL}. */
    uint64_t stack_top = 0x50000000ull;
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
                 "MH_EXECUTE arm64%s segs=%d entry=0x%llx fixups=%u(bind=%u,unsup=%u) dylibs=%d",
                 is_fat ? " (fat)" : "", copied,
                 (unsigned long long)out->entry,
                 info.chained_pointers, info.chained_binds,
                 info.chained_unsupported, info.dylib_count);
    }
    return 0;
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

/* XML plist CFBundleExecutable lookup; binary plist falls back to Mach-O scan. */
static void xml_exec_name(const uint8_t *buf, uint64_t len, char *out, size_t cap) {
    const char *s = (const char *)buf;
    const char *key = "<key>CFBundleExecutable</key>";
    for (uint64_t i = 0; i + 30 < len; i++) {
        if (memcmp(s + i, key, 29) != 0) continue;
        uint64_t p = i + 29;
        const char *tag = "<string>";
        while (p + 8 < len && memcmp(s + p, tag, 8) != 0) p++;
        if (p + 8 >= len) return;
        p += 8;
        uint64_t q = p;
        while (q < len && s[q] != '<') q++;
        size_t n = (size_t)(q - p);
        if (n && n < cap) {
            memcpy(out, s + p, n);
            out[n] = 0;
            return;
        }
    }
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
                xml_exec_name(pl, plen, want, sizeof(want));
                free(pl);
                if (want[0]) {
                    char full[640];
                    if (snprintf(full, sizeof(full), "%s%s", prefix, want) < (int)sizeof(full)) {
                        int ei = ry_zip_find(z, full, NULL);
                        if (ei >= 0) {
                            uint8_t *m = read_entry(z, (uint32_t)ei, len_out);
                            if (m) {
                                *macho_out = m;
                                if (exec_name && exec_cap) {
                                    size_t n = strlen(want);
                                    if (n >= exec_cap) n = exec_cap - 1;
                                    memcpy(exec_name, want, n);
                                    exec_name[n] = 0;
                                }
                                return 0;
                            }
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
        uint32_t magic = rd32(m);
        if (magic == MH_MAGIC_64 || magic == MH_CIGAM_64 ||
            magic == FAT_MAGIC || magic == FAT_MAGIC_64 || magic == FAT_CIGAM) {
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
    if (rc && diag && diag_cap) set_diag(diag, diag_cap, "可执行文件不是有效的 arm64 Mach-O");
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
