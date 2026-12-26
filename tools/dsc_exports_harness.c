/* Local Windows regression: verify the 27b2 DSC export hash index resolves
 * real IPA dyld binds without per-symbol host thunks. */
#define _CRT_SECURE_NO_WARNINGS
#define _FILE_OFFSET_BITS 64
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "ry_dsc.h"
#include "ry_app_loader.h"
#include "ry_ipa_frameworks.h"

static RyDsc g_dsc;
static RyIpaFrameworks g_fw;

static uint64_t dsc_resolver(void *ctx, const char *name,
                             const char *dylib, int32_t addend) {
    (void)ctx; (void)addend;
    uint64_t va = 0;
    if (ry_ipa_fw_resolve(&g_fw, name, dylib, &va)) return va;
    return ry_dsc_symbol(&g_dsc, name, &va) ? va : 0;
}

static uint8_t *read_all(const char *path, uint64_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseeko(f, 0, SEEK_END);
    int64_t n = (int64_t)ftello(f);
    if (n <= 0) { fclose(f); return NULL; }
    fseeko(f, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)n);
    if (!buf) { fclose(f); return NULL; }
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    if (got != (size_t)n) { free(buf); return NULL; }
    *out_len = (uint64_t)n;
    return buf;
}

int main(int argc, char **argv) {
    const char *hash_path = argc > 1 ? argv[1] : "dsc_exports.hash.bin";
    const char *ipa_path = argc > 2 ? argv[2]
        : "C:/Users/\u5355\u9762\u672c\u9762/Desktop/Desktop/iPA/\u5fae\u4fe1_8.0.71_\u591a\u5f00.ipa";

    uint64_t hlen = 0;
    uint8_t *hbuf = read_all(hash_path, &hlen);
    if (!hbuf) { printf("OPEN FAIL hash %s\n", hash_path); return 1; }
    ry_dsc_init(&g_dsc, NULL, NULL);
    if (!ry_dsc_load_exports(&g_dsc, hbuf, (uint32_t)hlen)) {
        printf("LOAD EXPORTS FAIL len=%llu\n", (unsigned long long)hlen);
        return 2;
    }
    free(hbuf);
    printf("EXPORTS %u\n", g_dsc.export_count);

    const char *probes[] = {"_objc_msgSend", "_malloc", "_printf", "_NSLog",
                            "_objc_alloc", "_dispatch_async", "_UIApplicationMain"};
    for (unsigned i = 0; i < sizeof(probes)/sizeof(probes[0]); i++) {
        uint64_t va = 0;
        int ok = ry_dsc_symbol(&g_dsc, probes[i], &va);
        printf("  %-22s %s\n", probes[i], ok ? "OK" : "MISS");
        if (ok) printf("    va=0x%llx\n", (unsigned long long)va);
    }

    uint64_t ipa_len = 0;
    uint8_t *ipa = read_all(ipa_path, &ipa_len);
    if (!ipa) { printf("OPEN FAIL ipa\n"); return 3; }
    printf("IPA %llu bytes\n", (unsigned long long)ipa_len);

    uint8_t *ram = (uint8_t *)malloc(1536ull * 1024 * 1024);
    if (!ram) { printf("OOM ram\n"); return 4; }
    memset(ram, 0, 1536ull * 1024 * 1024);

    int fw_count = ry_ipa_fw_scan(&g_fw, ipa, ipa_len, 0x40000000ull);
    printf("BUNDLED FRAMEWORKS %d exports=%u\n", fw_count, g_fw.sym_count);

    RyDyldThunk *thunks = (RyDyldThunk *)calloc(RY_THUNK_MAX, sizeof(RyDyldThunk));
    RyAppLoad app;
    memset(&app, 0, sizeof(app));
    app.thunks = thunks;
    app.thunk_cap = RY_THUNK_MAX;
    app.symbol_resolver = dsc_resolver;
    char exec[128] = {0};
    char diag[512] = {0};
    int rc = ry_app_load_ipa(ipa, ipa_len, ram, 1536ull * 1024 * 1024,
                             0x20000000ull, &app, exec, sizeof(exec),
                             diag, sizeof(diag));
    printf("LOAD rc=%d exec=%s\n", rc, exec);
    printf("  imports=%u format=%u symfmt=%u fixups=%d unsupported=%d\n",
           app.imports_count, app.imports_format, app.symbols_format,
           app.fixups, app.unsupported_fixups);
    for (uint32_t fi = 0; fi < g_fw.count; fi++) {
        char fdiag[256] = {0};
        (void)ry_ipa_fw_load(&g_fw, fi, ram, 1536ull * 1024 * 1024, &app,
                             fdiag, sizeof(fdiag));
    }
    printf("  DSC resolved=%u host thunks=%u\n", app.dsc_resolved, app.thunk_count);
    printf("  diag=%s\n", diag);
    printf("  --- first 60 unresolved thunks ---\n");
    for (uint32_t i = 0; i < app.thunk_count && i < 60; i++) {
        printf("    %3u  %s\n", i, app.thunks[i].name);
    }

    /* SpringBoard.app/SpringBoard (139 KiB launcher) bind check. */
    {
        uint64_t sblen = 0;
        uint8_t *sb = read_all("SpringBoard", &sblen);
        if (sb) {
            RyAppLoad sapp;
            memset(&sapp, 0, sizeof(sapp));
            sapp.thunks = thunks;
            sapp.thunk_cap = RY_THUNK_MAX;
            sapp.thunk_count = 0;
            sapp.symbol_resolver = dsc_resolver;
            char sdiag[512] = {0};
            int src = ry_app_load(sb, sblen, ram, 1536ull * 1024 * 1024,
                                  0x20000000ull, &sapp, sdiag, sizeof(sdiag));
            printf("SPRINGBOARD rc=%d fixups=%d unsupported=%d DSC=%u thunks=%u\n",
                   src, sapp.fixups, sapp.unsupported_fixups,
                   sapp.dsc_resolved, sapp.thunk_count);
            printf("  diag=%s\n", sdiag);
            free(sb);
        }
    }

    ry_dsc_exports_free(&g_dsc);
    free(thunks);
    free(ram);
    free(ipa);
    return 0;
}
