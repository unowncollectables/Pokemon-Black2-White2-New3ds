/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "hang_watch.h"

#include "../build_number.h"
#include "game_present.h"
#include "host.h"
#include "log.h"
#include "pbw2_port.h"

#include <3ds.h>
#include <stdio.h>
#include <string.h>

/* See hang_watch.h. Everything here is logging: no game state is read
 * for decisions, written, or waited on. */

#define HANG_WATCH_SECONDS 6

PbW2HangGame g_PbW2HangGame;

/* ---- crash capture ---- */

enum { WHO_MAIN, WHO_GAME, WHO_IO, WHO_COUNT };
static const char *const kWho[WHO_COUNT + 1] = { "present (main)", "game", "io", "other" };
static u32 s_threadId[WHO_COUNT];
static u8 s_excStack[WHO_COUNT][8192] __attribute__((aligned(8)));

static struct {
    u32 who, type, pc, lr, sp, far, fsr, cpsr, gamePhase, mainPhase;
    u32 r[4];
    u32 stack[8];
    u32 stackValid;
} s_crash;
static volatile int s_crashClaim;   /* first faulting thread owns s_crash */
static volatile int s_crashPending; /* s_crash is filled, not reported yet */

static volatile int s_mainPhase;
static volatile u32 s_mainBeats;
static volatile int s_paused;
static volatile int s_stopped;

static int who_of_current(void) {
    u32 id = 0;
    if (R_FAILED(svcGetThreadId(&id, CUR_THREAD_HANDLE))) return WHO_COUNT;
    for (int i = 0; i < WHO_COUNT; i++) {
        if (s_threadId[i] && s_threadId[i] == id) return i;
    }
    return WHO_COUNT;
}

/* Runs on the faulting thread, on that thread's handler stack. Records
 * the registers and parks the thread; the io worker reports it (a
 * faulting thread may hold the log's locks, so it must not log). The
 * io worker itself cannot wait for itself: it hands the log drip back
 * to the present loop and logs its own line. */
__attribute__((target("arm"), noreturn)) static void crash_handler(ERRF_ExceptionInfo *excep, CpuRegisters *regs) {
    int who = who_of_current();
    if (!__atomic_exchange_n(&s_crashClaim, 1, __ATOMIC_ACQ_REL)) {
        s_crash.who = (u32)who;
        s_crash.type = (u32)excep->type;
        s_crash.fsr = excep->fsr;
        s_crash.far = excep->far;
        s_crash.pc = regs->pc;
        s_crash.lr = regs->lr;
        s_crash.sp = regs->sp;
        s_crash.cpsr = regs->cpsr;
        for (int i = 0; i < 4; i++) s_crash.r[i] = regs->r[i];
        s_crash.gamePhase = (u32)Pbw2_HostGamePhase();
        s_crash.mainPhase = (u32)s_mainPhase;
        /* A few words above the stack pointer (return addresses), only
         * when it points into the heap or the main stack, word aligned. */
        if (!(regs->sp & 3) && regs->sp >= 0x08000000u && regs->sp + sizeof s_crash.stack <= 0x10000000u) {
            memcpy(s_crash.stack, (const void *)regs->sp, sizeof s_crash.stack);
            s_crash.stackValid = 1;
        }
        __atomic_store_n(&s_crashPending, 1, __ATOMIC_RELEASE);
        if (who == WHO_IO) {
            Log_WorkerDripEnd();
            Log_Line("3DS", "io worker crashed (see the next [CRASH] line); the present loop takes the log drip");
            HangWatch_Poll();
        }
    }
    for (;;) {
        svcSleepThread(1000000000LL);
    }
}

void HangWatch_InstallCrashHandler(const char *who) {
    int i = !strcmp(who, "game") ? WHO_GAME : !strcmp(who, "io") ? WHO_IO : WHO_MAIN;
    u32 id = 0;
    svcGetThreadId(&id, CUR_THREAD_HANDLE);
    s_threadId[i] = id;
    /* From the main thread this is also the default for threads that
     * install none (audio, workers); they share the main handler stack. */
    threadOnException(crash_handler, s_excStack[i] + sizeof s_excStack[i], WRITE_DATA_TO_HANDLER_STACK);
}

void HangWatch_GameWait(const char *site) {
    u32 id = 0;
    if (!s_threadId[WHO_GAME] || R_FAILED(svcGetThreadId(&id, CUR_THREAD_HANDLE)) || id != s_threadId[WHO_GAME])
        return;
    g_PbW2HangGame.hostWait = site;
}

static const char *crash_type(u32 type) {
    switch (type) {
    case ERRF_EXCEPTION_PREFETCH_ABORT: return "prefetch abort";
    case ERRF_EXCEPTION_DATA_ABORT: return "data abort";
    case ERRF_EXCEPTION_UNDEFINED: return "undefined instruction";
    case ERRF_EXCEPTION_VFP: return "VFP exception";
    default: return "exception";
    }
}

static const char *main_phase_name(int phase) {
    switch (phase) {
    case HANG_MAIN_TOP: return "loop top (aptMainLoop)";
    case HANG_MAIN_INPUT: return "input scan / touch";
    case HANG_MAIN_PACE: return "frame pacing wait";
    case HANG_MAIN_COMMIT: return "Present_Commit";
    case HANG_MAIN_GXSHIM: return "GxShim_Present (compose)";
    case HANG_MAIN_OVERLAYS: return "overlays (settings/fps/follower)";
    case HANG_MAIN_FLUSH: return "Present_Flush";
    case HANG_MAIN_SWAP: return "gfxSwapBuffers";
    case HANG_MAIN_DRIP: return "log drip";
    case HANG_MAIN_VBLANK: return "gspWaitForVBlank";
    default: return "none";
    }
}

static void report_crash(void) {
    char stack[8 * 9 + 8];
    stack[0] = '\0';
    if (s_crash.stackValid) {
        int n = 0;
        for (int i = 0; i < 8; i++) {
            n += snprintf(stack + n, sizeof stack - (size_t)n, "%s%08lx", i ? " " : "", (unsigned long)s_crash.stack[i]);
        }
    } else {
        snprintf(stack, sizeof stack, "(not read)");
    }
    Log_Error("CRASH",
              "%s thread: %s at pc=%08lx lr=%08lx sp=%08lx far=%08lx fsr=%08lx cpsr=%08lx r0-r3=%08lx %08lx %08lx %08lx; "
              "stack: %s; game phase=%s, present loop=%s; battle input screen=%lu busy=%lu subTasks=%lu "
              "fade=0x%lx locked=%lu polls=%lu; TCB running=%08lx last=%08lx (addresses match build %d, %s)",
              kWho[s_crash.who <= WHO_COUNT ? s_crash.who : WHO_COUNT], crash_type(s_crash.type),
              (unsigned long)s_crash.pc, (unsigned long)s_crash.lr, (unsigned long)s_crash.sp,
              (unsigned long)s_crash.far, (unsigned long)s_crash.fsr, (unsigned long)s_crash.cpsr,
              (unsigned long)s_crash.r[0], (unsigned long)s_crash.r[1], (unsigned long)s_crash.r[2],
              (unsigned long)s_crash.r[3], stack, Pbw2_HostGamePhaseName((int)s_crash.gamePhase),
              main_phase_name((int)s_crash.mainPhase), (unsigned long)g_PbW2HangGame.screen,
              (unsigned long)g_PbW2HangGame.busy, (unsigned long)g_PbW2HangGame.subTasks,
              (unsigned long)g_PbW2HangGame.fade, (unsigned long)g_PbW2HangGame.locked,
              (unsigned long)g_PbW2HangGame.checks, (unsigned long)g_PbW2HangGame.tcbFunc,
              (unsigned long)g_PbW2HangGame.tcbLastFunc, PBW2_BUILD_NUMBER, PBW2_BUILD_COMMIT);
}

/* ---- heartbeats ---- */

void HangWatch_MainPhase(int phase) {
    s_mainPhase = phase;
    if (phase == HANG_MAIN_TOP) __atomic_fetch_add(&s_mainBeats, 1, __ATOMIC_RELAXED);
}

static struct {
    u32 lastGame, lastMain;
    u64 gameSince, mainSince;
    int gameReported, mainReported;
} s_watch;

void HangWatch_Pause(int paused) {
    s_paused = paused;
    /* Restart both clocks: time spent in HOME or asleep is not a stall. */
    s_watch.gameSince = s_watch.mainSince = 0;
}

void HangWatch_Stop(void) {
    s_stopped = 1;
}

void HangWatch_TcbLoop(uint32_t func, uint32_t count, uint32_t used) {
    static int s_once;
    if (s_once) return;
    s_once = 1;
    Log_Error("HANG", "TCB task list never returned to its head (pool %lu, %lu used; last task %08lx): left the "
                      "loop for this update instead of spinning forever",
              (unsigned long)count, (unsigned long)used, (unsigned long)func);
}

void HangWatch_Poll(void) {
    if (__atomic_load_n(&s_crashPending, __ATOMIC_ACQUIRE)) {
        s_crashPending = 0;
        report_crash();
    }
    if (s_stopped || s_paused) return;
    u64 now = svcGetSystemTick();
    const u64 limit = (u64)HANG_WATCH_SECONDS * SYSCLOCK_ARM11;

    /* Game thread: one finished frame at least every few seconds. No
     * watch before the first frame (boot, title load). */
    u32 game = Pbw2_FramePaceDoneCount();
    if (game != s_watch.lastGame || !game || !s_watch.gameSince) {
        if (s_watch.gameReported && game != s_watch.lastGame) {
            Log_Line("3DS", "HANG over: the game thread finished a frame again after %lu ms",
                     (unsigned long)((now - s_watch.gameSince) * 1000ull / SYSCLOCK_ARM11));
        }
        s_watch.lastGame = game;
        s_watch.gameSince = now;
        s_watch.gameReported = 0;
    } else if (!s_watch.gameReported && now - s_watch.gameSince >= limit) {
        s_watch.gameReported = 1;
        Log_Error("HANG",
                  "game thread: no finished frame for %d s (frame %lu); last seen in %s; present loop %s (in %s); "
                  "battle input screen=%lu busy=%lu subTasks=%lu fade=0x%lx locked=%lu frames=%lu polls=%lu; "
                  "TCB running=%08lx last=%08lx (addresses match this build's .elf)",
                  HANG_WATCH_SECONDS, (unsigned long)game, Pbw2_HostGamePhaseName(Pbw2_HostGamePhase()),
                  s_watch.mainReported ? "stalled too" : "alive", main_phase_name(s_mainPhase),
                  (unsigned long)g_PbW2HangGame.screen, (unsigned long)g_PbW2HangGame.busy,
                  (unsigned long)g_PbW2HangGame.subTasks, (unsigned long)g_PbW2HangGame.fade,
                  (unsigned long)g_PbW2HangGame.locked, (unsigned long)g_PbW2HangGame.frames,
                  (unsigned long)g_PbW2HangGame.checks, (unsigned long)g_PbW2HangGame.tcbFunc,
                  (unsigned long)g_PbW2HangGame.tcbLastFunc);
        /* Second line (build 100 cave freeze): where inside the update,
         * and the state of the two shared frame locks (LightLock value:
         * 1 free, -1 held, below -1 held with waiters; owner = the
         * caller that took it last). Addresses match this build's .elf. */
        extern int32_t PbW2_G3DisplayLockInfo(uint32_t *owner);
        extern int32_t PbW2_TextLockInfo(uint32_t *owner);
        uint32_t displayOwner = 0, textOwner = 0;
        int32_t displayLock = PbW2_G3DisplayLockInfo(&displayOwner);
        int32_t textLock = PbW2_TextLockInfo(&textOwner);
        const char *wait = g_PbW2HangGame.hostWait;
        Log_Error("HANG",
                  "game thread detail: event=%08lx state=%lu proc=%08lx zone=%lu host wait=%s; display lock=%ld "
                  "owner=%08lx; text lock=%ld owner=%08lx",
                  (unsigned long)g_PbW2HangGame.eventFunc, (unsigned long)g_PbW2HangGame.eventState,
                  (unsigned long)g_PbW2HangGame.procFunc, (unsigned long)g_PbW2HangGame.zone, wait ? wait : "none",
                  (long)displayLock, (unsigned long)displayOwner, (long)textLock, (unsigned long)textOwner);
    }

    /* Present loop: iterates every LCD vblank. */
    u32 beats = __atomic_load_n(&s_mainBeats, __ATOMIC_RELAXED);
    if (beats != s_watch.lastMain || !beats || !s_watch.mainSince) {
        if (s_watch.mainReported && beats != s_watch.lastMain) {
            Log_Line("3DS", "HANG over: the present loop runs again after %lu ms",
                     (unsigned long)((now - s_watch.mainSince) * 1000ull / SYSCLOCK_ARM11));
        }
        s_watch.lastMain = beats;
        s_watch.mainSince = now;
        s_watch.mainReported = 0;
    } else if (!s_watch.mainReported && now - s_watch.mainSince >= limit) {
        s_watch.mainReported = 1;
        Log_Error("HANG", "present loop (main thread): no iteration for %d s; last seen in %s; game thread in %s "
                          "(frame %lu)",
                  HANG_WATCH_SECONDS, main_phase_name(s_mainPhase), Pbw2_HostGamePhaseName(Pbw2_HostGamePhase()),
                  (unsigned long)game);
    }
}
