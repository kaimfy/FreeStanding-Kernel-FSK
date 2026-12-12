#include "kernel/ipc.h"
#include "kernel/proc.h"
#include "kernel/kmem.h"
#include "kernel/klog.h"
#include "kernel/user.h"
#include "kernel/arch.h"

/* =========================================================================
 * 1. Kernel Pipes (fs_ringbuf_t + Wait Queues)
 * ========================================================================= */
struct ipc_pipe {
    fs_spinlock_t lock;
    fs_ringbuf_t  rb;
    wait_queue_t  read_wq;
    wait_queue_t  write_wq;
    uint32_t      readers;
    uint32_t      writers;
    uint64_t      total_bytes;
};

static fs_atomic_u32_t g_active_pipes = { 0U };

fs_status_t ipc_pipe_create(vfs_file_t **out_read_end, vfs_file_t **out_write_end) {
    if (!out_read_end || !out_write_end) return FS_ERR_INVALID_ARG;

    ipc_pipe_t *p = (ipc_pipe_t *)calloc(1U, sizeof(ipc_pipe_t));
    if (!p) return FS_ERR_NO_MEM;

    fs_spinlock_init(&p->lock);
    waitq_init(&p->read_wq);
    waitq_init(&p->write_wq);
    if (fs_ringbuf_init(&p->rb, sizeof(uint8_t), IPC_PIPE_BUF_SIZE, kmem_allocator()) != FS_OK) {
        free(p);
        return FS_ERR_NO_MEM;
    }
    p->readers = 1U;
    p->writers = 1U;

    vfs_file_t *rf = vfs_wrap_pipe(p, false);
    vfs_file_t *wf = vfs_wrap_pipe(p, true);
    if (!rf || !wf) {
        if (rf) free(rf);
        if (wf) free(wf);
        fs_ringbuf_destroy(&p->rb);
        free(p);
        return FS_ERR_NO_MEM;
    }

    fs_atomic_u32_fetch_add(&g_active_pipes, 1U);
    *out_read_end  = rf;
    *out_write_end = wf;
    return FS_OK;
}

ptrdiff_t ipc_pipe_read(ipc_pipe_t *pipe, void *buf, size_t len) {
    if (!pipe || (!buf && len > 0U)) return (ptrdiff_t)FS_ERR_INVALID_ARG;
    if (len == 0U) return 0;

    uint8_t *out = (uint8_t *)buf;
    size_t got = 0U;

    for (;;) {
        uint64_t flags = fs_spinlock_lock_irqsave(&pipe->lock);
        while (got < len && !fs_ringbuf_is_empty(&pipe->rb)) {
            uint8_t b = 0U;
            fs_ringbuf_dequeue(&pipe->rb, &b);
            out[got++] = b;
        }
        if (got > 0U) {
            fs_spinlock_unlock_irqrestore(&pipe->lock, flags);
            waitq_wake_all(&pipe->write_wq);
            return (ptrdiff_t)got;
        }
        if (pipe->writers == 0U) {
            fs_spinlock_unlock_irqrestore(&pipe->lock, flags);
            return 0; /* EOF */
        }
        if (proc_should_exit()) {
            fs_spinlock_unlock_irqrestore(&pipe->lock, flags);
            return (ptrdiff_t)FS_ERR_INTERRUPTED;
        }
        waitq_sleep_locked(&pipe->read_wq, &pipe->lock, flags);
    }
}

ptrdiff_t ipc_pipe_write(ipc_pipe_t *pipe, const void *buf, size_t len) {
    if (!pipe || (!buf && len > 0U)) return (ptrdiff_t)FS_ERR_INVALID_ARG;
    if (len == 0U) return 0;

    const uint8_t *in = (const uint8_t *)buf;
    size_t sent = 0U;

    while (sent < len) {
        uint64_t flags = fs_spinlock_lock_irqsave(&pipe->lock);
        if (pipe->readers == 0U) {
            fs_spinlock_unlock_irqrestore(&pipe->lock, flags);
            return (ptrdiff_t)FS_ERR_BROKEN_PIPE;
        }
        size_t chunk = 0U;
        while (sent < len && !fs_ringbuf_is_full(&pipe->rb)) {
            fs_ringbuf_enqueue(&pipe->rb, &in[sent++]);
            pipe->total_bytes++;
            chunk++;
        }
        if (chunk > 0U) {
            fs_spinlock_unlock_irqrestore(&pipe->lock, flags);
            waitq_wake_all(&pipe->read_wq);
            continue;
        }
        if (proc_should_exit()) {
            fs_spinlock_unlock_irqrestore(&pipe->lock, flags);
            return (sent > 0U) ? (ptrdiff_t)sent : (ptrdiff_t)FS_ERR_INTERRUPTED;
        }
        waitq_sleep_locked(&pipe->write_wq, &pipe->lock, flags);
    }
    return (ptrdiff_t)sent;
}

void ipc_pipe_close_end(ipc_pipe_t *pipe, bool is_writer) {
    if (!pipe) return;
    uint64_t flags = fs_spinlock_lock_irqsave(&pipe->lock);
    if (is_writer && pipe->writers > 0U) {
        pipe->writers--;
    } else if (!is_writer && pipe->readers > 0U) {
        pipe->readers--;
    }
    bool destroy = (pipe->readers == 0U && pipe->writers == 0U);
    fs_spinlock_unlock_irqrestore(&pipe->lock, flags);

    waitq_wake_all(&pipe->read_wq);
    waitq_wake_all(&pipe->write_wq);

    if (destroy) {
        fs_ringbuf_destroy(&pipe->rb);
        free(pipe);
        fs_atomic_u32_fetch_sub(&g_active_pipes, 1U);
    }
}

/* =========================================================================
 * 2. Named IPC Message Channels (fs_hashmap_t + fs_ringbuf_t)
 * ========================================================================= */
typedef struct ipc_channel {
    char          name[IPC_CHAN_NAME_MAX];
    fs_spinlock_t lock;
    fs_ringbuf_t  queue;
    wait_queue_t  recv_wq;
    wait_queue_t  send_wq;
    uint64_t      sent_total;
    uint64_t      recv_total;
} ipc_channel_t;

static fs_hashmap_t  g_chan_map;
static fs_array_t    g_chan_list;
static fs_spinlock_t g_chan_reg_lock = FS_SPINLOCK_INIT;
static bool          g_ipc_ready = false;

static ipc_channel_t *find_channel(const char *name) {
    if (!g_ipc_ready || !name) return NULL;
    char key[IPC_CHAN_NAME_MAX];
    memset(key, 0, sizeof(key));
    strlcpy(key, name, sizeof(key));

    uint64_t flags = fs_spinlock_lock_irqsave(&g_chan_reg_lock);
    ipc_channel_t **slot = (ipc_channel_t **)fs_hashmap_get(&g_chan_map, key);
    ipc_channel_t *ch = slot ? *slot : NULL;
    fs_spinlock_unlock_irqrestore(&g_chan_reg_lock, flags);
    return ch;
}

fs_status_t ipc_channel_create(const char *name, size_t capacity) {
    if (!g_ipc_ready || !name || name[0] == '\0') return FS_ERR_INVALID_ARG;
    if (capacity == 0U) capacity = 16U;
    if (capacity > 128U) capacity = 128U;

    char key[IPC_CHAN_NAME_MAX];
    memset(key, 0, sizeof(key));
    strlcpy(key, name, sizeof(key));

    uint64_t flags = fs_spinlock_lock_irqsave(&g_chan_reg_lock);
    if (fs_hashmap_contains(&g_chan_map, key)) {
        fs_spinlock_unlock_irqrestore(&g_chan_reg_lock, flags);
        return FS_ERR_EXISTS;
    }

    ipc_channel_t *ch = (ipc_channel_t *)calloc(1U, sizeof(ipc_channel_t));
    if (!ch) {
        fs_spinlock_unlock_irqrestore(&g_chan_reg_lock, flags);
        return FS_ERR_NO_MEM;
    }
    strlcpy(ch->name, name, sizeof(ch->name));
    fs_spinlock_init(&ch->lock);
    waitq_init(&ch->recv_wq);
    waitq_init(&ch->send_wq);
    if (fs_ringbuf_init(&ch->queue, sizeof(ipc_msg_t), capacity, kmem_allocator()) != FS_OK) {
        free(ch);
        fs_spinlock_unlock_irqrestore(&g_chan_reg_lock, flags);
        return FS_ERR_NO_MEM;
    }

    fs_hashmap_put(&g_chan_map, key, &ch);
    fs_array_push_back(&g_chan_list, &ch);
    fs_spinlock_unlock_irqrestore(&g_chan_reg_lock, flags);
    return FS_OK;
}

fs_status_t ipc_send(const char *channel_name, uint32_t msg_type,
                     const void *data, size_t len, bool blocking) {
    ipc_channel_t *ch = find_channel(channel_name);
    if (!ch) return FS_ERR_NOT_FOUND;

    ipc_msg_t msg;
    memset(&msg, 0, sizeof(msg));
    proc_t *cur      = proc_current();
    msg.sender_pid   = cur ? cur->pid : 0;
    msg.sender_uid   = cur ? cur->uid : UID_ROOT;
    msg.type         = msg_type;
    msg.timestamp_ms = pit_uptime_ms();
    msg.len          = FS_MIN(len, IPC_MSG_DATA_MAX - 1U);
    if (data && msg.len > 0U) {
        memcpy(msg.data, data, msg.len);
    }
    msg.data[msg.len] = '\0';

    for (;;) {
        uint64_t flags = fs_spinlock_lock_irqsave(&ch->lock);
        if (!fs_ringbuf_is_full(&ch->queue)) {
            fs_ringbuf_enqueue(&ch->queue, &msg);
            ch->sent_total++;
            fs_spinlock_unlock_irqrestore(&ch->lock, flags);
            waitq_wake_one(&ch->recv_wq);
            return FS_OK;
        }
        if (!blocking) {
            fs_spinlock_unlock_irqrestore(&ch->lock, flags);
            return FS_ERR_FULL;
        }
        if (proc_should_exit()) {
            fs_spinlock_unlock_irqrestore(&ch->lock, flags);
            return FS_ERR_INTERRUPTED;
        }
        waitq_sleep_locked(&ch->send_wq, &ch->lock, flags);
    }
}

fs_status_t ipc_recv(const char *channel_name, ipc_msg_t *out_msg, bool blocking) {
    if (!out_msg) return FS_ERR_INVALID_ARG;
    ipc_channel_t *ch = find_channel(channel_name);
    if (!ch) return FS_ERR_NOT_FOUND;

    for (;;) {
        uint64_t flags = fs_spinlock_lock_irqsave(&ch->lock);
        if (!fs_ringbuf_is_empty(&ch->queue)) {
            fs_ringbuf_dequeue(&ch->queue, out_msg);
            ch->recv_total++;
            fs_spinlock_unlock_irqrestore(&ch->lock, flags);
            waitq_wake_one(&ch->send_wq);
            return FS_OK;
        }
        if (!blocking) {
            fs_spinlock_unlock_irqrestore(&ch->lock, flags);
            return FS_ERR_EMPTY;
        }
        if (proc_should_exit()) {
            fs_spinlock_unlock_irqrestore(&ch->lock, flags);
            return FS_ERR_INTERRUPTED;
        }
        waitq_sleep_locked(&ch->recv_wq, &ch->lock, flags);
    }
}

size_t ipc_format_status(char *buf, size_t cap) {
    if (!buf || cap == 0U) return 0U;
    size_t pos = 0U;
    int h = snprintf(buf, cap,
                     "Active Kernel Pipes: %u\n\n"
                     "%-18s %-10s %-10s %-10s\n",
                     fs_atomic_u32_load(&g_active_pipes),
                     "CHANNEL", "QUEUED/CAP", "SENT", "RECEIVED");
    if (h > 0 && (size_t)h < cap) pos = (size_t)h;

    uint64_t flags = fs_spinlock_lock_irqsave(&g_chan_reg_lock);
    size_t n = fs_array_len(&g_chan_list);
    for (size_t i = 0U; i < n && pos + 80U < cap; i++) {
        ipc_channel_t **slot = (ipc_channel_t **)fs_array_get(&g_chan_list, i);
        if (!slot || !*slot) continue;
        ipc_channel_t *ch = *slot;
        int w = snprintf(buf + pos, cap - pos,
                         "%-18s %2zu/%-7zu %-10llu %-10llu\n",
                         ch->name,
                         fs_ringbuf_len(&ch->queue),
                         fs_ringbuf_cap(&ch->queue),
                         (unsigned long long)ch->sent_total,
                         (unsigned long long)ch->recv_total);
        if (w > 0 && pos + (size_t)w < cap) pos += (size_t)w;
    }
    fs_spinlock_unlock_irqrestore(&g_chan_reg_lock, flags);
    return pos;
}

/* =========================================================================
 * 3. Cooperating Background System Daemons (klogd & sysmon)
 * ========================================================================= */
static int klogd_daemon_main(void *arg) {
    FS_UNUSED_ARG(arg);
    vfs_cred_t root = { UID_ROOT, GID_ROOT };

    for (;;) {
        ipc_msg_t msg;
        fs_status_t st = ipc_recv("syslog", &msg, true);
        if (st != FS_OK) {
            if (proc_should_exit()) break;
            proc_yield();
            continue;
        }
        char entry[256];
        int n = snprintf(entry, sizeof(entry),
                         "[%llu ms] [pid=%d uid=%u] %s\n",
                         (unsigned long long)msg.timestamp_ms,
                         msg.sender_pid, msg.sender_uid, msg.data);
        if (n > 0) {
            vfs_file_t *f = NULL;
            if (vfs_open(root, "/", "/var/log/syslog",
                         VFS_O_WRONLY | VFS_O_CREAT | VFS_O_APPEND, 0644U, &f) == FS_OK) {
                vfs_write(f, entry, (size_t)n);
                vfs_close(f);
            }
        }
    }
    return 0;
}

static int sysmon_daemon_main(void *arg) {
    FS_UNUSED_ARG(arg);
    for (;;) {
        ipc_msg_t req;
        fs_status_t st = ipc_recv("sysmon", &req, true);
        if (st != FS_OK) {
            if (proc_should_exit()) break;
            proc_yield();
            continue;
        }

        char reply[IPC_MSG_DATA_MAX];
        if (strcmp(req.data, "ping") == 0) {
            snprintf(reply, sizeof(reply), "pong from sysmon (pid=%d, uptime=%llu ms)",
                     proc_current_pid(), (unsigned long long)pit_uptime_ms());
        } else {
            kmem_stats_t ms;
            kmem_get_stats(&ms);
            snprintf(reply, sizeof(reply),
                     "sysmon: procs=%zu uptime=%llus heap_used=%zuB frames_free=%zu",
                     proc_active_count(),
                     (unsigned long long)(pit_uptime_ms() / 1000ULL),
                     ms.heap.used_bytes,
                     ms.pmm_free_frames);
        }
        ipc_send("sysmon.reply", 1U, reply, strlen(reply), false);
    }
    return 0;
}

void ipc_init(void) {
    fs_spinlock_init(&g_chan_reg_lock);
    fs_atomic_u32_init(&g_active_pipes, 0U);
    fs_hashmap_init(&g_chan_map, IPC_CHAN_NAME_MAX, sizeof(ipc_channel_t *),
                    NULL, NULL, NULL, kmem_allocator());
    fs_array_init(&g_chan_list, sizeof(ipc_channel_t *), kmem_allocator());
    g_ipc_ready = true;

    ipc_channel_create("syslog",       32U);
    ipc_channel_create("sysmon",       16U);
    ipc_channel_create("sysmon.reply", 16U);
    ipc_channel_create("bus",          32U);
}

void ipc_start_daemons(void) {
    proc_spawn_opts_t dopts;
    memset(&dopts, 0, sizeof(dopts));
    dopts.override_cred = true;
    dopts.uid           = UID_DAEMON;
    dopts.gid           = GID_DAEMON;
    dopts.cwd           = "/";
    dopts.detached      = true;

    int32_t klogd_pid  = proc_spawn("klogd",  klogd_daemon_main,  NULL, PROC_PRIO_SYSTEM, &dopts);
    int32_t sysmon_pid = proc_spawn("sysmon", sysmon_daemon_main, NULL, PROC_PRIO_SYSTEM, &dopts);
    klog(KLOG_OK, "ipc", "Started system daemons: klogd (pid=%d), sysmon (pid=%d)",
         klogd_pid, sysmon_pid);

    /* Send an initial boot record through the syslog IPC channel */
    const char *boot_msg = "FSK kernel boot complete; IPC daemons online.";
    ipc_send("syslog", 1U, boot_msg, strlen(boot_msg), false);
}
