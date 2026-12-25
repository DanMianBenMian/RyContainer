/*
 * Minimal Mach-O loader for XNU kernelcaches.
 *
 * iOS kernelcaches are MH_FILESET: the real kernel is a nested Mach-O named
 * com.apple.kernel inside the fileset. We locate it, copy its segments into
 * guest RAM at their vmaddrs, and hand back the entry point.
 *
 * This is the physical-memory half of a boot. iBoot would also build a boot
 * args structure and set up the device tree registers; we hand over a pointer to
 * a zeroed boot-args page and let the kernel fail loudly if it needs more, which
 * is visible in the log instead of guessing.
 */
#include <stdint.h>
#include <string.h>

#include "ry_macho.h"

#define MH_MAGIC_64     0xfeedfacfu
#define MH_FILESET      0xcu
#define LC_SEGMENT_64   0x19u
#define LC_UNIXTHREAD   0x5u
#define LC_MAIN         0x80000028u
#define LC_FILESET_ENTRY 0x80000035u
#define LC_DYLD_CHAINED_FIXUPS 0x80000034u
#define ARM_THREAD_STATE64 6u

typedef struct {
    uint32_t magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags, reserved;
} MachHeader64;

typedef struct {
    uint32_t cmd, cmdsize;
    char segname[16];
    uint64_t vmaddr, vmsize, fileoff, filesize;
    uint32_t maxprot, initprot, nsects, flags;
} SegmentCommand64;

typedef struct {
    uint32_t cmd, cmdsize;
    uint64_t vmaddr;
    uint64_t fileoff;
    uint32_t entry_id, reserved;
} FilesetEntryCommand;   /* sizeof = 32; name string follows immediately */

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t rd64(const uint8_t *p) {
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

/* Returns the offset of the nested kernel Mach-O inside the file, or 0. */
static uint64_t find_kernel_offset(const uint8_t *data, uint64_t len, const char **name_out) {
    if (len < sizeof(MachHeader64)) return 0;
    const MachHeader64 *mh = (const MachHeader64 *)data;
    if (mh->magic != MH_MAGIC_64) return 0;
    if (mh->filetype != MH_FILESET) return 0;

    uint64_t off = sizeof(MachHeader64);
    for (uint32_t i = 0; i < mh->ncmds && off + 8 <= len; i++) {
        const uint8_t *cmd = data + off;
        uint32_t cmdsize = rd32(cmd + 4);
        if (cmdsize < 8 || off + cmdsize > len) break;
        uint32_t c = rd32(cmd);
        if (c == LC_FILESET_ENTRY) {
            const FilesetEntryCommand *fe = (const FilesetEntryCommand *)cmd;
            const char *name = (const char *)(cmd + sizeof(FilesetEntryCommand));
            if (strstr(name, "com.apple.kernel") && !strstr(name, "collection")) {
                if (name_out) *name_out = name;
                return fe->fileoff;
            }
        }
        off += cmdsize;
    }
    return 0;
}

/* The fileset container's LC_UNIXTHREAD holds the real boot PC. The nested
 * com.apple.kernel's LC_UNIXTHREAD PC is an anon/PAC value (0xffffffe00ead8000)
 * that lands outside RAM after relocation. */
static uint64_t find_fileset_entry_pc(const uint8_t *data, uint64_t len) {
    if (len < sizeof(MachHeader64)) return 0;
    const MachHeader64 *mh = (const MachHeader64 *)data;
    if (mh->magic != MH_MAGIC_64 || mh->filetype != MH_FILESET) return 0;
    uint64_t off = sizeof(MachHeader64);
    for (uint32_t i = 0; i < mh->ncmds && off + 8 <= len; i++) {
        const uint8_t *cmd = data + off;
        uint32_t cmdsize = rd32(cmd + 4);
        if (cmdsize < 8 || off + cmdsize > len) break;
        if (rd32(cmd) == LC_UNIXTHREAD && cmdsize >= 16 + 34 * 8) {
            uint64_t pc = rd64(cmd + 16 + 32 * 8);
            if (pc) return pc;
        }
        off += cmdsize;
    }
    return 0;
}

/* Apple's arm64e kernelcache carries its pointer fixups in the top-level
 * LC_DYLD_CHAINED_FIXUPS blob (DYLD_CHAINED_PTR_64_KERNEL_CACHE, format 8).
 * Every pointer in __DATA_CONST / __DATA / __BOOTDATA starts out as:
 *
 *   target:30 | cacheLevel:2 | diversity:16 | addrDiv:1 | key:2
 *   | next:12 | isAuth:1
 *
 * iBoot/XNU's kernel_collection_slide() rewrites each one to
 * basePointers[cacheLevel] + target (and signs it with PAC when HAS_APPLE_PAC).
 * Our interpreter strips PAC (no keys), so we simply write the relocated guest
 * address. Without this pass the kernel calls raw chained-fixup words such as
 * 0x80102abe03b9c014 via `blraa` and jumps outside guest RAM. */
static void apply_chained_fixups(const uint8_t *data, uint64_t len,
                                 uint8_t *ram, uint64_t ram_size,
                                 uint64_t guest_base) {
    if (len < sizeof(MachHeader64)) return;
    const MachHeader64 *mh = (const MachHeader64 *)data;
    uint64_t off = sizeof(MachHeader64), fixoff = 0, fixsize = 0;
    for (uint32_t i = 0; i < mh->ncmds && off + 8 <= len; i++) {
        const uint8_t *cmd = data + off;
        uint32_t cmdsize = rd32(cmd + 4);
        if (cmdsize < 8 || off + cmdsize > len) break;
        if (rd32(cmd) == LC_DYLD_CHAINED_FIXUPS && cmdsize >= 16) {
            fixoff = rd32(cmd + 8);
            fixsize = rd32(cmd + 12);
            break;
        }
        off += cmdsize;
    }
    if (!fixoff || fixoff + 28 > len) return;
    const uint8_t *fixups = data + fixoff;
    if (rd32(fixups) != 0) return;                  /* fixups_version */
    uint32_t starts_off = rd32(fixups + 4);
    if (starts_off + 4 > len || fixoff + starts_off >= len) return;
    const uint8_t *starts = fixups + starts_off;
    uint32_t seg_count = rd32(starts);
    if (seg_count > 64) return;

    for (uint32_t s = 0; s < seg_count; s++) {
        uint32_t sio = rd32(starts + 4 + 4 * s);
        if (!sio) continue;
        const uint8_t *seg = starts + sio;
        if (seg + 22 > data + len) continue;
        uint16_t page_size = (uint16_t)rd32(seg + 4);
        uint16_t fmt = (uint16_t)rd32(seg + 6);
        uint64_t seg_off = rd64(seg + 8);
        uint16_t page_count = (uint16_t)rd32(seg + 20);
        if (fmt != 8 || !page_size || page_count > 4096) continue;
        if (seg + 22 + 2 * page_count > data + len) continue;

        for (uint32_t p = 0; p < page_count; p++) {
            uint16_t start = (uint16_t)rd32(seg + 22 + 2 * p);
            if (start == 0xffff || (start & 0x8000)) continue;
            uint64_t fo = seg_off + (uint64_t)p * page_size + start;
            for (uint32_t guard = 0; guard < 65536; guard++) {
                if (fo + 8 > len) break;
                uint64_t w = rd64(data + fo);
                uint64_t target = w & 0x3fffffffu;
                uint32_t level = (uint32_t)((w >> 30) & 3u);
                uint32_t next = (uint32_t)((w >> 51) & 0xfffu);
                if (level == 0) {
                    uint64_t guest = guest_base + fo;
                    uint64_t slid = guest_base + target;
                    if (guest + 8 <= ram_size)
                        memcpy(ram + guest, &slid, 8);
                }
                if (!next) break;
                fo += (uint64_t)next * 4;
            }
        }
    }
    (void)fixsize;
}

/* Copies every segment with file content into `ram`, and reports where the
 * entry point is. `ram_size` bounds the writes. */
int macho_load_kernel(const uint8_t *data, uint64_t len, uint8_t *ram, uint64_t ram_size,
                      uint64_t load_bias, uint64_t *entry_out, MachoInfo *info) {
    if (info) memset(info, 0, sizeof(*info));

    const char *name = NULL;
    uint64_t base = find_kernel_offset(data, len, &name);
    int is_fileset = (base != 0);
    uint64_t fileset_entry_pc = is_fileset ? find_fileset_entry_pc(data, len) : 0;
    if (base == 0) {
        /* Not a fileset: treat the file itself as the kernel image. */
        base = 0;
    } else if (info) {
        info->fileset = 1;
        if (name) {
            strncpy(info->nested_name, name, sizeof(info->nested_name) - 1);
        }
    }

    if (base + sizeof(MachHeader64) > len) return -1;
    const MachHeader64 *mh = (const MachHeader64 *)(data + base);
    if (mh->magic != MH_MAGIC_64) return -2;

    /* XNU kernelcache segments use high virtual addresses (e.g.
     * 0xfffffff00a...). Copying them at vmaddr+0 lands outside guest RAM, so
     * every segment copy was silently skipped and the entry PC pointed past
     * the end of RAM -> "executed 0 instructions, RY_ERR_PC". When the caller
     * passes load_bias=0, derive one that relocates __TEXT to a low physical
     * address inside RAM. */
    const uint64_t KERNEL_PHYS_BASE = 0x400000ull;   /* 4 MiB, inside 1-3 GiB RAM */
    uint64_t text_vm_raw = 0, text_fileoff = 0;
    for (uint64_t off = base + sizeof(MachHeader64), i = 0;
         i < mh->ncmds && off + 8 <= len; i++) {
        const uint8_t *cmd = data + off;
        uint32_t cmdsize = rd32(cmd + 4);
        if (cmdsize < 8 || off + cmdsize > len) break;
        if (rd32(cmd) == LC_SEGMENT_64 && cmdsize >= sizeof(SegmentCommand64)) {
            const SegmentCommand64 *sg = (const SegmentCommand64 *)cmd;
            if (strcmp(sg->segname, "__TEXT") == 0) {
                text_vm_raw = sg->vmaddr;
                text_fileoff = sg->fileoff;
                break;
            }
        }
        off += cmdsize;
    }
    if (load_bias == 0 && text_vm_raw != 0)
        load_bias = KERNEL_PHYS_BASE - text_vm_raw;   /* wraps: negative offset */

    uint64_t entry = 0;
    uint64_t text_vm = 0;       /* relocated __TEXT (physical) */
    int segs = 0;

    uint64_t off = base + sizeof(MachHeader64);
    for (uint32_t i = 0; i < mh->ncmds && off + 8 <= len; i++) {
        const uint8_t *cmd = data + off;
        uint32_t cmdsize = rd32(cmd + 4);
        if (cmdsize < 8 || off + cmdsize > len) break;
        uint32_t c = rd32(cmd);

        if (c == LC_SEGMENT_64 && cmdsize >= sizeof(SegmentCommand64)) {
            const SegmentCommand64 *sg = (const SegmentCommand64 *)cmd;
            if (sg->filesize > 0) {
                uint64_t dst = sg->vmaddr + load_bias;
                /* fileset nested image: segment fileoff is already relative to
                 * the WHOLE kernelcache file, not to the nested image base.
                 * Adding `base` again shifted __TEXT to 0x10000 and loaded
                 * garbage, causing the boot spin at 0x3f9e6xx. */
                uint64_t src = is_fileset ? sg->fileoff : (base + sg->fileoff);
                if (dst < ram_size && src + sg->filesize <= len) {
                    uint64_t n = sg->filesize;
                    if (dst + n > ram_size) n = ram_size - dst;
                    memcpy(ram + dst, data + src, (size_t)n);
                    segs++;
                    if (strcmp(sg->segname, "__TEXT") == 0) text_vm = dst;
                }
            }
            if (info) info->total_vmsize += sg->vmsize;
        } else if (c == LC_MAIN && cmdsize >= 24) {
            uint64_t entryoff = rd64(cmd + 8);
            entry = (text_vm ? text_vm : KERNEL_PHYS_BASE) + entryoff;
        } else if (c == LC_UNIXTHREAD) {
            /* ARM_THREAD_STATE64: flavor 6, count 68, x0..x28, fp, lr, sp, pc, cpsr */
            const uint8_t *st = cmd + 16;
            if (cmdsize >= 16 + 34 * 8) {
                uint64_t pc = rd64(st + 32 * 8);
                if (pc) entry = pc + load_bias;
            }
        }
        off += cmdsize;
    }

    /* For MH_FILESET use the container's LC_UNIXTHREAD PC; the nested
     * com.apple.kernel PC is a bogus anon value outside RAM. */
    if (fileset_entry_pc) entry = fileset_entry_pc + load_bias;

    /* Rebase chained fixups before the first guest instruction: XNU's
     * arm_slide_rebase_and_sign_image() calls blraa on pointers that iBoot
     * normally fixes up, so they must already hold valid guest addresses. */
    if (text_vm_raw)
        apply_chained_fixups(data, len, ram, ram_size,
                             (text_vm_raw - text_fileoff) + load_bias);

    if (entry == 0) entry = (text_vm ? text_vm : KERNEL_PHYS_BASE) + 0x1000;
    *entry_out = entry;
    if (info) {
        info->segments = segs;
        info->entry = entry;
        info->text_vmaddr = text_vm;
    }
    return 0;
}
