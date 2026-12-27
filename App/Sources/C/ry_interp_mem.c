/*
 * Interpreter support: bitmask immediates, system registers, all load/store
 * forms, and scalar FP + basic SIMD.
 *
 * Split out of ry_interp.c to keep each decoder readable.
 */
#include <stdint.h>
#include <string.h>
#include <math.h>

#include "ry_interp.h"

#define BIT(x, n)       (((x) >> (n)) & 1u)
#define BITS(x, hi, lo) (((x) >> (lo)) & ((1u << ((hi) - (lo) + 1)) - 1u))
#define SEXT(v, bits)   ((int64_t)((uint64_t)(v) << (64 - (bits))) >> (64 - (bits)))
#define X(i)            ((i) == 31 ? 0ull : in->cpu.x[(i)])
#define XSET(i, v)      do { if ((i) != 31) in->cpu.x[(i)] = (v); } while (0)
#define MASK64          (~0ull)
#define MASK32          0xffffffffull

/* ---------------- bitmask immediate ---------------- */

int decode_bitmask(unsigned n, unsigned imms, unsigned immr, int is64, uint64_t *out) {
    unsigned combined = (n << 6) | (~imms & 0x3f);
    if (combined == 0) return 0;
    unsigned len = 31 - __builtin_clz(combined);
    if (len < 1) return 0;
    unsigned size = 1u << len;
    if (!is64 && size > 32) return 0;

    unsigned levels = size - 1;
    unsigned s = imms & levels;
    unsigned r = immr & levels;
    if (s == levels) return 0;

    uint64_t elem = (s == 63) ? MASK64 : ((1ull << (s + 1)) - 1);
    if (size < 64) elem &= ((1ull << size) - 1);
    uint64_t rotated;
    if (r == 0) rotated = elem;
    else {
        uint64_t mask = (size == 64) ? MASK64 : ((1ull << size) - 1);
        rotated = ((elem >> r) | (elem << (size - r))) & mask;
    }
    uint64_t replic = 0;
    for (unsigned i = 0; i < 64; i += size) replic |= rotated << i;
    *out = replic;
    return 1;
}

uint64_t rot_right(uint64_t v, unsigned amount, unsigned width) {
    uint64_t mask = (width == 64) ? MASK64 : ((1ull << width) - 1);
    v &= mask;
    amount %= width;
    if (!amount) return v;
    return ((v >> amount) | (v << (width - amount))) & mask;
}

/* ---------------- CRC32 (for the CRC32* instructions) ---------------- */

static uint32_t crc32_table(uint32_t poly, uint32_t acc, uint32_t data, int bytes) {
    for (int i = 0; i < bytes; i++) {
        acc ^= (data >> (8 * i)) & 0xff;
        for (int b = 0; b < 8; b++)
            acc = (acc & 1) ? ((acc >> 1) ^ poly) : (acc >> 1);
    }
    return acc;
}

uint32_t crc32_op(uint32_t acc, uint32_t data, unsigned variant) {
    /* variants: 0x10 CRC32B, 0x11 CRC32H, 0x12 CRC32W, 0x13 CRC32X,
                 0x14 CRC32CB, 0x15 CRC32CH, 0x16 CRC32CW, 0x17 CRC32CX */
    int isCastagnoli = (variant >= 0x14);
    uint32_t poly = isCastagnoli ? 0x82f63b78u : 0xedb88320u;
    int op = variant & 0x3;
    int bytes = (op == 0) ? 1 : (op == 1) ? 2 : 4;
    return crc32_table(poly, acc, data, bytes);
}

/* ---------------- system registers ---------------- */

#ifdef RY_SYSREG_TRACE
/* Local harness diagnostic only (not enabled in the shipped App): ring of
 * unknown system-register reads so we can identify which Apple-defined ID
 * register a kernel panic actually complained about. */
typedef struct { uint64_t pc; uint32_t enc; } RySysTrace;
RySysTrace g_ry_sys_trace[64];
unsigned g_ry_sys_trace_n;
static void sys_trace(RyInterp *in, unsigned op0, unsigned op1,
                      unsigned crn, unsigned crm, unsigned op2) {
    unsigned k = g_ry_sys_trace_n++ % 64;
    g_ry_sys_trace[k].pc = in->cpu.pc - 4;
    g_ry_sys_trace[k].enc = 0xd5200000u | (op0 << 19) | (op1 << 16)
                          | (crn << 12) | (crm << 8) | (op2 << 5) | 31u;
}
#else
static void sys_trace(RyInterp *in, unsigned op0, unsigned op1,
                      unsigned crn, unsigned crm, unsigned op2) {
    (void)in; (void)op0; (void)op1; (void)crn; (void)crm; (void)op2;
}
#endif

uint64_t ry_sysreg_read(RyInterp *in, unsigned op0, unsigned op1,
                        unsigned crn, unsigned crm, unsigned op2) {
    RyCpu *c = &in->cpu;
    /* S3_0_Cn_Cm_op2 for the registers early boot touches. */
    if (op0 == 3 && op1 == 0) {
        switch (crn) {
        case 0:
            /* M1 Firestorm (iPad13,19 / T8103): Apple implementer 0x61,
             * variant 0x2, part 0x23 (M1 P-core), revision 0x5. */
            if (crm == 0 && op2 == 0) return 0x612f0235ull;  /* MIDR_EL1 */
            break;
        case 1:
            if (crm == 0 && op2 == 0) return c->sctlr_el1;
            break;
        case 2:
            if (crm == 0 && op2 == 0) return c->ttbr0_el1;
            if (crm == 0 && op2 == 1) return c->ttbr1_el1;
            if (crm == 0 && op2 == 2) return c->tcr_el1;
            break;
        case 3:
            if (crm == 0 && op2 == 0) return c->mair_el1;
            break;
        case 4:
            if (crm == 0 && op2 == 0) return c->spsr_el1;
            if (crm == 0 && op2 == 1) return c->elr_el1;
            if (crm == 4 && op2 == 0) return c->spsr_el2;
            if (crm == 4 && op2 == 1) return c->elr_el2;
            break;
        case 5:
            if (crm == 2 && op2 == 0) return c->esr_el1;
            if (crm == 6 && op2 == 0) return c->far_el1;
            break;
        case 6:
            if (crm == 0 && op2 == 0) return c->cpacr_el1;
            break;
        case 12:
            if (crm == 0 && op2 == 0) return c->vbar_el1;
            break;
        case 13:
            if (crm == 0 && op2 == 2) return c->tpidr_el0;
            if (crm == 0 && op2 == 3) return c->tpidrro_el0;
            if (crm == 0 && op2 == 4) return c->tpidr_el1;
            if (crm == 0 && op2 == 0) return (uint64_t)(in->insns * 24);
            break;
        case 14:
            if (crm == 0 && op2 == 0) return c->cntfrq_el0 ? c->cntfrq_el0 : 24000000ull;
            break;
        }
    }
    if (op0 == 3 && op1 == 3 && crn == 0 && crm == 0) {
        if (op2 == 0) return c->cntvct_el0 ? c->cntvct_el0 : (uint64_t)(in->insns * 24);
        if (op2 == 1) return c->cntpct_el0 ? c->cntpct_el0 : (uint64_t)(in->insns * 24);
    }
    if (op0 == 3 && op1 == 0 && crn == 4 && crm == 0 && op2 == 0) return c->spsr_el1;
    if (op0 == 3 && op1 == 0 && crn == 0 && crm == 0 && op2 == 5) return c->mpidr_el1;
    if (op0 == 3 && op1 == 0 && crn == 4 && crm == 2 && op2 == 0) return c->currentel;
    /* AIDR_EL1 (S3_1_C0_C0_7): Apple auxiliary ID.
     * bit[4] = AMX, bit[0] = MUL53, bit[1] = WKDM. */
    if (op0 == 3 && op1 == 1 && crn == 0 && crm == 0 && op2 == 7) return 0x13ull;
    /* AMXIDR_EL1 (S3_6_C15_C2_7) — XNU machine_routines_apple.c AMX probe:
     *   tst x8, #0xffc0  -> panic if any high bit set
     *   lowest set bit in [5:0] selects AMX version 1..6
     *   version >= 5     -> secondary panic
     * Return version 1 (bit0=1), which satisfies both checks. */
    if (op0 == 3 && op1 == 6 && crn == 15 && crm == 2 && op2 == 7) return 0x1ull;
    /* Unknown system register: return 0 rather than failing the boot. */
    sys_trace(in, op0, op1, crn, crm, op2);
    return 0;
}

void ry_sysreg_write(RyInterp *in, unsigned op0, unsigned op1,
                     unsigned crn, unsigned crm, unsigned op2, uint64_t value) {
    RyCpu *c = &in->cpu;
    if (op0 == 3 && op1 == 0) {
        switch (crn) {
        case 1: if (crm == 0 && op2 == 0) { c->sctlr_el1 = value; return; } break;
        case 2:
            if (crm == 0 && op2 == 0) { c->ttbr0_el1 = value; return; }
            if (crm == 0 && op2 == 1) { c->ttbr1_el1 = value; return; }
            if (crm == 0 && op2 == 2) { c->tcr_el1 = value; return; }
            break;
        case 3: if (crm == 0 && op2 == 0) { c->mair_el1 = value; return; } break;
        case 4:
            if (crm == 0 && op2 == 0) { c->spsr_el1 = value; return; }
            if (crm == 0 && op2 == 1) { c->elr_el1 = value; return; }
            if (crm == 4 && op2 == 0) { c->spsr_el2 = value; return; }
            if (crm == 4 && op2 == 1) { c->elr_el2 = value; return; }
            break;
        case 5:
            if (crm == 2 && op2 == 0) { c->esr_el1 = value; return; }
            if (crm == 6 && op2 == 0) { c->far_el1 = value; return; }
            break;
        case 6: if (crm == 0 && op2 == 0) { c->cpacr_el1 = value; return; } break;
        case 12: if (crm == 0 && op2 == 0) { c->vbar_el1 = value; return; } break;
        case 13:
            if (crm == 0 && op2 == 2) { c->tpidr_el0 = value; return; }
            if (crm == 0 && op2 == 3) { c->tpidrro_el0 = value; return; }
            if (crm == 0 && op2 == 4) { c->tpidr_el1 = value; return; }
            break;
        case 14: if (crm == 0 && op2 == 0) { c->cntfrq_el0 = value; return; } break;
        }
    }
    if (op0 == 3 && op1 == 3 && crn == 0 && crm == 0) {
        if (op2 == 0) { c->cntvct_el0 = value; return; }
        if (op2 == 1) { c->cntpct_el0 = value; return; }
    }
    /* Barriers / cache maintenance / TLBI: nothing to do in a flat model. */
}

/* ---------------- load / store ---------------- */

static uint8_t *ptr_of(RyInterp *in, uint64_t addr, unsigned size) {
    if (addr > in->mem_size || size > in->mem_size - addr) return NULL;
    return in->mem + addr;
}

static int do_load(RyInterp *in, uint64_t va, unsigned size, int sign, uint64_t *out) {
    if (!ry_ensure_page(in, va)) return -1;
    TransResult tr;
    if (!mmu_translate(in, va, &tr)) {
        in->fault_va = va;
        return -1;
    }
    /* Device window (UART / GIC) takes priority over RAM. */
    uint64_t dv;
    if (mmu_device_read(in, tr.pa, size, &dv)) {
        uint64_t v = dv;
        if (sign) {
            if (size == 1) v = (uint64_t)(int64_t)(int8_t)v;
            else if (size == 2) v = (uint64_t)(int64_t)(int16_t)v;
            else if (size == 4) v = (uint64_t)(int64_t)(int32_t)v;
        }
        *out = v;
        return 0;
    }
    uint8_t *p = ptr_of(in, tr.pa, size);
    if (!p) {
        in->fault_va = va;
        in->fault_pa = tr.pa;
        return -1;
    }
    uint64_t v = 0;
    memcpy(&v, p, size);
    if (sign) {
        if (size == 1) v = (uint64_t)(int64_t)(int8_t)v;
        else if (size == 2) v = (uint64_t)(int64_t)(int16_t)v;
        else if (size == 4) v = (uint64_t)(int64_t)(int32_t)v;
    }
    *out = v;
    return 0;
}

static int do_store(RyInterp *in, uint64_t va, unsigned size, uint64_t v) {
    if (!ry_ensure_page(in, va)) return -1;
    TransResult tr;
    if (!mmu_translate(in, va, &tr)) {
        in->fault_va = va;
        return -1;
    }
    if (mmu_device_write(in, tr.pa, size, v)) return 0;
    if (tr.perm) {           /* write to a read-only page */
        in->fault_va = va;
        in->fault_pa = tr.pa;
        in->perm_fault = 1;
        return -1;
    }
    uint8_t *p = ptr_of(in, tr.pa, size);
    if (!p) {
        in->fault_va = va;
        in->fault_pa = tr.pa;
        return -1;
    }
    memcpy(p, &v, size);
    return 0;
}

/* ARM64: in load/store instructions the base register Rn=31 means SP, NOT
 * the zero register. RY_X(31)=0 and RY_XSET(31,...) is a no-op, so using X/XSET
 * for the base made every stack access hit address 0 and left SP permanently 0.
 * SX/SXSET give Rn=31 its SP semantics while Rt/Rt2 keep XZR semantics. */
#define SX(i)      ((i) == 31 ? (in)->cpu.sp : RY_X(in, (i)))
#define SXSET(i,v) do { if ((i) == 31) (in)->cpu.sp = (v); \
                        else RY_XSET(in, (i), (v)); } while (0)

/* Load/store pair for both general-purpose (V=0) and FP/SIMD (V=1).
 * opc: V=0 -> 4/8/LDPSW; V=1 -> S(4)/D(8)/Q(16). */
int ry_interp_pair_loadstore(RyInterp *in, uint32_t insn, uint64_t pc) {
    (void)pc;
    unsigned opc = BITS(insn, 31, 30);
    unsigned mode = BITS(insn, 24, 23);
    int isLoad = (int)BIT(insn, 22);
    int V = (int)BIT(insn, 26);
    int64_t imm7 = SEXT(BITS(insn, 21, 15), 7);
    unsigned rt = BITS(insn, 4, 0), rt2 = BITS(insn, 14, 10);
    unsigned rn = BITS(insn, 9, 5);
    unsigned size = 4;
    int sign = 0;

    if (V) {
        if (opc == 0) size = 4;
        else if (opc == 1) size = 8;
        else if (opc == 2) size = 16;
        else return RY_ERR_UNSUPPORTED;
    } else {
        /* V=0: opc=0 -> W pair, opc=2 -> X pair, opc=1(load) -> LDPSW. */
        if (opc == 0) size = 4;
        else if (opc == 2) size = 8;
        else if (opc == 1 && isLoad) { size = 4; sign = 1; }  /* LDPSW */
        else return RY_ERR_UNSUPPORTED;
    }
    int64_t off = imm7 * (int64_t)size;
    uint64_t base = SX(rn);
    uint64_t addr = (mode == 1) ? base : (base + (uint64_t)off);
    for (unsigned k = 0; k < 2; k++) {
        unsigned reg = k ? rt2 : rt;
        uint64_t ea = addr + (uint64_t)(k * size);
        if (isLoad) {
            if (V) {
                if (ea > in->mem_size || size > in->mem_size - ea) return RY_ERR_PC;
                if (!ry_ensure_page(in, ea) ||
                    !ry_ensure_page(in, ea + size - 1)) return RY_ERR_MEM;
                uint64_t a = 0, b = 0;
                memcpy(&a, in->mem + ea, size >= 8 ? 8 : size);
                if (size == 16) memcpy(&b, in->mem + ea + 8, 8);
                in->cpu.v[reg & 31] = ((__uint128_t)(size == 16 ? b : 0) << 64) | a;
            } else {
                uint64_t a;
                if (do_load(in, ea, size, sign, &a)) return RY_ERR_PC;
                if (opc == 0) a &= MASK32;
                XSET(reg, a);
            }
        } else {
            if (V) {
                if (ea > in->mem_size || size > in->mem_size - ea) return RY_ERR_PC;
                if (!ry_ensure_page(in, ea) ||
                    !ry_ensure_page(in, ea + size - 1)) return RY_ERR_MEM;
                uint64_t a = (uint64_t)in->cpu.v[reg & 31];
                uint64_t b = (uint64_t)(in->cpu.v[reg & 31] >> 64);
                memcpy(in->mem + ea, &a, size >= 8 ? 8 : size);
                if (size == 16) memcpy(in->mem + ea + 8, &b, 8);
            } else {
                do_store(in, ea, size, X(reg));
            }
        }
    }
    if (mode == 1 || mode == 3) SXSET(rn, base + (uint64_t)off);
    return RY_OK;
}

/* Load/store pair, exclusive, and single-register forms. */
int ry_interp_loadstore(RyInterp *in, uint32_t insn, uint64_t pc) {
    /* ARM64 load/store space bit 26 is V: 0 = general-purpose, 1 = FP/SIMD.
     * Without this check the integer unsigned-offset / unscaled / pair blocks
     * below hijack LDR/STR S/D/Q and LDUR Q and write them into X[] instead of
     * V[]. Hand every V=1 form to ry_interp_simd(). */
    if (BIT(insn, 26)) return 1;

    /* --- Load register (literal): LDR/LDRSW/PRFM --- */
    if ((insn & 0x3b000000) == 0x18000000) {
        unsigned opc = BITS(insn, 31, 30);
        unsigned rt = BITS(insn, 4, 0);
        int64_t off = SEXT(BITS(insn, 23, 5), 19) << 2;
        uint64_t addr = pc + off;
        if (opc == 0) {          /* LDR Wt */
            uint64_t v; if (do_load(in, addr, 4, 0, &v)) return 0;
            XSET(rt, v & MASK32);
        } else if (opc == 1) {   /* LDR Xt */
            uint64_t v; if (do_load(in, addr, 8, 0, &v)) return 0;
            XSET(rt, v);
        } else if (opc == 2) {   /* LDRSW */
            uint64_t v; if (do_load(in, addr, 4, 1, &v)) return 0;
            XSET(rt, v);
        }
        return 0;
    }

    /* --- Load/store pair: post-index(1) / signed-offset(2) / pre-index(3) / no-alloc --- */
    if ((insn & 0x3a000000) == 0x28000000)
        return ry_interp_pair_loadstore(in, insn, pc);

    /* --- ARMv8.3 LDAPR (load-acquire RCpc, register form):
     *   0xf8bfc000 = ldapr Xt, [Xn]; 0xb8bfc000 = ldapr Wt, [Xn].
     * Real 27b2 DSC code (objc/libSystem) uses this for acquire loads. */
    if ((insn & 0x3fbfc000) == 0x38bfc000) {
        unsigned size_code = BITS(insn, 31, 30);
        unsigned size = 1u << size_code;
        uint64_t v;
        if (do_load(in, SX(BITS(insn, 9, 5)), size, 0, &v)) return 0;
        XSET(BITS(insn, 4, 0), size_code == 2 ? (v & MASK32) : v);
        return 0;
    }

    /* --- LSE atomics with acquire/release (ARMv8.1):
     *   sz 001110 A R 1 Rs op[4:0] Rn Rt
     * op = 0..7 -> LDADD/CLR/EOR/SET/SMAX/SMIN/UMAX/UMIN, op = 8 -> SWP.
     * The plain (no A/R) forms share the same bits 29..24 = 001110.
     * Previously this whole space was misclassified as the 0x08000000
     * exclusive space, which is why every ldclra/ldeoral/swpa hit
     * RY_ERR_UNSUPPORTED. */
    /* True LSE atomics also require bits[11:10]=00 (otherwise ordinary
     * LDR/LDRB unsigned-offset / register-offset lives in the same 0x38000000
     * space, e.g. `ldrb w10, [x8, x9]` = 0x3869690a). */
    if ((insn & 0x3f000c00) == 0x38000000 && BIT(insn, 21) &&
        BITS(insn, 15, 12) <= 8) {
        unsigned size = 1u << BITS(insn, 31, 30);
        unsigned rs = BITS(insn, 20, 16), op = BITS(insn, 15, 12);
        unsigned rn = BITS(insn, 9, 5), rt = BITS(insn, 4, 0);
        uint64_t addr = SX(rn);
        uint64_t mask = (size == 8) ? MASK64 : ((1ull << (size * 8)) - 1);
        uint64_t old, cur, src, nv = 0;
        if (do_load(in, addr, size, 0, &old)) return 0;
        old &= mask;
        cur = old;
        src = X(rs) & mask;
        if (op == 8) {
            do_store(in, addr, size, src);          /* SWP / SWPA / SWPAL */
            XSET(rt, old);
            return 0;
        }
        switch (op) {
        case 0: nv = cur + src; break;              /* LDADD */
        case 1: nv = cur & ~src; break;             /* LDCLR */
        case 2: nv = cur ^ src; break;              /* LDEOR */
        case 3: nv = cur | src; break;              /* LDSET */
        case 4: case 5: {                           /* LDSMAX / LDSMIN */
            int sb = (size == 8) ? 64 : (size * 8);
            int64_t a = SEXT(cur, sb), b = SEXT(src, sb);
            nv = (uint64_t)(op == 4 ? (a > b ? a : b) : (a < b ? a : b));
            break;
        }
        case 6: nv = cur > src ? cur : src; break;  /* LDUMAX */
        case 7: nv = cur < src ? cur : src; break;  /* LDUMIN */
        default: return 0;
        }
        do_store(in, addr, size, nv & mask);
        XSET(rt, old);
        return 0;
    }

    /* --- Load/store exclusive + LDAR/STLR + CAS (0x08000000 space) --- */
    if ((insn & 0x3f000000) == 0x08000000) {
        unsigned size_code = BITS(insn, 31, 30);
        unsigned o2 = BIT(insn, 23), l = BIT(insn, 22), o1 = BIT(insn, 21), o0 = BIT(insn, 15);
        unsigned rs = BITS(insn, 20, 16), rt2 = BITS(insn, 14, 10);
        unsigned rn = BITS(insn, 9, 5), rt = BITS(insn, 4, 0);
        unsigned size = 1u << size_code;
        uint64_t addr = SX(rn);

        if (o2 == 0 && o1 == 0 && o0 == 0) {
            /* LDXR / STXR / LDAXR / STLXR */
            if (l) {
                uint64_t v;
                if (do_load(in, addr, size, 0, &v)) return 0;
                if (size == 4) v &= MASK32;
                XSET(rt, v);
                in->excl_addr = addr; in->excl_size = size; in->excl_val = v;
            } else {
                int ok = (in->excl_addr == addr);
                if (ok) {
                    do_store(in, addr, size, X(rt));
                    in->excl_addr = ~0ull;
                }
                XSET(rs, ok ? 0 : 1);
            }
            return 0;
        }
        if (o2 == 0 && o1 == 0 && o0 == 1) {
            /* LDAR / STLR */
            if (l) {
                uint64_t v;
                if (do_load(in, addr, size, 0, &v)) return 0;
                if (size == 4) v &= MASK32;
                XSET(rt, v);
            } else {
                do_store(in, addr, size, X(rt));
            }
            return 0;
        }
        if (o2 == 0 && o1 == 1) {
            /* LDXP / LDAXP / STXP / STLXP */
            unsigned psize = (size_code == 2) ? 8 : 4;
            uint64_t v0 = 0, v1 = 0;
            if (l) {
                if (do_load(in, addr, psize, 0, &v0) ||
                    do_load(in, addr + psize, psize, 0, &v1)) return 0;
                XSET(rt, v0); XSET(rt2, v1);
                in->excl_addr = addr; in->excl_size = 2 * psize;
            } else {
                int ok = (in->excl_addr == addr);
                if (ok) {
                    do_store(in, addr, psize, X(rt));
                    do_store(in, addr + psize, psize, X(rt2));
                    in->excl_addr = ~0ull;
                }
                XSET(rs, ok ? 0 : 1);
            }
            return 0;
        }
        /* CAS / CASA / CASL / CASAL: bit23=1, bit22=0, bit21=1,
         * bits14..10=0x1f, bit15=A, bit24 (via size) selects A/R. */
        if (o2 && o1 && rt2 == 31) {
            uint64_t old, mask = (size == 8) ? MASK64 : ((1ull << (size * 8)) - 1);
            if (do_load(in, addr, size, 0, &old)) return 0;
            if ((old & mask) == (X(rs) & mask))
                do_store(in, addr, size, X(rt) & mask);
            XSET(rs, old & mask);
            return 0;
        }
        return 0;
    }

    /* --- Load/store register: unsigned offset (imm12) --- */
    if ((insn & 0x3b000000) == 0x39000000) {
        unsigned size_code = BITS(insn, 31, 30);
        unsigned opc = BITS(insn, 23, 22);
        unsigned rt = BITS(insn, 4, 0), rn = BITS(insn, 9, 5);
        unsigned size = 1u << size_code;
        uint64_t addr = SX(rn) + ((uint64_t)BITS(insn, 21, 10) << size_code);
        int isLoad = (opc != 0);
        int sign = (size_code == 2 && opc == 2) || (size_code == 3 && opc == 2);
        if (isLoad) {
            uint64_t v;
            if (do_load(in, addr, size, sign, &v)) return 0;
            if (size_code == 2 && !sign) v &= MASK32;
            XSET(rt, v);
        } else {
            do_store(in, addr, size, X(rt));
        }
        return 0;
    }

    /* --- Load/store register: unscaled (LDUR/STUR) and pre/post index --- */
    if ((insn & 0x3b200000) == 0x38000000) {
        unsigned size_code = BITS(insn, 31, 30);
        unsigned opc = BITS(insn, 23, 22);
        unsigned rt = BITS(insn, 4, 0), rn = BITS(insn, 9, 5);
        unsigned size = 1u << size_code;
        int64_t off = SEXT(BITS(insn, 20, 12), 9);
        unsigned mode = BITS(insn, 11, 10);   /* 0 unscaled, 1 post, 3 pre */
        uint64_t base = SX(rn);
        uint64_t addr = (mode == 1) ? base : (base + (uint64_t)off);
        int isLoad = (opc != 0);
        int sign = (opc == 2) && (size_code == 2 || size_code == 3);
        if (isLoad) {
            uint64_t v;
            if (do_load(in, addr, size, sign, &v)) return 0;
            if (size_code == 2 && !sign) v &= MASK32;
            XSET(rt, v);
        } else {
            do_store(in, addr, size, X(rt));
        }
        if (mode == 1 || mode == 3) SXSET(rn, base + (uint64_t)off);
        return 0;
    }

    /* --- Load/store register: register offset --- */
    if ((insn & 0x3b200800) == 0x38200800) {
        unsigned size_code = BITS(insn, 31, 30);
        unsigned opc = BITS(insn, 23, 22);
        unsigned rm = BITS(insn, 20, 16), option = BITS(insn, 15, 13);
        unsigned s = BIT(insn, 12), rn = BITS(insn, 9, 5), rt = BITS(insn, 4, 0);
        unsigned size = 1u << size_code;
        uint64_t index = X(rm);
        /* Option: 010 UXTW, 011 LSL, 110 SXTW, 111 SXTX */
        int64_t off;
        if (option & 2) off = (int64_t)X(rm);
        else off = (int64_t)(uint32_t)X(rm);
        if (s) off <<= size_code;
        uint64_t addr = SX(rn) + (uint64_t)off;
        int isLoad = (opc != 0);
        int sign = (opc == 2) && (size_code == 2 || size_code == 3);
        if (isLoad) {
            uint64_t v;
            if (do_load(in, addr, size, sign, &v)) return 0;
            if (size_code == 2 && !sign) v &= MASK32;
            XSET(rt, v);
        } else {
            do_store(in, addr, size, X(rt));
        }
        (void)index;
        return 0;
    }

    /* --- ARMv8.3 LDAPR / LDAPUR / STLR unscaled (bits29..24 = 011001) --- */
    /* ARMv8.3 RCPC: bit23=L (LDAPUR load / STLR store), bit22=S (signed
     * for LDAPURSB/SH/SW). bit21=0, bits11..10=00. */
    if ((insn & 0x3f800c00) == 0x19000000) {
        unsigned size = 1u << BITS(insn, 31, 30);
        int isLoad = (int)BIT(insn, 23);
        int sign = (int)BIT(insn, 22);
        int64_t off = SEXT(BITS(insn, 20, 12), 9);
        uint64_t addr = SX(BITS(insn, 9, 5)) + (uint64_t)off;
        unsigned rt = BITS(insn, 4, 0);
        if (isLoad) {
            uint64_t v;
            if (do_load(in, addr, size, sign, &v)) return RY_ERR_MEM;
            if (size < 8 && !sign) v &= (1ull << (size * 8)) - 1;
            XSET(rt, v);
        } else {
            do_store(in, addr, size, X(rt));
        }
        return 0;
    }

    /* --- arm64e LDRAA / LDRAB: authenticated pointer load (PAC stripped) --- */
    if ((insn & 0xffe00000) == 0xf8200000) {
        unsigned size = (BITS(insn, 11, 10) == 1) ? 8 : 4;
        int64_t off = SEXT(BITS(insn, 20, 12), 9) * (int64_t)size;
        uint64_t addr = SX(BITS(insn, 9, 5)) + (uint64_t)off;
        uint64_t v;
        if (do_load(in, addr, size, 0, &v)) return RY_ERR_MEM;
        if (size == 4) v &= MASK32;
        XSET(BITS(insn, 4, 0), v);
        return 0;
    }

    return 1;   /* not a load/store */
}
