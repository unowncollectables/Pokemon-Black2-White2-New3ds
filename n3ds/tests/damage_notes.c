/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ARM regression. Use the game object flags with -ffunction-sections,
 * -fdata-sections and --gc-sections. Link with btl_calc.c and
 * battle/handler/poke_type_pair.c. No game data required. */
#include "../../src/battle/btl_server_flow_sub.c"
#include <assert.h>

static BattleMon attacker, defender;
static BtlMainModule module;
static BtlServerFlow flow;
static BtlPokeCon party;
static DamageNotes seen;
static unsigned enabled, style, weather, burn, ability, immunity, switched;
static u16 moveList[] = {MOVE_TACKLE, MOVE_EMBER, MOVE_GROWL, MOVE_SEISMIC_TOSS};

int PbW2_DamageNotesEnabled(void) { return enabled; }
void PbW2_DamageNotesPublish(const DamageNotes *snapshot) { seen = *snapshot; }
u32 BtlSetup_GetBattleStyle(BtlMainModule *m) { return style; }
BattleMon *PokeCon_GetClientPartyMon(BtlPokeCon *p, u8 id, u8 index) {
    assert(p == &party && index == 0 && id < 2);
    return id ? &defender : &attacker;
}
BOOL IsFainted(const BattleMon *mon) { return FALSE; }
u16 GetBattleMonSpecies(const BattleMon *mon) { return mon == &attacker ? 1 + switched : 4; }
u32 GetBattleMonStat(const BattleMon *mon, u32 stat) {
    switch (stat) {
    case BATTLEMON_HP: return 120;
    case BATTLEMON_LEVEL: return 50;
    case BATTLEMON_ATTACK: case BATTLEMON_DEFENSE: return 100;
    case BATTLEMON_SP_ATTACK: return 150;
    case BATTLEMON_SP_DEFENSE: return 75;
    case BATTLEMON_EFFECTIVE_ABILITY: return mon == &attacker ? ability : 0;
    }
    return 0;
}
u32 GetBattleMonStatus(BattleMon *mon) { return burn ? CONDITION_BURN : 0; }
u8 GetFieldWeather(void) { return weather; }
u8 GetBattleMonMoveCount(BattleMon *mon) { return 4; }
u16 BattleMon_GetMoveInfo(BattleMon *mon, u8 slot, u8 *pp, u8 *maxPP) {
    assert(mon == &attacker && slot < 4);
    *pp = 5 - slot;
    *maxPP = 10;
    return moveList[slot];
}
u8 PML_MoveGetType(u16 move) { return move == MOVE_EMBER ? TYPE_FIRE : TYPE_NORMAL; }
s32 PML_MoveGetCategory(u16 move) {
    if (move == MOVE_GROWL) return MOVE_CATEGORY_STATUS;
    return move == MOVE_EMBER ? MOVE_CATEGORY_SPECIAL : MOVE_CATEGORY_PHYSICAL;
}
u16 PML_MoveGetBasePower(u16 move) { return move == MOVE_EMBER ? 40 : 50; }
BOOL DoesMonHaveType(BattleMon *mon, u32 type) { return type == TYPE_NORMAL; }
PokeTypePair GetPokeType(BattleMon *mon) {
    assert(mon == &defender);
    return immunity ? PokeTypePair_MakeMonotype(TYPE_GHOST) : PokeTypePair_Make(TYPE_GRASS, TYPE_BUG);
}

int main(void) {
    flow.mainModule = &module;
    flow.pokeCon = &party;
    style = BTL_STYLE_SINGLE;
    PbW2_SampleDamageNotes(&flow);
    assert(!seen.turn);
    enabled = 1;
    PbW2_SampleDamageNotes(&flow);
    assert(seen.turn == 1 && seen.hp == 120 && seen.attacker == 1 && seen.target == 4);
    assert(seen.moves[0].kind == NOTE_DAMAGE && seen.moves[0].pp == 5);
    assert(seen.moves[0].low == 30 && seen.moves[0].high == 36);
    assert(seen.moves[1].low == 124 && seen.moves[1].high == 148);
    assert(seen.moves[2].kind == NOTE_STATUS && seen.moves[3].kind == NOTE_SPECIAL_CASE);
    burn = switched = 1;
    weather = BTL_WEATHER_RAIN;
    flow.turnCount = 2;
    PbW2_SampleDamageNotes(&flow);
    assert(seen.attacker == 2 && seen.turn == 3);
    assert(seen.moves[0].low == 15 && seen.moves[0].high == 18);
    assert(seen.moves[1].low == 60 && seen.moves[1].high == 72);
    ability = ABILITY_CLOUD_NINE;
    PbW2_SampleDamageNotes(&flow);
    assert(seen.moves[1].high == 148);
    immunity = 1;
    PbW2_SampleDamageNotes(&flow);
    assert(seen.moves[0].low == 0 && seen.moves[0].high == 0);
    style = BTL_STYLE_DOUBLE;
    PbW2_SampleDamageNotes(&flow);
    assert(!seen.turn);
    return 0;
}
