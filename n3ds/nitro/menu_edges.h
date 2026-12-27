/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "wide_layout.h"

/* Only extend complete, flat eight-column margins. Reject a whole
 * side if even one row has detail. Preserve the 256-wide centre and
 * use black on any rejected side, like the centred presenter. */
static inline bool PbW2_MenuEdges(const uint16_t *src, uint16_t *dst) {
    bool left = true, right = true;
    for (unsigned y = 0; y < WL_HEIGHT; ++y) {
        const uint16_t *row = src + y * WL_DS_WIDTH;
        for (unsigned x = 1; x < 8; ++x) {
            left &= row[x] == row[0];
            right &= row[WL_DS_WIDTH - 1 - x] == row[WL_DS_WIDTH - 1];
        }
        if (!left && !right) return false;
    }
    for (unsigned y = 0; y < WL_HEIGHT; ++y) {
        const uint16_t *row = src + y * WL_DS_WIDTH;
        uint16_t *out = dst + y * WL_WIDE_WIDTH;
        for (unsigned x = 0; x < WL_LEFT; ++x) {
            out[x] = left ? row[0] : 0;
            out[WL_LEFT + WL_DS_WIDTH + x] = right ? row[WL_DS_WIDTH - 1] : 0;
        }
        for (unsigned x = 0; x < WL_DS_WIDTH; ++x) out[WL_LEFT + x] = row[x];
    }
    return true;
}
