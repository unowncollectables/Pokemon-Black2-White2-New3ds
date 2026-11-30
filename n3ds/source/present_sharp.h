/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Sharp (nearest) game-picture upscale into a rotated 3DS
 * framebuffer, cache-blocked (grok/present-tiled-scaler).
 *
 * Output is bit-identical to the per-column loop it replaces in
 * present.c's draw_scaled (the test in n3ds/tests/present_sharp.c
 * checks every width/height/source combination the presenter uses):
 * out[col x, row y] = src[nearestRow[y] + nearestX[x]].
 *
 * Why it is faster: the framebuffer is column-major (one LCD column
 * of 240 pixels is contiguous), the source is row-major, so the old
 * loop read the source with a stride of a whole row per pixel — every
 * read a fresh cache line, ~96k of them per eye. Here a tile of
 * PRESENT_SHARP_TILE output columns is filled row by row: the tile's
 * source pixels for one row sit in one or two cache lines, and the
 * tile's output columns are a handful of sequential write streams.
 * Output columns that repeat the previous column's source column
 * (one in five at 320->400 and 256->320) are memcpy'd from it
 * instead of being resampled. Header-only so the host test compiles
 * the exact production code. */
#ifndef PBW2_PRESENT_SHARP_H
#define PBW2_PRESENT_SHARP_H

#include <stdint.h>
#include <string.h>

#define PRESENT_SHARP_TILE 16u

static inline void present_draw_sharp(uint16_t *fb, unsigned stride, unsigned rectX, unsigned rectY,
                                      unsigned width, unsigned height, const uint16_t *src,
                                      const uint16_t *nearestX, const unsigned *nearestRow) {
    for (unsigned x0 = 0; x0 < width; x0 += PRESENT_SHARP_TILE) {
        unsigned n = width - x0 < PRESENT_SHARP_TILE ? width - x0 : PRESENT_SHARP_TILE;
        uint16_t *out[PRESENT_SHARP_TILE];
        unsigned col[PRESENT_SHARP_TILE];
        unsigned uniq = 0;
        uint32_t dupMask = 0;
        for (unsigned c = 0; c < n; ++c) {
            unsigned x = x0 + c;
            uint16_t *o = fb + (rectX + x) * stride + stride - 1 - rectY;
            if (x && nearestX[x] == nearestX[x - 1]) {
                dupMask |= 1u << c;
                continue;
            }
            out[uniq] = o;
            col[uniq] = nearestX[x];
            ++uniq;
        }
        for (unsigned y = 0; y < height; ++y) {
            const uint16_t *row = src + nearestRow[y];
            for (unsigned u = 0; u < uniq; ++u) out[u][-(int)y] = row[col[u]];
        }
        /* Duplicates copy the column to their left, in order, so a
         * duplicate whose left neighbour is itself a duplicate (or sits
         * in the previous tile) always copies a finished column. */
        for (unsigned c = 0; dupMask && c < n; ++c) {
            if (!(dupMask & (1u << c))) continue;
            unsigned x = x0 + c;
            uint16_t *o = fb + (rectX + x) * stride + stride - 1 - rectY;
            memcpy(o - (height - 1), o - stride - (height - 1), height * sizeof *o);
        }
    }
}

#endif
