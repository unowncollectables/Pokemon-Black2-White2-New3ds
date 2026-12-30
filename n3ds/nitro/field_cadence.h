/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdbool.h>

/* One extra pose per moving field or battle image. Accept a stable mix of two
 * and three refresh intervals, never a pause or an isolated late frame.
 * The ordinary two-refresh path remains independent. */
typedef struct {
    unsigned count, late, jitter;
} FieldCadence;

static inline bool FieldCadence_Admit(FieldCadence *c, bool eligible, float ms) {
    /* Once locked, tolerate an isolated overrun of a three-refresh
     * frame. Skip its midpoint, but don't also lose five good frames.
     * A second overrun in six intervals or a real stall resets us. */
    if (eligible && c->count == 6 && (c->late & (c->late - 1)) && !c->jitter && ms > 54.f && ms <= 60.f) {
        c->jitter = 1;
        return false;
    }
    if (!eligible || !(ms >= 28.f && ms <= 54.f)) {
        *c = (FieldCadence){0};
        return false;
    }
    c->jitter = (c->jitter << 1) & 63u;
    if (c->count < 6) ++c->count;
    c->late = ((c->late << 1) | (ms > 36.f)) & 63u;
    return c->count == 6 && (c->late & (c->late - 1)) != 0;
}

/* Read after Admit. Check only the low bits: a skipped overrun sets
 * jitter without shifting late, then ages out on subsequent updates. */
static inline bool FieldCadence_Timely(const FieldCadence *c) {
    return c->count == 6 && !((c->jitter | c->late) & 1u);
}
