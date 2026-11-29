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
 * every game-side thread that reaches its per-frame OS_WaitIrq parks
 * there permanently instead of running another frame, so the shell
 * can tear down the GPU, ndsp and GSP without the game racing the
 * frees. Pbw2_HostGameParkCount reports how many threads have parked
 * (the game main thread is the expected first). Implemented in
 * os_host.c, next to OS_WaitIrq. */
void Pbw2_HostRequestGamePark(void);
int Pbw2_HostGameParkCount(void);

bool NitroHost_Nitrofs(void);
uint32_t NitroHost_ProbeBytes(void);
uint32_t NitroHost_Pad(void);
void NitroHost_Rtc(int *year, int *month, int *day, int *hour, int *minute);

#endif
