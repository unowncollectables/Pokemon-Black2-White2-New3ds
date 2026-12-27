/* SPDX-License-Identifier: GPL-3.0-or-later */
/* cc -O2 -In3ds/source n3ds/tests/hunt_record.c -o check_hunt */
#include "hunt_record.h"
#include <assert.h>

int main(void) {
    static HuntRec records[HUNT_SPECIES];
    HuntRec r;
    assert(hunt_step(records, 0, 1) == 0);
    assert(hunt_parse("25,111,22,33,4,55,12345,66\n", &r) == 25);
    assert(r.enc == 111 && r.streak == 22 && r.resets == 33 && r.shinies == 4);
    assert(r.secs == 3300 && r.start == 12345 && r.lastShinyAt == 66);
    records[25] = r;
    assert(hunt_step(records, 25, 1) == 25);
    assert(hunt_parse("649,Example,17,3,1,2,5,10,7\r\n", &r) == 649);
    assert(r.enc == 17 && r.streak == 3 && r.resets == 1 && r.shinies == 2);
    assert(r.secs == 300 && r.start == 10 && r.lastShinyAt == 7);
    records[649] = r;
    assert(hunt_step(records, 25, -1) == 649);
    assert(hunt_step(records, 649, 1) == 25);
    assert(hunt_parse("1,7,2,1,3", &r) == 1 && r.enc == 7 && r.secs == 0);
    assert(!hunt_parse("0,1,1,1,1", &r));
    assert(!hunt_parse("650,1,1,1,1", &r));
    assert(!hunt_parse("1,2,3", &r));
    assert(!hunt_parse("1,2,3,4,5,2147483647", &r));
    assert(!hunt_parse("1,2,3,4,5,+5", &r));
    assert(!hunt_parse("1,2,3,4,5,6,7,8,9", &r));
    return 0;
}
