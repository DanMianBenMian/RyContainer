#ifndef RY_INTERP_H
#define RY_INTERP_H

#include <stdint.h>

/* Return codes. */
enum {
    RY_OK = 0,
    RY_ERR_PC = -1,           /* PC outside guest memory */
    RY_ERR_MEM = -2,          /* load/store outside guest memory */
    RY_ERR_UNSUPPORTED = -3,  /* instruction not implemented */
    RY_ERR_LIMIT = -4,        /* instruction budget exhausted */
    RY_ERR_HALT = -5,         /* WFI/WFE/HLT/BRK */
    RY_ERR_SVC = -6,          /* SVC/HVC/SMC (svc_imm holds the immediate) */
    RY_ERR_STOPPED = -7,      /* host requested stop via progress callback */
    RY_ERR_YIELD = -8,        /* guest userspace yielded to the scheduler */
};

typedef struct {
    uint64_t x[31];
    uint64_t sp;
    uint64_t pc;
    uint64_t nzcv;
    __uint128_t v[32];        /* SIMD/FP registers */
    uint64_t fpcr, fpsr;

    /* System registers that early boot actually reads back. */
    uint64_t sctlr_el1, tcr_el1, ttbr0_el1, ttbr1_el1, mair_el1;
    uint64_t tpidr_el0, tpidr_el1, tpidrro_el0;
    uint64_t elr_el1, spsr_el1, sp_el0, sp_el1, daif;
    uint64_t currentel, spsr_el2, elr_el2, vbar_el1, cpacr_el1;
    uint64_t cntfrq_el0, cntvct_el0, cntpct_el0;
    uint64_t esr_el1, far_el1, mpidr_el1;
    uint32_t el;
} RyCpu;

/* Called periodically from the interpreter loop so the host UI can show live
 * executed instruction counts without polling a lock. Return non-zero to ask
 * the interpreter to stop cooperatively (RY_ERR_STOPPED). */
typedef int (*ry_interp_progress_fn)(uint64_t insns, uint64_t max_insns,
                                     uint64_t pc, void *ctx);

struct RyInterp;

/* Optional host handler for EL0/EL1 SVC. Return 0 to continue after the SVC,
 * or any RY_ERR_* code to stop. NULL keeps the default SVC trap behavior. */
typedef int (*ry_interp_svc_fn)(struct RyInterp *in, uint32_t imm, void *ctx);
typedef int (*ry_thunk_fn)(void *ctx, struct RyInterp *in, uint32_t index);
/* Demand-paging hook: called once per 4 KiB guest page before the interpreter
 * reads or writes it. The host commits OS virtual memory and, for pages in the
 * dyld_shared_cache VA range, fills the page from the corresponding subcache
 * file. Return 1 on success, 0 on unrecoverable fault. */
typedef int (*ry_page_fault_fn)(struct RyInterp *in, uint64_t page_va, void *ctx);

#define RY_THUNK_STRIDE 16u
#define RY_PAGE_SHIFT   12u
#define RY_PAGE_SIZE    (1ull << RY_PAGE_SHIFT)

/* Optional Apple SPTM/TXM `genter` monitor-call handler.
 * Returns 1 when the instruction was handled (PC already advanced). */
typedef int (*ry_interp_sptm_fn)(struct RyInterp *in, uint32_t word,
                                 uint64_t x16, void *ctx);

typedef struct RyInterp {
    RyCpu cpu;
    uint8_t *mem;
    uint64_t mem_size;
    uint64_t insns;
    uint32_t unsupported_insn;
    uint64_t unsupported_pc;
    int halted;
    int last_error;
    uint32_t svc_imm;
    uint64_t svc_pc;

    /* Exclusive monitor (LDXR/STXR): one slot is enough for these guests. */
    uint64_t excl_addr;
    uint32_t excl_size;
    uint64_t excl_val;

    /* Guest UART output (kernel printk). Set by the host before running. */
    void (*uart_byte)(char);
    uint64_t fault_pa;      /* last faulting physical address */
    uint64_t fault_va;      /* last faulting virtual address */
    int perm_fault;         /* last access was a write to a read-only page */

    /* PC sampling for boot diagnostics: every SAMPLE_EVERY instructions we
     * record a PC into a ring. Lets the UI tell "making progress" (many
     * distinct PCs) from "spinning in a loop" (few PCs repeated). */
    uint64_t pc_samples[64];
    uint32_t pc_sample_insn[64];   /* instruction word at each sampled PC */
    uint32_t pc_sample_count;
    uint32_t pc_sample_every;

    /* Live progress reporting (preserved across ry_interp_reset). */
    ry_interp_progress_fn progress;
    void *progress_ctx;
    uint64_t progress_every;

    /* Optional SVC handler and context (preserved across reset). */
    ry_interp_svc_fn svc_handler;
    void *svc_ctx;

    /* Cooperative stop request from the host UI thread. */
    volatile int stop_requested;
    /* Strip arm64e PAC signature bits from EL0 branch targets (no PAC keys). */
    int pac_strip;

    /* Last 32 executed (pc, insn) pairs for failure diagnostics. */
    uint64_t trace_pc[32];
    uint32_t trace_insn[32];
    uint32_t trace_head;

    /* Host symbol bridge: branches into [thunk_base, thunk_base + n*stride)
     * are dispatched to the host instead of fetching guest instructions. */
    uint64_t thunk_base;
    uint32_t thunk_count;
    ry_thunk_fn thunk_handler;
    void *thunk_ctx;

    /* Apple SPTM monitor call (`genter` 0x00201420 / 0xd4e00000). */
    ry_interp_sptm_fn sptm_handler;
    void *sptm_ctx;

    /* Sparse guest address space + demand paging (DSC-backed). */
    ry_page_fault_fn page_fault;
    void *page_fault_ctx;
    uint8_t *page_loaded;          /* bitmap: 1 bit per 4 KiB page */
    uint64_t page_loaded_bits;
} RyInterp;
#define RY_PC_SAMPLE_EVERY 131072u
#define RY_PROGRESS_EVERY  65536u

/* One translation descriptor walk. */
typedef struct {
    uint64_t pa;
    int ok;
    int perm;      /* 1 = read-only */
} TransResult;

int mmu_translate(RyInterp *in, uint64_t va, TransResult *out);
int mmu_device_read(RyInterp *in, uint64_t pa, unsigned size, uint64_t *out);
int mmu_device_write(RyInterp *in, uint64_t pa, unsigned size, uint64_t v);

#ifdef __cplusplus
extern "C" {
#endif

/* Shared accessors, so every decoder file reads registers the same way. */
#define RY_X(in, i)      ((i) == 31 ? 0ull : (in)->cpu.x[(i)])
#define RY_XSET(in, i, v) do { if ((i) != 31) (in)->cpu.x[(i)] = (v); } while (0)

/* Ensure the 4 KiB page containing `va` is materialized in in->mem before
 * any direct byte access.  Cheap bitmap check on the hot path. */
static inline int ry_ensure_page(RyInterp *in, uint64_t va) {
    if (!in->page_fault) return 1;
    uint64_t idx = va >> RY_PAGE_SHIFT;
    if (idx < in->page_loaded_bits &&
        (in->page_loaded[idx >> 3] & (uint8_t)(1u << (idx & 7u))))
        return 1;
    if (!in->page_fault(in, va & ~(RY_PAGE_SIZE - 1u), in->page_fault_ctx))
        return 0;
    if (idx < in->page_loaded_bits)
        in->page_loaded[idx >> 3] |= (uint8_t)(1u << (idx & 7u));
    return 1;
}

void ry_interp_reset(RyInterp *in, uint64_t entry);
int ry_interp_step(RyInterp *in);
int ry_interp_run(RyInterp *in, uint64_t stop_pc, uint64_t max_insns);
void ry_interp_request_stop(RyInterp *in);   /* max_insns == 0 means unlimited */

/* Internal helpers shared between the decoder and its sub-decoders. */
int decode_bitmask(unsigned n, unsigned imms, unsigned immr, int is64, uint64_t *out);
uint64_t rot_right(uint64_t v, unsigned amount, unsigned width);
uint32_t crc32_op(uint32_t acc, uint32_t data, unsigned variant);
uint64_t ry_sysreg_read(RyInterp *in, unsigned op0, unsigned op1,
                        unsigned crn, unsigned crm, unsigned op2);
void ry_sysreg_write(RyInterp *in, unsigned op0, unsigned op1,
                     unsigned crn, unsigned crm, unsigned op2, uint64_t value);
/* Returns 1 when the instruction is not a load/store, 0 when handled. */
int ry_interp_loadstore(RyInterp *in, uint32_t insn, uint64_t pc);
int ry_interp_pair_loadstore(RyInterp *in, uint32_t insn, uint64_t pc);
/* Returns 1 when not a SIMD/FP instruction, else the step result. */
int ry_interp_simd(RyInterp *in, uint32_t insn, uint64_t pc);

#ifdef __cplusplus
}
#endif
#endif
