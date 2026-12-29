/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "audio.h"
#include "config.h"
#include "follower_behaviour.h"
#include "fps_overlay.h"
#include "host.h"
#include "input.h"
#include "fs_prefetch.h"
#include "io_thread.h"
#include "net_check.h"
#include "hang_watch.h"
#include "log.h"
#include "pbw2_port.h"
#include "present.h"
#include "save_shim.h"
#include "settings.h"
#include "soft_reset.h"
#include "companion.h"
#include "hunt.h"
#include "speedcheck.h"
#ifdef PBW2_GPU_GEOMETRY
#include "g3_pica.h"
#endif
#include "title_pic.h"
#include "workers.h"
#include "game_present.h"
#include "types.h"
#if defined(PBW2_LINK_GAME)
#include "game_thread.h"
#endif

#include <3ds.h>
#include <3ds/env.h>
#include <3ds/ipc.h>
#include <stdio.h>
#include <string.h>

#if !defined(PBW2_LINK_GAME)
static PrintConsole s_top;
static PrintConsole s_bottom;
#endif

/* Bits match include/gfl/key.h. */
static u32 Pad_FromHid(u32 held) {
    u32 pad = 0;
    if (held & KEY_A) {
        pad |= 0x1;
    }
    if (held & KEY_B) {
        pad |= 0x2;
    }
    if (held & KEY_SELECT) {
        pad |= 0x4;
    }
    if (held & KEY_START) {
        pad |= 0x8;
    }
    if (held & KEY_DRIGHT) {
        pad |= 0x10;
    }
    if (held & KEY_DLEFT) {
        pad |= 0x20;
    }
    if (held & KEY_DUP) {
        pad |= 0x40;
    }
    if (held & KEY_DDOWN) {
        pad |= 0x80;
    }
    if (held & KEY_R) {
        pad |= 0x100;
    }
    if (held & KEY_L) {
        pad |= 0x200;
    }
    if (held & KEY_X) {
        pad |= 0x400;
    }
    if (held & KEY_Y) {
        pad |= 0x800;
    }
    return pad;
}

#if defined(PBW2_LINK_GAME)
static void UpdateTouch(u32 held) {
    touchPosition touch = {0};
    if (held & KEY_TOUCH) {
        hidTouchRead(&touch);
        u16 x, y;
        if (Present_TouchToGame(touch.px, touch.py, &x, &y)) {
            NitroHost_SetTouch(x, y, true);
            return;
        }
    }
    NitroHost_SetTouch(0, 0, false);
}
#endif

#if !defined(PBW2_LINK_GAME)
static void Draw_Top(bool new3ds) {
    consoleSelect(&s_top);
    consoleClear();
    printf("Pokemon %s\n", PBW2_GAME_NAME);
    printf("New 3DS port, personal build\n\n");
    printf("New 3DS: %s\n", new3ds ? "yes" : "NO");
    printf("Asked for 804 MHz and L2.\n");
    printf("CIA flags: %s %s\n\n", PBW2_PRODUCT, PBW2_TITLE_ID);
    if (!new3ds) {
        printf("This port is New 3DS only.\n\n");
    }
    printf("Platform shell. Game main is not\n");
    printf("linked, so this is not the logo\n");
    printf("or the title screen.\n");
    printf("NitroFS: %s\n", NitroHost_Nitrofs() ? "a/0/0/2 open" : "not staged");
    {
        int year, month, day, hour, minute;
        NitroHost_Rtc(&year, &month, &day, &hour, &minute);
        printf("RTC %04d-%02d-%02d %02d:%02d\n\n", year, month, day, hour, minute);
    }
    printf("Game C compiled: %d / %d\n", PBW2_GAME_C_OK, PBW2_GAME_C_TOTAL);
    printf("Library C compiled: %d / %d\n\n", PBW2_LIB_C_OK, PBW2_LIB_C_TOTAL);
    printf("Threads: %d / %d\n", Workers_Count(), PBW2_THREAD_BUDGET);
    printf("SD: %s\n", PBW2_SD_DIR);
    printf("Save: not written.\n");
}

static void Draw_Bottom(void) {
    consoleSelect(&s_bottom);
    consoleClear();
    if (Settings_Open()) {
        Settings_Draw();
    } else {
        Input_Draw();
    }
}
#endif

/* Exit-path milestone: a log line that is flushed to the card
 * immediately, not left in the RAM ring for the ~10 s drip. The drip
 * runs on this thread's main loop, which has already ended when
 * Shutdown runs — without the flush, a hang anywhere below strands
 * every line written so far in RAM and the session log ends
 * mid-gameplay with no trace of the exit attempt (the state of every
 * dirty-exit log on record: 25 boots, 3 clean exits, and not one
 * shutdown line in any of the dirty ones). With a flush per step, a
 * hang names the step it died in. */
static void ExitMilestone(const char *what) {
    Log_Line("3DS", "exit: %s", what);
    Log_Flush();
}


#if defined(PBW2_LINK_GAME)
static volatile int s_softReset;
extern int __system_argc;
extern char **__system_argv;

void PbW2_RequestSoftReset(uint32_t param) {
    if (__atomic_exchange_n(&s_softReset, 1, __ATOMIC_ACQ_REL)) {
        Log_Line("3DS", "soft reset: already in progress (param %u ignored)", param);
        return;
    }
    Log_Line("3DS", "soft reset requested (param %u)", param);
    PbW2_HuntSoftReset();
    Log_Flush();
}

int PbW2_SoftResetRequested(void) {
    return s_softReset != 0;
}

void PbW2_PrepareSoftResetRelaunch(void) {
    /* SoulSilver main3ds.c P3DS_SoftReset: CIA chainloads this title;
     * a 3dsx under Luma's homebrew loader sets hb:ldr to this path
     * and chainloads the loader. No skip-intro marker is written. */
    int how = 0;
    if (!envIsHomebrew()) {
        aptSetChainloaderToSelf();
        how = 1;
    } else if (__system_argc > 0 && __system_argv && __system_argv[0] &&
               !strncmp(__system_argv[0], "sdmc:/", 6)) {
        Handle h = 0;
        if (R_SUCCEEDED(svcConnectToPort(&h, "hb:ldr"))) {
            const char *path = __system_argv[0] + 5;
            u32 *cmd = getThreadCommandBuffer();
            cmd[0] = IPC_MakeHeader(2, 0, 2);
            cmd[1] = IPC_Desc_StaticBuffer(strlen(path) + 1, 0);
            cmd[2] = (u32)path;
            Result rc = svcSendSyncRequest(h);
            if (R_SUCCEEDED(rc)) rc = (Result)cmd[1];
            if (R_SUCCEEDED(rc)) {
                static u32 argBuf[0x100];
                char *p = (char *)&argBuf[1];
                size_t l = strlen(__system_argv[0]) + 1;
                if (l < sizeof argBuf - 8) {
                    argBuf[0] = 1;
                    memcpy(p, __system_argv[0], l);
                }
                cmd = getThreadCommandBuffer();
                cmd[0] = IPC_MakeHeader(3, 0, 2);
                cmd[1] = IPC_Desc_StaticBuffer(sizeof argBuf, 1);
                cmd[2] = (u32)argBuf;
                svcSendSyncRequest(h);
                aptSetChainloaderToSelf();
                how = 2;
            }
            svcCloseHandle(h);
        }
    }
    Log_Line("3DS", "soft reset: %s",
             how == 1 ? "relaunch title" : how == 2 ? "relaunch 3dsx via hb:ldr"
                                                    : "no relauncher, clean exit");
    Log_Line("3DS", "soft reset: linear free %lu KiB; pausing 400 ms before exit",
             (unsigned long)(linearSpaceFree() >> 10));
    Log_Flush();
    svcSleepThread(400000000LL);
}
#endif

static void Shutdown(void) {
    HangWatch_Stop(); /* the game side is parked on purpose from here */
    ExitMilestone("shutdown begin (apt loop ended)");
    /* Round 3: the park outcome, kept for the tail of the ladder.
     * Steps after the GPU teardown still contain one wait on the
     * same starved GSP delivery (gfxExit — see the tail), which is
     * only safe when the game side actually parked. True when there
     * is no game side to park (shell builds). */
    bool gameParked = true;
#if defined(PBW2_LINK_GAME)
    /* Quiesce the game side before touching anything it uses. The
     * game thread is never joined — it cannot be, its main loop has
     * no exit — so instead it is parked at the frame chokepoints
     * (see os_host.c / host.h; round 1 parked only at OS_WaitIrq
     * entry, which Run 25 proved the thread can be stuck past) and
     * process exit reclaims it. Wait until the
     * parked-thread count is stable for ~200 ms (several frames: any
     * other game-side waiter reaches its own park, and a thread in a
     * bounded host call finishes it), with a 2 s deadline so a game
     * thread stuck in a long load cannot hold the exit hostage — the
     * park still engages whenever it next waits, and the milestone
     * records which way it went. */
    /* Round 2: sample the game side's phase before the request, so
     * either outcome line can say where the thread was when shutdown
     * landed (Run 25's bare "did NOT park" could not distinguish a
     * thread stuck in the vblank wait from one stuck in a GPU fence;
     * the phase breadcrumb now can — see host.h). */
    int phaseAtRequest = Pbw2_HostGamePhase();
    Pbw2_HostRequestGamePark();
    {
        u64 deadline = svcGetSystemTick() + 2ull * SYSCLOCK_ARM11;
        int lastCount = -1;
        u64 stableSince = 0;
        bool parked = false, fenceStuck = false;
        /* Runs 31-33: on HOME close the game thread sits in a C3D frame
         * fence whose GSP events no longer arrive, so the 2 s deadline
         * always ran out there. A thread seen in the render phase
         * without a break for 300 ms is that case (a live fence takes
         * well under one frame): stop waiting for it. The teardown is
         * the same unparked path the deadline takes, only 1.7 s
         * sooner; nothing resets or kills anything. */
        u64 renderSince = 0;
        while (svcGetSystemTick() < deadline) {
            if (Pbw2_HostGamePhase() == PBW2_PHASE_RENDER) {
                if (!renderSince) renderSince = svcGetSystemTick();
                else if (svcGetSystemTick() - renderSince >= 3ull * SYSCLOCK_ARM11 / 10 &&
                         Pbw2_HostGameParkCount() == 0) {
                    fenceStuck = true;
                    break;
                }
            } else {
                renderSince = 0;
            }
            int count = Pbw2_HostGameParkCount();
            if (count > 0 && count == lastCount) {
                if (!stableSince) {
                    stableSince = svcGetSystemTick();
                } else if (svcGetSystemTick() - stableSince >= SYSCLOCK_ARM11 / 5) {
                    parked = true;
                    break;
                }
            } else {
                lastCount = count;
                stableSince = 0;
            }
            svcSleepThread(10000000LL);
        }
        if (parked) {
            char note[128];
            snprintf(note, sizeof note, "game side parked (%d thread(s)); at request: %s",
                     lastCount, Pbw2_HostGamePhaseName(phaseAtRequest));
            ExitMilestone(note);
        } else {
            char note[224];
            snprintf(note, sizeof note,
                     fenceStuck ? "game side held in the frame fence for 300 ms (no GPU events after HOME); tearing "
                                  "down without it (at request: %s; last seen: %s)"
                                : "game side did NOT park in 2 s; tearing down anyway (at request: %s; last seen: %s)",
                     Pbw2_HostGamePhaseName(phaseAtRequest),
                     Pbw2_HostGamePhaseName(Pbw2_HostGamePhase()));
            ExitMilestone(note);
        }
        gameParked = parked;
    }
#endif
    /* Stop and join every worker before releasing ndsp or the GPU. */
    Workers_Shutdown();
    ExitMilestone("workers joined");
#ifdef PBW2_GPU_GEOMETRY
    ExitMilestone("gpu teardown begin");
    PbW2_PicaExit();
    ExitMilestone("gpu down");
#endif
    /* Bracketed (round 3): ndspExit's threadJoin is formally
     * unbounded (U64_MAX), though the ndsp thread's own waits are
     * timeout-bounded (~9.8 ms irq waits, run flag re-checked every
     * loop) and its IRQs are not display-tied — cleared in the
     * round-3 audit, but if it ever does hang, the ladder should
     * say so instead of ending at "gpu down". */
    ExitMilestone("audio teardown begin");
    Audio_NdspExit();
    ExitMilestone("audio down");
    Input_Exit();
    /* Flushed like every other milestone: until now this line sat in
     * the RAM ring for Log_Close to carry, so a hang inside Log_Close
     * itself would have erased the evidence that it was reached. */
    ExitMilestone("exit");
    if (!gameParked) {
        /* gfxExit's first act, under gspHasGpuRight(), is
         * gspWaitForVBlank() (libctru gfx.c) — the same unbounded
         * wait on the same GSP event delivery whose starvation is
         * why the game side never parked. Calling it on the
         * unparked path would hang the ladder one step after the
         * log closes, invisibly. Skip it: the line below is
         * flushed before Log_Close, and process exit reclaims the
         * GSP session and framebuffers; the HOME menu already owns
         * the display and performs the LCD courtesy itself. On the
         * parked path gfxExit runs exactly as before, after
         * Log_Close. */
        ExitMilestone("gfxExit SKIPPED (game side never parked; it waits on the "
                      "same starved vblank — OS reclaims GSP at process exit)");
        /* Run 35 crash dump (Luma ARM11 data abort, PC in libctru's
         * syncArbitrateAddress called from gspEventThreadMain, fault
         * address = sp - 4 inside an unmapped page): skipping gfxExit
         * also skipped gspExit, so libctru's GSP event thread stayed
         * alive while __libctru_exit released the heap its stack lives
         * in; the next GSP interrupt woke it on freed memory. Stop it
         * here. gspExit wakes the thread with its own event signal (no
         * vblank or GX wait) and joins it, then unmaps the shared
         * memory and releases the session; bracketed so a hang would
         * show in the log. gfxExit (and its vblank wait) stays skipped. */
        ExitMilestone("gsp event thread stop begin");
        gspExit();
        ExitMilestone("gsp down (event thread joined before the heap is released)");
    }
    Log_Close();
    if (gameParked) gfxExit();
}

/* Runs on the main thread inside aptMainLoop. Cold: once per HOME
 * press, sleep or exit. Log_Flush serialises with the io worker's
 * drip through its own flush lock. */
static void apt_hook(APT_HookType hook, void *param) {
    (void)param;
    const char *what = hook == APTHOOK_ONSUSPEND ? "home/suspend"
                       : hook == APTHOOK_ONSLEEP  ? "sleep"
                       : hook == APTHOOK_ONEXIT   ? "exit"
                       : hook == APTHOOK_ONRESTORE ? "restore"
                       : hook == APTHOOK_ONWAKEUP ? "wakeup" : NULL;
    if (!what) return;
    Log_Line("3DS", "apt: %s", what);
    /* HOME and sleep stop the frames on purpose: not a hang. */
    if (hook == APTHOOK_ONSUSPEND || hook == APTHOOK_ONSLEEP) HangWatch_Pause(1);
    if (hook == APTHOOK_ONRESTORE || hook == APTHOOK_ONWAKEUP) HangWatch_Pause(0);
    if (hook == APTHOOK_ONEXIT) HangWatch_Stop();
    if (hook == APTHOOK_ONSUSPEND || hook == APTHOOK_ONSLEEP || hook == APTHOOK_ONEXIT) Log_Flush();
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;

#if defined(PBW2_LINK_GAME)
    /* A screen console writes directly into a framebuffer while the game renders. */
    gfxInit(GSP_RGB565_OES, GSP_RGB565_OES, false);
#else
    gfxInitDefault();
    consoleInit(GFX_TOP, &s_top);
    consoleInit(GFX_BOTTOM, &s_bottom);
#endif

    /* 3dsx: this asks the New 3DS for 804 MHz and the L2 cache.
     * CIA: the RSF in n3ds/cia sets CpuSpeed and EnableL2Cache, or the
     * process stays at 268 MHz even after this call.
     * PBW2_NO_SPEEDUP is emulator-test-only: Azahar/Lotus abort on the
     * guest's ConfigureNew3DSCPU request, so emu builds skip it and run
     * at 268 MHz. Never ship a build with this defined. */
#if !defined(PBW2_NO_SPEEDUP)
    osSetSpeedupEnable(true);
#else
    printf("Speedup skipped (PBW2_NO_SPEEDUP, emulator test build).\n");
#endif

    bool new3ds = false;
    APT_CheckNew3DS(&new3ds);

    /* The launcher often already has sdmc mounted. A second archiveMountSdmc
     * fails, but fopen("sdmc:...") still works. A written log is success. */
    Result sd = archiveMountSdmc();
    bool log_ok = Log_Init();
    /* CPU exceptions on this thread (and, as the default, on threads
     * that install no handler) are logged instead of freezing. */
    HangWatch_InstallCrashHandler("main");
    if (R_SUCCEEDED(sd)) {
        Log_Line("3DS", "sdmc mounted");
    } else if (log_ok) {
        Log_Line("3DS", "sdmc already mounted");
    } else {
        Log_Error("3DS", "sdmc not mounted");
    }
    Log_Line("3DS", "new3ds=%d speedup %s", new3ds ? 1 : 0,
#if defined(PBW2_NO_SPEEDUP)
             "skipped (emu test build)"
#else
             "requested"
#endif
    );
    {
        /* Memory split (grok/mega-perf-2): run31 reached PICA init with
         * 3.5 MiB less linear free than run29 and the GPU present lane
         * declined on it. libctru sizes the heaps from what the launcher
         * leaves the app, so log the split to tell launcher from build. */
        extern u32 __ctru_heap_size, __ctru_linear_heap_size;
        Log_Line("3DS", "memory: heap %lu KiB, linear %lu KiB (free %lu KiB), app region %lu KiB (used %lu KiB)",
                 (unsigned long)(__ctru_heap_size / 1024), (unsigned long)(__ctru_linear_heap_size / 1024),
                 (unsigned long)(linearSpaceFree() / 1024),
                 (unsigned long)(osGetMemRegionSize(MEMREGION_APPLICATION) / 1024),
                 (unsigned long)(osGetMemRegionUsed(MEMREGION_APPLICATION) / 1024));
    }
    Log_Line("3DS", "game C %d/%d library C %d/%d", PBW2_GAME_C_OK, PBW2_GAME_C_TOTAL, PBW2_LIB_C_OK,
             PBW2_LIB_C_TOTAL);

    /* HOME / sleep / exit (from SoulSilver main3ds.c syncOnApt): write
     * the log ring to the SD card now, in case the app never comes
     * back (power-off from the HOME menu, battery dying in sleep). The
     * save needs nothing here: save_shim already syncs every write. */
    static aptHookCookie s_aptCookie;
    aptHook(&s_aptCookie, apt_hook, NULL);
    Save_Init();
    Settings_Init(PBW2_SD_DIR);
#if defined(PBW2_LINK_GAME)
    Companion_Init(); /* companion.c is linked with the game only */
#endif
    /* Measure the 804 MHz speed-up main asked for above (the log line
     * only ever said "requested"); config is live from Settings_Init. */
    PbW2_SpeedCheck();
    Input_Init();
    Audio_Start();
    Io_Start();
    /* Online check (setting net_check, default on): off starts nothing. */
    NetCheck_Start();
    /* Zone prefetch: starts its worker only when the zone_prefetch
     * config key is on (read inside); off means no thread, no
     * allocations, nothing. Before the game thread starts, so the
     * worker's table load never races a fill. */
    PbW2_PrefetchStart();
    NitroHost_Init();
    Log_Line("3DS", "nitrofs %s", NitroHost_Nitrofs() ? "a/0/0/2 open" : "not staged");
#if defined(PBW2_LINK_GAME)
    Pbw2_FramePaceInit();
    GameThread_Start();
    Log_Line("3DS", "game thread %s", GameThread_Started() ? "running" : "pending");
#else
    if (TitlePic_Load()) {
        Log_Line("3DS", "title pic: %s", TitlePic_Note());
        gfxSetScreenFormat(GFX_TOP, GSP_RGB565_OES);
        gfxSetScreenFormat(GFX_BOTTOM, GSP_RGB565_OES);
        gfxSetDoubleBuffering(GFX_TOP, true);
        gfxSetDoubleBuffering(GFX_BOTTOM, true);
    } else if (NitroHost_Nitrofs()) {
        Log_Line("3DS", "title pic: %s", TitlePic_Note());
    }
#endif

    while (aptMainLoop()) {
        HangWatch_MainPhase(HANG_MAIN_TOP);
#if defined(PBW2_LINK_GAME)
        if (PbW2_SoftResetRequested()) {
            HangWatch_Stop();
            PbW2_PrepareSoftResetRelaunch();
            break;
        }
        u64 frameStart = svcGetSystemTick();
#endif
        HangWatch_MainPhase(HANG_MAIN_INPUT);
        Input_Scan();
        u32 held = Input_GameHeld();
#if defined(PBW2_LINK_GAME)
        UpdateTouch(held);
#endif
        NitroHost_Frame(Pad_FromHid(held));
#if !defined(PBW2_LINK_GAME)
        if (Input_Quit()) {
            Log_Line("3DS", "START exit");
            break;
        }
#endif

#if defined(PBW2_LINK_GAME)
        /* Frame pacing (setting frame_pacing, default on): present each
         * finished game frame once; a vblank without one keeps the
         * picture (game_present.c has the why). Settings and the
         * first frame always present. */
        HangWatch_MainPhase(HANG_MAIN_PACE);
        if (PbW2_GameHasPresented() && !Settings_Open() &&
            !Pbw2_FramePaceShouldPresent(PbW2_ConfigGetBool("frame_pacing", true), frameStart)) {
            HangWatch_MainPhase(HANG_MAIN_DRIP);
            Log_DripFlush();
            HangWatch_MainPhase(HANG_MAIN_VBLANK);
            gspWaitForVBlank();
            continue;
        }
#endif
        /* Both screens, one commit. */
        HangWatch_MainPhase(HANG_MAIN_COMMIT);
        Present_Commit(true, true);
        uint32_t flags = Present_Flags();
#if defined(PBW2_LINK_GAME)
        if (!PbW2_GameHasPresented()) {
            Present_Clear(flags);
        }
#else
        if (TitlePic_Ready()) {
            Present_DrawTitle(flags, TitlePic_Top(), TitlePic_Bottom());
        } else {
            if (flags & PBW2_SCREEN_TOP) {
                Draw_Top(new3ds);
            }
            if (flags & PBW2_SCREEN_BOTTOM) {
                Draw_Bottom();
            }
        }
#endif
        HangWatch_MainPhase(HANG_MAIN_GXSHIM);
        GxShim_Present(flags);
#if defined(PBW2_LINK_GAME)
        HangWatch_MainPhase(HANG_MAIN_OVERLAYS);
        if (Settings_Open()) {
            if (flags & PBW2_SCREEN_BOTTOM) Settings_Draw();
            if (flags & PBW2_SCREEN_TOP) Settings_DrawTop();
        } else if ((flags & PBW2_SCREEN_TOP) && Settings_FpsCounterOn() && PbW2_GameHasPresented()) {
            FpsOverlay_Draw();
        }
        if ((flags & PBW2_SCREEN_TOP) && !Settings_Open() && PbW2_GameHasPresented()) BatteryWarn_Draw();
        /* Followers Behaviour Stage 2: the talk-reaction line,
         * staged by the game thread, drawn here on the host's
         * present pass (bottom of the top screen; the FPS block
         * owns the top-left, so they never overlap). */
        if ((flags & PBW2_SCREEN_TOP) && !Settings_Open() && PbW2_GameHasPresented()) {
            PbW2_FollowerTalkOverlay();
        }
        if ((flags & PBW2_SCREEN_TOP) && !Settings_Open() && PbW2_GameHasPresented()) {
            Companion_Draw();
        }
        if ((flags & PBW2_SCREEN_BOTTOM) && !Settings_Open() && Companion_FieldPanelOpen())
            Companion_DrawFieldPanel();
        u64 flushStart = svcGetSystemTick();
#endif

        HangWatch_MainPhase(HANG_MAIN_FLUSH);
#if defined(PBW2_LINK_GAME)
        Present_Flush();
#else
        gfxFlushBuffers();
#endif
        HangWatch_MainPhase(HANG_MAIN_SWAP);
        gfxSwapBuffers();
#if defined(PBW2_LINK_GAME)
        if (PbW2_GameHasPresented()) Present_NoteFrame(frameStart, flushStart, svcGetSystemTick());
        /* Logger drip: flushes the RAM ring to log.txt every ~10 s
         * (time-gated inside), so even a run that never reaches the
         * clean-exit path leaves a log behind. Host thread only since
         * Build 13 — the game thread's safe points no longer drip. */
        HangWatch_MainPhase(HANG_MAIN_DRIP);
        Log_DripFlush();
#endif
        HangWatch_MainPhase(HANG_MAIN_VBLANK);
        gspWaitForVBlank();
    }

    Shutdown();
    return 0;
}
