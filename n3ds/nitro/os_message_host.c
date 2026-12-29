/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Nitro message queues on the 3DS. DS interrupt masking does not lock out
 * the NHTTP and SOCL workers. Keep the SDK's ring and initializer, but
 * protect both the predicate and entry into the wait with the same lock.
 * Snd7 has its own prefixed API and does not pass through these wrappers. */
#include "nitro/os.h"
#include <3ds/synchronization.h>

/* Each blocked call owns its condition for the duration of the wait.
 * In SOCL the caller's stack reply queue expires as soon as it gets
 * its result. Unlink each waiter before it can return. */
typedef struct Waiter {
    struct Waiter *next;
    const OSThreadQueue *queue;
    CondVar ready;
} Waiter;

static LightLock s_lock = 1;
static Waiter *s_waiting;

/* Called with s_lock held. CondVar_Wait releases it while sleeping
 * and reacquires it before returning. */
static void wait_on(const OSThreadQueue *queue) {
    Waiter w = { s_waiting, queue, 0 };
    s_waiting = &w;
    while (w.queue)
        CondVar_Wait(&w.ready, &s_lock);
}

static void wake_all(const OSThreadQueue *queue) {
    Waiter **link = &s_waiting;
    while (*link) {
        Waiter *w = *link;
        if (w->queue == queue) {
            *link = w->next;
            w->queue = NULL;
            CondVar_Signal(&w->ready);
        } else {
            link = &w->next;
        }
    }
}

static BOOL put(OSMessageQueue *q, OSMessage value, s32 flags, BOOL front) {
    LightLock_Lock(&s_lock);
    while (q->usedCount >= q->msgCount) {
        if (!(flags & OS_MESSAGE_BLOCK)) {
            LightLock_Unlock(&s_lock);
            return FALSE;
        }
        wait_on(&q->queueSend);
    }
    s32 slot;
    if (front) {
        q->firstIndex = q->firstIndex ? q->firstIndex - 1 : q->msgCount - 1;
        slot = q->firstIndex;
    } else {
        slot = q->firstIndex + q->usedCount;
        if (slot >= q->msgCount)
            slot -= q->msgCount;
    }
    q->msgArray[slot] = value;
    ++q->usedCount;
    wake_all(&q->queueReceive);
    LightLock_Unlock(&s_lock);
    return TRUE;
}

static BOOL get(OSMessageQueue *q, OSMessage *out, s32 flags, BOOL consume) {
    LightLock_Lock(&s_lock);
    while (!q->usedCount) {
        if (!(flags & OS_MESSAGE_BLOCK)) {
            LightLock_Unlock(&s_lock);
            return FALSE;
        }
        wait_on(&q->queueReceive);
    }
    if (out)
        *out = q->msgArray[q->firstIndex];
    if (consume) {
        if (++q->firstIndex == q->msgCount)
            q->firstIndex = 0;
        --q->usedCount;
        wake_all(&q->queueSend);
    }
    LightLock_Unlock(&s_lock);
    return TRUE;
}

BOOL __wrap_OS_SendMessage(OSMessageQueue *q, OSMessage msg, s32 flags) {
    return put(q, msg, flags, FALSE);
}

BOOL __wrap_OS_JamMessage(OSMessageQueue *q, OSMessage msg, s32 flags) {
    return put(q, msg, flags, TRUE);
}

BOOL __wrap_OS_ReadMessage(OSMessageQueue *q, OSMessage *msg, s32 flags) {
    return get(q, msg, flags, FALSE);
}

BOOL __wrap_OS_ReceiveMessage(OSMessageQueue *q, OSMessage *msg, s32 flags) {
    return get(q, msg, flags, TRUE);
}

/* Each Wi-Fi worker now has a distinct OS_GetCurrentThread(). Keep the
 * SDK's recursive owner, count and linked list accounting, but serialize
 * try/unlock and use the same atomic wait as messages on contention. */
extern BOOL __real_OS_TryLockMutex(OSMutex *mutex);
extern void __real_OS_UnlockMutex(OSMutex *mutex);

BOOL __wrap_OS_TryLockMutex(OSMutex *mutex) {
    LightLock_Lock(&s_lock);
    BOOL locked = __real_OS_TryLockMutex(mutex);
    LightLock_Unlock(&s_lock);
    return locked;
}

void __wrap_OS_LockMutex(OSMutex *mutex) {
    LightLock_Lock(&s_lock);
    while (!__real_OS_TryLockMutex(mutex)) {
        OSThread *current = OS_GetCurrentThread();
        current->mutex = mutex;
        wait_on(&mutex->queue);
        current->mutex = NULL;
    }
    LightLock_Unlock(&s_lock);
}

void __wrap_OS_UnlockMutex(OSMutex *mutex) {
    LightLock_Lock(&s_lock);
    __real_OS_UnlockMutex(mutex);
    if (!mutex->thread)
        wake_all(&mutex->queue);
    LightLock_Unlock(&s_lock);
}

/* The DS scheduler's list-removal routine is a stub on the host. Drain
 * the worker's list before its OSThread can be reused by another request. */
void __wrap_OSi_UnlockAllMutex(OSThread *thread) {
    LightLock_Lock(&s_lock);
    OSMutex *mutex = thread->mutexQueue.head;
    while (mutex) {
        OSMutex *next = mutex->link.next;
        mutex->thread = NULL;
        mutex->count = 0;
        mutex->link.prev = mutex->link.next = NULL;
        wake_all(&mutex->queue);
        mutex = next;
    }
    thread->mutexQueue.head = thread->mutexQueue.tail = NULL;
    LightLock_Unlock(&s_lock);
}
