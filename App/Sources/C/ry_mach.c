/*
 * Minimal XNU Mach trap implementation (see ry_mach.h).
 *
 * Exact trap numbers from Apple XNU osfmk/kern/syscall_sw.c:
 *  10 mach_vm_allocate, 12 mach_vm_deallocate, 14 mach_vm_protect,
 *  15 mach_vm_map, 16 mach_port_allocate, 18 mach_port_deallocate,
 *  19 mach_port_mod_refs, 20 mach_port_move_member, 21 insert_right,
 *  22 insert_member, 23 extract_member, 24 mach_port_construct,
 *  25 mach_port_destruct, 26 mach_reply_port, 27 thread_self_trap,
 *  28 task_self_trap, 29 host_self_trap, 31 mach_msg_trap,
 *  32 mach_msg_overwrite_trap, 33..39 semaphores, 47 mach_msg2_trap,
 *  50 thread_get_special_reply_port, 89 mach_timebase_info_trap,
 *  100 iokit_user_client_trap.
 *
 * mach_msg2_trap packs the message header into x2..x6 (see XNU
 * osfmk/ipc/mach_msg.c:mach_msg2_trap):
 *  x0 = data (message body / receive buffer)
 *  x1 = option64
 *  x2 = msgh_bits | (send_size << 32)
 *  x3 = msgh_remote_port | (msgh_local_port << 32)
 *  x4 = msgh_voucher_port | (msgh_id << 32)
 *  x5 = desc_count | (rcv_name << 32)
 *  x6 = rcv_size | (priority << 32)
 *  x7 = timeout
 *
 * MIG reply layout for task_get_special_port (id 3409 -> 3509), verified
 * against the real 27b2 libsystem_kernel.dylib:_task_get_special_port:
 *  +0x00 msgh_bits (COMPLEX)
 *  +0x04 msgh_size = 0x24
 *  +0x08 msgh_remote_port = reply port
 *  +0x0c msgh_local_port = 0
 *  +0x10 msgh_voucher_port = 0
 *  +0x14 msgh_id = 3509
 *  +0x18 msgh_body.msgh_descriptor_count = 1
 *  +0x1c pad
 *  +0x20 port_descriptor.name = returned port
 *  +0x24 disposition = MACH_MSG_TYPE_COPY_SEND (16)
 *  +0x25 type = MACH_MSG_PORT_DESCRIPTOR (0)
 *  +0x28 NDR_record
 *  +0x2c RetCode = 0
 */
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "ry_mach.h"

#define RY_MIG_TASK_GET_SPECIAL_PORT 3409u
#define RY_MACH_MSGH_BITS_COMPLEX    0x80000000u
#define RY_MACH_MSG_TYPE_COPY_SEND   16u
#define RY_MACH_RCV_INVALID_NAME     0x10004002u

static int put32(RyInterp *in, uint64_t va, uint32_t v) {
    if (!ry_ensure_page(in, va) || va + 4 > in->mem_size) return 0;
    memcpy(in->mem + va, &v, 4);
    return 1;
}
static int get32(RyInterp *in, uint64_t va, uint32_t *out) {
    if (!ry_ensure_page(in, va) || va + 4 > in->mem_size) return 0;
    memcpy(out, in->mem + va, 4);
    return 1;
}
static void put8(RyInterp *in, uint64_t va, uint8_t v) {
    if (!ry_ensure_page(in, va) || va + 1 > in->mem_size) return;
    in->mem[va] = v;
}

void ry_mach_init(RyMach *m, uint64_t vm_heap) {
    if (!m) return;
    memset(m, 0, sizeof(*m));
    m->next_port = 0x400u;
    m->vm_heap = vm_heap;
}

int ry_mach_register_service(RyMach *m, const char *name, uint32_t port) {
    if (!m || !name) return 0;
    for (uint32_t i = 0; i < m->service_count; i++) {
        if (strcmp(m->services[i], name) == 0) {
            m->service_ports[i] = port;
            return 1;
        }
    }
    if (m->service_count >= RY_MACH_MAX_SERVICES) return 0;
    uint32_t n = (uint32_t)strlen(name);
    if (n >= sizeof(m->services[0])) return 0;
    memcpy(m->services[m->service_count], name, (size_t)n + 1);
    m->service_ports[m->service_count] = port;
    m->service_count++;
    return 1;
}

uint32_t ry_mach_lookup_service(RyMach *m, const char *name) {
    if (!m || !name) return 0;
    for (uint32_t i = 0; i < m->service_count; i++)
        if (strcmp(m->services[i], name) == 0) return m->service_ports[i];
    return 0;
}

static uint32_t alloc_port(RyMach *m) {
    uint32_t p = m->next_port++;
    if (p < 0x400u) p = 0x400u;
    return p;
}

static void mig_reply(RyMach *m, RyInterp *in, uint64_t data,
                      uint32_t option, uint32_t rport, uint32_t lport,
                      uint32_t msgid, uint32_t rcv_size) {
    uint32_t req_which = 0;
    if (msgid == RY_MIG_TASK_GET_SPECIAL_PORT)
        get32(in, data + 28, &req_which);

    /* MACH_RCV_MSG requested: write a MIG reply into the receive buffer. */
    if ((option & 2u) && rcv_size >= 28) {
        uint32_t out_port = 0;
        uint32_t out_msgid = msgid + 100u;
        uint32_t msgh_size = 28;
        uint32_t msgh_bits = 0;

        if (msgid == RY_MIG_TASK_GET_SPECIAL_PORT && rcv_size >= 48) {
            /* TASK_KERNEL_PORT=1, TASK_HOST_PORT=2, TASK_NAME_PORT=3,
             * TASK_BOOTSTRAP_PORT=4 (launchd bootstrap server). */
            switch (req_which) {
            case 1:  out_port = RY_MACH_TASK_PORT;    break;
            case 2:  out_port = RY_MACH_HOST_PORT;    break;
            case 3:  out_port = RY_MACH_TASK_PORT;    break;
            case 4:  out_port = RY_MACH_BOOTSTRAP_PORT; break;
            default: out_port = 0;                    break;
            }
            msgh_bits = RY_MACH_MSGH_BITS_COMPLEX | RY_MACH_MSG_TYPE_COPY_SEND;
            msgh_size = 0x24;
            put32(in, data + 0x00, msgh_bits);
            put32(in, data + 0x04, msgh_size);
            put32(in, data + 0x08, rport);
            put32(in, data + 0x0c, 0);
            put32(in, data + 0x10, 0);
            put32(in, data + 0x14, out_msgid);
            put32(in, data + 0x18, 1);  /* msgh_descriptor_count */
            put32(in, data + 0x1c, 0);
            put32(in, data + 0x20, out_port);
            put8(in,  data + 0x24, RY_MACH_MSG_TYPE_COPY_SEND);
            put8(in,  data + 0x25, 0);  /* MACH_MSG_PORT_DESCRIPTOR */
            put32(in, data + 0x28, 0);  /* NDR_record */
            put32(in, data + 0x2c, 0);  /* KERN_SUCCESS */
        } else {
            put32(in, data + 0x00, msgh_bits);
            put32(in, data + 0x04, msgh_size);
            put32(in, data + 0x08, lport);
            put32(in, data + 0x0c, 0);
            put32(in, data + 0x10, 0);
            put32(in, data + 0x14, out_msgid);
            put32(in, data + 0x18, 0);  /* KERN_SUCCESS */
        }
    }
    m->msg_calls++;
    m->last_msgid = msgid;
}

int ry_mach_trap(RyMach *m, RyInterp *in, int64_t trap) {
    if (!m || !in || trap >= 0) return 0;
    uint64_t *x = in->cpu.x;
    m->traps++;
    m->last_trap = (uint32_t)(-trap);

    switch (trap) {
    case -89: { /* mach_timebase_info_trap */
        put32(in, x[0], 1);
        put32(in, x[0] + 4, 1);
        x[0] = 0;
        return 1;
    }
    case -27: x[0] = RY_MACH_THREAD_PORT; return 1;
    case -28: x[0] = RY_MACH_TASK_PORT;   return 1;
    case -29: x[0] = RY_MACH_HOST_PORT;   return 1;
    case -26:                            /* mach_reply_port */
    case -50: x[0] = alloc_port(m);       /* thread_get_special_reply_port */
        return 1;
    case -10: /* _kernelrpc_mach_vm_allocate_trap(task, &addr, size, flags) */
    case -15: { /* _kernelrpc_mach_vm_map_trap */
        uint64_t size = (x[2] + 4095ull) & ~4095ull;
        if (size == 0) size = 4096;
        put32(in, x[1], (uint32_t)(m->vm_heap & 0xffffffffu));
        put32(in, x[1] + 4, (uint32_t)(m->vm_heap >> 32));
        m->vm_heap += size;
        x[0] = 0;
        return 1;
    }
    case -12: /* mach_vm_deallocate */
    case -14: /* mach_vm_protect */
    case -11: /* mach_vm_purgable_control */
        x[0] = 0; return 1;
    case -16: /* mach_port_allocate(task, right, &port) */
    case -24: { /* mach_port_construct(task, options, attrs, &port) */
        uint32_t p = alloc_port(m);
        put32(in, (trap == -16) ? x[2] : x[3], p);
        x[0] = 0;
        return 1;
    }
    case -18: case -19: case -20: case -21: case -22: case -23: case -25:
        x[0] = 0; return 1;
    case -33: case -34: case -35: case -36: case -37: case -38: case -39:
        x[0] = 0; return 1; /* semaphore signal / wait */
    case -31: /* mach_msg_trap */
    case -32: { /* mach_msg_overwrite_trap */
        uint64_t msg = x[0];
        uint32_t bits = 0, size = 0, rport = 0, lport = 0, seq = 0, msgid = 0;
        if (get32(in, msg, &bits) && get32(in, msg + 4, &size) &&
            get32(in, msg + 8, &rport) && get32(in, msg + 12, &lport) &&
            get32(in, msg + 16, &seq) && get32(in, msg + 20, &msgid))
            mig_reply(m, in, msg, (uint32_t)x[1], rport, lport, msgid, size);
        x[0] = 0;
        return 1;
    }
    case -47: { /* mach_msg2_trap (arm64, packed header in x2..x6) */
        uint64_t data = x[0];
        uint32_t option = (uint32_t)x[1];
        uint32_t rport = (uint32_t)x[3];
        uint32_t lport = (uint32_t)(x[3] >> 32);
        uint32_t msgid = (uint32_t)(x[4] >> 32);
        uint32_t rcv_name = (uint32_t)(x[5] >> 32);
        uint32_t rcv_size = (uint32_t)x[6];
        if ((option & 2u) && rcv_name == 0 && !(option & 1u)) {
            x[0] = RY_MACH_RCV_INVALID_NAME;
            return 1;
        }
        mig_reply(m, in, data, option, rport, lport, msgid, rcv_size);
        x[0] = 0;
        return 1;
    }
    default:
        return 0;
    }
}
