/*
 * Guest execution with two backends.
 *
 *   JIT        -- Henge's arm64 translator (core/ + host/enter.S). Fast, but it
 *                 needs executable memory, which iOS only grants a process with
 *                 a debugger attached. Usable only when P_TRACED is set.
 *   Interp     -- ry_interp.c, a software ARM64 interpreter. Slower, but it runs
 *                 guest instructions as data, so any signature works.
 *
 * The backend is chosen once at init: the JIT is never even initialised unless
 * the caller says a debugger is present. That matters because touching a JIT
 * page without permission kills the process rather than returning an error.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>

#include "ry_engine.h"
#include "ry_interp.h"
#include "ry_app_loader.h"
#include "ry_macho.h"
#include "ry_framebuffer.h"
#include "ry_dart.h"
#include "ry_devices.h"
#include "ry_dsc.h"
#include "ry_pager.h"
#include "ry_ipa_frameworks.h"
#include "ry_rootfs.h"
#include "ry_userspace.h"
#include "ry_mach.h"

#if defined(__APPLE__)
#include <sys/mman.h>
#define RY_SPARSE_VA_BYTES 0x300000000ull   /* 12 GiB: covers 0x180000000..0x2d3bc0000 */
#endif

#if RY_HAVE_JIT
#include "machine.h"
#include "cpu.h"
#include "dispatch.h"
#include "memop.h"
#endif

static void (*g_uart_sink)(char);
static RyAppHostIO g_host_io;
static int (*g_progress_cb)(uint64_t, uint64_t, uint64_t, void *);
static void *g_progress_ctx;
static volatile int g_stop_requested;
/* Aligned 64-bit stores/loads are atomic on arm64 and x86_64; these are display
 * counters only, so a torn sample is harmless. */
static volatile uint64_t g_live_insns, g_live_max, g_live_pc, g_live_stage;
static volatile int g_boot_ready;
static uint64_t g_boot_gate = 50000000ull;
static uint64_t g_kernel_entry;
static uint64_t g_kernel_len;
static int g_kernel_segs;
static int g_kernel_fileset;
static int g_backend;                 /* RY_BACKEND_* */
static int g_ready;

/* Interpreter backend state */
static RyInterp *g_interp;
static RyMach g_mach;                  /* XNU Mach trap / MIG boundary */
static uint8_t *g_ram;
static uint64_t g_ram_bytes;

/* dyld_shared_cache + demand paging state (static: RyDsc is ~2.2 MiB). */
static RyDsc g_dsc;
static RyIpaFrameworks g_ipa_fw;
static RyPager g_pager;
static uint8_t *g_page_bitmap;
static uint32_t g_dsc_resolved;
static ry_us_app_bytes_fn g_app_bytes_provider;
static void *g_app_bytes_ctx;
static RyVfsHost g_vfs_host;
static RyRootfs g_rootfs;

/* JIT backend state */
#if RY_HAVE_JIT
static HvMachine *g_machine;
static HvCpu *g_cpu;
#endif

static int app_thunk_handler(void *ctx, RyInterp *in, uint32_t index);
static uint64_t engine_dsc_symbol_resolver(void *ctx, const char *name,
                                           const char *dylib, int32_t addend);

static void set_detail(RyEngineStatus *s, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s->detail, sizeof(s->detail), fmt, ap);
    va_end(ap);
}

static int engine_progress(uint64_t insns, uint64_t max_insns, uint64_t pc, void *ctx) {
    g_live_insns = insns;
    g_live_max = max_insns;
    g_live_pc = pc;
    if (g_rootfs.mounted) ry_rootfs_set_boot_info(&g_rootfs, insns, insns / 10000ull);

    /* Boot-ready is no longer a PC-stability proxy: it is set only when the
     * kernel handoff actually starts the EL0 guest userspace desktop. */
    if (g_stop_requested) return 1;
    if (g_progress_cb && g_progress_cb(insns, max_insns, pc, g_progress_ctx)) {
        g_stop_requested = 1;
        return 1;
    }
    return 0;
}

int ry_engine_boot_ready(void) { return g_boot_ready; }
void ry_engine_set_boot_gate(uint64_t insns) { g_boot_gate = insns; }
uint64_t ry_engine_get_boot_gate(void) { return g_boot_gate; }

void ry_engine_live(RyEngineLive *out) {
    if (!out) return;
    out->insns = g_live_insns;
    out->max_insns = g_live_max;
    out->pc = g_live_pc;
    out->stage = g_live_stage;
}

void ry_engine_set_progress(int (*cb)(uint64_t insns, uint64_t max_insns,
                                      uint64_t pc, void *ctx), void *ctx) {
    g_progress_cb = cb;
    g_progress_ctx = ctx;
}

void ry_engine_request_stop(void) {
    g_stop_requested = 1;
    if (g_interp) ry_interp_request_stop(g_interp);
}

/* ---------------- init ---------------- */

int ry_engine_init(uint64_t ram_bytes, int backend, RyEngineStatus *out) {
    if (out) memset(out, 0, sizeof(*out));
    if (g_ready) {
        g_stop_requested = 0;
    g_boot_ready = 0;
        if (out) {
            out->ok = 1;
            out->ram_bytes = g_ram_bytes;
            out->backend = g_backend;
            set_detail(out, "已在运行");
        }
        return 0;
    }
    g_stop_requested = 0;
    g_boot_ready = 0;

#if RY_HAVE_JIT
    if (backend == RY_BACKEND_JIT) {
        g_machine = (HvMachine *)calloc(1, sizeof(HvMachine));
        if (!g_machine) { if (out) set_detail(out, "HvMachine 分配失败"); return -1; }
        if (out) out->stage = 1;

        if (hv_machine_init(g_machine, (size_t)(256ull << 20)) != 0) {
            if (out) set_detail(out, "JIT 区域申请失败（无调试权限时属正常）");
            free(g_machine); g_machine = NULL;
            return -2;
        }
        if (out) out->stage = 2;

        g_ram = (uint8_t *)calloc(1, (size_t)ram_bytes);
        if (!g_ram) { if (out) set_detail(out, "guest RAM 分配失败"); return -3; }
        g_ram_bytes = ram_bytes;

        if (hv_machine_add_ram(g_machine, 0, ram_bytes, g_ram, 0) != 0) {
            if (out) set_detail(out, "hv_machine_add_ram 失败");
            return -4;
        }

        g_cpu = (HvCpu *)calloc(1, sizeof(HvCpu));
        if (!g_cpu) { if (out) set_detail(out, "HvCpu 分配失败"); return -5; }
        hv_cpu_reset(g_cpu, g_machine);
        g_machine->cpu = g_cpu;
        g_machine->cpus[0] = g_cpu;
        g_machine->ncpus = 1;
        if (out) out->stage = 4;

        g_backend = RY_BACKEND_JIT;
        g_ready = 1;
        ry_fb_init();
        ry_dart_init();
        ry_dart_set_memory(g_ram, g_ram_bytes);
        ry_devices_reset();
        if (out) {
            out->ok = 1;
            out->ram_bytes = ram_bytes;
            out->backend = g_backend;
            set_detail(out, "JIT 引擎就绪：RAM %llu MiB + 256 MiB 可执行区",
                       (unsigned long long)(ram_bytes >> 20));
        }
        return 0;
    }
#else
    (void)backend;
#endif

    /* Interpreter backend (also the fallback when the JIT is unavailable).
     * On iOS reserve a 12 GiB sparse anonymous mapping: physical pages are
     * only committed on first touch, and DSC pages are filled on demand by
     * ry_pager.  No PROT_EXEC is ever requested -- guest code is data. */
#if defined(__APPLE__)
    g_ram = (uint8_t *)mmap(NULL, (size_t)RY_SPARSE_VA_BYTES,
                            PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON,
                            -1, 0);
    if (g_ram == MAP_FAILED) {
        g_ram = NULL;
        if (out) set_detail(out, "guest 稀疏地址空间预留失败");
        return -1;
    }
    g_ram_bytes = RY_SPARSE_VA_BYTES;
    g_page_bitmap = (uint8_t *)calloc(1, (size_t)(g_ram_bytes >> RY_PAGE_SHIFT) / 8u);
#else
    g_ram = (uint8_t *)calloc(1, (size_t)ram_bytes);
    if (!g_ram) {
        if (out) set_detail(out, "guest RAM 分配失败（%llu MiB）",
                            (unsigned long long)(ram_bytes >> 20));
        return -1;
    }
    g_ram_bytes = ram_bytes;
#endif
    if (out) out->stage = 1;

    ry_mach_init(&g_mach, 0x40000000ull);
    g_interp = (RyInterp *)calloc(1, sizeof(RyInterp));
    if (!g_interp) { if (out) set_detail(out, "CPU 状态分配失败"); return -2; }
    g_interp->mem = g_ram;
    /* On iOS g_ram is the 12 GiB sparse map (g_ram_bytes = RY_SPARSE_VA_BYTES),
     * while ram_bytes passed by the caller is only the 1.5 GiB physical budget.
     * Using ram_bytes here would put the entire 5.23 GiB DSC out of range. */
    g_interp->mem_size = g_ram_bytes;
    g_interp->uart_byte = g_uart_sink;
    g_interp->progress = engine_progress;
    g_interp->progress_ctx = NULL;
    g_interp->progress_every = RY_PROGRESS_EVERY;
    ry_userspace_attach(g_interp, g_ram, g_ram_bytes);
    if (out) out->stage = 2;

    /* Mount the complete guest OS rootfs before EL1/EL0 execution starts. */
    ry_engine_mount_rootfs();
    ry_userspace_attach_vfs(&g_rootfs);

    g_backend = RY_BACKEND_INTERP;
    g_ready = 1;
    ry_fb_init();
    ry_dart_init();
    ry_dart_set_memory(g_ram, g_ram_bytes);
    ry_devices_reset();
    if (out) {
        out->ok = 1;
        out->ram_bytes = ram_bytes;
        out->backend = g_backend;
        set_detail(out, "解释器就绪：RAM %llu MiB（纯软件，无 JIT）",
                   (unsigned long long)(ram_bytes >> 20));
    }
    return 0;
}

/* ---------------- dyld_shared_cache attachment ---------------- */

static int dsc_null_commit(void *ctx, uint64_t page_va) {
    (void)ctx; (void)page_va;
    /* iOS mmap(MAP_PRIVATE|MAP_ANON) commits anonymous pages on first touch. */
    return 1;
}

int ry_engine_attach_dsc(
        int (*read_file)(void *, uint32_t, uint64_t, void *, uint32_t),
        void *ctx, uint32_t file_count) {
    if (!g_ready || !g_interp || !read_file || file_count == 0) return -1;
    if (file_count >= RY_DSC_MAX_FILES) return -2;
    ry_dsc_init(&g_dsc, read_file, ctx);
    static uint8_t head[0x1000];
    uint32_t added = 0;
    for (uint32_t i = 0; i < file_count; i++) {
        if (!read_file(ctx, i, 0, head, sizeof(head))) break;
        uint32_t idx = 0;
        if (ry_dsc_add_file(&g_dsc, head, sizeof(head), &idx)) added++;
    }
    if (!added || !ry_dsc_finalize(&g_dsc)) return -3;
    ry_pager_init(&g_pager, &g_dsc, dsc_null_commit, NULL);
    if (g_page_bitmap)
        ry_pager_attach(&g_pager, g_interp, g_page_bitmap);
    g_dsc_resolved = 0;
    return 0;
}

int ry_engine_load_dsc_symbols(const uint8_t *nlists, uint32_t nlist_count,
                               const uint8_t *strtab, uint32_t strtab_size) {
    if (!nlists || !strtab) return -1;
    uint32_t cap = nlist_count * 2u;
    if (cap < 65536) cap = 65536;
    if (cap > RY_DSC_MAX_SYMS) cap = RY_DSC_MAX_SYMS;
    if (!g_dsc.syms) {
        if (!ry_dsc_symbols_init(&g_dsc, cap)) return -2;
    }
    if (!ry_dsc_load_nlists(&g_dsc, nlists, nlist_count, strtab, strtab_size))
        return -3;
    return (int)g_dsc.sym_count;
}

int ry_engine_load_dsc_exports(const uint8_t *buf, uint32_t len) {
    if (!g_ready || !buf) return -1;
    if (!ry_dsc_load_exports(&g_dsc, buf, len)) return -2;
    return (int)g_dsc.export_count;
}

static uint64_t engine_dsc_symbol_resolver(void *ctx, const char *name,
                                           const char *dylib, int32_t addend) {
    (void)ctx; (void)addend;
    if (!name) return 0;
    uint64_t va = 0;
    /* Bundled IPA frameworks first (e.g. ProtobufLite.framework), then the
     * full iPadOS 27b2 dyld_shared_cache export table. */
    if (ry_ipa_fw_resolve(&g_ipa_fw, name, dylib, &va)) return va;
    if ((!g_dsc.syms && !g_dsc.exports)) return 0;
    return ry_dsc_symbol(&g_dsc, name, &va) ? va : 0;
}

uint32_t ry_engine_dsc_images(void)  { return g_dsc.image_count; }
uint32_t ry_engine_dsc_symbols(void) { return g_dsc.sym_count + g_dsc.export_count; }
uint32_t ry_engine_dsc_resolved(void) { return g_dsc_resolved; }

/* ---------------- self test ---------------- */

int ry_engine_selftest(RyEngineStatus *out) {
    if (out) memset(out, 0, sizeof(*out));
    if (!g_ready) { if (out) set_detail(out, "引擎未初始化"); return -1; }

    const uint64_t entry = 0x1000;
    /* mov x1,#0; mov x0,#10; add x1,x1,x0; sub x0,x0,#1; cbnz x0,-8;
       mov x2,#0x152; mov x3,#0x2000; str x2,[x3]; ldr x4,[x3]; ret */
    static const uint32_t prog[] = {
        0xd2800001u, 0xd2800140u, 0x8b000021u, 0xd1000400u, 0xb5ffffc0u,
        0xd2802a42u, 0xd2804003u, 0xf9000062u, 0xf9400064u, 0xd65f03c0u
    };
    if (entry + sizeof(prog) > g_ram_bytes) {
        if (out) set_detail(out, "测试程序超出 guest RAM");
        return -2;
    }
    memcpy(g_ram + entry, prog, sizeof(prog));

#if RY_HAVE_JIT
    if (g_backend == RY_BACKEND_JIT) {
        hv_invalidate_code(g_machine, entry);
        hv_cpu_reset(g_cpu, g_machine);
        g_cpu->pc = entry;
        g_cpu->el = 1;
        g_machine->stop_pc = 0;
        int rc = hv_run(g_cpu);
        uint64_t sum = g_cpu->x[1], loaded = g_cpu->x[4];
        if (out) {
            out->ok = (rc == 0 && sum == 55 && loaded == 0x152);
            out->sample_result = (uint32_t)sum;
            out->ram_bytes = g_ram_bytes;
            out->backend = g_backend;
            set_detail(out, "JIT 执行 rc=%d：累加=%llu，访存读回=0x%llx",
                       rc, (unsigned long long)sum, (unsigned long long)loaded);
        }
        return out && out->ok ? 0 : -3;
    }
#endif

    ry_interp_reset(g_interp, entry);
    int rc = ry_interp_run(g_interp, 0, 100000);
    uint64_t sum = g_interp->cpu.x[1], loaded = g_interp->cpu.x[4];
    if (out) {
        /* RY_ERR_HALT is the expected end: the bare-metal test ends with RET
         * and LR==0, which the interpreter treats as "program returned". */
        out->ok = ((rc == RY_OK || rc == RY_ERR_HALT) && sum == 55 && loaded == 0x152);
        out->sample_result = (uint32_t)sum;
        out->ram_bytes = g_ram_bytes;
        out->backend = g_backend;
        if (rc == RY_ERR_UNSUPPORTED)
            set_detail(out, "遇到未实现的指令 0x%08x (pc=0x%llx)",
                       g_interp->unsupported_insn,
                       (unsigned long long)g_interp->unsupported_pc);
        else
            set_detail(out, "解释器执行 %llu 条：累加=%llu，访存读回=0x%llx",
                       (unsigned long long)g_interp->insns,
                       (unsigned long long)sum, (unsigned long long)loaded);
    }
    return out && out->ok ? 0 : -3;
}

/* ---------------- load / run ---------------- */

int ry_engine_load(const void *data, uint64_t len, uint64_t pa, RyEngineStatus *out) {
    if (out) memset(out, 0, sizeof(*out));
    if (!g_ready) { if (out) set_detail(out, "引擎未初始化"); return -1; }
    if (pa + len > g_ram_bytes) {
        if (out) set_detail(out, "镜像超出 guest RAM（需要 %llu MiB）",
                            (unsigned long long)((pa + len) >> 20));
        return -2;
    }
    memcpy(g_ram + pa, data, (size_t)len);
#if RY_HAVE_JIT
    if (g_backend == RY_BACKEND_JIT) hv_invalidate_code(g_machine, pa);
#endif
    if (out) {
        out->ok = 1; out->ram_bytes = g_ram_bytes; out->backend = g_backend;
        set_detail(out, "已载入 %llu 字节 @ 0x%llx",
                   (unsigned long long)len, (unsigned long long)pa);
    }
    return 0;
}

int ry_engine_run_at(uint64_t pc, uint64_t max_insns, RyEngineStatus *out) {
    if (out) memset(out, 0, sizeof(*out));
    if (!g_ready) { if (out) set_detail(out, "引擎未初始化"); return -1; }

#if RY_HAVE_JIT
    if (g_backend == RY_BACKEND_JIT) {
        hv_cpu_reset(g_cpu, g_machine);
        g_cpu->pc = pc;
        g_cpu->el = 1;
        int rc = hv_run(g_cpu);
        if (out) {
            out->ok = (rc == 0);
            out->ram_bytes = g_ram_bytes;
            out->backend = g_backend;
            set_detail(out, "JIT pc=0x%llx rc=%d", (unsigned long long)g_cpu->pc, rc);
        }
        return rc;
    }
#endif

    g_live_stage = RY_STAGE_KERNEL;
    g_live_max = max_insns;
    g_live_insns = 0;
    g_live_pc = pc;
    ry_interp_reset(g_interp, pc);
    g_interp->svc_handler = NULL;
    g_interp->svc_ctx = NULL;
    int rc = ry_interp_run(g_interp, 0, max_insns);
    g_live_insns = g_interp->insns;
    g_live_pc = g_interp->cpu.pc;
    if (out) {
        out->ok = (rc == RY_OK);
        out->ram_bytes = g_ram_bytes;
        out->backend = g_backend;
        if (rc == RY_ERR_UNSUPPORTED)
            set_detail(out, "未实现指令 0x%08x @ 0x%llx（已执行 %llu 条）",
                       g_interp->unsupported_insn,
                       (unsigned long long)g_interp->unsupported_pc,
                       (unsigned long long)g_interp->insns);
        else
            set_detail(out, "pc=0x%llx 执行 %llu 条 rc=%d",
                       (unsigned long long)g_interp->cpu.pc,
                       (unsigned long long)g_interp->insns, rc);
    }
    return rc;
}

void ry_engine_shutdown(void) {
#if RY_HAVE_JIT
    if (g_cpu) { free(g_cpu); g_cpu = NULL; }
    if (g_machine) { hv_machine_free(g_machine); free(g_machine); g_machine = NULL; }
#endif
    ry_userspace_shutdown();
    if (g_interp) { free(g_interp); g_interp = NULL; }
    ry_ipa_fw_free(&g_ipa_fw);
    ry_dsc_exports_free(&g_dsc);
    if (g_ram) { free(g_ram); g_ram = NULL; }
    ry_fb_shutdown();
    ry_dart_shutdown();
    g_ready = 0;
    g_backend = RY_BACKEND_NONE;
    g_ram_bytes = 0;
    g_live_stage = RY_STAGE_IDLE;
    g_live_insns = 0;
    g_live_max = 0;
    g_live_pc = 0;
    g_stop_requested = 0;
    g_boot_ready = 0;
}

int ry_engine_backend(void) { return g_backend; }

uint64_t ry_engine_kernel_entry(void) { return g_kernel_entry; }

int ry_engine_boot_kernel(const void *data, uint64_t len, uint64_t max_insns,
                          RyEngineStatus *out) {
    if (out) memset(out, 0, sizeof(*out));
    if (!g_ready) { if (out) set_detail(out, "引擎未初始化"); return -1; }
    if (g_backend != RY_BACKEND_INTERP) {
        if (out) set_detail(out, "内核引导目前只在解释器后端可用");
        return -2;
    }

    MachoInfo info;
    uint64_t entry = 0;
    int rc = macho_load_kernel((const uint8_t *)data, len, g_ram, g_ram_bytes, 0,
                               &entry, &info);
    if (rc != 0) {
        if (out) set_detail(out, "Mach-O 解析失败 rc=%d", rc);
        return rc;
    }
    g_kernel_entry = entry;
    g_kernel_len = len;
    g_kernel_segs = info.segments;
    g_kernel_fileset = info.fileset;

    if (out) {
        out->ok = 1;
        out->ram_bytes = g_ram_bytes;
        out->backend = g_backend;
        set_detail(out, "载入 %d 段，__TEXT@0x%llx，入口 0x%llx%s%s",
                   info.segments,
                   (unsigned long long)info.text_vmaddr,
                   (unsigned long long)entry,
                   info.fileset ? "，fileset=" : "",
                   info.fileset ? info.nested_name : "");
    }

    /* Start the CPU at the entry point with a zeroed x0 (boot args pointer). */
    g_live_stage = RY_STAGE_KERNEL;
    g_live_max = max_insns;
    g_live_insns = 0;
    g_live_pc = entry;
    ry_interp_reset(g_interp, entry);
    g_interp->cpu.el = 1;
    g_interp->uart_byte = g_uart_sink;
    g_interp->svc_handler = NULL;
    g_interp->svc_ctx = NULL;
    g_interp->pc_sample_every = RY_PC_SAMPLE_EVERY;   /* boot diagnostics */
    /* Kernel phase: execute up to the configured boot gate (or max_insns),
     * then hand off to the real EL0 guest userspace desktop. The kernel still
     * spins in `yield; b .` waiting for GIC/timer interrupts; once IRQ injection
     * lands, this gate becomes the interrupt-driven XNU boot path. */
    uint64_t k_budget = g_boot_gate;
    if (max_insns > 0 && max_insns < k_budget) k_budget = max_insns;
    int run = ry_interp_run(g_interp, 0, k_budget);
    g_live_insns = g_interp->insns;
    g_live_pc = g_interp->cpu.pc;

    /* Summarise PC diversity: distinct sample PCs / total samples. Low ratio
     * means the guest is spinning in a tight loop, high means it is making
     * progress through real code. */
    unsigned distinct = 0;
    for (uint32_t i = 0; i < g_interp->pc_sample_count; i++) {
        int seen = 0;
        for (uint32_t j = 0; j < i; j++)
            if (g_interp->pc_samples[j] == g_interp->pc_samples[i]) { seen = 1; break; }
        if (!seen) distinct++;
    }

    if (run == RY_ERR_UNSUPPORTED) {
        if (out) set_detail(out, "执行 %llu 条后遇到未实现指令 0x%08x @ 0x%llx",
                            (unsigned long long)g_interp->insns,
                            g_interp->unsupported_insn,
                            (unsigned long long)g_interp->unsupported_pc);
    } else if (run == RY_ERR_MEM) {
        if (out) set_detail(out, "执行 %llu 条后访存越界 va=0x%llx pa=0x%llx%s",
                            (unsigned long long)g_interp->insns,
                            (unsigned long long)g_interp->fault_va,
                            (unsigned long long)g_interp->fault_pa,
                            g_interp->perm_fault ? "（写只读页）" : "");
    } else if (run == RY_ERR_STOPPED) {
        if (out) set_detail(out, "已手动停止 · 执行 %llu 条 pc=0x%llx",
                            (unsigned long long)g_interp->insns,
                            (unsigned long long)g_interp->cpu.pc);
    } else if (run == RY_ERR_LIMIT) {
        if (out) {
            /* First 3 sampled PCs, for spin detection. */
            uint64_t p0 = g_interp->pc_sample_count > 0 ? g_interp->pc_samples[0] : 0;
            uint64_t p1 = g_interp->pc_sample_count > 1 ? g_interp->pc_samples[1] : 0;
            uint64_t p2 = g_interp->pc_sample_count > 2 ? g_interp->pc_samples[2] : 0;
            uint32_t i0 = g_interp->pc_sample_count > 0 ? g_interp->pc_sample_insn[0] : 0;
            uint32_t i1 = g_interp->pc_sample_count > 1 ? g_interp->pc_sample_insn[1] : 0;
            uint32_t i2 = g_interp->pc_sample_count > 2 ? g_interp->pc_sample_insn[2] : 0;
            set_detail(out, "kc=%lluB entry=0x%llx segs=%d fs=%d | "
                       "已执行 %llu 条（上限）pc=0x%llx；采样 %u/%u 不同 "
                       "[PC0=0x%llx:0x%x PC1=0x%llx:0x%x PC2=0x%llx:0x%x]",
                       (unsigned long long)g_kernel_len,
                       (unsigned long long)g_kernel_entry,
                       g_kernel_segs, g_kernel_fileset,
                       (unsigned long long)g_interp->insns,
                       (unsigned long long)g_interp->cpu.pc,
                       distinct, g_interp->pc_sample_count,
                       (unsigned long long)p0, i0,
                       (unsigned long long)p1, i1,
                       (unsigned long long)p2, i2);
        }
    } else if (run == RY_ERR_SVC) {
        if (out) set_detail(out, "执行 %llu 条后触发 SVC 0x%x @ 0x%llx",
                            (unsigned long long)g_interp->insns,
                            g_interp->svc_imm,
                            (unsigned long long)g_interp->svc_pc);
    } else if (run == RY_ERR_HALT) {
        if (out) set_detail(out, "执行 %llu 条后停机（WFI/WFE/BRK）pc=0x%llx",
                            (unsigned long long)g_interp->insns,
                            (unsigned long long)g_interp->cpu.pc);
    } else {
        if (out) set_detail(out, "执行 %llu 条后退出 rc=%d pc=0x%llx",
                            (unsigned long long)g_interp->insns, run,
                            (unsigned long long)g_interp->cpu.pc);
    }

    if (run == RY_ERR_LIMIT && !g_stop_requested) {
        /* Hand off from EL1 kernel to EL0 guest userspace desktop. */
        int urc = ry_engine_start_desktop();
        if (urc == 0) {
            ry_userspace_run(max_insns);
            g_live_insns = ry_userspace_insns() + g_interp->insns;
            g_boot_ready = 0;
            if (out) set_detail(out, "内核 %llu 条 → 用户态桌面 %llu 条",
                                (unsigned long long)g_interp->insns,
                                (unsigned long long)ry_userspace_insns());
            return 0;
        }
        if (out) set_detail(out, "内核完成但用户态桌面启动失败 rc=%d", urc);
        return urc;
    }
    return run;
}

/* ---------------- guest userspace (EL0 desktop) ---------------- */

int ry_engine_start_desktop(void) {
    if (!g_ready || !g_interp || !g_ram) return -1;
    int rc = ry_userspace_init(g_interp, g_ram, g_ram_bytes, g_uart_sink,
                               app_thunk_handler, NULL,
                               engine_dsc_symbol_resolver, NULL,
                               g_app_bytes_provider, g_app_bytes_ctx);
    if (rc != 0) return rc;
    g_live_stage = RY_STAGE_APP;
    g_boot_ready = 1;
    return 0;
}

int ry_engine_desktop_set_apps(const RyUsAppDesc *apps, uint32_t count) {
    return ry_userspace_set_apps(apps, count);
}

int ry_engine_desktop_add_app(uint32_t index, const char *name,
                              uint32_t color, uint32_t id,
                              const uint8_t *icon_rgba) {
    return ry_userspace_set_app_slot(index, name, color, id, icon_rgba);
}

void ry_engine_desktop_touch(uint32_t x, uint32_t y, uint32_t type, uint32_t id) {
    ry_userspace_touch(x, y, type, id);
    ry_mt_inject(x, y, type, id);
}

int ry_engine_desktop_active(void) { return ry_userspace_active(); }
int ry_engine_desktop_exited(void) { return ry_userspace_desktop_exited(); }
uint32_t ry_engine_desktop_active_app(void) { return ry_userspace_active_app(); }
uint64_t ry_engine_userspace_insns(void) { return ry_userspace_insns(); }

void ry_engine_set_app_bytes(ry_us_app_bytes_fn fn, void *ctx) {
    g_app_bytes_provider = fn;
    g_app_bytes_ctx = ctx;
}

int ry_engine_launch_app(uint32_t index) {
    if (!g_ready || !ry_userspace_active()) return -1;
    /* Ask the guest desktop to launch by injecting a synthetic icon tap at
     * the corresponding grid cell; guest-side hit testing performs the launch. */
    int col = (int)(index % 4), row = (int)(index / 4);
    uint32_t x = (uint32_t)(84 + col * 220 + 40);
    uint32_t y = (uint32_t)(150 + row * 168 + 40);
    ry_userspace_touch(x, y, RY_TOUCH_DOWN, 1);
    ry_userspace_touch(x, y, RY_TOUCH_UP, 1);
    return 0;
}

void ry_engine_set_uart(void (*sink)(char)) {
    g_uart_sink = sink;
    if (g_interp) g_interp->uart_byte = sink;
}

void ry_engine_set_host_io(const RyAppHostIO *io) {
    if (io) g_host_io = *io;
    else memset(&g_host_io, 0, sizeof(g_host_io));
}

void ry_engine_set_vfs_host(const RyVfsHost *host) {
    if (host) g_vfs_host = *host;
    else memset(&g_vfs_host, 0, sizeof(g_vfs_host));
}

int ry_engine_mount_rootfs(void) {
    if (!g_vfs_host.open || !g_vfs_host.mkdir || !g_vfs_host.write) return RY_VFS_ERR_IO;
    ry_rootfs_init(&g_rootfs, &g_vfs_host, "Documents/rootfs");
    int rc = ry_rootfs_mount(&g_rootfs);
    if (g_uart_sink) {
        char buf[160];
        snprintf(buf, sizeof(buf), "rootfs: mount %s rc=%d files=%u %s",
                 rc == 0 ? "OK" : "FAIL", rc, g_rootfs.file_count,
                 rc == 0 ? "" : ry_rootfs_last_error());
        for (char *p = buf; *p; p++) g_uart_sink(*p);
        g_uart_sink('\n');
    }
    return rc;
}

RyRootfs *ry_engine_rootfs(void) { return g_rootfs.mounted ? &g_rootfs : NULL; }

/* Minimal EL0 host ABI: x16 holds the call number, x0..x4 hold arguments,
 * x0 receives the return value. Unknown calls trap with svc_imm/svc_pc set so
 * the caller gets an exact PC for the missing syscall. */
/* ---------------- minimal dyld / libSystem host symbol bridge ----------------
 * Each imported symbol is assigned a synthetic guest VA in [RY_THUNK_BASE, ...).
 * The interpreter dispatches branches there into app_thunk_handler(), which
 * implements the small C-runtime surface needed before full system frameworks
 * exist, and logs every unknown symbol so the next missing dependency is
 * immediately visible in the raw log. */
static RyDyldThunk g_thunks[RY_THUNK_MAX];
static uint32_t g_thunk_count;
static uint64_t g_guest_heap = 0x60000000ull;
#define RY_GUEST_HEAP_END 0x6ff00000ull

static void engine_uart_text(const char *s) {
    if (!g_uart_sink) return;
    for (; *s; s++) g_uart_sink(*s);
}

static uint64_t guest_alloc(RyInterp *in, uint64_t size) {
    if (size > (1ull << 26)) size = 1ull << 26;
    size = (size + 15ull) & ~15ull;
    uint64_t p = g_guest_heap;
    g_guest_heap += size;
    if (g_guest_heap > RY_GUEST_HEAP_END || p + size > in->mem_size) return 0;
    memset(in->mem + p, 0, (size_t)size);
    return p;
}

static uint64_t guest_cstr(RyInterp *in, uint64_t ptr, uint64_t max_len) {
    if (ptr >= in->mem_size) return 0;
    uint64_t avail = in->mem_size - ptr;
    if (max_len < avail) avail = max_len;
    for (uint64_t i = 0; i < avail; i++)
        if (in->mem[ptr + i] == 0) return i;
    return avail;
}

static int app_thunk_handler(void *ctx, RyInterp *in, uint32_t index) {
    (void)ctx;
    if (index >= g_thunk_count) return RY_ERR_PC;
    RyDyldThunk *t = &g_thunks[index];
    RyCpu *c = &in->cpu;
    const char *n = t->name;
    uint64_t a0 = c->x[0], a1 = c->x[1], a2 = c->x[2], a3 = c->x[3];
    (void)a3;

    /* Return from a BLR-style call. BR-style calls into a thunk leave LR
     * unchanged; we always return to whatever LR currently holds. */
    if (c->x[30] == 0) { in->halted = 1; return RY_ERR_HALT; }
    c->pc = c->x[30];

    if (!strcmp(n, "malloc") || !strcmp(n, "malloc_zone_malloc")) {
        c->x[0] = guest_alloc(in, a0 ? a0 : 16);
        return RY_OK;
    }
    if (!strcmp(n, "calloc") || !strcmp(n, "malloc_zone_calloc")) {
        uint64_t sz = a0 * a1;
        c->x[0] = guest_alloc(in, sz ? sz : 16);
        return RY_OK;
    }
    if (!strcmp(n, "realloc") || !strcmp(n, "malloc_zone_realloc")) {
        uint64_t p = guest_alloc(in, a1 ? a1 : 16);
        if (p && a0 && a0 < in->mem_size) {
            uint64_t old = guest_cstr(in, a0, 1ull << 20);
            uint64_t cp = a1 < old ? a1 : old;
            memcpy(in->mem + p, in->mem + a0, (size_t)cp);
        }
        c->x[0] = p;
        return RY_OK;
    }
    if (!strcmp(n, "free") || !strcmp(n, "malloc_zone_free") ||
        !strcmp(n, "objc_release") || !strcmp(n, "objc_autorelease") ||
        !strcmp(n, "objc_autoreleaseReturnValue") ||
        !strcmp(n, "objc_retainAutoreleasedReturnValue") ||
        !strcmp(n, "objc_retain") || !strcmp(n, "objc_retainAutorelease")) {
        c->x[0] = a0;
        return RY_OK;
    }
    if (!strcmp(n, "memcpy") || !strcmp(n, "memmove") || !strcmp(n, "__memcpy_chk")) {
        if (a0 + a2 <= in->mem_size && a1 + a2 <= in->mem_size)
            memmove(in->mem + a0, in->mem + a1, (size_t)a2);
        c->x[0] = a0;
        return RY_OK;
    }
    if (!strcmp(n, "memset") || !strcmp(n, "__memset_chk")) {
        if (a0 + a2 <= in->mem_size) memset(in->mem + a0, (int)a1, (size_t)a2);
        c->x[0] = a0;
        return RY_OK;
    }
    if (!strcmp(n, "memcmp") || !strcmp(n, "bcmp")) {
        uint64_t n2 = a2;
        if (a0 + n2 > in->mem_size || a1 + n2 > in->mem_size) { c->x[0] = 0; return RY_OK; }
        int r = memcmp(in->mem + a0, in->mem + a1, (size_t)n2);
        c->x[0] = (uint64_t)(int64_t)r;
        return RY_OK;
    }
    if (!strcmp(n, "strlen") || !strcmp(n, "strnlen")) {
        uint64_t lim = !strcmp(n, "strnlen") ? a1 : (1ull << 26);
        c->x[0] = guest_cstr(in, a0, lim);
        return RY_OK;
    }
    if (!strcmp(n, "strcmp") || !strcmp(n, "strncmp")) {
        uint64_t la = guest_cstr(in, a0, 1ull << 20), lb = guest_cstr(in, a1, 1ull << 20);
        uint64_t lim = !strcmp(n, "strncmp") ? a2 : (la > lb ? la : lb) + 1;
        int r = 0;
        for (uint64_t k = 0; k < lim && k <= la && k <= lb; k++) {
            if (in->mem[a0 + k] != in->mem[a1 + k]) {
                r = (int)in->mem[a0 + k] - (int)in->mem[a1 + k]; break;
            }
            if (!in->mem[a0 + k]) break;
        }
        c->x[0] = (uint64_t)(int64_t)r;
        return RY_OK;
    }
    if (!strcmp(n, "strcpy") || !strcmp(n, "strncpy") || !strcmp(n, "stpcpy")) {
        uint64_t len = guest_cstr(in, a1, 1ull << 20);
        if (!strcmp(n, "strncpy") && len > a2) len = a2;
        if (a0 + len + 1 <= in->mem_size && a1 + len <= in->mem_size) {
            memcpy(in->mem + a0, in->mem + a1, (size_t)len);
            in->mem[a0 + len] = 0;
        }
        c->x[0] = a0;
        return RY_OK;
    }
    if (!strcmp(n, "objc_msgSend") || !strcmp(n, "objc_msgSendSuper2") ||
        !strcmp(n, "objc_msgSend_stret")) {
        c->x[0] = 0;
        return RY_OK;
    }
    if (!strcmp(n, "__stack_chk_fail") || !strcmp(n, "abort")) {
        engine_uart_text("dyld: ");
        engine_uart_text(n);
        engine_uart_text(" called\n");
        in->halted = 1;
        return RY_ERR_HALT;
    }
    if (!strcmp(n, "exit") || !strcmp(n, "_exit")) {
        in->halted = 1;
        return RY_ERR_HALT;
    }
    if (!strcmp(n, "pthread_self") || !strcmp(n, "_pthread_self")) {
        c->x[0] = 0x1000;
        return RY_OK;
    }
    if (!strcmp(n, "pthread_once") || !strcmp(n, "pthread_mutex_lock") ||
        !strcmp(n, "pthread_mutex_unlock") || !strcmp(n, "pthread_cond_broadcast") ||
        !strcmp(n, "dispatch_once_f")) {
        if (a0 && a0 + 8 <= in->mem_size && !strcmp(n, "pthread_once")) {
            uint64_t flag; memcpy(&flag, in->mem + a0, 8);
            if (!flag) {
                flag = 1; memcpy(in->mem + a0, &flag, 8);
            }
        }
        c->x[0] = 0;
        return RY_OK;
    }
    if (!strcmp(n, "getpid") || !strcmp(n, "getppid")) { c->x[0] = 1; return RY_OK; }
    if (!strcmp(n, "mach_task_self") || !strcmp(n, "mach_task_self_")) { c->x[0] = 0x803; return RY_OK; }
    if (!strcmp(n, "mach_absolute_time")) { c->x[0] = in->insns; return RY_OK; }
    if (!strcmp(n, "sysconf")) { c->x[0] = 4096; return RY_OK; }
    if (!strcmp(n, "_dyld_get_image_count")) { c->x[0] = 1; return RY_OK; }
    if (!strcmp(n, "_dyld_get_image_header")) { c->x[0] = 0x20000000ull; return RY_OK; }
    if (!strcmp(n, "_dyld_get_image_name")) {
        uint64_t p = guest_alloc(in, 32);
        if (p) memcpy(in->mem + p, "App", 4);
        c->x[0] = p;
        return RY_OK;
    }
    if (!strcmp(n, "_dyld_get_image_vmaddr_slide")) { c->x[0] = 0; return RY_OK; }
    if (!strcmp(n, "dlopen") || !strcmp(n, "dlsym") ||
        !strcmp(n, "dlclose") || !strcmp(n, "dlerror")) { c->x[0] = 0; return RY_OK; }
    if (!strcmp(n, "puts") || !strcmp(n, "printf") || !strcmp(n, "NSLog") ||
        !strcmp(n, "syslog")) {
        if (a0 && a0 < in->mem_size) {
            uint64_t l = guest_cstr(in, a0, 512);
            if (g_host_io.write) g_host_io.write(g_host_io.ctx, (const char *)(in->mem + a0), l);
            else { for (uint64_t i = 0; i < l; i++) engine_uart_text((const char *)(in->mem + a0 + i)); }
        }
        c->x[0] = 0;
        return RY_OK;
    }

    engine_uart_text("dyld: unresolved host symbol '");
    engine_uart_text(n);
    engine_uart_text("' ordinal=");
    char num[32]; snprintf(num, sizeof(num), "%u (addend=%d) @slot=%u\n",
                           (unsigned)t->lib_ordinal, (int)t->addend, (unsigned)index);
    engine_uart_text(num);
    c->x[0] = 0;
    return RY_OK;
}

int ry_engine_app_svc_handler(RyInterp *in, uint32_t imm, void *ctx) {
    (void)imm; (void)ctx;
    RyCpu *c = &in->cpu;
    uint64_t call = c->x[16];
    /* Negative x16 selects an XNU Mach trap (osfmk/kern/syscall_sw.c).
     * Real DSC frameworks and imported IPAs cross this boundary directly. */
    if ((int64_t)call < 0 && ry_mach_trap(&g_mach, in, (int64_t)call)) return 0;
    if (ry_userspace_vfs_svc(in, call)) return 0;
    if (call == RY_US_SVC_BOOTSTRAP) { ry_userspace_bootstrap_svc(in); return 0; }
    if (call == RY_US_SVC_YIELD) return RY_ERR_YIELD;
    if (call == RY_APP_SVC_FB_RECT || call == RY_US_SVC_FB_RECT) {
        ry_fb_rect((int)c->x[0], (int)c->x[1], (int)c->x[2], (int)c->x[3], (uint32_t)c->x[4]);
        c->x[0] = 0;
        return 0;
    }
    if (call == RY_APP_SVC_INPUT || call == RY_US_SVC_INPUT) {
        uint64_t ev = 0, id = 0;
        if (ry_userspace_app_input(&ev, &id)) { c->x[0] = ev; c->x[1] = id; }
        else { c->x[0] = 0; c->x[1] = 0; }
        return 0;
    }
    if (call == RY_APP_SVC_TIME || call == RY_US_SVC_TIME) {
        c->x[0] = ry_userspace_insns() / 10000ull;
        return 0;
    }
    if (call == RY_APP_SVC_EXIT) {
        in->halted = 1;
        return RY_ERR_HALT;
    }
    if (call == RY_APP_SVC_WRITE) {
        uint64_t ptr = c->x[1], len = c->x[2];
        if (len > 4096) len = 4096;
        if (ptr + len <= in->mem_size) {
            const char *s = (const char *)(in->mem + ptr);
            if (g_host_io.write) c->x[0] = (uint64_t)g_host_io.write(g_host_io.ctx, s, len);
            else {
                for (uint64_t i = 0; i < len; i++)
                    if (g_uart_sink) g_uart_sink(s[i]);
                c->x[0] = len;
            }
        } else c->x[0] = (uint64_t)-1;
        return 0;
    }
    if (call == RY_APP_SVC_FB) {
        ry_fb_guest_fill((uint32_t)c->x[2]);
        c->x[0] = 0;
        return 0;
    }
    if (call == RY_APP_SVC_VFS_READ || call == RY_APP_SVC_VFS_WRITE) {
        uint64_t pp = c->x[0], pl = c->x[1], bp = c->x[2], bl = c->x[3];
        if (pl > 256 || bl > (1ull << 20) || pp + pl > in->mem_size || bp + bl > in->mem_size) {
            c->x[0] = (uint64_t)-1;
            return 0;
        }
        if (call == RY_APP_SVC_VFS_READ)
            c->x[0] = g_host_io.vfs_read
                ? (uint64_t)g_host_io.vfs_read(g_host_io.ctx, (const char *)(in->mem + pp), pl,
                                              in->mem + bp, bl)
                : (uint64_t)-1;
        else
            c->x[0] = g_host_io.vfs_write
                ? (uint64_t)g_host_io.vfs_write(g_host_io.ctx, (const char *)(in->mem + pp), pl,
                                               in->mem + bp, bl)
                : (uint64_t)-1;
        return 0;
    }
    return RY_ERR_SVC;
}

int ry_engine_run_ipa(const uint8_t *ipa, uint64_t len, uint64_t max_insns,
                      RyEngineStatus *out, char *diag, size_t diag_cap) {
    if (out) memset(out, 0, sizeof(*out));
    if (diag && diag_cap) diag[0] = 0;
    if (!g_ready || !g_interp) {
        if (out) set_detail(out, "引擎未初始化");
        return -1;
    }

    uint64_t load_base = 0x20000000ull;   /* 512 MiB, clear of kernel at 4 MiB */
    memset(g_thunks, 0, sizeof(g_thunks));
    g_thunk_count = 0;
    g_guest_heap = 0x60000000ull;
    ry_ipa_fw_free(&g_ipa_fw);
    int fw_count = ry_ipa_fw_scan(&g_ipa_fw, ipa, len, 0x40000000ull);
    if (fw_count > 0) {
        char buf[128];
        snprintf(buf, sizeof(buf), "dyld: bundled frameworks=%d exports=%u\n",
                 fw_count, (unsigned)g_ipa_fw.sym_count);
        engine_uart_text(buf);
    }
    RyAppLoad app;
    memset(&app, 0, sizeof(app));
    app.thunks = g_thunks;
    app.thunk_cap = RY_THUNK_MAX;
    if (g_dsc.syms || g_dsc.exports || g_ipa_fw.sym_count) {
        app.symbol_resolver = engine_dsc_symbol_resolver;
        app.symbol_resolver_ctx = NULL;
    }
    char exec[128];
    memset(exec, 0, sizeof(exec));
    int rc = ry_app_load_ipa(ipa, len, g_ram, g_ram_bytes, load_base, &app,
                             exec, sizeof(exec), diag, diag_cap);
    if (rc != 0) {
        if (out) set_detail(out, "IPA 加载失败 rc=%d %s", rc, diag ? diag : "");
        return rc;
    }
    for (uint32_t fi = 0; fi < g_ipa_fw.count; fi++) {
        char fdiag[256] = {0};
        (void)ry_ipa_fw_load(&g_ipa_fw, fi, g_ram, g_ram_bytes, &app,
                             fdiag, sizeof(fdiag));
    }
    g_dsc_resolved = app.dsc_resolved;
    {
        char buf[160];
        snprintf(buf, sizeof(buf), "dyld: DSC resolved=%u host thunks=%u symbols=%u\n",
                 (unsigned)g_dsc_resolved, (unsigned)app.thunk_count,
                 (unsigned)(g_dsc.sym_count + g_dsc.export_count + g_ipa_fw.sym_count));
        engine_uart_text(buf);
    }
    /* Append executable name to the diagnostic line when space permits. */
    if (diag && diag_cap) {
        size_t n = strlen(diag);
        if (n + 16 + strlen(exec) < diag_cap) {
            snprintf(diag + n, diag_cap - n, " exec=%s", exec);
        }
    }

    ry_interp_reset(g_interp, app.entry);
    g_interp->pac_strip = 1;             /* arm64e user pointers */
    g_thunk_count = app.thunk_count;
    g_interp->thunk_base = RY_THUNK_BASE;
    g_interp->thunk_count = app.thunk_count;
    g_interp->thunk_handler = app_thunk_handler;
    g_interp->thunk_ctx = NULL;
    g_interp->cpu.el = 0;                /* EL0 user app */
    g_interp->cpu.currentel = 0;
    g_interp->cpu.sp = app.stack_top;
    g_interp->cpu.x[0] = 1;              /* argc */
    g_interp->cpu.x[1] = app.stack_top + 8;   /* argv */
    g_interp->cpu.x[2] = app.stack_top + 24;  /* envp */
    g_interp->cpu.x[3] = 0;
    g_interp->uart_byte = g_uart_sink;
    g_interp->svc_handler = ry_engine_app_svc_handler;
    g_interp->svc_ctx = NULL;
    g_interp->pc_sample_every = RY_PC_SAMPLE_EVERY;

    g_live_stage = RY_STAGE_APP;
    g_live_max = max_insns;
    g_live_insns = 0;
    g_live_pc = app.entry;

    int run = ry_interp_run(g_interp, 0, max_insns);
    g_live_insns = g_interp->insns;
    g_live_pc = g_interp->cpu.pc;

    if (run == RY_ERR_HALT && g_interp->halted) {
        if (out) {
            out->ok = 1;
            set_detail(out, "App %s 正常退出 status=%llu，已执行 %llu 条",
                       exec, (unsigned long long)g_interp->cpu.x[0],
                       (unsigned long long)g_interp->insns);
        }
        return 0;
    }
    if (out) {
        out->ok = 0;
        out->ram_bytes = g_ram_bytes;
        out->backend = g_backend;
    }
    if (run == RY_ERR_STOPPED)
        set_detail(out, "App %s 已手动停止 · 执行 %llu 条 pc=0x%llx",
                   exec, (unsigned long long)g_interp->insns,
                   (unsigned long long)g_interp->cpu.pc);
    else if (run == RY_ERR_UNSUPPORTED)
        set_detail(out, "App %s 执行 %llu 条后遇到未实现指令 0x%08x @ 0x%llx",
                   exec, (unsigned long long)g_interp->insns,
                   g_interp->unsupported_insn, (unsigned long long)g_interp->unsupported_pc);
    else if (run == RY_ERR_SVC)
        set_detail(out, "App %s 执行 %llu 条后触发未实现的 SVC 0x%x @ 0x%llx (x16=0x%llx)",
                   exec, (unsigned long long)g_interp->insns,
                   g_interp->svc_imm, (unsigned long long)g_interp->svc_pc,
                   (unsigned long long)g_interp->cpu.x[16]);
    else if (run == RY_ERR_MEM)
        set_detail(out, "App %s 执行 %llu 条后访存越界 va=0x%llx pa=0x%llx",
                   exec, (unsigned long long)g_interp->insns,
                   (unsigned long long)g_interp->fault_va,
                   (unsigned long long)g_interp->fault_pa);
    else
        set_detail(out, "App %s 执行 %llu 条后退出 rc=%d pc=0x%llx",
                   exec, (unsigned long long)g_interp->insns, run,
                   (unsigned long long)g_interp->cpu.pc);
    return run;
}

uint32_t ry_engine_last_trace(uint64_t *pcs, uint32_t *insns, uint32_t cap) {
    if (!g_interp || !pcs || !insns || !cap) return 0;
    if (cap > 32) cap = 32;
    uint32_t n = g_interp->trace_head < cap ? g_interp->trace_head : cap;
    uint32_t first = (g_interp->trace_head - n) & 31u;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t slot = (first + i) & 31u;
        pcs[i] = g_interp->trace_pc[slot];
        insns[i] = g_interp->trace_insn[slot];
    }
    return n;
}

void ry_engine_last_fault(uint64_t *va, uint64_t *pa, int *perm) {
    if (!g_interp) { if (va) *va = 0; if (pa) *pa = 0; if (perm) *perm = 0; return; }
    if (va) *va = g_interp->fault_va;
    if (pa) *pa = g_interp->fault_pa;
    if (perm) *perm = g_interp->perm_fault;
}

const char *ry_engine_detail(const RyEngineStatus *s) { return s->detail; }

/* ---- framebuffer readback ---- */
const uint8_t *ry_engine_fb_pixels(void) { return ry_fb_pixels(); }
unsigned ry_engine_fb_width(void)  { return RY_FB_WIDTH; }
unsigned ry_engine_fb_height(void) { return RY_FB_HEIGHT; }
int ry_engine_fb_is_test(void) { return ry_fb_is_test_pattern(); }
int ry_engine_fb_guest_output(void) { return ry_fb_has_guest_output(); }
void ry_engine_fb_redraw_test(void) { ry_fb_draw_test_pattern(); }
