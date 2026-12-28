/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ARM regression. Use the game flags with function/data sections and
 * --gc-sections. No actual field, party or map data is required. */
#define main pbw2_game_main
#include "../../src/field/map/fieldmap_event.c"
#undef main
#include <assert.h>

static PartyPkm member;
static PbW2FlyWork work;
static unsigned fail, opened, chained, records, flights;
static GameEvent *event = (GameEvent *)&work;
static GameEvent *next = (GameEvent *)&member;
u32 OVERLAY_144_ID[] = {144};
const GameProcFunctions TOWNMAP_PROC_FUNCTIONS = {0};

Field *GSYS_GetField(GameSystem *g) { return (Field *)&member; }
GameData *GSYS_GetGameData(GameSystem *g) { return (GameData *)&work; }
u8 GSYS_IsNetErrorPending(GameSystem *g) { return fail == 1; }
BOOL GameData_IsFunfestMission(GameData *d) { return fail == 2; }
u16 Field_GetPlayerStateZoneID(Field *f) { return fail == 3 ? 446 : 444; }
PokeParty *GameData_GetParty(GameData *d) { return (PokeParty *)&member; }
int PokeParty_GetPkmCount(PokeParty *p) { return fail == 4 ? 1 : 2; }
PartyPkm *PokeParty_GetPkm(PokeParty *p, u32 i) { assert(i == 1); return &member; }
BOOL PokeParty_DecryptPkm(PartyPkm *p) { assert(p != &member); return TRUE; }
u32 PokeParty_GetParam(const PartyPkm *p, PkmField key, void *buf) {
    assert(p != &member);
    switch (key) {
    case PKM_PARAM_EGG_OR_BAD_EGG: return fail == 5;
    case PKM_PARAM_HP: return fail != 6;
    case PKM_PARAM_PID: return fail == 7 ? 99 : 42;
    case PKM_PARAM_SPECIES: return fail == 8 ? 520 : 519;
    case PKM_PARAM_MOVE1 + 3: return fail == 9 ? 0 : MOVE_FLY;
    default: return 0;
    }
}
void CalcPlayerActionPossibilities(Field *f, PlayerActionPossibilities *action) { action->field = f; }
u32 CheckAllowHMEvent(u32 kind, PlayerActionPossibilities *action) {
    assert(kind == HM_EVENT_FLY && action->field == (Field *)&member);
    return fail == 10 ? POKELIST_HM_CHECK_WITH_PARTNER : POKELIST_HM_CHECK_ALLOWED;
}
void HiddenEventArgs_Set(HiddenEventArgs *args, u16 slot, u16 kind, u32 value) {
    args->partySlot = slot;
    args->kind = kind;
    args->value = value;
}
GameEvent *CreateHMEvent(u32 kind, HiddenEventArgs *args, PlayerActionPossibilities *action) {
    assert(kind == HM_EVENT_FLY && args->kind == kind && args->partySlot == 1 && args->value == 446);
    return fail == 11 ? NULL : next;
}
GameEvent *EventFieldSubprocessTransition_Create(GameSystem *g, Field *f, s32 overlay,
        const GameProcFunctions *func, void *param) {
    assert(overlay == OVERLAY_TOWNMAP && func == &TOWNMAP_PROC_FUNCTIONS && param == &work.map);
    ++opened;
    return next;
}
void GameEvent_ChainNext(GameEvent *a, GameEvent *b) { assert(a == event && b == next); ++chained; }
void GameEvent_Replace(GameEvent *a, GameEvent *b) { assert(a == event && b == next); ++flights; }
GameRecords *GameData_GetRecords(GameData *d) { return (GameRecords *)&records; }
u32 RecordAddOne(GameRecords *r, u32 id) { assert(id == 0x2a); return ++records; }

int main(void) {
    u32 state = 0;
    work.origin = 444;
    work.flyer = (FieldRequest){1, NOTE_FLY, 1, 2, 42, 519};
    assert(PbW2_FlyCallback(event, &state, &work) == GAMEEVENT_CONTINUE);
    assert(state == 1 && chained == 1 && opened == 1);
    work.map.result = TOWNMAP_RESULT_RETURN;
    assert(PbW2_FlyCallback(event, &state, &work) == GAMEEVENT_DONE);
    work.map.result = TOWNMAP_RESULT_CLOSE;
    assert(PbW2_FlyCallback(event, &state, &work) == GAMEEVENT_DONE);
    work.map.result = TOWNMAP_RESULT_FLY;
    work.map.zoneId = ZONE_MAX;
    assert(PbW2_FlyCallback(event, &state, &work) == GAMEEVENT_DONE);
    work.map.zoneId = 446;
    for (fail = 1; fail <= 11; ++fail) assert(PbW2_FlyCallback(event, &state, &work) == GAMEEVENT_DONE);
    assert(!records && !flights);
    fail = 0;
    assert(PbW2_FlyCallback(event, &state, &work) == GAMEEVENT_CONTINUE);
    assert(records == 1 && flights == 1);
    return 0;
}
