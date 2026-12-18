/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdbool.h>

static inline bool NativeWide_UsesUnit(int mode, bool wide, bool field) {
    return wide && (mode == 2 || (mode == 1 && field));
}

static inline unsigned NativeWide_Row(bool unit, unsigned y) {
    if (!unit) return (8 * y + 4) / 10;
    return y < 24 ? 0 : y >= 216 ? 191 : y - 24;
}

static inline unsigned NativeWide_Column(bool unit, unsigned x) {
    unsigned left = unit ? 72 : 40;
    if (x < left) return 0;
    if (x >= 400 - left) return 255;
    return unit ? x - left : (8 * (x - left) + 4) / 10;
}

/* Conjugate the halfway transform by diag(4/5,4/5,1,1) to match
 * the final clip-space scale without changing depth or W. */
static inline void NativeWide_MidMatrix(float m[16]) {
    for (int i = 0; i < 2; ++i) {
        m[i * 4 + 2] *= 0.8f;
        m[i * 4 + 3] *= 0.8f;
        m[8 + i] *= 1.25f;
        m[12 + i] *= 1.25f;
    }
}
