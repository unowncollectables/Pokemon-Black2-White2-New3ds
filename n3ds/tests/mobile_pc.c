/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ARM fixture. Use the game include paths, PBW2_N3DS, -ffunction-sections,
 * -fdata-sections and --gc-sections as for storage_notes.c. */
#define main pbw2_game_main
#include "../../src/field/map/fieldmap_event.c"
#undef main
#include <assert.h>

static Box2Param buffer;
static unsigned calls, frees, expected, fail;
static FieldInteractWk input;
u32 OVERLAY_255_ID[] = {255};
const GameProcFunctions BOX2_PROC_FUNCTIONS = {0};

GameEvent *EventFieldSubprocessTransition_CreateWithCallback(GameSystem *gsys, Field *field, u32 overlay,
        const GameProcFunctions *functions, void *param, void (*onEnd)(void *), void *arg) {
    assert(gsys == input.gsys && field == input.field);
    assert(overlay == OVERLAY_BOX2 && functions == &BOX2_PROC_FUNCTIONS);
    assert(!onEnd && arg == &buffer && param == arg);
    assert(buffer.mode == expected && !buffer.battleBoxLocked && !buffer.closed);
    assert(buffer.gameData == input.gameData && buffer.party == (PokeParty *)input.gameData);
    assert(buffer.boxes && buffer.bag && buffer.playerInfo && buffer.trainerData && buffer.isNationalDex);
    ++calls;
    return fail == 4 ? NULL : (GameEvent *)&input;
}

void *GFL_HeapAllocate(HeapID heap, u32 size, BOOL clear, const char *file, u16 line) {
    assert(heap == HEAPID_GAMEEVENT && size == sizeof buffer);
    buffer.closed = 1;
    return fail == 2 ? NULL : &buffer;
}
void GFL_HeapFree(void *p) { assert(p == &buffer); ++frees; }
SaveControl *GameData_GetSaveControl(GameData *d) { return (SaveControl *)d; }
BoxSaveAccessor *GameData_GetBoxSaveAccessor(GameData *d) { return (BoxSaveAccessor *)d; }
u8 BoxSaveAccessor_GetAvailableBoxCount(BoxSaveAccessor *b) { return fail == 1 ? 0 : 8; }
PokeParty *GameData_GetParty(GameData *d) { return (PokeParty *)d; }
int PokeParty_GetPkmCount(PokeParty *p) { return 3; }
BagSave *GameData_GetBag(GameData *d) { return fail == 3 ? NULL : (BagSave *)d; }
PlayerInfo *GetGameDataPlayerInfo(GameData *d) { return (PlayerInfo *)d; }
TrainerDataSave *getTrainerDataBlkAddress(SaveControl *s) { return (TrainerDataSave *)s; }
PokeDexSave *GameData_GetPokedex(GameData *d) { return (PokeDexSave *)d; }
BOOL PokeDex_IsNationalObtained(PokeDexSave *d) { return TRUE; }

int main(void) {
    input.gameData = (GameData *)&input;
    input.gsys = (GameSystem *)&input;
    input.field = (Field *)&input;
    expected = BOX2_MODE_MOVE_POKEMON;
    assert(PbW2_CreateMobilePC(&input, PC_MOVE));
    expected = BOX2_MODE_MOVE_ITEMS;
    assert(PbW2_CreateMobilePC(&input, PC_ITEMS));
    expected = BOX2_MODE_DEPOSIT;
    assert(PbW2_CreateMobilePC(&input, PC_DEPOSIT));
    expected = BOX2_MODE_WITHDRAW;
    assert(PbW2_CreateMobilePC(&input, PC_WITHDRAW));
    assert(!PbW2_CreateMobilePC(&input, PC_MODES));
    assert(calls == 4 && !frees);
    for (fail = 1; fail <= 4; ++fail) assert(!PbW2_CreateMobilePC(&input, PC_WITHDRAW));
    assert(calls == 5 && frees == 2);
    return 0;
}
