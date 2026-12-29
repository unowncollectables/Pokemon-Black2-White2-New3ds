/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "nitro/os.h"
#include "stub_log.h"

#include <stdlib.h>
#include <string.h>

#if defined(__3DS__)
#include <3ds/thread.h>
extern void svcSleepThread(s64 ns);
#endif

#define PBW2_MAX_QUEUE_HOST 24

typedef struct {
    OSThreadQueue *queue;
    volatile u32 wake_gen;
    volatile u32 sleep_gen;
} PbW2QueueHost;

static PbW2QueueHost s_queue_hosts[PBW2_MAX_QUEUE_HOST];
static OSThread s_main_thread;
static int s_thread_ready;

#ifdef PBW2_N3DS
static OSThreadInfo s_launcher_info;
#if defined(__3DS__)
static __thread OSThreadInfo s_worker_info;

/* A platform worker can call into Nitro without borrowing the game's
 * launcher thread or overwriting another Nitro worker's socket. */
BOOL PbW2_EnterServiceThread(OSThread *thread) {
    if (!thread || s_worker_info.current)
        return FALSE;
    s_worker_info.current = thread;
    return TRUE;
}

void PbW2_LeaveServiceThread(OSThread *thread) {
    if (s_worker_info.current == thread)
        s_worker_info.current = NULL;
}
#endif

OSThreadInfo *PbW2_GetThreadInfo(void) {
#if defined(__3DS__)
    if (s_worker_info.current)
        return &s_worker_info;
#endif
    return &s_launcher_info;
}
#else
OSThreadInfo OSi_ThreadInfo;
#endif
BOOL OSi_IsThreadInitialized;

static PbW2QueueHost *queue_host(OSThreadQueue *queue, BOOL create) {
    int i;
    if (!queue) {
        return NULL;
    }
    for (i = 0; i < PBW2_MAX_QUEUE_HOST; i++) {
        if (s_queue_hosts[i].queue == queue) {
            return &s_queue_hosts[i];
        }
    }
    if (!create)
        return NULL;
    for (i = 0; i < PBW2_MAX_QUEUE_HOST; i++) {
        if (s_queue_hosts[i].queue == NULL) {
            s_queue_hosts[i].queue = queue;
            return &s_queue_hosts[i];
        }
    }
    return NULL;
}

void PbW2_OsThreadHostInit(void) {
    if (s_thread_ready) {
        return;
    }
    memset(&OSi_ThreadInfo, 0, sizeof OSi_ThreadInfo);
    memset(&s_main_thread, 0, sizeof s_main_thread);
    OSi_ThreadInfo.current = &s_main_thread;
    OSi_IsThreadInitialized = TRUE;
    s_main_thread.id = 1;
    s_thread_ready = 1;
}

void OS_InitThread(void) {
    PbW2_OsThreadHostInit();
}

BOOL OS_IsThreadAvailable(void) {
    return OSi_IsThreadInitialized;
}

void OS_SleepThread(OSThreadQueue *queue) {
    PbW2QueueHost *host;
    u32 my_gen;

    if (!queue) {
#if defined(__3DS__)
        svcSleepThread(100000);
#endif
        return;
    }
    host = queue_host(queue, TRUE);
    if (!host) {
        return;
    }
    host->sleep_gen++;
    my_gen = host->sleep_gen;
    while (host->wake_gen < my_gen) {
#if defined(__3DS__)
        svcSleepThread(100000);
#else
        /* Host compile smoke only. */
        break;
#endif
    }
}

void OS_WakeupThread(OSThreadQueue *queue) {
    PbW2QueueHost *host;

    if (!queue) {
        return;
    }
    host = queue_host(queue, FALSE);
    if (!host) {
        return;
    }
    host->wake_gen = host->sleep_gen;
}

void OS_WakeupThreadDirect(OSThread *thread) {
    (void)thread;
}

/* Real worker threads (Wi-Fi Stage 1). Until now OS_CreateThread only
 * recorded bookkeeping, which the DWC download client cannot live with:
 * DWC_NdInitAsync starts an SVL token thread and later joins it, and
 * NHTTP/CPS run their own workers. The only OS_CreateThread callers in
 * the linked closure are the network libraries (censused Nov 28, 2026:
 * lib/dwc auth/conntest/http/nd/nhttp, lib/nitrowifi cps/soc) — no
 * offline game path creates threads through here, so making creation
 * real cannot change offline behaviour.
 *
 * Mapping notes: the game's own stack buffer is ignored — libctru
 * allocates the worker stack (the DS stack sizes are honoured as the
 * allocation size, with a floor). DS priorities (0 highest .. 31
 * lowest) map below the game thread's 3DS priority 0x30 so a network
 * worker never preempts the game. Threads are joinable, never
 * detached. DWC can poll for completion instead of joining, so both
 * paths reclaim the handle and subsequent starts reap finished slots. */
#define PBW2_MAX_WORKER_THREADS 24

typedef struct Pbw2Worker {
    OSThread *thread;
    void (*func)(void *);
    void *arg;
    int done;
    unsigned joining;
#if defined(__3DS__)
    Thread handle;
#endif
} Pbw2Worker;

static Pbw2Worker s_workers[PBW2_MAX_WORKER_THREADS];

#if defined(__3DS__)
static LightLock s_worker_lock = 1;

/* All table operations hold the lock. Once done is published the entry
 * point no longer touches the slot or calls into the game. Never wait for
 * a running callback with the lock held. */
static void reap_completed(Pbw2Worker *worker) {
    if (worker->thread && !worker->joining && __atomic_load_n(&worker->done, __ATOMIC_ACQUIRE)) {
        if (R_SUCCEEDED(threadJoin(worker->handle, UINT64_MAX))) {
            threadFree(worker->handle);
            memset(worker, 0, sizeof *worker);
        }
    }
}
#endif

static Pbw2Worker *worker_for(const OSThread *thread, int create) {
    int i;
    if (!thread) {
        return NULL;
    }
    for (i = 0; i < PBW2_MAX_WORKER_THREADS; i++) {
        if (s_workers[i].thread == thread) {
            return &s_workers[i];
        }
    }
    if (!create) {
        return NULL;
    }
    for (i = 0; i < PBW2_MAX_WORKER_THREADS; i++) {
        if (s_workers[i].thread == NULL) {
            s_workers[i].thread = (OSThread *)thread;
            return &s_workers[i];
        }
    }
    return NULL;
}

#if defined(__3DS__)
static void pbw2_worker_entry(void *arg) {
    Pbw2Worker *worker = (Pbw2Worker *)arg;
#ifdef PBW2_N3DS
    s_worker_info.current = worker->thread;
#endif
    worker->func(worker->arg);
    OSi_UnlockAllMutex(worker->thread);
#ifdef PBW2_N3DS
    s_worker_info.current = NULL;
#endif
    __atomic_store_n(&worker->done, 1, __ATOMIC_RELEASE);
}
#endif

/* Spawn helper for the platform layer's own service threads
 * (net_bottom.c's alarm service). Returns the libctru Thread or NULL. */
void *Pbw2_NetBottomSpawn(void (*entry)(void *), void *arg, u32 stack_size) {
#if defined(__3DS__)
    Thread t = threadCreate(entry, arg, stack_size ? stack_size : 0x4000, 0x38, -2, false);
    return (void *)t;
#else
    (void)entry;
    (void)arg;
    (void)stack_size;
    return NULL;
#endif
}

void OS_CreateThread(OSThread *thread, void (*func)(void *), void *arg, void *stack, u32 stackSize, u32 prio) {
    (void)stack;
#if defined(__3DS__)
    LightLock_Lock(&s_worker_lock);
    for (int i = 0; i < PBW2_MAX_WORKER_THREADS; ++i)
        reap_completed(&s_workers[i]);
    if (worker_for(thread, 0)) {
        LightLock_Unlock(&s_worker_lock);
        PBW2_STUB_LOG("OS_CreateThread", "thread already active");
        return;
    }
#endif
    memset(thread, 0, sizeof *thread);
    thread->priority = prio;
#if defined(__3DS__)
    Pbw2Worker *worker = worker_for(thread, 1);
    if (!worker) {
        LightLock_Unlock(&s_worker_lock);
        PBW2_STUB_LOG("OS_CreateThread", "worker table full (no worker)");
        return;
    }
    thread->id = 16u + (u32)(worker - s_workers);
    worker->func = func;
    worker->arg = arg;
    /* DWC often supplies exactly 4 or 8 KiB. The host stack also holds
     * libctru frames, TLS calls and the socket layer's packet buffers. */
    u32 size = stackSize < 0x8000 ? 0x8000 : stackSize;
    int ctr_prio = prio >= 31 ? 0x3f : 0x30 + (prio > 16 ? (int)prio - 16 : 1);
    worker->handle = threadCreate(pbw2_worker_entry, worker, size, ctr_prio, -2, false);
    if (!worker->handle) {
        memset(worker, 0, sizeof *worker);
        thread->id = 0;
        LightLock_Unlock(&s_worker_lock);
        PBW2_STUB_LOG("OS_CreateThread", "threadCreate failed (no worker)");
        return;
    }
    LightLock_Unlock(&s_worker_lock);
#else
    (void)func;
    (void)arg;
    (void)stackSize;
    thread->id = prio + 16u;
#endif
}

BOOL OS_SetThreadPriority(OSThread *thread, u32 prio) {
    if (thread) {
        thread->priority = prio;
    }
    return TRUE;
}

BOOL OS_IsThreadTerminated(const OSThread *thread) {
#if defined(__3DS__)
    LightLock_Lock(&s_worker_lock);
    Pbw2Worker *worker = worker_for(thread, 0);
    if (worker)
        reap_completed(worker);
    BOOL done = !worker || !worker->thread;
    LightLock_Unlock(&s_worker_lock);
    return done;
#else
    (void)thread;
    return TRUE;
#endif
}

void OS_SleepThreadDirect(OSThread *thread, OSThreadQueue *queue) {
    (void)thread;
    OS_SleepThread(queue);
}

void OS_JoinThread(OSThread *thread) {
#if defined(__3DS__)
    LightLock_Lock(&s_worker_lock);
    Pbw2Worker *worker = worker_for(thread, 0);
    if (!worker || worker->handle == threadGetCurrent()) {
        LightLock_Unlock(&s_worker_lock);
        return;
    }
    ++worker->joining;
    LightLock_Unlock(&s_worker_lock);
    Result result = threadJoin(worker->handle, UINT64_MAX);
    LightLock_Lock(&s_worker_lock);
    if (!--worker->joining && R_SUCCEEDED(result)) {
        threadFree(worker->handle);
        memset(worker, 0, sizeof *worker);
    }
    LightLock_Unlock(&s_worker_lock);
#else
    (void)thread;
#endif
}

void OS_RescheduleThread(void) {
}

void OS_YieldThread(void) {
}
