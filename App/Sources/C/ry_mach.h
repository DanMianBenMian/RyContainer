/*
 * Minimal XNU Mach trap layer for the RyContainer arm64 interpreter.
 *
 * Trap numbers follow Apple XNU osfmk/kern/syscall_sw.c mach_trap_table
 * (arm64: x16 < 0 selects a Mach trap, x16 >= 0 a BSD syscall).
 *
 * This is the kernel boundary an arm64e guest (real SpringBoard, real IPA or
 * our guest launcher) crosses via `svc #0x80`.  It provides Mach ports,
 * vm_allocate/vm_map, mach_msg and the bootstrap service lookup needed by
 * launchd / BackBoardServices / libdispatch bring-up.
 */
#ifndef RY_MACH_H
#define RY_MACH_H

#include <stdint.h>
#include "ry_interp.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RY_MACH_BOOTSTRAP_PORT 0x100u
#define RY_MACH_TASK_PORT      0x101u
#define RY_MACH_THREAD_PORT    0x102u
#define RY_MACH_HOST_PORT      0x103u
#define RY_MACH_MAX_SERVICES   48u

typedef struct {
    uint32_t next_port;
    uint64_t vm_heap;
    uint64_t traps;
    uint64_t msg_calls;
    uint32_t last_msgid;
    uint32_t last_trap;
    char services[RY_MACH_MAX_SERVICES][64];
    uint32_t service_ports[RY_MACH_MAX_SERVICES];
    uint32_t service_count;
} RyMach;

void ry_mach_init(RyMach *m, uint64_t vm_heap);
int  ry_mach_register_service(RyMach *m, const char *name, uint32_t port);
uint32_t ry_mach_lookup_service(RyMach *m, const char *name);
/* Returns 1 if the trap was handled (guest x0 set), 0 if unsupported. */
int  ry_mach_trap(RyMach *m, RyInterp *in, int64_t trap);

#ifdef __cplusplus
}
#endif
#endif
