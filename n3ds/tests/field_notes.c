/* SPDX-License-Identifier: GPL-3.0-or-later */
/* cc -O2 -In3ds/source n3ds/tests/field_notes.c -o field_notes */
#include "field_notes.h"
#include <assert.h>

int main(void) {
    FieldNotes notes = {0};
    assert(FieldNotes_Step(&notes, 0, 1) == 0);
    FieldNoteHabitat *h = &notes.habitats[2];
    FieldNotes_Add(h, 0, 0, 9, 10, 20);
    FieldNotes_Add(h, 650, 0, 8, 12, 20);
    FieldNotes_Add(h, 1, 0, 15, 7, 10);
    FieldNotes_Add(h, 1, 32, 7, 15, 10);
    assert(!h->count);
    FieldNotes_Add(h, 25, 0, 9, 10, 20);
    FieldNotes_Add(h, 25, 0, 7, 12, 10);
    FieldNotes_Add(h, 25, 1, 8, 9, 5);
    FieldNotes_Add(h, 25, 31, 10, 10, 5);
    assert(h->count == 3 && h->slots[0].percent == 30);
    assert(h->slots[0].low == 7 && h->slots[0].high == 12);
    assert(h->slots[1].form == 1 && h->slots[2].form == 31);
    assert(FieldNotes_Step(&notes, 2, 1) == 2);
    FieldNotes_Add(&notes.habitats[6], 649, 0, 100, 100, 100);
    assert(FieldNotes_Step(&notes, 2, 1) == 6);
    assert(FieldNotes_Step(&notes, 6, 1) == 2);
    assert(FieldNotes_Step(&notes, 2, -1) == 6);
    for (int i = 1; i < 20; ++i) FieldNotes_Add(h, i, 0, 1, 2, 1);
    assert(h->count == FIELD_SLOTS);
    assert(notes.habitats[3].count == 0);
    return 0;
}
