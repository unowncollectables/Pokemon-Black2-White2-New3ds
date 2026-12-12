/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PBW2_NITRO_HOST_H
#define PBW2_NITRO_HOST_H

#include <stdbool.h>
#include <stdint.h>

/* Brought up by the shell. The game's main is not called yet. No DS register
 * is touched: IO writes from game C land in pbw2_io. */
void NitroHost_Init(void);
/* One frame. pad_held uses the game's PAD_BUTTON_* / PAD_KEY_* bits. */
void NitroHost_Frame(uint32_t pad_held);
#if defined(PBW2_LINK_GAME)
void NitroHost_SetTouch(uint16_t x, uint16_t y, bool pressed);
#endif

/* Shutdown quiesce for the game side: after Pbw2_HostRequestGamePark,
 * every game-side thread that reaches a park point parks there
 * permanently instead of running another frame, so the shell can tear
 * down the GPU, ndsp and GSP without the game racing the frees.
 * Pbw2_HostGameParkCount reports how many threads have parked (the
 * game main thread is the expected first). Implemented in os_host.c,
 * next to OS_WaitIrq.
 *
 * Round 1 parked only at OS_WaitIrq entry, and Run 25 (Build 39)
 * proved that insufficient: the game thread spends most of its frame
 * INSIDE that call's gspWaitForVBlank — an unbounded wait on a GSP
 * event — and during the HOME exit sequence GSP event delivery to
 * the process stops, so the thread never came back to the check
 * (park count stayed 0 for the full 2 s). Pbw2_HostParkPoint is the
 * same check placed at the other per-frame chokepoints the thread
 * passes between waits (frame publish, GPU finish, card read head):
 * one atomic load during play, parks only once shutdown has been
 * requested. A thread caught inside a GSP wait itself is already
 * quiesced — it holds no lock and submits nothing — and teardown is
 * written to tolerate it (see PbW2_PicaExit).
 *
 * The phase word is the breadcrumb that names where the game side
 * was last seen: the game thread stamps it at each frame phase, and
 * Shutdown logs it when the park times out, so a failed park names
 * the wait the thread is stuck in instead of just "did NOT park". */
void Pbw2_HostRequestGamePark(void);
int Pbw2_HostGameParkCount(void);
int Pbw2_HostGameParkRequested(void);
void Pbw2_HostParkPoint(void);

enum Pbw2GamePhase {
    PBW2_PHASE_NONE = 0,
    PBW2_PHASE_UPDATE,  /* game update (src/system/main.c loop top) */
    PBW2_PHASE_SUBMIT,  /* GX swap / frame publish */
    PBW2_PHASE_VBLANK,  /* inside OS_WaitIrq's gspWaitForVBlank */
    PBW2_PHASE_RENDER,  /* post-wait render: the C3D frame fences */
    PBW2_PHASE_FS_READ, /* card read (FS_ReadFile head) */
    PBW2_PHASE_PARKED,
    PBW2_PHASE_STOPPED  /* OS_Terminate / OS_ResetSystem: stopped in place */
};
/* Frame pacing marks (game_present.c): OS_WaitIrq's vblank wait
 * begins / its handler ran; the main loop defers "done" past its
 * post-vblank render. */
void Pbw2_FramePaceWaitBegin(void);
void Pbw2_FramePaceVblankDone(void);
void Pbw2_FramePaceDeferDone(void);
void Pbw2_FramePaceFrameDone(void);
void Pbw2_HostGamePhaseSet(int phase);
int Pbw2_HostGamePhase(void);
const char *Pbw2_HostGamePhaseName(int phase);
/* The CPU core the game thread runs on (game_thread.c; setting
 * core_layout), -1 before it starts. */
int GameThread_Core(void);

bool NitroHost_Nitrofs(void);
uint32_t NitroHost_ProbeBytes(void);
uint32_t NitroHost_Pad(void);
void NitroHost_Rtc(int *year, int *month, int *day, int *hour, int *minute);

#endif
