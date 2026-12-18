/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <stdint.h>

/* The readbacks are RGB5A1. Under bit 0 means second target, front
 * bit 0 means keep. The DS truncates the *sum* and saturates at 31.
 * Leave ten bits per channel for a maximum numerator of 992. */
static inline uint32_t PbW2_BottomChannels(uint16_t p) {
    return ((uint32_t)(p & 0xf800) << 9) | ((p & 0x07c0) << 4) | ((p >> 1) & 31);
}

static inline uint16_t PbW2_BottomBlend(uint16_t front, uint16_t under, unsigned eva, unsigned evb) {
    if ((front & 1) || !(under & 1)) return front;
    uint32_t mix = (PbW2_BottomChannels(front) * eva + PbW2_BottomChannels(under) * evb) >> 4;
    unsigned r = (mix >> 20) & 63, g = (mix >> 10) & 63, b = mix & 63;
    if (r > 31) r = 31;
    if (g > 31) g = 31;
    if (b > 31) b = 31;
    return (uint16_t)((r << 11) | (g << 6) | (b << 1) | 1);
}
