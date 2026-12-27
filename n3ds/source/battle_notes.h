/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdint.h>

/* Immutable copies only. The LCD must never dereference a battle heap. */
typedef struct {
    char name[11];
    uint16_t species;
    uint8_t level, type[2], matchup[17];
    uint8_t iv[6], ev[6];
} BattleNoteMon;

enum { NOTE_BALL_COUNT = 10 };
typedef struct {
    unsigned turn, hp, maxHP;
    uint16_t tenths[NOTE_BALL_COUNT];
} CatchNotes;

enum { NOTE_EMPTY, NOTE_STATUS, NOTE_SPECIAL_CASE, NOTE_DAMAGE };
typedef struct {
    uint8_t kind, type, pp, power;
    uint16_t low, high;
} DamageMove;

typedef struct {
    unsigned turn, hp, attacker, target;
    DamageMove moves[4];
} DamageNotes;

typedef struct {
    DamageNotes damage;
    CatchNotes odds;
    unsigned playerCount, foeCount;
    int wild;
    BattleNoteMon player[6], foe[12];
} BattleNotes;

int PbW2_BattleNotesEnabled(void);
int PbW2_DamageNotesEnabled(void);
void PbW2_DamageNotesPublish(const DamageNotes *damage);
int PbW2_CatchNotesEnabled(void);
void PbW2_CatchNotesPublish(const CatchNotes *odds);
/* The game and LCD can be rebuilt independently. Require the producer's
 * record size at the link boundary, before the LCD copies any bytes. */
void PbW2_BattleNotesPublishSized(const BattleNotes *notes, unsigned bytes);
static inline void PbW2_BattleNotesPublish(const BattleNotes *notes) {
    PbW2_BattleNotesPublishSized(notes, sizeof *notes);
}
