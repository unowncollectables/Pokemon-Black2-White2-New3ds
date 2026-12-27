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
    unsigned order[FIELD_SLOTS];
    assert(FieldNotes_List(h, 0, order) == FIELD_SLOTS && order[0] == 0);
    h->slots[0].caught = 1;
    assert(FieldNotes_List(h, 1, order) == FIELD_SLOTS - 1 && order[0] == 1);
    for (unsigned i = 0; i < FIELD_SLOTS; ++i) h->slots[i].caught = 1;
    assert(!FieldNotes_List(h, 1, order));
    FieldNotes_Visit(&notes.trail, 439, 100, 700);
    FieldNotes_Visit(&notes.trail, 439, 101, 700);
    assert(notes.trail.count == 1 && notes.trail.visits[0].x == 100);
    FieldNotes_Visit(&notes.trail, 446, 155, 647);
    FieldNotes_Visit(&notes.trail, 444, 155, 639);
    FieldNotes_Visit(&notes.trail, 446, 155, 640);
    assert(notes.trail.count == 4 && notes.trail.visits[1].zone == 444);
    for (unsigned n = 0; n < 32; ++n) FieldNotes_Visit(&notes.trail, n, -5, -7);
    assert(notes.trail.count == NOTE_TRAIL && notes.trail.visits[NOTE_TRAIL - 1].zone == 20);
    assert(FieldNotes_Cycle(0, -1, NOTES_TABS) == NOTES_PARTNER);
    assert(!FieldNotes_Cycle(NOTES_PARTNER, 1, NOTES_TABS));
    assert(!FieldNotes_Cycle(0, -1, 0));
    assert(!FieldNotes_Cycle(0, 1, 1));
    FieldNotes_Track(&notes.path, 1, 100, 10);
    FieldNotes_Track(&notes.path, 1, 100, 10);
    assert(notes.path.count == 1);
    for (int x = 101; x < 250; ++x) FieldNotes_Track(&notes.path, 1, x, 10);
    assert(notes.path.count == NOTE_POINTS && notes.path.tiles[notes.path.next].x == 154);
    FieldNotes_Track(&notes.path, 2, 249, 10);
    assert(notes.path.count == 1 && notes.path.next == 1);
    FieldNotes_Track(&notes.path, 2, 245, 10);
    assert(notes.path.count == 1 && notes.path.tiles[0].x == 245);
    FieldWalker walker = {2, 100, 0};
    FieldNotes_CheckWalker(&walker, 0, 101, 0);
    FieldNotes_CheckWalker(&walker, 1, 100, 1);
    assert(walker.slot == 2);
    FieldNotes_CheckWalker(&walker, 1, 101, 1);
    assert(!walker.slot);
    walker.slot = 2;
    FieldNotes_CheckWalker(&walker, 1, 100, 0);
    assert(!walker.slot);
    FieldRequest r = {7, NOTE_WALK, 1, 44, 100, 519};
    FieldNoteMon m = {.slot=1, .species=519, .pid=100, .hp=1};
    assert(FieldNotes_Matches(&r, &m, 44));
    assert(!FieldNotes_Matches(&r, &m, 45));
    m.pid++;
    assert(!FieldNotes_Matches(&r, &m, 44));
    m.pid--; m.egg = 1;
    assert(!FieldNotes_Matches(&r, &m, 44));
    m.egg = 0; m.hp = 0;
    assert(!FieldNotes_Matches(&r, &m, 44));
    assert(FieldNotes_Cycle(0, -1, 24) == 23 && !FieldNotes_Cycle(7, 1, 8));
    for (unsigned mode = 0; mode < PC_MODES; ++mode)
        assert(FieldNotes_CanLaunchPC(mode, PC_READY, 1, 446, 1, 446));
    assert(!FieldNotes_CanLaunchPC(PC_MODES, PC_READY, 1, 446, 1, 446));
    assert(!FieldNotes_CanLaunchPC(PC_MOVE, PC_OFF, 1, 446, 1, 446));
    assert(!FieldNotes_CanLaunchPC(PC_MOVE, PC_BLOCKED, 1, 446, 1, 446));
    assert(!FieldNotes_CanLaunchPC(PC_MOVE, PC_READY, 1, 446, 2, 446));
    assert(!FieldNotes_CanLaunchPC(PC_MOVE, PC_READY, 1, 446, 1, 444));
    return 0;
}
