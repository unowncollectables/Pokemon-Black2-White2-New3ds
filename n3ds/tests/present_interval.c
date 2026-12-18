/* SPDX-License-Identifier: GPL-3.0-or-later */
/* cc -O2 -In3ds/source n3ds/tests/present_interval.c -o present_interval */
#include "present_interval.h"
#include <assert.h>

int main(void) {
    PresentPicture last = {0};
    assert(PresentPicture_Changed(&last, true, 0));
    for (unsigned i = 0; i < 60; ++i) assert(!PresentPicture_Changed(&last, true, 0));
    assert(PresentPicture_Changed(&last, true, 1));
    assert(PresentPicture_Changed(&last, false, 1));
    assert(!PresentPicture_Changed(&last, false, 1));
    assert(PresentPicture_Changed(&last, false, UINT64_C(0x100000001)));
    assert(PresentPicture_Changed(&last, true, UINT32_MAX));
    assert(PresentPicture_Changed(&last, true, 0));
    PresentInterval w = {0};
    PresentIntervalStats stats;
    assert(!PresentInterval_Note(&w, 0, true, 60000, &stats));
    for (unsigned i = 1; i <= 90; ++i) {
        bool ready = PresentInterval_Note(&w, i * 1000, (i & 1) == 0, 60000, &stats);
        assert(ready == (i % 30 == 0));
        if (ready) assert(stats.fps == 30 && stats.worstGapMs10 == 166 && !stats.slow);
    }
    /* 100 ms pause right across the reporting boundary. */
    assert(!PresentInterval_Note(&w, 96000, true, 60000, &stats));
    for (unsigned i = 1; i <= 24; ++i)
        assert(PresentInterval_Note(&w, 96000 + i * 1000, true, 60000, &stats) == (i == 24));
    assert(stats.fps == 50 && stats.slow == 1 && stats.worstGapMs10 == 1000);
    for (unsigned i = 1; i <= 10; ++i)
        assert(PresentInterval_Note(&w, 120000 + i * 3000, false, 60000, &stats) == (i == 10));
    assert(stats.fps == 0 && !stats.slow && stats.worstGapMs10 == 500);
    return 0;
}
