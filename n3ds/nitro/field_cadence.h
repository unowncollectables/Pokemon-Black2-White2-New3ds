/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdbool.h>

/* One extra pose per moving field image. Accept a stable mix of two
 * and three refresh intervals, never a pause or an isolated late frame.
 * The ordinary two-refresh path remains independent. */
typedef struct {
    unsigned count, late;
} FieldCadence;

static inline bool FieldCadence_Admit(FieldCadence *c, bool eligible, float ms) {
    if (!eligible || !(ms >= 28.f && ms <= 54.f)) {
        *c = (FieldCadence){0};
        return false;
    }
    if (c->count < 6) ++c->count;
    c->late = ((c->late << 1) | (ms > 36.f)) & 63u;
    return c->count == 6 && (c->late & (c->late - 1)) != 0;
}
