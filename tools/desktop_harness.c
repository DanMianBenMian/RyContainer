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
#include "../App/Sources/C/ry_framebuffer.h"
#include "../App/Sources/C/ry_userspace_abi.h"
#include "../App/Sources/C/ry_rootfs.h"

static uint8_t g_ipa[64 * 1024 * 1024];
static uint8_t g_icon[64 * 64 * 4];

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

static const uint8_t *app_bytes(uint32_t idx, uint64_t *len, void *ctx) {
    (void)idx; (void)ctx;
    *len = load_file("../../ContainerApp/preinstalled/Sileo.ipa", g_ipa, sizeof(g_ipa));
    return *len ? g_ipa : 0;
}

static void uart_sink(char c) { putc_(c); }

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    g_out = GetStdHandle(-11);
    puts_("=== RyContainer v16 guest userspace ===\n");
    ry_engine_set_uart(uart_sink);
    RyVfsHost vfs;
    ry_vfs_mem_init(&vfs);
    ry_engine_set_vfs_host(&vfs);
    RyEngineStatus st;
    int rc = ry_engine_init(1536ull * 1024 * 1024, RY_BACKEND_INTERP, &st);
    puts_("init rc="); dec(rc); putc_('\n');
    if (rc) return 1;
    ry_engine_set_app_bytes(app_bytes, 0);

    for (int i = 0; i < (int)sizeof(g_icon); i += 4) {
        g_icon[i] = (uint8_t)(i / 1024);
        g_icon[i + 1] = (uint8_t)((i / 4) % 256);
        g_icon[i + 2] = 220;
        g_icon[i + 3] = 255;
    }
    RyUsAppDesc apps[2];
    memset(apps, 0, sizeof(apps));
    strcpy(apps[0].name, "WeChat");
    apps[0].color = 0x07c160ff;
    apps[0].icon_rgba = g_icon;
    strcpy(apps[1].name, "Sileo");
    apps[1].color = 0x3aa4f0ff;
    apps[1].icon_rgba = g_icon;
    rc = ry_engine_desktop_set_apps(apps, 2);
    puts_("set_apps rc="); dec(rc); putc_('\n');

    rc = ry_engine_start_desktop();
    puts_("start_desktop rc="); dec(rc); putc_('\n');
    if (rc) return 2;

    ry_userspace_run(200000ull);
    puts_("userspace insns="); dec((long long)ry_engine_userspace_insns());
    puts_(" active="); dec(ry_engine_desktop_active()); putc_('\n');

    const uint8_t *fb = ry_engine_fb_pixels();
    unsigned nonblack = 0;
    for (int i = 0; i < 1024 * 768 * 4; i += 4)
        if (fb[i] || fb[i + 1] || fb[i + 2]) nonblack++;
    puts_("fb nonblack pixels="); dec(nonblack); putc_('\n');

    ry_engine_desktop_touch(124, 190, RY_TOUCH_DOWN, 1);
    ry_engine_desktop_touch(124, 190, RY_TOUCH_UP, 1);
    ry_userspace_run(400000ull);
    puts_("active_app="); dec((long long)ry_engine_desktop_active_app()); putc_('\n');

    ry_engine_shutdown();
    puts_("DONE\n");
    return nonblack > 100000 ? 0 : 3;
}
