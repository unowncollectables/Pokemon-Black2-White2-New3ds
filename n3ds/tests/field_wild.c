/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ARM host regression for field contact, using the game's map_attr.c tile predicates. */
#include "../source/field_wild.c"
void PbW2_Fps60Transition(void) {}
#include "field/field_internal.h"
#include <3ds.h>
#include <stdio.h>

static const char *s_failure;
#define assert(cond) do { if (!(cond) && !s_failure) s_failure = #cond; } while (0)

static Field field;
static EncountSystem encounter;
static PartyPkm original, captured, lead;
static int setting = 2;
static BOOL repel, paired;
static u32 restoredFlags;
static u8 caughtIndex;
static unsigned cries;

int PbW2_ConfigGetInt(const char *key, int fallback) { return setting; }
u16 Field_GetPlayerStateZoneID(Field *f) { return 42; }
EncountSystem *Field_GetEncountSystem(Field *f) { return &encounter; }
FieldPlayer *Field_GetPlayer(Field *f) { return (FieldPlayer *)f; }
FieldActor *FieldPlayer_GetActor(FieldPlayer *p) { return (FieldActor *)p; }
BOOL GameData_CheckPairFlag(GameData *g) { return paired; }
u16 GetActorFaceDir(FieldActor *a) { return DIR_RIGHT; }
s16 GetGPosX(FieldActor *a) { return 3; }
s16 GetGPosZ(FieldActor *a) { return 5; }
fx32 GetActorPosY(FieldActor *a) { return 0; }
s16 GetDirectionVectorCompX(u16 dir) { return dir == DIR_RIGHT; }
s16 GetDirectionVectorCompZ(u16 dir) { return 0; }
u16 GetInverseDirection(u32 dir) { return DIR_LEFT; }
PokeParty *GameData_GetParty(GameData *g) { return (PokeParty *)&lead; }
u32 PokeParty_GetFirstBattleReady(PokeParty *p) { return 0; }
int PokeParty_GetPkmCount(PokeParty *p) { return 1; }
PartyPkm *PokeParty_GetPkm(PokeParty *p, u32 i) { return &lead; }
u32 PokeParty_GetParam(const PartyPkm *p, PkmField param, void *buf) {
    assert(param == PKM_PARAM_LEVEL);
    return p == &lead ? 50 : 30;
}
SaveControl *GameData_GetSaveControl(GameData *g) { return NULL; }
EncountSave *SaveControl_GetEncountSave(SaveControl *s) { return NULL; }
BOOL EncountSave_IsRepelDepleted(EncountSave *s) { return !repel; }
void SaveBtlFieldStatus(BtlFieldStatus *s, GameData *g, Field *f) { assert(f == &field); }
PokeParty *PokeParty_Create(HeapID h) { return (PokeParty *)&captured; }
BOOL PokeParty_AddPkm(PokeParty *p, PartyPkm *mon) { captured = *mon; return TRUE; }
BtlSetup *BtlSetup_Create(HeapID h) { return (BtlSetup *)&encounter; }
void BtlSetup_SetWildNormal(BtlSetup *s, GameData *g, PokeParty *p, BtlFieldStatus *status, BOOL dbl, HeapID h) {
    assert(!dbl && p == (PokeParty *)&captured);
}
void GFL_HeapFree(void *p) { assert(p == &captured); }
void BtlSetup_SetFlag(BtlSetup *s, u32 flags) { restoredFlags = flags; }
void FieldPlayer_ForceBrake(FieldPlayer *p) {}
void Log_Line(const char *tag, const char *fmt, ...) {}
GameEvent *EventWildBattleCall_CreateCore(GameSystem *gs, Field *f, BtlSetup *s, u8 returns, u32 mode, u8 index) {
    assert(mode == ENCOUNT_MODE_NORMAL);
    caughtIndex = index;
    return (GameEvent *)&field;
}
u32 PokeVoice_Play(u32 species, u32 form, u32 pan, u32 chorus, u32 volume, u32 speed, u32 reverse,
                   const PokeVoiceChatterInfo *info) { ++cries; return 0; }

BOOL PokeVoice_IsPlayingAny(void) { return FALSE; }
static unsigned s_cheers;
void PbW2_FollowerCheer(void) { ++s_cheers; }
unsigned PbW2_FollowerEffectiveSlot(const PbW2FollowerFeed *feed) { return 0; }

/* Placement and movement queries. Each one counts, so the setting-off
 * checks can prove the feature asks the game nothing. */
static unsigned s_gameCalls;
BOOL EncSys_IsActive(EncountSystem *sys, u32 mode) { ++s_gameCalls; return TRUE; }
PbW2FollowerFeed g_PbW2FollowerFeed;
u32 BtlSetup_CheckFlag(BtlSetup *s, u32 flag) { ++s_gameCalls; return 0; }
PokeParty *BtlSetup_GetParty(BtlSetup *s, u32 index) { ++s_gameCalls; return (PokeParty *)&captured; }
BOOL CheckActorNewPosOtherActorCollision(const FieldActor *a, s16 x, s16 y, s16 z) { ++s_gameCalls; return TRUE; }
void ConvGXZToVector(s16 x, s16 z, VecFx32 *pos) { ++s_gameCalls; pos->x = x * 16 * FX32_ONE; pos->z = z * 16 * FX32_ONE; }
BOOL FieldG3DMapper_GetTerrain(FieldG3DMapper *m, const VecFx32 *p, MapTerrainBuf *t) { ++s_gameCalls; return FALSE; }
BOOL FieldG3DMapper_IsPosOutOfBounds(FieldG3DMapper *m, const VecFx32 *p) { ++s_gameCalls; return TRUE; }
FieldG3DMapper *Field_GetG3DMapper(Field *f) { ++s_gameCalls; return NULL; }
u32 Field_GetResolvedControllerTypeID(Field *f) { ++s_gameCalls; return FIELDMAP_CTRL_TYPE_GRID; }
EventData *GameData_GetEventData(GameData *g) { ++s_gameCalls; return NULL; }
MapMatrix *GetMapMatrixSystem(GameData *g) { ++s_gameCalls; return NULL; }
BOOL GetTerrainAtPosByActor(FieldActor *a, const VecFx32 *p, MapTerrainBuf *t) { ++s_gameCalls; return FALSE; }
s32 GetWarpAtPosition(EventData *d, const VecFx32 *p) { ++s_gameCalls; return 0xffff; }
u16 GetZoneIDAtMatrixXZWorld(MapMatrix *m, s32 x, s32 z) { ++s_gameCalls; return 42; }
u8 PokeParty_GetSex(PartyPkm *p) { ++s_gameCalls; return 0; }
BOOL PokeParty_IsRare(PartyPkm *p) { ++s_gameCalls; return FALSE; }
BOOL RangeCheckChunkCoordinateWorld(MapMatrix *m, s32 x, s32 z) { ++s_gameCalls; return FALSE; }
unsigned PbW2_LoadFieldSprite(unsigned slot, u16 species, u8 form, u8 sex, BOOL shiny) { ++s_gameCalls; return 32; }

static void run_checks(void) {
    u32 grass = TILE_FLAG_ENCOUNT << 16;
    assert(habitat_matches(ENCTYPE_GRASS, grass | TILE_CLASS_CAVE));
    assert(!habitat_matches(ENCTYPE_GRASS, grass | TILE_CLASS_GRASS_DOUBLE));
    assert(habitat_matches(ENCTYPE_GRASS_RARE, grass | TILE_CLASS_GRASS_DOUBLE));
    assert(habitat_matches(ENCTYPE_SURF, grass | (TILE_FLAG_WATER << 16)));
    assert(!habitat_matches(ENCTYPE_NONE, grass | TILE_CLASS_GRASS));
    assert(!habitat_matches(ENCTYPE_NONE, TILE_FLAG_COLLISION << 16));
    assert(!habitat_matches(ENCTYPE_NONE, TILE_TYPE_NONE));
    assert(habitat_matches(ENCTYPE_NONE, TILE_CLASS_NORMAL));

    /* Reactions: facing, the hop arc, and how the player's movement reads. */
    assert(dir_toward(-3, 1) == DIR_LEFT && dir_toward(0, -2) == DIR_UP && dir_toward(1, 4) == DIR_DOWN);
    FieldWild hopper = { .hop = 6, .hopLen = 12 };
    assert(hop_height(&hopper) == 3 * FX32_ONE);
    hopper.hop = 0;
    assert(hop_height(&hopper) == 0);
    PbW2FollowerFeed feed = { .valid = TRUE };
    s_lastPos = feed.worldPos;
    track_player(&feed);
    assert(s_stillFrames == 1 && !s_loud);
    feed.worldPos.x = 4 * FX32_ONE; /* a dash covers four pixels a frame */
    track_player(&feed);
    assert(s_stillFrames == 0 && s_fastFrames == 0 && s_loud);
    feed.worldPos.x += 2 * FX32_ONE; /* a walk does not */
    for (unsigned i = 0; i < 40; ++i) {
        track_player(&feed);
        feed.worldPos.x += 2 * FX32_ONE;
    }
    assert(!s_loud);
    feed.exState = FLD_PLAYER_EXSTATE_CYCLING;
    track_player(&feed);
    assert(s_loud);

    enter_zone(&field);
    memset(&original, 0xa5, sizeof original);
    FieldWild *w = &s_wild[0];
    *w = (FieldWild){ .pkm = original, .species = 25, .x = 4, .z = 5, .age = 12,
        .step = STEP_FRAMES, .battleFlags = BTL_SETUP_FLAG_N_POKEMON, .nIndex = 7 };
    setting = 0;
    assert(!PbW2_WildCheckContact(&field, FALSE, TRUE));
    setting = 2;
    paired = TRUE;
    assert(!PbW2_WildCheckContact(&field, FALSE, TRUE));
    paired = FALSE;
    repel = TRUE;
    assert(!PbW2_WildCheckContact(&field, FALSE, TRUE));
    repel = FALSE;
    w->resident = TRUE;
    assert(!PbW2_WildCheckContact(&field, FALSE, TRUE) && cries == 1);
    w->resident = FALSE;
    assert(!PbW2_WildCheckContact(&field, TRUE, FALSE));
    assert(PbW2_WildCheckContact(&field, FALSE, TRUE));
    assert(!memcmp(&captured, &original, sizeof captured));
    assert(restoredFlags == BTL_SETUP_FLAG_N_POKEMON && caughtIndex == 7);
    assert(!w->species && !PbW2_WildCheckContact(&field, FALSE, TRUE));
    w->species = 25;
    PbW2_WildClear();
    assert(!s_field && !w->species && !PbW2_WildPartnerNotices());

    /* Setting off: no placement, no ambient RNG draw, no state kept. */
    setting = 0;
    u32 seed = s_random;
    unsigned calls = s_gameCalls, voices = cries;
    assert(!PbW2_WildPlaceEncounter(&encounter, (BtlSetup *)&encounter, ENCTYPE_GRASS, N_POKE_NONE));
    PbW2_WildUpdate(&field);
    assert(!PbW2_WildCheckContact(&field, TRUE, TRUE));
    assert(s_random == seed && !s_field && s_gameCalls == calls && cries == voices);
    /* Out-of-range stored values read as off. */
    setting = 7;
    assert(wild_mode() == 0);
    setting = -1;
    assert(wild_mode() == 0);
}

int main(void) {
    archiveMountSdmc();
    run_checks();
    FILE *out = fopen("sdmc:/field-wild.txt", "w");
    if (out) {
        fprintf(out, "%s\n", s_failure ? s_failure : "PASS");
        fclose(out);
    }
    for (;;) svcSleepThread(1000000000);
}
