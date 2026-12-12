#include "kernel/shell.h"
#include "kernel/arch.h"
#include "kernel/kmem.h"
#include "kernel/console.h"
#include "kernel/vga.h"
#include "kernel/io.h"
#include "kernel/klog.h"
#include "kernel/vfs.h"
#include "kernel/user.h"
#include "kernel/proc.h"
#include "kernel/sync.h"
#include "kernel/ipc.h"

/* =========================================================================
 * Helper Utilities
 * ========================================================================= */
static void format_mode_str(vfs_node_type_t type, uint16_t mode, char out[11]) {
    out[0] = (type == VFS_NODE_DIR)     ? 'd'
           : (type == VFS_NODE_CHARDEV) ? 'c'
           : (type == VFS_NODE_PROC)    ? 'p' : '-';
    out[1] = (mode & 0400U) ? 'r' : '-';
    out[2] = (mode & 0200U) ? 'w' : '-';
    out[3] = (mode & 0100U) ? 'x' : '-';
    out[4] = (mode & 0040U) ? 'r' : '-';
    out[5] = (mode & 0020U) ? 'w' : '-';
    out[6] = (mode & 0010U) ? 'x' : '-';
    out[7] = (mode & 0004U) ? 'r' : '-';
    out[8] = (mode & 0002U) ? 'w' : '-';
    out[9] = (mode & 0001U) ? 'x' : '-';
    out[10] = '\0';
}

static int dump_file_to_stdout(const char *path) {
    proc_t *cur = proc_current();
    vfs_cred_t cred = proc_current_cred();
    vfs_file_t *f = NULL;
    fs_status_t st = vfs_open(cred, cur ? cur->cwd : "/", path, VFS_O_RDONLY, 0, &f);
    if (st != FS_OK) {
        proc_fd_printf(2, "cat: %s: %s\n", path, fs_status_str(st));
        return 1;
    }
    char buf[512];
    for (;;) {
        ptrdiff_t n = vfs_read(f, buf, sizeof(buf));
        if (n < 0) {
            proc_fd_printf(2, "cat: %s: %s\n", path, fs_status_str((fs_status_t)n));
            vfs_close(f);
            return 1;
        }
        if (n == 0) break;
        proc_fd_write(1, buf, (size_t)n);
    }
    vfs_close(f);
    return 0;
}

static char *read_entire_stream(int fd, size_t *out_len) {
    fs_array_t data;
    fs_array_init(&data, sizeof(char), kmem_allocator());
    char chunk[256];
    for (;;) {
        ptrdiff_t n = proc_fd_read(fd, chunk, sizeof(chunk));
        if (n <= 0) break;
        fs_array_append_slice(&data, chunk, (size_t)n);
        if (fs_array_len(&data) >= 65536U) break;
    }
    char nul = '\0';
    fs_array_push_back(&data, &nul);
    size_t len = fs_array_len(&data) - 1U;
    char *result = (char *)malloc(len + 1U);
    if (result) {
        memcpy(result, fs_array_data(&data), len + 1U);
    }
    fs_array_destroy(&data);
    if (out_len) *out_len = len;
    return result;
}

/* =========================================================================
 * System & General Commands
 * ========================================================================= */
static int cmd_help(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(argc); FS_UNUSED_ARG(argv); FS_UNUSED_ARG(sh);
    size_t count = 0U;
    const cmd_entry_t *tbl = shell_command_table(&count);
    proc_fd_printf(1, "FSK Terminal Commands (supports | pipes, >, >>, <, ;, &&, ||, &):\n");
    for (size_t i = 0U; i < count; i++) {
        proc_fd_printf(1, "  %-12s %-24s %s\n", tbl[i].name, tbl[i].usage, tbl[i].summary);
    }
    return 0;
}

static int cmd_echo(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(sh);
    for (int i = 1; i < argc; i++) {
        if (i > 1) proc_fd_write(1, " ", 1U);
        proc_fd_write(1, argv[i], strlen(argv[i]));
    }
    proc_fd_write(1, "\n", 1U);
    return 0;
}

static int cmd_clear(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(argc); FS_UNUSED_ARG(argv); FS_UNUSED_ARG(sh);
    console_clear();
    return 0;
}

static int cmd_uname(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(sh);
    if (argc > 1 && strcmp(argv[1], "-a") == 0) {
        proc_fd_printf(1, "FSK fsk-node0 0.1.0-monolith x86_64 freestanding_lib\n");
    } else {
        proc_fd_printf(1, "FSK\n");
    }
    return 0;
}

static int cmd_uptime(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(argc); FS_UNUSED_ARG(argv); FS_UNUSED_ARG(sh);
    return dump_file_to_stdout("/proc/uptime");
}

static int cmd_cpuinfo(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(argc); FS_UNUSED_ARG(argv); FS_UNUSED_ARG(sh);
    return dump_file_to_stdout("/proc/cpuinfo");
}

static int cmd_meminfo(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(argc); FS_UNUSED_ARG(argv); FS_UNUSED_ARG(sh);
    return dump_file_to_stdout("/proc/meminfo");
}

static int cmd_dmesg(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(argc); FS_UNUSED_ARG(argv); FS_UNUSED_ARG(sh);
    return dump_file_to_stdout("/dev/klog");
}

static int cmd_history(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(argc); FS_UNUSED_ARG(argv);
    if (!sh) return 1;
    for (size_t i = 0U; i < sh->hist_count; i++) {
        proc_fd_printf(1, "%3zu  %s\n", i + 1U, sh->history[i]);
    }
    return 0;
}

static int cmd_env(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(argc); FS_UNUSED_ARG(argv);
    if (!sh) return 1;
    for (size_t i = 0U; i < SHELL_MAX_ENV; i++) {
        if (sh->env[i].used) {
            proc_fd_printf(1, "%s=%s\n", sh->env[i].key, sh->env[i].val);
        }
    }
    return 0;
}

static int cmd_export(int argc, char **argv, shell_state_t *sh) {
    if (!sh || argc < 2) {
        return cmd_env(argc, argv, sh);
    }
    for (int i = 1; i < argc; i++) {
        char *eq = strchr(argv[i], '=');
        if (!eq || eq == argv[i]) {
            proc_fd_printf(2, "export: expected KEY=VAL\n");
            return 1;
        }
        char key[32];
        size_t klen = FS_MIN((size_t)(eq - argv[i]), sizeof(key) - 1U);
        memcpy(key, argv[i], klen);
        key[klen] = '\0';
        shell_env_set(sh, key, eq + 1);
    }
    return 0;
}

static int cmd_unset(int argc, char **argv, shell_state_t *sh) {
    if (!sh || argc < 2) return 1;
    for (int i = 1; i < argc; i++) {
        shell_env_unset(sh, argv[i]);
    }
    return 0;
}

static int cmd_reboot(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(argc); FS_UNUSED_ARG(argv);
    if (proc_current_cred().uid != UID_ROOT) {
        proc_fd_printf(2, "reboot: permission denied (root required)\n");
        return 1;
    }
    FS_UNUSED_ARG(sh);
    console_puts("Rebooting FSK...\n");
    arch_reboot();
}

static int cmd_halt(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(argc); FS_UNUSED_ARG(argv); FS_UNUSED_ARG(sh);
    if (proc_current_cred().uid != UID_ROOT) {
        proc_fd_printf(2, "halt: permission denied (root required)\n");
        return 1;
    }
    console_puts("Shutting down FSK...\n");
    arch_shutdown();
}

/* =========================================================================
 * FileSystem Commands
 * ========================================================================= */
typedef struct {
    bool long_fmt;
    size_t count;
} ls_ctx_t;

static bool ls_visit(const char *name, const vfs_stat_t *st, void *ctx) {
    ls_ctx_t *l = (ls_ctx_t *)ctx;
    l->count++;
    if (l->long_fmt) {
        char mstr[11];
        format_mode_str(st->type, st->mode, mstr);
        proc_fd_printf(1, "%s %-8s %-8s %7zu %s%s\n",
                       mstr,
                       user_name_or_unknown(st->uid),
                       user_group_name(st->gid),
                       st->size,
                       name,
                       (st->type == VFS_NODE_DIR) ? "/" : "");
    } else {
        proc_fd_printf(1, "%s%s  ", name, (st->type == VFS_NODE_DIR) ? "/" : "");
    }
    return true;
}

static int cmd_ls(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(sh);
    bool long_fmt = false;
    const char *path = ".";
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-l") == 0 || strcmp(argv[i], "-la") == 0 || strcmp(argv[i], "-al") == 0) {
            long_fmt = true;
        } else {
            path = argv[i];
        }
    }
    proc_t *cur = proc_current();
    ls_ctx_t ctx = { long_fmt, 0U };
    fs_status_t st = vfs_readdir(proc_current_cred(), cur ? cur->cwd : "/", path, ls_visit, &ctx);
    if (st != FS_OK) {
        proc_fd_printf(2, "ls: %s: %s\n", path, fs_status_str(st));
        return 1;
    }
    if (!long_fmt && ctx.count > 0U) {
        proc_fd_write(1, "\n", 1U);
    }
    return 0;
}

static int cmd_cd(int argc, char **argv, shell_state_t *sh) {
    const char *target = (argc > 1) ? argv[1] : shell_env_get(sh, "HOME");
    if (!target || target[0] == '\0') target = "/";

    proc_t *cur = proc_current();
    char abs[VFS_PATH_MAX];
    fs_status_t st = vfs_normalize_path(cur ? cur->cwd : "/", target, abs, sizeof(abs));
    if (st != FS_OK) {
        proc_fd_printf(2, "cd: %s: %s\n", target, fs_status_str(st));
        return 1;
    }
    vfs_stat_t vst;
    st = vfs_stat(proc_current_cred(), "/", abs, &vst);
    if (st != FS_OK) {
        proc_fd_printf(2, "cd: %s: %s\n", target, fs_status_str(st));
        return 1;
    }
    if (vst.type != VFS_NODE_DIR) {
        proc_fd_printf(2, "cd: %s: Not a directory\n", target);
        return 1;
    }
    if (!user_check_perm(cur->uid, cur->gid, vst.uid, vst.gid, vst.mode, PERM_X)) {
        proc_fd_printf(2, "cd: %s: Permission denied\n", target);
        return 1;
    }
    strlcpy(cur->cwd, abs, sizeof(cur->cwd));
    if (sh) strlcpy(sh->cwd, abs, sizeof(sh->cwd));
    shell_env_set(sh, "PWD", abs);
    return 0;
}

static int cmd_pwd(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(argc); FS_UNUSED_ARG(argv); FS_UNUSED_ARG(sh);
    proc_t *cur = proc_current();
    proc_fd_printf(1, "%s\n", cur ? cur->cwd : "/");
    return 0;
}

static int cmd_cat(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(sh);
    if (argc < 2) {
        char buf[256];
        for (;;) {
            ptrdiff_t n = proc_fd_read(0, buf, sizeof(buf));
            if (n <= 0) break;
            proc_fd_write(1, buf, (size_t)n);
        }
        return 0;
    }
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        if (dump_file_to_stdout(argv[i]) != 0) rc = 1;
    }
    return rc;
}

static int cmd_write(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(sh);
    if (argc < 3) {
        proc_fd_printf(2, "usage: write <file> <text...>\n");
        return 1;
    }
    proc_t *cur = proc_current();
    vfs_file_t *f = NULL;
    fs_status_t st = vfs_open(proc_current_cred(), cur ? cur->cwd : "/", argv[1],
                              VFS_O_WRONLY | VFS_O_CREAT | VFS_O_TRUNC, 0644U, &f);
    if (st != FS_OK) {
        proc_fd_printf(2, "write: %s: %s\n", argv[1], fs_status_str(st));
        return 1;
    }
    for (int i = 2; i < argc; i++) {
        if (i > 2) vfs_write(f, " ", 1U);
        vfs_write(f, argv[i], strlen(argv[i]));
    }
    vfs_write(f, "\n", 1U);
    vfs_close(f);
    return 0;
}

static int cmd_touch(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(sh);
    if (argc < 2) {
        proc_fd_printf(2, "usage: touch <file>\n");
        return 1;
    }
    proc_t *cur = proc_current();
    vfs_file_t *f = NULL;
    fs_status_t st = vfs_open(proc_current_cred(), cur ? cur->cwd : "/", argv[1],
                              VFS_O_WRONLY | VFS_O_CREAT, 0644U, &f);
    if (st != FS_OK) {
        proc_fd_printf(2, "touch: %s: %s\n", argv[1], fs_status_str(st));
        return 1;
    }
    vfs_close(f);
    return 0;
}

static int cmd_mkdir(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(sh);
    if (argc < 2) { proc_fd_printf(2, "usage: mkdir <dir>\n"); return 1; }
    proc_t *cur = proc_current();
    fs_status_t st = vfs_mkdir(proc_current_cred(), cur ? cur->cwd : "/", argv[1], 0755U);
    if (st != FS_OK) {
        proc_fd_printf(2, "mkdir: %s: %s\n", argv[1], fs_status_str(st));
        return 1;
    }
    return 0;
}

static int cmd_rmdir(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(sh);
    if (argc < 2) { proc_fd_printf(2, "usage: rmdir <dir>\n"); return 1; }
    proc_t *cur = proc_current();
    fs_status_t st = vfs_rmdir(proc_current_cred(), cur ? cur->cwd : "/", argv[1]);
    if (st != FS_OK) {
        proc_fd_printf(2, "rmdir: %s: %s\n", argv[1], fs_status_str(st));
        return 1;
    }
    return 0;
}

static int cmd_rm(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(sh);
    if (argc < 2) { proc_fd_printf(2, "usage: rm <file>\n"); return 1; }
    proc_t *cur = proc_current();
    fs_status_t st = vfs_unlink(proc_current_cred(), cur ? cur->cwd : "/", argv[1]);
    if (st != FS_OK) {
        proc_fd_printf(2, "rm: %s: %s\n", argv[1], fs_status_str(st));
        return 1;
    }
    return 0;
}

static int cmd_cp(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(sh);
    if (argc < 3) { proc_fd_printf(2, "usage: cp <src> <dst>\n"); return 1; }
    proc_t *cur = proc_current();
    vfs_cred_t cred = proc_current_cred();
    vfs_file_t *in = NULL, *out = NULL;
    fs_status_t st = vfs_open(cred, cur->cwd, argv[1], VFS_O_RDONLY, 0, &in);
    if (st != FS_OK) {
        proc_fd_printf(2, "cp: %s: %s\n", argv[1], fs_status_str(st));
        return 1;
    }
    st = vfs_open(cred, cur->cwd, argv[2], VFS_O_WRONLY | VFS_O_CREAT | VFS_O_TRUNC, 0644U, &out);
    if (st != FS_OK) {
        vfs_close(in);
        proc_fd_printf(2, "cp: %s: %s\n", argv[2], fs_status_str(st));
        return 1;
    }
    char buf[512];
    for (;;) {
        ptrdiff_t n = vfs_read(in, buf, sizeof(buf));
        if (n <= 0) break;
        vfs_write(out, buf, (size_t)n);
    }
    vfs_close(in);
    vfs_close(out);
    return 0;
}

static int cmd_mv(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(sh);
    if (argc < 3) { proc_fd_printf(2, "usage: mv <src> <dst>\n"); return 1; }
    proc_t *cur = proc_current();
    fs_status_t st = vfs_rename(proc_current_cred(), cur->cwd, argv[1], argv[2]);
    if (st != FS_OK) {
        proc_fd_printf(2, "mv: %s\n", fs_status_str(st));
        return 1;
    }
    return 0;
}

static int cmd_stat(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(sh);
    if (argc < 2) { proc_fd_printf(2, "usage: stat <path>\n"); return 1; }
    proc_t *cur = proc_current();
    vfs_stat_t st;
    fs_status_t rc = vfs_stat(proc_current_cred(), cur->cwd, argv[1], &st);
    if (rc != FS_OK) {
        proc_fd_printf(2, "stat: %s: %s\n", argv[1], fs_status_str(rc));
        return 1;
    }
    char mstr[11];
    format_mode_str(st.type, st.mode, mstr);
    proc_fd_printf(1,
                   "  File: %s\n"
                   " Inode: %llu   Size: %zu bytes   CRC32: 0x%08x\n"
                   "  Mode: %s (0%03o)   Uid: %u (%s)   Gid: %u (%s)\n"
                   " CTime: %llu ms   MTime: %llu ms\n",
                   argv[1],
                   (unsigned long long)st.ino, st.size, st.crc32,
                   mstr, (unsigned)st.mode,
                   st.uid, user_name_or_unknown(st.uid),
                   st.gid, user_group_name(st.gid),
                   (unsigned long long)st.ctime_ms,
                   (unsigned long long)st.mtime_ms);
    return 0;
}

typedef struct {
    char   base[VFS_PATH_MAX];
    size_t depth;
} tree_ctx_t;

static void tree_recurse(const char *abs_path, size_t depth);

static bool tree_visit(const char *name, const vfs_stat_t *st, void *ctx) {
    tree_ctx_t *t = (tree_ctx_t *)ctx;
    for (size_t i = 0U; i < t->depth; i++) {
        proc_fd_write(1, "|   ", 4U);
    }
    proc_fd_printf(1, "|-- %s%s\n", name, (st->type == VFS_NODE_DIR) ? "/" : "");
    if (st->type == VFS_NODE_DIR && t->depth < 8U) {
        char child[VFS_PATH_MAX];
        if (strcmp(t->base, "/") == 0) {
            snprintf(child, sizeof(child), "/%s", name);
        } else {
            snprintf(child, sizeof(child), "%s/%s", t->base, name);
        }
        tree_recurse(child, t->depth + 1U);
    }
    return true;
}

static void tree_recurse(const char *abs_path, size_t depth) {
    tree_ctx_t ctx;
    strlcpy(ctx.base, abs_path, sizeof(ctx.base));
    ctx.depth = depth;
    vfs_readdir(proc_current_cred(), "/", abs_path, tree_visit, &ctx);
}

static int cmd_tree(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(sh);
    proc_t *cur = proc_current();
    char abs[VFS_PATH_MAX];
    const char *p = (argc > 1) ? argv[1] : ".";
    if (vfs_normalize_path(cur->cwd, p, abs, sizeof(abs)) != FS_OK) {
        proc_fd_printf(2, "tree: invalid path\n");
        return 1;
    }
    proc_fd_printf(1, "%s\n", abs);
    tree_recurse(abs, 0U);
    return 0;
}

static int cmd_wc(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(sh);
    char *text = NULL;
    size_t len = 0U;
    if (argc > 1) {
        proc_t *cur = proc_current();
        vfs_file_t *f = NULL;
        fs_status_t st = vfs_open(proc_current_cred(), cur->cwd, argv[1], VFS_O_RDONLY, 0, &f);
        if (st != FS_OK) {
            proc_fd_printf(2, "wc: %s: %s\n", argv[1], fs_status_str(st));
            return 1;
        }
        fs_array_t a;
        fs_array_init(&a, sizeof(char), kmem_allocator());
        char chunk[256];
        for (;;) {
            ptrdiff_t n = vfs_read(f, chunk, sizeof(chunk));
            if (n <= 0) break;
            fs_array_append_slice(&a, chunk, (size_t)n);
        }
        vfs_close(f);
        len = fs_array_len(&a);
        text = (char *)malloc(len + 1U);
        if (text) {
            if (len > 0U) memcpy(text, fs_array_data(&a), len);
            text[len] = '\0';
        }
        fs_array_destroy(&a);
    } else {
        text = read_entire_stream(0, &len);
    }
    if (!text) return 1;

    size_t lines = 0U, words = 0U;
    bool in_word = false;
    for (size_t i = 0U; i < len; i++) {
        if (text[i] == '\n') lines++;
        if (isspace((unsigned char)text[i])) {
            in_word = false;
        } else if (!in_word) {
            in_word = true;
            words++;
        }
    }
    free(text);
    proc_fd_printf(1, "%7zu %7zu %7zu%s%s\n",
                   lines, words, len,
                   (argc > 1) ? " " : "", (argc > 1) ? argv[1] : "");
    return 0;
}

static int cmd_grep(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(sh);
    if (argc < 2) {
        proc_fd_printf(2, "usage: grep <pattern> [file]\n");
        return 1;
    }
    const char *pat = argv[1];
    char *text = NULL;
    size_t len = 0U;
    if (argc > 2) {
        proc_t *cur = proc_current();
        vfs_file_t *f = NULL;
        fs_status_t st = vfs_open(proc_current_cred(), cur->cwd, argv[2], VFS_O_RDONLY, 0, &f);
        if (st != FS_OK) {
            proc_fd_printf(2, "grep: %s: %s\n", argv[2], fs_status_str(st));
            return 1;
        }
        fs_array_t a;
        fs_array_init(&a, sizeof(char), kmem_allocator());
        char chunk[256];
        for (;;) {
            ptrdiff_t n = vfs_read(f, chunk, sizeof(chunk));
            if (n <= 0) break;
            fs_array_append_slice(&a, chunk, (size_t)n);
        }
        vfs_close(f);
        len = fs_array_len(&a);
        text = (char *)malloc(len + 1U);
        if (text) {
            if (len > 0U) memcpy(text, fs_array_data(&a), len);
            text[len] = '\0';
        }
        fs_array_destroy(&a);
    } else {
        text = read_entire_stream(0, &len);
    }
    if (!text) return 1;

    int found = 0;
    char *line = text;
    while (line && *line) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        if (strstr(line, pat) != NULL) {
            proc_fd_printf(1, "%s\n", line);
            found = 1;
        }
        line = nl ? (nl + 1) : NULL;
    }
    free(text);
    return found ? 0 : 1;
}

static int cmd_head(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(sh);
    size_t max_lines = 10U;
    const char *path = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-n") == 0 && i + 1 < argc) {
            max_lines = (size_t)strtoul(argv[++i], NULL, 10);
        } else {
            path = argv[i];
        }
    }
    char *text = NULL;
    size_t len = 0U;
    if (path) {
        proc_t *cur = proc_current();
        vfs_file_t *f = NULL;
        fs_status_t st = vfs_open(proc_current_cred(), cur->cwd, path, VFS_O_RDONLY, 0, &f);
        if (st != FS_OK) {
            proc_fd_printf(2, "head: %s: %s\n", path, fs_status_str(st));
            return 1;
        }
        fs_array_t a;
        fs_array_init(&a, sizeof(char), kmem_allocator());
        char chunk[256];
        for (;;) {
            ptrdiff_t n = vfs_read(f, chunk, sizeof(chunk));
            if (n <= 0) break;
            fs_array_append_slice(&a, chunk, (size_t)n);
            if (fs_array_len(&a) >= 8192U) break;
        }
        vfs_close(f);
        len = fs_array_len(&a);
        text = (char *)malloc(len + 1U);
        if (text) {
            if (len > 0U) memcpy(text, fs_array_data(&a), len);
            text[len] = '\0';
        }
        fs_array_destroy(&a);
    } else {
        text = read_entire_stream(0, &len);
    }
    if (!text) return 1;

    size_t shown = 0U;
    char *line = text;
    while (line && *line && shown < max_lines) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        proc_fd_printf(1, "%s\n", line);
        shown++;
        line = nl ? (nl + 1) : NULL;
    }
    free(text);
    return 0;
}

static int cmd_hexdump(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(sh);
    if (argc < 2) {
        proc_fd_printf(2, "usage: hexdump <file> [max_bytes]\n");
        return 1;
    }
    size_t max_bytes = (argc > 2) ? (size_t)strtoul(argv[2], NULL, 10) : 256U;
    if (max_bytes == 0U || max_bytes > 2048U) max_bytes = 256U;

    proc_t *cur = proc_current();
    vfs_file_t *f = NULL;
    fs_status_t st = vfs_open(proc_current_cred(), cur->cwd, argv[1], VFS_O_RDONLY, 0, &f);
    if (st != FS_OK) {
        proc_fd_printf(2, "hexdump: %s: %s\n", argv[1], fs_status_str(st));
        return 1;
    }
    uint8_t row[16];
    size_t off = 0U;
    while (off < max_bytes) {
        size_t want = FS_MIN((size_t)16U, max_bytes - off);
        ptrdiff_t n = vfs_read(f, row, want);
        if (n <= 0) break;
        proc_fd_printf(1, "%08zx  ", off);
        for (size_t i = 0U; i < 16U; i++) {
            if (i < (size_t)n) proc_fd_printf(1, "%02x ", row[i]);
            else               proc_fd_printf(1, "   ");
        }
        proc_fd_write(1, " |", 2U);
        for (size_t i = 0U; i < (size_t)n; i++) {
            char ch = isprint(row[i]) ? (char)row[i] : '.';
            proc_fd_write(1, &ch, 1U);
        }
        proc_fd_write(1, "|\n", 2U);
        off += (size_t)n;
    }
    vfs_close(f);
    return 0;
}

static int cmd_sha256(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(sh);
    if (argc < 2) { proc_fd_printf(2, "usage: sha256 <file>\n"); return 1; }
    proc_t *cur = proc_current();
    vfs_file_t *f = NULL;
    fs_status_t st = vfs_open(proc_current_cred(), cur->cwd, argv[1], VFS_O_RDONLY, 0, &f);
    if (st != FS_OK) {
        proc_fd_printf(2, "sha256: %s: %s\n", argv[1], fs_status_str(st));
        return 1;
    }
    fs_sha256_ctx_t ctx;
    fs_sha256_init(&ctx);
    uint8_t buf[256];
    for (;;) {
        ptrdiff_t n = vfs_read(f, buf, sizeof(buf));
        if (n <= 0) break;
        fs_sha256_update(&ctx, buf, (size_t)n);
    }
    vfs_close(f);
    uint8_t digest[FS_SHA256_DIGEST_SIZE];
    char hex[FS_SHA256_HEX_SIZE];
    fs_sha256_final(&ctx, digest);
    fs_sha256_to_hex(digest, hex);
    proc_fd_printf(1, "%s  %s\n", hex, argv[1]);
    return 0;
}

static int cmd_chmod(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(sh);
    if (argc < 3) { proc_fd_printf(2, "usage: chmod <octal> <path>\n"); return 1; }
    uint16_t mode = (uint16_t)strtoul(argv[1], NULL, 8);
    proc_t *cur = proc_current();
    fs_status_t st = vfs_chmod(proc_current_cred(), cur->cwd, argv[2], mode);
    if (st != FS_OK) {
        proc_fd_printf(2, "chmod: %s: %s\n", argv[2], fs_status_str(st));
        return 1;
    }
    return 0;
}

static int cmd_chown(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(sh);
    if (argc < 3) { proc_fd_printf(2, "usage: chown <user> <path>\n"); return 1; }
    const user_account_t *u = user_find_by_name(argv[1]);
    if (!u) {
        proc_fd_printf(2, "chown: unknown user '%s'\n", argv[1]);
        return 1;
    }
    proc_t *cur = proc_current();
    fs_status_t st = vfs_chown(proc_current_cred(), cur->cwd, argv[2], u->uid, u->gid);
    if (st != FS_OK) {
        proc_fd_printf(2, "chown: %s: %s\n", argv[2], fs_status_str(st));
        return 1;
    }
    return 0;
}

/* =========================================================================
 * User Management Commands
 * ========================================================================= */
static int cmd_whoami(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(argc); FS_UNUSED_ARG(argv); FS_UNUSED_ARG(sh);
    proc_fd_printf(1, "%s\n", user_name_or_unknown(proc_current_cred().uid));
    return 0;
}

static int cmd_id(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(argc); FS_UNUSED_ARG(argv); FS_UNUSED_ARG(sh);
    vfs_cred_t c = proc_current_cred();
    const user_account_t *u = user_find_by_uid(c.uid);
    proc_fd_printf(1, "uid=%u(%s) gid=%u(%s) role=%s home=%s\n",
                   c.uid, user_name_or_unknown(c.uid),
                   c.gid, user_group_name(c.gid),
                   u ? u->role : "unknown",
                   u ? u->home : "/");
    return 0;
}

static int cmd_users(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(argc); FS_UNUSED_ARG(argv); FS_UNUSED_ARG(sh);
    proc_fd_printf(1, "%-12s %-5s %-5s %-10s %-8s %s\n",
                   "USERNAME", "UID", "GID", "ROLE", "STATUS", "HOME");
    size_t n = user_count();
    for (size_t i = 0U; i < n; i++) {
        const user_account_t *u = user_at(i);
        if (!u || !u->active) continue;
        proc_fd_printf(1, "%-12s %-5u %-5u %-10s %-8s %s\n",
                       u->name, u->uid, u->gid, u->role,
                       u->locked ? "locked" : "active", u->home);
    }
    return 0;
}

static int cmd_useradd(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(sh);
    if (argc < 3) {
        proc_fd_printf(2, "usage: useradd <name> <password> [role]\n");
        return 1;
    }
    uint32_t new_uid = 0U;
    fs_status_t st = user_add(proc_current_cred().uid, argv[1], argv[2],
                              (argc > 3) ? argv[3] : "user", &new_uid);
    if (st != FS_OK) {
        proc_fd_printf(2, "useradd: %s\n", fs_status_str(st));
        return 1;
    }
    proc_fd_printf(1, "Created user '%s' (uid=%u, home=/home/%s)\n", argv[1], new_uid, argv[1]);
    return 0;
}

static int cmd_userdel(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(sh);
    if (argc < 2) { proc_fd_printf(2, "usage: userdel <name>\n"); return 1; }
    fs_status_t st = user_del(proc_current_cred().uid, argv[1]);
    if (st != FS_OK) {
        proc_fd_printf(2, "userdel: %s\n", fs_status_str(st));
        return 1;
    }
    proc_fd_printf(1, "Deleted user '%s'\n", argv[1]);
    return 0;
}

static int cmd_passwd(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(sh);
    const char *target = NULL;
    const char *newpw  = NULL;
    if (argc == 2) {
        target = user_name_or_unknown(proc_current_cred().uid);
        newpw  = argv[1];
    } else if (argc >= 3) {
        target = argv[1];
        newpw  = argv[2];
    } else {
        proc_fd_printf(2, "usage: passwd [username] <new_password>\n");
        return 1;
    }
    fs_status_t st = user_passwd(proc_current_cred().uid, target, newpw);
    if (st != FS_OK) {
        proc_fd_printf(2, "passwd: %s\n", fs_status_str(st));
        return 1;
    }
    proc_fd_printf(1, "Password updated for '%s'\n", target);
    return 0;
}

static int cmd_su(int argc, char **argv, shell_state_t *sh) {
    if (!sh) return 1;
    const char *target = (argc > 1) ? argv[1] : "root";
    const user_account_t *u = user_find_by_name(target);
    if (!u || u->locked) {
        proc_fd_printf(2, "su: unknown or locked user '%s'\n", target);
        return 1;
    }
    uint32_t uid = u->uid, gid = u->gid;
    if (sh->uid != UID_ROOT) {
        const char *pw = (argc > 2) ? argv[2] : NULL;
        char pw_buf[64];
        if (!pw) {
            console_puts("Password: ");
            uint32_t old_mode = console_get_mode();
            console_set_mode(CONSOLE_MODE_MASKED | CONSOLE_MODE_CANONICAL);
            ptrdiff_t n = proc_fd_read(0, pw_buf, sizeof(pw_buf) - 1U);
            console_set_mode(old_mode);
            if (n <= 0) return 1;
            pw_buf[n] = '\0';
            while (n > 0 && (pw_buf[n - 1] == '\n' || pw_buf[n - 1] == '\r')) {
                pw_buf[--n] = '\0';
            }
            pw = pw_buf;
        }
        if (user_authenticate(target, pw, &uid, &gid) != FS_OK) {
            memzero_explicit(pw_buf, sizeof(pw_buf));
            proc_fd_printf(2, "su: authentication failed\n");
            return 1;
        }
        memzero_explicit(pw_buf, sizeof(pw_buf));
    }
    proc_t *cur = proc_current();
    cur->uid = uid;
    cur->gid = gid;
    sh->uid  = uid;
    sh->gid  = gid;
    strlcpy(cur->cwd, u->home, sizeof(cur->cwd));
    strlcpy(sh->cwd, u->home, sizeof(sh->cwd));
    shell_env_set(sh, "USER", u->name);
    shell_env_set(sh, "HOME", u->home);
    shell_env_set(sh, "PWD",  u->home);
    proc_fd_printf(1, "Switched session to %s (uid=%u)\n", u->name, uid);
    return 0;
}

static int cmd_logout(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(argc); FS_UNUSED_ARG(argv);
    if (sh) {
        sh->logged_in = false;
    }
    return 0;
}

/* =========================================================================
 * Flow Management, Processes & System Cooperation Commands
 * ========================================================================= */
static int cmd_ps(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(argc); FS_UNUSED_ARG(argv); FS_UNUSED_ARG(sh);
    return dump_file_to_stdout("/proc/procs");
}

static int cmd_kill(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(sh);
    if (argc < 2) {
        proc_fd_printf(2, "usage: kill [-INT|-TERM|-KILL|-STOP|-CONT] <pid>\n");
        return 1;
    }
    uint32_t sig = SIG_TERM;
    int pid_idx = 1;
    if (argv[1][0] == '-' && argc >= 3) {
        const char *s = argv[1] + 1;
        if (strcasecmp(s, "KILL") == 0 || strcmp(s, "9") == 0)       sig = SIG_KILL;
        else if (strcasecmp(s, "INT") == 0 || strcmp(s, "2") == 0)  sig = SIG_INT;
        else if (strcasecmp(s, "TERM") == 0 || strcmp(s, "15") == 0) sig = SIG_TERM;
        else if (strcasecmp(s, "STOP") == 0 || strcmp(s, "19") == 0) sig = SIG_STOP;
        else if (strcasecmp(s, "CONT") == 0 || strcmp(s, "18") == 0) sig = SIG_CONT;
        else if (strcasecmp(s, "USR1") == 0 || strcmp(s, "10") == 0) sig = SIG_USR1;
        else sig = (uint32_t)atoi(s);
        pid_idx = 2;
    }
    int32_t pid = (int32_t)atoi(argv[pid_idx]);
    fs_status_t st = proc_send_signal(proc_current_cred().uid, pid, sig);
    if (st != FS_OK) {
        proc_fd_printf(2, "kill: pid %d: %s\n", pid, fs_status_str(st));
        return 1;
    }
    proc_fd_printf(1, "Sent signal %u to pid %d\n", sig, pid);
    return 0;
}

static int cmd_nice(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(sh);
    if (argc < 3) { proc_fd_printf(2, "usage: nice <pid> <0..3>\n"); return 1; }
    int32_t pid   = (int32_t)atoi(argv[1]);
    uint8_t prio  = (uint8_t)atoi(argv[2]);
    fs_status_t st = proc_set_priority(proc_current_cred().uid, pid, prio);
    if (st != FS_OK) {
        proc_fd_printf(2, "nice: %s\n", fs_status_str(st));
        return 1;
    }
    proc_fd_printf(1, "Set pid %d priority to %u\n", pid, (unsigned)prio);
    return 0;
}

static int cmd_sleep(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(sh);
    if (argc < 2) { proc_fd_printf(2, "usage: sleep <ms>\n"); return 1; }
    uint64_t ms = (uint64_t)strtoull(argv[1], NULL, 10);
    proc_sleep_ms(ms);
    return 0;
}

static int cmd_wait(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(sh);
    if (argc < 2) { proc_fd_printf(2, "usage: wait <pid>\n"); return 1; }
    int32_t pid = (int32_t)atoi(argv[1]);
    int rc = 0;
    fs_status_t st = proc_waitpid(pid, &rc);
    if (st != FS_OK) {
        proc_fd_printf(2, "wait: pid %d: %s\n", pid, fs_status_str(st));
        return 1;
    }
    proc_fd_printf(1, "pid %d exited with code %d\n", pid, rc);
    return 0;
}

typedef struct {
    uint64_t duration_ms;
    char     label[24];
} worker_args_t;

static int bg_worker_entry(void *arg) {
    worker_args_t *wa = (worker_args_t *)arg;
    uint64_t end_ms = pit_uptime_ms() + wa->duration_ms;
    uint32_t beats = 0U;
    while (pit_uptime_ms() < end_ms && !proc_should_exit()) {
        beats++;
        proc_sleep_ms(100ULL);
    }
    char logmsg[128];
    snprintf(logmsg, sizeof(logmsg), "worker '%s' completed %u heartbeats", wa->label, beats);
    ipc_send("syslog", 1U, logmsg, strlen(logmsg), false);
    free(wa);
    return 0;
}

static int cmd_spawn(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(sh);
    const char *label = (argc > 1) ? argv[1] : "worker";
    uint64_t dur_ms   = (argc > 2) ? (uint64_t)strtoull(argv[2], NULL, 10) : 1500ULL;
    if (dur_ms > 30000ULL) dur_ms = 30000ULL;

    worker_args_t *wa = (worker_args_t *)calloc(1U, sizeof(worker_args_t));
    if (!wa) return 1;
    wa->duration_ms = dur_ms;
    strlcpy(wa->label, label, sizeof(wa->label));

    proc_spawn_opts_t opts;
    memset(&opts, 0, sizeof(opts));
    opts.detached = true;

    int32_t pid = proc_spawn(label, bg_worker_entry, wa, PROC_PRIO_NORMAL, &opts);
    if (pid < 0) {
        free(wa);
        proc_fd_printf(2, "spawn: failed to create process\n");
        return 1;
    }
    proc_fd_printf(1, "Spawned cooperating worker '%s' (pid=%d, duration=%llu ms)\n",
                   label, pid, (unsigned long long)dur_ms);
    return 0;
}

/* --- Multi-Process Cooperation Demo (Pipe + Mutex + Semaphore + IPC + Daemons) --- */
typedef struct {
    vfs_file_t *pipe_w;
    vfs_file_t *pipe_r;
    kmutex_t    acc_lock;
    ksem_t      items_sem;
    uint64_t    checksum_acc;
    uint32_t    processed;
} coop_demo_t;

static int coop_producer(void *arg) {
    coop_demo_t *d = (coop_demo_t *)arg;
    for (uint32_t i = 1U; i <= 5U; i++) {
        char pkt[32];
        int n = snprintf(pkt, sizeof(pkt), "packet-%u\n", i);
        vfs_write(d->pipe_w, pkt, (size_t)n);
        ksem_post(&d->items_sem);
        proc_sleep_ms(20ULL);
    }
    vfs_close(d->pipe_w);
    d->pipe_w = NULL;
    return 0;
}

static int coop_consumer(void *arg) {
    coop_demo_t *d = (coop_demo_t *)arg;
    char buf[64];
    for (;;) {
        ptrdiff_t n = vfs_read(d->pipe_r, buf, sizeof(buf) - 1U);
        if (n <= 0) break;
        buf[n] = '\0';
        kmutex_lock(&d->acc_lock);
        d->checksum_acc ^= (uint64_t)fs_crc32(buf, (size_t)n);
        d->processed++;
        kmutex_unlock(&d->acc_lock);
    }
    vfs_close(d->pipe_r);
    d->pipe_r = NULL;

    char report[128];
    snprintf(report, sizeof(report), "consumer done: chunks=%u crc_acc=0x%08llx",
             d->processed, (unsigned long long)d->checksum_acc);
    ipc_send("bus", 42U, report, strlen(report), true);
    return 0;
}

static int coop_monitor(void *arg) {
    coop_demo_t *d = (coop_demo_t *)arg;
    for (int i = 0; i < 5; i++) {
        ksem_wait(&d->items_sem);
    }
    ipc_msg_t msg;
    if (ipc_recv("bus", &msg, true) == FS_OK) {
        proc_fd_printf(1, "  [monitor pid=%d] IPC 'bus' <- pid=%d: %s\n",
                       proc_current_pid(), msg.sender_pid, msg.data);
        ipc_send("syslog", 2U, msg.data, msg.len, false);
    }
    /* Cooperate with background sysmon daemon */
    ipc_send("sysmon", 1U, "ping", 4U, true);
    ipc_msg_t pong;
    if (ipc_recv("sysmon.reply", &pong, true) == FS_OK) {
        proc_fd_printf(1, "  [monitor pid=%d] IPC 'sysmon' -> %s\n",
                       proc_current_pid(), pong.data);
    }
    return 0;
}

static int cmd_demo_coop(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(argc); FS_UNUSED_ARG(argv); FS_UNUSED_ARG(sh);
    coop_demo_t *d = (coop_demo_t *)calloc(1U, sizeof(coop_demo_t));
    if (!d) return 1;

    if (ipc_pipe_create(&d->pipe_r, &d->pipe_w) != FS_OK) {
        free(d);
        return 1;
    }
    kmutex_init(&d->acc_lock);
    ksem_init(&d->items_sem, 0);

    proc_fd_printf(1, "Launching 3 cooperating processes (pipe + kmutex + ksem + IPC bus + sysmon)...\n");
    int32_t p1 = proc_spawn("coop-prod", coop_producer, d, PROC_PRIO_NORMAL, NULL);
    int32_t p2 = proc_spawn("coop-cons", coop_consumer, d, PROC_PRIO_NORMAL, NULL);
    int32_t p3 = proc_spawn("coop-mon",  coop_monitor,  d, PROC_PRIO_HIGH,   NULL);

    int r1 = 0, r2 = 0, r3 = 0;
    proc_waitpid(p1, &r1);
    proc_waitpid(p2, &r2);
    proc_waitpid(p3, &r3);

    proc_fd_printf(1, "All 3 processes exited cleanly (prod=%d, cons=%d, mon=%d, sem=%d).\n",
                   r1, r2, r3, ksem_value(&d->items_sem));
    free(d);
    return 0;
}

/* =========================================================================
 * I/O Control & IPC Commands
 * ========================================================================= */
static int cmd_io(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(sh);
    if (argc < 2 || strcmp(argv[1], "list") == 0) {
        return dump_file_to_stdout("/proc/io");
    }
    if (strcmp(argv[1], "regs") == 0) {
        return dump_file_to_stdout("/dev/ioctrl0");
    }
    if (strcmp(argv[1], "write") == 0 && argc >= 4) {
        if (proc_current_cred().uid != UID_ROOT) {
            proc_fd_printf(2, "io write: permission denied (root required)\n");
            return 1;
        }
        io_device_t *dev = io_find_device("ioctrl0");
        io_reg_req_t req;
        req.reg_index = (size_t)strtoul(argv[2], NULL, 0);
        req.value     = (uint32_t)strtoul(argv[3], NULL, 0);
        fs_status_t st = io_dev_ioctl(dev, IOCTL_REG_WRITE, (uintptr_t)&req);
        proc_fd_printf(1, "ioctrl0 write reg[%zu] <= 0x%08x : %s\n",
                       req.reg_index, req.value, fs_status_str(st));
        return (st == FS_OK) ? 0 : 1;
    }
    if (strcmp(argv[1], "reset") == 0) {
        io_device_t *dev = io_find_device("ioctrl0");
        fs_status_t st = io_dev_ioctl(dev, IOCTL_REG_RESET, 0U);
        proc_fd_printf(1, "ioctrl0 reset: %s\n", fs_status_str(st));
        return 0;
    }
    proc_fd_printf(2, "usage: io [list | regs | write <idx> <val> | reset]\n");
    return 1;
}

static int cmd_vga(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(sh);
    if (argc < 2) {
        proc_fd_printf(2, "usage: vga <fg:0..15> [bg:0..15]\n");
        return 1;
    }
    uint32_t fg = (uint32_t)atoi(argv[1]) & 0x0FU;
    uint32_t bg = (argc > 2) ? ((uint32_t)atoi(argv[2]) & 0x0FU) : 0U;
    vfs_file_t *f = NULL;
    if (vfs_open(proc_current_cred(), "/", "/dev/vga", VFS_O_WRONLY, 0, &f) == FS_OK) {
        vfs_ioctl(f, IOCTL_VGA_SET_COLOR, (uintptr_t)((bg << 8) | fg));
        vfs_close(f);
        proc_fd_printf(1, "VGA color set to fg=%u bg=%u\n", fg, bg);
        return 0;
    }
    return 1;
}

static int cmd_ipc(int argc, char **argv, shell_state_t *sh) {
    FS_UNUSED_ARG(sh);
    if (argc < 2 || strcmp(argv[1], "list") == 0) {
        return dump_file_to_stdout("/proc/ipc");
    }
    if (strcmp(argv[1], "ping") == 0) {
        ipc_send("sysmon", 1U, "ping", 4U, true);
        ipc_msg_t rep;
        if (ipc_recv("sysmon.reply", &rep, true) == FS_OK) {
            proc_fd_printf(1, "%s\n", rep.data);
            return 0;
        }
        return 1;
    }
    if (strcmp(argv[1], "stats") == 0) {
        ipc_send("sysmon", 1U, "stats", 5U, true);
        ipc_msg_t rep;
        if (ipc_recv("sysmon.reply", &rep, true) == FS_OK) {
            proc_fd_printf(1, "%s\n", rep.data);
            return 0;
        }
        return 1;
    }
    if (strcmp(argv[1], "send") == 0 && argc >= 4) {
        char payload[IPC_MSG_DATA_MAX];
        payload[0] = '\0';
        for (int i = 3; i < argc; i++) {
            if (i > 3) strlcat(payload, " ", sizeof(payload));
            strlcat(payload, argv[i], sizeof(payload));
        }
        fs_status_t st = ipc_send(argv[2], 1U, payload, strlen(payload), false);
        if (st != FS_OK) {
            proc_fd_printf(2, "ipc send: %s\n", fs_status_str(st));
            return 1;
        }
        proc_fd_printf(1, "Sent to channel '%s'\n", argv[2]);
        return 0;
    }
    if (strcmp(argv[1], "recv") == 0 && argc >= 3) {
        ipc_msg_t msg;
        fs_status_t st = ipc_recv(argv[2], &msg, false);
        if (st != FS_OK) {
            proc_fd_printf(2, "ipc recv: %s\n", fs_status_str(st));
            return 1;
        }
        proc_fd_printf(1, "[%s] from pid=%d uid=%u: %s\n",
                       argv[2], msg.sender_pid, msg.sender_uid, msg.data);
        return 0;
    }
    proc_fd_printf(2, "usage: ipc [list | ping | stats | send <chan> <msg> | recv <chan>]\n");
    return 1;
}

/* =========================================================================
 * Command Registry Table
 * ========================================================================= */
static const cmd_entry_t g_commands[] = {
    { "help",      "",                       "List all commands",                       false, cmd_help },
    { "echo",      "[text...]",              "Print text to stdout",                    false, cmd_echo },
    { "clear",     "",                       "Clear terminal screen",                   true,  cmd_clear },
    { "uname",     "[-a]",                   "System and kernel version",               false, cmd_uname },
    { "uptime",    "",                       "System uptime and timer ticks",           false, cmd_uptime },
    { "cpuinfo",   "",                       "CPU vendor, registers, CPUID",            false, cmd_cpuinfo },
    { "meminfo",   "",                       "RAM, PMM frames, freestanding heap",      false, cmd_meminfo },
    { "dmesg",     "",                       "Kernel ring-buffer log",                  false, cmd_dmesg },
    { "history",   "",                       "Show command history",                    true,  cmd_history },
    { "env",       "",                       "List environment variables",              true,  cmd_env },
    { "export",    "KEY=VAL",                "Set environment variable",                true,  cmd_export },
    { "unset",     "KEY",                    "Remove environment variable",             true,  cmd_unset },
    { "reboot",    "",                       "Reboot machine (root)",                   true,  cmd_reboot },
    { "halt",      "",                       "Power off machine (root)",                true,  cmd_halt },
    { "shutdown",  "",                       "Power off machine (root)",                true,  cmd_halt },

    { "ls",        "[-l] [path]",            "List directory entries",                  false, cmd_ls },
    { "cd",        "[path]",                 "Change working directory",                true,  cmd_cd },
    { "pwd",       "",                       "Print current directory",                 false, cmd_pwd },
    { "cat",       "[file...]",              "Display file or stdin",                   false, cmd_cat },
    { "write",     "<file> <text...>",       "Write text to file",                      false, cmd_write },
    { "touch",     "<file>",                 "Create empty file",                       false, cmd_touch },
    { "mkdir",     "<dir>",                  "Create directory",                        false, cmd_mkdir },
    { "rmdir",     "<dir>",                  "Remove empty directory",                  false, cmd_rmdir },
    { "rm",        "<file>",                 "Delete file",                             false, cmd_rm },
    { "cp",        "<src> <dst>",            "Copy file",                               false, cmd_cp },
    { "mv",        "<src> <dst>",            "Move or rename entry",                    false, cmd_mv },
    { "stat",      "<path>",                 "Show inode metadata & CRC32",             false, cmd_stat },
    { "tree",      "[path]",                 "Recursive directory tree",                false, cmd_tree },
    { "wc",        "[file]",                 "Count lines, words, bytes",               false, cmd_wc },
    { "head",      "[-n N] [file]",          "Show first N lines",                      false, cmd_head },
    { "grep",      "<pat> [file]",           "Filter matching lines",                   false, cmd_grep },
    { "hexdump",   "<file> [max]",           "Hex and ASCII file dump",                 false, cmd_hexdump },
    { "sha256",    "<file>",                 "Compute SHA-256 file digest",             false, cmd_sha256 },
    { "chmod",     "<octal> <path>",         "Change permissions",                      false, cmd_chmod },
    { "chown",     "<user> <path>",          "Change owner (root)",                     false, cmd_chown },

    { "whoami",    "",                       "Current user name",                       false, cmd_whoami },
    { "id",        "",                       "Current UID/GID/role info",               false, cmd_id },
    { "users",     "",                       "List system user accounts",               false, cmd_users },
    { "useradd",   "<name> <pass> [role]",   "Add user account (root)",                 false, cmd_useradd },
    { "userdel",   "<name>",                 "Delete user account (root)",              false, cmd_userdel },
    { "passwd",    "[user] <pass>",          "Change account password",                 false, cmd_passwd },
    { "su",        "<user> [pass]",          "Switch user session",                     true,  cmd_su },
    { "logout",    "",                       "Log out current user",                    true,  cmd_logout },

    { "ps",        "",                       "List active processes",                   false, cmd_ps },
    { "kill",      "[-SIG] <pid>",           "Send signal to process",                  false, cmd_kill },
    { "nice",      "<pid> <0..3>",           "Set process scheduling priority",         false, cmd_nice },
    { "sleep",     "<ms>",                   "Sleep for N milliseconds",                false, cmd_sleep },
    { "wait",      "<pid>",                  "Wait for process exit",                   false, cmd_wait },
    { "spawn",     "[name] [ms]",            "Spawn background worker task",            false, cmd_spawn },
    { "demo-coop", "",                       "Run multi-process IPC/sync demo",         false, cmd_demo_coop },

    { "io",        "[list|regs|write|reset]","Inspect/control I/O devices & regbank",   false, cmd_io },
    { "vga",       "<fg> [bg]",              "Set VGA text colors via ioctl",           false, cmd_vga },
    { "ipc",       "[list|ping|stats|send|recv]", "Interact with IPC channels/daemons", false, cmd_ipc }
};

const cmd_entry_t *shell_find_command(const char *name) {
    if (!name) return NULL;
    for (size_t i = 0U; i < FS_ARRAY_LEN(g_commands); i++) {
        if (strcmp(g_commands[i].name, name) == 0) {
            return &g_commands[i];
        }
    }
    return NULL;
}

const cmd_entry_t *shell_command_table(size_t *out_count) {
    if (out_count) *out_count = FS_ARRAY_LEN(g_commands);
    return g_commands;
}
