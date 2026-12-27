#ifndef RY_APP_LOADER_H
#define RY_APP_LOADER_H

#include <stdint.h>
#include <stddef.h>

/* Minimal host ABI for EL0 guest apps. Darwin uses x16 for the syscall number
 * and svc #0x80; we own the 0x5259xxxx range so host calls cannot collide with
 * ordinary Mach syscalls. */
#define RY_APP_SVC_EXIT       1u        /* x0 = status */
#define RY_APP_SVC_WRITE      0x52595901u /* x0=fd, x1=buf, x2=len */
#define RY_APP_SVC_FB         0x52595902u /* x0=x, y=1, x2=color(RGBA), x3=w?, x4=h? -> fill framebuffer */
#define RY_APP_SVC_VFS_READ   0x52595903u /* x0=pathptr, x1=pathlen, x2=buf, x3=cap */
#define RY_APP_SVC_VFS_WRITE  0x52595904u /* x0=pathptr, x1=pathlen, x2=buf, x3=len */
#define RY_APP_SVC_BRIDGE     0x52595905u /* x0=op, x1=argptr, x2=arglen */
#define RY_APP_SVC_FB_RECT    0x52595910u /* x0=x x1=y x2=w x3=h x4=0xRRGGBBAA */
#define RY_APP_SVC_INPUT      0x52595912u /* ret x0=(type<<32)|(x<<16)|y ; x1=id */
#define RY_APP_SVC_TIME       0x52595916u /* ret x0 = monotonic milliseconds */

#define RY_APP_MAX_DYLIBS 64

/* Synthetic guest address range for imported dyld symbols.  The interpreter
 * intercepts branches into this range and dispatches to the host symbol
 * bridge instead of fetching code from guest RAM. */
#define RY_THUNK_BASE   0x70000000ull
#define RY_THUNK_STRIDE 16u
#define RY_THUNK_MAX    16384u

typedef struct {
    char name[160];
    int32_t lib_ordinal;
    int32_t addend;
    uint32_t used;
} RyDyldThunk;

typedef struct {
    int valid;
    int is_fat;
    int cpu_type;              /* 0x0100000c = CPU_TYPE_ARM64 */
    int cpu_subtype;
    int filetype;              /* 2 = MH_EXECUTE */
    int encrypted;             /* LC_ENCRYPTION_INFO_64 cryptid != 0 */
    int segments;
    int dylib_count;
    char dylibs[RY_APP_MAX_DYLIBS][192];
    int has_chained_fixups;
    int chained_format;
    uint32_t chained_pointers;
    uint32_t chained_binds;
    uint32_t chained_unsupported;
    uint64_t text_vmaddr;
    uint64_t text_size;
    uint64_t data_size;
    uint64_t entryoff;
    uint64_t macho_size;
} RyAppInfo;

typedef struct {
    uint64_t load_base;
    uint64_t entry;
    uint64_t stack_top;
    uint64_t requested_stack_top;   /* optional caller-supplied EL0 stack top */
    uint64_t text_size;
    uint64_t data_size;
    int segments;
    int fixups;
    int unsupported_fixups;
    /* Optional caller-provided thunk table (filled on load). */
    RyDyldThunk *thunks;
    uint32_t thunk_cap;
    uint32_t thunk_count;
    uint32_t imports_count;
    uint32_t imports_format;
    uint32_t symbols_format;
    char first_symbol[160];
    int32_t first_lib_ordinal;
    uint64_t first_bind_va;
    /* Optional direct symbol resolver (e.g. dyld_shared_cache export index).
     * Return the real guest VA of a symbol, or 0 to fall back to a host thunk. */
    uint64_t (*symbol_resolver)(void *ctx, const char *name,
                                const char *dylib, int32_t addend);
    void *symbol_resolver_ctx;
    uint32_t dsc_resolved;          /* number of binds resolved from DSC */
} RyAppLoad;

#ifdef __cplusplus
extern "C" {
#endif

/* Extracts Payload/<name>.app/<CFBundleExecutable> from an IPA and inspects the
 * arm64 Mach-O slice without executing it. */
int ry_app_inspect_ipa(const uint8_t *ipa, uint64_t len,
                       RyAppInfo *out, char *exec_name, size_t exec_cap,
                       char *diag, size_t diag_cap);

/* Loads an arm64 MH_EXECUTE image into `ram` at `load_base` (EL0 address space),
 * applies chained fixups and prepares a minimal stack. */
int ry_app_load(const uint8_t *macho, uint64_t len, uint8_t *ram, uint64_t ram_size,
                uint64_t load_base, RyAppLoad *out, char *diag, size_t diag_cap);

/* Convenience: extracts the executable from the IPA and calls ry_app_load. */
int ry_app_load_ipa(const uint8_t *ipa, uint64_t len, uint8_t *ram, uint64_t ram_size,
                    uint64_t load_base, RyAppLoad *out, char *exec_name, size_t exec_cap,
                    char *diag, size_t diag_cap);

/* Reads CFBundleDisplayName / CFBundleName / CFBundleIdentifier from Info.plist
 * (supports both XML and binary bplist00). */
int ry_app_meta_from_ipa(const uint8_t *ipa, uint64_t len,
                         char *display_name, size_t name_cap,
                         char *bundle_id, size_t id_cap);

/* Extracts the best app icon PNG from the IPA. *png_out is malloc'd; free it
 * after use. Returns 0 on success, -1 if no icon is present. */
int ry_app_icon_from_ipa(const uint8_t *ipa, uint64_t len,
                         uint8_t **png_out, uint64_t *png_len,
                         char *name_out, size_t name_cap);

/* Resolves a dyld chained-fixups import ordinal to its symbol name and owning
 * dylib path (from LC_LOAD_DYLIB).  Returns 0 on success. */
int ry_app_import_symbol(const uint8_t *macho, uint64_t len, uint32_t ordinal,
                         char *name_out, size_t name_cap,
                         char *dylib_out, size_t dylib_cap,
                         int32_t *addend_out);

#ifdef __cplusplus
}
#endif
#endif
