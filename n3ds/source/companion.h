/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <3ds.h>
#include <stdint.h>

/* Pack C companion: hunt sidecar (hunt.txt, never the .sav), ZR hunt
 * page, and a minimal in-battle Y info overlay. Off = no file I/O,
 * no overlay, no swallowed Y/ZR. */

void Companion_Init(void);
/* Returns true if the chord/page swallowed the buttons. */
int Companion_Handle(uint32_t down, uint32_t held);
int Companion_PageOpen(void);
void Companion_Draw(void);

void Companion_NoteWild(u16 species, int shiny, u8 level);
void Companion_ClearBattle(void);
