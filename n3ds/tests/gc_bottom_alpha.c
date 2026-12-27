/* SPDX-License-Identifier: GPL-3.0-or-later */
/* cc -O2 -In3ds/nitro n3ds/tests/gc_bottom_alpha.c -o check_bottom */
#include "gc_bottom_alpha.h"

static unsigned channel(unsigned a, unsigned b, unsigned eva, unsigned evb) {
    unsigned result = (a * eva + b * evb) / 16;
    return result > 31 ? 31 : result;
}

int main(void) {
    for (unsigned a = 0; a < 32; ++a)
        for (unsigned b = 0; b < 32; ++b)
            for (unsigned eva = 0; eva <= 16; ++eva)
                for (unsigned evb = 0; evb <= 16; ++evb) {
                    uint16_t front = (uint16_t)((a << 11) | ((31 - b) << 6) | (b << 1));
                    uint16_t under = (uint16_t)((b << 11) | (a << 6) | ((31 - a) << 1) | 1);
                    uint16_t expected = (uint16_t)((channel(a, b, eva, evb) << 11) |
                        (channel(31 - b, a, eva, evb) << 6) | (channel(b, 31 - a, eva, evb) << 1) | 1);
                    if (PbW2_BottomBlend(front, under, eva, evb) != expected) return 1;
                    if (PbW2_BottomBlend((uint16_t)(front | 1), under, eva, evb) != (front | 1)) return 2;
                    if (PbW2_BottomBlend(front, (uint16_t)(under & ~1u), eva, evb) != front) return 3;
                }
    return 0;
}
