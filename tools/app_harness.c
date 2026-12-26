/* Local regression harness for IPA ZIP reader, Mach-O loader and EL0 runner.
 * Freestanding Windows exe built with build_local.sh app_harness. */
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>

void *memcpy(void *d, const void *s, size_t n) { uint8_t *a = d; const uint8_t *b = s; for (size_t i = 0; i < n; i++) a[i] = b[i]; return d; }
void *memset(void *d, int c, size_t n) { uint8_t *p = d; for (size_t i = 0; i < n; i++) p[i] = (uint8_t)c; return d; }
void *memmove(void *d, const void *s, size_t n) {
    uint8_t *a = d; const uint8_t *b = s;
    if (a <= b) for (size_t i = 0; i < n; i++) a[i] = b[i];
    else for (size_t i = n; i > 0; i--) a[i - 1] = b[i - 1];
    return d;
}
int memcmp(const void *a, const void *b, size_t n) { const uint8_t *x = a, *y = b; for (size_t i = 0; i < n; i++) if (x[i] != y[i]) return (int)x[i] - (int)y[i]; return 0; }
int strcmp(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return (int)(unsigned char)*a - (unsigned char)*b; }
int strncmp(const char *a, const char *b, size_t n) { for (size_t i = 0; i < n; i++) { if (a[i] != b[i]) return (int)(unsigned char)a[i] - (unsigned char)b[i]; if (!a[i]) return 0; } return 0; }
size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
char *strncpy(char *d, const char *s, size_t n) { size_t i = 0; for (; i < n && s[i]; i++) d[i] = s[i]; for (; i < n; i++) d[i] = 0; return d; }
char *strcpy(char *d, const char *s) { while ((*d++ = *s++)) {} return d; }
char *strstr(const char *h, const char *n) { if (!*n) return (char *)h; for (; *h; h++) { const char *a = h, *b = n; while (*a && *b && *a == *b) { a++; b++; } if (!*b) return (char *)h; } return 0; }
char *strchr(const char *s, int c) { for (; *s; s++) if (*s == (char)c) return (char *)s; return 0; }
static uint8_t g_heap[128 * 1024 * 1024];
static size_t ho = 0;
static uint8_t g_ram[1536 * 1024 * 1024];
void *calloc(size_t n, size_t s) {
    size_t t = n * s;
    if (t >= (1ull << 30)) return g_ram;   /* engine guest RAM (static, zeroed) */
    void *p = g_heap + ho; ho = (ho + t + 15) & ~15;
    if (ho > sizeof(g_heap)) return 0;
    memset(p, 0, t); return p;
}
void *malloc(size_t n) { return calloc(n, 1); }
void free(void *p) { (void)p; }
double ldexp(double x, int n) { double r = 1; if (n > 0) for (int i = 0; i < n; i++) r *= 2; else for (int i = 0; i < n; i++) r *= 0.5; return x * r; }
int _fltused = 0; int isnan(double x) { return x != x; }

typedef void *HANDLE;
extern HANDLE GetStdHandle(int);
extern int WriteFile(HANDLE, const void *, unsigned long, unsigned long *, void *);
extern HANDLE CreateFileA(const char *, unsigned long, unsigned long, void *, unsigned long, unsigned long, HANDLE);
extern unsigned long GetFileSize(HANDLE, unsigned long *);
extern int ReadFile(HANDLE, void *, unsigned long, unsigned long *, void *);
extern int CloseHandle(HANDLE);
#define GENERIC_READ 0x80000000u
#define OPEN_EXISTING 3u

static HANDLE g_out;
static void puts_(const char *s) { unsigned long n = 0; WriteFile(g_out, s, (unsigned long)strlen(s), &n, 0); }
static void putc_(char c) { unsigned long n = 0; WriteFile(g_out, &c, 1, &n, 0); }
static void hex64(uint64_t v) { const char *H = "0123456789abcdef"; char b[19]; b[0] = '0'; b[1] = 'x'; for (int i = 0; i < 16; i++) b[2 + i] = H[(v >> (60 - 4 * i)) & 0xf]; b[18] = 0; puts_(b); }
static void dec(long long v) { char b[24]; int i = 24; b[--i] = 0; int neg = v < 0; unsigned long long u = neg ? (unsigned long long)(-v) : (unsigned long long)v; if (!u) b[--i] = '0'; while (u) { b[--i] = '0' + u % 10; u /= 10; } if (neg) b[--i] = '-'; puts_(b + i); }

static int vfmt(char *dst, size_t cap, const char *fmt, va_list ap) {
    size_t o = 0;
    for (const char *p = fmt; *p && o + 1 < cap; p++) {
        if (*p != '%') { dst[o++] = *p; continue; }
        p++;
        int ll = 0;
        if (*p == 'l') { ll = 1; p++; if (*p == 'l') { ll = 2; p++; } }
        if (*p == 's') { const char *s = va_arg(ap, const char *); while (*s && o + 1 < cap) dst[o++] = *s++; }
        else if (*p == 'd' || *p == 'i') { long long v = ll ? va_arg(ap, long long) : va_arg(ap, int); char t[32]; int k = 0; unsigned long long u = v < 0 ? (unsigned long long)(-v) : (unsigned long long)v; if (v < 0) dst[o++] = '-'; if (!u) t[k++] = '0'; while (u) { t[k++] = '0' + u % 10; u /= 10; } while (k && o + 1 < cap) dst[o++] = t[--k]; }
        else if (*p == 'u' || *p == 'x' || *p == 'X') {
            unsigned long long v = ll ? va_arg(ap, unsigned long long) : va_arg(ap, unsigned int);
            const char *H = *p == 'u' ? "0123456789" : "0123456789abcdef";
            unsigned base = *p == 'u' ? 10 : 16;
            char t[32]; int k = 0; if (!v) t[k++] = '0'; while (v) { t[k++] = H[v % base]; v /= base; }
            while (k && o + 1 < cap) dst[o++] = t[--k];
        } else if (*p) dst[o++] = *p;
    }
    dst[o] = 0;
    return (int)o;
}
int snprintf(char *s, size_t n, const char *f, ...) { va_list a; va_start(a, f); int r = vfmt(s, n, f, a); va_end(a); return r; }
int vsnprintf(char *s, size_t n, const char *f, va_list a) { return vfmt(s, n, f, a); }

#include "../App/Sources/C/ry_engine.h"
#include "../App/Sources/C/ry_app_loader.h"
#include "../App/Sources/C/ry_zip.h"
#include "../App/Sources/C/ry_interp.h"
#include "../App/Sources/C/ry_framebuffer.h"

static uint8_t g_ipa[64 * 1024 * 1024];
static uint8_t g_outbuf[65536];

static uint64_t load_file(const char *path, uint8_t *dst, uint64_t cap) {
    HANDLE h = CreateFileA(path, GENERIC_READ, 0, 0, OPEN_EXISTING, 0, 0);
    if (!h) return 0;
    unsigned long hi = 0, sz = GetFileSize(h, &hi);
    uint64_t len = ((uint64_t)hi << 32) | sz;
    if (len > cap) { CloseHandle(h); return 0; }
    unsigned long got = 0;
    if (!ReadFile(h, dst, (unsigned long)len, &got, 0)) got = 0;
    CloseHandle(h);
    return got;
}

static char g_written[512];
static size_t g_written_len;
static int g_progress_calls;
static int g_stop_after = -1;
static int progress_cb(uint64_t insns, uint64_t max_insns, uint64_t pc, void *ctx) {
    (void)insns; (void)max_insns; (void)pc; (void)ctx;
    g_progress_calls++;
    return g_stop_after >= 0 && g_progress_calls > g_stop_after;
}
static int64_t host_write(void *ctx, const char *text, uint64_t len) {
    (void)ctx;
    if (len > sizeof(g_written) - g_written_len - 1) len = sizeof(g_written) - g_written_len - 1;
    memcpy(g_written + g_written_len, text, (size_t)len);
    g_written_len += (size_t)len;
    g_written[g_written_len] = 0;
    return (int64_t)len;
}

void ry_trace(const char *s) { puts_(s); putc_('\n'); }
static int failures;
static void check(int ok, const char *name) {
    puts_(ok ? "PASS " : "FAIL "); puts_(name); putc_('\n');
    if (!ok) failures++;
}

int main(void) {
    g_out = GetStdHandle(-11);
    puts_("=== RyContainer IPA loader regression ===\n");

    uint64_t ipa_len = load_file("mini_test.ipa", g_ipa, sizeof(g_ipa));
    check(ipa_len > 0, "load mini_test.ipa");
    if (!ipa_len) return 1;

    RyZip *z = ry_zip_open(g_ipa, ipa_len);
    check(z != NULL, "zip open");
    check(ry_zip_count(z) == 2, "zip entry count == 2");
    int pl = ry_zip_find(z, "Payload/", "Info.plist");
    int ex = ry_zip_find(z, "Payload/", "Mini");
    check(pl >= 0 && ex >= 0, "zip find Info.plist + Mini");
    uint64_t dlen = 0;
    check(ry_zip_read(z, (uint32_t)ex, g_outbuf, sizeof(g_outbuf), &dlen) == 0, "raw inflate Mini");
    check(dlen == 33024, "inflated size == 33024");
    check(memcmp(g_outbuf, "\xcf\xfa\xed\xfe", 4) == 0, "inflated Mach-O magic");

    RyAppInfo info;
    char exec[128], diag[512];
    memset(exec, 0, sizeof(exec)); memset(diag, 0, sizeof(diag));
    check(ry_app_inspect_ipa(g_ipa, ipa_len, &info, exec, sizeof(exec), diag, sizeof(diag)) == 0,
          "inspect ipa");
    check(strcmp(exec, "Mini") == 0, "CFBundleExecutable from Info.plist == Mini");
    check(info.valid && info.filetype == 2 && info.cpu_type == 0x0100000c, "arm64 MH_EXECUTE");
    check(info.dylib_count == 1 && strstr(info.dylibs[0], "libSystem") != NULL, "dylib list parsed");
    check(info.has_chained_fixups && info.chained_format == 6, "chained fixups format 6");

    RyEngineStatus st;
    int irc = ry_engine_init(1536ull * 1024 * 1024, RY_BACKEND_INTERP, &st);
    check(irc == 0, "engine init");
    RyAppHostIO io; memset(&io, 0, sizeof(io));
    io.write = host_write;
    ry_engine_set_host_io(&io);
    ry_engine_set_progress(progress_cb, 0);
    ry_engine_set_uart(0);
    int rc = ry_engine_run_ipa(g_ipa, ipa_len, 1000000, &st, diag, sizeof(diag));
    check(rc == 0, "run mini IPA to normal exit");
    puts_("diag: "); puts_(diag); putc_('\n');
    puts_("status: "); puts_(st.detail); putc_('\n');
    puts_("output: "); puts_(g_written); putc_('\n');
    check(strcmp(g_written, "HELLO\n") == 0, "SVC_WRITE output == HELLO");
    check(g_progress_calls > 0, "progress callback fired");
    uint64_t fixed = 0;
    memcpy(&fixed, g_ram + 0x20004000, 8);
    puts_("fixed@0x20004000="); hex64(fixed); putc_('\n');
    check(fixed == 0x20000800ull, "chained fixup rebase applied");
    const uint8_t *fb = ry_engine_fb_pixels();
    check(fb && !ry_engine_fb_is_test(), "framebuffer painted by app");
    check(fb && fb[0] == 0xff && fb[1] == 0x44 && fb[2] == 0x33 && fb[3] == 0x22,
          "framebuffer color == 0x223344ff");

    RyEngineLive live;
    ry_engine_live(&live);
    check(live.stage == RY_STAGE_APP && live.insns > 0, "live telemetry");

    /* Unlimited run (max_insns=0) with a cooperative stop from the host. */
    g_progress_calls = 0;
    g_stop_after = 2;
    uint32_t spin = 0x14000000u;   /* b . */
    memcpy(g_ram + 0x10000, &spin, 4);
    int src = ry_engine_run_at(0x10000, 0, &st);
    check(src == RY_ERR_STOPPED, "unlimited run stops cooperatively (rc=-7)");
    check(g_progress_calls == 3, "stop fired on 3rd progress callback");
    check(st.detail[0] != 0 && strstr(st.detail, "rc=-7") != NULL, "stop detail readable");
    g_stop_after = -1;

    /* Real-world IPA parse check (42+ MB ZIP with code signature, assets, etc.) */
    uint64_t real_len = load_file("../../RyBox.ipa", g_ipa, sizeof(g_ipa));
    puts_("real IPA bytes="); dec((long long)real_len); putc_('\n');
    if (real_len > 0) {
        RyAppInfo ri; char rdiag[512];
        int rrc = ry_app_inspect_ipa(g_ipa, real_len, &ri, exec, sizeof(exec), rdiag, sizeof(rdiag));
        puts_("real inspect rc="); dec(rrc); puts_(" exec="); puts_(exec);
        puts_(" cryptid="); dec(ri.encrypted); puts_(" dylibs="); dec(ri.dylib_count);
        puts_(" fixups="); dec((long long)ri.chained_pointers); puts_(" diag="); puts_(rdiag); putc_('\n');
        check(rrc == 0, "real RyBox.ipa inspect");
        check(strcmp(exec, "RyBox") == 0, "binary plist CFBundleExecutable == RyBox");
        check(ri.is_fat == 0 && ri.cpu_type == 0x0100000c, "real IPA arm64 slice");
        char dname[256], bid[256];
        memset(dname, 0, sizeof(dname)); memset(bid, 0, sizeof(bid));
        check(ry_app_meta_from_ipa(g_ipa, real_len, dname, sizeof(dname), bid, sizeof(bid)) == 0,
              "real IPA meta from binary plist");
        puts_("meta name="); puts_(dname); puts_(" id="); puts_(bid); putc_('\n');
        check(strcmp(bid, "ai.flex.rybox") == 0 || bid[0] != 0, "bundle id present");
        uint8_t *icon = 0; uint64_t icon_len = 0; char icon_name[128];
        int ic = ry_app_icon_from_ipa(g_ipa, real_len, &icon, &icon_len, icon_name, sizeof(icon_name));
        puts_("icon rc="); dec(ic); puts_(" len="); dec((long long)icon_len); putc_('\n');
        check(ic == 0 && icon_len > 100 && icon && icon[0] == 0x89, "RyBox icon PNG extracted");
        /* CgBI PNGs put IHDR after the private CgBI chunk; scan for it. */
        uint32_t icon_dim = 0;
        if (icon_len >= 64 && memcmp(icon, "\x89PNG\r\n\x1a\n", 8) == 0) {
            for (uint64_t p = 8; p + 16 <= 64; p += 4) {
                if (memcmp(icon + p, "IHDR", 4) == 0) {
                    icon_dim = ((uint32_t)icon[p + 4] << 24) |
                               ((uint32_t)icon[p + 5] << 16) |
                               ((uint32_t)icon[p + 6] << 8) | icon[p + 7];
                    break;
                }
            }
        }
        check(icon_dim == 152, "RyBox iPad icon 152x152 selected");
        free(icon);
    }

    /* FAT_MAGIC_64 + binary plist + multi-icon regression (mimics real IPAs) */
    uint64_t fat_len = load_file("fat64_test.ipa", g_ipa, sizeof(g_ipa));
    check(fat_len > 0, "load fat64_test.ipa");
    if (fat_len > 0) {
        RyAppInfo fi; char fdiag[512], fexec[128], dname[256], bid[256];
        RyZip *fz = ry_zip_open(g_ipa, fat_len);
        int fe = fz ? ry_zip_find(fz, "Payload/TestApp.app/TestApp", NULL) : -1;
        uint64_t fmlen = 0;
        if (fe >= 0 && ry_zip_read(fz, (uint32_t)fe, g_ram, 1ull << 20, &fmlen) == 0 && fmlen >= 8) {
            uint32_t fm = (uint32_t)g_ram[0] | ((uint32_t)g_ram[1] << 8) |
                          ((uint32_t)g_ram[2] << 16) | ((uint32_t)g_ram[3] << 24);
            puts_("fat64 exec magic="); hex64(fm); puts_(" len="); dec((long long)fmlen); putc_('\n');
        }
        ry_zip_close(fz);
        memset(fexec, 0, sizeof(fexec)); memset(fdiag, 0, sizeof(fdiag));
        memset(dname, 0, sizeof(dname)); memset(bid, 0, sizeof(bid));
        int frc = ry_app_inspect_ipa(g_ipa, fat_len, &fi, fexec, sizeof(fexec), fdiag, sizeof(fdiag));
        puts_("fat64 inspect rc="); dec(frc); puts_(" exec="); puts_(fexec);
        puts_(" diag="); puts_(fdiag); putc_('\n');
        check(frc == 0 && strcmp(fexec, "TestApp") == 0, "fat64 binary plist inspect");
        check(fi.is_fat == 1 && fi.cpu_type == 0x0100000c && fi.filetype == 2,
              "fat64 arm64 slice selected (not arm64e)");
        check(ry_app_meta_from_ipa(g_ipa, fat_len, dname, sizeof(dname), bid, sizeof(bid)) == 0 &&
              strcmp(dname, "WeChatTest") == 0 && strcmp(bid, "local.testapp") == 0,
              "fat64 meta display name + bundle id");
        uint8_t *icon = 0; uint64_t icon_len = 0; char icon_name[128];
        int ic = ry_app_icon_from_ipa(g_ipa, fat_len, &icon, &icon_len, icon_name, sizeof(icon_name));
        check(ic == 0 && icon_len >= 24 && icon &&
              (((uint32_t)icon[16] << 24) | ((uint32_t)icon[17] << 16) |
               ((uint32_t)icon[18] << 8) | icon[19]) == 167,
              "fat64 best iPad icon 167x167 selected");
        free(icon);
    }

    /* arm64e chained fixups (format 9): plain rebase + auth rebase + bind. */
    uint64_t a64_len = load_file("arm64e_fixups_test.ipa", g_ipa, sizeof(g_ipa));
    check(a64_len > 0, "load arm64e_fixups_test.ipa");
    if (a64_len > 0) {
        RyAppInfo ai; char adiag[512], aexec[128];
        memset(adiag, 0, sizeof(adiag)); memset(aexec, 0, sizeof(aexec));
        puts_("CALL inspect arm64e\n");
        int arc = ry_app_inspect_ipa(g_ipa, a64_len, &ai, aexec, sizeof(aexec), adiag, sizeof(adiag));
        puts_("DONE inspect arm64e\n");
        puts_("arm64e inspect rc="); dec(arc); puts_(" fmt="); dec(ai.chained_format);
        puts_(" ptrs="); dec((long long)ai.chained_pointers);
        puts_(" binds="); dec((long long)ai.chained_binds); putc_('\n');
        check(arc == 0 && ai.chained_format == 9, "arm64e fixups format 9");
        check(ai.chained_pointers == 3 && ai.chained_binds == 1,
              "arm64e plain/auth rebase + bind decoded");
        RyAppLoad aload; char ldiag[512], lexec[128];
        static RyDyldThunk test_thunks[64];
        memset(ldiag, 0, sizeof(ldiag)); memset(lexec, 0, sizeof(lexec));
        memset(&aload, 0, sizeof(aload));
        aload.thunks = test_thunks; aload.thunk_cap = 64;
        int lrc = ry_app_load_ipa(g_ipa, a64_len, g_ram, 1536ull * 1024 * 1024,
                                  0x20000000ull, &aload, lexec, sizeof(lexec),
                                  ldiag, sizeof(ldiag));
        check(lrc == 0 && aload.fixups == 3, "arm64e fixups load rc=0");
        if (lrc == 0) {
            uint64_t s0 = *(uint64_t *)(g_ram + 0x20004000);
            uint64_t s1 = *(uint64_t *)(g_ram + 0x20004008);
            uint64_t s2 = *(uint64_t *)(g_ram + 0x20004010);
            puts_("arm64e ram slot0="); hex64(s0);
            puts_(" slot1="); hex64(s1);
            puts_(" slot2="); hex64(s2); putc_('\n');
            check(s0 == 0x20000800ull, "arm64e plain rebase written to guest RAM");
            check(s1 == 0x20001000ull, "arm64e auth rebase written to guest RAM");
            check(s2 == 0x70000000ull, "arm64e bind rewritten to dyld thunk VA");
            check(aload.thunk_count == 1 && strcmp(aload.first_symbol, "_objc_msgSend") == 0,
                  "dyld first imported symbol resolved");
        }
        RyZip *az = ry_zip_open(g_ipa, a64_len);
        int ae = az ? ry_zip_find(az, "Payload/Arm64e.app/", "Arm64e") : -1;
        uint64_t alen = 0;
        if (ae >= 0 && ry_zip_read(az, (uint32_t)ae, g_outbuf, sizeof(g_outbuf), &alen) == 0) {
            char sname[160], sdylib[192]; int32_t sadd = 0;
            int rc0 = ry_app_import_symbol(g_outbuf, alen, 0, sname, sizeof(sname),
                                           sdylib, sizeof(sdylib), &sadd);
            puts_("dyld import[0]="); puts_(sname); puts_(" @"); puts_(sdylib); putc_('\n');
            check(rc0 == 0 && strcmp(sname, "_malloc") == 0 &&
                  strcmp(sdylib, "/usr/lib/libSystem.B.dylib") == 0,
                  "dyld import ordinal 0 -> _malloc");
            int rc1 = ry_app_import_symbol(g_outbuf, alen, 1, sname, sizeof(sname),
                                           sdylib, sizeof(sdylib), &sadd);
            check(rc1 == 0 && strcmp(sname, "_objc_msgSend") == 0,
                  "dyld import ordinal 1 -> _objc_msgSend");
        }
        ry_zip_close(az);
    }

    /* Sileo.ipa: many bundled images, must still pick the real AppIcon. */
    uint64_t sileo_len = load_file("../../ContainerApp/preinstalled/Sileo.ipa", g_ipa, sizeof(g_ipa));
    if (sileo_len > 0) {
        uint8_t *icon = 0; uint64_t icon_len = 0; char icon_name[128];
        int ic = ry_app_icon_from_ipa(g_ipa, sileo_len, &icon, &icon_len, icon_name, sizeof(icon_name));
        check(ic == 0 && icon_len > 1000 && icon && icon[0] == 0x89, "Sileo icon PNG extracted");
        free(icon);
    }

    ry_engine_shutdown();
    puts_("=== RESULT failures="); dec(failures); putc_('\n');
    return failures ? 1 : 0;
}
