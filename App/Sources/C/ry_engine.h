#ifndef RY_ENGINE_H
#define RY_ENGINE_H

#include <stdint.h>
#include <stddef.h>

/* Guest framebuffer dimensions (kept here so Swift can read them via the
 * accessors below without needing the C macros). */
#define RY_FB_W 1024
#define RY_FB_H 768

/* Which backend executed the guest. */
enum {
    RY_BACKEND_NONE   = 0,
    RY_BACKEND_INTERP = 1,   /* ry_interp.c: plain C, no executable memory */
    RY_BACKEND_JIT    = 2,   /* Henge translator: needs debugger-granted RWX */
};

typedef struct {
    int ok;
    int stage;
    int backend;
    uint64_t ram_bytes;
    uint32_t sample_result;
    char detail[256];
} RyEngineStatus;

#ifdef __cplusplus
extern "C" {
#endif

/* backend: RY_BACKEND_JIT or RY_BACKEND_INTERP.
 * Pass INTERP unless a debugger is attached: touching a JIT page without
 * permission kills the process instead of failing gracefully. */
int ry_engine_init(uint64_t ram_bytes, int backend, RyEngineStatus *out);

/* Runs a real ARM64 program (sum + load/store) on the active backend. */
int ry_engine_selftest(RyEngineStatus *out);

/* Copies a kernel image into guest RAM at a physical address. */
int ry_engine_load(const void *data, uint64_t len, uint64_t pa, RyEngineStatus *out);

/* Steps the guest from pc for at most max_insns. */
int ry_engine_run_at(uint64_t pc, uint64_t max_insns, RyEngineStatus *out);

void ry_engine_shutdown(void);
int ry_engine_backend(void);

/* Guest UART output (kernel printk). Called for every byte the kernel writes.
 * Set before ry_engine_run_at; pass NULL to discard. */
void ry_engine_set_uart(void (*sink)(char));

/* Live execution telemetry. Safe to poll from a UI timer on another thread. */
enum {
    RY_STAGE_IDLE   = 0,
    RY_STAGE_KERNEL = 1,
    RY_STAGE_APP    = 2,
};
typedef struct {
    uint64_t insns;
    uint64_t max_insns;
    uint64_t pc;
    uint64_t stage;
} RyEngineLive;
void ry_engine_live(RyEngineLive *out);
/* 1 once the kernel has passed early boot and settled (stable PC / insns
 * threshold). The host uses this to enter the native desktop only after boot. */
int ry_engine_boot_ready(void);
/* Runtime-tunable boot gate (default 50,000,000 insns). Used by the LAN
 * developer server so the threshold can be changed without rebuilding. */
void ry_engine_set_boot_gate(uint64_t insns);
uint64_t ry_engine_get_boot_gate(void);
/* Returns the most recent executed (pc, insn) pairs, oldest first. */
uint32_t ry_engine_last_trace(uint64_t *pcs, uint32_t *insns, uint32_t cap);
/* Progress callback may return non-zero to stop the guest. max_insns == 0
 * passed to boot/run means unlimited execution until exit or stop. */
void ry_engine_set_progress(int (*cb)(uint64_t insns, uint64_t max_insns,
                                      uint64_t pc, void *ctx), void *ctx);
void ry_engine_request_stop(void);

/* Host services exposed to EL0 apps through the minimal SVC ABI. */
typedef struct {
    int64_t (*write)(void *ctx, const char *text, uint64_t len);
    int64_t (*vfs_read)(void *ctx, const char *path, uint64_t path_len,
                        void *buf, uint64_t cap);
    int64_t (*vfs_write)(void *ctx, const char *path, uint64_t path_len,
                         const void *buf, uint64_t len);
    void *ctx;
} RyAppHostIO;
void ry_engine_set_host_io(const RyAppHostIO *io);

/* Loads the arm64 MH_EXECUTE inside an IPA and runs it in EL0 on the
 * interpreter. Returns 0 on normal app exit, negative on load/runtime error. */
int ry_engine_run_ipa(const uint8_t *ipa, uint64_t len, uint64_t max_insns,
                      RyEngineStatus *out, char *diag, size_t diag_cap);

/* Loads a kernelcache into guest RAM and starts executing it. Returns 0 if the
 * kernel began running, negative if the image could not be loaded. The stop
 * reason and the first fault are reported through `out`. */
int ry_engine_boot_kernel(const void *data, uint64_t len, uint64_t max_insns,
                          RyEngineStatus *out);

/* Where the loaded kernel's entry point ended up (0 before a load). */
uint64_t ry_engine_kernel_entry(void);

/* Last memory fault the interpreter hit (virtual, physical, and whether it was
 * a write to a read-only page). Zeroed when there has been no fault. */
void ry_engine_last_fault(uint64_t *va, uint64_t *pa, int *perm);
const char *ry_engine_detail(const RyEngineStatus *s);

/* Guest framebuffer readback for the on-screen display.
 * Returns a pointer to RY_FB_W*RY_FB_H*4 RGBA8888 bytes (valid until shutdown),
 * or NULL before init. The UI copies this into a CGImage each frame. */
const uint8_t *ry_engine_fb_pixels(void);
unsigned       ry_engine_fb_width(void);
unsigned       ry_engine_fb_height(void);
int            ry_engine_fb_is_test(void);   /* 1 = still showing test pattern */
void           ry_engine_fb_redraw_test(void);

#ifdef __cplusplus
}
#endif
#endif
