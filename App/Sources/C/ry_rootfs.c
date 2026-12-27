/*
 * RyContainer complete guest OS root filesystem.
 *
 * Guest "/" is the host app's Documents/rootfs. All guest paths are fully
 * canonicalised and confined here; the host backend never sees ".." or an
 * absolute path. /dev and /proc are synthetic devfs/procfs served in C.
 */
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>

#include "ry_rootfs.h"
#include "ry_framebuffer.h"

static int fs_char(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '/' || c == '_' || c == '-' ||
           c == '.' || c == ' ';
}

typedef struct { const char *from; const char *to; } RyVirtLink;
static const RyVirtLink g_links[] = {
    { "/var", "/private/var" },
    { "/tmp", "/private/tmp" },
    { "/etc", "/private/etc" },
};
#define LINK_COUNT ((uint32_t)(sizeof(g_links) / sizeof(g_links[0])))

static const RyRootfsMount g_mounts[RY_ROOTFS_MOUNT_COUNT] = {
    { "/",                                  "apfs",   "Documents/rootfs", 0 },
    { "/dev",                               "devfs",  "virtual",          1 },
    { "/proc",                              "procfs", "virtual",          1 },
    { "/System/Library/Caches/com.apple.dyld", "dsc", "dyld_shared_cache_arm64e", 1 },
};

static const char *const g_dirs[] = {
    "/private",
    "/private/etc",
    "/private/var",
    "/private/var/mobile",
    "/private/var/root",
    "/private/var/log",
    "/private/var/db",
    "/private/var/run",
    "/private/var/tmp",
    "/private/var/mnt",
    "/private/tmp",
    "/private/mnt",
    "/private/var/mobile/Documents",
    "/private/var/mobile/Library",
    "/private/var/mobile/Library/Preferences",
    "/private/var/mobile/Library/Logs",
    "/private/var/mobile/Containers",
    "/private/var/mobile/Containers/Data",
    "/private/var/mobile/Containers/Data/Application",
    "/private/var/mobile/Containers/Bundle",
    "/private/var/mobile/Containers/Bundle/Application",
    "/System",
    "/System/Library",
    "/System/Library/Frameworks",
    "/System/Library/PrivateFrameworks",
    "/System/Library/CoreServices",
    "/System/Library/Extensions",
    "/System/Library/Preferences",
    "/System/Library/Caches",
    "/System/Library/Caches/com.apple.dyld",
    "/System/Library/LaunchDaemons",
    "/System/Library/LaunchAgents",
    "/usr",
    "/usr/bin",
    "/usr/sbin",
    "/usr/lib",
    "/usr/libexec",
    "/usr/include",
    "/usr/share",
    "/usr/local",
    "/bin",
    "/sbin",
    "/Library",
    "/Library/Preferences",
    "/Library/LaunchDaemons",
    "/Applications",
    "/Developer",
    "/dev",
    "/proc",
    "/mnt",
    "/boot",
    "/opt",
};
#define DIR_COUNT ((uint32_t)(sizeof(g_dirs) / sizeof(g_dirs[0])))

typedef struct { const char *path; const char *body; } RyInitFile;
static const RyInitFile g_files[] = {
    { "/private/etc/os-release",
      "NAME=\"RyOS\"\nVERSION=\"27.0.0 beta 2 (24A5370h)\"\n"
      "ID=ryos\nBUILD_ID=24A5370h\nPRETTY_NAME=\"RyOS 27.0 beta 2\"\n"
      "ROOTFS=Documents/rootfs\nARCH=arm64e\n" },
    { "/private/etc/hosts", "127.0.0.1 localhost\n::1 localhost\n" },
    { "/private/etc/passwd", "root:x:0:0:System Administrator:/var/root:/bin/sh\nmobile:x:501:501:Mobile User:/var/mobile:/bin/sh\n" },
    { "/private/etc/group", "root:x:0:\nwheel:x:0:root\nmobile:x:501:\n" },
    { "/private/etc/rc.conf", "hostname=ryos-ipad10\nrootfs=Documents/rootfs\n" },
    { "/private/etc/motd", "RyOS 27.0 beta 2 (24A5370h) -- root backed by App Documents/rootfs\n" },
    /* Shape of Apple's /System/Library/LaunchDaemons/com.apple.SpringBoard.plist:
     * KeepAlive job run as mobile, publishing MachServices whose
     * HideUntilCheckIn entries are only exposed after SpringBoard's
     * checkInPorts.  These names are the real SpringBoard/bootstrap ports. */
    { "/System/Library/LaunchDaemons/com.apple.SpringBoard.plist",
      "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
      "<plist version=\"1.0\"><dict>\n"
      "<key>Label</key><string>com.apple.SpringBoard</string>\n"
      "<key>UserName</key><string>mobile</string>\n"
      "<key>KeepAlive</key><true/>\n"
      "<key>ThrottleInterval</key><integer>5</integer>\n"
      "<key>ProgramArguments</key><array>\n"
      "<string>/System/Library/CoreServices/SpringBoard.app/SpringBoard</string>\n"
      "</array>\n"
      "<key>MachServices</key><dict>\n"
      "<key>PurpleSystemEventPort</key><dict><key>ResetAtClose</key><true/></dict>\n"
      "<key>com.apple.CARenderServer</key><dict><key>ResetAtClose</key><true/></dict>\n"
      "<key>com.apple.SBUserNotification</key><true/>\n"
      "<key>com.apple.UIKit.statusbarserver</key><true/>\n"
      "<key>com.apple.iohideventsystem</key><dict><key>ResetAtClose</key><true/></dict>\n"
      "<key>com.apple.springboard</key><dict><key>ResetAtClose</key><true/></dict>\n"
      "<key>com.apple.springboard.services</key><dict><key>ResetAtClose</key><true/></dict>\n"
      "<key>com.apple.springboard.appstatechanged</key><dict><key>HideUntilCheckIn</key><true/></dict>\n"
      "<key>com.apple.springboard.processassertionservices</key>"
      "<dict><key>HideUntilCheckIn</key><true/><key>ResetAtClose</key><true/></dict>\n"
      "<key>com.apple.springboard.processinvalidation</key>"
      "<dict><key>HideUntilCheckIn</key><true/></dict>\n"
      "<key>com.apple.backboard.display.services</key><true/>\n"
      "<key>com.apple.backboard.hid-services.xpc</key><true/>\n"
      "</dict></dict></plist>\n" },
};
#define FILE_COUNT ((uint32_t)(sizeof(g_files) / sizeof(g_files[0])))

static char g_last_error[160] = "";
const char *ry_rootfs_last_error(void) { return g_last_error; }

static const char *const g_dev_names[] = {
    "null", "zero", "urandom", "tty", "fb0"
};
static const char *const g_proc_names[] = {
    "version", "mounts", "uptime", "cpuinfo", "cmdline"
};

void ry_rootfs_init(RyRootfs *r, const RyVfsHost *host, const char *root) {
    memset(r, 0, sizeof(*r));
    ry_vfs_init(&r->vfs, host, root);
    strcpy(r->cwd, "/");
    if (root) {
        uint32_t n = (uint32_t)strlen(root);
        if (n >= sizeof(r->root)) n = (uint32_t)sizeof(r->root) - 1;
        memcpy(r->root, root, n);
        r->root[n] = 0;
    }
}

#define RY_ROOTFS_MAX_COMP 64u

/* Canonicalise path into a stack of components, apply virtual symlinks once. */
int ry_rootfs_resolve(RyRootfs *r, const char *path, char *out, uint32_t out_cap) {
    if (!r || !path || !out || out_cap < 2) return RY_VFS_ERR_PATH;
    char comp[RY_ROOTFS_MAX_COMP][64];
    uint32_t depth = 0;

    /* Start from cwd when the path is relative. */
    const char *src = path;
    if (path[0] != '/') {
        const char *p = r->cwd;
        while (*p) {
            while (*p == '/') p++;
            if (!*p) break;
            const char *s = p;
            while (*p && *p != '/') p++;
            uint32_t n = (uint32_t)(p - s);
            if (depth >= RY_ROOTFS_MAX_COMP) return RY_VFS_ERR_PATH;
            if (n >= sizeof(comp[0])) return RY_VFS_ERR_PATH;
            memcpy(comp[depth], s, n); comp[depth][n] = 0;
            depth++;
        }
    }

    for (const char *p = src; *p;) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *s = p;
        while (*p && *p != '/') p++;
        uint32_t n = (uint32_t)(p - s);
        if (n == 1 && s[0] == '.') continue;
        if (n == 2 && s[0] == '.' && s[1] == '.') {
            if (depth) depth--;
            continue;
        }
        if (n == 0 || n >= sizeof(comp[0])) return RY_VFS_ERR_PATH;
        for (uint32_t i = 0; i < n; i++)
            if (!fs_char((unsigned char)s[i])) return RY_VFS_ERR_PATH;
        if (depth >= RY_ROOTFS_MAX_COMP) return RY_VFS_ERR_PATH;
        memcpy(comp[depth], s, n); comp[depth][n] = 0;
        depth++;
    }

    /* Virtual symlink: only on the first component, one hop, no recursion. */
    if (depth >= 1) {
        for (uint32_t k = 0; k < LINK_COUNT; k++) {
            const char *from = g_links[k].from + 1;
            if (strcmp(comp[0], from) != 0) continue;
            char tail[RY_ROOTFS_MAX_COMP][64];
            uint32_t td = depth - 1;
            if (td >= RY_ROOTFS_MAX_COMP) return RY_VFS_ERR_PATH;
            for (uint32_t i = 0; i < td; i++)
                memcpy(tail[i], comp[i + 1], sizeof(comp[0]));
            uint32_t w = 0;
            const char *p = g_links[k].to;
            while (*p) {
                while (*p == '/') p++;
                if (!*p) break;
                const char *s = p;
                while (*p && *p != '/') p++;
                uint32_t n = (uint32_t)(p - s);
                if (w >= RY_ROOTFS_MAX_COMP || n >= sizeof(comp[0]))
                    return RY_VFS_ERR_PATH;
                memcpy(comp[w], s, n); comp[w][n] = 0;
                w++;
            }
            if (w + td > RY_ROOTFS_MAX_COMP) return RY_VFS_ERR_PATH;
            for (uint32_t i = 0; i < td; i++)
                memcpy(comp[w + i], tail[i], sizeof(comp[0]));
            depth = w + td;
            break;
        }
    }

    uint32_t w = 0;
    for (uint32_t i = 0; i < depth; i++) {
        uint32_t n = (uint32_t)strlen(comp[i]);
        if (w + 1 + n + 1 > out_cap) return RY_VFS_ERR_PATH;
        out[w++] = '/';
        memcpy(out + w, comp[i], n);
        w += n;
    }
    if (w == 0) out[w++] = '/';
    out[w] = 0;
    return RY_VFS_OK;
}

int ry_rootfs_to_rel(RyRootfs *r, const char *path, char *out, uint32_t out_cap) {
    char canon[RY_ROOTFS_MAX_PATH];
    int rc = ry_rootfs_resolve(r, path, canon, sizeof(canon));
    if (rc != RY_VFS_OK) return rc;
    const char *p = canon[0] == '/' ? canon + 1 : canon;
    uint32_t n = (uint32_t)strlen(p);
    if (n + 1 > out_cap) return RY_VFS_ERR_PATH;
    memcpy(out, p, n + 1);
    return RY_VFS_OK;
}

/* ---------------- synthetic /dev and /proc ---------------- */

static uint32_t vdev_kind_for(RyRootfs *r, const char *canon) {
    (void)r;
    if (strncmp(canon, "/dev/", 5) == 0) {
        const char *n = canon + 5;
        if (!strchr(n, '/')) {
            for (uint32_t i = 0; i < 5; i++)
                if (strcmp(n, g_dev_names[i]) == 0) return (uint32_t)(RY_VDEV_NULL + i);
        }
    }
    if (strncmp(canon, "/proc/", 6) == 0) {
        const char *n = canon + 6;
        if (!strchr(n, '/')) {
            for (uint32_t i = 0; i < 5; i++)
                if (strcmp(n, g_proc_names[i]) == 0) return (uint32_t)(RY_VDEV_PROC_VERSION + i);
        }
    }
    return RY_VDEV_NONE;
}

int ry_rootfs_virt_stat(RyRootfs *r, const char *canon, RyVfsStat *out) {
    uint32_t kind = vdev_kind_for(r, canon);
    if (!kind) return 0;
    if (out) {
        memset(out, 0, sizeof(*out));
        out->is_dir = 0;
        out->size = (kind == RY_VDEV_FB0) ? (uint64_t)RY_FB_SIZE : 0;
    }
    return 1;
}

static int proc_text(uint32_t kind, char *buf, uint32_t cap) {
    if (kind == RY_VDEV_PROC_VERSION)
        return snprintf(buf, cap,
            "RyOS 27.0.0 beta 2 (24A5370h) arm64e A14 T8101 / RyContainer interp\n");
    if (kind == RY_VDEV_PROC_MOUNTS) {
        uint32_t w = 0;
        for (uint32_t i = 0; i < RY_ROOTFS_MOUNT_COUNT; i++) {
            int n = snprintf(buf + w, cap - w, "%s %s %s %s 0 0\n",
                             g_mounts[i].source, g_mounts[i].path,
                             g_mounts[i].fstype, g_mounts[i].readonly ? "ro" : "rw");
            if (n <= 0 || (uint32_t)n >= cap - w) break;
            w += (uint32_t)n;
        }
        return (int)w;
    }
    if (kind == RY_VDEV_PROC_UPTIME)
        return snprintf(buf, cap, "%llu.%02u 0.00\n",
                        (unsigned long long)0, 0);
    if (kind == RY_VDEV_PROC_CPUINFO)
        return snprintf(buf, cap,
            "Processor\t: Apple A14 (T8101)\n"
            "Architecture\t: arm64e\n"
            "Model\t\t: iPad13,19\n"
            "CPU channels\t: 1 (software interpreter)\n"
            "Kernel\t\t: XNU 27.0.0 beta 2\n");
    if (kind == RY_VDEV_PROC_CMDLINE)
        return snprintf(buf, cap,
            "root=/dev/disk0s1s1 rootfs=Documents/rootfs console=serial0 boot=24A5370h\n");
    return 0;
}

static int virt_read_kind(RyRootfs *r, uint32_t kind, uint64_t off,
                          void *buf, uint64_t len, uint64_t *out_n) {
    if (out_n) *out_n = 0;
    if (kind == RY_VDEV_NULL || kind == RY_VDEV_URANDOM) {
        /* Deterministic pseudo-random stream (no host entropy required). */
        uint8_t *b = (uint8_t *)buf;
        uint64_t x = 0x9e3779b97f4a7c15ull ^ (off * 0xbf58476d1ce4e5b9ull);
        for (uint64_t i = 0; i < len; i++) {
            x ^= x << 13; x ^= x >> 7; x ^= x << 17;
            b[i] = (uint8_t)(x >> 24);
        }
        if (out_n) *out_n = len;
        return 1;
    }
    if (kind == RY_VDEV_ZERO) {
        memset(buf, 0, (size_t)len);
        if (out_n) *out_n = len;
        return 1;
    }
    if (kind == RY_VDEV_TTY) {
        if (out_n) *out_n = 0;
        return 1;
    }
    if (kind == RY_VDEV_FB0) {
        const uint8_t *fb = ry_fb_pixels();
        uint64_t total = (uint64_t)RY_FB_SIZE;
        if (!fb || off >= total) { if (out_n) *out_n = 0; return 1; }
        uint64_t n = len;
        if (n > total - off) n = total - off;
        memcpy(buf, fb + off, (size_t)n);
        if (out_n) *out_n = n;
        return 1;
    }
    char tmp[512];
    int n = proc_text(kind, tmp, sizeof(tmp));
    if (n <= 0) { if (out_n) *out_n = 0; return 1; }
    uint64_t total = (uint64_t)n;
    if (off >= total) { if (out_n) *out_n = 0; return 1; }
    uint64_t take = len;
    if (take > total - off) take = total - off;
    memcpy(buf, tmp + off, (size_t)take);
    if (out_n) *out_n = take;
    return 1;
}

int ry_rootfs_virt_read(RyRootfs *r, const char *canon, uint64_t off,
                        void *buf, uint64_t len, uint64_t *out_n) {
    uint32_t kind = vdev_kind_for(r, canon);
    if (!kind) return 0;
    return virt_read_kind(r, kind, off, buf, len, out_n);
}

int ry_rootfs_virt_list(RyRootfs *r, const char *canon,
                        RyVfsEntry *out, uint32_t cap) {
    (void)r;
    uint32_t count = 0;
    const char *const *names = NULL;
    uint32_t n = 0;
    if (strcmp(canon, "/dev") == 0) { names = g_dev_names; n = 5; }
    else if (strcmp(canon, "/proc") == 0) { names = g_proc_names; n = 5; }
    else return 0;
    for (uint32_t i = 0; i < n && count < cap; i++) {
        memset(&out[count], 0, sizeof(out[count]));
        uint32_t k = (uint32_t)strlen(names[i]);
        if (k >= sizeof(out[count].name)) k = (uint32_t)sizeof(out[count].name) - 1;
        memcpy(out[count].name, names[i], k);
        out[count].name[k] = 0;
        out[count].is_dir = 0;
        out[count].size = 0;
        count++;
    }
    return (int)count;
}

/* ---------------- mount / bootstrap ---------------- */

int ry_rootfs_mount(RyRootfs *r) {
    if (!r || !r->vfs.host.open || !r->vfs.host.mkdir || !r->vfs.host.write)
        return RY_VFS_ERR_IO;
    r->vfs.mounted = 1;
    r->mounted = 0;
    r->file_count = 0;
    memset(r->vfd_used, 0, sizeof(r->vfd_used));
    strcpy(r->cwd, "/");

    /* Ensure the root directory itself exists before creating children. */
    int root_rc = r->vfs.host.mkdir(r->vfs.host.ctx, "");
    if (root_rc != RY_VFS_OK && root_rc != RY_VFS_ERR_EXIST) {
        snprintf(g_last_error, sizeof(g_last_error), "root mkdir rc=%d", root_rc);
        return root_rc;
    }

    for (uint32_t i = 0; i < DIR_COUNT; i++) {
        int rc = ry_vfs_mkdir(&r->vfs, g_dirs[i] + 1);
        if (rc != RY_VFS_OK && rc != RY_VFS_ERR_EXIST) {
            snprintf(g_last_error, sizeof(g_last_error), "mkdir %s rc=%d", g_dirs[i], rc);
            return rc;
        }
    }
    for (uint32_t i = 0; i < FILE_COUNT; i++) {
        RyVfsStat st;
        if (ry_vfs_stat(&r->vfs, g_files[i].path + 1, &st) == RY_VFS_OK) continue;
        int rc = ry_vfs_write_file(&r->vfs, g_files[i].path + 1,
                                   g_files[i].body, (uint64_t)strlen(g_files[i].body));
        if (rc != RY_VFS_OK) {
            snprintf(g_last_error, sizeof(g_last_error), "write %s rc=%d", g_files[i].path, rc);
            return rc;
        }
        r->file_count++;
    }
    r->mounted = 1;
    return RY_VFS_OK;
}

void ry_rootfs_shutdown(RyRootfs *r) {
    if (!r) return;
    r->mounted = 0;
    memset(r->vfd_used, 0, sizeof(r->vfd_used));
}

void ry_rootfs_set_boot_info(RyRootfs *r, uint64_t insns, uint64_t ticks) {
    if (!r) return;
    r->boot_insns = insns;
    r->boot_ticks = ticks;
}

static int virt_fd_open(RyRootfs *r, uint32_t kind) {
    for (int slot = 0; slot < RY_VDEV_SLOTS; slot++) {
        if (!r->vfd_used[slot]) {
            r->vfd_used[slot] = 1;
            r->vfd_kind[slot] = (uint8_t)kind;
            r->vfd_off[slot] = 0;
            return RY_VDEV_FD_BASE + slot;
        }
    }
    return RY_VFS_ERR_FULL;
}

int ry_rootfs_open(RyRootfs *r, const char *path, uint32_t flags, uint64_t *out_len) {
    char canon[RY_ROOTFS_MAX_PATH], rel[RY_ROOTFS_MAX_PATH];
    int rc = ry_rootfs_resolve(r, path, canon, sizeof(canon));
    if (rc != RY_VFS_OK) return rc;
    if (!r->mounted) return RY_VFS_ERR_UNMOUNTED;

    uint32_t kind = vdev_kind_for(r, canon);
    if (kind) {
        if (flags & (RY_VFS_F_CREATE | RY_VFS_F_WRITE | RY_VFS_F_APPEND | RY_VFS_F_TRUNC))
            return RY_VFS_ERR_IO;
        int fd = virt_fd_open(r, kind);
        if (out_len) *out_len = 0;
        return fd;
    }

    rc = ry_rootfs_to_rel(r, canon, rel, sizeof(rel));
    if (rc != RY_VFS_OK) return rc;
    return ry_vfs_open(&r->vfs, rel, flags, out_len);
}

int ry_rootfs_close(RyRootfs *r, int fd) {
    if (!r || fd < 0) return RY_VFS_ERR_IO;
    if (fd >= RY_VDEV_FD_BASE) {
        int slot = fd - RY_VDEV_FD_BASE;
        if (slot < 0 || slot >= RY_VDEV_SLOTS || !r->vfd_used[slot]) return RY_VFS_ERR_IO;
        r->vfd_used[slot] = 0;
        return RY_VFS_OK;
    }
    return ry_vfs_close(&r->vfs, fd);
}

int64_t ry_rootfs_read(RyRootfs *r, int fd, void *buf, uint64_t len) {
    if (!r || fd < 0) return RY_VFS_ERR_IO;
    if (fd >= RY_VDEV_FD_BASE) {
        int slot = fd - RY_VDEV_FD_BASE;
        if (slot < 0 || slot >= RY_VDEV_SLOTS || !r->vfd_used[slot]) return RY_VFS_ERR_IO;
        uint64_t off = r->vfd_off[slot], n = 0;
        if (!virt_read_kind(r, r->vfd_kind[slot], off, buf, len, &n)) return RY_VFS_ERR_IO;
        r->vfd_off[slot] = off + n;
        return (int64_t)n;
    }
    return ry_vfs_read(&r->vfs, fd, buf, len);
}

int64_t ry_rootfs_write(RyRootfs *r, int fd, const void *buf, uint64_t len) {
    if (!r || fd < 0) return RY_VFS_ERR_IO;
    if (fd >= RY_VDEV_FD_BASE) {
        int slot = fd - RY_VDEV_FD_BASE;
        if (slot < 0 || slot >= RY_VDEV_SLOTS || !r->vfd_used[slot]) return RY_VFS_ERR_IO;
        uint8_t kind = r->vfd_kind[slot];
        if (kind == RY_VDEV_NULL || kind == RY_VDEV_TTY) return (int64_t)len;
        return RY_VFS_ERR_IO;
    }
    return ry_vfs_write(&r->vfs, fd, buf, len);
}

int ry_rootfs_stat(RyRootfs *r, const char *path, RyVfsStat *out) {
    char canon[RY_ROOTFS_MAX_PATH], rel[RY_ROOTFS_MAX_PATH];
    int rc = ry_rootfs_resolve(r, path, canon, sizeof(canon));
    if (rc != RY_VFS_OK) return rc;
    if (!r->mounted) return RY_VFS_ERR_UNMOUNTED;
    if (ry_rootfs_virt_stat(r, canon, out)) return RY_VFS_OK;
    if (strcmp(canon, "/dev") == 0 || strcmp(canon, "/proc") == 0) {
        if (out) { memset(out, 0, sizeof(*out)); out->is_dir = 1; }
        return RY_VFS_OK;
    }
    rc = ry_rootfs_to_rel(r, canon, rel, sizeof(rel));
    if (rc != RY_VFS_OK) return rc;
    return ry_vfs_stat(&r->vfs, rel, out);
}

int ry_rootfs_mkdir(RyRootfs *r, const char *path) {
    char rel[RY_ROOTFS_MAX_PATH];
    int rc = ry_rootfs_resolve(r, path, rel, sizeof(rel));
    if (rc != RY_VFS_OK) return rc;
    if (!r->mounted) return RY_VFS_ERR_UNMOUNTED;
    if (strcmp(rel, "/dev") == 0 || strcmp(rel, "/proc") == 0 ||
        strncmp(rel, "/dev/", 5) == 0 || strncmp(rel, "/proc/", 6) == 0)
        return RY_VFS_ERR_EXIST;
    return ry_rootfs_to_rel(r, rel, rel, sizeof(rel)) == RY_VFS_OK
        ? ry_vfs_mkdir(&r->vfs, rel) : RY_VFS_ERR_PATH;
}

int ry_rootfs_unlink(RyRootfs *r, const char *path) {
    char rel[RY_ROOTFS_MAX_PATH];
    int rc = ry_rootfs_resolve(r, path, rel, sizeof(rel));
    if (rc != RY_VFS_OK) return rc;
    if (!r->mounted) return RY_VFS_ERR_UNMOUNTED;
    if (strcmp(rel, "/dev") == 0 || strcmp(rel, "/proc") == 0 ||
        strncmp(rel, "/dev/", 5) == 0 || strncmp(rel, "/proc/", 6) == 0)
        return RY_VFS_ERR_IO;
    return ry_rootfs_to_rel(r, rel, rel, sizeof(rel)) == RY_VFS_OK
        ? ry_vfs_unlink(&r->vfs, rel) : RY_VFS_ERR_PATH;
}

int ry_rootfs_list(RyRootfs *r, const char *path, RyVfsEntry *out, uint32_t cap) {
    char rel[RY_ROOTFS_MAX_PATH];
    int rc = ry_rootfs_resolve(r, path, rel, sizeof(rel));
    if (rc != RY_VFS_OK) return rc;
    if (!r->mounted) return RY_VFS_ERR_UNMOUNTED;
    int vcount = ry_rootfs_virt_list(r, rel, out, cap);
    if (vcount > 0) return vcount;
    rc = ry_rootfs_to_rel(r, rel, rel, sizeof(rel));
    if (rc != RY_VFS_OK) return rc;
    int count = ry_vfs_list(&r->vfs, rel, out, cap);
    if (count < 0) return count;
    if (strcmp(rel, "") == 0 && count + 2 <= (int)cap) {
        /* Expose virtual mount points at the root of the guest OS. */
        const char *v[2] = { "dev", "proc" };
        for (int i = 0; i < 2; i++) {
            memset(&out[count], 0, sizeof(out[count]));
            strcpy(out[count].name, v[i]);
            out[count].is_dir = 1;
            count++;
        }
    }
    return count;
}

int ry_rootfs_chdir(RyRootfs *r, const char *path) {
    char canon[RY_ROOTFS_MAX_PATH];
    int rc = ry_rootfs_resolve(r, path, canon, sizeof(canon));
    if (rc != RY_VFS_OK) return rc;
    RyVfsStat st;
    rc = ry_rootfs_stat(r, canon, &st);
    if (rc != RY_VFS_OK) return rc;
    if (!st.is_dir) return RY_VFS_ERR_IO;
    uint32_t n = (uint32_t)strlen(canon);
    if (n >= sizeof(r->cwd)) return RY_VFS_ERR_PATH;
    memcpy(r->cwd, canon, n + 1);
    return RY_VFS_OK;
}

int ry_rootfs_getcwd(RyRootfs *r, char *out, uint32_t cap) {
    if (!r || !out || cap <= strlen(r->cwd)) return RY_VFS_ERR_PATH;
    strcpy(out, r->cwd);
    return RY_VFS_OK;
}

int ry_rootfs_mountinfo(RyRootfs *r, char *out, uint32_t cap) {
    (void)r;
    if (!out || cap < 64) return RY_VFS_ERR_IO;
    uint32_t w = 0;
    for (uint32_t i = 0; i < RY_ROOTFS_MOUNT_COUNT; i++) {
        int n = snprintf(out + w, cap - w, "%s on %s type %s (%s)\n",
                         g_mounts[i].source, g_mounts[i].path,
                         g_mounts[i].fstype, g_mounts[i].readonly ? "ro" : "rw");
        if (n <= 0 || (uint32_t)n >= cap - w) break;
        w += (uint32_t)n;
    }
    return (int)w;
}
