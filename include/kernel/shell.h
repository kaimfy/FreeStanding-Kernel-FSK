#ifndef FSK_SHELL_H
#define FSK_SHELL_H

#include "freestanding.h"
#include "kernel/proc.h"

#define SHELL_MAX_LINE  256U
#define SHELL_MAX_ARGS   32U
#define SHELL_MAX_ENV    32U
#define SHELL_HIST_MAX   32U

typedef struct shell_env_entry {
    char key[32];
    char val[128];
    bool used;
} shell_env_entry_t;

typedef struct shell_state {
    uint32_t          uid;
    uint32_t          gid;
    bool              logged_in;
    int               last_status;
    char              cwd[VFS_PATH_MAX];
    shell_env_entry_t env[SHELL_MAX_ENV];
    char              history[SHELL_HIST_MAX][SHELL_MAX_LINE];
    size_t            hist_count;
} shell_state_t;

typedef int (*cmd_handler_fn)(int argc, char **argv, shell_state_t *sh);

typedef struct cmd_entry {
    const char    *name;
    const char    *usage;
    const char    *summary;
    bool           in_process; /* Must run inside shell process (e.g. cd, su, export) */
    cmd_handler_fn fn;
} cmd_entry_t;

/* Entry point for the interactive terminal shell process */
int                shell_process_main(void *arg);

/* Command registry (implemented in commands.c) */
const cmd_entry_t *shell_find_command(const char *name);
const cmd_entry_t *shell_command_table(size_t *out_count);

/* Shell environment helpers */
const char        *shell_env_get(const shell_state_t *sh, const char *key);
void               shell_env_set(shell_state_t *sh, const char *key, const char *val);
void               shell_env_unset(shell_state_t *sh, const char *key);

#endif /* FSK_SHELL_H */
