/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "game_thread.h"
#include "hang_watch.h"
#include "log.h"
#include "workers.h"

#include <3ds/thread.h>
#include <stdio.h>

extern void Pbw2_GameMain(void);

static Thread s_thread;
static volatile int s_started;
static volatile int s_failed;
static int s_core = -1;

static void GameThread(void *arg) {
    (void)arg;
    HangWatch_InstallCrashHandler("game");
    Log_Line("game", "Pbw2_GameMain enter");
    printf("\n[game] Pbw2_GameMain enter\n");
    fflush(stdout);
    s_started = 1;
    Pbw2_GameMain();
    Log_Line("game", "Pbw2_GameMain returned (unexpected)");
    printf("\n[game] Pbw2_GameMain returned\n");
    fflush(stdout);
}

void GameThread_Start(void) {
    if (s_started || s_failed) {
        return;
    }
    /* Core 3 (CLASSIC), or core 2 with core_layout GAME CORE 2 (alone)
     * or GAME+SOUND 2 (with the audio worker).
     * If the new layout's core is refused, fall back to core 3. */
    int core = Workers_GameCore();
    s_thread = threadCreate(GameThread, NULL, 0x10000, 0x30, core, false);
    if (!s_thread && core != 3) {
        Log_Line("game", "core %d refused for the game thread, using core 3", core);
        core = 3;
        s_thread = threadCreate(GameThread, NULL, 0x10000, 0x30, core, false);
    }
    if (!s_thread) {
        s_failed = 1;
        Log_Error("game", "thread create failed");
        printf("\n[game] thread create failed\n");
        return;
    }
    s_core = core;
    Log_Line("game", "thread created on core %d (core_layout %s)", core, Workers_CoreLayoutName());
}

int GameThread_Core(void) {
    return s_core;
}

int GameThread_Started(void) {
    return s_started;
}