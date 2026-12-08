/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PBW2_BATTLE60_H
#define PBW2_BATTLE60_H

/* 60 fps battles (setting battle60, SYSTEM tab, default off): the
 * battle runs its logic every tick and draws its 3D every second tick,
 * so it keeps the DS's 60 ticks a second. source/battle60.c has the
 * design. */

#ifdef __cplusplus
extern "C" {
#endif

/* Battle view, once per battle tick (btlv_effect.c): nonzero when this
 * tick skips the 3D draw. Always 0 with the setting off. */
int PbW2_Battle60SkipDraw(void);

#ifdef __cplusplus
}
#endif

#endif /* PBW2_BATTLE60_H */
