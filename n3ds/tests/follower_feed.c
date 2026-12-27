/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ARM regression. Compile with game include paths, PBW2_N3DS,
 * -ffunction-sections, -fdata-sections and --gc-sections. */
#define main pbw2_game_main
#include "../../src/field/map/fieldmap.c"
#undef main
#include <assert.h>

static PokeParty party;
static unsigned reads, sexReads;
static FieldWalker walker;

void PbW2_FollowerCheckSlot(unsigned slot, unsigned pid, int eligible) {
    FieldNotes_CheckWalker(&walker, slot, pid, eligible);
}

int PokeParty_GetPkmCount(PokeParty *p) { return p->count; }
PartyPkm *PokeParty_GetPkm(PokeParty *p, u32 i) { return &p->pkms[i]; }
u8 PokeParty_GetSex(PartyPkm *p) { ++sexReads; return p->base.pid & 1; }
BOOL PokeParty_IsRare(PartyPkm *p) { return p->base.pid == 3; }

u32 PokeParty_GetParam(const PartyPkm *p, PkmField key, void *out) {
    ++reads;
    for (int i = 0; i < PARTY_SIZE; ++i) assert(p != &party.pkms[i]);
    switch (key) {
    case PKM_PARAM_SPECIES: return 25;
    case PKM_PARAM_PID: return p->base.pid;
    case PKM_PARAM_LEVEL: return p->level;
    case PKM_PARAM_IS_EGG: return p->capsuleIndex; /* Synthetic egg flag. */
    case PKM_PARAM_HP: return p->nowHP;
    case PKM_PARAM_MAX_HP: return p->maxHP;
    case PKM_PARAM_STATUS: return p->statusCond;
    default: return 0;
    }
}

int main(void) {
    PbW2FollowerFeed feed = {0};
    party.count = PARTY_SIZE;
    for (unsigned i = 0; i < PARTY_SIZE; ++i) {
        party.pkms[i].base.pid = i + 1;
        party.pkms[i].level = 10 + i;
        party.pkms[i].nowHP = party.pkms[i].maxHP = 40;
    }
    pbw2_refresh_party(&feed, &party);
    assert(feed.leadSlot == 0 && sexReads == 6 && reads == 54);
    assert(feed.party[2].shiny && !feed.party[1].shiny);
    walker = (FieldWalker){1, 1, 0};
    reads = 0;
    for (unsigned i = 0; i < 1000; ++i) pbw2_refresh_party(&feed, &party);
    assert(!reads && sexReads == 6 && feed.leadSlot == 0);
    assert(walker.slot == 1);
    party.pkms[0].nowHP = 0;
    pbw2_refresh_party(&feed, &party);
    assert(!walker.slot);
    assert(reads == 9 && sexReads == 6 && feed.leadSlot == 1);
    party.pkms[1].capsuleIndex = 1;
    pbw2_refresh_party(&feed, &party);
    assert(feed.leadSlot == 2 && feed.party[1].egg);
    party.pkms[0].nowHP = 15;
    party.pkms[0].statusCond = 8;
    pbw2_refresh_party(&feed, &party);
    assert(feed.leadSlot == 0 && feed.party[0].status == 8 && feed.party[0].hp == 15);
    walker = (FieldWalker){1, 1, 0};
    PartyPkm tmp = party.pkms[2];
    party.pkms[2] = party.pkms[0];
    party.pkms[0] = tmp;
    pbw2_refresh_party(&feed, &party);
    assert(!walker.slot);
    assert(feed.party[0].shiny && !feed.party[2].shiny && feed.party[2].hp == 15);
    pbw2_refresh_party(&feed, NULL);
    assert(feed.leadSlot == 0xff && !feed.partyCount && !feed.party[0].present);
    reads = 0;
    party.count = 1;
    pbw2_refresh_party(&feed, &party);
    assert(reads == 9 && feed.leadSlot == 0 && !feed.party[1].present);
    return 0;
}
