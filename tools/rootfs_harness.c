/* Local regression harness for the complete guest OS rootfs + pid 1 launchd
 * + SpringBoard desktop. Build: RY_HARNESS=rootfs_harness bash tools/build_local.sh
 */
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
extern int CreateDirectoryA(const char *, void *);
extern unsigned long GetFileAttributesA(const char *);
extern int DeleteFileA(const char *);
extern int RemoveDirectoryA(const char *);
extern int SetFilePointer(HANDLE, long, long *, unsigned long);
extern int SetEndOfFile(HANDLE);
extern int GetFileSizeEx(HANDLE, long long *);
extern HANDLE FindFirstFileA(const char *, void *);
extern int FindNextFileA(HANDLE, void *);
extern int FindClose(HANDLE);
extern int GetFileAttributesExA(const char *, int, void *);
extern unsigned long GetLastError(void);
#define GENERIC_READ 0x80000000u
#define GENERIC_WRITE 0x40000000u
#define OPEN_EXISTING 3u
#define OPEN_ALWAYS 4u
#define FILE_END 2u
#define INVALID_HANDLE_VALUE ((HANDLE)(long long)-1)
#define FILE_ATTRIBUTE_DIRECTORY 0x10u
#define INVALID_FILE_ATTRIBUTES 0xffffffffu

static HANDLE g_out;
static void puts_(const char *s) { unsigned long n = 0; WriteFile(g_out, s, (unsigned long)strlen(s), &n, 0); }
static void putc_(char c) { unsigned long n = 0; WriteFile(g_out, &c, 1, &n, 0); }
static void dec(long long v) { char b[24]; int i = 24; b[--i] = 0; int neg = v < 0; unsigned long long u = neg ? (unsigned long long)(-v) : (unsigned long long)v; if (!u) b[--i] = '0'; while (u) { b[--i] = '0' + u % 10; u /= 10; } if (neg) b[--i] = '-'; puts_(b + i); }
static void hex64(unsigned long long v) { const char *H = "0123456789abcdef"; char b[19]; b[0]='0'; b[1]='x'; for (int i=0;i<16;i++) b[2+i]=H[(v>>(60-4*i))&0xf]; b[18]=0; puts_(b); }
static int progress_cb(unsigned long long insns, unsigned long long max, unsigned long long pc, void *ctx) {
    (void)max; (void)ctx;
    puts_("[prog insns="); dec((long long)insns); puts_(" pc="); hex64(pc); puts_("]\n");
    return 0;
}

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

static uint8_t g_icon[64 * 64 * 4];
static HANDLE g_fds[64];

static void host_path(const char *rel, char *out, size_t cap) {
    size_t w = 0;
    const char *p = "rootfs_test";
    while (*p && w + 1 < cap) out[w++] = *p++;
    if (rel && *rel) {
        out[w++] = '\\';
        while (*rel && w + 1 < cap) { out[w++] = (*rel == '/') ? '\\' : *rel; rel++; }
    }
    out[w] = 0;
}

static int win_open(void *ctx, const char *path, uint32_t flags, uint64_t *out_len) {
    (void)ctx;
    char p[512]; host_path(path, p, sizeof(p));
    unsigned long access = GENERIC_READ | ((flags & 5) ? GENERIC_WRITE : 0);
    unsigned long disp = (flags & RY_VFS_F_CREATE) ? OPEN_ALWAYS : OPEN_EXISTING;
    HANDLE h = CreateFileA(p, access, 0, 0, disp, 0, 0);
    if (h == INVALID_HANDLE_VALUE) return RY_VFS_ERR_NOENT;
    if (flags & RY_VFS_F_TRUNC) SetEndOfFile(h);
    if (flags & RY_VFS_F_APPEND) SetFilePointer(h, 0, 0, FILE_END);
    for (int fd = 0; fd < 64; fd++) {
        if (!g_fds[fd]) {
            g_fds[fd] = h;
            if (out_len) { long long sz = 0; GetFileSizeEx(h, &sz); *out_len = (uint64_t)sz; }
            return fd;
        }
    }
    CloseHandle(h);
    return RY_VFS_ERR_FULL;
}
static int win_close(void *ctx, int fd) {
    (void)ctx;
    if (fd < 0 || fd >= 64 || !g_fds[fd]) return RY_VFS_ERR_IO;
    CloseHandle(g_fds[fd]); g_fds[fd] = 0; return RY_VFS_OK;
}
static int64_t win_read(void *ctx, int fd, void *buf, uint64_t len) {
    (void)ctx;
    if (fd < 0 || fd >= 64 || !g_fds[fd]) return RY_VFS_ERR_IO;
    unsigned long got = 0;
    if (!ReadFile(g_fds[fd], buf, (unsigned long)len, &got, 0)) return RY_VFS_ERR_IO;
    return (int64_t)got;
}
static int64_t win_write(void *ctx, int fd, const void *buf, uint64_t len) {
    (void)ctx;
    if (fd < 0 || fd >= 64 || !g_fds[fd]) return RY_VFS_ERR_IO;
    unsigned long put = 0;
    if (!WriteFile(g_fds[fd], buf, (unsigned long)len, &put, 0)) return RY_VFS_ERR_IO;
    return (int64_t)put;
}
static int win_stat(void *ctx, const char *path, RyVfsStat *out) {
    (void)ctx;
    char p[512]; host_path(path, p, sizeof(p));
    unsigned long a = GetFileAttributesA(p);
    if (a == INVALID_FILE_ATTRIBUTES) return RY_VFS_ERR_NOENT;
    HANDLE h = CreateFileA(p, GENERIC_READ, 0, 0, OPEN_EXISTING, 0, 0);
    long long sz = 0;
    if (h != INVALID_HANDLE_VALUE) { GetFileSizeEx(h, &sz); CloseHandle(h); }
    if (out) { out->size = (uint64_t)sz; out->is_dir = (a & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0; out->mtime = 0; }
    return RY_VFS_OK;
}
static int win_mkdir(void *ctx, const char *path) {
    (void)ctx;
    char p[512]; host_path(path, p, sizeof(p));
    if (CreateDirectoryA(p, 0)) return RY_VFS_OK;
    unsigned long a = GetFileAttributesA(p);
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) return RY_VFS_ERR_EXIST;
    return RY_VFS_ERR_IO;
}
static int win_unlink(void *ctx, const char *path) {
    (void)ctx;
    char p[512]; host_path(path, p, sizeof(p));
    if (DeleteFileA(p) || RemoveDirectoryA(p)) return RY_VFS_OK;
    return RY_VFS_ERR_NOENT;
}
static int win_list(void *ctx, const char *path, RyVfsEntry *out, uint32_t cap) {
    (void)ctx;
    char p[512], pat[520];
    host_path(path, p, sizeof(p));
    snprintf(pat, sizeof(pat), "%s\\*", p);
    char buf[320];   /* WIN32_FIND_DATAA: cFileName at offset 44 */
    HANDLE h = FindFirstFileA(pat, buf);
    if (h == INVALID_HANDLE_VALUE) return RY_VFS_ERR_NOENT;
    uint32_t count = 0;
    do {
        const char *name = buf + 44;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
        if (count >= cap) break;
        char child[560];
        snprintf(child, sizeof(child), "%s\\%s", p, name);
        unsigned long a = GetFileAttributesA(child);
        memset(&out[count], 0, sizeof(out[count]));
        uint32_t n = (uint32_t)strlen(name);
        if (n >= sizeof(out[count].name)) n = (uint32_t)sizeof(out[count].name) - 1;
        memcpy(out[count].name, name, n);
        out[count].is_dir = (a & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
        out[count].size = 0;
        count++;
    } while (FindNextFileA(h, buf));
    FindClose(h);
    return (int)count;
}

static const uint8_t *app_bytes(uint32_t idx, uint64_t *len, void *ctx) {
    (void)idx; (void)ctx;
    *len = 0; return 0;
}
static void uart_sink(char c) { putc_(c); }

static unsigned nonblack(void) {
    const uint8_t *fb = ry_engine_fb_pixels();
    unsigned n = 0;
    for (int i = 0; i < 1024 * 768 * 4; i += 4)
        if (fb[i] || fb[i + 1] || fb[i + 2]) n++;
    return n;
}

int main(void) {
    g_out = GetStdHandle(-11);
    puts_("=== RyContainer v16 rootfs + launchd + SpringBoard ===\n");
    RyVfsHost host;
    memset(&host, 0, sizeof(host));
    host.open = win_open; host.close = win_close; host.read = win_read; host.write = win_write;
    host.stat = win_stat; host.mkdir = win_mkdir; host.unlink = win_unlink; host.list = win_list;
    ry_engine_set_vfs_host(&host);
    ry_engine_set_uart(uart_sink);

    RyEngineStatus st;
    int rc = ry_engine_init(1536ull * 1024 * 1024, RY_BACKEND_INTERP, &st);
    puts_("init rc="); dec(rc); putc_('\n');
    if (rc) return 1;
    RyRootfs *r = ry_engine_rootfs();
    puts_("rootfs="); dec(r ? 1 : 0); putc_('\n');
    if (!r) return 2;

    /* Path canonicalisation + symlink checks */
    char canon[256];
    rc = ry_rootfs_resolve(r, "/etc/../var/mobile/./Documents/a.txt", canon, sizeof(canon));
    puts_("resolve="); puts_(rc == 0 ? canon : "FAIL"); putc_('\n');
    if (rc != 0 || strcmp(canon, "/private/var/mobile/Documents/a.txt") != 0) return 3;
    rc = ry_rootfs_resolve(r, "/var/../../../../etc/passwd", canon, sizeof(canon));
    if (rc != 0 || strcmp(canon, "/private/etc/passwd") != 0) return 4;

    /* Virtual procfs + devfs */
    RyVfsStat vst;
    rc = ry_rootfs_stat(r, "/proc/version", &vst);
    if (rc != 0) return 5;
    char vbuf[128]; uint64_t vn = 0;
    int vfd = ry_rootfs_open(r, "/proc/version", RY_O_RDONLY, 0);
    ry_rootfs_read(r, vfd, vbuf, 120);
    ry_rootfs_close(r, vfd);
    puts_("procfs: "); puts_(vbuf);

    ry_engine_set_app_bytes(app_bytes, 0);
    for (int i = 0; i < (int)sizeof(g_icon); i += 4) {
        g_icon[i] = 32; g_icon[i + 1] = 140; g_icon[i + 2] = 240; g_icon[i + 3] = 255;
    }
    RyUsAppDesc apps[2]; memset(apps, 0, sizeof(apps));
    strcpy(apps[0].name, "WeChat"); apps[0].color = 0x07c160ff; apps[0].icon_rgba = g_icon;
    strcpy(apps[1].name, "Sileo"); apps[1].color = 0xeb5c2aff; apps[1].icon_rgba = g_icon;
    ry_engine_desktop_set_apps(apps, 2);

    rc = ry_engine_start_desktop();
    puts_("start_desktop rc="); dec(rc); putc_('\n');
    if (rc) return 6;

    ry_userspace_run(600000ull);
    puts_("userspace insns="); dec((long long)ry_engine_userspace_insns());
    puts_(" active="); dec(ry_engine_desktop_active()); putc_('\n');
    unsigned nb = nonblack();
    puts_("fb nonblack pixels="); dec(nb); putc_('\n');
    if (nb < 100000) return 7;

    /* Tap Settings icon (grid slot 0) */
    ry_engine_desktop_touch(110, 145, RY_TOUCH_DOWN, 1);
    ry_engine_desktop_touch(110, 145, RY_TOUCH_UP, 1);
    ry_userspace_run(200000ull);
    puts_("after settings tap nonblack="); dec(nonblack()); putc_('\n');

    /* Tap Files icon (grid slot 1) */
    ry_engine_desktop_touch(306, 145, RY_TOUCH_DOWN, 1);
    ry_engine_desktop_touch(306, 145, RY_TOUCH_UP, 1);
    ry_userspace_run(200000ull);
    puts_("after files tap nonblack="); dec(nonblack()); putc_('\n');

    /* Persistence check via rootfs API */
    int pfd = ry_rootfs_open(r, "/private/var/mobile/Documents/persist.txt",
                             RY_O_WRONLY | RY_O_CREAT | RY_O_TRUNC, 0);
    if (pfd < 0) return 8;
    ry_rootfs_write(r, pfd, "RYOS-PERSIST-OK", 15);
    ry_rootfs_close(r, pfd);
    char back[32];
    pfd = ry_rootfs_open(r, "/private/var/mobile/Documents/persist.txt", RY_O_RDONLY, 0);
    if (pfd < 0) return 8;
    int64_t blen = ry_rootfs_read(r, pfd, back, sizeof(back) - 1);
    ry_rootfs_close(r, pfd);
    if (blen <= 0) return 9;
    back[blen] = 0;
    puts_("persist: "); puts_(back); putc_('\n');
    if (strcmp(back, "RYOS-PERSIST-OK") != 0) return 9;

    /* SpringBoard checkInPorts / setHasFinishedLaunching state file. */
    RyVfsStat rst;
    if (ry_rootfs_stat(r, "/private/var/run/com.apple.springboard.services", &rst) != 0)
        return 10;
    puts_("springboard ready file OK\n");

    /* GSEvent routing to a foreground third-party app. */
    ry_userspace_app_push(((uint64_t)RY_TOUCH_DOWN << 32) | ((uint64_t)123 << 16) | 456, 1);
    uint64_t ev = 0, eid = 0;
    if (!ry_userspace_app_input(&ev, &eid) ||
        ev != (((uint64_t)RY_TOUCH_DOWN << 32) | ((uint64_t)123 << 16) | 456) || eid != 1)
        return 11;
    puts_("app input route OK\n");

    ry_engine_shutdown();
    puts_("DONE\n");
    return 0;
}
