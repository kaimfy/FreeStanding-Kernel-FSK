#include "kernel/shell.h"
#include "kernel/console.h"
#include "kernel/keyboard.h"
#include "kernel/user.h"
#include "kernel/vfs.h"
#include "kernel/proc.h"
#include "kernel/ipc.h"
#include "kernel/klog.h"

/* =========================================================================
 * Environment Variable Helpers
 * ========================================================================= */
const char *shell_env_get(const shell_state_t *sh, const char *key) {
    if (!sh || !key) return NULL;
    for (size_t i = 0U; i < SHELL_MAX_ENV; i++) {
        if (sh->env[i].used && strcmp(sh->env[i].key, key) == 0) {
            return sh->env[i].val;
        }
    }
    return NULL;
}

void shell_env_set(shell_state_t *sh, const char *key, const char *val) {
    if (!sh || !key || !val) return;
    int free_idx = -1;
    for (size_t i = 0U; i < SHELL_MAX_ENV; i++) {
        if (sh->env[i].used && strcmp(sh->env[i].key, key) == 0) {
            strlcpy(sh->env[i].val, val, sizeof(sh->env[i].val));
            return;
        }
        if (!sh->env[i].used && free_idx < 0) free_idx = (int)i;
    }
    if (free_idx >= 0) {
        sh->env[free_idx].used = true;
        strlcpy(sh->env[free_idx].key, key, sizeof(sh->env[free_idx].key));
        strlcpy(sh->env[free_idx].val, val, sizeof(sh->env[free_idx].val));
    }
}

void shell_env_unset(shell_state_t *sh, const char *key) {
    if (!sh || !key) return;
    for (size_t i = 0U; i < SHELL_MAX_ENV; i++) {
        if (sh->env[i].used && strcmp(sh->env[i].key, key) == 0) {
            sh->env[i].used = false;
            return;
        }
    }
}

/* =========================================================================
 * Interactive Line Editor (History, Backspace, Masked Password Mode)
 * ========================================================================= */
static void history_push(shell_state_t *sh, const char *line) {
    if (!sh || !line || line[0] == '\0') return;
    if (sh->hist_count > 0U && strcmp(sh->history[sh->hist_count - 1U], line) == 0) {
        return;
    }
    if (sh->hist_count < SHELL_HIST_MAX) {
        strlcpy(sh->history[sh->hist_count++], line, SHELL_MAX_LINE);
    } else {
        for (size_t i = 1U; i < SHELL_HIST_MAX; i++) {
            strlcpy(sh->history[i - 1U], sh->history[i], SHELL_MAX_LINE);
        }
        strlcpy(sh->history[SHELL_HIST_MAX - 1U], line, SHELL_MAX_LINE);
    }
}

static void erase_chars(size_t count) {
    for (size_t i = 0U; i < count; i++) {
        console_puts("\b \b");
    }
}

static bool read_line_interactive(shell_state_t *sh, char *buf, size_t cap,
                                  bool masked, bool use_history) {
    size_t len = 0U;
    size_t hist_pos = sh ? sh->hist_count : 0U;
    buf[0] = '\0';

    for (;;) {
        int key = console_get_key_blocking();
        if (key == 0x03) { /* Ctrl+C */
            console_puts("^C\n");
            buf[0] = '\0';
            return true;
        }
        if (key == 0x04) { /* Ctrl+D */
            if (len == 0U) return false;
            continue;
        }
        if (key == 0x0C && !masked) { /* Ctrl+L */
            console_clear();
            buf[0] = '\0';
            return true;
        }
        if (key == '\n' || key == '\r') {
            console_putc('\n');
            buf[len] = '\0';
            return true;
        }
        if (key == '\b' || key == 0x7F) {
            if (len > 0U) {
                len--;
                buf[len] = '\0';
                console_puts("\b \b");
            }
            continue;
        }
        if (use_history && sh && key == KEY_UP) {
            if (hist_pos > 0U) {
                erase_chars(len);
                hist_pos--;
                strlcpy(buf, sh->history[hist_pos], cap);
                len = strlen(buf);
                console_write(buf, len);
            }
            continue;
        }
        if (use_history && sh && key == KEY_DOWN) {
            if (hist_pos < sh->hist_count) {
                erase_chars(len);
                hist_pos++;
                if (hist_pos < sh->hist_count) {
                    strlcpy(buf, sh->history[hist_pos], cap);
                } else {
                    buf[0] = '\0';
                }
                len = strlen(buf);
                console_write(buf, len);
            }
            continue;
        }
        if (key >= 0x20 && key <= 0x7E) {
            if (len + 1U < cap) {
                buf[len++] = (char)key;
                buf[len] = '\0';
                console_putc(masked ? '*' : (char)key);
            }
        }
    }
}

/* =========================================================================
 * Environment Variable Expansion & Command Stage Parser
 * ========================================================================= */
static void expand_env_vars(const shell_state_t *sh, const char *src, char *dst, size_t cap) {
    size_t out = 0U;
    bool in_single = false;
    for (size_t i = 0U; src[i] && out + 1U < cap; ) {
        if (src[i] == '\'') {
            in_single = !in_single;
            dst[out++] = src[i++];
            continue;
        }
        if (!in_single && src[i] == '$') {
            if (src[i + 1U] == '?') {
                char num[16];
                snprintf(num, sizeof(num), "%d", sh ? sh->last_status : 0);
                size_t nl = strlen(num);
                for (size_t k = 0U; k < nl && out + 1U < cap; k++) dst[out++] = num[k];
                i += 2U;
                continue;
            }
            if (isalpha((unsigned char)src[i + 1U]) || src[i + 1U] == '_') {
                char key[32];
                size_t klen = 0U;
                i++;
                while ((isalnum((unsigned char)src[i]) || src[i] == '_') && klen + 1U < sizeof(key)) {
                    key[klen++] = src[i++];
                }
                key[klen] = '\0';
                const char *val = shell_env_get(sh, key);
                if (val) {
                    for (size_t k = 0U; val[k] && out + 1U < cap; k++) dst[out++] = val[k];
                }
                continue;
            }
        }
        dst[out++] = src[i++];
    }
    dst[out] = '\0';
}

typedef struct {
    int            argc;
    char          *argv[SHELL_MAX_ARGS];
    char           storage[SHELL_MAX_LINE];
    char           in_file[VFS_PATH_MAX];
    char           out_file[VFS_PATH_MAX];
    bool           out_append;
} cmd_stage_t;

static bool parse_stage(const char *text, cmd_stage_t *st) {
    memset(st, 0, sizeof(*st));
    size_t spos = 0U;
    const char *p = text;

    while (*p) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;

        /* Redirection operators */
        if (*p == '<' || *p == '>') {
            bool is_in = (*p == '<');
            bool is_app = false;
            p++;
            if (!is_in && *p == '>') { is_app = true; p++; }
            while (*p && isspace((unsigned char)*p)) p++;
            char fname[VFS_PATH_MAX];
            size_t flen = 0U;
            while (*p && !isspace((unsigned char)*p) && *p != '<' && *p != '>') {
                if (flen + 1U < sizeof(fname)) fname[flen++] = *p;
                p++;
            }
            fname[flen] = '\0';
            if (flen == 0U) return false;
            if (is_in) {
                strlcpy(st->in_file, fname, sizeof(st->in_file));
            } else {
                strlcpy(st->out_file, fname, sizeof(st->out_file));
                st->out_append = is_app;
            }
            continue;
        }

        if (st->argc >= (int)SHELL_MAX_ARGS - 1) break;
        char *tok_start = st->storage + spos;
        char quote = '\0';
        while (*p) {
            if (quote) {
                if (*p == quote) {
                    quote = '\0';
                    p++;
                } else {
                    if (spos + 1U < sizeof(st->storage)) st->storage[spos++] = *p;
                    p++;
                }
            } else {
                if (isspace((unsigned char)*p) || *p == '<' || *p == '>') break;
                if (*p == '"' || *p == '\'') {
                    quote = *p++;
                } else {
                    if (spos + 1U < sizeof(st->storage)) st->storage[spos++] = *p;
                    p++;
                }
            }
        }
        if (spos < sizeof(st->storage)) st->storage[spos++] = '\0';
        st->argv[st->argc++] = tok_start;
    }
    st->argv[st->argc] = NULL;
    return st->argc > 0;
}

/* =========================================================================
 * Spawned Command Task Wrapper (enables real concurrent pipes & background)
 * ========================================================================= */
typedef struct {
    cmd_handler_fn fn;
    shell_state_t *sh;
    cmd_stage_t    stage;
} cmd_proc_arg_t;

static int cmd_proc_wrapper(void *arg) {
    cmd_proc_arg_t *ca = (cmd_proc_arg_t *)arg;
    int rc = ca->fn(ca->stage.argc, ca->stage.argv, ca->sh);
    free(ca);
    return rc;
}

static int execute_pipeline(shell_state_t *sh, char *segment, bool background) {
    /* Split segment on unquoted '|' into stages (max 4 stages) */
    char *stage_strs[4];
    size_t stage_count = 0U;
    char quote = '\0';
    stage_strs[stage_count++] = segment;
    for (char *p = segment; *p; p++) {
        if (quote) {
            if (*p == quote) quote = '\0';
        } else if (*p == '"' || *p == '\'') {
            quote = *p;
        } else if (*p == '|' && stage_count < 4U) {
            *p = '\0';
            stage_strs[stage_count++] = p + 1;
        }
    }

    cmd_stage_t stages[4];
    const cmd_entry_t *entries[4];
    for (size_t i = 0U; i < stage_count; i++) {
        if (!parse_stage(stage_strs[i], &stages[i])) {
            return 0;
        }
        entries[i] = shell_find_command(stages[i].argv[0]);
        if (!entries[i]) {
            console_printf("fsh: command not found: %s\n", stages[i].argv[0]);
            return 127;
        }
    }

    /* Fast-path: single in-process builtin without background/pipe/redirection */
    if (stage_count == 1U && !background && entries[0]->in_process &&
        stages[0].in_file[0] == '\0' && stages[0].out_file[0] == '\0') {
        return entries[0]->fn(stages[0].argc, stages[0].argv, sh);
    }

    /* Create kernel pipes between consecutive stages */
    vfs_file_t *pipe_r[3] = { NULL, NULL, NULL };
    vfs_file_t *pipe_w[3] = { NULL, NULL, NULL };
    for (size_t i = 0U; i + 1U < stage_count; i++) {
        if (ipc_pipe_create(&pipe_r[i], &pipe_w[i]) != FS_OK) {
            for (size_t j = 0U; j < i; j++) {
                vfs_close(pipe_r[j]);
                vfs_close(pipe_w[j]);
            }
            console_puts("fsh: failed to allocate pipe\n");
            return 1;
        }
    }

    int32_t pids[4] = { -1, -1, -1, -1 };
    vfs_cred_t cred = proc_current_cred();

    for (size_t i = 0U; i < stage_count; i++) {
        vfs_file_t *in_f  = NULL;
        vfs_file_t *out_f = NULL;
        bool own_in = false, own_out = false;

        if (i > 0U) {
            in_f = pipe_r[i - 1U];
        } else if (stages[i].in_file[0] != '\0') {
            fs_status_t st = vfs_open(cred, sh->cwd, stages[i].in_file, VFS_O_RDONLY, 0, &in_f);
            if (st != FS_OK) {
                console_printf("fsh: %s: %s\n", stages[i].in_file, fs_status_str(st));
                break;
            }
            own_in = true;
        }

        if (i + 1U < stage_count) {
            out_f = pipe_w[i];
        } else if (stages[i].out_file[0] != '\0') {
            uint32_t oflags = VFS_O_WRONLY | VFS_O_CREAT |
                              (stages[i].out_append ? VFS_O_APPEND : VFS_O_TRUNC);
            fs_status_t st = vfs_open(cred, sh->cwd, stages[i].out_file, oflags, 0644U, &out_f);
            if (st != FS_OK) {
                if (own_in) vfs_close(in_f);
                console_printf("fsh: %s: %s\n", stages[i].out_file, fs_status_str(st));
                break;
            }
            own_out = true;
        }

        cmd_proc_arg_t *ca = (cmd_proc_arg_t *)calloc(1U, sizeof(cmd_proc_arg_t));
        if (!ca) {
            if (own_in) vfs_close(in_f);
            if (own_out) vfs_close(out_f);
            break;
        }
        ca->fn = entries[i]->fn;
        ca->sh = sh;
        /* Deep-copy stage and rebase argv pointers into ca->stage.storage */
        memcpy(&ca->stage, &stages[i], sizeof(cmd_stage_t));
        for (int a = 0; a < ca->stage.argc; a++) {
            ptrdiff_t off = stages[i].argv[a] - stages[i].storage;
            ca->stage.argv[a] = ca->stage.storage + off;
        }

        proc_spawn_opts_t sopts;
        memset(&sopts, 0, sizeof(sopts));
        sopts.cwd         = sh->cwd;
        sopts.stdin_file  = in_f;
        sopts.stdout_file = out_f;
        sopts.detached    = background;

        pids[i] = proc_spawn(stages[i].argv[0], cmd_proc_wrapper, ca, PROC_PRIO_NORMAL, &sopts);
        if (pids[i] < 0) {
            free(ca);
        }
        if (own_in)  vfs_close(in_f);
        if (own_out) vfs_close(out_f);
    }

    /* Parent shell closes its references to all pipe ends so EOF propagates cleanly */
    for (size_t i = 0U; i + 1U < stage_count; i++) {
        vfs_close(pipe_r[i]);
        vfs_close(pipe_w[i]);
    }

    if (background) {
        if (pids[stage_count - 1U] > 0) {
            console_printf("[bg] pid=%d (%s)\n", pids[stage_count - 1U], stages[0].argv[0]);
        }
        return 0;
    }

    int last_rc = 0;
    if (pids[stage_count - 1U] > 0) {
        console_set_fg_pid(pids[stage_count - 1U]);
    }
    for (size_t i = 0U; i < stage_count; i++) {
        if (pids[i] > 0) {
            int rc = 0;
            proc_waitpid(pids[i], &rc);
            last_rc = rc;
        }
    }
    console_set_fg_pid(proc_current_pid());
    return last_rc;
}

static void execute_line(shell_state_t *sh, const char *raw_line) {
    char line_copy[SHELL_MAX_LINE];
    strlcpy(line_copy, raw_line, sizeof(line_copy));

    /* Split on command-chaining operators: ';', '&&', '||' */
    char *p = line_copy;
    int prev_op = 0; /* 0 = unconditional (;), 1 = &&, 2 = || */
    while (*p) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;

        char *seg_start = p;
        char quote = '\0';
        int next_op = 0;
        while (*p) {
            if (quote) {
                if (*p == quote) quote = '\0';
                p++;
            } else if (*p == '"' || *p == '\'') {
                quote = *p++;
            } else if (*p == ';') {
                *p++ = '\0';
                next_op = 0;
                break;
            } else if (p[0] == '&' && p[1] == '&') {
                *p = '\0';
                p += 2;
                next_op = 1;
                break;
            } else if (p[0] == '|' && p[1] == '|') {
                *p = '\0';
                p += 2;
                next_op = 2;
                break;
            } else {
                p++;
            }
        }

        /* Detect trailing '&' background marker */
        bool bg = false;
        size_t slen = strlen(seg_start);
        while (slen > 0U && isspace((unsigned char)seg_start[slen - 1U])) {
            seg_start[--slen] = '\0';
        }
        if (slen > 0U && seg_start[slen - 1U] == '&') {
            bg = true;
            seg_start[--slen] = '\0';
        }

        bool should_run = true;
        if (prev_op == 1 && sh->last_status != 0) should_run = false;
        if (prev_op == 2 && sh->last_status == 0) should_run = false;

        if (should_run && slen > 0U) {
            char expanded[SHELL_MAX_LINE * 2U];
            expand_env_vars(sh, seg_start, expanded, sizeof(expanded));
            sh->last_status = execute_pipeline(sh, expanded, bg);
        }
        prev_op = next_op;
        if (!sh->logged_in) break;
    }
}

/* =========================================================================
 * Interactive Login & Main Shell Loop
 * ========================================================================= */
static void do_login(shell_state_t *sh) {
    char user_buf[USER_NAME_MAX];
    char pass_buf[64];

    for (;;) {
        console_set_color(VGA_COLOR_LIGHT_CYAN, VGA_COLOR_BLACK);
        console_puts("\nfsk-node0 login: ");
        console_set_color(VGA_COLOR_LIGHT_GREY, VGA_COLOR_BLACK);
        if (!read_line_interactive(sh, user_buf, sizeof(user_buf), false, false)) {
            continue;
        }
        if (user_buf[0] == '\0') continue;

        console_puts("Password: ");
        if (!read_line_interactive(sh, pass_buf, sizeof(pass_buf), true, false)) {
            continue;
        }

        uint32_t uid = 0U, gid = 0U;
        fs_status_t st = user_authenticate(user_buf, pass_buf, &uid, &gid);
        memzero_explicit(pass_buf, sizeof(pass_buf));

        if (st == FS_OK) {
            const user_account_t *u = user_find_by_uid(uid);
            proc_t *cur = proc_current();
            cur->uid = uid;
            cur->gid = gid;
            sh->uid  = uid;
            sh->gid  = gid;
            sh->logged_in   = true;
            sh->last_status = 0;

            const char *home = u ? u->home : "/";
            strlcpy(cur->cwd, home, sizeof(cur->cwd));
            strlcpy(sh->cwd, home, sizeof(sh->cwd));

            memset(sh->env, 0, sizeof(sh->env));
            shell_env_set(sh, "USER",  u ? u->name : user_buf);
            shell_env_set(sh, "HOME",  home);
            shell_env_set(sh, "PWD",   home);
            shell_env_set(sh, "SHELL", "/bin/fsh");
            shell_env_set(sh, "OS",    "FSK");

            char lmsg[96];
            snprintf(lmsg, sizeof(lmsg), "User '%s' (uid=%u) logged in on tty",
                     u ? u->name : user_buf, uid);
            ipc_send("syslog", 1U, lmsg, strlen(lmsg), false);

            /* Print /etc/motd */
            vfs_file_t *motd = NULL;
            if (vfs_open((vfs_cred_t){ uid, gid }, "/", "/etc/motd", VFS_O_RDONLY, 0, &motd) == FS_OK) {
                char buf[512];
                ptrdiff_t n = vfs_read(motd, buf, sizeof(buf));
                if (n > 0) console_write(buf, (size_t)n);
                vfs_close(motd);
            }
            return;
        }

        console_set_color(VGA_COLOR_LIGHT_RED, VGA_COLOR_BLACK);
        console_puts("Login incorrect. (Default accounts: root/root, guest/guest)\n");
        console_set_color(VGA_COLOR_LIGHT_GREY, VGA_COLOR_BLACK);
    }
}

int shell_process_main(void *arg) {
    FS_UNUSED_ARG(arg);
    shell_state_t *sh = (shell_state_t *)calloc(1U, sizeof(shell_state_t));
    if (!sh) return 1;

    console_set_fg_pid(proc_current_pid());

    console_set_color(VGA_COLOR_LIGHT_GREEN, VGA_COLOR_BLACK);
    console_puts("\n============================================================\n");
    console_puts("  FSK (FreeStanding Kernel) v0.1 x86_64 Monolithic OS\n");
    console_puts("  100% Built on freestanding_lib | Default: root/root, guest/guest\n");
    console_puts("============================================================\n");
    console_set_color(VGA_COLOR_LIGHT_GREY, VGA_COLOR_BLACK);

    char line[SHELL_MAX_LINE];
    for (;;) {
        if (!sh->logged_in) {
            do_login(sh);
        }

        console_set_color((sh->uid == UID_ROOT) ? VGA_COLOR_LIGHT_RED : VGA_COLOR_LIGHT_GREEN,
                          VGA_COLOR_BLACK);
        console_printf("%s@fsk", user_name_or_unknown(sh->uid));
        console_set_color(VGA_COLOR_LIGHT_GREY, VGA_COLOR_BLACK);
        console_putc(':');
        console_set_color(VGA_COLOR_LIGHT_CYAN, VGA_COLOR_BLACK);
        console_puts(sh->cwd);
        console_set_color(VGA_COLOR_LIGHT_GREY, VGA_COLOR_BLACK);
        console_puts((sh->uid == UID_ROOT) ? "# " : "$ ");

        if (!read_line_interactive(sh, line, sizeof(line), false, true)) {
            console_puts("logout\n");
            sh->logged_in = false;
            continue;
        }
        if (line[0] == '\0') continue;

        history_push(sh, line);
        execute_line(sh, line);
    }
}
