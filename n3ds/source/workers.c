/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "workers.h"

#include "config.h"
#include "log.h"
#include "pbw2_port.h"

#include <stdio.h>
#include <sys/lock.h>

struct Worker {
    Thread thread;
    volatile bool run;
    const char *name;
    int core;
    bool started;
};

/* Main is one thread. The rest of the budget is for workers. */
#define PBW2_WORKER_MAX 10

/* Per-worker join budget at shutdown. Every worker loop is built to
 * notice the run flag within ~50 ms (the slowest idle wait in the
 * set), so 2 s is forty times the honest worst case; a worker that
 * needs longer is stuck, not slow. */
#define WORKER_JOIN_TIMEOUT_NS 2000000000ull

static Worker s_workers[PBW2_WORKER_MAX];
static int s_count;
static bool s_stopping;
/* Game, GPU and present threads can request lazy workers together.
 * Serialize slot reservation through threadCreate and its fallback. */
__LOCK_INIT(static, s_workerLock)

bool Workers_Start(const char *name, ThreadFunc fn, int prio, int core, Worker **out) {
    return Workers_StartStack(name, fn, prio, core, 32 * 1024, out);
}

static bool start_locked(const char *name, ThreadFunc fn, int prio, int core, size_t stack, Worker **out) {
    if (s_count >= PBW2_WORKER_MAX || s_count + 1 >= PBW2_THREAD_BUDGET) {
        Log_Line("3DS", "refused worker %s (budget %d)", name, PBW2_THREAD_BUDGET);
        return false;
    }
    Worker *worker = &s_workers[s_count];
    worker->run = true;
    worker->name = name;
    worker->core = core;
    worker->thread = threadCreate(fn, worker, stack, prio, core, false);
    if (!worker->thread && core != 0) {
        Log_Line("3DS", "core %d refused for %s, using core 0", core, name);
        worker->core = 0;
        worker->thread = threadCreate(fn, worker, stack, prio, 0, false);
    }
    if (!worker->thread) {
        Log_Error("3DS", "threadCreate failed for %s", name);
        worker->run = false;
        return false;
    }
    worker->started = true;
    s_count++;
    if (out) {
        *out = worker;
    }
    Log_Line("3DS", "worker %s on core %d (%d threads, budget %d)", name, worker->core, s_count + 1,
             PBW2_THREAD_BUDGET);
    return true;
}

bool Workers_StartStack(const char *name, ThreadFunc fn, int prio, int core, size_t stack, Worker **out) {
    __lock_acquire(s_workerLock);
    bool ok = !s_stopping && start_locked(name, fn, prio, core, stack, out);
    __lock_release(s_workerLock);
    return ok;
}

static int s_layout = -1;

int Workers_CoreLayout(void) {
    /* First called from main() before any worker or the game thread
     * starts, so the cache is set before a second thread can read it. */
    if (s_layout < 0) {
        int layout = PbW2_ConfigGetInt("core_layout", 0);
        s_layout = (layout == 1 || layout == 2) ? layout : 0;
    }
    return s_layout;
}

const char *Workers_CoreLayoutName(void) {
    static const char *const names[] = { "CLASSIC", "GAME CORE 2", "GAME+SOUND 2" };
    return names[Workers_CoreLayout()];
}

int Workers_GameCore(void) {
    return Workers_CoreLayout() ? 2 : 3;
}

int Workers_HelperCore(void) {
    return Workers_CoreLayout() ? 3 : 2;
}

int Workers_G3Core(void) {
    return Workers_CoreLayout() ? 0 : 2;
}

int Workers_AudioCore(void) {
    /* GAME+SOUND 2: the game thread's core. It spends most of a field
     * frame waiting on the 3D worker, so the audio worker (priority
     * 0x20, above the game's 0x30) fits in its gaps there, and the 3D
     * worker (0x31) keeps core 0 for itself and the present loop. */
    return Workers_CoreLayout() == 2 ? Workers_GameCore() : Workers_G3Core();
}

bool Worker_Run(Worker *worker) {
    return worker && __atomic_load_n(&worker->run, __ATOMIC_ACQUIRE);
}

int Workers_Count(void) {
    __lock_acquire(s_workerLock);
    int count = s_count + 1;
    __lock_release(s_workerLock);
    return count;
}

void Workers_Shutdown(void) {
    __lock_acquire(s_workerLock);
    s_stopping = true;
    int count = s_count;
    __lock_release(s_workerLock);
    /* A joining worker can itself have a pending start request. */
    for (int i = count - 1; i >= 0; i--) {
        Worker *worker = &s_workers[i];
        __atomic_store_n(&worker->run, false, __ATOMIC_RELEASE);
        if (!worker->started) {
            continue;
        }
        Result joined = threadJoin(worker->thread, WORKER_JOIN_TIMEOUT_NS);
        if (R_FAILED(joined)) {
            /* A worker that will not stop must not take the whole
             * exit down with it: name it on the card, leave its
             * handle un-freed (the process is exiting; the kernel
             * reclaims it) and keep tearing down. */
            Log_Line("3DS", "worker %s did not stop in %u s (join 0x%08lx); exiting without it",
                     worker->name, (unsigned)(WORKER_JOIN_TIMEOUT_NS / 1000000000ull),
                     (unsigned long)joined);
            Log_Flush();
            worker->started = false;
            continue;
        }
        threadFree(worker->thread);
        worker->started = false;
        Log_Line("3DS", "joined %s", worker->name);
        /* Flush per join: if the NEXT join hangs, this line must
         * already be on the card — the main loop's drip flush is no
         * longer running to carry it there. */
        Log_Flush();
    }
    __lock_acquire(s_workerLock);
    s_count = 0;
    __lock_release(s_workerLock);
}
