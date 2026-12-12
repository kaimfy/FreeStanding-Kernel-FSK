#include "kernel/vfs.h"
#include "kernel/user.h"
#include "kernel/kmem.h"
#include "kernel/arch.h"
#include "kernel/ipc.h"

static fs_ntree_t   g_vfs_tree;
static fs_rwlock_t  g_vfs_lock = FS_RWLOCK_INIT;
static uint64_t     g_next_ino = 1ULL;
static bool         g_vfs_ready = false;

static vfs_inode_t *node_inode(fs_ntree_node_t *node) {
    return node ? (vfs_inode_t *)fs_ntree_node_data(node) : NULL;
}

static fs_ntree_node_t *create_node_locked(fs_ntree_node_t *parent,
                                           const char *name,
                                           vfs_node_type_t type,
                                           uint32_t uid, uint32_t gid,
                                           uint16_t mode) {
    vfs_inode_t tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.ino      = g_next_ino++;
    tmp.type     = type;
    tmp.mode     = (uint16_t)(mode & 0777U);
    tmp.uid      = uid;
    tmp.gid      = gid;
    tmp.ctime_ms = pit_uptime_ms();
    tmp.mtime_ms = tmp.ctime_ms;
    strlcpy(tmp.name, name, sizeof(tmp.name));
    fs_ref_init(&tmp.refs, 1U);

    fs_ntree_node_t *node = fs_ntree_node_create(&g_vfs_tree, &tmp);
    if (!node) return NULL;

    vfs_inode_t *ino = node_inode(node);
    ino->tree_node = node;
    if (type == VFS_NODE_FILE) {
        fs_array_init(&ino->data, sizeof(uint8_t), kmem_allocator());
    }
    if (parent) {
        fs_ntree_attach_child(parent, node);
    }
    return node;
}

static fs_ntree_node_t *find_child_locked(fs_ntree_node_t *dir, const char *name) {
    if (!dir || !name) return NULL;
    for (fs_ntree_node_t *c = dir->first_child; c != NULL; c = c->next_sibling) {
        vfs_inode_t *ino = node_inode(c);
        if (ino && strcmp(ino->name, name) == 0) {
            return c;
        }
    }
    return NULL;
}

fs_status_t vfs_normalize_path(const char *cwd, const char *input,
                               char *out_path, size_t out_cap) {
    if (!input || !out_path || out_cap < 2U) return FS_ERR_INVALID_ARG;

    char combined[VFS_PATH_MAX * 2U];
    if (input[0] == '/') {
        strlcpy(combined, input, sizeof(combined));
    } else {
        const char *base = (cwd && cwd[0] == '/') ? cwd : "/";
        size_t blen = strlen(base);
        if (blen > 0U && base[blen - 1U] == '/') {
            snprintf(combined, sizeof(combined), "%s%s", base, input);
        } else {
            snprintf(combined, sizeof(combined), "%s/%s", base, input);
        }
    }

    const char *segs[64];
    size_t seg_count = 0U;

    char *save = NULL;
    char *tok = strtok_r(combined, "/", &save);
    while (tok) {
        if (strcmp(tok, ".") == 0 || tok[0] == '\0') {
            /* skip */
        } else if (strcmp(tok, "..") == 0) {
            if (seg_count > 0U) seg_count--;
        } else if (seg_count < 64U) {
            segs[seg_count++] = tok;
        }
        tok = strtok_r(NULL, "/", &save);
    }

    if (seg_count == 0U) {
        out_path[0] = '/';
        out_path[1] = '\0';
        return FS_OK;
    }

    size_t pos = 0U;
    for (size_t i = 0U; i < seg_count; i++) {
        size_t slen = strlen(segs[i]);
        if (pos + 1U + slen >= out_cap) {
            return FS_ERR_OVERFLOW;
        }
        out_path[pos++] = '/';
        memcpy(out_path + pos, segs[i], slen);
        pos += slen;
    }
    out_path[pos] = '\0';
    return FS_OK;
}

static fs_status_t lookup_node_locked(vfs_cred_t cred, const char *abs_path,
                                      fs_ntree_node_t **out_node) {
    if (!g_vfs_ready || !abs_path || abs_path[0] != '/') return FS_ERR_INVALID_ARG;
    fs_ntree_node_t *cur = g_vfs_tree.root;
    if (strcmp(abs_path, "/") == 0) {
        *out_node = cur;
        return FS_OK;
    }

    char copy[VFS_PATH_MAX];
    strlcpy(copy, abs_path, sizeof(copy));

    char *save = NULL;
    char *tok = strtok_r(copy, "/", &save);
    while (tok) {
        vfs_inode_t *cur_ino = node_inode(cur);
        if (!cur_ino || cur_ino->type != VFS_NODE_DIR) {
            return FS_ERR_NOT_DIR;
        }
        if (!user_check_perm(cred.uid, cred.gid, cur_ino->uid, cur_ino->gid,
                             cur_ino->mode, PERM_X)) {
            return FS_ERR_PERMISSION;
        }
        fs_ntree_node_t *child = find_child_locked(cur, tok);
        if (!child) {
            return FS_ERR_NOT_FOUND;
        }
        cur = child;
        tok = strtok_r(NULL, "/", &save);
    }
    *out_node = cur;
    return FS_OK;
}

static fs_status_t lookup_parent_locked(vfs_cred_t cred, const char *abs_path,
                                        fs_ntree_node_t **out_parent,
                                        char out_leaf[VFS_NAME_MAX]) {
    if (!abs_path || abs_path[0] != '/' || strcmp(abs_path, "/") == 0) {
        return FS_ERR_INVALID_ARG;
    }

    const char *slash = strrchr(abs_path, '/');
    if (!slash || slash[1] == '\0') return FS_ERR_INVALID_ARG;
    if (strlen(slash + 1) >= VFS_NAME_MAX) return FS_ERR_OVERFLOW;
    strlcpy(out_leaf, slash + 1, VFS_NAME_MAX);

    char parent_path[VFS_PATH_MAX];
    if (slash == abs_path) {
        parent_path[0] = '/';
        parent_path[1] = '\0';
    } else {
        size_t plen = (size_t)(slash - abs_path);
        if (plen >= sizeof(parent_path)) return FS_ERR_OVERFLOW;
        memcpy(parent_path, abs_path, plen);
        parent_path[plen] = '\0';
    }

    fs_ntree_node_t *parent = NULL;
    fs_status_t st = lookup_node_locked(cred, parent_path, &parent);
    if (st != FS_OK) return st;

    vfs_inode_t *pino = node_inode(parent);
    if (!pino || pino->type != VFS_NODE_DIR) return FS_ERR_NOT_DIR;

    *out_parent = parent;
    return FS_OK;
}

static void fill_stat_locked(const vfs_inode_t *ino, vfs_stat_t *out) {
    memset(out, 0, sizeof(*out));
    out->ino      = ino->ino;
    out->type     = ino->type;
    out->mode     = ino->mode;
    out->uid      = ino->uid;
    out->gid      = ino->gid;
    out->ctime_ms = ino->ctime_ms;
    out->mtime_ms = ino->mtime_ms;
    if (ino->type == VFS_NODE_FILE) {
        out->size = fs_array_len(&ino->data);
        if (out->size > 0U && ino->data.data) {
            out->crc32 = fs_crc32(ino->data.data, out->size);
        }
    }
}

void vfs_init(void) {
    fs_rwlock_init(&g_vfs_lock);
    fs_ntree_init(&g_vfs_tree, sizeof(vfs_inode_t), kmem_allocator());
    g_next_ino = 1ULL;

    g_vfs_tree.root = create_node_locked(NULL, "/", VFS_NODE_DIR, UID_ROOT, GID_ROOT, 0755U);
    g_vfs_ready = true;

    vfs_cred_t root = { UID_ROOT, GID_ROOT };
    vfs_mkdir(root, "/", "/bin",  0755U);
    vfs_mkdir(root, "/", "/dev",  0755U);
    vfs_mkdir(root, "/", "/etc",  0755U);
    vfs_mkdir(root, "/", "/home", 0755U);
    vfs_mkdir(root, "/", "/proc", 0555U);
    vfs_mkdir(root, "/", "/tmp",  0777U);
    vfs_mkdir(root, "/", "/var",  0755U);
    vfs_mkdir(root, "/", "/var/log", 0755U);

    static const char motd[] =
        "Welcome to FSK (FreeStanding Kernel) v0.1 x86_64!\n"
        "Built exclusively on freestanding_lib (zero host libc).\n"
        "Type 'help' for available commands, 'demo-coop' for multitasking/IPC demo.\n";
    vfs_write_system_file("/etc/motd", motd, sizeof(motd) - 1U, UID_ROOT, GID_ROOT, 0644U);

    static const char hostname[] = "fsk-node0\n";
    vfs_write_system_file("/etc/hostname", hostname, sizeof(hostname) - 1U, UID_ROOT, GID_ROOT, 0644U);

    static const char osrel[] =
        "NAME=\"FSK - FreeStanding Kernel\"\n"
        "VERSION=\"0.1.0-monolith\"\n"
        "ARCH=\"x86_64\"\n"
        "RUNTIME=\"freestanding_lib (pure freestanding C11/gnu11)\"\n";
    vfs_write_system_file("/etc/os-release", osrel, sizeof(osrel) - 1U, UID_ROOT, GID_ROOT, 0644U);

    static const char readme[] =
        "FSK Quick Guide\n"
        "===============\n"
        "- Filesystem: ls, cd, pwd, cat, write, touch, mkdir, rm, cp, mv, stat, tree, grep, wc, hexdump, chmod, chown\n"
        "- Users:      whoami, id, users, useradd, userdel, passwd, su, logout\n"
        "- Processes:  ps, kill, nice, sleep, spawn, demo-coop, cmd1 | cmd2, cmd &, cmd > file\n"
        "- IPC & I/O:  ipc, io, vga, dmesg, cpuinfo, meminfo, cat /proc/procs, cat /dev/ioctrl0\n";
    vfs_write_system_file("/home/guest/README.txt", readme, sizeof(readme) - 1U, 1000U, 1000U, 0644U);
}

void vfs_mount_devices(void) {
    fs_rwlock_write_lock(&g_vfs_lock);
    vfs_cred_t root = { UID_ROOT, GID_ROOT };
    fs_ntree_node_t *dev_dir = NULL;
    if (lookup_node_locked(root, "/dev", &dev_dir) == FS_OK) {
        size_t n = io_device_count();
        for (size_t i = 0U; i < n; i++) {
            io_device_t *dev = io_device_at(i);
            if (!dev || find_child_locked(dev_dir, dev->name) != NULL) continue;
            uint16_t mode = (strcmp(dev->name, "ioctrl0") == 0) ? 0644U : 0666U;
            fs_ntree_node_t *dn = create_node_locked(dev_dir, dev->name,
                                                     VFS_NODE_CHARDEV,
                                                     UID_ROOT, GID_ROOT, mode);
            if (dn) {
                node_inode(dn)->device = dev;
            }
        }
    }
    fs_rwlock_write_unlock(&g_vfs_lock);
}

fs_status_t vfs_register_proc_file(const char *name, vfs_proc_gen_fn gen, void *ctx) {
    if (!g_vfs_ready || !name || !gen) return FS_ERR_INVALID_ARG;
    fs_rwlock_write_lock(&g_vfs_lock);
    vfs_cred_t root = { UID_ROOT, GID_ROOT };
    fs_ntree_node_t *proc_dir = NULL;
    fs_status_t st = lookup_node_locked(root, "/proc", &proc_dir);
    if (st == FS_OK) {
        if (find_child_locked(proc_dir, name) != NULL) {
            st = FS_ERR_EXISTS;
        } else {
            fs_ntree_node_t *pn = create_node_locked(proc_dir, name, VFS_NODE_PROC,
                                                     UID_ROOT, GID_ROOT, 0444U);
            if (!pn) {
                st = FS_ERR_NO_MEM;
            } else {
                vfs_inode_t *ino = node_inode(pn);
                ino->proc_gen = gen;
                ino->proc_ctx = ctx;
            }
        }
    }
    fs_rwlock_write_unlock(&g_vfs_lock);
    return st;
}

fs_status_t vfs_write_system_file(const char *abs_path, const void *data, size_t len,
                                  uint32_t uid, uint32_t gid, uint16_t mode) {
    if (!g_vfs_ready || !abs_path) return FS_ERR_INVALID_ARG;
    vfs_cred_t root = { UID_ROOT, GID_ROOT };

    /* Ensure parent exists for nested bootstrap paths like /home/guest/README.txt */
    const char *slash = strrchr(abs_path, '/');
    if (slash && slash != abs_path) {
        char pdir[VFS_PATH_MAX];
        size_t plen = (size_t)(slash - abs_path);
        if (plen < sizeof(pdir)) {
            memcpy(pdir, abs_path, plen);
            pdir[plen] = '\0';
            vfs_mkdir(root, "/", pdir, 0755U);
        }
    }

    vfs_file_t *f = NULL;
    fs_status_t st = vfs_open(root, "/", abs_path,
                              VFS_O_WRONLY | VFS_O_CREAT | VFS_O_TRUNC, mode, &f);
    if (st != FS_OK) return st;
    if (data && len > 0U) {
        vfs_write(f, data, len);
    }
    vfs_close(f);
    vfs_chown(root, "/", abs_path, uid, gid);
    vfs_chmod(root, "/", abs_path, mode);
    return FS_OK;
}

fs_status_t vfs_open(vfs_cred_t cred, const char *cwd, const char *path,
                     uint32_t flags, uint16_t mode, vfs_file_t **out_file) {
    if (!g_vfs_ready || !path || !out_file) return FS_ERR_INVALID_ARG;
    char abs[VFS_PATH_MAX];
    fs_status_t st = vfs_normalize_path(cwd, path, abs, sizeof(abs));
    if (st != FS_OK) return st;

    bool want_write = (flags & VFS_O_WRONLY) != 0U;
    bool want_read  = (flags & VFS_O_RDONLY) != 0U || !want_write;

    fs_rwlock_write_lock(&g_vfs_lock);
    fs_ntree_node_t *node = NULL;
    st = lookup_node_locked(cred, abs, &node);

    if (st == FS_ERR_NOT_FOUND && (flags & VFS_O_CREAT) != 0U) {
        fs_ntree_node_t *parent = NULL;
        char leaf[VFS_NAME_MAX];
        st = lookup_parent_locked(cred, abs, &parent, leaf);
        if (st == FS_OK) {
            vfs_inode_t *pino = node_inode(parent);
            if (!user_check_perm(cred.uid, cred.gid, pino->uid, pino->gid,
                                 pino->mode, PERM_W | PERM_X)) {
                st = FS_ERR_PERMISSION;
            } else {
                node = create_node_locked(parent, leaf, VFS_NODE_FILE,
                                          cred.uid, cred.gid,
                                          mode ? mode : 0644U);
                st = node ? FS_OK : FS_ERR_NO_MEM;
            }
        }
    }

    if (st != FS_OK) {
        fs_rwlock_write_unlock(&g_vfs_lock);
        return st;
    }

    vfs_inode_t *ino = node_inode(node);
    if (ino->type == VFS_NODE_DIR && want_write) {
        fs_rwlock_write_unlock(&g_vfs_lock);
        return FS_ERR_IS_DIR;
    }

    uint16_t req = 0U;
    if (want_read)  req |= PERM_R;
    if (want_write) req |= PERM_W;
    if (!user_check_perm(cred.uid, cred.gid, ino->uid, ino->gid, ino->mode, req)) {
        fs_rwlock_write_unlock(&g_vfs_lock);
        return FS_ERR_PERMISSION;
    }

    if (ino->type == VFS_NODE_FILE && (flags & VFS_O_TRUNC) != 0U && want_write) {
        fs_array_clear(&ino->data);
        ino->mtime_ms = pit_uptime_ms();
    }

    vfs_file_t *f = (vfs_file_t *)calloc(1U, sizeof(vfs_file_t));
    if (!f) {
        fs_rwlock_write_unlock(&g_vfs_lock);
        return FS_ERR_NO_MEM;
    }

    f->kind   = VFS_FD_INODE;
    f->flags  = flags;
    f->inode  = ino;
    f->offset = (ino->type == VFS_NODE_FILE && (flags & VFS_O_APPEND) != 0U)
                    ? fs_array_len(&ino->data)
                    : 0U;
    fs_ref_init(&f->refs, 1U);
    fs_ref_inc(&ino->refs);

    vfs_proc_gen_fn proc_gen = (ino->type == VFS_NODE_PROC) ? ino->proc_gen : NULL;
    void           *proc_ctx = (ino->type == VFS_NODE_PROC) ? ino->proc_ctx : NULL;
    fs_rwlock_write_unlock(&g_vfs_lock);

    /* Generate /proc snapshot OUTSIDE the VFS lock to avoid lock inversion */
    if (proc_gen) {
        char *snap = (char *)malloc(4096U);
        if (snap) {
            f->proc_snap     = snap;
            f->proc_snap_len = proc_gen(snap, 4096U, proc_ctx);
        }
    }

    *out_file = f;
    return FS_OK;
}

vfs_file_t *vfs_wrap_pipe(ipc_pipe_t *pipe, bool is_writer) {
    if (!pipe) return NULL;
    vfs_file_t *f = (vfs_file_t *)calloc(1U, sizeof(vfs_file_t));
    if (!f) return NULL;
    f->kind           = VFS_FD_PIPE;
    f->flags          = is_writer ? VFS_O_WRONLY : VFS_O_RDONLY;
    f->pipe           = pipe;
    f->pipe_is_writer = is_writer;
    fs_ref_init(&f->refs, 1U);
    return f;
}

vfs_file_t *vfs_file_retain(vfs_file_t *f) {
    if (!f) return NULL;
    fs_ref_inc(&f->refs);
    return f;
}

void vfs_close(vfs_file_t *f) {
    if (!f) return;
    if (!fs_ref_dec(&f->refs)) {
        return;
    }
    if (f->kind == VFS_FD_PIPE && f->pipe) {
        ipc_pipe_close_end(f->pipe, f->pipe_is_writer);
    } else if (f->inode) {
        fs_ref_dec(&f->inode->refs);
    }
    if (f->proc_snap) {
        free(f->proc_snap);
    }
    free(f);
}

ptrdiff_t vfs_read(vfs_file_t *f, void *buf, size_t len) {
    if (!f || (!buf && len > 0U)) return (ptrdiff_t)FS_ERR_INVALID_ARG;
    if (f->kind == VFS_FD_PIPE) {
        return ipc_pipe_read(f->pipe, buf, len);
    }
    if (!f->inode) return (ptrdiff_t)FS_ERR_BAD_FD;

    if (f->inode->type == VFS_NODE_CHARDEV) {
        ptrdiff_t n = io_dev_read(f->inode->device, buf, len, f->offset);
        if (n > 0) f->offset += (size_t)n;
        return n;
    }
    if (f->inode->type == VFS_NODE_PROC) {
        if (!f->proc_snap || f->offset >= f->proc_snap_len) return 0;
        size_t take = FS_MIN(len, f->proc_snap_len - f->offset);
        memcpy(buf, f->proc_snap + f->offset, take);
        f->offset += take;
        return (ptrdiff_t)take;
    }
    if (f->inode->type == VFS_NODE_DIR) {
        return (ptrdiff_t)FS_ERR_IS_DIR;
    }

    fs_rwlock_read_lock(&g_vfs_lock);
    size_t flen = fs_array_len(&f->inode->data);
    if (f->offset >= flen) {
        fs_rwlock_read_unlock(&g_vfs_lock);
        return 0;
    }
    size_t take = FS_MIN(len, flen - f->offset);
    memcpy(buf, (uint8_t *)fs_array_data(&f->inode->data) + f->offset, take);
    f->offset += take;
    fs_rwlock_read_unlock(&g_vfs_lock);
    return (ptrdiff_t)take;
}

ptrdiff_t vfs_write(vfs_file_t *f, const void *buf, size_t len) {
    if (!f || (!buf && len > 0U)) return (ptrdiff_t)FS_ERR_INVALID_ARG;
    if (f->kind == VFS_FD_PIPE) {
        return ipc_pipe_write(f->pipe, buf, len);
    }
    if (!f->inode) return (ptrdiff_t)FS_ERR_BAD_FD;
    if ((f->flags & VFS_O_WRONLY) == 0U) return (ptrdiff_t)FS_ERR_PERMISSION;

    if (f->inode->type == VFS_NODE_CHARDEV) {
        ptrdiff_t n = io_dev_write(f->inode->device, buf, len, f->offset);
        if (n > 0) f->offset += (size_t)n;
        return n;
    }
    if (f->inode->type != VFS_NODE_FILE) {
        return (ptrdiff_t)FS_ERR_UNSUPPORTED;
    }

    fs_rwlock_write_lock(&g_vfs_lock);
    if ((f->flags & VFS_O_APPEND) != 0U) {
        f->offset = fs_array_len(&f->inode->data);
    }
    size_t needed = f->offset + len;
    if (needed > fs_array_len(&f->inode->data)) {
        fs_status_t st = fs_array_resize(&f->inode->data, needed);
        if (st != FS_OK) {
            fs_rwlock_write_unlock(&g_vfs_lock);
            return (ptrdiff_t)st;
        }
    }
    if (len > 0U) {
        memcpy((uint8_t *)fs_array_data(&f->inode->data) + f->offset, buf, len);
        f->offset += len;
    }
    f->inode->mtime_ms = pit_uptime_ms();
    fs_rwlock_write_unlock(&g_vfs_lock);
    return (ptrdiff_t)len;
}

fs_status_t vfs_seek(vfs_file_t *f, ptrdiff_t offset, int whence, size_t *out_pos) {
    if (!f || f->kind != VFS_FD_INODE || !f->inode) return FS_ERR_UNSUPPORTED;
    size_t base = 0U;
    size_t size = (f->inode->type == VFS_NODE_FILE) ? fs_array_len(&f->inode->data)
                  : (f->inode->type == VFS_NODE_PROC ? f->proc_snap_len : 0U);
    if (whence == VFS_SEEK_SET)      base = 0U;
    else if (whence == VFS_SEEK_CUR) base = f->offset;
    else if (whence == VFS_SEEK_END) base = size;
    else return FS_ERR_INVALID_ARG;

    ptrdiff_t target = (ptrdiff_t)base + offset;
    if (target < 0) return FS_ERR_OUT_OF_RANGE;
    f->offset = (size_t)target;
    if (out_pos) *out_pos = f->offset;
    return FS_OK;
}

fs_status_t vfs_ioctl(vfs_file_t *f, uint32_t req, uintptr_t arg) {
    if (!f || f->kind != VFS_FD_INODE || !f->inode) return FS_ERR_BAD_FD;
    if (f->inode->type != VFS_NODE_CHARDEV || !f->inode->device) {
        return FS_ERR_UNSUPPORTED;
    }
    return io_dev_ioctl(f->inode->device, req, arg);
}

fs_status_t vfs_stat(vfs_cred_t cred, const char *cwd, const char *path, vfs_stat_t *out) {
    if (!g_vfs_ready || !path || !out) return FS_ERR_INVALID_ARG;
    char abs[VFS_PATH_MAX];
    fs_status_t st = vfs_normalize_path(cwd, path, abs, sizeof(abs));
    if (st != FS_OK) return st;

    fs_rwlock_read_lock(&g_vfs_lock);
    fs_ntree_node_t *node = NULL;
    st = lookup_node_locked(cred, abs, &node);
    if (st == FS_OK) {
        fill_stat_locked(node_inode(node), out);
    }
    fs_rwlock_read_unlock(&g_vfs_lock);
    return st;
}

fs_status_t vfs_mkdir(vfs_cred_t cred, const char *cwd, const char *path, uint16_t mode) {
    if (!g_vfs_ready || !path) return FS_ERR_INVALID_ARG;
    char abs[VFS_PATH_MAX];
    fs_status_t st = vfs_normalize_path(cwd, path, abs, sizeof(abs));
    if (st != FS_OK) return st;

    fs_rwlock_write_lock(&g_vfs_lock);
    fs_ntree_node_t *parent = NULL;
    char leaf[VFS_NAME_MAX];
    st = lookup_parent_locked(cred, abs, &parent, leaf);
    if (st == FS_OK) {
        vfs_inode_t *pino = node_inode(parent);
        if (!user_check_perm(cred.uid, cred.gid, pino->uid, pino->gid,
                             pino->mode, PERM_W | PERM_X)) {
            st = FS_ERR_PERMISSION;
        } else if (find_child_locked(parent, leaf) != NULL) {
            st = FS_ERR_EXISTS;
        } else {
            fs_ntree_node_t *dn = create_node_locked(parent, leaf, VFS_NODE_DIR,
                                                     cred.uid, cred.gid,
                                                     mode ? mode : 0755U);
            st = dn ? FS_OK : FS_ERR_NO_MEM;
        }
    }
    fs_rwlock_write_unlock(&g_vfs_lock);
    return st;
}

fs_status_t vfs_rmdir(vfs_cred_t cred, const char *cwd, const char *path) {
    if (!g_vfs_ready || !path) return FS_ERR_INVALID_ARG;
    char abs[VFS_PATH_MAX];
    fs_status_t st = vfs_normalize_path(cwd, path, abs, sizeof(abs));
    if (st != FS_OK) return st;
    if (strcmp(abs, "/") == 0) return FS_ERR_BUSY;

    fs_rwlock_write_lock(&g_vfs_lock);
    fs_ntree_node_t *node = NULL;
    st = lookup_node_locked(cred, abs, &node);
    if (st == FS_OK) {
        vfs_inode_t *ino  = node_inode(node);
        vfs_inode_t *pino = node->parent ? node_inode(node->parent) : NULL;
        if (ino->type != VFS_NODE_DIR) {
            st = FS_ERR_NOT_DIR;
        } else if (node->first_child != NULL) {
            st = FS_ERR_NOT_EMPTY;
        } else if (!pino || !user_check_perm(cred.uid, cred.gid, pino->uid, pino->gid,
                                             pino->mode, PERM_W | PERM_X)) {
            st = FS_ERR_PERMISSION;
        } else {
            fs_ntree_destroy_subtree(&g_vfs_tree, node);
            st = FS_OK;
        }
    }
    fs_rwlock_write_unlock(&g_vfs_lock);
    return st;
}

fs_status_t vfs_unlink(vfs_cred_t cred, const char *cwd, const char *path) {
    if (!g_vfs_ready || !path) return FS_ERR_INVALID_ARG;
    char abs[VFS_PATH_MAX];
    fs_status_t st = vfs_normalize_path(cwd, path, abs, sizeof(abs));
    if (st != FS_OK) return st;

    fs_rwlock_write_lock(&g_vfs_lock);
    fs_ntree_node_t *node = NULL;
    st = lookup_node_locked(cred, abs, &node);
    if (st == FS_OK) {
        vfs_inode_t *ino  = node_inode(node);
        vfs_inode_t *pino = node->parent ? node_inode(node->parent) : NULL;
        if (ino->type == VFS_NODE_DIR) {
            st = FS_ERR_IS_DIR;
        } else if (ino->type == VFS_NODE_PROC || ino->type == VFS_NODE_CHARDEV) {
            st = FS_ERR_PERMISSION;
        } else if (!pino || !user_check_perm(cred.uid, cred.gid, pino->uid, pino->gid,
                                             pino->mode, PERM_W | PERM_X)) {
            st = FS_ERR_PERMISSION;
        } else {
            fs_array_destroy(&ino->data);
            fs_ntree_destroy_subtree(&g_vfs_tree, node);
            st = FS_OK;
        }
    }
    fs_rwlock_write_unlock(&g_vfs_lock);
    return st;
}

fs_status_t vfs_rename(vfs_cred_t cred, const char *cwd,
                       const char *old_path, const char *new_path) {
    if (!g_vfs_ready || !old_path || !new_path) return FS_ERR_INVALID_ARG;
    char old_abs[VFS_PATH_MAX], new_abs[VFS_PATH_MAX];
    fs_status_t st = vfs_normalize_path(cwd, old_path, old_abs, sizeof(old_abs));
    if (st != FS_OK) return st;
    st = vfs_normalize_path(cwd, new_path, new_abs, sizeof(new_abs));
    if (st != FS_OK) return st;
    if (strcmp(old_abs, "/") == 0 || strcmp(new_abs, "/") == 0) return FS_ERR_BUSY;

    fs_rwlock_write_lock(&g_vfs_lock);
    fs_ntree_node_t *src = NULL;
    st = lookup_node_locked(cred, old_abs, &src);
    if (st == FS_OK) {
        fs_ntree_node_t *dst_parent = NULL;
        char new_leaf[VFS_NAME_MAX];
        st = lookup_parent_locked(cred, new_abs, &dst_parent, new_leaf);
        if (st == FS_OK) {
            vfs_inode_t *src_parent_ino = src->parent ? node_inode(src->parent) : NULL;
            vfs_inode_t *dst_parent_ino = node_inode(dst_parent);
            if (!src_parent_ino ||
                !user_check_perm(cred.uid, cred.gid, src_parent_ino->uid, src_parent_ino->gid,
                                 src_parent_ino->mode, PERM_W | PERM_X) ||
                !user_check_perm(cred.uid, cred.gid, dst_parent_ino->uid, dst_parent_ino->gid,
                                 dst_parent_ino->mode, PERM_W | PERM_X)) {
                st = FS_ERR_PERMISSION;
            } else if (find_child_locked(dst_parent, new_leaf) != NULL) {
                st = FS_ERR_EXISTS;
            } else {
                fs_ntree_detach(&g_vfs_tree, src);
                strlcpy(node_inode(src)->name, new_leaf, VFS_NAME_MAX);
                fs_ntree_attach_child(dst_parent, src);
                node_inode(src)->mtime_ms = pit_uptime_ms();
                st = FS_OK;
            }
        }
    }
    fs_rwlock_write_unlock(&g_vfs_lock);
    return st;
}

fs_status_t vfs_chmod(vfs_cred_t cred, const char *cwd, const char *path, uint16_t mode) {
    if (!g_vfs_ready || !path) return FS_ERR_INVALID_ARG;
    char abs[VFS_PATH_MAX];
    fs_status_t st = vfs_normalize_path(cwd, path, abs, sizeof(abs));
    if (st != FS_OK) return st;

    fs_rwlock_write_lock(&g_vfs_lock);
    fs_ntree_node_t *node = NULL;
    st = lookup_node_locked(cred, abs, &node);
    if (st == FS_OK) {
        vfs_inode_t *ino = node_inode(node);
        if (cred.uid != UID_ROOT && cred.uid != ino->uid) {
            st = FS_ERR_PERMISSION;
        } else {
            ino->mode     = (uint16_t)(mode & 0777U);
            ino->mtime_ms = pit_uptime_ms();
        }
    }
    fs_rwlock_write_unlock(&g_vfs_lock);
    return st;
}

fs_status_t vfs_chown(vfs_cred_t cred, const char *cwd, const char *path,
                      uint32_t uid, uint32_t gid) {
    if (!g_vfs_ready || !path) return FS_ERR_INVALID_ARG;
    if (cred.uid != UID_ROOT) return FS_ERR_PERMISSION;

    char abs[VFS_PATH_MAX];
    fs_status_t st = vfs_normalize_path(cwd, path, abs, sizeof(abs));
    if (st != FS_OK) return st;

    fs_rwlock_write_lock(&g_vfs_lock);
    fs_ntree_node_t *node = NULL;
    st = lookup_node_locked(cred, abs, &node);
    if (st == FS_OK) {
        vfs_inode_t *ino = node_inode(node);
        ino->uid      = uid;
        ino->gid      = gid;
        ino->mtime_ms = pit_uptime_ms();
    }
    fs_rwlock_write_unlock(&g_vfs_lock);
    return st;
}

fs_status_t vfs_readdir(vfs_cred_t cred, const char *cwd, const char *path,
                        vfs_dir_visit_fn fn, void *ctx) {
    if (!g_vfs_ready || !path || !fn) return FS_ERR_INVALID_ARG;
    char abs[VFS_PATH_MAX];
    fs_status_t st = vfs_normalize_path(cwd, path, abs, sizeof(abs));
    if (st != FS_OK) return st;

    fs_rwlock_read_lock(&g_vfs_lock);
    fs_ntree_node_t *dir = NULL;
    st = lookup_node_locked(cred, abs, &dir);
    if (st == FS_OK) {
        vfs_inode_t *dino = node_inode(dir);
        if (dino->type != VFS_NODE_DIR) {
            st = FS_ERR_NOT_DIR;
        } else if (!user_check_perm(cred.uid, cred.gid, dino->uid, dino->gid,
                                    dino->mode, PERM_R | PERM_X)) {
            st = FS_ERR_PERMISSION;
        } else {
            for (fs_ntree_node_t *c = dir->first_child; c != NULL; c = c->next_sibling) {
                vfs_inode_t *cino = node_inode(c);
                vfs_stat_t cst;
                fill_stat_locked(cino, &cst);
                if (!fn(cino->name, &cst, ctx)) {
                    break;
                }
            }
        }
    }
    fs_rwlock_read_unlock(&g_vfs_lock);
    return st;
}
