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

typedef struct {
    unsigned playerCount, foeCount;
    int wild;
    BattleNoteMon player[6], foe[12];
} BattleNotes;

int PbW2_BattleNotesEnabled(void);
void PbW2_BattleNotesPublish(const BattleNotes *notes);
