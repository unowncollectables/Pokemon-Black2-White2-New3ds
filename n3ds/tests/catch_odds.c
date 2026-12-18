/* SPDX-License-Identifier: GPL-3.0-or-later */
/* cc -O2 -In3ds/source n3ds/tests/catch_odds.c -o check_odds */
#include "catch_odds.h"
#include <assert.h>

int main(void) {
    assert(PbW2_CatchTenths(0, 0) == 0);
    assert(PbW2_CatchTenths(65536, 0) == 1000);
    assert(PbW2_CatchTenths(65535, 106) == 999);
    assert(PbW2_CatchTenths(32768, 0) == 125);
    assert(PbW2_CatchTenths(32768, 64) == 219);
    assert(PbW2_CatchTenths(32768, 256) == 500);
    for (unsigned critical = 0; critical <= 106; ++critical) {
        unsigned previous = 0;
        for (unsigned shake = 0; shake < 65536; shake += 31) {
            double p = shake / 65536.0;
            double c = critical / 256.0;
            unsigned expected = (unsigned)(1000 * (p * c + p * p * p * (1 - c)) + 0.5);
            unsigned actual = PbW2_CatchTenths(shake, critical);
            assert(actual == (expected > 999 ? 999 : expected));
            assert(actual >= previous && actual < 1000);
            previous = actual;
        }
    }
    return 0;
}
