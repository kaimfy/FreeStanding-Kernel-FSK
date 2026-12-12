#include "kernel/proc.h"
#include "kernel/arch.h"
#include "kernel/kmem.h"
#include "kernel/console.h"
#include "kernel/user.h"
#include "kernel/klog.h"

static proc_t          g_procs[PROC_MAX_COUNT];
static fs_ilist_node_t g_ready_queues[PROC_PRIO_LEVELS];
static fs_ilist_node_t g_sleep_queue;
static fs_spinlock_t   g_sched_lock = FS_SPINLOCK_INIT;
static fs_atomic32_t   g_preempt_disable = { 0 };
static int32_t         g_next_pid = 1;
static proc_t         *g_current = NULL;
static proc_t         *g_idle    = NULL;
static bool            g_sched_ready = false;

static wait_queue_t    g_console_wq;
static fs_spinlock_t   g_console_wait_lock = FS_SPINLOCK_INIT;

static const uint32_t g_prio_slices[PROC_PRIO_LEVELS] = { 2U, 4U, 6U, 8U };

static void remove_from_sched_list_locked(proc_t *p) {
    if (p && p->in_sched_list) {
        fs_ilist_remove(&p->sched_node);
        p->in_sched_list = false;
    }
}

static void enqueue_ready_locked(proc_t *p) {
    if (!p || p == g_idle) return;
    if (p->state == PROC_ZOMBIE || p->state == PROC_UNUSED || p->state == PROC_STOPPED) {
        return;
    }
    remove_from_sched_list_locked(p);
    p->state = PROC_READY;
    uint8_t pr = (p->priority < PROC_PRIO_LEVELS) ? p->priority : PROC_PRIO_NORMAL;
    fs_ilist_push_back(&g_ready_queues[pr], &p->sched_node);
    p->in_sched_list = true;
}

static proc_t *pick_next_locked(void) {
    for (int pr = (int)PROC_PRIO_LEVELS - 1; pr >= 0; pr--) {
        if (!fs_ilist_is_empty(&g_ready_queues[pr])) {
            fs_ilist_node_t *node = fs_ilist_pop_front(&g_ready_queues[pr]);
            proc_t *p = FS_ILIST_ENTRY(node, proc_t, sched_node);
            p->in_sched_list = false;
            return p;
        }
    }
    return g_idle;
}

static bool has_runnable_locked(void) {
    for (int pr = (int)PROC_PRIO_LEVELS - 1; pr >= 0; pr--) {
        if (!fs_ilist_is_empty(&g_ready_queues[pr])) return true;
    }
    return false;
}

static void proc_trampoline(void *arg) {
    proc_t *self = (proc_t *)arg;
    /* Freshly scheduled process always starts with interrupts enabled */
    fs_cpu_sti();
    int rc = 0;
    if (self && self->entry) {
        rc = self->entry(self->arg);
    }
    proc_exit(rc);
}

static void on_console_intr(int32_t fg_pid) {
    if (fg_pid > 1) {
        proc_send_signal(UID_ROOT, fg_pid, SIG_INT);
    }
}

static void on_pit_tick(uint64_t now_ticks) {
    if (!g_sched_ready) return;

    bool should_preempt = false;
    uint64_t flags = fs_spinlock_lock_irqsave(&g_sched_lock);

    /* Wake any sleeping processes whose timer expired */
    fs_ilist_node_t *pos = NULL, *tmp = NULL;
    FS_ILIST_FOREACH_SAFE(pos, tmp, &g_sleep_queue) {
        proc_t *p = FS_ILIST_ENTRY(pos, proc_t, sched_node);
        if (now_ticks >= p->wake_tick) {
            fs_ilist_remove(&p->sched_node);
            p->in_sched_list = false;
            enqueue_ready_locked(p);
        }
    }

    if (g_current) {
        g_current->ticks_used++;
        if (g_current != g_idle) {
            if (g_current->slice_rem > 0U) {
                g_current->slice_rem--;
            }
            if (g_current->slice_rem == 0U &&
                fs_atomic32_load(&g_preempt_disable) == 0 &&
                has_runnable_locked()) {
                should_preempt = true;
            }
        } else if (fs_atomic32_load(&g_preempt_disable) == 0 && has_runnable_locked()) {
            should_preempt = true;
        }
    }

    fs_spinlock_unlock_irqrestore(&g_sched_lock, flags);

    if (should_preempt) {
        sched_schedule();
    }
}

void proc_init(void) {
    memset(g_procs, 0, sizeof(g_procs));
    fs_spinlock_init(&g_sched_lock);
    fs_atomic32_init(&g_preempt_disable, 0);
    for (size_t i = 0U; i < PROC_PRIO_LEVELS; i++) {
        fs_ilist_init(&g_ready_queues[i]);
    }
    fs_ilist_init(&g_sleep_queue);
    waitq_init(&g_console_wq);
    fs_spinlock_init(&g_console_wait_lock);

    /* PID 0: Idle / Boot kernel context */
    proc_t *idle = &g_procs[0];
    idle->pid        = 0;
    idle->ppid       = 0;
    idle->uid        = UID_ROOT;
    idle->gid        = GID_ROOT;
    idle->state      = PROC_RUNNING;
    idle->priority   = PROC_PRIO_LOW;
    idle->time_slice = 1U;
    idle->slice_rem  = 1U;
    idle->start_ms   = pit_uptime_ms();
    strlcpy(idle->name, "idle", sizeof(idle->name));
    strlcpy(idle->cwd, "/", sizeof(idle->cwd));
    fs_fpu_init(&idle->fpu);
    waitq_init(&idle->exit_waitq);

    /* Open /dev/tty as default stdio for PID 0 */
    vfs_cred_t root = { UID_ROOT, GID_ROOT };
    vfs_file_t *tty_in = NULL, *tty_out = NULL, *tty_err = NULL;
    if (vfs_open(root, "/", "/dev/tty", VFS_O_RDONLY, 0, &tty_in) == FS_OK) {
        idle->fds[0] = tty_in;
    }
    if (vfs_open(root, "/", "/dev/tty", VFS_O_WRONLY, 0, &tty_out) == FS_OK) {
        idle->fds[1] = tty_out;
    }
    if (vfs_open(root, "/", "/dev/tty", VFS_O_WRONLY, 0, &tty_err) == FS_OK) {
        idle->fds[2] = tty_err;
    }

    g_idle        = idle;
    g_current     = idle;
    g_next_pid    = 1;
    g_sched_ready = true;

    console_set_hooks(sched_wake_console_waiters, on_console_intr);
    pit_set_hook(on_pit_tick);
}

proc_t *proc_current(void) {
    return g_current;
}

int32_t proc_current_pid(void) {
    return g_current ? g_current->pid : 0;
}

vfs_cred_t proc_current_cred(void) {
    vfs_cred_t c = { UID_ROOT, GID_ROOT };
    if (g_current) {
        c.uid = g_current->uid;
        c.gid = g_current->gid;
    }
    return c;
}

void sched_preempt_disable(void) {
    fs_atomic32_fetch_add(&g_preempt_disable, 1);
}

void sched_preempt_enable(void) {
    fs_atomic32_fetch_sub(&g_preempt_disable, 1);
}

void sched_enqueue_ready(proc_t *p) {
    uint64_t flags = fs_spinlock_lock_irqsave(&g_sched_lock);
    enqueue_ready_locked(p);
    fs_spinlock_unlock_irqrestore(&g_sched_lock, flags);
}

static void switch_to_next_locked(uint64_t saved_irq_flags) {
    proc_t *prev = g_current;
    if (prev && prev != g_idle && prev->state == PROC_RUNNING) {
        enqueue_ready_locked(prev);
    } else if (prev == g_idle && g_idle->state == PROC_RUNNING) {
        g_idle->state = PROC_READY;
    }

    proc_t *next = pick_next_locked();
    if (!next) {
        next = g_idle;
    }

    if (next == prev) {
        if (next && next->state == PROC_READY) {
            next->state = PROC_RUNNING;
        }
        if (next) {
            next->slice_rem = next->time_slice;
        }
        fs_spinlock_unlock_irqrestore(&g_sched_lock, saved_irq_flags);
        return;
    }

    g_current       = next;
    next->state     = PROC_RUNNING;
    next->slice_rem = next->time_slice;

    if (next->stack_base) {
        gdt_set_kernel_stack((uint64_t)((uintptr_t)next->stack_base + next->stack_size));
    }

    fs_fpu_save(&prev->fpu);
    /* Release sched lock BEFORE switching, keeping IF=0 via raw unlock */
    fs_spinlock_unlock(&g_sched_lock);

    fs_fpu_restore(&next->fpu);
    fs_context_switch(&prev->ctx, &next->ctx);

    /* Resumed later when another task switches back to prev */
    fs_cpu_irq_restore(saved_irq_flags);
}

void sched_schedule(void) {
    if (!g_sched_ready) return;
    uint64_t flags = fs_spinlock_lock_irqsave(&g_sched_lock);
    switch_to_next_locked(flags);
}

void sched_block_current(wait_queue_t *wq, fs_spinlock_t *outer_lock, uint64_t irq_flags) {
    if (!g_sched_ready || !g_current || g_current == g_idle) {
        if (outer_lock) fs_spinlock_unlock_irqrestore(outer_lock, irq_flags);
        fs_cpu_sti();
        fs_cpu_hlt();
        return;
    }

    proc_t *self = g_current;
    fs_spinlock_lock(&wq->lock);
    if (!self->in_wait_list) {
        fs_ilist_push_back(&wq->waiters, &self->wait_node);
        self->in_wait_list = true;
    }
    fs_spinlock_unlock(&wq->lock);

    fs_spinlock_lock(&g_sched_lock);
    self->state = PROC_BLOCKED;
    /* Release caller's lock while keeping IF=0 and g_sched_lock held -> zero lost wakeups */
    if (outer_lock) {
        fs_spinlock_unlock(outer_lock);
    }
    switch_to_next_locked(irq_flags);
}

void sched_wake_console_waiters(void) {
    if (g_sched_ready) {
        waitq_wake_all(&g_console_wq);
    }
}

void sched_wait_for_console_input(void) {
    if (!g_sched_ready || !g_current || g_current == g_idle) {
        fs_cpu_sti();
        fs_cpu_hlt();
        return;
    }
    uint64_t flags = fs_spinlock_lock_irqsave(&g_console_wait_lock);
    if (console_has_input() || proc_should_exit()) {
        fs_spinlock_unlock_irqrestore(&g_console_wait_lock, flags);
        return;
    }
    sched_block_current(&g_console_wq, &g_console_wait_lock, flags);
}

static proc_t *find_proc_locked(int32_t pid) {
    for (size_t i = 0U; i < PROC_MAX_COUNT; i++) {
        if (g_procs[i].state != PROC_UNUSED && g_procs[i].pid == pid) {
            return &g_procs[i];
        }
    }
    return NULL;
}

static void release_proc_slot_locked(proc_t *p) {
    if (!p || p == g_idle) return;
    remove_from_sched_list_locked(p);
    if (p->stack_base) {
        kmem_free_frames(p->stack_base, PROC_STACK_PAGES);
        p->stack_base = NULL;
    }
    p->state = PROC_UNUSED;
    p->pid   = 0;
}

void proc_reap_detached(void) {
    uint64_t flags = fs_spinlock_lock_irqsave(&g_sched_lock);
    for (size_t i = 1U; i < PROC_MAX_COUNT; i++) {
        if (g_procs[i].state == PROC_ZOMBIE && g_procs[i].detached) {
            release_proc_slot_locked(&g_procs[i]);
        }
    }
    fs_spinlock_unlock_irqrestore(&g_sched_lock, flags);
}

int32_t proc_spawn(const char *name, proc_entry_fn entry, void *arg,
                   uint8_t priority, const proc_spawn_opts_t *opts) {
    if (!g_sched_ready || !entry) return -1;
    proc_reap_detached();

    void *stack = kmem_alloc_frames(PROC_STACK_PAGES);
    if (!stack) return -1;

    uint64_t flags = fs_spinlock_lock_irqsave(&g_sched_lock);
    proc_t *slot = NULL;
    for (size_t i = 1U; i < PROC_MAX_COUNT; i++) {
        if (g_procs[i].state == PROC_UNUSED) {
            slot = &g_procs[i];
            break;
        }
    }
    if (!slot) {
        fs_spinlock_unlock_irqrestore(&g_sched_lock, flags);
        kmem_free_frames(stack, PROC_STACK_PAGES);
        return -1;
    }

    proc_t *parent = g_current ? g_current : g_idle;
    memset(slot, 0, sizeof(*slot));

    slot->pid        = g_next_pid++;
    slot->ppid       = parent ? parent->pid : 0;
    slot->uid        = (opts && opts->override_cred) ? opts->uid : (parent ? parent->uid : UID_ROOT);
    slot->gid        = (opts && opts->override_cred) ? opts->gid : (parent ? parent->gid : GID_ROOT);
    slot->priority   = (priority < PROC_PRIO_LEVELS) ? priority : PROC_PRIO_NORMAL;
    slot->time_slice = g_prio_slices[slot->priority];
    slot->slice_rem  = slot->time_slice;
    slot->start_ms   = pit_uptime_ms();
    slot->detached   = opts ? opts->detached : false;
    slot->stack_base = stack;
    slot->stack_size = PROC_STACK_SIZE;
    slot->entry      = entry;
    slot->arg        = arg;
    strlcpy(slot->name, name ? name : "task", sizeof(slot->name));
    strlcpy(slot->cwd, (opts && opts->cwd) ? opts->cwd : (parent ? parent->cwd : "/"),
            sizeof(slot->cwd));

    /* Set up standard file descriptors 0/1/2 */
    vfs_file_t *in_f  = (opts && opts->stdin_file)  ? opts->stdin_file  : (parent ? parent->fds[0] : NULL);
    vfs_file_t *out_f = (opts && opts->stdout_file) ? opts->stdout_file : (parent ? parent->fds[1] : NULL);
    vfs_file_t *err_f = (opts && opts->stderr_file) ? opts->stderr_file : (parent ? parent->fds[2] : NULL);
    if (in_f)  slot->fds[0] = vfs_file_retain(in_f);
    if (out_f) slot->fds[1] = vfs_file_retain(out_f);
    if (err_f) slot->fds[2] = vfs_file_retain(err_f);

    waitq_init(&slot->exit_waitq);
    fs_fpu_init(&slot->fpu);
    fs_context_init(&slot->ctx, stack, PROC_STACK_SIZE, proc_trampoline, slot);

    slot->state = PROC_READY;
    enqueue_ready_locked(slot);
    int32_t new_pid = slot->pid;
    fs_spinlock_unlock_irqrestore(&g_sched_lock, flags);
    return new_pid;
}

FS_NORETURN void proc_exit(int exit_code) {
    proc_t *self = g_current;
    if (!self || self == g_idle) {
        kernel_panic("proc_exit called by idle task");
    }

    /* Close all open file descriptors (flushes pipe EOFs!) */
    for (size_t i = 0U; i < PROC_MAX_FDS; i++) {
        if (self->fds[i]) {
            vfs_close(self->fds[i]);
            self->fds[i] = NULL;
        }
    }

    if (console_get_fg_pid() == self->pid) {
        console_set_fg_pid(self->ppid);
    }

    uint64_t flags = fs_spinlock_lock_irqsave(&g_sched_lock);
    self->exit_code = exit_code;
    self->state     = PROC_ZOMBIE;
    fs_spinlock_unlock_irqrestore(&g_sched_lock, flags);

    waitq_wake_all(&self->exit_waitq);

    for (;;) {
        sched_schedule();
    }
}

fs_status_t proc_waitpid(int32_t pid, int *out_exit_code) {
    if (!g_sched_ready || pid <= 0) return FS_ERR_INVALID_ARG;

    for (;;) {
        uint64_t flags = fs_cpu_irq_save();
        fs_spinlock_lock(&g_sched_lock);
        proc_t *target = find_proc_locked(pid);
        if (!target) {
            fs_spinlock_unlock(&g_sched_lock);
            fs_cpu_irq_restore(flags);
            return FS_ERR_NOT_FOUND;
        }
        if (target->state == PROC_ZOMBIE) {
            if (out_exit_code) *out_exit_code = target->exit_code;
            release_proc_slot_locked(target);
            fs_spinlock_unlock(&g_sched_lock);
            fs_cpu_irq_restore(flags);
            return FS_OK;
        }
        wait_queue_t *ewq = &target->exit_waitq;
        fs_spinlock_unlock(&g_sched_lock);

        /* IF=0 guarantees target cannot exit & wake before we enqueue onto ewq */
        sched_block_current(ewq, NULL, flags);
    }
}

void proc_yield(void) {
    sched_schedule();
}

void proc_sleep_ms(uint64_t ms) {
    if (!g_sched_ready || ms == 0ULL) {
        proc_yield();
        return;
    }
    uint64_t ticks = (ms * (uint64_t)pit_hz() + 999ULL) / 1000ULL;
    if (ticks == 0ULL) ticks = 1ULL;

    uint64_t flags = fs_spinlock_lock_irqsave(&g_sched_lock);
    proc_t *self = g_current;
    if (!self || self == g_idle) {
        fs_spinlock_unlock_irqrestore(&g_sched_lock, flags);
        return;
    }
    self->wake_tick = pit_ticks() + ticks;
    self->state     = PROC_SLEEPING;
    remove_from_sched_list_locked(self);
    fs_ilist_push_back(&g_sleep_queue, &self->sched_node);
    self->in_sched_list = true;
    switch_to_next_locked(flags);
}

fs_status_t proc_set_priority(uint32_t caller_uid, int32_t pid, uint8_t new_prio) {
    if (new_prio >= PROC_PRIO_LEVELS) return FS_ERR_OUT_OF_RANGE;
    uint64_t flags = fs_spinlock_lock_irqsave(&g_sched_lock);
    proc_t *p = find_proc_locked(pid);
    if (!p) {
        fs_spinlock_unlock_irqrestore(&g_sched_lock, flags);
        return FS_ERR_NOT_FOUND;
    }
    if (caller_uid != UID_ROOT && caller_uid != p->uid) {
        fs_spinlock_unlock_irqrestore(&g_sched_lock, flags);
        return FS_ERR_PERMISSION;
    }
    p->priority   = new_prio;
    p->time_slice = g_prio_slices[new_prio];
    if (p->state == PROC_READY) {
        enqueue_ready_locked(p);
    }
    fs_spinlock_unlock_irqrestore(&g_sched_lock, flags);
    return FS_OK;
}

fs_status_t proc_send_signal(uint32_t caller_uid, int32_t pid, uint32_t sig) {
    if (pid <= 1) return FS_ERR_PERMISSION; /* Protect idle (0) and init (1) */
    if (sig >= 32U) return FS_ERR_INVALID_ARG;

    uint64_t flags = fs_spinlock_lock_irqsave(&g_sched_lock);
    proc_t *p = find_proc_locked(pid);
    if (!p) {
        fs_spinlock_unlock_irqrestore(&g_sched_lock, flags);
        return FS_ERR_NOT_FOUND;
    }
    if (caller_uid != UID_ROOT && caller_uid != p->uid) {
        fs_spinlock_unlock_irqrestore(&g_sched_lock, flags);
        return FS_ERR_PERMISSION;
    }

    p->pending_signals |= FS_BIT32(sig);

    if (sig == SIG_STOP) {
        if (p->state == PROC_READY || p->state == PROC_RUNNING || p->state == PROC_SLEEPING) {
            remove_from_sched_list_locked(p);
            p->state = PROC_STOPPED;
        }
    } else if (sig == SIG_CONT) {
        if (p->state == PROC_STOPPED) {
            p->state = PROC_READY;
            enqueue_ready_locked(p);
        }
    } else if (sig == SIG_KILL || sig == SIG_TERM || sig == SIG_INT) {
        if (p->state == PROC_SLEEPING || p->state == PROC_STOPPED || p->state == PROC_BLOCKED) {
            remove_from_sched_list_locked(p);
            if (p->in_wait_list) {
                fs_ilist_remove(&p->wait_node);
                p->in_wait_list = false;
            }
            p->state = PROC_READY;
            enqueue_ready_locked(p);
        }
    }

    fs_spinlock_unlock_irqrestore(&g_sched_lock, flags);
    return FS_OK;
}

bool proc_has_pending_signal(uint32_t sig) {
    if (!g_current || sig >= 32U) return false;
    return (g_current->pending_signals & FS_BIT32(sig)) != 0U;
}

uint32_t proc_consume_signals(uint32_t mask) {
    if (!g_current) return 0U;
    uint64_t flags = fs_spinlock_lock_irqsave(&g_sched_lock);
    uint32_t got = g_current->pending_signals & mask;
    g_current->pending_signals &= ~mask;
    fs_spinlock_unlock_irqrestore(&g_sched_lock, flags);
    return got;
}

bool proc_should_exit(void) {
    if (!g_current) return false;
    uint32_t fatal = FS_BIT32(SIG_KILL) | FS_BIT32(SIG_TERM) | FS_BIT32(SIG_INT);
    return (g_current->pending_signals & fatal) != 0U;
}

/* =========================================================================
 * Per-Process File Descriptor Helpers
 * ========================================================================= */
int proc_fd_alloc(proc_t *p, vfs_file_t *file) {
    if (!p || !file) return -1;
    for (int i = 0; i < (int)PROC_MAX_FDS; i++) {
        if (p->fds[i] == NULL) {
            p->fds[i] = file;
            return i;
        }
    }
    return -1;
}

vfs_file_t *proc_fd_get(int fd) {
    if (!g_current || fd < 0 || fd >= (int)PROC_MAX_FDS) return NULL;
    return g_current->fds[fd];
}

fs_status_t proc_fd_close(int fd) {
    if (!g_current || fd < 0 || fd >= (int)PROC_MAX_FDS || !g_current->fds[fd]) {
        return FS_ERR_BAD_FD;
    }
    vfs_close(g_current->fds[fd]);
    g_current->fds[fd] = NULL;
    return FS_OK;
}

ptrdiff_t proc_fd_read(int fd, void *buf, size_t len) {
    vfs_file_t *f = proc_fd_get(fd);
    if (!f) return (ptrdiff_t)FS_ERR_BAD_FD;
    return vfs_read(f, buf, len);
}

ptrdiff_t proc_fd_write(int fd, const void *buf, size_t len) {
    vfs_file_t *f = proc_fd_get(fd);
    if (!f) {
        if (fd == 1 || fd == 2) {
            console_write((const char *)buf, len);
            return (ptrdiff_t)len;
        }
        return (ptrdiff_t)FS_ERR_BAD_FD;
    }
    return vfs_write(f, buf, len);
}

typedef struct {
    int    fd;
    char   buf[256];
    size_t pos;
} fd_emit_ctx_t;

static void fd_emit_flush(fd_emit_ctx_t *e) {
    if (e->pos > 0U) {
        proc_fd_write(e->fd, e->buf, e->pos);
        e->pos = 0U;
    }
}

static void fd_emit_char(char c, void *ctx) {
    fd_emit_ctx_t *e = (fd_emit_ctx_t *)ctx;
    e->buf[e->pos++] = c;
    if (e->pos >= sizeof(e->buf)) {
        fd_emit_flush(e);
    }
}

int proc_fd_printf(int fd, const char *fmt, ...) {
    fd_emit_ctx_t e;
    e.fd  = fd;
    e.pos = 0U;
    va_list ap;
    va_start(ap, fmt);
    int n = fs_vformat(fd_emit_char, &e, fmt, ap);
    va_end(ap);
    fd_emit_flush(&e);
    return n;
}

const char *proc_state_name(proc_state_t st) {
    switch (st) {
        case PROC_READY:    return "READY";
        case PROC_RUNNING:  return "RUN";
        case PROC_BLOCKED:  return "BLOCK";
        case PROC_SLEEPING: return "SLEEP";
        case PROC_STOPPED:  return "STOP";
        case PROC_ZOMBIE:   return "ZOMBIE";
        default:            return "UNUSED";
    }
}

size_t proc_active_count(void) {
    size_t count = 0U;
    uint64_t flags = fs_spinlock_lock_irqsave(&g_sched_lock);
    for (size_t i = 0U; i < PROC_MAX_COUNT; i++) {
        if (g_procs[i].state != PROC_UNUSED) count++;
    }
    fs_spinlock_unlock_irqrestore(&g_sched_lock, flags);
    return count;
}

size_t proc_format_table(char *buf, size_t cap) {
    if (!buf || cap == 0U) return 0U;
    proc_reap_detached();

    size_t pos = 0U;
    int hdr = snprintf(buf, cap, "%-4s %-4s %-10s %-6s %-4s %-8s %s\n",
                       "PID", "PPID", "USER", "STATE", "PRIO", "TICKS", "NAME");
    if (hdr > 0 && (size_t)hdr < cap) pos = (size_t)hdr;

    uint64_t flags = fs_spinlock_lock_irqsave(&g_sched_lock);
    for (size_t i = 0U; i < PROC_MAX_COUNT && pos + 80U < cap; i++) {
        const proc_t *p = &g_procs[i];
        if (p->state == PROC_UNUSED) continue;
        int w = snprintf(buf + pos, cap - pos,
                         "%-4d %-4d %-10s %-6s %-4u %-8llu %s\n",
                         p->pid, p->ppid,
                         user_name_or_unknown(p->uid),
                         proc_state_name(p->state),
                         (unsigned)p->priority,
                         (unsigned long long)p->ticks_used,
                         p->name);
        if (w > 0 && pos + (size_t)w < cap) pos += (size_t)w;
    }
    fs_spinlock_unlock_irqrestore(&g_sched_lock, flags);
    return pos;
}
