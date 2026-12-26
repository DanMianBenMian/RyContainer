/* Corpus-driven A64 SIMD/FP decoder harness (freestanding Windows build).
 * Feeds every instruction from tools/simd_corpus.txt into ry_interp_step()
 * and reports unsupported or faulting encodings. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ry_interp.h"

extern void *CreateFileA(const char *, unsigned, unsigned, void *, unsigned, unsigned, void *);
extern int ReadFile(void *, void *, unsigned, unsigned *, void *);
extern int WriteFile(void *, const void *, unsigned, unsigned *, void *);
extern void CloseHandle(void *);
extern void *GetStdHandle(unsigned);
extern unsigned GetEnvironmentVariableA(const char *, char *, unsigned);

#define STD_OUTPUT_HANDLE ((unsigned)-11)
#define INVALID_HANDLE_VALUE ((void *)-1)
#define GENERIC_READ 0x80000000u
#define GENERIC_WRITE 0x40000000u
#define FILE_SHARE_READ 1u
#define OPEN_EXISTING 3u
#define FILE_ATTRIBUTE_NORMAL 0x80u

static void emit(const char *s) {
    unsigned n = (unsigned)strlen(s), w = 0;
    WriteFile((void *)GetStdHandle(STD_OUTPUT_HANDLE), s, n, &w, 0);
}
static void emit_hex32(unsigned v) {
    char b[16];
    for (int i = 7; i >= 0; i--) { b[7 - i] = "0123456789abcdef"[(v >> (i * 4)) & 15]; }
    b[8] = 0;
    emit(b);
}
static void emit_int(int v) {
    char b[32]; int i = 0;
    if (v < 0) { emit("-"); v = -v; }
    if (!v) { emit("0"); return; }
    while (v) { b[i++] = (char)('0' + v % 10); v /= 10; }
    while (i) { char c[2] = { b[--i], 0 }; emit(c); }
}

double ldexp(double x, int n) { double r = 1; if (n > 0) for (int i = 0; i < n; i++) r *= 2; else for (int i = 0; i < n; i++) r *= 0.5; return x * r; }
int _fltused = 0;
int isnan(double x) { return x != x; }
void *memcpy(void *d, const void *s, size_t n) { unsigned char *a = d; const unsigned char *b = s; for (unsigned i = 0; i < n; i++) a[i] = b[i]; return d; }
void *memset(void *d, int c, size_t n) { unsigned char *a = d; for (unsigned i = 0; i < n; i++) a[i] = (unsigned char)c; return d; }
size_t strlen(const char *s) { unsigned n = 0; while (s[n]) n++; return n; }
char *strchr(const char *s, int c) { while (*s) { if (*s == c) return s; s++; } return c == 0 ? s : 0; }
int strcmp(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return (unsigned char)*a - (unsigned char)*b; }
char *strncpy(char *d, const char *s, size_t n) { unsigned i = 0; while (i < n && s[i]) { d[i] = s[i]; i++; } while (i < n) d[i++] = 0; return d; }
char *strstr(const char *h, const char *n) { unsigned l = strlen(n); while (*h) { unsigned i = 0; while (i < l && h[i] == n[i]) i++; if (i == l) return h; h++; } return 0; }
void *calloc(size_t n, size_t s) { static unsigned char pool[1 << 20]; static unsigned off; unsigned total = n * s; unsigned char *p = pool + off; off = (off + total + 15) & ~15u; memset(p, 0, total); return p; }
void free(void *p) { (void)p; }

static uint8_t mem[1 << 20];

int main(void) {
    emit("START\n");
    static char path[256];
    unsigned plen = GetEnvironmentVariableA("RY_CORPUS", path, sizeof(path));
    void *f = CreateFileA(plen ? path : "tools/simd_corpus.txt", GENERIC_READ, FILE_SHARE_READ,
                          0, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, 0);
    if (f == INVALID_HANDLE_VALUE) { emit("OPEN FAIL\n"); return 2; }
    static char buf[1 << 20];
    unsigned got = 0;
    ReadFile(f, buf, sizeof(buf) - 1, &got, 0);
    buf[got] = 0;
    CloseHandle(f);
    emit("READ "); emit_int(got); emit("\n");

    RyInterp in;
    memset(&in, 0, sizeof(in));
    in.mem = mem;
    in.mem_size = sizeof(mem);
    ry_interp_reset(&in, 0x1000);

    int total = 0, bad = 0;
    char *p = buf;
    while (*p) {
        char *e = strchr(p, '\n');
        if (e) *e = 0;
        unsigned w = 0;
        if (strlen(p) >= 8) {
            for (int i = 0; i < 8; i++) {
                char c = p[i];
                unsigned d = (c >= '0' && c <= '9') ? (unsigned)(c - '0')
                           : (c >= 'a' && c <= 'f') ? (unsigned)(c - 'a' + 10)
                           : (c >= 'A' && c <= 'F') ? (unsigned)(c - 'A' + 10) : 99;
                if (d > 15) { w = 0; break; }
                w = (w << 4) | d;
            }
            if (w) {
                total++;
                memcpy(mem + 0x1000, &w, 4);
                in.cpu.pc = 0x1000;
                in.cpu.x[1] = 0x2000;
                in.cpu.x[2] = 0x2000;
                in.cpu.x[3] = 0x2000;
                in.cpu.nzcv = 0x60000000ull;
                emit("STEP "); emit_int(total); emit(" "); emit_hex32(w); emit("\n");
                int rc = ry_interp_step(&in);
                /* Exception generation / WFI-WFE are architectural traps or
                 * idle-loop stops, not decoder gaps. */
                int expected_trap = ((w & 0xff000000) == 0xd4000000) ||
                                    ((w & 0xfffff01f) == 0xd503201f &&
                                     ((w >> 5) & 7) == 3);
                if (rc != RY_OK && expected_trap &&
                    (rc == RY_ERR_SVC || rc == RY_ERR_HALT)) {
                    emit("TRAP "); emit_hex32(w); emit(" rc="); emit_int(rc);
                    emit("  "); emit(p + 9); emit("\n");
                } else if (rc != RY_OK) {
                    bad++;
                    emit("FAIL "); emit_hex32(w); emit(" rc="); emit_int(rc);
                    emit(" fault="); emit_hex32((unsigned)in.fault_va);
                    emit("  "); emit(p + 9); emit("\n");
                }
            }
        }
        if (!e) break;
        p = e + 1;
    }
    emit("DONE "); emit_int(total); emit("\n");
    emit("CORPUS "); emit_int(total); emit(" total, "); emit_int(bad); emit(" failed\n");
    return bad ? 1 : 0;
}
