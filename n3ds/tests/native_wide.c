/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../nitro/native_wide.h"
#include <assert.h>

int main(void) {
    for (int mode = 0; mode <= 3; ++mode) {
        for (unsigned field = 0; field < 2; ++field) {
            assert(!NativeWide_UsesUnit(mode, false, field));
            assert(NativeWide_UsesUnit(mode, true, field) == (mode == 2 || (mode == 1 && field)));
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
    return 0;
}
