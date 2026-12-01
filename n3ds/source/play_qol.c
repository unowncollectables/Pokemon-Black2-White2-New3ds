/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "pbw2_play.h"

#include "config.h"
#include "log.h"

#include <3ds.h>

#define PAD_BUTTON_B 0x2

s32 PbW2_TextSpeedWait(s32 gameWait) {
    int mode = PbW2_ConfigGetInt("fast_text", 0);
    if (mode <= 0) return gameWait;
    /* 1 = the game's fastest typable speed (4 characters a frame).
     * 2 = instant (64 characters a frame). */
    return mode >= 2 ? -64 : -4;
}

u32 PbW2_RunHeldKeys(u32 heldKeys) {
    if (!PbW2_ConfigGetBool("auto_run", false)) return heldKeys;
    return heldKeys ^ PAD_BUTTON_B;
}

int PbW2_TextHoldBHeld(u32 heldKeys) {
    if (!PbW2_ConfigGetBool("text_hold_b", false)) return 0;
    return (heldKeys & PAD_BUTTON_B) != 0;
}

int PbW2_TextAutoContinue(const void *stream) {
    static const void *s_which;
    static int s_frames;
    if (!PbW2_ConfigGetBool("text_auto", false) || !stream) {
        s_which = NULL;
        s_frames = 0;
        return 0;
    }
    if (s_which != stream) {
        s_which = stream;
        s_frames = 0;
    }
    /* ~0.5 s at 30 fps so the finished line can be read. */
    if (s_frames < 15) {
        ++s_frames;
        return 0;
    }
    s_which = NULL;
    s_frames = 0;
    return 1;
}

int PbW2_SoftResetEnabled(void) {
    return PbW2_ConfigGetBool("soft_reset", true) ? 1 : 0;
}
