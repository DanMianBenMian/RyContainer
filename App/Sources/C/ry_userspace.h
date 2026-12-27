#ifndef RY_USERSPACE_H
#define RY_USERSPACE_H

#include <stdint.h>
#include "ry_interp.h"
#include "ry_app_loader.h"
#include "ry_userspace_abi.h"
#include "ry_rootfs.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char name[48];
    uint32_t color;              /* 0xRRGGBBAA */
    uint32_t id;
    const uint8_t *icon_rgba;    /* 64*64*4 RGBA, or NULL */
} RyUsAppDesc;

/* Host supplies the IPA bytes for an app index when the guest desktop calls
 * RY_US_SVC_LAUNCH.  The returned pointer must remain valid until the launch
 * finishes (GuestData keeps the Source.ipa path; the caller can load it). */
typedef const uint8_t *(*ry_us_app_bytes_fn)(uint32_t index, uint64_t *len_out,
                                             void *ctx);

typedef uint64_t (*ry_us_symbol_resolver_fn)(void *ctx, const char *name,
                                             const char *dylib, int32_t addend);

void ry_userspace_attach(RyInterp *in, uint8_t *ram, uint64_t ram_size);
void ry_userspace_attach_vfs(RyRootfs *rootfs);
/* Returns 1 if `call` was a rootfs syscall (and wrote the guest return), 0 otherwise. */
int  ry_userspace_vfs_svc(RyInterp *in, uint64_t call);
/* Returns 1 if `call` was a launchd bootstrap syscall, 0 otherwise. */
int  ry_userspace_bootstrap_svc(RyInterp *in);
/* Pop one queued GSEvent-equivalent touch for a foreground third-party app. */
int  ry_userspace_app_input(uint64_t *encoded, uint64_t *id_out);
void ry_userspace_app_push(uint64_t encoded, uint64_t id);
int  ry_userspace_init(RyInterp *in, uint8_t *ram, uint64_t ram_size,
                       void (*uart)(char),
                       int (*thunk_handler)(void *, RyInterp *, uint32_t),
                       void *thunk_ctx,
                       ry_us_symbol_resolver_fn resolver, void *resolver_ctx,
                       ry_us_app_bytes_fn app_bytes, void *app_bytes_ctx);

int  ry_userspace_set_apps(const RyUsAppDesc *apps, uint32_t count);
int  ry_userspace_set_app_slot(uint32_t index, const char *name, uint32_t color,
                               uint32_t id, const uint8_t *icon_rgba);
void ry_userspace_touch(uint32_t x, uint32_t y, uint32_t type, uint32_t id);
int  ry_userspace_run(uint64_t max_insns);
int  ry_userspace_active(void);
int  ry_userspace_desktop_exited(void);
uint32_t ry_userspace_active_app(void);
void ry_userspace_request_stop(void);
void ry_userspace_shutdown(void);
uint64_t ry_userspace_insns(void);

#ifdef __cplusplus
}
#endif
#endif
