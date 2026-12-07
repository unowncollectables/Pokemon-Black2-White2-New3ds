/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PBW2_HANG_WATCH_H
#define PBW2_HANG_WATCH_H

#include <stdint.h>

/* Hang and crash watchdog (Build 96 report: the game froze for good the
 * moment a battle's move list appeared, and log.txt simply stopped).
 *
 * Diagnostics only: nothing here changes what the game does. The io
 * worker (core 2) polls once per loop. When the game thread finishes no
 * frame for HANG_WATCH_SECONDS, or the present loop stops, it writes one
 * [HANG] error line naming where each thread was last seen, and flushes
 * log.txt right away. A CPU exception (data abort, prefetch abort,
 * undefined instruction) on the game, present or io thread is caught by
 * a libctru exception handler instead of freezing silently: the thread
 * records its registers and stops, and the io worker writes one [CRASH]
 * error line with them. Paused while the app is in HOME or asleep. */

/* Main-loop breadcrumbs (present loop, main thread). */
enum {
    HANG_MAIN_TOP = 1,
    HANG_MAIN_INPUT,
    HANG_MAIN_PACE,
    HANG_MAIN_COMMIT,
    HANG_MAIN_GXSHIM,
    HANG_MAIN_OVERLAYS,
    HANG_MAIN_FLUSH,
    HANG_MAIN_SWAP,
    HANG_MAIN_DRIP,
    HANG_MAIN_VBLANK,
};

/* Game-side breadcrumbs, written by the game thread (plain stores). */
typedef struct {
    volatile uint32_t screen, busy, subTasks, fade, locked; /* battle lower screen gate (btlv_input.c) */
    volatile uint32_t frames;                               /* battle lower-screen frames seen */
    volatile uint32_t checks;                               /* battle input polls (CheckInput/MoveScreenMain) */
    volatile uint32_t tcbFunc;                              /* the TCB task running now, 0 = none */
    volatile uint32_t tcbLastFunc;                          /* the last TCB task started */
    /* Build 100 cave freeze ("last seen in update"): where in the update. */
    volatile uint32_t eventFunc, eventState; /* GameEvent callback running/last run, and its state */
    volatile uint32_t procFunc;              /* GameProc init/main/exit running/last run */
    volatile uint32_t zone;                  /* zone of the last map change */
    const char *volatile hostWait;           /* host wait the game thread is in now, NULL = none */
} PbW2HangGame;
extern PbW2HangGame g_PbW2HangGame;

/* Install the exception handler on the calling thread. who: "main", "game", "io". */
void HangWatch_InstallCrashHandler(const char *who);
void HangWatch_MainPhase(int phase);
void HangWatch_Pause(int paused);
/* Stop for good (shutdown / soft reset: the game side is parked on purpose). */
void HangWatch_Stop(void);
/* io worker: check both heartbeats and report a pending crash. */
void HangWatch_Poll(void);
/* The game thread's TCB loop found a task list that never returns to its head. */
void HangWatch_TcbLoop(uint32_t func, uint32_t count, uint32_t used);
/* Slow paths of host waits: names the wait in g_PbW2HangGame.hostWait
 * when the caller is the game thread (site), clears it (NULL). Other
 * threads are ignored. Cost: one svcGetThreadId, slow paths only. */
void HangWatch_GameWait(const char *site);

#endif
