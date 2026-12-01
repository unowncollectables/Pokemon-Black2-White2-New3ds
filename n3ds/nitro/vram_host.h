/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include "types.h"
#include "vram_host_api.h"

#if defined(PBW2_LINK_GAME)

void PbW2_VramHostInit(void);
void PbW2_VramClearLcdcAliases(void);
int PbW2_VramHostReady(void);
void PbW2_VramNoteLcdcWrite(u32 address, u32 bytes);
u32 PbW2_VramLcdcBankMask(u32 address, u32 bytes);
/* The parts of [address, address + bytes) that a DS fill reaches. A
 * bank's LCDC window (0x06800000 on) is open only while the bank is
 * enabled with MST 0; the host keeps every bank's bytes behind the
 * window regardless, so a fill through a closed window has to be
 * dropped here. Writes outside banks A-G are one range, unchanged.
 * Returns the number of ranges (at most 9). */
unsigned PbW2_VramFillRanges(u32 address, u32 bytes, u32 *starts, u32 *lengths);
u32 PbW2_VramBankRevision(unsigned bank);
/* The global LCDC write revision: changes on every noted LCDC write. */
u32 PbW2_VramRevision(void);
u32 PbW2_VramRangeRevision(const void *mapped, u32 bytes);

#endif
