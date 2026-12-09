/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PBW2_INPUT_H
#define PBW2_INPUT_H

#include <stdbool.h>
#include <stdint.h>

bool Input_Init(void);
void Input_Exit(void);
void Input_Scan(void);
uint32_t Input_GameHeld(void);
/* Optional button modes (PLAY tab; zlzr default off, cstick default D-pad). They only rename
 * buttons the player is pressing; nothing is pressed for them.
 * zlzr: 0 off, 1 ZL/ZR act as L/R, 2 ZL acts as B (hold to run) and ZR
 * as Y (registered item). cstick: 0 off, 1 the C-stick acts as the
 * D-pad, with the Circle Pad's dead zone and menu-close blocking. */
enum { INPUT_ZLZR_OFF = 0, INPUT_ZLZR_LR = 1, INPUT_ZLZR_BY = 2 };
enum { INPUT_CSTICK_OFF = 0, INPUT_CSTICK_DPAD = 1 };
void Input_SetModes(int zlzr, int cstick);
void Input_Draw(void);
/* START leaves the shell. It does not reset or relaunch the game. */
bool Input_Quit(void);

#endif
