/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdint.h>

enum { FIELD_SUPPLIES = 18, FIELD_HABITATS = 7, FIELD_SLOTS = 12 };
typedef struct {
    char name[11];
    uint16_t hp, maxHp;
    uint8_t level, egg, friendship;
} FieldNoteMon;

typedef struct {
    uint16_t species;
    uint8_t form, low, high, percent;
} FieldNoteSlot;

typedef struct {
    unsigned count;
    FieldNoteSlot slots[FIELD_SLOTS];
} FieldNoteHabitat;

typedef struct {
    unsigned zone, season, partyCount, daycareCount;
    int eggReady, hasDaycare, hasBag;
    FieldNoteMon party[6];
    uint16_t items[FIELD_SUPPLIES];
    FieldNoteHabitat habitats[FIELD_HABITATS];
} FieldNotes;

/* Merge repeat slots of one form within a habitat. These are the
 * loaded base tables, before abilities, swarms, Repels and special rolls. */
static inline void FieldNotes_Add(FieldNoteHabitat *habitat, unsigned species, unsigned form,
                                  unsigned low, unsigned high, unsigned percent) {
    if (!percent || percent > 100 || !species || species > 649 || !low || low > high || high > 100 || form > 31) return;
    for (unsigned i = 0; i < habitat->count; ++i) {
        FieldNoteSlot *slot = &habitat->slots[i];
        if (slot->species == species && slot->form == form) {
            unsigned total = slot->percent + percent;
            slot->percent = total <= 100 ? total : 100;
            if (low < slot->low) slot->low = low;
            if (high > slot->high) slot->high = high;
            return;
        }
    }
    if (habitat->count < FIELD_SLOTS)
        habitat->slots[habitat->count++] = (FieldNoteSlot){species, form, low, high, percent};
}

static inline unsigned FieldNotes_Step(const FieldNotes *notes, unsigned start, int direction) {
    for (unsigned n = 0; n < FIELD_HABITATS; ++n) {
        start = (start + (direction < 0 ? FIELD_HABITATS - 1 : 1)) % FIELD_HABITATS;
        if (notes->habitats[start].count) return start;
    }
    return 0;
}

/* Only the game thread reads field data. The LCD receives a copy. */
enum { FIELD_NOTES_CLOSED, FIELD_NOTES_REQUEST, FIELD_NOTES_SHOW };
unsigned PbW2_FieldNotesState(void);
const uint8_t *PbW2_FieldSlotOdds(unsigned habitat);
void PbW2_FieldNotesClose(void);
void PbW2_FieldNotesPublish(const FieldNotes *notes);
