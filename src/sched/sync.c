#include "kernel/sync.h"
#include "kernel/proc.h"

void waitq_init(wait_queue_t *wq) {
    if (!wq) return;
    fs_spinlock_init(&wq->lock);
    fs_ilist_init(&wq->waiters);
}

void waitq_sleep_locked(wait_queue_t *wq, fs_spinlock_t *outer_lock, uint64_t irq_flags) {
    sched_block_current(wq, outer_lock, irq_flags);
}

void waitq_wake_one(wait_queue_t *wq) {
    if (!wq) return;
    uint64_t flags = fs_spinlock_lock_irqsave(&wq->lock);
    fs_ilist_node_t *node = fs_ilist_pop_front(&wq->waiters);
    if (node) {
        proc_t *p = FS_ILIST_ENTRY(node, proc_t, wait_node);
        p->in_wait_list = false;
        sched_enqueue_ready(p);
    }
    fs_spinlock_unlock_irqrestore(&wq->lock, flags);
}

void waitq_wake_all(wait_queue_t *wq) {
    if (!wq) return;
    uint64_t flags = fs_spinlock_lock_irqsave(&wq->lock);
    fs_ilist_node_t *node = NULL;
    while ((node = fs_ilist_pop_front(&wq->waiters)) != NULL) {
        proc_t *p = FS_ILIST_ENTRY(node, proc_t, wait_node);
        p->in_wait_list = false;
        sched_enqueue_ready(p);
    }
    fs_spinlock_unlock_irqrestore(&wq->lock, flags);
}

/* =========================================================================
 * Blocking Kernel Mutex
 * ========================================================================= */
void kmutex_init(kmutex_t *m) {
    if (!m) return;
    fs_spinlock_init(&m->guard);
    m->locked    = false;
    m->owner_pid = -1;
    waitq_init(&m->waitq);
}

void kmutex_lock(kmutex_t *m) {
    if (!m) return;
    for (;;) {
        uint64_t flags = fs_spinlock_lock_irqsave(&m->guard);
        if (!m->locked) {
            m->locked    = true;
            m->owner_pid = proc_current_pid();
            fs_spinlock_unlock_irqrestore(&m->guard, flags);
            return;
        }
        waitq_sleep_locked(&m->waitq, &m->guard, flags);
    }
}

bool kmutex_trylock(kmutex_t *m) {
    if (!m) return false;
    uint64_t flags = fs_spinlock_lock_irqsave(&m->guard);
    bool got = false;
    if (!m->locked) {
        m->locked    = true;
        m->owner_pid = proc_current_pid();
        got = true;
    }
    fs_spinlock_unlock_irqrestore(&m->guard, flags);
    return got;
}

void kmutex_unlock(kmutex_t *m) {
    if (!m) return;
    uint64_t flags = fs_spinlock_lock_irqsave(&m->guard);
    m->locked    = false;
    m->owner_pid = -1;
    fs_spinlock_unlock_irqrestore(&m->guard, flags);
    waitq_wake_one(&m->waitq);
}

/* =========================================================================
 * Counting Semaphore
 * ========================================================================= */
void ksem_init(ksem_t *s, int32_t initial_count) {
    if (!s) return;
    fs_spinlock_init(&s->guard);
    s->count = initial_count;
    waitq_init(&s->waitq);
}

void ksem_wait(ksem_t *s) {
    if (!s) return;
    for (;;) {
        uint64_t flags = fs_spinlock_lock_irqsave(&s->guard);
        if (s->count > 0) {
            s->count--;
            fs_spinlock_unlock_irqrestore(&s->guard, flags);
            return;
        }
        waitq_sleep_locked(&s->waitq, &s->guard, flags);
    }
}

bool ksem_trywait(ksem_t *s) {
    if (!s) return false;
    uint64_t flags = fs_spinlock_lock_irqsave(&s->guard);
    bool ok = false;
    if (s->count > 0) {
        s->count--;
        ok = true;
    }
    fs_spinlock_unlock_irqrestore(&s->guard, flags);
    return ok;
}

void ksem_post(ksem_t *s) {
    if (!s) return;
    uint64_t flags = fs_spinlock_lock_irqsave(&s->guard);
    s->count++;
    fs_spinlock_unlock_irqrestore(&s->guard, flags);
    waitq_wake_one(&s->waitq);
}

int32_t ksem_value(ksem_t *s) {
    if (!s) return 0;
    uint64_t flags = fs_spinlock_lock_irqsave(&s->guard);
    int32_t v = s->count;
    fs_spinlock_unlock_irqrestore(&s->guard, flags);
    return v;
}
