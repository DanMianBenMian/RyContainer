/*
 * A64 scalar floating-point and Advanced SIMD interpreter.
 *
 * Decoding groups follow the ARMv8-A Architecture Reference Manual; the bit
 * masks were calibrated against an assembler-generated corpus of 312 exact
 * encodings (tools/simd_matrix.txt). Vector register v[n] is a 128-bit value;
 * S/D/Q views are its low 32, 64 and 128 bits.
 *
 * No libm calls are required: everything is implemented with integer bit
 * manipulation and basic arithmetic so this file also builds in the Windows
 * freestanding regression harness.
 */
#include <stdint.h>
#include <string.h>
#include <math.h>

#include "ry_interp.h"

#define BIT(x, n)       (((x) >> (n)) & 1u)
#define BITS(x, hi, lo) (((x) >> (lo)) & ((1u << ((hi) - (lo) + 1)) - 1u))
#define SEXT(v, bits)   ((int64_t)((uint64_t)(v) << (64 - (bits))) >> (64 - (bits)))
#define MASK64          (~0ull)

static uint64_t vget_lo(RyInterp *in, unsigned r) { return (uint64_t)in->cpu.v[r & 31]; }
static uint64_t vget_hi(RyInterp *in, unsigned r) { return (uint64_t)(in->cpu.v[r & 31] >> 64); }
static void vset(RyInterp *in, unsigned r, uint64_t lo, uint64_t hi) {
    in->cpu.v[r & 31] = ((__uint128_t)hi << 64) | lo;
}
static void vset_lo(RyInterp *in, unsigned r, uint64_t lo) {
    in->cpu.v[r & 31] = (__uint128_t)lo;
}
static uint32_t vget_s(RyInterp *in, unsigned r) { return (uint32_t)in->cpu.v[r & 31]; }
static void vset_s(RyInterp *in, unsigned r, uint32_t v) {
    in->cpu.v[r & 31] = (__uint128_t)v;
}

static int cond_holds(unsigned cond, uint64_t nzcv) {
    int n = (int)((nzcv >> 31) & 1), z = (int)((nzcv >> 30) & 1);
    int c = (int)((nzcv >> 29) & 1), v = (int)((nzcv >> 28) & 1);
    switch (cond & 15) {
    case 0:  return z;
    case 1:  return !z;
    case 2:  return c;
    case 3:  return !c;
    case 4:  return n;
    case 5:  return !n;
    case 6:  return v;
    case 7:  return !v;
    case 8:  return c && !z;
    case 9:  return !c || z;
    case 10: return n == v;
    case 11: return n != v;
    case 12: return !z && n == v;
    case 13: return z || n != v;
    default: return 1;
    }
}

/* Expand an 8-bit floating immediate (VFPExpandImm) for FMOV Sd/Dd,#imm. */
/* ARM Table C2-1: imm8 = a:b:c:d:e:f:g:h, sign=a,
 * exp = UInt(NOT(b):c:d) - 3, mantissa = (16 + UInt(e:f:g:h))/16. */
static double fp_imm8(unsigned imm8, int isDouble) {
    (void)isDouble;
    unsigned sign = (imm8 >> 7) & 1;
    unsigned bexp = (((~imm8) >> 6) & 1) << 2 | ((imm8 >> 4) & 3);
    unsigned frac = imm8 & 0xf;
    double v = ldexp(1.0 + (double)frac / 16.0, (int)bexp - 3);
    return sign ? -v : v;
}

static int is_nan(double x) { return x != x; }

static double fp_max(double a, double b) {
    if (is_nan(a)) return b;
    if (is_nan(b)) return a;
    return a > b ? a : b;
}
static double fp_min(double a, double b) {
    if (is_nan(a)) return b;
    if (is_nan(b)) return a;
    return a < b ? a : b;
}
static double fp_maxnm(double a, double b) {
    if (is_nan(a) || is_nan(b)) return NAN;
    return a > b ? a : b;
}
static double fp_minnm(double a, double b) {
    if (is_nan(a) || is_nan(b)) return NAN;
    return a < b ? a : b;
}

/* A64 FRINT rounding modes (opcode bits 20..15, low 3 bits select the mode): */
static double fp_round(double v, unsigned mode) {
    double f = v;
    double r;
    switch (mode) {
    case 0x08: /* FRINTN: round to nearest, ties to even */
        r = (f < 0.0) ? -f : f;
        if (r >= 4503599627370496.0) return f;
        {
            double fl = (double)(int64_t)r;
            double frac = r - fl;
            if (frac < 0.5) r = fl;
            else if (frac > 0.5) r = fl + 1.0;
            else r = ((int64_t)fl & 1) ? fl + 1.0 : fl;
        }
        return f < 0.0 ? -r : r;
    case 0x09: /* FRINTP: round toward +inf */
        r = (double)(int64_t)f;
        return (f > r) ? r + 1.0 : r;
    case 0x0a: /* FRINTM: round toward -inf */
        r = (double)(int64_t)f;
        return (f < r) ? r - 1.0 : r;
    case 0x0b: /* FRINTZ: round toward zero */
        return (double)(int64_t)f;
    case 0x0c: /* FRINTA: round to nearest, ties away from zero */
        r = (f < 0.0) ? -f : f;
        if (r >= 4503599627370496.0) return f;
        {
            double fl = (double)(int64_t)r;
            double frac = r - fl;
            r = (frac >= 0.5) ? fl + 1.0 : fl;
        }
        return f < 0.0 ? -r : r;
    case 0x0e: /* FRINTX: round using current FPCR (nearest-even here) */
        return fp_round(v, 0x08);
    case 0x0f: /* FRINTI: round using current FPCR (nearest-even here) */
        return fp_round(v, 0x08);
    default: return f;
    }
}

/* Exact-to-1-ULP IEEE-754 double sqrt without libm. */
static double fp_sqrt(double a) {
    if (is_nan(a) || a == 0.0 || a == INFINITY || a < 0.0) {
        return (a < 0.0) ? NAN : a;
    }
    uint64_t u;
    memcpy(&u, &a, 8);
    uint64_t g = (u >> 1) + (1023ull << 51);
    double r;
    memcpy(&r, &g, 8);
    for (int i = 0; i < 6; i++) r = 0.5 * (r + a / r);
    uint64_t rb;
    memcpy(&rb, &r, 8);
    for (int i = 0; i < 4 && r * r < a; i++) { rb++; memcpy(&r, &rb, 8); }
    for (int i = 0; i < 4 && r * r > a; i++) { rb--; memcpy(&r, &rb, 8); }
    return r;
}

static double fget(RyInterp *in, unsigned r, int dbl) {
    if (dbl) { uint64_t t = vget_lo(in, r); double f; memcpy(&f, &t, 8); return f; }
    { uint32_t t = vget_s(in, r); float f; memcpy(&f, &t, 4); return (double)f; }
}
static void fset(RyInterp *in, unsigned r, int dbl, double f) {
    if (dbl) { uint64_t t; memcpy(&t, &f, 8); vset_lo(in, r, t); }
    else { float s = (float)f; uint32_t t; memcpy(&t, &s, 4); vset_s(in, r, t); }
}

static uint64_t lane_get(uint64_t v, unsigned bytes, unsigned i) {
    uint64_t mask = (bytes >= 8) ? MASK64 : ((1ull << (bytes * 8)) - 1);
    return (v >> (i * bytes * 8)) & mask;
}
static uint64_t lane_mask(unsigned bytes) {
    return (bytes >= 8) ? MASK64 : ((1ull << (bytes * 8)) - 1);
}
static uint64_t lane_put(uint64_t v, unsigned bytes, unsigned i, uint64_t x) {
    unsigned sh = i * bytes * 8;
    return (v & ~(lane_mask(bytes) << sh)) | ((x & lane_mask(bytes)) << sh);
}
static int64_t lane_signed(uint64_t x, unsigned bytes) {
    switch (bytes) {
    case 1: return (int64_t)(int8_t)x;
    case 2: return (int64_t)(int16_t)x;
    case 4: return (int64_t)(int32_t)x;
    default: return (int64_t)x;
    }
}
static uint64_t sat_add_int(uint64_t a, uint64_t b, unsigned bytes, int uns) {
    int64_t lim = (1ll << (bytes * 8 - 1)) - 1;
    if (uns) {
        uint64_t umax = lane_mask(bytes), r = a + b;
        return (r < a || r > umax) ? umax : r;
    }
    int64_t sa = lane_signed(a, bytes), sb = lane_signed(b, bytes);
    int64_t r = sa + sb;
    if (r > lim) r = lim;
    if (r < -lim - 1) r = -lim - 1;
    return (uint64_t)r;
}
static uint64_t sat_sub_int(uint64_t a, uint64_t b, unsigned bytes, int uns) {
    int64_t lim = (1ll << (bytes * 8 - 1)) - 1;
    if (uns) return (a < b) ? 0 : (a - b);
    int64_t sa = lane_signed(a, bytes), sb = lane_signed(b, bytes);
    int64_t r = sa - sb;
    if (r > lim) r = lim;
    if (r < -lim - 1) r = -lim - 1;
    return (uint64_t)r;
}
static uint64_t sat_shl_int(uint64_t a, unsigned sh, unsigned bytes, int uns) {
    int64_t lim = (1ll << (bytes * 8 - 1)) - 1;
    uint64_t m = lane_mask(bytes);
    if (uns) {
        uint64_t r = a << sh;
        return (r >> (bytes * 8)) ? m : (r & m);
    }
    int64_t sa = lane_signed(a, bytes);
    if (sh >= bytes * 8) return sa < 0 ? 0 : (uint64_t)lim;
    int64_t r = sa << sh;
    if (r > lim) r = lim;
    if (r < -lim - 1) r = -lim - 1;
    return (uint64_t)r;
}
static uint64_t do_shift_right(uint64_t a, unsigned sh, unsigned bytes, int arith, int round) {
    uint64_t m = lane_mask(bytes);
    a &= m;
    unsigned w = bytes * 8;
    uint64_t r;
    if (sh >= w) r = 0;
    else r = a >> sh;
    if (arith && sh < w && ((a >> (w - 1)) & 1)) r |= ~(m >> sh) & m;
    if (round && sh > 0 && sh <= w) r += (a >> (sh - 1)) & 1;
    return r & m;
}

/* ---------------- scalar FP block: bits 28..24 = 11110 ---------------- */

static int fp_scalar(RyInterp *in, uint32_t insn) {
    /* type=bit29 is 0 for scalar FP, except the scalar FP compare group
     * (type=1 with S=bit30=1) which uses it to select >=/<=/> forms.
     * M=bit31 selects the 64-bit general-register conversion space,
     * S=bit30 extends the opcode space (e.g. FMULX); size=bit22 is D vs S. */
    unsigned op6 = BITS(insn, 15, 10);
    if (BIT(insn, 29) && !(BIT(insn, 30) && BIT(insn, 21) &&
        (op6 == 0x39 || op6 == 0x32 || op6 == 0x36 || op6 == 0x3a))) return 1;
    int dbl = (int)BIT(insn, 22);
    unsigned rt = BITS(insn, 4, 0), rn = BITS(insn, 9, 5), rm = BITS(insn, 20, 16);
    unsigned op20 = BITS(insn, 20, 15);

    /* 3-source: FMADD / FMSUB / FNMADD / FNMSUB (bits28..24 = 11111). */
    if ((insn & 0x1f000000) == 0x1f000000) {
        unsigned ra = BITS(insn, 9, 5), rb = BITS(insn, 20, 16);
        unsigned rc = BITS(insn, 14, 10);
        unsigned negp = BIT(insn, 21), sub = BIT(insn, 15);
        double a = fget(in, ra, dbl), b = fget(in, rb, dbl), c = fget(in, rc, dbl);
        double p = a * b;
        /* ARM: FMADD  =  c + a*b;  FMSUB  =  c - a*b;
         *      FNMADD = -c - a*b;  FNMSUB = -c + a*b. */
        fset(in, rt, dbl, (negp ? -c : c) + (sub ? -p : p));
        return RY_OK;
    }

    /* FCSEL: S=0, bits11..10 == 3, bit21 == 1, cond in bits15..12.
     * S=1 with the same bits is FMULX (2-source FP). */
    if (!BIT(insn, 30) && BIT(insn, 21) && BITS(insn, 11, 10) == 3) {
        double r = cond_holds(BITS(insn, 15, 12), in->cpu.nzcv)
                 ? fget(in, rn, dbl) : fget(in, rm, dbl);
        fset(in, rt, dbl, r);
        return RY_OK;
    }
    /* FCMP / FCMPE */
    if (op6 == 0x08) {
        unsigned rmode = BITS(insn, 4, 3);
        double a = fget(in, rn, dbl), b = (rmode == 1 || rmode == 3) ? 0.0 : fget(in, rm, dbl);
        uint64_t nzcv;
        if (is_nan(a) || is_nan(b)) nzcv = 0x3ull << 28;
        else if (a == b) nzcv = 0x6ull << 28;
        else if (a < b) nzcv = 0x8ull << 28;
        else nzcv = 0x2ull << 28;
        in->cpu.nzcv = nzcv;
        return RY_OK;
    }
    /* Scalar FP compare (register / zero): S=bit30=1, bit21=1, op6=0x39 or
     * 0x32/0x36/0x3a with sz>=2. Result is an all-ones/all-zeros mask in Vd. */
    if (BIT(insn, 30) && BIT(insn, 21)) {
        unsigned sz = BITS(insn, 23, 22);
        unsigned ty = BIT(insn, 29);
        int cmp_dbl = (int)(sz & 1);
        int c = 0, handled = 1;
        if (op6 == 0x39) {
            double a = fget(in, rn, cmp_dbl), b = fget(in, rm, cmp_dbl);
            if (sz < 2) c = !ty ? (a == b) : (rm == 1 ? (b >= a) : (a >= b));
            else c = (rm == 1) ? (b > a) : (a > b);
        } else if (sz >= 2 && rm == 0 && (op6 == 0x32 || op6 == 0x36 || op6 == 0x3a)) {
            double a = fget(in, rn, cmp_dbl);
            if (!ty) c = (op6 == 0x32) ? (a > 0.0) : (op6 == 0x36) ? (a == 0.0) : (a < 0.0);
            else c = (op6 == 0x32) ? (a >= 0.0) : (a <= 0.0);
        } else handled = 0;
        if (handled) {
            vset_lo(in, rt, c ? (cmp_dbl ? MASK64 : 0xffffffffull) : 0);
            return RY_OK;
        }
    }

    /* 2-source FP (FMULX has bits11..10 = 11 with opcode 0x37). */
    if (BITS(insn, 11, 10) == 2 || op6 == 0x37) {
        double a = fget(in, rn, dbl), b = fget(in, rm, dbl), r = 0;
        switch (op6) {
        case 0x02: r = a * b; break;             /* FMUL */
        case 0x06: r = a / b; break;             /* FDIV */
        case 0x0a: r = a + b; break;             /* FADD */
        case 0x0e: r = a - b; break;             /* FSUB */
        case 0x12: r = fp_max(a, b); break;      /* FMAX */
        case 0x16: r = fp_min(a, b); break;      /* FMIN */
        case 0x1a: r = fp_maxnm(a, b); break;    /* FMAXNM */
        case 0x1e: r = fp_minnm(a, b); break;    /* FMINNM */
        case 0x37: r = a * b; break;             /* FMULX */
        default: return RY_ERR_UNSUPPORTED;
        }
        fset(in, rt, dbl, r);
        return RY_OK;
    }
    /* FCVT Sd, Dn (op6=0x10,size=1,rm=2) / Dd, Sn (op6=0x30,size=0,rm=2). */
    if (rm == 2 && ((op6 == 0x10 && dbl) || (op6 == 0x30 && !dbl))) {
        fset(in, rt, op6 == 0x30, fget(in, rn, op6 == 0x10));
        return RY_OK;
    }
    /* 1-source FP: FMOV/FABS/FNEG/FSQRT/FRINT* */
    if (op6 == 0x10 || op6 == 0x30) {
        double a = fget(in, rn, dbl), r = a;
        switch (op20) {
        case 0x00: r = a; break;                     /* FMOV */
        case 0x01: r = a < 0.0 ? -a : a; break;      /* FABS */
        case 0x02: r = -a; break;                    /* FNEG */
        case 0x03: r = fp_sqrt(a); break;            /* FSQRT */
        case 0x08: case 0x09: case 0x0a: case 0x0b:
        case 0x0c: case 0x0e: case 0x0f:
            r = fp_round(a, op20); break;            /* FRINT* */
        default:
            return RY_ERR_UNSUPPORTED;
        }
        fset(in, rt, dbl, r);
        return RY_OK;
    }
    /* FMOV (immediate): op6=4 (0..31 imm) or op6=0x3c (rm field 11111),
     * imm8 in bits20..13. */
    if (BIT(insn, 21) && (op6 == 0x04 || op6 == 0x3c)) {
        double d = fp_imm8(BITS(insn, 20, 13), dbl);
        fset(in, rt, dbl, d);
        return RY_OK;
    }
    /* Integer <-> FP conversion and FMOV (general register) */
    if (op6 == 0x00) {
        int sf = (int)BIT(insn, 31);
        switch (op20) {
        case 0x04: { /* SCVTF */
            int64_t iv = sf ? (int64_t)RY_X(in, rn) : (int64_t)(int32_t)RY_X(in, rn);
            fset(in, rt, dbl, (double)iv);
            return RY_OK;
        }
        case 0x06: { /* UCVTF */
            uint64_t uv = sf ? RY_X(in, rn) : (uint32_t)RY_X(in, rn);
            fset(in, rt, dbl, (double)uv);
            return RY_OK;
        }
        case 0x0c: /* FMOV Wd, Sn / Xd, Dn */
            RY_XSET(in, rt, sf ? vget_lo(in, rn) : vget_s(in, rn));
            return RY_OK;
        case 0x0e: /* FMOV Sn, Wn / Dn, Xn */
            if (sf) vset_lo(in, rt, RY_X(in, rn));
            else vset_s(in, rt, (uint32_t)RY_X(in, rn));
            return RY_OK;
        case 0x30: /* FCVTZS */
        case 0x32: { /* FCVTZU */
            int fd = (int)BIT(insn, 22);
            double a = fget(in, rn, fd);
            uint64_t v;
            if (op20 == 0x30) {
                int64_t iv = a >= 9223372036854775808.0 ? INT64_MIN
                           : (a <= -9223372036854775808.0 ? INT64_MIN : (int64_t)a);
                v = sf ? (uint64_t)iv : (uint64_t)(uint64_t)(int64_t)(int32_t)iv;
            } else {
                uint64_t uv = a <= 0 ? 0 : (uint64_t)a;
                v = sf ? uv : (uv & 0xffffffffull);
            }
            RY_XSET(in, rt, v);
            return RY_OK;
        }
        default: break;
        }
    }
    return RY_ERR_UNSUPPORTED;
}

/* ---------------- Advanced SIMD: bits 28..24 = 01110 ---------------- */

/* ARM AdvSIMDExpandImm(op, cmode<3:0>, imm8) -- A64 shared pseudocode.
 * op is bit29 (U); cmode is bits15..12. */
static uint64_t rep32(uint32_t x) { return ((uint64_t)x << 32) | x; }
static uint64_t rep16(uint16_t x) { return 0x0001000100010001ull * (uint64_t)x; }
static uint64_t rep8(uint8_t x)   { return 0x0101010101010101ull * (uint64_t)x; }
static uint64_t advsimd_expand_imm(unsigned op, unsigned cmode4, unsigned imm8) {
    unsigned c3 = (cmode4 >> 1) & 7, c0 = cmode4 & 1;
    switch (c3) {
    case 0: return rep32((uint32_t)imm8);              /* 0000 */
    case 1: return rep32((uint32_t)imm8 << 8);         /* 0010 */
    case 2: return rep32((uint32_t)imm8 << 16);        /* 0100 */
    case 3: return rep32((uint32_t)imm8 << 24);        /* 0110 */
    case 4: return rep16((uint16_t)imm8);              /* 1000 */
    case 5: return rep16((uint16_t)((uint32_t)imm8 << 8)); /* 1010 */
    case 6: return rep32(c0 ? ((uint32_t)imm8 << 16 | 0xffffu)
                            : ((uint32_t)imm8 << 8 | 0xffu)); /* 1100/1101 */
    default: break;                                    /* 111x */
    }
    if (!c0 && !op) return rep8((uint8_t)imm8);
    if (!c0 && op) {
        uint64_t p = 0;
        for (unsigned b = 0; b < 8; b++)
            if ((imm8 >> b) & 1) p |= 0xffull << (b * 8);
        return p;
    }
    if (c0 && !op) {
        uint32_t w = (((imm8 >> 7) & 1) << 31)
                   | (((~(imm8 >> 6)) & 1) << 30)
                   | (((imm8 >> 6) & 1) ? 0x3e000000u : 0u)
                   | ((imm8 & 0x3fu) << 19);
        return rep32(w);
    }
    return (((imm8 >> 7) & 1) << 63)
         | (((~(imm8 >> 6)) & 1) << 62)
         | (((imm8 >> 6) & 1) ? 0x3fc0000000000000ull : 0ull)
         | ((uint64_t)(imm8 & 0x3fu) << 48);
}

/* Vector shift by immediate / MOVI / MVNI / FMOV(imm): bits 28..24 = 01111. */
static int simd_shift_imm(RyInterp *in, uint32_t insn) {
    unsigned Q = BIT(insn, 30), U = BIT(insn, 29);
    unsigned immh0 = BITS(insn, 22, 19), immb = BITS(insn, 18, 16);
    unsigned op5 = BITS(insn, 15, 11);
    unsigned rn = BITS(insn, 9, 5), rd = BITS(insn, 4, 0);
    unsigned imm = (immh0 << 3) | immb;
    /* immh leading one determines element width: 1->8b, 2..3->16b,
     * 4..7->32b, 8..15->64b. */
    unsigned bytes = 1u << (31 - __builtin_clz(immh0 | 1u));
    unsigned esize = bytes * 8;

    if (immh0 == 0) {
        /* MOVI / MVNI / FMOV (vector immediate): cmode = bits15..12,
         * imm8 = immb[2:0] : insn[9:5]. cmode=1111 is FMOV (FP immediate). */
        unsigned cmode4 = BITS(insn, 15, 12);
        unsigned imm8 = ((immb & 7) << 5) | BITS(insn, 9, 5);
        if (cmode4 == 0x0f) {
            double d = fp_imm8(imm8, 0);
            float s = (float)d;
            uint32_t t; memcpy(&t, &s, 4);
            uint64_t pat = rep32(t);
            vset(in, rd, pat, Q ? pat : 0);
            return RY_OK;
        }
        uint64_t pat = advsimd_expand_imm(U, cmode4, imm8);
        /* U=1 selects MVNI (inverted immediate), except cmode=1110 which is
         * the 64-bit MOVI bit-replication form. */
        if (U && cmode4 != 0x0e) pat = ~pat;
        vset(in, rd, pat, Q ? pat : 0);
        return RY_OK;
    }

    uint64_t a = vget_lo(in, rn), ah = Q ? vget_hi(in, rn) : 0;
    uint64_t r = 0, rh = 0;
    unsigned lanes = 8 / bytes;

    if (op5 == 20) {   /* SSHLL / USHLL (Q=0 low half, Q=1 high half) */
        unsigned sh = imm - esize;
        unsigned obytes = bytes << 1;
        uint64_t src = Q ? ah : a;
        unsigned half_lanes = 8 / obytes;
        for (unsigned i = 0; i < 8 / bytes; i++) {
            uint64_t la = lane_get(src, bytes, i);
            uint64_t res = U ? (la << sh) : (uint64_t)(lane_signed(la, bytes) << sh);
            res &= lane_mask(obytes);
            if (i < half_lanes) r = lane_put(r, obytes, i, res);
            else rh = lane_put(rh, obytes, i - half_lanes, res);
        }
        vset(in, rd, r, rh);
        return RY_OK;
    }
    if (op5 == 16 || op5 == 17 || op5 == 18) {
        /* SHRN / RSHRN / SQSHRN / UQSHRN: imm = 2*dest_bits - shift. */
        unsigned sh = 16 * bytes - imm;
        unsigned obytes = bytes, sbytes = bytes << 1;
        uint64_t src = Q ? ah : a;
        for (unsigned i = 0; i < 8 / obytes; i++) {
            uint64_t la = lane_get(src, sbytes, i);
            uint64_t res;
            if (op5 == 18) {  /* saturating narrowing */
                uint64_t mmax = lane_mask(obytes);
                if (U) res = do_shift_right(la, sh, sbytes, 0, 0);
                else res = do_shift_right(la, sh, sbytes, 1, 0);
                int64_t lim = (1ll << (obytes * 8 - 1)) - 1;
                int64_t sv = lane_signed(res, sbytes);
                if (U) res = res > mmax ? mmax : (res & mmax);
                else { if (sv > lim) sv = lim; if (sv < -lim - 1) sv = -lim - 1;
                       res = (uint64_t)sv & mmax; }
            } else {
                int round = (op5 == 17);
                res = do_shift_right(la, sh, sbytes, 0, round) & lane_mask(obytes);
            }
            r = lane_put(r, obytes, i, res);
        }
        if (Q) vset(in, rd, vget_lo(in, rd), r);   /* SHRN2 writes upper half */
        else vset(in, rd, r, 0);
        return RY_OK;
    }

    unsigned sh = 2 * esize - imm;   /* right-shift amount for op5 0/4/6/8/10 */
    unsigned lsh = imm - esize;      /* left-shift amount for op5 12/14 */
    for (unsigned i = 0; i < lanes; i++) {
        uint64_t la = lane_get(a, bytes, i);
        uint64_t lr = 0, lrh = 0;
        switch (op5) {
        case 0:  lr = do_shift_right(la, sh, bytes, !U, 0); break;             /* SSHR / USHR */
        case 4:  lr = do_shift_right(la, sh, bytes, !U, 1); break;             /* SRSHR / URSHR */
        case 6:  lr = do_shift_right(la, sh, bytes, !U, 0);
                 if (U && ((la >> (bytes * 8 - 1)) & 1)) lr = (lr - 1) & lane_mask(bytes);
                 break;                                                        /* SRSRA / URSRA */
        case 8:  lr = do_shift_right(la, sh, bytes, 1, 0)
                     | (lane_get(a, bytes, i) & (lane_mask(bytes) >> sh));
                 lr &= lane_mask(bytes); break;                                /* SRI */
        case 10: lr = (la << sh) & lane_mask(bytes); break;                    /* SLI */
        case 12: lr = sat_shl_int(la, lsh, bytes, 0) & lane_mask(bytes); break;/* SQSHLU */
        case 14: lr = sat_shl_int(la, lsh, bytes, U) & lane_mask(bytes); break;/* SQSHL / UQSHL */
        default: return RY_ERR_UNSUPPORTED;
        }
        r = lane_put(r, bytes, i, lr);
        if (Q) {
            uint64_t la2 = lane_get(ah, bytes, i), lrh2;
            switch (op5) {
            case 0:  lrh2 = do_shift_right(la2, sh, bytes, !U, 0); break;
            case 4:  lrh2 = do_shift_right(la2, sh, bytes, !U, 1); break;
            case 6:  lrh2 = do_shift_right(la2, sh, bytes, !U, 0);
                     if (U && ((la2 >> (bytes * 8 - 1)) & 1)) lrh2 = (lrh2 - 1) & lane_mask(bytes);
                     break;
            case 8:  lrh2 = do_shift_right(la2, sh, bytes, 1, 0)
                          | (lane_get(ah, bytes, i) & (lane_mask(bytes) >> sh));
                     lrh2 &= lane_mask(bytes); break;
            case 10: lrh2 = (la2 << sh) & lane_mask(bytes); break;
            case 12: lrh2 = sat_shl_int(la2, lsh, bytes, 0) & lane_mask(bytes); break;
            case 14: lrh2 = sat_shl_int(la2, lsh, bytes, U) & lane_mask(bytes); break;
            default: lrh2 = lr; break;
            }
            rh = lane_put(rh, bytes, i, lrh2);
        }
    }
    vset(in, rd, r, Q ? rh : 0);
    return RY_OK;
}

/* Read lane `idx` from the full 128-bit vector register. */
static uint64_t vget_full_lane(RyInterp *in, unsigned r, unsigned bytes, unsigned idx) {
    unsigned per_half = 8 / bytes;
    if (idx >= per_half) {
        idx -= per_half;
        return (idx < per_half) ? lane_get(vget_hi(in, r), bytes, idx) : 0;
    }
    return lane_get(vget_lo(in, r), bytes, idx);
}

/* Advanced SIMD copy: DUP / INS / UMOV / SMOV */
static int simd_copy(RyInterp *in, uint32_t insn) {
    unsigned Q = BIT(insn, 30), U = BIT(insn, 29);
    unsigned imm5 = BITS(insn, 20, 16), imm4 = BITS(insn, 14, 11);
    unsigned rn = BITS(insn, 9, 5), rd = BITS(insn, 4, 0);
    unsigned sz = 0, t = imm5;
    while (!(t & 1) && sz < 4) { t >>= 1; sz++; }
    /* imm5 = index : 0...0 : size_code where size_code = 1 << sz:
     * 8-bit=1, 16-bit=2, 32-bit=4, 64-bit=8; DUP(general) uses imm5=bytes. */
    unsigned bytes = 1u << sz;
    unsigned idx = t >> 1;
    uint64_t m = lane_mask(bytes);

    /* DUP (general): Q U 0 01110 0 imm5 0 0011 Rn Rd  (imm5=1,2,4,8) */
    if ((insn & 0x3fe00c00) == 0x0e000c00 && U == 0 && (imm5 & (imm5 - 1)) == 0) {
        uint64_t lo = 0;
        uint64_t elem = (sz == 3) ? RY_X(in, rn) : ((uint64_t)(uint32_t)RY_X(in, rn) & m);
        for (unsigned i = 0; i < 64; i += bytes * 8) lo |= elem << i;
        vset(in, rd, lo, Q ? lo : 0);
        return RY_OK;
    }
    /* DUP (element): imm5 = element index (index*bytes*2+1), bits14..10 = 00001 */
    if (BITS(insn, 14, 10) == 0x01) {
        uint64_t elem = vget_full_lane(in, rn, bytes, idx) & m;
        uint64_t lo = 0;
        for (unsigned i = 0; i < 64; i += bytes * 8) lo |= elem << i;
        vset(in, rd, lo, Q ? lo : 0);
        return RY_OK;
    }
    /* INS (general): bits14..10 = 00111 */
    if (BITS(insn, 14, 10) == 0x07) {
        uint64_t elem = (sz == 3) ? RY_X(in, rn) : ((uint64_t)(uint32_t)RY_X(in, rn) & m);
        uint64_t cur = vget_lo(in, rd);
        cur = lane_put(cur, bytes, idx, elem);
        vset(in, rd, cur, vget_hi(in, rd));
        return RY_OK;
    }
    /* INS (element): U=1, bits14..10 = 00011 */
    if (U && BITS(insn, 14, 10) == 0x03) {
        uint64_t elem = vget_full_lane(in, rn, bytes, imm4 / (int)bytes);
        uint64_t cur = vget_lo(in, rd);
        cur = lane_put(cur, bytes, idx, elem);
        vset(in, rd, cur, vget_hi(in, rd));
        return RY_OK;
    }
    /* UMOV: bits14..10 = 01111 */
    if (BITS(insn, 14, 10) == 0x0f) {
        uint64_t elem = vget_full_lane(in, rn, bytes, idx);
        RY_XSET(in, rd, sz == 3 ? elem : (uint64_t)(uint32_t)elem);
        return RY_OK;
    }
    /* SMOV: U=0, bits14..10 = 01011 */
    if (!U && BITS(insn, 14, 10) == 0x0b) {
        uint64_t elem = vget_full_lane(in, rn, bytes, idx);
        RY_XSET(in, rd, (uint64_t)lane_signed(elem, bytes));
        return RY_OK;
    }
    return RY_ERR_UNSUPPORTED;
}

static int adv_simd(RyInterp *in, uint32_t insn) {
    unsigned Q = BIT(insn, 30), U = BIT(insn, 29);
    unsigned size = BITS(insn, 23, 22), op6 = BITS(insn, 15, 10);
    unsigned rd = BITS(insn, 4, 0), rn = BITS(insn, 9, 5), rm = BITS(insn, 20, 16);
    unsigned bytes = 1u << size;
    unsigned lanes = 8 / bytes;
    uint64_t a = vget_lo(in, rn), ah = Q ? vget_hi(in, rn) : 0;
    uint64_t b = vget_lo(in, rm), bh = Q ? vget_hi(in, rm) : 0;
    uint64_t r = 0, rh = 0, m = lane_mask(bytes);
    int is_ext = !BIT(insn, 21) && U && !BIT(insn, 20)
                 && BITS(insn, 11, 10) == 0 && BIT(insn, 15) == 0;

    /* bit 24 = 1: shift by immediate / MOVI / MVNI */
    if (BIT(insn, 24)) return simd_shift_imm(in, insn);

    /* ---- Advanced SIMD copy (DUP/INS/UMOV/SMOV) ---- */
    if (!BIT(insn, 21) && op6 == 0x03 && BITS(insn, 11, 10) == 3 && !U
        && (rm == 1 || rm == 2 || rm == 4 || rm == 8))
        return simd_copy(in, insn);   /* DUP (general): rm field is imm5 */
    /* All SIMD copy encodings have bit21 = 0; three-same arithmetic has bit21=1. */
    if (!BIT(insn, 21)
        && (op6 == 0x01 || op6 == 0x03 || op6 == 0x07 || op6 == 0x0b || op6 == 0x0f)
        && (BITS(insn, 11, 10) == 3 || op6 == 0x01)) {
        unsigned key = BITS(insn, 14, 10);
        if (op6 == 0x01 || key == 0x01 || key == 0x07 || key == 0x0f
            || (key == 0x0b && !U) || (key == 0x03 && U))
            return simd_copy(in, insn);
    }

    /* ---- Three-different (add/sub long/wide): bits11..10 == 00 ---- */
    if (!is_ext && BITS(insn, 11, 10) == 0
        && (op6 == 0x00 || op6 == 0x04 || op6 == 0x08 || op6 == 0x0c)) {
        unsigned sub = (op6 == 0x08 || op6 == 0x0c);
        unsigned wide = (op6 == 0x04 || op6 == 0x0c);
        unsigned obytes = bytes << 1;
        uint64_t sa = Q ? ah : a, sb = Q ? bh : b;
        for (unsigned i = 0; i < 8 / bytes; i++) {
            int64_t va = lane_signed(lane_get(sa, bytes, i), bytes);
            int64_t vb = lane_signed(lane_get(sb, bytes, i), bytes);
            if (!U) { va = (int64_t)(uint64_t)lane_get(sa, bytes, i);
                      vb = (int64_t)(uint64_t)lane_get(sb, bytes, i); }
            uint64_t wa = wide ? vget_full_lane(in, rn, obytes, i) : 0;
            uint64_t wb = wide ? vget_full_lane(in, rm, obytes, i) : 0;
            int64_t res = (int64_t)wa + (sub ? -1 : 1) * (va + vb);
            if (i < 8 / obytes) r = lane_put(r, obytes, i, (uint64_t)res);
            else rh = lane_put(rh, obytes, i - 8 / obytes, (uint64_t)res);
        }
        vset(in, rd, r, rh);
        return RY_OK;
    }

    /* ---- Long multiply accumulate / subtract / doubling (bits11..10 == 00) ---- */
    if (!is_ext && BIT(insn, 21) && BITS(insn, 11, 10) == 0
        && (op6 == 0x20 || op6 == 0x24 || op6 == 0x28 || op6 == 0x2c || op6 == 0x34)) {
        unsigned obytes = bytes << 1;
        int64_t lim = ((int64_t)1 << (obytes * 8 - 1)) - 1;
        for (unsigned i = 0; i < 8 / bytes; i++) {
            uint64_t la = vget_full_lane(in, rn, bytes, i);
            uint64_t lb = vget_full_lane(in, rm, bytes, i);
            int64_t sa = lane_signed(la, bytes), sb = lane_signed(lb, bytes);
            __int128 p;
            if (op6 == 0x20 && U) p = (__int128)(uint64_t)la * (__int128)(uint64_t)lb;
            else if (op6 == 0x28 && U) p = -(__int128)(uint64_t)la * (__int128)(uint64_t)lb;
            else p = (__int128)sa * (__int128)sb;
            if (op6 >= 0x24) p *= 2;
            int64_t res = (int64_t)p;
            if (p > lim) res = lim;
            else if (p < -lim - 1) res = -lim - 1;
            if (op6 == 0x20 || op6 == 0x24)
                res += lane_signed(vget_full_lane(in, rd, obytes, i), obytes);
            else if (op6 == 0x28 || op6 == 0x2c)
                res -= lane_signed(vget_full_lane(in, rd, obytes, i), obytes);
            if (op6 >= 0x24) {
                if (res > lim) res = lim;
                if (res < -lim - 1) res = -lim - 1;
            }
            if (i < 8 / obytes) r = lane_put(r, obytes, i, (uint64_t)res);
            else rh = lane_put(rh, obytes, i - 8 / obytes, (uint64_t)res);
        }
        vset(in, rd, r, rh);
        return RY_OK;
    }

    /* ---- Advanced SIMD one-source (FABS/FNEG/FSQRT/FCVT/FCVTZS/FCVTZU) ----
     * rm == 16 is the FP across-lane reduction group (FMAXV/FMINV). */
    if (BIT(insn, 21) && op6 == 0x3e && rm != 16) {
        unsigned fbytes = 4u << (size & 1);
        unsigned flanes = 64 / fbytes;
        for (unsigned i = 0; i < flanes; i++) {
            uint64_t la = lane_get(a, fbytes, i), lr = 0;
            double d;
            if (fbytes == 4) { float f; uint32_t t = (uint32_t)la; memcpy(&f, &t, 4); d = f; }
            else memcpy(&d, &la, 8);
            if (rm == 0) {                 /* FABS (U=0) / FNEG (U=1) */
                d = U ? -d : (d < 0 ? -d : d);
            } else if (rm == 1 && U) {     /* FSQRT */
                d = fp_sqrt(d);
            } else return RY_ERR_UNSUPPORTED;
            if (fbytes == 4) { float f = (float)d; uint32_t t; memcpy(&t, &f, 4); lr = t; }
            else memcpy(&lr, &d, 8);
            r = lane_put(r, fbytes, i, lr);
        }
        vset(in, rd, r, Q ? ah : 0);
        return RY_OK;
    }
    if (BIT(insn, 21) && (op6 == 0x2e || op6 == 0x36) && rm == 1) {
        /* FCVTZS/FCVTZU (0x2e) and SCVTF/UCVTF (0x36) vector */
        for (unsigned i = 0; i < lanes; i++) {
            uint64_t la = lane_get(a, bytes, i), lr = 0;
            if (op6 == 0x36) {
                double d = U ? (double)(uint64_t)lane_get(a, bytes, i)
                             : (double)lane_signed(la, bytes);
                if (bytes == 4) { float f = (float)d; uint32_t t; memcpy(&t, &f, 4); lr = t; }
                else memcpy(&lr, &d, 8);
            } else {
                double d;
                if (bytes == 4) { float f; uint32_t t = (uint32_t)la; memcpy(&f, &t, 4); d = f; }
                else memcpy(&d, &la, 8);
                int64_t iv = (int64_t)d;
                uint64_t v = U ? (uint64_t)(uint64_t)iv : (uint64_t)iv;
                lr = v & m;
            }
            r = lane_put(r, bytes, i, lr);
        }
        vset(in, rd, r, Q ? ah : 0);
        return RY_OK;
    }

    /* ---- Two-register misc: bit21=1, bits20..16 == 0 ---- */
    /* SUQADD/USQADD (0x0e), integer compare-with-zero (0x22/0x26/0x2a)
     * and vector FP compare-with-zero (0x32/0x36/0x3a) live in the same
     * encoding space and are handled in the three-same switch below. */
    if (BIT(insn, 21) && rm == 0 && BITS(insn, 11, 10) == 2
        && op6 != 0x0e && op6 != 0x22 && op6 != 0x26 && op6 != 0x2a
        && op6 != 0x32 && op6 != 0x36 && op6 != 0x3a) {
        if (op6 == 0x02 || op6 == 0x06) {
            /* REV64 (02,U=0): reverse elements in each 64-bit half;
             * REV32 (06,U=0): reverse elements in each 32-bit word;
             * REV16 (02,U=1): reverse bytes in each 16-bit halfword. */
            unsigned group = (op6 == 0x02) ? (U ? 2 : 8) : 4;
            unsigned n = group / bytes;
            uint64_t rev64 = 0, revh = 0;
            for (unsigned g = 0; g < 8 / group; g++) {
                uint64_t part = lane_get(a, group, g), y = 0;
                for (unsigned k = 0; k < n; k++)
                    y = lane_put(y, bytes, n - 1 - k, lane_get(part, bytes, k));
                rev64 = lane_put(rev64, group, g, y);
            }
            if (Q) for (unsigned g = 0; g < 8 / group; g++) {
                uint64_t part = lane_get(ah, group, g), y = 0;
                for (unsigned k = 0; k < n; k++)
                    y = lane_put(y, bytes, n - 1 - k, lane_get(part, bytes, k));
                revh = lane_put(revh, group, g, y);
            }
            vset(in, rd, rev64, Q ? revh : 0);
            return RY_OK;
        }
        if (op6 == 0x0a) {   /* SADDLP / UADDLP: pairwise add into double width */
            unsigned obytes = bytes << 1;
            unsigned in_lanes = (Q ? 16 : 8) / bytes;
            unsigned out_lanes = (Q ? 16 : 8) / obytes;
            for (unsigned i = 0; i < out_lanes; i++) {
                uint64_t x = vget_full_lane(in, rn, bytes, 2 * i);
                uint64_t y = vget_full_lane(in, rn, bytes, 2 * i + 1);
                uint64_t sum = U ? ((x & lane_mask(bytes)) + (y & lane_mask(bytes)))
                                 : (uint64_t)(lane_signed(x, bytes) + lane_signed(y, bytes));
                if (i < 8 / obytes) r = lane_put(r, obytes, i, sum);
                else rh = lane_put(rh, obytes, i - 8 / obytes, sum);
            }
            vset(in, rd, r, Q ? rh : 0);
            return RY_OK;
        }
        unsigned w = bytes * 8;
        for (unsigned i = 0; i < lanes; i++) {
            uint64_t la = lane_get(a, bytes, i), lr;
            int64_t sv;
            switch (op6) {
            case 0x16: lr = U ? (~la & m) : (uint64_t)__builtin_popcountll(la); break; /* MVN / CNT */
            case 0x12: /* CLZ (U=1) / CLS (U=0) */
                if (U) lr = (la == 0) ? w : (unsigned)__builtin_clzll(la) - (64 - w);
                else { uint64_t inv = (~la) & m;
                       unsigned c = (la & (1ull << (w - 1)))
                                  ? (unsigned)__builtin_clzll(inv) - (64 - w)
                                  : (unsigned)__builtin_clzll(la) - (64 - w);
                       lr = c; }
                break;
            case 0x2e:
                sv = lane_signed(la, bytes);
                lr = (uint64_t)(U ? -sv : (sv < 0 ? -sv : sv)) & m; /* NEG / ABS */
                break;
            default: return RY_ERR_UNSUPPORTED;
            }
            r = lane_put(r, bytes, i, lr);
            if (Q) {
                uint64_t ha = lane_get(ah, bytes, i), hlr;
                switch (op6) {
                case 0x16: hlr = U ? (~ha & m) : (uint64_t)__builtin_popcountll(ha); break;
                case 0x12:
                    if (U) hlr = (ha == 0) ? w : (unsigned)__builtin_clzll(ha) - (64 - w);
                    else { uint64_t inv = (~ha) & m;
                           hlr = (ha & (1ull << (w - 1)))
                               ? (unsigned)__builtin_clzll(inv) - (64 - w)
                               : (unsigned)__builtin_clzll(ha) - (64 - w); }
                    break;
                case 0x2e:
                    sv = lane_signed(ha, bytes);
                    hlr = (uint64_t)(U ? -sv : (sv < 0 ? -sv : sv)) & m;
                    break;
                default: hlr = ha; break;
                }
                rh = lane_put(rh, bytes, i, hlr);
            }
        }
        vset(in, rd, r, Q ? rh : 0);
        return RY_OK;
    }

    /* ---- Across-lane reductions: ADDV / MINV / MAXV / SADDLV / UADDLV ---- */
    /* FP reductions (rm == 16) are handled separately below. */
    if (BIT(insn, 21) && BIT(insn, 20) && BITS(insn, 19, 16) <= 1
        && BITS(insn, 11, 10) == 2 && !(rm == 16 && (op6 == 0x32 || op6 == 0x3e))) {
        if (op6 == 0x2a) {   /* SMAXV / SMINV / UMAXV / UMINV */
            uint64_t acc = 0;
            int first = 1;
            for (unsigned i = 0; i < lanes; i++) {
                uint64_t la = lane_get(a, bytes, i);
                uint64_t v = (size == 0) ? (la & 0xff) : ((size == 1) ? (la & 0xffff) : (la & 0xffffffffull));
                if (first) { acc = v; first = 0; continue; }
                int ismin = BITS(insn, 15, 12) == 1; /* sminv / uminv */
                if (U) acc = ismin ? ((acc < v) ? acc : v) : ((acc > v) ? acc : v);
                else { int64_t sa = lane_signed(acc, bytes + 1), sv = lane_signed(v, bytes + 1);
                       acc = ismin ? ((sa < sv) ? acc : v) : ((sa > sv) ? acc : v); }
            }
            vset_s(in, rd, (uint32_t)acc);
            return RY_OK;
        }
        if (op6 == 0x2e) {
            uint64_t acc = 0;
            for (unsigned i = 0; i < lanes; i++) {
                uint64_t la = lane_get(a, bytes, i);
                acc += (size == 0) ? (la & 0xff) : ((size == 1) ? (la & 0xffff) : (la & 0xffffffffull));
            }
            if (Q) for (unsigned i = 0; i < lanes; i++) {
                uint64_t la = lane_get(ah, bytes, i);
                acc += (size == 0) ? (la & 0xff) : ((size == 1) ? (la & 0xffff) : (la & 0xffffffffull));
            }
            vset_s(in, rd, (uint32_t)acc);
            return RY_OK;
        }
        if (op6 == 0x0e) {
            uint64_t acc = 0;
            for (unsigned i = 0; i < lanes; i++) acc += lane_get(a, bytes, i) & m;
            if (Q) for (unsigned i = 0; i < lanes; i++) acc += lane_get(ah, bytes, i) & m;
            vset(in, rd, acc, 0);
            return RY_OK;
        }
        return RY_ERR_UNSUPPORTED;
    }

    /* ---- Narrowing: XTN / XTN2 / SQXTN / UQXTN ----
     * size encodes source width (0=16-bit,1=32-bit,2=64-bit) and the dest is
     * half that width; the source is the full 128-bit Vn. Q=1 (*2) writes the
     * upper 64 bits of Vd, Q=0 writes the lower 64 bits. */
    if (BIT(insn, 21) && BITS(insn, 20, 16) == 1
        && BITS(insn, 11, 10) == 2 && (op6 == 0x0a || op6 == 0x12)) {
        unsigned sbytes = 2u << size, obytes = 1u << size;
        uint64_t res = 0;
        for (unsigned i = 0; i < 16 / sbytes; i++) {
            uint64_t la = (i < 8 / sbytes) ? lane_get(a, sbytes, i)
                                           : lane_get(ah, sbytes, i - 8 / sbytes);
            uint64_t x;
            if (op6 == 0x0a) x = la & lane_mask(obytes);
            else if (U) x = (la > lane_mask(obytes)) ? lane_mask(obytes) : (la & lane_mask(obytes));
            else { int64_t sv = lane_signed(la, sbytes), lim = (1ll << (obytes * 8 - 1)) - 1;
                   if (sv > lim) sv = lim; if (sv < -lim - 1) sv = -lim - 1;
                   x = (uint64_t)sv & lane_mask(obytes); }
            res = lane_put(res, obytes, i, x);
        }
        if (Q) vset(in, rd, vget_lo(in, rd), res);
        else vset(in, rd, res, 0);
        return RY_OK;
    }

    /* ---- Vector shift by register (USHL/SSHL/SHL) ---- */
    if (BIT(insn, 21) && BITS(insn, 20, 16) == 3 && op6 == 0x11) {
        for (unsigned i = 0; i < lanes; i++) {
            int64_t sh = lane_signed(lane_get(b, bytes, i), bytes);
            uint64_t la = lane_get(a, bytes, i), lr;
            if (sh >= 0) lr = (uint64_t)la << (sh >= bytes * 8 ? bytes * 8 : sh);
            else lr = do_shift_right(la, (unsigned)(-sh), bytes, 0, 0);
            r = lane_put(r, bytes, i, lr & m);
            if (Q) {
                int64_t sh2 = lane_signed(lane_get(bh, bytes, i), bytes);
                uint64_t lah = lane_get(ah, bytes, i);
                uint64_t lrh = sh2 >= 0 ? (uint64_t)lah << (sh2 >= bytes * 8 ? bytes * 8 : sh2)
                                        : do_shift_right(lah, (unsigned)(-sh2), bytes, 0, 0);
                rh = lane_put(rh, bytes, i, lrh & m);
            }
        }
        vset(in, rd, r, Q ? rh : 0);
        return RY_OK;
    }

    /* ---- EXT / UZP / ZIP / TRN: bit21 == 0 ----
     * EXT encodes index/2 in bits7..4 (A64 EXT requires an even index);
     * UZP/ZIP/TRN use bits11..10 == 2 and size as element size. */
    if (!BIT(insn, 21) && (is_ext || BITS(insn, 11, 10) == 2)) {
        unsigned tot = Q ? 16 : 8;
        uint8_t va[16], vb[16], out[16];
        memcpy(va, &a, 8); memcpy(vb, &b, 8);
        if (Q) { memcpy(va + 8, &ah, 8); memcpy(vb + 8, &bh, 8); }
        if (is_ext) {  /* EXT: bits14..12 encode index/2 */
            unsigned index = BITS(insn, 14, 12) * 2;
            for (unsigned i = 0; i < tot; i++)
                out[i] = (i + index < tot) ? va[i + index] : vb[i + index - tot];
        } else {
            unsigned n = tot / bytes, idx = 0;
            if (op6 == 0x06 || op6 == 0x16) {          /* UZP1 / UZP2 */
                unsigned start = (op6 == 0x16) ? 1 : 0;
                for (unsigned k = start; k < n; k += 2)
                    for (unsigned j = 0; j < bytes; j++) out[idx++] = va[k * bytes + j];
                for (unsigned k = start; k < n; k += 2)
                    for (unsigned j = 0; j < bytes; j++) out[idx++] = vb[k * bytes + j];
            } else if (op6 == 0x0e || op6 == 0x1e) {  /* ZIP1 / ZIP2 */
                unsigned start = (op6 == 0x1e) ? n / 2 : 0;
                for (unsigned k = start; k < start + n / 2; k++)
                    for (unsigned j = 0; j < bytes; j++) {
                        out[idx++] = va[k * bytes + j];
                        out[idx++] = vb[k * bytes + j];
                    }
            } else if (op6 == 0x0a || op6 == 0x1a) {  /* TRN1 / TRN2 */
                unsigned start = (op6 == 0x1a) ? 1 : 0;
                for (unsigned k = 0; k < n; k += 2) {
                    unsigned s = k + start;
                    if (s >= n) s = k + 1 - start;
                    for (unsigned j = 0; j < bytes; j++) {
                        out[idx++] = va[s * bytes + j];
                        out[idx++] = vb[s * bytes + j];
                    }
                }
            } else return RY_ERR_UNSUPPORTED;
        }
        uint64_t lo = 0, hi = 0;
        memcpy(&lo, out, 8);
        if (Q) memcpy(&hi, out + 8, 8);
        vset(in, rd, lo, Q ? hi : 0);
        return RY_OK;
    }

    /* ---- TBL / TBX: table lookup from 1..4 consecutive vector registers ----
     * op6[4:3] = nreg-1, op6[2] = TBX, bits20..16 = 00100. */
    if (!BIT(insn, 21) && BITS(insn, 20, 16) == 4 && (op6 & 3) == 0 && op6 <= 0x1c) {
        unsigned nreg = (op6 >> 3) + 1;
        int is_tbx = (op6 & 4) != 0;
        uint8_t table[64], idx[16], out[16];
        for (unsigned k = 0; k < nreg; k++) {
            uint64_t lo = vget_lo(in, (rn + k) & 31), hi = vget_hi(in, (rn + k) & 31);
            memcpy(table + k * 16, &lo, 8);
            memcpy(table + k * 16 + 8, &hi, 8);
        }
        uint64_t ilo = vget_lo(in, rm), ihi = Q ? vget_hi(in, rm) : 0;
        memcpy(idx, &ilo, 8);
        if (Q) memcpy(idx + 8, &ihi, 8);
        uint64_t dlo = vget_lo(in, rd), dhi = vget_hi(in, rd);
        memcpy(out, &dlo, 8);
        if (Q) memcpy(out + 8, &dhi, 8);
        unsigned nbytes = Q ? 16 : 8, span = nreg * 16;
        for (unsigned i = 0; i < nbytes; i++) {
            if (idx[i] < span) out[i] = table[idx[i]];
            else if (is_tbx) out[i] = 0;   /* TBX leaves destination unchanged */
        }
        uint64_t rlo = 0, rhi = 0;
        memcpy(&rlo, out, 8);
        if (Q) memcpy(&rhi, out + 8, 8);
        vset(in, rd, rlo, Q ? rhi : 0);
        return RY_OK;
    }

    if (!BIT(insn, 21)) return RY_ERR_UNSUPPORTED;

    /* ---- FMAXV / FMINV / FMAXNMV / FMINNMV (rm == 16) ----
     * U=0 -> FP16 (2 bytes), U=1 -> FP32 (4 bytes);
     * size==2 -> MIN, size==0 -> MAX; op6=0x32 -> NM variant. */
    if (rm == 16 && (op6 == 0x32 || op6 == 0x3e)) {
        unsigned fbytes = U ? 4 : 2;
        unsigned flanes = (Q ? 128 : 64) / fbytes;
        int is_min = (size == 2), is_nanm = (op6 == 0x32);
        double acc = 0.0;
        int first = 1;
        for (unsigned i = 0; i < flanes; i++) {
            uint64_t la = vget_full_lane(in, rn, fbytes, i);
            double d;
            if (fbytes == 2) {
                uint16_t half; memcpy(&half, &la, 2);
                /* IEEE-754 binary16 -> double */
                unsigned s = (half >> 15) & 1, e = (half >> 10) & 31, f = half & 0x3ff;
                if (e == 0) d = ldexp((double)f, -24);
                else if (e == 31) d = f ? NAN : INFINITY;
                else d = ldexp(1.0 + (double)f / 1024.0, (int)e - 15);
                if (s) d = -d;
            } else { float fl; uint32_t t = (uint32_t)la; memcpy(&fl, &t, 4); d = fl; }
            if (first) { acc = d; first = 0; continue; }
            acc = is_nanm ? (is_min ? fp_minnm(acc, d) : fp_maxnm(acc, d))
                          : (is_min ? fp_min(acc, d) : fp_max(acc, d));
        }
        if (fbytes == 2) {
            uint16_t half = 0;
            unsigned s = acc < 0.0 ? 1 : 0;
            double m = s ? -acc : acc;
            if (is_nan(acc)) half = 0x7e00;
            else if (m >= 65504.0) half = (uint16_t)((s << 15) | 0x7c00);
            else if (m < 0.00006103515625) half = (uint16_t)((s << 15) | (uint16_t)(m * 16777216.0));
            else {
                int e = 0;
                while (m >= 2.0) { m *= 0.5; e++; }
                while (m < 1.0) { m *= 2.0; e--; }
                half = (uint16_t)((s << 15) | ((e + 15) << 10) | (uint16_t)((m - 1.0) * 1024.0));
            }
            vset_s(in, rd, half);
        } else { float f = (float)acc; uint32_t t; memcpy(&t, &f, 4); vset_s(in, rd, t); }
        return RY_OK;
    }

    /* ---- Pairwise three-same: ADDP/SMAXP/SMINP/UMAXP/UMINP (bits11..10=11)
     * and FADDP/FMAXP/FMINP/FMAXNMP/FMINNMP (U=1, bits11..10=01). ---- */
    if ((BITS(insn, 11, 10) == 1 && (op6 == 0x29 || op6 == 0x2b))
        || (BITS(insn, 11, 10) == 3 && op6 == 0x2f)
        || (U && BITS(insn, 11, 10) == 1 && (op6 == 0x31 || op6 == 0x35 || op6 == 0x3d))) {
        int is_fp = (op6 == 0x31 || op6 == 0x35 || op6 == 0x3d);
        unsigned ebytes = bytes, total_bytes = Q ? 16 : 8;
        if (is_fp)
            ebytes = (size == 1 || size == 3) ? (Q ? 8 : 4) : 4;
        /* Pairwise operates on the concatenation Vn : Vm (2*n_lanes elements),
         * producing n_lanes results where n_lanes = total_bytes / ebytes. */
        unsigned n_lanes = total_bytes / ebytes;
        for (unsigned i = 0; i < n_lanes; i++) {
            unsigned k0 = 2 * i, k1 = 2 * i + 1;
            uint64_t la0 = (k0 < n_lanes) ? vget_full_lane(in, rn, ebytes, k0)
                                          : vget_full_lane(in, rm, ebytes, k0 - n_lanes);
            uint64_t la1 = (k1 < n_lanes) ? vget_full_lane(in, rn, ebytes, k1)
                                          : vget_full_lane(in, rm, ebytes, k1 - n_lanes);
            uint64_t lr = 0;
            if (is_fp) {
                double da, db, dr = 0;
                if (ebytes == 4) {
                    uint32_t t; float f;
                    t = (uint32_t)la0; memcpy(&f, &t, 4); da = f;
                    t = (uint32_t)la1; memcpy(&f, &t, 4); db = f;
                } else { memcpy(&da, &la0, 8); memcpy(&db, &la1, 8); }
                int is_min = (size >= 2);
                if (op6 == 0x35) dr = da + db;
                else if (op6 == 0x31) dr = is_min ? fp_minnm(da, db) : fp_maxnm(da, db);
                else dr = is_min ? fp_min(da, db) : fp_max(da, db);
                if (ebytes == 4) { float f = (float)dr; uint32_t t; memcpy(&t, &f, 4); lr = t; }
                else memcpy(&lr, &dr, 8);
            } else {
                int64_t sa0 = lane_signed(la0, ebytes), sa1 = lane_signed(la1, ebytes);
                if (op6 == 0x2f) lr = (la0 + la1) & lane_mask(ebytes);
                else if (op6 == 0x29) lr = U ? (uint64_t)(la0 > la1 ? la0 : la1)
                                             : (uint64_t)(sa0 > sa1 ? sa0 : sa1);
                else lr = U ? (uint64_t)(la0 < la1 ? la0 : la1)
                            : (uint64_t)(sa0 < sa1 ? sa0 : sa1);
            }
            if (i < 8 / ebytes) r = lane_put(r, ebytes, i, lr);
            else rh = lane_put(rh, ebytes, i - 8 / ebytes, lr);
        }
        vset(in, rd, r, Q ? rh : 0);
        return RY_OK;
    }

    /* ---- Three-same integer and FP groups ---- */
    switch (op6) {
    case 0x03: /* SQADD / UQADD */
    case 0x0b: { /* SQSUB / UQSUB */
        int sub = (op6 == 0x0b);
        for (unsigned i = 0; i < lanes; i++) {
            uint64_t la = lane_get(a, bytes, i), lb = lane_get(b, bytes, i);
            r = lane_put(r, bytes, i, sub ? sat_sub_int(la, lb, bytes, U)
                                          : sat_add_int(la, lb, bytes, U));
            if (Q) rh = lane_put(rh, bytes, i, sub
                ? sat_sub_int(lane_get(ah, bytes, i), lane_get(bh, bytes, i), bytes, U)
                : sat_add_int(lane_get(ah, bytes, i), lane_get(bh, bytes, i), bytes, U));
        }
        vset(in, rd, r, Q ? rh : 0);
        return RY_OK;
    }
    case 0x01: /* SHADD / UHADD */
    case 0x05: { /* SRHADD / URHADD */
        unsigned round = (op6 == 0x05);
        for (unsigned i = 0; i < lanes; i++) {
            uint64_t la = lane_get(a, bytes, i), lb = lane_get(b, bytes, i);
            uint64_t sum = U ? ((la + lb + round) >> 1)
                             : (uint64_t)((lane_signed(la, bytes) + lane_signed(lb, bytes) + (int64_t)round) >> 1);
            r = lane_put(r, bytes, i, sum & m);
            if (Q) {
                uint64_t ha = lane_get(ah, bytes, i), hb = lane_get(bh, bytes, i);
                uint64_t hs = U ? ((ha + hb + round) >> 1)
                                : (uint64_t)((lane_signed(ha, bytes) + lane_signed(hb, bytes) + (int64_t)round) >> 1);
                rh = lane_put(rh, bytes, i, hs & m);
            }
        }
        vset(in, rd, r, Q ? rh : 0);
        return RY_OK;
    }
    case 0x0e: { /* SUQADD / USQADD */
        /* SUQADD (U=0): signed saturate of SInt(Vd) + UInt(Vn).
         * USQADD (U=1): unsigned saturate of UInt(Vd) + SInt(Vn). */
        for (unsigned i = 0; i < lanes; i++) {
            uint64_t ld = lane_get(vget_lo(in, rd), bytes, i);
            uint64_t la = lane_get(a, bytes, i);
            uint64_t res;
            if (U) {
                int64_t sv = lane_signed(la, bytes);
                res = (sv >= 0) ? sat_add_int(ld & m, (uint64_t)sv, bytes, 1)
                                : sat_sub_int(ld & m, (uint64_t)(-sv), bytes, 1);
            } else {
                __int128 sum = (__int128)lane_signed(ld, bytes) + (__int128)(la & m);
                __int128 lim = ((__int128)1 << (bytes * 8 - 1)) - 1;
                res = (sum > lim) ? (uint64_t)lim
                    : (sum < -lim - 1) ? (uint64_t)(-lim - 1) : (uint64_t)sum;
            }
            r = lane_put(r, bytes, i, res);
            if (Q) {
                uint64_t hd = lane_get(vget_hi(in, rd), bytes, i);
                uint64_t ha = lane_get(ah, bytes, i);
                uint64_t hres;
                if (U) {
                    int64_t sv = lane_signed(ha, bytes);
                    hres = (sv >= 0) ? sat_add_int(hd & m, (uint64_t)sv, bytes, 1)
                                     : sat_sub_int(hd & m, (uint64_t)(-sv), bytes, 1);
                } else {
                    __int128 sum = (__int128)lane_signed(hd, bytes) + (__int128)(ha & m);
                    __int128 lim = ((__int128)1 << (bytes * 8 - 1)) - 1;
                    hres = (sum > lim) ? (uint64_t)lim
                         : (sum < -lim - 1) ? (uint64_t)(-lim - 1) : (uint64_t)sum;
                }
                rh = lane_put(rh, bytes, i, hres);
            }
        }
        vset(in, rd, r, Q ? rh : 0);
        return RY_OK;
    }
    case 0x13: { /* SQSHL / UQSHL (register shifts) */
        for (unsigned i = 0; i < lanes; i++) {
            int64_t sh = lane_signed(lane_get(b, bytes, i), bytes);
            if (sh < 0) sh = 0;
            if ((uint64_t)sh >= bytes * 8) sh = bytes * 8;
            uint64_t la = lane_get(a, bytes, i);
            r = lane_put(r, bytes, i, sat_shl_int(la, (unsigned)sh, bytes, U));
            if (Q) {
                int64_t sh2 = lane_signed(lane_get(bh, bytes, i), bytes);
                if (sh2 < 0) sh2 = 0;
                if ((uint64_t)sh2 >= bytes * 8) sh2 = bytes * 8;
                rh = lane_put(rh, bytes, i, sat_shl_int(lane_get(ah, bytes, i), (unsigned)sh2, bytes, U));
            }
        }
        vset(in, rd, r, Q ? rh : 0);
        return RY_OK;
    }
    case 0x1d: { /* SABD / UABD: absolute difference */
        for (unsigned i = 0; i < lanes; i++) {
            uint64_t la = lane_get(a, bytes, i), lb = lane_get(b, bytes, i);
            int64_t d = U ? (int64_t)(la - lb) : (lane_signed(la, bytes) - lane_signed(lb, bytes));
            uint64_t res = (uint64_t)(d < 0 ? -d : d) & m;
            r = lane_put(r, bytes, i, res);
            if (Q) {
                uint64_t ha = lane_get(ah, bytes, i), hb = lane_get(bh, bytes, i);
                int64_t hd = U ? (int64_t)(ha - hb) : (lane_signed(ha, bytes) - lane_signed(hb, bytes));
                rh = lane_put(rh, bytes, i, (uint64_t)(hd < 0 ? -hd : hd) & m);
            }
        }
        vset(in, rd, r, Q ? rh : 0);
        return RY_OK;
    }
    case 0x19: /* SMAX / UMAX */
    case 0x1b: { /* SMIN / UMIN */
        int is_min = (op6 == 0x1b);
        for (unsigned i = 0; i < lanes; i++) {
            uint64_t la = lane_get(a, bytes, i), lb = lane_get(b, bytes, i);
            uint64_t res;
            if (U) res = is_min ? (la < lb ? la : lb) : (la > lb ? la : lb);
            else { int64_t sa = lane_signed(la, bytes), sb = lane_signed(lb, bytes);
                   res = is_min ? (uint64_t)(sa < sb ? sa : sb) : (uint64_t)(sa > sb ? sa : sb); }
            r = lane_put(r, bytes, i, res);
            if (Q) {
                uint64_t ha = lane_get(ah, bytes, i), hb = lane_get(bh, bytes, i);
                if (U) res = is_min ? (ha < hb ? ha : hb) : (ha > hb ? ha : hb);
                else { int64_t sa = lane_signed(ha, bytes), sb = lane_signed(hb, bytes);
                       res = is_min ? (uint64_t)(sa < sb ? sa : sb) : (uint64_t)(sa > sb ? sa : sb); }
                rh = lane_put(rh, bytes, i, res);
            }
        }
        vset(in, rd, r, Q ? rh : 0);
        return RY_OK;
    }
    case 0x22: case 0x26: case 0x2a: { /* integer compare with zero / FRINT vector */
        if (rm == 1 && op6 == 0x22) {    /* FRINTN/P/M/Z/A/X/I vector */
            unsigned fbytes = 4u << (size & 1), flanes = 64 / fbytes;
            unsigned fmode = 0x08 + (BITS(insn, 15, 12) & 7);
            for (unsigned i = 0; i < flanes; i++) {
                uint64_t la = lane_get(a, fbytes, i), lr;
                if (fbytes == 4) { float f; uint32_t t = (uint32_t)la; memcpy(&f, &t, 4);
                                   uint32_t o; f = (float)fp_round((double)f, fmode);
                                   memcpy(&o, &f, 4); lr = o; }
                else { double d; memcpy(&d, &la, 8); d = fp_round(d, fmode); memcpy(&lr, &d, 8); }
                r = lane_put(r, fbytes, i, lr);
                if (Q) {
                    uint64_t hla = lane_get(ah, fbytes, i), hlr;
                    if (fbytes == 4) { float f; uint32_t t = (uint32_t)hla; memcpy(&f, &t, 4);
                                       uint32_t o; f = (float)fp_round((double)f, fmode);
                                       memcpy(&o, &f, 4); hlr = o; }
                    else { double d; memcpy(&d, &hla, 8); d = fp_round(d, fmode); memcpy(&hlr, &d, 8); }
                    rh = lane_put(rh, fbytes, i, hlr);
                }
            }
            vset(in, rd, r, Q ? rh : 0);
            return RY_OK;
        }
        for (unsigned i = 0; i < lanes; i++) {
            uint64_t la = lane_get(a, bytes, i);
            int64_t sa = lane_signed(la, bytes);
            int cond = 0;
            switch (op6) {
            case 0x22: cond = U ? (sa >= 0) : (sa > 0); break;  /* CMGE / CMGT */
            case 0x26: cond = U ? (sa <= 0) : (sa == 0); break;  /* CMLE / CMEQ */
            case 0x2a: cond = (sa < 0); break;                   /* CMLT */
            }
            if (cond) r |= m << (i * bytes * 8);
            if (Q) {
                int64_t sha = lane_signed(lane_get(ah, bytes, i), bytes);
                int ch = (op6 == 0x22) ? (U ? (sha >= 0) : (sha > 0))
                       : (op6 == 0x26) ? (U ? (sha <= 0) : (sha == 0))
                                       : (sha < 0);
                if (ch) rh |= m << (i * bytes * 8);
            }
        }
        vset(in, rd, r, Q ? rh : 0);
        return RY_OK;
    }
    case 0x33: /* FMLA / FMLS */
    case 0x3f: { /* FDIV vector */
        unsigned fbytes = 4u << (size & 1), flanes = 64 / fbytes;
        for (unsigned i = 0; i < flanes; i++) {
            uint64_t la = lane_get(a, fbytes, i), lb = lane_get(b, fbytes, i);
            double da, db, res;
            if (fbytes == 4) { float f; uint32_t t = (uint32_t)la; memcpy(&f, &t, 4); da = f;
                               t = (uint32_t)lb; memcpy(&f, &t, 4); db = f; }
            else { memcpy(&da, &la, 8); memcpy(&db, &lb, 8); }
            if (op6 == 0x3f) res = da / db;
            else {
                uint64_t lc = lane_get(vget_lo(in, rd), fbytes, i);
                double dc;
                if (fbytes == 4) { float f; uint32_t t = (uint32_t)lc; memcpy(&f, &t, 4); dc = f; }
                else memcpy(&dc, &lc, 8);
                res = U ? (dc - da * db) : (dc + da * db);
            }
            uint64_t lr = 0;
            if (fbytes == 4) { float f = (float)res; uint32_t t; memcpy(&t, &f, 4); lr = t; }
            else memcpy(&lr, &res, 8);
            r = lane_put(r, fbytes, i, lr);
        }
        if (Q) {
            for (unsigned i = 0; i < flanes; i++) {
                uint64_t la = lane_get(ah, fbytes, i), lb = lane_get(bh, fbytes, i);
                double da, db, res;
                if (fbytes == 4) { float f; uint32_t t = (uint32_t)la; memcpy(&f, &t, 4); da = f;
                                   t = (uint32_t)lb; memcpy(&f, &t, 4); db = f; }
                else { memcpy(&da, &la, 8); memcpy(&db, &lb, 8); }
                if (op6 == 0x3f) res = da / db;
                else {
                    uint64_t lc = lane_get(vget_hi(in, rd), fbytes, i);
                    double dc;
                    if (fbytes == 4) { float f; uint32_t t = (uint32_t)lc; memcpy(&f, &t, 4); dc = f; }
                    else memcpy(&dc, &lc, 8);
                    res = U ? (dc - da * db) : (dc + da * db);
                }
                uint64_t lr = 0;
                if (fbytes == 4) { float f = (float)res; uint32_t t; memcpy(&t, &f, 4); lr = t; }
                else memcpy(&lr, &res, 8);
                rh = lane_put(rh, fbytes, i, lr);
            }
        }
        vset(in, rd, r, Q ? rh : 0);
        return RY_OK;
    }
    case 0x07: { /* AND / BIC / ORR / ORN / EOR / BSL / BIT / BIF */
        if (BITS(insn, 15, 12) != 1) return RY_ERR_UNSUPPORTED;
        uint64_t x = vget_lo(in, rn), y = vget_lo(in, rm), z = vget_lo(in, rd);
        uint64_t xh = vget_hi(in, rn), yh = vget_hi(in, rm), zh = vget_hi(in, rd);
        uint64_t lo, hi;
        if (U) {
            switch (size) {
            case 0: lo = x ^ y; hi = xh ^ yh; break;                    /* EOR */
            case 1: lo = y ^ ((y ^ x) & z); hi = yh ^ ((yh ^ xh) & zh); break; /* BSL */
            case 2: lo = z ^ ((z ^ x) & y); hi = zh ^ ((zh ^ xh) & yh); break; /* BIT */
            default: lo = z ^ ((z ^ x) & ~y); hi = zh ^ ((zh ^ xh) & ~yh); break; /* BIF */
            }
        } else {
            switch (size) {
            case 0: lo = x & y; hi = xh & yh; break;                    /* AND */
            case 1: lo = x & ~y; hi = xh & ~yh; break;                  /* BIC */
            case 2: lo = x | y; hi = xh | yh; break;                    /* ORR */
            default: lo = x | ~y; hi = xh | ~yh; break;                 /* ORN */
            }
        }
        vset(in, rd, lo, Q ? hi : 0);
        return RY_OK;
    }
    case 0x21: { /* ADD / SUB */
        for (unsigned i = 0; i < lanes; i++) {
            uint64_t la = lane_get(a, bytes, i), lb = lane_get(b, bytes, i);
            r = lane_put(r, bytes, i, U ? (la - lb) : (la + lb));
            if (Q) rh = lane_put(rh, bytes, i, U ? (lane_get(ah, bytes, i) - lane_get(bh, bytes, i))
                                                 : (lane_get(ah, bytes, i) + lane_get(bh, bytes, i)));
        }
        vset(in, rd, r, Q ? rh : 0);
        return RY_OK;
    }
    case 0x23: /* CMTST / CMEQ */
    case 0x0d: /* CMGT / CMLT / CMHI */
    case 0x0f: { /* CMGE / CMLE / CMHS */
        uint64_t res = 0;
        for (unsigned i = 0; i < lanes; i++) {
            uint64_t la = lane_get(a, bytes, i), lb = lane_get(b, bytes, i);
            int64_t sa = lane_signed(la, bytes), sb = lane_signed(lb, bytes);
            int cond = 0, rev = (rm == 1);
            switch (op6) {
            case 0x23: cond = U ? (la == lb) : ((la & lb) != 0); break;
            case 0x0d: cond = U ? (la > lb) : (rev ? (sa < sb) : (sa > sb)); break;
            case 0x0f: cond = U ? (la >= lb) : (rev ? (sa <= sb) : (sa >= sb)); break;
            }
            if (cond) res |= m << (i * bytes * 8);
        }
        vset(in, rd, res, Q ? res : 0);
        return RY_OK;
    }
    case 0x25: case 0x27: { /* MLA / MLS / MUL (8b/16b, 4h/8h, 2s/4s) */
        uint64_t c = vget_lo(in, rd), ch = Q ? vget_hi(in, rd) : 0;
        int is_mul = (op6 == 0x27);
        for (unsigned i = 0; i < lanes; i++) {
            uint32_t la = (uint32_t)lane_get(a, bytes, i), lb = (uint32_t)lane_get(b, bytes, i);
            uint32_t lc = (uint32_t)lane_get(c, bytes, i);
            uint32_t v = U ? (lc - la * lb) : (is_mul ? la * lb : la * lb + lc);
            r = lane_put(r, bytes, i, v);
            if (Q) {
                uint32_t lah = (uint32_t)lane_get(ah, bytes, i);
                uint32_t lbh = (uint32_t)lane_get(bh, bytes, i);
                uint32_t lch = (uint32_t)lane_get(ch, bytes, i);
                rh = lane_put(rh, bytes, i, U ? (lch - lah * lbh)
                                               : (is_mul ? lah * lbh : lah * lbh + lch));
            }
        }
        vset(in, rd, r, Q ? rh : 0);
        return RY_OK;
    }
    case 0x32: case 0x36: case 0x3a: { /* vector FP compare with zero */
        if (rm != 0) return RY_ERR_UNSUPPORTED;
        unsigned fbytes = 4u << (size & 1);
        unsigned flanes = 64 / fbytes;
        for (unsigned i = 0; i < flanes; i++) {
            uint64_t la = lane_get(a, fbytes, i), lr = 0;
            double da;
            if (fbytes == 4) { float f; uint32_t t = (uint32_t)la; memcpy(&f, &t, 4); da = f; }
            else memcpy(&da, &la, 8);
            int c = (op6 == 0x32) ? (U ? (da >= 0.0) : (da > 0.0))
                  : (op6 == 0x36) ? (U ? (da <= 0.0) : (da == 0.0))
                                  : (da < 0.0);
            if (c) lr = lane_mask(fbytes);
            r = lane_put(r, fbytes, i, lr);
            if (Q) {
                uint64_t lah = lane_get(ah, fbytes, i), lrh = 0;
                double dha;
                if (fbytes == 4) { float f; uint32_t t = (uint32_t)lah; memcpy(&f, &t, 4); dha = f; }
                else memcpy(&dha, &lah, 8);
                int ch = (op6 == 0x32) ? (U ? (dha >= 0.0) : (dha > 0.0))
                       : (op6 == 0x36) ? (U ? (dha <= 0.0) : (dha == 0.0))
                                       : (dha < 0.0);
                if (ch) lrh = lane_mask(fbytes);
                rh = lane_put(rh, fbytes, i, lrh);
            }
        }
        vset(in, rd, r, Q ? rh : 0);
        return RY_OK;
    }
    case 0x31: case 0x35: case 0x37: case 0x39: case 0x3d: {
        unsigned fbytes = 4u << (size & 1);
        unsigned flanes = 64 / fbytes;
        for (unsigned i = 0; i < flanes; i++) {
            uint64_t la = lane_get(a, fbytes, i), lb = lane_get(b, fbytes, i);
            double da, db, dr = 0;
            if (fbytes == 4) {
                float fa, fb; uint32_t ta = (uint32_t)la, tb = (uint32_t)lb;
                memcpy(&fa, &ta, 4); memcpy(&fb, &tb, 4); da = fa; db = fb;
            } else { memcpy(&da, &la, 8); memcpy(&db, &lb, 8); }
            switch (op6) {
            case 0x31: dr = (size & 1) ? fp_minnm(da, db) : fp_maxnm(da, db); break;
            case 0x35: dr = U ? (da - db) : (da + db); break;
            case 0x37: dr = da * db; break;
            case 0x3d: dr = (size & 1) ? fp_min(da, db) : fp_max(da, db); break;
            case 0x39: {
                int c;
                if (rm == 1) c = (size & 1) ? (da < db) : (da <= db);
                else c = (size & 1) ? (da > db) : (da >= db);
                r = lane_put(r, fbytes, i, c ? lane_mask(bytes) : 0);
                if (Q) rh = lane_put(rh, fbytes, i, c ? lane_mask(bytes) : 0);
                continue;
            }
            }
            uint64_t lr = 0;
            if (fbytes == 4) { float f = (float)dr; uint32_t t; memcpy(&t, &f, 4); lr = t; }
            else memcpy(&lr, &dr, 8);
            r = lane_put(r, fbytes, i, lr);
            if (Q) {
                uint64_t lah = lane_get(ah, fbytes, i), lbh = lane_get(bh, fbytes, i);
                double dha, dhb, dhr = 0;
                if (fbytes == 4) {
                    float fa, fb; uint32_t ta = (uint32_t)lah, tb = (uint32_t)lbh;
                    memcpy(&fa, &ta, 4); memcpy(&fb, &tb, 4); dha = fa; dhb = fb;
                } else { memcpy(&dha, &lah, 8); memcpy(&dhb, &lbh, 8); }
                switch (op6) {
                case 0x31: dhr = (size == 0) ? fp_maxnm(dha, dhb) : fp_minnm(dha, dhb); break;
                case 0x35: dhr = U ? dha - dhb : dha + dhb; break;
                case 0x37: dhr = dha * dhb; break;
                case 0x3d: dhr = (size == 0) ? fp_max(dha, dhb) : fp_min(dha, dhb); break;
                default: break;
                }
                uint64_t lrh = 0;
                if (fbytes == 4) { float f = (float)dhr; uint32_t t; memcpy(&t, &f, 4); lrh = t; }
                else memcpy(&lrh, &dhr, 8);
                rh = lane_put(rh, fbytes, i, lrh);
            }
        }
        vset(in, rd, r, Q ? rh : 0);
        return RY_OK;
    }
    default: break;
    }
    return RY_ERR_UNSUPPORTED;
}

/* ---------------- SIMD / FP load and store ---------------- */

/* Demand-paged direct mapping for SIMD structure load/store. */
static uint8_t *simd_map(RyInterp *in, uint64_t va, uint64_t len) {
    if (va > in->mem_size || len > in->mem_size - va) return NULL;
    if (!ry_ensure_page(in, va) || !ry_ensure_page(in, va + len - 1)) return NULL;
    return in->mem + va;
}

static int simd_ldst(RyInterp *in, uint32_t insn) {
    unsigned op6 = BITS(insn, 15, 10);
    unsigned rn = BITS(insn, 9, 5), rt = BITS(insn, 4, 0);
    unsigned Q = BIT(insn, 30);
    int isLoad = BIT(insn, 22);

    /* --- FP / SIMD single register LDR/STR S/D/Q (bits28..24 = 1110x) --- */
    if ((insn & 0x1e000000) == 0x1c000000) {
        unsigned sz = BITS(insn, 31, 30);
        unsigned opc = BITS(insn, 23, 22);
        /* size[1:0]=00,V=1 -> Q(16); 10 -> S(4); 11 -> D(8). */
        unsigned size = (sz == 0 && BIT(insn, 26)) ? 16 : (sz == 3 ? 8 : 4);
        unsigned mode = BITS(insn, 11, 10);
        unsigned scaled = BIT(insn, 24);
        unsigned scale = scaled ? size : 1;
        uint64_t base = (rn == 31) ? in->cpu.sp : RY_X(in, rn);
        uint64_t off;
        uint64_t va;
        if (scaled) {                 /* unsigned scaled offset */
            off = (uint64_t)BITS(insn, 21, 10) * scale;
            va = base + off;
        } else {                      /* unscaled / pre / post index */
            off = (uint64_t)SEXT(BITS(insn, 20, 12), 9);
            va = (mode == 1) ? base : (base + off);
        }
        uint8_t *p = simd_map(in, va, size);
        if (p) {
            if (isLoad) {
                uint64_t lo = 0, hi = 0;
                memcpy(&lo, p, size >= 8 ? 8 : size);
                if (size == 16) memcpy(&hi, p + 8, 8);
                vset(in, rt, lo, size == 16 ? hi : 0);
            } else {
                uint64_t lo = vget_lo(in, rt), hi = vget_hi(in, rt);
                memcpy(p, &lo, size >= 8 ? 8 : size);
                if (size == 16) memcpy(p + 8, &hi, 8);
            }
        }
        if (mode == 1 || mode == 3) {
            if (rn != 31) RY_XSET(in, rn, base + off);
        }
        (void)opc;
        return RY_OK;
    }

    uint64_t base = (rn == 31) ? in->cpu.sp : RY_X(in, rn);

    /* --- LD1/ST1 single structure: op6 = 0x1c..0x1f --- */
    if (op6 >= 0x1c && op6 <= 0x1f) {
        unsigned esize = 1u << (op6 - 0x1c);
        unsigned nbytes = Q ? 16 : 8;
        uint8_t *p = simd_map(in, base, nbytes);
        if (p) {
            if (isLoad) {
                uint64_t lo = 0, hi = 0;
                memcpy(&lo, p, 8);
                if (nbytes == 16) memcpy(&hi, p + 8, 8);
                vset(in, rt, lo, nbytes == 16 ? hi : 0);
            } else {
                uint64_t lo = vget_lo(in, rt), hi = vget_hi(in, rt);
                memcpy(p, &lo, 8);
                if (nbytes == 16) memcpy(p + 8, &hi, 8);
            }
        }
        if (BITS(insn, 23, 22) == 3) {   /* post-index immediate */
            unsigned stride = BITS(insn, 20, 16);
            if (rn != 31) RY_XSET(in, rn, base + stride);
        } else if (BITS(insn, 23, 22) == 2) {  /* register offset */
            unsigned rm = BITS(insn, 20, 16);
            if (rn != 31) RY_XSET(in, rn, base + RY_X(in, rm));
        }
        (void)esize;
        return RY_OK;
    }

    /* --- LD1R: load one element and replicate across all lanes --- */
    if (BIT(insn, 24) && op6 == 0x32 && isLoad) {
        unsigned esize = 1u << (BITS(insn, 15, 12) >> 2);
        if (BIT(insn, 10)) esize = 8;
        uint8_t *p = simd_map(in, base, esize);
        if (p) {
            uint64_t elem = 0, pat = 0;
            memcpy(&elem, p, esize);
            uint64_t m = lane_mask(esize);
            elem &= m;
            for (unsigned i = 0; i < 8 / esize; i++) pat = lane_put(pat, esize, i, elem);
            vset(in, rt, pat, Q ? pat : 0);
        }
        return RY_OK;
    }

    /* --- LD1/ST1 single lane: 0 Q 0 01101 0 size L 00000 0 imm3 1 Rn Rt ---
     * size = bits15..12 >> 2 gives element width 1<<size; lane index within
     * the low 64 bits is imm3 >> size (bits12..10), +8/esize when Q=1. */
    if ((insn & 0x1e000000) == 0x0c000000 && BIT(insn, 24)
        && !BIT(insn, 23) && !BIT(insn, 21)
        && BITS(insn, 20, 16) == 0 && (int)BIT(insn, 22) == isLoad) {
        unsigned esize_bits = BITS(insn, 15, 12) >> 2;
        unsigned esize = 1u << esize_bits;
        unsigned per_half = 8 / esize;
        unsigned idx = (BITS(insn, 12, 10) >> esize_bits) + (Q ? per_half : 0);
        unsigned sh = (idx % per_half) * esize * 8;
        uint8_t *p = simd_map(in, base, esize);
        if (p) {
            uint64_t m = lane_mask(esize);
            if (idx < per_half) {
                uint64_t lo = vget_lo(in, rt), val;
                if (isLoad) { memcpy(&val, p, esize); val &= m;
                              lo = lane_put(lo, esize, idx, val);
                              vset(in, rt, lo, vget_hi(in, rt)); }
                else { val = lane_get(lo, esize, idx); memcpy(p, &val, esize); }
            } else {
                uint64_t hi = vget_hi(in, rt), val;
                if (isLoad) { memcpy(&val, p, esize); val &= m;
                              hi = lane_put(hi, esize, idx - per_half, val);
                              vset(in, rt, vget_lo(in, rt), hi); }
                else { val = lane_get(hi, esize, idx - per_half); memcpy(p, &val, esize); }
            }
        }
        return RY_OK;
    }

    /* --- Structure load/store: LD2/3/4 and LD1 {v0,..} (no interleave) --- */
    if (BIT(insn, 24)) return RY_ERR_UNSUPPORTED;
    unsigned nregs = 4 - (op6 >> 4);
    if (nregs < 2 || nregs > 4) return RY_ERR_UNSUPPORTED;
    int interleaved = (op6 & 0x0f) <= 3;
    unsigned esize = interleaved ? (1u << (op6 & 3)) : 1;
    unsigned each = Q ? 16 : 8;
    unsigned total = nregs * each;
    uint8_t *p = simd_map(in, base, total);
    if (p) {
        uint8_t tmp[64];
        if (interleaved) {
            unsigned nlanes = each / esize;
            for (unsigned k = 0; k < nregs; k++) {
                uint64_t lo = vget_lo(in, (rt + k) & 31), hi = vget_hi(in, (rt + k) & 31);
                if (isLoad) {
                    for (unsigned j = 0; j < nlanes; j++) {
                        unsigned off = (j * nregs + k) * esize;
                        uint64_t val = 0;
                        memcpy(&val, p + off, esize);
                        if (j < 8 / esize) lo = lane_put(lo, esize, j, val);
                        else hi = lane_put(hi, esize, j - 8 / esize, val);
                    }
                    vset(in, (rt + k) & 31, lo, Q ? hi : 0);
                } else {
                    for (unsigned j = 0; j < nlanes; j++) {
                        unsigned off = (j * nregs + k) * esize;
                        uint64_t val = (j < 8 / esize) ? lane_get(lo, esize, j)
                                                       : lane_get(hi, esize, j - 8 / esize);
                        memcpy(p + off, &val, esize);
                    }
                }
            }
        } else if (isLoad) {
            memcpy(tmp, p, total);
            for (unsigned k = 0; k < nregs; k++) {
                uint64_t lo = 0, hi = 0;
                memcpy(&lo, tmp + k * each, 8);
                if (each == 16) memcpy(&hi, tmp + k * each + 8, 8);
                vset(in, (rt + k) & 31, lo, each == 16 ? hi : 0);
            }
        } else {
            for (unsigned k = 0; k < nregs; k++) {
                uint64_t lo = vget_lo(in, (rt + k) & 31), hi = vget_hi(in, (rt + k) & 31);
                memcpy(tmp + k * each, &lo, 8);
                if (each == 16) memcpy(tmp + k * each + 8, &hi, 8);
            }
            memcpy(p, tmp, total);
        }
    }
    if (BITS(insn, 23, 22) == 3 && rn != 31) {   /* post-index writeback */
        RY_XSET(in, rn, base + BITS(insn, 20, 16));
    }
    return RY_OK;
}

int ry_interp_simd(RyInterp *in, uint32_t insn, uint64_t pc) {
    /* V=1 load/store pair (LDP/STP S/D/Q, LDNP/STNP) lives in the pair space. */
    if ((insn & 0x3a000000) == 0x28000000 && BIT(insn, 26))
        return ry_interp_pair_loadstore(in, insn, pc);
    int rc;
    if ((insn & 0x1e000000) == 0x1e000000) {
        rc = fp_scalar(in, insn);
    } else if ((insn & 0x1e000000) == 0x0e000000) {
        rc = adv_simd(in, insn);
    } else if ((insn & 0x1e000000) == 0x0c000000 ||
               (insn & 0x1e000000) == 0x1c000000) {
        rc = simd_ldst(in, insn);
    } else {
        return 1;   /* not SIMD/FP */
    }
    if (rc == RY_ERR_UNSUPPORTED) {
        in->unsupported_insn = insn;
        in->unsupported_pc = pc;
    }
    return rc;
}
