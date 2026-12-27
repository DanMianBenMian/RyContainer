/* Apple SPTM/TXM monitor-call emulator for the arm64e XNU interpreter.
 *
 * iOS 17+ kernelcaches execute `genter` (0x00201420) to cross from EL1 into
 * the SPTM/TXM monitor at EL2. Endpoint numbers follow Apple's dispatch table
 * (mirrored by the m1n1 / Snapintosh bring-up work). During early boot the
 * sequence starts with FIXUPS_COMPLETE, SERIAL_PUTC, REGISTER_CPU, CPU_ID,
 * OUTPUT_AREA, MAP_PAGE, LOCKDOWN and SERIAL_DISABLE.
 *
 * This is a bring-up implementation: enough endpoints are answered honestly
 * to let XNU progress, with permissive success for endpoints whose side
 * effects are not needed before the kernel's own console takes over. Every
 * non-serial call is logged so the next missing piece is visible.
 */
#include <stdint.h>
#include <stddef.h>
#include "ry_sptm.h"

#define RY_SPTM_LOCKDOWN           0x00u
#define RY_SPTM_RETYPE             0x01u
#define RY_SPTM_MAP_PAGE           0x02u
#define RY_SPTM_MAP_TABLE          0x03u
#define RY_SPTM_UNMAP_TABLE        0x04u
#define RY_SPTM_UPDATE_REGION      0x05u
#define RY_SPTM_UPDATE_DISJOINT    0x06u
#define RY_SPTM_UNMAP_REGION       0x07u
#define RY_SPTM_UNMAP_DISJOINT     0x08u
#define RY_SPTM_CONFIGURE_SHAREDREGION 0x09u
#define RY_SPTM_NEST_REGION        0x0au
#define RY_SPTM_UNNEST_REGION      0x0bu
#define RY_SPTM_CONFIGURE_ROOT     0x0cu
#define RY_SPTM_SWITCH_ROOT        0x0du
#define RY_SPTM_REGISTER_CPU       0x0eu
#define RY_SPTM_FIXUPS_COMPLETE    0x0fu
#define RY_SPTM_SIGN_USER_POINTER  0x10u
#define RY_SPTM_AUTH_USER_POINTER  0x11u
#define RY_SPTM_REGISTER_EXC_RETURN 0x12u
#define RY_SPTM_CPU_ID             0x13u
#define RY_SPTM_SLIDE_REGION       0x14u
#define RY_SPTM_SERIAL_PUTC        0x2du
#define RY_SPTM_SERIAL_DISABLE     0x2eu
#define RY_SPTM_OUTPUT_AREA        0x32u

static uint64_t g_sptm_calls;
static uint32_t g_sptm_last;
static uint64_t g_scratch_va;

static void sptm_puts(RyInterp *in, const char *s) {
    if (!in || !in->uart_byte) return;
    while (*s) in->uart_byte(*s++);
}
static void sptm_hex(RyInterp *in, uint64_t v) {
    const char *h = "0123456789abcdef";
    char b[19];
    b[0] = '0'; b[1] = 'x';
    for (int i = 0; i < 16; i++) b[2 + i] = h[(v >> (60 - 4 * i)) & 0xf];
    b[18] = 0;
    sptm_puts(in, b);
}

static const char *sptm_name(uint32_t ep) {
    switch (ep) {
    case RY_SPTM_LOCKDOWN: return "LOCKDOWN";
    case RY_SPTM_RETYPE: return "RETYPE";
    case RY_SPTM_MAP_PAGE: return "MAP_PAGE";
    case RY_SPTM_MAP_TABLE: return "MAP_TABLE";
    case RY_SPTM_UNMAP_TABLE: return "UNMAP_TABLE";
    case RY_SPTM_UPDATE_REGION: return "UPDATE_REGION";
    case RY_SPTM_UPDATE_DISJOINT: return "UPDATE_DISJOINT";
    case RY_SPTM_UNMAP_REGION: return "UNMAP_REGION";
    case RY_SPTM_UNMAP_DISJOINT: return "UNMAP_DISJOINT";
    case RY_SPTM_CONFIGURE_SHAREDREGION: return "CONFIGURE_SHAREDREGION";
    case RY_SPTM_NEST_REGION: return "NEST_REGION";
    case RY_SPTM_UNNEST_REGION: return "UNNEST_REGION";
    case RY_SPTM_CONFIGURE_ROOT: return "CONFIGURE_ROOT";
    case RY_SPTM_SWITCH_ROOT: return "SWITCH_ROOT";
    case RY_SPTM_REGISTER_CPU: return "REGISTER_CPU";
    case RY_SPTM_FIXUPS_COMPLETE: return "FIXUPS_COMPLETE";
    case RY_SPTM_REGISTER_EXC_RETURN: return "REGISTER_EXC_RETURN";
    case RY_SPTM_CPU_ID: return "CPU_ID";
    case RY_SPTM_SLIDE_REGION: return "SLIDE_REGION";
    case RY_SPTM_SERIAL_PUTC: return "SERIAL_PUTC";
    case RY_SPTM_SERIAL_DISABLE: return "SERIAL_DISABLE";
    case RY_SPTM_OUTPUT_AREA: return "OUTPUT_AREA";
    default: return "UNKNOWN";
    }
}

static int ry_sptm_handler(RyInterp *in, uint32_t word, uint64_t x16, void *ctx) {
    (void)word; (void)ctx;
    uint32_t cmd = (uint32_t)((x16 >> 56) & 0xffu);
    uint32_t domain = (uint32_t)((x16 >> 48) & 0xffu);
    uint32_t table = (uint32_t)((x16 >> 32) & 0xffffu);
    uint32_t ep = (uint32_t)x16;
    if (cmd || domain || table) return 0;   /* only XNU_BOOTSTRAP domain 0 table 0 */

    g_sptm_calls++;
    g_sptm_last = ep;
    uint64_t *x = in->cpu.x;
    uint64_t ret = 0;

    switch (ep) {
    case RY_SPTM_SERIAL_PUTC:
        if (in->uart_byte) in->uart_byte((char)(x[0] & 0xffu));
        break;
    case RY_SPTM_FIXUPS_COMPLETE:
    case RY_SPTM_LOCKDOWN:
    case RY_SPTM_SERIAL_DISABLE:
    case RY_SPTM_REGISTER_CPU:
    case RY_SPTM_REGISTER_EXC_RETURN:
        ret = 0;
        break;
    case RY_SPTM_CPU_ID:
        ret = 0;                            /* boot CPU slot 0 */
        break;
    case RY_SPTM_OUTPUT_AREA:
        ret = g_scratch_va;                 /* per-CPU result area (VA) */
        break;
    case RY_SPTM_MAP_PAGE:
        /* MAP_PAGE writes {old PTE, entry VA} into the scratch page; leave
         * zeroed so XNU's reload sees "no previous leaf" consistently. */
        if (g_scratch_va + 16 <= in->mem_size) {
            uint8_t *p = in->mem + g_scratch_va;
            for (int i = 0; i < 16; i++) p[i] = 0;
        }
        ret = 0;
        break;
    default:
        ret = 0;                            /* permissive bring-up ack */
        break;
    }

    if (ep != RY_SPTM_SERIAL_PUTC && (g_sptm_calls <= 200 || ep == RY_SPTM_SERIAL_DISABLE)) {
        sptm_puts(in, "[sptm] ");
        sptm_puts(in, sptm_name(ep));
        sptm_puts(in, " ep=0x");
        sptm_hex(in, ep);
        sptm_puts(in, " x0=");
        sptm_hex(in, x[0]);
        sptm_puts(in, " x1=");
        sptm_hex(in, x[1]);
        sptm_puts(in, " -> ");
        sptm_hex(in, ret);
        sptm_puts(in, "\n");
    }
    x[0] = ret;
    /* ry_interp_step() already advanced cpu.pc before dispatch. */
    return 1;
}

void ry_sptm_install(RyInterp *in, uint64_t scratch_va) {
    if (!in) return;
    g_scratch_va = scratch_va;
    in->sptm_handler = ry_sptm_handler;
    in->sptm_ctx = NULL;
}

uint64_t ry_sptm_call_count(void) { return g_sptm_calls; }
uint32_t ry_sptm_last_endpoint(void) { return g_sptm_last; }
