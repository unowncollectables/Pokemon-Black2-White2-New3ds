/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PBW2_PLAY_H
#define PBW2_PLAY_H

#include "types.h"

/* Pack B play hooks. Off (the default for the new toggles, except
 * soft reset) returns the value the game already computed, so logic
 * is unchanged. Soft reset is the original L+R+START+SELECT path. */

#ifdef PBW2_N3DS

/* 0 = use the game's wait; otherwise the Settings fast_text wait
 * (negative = characters per frame). */
s32 PbW2_TextSpeedWait(s32 gameWait);
/* When auto_run is on, B is inverted (run by default, B walks). */
u32 PbW2_RunHeldKeys(u32 heldKeys);
/* text_hold_b: B is held, so print instantly / advance boxes. */
int PbW2_TextHoldBHeld(u32 heldKeys);
/* text_auto: this paused stream has waited long enough to continue. */
int PbW2_TextAutoContinue(const void *stream);

#else

static inline s32 PbW2_TextSpeedWait(s32 gameWait) {
    return gameWait;
}
static inline u32 PbW2_RunHeldKeys(u32 heldKeys) {
    return heldKeys;
}
static inline int PbW2_TextHoldBHeld(u32 heldKeys) {
    (void)heldKeys;
    return 0;
}
static inline int PbW2_TextAutoContinue(const void *stream) {
    (void)stream;
    return 0;
}

#endif

#endif /* PBW2_PLAY_H */
