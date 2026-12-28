/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdint.h>

enum { FIELD_SUPPLIES = 18, FIELD_HABITATS = 7, FIELD_SLOTS = 12 };
enum { NOTES_PARTY, NOTES_TRAINING, NOTES_MOVES, NOTES_BAG, NOTES_WILD,
       NOTES_CARE, NOTES_TRAINER, NOTES_TODAY, NOTES_TRAIL, NOTES_BOX, NOTES_PARTNER, NOTES_TABS };
enum { NOTE_POINTS = 96 };
typedef struct {
    unsigned generation, count, next;
    struct { int16_t x, z; } tiles[NOTE_POINTS];
} FieldPath;

static inline void FieldNotes_Track(FieldPath *path, unsigned generation, int x, int z) {
    unsigned last = (path->next + NOTE_POINTS - 1) % NOTE_POINTS;
    int dx = x - path->tiles[last].x, dz = z - path->tiles[last].z;
    if (generation != path->generation || dx < -2 || dx > 2 || dz < -2 || dz > 2) {
        path->generation = generation;
        path->count = path->next = 0;
    }
    if (path->count && !dx && !dz) return;
    path->tiles[path->next].x = x;
    path->tiles[path->next].z = z;
    path->next = (path->next + 1) % NOTE_POINTS;
    if (path->count < NOTE_POINTS) ++path->count;
}

enum { NOTE_POCKETS = 5, NOTE_CAPACITY = 614, NOTE_TRAIL = 12, NOTE_ROWS = 6 };
typedef struct {
    uint16_t zone;
    int16_t x, z;
} FieldVisit;
typedef struct {
    unsigned count;
    FieldVisit visits[NOTE_TRAIL];
} FieldTrail;

static inline void FieldNotes_Visit(FieldTrail *trail, unsigned zone, int x, int z) {
    if (zone >= 65535 || (trail->count && trail->visits[0].zone == zone)) return;
    if (trail->count < NOTE_TRAIL) ++trail->count;
    for (unsigned i = trail->count - 1; i; --i) trail->visits[i] = trail->visits[i - 1];
    trail->visits[0] = (FieldVisit){zone, x, z};
}

static inline unsigned FieldNotes_Cycle(unsigned index, int dir, unsigned count) {
    if (!count) return 0;
    return (index + (dir < 0 ? count - 1 : 1)) % count;
}

typedef struct {
    uint16_t item, quantity;
} FieldItem;

typedef struct {
    uint16_t species, item, moves[4], stats[6];
    uint8_t iv[6], ev[6], pp[4], nature, ability, shiny;
    char name[11];
    uint16_t hp, maxHp;
    uint8_t level, egg, friendship, slot;
    unsigned pid;
} FieldNoteMon;

typedef struct {
    uint16_t species;
    uint8_t form, low, high, percent, caught, seen;
} FieldNoteSlot;

typedef struct {
    unsigned count;
    FieldNoteSlot slots[FIELD_SLOTS];
} FieldNoteHabitat;

enum { NOTE_OPEN, NOTE_BOX, NOTE_WALK, NOTE_CALL, NOTE_PC, NOTE_FLY };
enum { FLY_OFF, FLY_BLOCKED, FLY_READY };
enum { PC_MOVE, PC_ITEMS, PC_DEPOSIT, PC_WITHDRAW, PC_MODES };
enum { PC_OFF, PC_BLOCKED, PC_READY };
static inline int FieldNotes_CanLaunchPC(unsigned mode, unsigned access, unsigned generation, unsigned zone,
                                         unsigned currentGeneration, unsigned currentZone) {
    return mode < PC_MODES && access == PC_READY && generation == currentGeneration && zone == currentZone;
}
enum { NOTE_BOX_SIZE = 30, NOTE_BOX_COUNT = 24 };
typedef struct {
    unsigned ticket, action, index, generation, pid, species;
} FieldRequest;

typedef struct {
    uint16_t species, item, moves[4];
    uint8_t egg, shiny, nature, ability;
} FieldStored;

typedef struct {
    unsigned slot, pid;
    int configured;
} FieldWalker;

/* One-based slot, zero means follow Settings. Never silently transfer a
 * choice to a replacement in the same slot, including the same species. */
static inline void FieldNotes_CheckWalker(FieldWalker *walker, unsigned slot, unsigned pid, int eligible) {
    if (walker->slot == slot + 1 && (!eligible || walker->pid != pid)) walker->slot = 0;
}

static inline int FieldNotes_Matches(const FieldRequest *r, const FieldNoteMon *m, unsigned generation) {
    return r->generation == generation && r->index == m->slot && r->pid == m->pid &&
           r->species == m->species && m->species && m->species <= 649 && !m->egg && m->hp;
}

typedef struct {
    unsigned ticket, generation, walker, pinned, boxCount, boxIndex, occupied;
    int canWalk, callMissed, boxReady;
    FieldStored box[NOTE_BOX_SIZE];
    unsigned zone, season, partyCount, daycareCount;
    int eggReady, hasDaycare, hasBag;
    unsigned cash, badges, hours, minutes, repel, seen, caught;
    int hasDex, hasTrainer, hasTime, hasRepel, x, z;
    unsigned month, day, weekday, hour, minute;
    unsigned swarmZone, swarmSpecies, swarmMin, swarmMax;
    FieldPath path;
    FieldTrail trail;
    struct { unsigned species, steps; } parents[2];
    uint16_t pocket[NOTE_POCKETS + 1];
    FieldItem bag[NOTE_CAPACITY];
    FieldNoteMon party[6];
    uint16_t items[FIELD_SUPPLIES];
    FieldNoteHabitat habitats[FIELD_HABITATS];
    unsigned flyAccess, flyMask, pcAccess;
} FieldNotes;

/* Prefer the highlighted member, then the first eligible party row.
 * The request carries the actual party slot even if a row was skipped. */
static inline const FieldNoteMon *FieldNotes_Flyer(const FieldNotes *notes, unsigned selected) {
    if (notes->flyAccess != FLY_READY || notes->partyCount > 6) return 0;
    const FieldNoteMon *first = 0;
    for (unsigned i = 0; i < notes->partyCount; ++i) {
        const FieldNoteMon *mon = &notes->party[i];
        if (!(notes->flyMask & (1u << i)) || mon->slot >= 6 || !mon->species || mon->species > 649 ||
            mon->egg || !mon->hp) continue;
        if (i == selected) return mon;
        if (!first) first = mon;
    }
    return first;
}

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
        habitat->slots[habitat->count++] = (FieldNoteSlot){species, form, low, high, percent, 0, 0};
}

static inline unsigned FieldNotes_Step(const FieldNotes *notes, unsigned start, int direction) {
    for (unsigned n = 0; n < FIELD_HABITATS; ++n) {
        start = (start + (direction < 0 ? FIELD_HABITATS - 1 : 1)) % FIELD_HABITATS;
        if (notes->habitats[start].count) return start;
    }
    return 0;
}

/* Sort a view of the base encounter slots, preserving form and odds. */
static inline unsigned FieldNotes_List(const FieldNoteHabitat *habitat, int missing, unsigned order[FIELD_SLOTS]) {
    unsigned n = 0;
    for (unsigned i = 0; i < habitat->count; ++i) {
        if (missing && habitat->slots[i].caught) continue;
        unsigned at = n++;
        while (at && habitat->slots[order[at-1]].percent < habitat->slots[i].percent) {
            order[at] = order[at-1];
            --at;
        }
        order[at] = i;
    }
    return n;
}

/* Only the game thread reads field data. The LCD receives a copy. */
enum { FIELD_NOTES_CLOSED, FIELD_NOTES_REQUEST, FIELD_NOTES_SHOW };
unsigned PbW2_FieldNotesState(void);
int PbW2_FieldNotesRequest(FieldRequest *request);
int PbW2_FieldNotesTakeFly(unsigned generation, unsigned zone, FieldRequest *request);
int PbW2_FieldNotesTakePC(unsigned generation, unsigned zone, unsigned *mode);
const uint8_t *PbW2_FieldSlotOdds(unsigned habitat);
void PbW2_FieldNotesClose(void);
/* The game and LCD can be rebuilt independently. Require the producer's
 * record size at the link boundary, before the LCD copies any bytes. */
void PbW2_FieldNotesPublishSized(const FieldNotes *notes, unsigned bytes);
static inline void PbW2_FieldNotesPublish(const FieldNotes *notes) {
    PbW2_FieldNotesPublishSized(notes, sizeof *notes);
}
