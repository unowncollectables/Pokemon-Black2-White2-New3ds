/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../nitro/native_wide.h"
#include <assert.h>

int main(void) {
    for (int mode = 0; mode <= 3; ++mode) {
        assert(!NativeWide_UsesUnit(mode, true, false, true));
        assert(!NativeWide_UsesUnit(mode, false, false, true));
        for (unsigned field = 0; field < 2; ++field) {
            assert(!NativeWide_UsesUnit(mode, false, field, false));
            assert(NativeWide_UsesUnit(mode, true, field, false) == (mode == 2 || (mode == 1 && field)));
        }
    }
    /* Check every LCD position against both the original scaled mapping
     * and the centred DS region, including window masks at all edges. */
    for (unsigned y = 0; y < 240; ++y) {
        assert(NativeWide_Row(false, y) == (2*y + 1)*192/480);
        assert(NativeWide_Row(true, y) == (y < 24 ? 0 : y >= 216 ? 191 : y - 24));
    }
    for (unsigned x = 0; x < 400; ++x) {
        unsigned scaled = x < 40 ? 0 : x >= 360 ? 255 : (2*(x-40) + 1)*256/640;
        assert(NativeWide_Column(false, x) == scaled);
        assert(NativeWide_Column(true, x) == (x < 72 ? 0 : x >= 328 ? 255 : x - 72));
    }
    assert(NativeWide_Distance(2) == 1.f && NativeWide_Distance(5) == 1.f);
    for (unsigned step = 0; step < 5; ++step) {
        float d = NativeWide_Distance(step);
        if (step) assert(d > NativeWide_Distance(step - 1));
        float m[16] = {1,0,0,5, 0,1,0,2, 0,0,1,0, 1,0,0,1};
        NativeWide_ProjectMid(m, .8f / d);
        float error = m[3] * d - 4.f;
        assert(error < .0001f && error > -.0001f);
        error = m[12] * .8f - d;
        assert(m[0] == 1 && m[15] == 1 && error < .0001f && error > -.0001f);
    }
    for (int sd = 0; sd < 17; ++sd) {
        assert(NativeWide_BackShift(0, sd, 3) == 0);
        assert(NativeWide_BackShift(3, sd, 3) == sd * 2);
        assert(NativeWide_BackShift(3, sd, 2) == sd * 3 / 2);
        assert(NativeWide_BackShift(1, sd, 3) == (sd+1)/2);
        assert(NativeWide_BackShift(4, sd, 2) == (sd+2)/4);
        assert(NativeWide_BackShift(2, sd, 1) == 0);
    }
    return 0;
}
