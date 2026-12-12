#ifndef FSK_PROC_H
#define FSK_PROC_H

#include "freestanding.h"
#include "kernel/vfs.h"
#include "kernel/sync.h"

#define PROC_MAX_COUNT  64U
#define PROC_NAME_MAX   32U
#define PROC_MAX_FDS    16U
#define PROC_STACK_PAGES 4U
#define PROC_STACK_SIZE  (PROC_STACK_PAGES * 4096U)

/* Priority levels */
#define PROC_PRIO_LOW    0U
#define PROC_PRIO_NORMAL 1U
#define PROC_PRIO_HIGH   2U
#define PROC_PRIO_SYSTEM 3U
#define PROC_PRIO_LEVELS 4U

/* Flow-control signals */
#define SIG_INT  2U
#define SIG_KILL 9U
#define SIG_USR1 10U
#define SIG_TERM 15U
#define SIG_CONT 18U
#define SIG_STOP 19U

typedef enum proc_state {
    PROC_UNUSED   = 0,
    PROC_READY    = 1,
    PROC_RUNNING  = 2,
    PROC_BLOCKED  = 3,
    PROC_SLEEPING = 4,
    PROC_STOPPED  = 5,
    PROC_ZOMBIE   = 6
} proc_state_t;

typedef int (*proc_entry_fn)(void *arg);

typedef struct proc_spawn_opts {
    uint32_t    uid;
    uint32_t    gid;
    bool        override_cred;
    const char *cwd;
    vfs_file_t *stdin_file;
    vfs_file_t *stdout_file;
    vfs_file_t *stderr_file;
    bool        detached;
} proc_spawn_opts_t;

typedef struct proc {
    int32_t         pid;
    int32_t         ppid;
    uint32_t        uid;
    uint32_t        gid;
    char            name[PROC_NAME_MAX];
    char            cwd[VFS_PATH_MAX];
    proc_state_t    state;
    uint8_t         priority;
    uint32_t        time_slice;
    uint32_t        slice_rem;
    uint64_t        ticks_used;
    uint64_t        wake_tick;
    uint64_t        start_ms;
    int             exit_code;
    uint32_t        pending_signals;
    bool            detached;
    bool            in_sched_list;
    bool            in_wait_list;

    void           *stack_base;
    size_t          stack_size;
    fs_context_t    ctx;
    fs_fpu_state_t  fpu;
    proc_entry_fn   entry;
    void           *arg;

    vfs_file_t     *fds[PROC_MAX_FDS];
    fs_ilist_node_t sched_node;
    fs_ilist_node_t wait_node;
    wait_queue_t    exit_waitq;
} proc_t;

void        proc_init(void);
proc_t     *proc_current(void);
int32_t     proc_current_pid(void);
vfs_cred_t  proc_current_cred(void);

int32_t     proc_spawn(const char *name, proc_entry_fn entry, void *arg,
                       uint8_t priority, const proc_spawn_opts_t *opts);
FS_NORETURN void proc_exit(int exit_code);
fs_status_t proc_waitpid(int32_t pid, int *out_exit_code);
void        proc_reap_detached(void);

void        proc_yield(void);
void        proc_sleep_ms(uint64_t ms);
fs_status_t proc_set_priority(uint32_t caller_uid, int32_t pid, uint8_t new_prio);
fs_status_t proc_send_signal(uint32_t caller_uid, int32_t pid, uint32_t sig);
bool        proc_has_pending_signal(uint32_t sig);
uint32_t    proc_consume_signals(uint32_t mask);
bool        proc_should_exit(void);

/* Preemption control & scheduler internal hooks (used by sync.c & pit.c) */
void        sched_preempt_disable(void);
void        sched_preempt_enable(void);
void        sched_schedule(void);
void        sched_enqueue_ready(proc_t *p);
void        sched_block_current(wait_queue_t *wq, fs_spinlock_t *outer_lock, uint64_t irq_flags);
void        sched_wake_console_waiters(void);
void        sched_wait_for_console_input(void);

/* Per-process FD I/O helpers */
int         proc_fd_alloc(proc_t *p, vfs_file_t *file);
vfs_file_t *proc_fd_get(int fd);
fs_status_t proc_fd_close(int fd);
ptrdiff_t   proc_fd_read(int fd, void *buf, size_t len);
ptrdiff_t   proc_fd_write(int fd, const void *buf, size_t len);
int         proc_fd_printf(int fd, const char *fmt, ...);

/* Inspection */
size_t      proc_active_count(void);
size_t      proc_format_table(char *buf, size_t cap);
const char *proc_state_name(proc_state_t st);

#endif /* FSK_PROC_H */
