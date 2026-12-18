/* SPDX-License-Identifier: GPL-3.0-or-later */
/* cc -O2 -In3ds/source n3ds/tests/mix_lead.c -o mix_lead */
#include "mix_lead.h"
#include <assert.h>
#include <limits.h>

int main(void) {
    MixLead s = {0};
    assert(MixLead_Target(&s, 6, 22, 0, 0, false, true) == 6);
    assert(MixLead_Target(&s, 6, 22, 1, 10, true, true) == 7);
    assert(MixLead_Target(&s, 6, 22, 0, 20, true, true) == 9);
    assert(MixLead_Target(&s, 6, 22, 0, 30, true, true) == 11);
    assert(MixLead_Target(&s, 6, 22, 0, 40, true, true) == 12);
    assert(MixLead_Target(&s, 6, 22, 6, 1959, true, true) == 12);
    assert(MixLead_Target(&s, 6, 22, 6, 1960, true, true) == 11);
    assert(MixLead_Target(&s, 6, 22, 0, 1961, true, false) == 6);
    assert(MixLead_Target(&s, 2, 22, 1, 1990, true, true) == 2);
    assert(MixLead_Target(&s, 21, 22, 0, UINT_MAX - 9, true, true) == 22);
    assert(MixLead_Target(&s, 21, 22, 4, 1910, true, true) == 21);
    for (unsigned base = 2; base <= 22; ++base) {
        for (unsigned tick = 0; tick < 5000; ++tick) {
            unsigned target = MixLead_Target(&s, base, 22, tick % 9, tick, true, true);
            assert(target >= base && target <= base + 6 && target <= 22);
            assert(MixLead_Target(&s, base, 22, 0, tick, true, false) == base);
        }
    }
    return 0;
}
