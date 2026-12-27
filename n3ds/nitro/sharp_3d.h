/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum { SHARP_OFF, SHARP_BOTH, SHARP_FAST, SHARP_AUTO, SHARP_CRISP };

static inline bool Sharp_Crisp(unsigned mode, bool wide, bool stereo, bool capture, bool gpu) {
    return mode == SHARP_CRISP && !wide && !stereo && !capture && gpu;
}
typedef struct {
    unsigned samples, late, steady;
    bool resting;
} SharpCadence;

/* Ignore pauses and changes of scene. Back off on repeated misses,
 * resume after a short run of healthy source frames. */
static inline void Sharp_Tick(SharpCadence *c, unsigned ms) {
    if (ms < 12 || ms > 90) {
        c->samples = c->late = c->steady = 0;
        return;
    }
    if (c->resting) {
        c->steady = ms <= 36 ? c->steady + 1 : 0;
        if (c->steady >= 12) *c = (SharpCadence){0};
    } else {
        c->late += ms > 39;
        if (++c->samples == 12) {
            c->resting = c->late >= 4;
            c->samples = c->late = 0;
        }
    }
}

/* Bits 0/1 select left/right. A mono frame only uses bit 0. */
static inline unsigned Sharp_Eyes(unsigned mode, bool stereo, bool nativeField,
                                  bool capture, bool fog, bool halfway, bool resting) {
    if (!mode || mode > SHARP_AUTO || nativeField || capture || fog || halfway) return 0;
    if (mode == SHARP_BOTH) return stereo ? 3 : 1;
    return stereo && !(mode == SHARP_AUTO && resting) ? 1 : 0;
}
