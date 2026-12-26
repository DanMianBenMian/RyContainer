#ifndef RY_VFS_H
#define RY_VFS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* RyContainer GuestData volume.
 *
 * The guest kernel's APFS driver is not available in the sandboxed host app,
 * so the minimal host provides a small POSIX-like door backed by
 * Documents/GuestData on the host filesystem:
 *
 *   GuestData/
 *     manifest.json          installed app registry (Swift-owned, Codable)
 *     System/                minimal host runtime data
 *     App/<app-id>/Documents/
 *     App/<app-id>/Library/
 *     Library/               shared guest data
 *
 * All paths are normalized and confined below the GuestData root: "..",
 * absolute paths and NUL bytes are rejected before reaching the host.
 */

enum {
    RY_VFS_OK = 0,
    RY_VFS_ERR_PATH = -1,
    RY_VFS_ERR_IO = -2,
    RY_VFS_ERR_NOENT = -3,
    RY_VFS_ERR_EXIST = -4,
    RY_VFS_ERR_FULL = -5,
    RY_VFS_ERR_UNMOUNTED = -6,
};

enum {
    RY_VFS_F_READ  = 1u << 0,
    RY_VFS_F_WRITE = 1u << 1,
    RY_VFS_F_CREATE = 1u << 2,
    RY_VFS_F_APPEND = 1u << 3,
    RY_VFS_F_TRUNC  = 1u << 4,
};

typedef struct {
    uint64_t size;
    uint32_t is_dir;
    uint64_t mtime;
} RyVfsStat;

typedef struct {
    char name[128];
    uint32_t is_dir;
    uint64_t size;
} RyVfsEntry;

typedef struct RyVfsHost RyVfsHost;
struct RyVfsHost {
    /* Open a path relative to GuestData root; returns >=0 fd or negative errno.
     * *out_len receives the current file size when known. */
    int (*open)(void *ctx, const char *path, uint32_t flags, uint64_t *out_len);
    int (*close)(void *ctx, int fd);
    int64_t (*read)(void *ctx, int fd, void *buf, uint64_t len);
    int64_t (*write)(void *ctx, int fd, const void *buf, uint64_t len);
    int (*stat)(void *ctx, const char *path, RyVfsStat *out);
    int (*mkdir)(void *ctx, const char *path);
    int (*unlink)(void *ctx, const char *path);
    /* List immediate children; returns count or negative errno. */
    int (*list)(void *ctx, const char *path, RyVfsEntry *out, uint32_t cap);
    void *ctx;
};

typedef struct {
    RyVfsHost host;
    int mounted;
    uint32_t open_count;
    char root[256];          /* informational host-side root string */
} RyVfs;

void ry_vfs_init(RyVfs *v, const RyVfsHost *host, const char *root);
void ry_vfs_shutdown(RyVfs *v);
int  ry_vfs_mount(RyVfs *v);

/* Normalize a guest-relative path into a safe relative POSIX path.
 * Returns RY_VFS_OK and writes NUL-terminated out (out_cap bytes). */
int ry_vfs_normalize(const char *path, char *out, uint32_t out_cap);

int ry_vfs_open(RyVfs *v, const char *path, uint32_t flags, uint64_t *out_len);
int ry_vfs_close(RyVfs *v, int fd);
int64_t ry_vfs_read(RyVfs *v, int fd, void *buf, uint64_t len);
int64_t ry_vfs_write(RyVfs *v, int fd, const void *buf, uint64_t len);
int ry_vfs_stat(RyVfs *v, const char *path, RyVfsStat *out);
int ry_vfs_mkdir(RyVfs *v, const char *path);
int ry_vfs_unlink(RyVfs *v, const char *path);
int ry_vfs_list(RyVfs *v, const char *path, RyVfsEntry *out, uint32_t cap);

/* Convenience whole-file helpers (used by the minimal host and by tests). */
int ry_vfs_read_file(RyVfs *v, const char *path, void *buf, uint64_t cap, uint64_t *out_len);
int ry_vfs_write_file(RyVfs *v, const char *path, const void *buf, uint64_t len);

/* Prepare / remove an installed app's data sandbox. */
int ry_vfs_app_ensure(RyVfs *v, const char *app_id);
int ry_vfs_app_remove(RyVfs *v, const char *app_id);

/* In-memory host backend for local (non-iOS) regression tests. */
void ry_vfs_mem_init(RyVfsHost *host);
void ry_vfs_mem_shutdown(RyVfsHost *host);
int  ry_vfs_mem_open(void *ctx, const char *path, uint32_t flags, uint64_t *out_len);
int  ry_vfs_mem_close(void *ctx, int fd);
int64_t ry_vfs_mem_read(void *ctx, int fd, void *buf, uint64_t len);
int64_t ry_vfs_mem_write(void *ctx, int fd, const void *buf, uint64_t len);
int  ry_vfs_mem_stat(void *ctx, const char *path, RyVfsStat *out);
int  ry_vfs_mem_mkdir(void *ctx, const char *path);
int  ry_vfs_mem_unlink(void *ctx, const char *path);
int  ry_vfs_mem_list(void *ctx, const char *path, RyVfsEntry *out, uint32_t cap);

#ifdef __cplusplus
}
#endif
#endif
