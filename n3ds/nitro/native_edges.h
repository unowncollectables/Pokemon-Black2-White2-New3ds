/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdint.h>

/* Continue clean rails and repeating eight-pixel background tiles.
 * Require three identical tiles for a pattern. Text and isolated
 * sprites should end at the DS boundary. dst is a rotated LCD. */
static inline unsigned NativeEdge_Period(const uint16_t *src, int step) {
    unsigned i;
    for (i = 1; i < 8 && src[(int)i * step] == *src; ++i) {}
    if (i == 8) return 1;
    for (i = 8; i < 24; ++i)
        if (src[(int)i * step] != src[(int)(i - 8) * step]) return 0;
    return 8;
}

static inline void NativeEdge_Fill(uint16_t *dst, int lcd, const uint16_t *src, int width) {
    int x0 = (lcd - width) / 2;
    for (int side = 0; side < 2; ++side) {
        int step = side ? -1 : 1;
        for (int y = 0; x0 && y < 192; ++y) {
            const uint16_t *row = src + y * width + (side ? width - 1 : 0);
            int period = NativeEdge_Period(row, step);
            if (!period) continue;
            uint16_t *base = dst + (side ? lcd - x0 : x0 - 1) * 240 + 215 - y;
            for (int i = 0; i < x0; ++i)
                base[-i * step * 240] = row[((-1 - i) & (period - 1)) * step];
        }
    }
    /* Sample the finished side rails too. Never paint inside the
     * original rectangle or change a single hit target. */
    for (int x = 0; x < lcd; ++x) {
        uint16_t *col = dst + x * 240;
        for (int side = 0; side < 2; ++side) {
            int step = side ? 1 : -1;
            uint16_t *edge = col + (side ? 24 : 215);
            int period = NativeEdge_Period(edge, step);
            if (!period) continue;
            for (int i = 1; i <= 24; ++i)
                edge[-i * step] = edge[(-i & (period - 1)) * step];
        }
    }
}
