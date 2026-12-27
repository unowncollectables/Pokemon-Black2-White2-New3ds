/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <stdbool.h>

/* Audio thread only. One block is a driver tick (about 5.2 ms).
 * Changing the target never discards queued samples or changes rate. */
typedef struct {
    unsigned extra, lastPressure;
} MixLead;

static inline unsigned MixLead_Target(MixLead *state, unsigned base, unsigned limit,
                                      unsigned queued, unsigned ticks, bool started, bool adaptive) {
    if (!adaptive || !started || base >= limit) {
        state->extra = 0;
        state->lastPressure = ticks;
        return base;
    }
    unsigned cap = limit - base;
    if (cap > 6) cap = 6;
    if (state->extra > cap) state->extra = cap;
    if (!queued || (queued == 1 && base + state->extra >= 4)) {
        state->extra += queued ? 1 : 2;
        if (state->extra > cap) state->extra = cap;
        state->lastPressure = ticks;
    } else if (state->extra && ticks - state->lastPressure >= 1920) {
        /* After about ten seconds of clean output, let one block drain. */
        --state->extra;
        state->lastPressure = ticks;
    }
    return base + state->extra;
}
