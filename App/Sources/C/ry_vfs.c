/*
 * GuestData volume + in-memory regression backend.
 * See ry_vfs.h for the layout and confinement rules.
 */
#include <stdint.h>
#include <string.h>
#include <stdio.h>

#include "ry_vfs.h"

static int safe_char(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '/' || c == '_' || c == '-' ||
           c == '.' || c == ' ';
}

int ry_vfs_normalize(const char *path, char *out, uint32_t out_cap) {
    if (!path || !out || out_cap < 2) return RY_VFS_ERR_PATH;
    uint32_t w = 0;
    const char *p = path;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *s = p;
        while (*p && *p != '/') p++;
        uint32_t n = (uint32_t)(p - s);
        if (n == 2 && s[0] == '.' && s[1] == '.') return RY_VFS_ERR_PATH;
        if (n == 1 && s[0] == '.') continue;
        for (uint32_t i = 0; i < n; i++)
            if (!safe_char((unsigned char)s[i])) return RY_VFS_ERR_PATH;
        if (w > 0 && out[w - 1] != '/') {
            if (w + 1 >= out_cap) return RY_VFS_ERR_PATH;
            out[w++] = '/';
        }
        if (w + n >= out_cap) return RY_VFS_ERR_PATH;
        memcpy(out + w, s, n);
        w += n;
        out[w] = 0;
        if (w >= 240) return RY_VFS_ERR_PATH;
    }
    out[w] = 0;
    return RY_VFS_OK;
}

void ry_vfs_init(RyVfs *v, const RyVfsHost *host, const char *root) {
    memset(v, 0, sizeof(*v));
    if (host) v->host = *host;
    if (root) {
        uint32_t n = (uint32_t)strlen(root);
        if (n >= sizeof(v->root)) n = (uint32_t)sizeof(v->root) - 1;
        memcpy(v->root, root, n);
        v->root[n] = 0;
    }
}

void ry_vfs_shutdown(RyVfs *v) {
    v->mounted = 0;
}

int ry_vfs_mount(RyVfs *v) {
    if (!v->host.open || !v->host.read || !v->host.write ||
        !v->host.stat || !v->host.mkdir || !v->host.close)
        return RY_VFS_ERR_IO;
    if (ry_vfs_mkdir(v, "System") && ry_vfs_stat(v, "System", 0))
        return RY_VFS_ERR_IO;
    if (ry_vfs_mkdir(v, "App") && ry_vfs_stat(v, "App", 0))
        return RY_VFS_ERR_IO;
    if (ry_vfs_mkdir(v, "Library") && ry_vfs_stat(v, "Library", 0))
        return RY_VFS_ERR_IO;
    v->mounted = 1;
    return RY_VFS_OK;
}

int ry_vfs_open(RyVfs *v, const char *path, uint32_t flags, uint64_t *out_len) {
    char safe[256];
    int rc = ry_vfs_normalize(path, safe, sizeof(safe));
    if (rc) return rc;
    if (!v->mounted) return RY_VFS_ERR_UNMOUNTED;
    int fd = v->host.open(v->host.ctx, safe, flags, out_len);
    if (fd >= 0) v->open_count++;
    return fd;
}

int ry_vfs_close(RyVfs *v, int fd) {
    if (!v->mounted || fd < 0) return RY_VFS_ERR_IO;
    int rc = v->host.close ? v->host.close(v->host.ctx, fd) : RY_VFS_OK;
    if (v->open_count) v->open_count--;
    return rc;
}

int64_t ry_vfs_read(RyVfs *v, int fd, void *buf, uint64_t len) {
    if (!v->mounted || fd < 0 || !v->host.read) return RY_VFS_ERR_IO;
    return v->host.read(v->host.ctx, fd, buf, len);
}

int64_t ry_vfs_write(RyVfs *v, int fd, const void *buf, uint64_t len) {
    if (!v->mounted || fd < 0 || !v->host.write) return RY_VFS_ERR_IO;
    return v->host.write(v->host.ctx, fd, buf, len);
}

int ry_vfs_stat(RyVfs *v, const char *path, RyVfsStat *out) {
    char safe[256];
    int rc = ry_vfs_normalize(path, safe, sizeof(safe));
    if (rc) return rc;
    if (!v->mounted || !v->host.stat) return RY_VFS_ERR_UNMOUNTED;
    return v->host.stat(v->host.ctx, safe, out);
}

int ry_vfs_mkdir(RyVfs *v, const char *path) {
    char safe[256];
    int rc = ry_vfs_normalize(path, safe, sizeof(safe));
    if (rc) return rc;
    if (!safe[0] || !v->host.mkdir) return RY_VFS_ERR_PATH;
    return v->host.mkdir(v->host.ctx, safe);
}

int ry_vfs_unlink(RyVfs *v, const char *path) {
    char safe[256];
    int rc = ry_vfs_normalize(path, safe, sizeof(safe));
    if (rc) return rc;
    if (!safe[0] || !v->host.unlink) return RY_VFS_ERR_PATH;
    return v->host.unlink(v->host.ctx, safe);
}

int ry_vfs_list(RyVfs *v, const char *path, RyVfsEntry *out, uint32_t cap) {
    char safe[256];
    int rc = ry_vfs_normalize(path, safe, sizeof(safe));
    if (rc) return rc;
    if (!v->mounted || !v->host.list) return RY_VFS_ERR_UNMOUNTED;
    return v->host.list(v->host.ctx, safe, out, cap);
}

int ry_vfs_read_file(RyVfs *v, const char *path, void *buf, uint64_t cap, uint64_t *out_len) {
    uint64_t len = 0;
    int fd = ry_vfs_open(v, path, RY_VFS_F_READ, &len);
    if (fd < 0) return fd;
    if (len > cap) len = cap;
    int64_t got = ry_vfs_read(v, fd, buf, len);
    ry_vfs_close(v, fd);
    if (got < 0) return RY_VFS_ERR_IO;
    if (out_len) *out_len = (uint64_t)got;
    return RY_VFS_OK;
}

int ry_vfs_write_file(RyVfs *v, const char *path, const void *buf, uint64_t len) {
    int fd = ry_vfs_open(v, path, RY_VFS_F_WRITE | RY_VFS_F_CREATE, 0);
    if (fd < 0) return fd;
    uint64_t off = 0;
    while (off < len) {
        int64_t n = ry_vfs_write(v, fd, (const uint8_t *)buf + off, len - off);
        if (n <= 0) { ry_vfs_close(v, fd); return RY_VFS_ERR_IO; }
        off += (uint64_t)n;
    }
    return ry_vfs_close(v, fd);
}

/* Build "App/<app_id>[/<sub>[/<file>]]" without libc printf (freestanding-safe). */
static int make_app_path(char *out, uint32_t cap, const char *app_id,
                         const char *sub, const char *file) {
    static const char p0[] = "App/";
    uint32_t n = (uint32_t)strlen(app_id);
    if (n == 0 || n > 64) return RY_VFS_ERR_PATH;
    uint32_t need = (uint32_t)(sizeof(p0) - 1) + n;
    if (sub) need += 1 + (uint32_t)strlen(sub);
    if (file) need += 1 + (uint32_t)strlen(file);
    if (need + 1 > cap) return RY_VFS_ERR_PATH;
    uint32_t w = 0;
    memcpy(out + w, p0, sizeof(p0) - 1); w += (uint32_t)(sizeof(p0) - 1);
    memcpy(out + w, app_id, n); w += n;
    if (sub) { out[w++] = '/'; uint32_t s = (uint32_t)strlen(sub); memcpy(out + w, sub, s); w += s; }
    if (file) { out[w++] = '/'; uint32_t f = (uint32_t)strlen(file); memcpy(out + w, file, f); w += f; }
    out[w] = 0;
    return RY_VFS_OK;
}

int ry_vfs_app_ensure(RyVfs *v, const char *app_id) {
    char p[256];
    if (!v->mounted) return RY_VFS_ERR_UNMOUNTED;
    static const char *const sub[] = { 0, "Documents", "Library" };
    for (unsigned k = 0; k < 3; k++) {
        int rc = make_app_path(p, sizeof(p), app_id, sub[k], 0);
        if (rc) return rc;
        rc = ry_vfs_mkdir(v, p);
        if (rc && rc != RY_VFS_ERR_EXIST) return rc;
    }
    return RY_VFS_OK;
}

int ry_vfs_app_remove(RyVfs *v, const char *app_id) {
    if (!v->mounted) return RY_VFS_ERR_UNMOUNTED;
    static const char *const sub[] = { "Documents", "Library", "tmp" };
    for (unsigned k = 0; k < 3; k++) {
        char p[256];
        if (make_app_path(p, sizeof(p), app_id, sub[k], "state.dat") == RY_VFS_OK)
            ry_vfs_unlink(v, p);
        if (make_app_path(p, sizeof(p), app_id, sub[k], 0) == RY_VFS_OK)
            ry_vfs_unlink(v, p);
    }
    char p[256];
    int rc = make_app_path(p, sizeof(p), app_id, 0, 0);
    if (rc) return rc;
    return ry_vfs_unlink(v, p);
}

/* ---------------- in-memory host backend (for local harness) ---------------- */

#define MEM_MAX_NODES 128
#define MEM_MAX_FDS   16
#define MEM_FILE_CAP  8192

typedef struct {
    char path[256];
    uint8_t is_dir;
    uint8_t used;
    uint64_t size;
    uint8_t data[MEM_FILE_CAP];
} MemNode;

typedef struct {
    MemNode nodes[MEM_MAX_NODES];
    int fd_node[MEM_MAX_FDS];
    uint32_t fd_pos[MEM_MAX_FDS];
    uint32_t fd_used[MEM_MAX_FDS];
} MemState;

static MemState g_mem;

static int mem_find(const char *path) {
    for (int i = 0; i < MEM_MAX_NODES; i++)
        if (g_mem.nodes[i].used && strcmp(g_mem.nodes[i].path, path) == 0)
            return i;
    return -1;
}

static int mem_alloc(const char *path, int is_dir) {
    int idx = mem_find(path);
    if (idx >= 0) return idx;
    for (int i = 0; i < MEM_MAX_NODES; i++) {
        if (!g_mem.nodes[i].used) {
            memset(&g_mem.nodes[i], 0, sizeof(g_mem.nodes[i]));
            g_mem.nodes[i].used = 1;
            g_mem.nodes[i].is_dir = (uint8_t)is_dir;
            uint32_t n = (uint32_t)strlen(path);
            if (n >= sizeof(g_mem.nodes[i].path)) n = (uint32_t)sizeof(g_mem.nodes[i].path) - 1;
            memcpy(g_mem.nodes[i].path, path, n);
            g_mem.nodes[i].path[n] = 0;
            return i;
        }
    }
    return -1;
}

void ry_vfs_mem_init(RyVfsHost *host) {
    memset(&g_mem, 0, sizeof(g_mem));
    memset(host, 0, sizeof(*host));
    host->ctx = &g_mem;
    host->open = ry_vfs_mem_open;
    host->close = ry_vfs_mem_close;
    host->read = ry_vfs_mem_read;
    host->write = ry_vfs_mem_write;
    host->stat = ry_vfs_mem_stat;
    host->mkdir = ry_vfs_mem_mkdir;
    host->unlink = ry_vfs_mem_unlink;
    host->list = ry_vfs_mem_list;
}

void ry_vfs_mem_shutdown(RyVfsHost *host) {
    (void)host;
    memset(&g_mem, 0, sizeof(g_mem));
}

int ry_vfs_mem_open(void *ctx, const char *path, uint32_t flags, uint64_t *out_len) {
    MemState *s = (MemState *)ctx;
    int idx = mem_find(path);
    if (idx < 0) {
        if (!(flags & RY_VFS_F_CREATE)) return RY_VFS_ERR_NOENT;
        idx = mem_alloc(path, 0);
        if (idx < 0) return RY_VFS_ERR_FULL;
    }
    if (g_mem.nodes[idx].is_dir) return RY_VFS_ERR_IO;
    if (flags & RY_VFS_F_APPEND) g_mem.nodes[idx].size = 0;
    for (int fd = 0; fd < MEM_MAX_FDS; fd++) {
        if (!s->fd_used[fd]) {
            s->fd_used[fd] = 1;
            s->fd_node[fd] = idx;
            s->fd_pos[fd] = (flags & RY_VFS_F_APPEND) ? (uint32_t)g_mem.nodes[idx].size : 0;
            if (out_len) *out_len = g_mem.nodes[idx].size;
            return fd;
        }
    }
    return RY_VFS_ERR_FULL;
}

int ry_vfs_mem_close(void *ctx, int fd) {
    MemState *s = (MemState *)ctx;
    if (fd < 0 || fd >= MEM_MAX_FDS || !s->fd_used[fd]) return RY_VFS_ERR_IO;
    s->fd_used[fd] = 0;
    return RY_VFS_OK;
}

int64_t ry_vfs_mem_read(void *ctx, int fd, void *buf, uint64_t len) {
    MemState *s = (MemState *)ctx;
    if (fd < 0 || fd >= MEM_MAX_FDS || !s->fd_used[fd]) return RY_VFS_ERR_IO;
    MemNode *n = &g_mem.nodes[s->fd_node[fd]];
    uint32_t pos = s->fd_pos[fd];
    if (pos >= n->size) return 0;
    uint64_t avail = n->size - pos;
    if (len > avail) len = avail;
    memcpy(buf, n->data + pos, (size_t)len);
    s->fd_pos[fd] = pos + (uint32_t)len;
    return (int64_t)len;
}

int64_t ry_vfs_mem_write(void *ctx, int fd, const void *buf, uint64_t len) {
    MemState *s = (MemState *)ctx;
    if (fd < 0 || fd >= MEM_MAX_FDS || !s->fd_used[fd]) return RY_VFS_ERR_IO;
    MemNode *n = &g_mem.nodes[s->fd_node[fd]];
    uint32_t pos = s->fd_pos[fd];
    if (pos >= MEM_FILE_CAP) return RY_VFS_ERR_FULL;
    if (len > MEM_FILE_CAP - pos) len = MEM_FILE_CAP - pos;
    memcpy(n->data + pos, buf, (size_t)len);
    pos += (uint32_t)len;
    s->fd_pos[fd] = pos;
    if (pos > n->size) n->size = pos;
    return (int64_t)len;
}

int ry_vfs_mem_stat(void *ctx, const char *path, RyVfsStat *out) {
    (void)ctx;
    int idx = mem_find(path);
    if (idx < 0) return RY_VFS_ERR_NOENT;
    if (out) {
        out->size = g_mem.nodes[idx].size;
        out->is_dir = g_mem.nodes[idx].is_dir;
        out->mtime = 0;
    }
    return RY_VFS_OK;
}

int ry_vfs_mem_mkdir(void *ctx, const char *path) {
    (void)ctx;
    int idx = mem_find(path);
    if (idx >= 0) return g_mem.nodes[idx].is_dir ? RY_VFS_ERR_EXIST : RY_VFS_ERR_IO;
    if (mem_alloc(path, 1) < 0) return RY_VFS_ERR_FULL;
    return RY_VFS_OK;
}

int ry_vfs_mem_unlink(void *ctx, const char *path) {
    (void)ctx;
    int idx = mem_find(path);
    if (idx < 0) return RY_VFS_ERR_NOENT;
    g_mem.nodes[idx].used = 0;
    return RY_VFS_OK;
}

int ry_vfs_mem_list(void *ctx, const char *path, RyVfsEntry *out, uint32_t cap) {
    (void)ctx;
    uint32_t count = 0;
    uint32_t plen = (uint32_t)strlen(path);
    for (int i = 0; i < MEM_MAX_NODES && count < cap; i++) {
        if (!g_mem.nodes[i].used) continue;
        const char *p = g_mem.nodes[i].path;
        if (plen == 0) {
            if (strchr(p, '/')) continue;
        } else {
            if (strncmp(p, path, plen) != 0 || p[plen] != '/') continue;
            if (strchr(p + plen + 1, '/')) continue;
        }
        const char *base = p + (plen ? plen + 1 : 0);
        uint32_t n = (uint32_t)strlen(base);
        if (n >= sizeof(out[count].name)) n = (uint32_t)sizeof(out[count].name) - 1;
        memcpy(out[count].name, base, n);
        out[count].name[n] = 0;
        out[count].is_dir = g_mem.nodes[i].is_dir;
        out[count].size = g_mem.nodes[i].size;
        count++;
    }
    return (int)count;
}
