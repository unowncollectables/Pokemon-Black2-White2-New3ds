/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../source/notes_panel.h"
#include <assert.h>

int main(void) {
    unsigned hits[12] = {0};
    for (unsigned y = 0; y < 240; ++y) {
        for (unsigned x = 0; x < 320; ++x) {
            int hit = NotesPanel_Hit(x, y);
            assert(hit >= -1 && hit <= PANEL_CLOSE);
            if (hit < 0) continue;
            unsigned left = 6 + 78 * (hit % 4), top = 32 + 62 * (hit / 4);
            assert(x >= left && x < left + 74 && y >= top && y < top + 58);
            ++hits[hit];
        }
    }
    for (unsigned i = 0; i < 12; ++i) assert(hits[i] == 74 * 58);
    assert(NotesPanel_Hit(319, 239) == -1 && NotesPanel_Hit(320, 40) == -1);
    assert(NotesPanel_Hit(43, 61) == NOTES_PARTY);
    assert(NotesPanel_Hit(121, 185) == NOTES_BOX);
    assert(NotesPanel_Hit(199, 185) == NOTES_PARTNER);
    assert(NotesPanel_Hit(277, 185) == PANEL_CLOSE);
    return 0;
}
