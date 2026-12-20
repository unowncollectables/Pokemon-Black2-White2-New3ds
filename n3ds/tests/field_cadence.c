/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../nitro/field_cadence.h"
#include <assert.h>

int main(void) {
    FieldCadence c = {0};
    for (int i = 0; i < 160; ++i)
        assert(FieldCadence_Admit(&c, true, 49.f + i%3) == (i >= 5));
    assert(!FieldCadence_Admit(&c, false, 50.f));
    for (int i = 0; i < 50; ++i)
        assert(!FieldCadence_Admit(&c, true, i % 10 ? 33.3f : 50.f));
    for (int i = 0; i < 16; ++i) {
        assert(!FieldCadence_Admit(&c,true, 54.1f));
        for (int j = 0; j < 5; ++j) assert(!FieldCadence_Admit(&c,true, 50.f));
        assert(!FieldCadence_Admit(&c,true, 16.7f));
    }
    for (int i = 0; i < 120; ++i)
        assert(FieldCadence_Admit(&c, true, i % 2 ? 33.f : 50.f) == (i >= 5));
    assert(!FieldCadence_Admit(&c,true, 330.f));
    for (int i = 0; i < 6; ++i) assert(FieldCadence_Admit(&c,true,50.f) == (i == 5));
    assert(!FieldCadence_Admit(&c,true,56.f));
    assert(FieldCadence_Admit(&c,true,50.f));
    assert(!FieldCadence_Admit(&c,true,57.f));
    for (int i = 0; i < 6; ++i) assert(FieldCadence_Admit(&c,true,50.f) == (i == 5));
    assert(!FieldCadence_Admit(&c,true,60.1f));
    assert(!FieldCadence_Admit(&c,true,50.f));
    return 0;
}
