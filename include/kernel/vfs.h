#ifndef FSK_VFS_H
#define FSK_VFS_H

#include "freestanding.h"
#include "kernel/io.h"

#define VFS_NAME_MAX 64U
#define VFS_PATH_MAX 256U

/* Open flags */
#define VFS_O_RDONLY FS_BIT32(0)
#define VFS_O_WRONLY FS_BIT32(1)
#define VFS_O_RDWR   (VFS_O_RDONLY | VFS_O_WRONLY)
#define VFS_O_CREAT  FS_BIT32(2)
#define VFS_O_TRUNC  FS_BIT32(3)
#define VFS_O_APPEND FS_BIT32(4)

/* Seek modes */
#define VFS_SEEK_SET 0
#define VFS_SEEK_CUR 1
#define VFS_SEEK_END 2

typedef enum vfs_node_type {
    VFS_NODE_FILE    = 0,
    VFS_NODE_DIR     = 1,
    VFS_NODE_CHARDEV = 2,
    VFS_NODE_PROC    = 3
} vfs_node_type_t;

typedef enum vfs_fd_kind {
    VFS_FD_INODE = 0,
    VFS_FD_PIPE  = 1
} vfs_fd_kind_t;

typedef struct vfs_cred {
    uint32_t uid;
    uint32_t gid;
} vfs_cred_t;

typedef size_t (*vfs_proc_gen_fn)(char *buf, size_t cap, void *ctx);

typedef struct vfs_inode {
    uint64_t         ino;
    char             name[VFS_NAME_MAX];
    vfs_node_type_t  type;
    uint16_t         mode; /* 0755, 0644, etc. */
    uint32_t         uid;
    uint32_t         gid;
    uint64_t         ctime_ms;
    uint64_t         mtime_ms;
    fs_refcount_t    refs;
    fs_array_t       data;      /* VFS_NODE_FILE byte storage */
    io_device_t     *device;    /* VFS_NODE_CHARDEV */
    vfs_proc_gen_fn  proc_gen;  /* VFS_NODE_PROC */
    void            *proc_ctx;
    fs_ntree_node_t *tree_node; /* back-pointer to directory tree node */
} vfs_inode_t;

typedef struct vfs_stat {
    uint64_t        ino;
    vfs_node_type_t type;
    uint16_t        mode;
    uint32_t        uid;
    uint32_t        gid;
    size_t          size;
    uint32_t        crc32;
    uint64_t        ctime_ms;
    uint64_t        mtime_ms;
} vfs_stat_t;

/* Forward-declared pipe operations (implemented in ipc.c) */
typedef struct ipc_pipe ipc_pipe_t;

typedef struct vfs_file {
    vfs_fd_kind_t kind;
    uint32_t      flags;
    size_t        offset;
    fs_refcount_t refs;
    vfs_inode_t  *inode;
    ipc_pipe_t   *pipe;
    bool          pipe_is_writer;
    /* Cached dynamic /proc content snapshot */
    char         *proc_snap;
    size_t        proc_snap_len;
} vfs_file_t;

typedef bool (*vfs_dir_visit_fn)(const char *name, const vfs_stat_t *st, void *ctx);

void        vfs_init(void);
void        vfs_mount_devices(void);
void        vfs_mount_procfs(void);

fs_status_t vfs_normalize_path(const char *cwd, const char *input,
                               char *out_path, size_t out_cap);

fs_status_t vfs_open(vfs_cred_t cred, const char *cwd, const char *path,
                     uint32_t flags, uint16_t mode, vfs_file_t **out_file);
vfs_file_t *vfs_file_retain(vfs_file_t *f);
void        vfs_close(vfs_file_t *f);

ptrdiff_t   vfs_read(vfs_file_t *f, void *buf, size_t len);
ptrdiff_t   vfs_write(vfs_file_t *f, const void *buf, size_t len);
fs_status_t vfs_seek(vfs_file_t *f, ptrdiff_t offset, int whence, size_t *out_pos);
fs_status_t vfs_ioctl(vfs_file_t *f, uint32_t req, uintptr_t arg);

fs_status_t vfs_stat(vfs_cred_t cred, const char *cwd, const char *path, vfs_stat_t *out);
fs_status_t vfs_mkdir(vfs_cred_t cred, const char *cwd, const char *path, uint16_t mode);
fs_status_t vfs_rmdir(vfs_cred_t cred, const char *cwd, const char *path);
fs_status_t vfs_unlink(vfs_cred_t cred, const char *cwd, const char *path);
fs_status_t vfs_rename(vfs_cred_t cred, const char *cwd, const char *old_path, const char *new_path);
fs_status_t vfs_chmod(vfs_cred_t cred, const char *cwd, const char *path, uint16_t mode);
fs_status_t vfs_chown(vfs_cred_t cred, const char *cwd, const char *path, uint32_t uid, uint32_t gid);
fs_status_t vfs_readdir(vfs_cred_t cred, const char *cwd, const char *path,
                        vfs_dir_visit_fn fn, void *ctx);

/* Kernel-internal helpers for populating /dev, /proc, /etc */
fs_status_t vfs_register_proc_file(const char *name, vfs_proc_gen_fn gen, void *ctx);
fs_status_t vfs_write_system_file(const char *abs_path, const void *data, size_t len,
                                  uint32_t uid, uint32_t gid, uint16_t mode);
vfs_file_t *vfs_wrap_pipe(ipc_pipe_t *pipe, bool is_writer);

#endif /* FSK_VFS_H */
