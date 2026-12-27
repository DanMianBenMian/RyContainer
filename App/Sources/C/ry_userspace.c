/*
 * Guest userspace process manager for RyContainer v16.
 *
 * Runs two cooperative EL0 Mach-O processes on the single software CPU:
 *   proc 0 = ry_desktop (freestanding arm64 Mach-O, owns all desktop pixels)
 *   proc 1 = an imported IPA executable (loaded on demand by SVC_LAUNCH)
 *
 * The host does not draw a desktop: it only answers the small SVC surface
 * (fast rect fill, icon blit, touch queue, app launch, scheduler yield).
 * Every button, icon, label, Home key and hit test is guest AArch64 code.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include "ry_userspace.h"
#include "ry_userspace_abi.h"
#include "ry_init_blob.h"
#include "ry_desktop_blob.h"
#include "ry_framebuffer.h"
#include "ry_rootfs.h"
#include "ry_app_loader.h"
#include "ry_mach.h"

#define RY_QUANTUM 400000ull

typedef struct {
    uint32_t x, y, type, id;
} RyTouchEv;

typedef struct {
    RyCpu cpu;
    int loaded;
    int32_t app_index;
    RyDyldThunk *thunks;
    uint32_t thunk_count;
    int (*svc)(RyInterp *, uint32_t, void *);
} RyUsProc;

static RyInterp *g_in;
static uint8_t *g_ram;
static uint64_t g_ram_size;
static void (*g_uart)(char);
static int (*g_thunk_handler)(void *, RyInterp *, uint32_t);
static void *g_thunk_ctx;
static ry_us_symbol_resolver_fn g_resolver;
static void *g_resolver_ctx;
static ry_us_app_bytes_fn g_app_bytes;
static void *g_app_bytes_ctx;

static RyUsProc g_init;                   /* pid 1: /sbin/init (launchd) */
static RyUsProc g_desktop;                /* SpringBoard desktop */
static RyUsProc g_app;
static RyRootfs *g_rootfs;
static RyDyldThunk g_desktop_thunks[8];   /* guest Mach-Os make no dyld imports */
static RyDyldThunk *g_app_thunks;
static RyTouchEv g_q[64];
static int g_q_head, g_q_tail;
static int g_initialized;
static int g_init_done;
static int g_desktop_exited;
static int g_stop;
static uint64_t g_total_insns;
static RyUsAppDesc g_apps_cache[RY_US_MAX_APPS];
static uint32_t g_apps_count;

/* launchd bootstrap namespace: mirrors com.apple.SpringBoard.plist
 * MachServices with HideUntilCheckIn / ResetAtClose semantics. */
typedef struct {
    char name[64];
    uint64_t port;
    uint32_t flags;
    int published;
} RyBootService;
static RyBootService g_boot_svcs[RY_US_BOOTSTRAP_MAX];
static uint32_t g_boot_svc_count;
static uint64_t g_boot_next_port = 0x1000ull;

int ry_engine_app_svc_handler(RyInterp *in, uint32_t imm, void *ctx);
static int desktop_svc_handler(RyInterp *in, uint32_t imm, void *ctx);

static void log_line(const char *s) {
    if (!g_uart) return;
    for (; *s; s++) g_uart(*s);
    g_uart('\n');
}

static void emit_hex(const char *prefix, uint64_t v) {
    char buf[96];
    snprintf(buf, sizeof(buf), "%s0x%llx", prefix, (unsigned long long)v);
    log_line(buf);
}

static RyUsDesktopTable *guest_table(void) {
    return (RyUsDesktopTable *)(g_ram + RY_US_TABLE_VA);
}

static void set_active_app(uint32_t index) {
    guest_table()->active_app = index;
}

void ry_userspace_attach(RyInterp *in, uint8_t *ram, uint64_t ram_size) {
    g_in = in; g_ram = ram; g_ram_size = ram_size;
}

int ry_userspace_init(RyInterp *in, uint8_t *ram, uint64_t ram_size,
                      void (*uart)(char),
                      int (*thunk_handler)(void *, RyInterp *, uint32_t),
                      void *thunk_ctx,
                      ry_us_symbol_resolver_fn resolver, void *resolver_ctx,
                      ry_us_app_bytes_fn app_bytes, void *app_bytes_ctx) {
    if (!in || !ram || ram_size <= RY_US_ICON_BASE + RY_US_MAX_APPS * 16384u) return -1;
    g_in = in; g_ram = ram; g_ram_size = ram_size; g_uart = uart;
    g_thunk_handler = thunk_handler; g_thunk_ctx = thunk_ctx;
    g_resolver = resolver; g_resolver_ctx = resolver_ctx;
    g_app_bytes = app_bytes; g_app_bytes_ctx = app_bytes_ctx;
    g_q_head = g_q_tail = 0;
    memset(g_boot_svcs, 0, sizeof(g_boot_svcs));
    g_boot_svc_count = 0;
    g_boot_next_port = 0x1000ull;
    g_desktop_exited = 0;
    g_stop = 0;
    g_total_insns = 0;

    memset(&g_desktop, 0, sizeof(g_desktop));
    memset(&g_app, 0, sizeof(g_app));
    if (!g_app_thunks) g_app_thunks = (RyDyldThunk *)calloc(RY_THUNK_MAX, sizeof(RyDyldThunk));
    if (!g_app_thunks) return -2;

    RyAppLoad load;
    memset(&load, 0, sizeof(load));
    load.thunks = g_desktop_thunks;
    load.thunk_cap = 8;
    load.requested_stack_top = RY_US_DESKTOP_STACK;
    char diag[256] = {0};
    int rc = ry_app_load(g_ry_desktop_macho, RY_DESKTOP_MACHO_LEN,
                         g_ram, g_ram_size, RY_US_DESKTOP_BASE, &load,
                         diag, sizeof(diag));
    if (rc != 0) {
        log_line("userspace: desktop Mach-O load failed");
        log_line(diag);
        return rc;
    }
    g_desktop.loaded = 1;
    g_desktop.app_index = -1;
    g_desktop.thunks = NULL;
    g_desktop.thunk_count = 0;
    g_desktop.svc = desktop_svc_handler;
    memset(&g_desktop.cpu, 0, sizeof(g_desktop.cpu));
    g_desktop.cpu.pc = load.entry;
    g_desktop.cpu.sp = load.stack_top;
    g_desktop.cpu.el = 0;
    g_desktop.cpu.currentel = 0;

    /* pid 1: /sbin/init (launchd) -- mounts rootfs, writes system.log,
     * then execs the SpringBoard desktop process. */
    memset(&load, 0, sizeof(load));
    load.thunks = g_desktop_thunks;
    load.thunk_cap = 8;
    load.requested_stack_top = RY_US_INIT_STACK;
    rc = ry_app_load(g_ry_init_macho, RY_INIT_MACHO_LEN,
                     g_ram, g_ram_size, RY_US_INIT_BASE, &load,
                     diag, sizeof(diag));
    if (rc != 0) {
        log_line("userspace: /sbin/init Mach-O load failed");
        log_line(diag);
        return rc;
    }
    memset(&g_init, 0, sizeof(g_init));
    g_init.loaded = 1;
    g_init.app_index = -1;
    g_init.svc = desktop_svc_handler;
    g_init.cpu.pc = load.entry;
    g_init.cpu.sp = load.stack_top;
    g_init.cpu.el = 0;
    g_init.cpu.currentel = 0;
    g_init_done = 0;

    memset(guest_table(), 0, sizeof(*guest_table()));
    guest_table()->magic = RY_US_TABLE_MAGIC;
    guest_table()->count = 0;
    guest_table()->active_app = 0xFFFFFFFFu;

    g_initialized = 1;
    if (g_apps_count) ry_userspace_set_apps(g_apps_cache, g_apps_count);
    char buf[160];
    snprintf(buf, sizeof(buf), "userspace: desktop loaded entry=0x%llx sp=0x%llx (%u bytes)",
             (unsigned long long)load.entry, (unsigned long long)load.stack_top,
             (unsigned)RY_DESKTOP_MACHO_LEN);
    log_line(buf);
    return 0;
}

int ry_userspace_set_apps(const RyUsAppDesc *apps, uint32_t count) {
    if (!g_ram) return -1;
    if (count > RY_US_MAX_APPS) count = RY_US_MAX_APPS;
    g_apps_count = count;
    if (apps && count && apps != g_apps_cache)
        memcpy(g_apps_cache, apps, count * sizeof(RyUsAppDesc));
    else g_apps_count = 0;
    if (!g_initialized) return 0;
    RyUsDesktopTable *t = guest_table();
    uint32_t active = t->active_app;
    memset(t, 0, sizeof(*t));
    t->magic = RY_US_TABLE_MAGIC;
    t->count = count;
    t->active_app = active;
    for (uint32_t i = 0; i < count; i++) {
        if (apps[i].name[0]) {
            size_t n = 0;
            while (n < 47 && apps[i].name[n]) n++;
            memcpy(t->apps[i].name, apps[i].name, n);
            t->apps[i].name[n] = 0;
        }
        t->apps[i].color = apps[i].color;
        t->apps[i].id = apps[i].id;
        t->apps[i].flags = 1;
        if (apps[i].icon_rgba) {
            uint8_t *dst = g_ram + RY_US_ICON_BASE + (uint64_t)i * RY_US_ICON_SIZE * RY_US_ICON_SIZE * 4u;
            memcpy(dst, apps[i].icon_rgba, RY_US_ICON_SIZE * RY_US_ICON_SIZE * 4u);
            t->apps[i].icon = 1;
        }
    }
    return 0;
}

/* Register one imported IPA into the guest SpringBoard icon grid.
 * Called from Swift before boot; cached until ry_userspace_init() builds the
 * guest metadata table. `icon_rgba` must be 64*64*4 RGBA8888 or NULL. */
int ry_userspace_set_app_slot(uint32_t index, const char *name, uint32_t color,
                              uint32_t id, const uint8_t *icon_rgba) {
    if (!g_ram || index >= RY_US_MAX_APPS) return -1;
    if (index >= g_apps_count) {
        memset(&g_apps_cache[g_apps_count], 0, sizeof(RyUsAppDesc));
        g_apps_count = index + 1;
    }
    RyUsAppDesc *d = &g_apps_cache[index];
    memset(d->name, 0, sizeof(d->name));
    if (name) {
        size_t n = 0;
        while (n < sizeof(d->name) - 1 && name[n]) n++;
        memcpy(d->name, name, n);
    }
    d->color = color;
    d->id = id;
    d->icon_rgba = icon_rgba;
    return ry_userspace_set_apps(g_apps_cache, g_apps_count);
}

void ry_userspace_touch(uint32_t x, uint32_t y, uint32_t type, uint32_t id) {
    int next = (g_q_tail + 1) & 63;
    if (next == g_q_head) return;
    g_q[g_q_tail].x = x;
    g_q[g_q_tail].y = y;
    g_q[g_q_tail].type = type;
    g_q[g_q_tail].id = id;
    g_q_tail = next;
}

static void switch_to(RyUsProc *p) {
    RyInterp *in = g_in;
    in->cpu = p->cpu;
    in->pac_strip = 1;
    in->cpu.el = 0;
    in->cpu.currentel = 0;
    in->thunk_base = p->thunks ? RY_THUNK_BASE : 0;
    in->thunk_count = p->thunks ? p->thunk_count : 0;
    in->thunk_handler = p->thunks ? g_thunk_handler : NULL;
    in->thunk_ctx = p->thunks ? g_thunk_ctx : NULL;
    in->svc_handler = p->svc ? p->svc : (p == &g_desktop ? NULL : ry_engine_app_svc_handler);
    in->svc_ctx = NULL;
    in->uart_byte = g_uart;
}

static void fb_blit(int x, int y, int w, int h, uint64_t src_va) {
    uint8_t *fb = (uint8_t *)ry_fb_pixels();
    if (!fb || w <= 0 || h <= 0 || !src_va) return;
    ry_fb_mark_guest();
    if (x < 0 || y < 0 || x + w > (int)RY_FB_WIDTH || y + h > (int)RY_FB_HEIGHT) return;
    uint64_t bytes = (uint64_t)w * (uint64_t)h * 4u;
    if (src_va + bytes > g_in->mem_size) return;
    if (!ry_ensure_page(g_in, src_va) || !ry_ensure_page(g_in, src_va + bytes - 1)) return;
    const uint8_t *src = g_ram + src_va;
    for (int yy = 0; yy < h; yy++) {
        uint8_t *dst = fb + (((y + yy) * RY_FB_WIDTH) + x) * 4;
        memcpy(dst, src + (uint64_t)yy * w * 4u, (size_t)w * 4u);
    }
}

void ry_userspace_attach_vfs(RyRootfs *rootfs) { g_rootfs = rootfs; }

static int guest_range_ok(RyInterp *in, uint64_t va, uint64_t len) {
    if (!len || va + len < va || va + len > in->mem_size) return 0;
    for (uint64_t off = 0; off < len; off += 4096)
        if (!ry_ensure_page(in, va + off)) return 0;
    return ry_ensure_page(in, va + len - 1);
}

static int guest_path(RyInterp *in, uint64_t va, uint64_t len,
                      char *out, uint32_t cap) {
    if (!len || len >= cap || !guest_range_ok(in, va, len)) return -1;
    memcpy(out, g_ram + va, (size_t)len);
    out[len] = 0;
    return 0;
}

int ry_userspace_vfs_svc(RyInterp *in, uint64_t call) {
    if (!g_rootfs || !g_rootfs->mounted) return 0;
    RyCpu *c = &in->cpu;
    char p[RY_ROOTFS_MAX_PATH];
    switch (call) {
    case RY_US_SVC_OPEN: {
        if (guest_path(in, c->x[0], c->x[1], p, sizeof(p))) { c->x[0] = (uint64_t)-1; return 1; }
        int fd = ry_rootfs_open(g_rootfs, p, (uint32_t)c->x[2], NULL);
        c->x[0] = fd < 0 ? (uint64_t)-1 : (uint64_t)fd;
        return 1;
    }
    case RY_US_SVC_CLOSE:
        c->x[0] = ry_rootfs_close(g_rootfs, (int)c->x[0]) < 0 ? (uint64_t)-1 : 0;
        return 1;
    case RY_US_SVC_READ: {
        uint64_t va = c->x[1], len = c->x[2];
        if (len > (1u << 20) || !guest_range_ok(in, va, len)) { c->x[0] = (uint64_t)-1; return 1; }
        int64_t n = ry_rootfs_read(g_rootfs, (int)c->x[0], g_ram + va, len);
        c->x[0] = n < 0 ? (uint64_t)-1 : (uint64_t)n;
        return 1;
    }
    case RY_US_SVC_FWRITE: {
        uint64_t va = c->x[1], len = c->x[2];
        if (len > (1u << 20) || !guest_range_ok(in, va, len)) { c->x[0] = (uint64_t)-1; return 1; }
        int64_t n = ry_rootfs_write(g_rootfs, (int)c->x[0], g_ram + va, len);
        c->x[0] = n < 0 ? (uint64_t)-1 : (uint64_t)n;
        return 1;
    }
    case RY_US_SVC_STAT: {
        RyUsStat *s = NULL;
        if (guest_path(in, c->x[0], c->x[1], p, sizeof(p))) { c->x[0] = (uint64_t)-1; return 1; }
        RyVfsStat st;
        int rc = ry_rootfs_stat(g_rootfs, p, &st);
        if (rc == 0 && guest_range_ok(in, c->x[2], sizeof(*s))) {
            s = (RyUsStat *)(g_ram + c->x[2]);
            s->size = st.size;
            s->mtime = st.mtime;
            s->is_dir = st.is_dir;
            s->mode = st.is_dir ? 040755u : 0100644u;
        }
        c->x[0] = (rc != 0 || !s) ? (uint64_t)-1 : 0;
        return 1;
    }
    case RY_US_SVC_MKDIR:
        if (guest_path(in, c->x[0], c->x[1], p, sizeof(p))) { c->x[0] = (uint64_t)-1; return 1; }
        c->x[0] = ry_rootfs_mkdir(g_rootfs, p) < 0 ? (uint64_t)-1 : 0;
        return 1;
    case RY_US_SVC_UNLINK:
        if (guest_path(in, c->x[0], c->x[1], p, sizeof(p))) { c->x[0] = (uint64_t)-1; return 1; }
        c->x[0] = ry_rootfs_unlink(g_rootfs, p) < 0 ? (uint64_t)-1 : 0;
        return 1;
    case RY_US_SVC_CHDIR:
        if (guest_path(in, c->x[0], c->x[1], p, sizeof(p))) { c->x[0] = (uint64_t)-1; return 1; }
        c->x[0] = ry_rootfs_chdir(g_rootfs, p) < 0 ? (uint64_t)-1 : 0;
        return 1;
    case RY_US_SVC_LIST: {
        if (guest_path(in, c->x[0], c->x[1], p, sizeof(p))) { c->x[0] = (uint64_t)-1; return 1; }
        uint64_t outva = c->x[2];
        uint32_t cap = (uint32_t)c->x[3];
        if (cap > 64) cap = 64;
        if (!cap || !guest_range_ok(in, outva, (uint64_t)cap * sizeof(RyUsDirent))) {
            c->x[0] = (uint64_t)-1; return 1;
        }
        RyVfsEntry entries[64];
        int n = ry_rootfs_list(g_rootfs, p, entries, cap);
        if (n <= 0) { c->x[0] = n < 0 ? (uint64_t)-1 : 0; return 1; }
        for (int i = 0; i < n; i++) {
            RyUsDirent *d = (RyUsDirent *)(g_ram + outva + (uint64_t)i * sizeof(RyUsDirent));
            memset(d, 0, sizeof(*d));
            memcpy(d->name, entries[i].name, sizeof(d->name));
            d->is_dir = entries[i].is_dir;
            d->size = entries[i].size;
        }
        c->x[0] = (uint64_t)n;
        return 1;
    }
    case RY_US_SVC_GETCWD:
    case RY_US_SVC_MOUNTINFO:
    case RY_US_SVC_DEVICE: {
        char buf[512];
        int n;
        if (call == RY_US_SVC_GETCWD)
            n = ry_rootfs_getcwd(g_rootfs, buf, sizeof(buf));
        else if (call == RY_US_SVC_MOUNTINFO)
            n = ry_rootfs_mountinfo(g_rootfs, buf, sizeof(buf));
        else {
            static const char id[] =
                "iPad10|iPad13,19|J272AP|A14|T8101|iPadOS 27.0 beta 2 (24A5370h)";
            n = (int)strlen(id);
            memcpy(buf, id, (size_t)n + 1);
        }
        uint64_t va = c->x[0], cap = c->x[1];
        if (n > 0 && cap > 0 && guest_range_ok(in, va, (uint64_t)n)) {
            uint64_t take = (uint64_t)n < cap ? (uint64_t)n : cap;
            memcpy(g_ram + va, buf, (size_t)take);
            c->x[0] = take;
        } else c->x[0] = (uint64_t)-1;
        return 1;
    }
    default:
        return 0;
    }
}

/* launchd bootstrap namespace: CHECK_IN / LOOK_UP / PUBLISH (checkInPorts).
 * HideUntilCheckIn services are registered at boot but only become visible
 * after SpringBoard's checkInPorts makes them available, matching Apple's
 * com.apple.SpringBoard.plist semantics. */
static RyBootService *boot_find(const char *name, uint32_t len) {
    for (uint32_t i = 0; i < g_boot_svc_count; i++) {
        uint32_t n = (uint32_t)strlen(g_boot_svcs[i].name);
        if (n == len && memcmp(g_boot_svcs[i].name, name, len) == 0)
            return &g_boot_svcs[i];
    }
    return NULL;
}

int ry_userspace_app_input(uint64_t *encoded, uint64_t *id_out) {
    if (g_q_head == g_q_tail) return 0;
    RyTouchEv *e = &g_q[g_q_head];
    g_q_head = (g_q_head + 1) & 63;
    if (encoded) *encoded = ((uint64_t)e->type << 32) | ((uint64_t)e->x << 16) | e->y;
    if (id_out) *id_out = e->id;
    return 1;
}

void ry_userspace_app_push(uint64_t encoded, uint64_t id) {
    int next = (g_q_tail + 1) & 63;
    if (next == g_q_head) return;
    g_q[g_q_tail].type = (uint32_t)(encoded >> 32);
    g_q[g_q_tail].x = (uint32_t)((encoded >> 16) & 0xffffu);
    g_q[g_q_tail].y = (uint32_t)(encoded & 0xffffu);
    g_q[g_q_tail].id = (uint32_t)id;
    g_q_tail = next;
}

int ry_userspace_bootstrap_svc(RyInterp *in) {
    RyCpu *c = &in->cpu;
    uint64_t op = c->x[0];
    uint64_t ptr = c->x[1], len = c->x[2];
    if (op == RY_BOOTSTRAP_PUBLISH) {
        uint32_t n = 0;
        for (uint32_t i = 0; i < g_boot_svc_count; i++) {
            if (!g_boot_svcs[i].published) { g_boot_svcs[i].published = 1; n++; }
        }
        c->x[0] = n;
        return 1;
    }
    if (len == 0 || len > 63 || ptr + len > in->mem_size) {
        c->x[0] = (uint64_t)-1;
        return 1;
    }
    char name[64];
    memcpy(name, in->mem + ptr, (size_t)len);
    name[len] = 0;
    RyBootService *s = boot_find(name, len);
    if (op == RY_BOOTSTRAP_CHECK_IN) {
        if (!s) {
            if (g_boot_svc_count >= RY_US_BOOTSTRAP_MAX) { c->x[0] = (uint64_t)-1; return 1; }
            s = &g_boot_svcs[g_boot_svc_count++];
            memset(s, 0, sizeof(*s));
            memcpy(s->name, name, (size_t)len + 1);
            s->port = g_boot_next_port++;
            s->flags = (uint32_t)c->x[3];
            s->published = !(s->flags & RY_BOOT_HIDE_UNTIL_CHECK_IN);
        }
        c->x[0] = s->port;
        return 1;
    }
    if (op == RY_BOOTSTRAP_LOOK_UP) {
        c->x[0] = (s && s->published) ? s->port : (uint64_t)-1;
        return 1;
    }
    return 0;
}

static int desktop_svc_handler(RyInterp *in, uint32_t imm, void *ctx) {
    (void)imm; (void)ctx;
    RyCpu *c = &in->cpu;
    uint64_t call = c->x[16];
    if (ry_userspace_vfs_svc(in, call)) return 0;
    if (call == RY_US_SVC_BOOTSTRAP) {
        ry_userspace_bootstrap_svc(in);
        return 0;
    }
    if (call == RY_US_SVC_APP_INPUT) {
        ry_userspace_app_push(c->x[0], c->x[1]);
        return 0;
    }
    if (call == RY_US_SVC_EXEC) {
        /* pid 1 launches the SpringBoard desktop process. */
        uint32_t slot = (uint32_t)c->x[0];
        if (slot == 0 && g_desktop.loaded) {
            g_init_done = 1;
            c->x[0] = 0;
            char buf[128];
            snprintf(buf, sizeof(buf), "launchd: exec /System/Library/CoreServices/SpringBoard.app/SpringBoard");
            log_line(buf);
            return 0;
        }
        c->x[0] = (uint64_t)-1;
        return 0;
    }
    if (call == RY_US_SVC_EXIT) {
        g_desktop_exited = 1;
        g_stop = 1;
        in->halted = 1;
        return RY_ERR_HALT;
    }
    if (call == RY_US_SVC_FB_RECT) {
        ry_fb_rect((int)c->x[0], (int)c->x[1], (int)c->x[2], (int)c->x[3], (uint32_t)c->x[4]);
        return 0;
    }
    if (call == RY_US_SVC_FB_BLIT) {
        fb_blit((int)c->x[0], (int)c->x[1], (int)c->x[2], (int)c->x[3], c->x[4]);
        return 0;
    }
    if (call == RY_US_SVC_INPUT) {
        if (g_q_head == g_q_tail) { c->x[0] = 0; return 0; }
        RyTouchEv *e = &g_q[g_q_head];
        g_q_head = (g_q_head + 1) & 63;
        c->x[0] = ((uint64_t)e->type << 32) | ((uint64_t)e->x << 16) | e->y;
        c->x[1] = e->id;
        return 0;
    }
    if (call == RY_US_SVC_LAUNCH) {
        uint32_t idx = (uint32_t)c->x[0];
        c->x[0] = (uint64_t)(int64_t)-1;
        if (idx >= guest_table()->count || !g_app_bytes) return 0;
        uint64_t len = 0;
        const uint8_t *ipa = g_app_bytes(idx, &len, g_app_bytes_ctx);
        if (!ipa || len == 0) return 0;
        memset(&g_app, 0, sizeof(g_app));
        memset(g_app_thunks, 0, sizeof(RyDyldThunk) * RY_THUNK_MAX);
        RyAppLoad load;
        memset(&load, 0, sizeof(load));
        load.thunks = g_app_thunks;
        load.thunk_cap = RY_THUNK_MAX;
        load.requested_stack_top = RY_US_APP_STACK;
        if (g_resolver) {
            load.symbol_resolver = g_resolver;
            load.symbol_resolver_ctx = g_resolver_ctx;
        }
        char exec[128] = {0}, diag[256] = {0};
        int rc = ry_app_load_ipa(ipa, len, g_ram, g_ram_size, RY_US_APP_BASE,
                                 &load, exec, sizeof(exec), diag, sizeof(diag));
        if (rc != 0) {
            log_line("userspace: app load failed");
            log_line(diag);
            return 0;
        }
        g_app.loaded = 1;
        /* BackBoard-style scene attach: give the foreground app a clean
         * surface to composite onto; the desktop stops repainting it. */
        ry_fb_guest_fill(0xff0b1424u);
        g_app.app_index = (int32_t)idx;
        g_app.thunks = g_app_thunks;
        g_app.thunk_count = load.thunk_count;
        g_app.svc = ry_engine_app_svc_handler;
        memset(&g_app.cpu, 0, sizeof(g_app.cpu));
        g_app.cpu.pc = load.entry;
        g_app.cpu.sp = load.stack_top;
        g_app.cpu.el = 0;
        g_app.cpu.currentel = 0;
        set_active_app(idx);
        char buf[160];
        snprintf(buf, sizeof(buf), "userspace: launched %s idx=%u entry=0x%llx thunks=%u",
                 exec, idx, (unsigned long long)load.entry, (unsigned)load.thunk_count);
        log_line(buf);
        c->x[0] = 0;
        return 0;
    }
    if (call == RY_US_SVC_HOME) {
        uint64_t action = c->x[0];
        if (action == 0 || action == 1) {          /* minimize / kill app */
            log_line(action == 1 ? "userspace: kill task" : "userspace: minimize task");
            memset(&g_app, 0, sizeof(g_app));
            set_active_app(0xFFFFFFFFu);
        } else if (action == 2) {                  /* stop kernel */
            log_line("userspace: home long press -> stop kernel");
            in->stop_requested = 1;
            g_stop = 1;
        } else if (action == 3) {                  /* return to host shell */
            log_line("userspace: home -> host shell");
            g_desktop_exited = 1;
            g_stop = 1;
        }
        c->x[0] = 0;
        return action == 2 ? RY_ERR_STOPPED : 0;
    }
    if (call == RY_US_SVC_YIELD) return RY_ERR_YIELD;
    if (call == RY_US_SVC_TIME) {
        c->x[0] = g_total_insns / 10000ull;
        return 0;
    }
    if (call == RY_US_SVC_WRITE) {
        uint64_t ptr = c->x[0], len = c->x[1];
        if (len > 4096) len = 4096;
        if (ptr + len <= in->mem_size) {
            if (g_uart)         for (uint64_t i = 0; i < len; i++) g_uart(in->mem[ptr + i]);
            c->x[0] = len;
        } else c->x[0] = (uint64_t)-1;
        return 0;
    }
    emit_hex("userspace: unknown desktop SVC ", call);
    return RY_ERR_SVC;
}

/* ry_interp_run() takes an ABSOLUTE instruction cap (in->insns < max_insns),
 * so each scheduler slice must pass current+quantum rather than the quantum. */
static uint64_t interp_budget(RyInterp *in) {
    uint64_t cap = in->insns + RY_QUANTUM;
    return cap < in->insns ? ~0ull : cap;
}

int ry_userspace_run(uint64_t max_insns) {
    if (!g_initialized || !g_in) return -1;
    g_stop = 0;
    g_in->stop_requested = 0;
    g_total_insns = 0;
    log_line("userspace: desktop event loop running");

    while (!g_stop && !g_in->stop_requested &&
           (max_insns == 0 || g_total_insns < max_insns)) {
        if (!g_init_done && g_init.loaded) {
            uint64_t before = g_in->insns;
            switch_to(&g_init);
            int rc = ry_interp_run(g_in, 0, interp_budget(g_in));
            g_init.cpu = g_in->cpu;
            g_total_insns += g_in->insns - before;
            if (rc != RY_ERR_YIELD && rc != RY_ERR_LIMIT) {
                char buf[160];
                snprintf(buf, sizeof(buf), "launchd: init stopped rc=%d pc=0x%llx",
                         rc, (unsigned long long)g_in->cpu.pc);
                log_line(buf);
                g_init_done = 1;
            }
            if (g_stop || g_in->stop_requested) break;
        }
        if (g_app.loaded) {
            uint64_t before = g_in->insns;
            switch_to(&g_app);
            int rc = ry_interp_run(g_in, 0, interp_budget(g_in));
            g_app.cpu = g_in->cpu;
            g_total_insns += g_in->insns - before;
            if (rc != RY_ERR_YIELD && rc != RY_ERR_LIMIT) {
                char buf[160];
                snprintf(buf, sizeof(buf), "userspace: app exited/faulted rc=%d pc=0x%llx",
                         rc, (unsigned long long)g_in->cpu.pc);
                log_line(buf);
                memset(&g_app, 0, sizeof(g_app));
                set_active_app(0xFFFFFFFFu);
            }
            if (g_stop || g_in->stop_requested) break;
        }
        uint64_t before = g_in->insns;
        switch_to(&g_desktop);
        int rc = ry_interp_run(g_in, 0, interp_budget(g_in));
        g_desktop.cpu = g_in->cpu;
        g_total_insns += g_in->insns - before;
        if (rc != RY_ERR_YIELD && rc != RY_ERR_LIMIT) {
            char buf[160];
            snprintf(buf, sizeof(buf), "userspace: desktop stopped rc=%d pc=0x%llx",
                     rc, (unsigned long long)g_in->cpu.pc);
            log_line(buf);
            if (rc == RY_ERR_UNSUPPORTED)
                emit_hex("userspace: unsupported insn ", g_in->unsupported_insn);
            break;
        }
    }
    return 0;
}

int ry_userspace_active(void) { return g_initialized && !g_desktop_exited; }
int ry_userspace_desktop_exited(void) { return g_desktop_exited; }
uint32_t ry_userspace_active_app(void) { return g_app.loaded ? (uint32_t)g_app.app_index : 0xFFFFFFFFu; }
void ry_userspace_request_stop(void) { g_stop = 1; if (g_in) g_in->stop_requested = 1; }
uint64_t ry_userspace_insns(void) { return g_total_insns; }

void ry_userspace_shutdown(void) {
    g_initialized = 0;
    g_stop = 1;
    g_q_head = g_q_tail = 0;
    memset(g_boot_svcs, 0, sizeof(g_boot_svcs));
    g_boot_svc_count = 0;
    memset(&g_init, 0, sizeof(g_init));
    memset(&g_desktop, 0, sizeof(g_desktop));
    memset(&g_app, 0, sizeof(g_app));
    g_init_done = 0;
    g_rootfs = NULL;
    free(g_app_thunks);
    g_app_thunks = NULL;
}
