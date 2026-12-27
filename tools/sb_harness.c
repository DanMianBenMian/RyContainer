/* Local Windows harness: execute the REAL 27b2 SpringBoard launcher against
 * the real 5.23 GB DSC + export index inside the arm64 interpreter.
 * No Xcode / no iPad needed; used to find the minimal missing ABI set. */
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>

#include "ry_dsc.h"
#include "ry_pager.h"
#include "ry_app_loader.h"
#include "ry_interp.h"
#include "ry_mach.h"

extern void *CreateFileA(const char *, unsigned, unsigned, void *, unsigned, unsigned, void *);
extern int ReadFile(void *, void *, unsigned, unsigned *, void *);
extern int WriteFile(void *, const void *, unsigned, unsigned *, void *);
extern void CloseHandle(void *);
extern void *GetStdHandle(unsigned);
extern unsigned GetEnvironmentVariableA(const char *, char *, unsigned);
extern void *VirtualAlloc(void *, uint64_t, unsigned, unsigned);
extern int VirtualFree(void *, uint64_t, unsigned);

#define MEM_COMMIT   0x1000u
#define MEM_RESERVE  0x2000u
#define PAGE_READWRITE 0x04u
#define STD_OUTPUT_HANDLE ((unsigned)-11)
#define INVALID_HANDLE_VALUE ((void *)-1)
#define GENERIC_READ 0x80000000u
#define FILE_SHARE_READ 1u
#define OPEN_EXISTING 3u
#define FILE_ATTRIBUTE_NORMAL 0x80u

static unsigned char *g_heap;
static unsigned g_heap_off;
void *calloc(size_t n, size_t s) {
    if (!g_heap) g_heap = (unsigned char *)VirtualAlloc(NULL, 256u << 20,
                                                        MEM_COMMIT, PAGE_READWRITE);
    if (!g_heap) return 0;
    size_t total = n * s;
    unsigned char *p = g_heap + g_heap_off;
    g_heap_off = (unsigned)((g_heap_off + total + 15u) & ~15ull);
    if (g_heap_off > (256u << 20)) return 0;
    memset(p, 0, total);
    return p;
}
void *malloc(size_t n) { return calloc(n, 1); }
void free(void *p) { (void)p; }
void *memcpy(void *d, const void *s, size_t n) {
    unsigned char *a = d; const unsigned char *b = s;
    for (size_t i = 0; i < n; i++) a[i] = b[i];
    return d;
}
void *memset(void *d, int c, size_t n) {
    unsigned char *a = d;
    for (size_t i = 0; i < n; i++) a[i] = (unsigned char)c;
    return d;
}
int memcmp(const void *a, const void *b, size_t n) {
    const unsigned char *x = a, *y = b;
    for (size_t i = 0; i < n; i++) if (x[i] != y[i]) return (int)x[i] - (int)y[i];
    return 0;
}
size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}
char *strcpy(char *d, const char *s) { while ((*d++ = *s++)) {} return d; }
char *strchr(const char *s, int c) {
    while (*s) { if (*s == (char)c) return (char *)s; s++; }
    return c == 0 ? (char *)s : NULL;
}
void *memmove(void *d, const void *s, size_t n) {
    uint8_t *a = d; const uint8_t *b = s;
    if (a <= b) for (size_t i = 0; i < n; i++) a[i] = b[i];
    else for (size_t i = n; i > 0; i--) a[i - 1] = b[i - 1];
    return d;
}
int strncmp(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i]) return (int)(unsigned char)a[i] - (unsigned char)b[i];
        if (!a[i]) return 0;
    }
    return 0;
}
char *strncpy(char *d, const char *s, size_t n) {
    size_t i = 0;
    for (; i < n && s[i]; i++) d[i] = s[i];
    for (; i < n; i++) d[i] = 0;
    return d;
}
char *strstr(const char *h, const char *n) {
    if (!*n) return (char *)h;
    for (; *h; h++) {
        const char *a = h, *b = n;
        while (*a && *b && *a == *b) { a++; b++; }
        if (!*b) return (char *)h;
    }
    return 0;
}
double ldexp(double x, int n) {
    double r = 1;
    if (n > 0) for (int i = 0; i < n; i++) r *= 2;
    else for (int i = 0; i < n; i++) r *= 0.5;
    return x * r;
}
int _fltused = 0; int isnan(double x) { return x != x; }
static int vfmt(char *dst, size_t cap, const char *fmt, va_list ap) {
    size_t o = 0;
    for (const char *p = fmt; *p && o + 1 < cap; p++) {
        if (*p != '%') { dst[o++] = *p; continue; }
        p++;
        int ll = 0;
        if (*p == 'l') { ll = 1; p++; if (*p == 'l') { ll = 2; p++; } }
        if (*p == 's') { const char *s = va_arg(ap, const char *); while (*s && o + 1 < cap) dst[o++] = *s++; }
        else if (*p == 'd' || *p == 'i') {
            long long v = ll ? va_arg(ap, long long) : va_arg(ap, int);
            char t[32]; int k = 0; unsigned long long u = v < 0 ? (unsigned long long)(-v) : (unsigned long long)v;
            if (v < 0) dst[o++] = '-';
            if (!u) t[k++] = '0';
            while (u) { t[k++] = '0' + u % 10; u /= 10; }
            while (k && o + 1 < cap) dst[o++] = t[--k];
        } else if (*p == 'u' || *p == 'x' || *p == 'X') {
            unsigned long long v = ll ? va_arg(ap, unsigned long long) : va_arg(ap, unsigned int);
            const char *H = *p == 'u' ? "0123456789" : "0123456789abcdef";
            unsigned base = *p == 'u' ? 10 : 16;
            char t[32]; int k = 0; if (!v) t[k++] = '0';
            while (v) { t[k++] = H[v % base]; v /= base; }
            while (k && o + 1 < cap) dst[o++] = t[--k];
        } else if (*p) dst[o++] = *p;
    }
    dst[o] = 0;
    return (int)o;
}
int snprintf(char *s, size_t n, const char *f, ...) { va_list a; va_start(a, f); int r = vfmt(s, n, f, a); va_end(a); return r; }
int vsnprintf(char *s, size_t n, const char *f, va_list a) { return vfmt(s, n, f, a); }

static void emit(const char *s) {
    unsigned n = (unsigned)strlen(s), w = 0;
    WriteFile((void *)GetStdHandle(STD_OUTPUT_HANDLE), s, n, &w, 0);
}
static void emit_u64(uint64_t v) {
    char b[32]; int i = 0;
    if (!v) { emit("0"); return; }
    while (v) { b[i++] = (char)('0' + (v % 10)); v /= 10; }
    while (i) { char c[2] = { b[--i], 0 }; emit(c); }
}
static void emit_hex(uint64_t v) {
    char b[24]; int i = 0;
    if (!v) { emit("0"); return; }
    while (v) { b[i++] = "0123456789abcdef"[v & 15]; v >>= 4; }
    emit("0x");
    while (i) { char c[2] = { b[--i], 0 }; emit(c); }
}
static void emit_line(const char *tag, uint64_t v, int hex) {
    emit(tag);
    if (hex) emit_hex(v); else emit_u64(v);
    emit("\n");
}

typedef struct {
    uint64_t Internal;
    uint64_t InternalHigh;
    unsigned Offset;
    unsigned OffsetHigh;
    uint64_t hEvent;
} OVERLAPPED_LOCAL;

static char g_dir[512];
static void *g_files[RY_DSC_MAX_FILES];
static uint8_t *g_sparse;
static uint8_t g_bitmap[0x300000000ull / RY_PAGE_SIZE / 8u];
static RyDsc g_dsc;
static RyPager g_pager;
static RyInterp g_in;
static RyMach g_mach;

static int commit_page(void *ctx, uint64_t page_va) {
    (void)ctx;
    return VirtualAlloc(g_sparse + page_va, RY_PAGE_SIZE, MEM_COMMIT, PAGE_READWRITE) != NULL;
}
static int file_read(void *ctx, uint32_t fi, uint64_t off, void *buf, uint32_t len) {
    (void)ctx;
    if (fi >= RY_DSC_MAX_FILES || !g_files[fi]) return 0;
    OVERLAPPED_LOCAL ov;
    memset(&ov, 0, sizeof(ov));
    ov.Offset = (unsigned)(off & 0xffffffffu);
    ov.OffsetHigh = (unsigned)(off >> 32);
    unsigned got = 0;
    if (!ReadFile(g_files[fi], buf, len, &got, &ov)) return 0;
    return got == len;
}
static uint64_t dsc_resolver(void *ctx, const char *name,
                             const char *dylib, int32_t addend) {
    (void)ctx; (void)dylib; (void)addend;
    uint64_t va = 0;
    return ry_dsc_symbol(&g_dsc, name, &va) ? va : 0;
}

static uint32_t g_trap_hist[128];
static uint64_t g_svc_count;
static uint32_t g_mach_next_port = 0x400u;
static uint64_t g_mach_vm_heap = 0x40000000ull;
static uint32_t g_msg_log_count;

static uint32_t mach_alloc_port(void) { return g_mach_next_port++; }

static int guest_put32(RyInterp *in, uint64_t va, uint32_t v) {
    if (!ry_ensure_page(in, va) || va + 4 > in->mem_size) return 0;
    memcpy(in->mem + va, &v, 4);
    return 1;
}
static int guest_get32(RyInterp *in, uint64_t va, uint32_t *out) {
    if (!ry_ensure_page(in, va) || va + 4 > in->mem_size) return 0;
    memcpy(out, in->mem + va, 4);
    return 1;
}

/* Delegate to the production ry_mach trap layer, with lightweight tracing. */
static int svc_probe(RyInterp *in, unsigned imm, void *ctx) {
    (void)ctx; (void)imm;
    g_svc_count++;
    uint64_t *x = in->cpu.x;
    int64_t num = (int64_t)x[16];
    if (num >= 0) { x[0] = (uint64_t)-1; return 0; }
    if (-num >= 0 && -num < 128) g_trap_hist[-num]++;
    if (g_msg_log_count < 20 && (num == -47 || num == -31 || num == -32)) {
        g_msg_log_count++;
        emit("  MSG trap="); emit_u64((uint64_t)(-num));
        if (num == -47) {
            emit(" opt="); emit_hex(x[1]);
            emit(" rport="); emit_hex((uint32_t)x[3]);
            emit(" lport="); emit_hex((uint32_t)(x[3] >> 32));
            emit(" id="); emit_u64((uint32_t)(x[4] >> 32));
            emit(" rcv="); emit_hex((uint32_t)(x[5] >> 32));
        }
        emit(" -> lr="); emit_hex(x[30]); emit("\n");
    }
    if (ry_mach_trap(&g_mach, in, num)) return 0;
    if (g_svc_count <= 300) {
        emit("  UNHANDLED MACH TRAP -"); emit_u64((uint64_t)(-num));
        emit(" at "); emit_hex(in->cpu.pc - 4); emit("\n");
    }
    x[0] = 0x10000003ull; /* MACH_SEND_INVALID_DEST */
    return 0;
}

extern int GetFileSizeEx(void *, int64_t *);
static uint8_t *read_all(const char *path, uint64_t *out_len) {
    void *fh = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, 0,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, 0);
    emit("READ "); emit(path); emit("\n");
    if (fh == INVALID_HANDLE_VALUE) return NULL;
    int64_t sz = 0;
    if (!GetFileSizeEx(fh, &sz) || sz <= 0) { CloseHandle(fh); return NULL; }
    emit("  size="); emit_u64((uint64_t)sz); emit("\n");
    uint8_t *b = (uint8_t *)VirtualAlloc(NULL, (uint64_t)sz, MEM_COMMIT, PAGE_READWRITE);
    if (!b) { CloseHandle(fh); return NULL; }
    unsigned off = 0, got = 0;
    while (off < (unsigned)sz) {
        unsigned chunk = (unsigned)sz - off;
        if (!ReadFile(fh, b + off, chunk, &got, 0) || !got) {
            CloseHandle(fh); return NULL;
        }
        off += got;
    }
    CloseHandle(fh);
    *out_len = (uint64_t)sz;
    return b;
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    const char *sb_path = "SpringBoard";
    const char *hash_path = "E:\\b2_analysis\\dsc_extract\\dsc_exports.hash.bin";

    unsigned dlen = GetEnvironmentVariableA("RY_DSC_DIR", g_dir, sizeof(g_dir));
    if (!dlen) {
        const char *def = "E:\\b2_analysis\\dsc_b2";
        unsigned k = 0;
        for (; def[k] && k < sizeof(g_dir) - 1; k++) g_dir[k] = def[k];
        g_dir[k] = 0;
    }
    static char list[65536];
    void *lf = CreateFileA("dsc_files.txt", GENERIC_READ, FILE_SHARE_READ, 0,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, 0);
    if (lf == INVALID_HANDLE_VALUE) { emit("NO dsc_files.txt\n"); return 2; }
    unsigned got = 0;
    ReadFile(lf, list, sizeof(list) - 1, &got, 0);
    CloseHandle(lf);
    list[got] = 0;
    static char line[1024];
    static uint8_t head[0x1000];
    ry_dsc_init(&g_dsc, file_read, NULL);

    char *p = list;
    uint32_t added = 0;
    while (*p) {
        char *e = strchr(p, '\n');
        if (e) *e = 0;
        size_t l = strlen(p);
        while (l && (p[l - 1] == '\r' || p[l - 1] == '\n')) l--;
        if (l > 3 && l < sizeof(line)) {
            memcpy(line, p, l); line[l] = 0;
            char full[1024];
            unsigned n = 0;
            for (; g_dir[n] && n < sizeof(g_dir) - 2; n++) full[n] = g_dir[n];
            full[n++] = '\\';
            for (unsigned k = 0; k < l && n < sizeof(full) - 2; k++) full[n++] = line[k];
            full[n] = 0;
            void *fh = CreateFileA(full, GENERIC_READ, FILE_SHARE_READ, 0,
                                   OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, 0);
            if (fh != INVALID_HANDLE_VALUE) {
                uint32_t idx = 0;
                unsigned rd = 0;
                if (ReadFile(fh, head, sizeof(head), &rd, 0) &&
                    ry_dsc_add_file(&g_dsc, head, rd, &idx)) {
                    g_files[idx] = fh;
                    added++;
                } else CloseHandle(fh);
            }
        }
        if (!e) break;
        p = e + 1;
    }
    emit("DSC FILES "); emit_u64(added);
    emit(" MAPS "); emit_u64(g_dsc.map_count); emit("\n");
    emit("FINALIZE...\n");
    if (!ry_dsc_finalize(&g_dsc)) { emit("FINALIZE FAIL\n"); return 3; }
    emit("FINALIZE OK images="); emit_u64(g_dsc.image_count); emit("\n");

    uint64_t hlen = 0;
    uint8_t *hbuf = read_all(hash_path, &hlen);
    emit("HASH len="); emit_u64(hlen);
    if (hbuf) {
        emit(" magic="); emit_u64((uint64_t)hbuf[0]<<56 | (uint64_t)hbuf[1]<<48 |
            (uint64_t)hbuf[2]<<40 | (uint64_t)hbuf[3]<<32 | (uint64_t)hbuf[4]<<24 |
            (uint64_t)hbuf[5]<<16 | (uint64_t)hbuf[6]<<8 | hbuf[7]);
    }
    emit("\n");
    if (!hbuf || !ry_dsc_load_exports(&g_dsc, hbuf, (uint32_t)hlen)) {
        emit("LOAD EXPORTS FAIL\n"); return 4;
    }
    emit("EXPORTS OK\n");
    for (uint32_t ii = 0; ii < g_dsc.image_count; ii++) {
        if (strstr(g_dsc.images[ii].path, "objc")) {
            emit("  IMG "); emit(g_dsc.images[ii].path);
            emit(" base="); emit_hex(g_dsc.images[ii].load_addr); emit("\n");
        }
    }
    free(hbuf);
    emit_line("EXPORTS ", g_dsc.export_count, 0);

    g_sparse = (uint8_t *)VirtualAlloc(NULL, 0x300000000ull, MEM_RESERVE, PAGE_READWRITE);
    if (!g_sparse) { emit("RESERVE FAIL\n"); return 5; }
    /* commit regions used by ry_app_load for the image and its stack */
    VirtualAlloc(g_sparse + 0x20000000ull, 0x1000000ull, MEM_COMMIT, PAGE_READWRITE);
    VirtualAlloc(g_sparse + 0x2fe00000ull, 0x200000ull, MEM_COMMIT, PAGE_READWRITE);
    ry_interp_reset(&g_in, 0x20000000ull);
    g_in.mem = g_sparse;
    g_in.mem_size = 0x300000000ull;
    ry_pager_init(&g_pager, &g_dsc, commit_page, &g_in);
    if (!ry_pager_attach(&g_pager, &g_in, g_bitmap)) { emit("PAGER FAIL\n"); return 6; }

    uint64_t sblen = 0;
    uint8_t *sb = read_all(sb_path, &sblen);
    if (!sb) { emit("OPEN FAIL "); emit(sb_path); emit("\n"); return 7; }
    static RyDyldThunk thunks[RY_THUNK_MAX];
    RyAppLoad app;
    memset(&app, 0, sizeof(app));
    app.thunks = thunks;
    app.thunk_cap = RY_THUNK_MAX;
    app.requested_stack_top = 0x2ff00000ull;
    app.symbol_resolver = dsc_resolver;
    char diag[512] = {0};
    int rc = ry_app_load(sb, sblen, g_sparse, 0x300000000ull,
                         0x20000000ull, &app, diag, sizeof(diag));
    emit("APP LOAD rc="); emit_u64((uint64_t)rc);
    emit(" entry="); emit_hex(app.entry);
    emit(" sp="); emit_hex(app.stack_top);
    emit(" fixups="); emit_u64((uint64_t)app.fixups);
    emit(" DSC="); emit_u64(app.dsc_resolved);
    emit(" thunks="); emit_u64(app.thunk_count);
    emit("\n  diag="); emit(diag); emit("\n");
    emit("  first_bind_va="); emit_hex(app.first_bind_va);
    emit(" __got[0]=");
    emit_hex(*(uint64_t *)(g_sparse + 0x20004008ull));
    emit("\n");
    if (rc != 0) return 8;

    /* Mark the already-loaded app image and stack pages so the demand pager
     * does not zero them on the first instruction fetch. */
    for (uint64_t va = 0x20000000ull; va < 0x20100000ull; va += RY_PAGE_SIZE)
        g_bitmap[va >> RY_PAGE_SHIFT >> 3] |= (uint8_t)(1u << ((va >> RY_PAGE_SHIFT) & 7));
    for (uint64_t va = 0x2fe00000ull; va < 0x30000000ull; va += RY_PAGE_SIZE)
        g_bitmap[va >> RY_PAGE_SHIFT >> 3] |= (uint8_t)(1u << ((va >> RY_PAGE_SHIFT) & 7));

    ry_mach_init(&g_mach, 0x40000000ull);
    ry_interp_reset(&g_in, app.entry);
    g_in.mem = g_sparse;
    g_in.mem_size = 0x300000000ull;
    g_in.cpu.el = 0;
    g_in.pac_strip = 1;
    g_in.cpu.sp = app.stack_top;
    g_in.svc_handler = svc_probe;
    g_in.pc_sample_every = 100000;

    struct { uint64_t pc; uint32_t insn; uint64_t x16; } rec[40];
    int rpos = 0, rcnt = 0;
    int run = 0;
    int dbg_once = 0;
    for (uint64_t k = 0; k < 2000000ull; k++) {
        if (!dbg_once && g_in.cpu.pc == 0x1aac4baacull) {
            dbg_once = 1;
            uint64_t v1 = g_in.cpu.x[1];
            ry_ensure_page(&g_in, v1 + 0x10);
            uint64_t *p = (uint64_t *)(g_sparse + v1 + 0x10);
            emit("DBG x1="); emit_hex(v1); emit(" [x1+0x10]="); emit_hex(*p); emit("\n");
            uint32_t fi = 0; uint64_t fo = 0;
            int hit = ry_dsc_resolve(&g_dsc, v1 + 0x10, &fi, &fo);
            emit("DBG va="); emit_hex(v1 + 0x10); emit(" fi="); emit_u64(fi);
            emit(" fo="); emit_hex(fo); emit(" hit="); emit_u64((uint64_t)hit); emit("\n");
            {
                uint64_t best = 0; uint32_t bi = 0;
                for (uint32_t ii = 0; ii < g_dsc.image_count; ii++) {
                    if (g_dsc.images[ii].load_addr <= v1 &&
                        v1 - g_dsc.images[ii].load_addr < 0x10000000ull &&
                        g_dsc.images[ii].load_addr > best) {
                        best = g_dsc.images[ii].load_addr; bi = ii;
                    }
                }
                emit("DBG near="); emit(g_dsc.images[bi].path);
                emit(" base="); emit_hex(best); emit("\n");
            }
            if (hit) {
                uint8_t raw[128];
                if (file_read(NULL, fi, (fo & ~63ull) - 64, raw, 128)) {
                    for (int q = 0; q < 16; q++) {
                        emit("DBG raw["); emit_u64((uint64_t)(q - 8)); emit("]=");
                        emit_hex(((uint64_t *)raw)[q]); emit("\n");
                    }
                }
            }
        }
        rec[rpos].pc = g_in.cpu.pc;
        rec[rpos].insn = ry_ensure_page(&g_in, g_in.cpu.pc)
            ? *(uint32_t *)(g_in.mem + g_in.cpu.pc) : 0;
        rec[rpos].x16 = g_in.cpu.x[16];
        rpos = (rpos + 1) % 40; if (rcnt < 40) rcnt++;
        run = ry_interp_step(&g_in);
        if (run) break;
    }
    emit("\n=== LAST STEPS ===\n");
    for (int i = 0; i < rcnt; i++) {
        int j = (rpos - rcnt + i + 40) % 40;
        emit("  "); emit_hex(rec[j].pc); emit(" : "); emit_hex(rec[j].insn);
        emit(" x16="); emit_hex(rec[j].x16); emit("\n");
    }
    /* dump the DSC code around the PAC site for offline disassembly */
    {
        void *df = CreateFileA("sb_site.bin", 0x40000000u, 1u, 0, 2u, 0x80u, 0);
        if (df != INVALID_HANDLE_VALUE) {
            unsigned w = 0;
            WriteFile(df, g_in.mem + 0x1aac4ba00ull, 0x200, &w, 0);
            CloseHandle(df);
        }
        df = CreateFileA("sb_site2.bin", 0x40000000u, 1u, 0, 2u, 0x80u, 0);
        if (df != INVALID_HANDLE_VALUE) {
            unsigned w = 0;
            WriteFile(df, g_in.mem + 0x18e50a100ull, 0x200, &w, 0);
            CloseHandle(df);
        }
    }
    if (run && g_in.unsupported_pc == 0x53a920ull) {
        uint64_t cands[] = { 0x1853a920ull, 0x1a53a920ull, 0x1b53a920ull,
                             0x53a920ull, 0x10f3a920ull };
        for (int ci = 0; ci < 5; ci++) {
            uint64_t va = cands[ci];
            if (ry_ensure_page(&g_in, va) && va + 16 <= g_in.mem_size) {
                uint32_t w0, w1;
                memcpy(&w0, g_in.mem + va, 4);
                memcpy(&w1, g_in.mem + va + 4, 4);
                emit("  CAND "); emit_hex(va); emit(" = ");
                emit_hex(w0); emit(" "); emit_hex(w1); emit("\n");
            }
        }
    }
    emit("\n=== EXEC ===\nrc="); emit_u64((uint64_t)(int64_t)run);
    emit(" insns="); emit_u64(g_in.insns);
    emit(" pc="); emit_hex(g_in.cpu.pc);
    emit(" svcs="); emit_u64(g_svc_count);
    emit("\n=== TRAP HIST ===\n");
    for (uint32_t ti = 1; ti < 128; ti++) {
        if (g_trap_hist[ti]) {
            emit("  -"); emit_u64(ti); emit(" : "); emit_u64(g_trap_hist[ti]); emit("\n");
        }
    }
    emit("\nunsupported pc="); emit_hex(g_in.unsupported_pc);
    emit(" insn="); emit_hex(g_in.unsupported_insn);
    emit("\nfault va="); emit_hex(g_in.fault_va);
    emit(" pa="); emit_hex(g_in.fault_pa);
    emit(" pages="); emit_u64(g_in.page_loaded_bits);
    emit("\n  x0="); emit_hex(g_in.cpu.x[0]);
    emit(" x16="); emit_hex(g_in.cpu.x[16]);
    emit(" x30="); emit_hex(g_in.cpu.x[30]);
    emit("\n");
    VirtualFree(g_sparse, 0, 0x8000u);
    return 0;
}
