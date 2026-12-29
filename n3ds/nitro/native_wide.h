/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdbool.h>

/* A battle uses the original wide camera. Its geometry ends at 320x192,
 * so a second 0.8 projection would letterbox it on all four sides.
 * Use the full 400x240 target, including the matching HUD and masks. */
static inline bool NativeWide_UsesUnit(int mode, bool wide, bool field, bool battle) {
    return wide && !battle && (mode == 2 || (mode == 1 && field));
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

/* SoulSilver distance steps, applied as a field-of-view adjustment.
 * Store indices 0..4. Index 2 is the original projection. */
static inline float NativeWide_Distance(unsigned index) {
    static const float distance[] = {0.86f, 0.93f, 1.f, 1.08f, 1.16f};
    return index < 5 ? distance[index] : 1.f;
}

/* Keep pre-existing IDs 0-2. STRONG and unlocked GENTLE are 3 and 4. */
static inline int NativeWide_BackShift(int mode, int sd, unsigned priority) {
    if (!mode || priority < 2) return 0;
    if (mode == 3) return priority == 3 ? 2 * sd : (3 * sd) / 2;
    return priority == 3 ? (sd + 1) / 2 : (sd + 2) / 4;
}

/* Conjugate the halfway transform by diag(scale,scale,1,1) to match
 * the final clip-space scale without changing depth or W. */
static inline void NativeWide_ProjectMid(float m[16], float scale) {
    float inv = 1.f / scale;
    for (int i = 0; i < 2; ++i) {
        m[i * 4 + 2] *= scale;
        m[i * 4 + 3] *= scale;
        m[8 + i] *= inv;
        m[12 + i] *= inv;
    }
}

static inline void NativeWide_MidMatrix(float m[16]) {
    NativeWide_ProjectMid(m, 0.8f);
}
