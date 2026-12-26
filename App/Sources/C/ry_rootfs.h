#ifndef RY_ROOTFS_H
#define RY_ROOTFS_H

#include <stdint.h>
#include <stddef.h>
#include "ry_vfs.h"

#ifdef __cplusplus
extern "C" {
#endif

/* RyContainer guest OS root filesystem.
 *
 * The guest's "/" is the host App's Documents/rootfs directory. Absolute
 * guest paths are canonicalised ( lexical "."/".." + virtual symlinks ) and
 * confined below that directory before they reach the host backend.
 *
 * Layout under Documents/rootfs:
 *   /private/{etc,var,tmp,mnt,root}
 *   /var -> /private/var      /tmp -> /private/tmp      /etc -> /private/etc
 *   /System/Library/{Frameworks,CoreServices,Caches/com.apple.dyld,...}
 *   /usr/{lib,bin,sbin,include,share,local}
 *   /bin /sbin /Library /Applications /Developer /dev /proc /mnt /boot
 *   /private/var/mobile/...   <- persisted guest app data (GuestData)
 *   /private/var/log/system.log
 *
 * Virtual pseudo-files are served entirely in C so guest init and
 * SpringBoard can inspect the booted OS without host I/O:
 *   /dev/null /dev/zero /dev/urandom /dev/tty /dev/fb0
 *   /proc/version /proc/mounts /proc/uptime /proc/cpuinfo /proc/cmdline
 */

#define RY_ROOTFS_MAX_PATH 256
#define RY_ROOTFS_MAX_MOUNT 8

enum {
    RY_ROOTFS_MOUNT_ROOT = 0,   /* /                                  */
    RY_ROOTFS_MOUNT_DEV  = 1,   /* /dev       (virtual devices)       */
    RY_ROOTFS_MOUNT_PROC = 2,   /* /proc      (virtual procfs)        */
    RY_ROOTFS_MOUNT_DSC  = 3,   /* /System/Library/Caches/com.apple.dyld */
    RY_ROOTFS_MOUNT_COUNT = 4,
};

typedef struct {
    const char *path;           /* guest mount point */
    const char *fstype;         /* "apfs" / "devfs" / "procfs" / "dsc" */
    const char *source;         /* host or synthetic source */
    uint32_t    readonly;
} RyRootfsMount;

enum {
    RY_VDEV_NONE = 0,
    RY_VDEV_NULL,
    RY_VDEV_ZERO,
    RY_VDEV_URANDOM,
    RY_VDEV_TTY,
    RY_VDEV_FB0,
    RY_VDEV_PROC_VERSION,
    RY_VDEV_PROC_MOUNTS,
    RY_VDEV_PROC_UPTIME,
    RY_VDEV_PROC_CPUINFO,
    RY_VDEV_PROC_CMDLINE,
};

#define RY_VDEV_FD_BASE 1000
#define RY_VDEV_SLOTS   32

typedef struct {
    RyVfs vfs;                  /* wrapped host backend */
    int mounted;
    char root[256];             /* informational root string */
    char cwd[RY_ROOTFS_MAX_PATH]; /* guest cwd, always absolute canonical */
    uint64_t boot_insns;
    uint64_t boot_ticks;
    uint32_t file_count;        /* files created by bootstrap */
    uint8_t  vfd_used[RY_VDEV_SLOTS];
    uint8_t  vfd_kind[RY_VDEV_SLOTS];
    uint64_t vfd_off[RY_VDEV_SLOTS];
} RyRootfs;

void ry_rootfs_init(RyRootfs *r, const RyVfsHost *host, const char *root);
int  ry_rootfs_mount(RyRootfs *r);
void ry_rootfs_shutdown(RyRootfs *r);

/* Resolve any guest path (absolute or relative to r->cwd) into a canonical
 * absolute path, applying virtual symlinks (/var, /tmp, /etc) and rejecting
 * any attempt to escape "/". Returns RY_VFS_OK or RY_VFS_ERR_PATH. */
int  ry_rootfs_resolve(RyRootfs *r, const char *path, char *out, uint32_t out_cap);

/* Canonical guest path -> safe relative host path (leading "/" removed,
 * "" means root). Both share the same confinement guarantee. */
int  ry_rootfs_to_rel(RyRootfs *r, const char *path, char *out, uint32_t out_cap);

/* Virtual file probe: returns 1 if path is handled by devfs/procfs and fills
 * *out_len, 0 otherwise. */
int  ry_rootfs_virt_stat(RyRootfs *r, const char *canon, RyVfsStat *out);
int  ry_rootfs_virt_read(RyRootfs *r, const char *canon, uint64_t off,
                         void *buf, uint64_t len, uint64_t *out_n);
int  ry_rootfs_virt_list(RyRootfs *r, const char *canon,
                         RyVfsEntry *out, uint32_t cap);

/* Full POSIX-like surface used by guest EL0 processes through the SVC door. */
int    ry_rootfs_open(RyRootfs *r, const char *path, uint32_t flags, uint64_t *out_len);
int    ry_rootfs_close(RyRootfs *r, int fd);
int64_t ry_rootfs_read(RyRootfs *r, int fd, void *buf, uint64_t len);
int64_t ry_rootfs_write(RyRootfs *r, int fd, const void *buf, uint64_t len);
int    ry_rootfs_stat(RyRootfs *r, const char *path, RyVfsStat *out);
int    ry_rootfs_mkdir(RyRootfs *r, const char *path);
int    ry_rootfs_unlink(RyRootfs *r, const char *path);
int    ry_rootfs_list(RyRootfs *r, const char *path, RyVfsEntry *out, uint32_t cap);
int    ry_rootfs_chdir(RyRootfs *r, const char *path);
int    ry_rootfs_getcwd(RyRootfs *r, char *out, uint32_t cap);
int    ry_rootfs_mountinfo(RyRootfs *r, char *out, uint32_t cap);

/* Configure runtime values reported by procfs nodes. */
void ry_rootfs_set_boot_info(RyRootfs *r, uint64_t insns, uint64_t ticks);
const char *ry_rootfs_last_error(void);

#ifdef __cplusplus
}
#endif
#endif
