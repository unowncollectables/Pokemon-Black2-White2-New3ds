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
