/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t generation;
    uint16_t zone;
    bool known, approaching;
} FieldTransition;

/* Detect streaming boundaries independently of full field reloads. */
static inline bool FieldTransition_Update(FieldTransition *state, uint16_t zone,
                                           uint32_t generation, bool approaching) {
    bool changed = !state->known || state->zone != zone || state->generation != generation ||
                   state->approaching != approaching;
    *state = (FieldTransition){generation, zone, true, approaching};
    return changed;
}
