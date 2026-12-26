/* Local Windows harness for ry_dsc.c against the real 27b2 split DSC. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ry_dsc.h"
#include "ry_pager.h"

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

void *calloc(size_t n, size_t s) {
    static unsigned char pool[64u << 20];
    static unsigned off;
    unsigned total = (unsigned)(n * s);
    unsigned char *p = pool + off;
    off = (off + total + 15u) & ~15u;
    memset(p, 0, total);
    return p;
}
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
double ldexp(double x, int n) {
    double r = 1;
    if (n > 0) for (int i = 0; i < n; i++) r *= 2;
    else for (int i = 0; i < -n; i++) r *= 0.5;
    return x * r;
}
int _fltused = 0;
int memcmp(const void *a, const void *b, size_t n) {
    const unsigned char *x = a, *y = b;
    for (size_t i = 0; i < n; i++) if (x[i] != y[i]) return (int)x[i] - (int)y[i];
    return 0;
}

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

/* Win64 OVERLAPPED: Internal(8) InternalHigh(8) Offset(4) OffsetHigh(4) hEvent(8) */
typedef struct {
    uint64_t Internal;
    uint64_t InternalHigh;
    unsigned Offset;
    unsigned OffsetHigh;
    uint64_t hEvent;
} OVERLAPPED_LOCAL;

static char g_dir[512];
static void *g_files[RY_DSC_MAX_FILES];

static int commit_page(void *ctx, uint64_t page_va) {
    RyInterp *in = (RyInterp *)ctx;
    return VirtualAlloc(in->mem + page_va, RY_PAGE_SIZE, MEM_COMMIT, PAGE_READWRITE) != NULL;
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

int main(void) {
    unsigned dlen = GetEnvironmentVariableA("RY_DSC_DIR", g_dir, sizeof(g_dir));
    if (!dlen) {
        const char *def = "E:\\b2_analysis\\dsc_b2";
        unsigned k = 0;
        for (; def[k] && k < sizeof(g_dir) - 1; k++) g_dir[k] = def[k];
        g_dir[k] = 0;
    }
    static char list[65536];
    void *lf = CreateFileA("tools/dsc_files.txt", GENERIC_READ, FILE_SHARE_READ, 0,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, 0);
    if (lf == INVALID_HANDLE_VALUE) { emit("NO dsc_files.txt\n"); return 2; }
    unsigned got = 0;
    ReadFile(lf, list, sizeof(list) - 1, &got, 0);
    CloseHandle(lf);
    list[got] = 0;
    static char line[1024];
    static uint8_t head[0x1000];
    static RyDsc d;   /* ~2.2 MiB: must live in BSS, not on the stack */
    ry_dsc_init(&d, file_read, NULL);

    char *p = list;
    uint32_t added = 0;
    while (*p) {
        char *e = strchr(p, '\n');
        if (e) *e = 0;
        size_t l = strlen(p);
        while (l && (p[l - 1] == '\r' || p[l - 1] == '\n')) l--;
        if (l > 3) {
            if (l >= sizeof(line)) l = sizeof(line) - 1;
            memcpy(line, p, l); line[l] = 0;
            char full[1024];
            unsigned n = 0;
            for (; g_dir[n] && n < sizeof(g_dir) - 2; n++) full[n] = g_dir[n];
            full[n++] = '\\';
            for (unsigned k = 0; k < l && n < sizeof(full) - 2; k++) full[n++] = line[k];
            full[n] = 0;
            void *fh = CreateFileA(full, GENERIC_READ, FILE_SHARE_READ, 0,
                                   OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, 0);
            if (fh == INVALID_HANDLE_VALUE && added == 0) { emit("OPEN FAIL "); emit(full); emit("\n"); }
            if (fh != INVALID_HANDLE_VALUE) {
                uint32_t idx = 0;
                unsigned rd = 0;
                if (ReadFile(fh, head, sizeof(head), &rd, 0) &&
                    ry_dsc_add_file(&d, head, rd, &idx)) {
                    g_files[idx] = fh;
                    added++;
                } else {
                    if (added == 0) { emit("ADD FAIL "); emit(full); emit("\n"); }
                    CloseHandle(fh);
                }
            }
        }
        if (!e) break;
        p = e + 1;
    }
    emit("FILES "); emit_u64(added);
    emit(" MAPS "); emit_u64(d.map_count);
    emit(" VA "); emit_hex(d.min_va); emit(".."); emit_hex(d.max_va); emit("\n");
    if (!ry_dsc_finalize(&d)) { emit("FINALIZE FAIL\n"); return 3; }
    emit("IMAGES "); emit_u64(d.image_count); emit("\n");

    const RyDscImage *im = ry_dsc_find_image(&d, "/usr/lib/libobjc.A.dylib");
    if (!im) { emit("NO libobjc\n"); return 4; }
    emit("libobjc VA "); emit_hex(im->load_addr); emit("\n");
    uint8_t hdr[32];
    if (!ry_dsc_read(&d, im->load_addr, hdr, 32)) { emit("READ HDR FAIL\n"); return 5; }
    emit("libobjc magic "); emit_hex((uint64_t)(hdr[0] | hdr[1]<<8 | hdr[2]<<16 | hdr[3]<<24)); emit("\n");
    uint32_t fi; uint64_t fo;
    if (ry_dsc_resolve(&d, im->load_addr, &fi, &fo))
        emit("libobjc mapped ok\n");
    else emit("libobjc RESOLVE FAIL\n");

    /* --- sparse 12 GiB guest address space + DSC demand paging --- */
    static uint8_t bitmap[0x300000000ull / RY_PAGE_SIZE / 8u];
    uint8_t *sparse = (uint8_t *)VirtualAlloc(NULL, 0x300000000ull,
                                              MEM_RESERVE, PAGE_READWRITE);
    if (!sparse) { emit("RESERVE FAIL\n"); return 6; }
    static RyInterp in;
    ry_interp_reset(&in, im->load_addr);
    in.mem = sparse;
    in.mem_size = 0x300000000ull;
    RyPager pager;
    ry_pager_init(&pager, &d, commit_page, &in);
    if (!ry_pager_attach(&pager, &in, bitmap)) { emit("PAGER FAIL\n"); return 7; }
    if (!ry_ensure_page(&in, im->load_addr)) { emit("FAULT FAIL\n"); return 8; }
    uint8_t *pg = in.mem + im->load_addr;
    emit("paged magic ");
    emit_hex((uint64_t)pg[0] | ((uint64_t)pg[1] << 8) |
             ((uint64_t)pg[2] << 16) | ((uint64_t)pg[3] << 24));
    emit(" bitmap pages "); emit_u64(in.page_loaded_bits); emit("\n");
    VirtualFree(sparse, 0, 0x8000u);   /* MEM_RELEASE */
    emit("DONE\n");
    return 0;
}
