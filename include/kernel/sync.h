#ifndef FSK_SYNC_H
#define FSK_SYNC_H

#include "freestanding.h"

typedef struct wait_queue {
    fs_spinlock_t   lock;
    fs_ilist_node_t waiters;
} wait_queue_t;

typedef struct kmutex {
    fs_spinlock_t guard;
    bool          locked;
    int32_t       owner_pid;
    wait_queue_t  waitq;
} kmutex_t;

typedef struct ksem {
    fs_spinlock_t guard;
    int32_t       count;
    wait_queue_t  waitq;
} ksem_t;

void        waitq_init(wait_queue_t *wq);
/* Atomically sleeps current task on wq while releasing outer_lock (acquired with irq_flags). */
void        waitq_sleep_locked(wait_queue_t *wq, fs_spinlock_t *outer_lock, uint64_t irq_flags);
void        waitq_wake_one(wait_queue_t *wq);
void        waitq_wake_all(wait_queue_t *wq);

void        kmutex_init(kmutex_t *m);
void        kmutex_lock(kmutex_t *m);
bool        kmutex_trylock(kmutex_t *m);
void        kmutex_unlock(kmutex_t *m);

void        ksem_init(ksem_t *s, int32_t initial_count);
void        ksem_wait(ksem_t *s);
bool        ksem_trywait(ksem_t *s);
void        ksem_post(ksem_t *s);
int32_t     ksem_value(ksem_t *s);

#endif /* FSK_SYNC_H */
