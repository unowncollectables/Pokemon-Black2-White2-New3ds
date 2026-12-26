/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "pbw2_field_wild.h"
#include <stdarg.h>
#include <stdio.h>

#include "config.h"
#include "constants/directions.h"
#include "constants/pokemon.h"
#include "constants/species.h"
#include "constants/zones.h"
#include "field/actor/field_actor.h"
#include "field/encounter/enc_pokeset.h"
#include "field/encounter/encounter.h"
#include "field/encounter/event_wild_battle.h"
#include "field/event/event_battle.h"
#include "field/event/event_data.h"
#include "field/field.h"
#include "field/map/field_controller.h"
#include "field/map/field_g3d_mapper.h"
#include "field/map/fieldmap.h"
#include "field/map/zone.h"
#include "field/player/field_player.h"
#include "field/player/player_state.h"
#include "field/weather/field_environment.h"
#include "follower.h"
#include "g3_raster.h"
#include "fps60.h"
#include "field_transition.h"
#include "gfl/sound.h"
#include "log.h"
#include "pml/poke_party.h"
#include "system/btl_setup.h"
#include "system/field_event.h"
#include "system/game_data.h"
#include "system/rtc.h"
#include "system/savedata/save_control.h"
#include "system/zone_weather.h"

#include <string.h>

enum { WILD_COUNT = PBW2_FIELD_SPRITE_SLOTS - 1, STEP_FRAMES = 16, DESPAWN_TILES = 12 };
enum { WANDER, CURIOUS, SHY };
/* Quirks give each spawn its own pace (SoulSilver3ds hook 0283). */
enum { QUIRK_STEADY, QUIRK_LAZY, QUIRK_ENERGETIC, QUIRK_WATCHFUL };
enum { NOTICE_TILES = 3, BANG_FRAMES = 36, CALL_COOLDOWN = 900 };

typedef struct {
    PartyPkm pkm;
    u16 species;
    u8 form, side, dir, temperament;
    BOOL resident;
    u8 nIndex;
    u32 battleFlags;
    int habitat;
    VecFx32 from, to;
    s16 x, z, homeX, homeZ;
    unsigned step, wait, age, nap;
    /* Reactions (port RAM only; none of it reaches the game or the save). */
    u8 noticed, quirk, grass, shiny, level, backOff, bold;
    u8 hop, hopLen, bang;
    u8 leader; /* slot + 1 of the one it travels with (a pair or herd), 0 = on its own */
} FieldWild;

static FieldWild s_wild[WILD_COUNT];
static Field *s_field;
static u16 s_zone;
static u32 s_random = 1;
static unsigned s_townWait, s_spawnWait;
static BOOL s_draw, s_noticed;
/* How the player is moving, read from the published position (walk, run or
 * bike, standing still). Running is noticed from further away. */
static VecFx32 s_lastPos;
static unsigned s_stillFrames, s_fastFrames = 99, s_callCool;
static BOOL s_loud, s_standGrass;

extern unsigned long long svcGetSystemTick(void);

/* Ambient movement has its own RNG so an idle town never consumes battle rolls. */
static unsigned wild_random(unsigned limit) {
    s_random = s_random * 1664525u + 1013904223u;
    return (s_random >> 8) % limit;
}

static int wild_mode(void) {
    int mode = PbW2_ConfigGetInt("wild_vis", 2);
    return mode == 1 || mode == 2 ? mode : 0;
}

/* SoulSilver3ds wild_vis_count. 0 = AUTO (by the area, up to 5), 1..5 = at
 * most that many from the ambient spawner. (SoulSilver's "only visible
 * battle" is not ported: this repo's must-not-copy list has no encounter
 * removal.) */
static unsigned wild_count_cfg(void) {
    int count = PbW2_ConfigGetInt("wild_vis_count", 0);
    return count >= 1 && count <= 5 ? (unsigned)count : 0;
}

void PbW2_WildClear(void) {
    memset(s_wild, 0, sizeof s_wild);
    s_field = NULL;
    s_townWait = 0;
    s_spawnWait = 60; /* the first one shows up a second after a map change */
    s_draw = s_noticed = FALSE;
    s_stillFrames = 0;
    s_fastFrames = 99;
    s_callCool = 0;
}

static void enter_zone(Field *field) {
    u16 zone = Field_GetPlayerStateZoneID(field);
    if (s_field != field || s_zone != zone) {
        PbW2_WildClear();
        s_field = field;
        s_zone = zone;
        s_random ^= (u32)zone << 16;
        /* The console clock, so reloading a save and walking the same way
         * does not replay the same spawns and moods. Wild movement has its
         * own generator; this never reads or seeds the game's RNG. */
        s_random ^= (u32)svcGetSystemTick();
    }
}

static int distance(int x, int z) {
    return (x < 0 ? -x : x) + (z < 0 ? -z : z);
}

static int tile_index(fx32 coordinate) {
    return coordinate >> (FX32_SHIFT + 4);
}

static BOOL habitat_matches(int habitat, u32 tile) {
    if (!MapTile_IsValid(tile) || MapTile_BlocksCollision(tile)) return FALSE;
    u32 flags = GetTileFlags(tile);
    u16 kind = GetTileClass(tile);
    if (habitat == ENCTYPE_NONE) return !(flags & (TILE_FLAG_WATER | TILE_FLAG_ENCOUNT)) && kind == TILE_CLASS_NORMAL;
    if (!(flags & TILE_FLAG_ENCOUNT)) return FALSE;
    if (flags & TILE_FLAG_WATER) return habitat == ENCTYPE_SURF;
    return habitat == (MapTile_IsTallGrassDoubleBtl(kind) ? ENCTYPE_GRASS_RARE : ENCTYPE_GRASS);
}

/* Check both ends of an interpolating wild's step. The game owns every NPC
 * and warp, and its mapper supplies the height for each candidate. */
static BOOL can_stand(EncountSystem *sys, int x, int z, fx32 height, int habitat, VecFx32 *pos) {
    FieldActor *player = FieldPlayer_GetActor(Field_GetPlayer(sys->field));
    if (player == NULL || (GetGPosX(player) == x && GetGPosZ(player) == z)) return FALSE;
    ConvGXZToVector(x, z, pos);
    pos->y = height;
    FieldG3DMapper *mapper = Field_GetG3DMapper(sys->field);
    if (FieldG3DMapper_IsPosOutOfBounds(mapper, pos)) return FALSE;
    MapMatrix *matrix = GetMapMatrixSystem(sys->gameData);
    if (matrix && RangeCheckChunkCoordinateWorld(matrix, pos->x, pos->z)) {
        u16 zone = GetZoneIDAtMatrixXZWorld(matrix, pos->x, pos->z);
        if (zone != MATRIX_ZONE_NONE && zone != s_zone) return FALSE;
    }
    MapTerrainBuf terrain;
    if (!GetTerrainAtPosByActor(player, pos, &terrain) || !habitat_matches(habitat, terrain.tileType) ||
        terrain.height - height >= FX32_CONST(8) || height - terrain.height >= FX32_CONST(8)) return FALSE;
    pos->y = terrain.height;
    if (CheckActorNewPosOtherActorCollision(player, x, (s16)((pos->y >> 4) / FX32_ONE), z) ||
        GetWarpAtPosition(GameData_GetEventData(sys->gameData), pos) != 0xffff) return FALSE;
    for (unsigned i = 0; i < WILD_COUNT; ++i) {
        FieldWild *other = &s_wild[i];
        if (other->species && ((other->x == x && other->z == z) ||
            (other->step < STEP_FRAMES && tile_index(other->from.x) == x && tile_index(other->from.z) == z))) return FALSE;
    }
    s_standGrass = MapTile_IsTallGrass(GetTileClass(terrain.tileType));
    return TRUE;
}

/* Why an encounter was not put on the map (it becomes a normal battle).
 * Capped so a long walk cannot fill the log. */
static void wild_why(const char *fmt, ...) {
    static unsigned s_count;
    if (s_count >= 24) return;
    ++s_count;
    char text[128];
    va_list args;
    va_start(args, fmt);
    vsnprintf(text, sizeof text, fmt, args);
    va_end(args);
    Log_Line("WILD", "not placed: %s", text);
}

static int free_slot(void) {
    for (unsigned slot = 0; slot < WILD_COUNT; ++slot) {
        if (!s_wild[slot].species) return (int)slot;
    }
    return -1;
}

/* Put a wild one in a free slot at pos (can_stand has checked the tile and
 * set s_standGrass). NULL when the species has no field sprite. */
static FieldWild *fill_slot(unsigned slot, u16 species, u8 form, u8 sex, BOOL shiny, int habitat, VecFx32 pos,
                            u8 dir) {
    unsigned side = PbW2_LoadFieldSprite(slot + 1, species, form, sex, shiny);
    if (!side) {
        wild_why("species=%u form=%u has no field sprite", species, form);
        return NULL;
    }
    FieldWild *wild = &s_wild[slot];
    *wild = (FieldWild){ .species = species, .form = form, .side = side, .dir = dir,
        .habitat = habitat, .resident = habitat == ENCTYPE_NONE, .from = pos, .to = pos,
        .step = STEP_FRAMES, .wait = 45 + wild_random(60), .temperament = wild_random(3),
        .quirk = wild_random(4), .grass = s_standGrass, .shiny = shiny };
    if (shiny) {
        /* A shiny pops in with a hop and a "!" and its sparkle; the
         * follower hops with joy (SoulSilver3ds wild_vis_shiny cue). */
        wild->hop = wild->hopLen = 12;
        wild->bang = BANG_FRAMES * 2;
        PbW2_FollowerCheer();
    }
    wild->homeX = wild->x = tile_index(pos.x);
    wild->homeZ = wild->z = tile_index(pos.z);
    Log_Line("WILD", "zone=%u species=%u slot=%u tile=(%d,%d) habitat=%d", s_zone, species, slot + 1, wild->x, wild->z, habitat);
    return wild;
}

static FieldWild *place(EncountSystem *sys, u16 species, u8 form, u8 sex, BOOL shiny, int habitat) {
    int slot = free_slot();
    if (slot < 0) {
        wild_why("all %d slots are in use", WILD_COUNT);
        return NULL;
    }
    FieldActor *player = FieldPlayer_GetActor(Field_GetPlayer(sys->field));
    if (!player) return NULL;
    int px = GetGPosX(player), pz = GetGPosZ(player);
    unsigned first = wild_random(4);
    for (unsigned i = 0; i < 4; ++i) {
        unsigned dir = (first + i) % 4;
        int dx = GetDirectionVectorCompX(dir), dz = GetDirectionVectorCompZ(dir);
        VecFx32 next, pos;
        if (!can_stand(sys, px + dx, pz + dz, GetActorPosY(player), habitat, &pos)) continue;
        BOOL grass = s_standGrass;
        for (unsigned n = 2; n <= 3; ++n) {
            if (!can_stand(sys, px + (int)n * dx, pz + (int)n * dz, pos.y, habitat, &next)) break;
            pos = next;
            grass = s_standGrass;
        }
        s_standGrass = grass;
        return fill_slot((unsigned)slot, species, form, sex, shiny, habitat, pos, GetInverseDirection(dir));
    }
    wild_why("species=%u habitat=%d: no free matching tile next to the player; the battle starts instead", species, habitat);
    return NULL;
}

/* Which encounter table a tile walks into: grass, dark grass or water, as
 * the game's own FieldEncount_DecideTypeByTerrain decides it. */
static int tile_habitat(EncountSystem *sys, FieldActor *player, int x, int z, fx32 height) {
    VecFx32 pos;
    ConvGXZToVector(x, z, &pos);
    pos.y = height;
    if (FieldG3DMapper_IsPosOutOfBounds(Field_GetG3DMapper(sys->field), &pos)) return ENCTYPE_NONE;
    MapTerrainBuf terrain;
    if (!GetTerrainAtPosByActor(player, &pos, &terrain)) return ENCTYPE_NONE;
    u32 tile = terrain.tileType;
    if (!MapTile_IsValid(tile) || MapTile_BlocksCollision(tile)) return ENCTYPE_NONE;
    u32 flags = GetTileFlags(tile);
    if (!(flags & TILE_FLAG_ENCOUNT)) return ENCTYPE_NONE;
    if (flags & TILE_FLAG_WATER) return ENCTYPE_SURF;
    return MapTile_IsTallGrassDoubleBtl(GetTileClass(tile)) ? ENCTYPE_GRASS_RARE : ENCTYPE_GRASS;
}

/* One Pokémon from this zone's own table for that kind of tile: the game's
 * slot rates, time of day, season, swarms, Repel, the lead's ability and the
 * Shiny Charm, exactly as a step in the grass would roll it. */
static BOOL roll_wild(EncountSystem *sys, int habitat, PartyPkm *pkm) {
    if (habitat >= ENCTYPE_MAX || sys->encData->userData[habitat] == 0) return FALSE;
    EncountManager manager;
    CreateEncountManager(&manager, sys->gameData, habitat, ENCOUNT_MODE_NORMAL,
                         FieldWeather_GetWeatherId(Field_GetWeatherSystem(sys->field)));
    manager.doubleBattle = FALSE;
    manager.pokeCount = 1;
    WildPkmParam params[2];
    memset(params, 0, sizeof params);
    if (FieldEncount_GenWilds(sys->encData, &manager, Field_GetPlayerStateZoneID(sys->field), params) == 0) return FALSE;
    FieldEncount_CreateWildPkm(pkm, &manager, &params[0]);
    return TRUE;
}

/* A second (sometimes a third) of the same species comes along on a free
 * neighbouring tile and keeps near the first (SoulSilver3ds hooks 0218 and
 * 0282). It copies the leader's Pokémon, so a touch battles that species. */
static void spawn_companion(EncountSystem *sys, unsigned leaderSlot, int avoidX, int avoidZ) {
    FieldWild *leader = &s_wild[leaderSlot];
    int slot = free_slot();
    if (slot < 0) return;
    unsigned first = wild_random(4);
    for (unsigned i = 0; i < 4; ++i) {
        unsigned dir = (first + i) % 4;
        int x = leader->x + GetDirectionVectorCompX(dir), z = leader->z + GetDirectionVectorCompZ(dir);
        VecFx32 pos;
        if ((x == avoidX && z == avoidZ) || !can_stand(sys, x, z, leader->to.y, leader->habitat, &pos)) continue;
        BOOL grass = s_standGrass;
        PartyPkm pkm = leader->pkm;
        FieldWild head = *leader;
        s_standGrass = grass;
        FieldWild *mate = fill_slot((unsigned)slot, head.species, head.form, PokeParty_GetSex(&pkm), FALSE,
                                    head.habitat, pos, (u8)wild_random(4));
        if (!mate) return;
        mate->pkm = pkm;
        mate->level = head.level;
        mate->battleFlags = head.battleFlags;
        mate->nIndex = N_POKE_NONE;
        mate->leader = (u8)(leaderSlot + 1);
        Log_Line("WILD", "species=%u slot=%d travels with slot %u", head.species, slot + 1, leaderSlot + 1);
        return;
    }
}

/* SoulSilver3ds wild_vis spawning (hook 0110): every 1.5-2.5 s, while fewer
 * are out than the area can hold (about one per 20 encounter tiles in view),
 * one appears on a random grass or water tile 4-10 tiles from the player,
 * whether the player is walking, standing still or riding. Walking into it
 * starts its battle; walking 12+ tiles away lets it go. Steps in the grass
 * still roll the game's own encounters, which also appear on the map. */
enum { SPAWN_RANGE_X = 8, SPAWN_RANGE_Z = 6, SPAWN_MIN = 4, SPAWN_MAX = 10 };

static void ambient_spawn(EncountSystem *sys, unsigned shelter) {
    if (s_spawnWait) {
        --s_spawnWait;
        return;
    }
    s_spawnWait = 90 + wild_random(60);
    if (!EncSys_IsActive(sys, 1) || GameData_CheckPairFlag(sys->gameData)) return;
    FieldActor *player = FieldPlayer_GetActor(Field_GetPlayer(sys->field));
    if (!player) return;
    int slot = free_slot();
    if (slot < 0) return;
    unsigned out = 0;
    for (unsigned i = 0; i < WILD_COUNT; ++i) out += s_wild[i].species && !s_wild[i].resident;
    if (out >= WILD_COUNT - 1) return;
    int px = GetGPosX(player), pz = GetGPosZ(player);
    fx32 height = GetActorPosY(player);
    unsigned tiles = 0;
    for (int dz = -SPAWN_RANGE_Z; dz <= SPAWN_RANGE_Z; ++dz) {
        for (int dx = -SPAWN_RANGE_X; dx <= SPAWN_RANGE_X; ++dx) {
            tiles += tile_habitat(sys, player, px + dx, pz + dz, height) != ENCTYPE_NONE;
        }
    }
    /* One slot stays free for an encounter rolled by a step in the grass. */
    unsigned most = WILD_COUNT - 1, chosen = wild_count_cfg();
    if (chosen && chosen < most) most = chosen;
    unsigned cap = 1 + tiles / 20;
    if (cap > most) cap = most;
    /* In the rain most of them take shelter (SoulSilver3ds 0218). */
    if (shelter == 1) cap = (cap + 1) / 2;
    else if (shelter >= 2) cap = (cap + 2) / 3;
    if (tiles == 0 || out >= cap) return;
    for (unsigned tries = 0; tries < 8; ++tries) {
        int tx = px + (int)wild_random(2 * SPAWN_RANGE_X + 1) - SPAWN_RANGE_X;
        int tz = pz + (int)wild_random(2 * SPAWN_RANGE_Z + 1) - SPAWN_RANGE_Z;
        int d = distance(tx - px, tz - pz);
        if (d < SPAWN_MIN || d > SPAWN_MAX) continue;
        int habitat = tile_habitat(sys, player, tx, tz, height);
        if (habitat == ENCTYPE_NONE || sys->encData->userData[habitat] == 0) continue;
        VecFx32 pos;
        if (!can_stand(sys, tx, tz, height, habitat, &pos)) continue;
        BOOL grass = s_standGrass;
        /* Variety: roll again (up to 4 times) when that species is already out. */
        PartyPkm pkm;
        u16 species = 0;
        for (unsigned roll = 0; roll < 4; ++roll) {
            if (!roll_wild(sys, habitat, &pkm)) {
                species = 0;
                break;
            }
            species = PokeParty_GetParam(&pkm, PKM_PARAM_SPECIES, NULL);
            BOOL dup = FALSE;
            for (unsigned i = 0; i < WILD_COUNT; ++i) dup |= s_wild[i].species == species;
            if (!dup) break;
        }
        if (!species) return; /* Repel, or no table for this tile */
        s_standGrass = grass;
        u8 form = PokeParty_GetParam(&pkm, PKM_PARAM_FORM, NULL);
        FieldWild *wild = fill_slot((unsigned)slot, species, form, PokeParty_GetSex(&pkm), PokeParty_IsRare(&pkm),
                                    habitat, pos, (u8)wild_random(4));
        if (!wild) return;
        wild->pkm = pkm;
        wild->level = (u8)PokeParty_GetParam(&pkm, PKM_PARAM_LEVEL, NULL);
        wild->battleFlags = habitat == ENCTYPE_GRASS_RARE ? BTL_SETUP_FLAG_DARK_GRASS : 0;
        wild->nIndex = N_POKE_NONE;
        /* Now and then a pair, and sometimes a herd of three. */
        if (!wild->shiny && wild_random(5) == 0) {
            unsigned leaderSlot = (unsigned)slot;
            spawn_companion(sys, leaderSlot, px, pz);
            if (wild_random(3) == 0) spawn_companion(sys, leaderSlot, px, pz);
        }
        return;
    }
}

BOOL PbW2_WildPlaceEncounter(EncountSystem *sys, BtlSetup *setup, int encType, u8 nIndex) {
    /* Off must also skip controller queries from the diagnostic below. */
    if (!wild_mode()) return FALSE;
    if (Field_GetResolvedControllerTypeID(sys->field) != FIELDMAP_CTRL_TYPE_GRID) {
        static BOOL s_told;
        if (!s_told) {
            s_told = TRUE;
            Log_Line("WILD", "encounter passed; Overworld Pokémon mode=%d (0 = OFF) controller=%d", wild_mode(),
                     (int)Field_GetResolvedControllerTypeID(sys->field));
        }
        return FALSE;
    }
    enter_zone(sys->field);
    PartyPkm *pkm = PokeParty_GetPkm(BtlSetup_GetParty(setup, 1), 0);
    u16 species = PokeParty_GetParam(pkm, PKM_PARAM_SPECIES, NULL);
    u32 flags = BtlSetup_CheckFlag(setup, BTL_SETUP_FLAG_ROAMING | BTL_SETUP_FLAG_N_POKEMON | BTL_SETUP_FLAG_DARK_GRASS);
    if (flags & (BTL_SETUP_FLAG_ROAMING | BTL_SETUP_FLAG_N_POKEMON)) {
        for (unsigned i = 0; i < WILD_COUNT; ++i) {
            if (s_wild[i].species == species && s_wild[i].battleFlags == flags && s_wild[i].nIndex == nIndex) return TRUE;
        }
    }
    u8 form = PokeParty_GetParam(pkm, PKM_PARAM_FORM, NULL);
    FieldWild *wild = place(sys, species, form, PokeParty_GetSex(pkm), PokeParty_IsRare(pkm), encType);
    if (!wild) return FALSE;
    wild->pkm = *pkm;
    wild->level = (u8)PokeParty_GetParam(pkm, PKM_PARAM_LEVEL, NULL);
    wild->battleFlags = flags;
    wild->nIndex = nIndex;
    return TRUE;
}

static const struct {
    u16 zone, day, night;
} s_residents[] = {
    {ZONE_ASPERTIA_CITY, SPECIES_PIDOVE, SPECIES_PURRLOIN},
    {ZONE_FLOCCESY_TOWN, SPECIES_LILLIPUP, SPECIES_MAREEP},
    {ZONE_VIRBANK_CITY, SPECIES_KOFFING, SPECIES_MAGNEMITE},
    {ZONE_CASTELIA_CITY, SPECIES_PIDOVE, SPECIES_TRUBBISH},
    {ZONE_NIMBASA_CITY, SPECIES_EMOLGA, SPECIES_JOLTIK},
    {ZONE_DRIFTVEIL_CITY, SPECIES_TIMBURR, SPECIES_DRILBUR},
    {ZONE_MISTRALTON_CITY, SPECIES_DUCKLETT, SPECIES_WOOBAT},
    {ZONE_LENTIMAS_TOWN, SPECIES_NUMEL, SPECIES_TRAPINCH},
    {ZONE_UNDELLA_TOWN, SPECIES_WINGULL, SPECIES_FRILLISH},
    {ZONE_LACUNOSA_TOWN, SPECIES_SWADLOON, SPECIES_ROSELIA},
    {ZONE_OPELUCID_CITY, SPECIES_AXEW, SPECIES_FERROSEED},
    {ZONE_HUMILAU_CITY, SPECIES_PELIPPER, SPECIES_CORSOLA},
    {ZONE_ICIRRUS_CITY, SPECIES_CROAGUNK, SPECIES_STUNFISK},
    {ZONE_STRIATON_CITY, SPECIES_PANSAGE, SPECIES_MUNNA},
    {ZONE_NACRENE_CITY, SPECIES_TIMBURR, SPECIES_YAMASK},
    {ZONE_ACCUMULA_TOWN, SPECIES_LILLIPUP, SPECIES_PURRLOIN},
    {ZONE_NUVEMA_TOWN, SPECIES_PATRAT, SPECIES_WATCHOG},
    {ZONE_ANVILLE_TOWN, SPECIES_PANSAGE, SPECIES_KLINK},
};

static void populate_town(EncountSystem *sys, BOOL night) {
    for (unsigned i = 0; i < sizeof s_residents / sizeof s_residents[0]; ++i) {
        if (s_residents[i].zone != s_zone) continue;
        u16 species = night ? s_residents[i].night : s_residents[i].day;
        for (unsigned j = 0; j < WILD_COUNT; ++j) {
            if (!s_wild[j].resident) continue;
            if (s_wild[j].species == species) return;
            s_wild[j] = (FieldWild){0};
        }
        place(sys, species, 0, 0, FALSE, ENCTYPE_NONE);
        return;
    }
}

static unsigned dir_toward(int dx, int dz) {
    return distance(dx, 0) > distance(0, dz) ? (dx < 0 ? DIR_LEFT : DIR_RIGHT) : (dz < 0 ? DIR_UP : DIR_DOWN);
}

static void start_hop(FieldWild *wild, unsigned length) {
    wild->hop = wild->hopLen = (u8)length;
}

/* The first time a wild one notices the player (SoulSilver3ds hooks 0111,
 * 0218 and 0301): it looks over, hops with a "!", and may call. It also sizes
 * up the lead: far stronger scares it off, much weaker invites a closer look,
 * the lead's own species comes over curious. Movement and cries only; the
 * encounter, its level and the game's RNG are already decided. */
static void notice(FieldWild *wild, const PbW2FollowerFeed *feed, BOOL startled) {
    wild->noticed = TRUE;
    wild->dir = dir_toward(feed->gridX - wild->x, feed->gridZ - wild->z);
    start_hop(wild, 12);
    wild->bang = BANG_FRAMES;
    wild->wait = startled ? 6 : 10;
    const PbW2FollowerPartySlot *lead = feed->leadSlot < PBW2_FOLLOWER_PARTY_SLOTS ? &feed->party[feed->leadSlot] : NULL;
    if (lead && lead->level && wild->level) {
        int gap = (int)lead->level - (int)wild->level;
        if (!wild->shiny && (gap >= 25 || (gap >= 15 && wild_random(2) == 0))) {
            wild->backOff = TRUE;
            wild->temperament = SHY;
        } else if (gap <= -5 && wild->habitat != ENCTYPE_SURF) {
            wild->bold = TRUE;
            wild->temperament = CURIOUS;
        } else if (lead->species == wild->species) {
            wild->temperament = CURIOUS;
        }
    }
    if (startled && wild->temperament == CURIOUS && !wild->bold) wild->temperament = SHY;
    /* A cry, with a shared cooldown so a busy meadow is not a chorus. */
    if (!s_callCool && !PokeVoice_IsPlayingAny()) {
        PokeVoice_Play(wild->species, wild->form, 64, 0, 0, 0, 0, NULL);
        s_callCool = CALL_COOLDOWN / 3;
    }
    const PbW2FollowerPartySlot *own = &feed->party[PbW2_FollowerEffectiveSlot(feed) % PBW2_FOLLOWER_PARTY_SLOTS];
    if (own->present && own->species == wild->species) PbW2_FollowerCheer();
    Log_Line("WILD", "species=%u noticed you%s temperament=%u%s%s", wild->species, startled ? " (startled)" : "",
             wild->temperament, wild->backOff ? " backs off" : "", wild->bold ? " bold" : "");
}

/* One bolting from a fast approach: the others close by see it and look up (0282). */
static void wild_alarm(const FieldWild *source, unsigned self) {
    for (unsigned j = 0; j < WILD_COUNT; ++j) {
        FieldWild *other = &s_wild[j];
        if (j == self || !other->species || other->resident || other->noticed || other->nap) continue;
        if (distance(other->x - source->x, other->z - source->z) > 5) continue;
        other->noticed = TRUE;
        other->hop = other->hopLen = 10;
        other->bang = 30;
        other->wait = 4;
        other->dir = source->dir;
    }
}

static void wander(EncountSystem *sys, FieldWild *wild, int px, int pz, BOOL quiet) {
    int dx = px - wild->x, dz = pz - wild->z;
    int range = distance(dx, dz);
    unsigned dir = wild_random(4);
    /* Pace: lazy ones linger, energetic ones keep moving (hook 0283). */
    unsigned pace = wild->quirk == QUIRK_LAZY ? 3 : wild->quirk == QUIRK_ENERGETIC ? 1 : 2;
    BOOL reacting = wild->resident ? range <= 4 : wild->noticed;
    if (wild->leader && (!s_wild[wild->leader - 1].species || s_wild[wild->leader - 1].species != wild->species)) wild->leader = 0;
    /* A pair or herd keeps near its first one. */
    if (wild->leader && !reacting) {
        const FieldWild *lead = &s_wild[wild->leader - 1];
        int lx = lead->x - wild->x, lz = lead->z - wild->z;
        if (distance(lx, lz) > 2) {
            dir = dir_toward(lx, lz);
            wild->wait = 12 + wild_random(12);
            goto move;
        }
    }
    /* Stand still for a few seconds and the curious ones wander over (0282). */
    if (!reacting && !wild->leader && wild->temperament == CURIOUS && s_stillFrames > 150 && range > 3 && range <= 9) {
        dir = dir_toward(dx, dz);
        wild->wait = 14 + wild_random(10);
        goto move;
    }
    /* Nearby members of the same species occasionally regroup. The player's
     * approach takes priority for shy and curious individuals. */
    if (!reacting || wild->temperament == WANDER) {
        for (unsigned i = 0; i < WILD_COUNT; ++i) {
            FieldWild *other = &s_wild[i];
            int groupX = other->x - wild->x, groupZ = other->z - wild->z;
            int gap = distance(groupX, groupZ);
            if (other->species != wild->species || gap < 3 || gap > 6 || wild_random(3)) continue;
            dir = dir_toward(groupX, groupZ);
            break;
        }
        /* Unbothered ones often stop to turn and look around. */
        if (!reacting && wild_random(6) == 0) {
            wild->dir = dir;
            wild->wait = 20 + wild_random(40) * pace / 2;
            return;
        }
    } else {
        dir = dir_toward(dx, dz);
        if (wild->temperament == SHY) dir = GetInverseDirection(dir);
    }
    wild->wait = ((quiet ? 95 : 35) + wild_random(80)) * pace / 2;
    if (wild->bold && reacting) wild->wait = 8 + wild_random(10);
    if (wild->backOff && reacting) wild->wait = 10 + wild_random(8);
move:
    wild->dir = dir;
    int x = wild->x + GetDirectionVectorCompX(dir), z = wild->z + GetDirectionVectorCompZ(dir);
    VecFx32 next;
    if ((!(wild->backOff && reacting) && distance(x - wild->homeX, z - wild->homeZ) > 4) ||
        !can_stand(sys, x, z, wild->to.y, wild->habitat, &next)) return;
    wild->from = wild->to;
    wild->to = next;
    wild->x = x;
    wild->z = z;
    wild->step = 0;
    wild->grass = s_standGrass;
}

/* An NPC walked onto this wild one's tile: it steps to a free neighbour, or
 * slips away if boxed in, instead of being drawn through the NPC
 * (SoulSilver3ds 0281). */
static void step_aside(EncountSystem *sys, FieldWild *wild) {
    FieldActor *player = FieldPlayer_GetActor(Field_GetPlayer(sys->field));
    if (!player) return;
    s16 height = (s16)((wild->to.y >> 4) / FX32_ONE);
    if (!CheckActorNewPosOtherActorCollision(player, wild->x, height, wild->z)) return;
    unsigned first = wild_random(4);
    for (unsigned i = 0; i < 4; ++i) {
        unsigned dir = (first + i) % 4;
        int x = wild->x + GetDirectionVectorCompX(dir), z = wild->z + GetDirectionVectorCompZ(dir);
        VecFx32 next;
        if (!can_stand(sys, x, z, wild->to.y, wild->habitat, &next)) continue;
        wild->from = wild->to;
        wild->to = next;
        wild->x = x;
        wild->z = z;
        wild->dir = dir;
        wild->step = 0;
        wild->grass = s_standGrass;
        Log_Line("WILD", "species=%u steps aside for an NPC", wild->species);
        return;
    }
    Log_Line("WILD", "species=%u slips away from an NPC", wild->species);
    *wild = (FieldWild){0};
}

static void track_player(const PbW2FollowerFeed *feed) {
    fx32 moved = distance(feed->worldPos.x - s_lastPos.x, 0) + distance(0, feed->worldPos.z - s_lastPos.z);
    s_lastPos = feed->worldPos;
    if (moved == 0) {
        if (s_stillFrames < 1000) ++s_stillFrames;
    } else {
        s_stillFrames = 0;
    }
    /* Dash and the bike cross a tile in a few frames; a warp is a big jump. */
    if (moved >= 3 * FX32_ONE && moved < 12 * FX32_ONE) s_fastFrames = 0;
    else if (s_fastFrames < 1000) ++s_fastFrames;
    s_loud = feed->exState == FLD_PLAYER_EXSTATE_CYCLING || (s_stillFrames < 30 && s_fastFrames < 30);
}

/* Field_Create's zone can stay unchanged across a seamless crossing.
 * Use the live player zone and check the next few tiles in front. */
static bool transition_guard(Field *field, bool *edge) {
    static FieldTransition state;
    const PbW2FollowerFeed *f = &g_PbW2FollowerFeed;
    if (!f->valid) {
        if (state.known) PbW2_Fps60Transition();
        state.known = false;
        return true;
    }
    u16 zone = Field_GetPlayerStateZoneID(field);
    bool approaching = false;
    if (f->faceDir <= DIR_RIGHT) {
        EncountSystem *sys = Field_GetEncountSystem(field);
        MapMatrix *matrix = sys && sys->gameData ? GetMapMatrixSystem(sys->gameData) : NULL;
        int x = f->gridX + 4 * GetDirectionVectorCompX(f->faceDir);
        int z = f->gridZ + 4 * GetDirectionVectorCompZ(f->faceDir);
        if (matrix && x >= 0 && z >= 0 && x < 32767 && z < 32767) {
            VecFx32 probe;
            ConvGXZToVector(x, z, &probe);
            if (RangeCheckChunkCoordinateWorld(matrix, probe.x, probe.z)) {
                u16 next = GetZoneIDAtMatrixXZWorld(matrix, probe.x, probe.z);
                approaching = next != MATRIX_ZONE_NONE && next != zone;
            }
        }
    }
    bool crossed = state.known && (state.zone != zone || state.generation != f->mapGeneration);
    if (FieldTransition_Update(&state, zone, f->mapGeneration, approaching)) {
        PbW2_Fps60Transition();
        Log_Line("FIELD", "transition zone=%u generation=%lu edge=%d", zone, (unsigned long)f->mapGeneration, approaching);
    }
    if (approaching) PbW2_Fps60Transition();
    *edge = approaching;
    return crossed;
}

void PbW2_WildUpdate(Field *field) {
    int mode = wild_mode();
    bool atEdge = false;
    if (!mode || Field_GetResolvedControllerTypeID(field) != FIELDMAP_CTRL_TYPE_GRID ||
        transition_guard(field, &atEdge)) {
        if (s_field) PbW2_WildClear();
        return;
    }
    enter_zone(field);
    const PbW2FollowerFeed *feed = &g_PbW2FollowerFeed;
    s_draw = feed->valid && !feed->scriptOwnsField;
    s_noticed = FALSE;
    if (!s_draw) return;
    EncountSystem *sys = Field_GetEncountSystem(field);
    if (!sys) return;
    BOOL night = feed->dayPeriod == DAY_PERIOD_NIGHT || feed->dayPeriod == DAY_PERIOD_MIDNIGHT;
    BOOL rain = feed->weatherId == WEATHER_RAIN || feed->weatherId == WEATHER_THUNDERSTORM ||
                feed->weatherId == WEATHER_GUSTY_RAIN;
    /* How much of the weather sends them under cover: 0 clear (or petals), 1 rain, light snow and diamond
     * dust, 2 storms, blizzards and sandstorms. Black 2 and White 2 have all of these. */
    unsigned shelter = 0;
    switch (feed->weatherId) {
    case WEATHER_RAIN:
    case WEATHER_FLAKE:
    case WEATHER_DIAMOND_DUST:
        shelter = 1;
        break;
    case WEATHER_THUNDERSTORM:
    case WEATHER_GUSTY_RAIN:
    case WEATHER_BLIZZARD:
    case WEATHER_SANDSTORM:
    case WEATHER_SANDSTORM_2:
        shelter = 2;
        break;
    default:
        break;
    }
    track_player(feed);
    if (s_callCool) --s_callCool;
    if (!atEdge && mode == 2 && s_townWait == 0) {
        populate_town(sys, night);
        s_townWait = 120;
    }
    if (s_townWait) --s_townWait;
    if (!atEdge) ambient_spawn(sys, shelter);
    BOOL moving = s_stillFrames < 30;
    for (unsigned i = 0; i < WILD_COUNT; ++i) {
        FieldWild *wild = &s_wild[i];
        if (!wild->species) continue;
        int range = distance(feed->gridX - wild->x, feed->gridZ - wild->z);
        if ((wild->resident && mode != 2) || range > DESPAWN_TILES) {
            *wild = (FieldWild){0};
            continue;
        }
        if (!wild->resident && range <= 4) s_noticed = TRUE;
        ++wild->age;
        if (wild->hop) --wild->hop;
        if (wild->bang) --wild->bang;
        if (wild->step < STEP_FRAMES) ++wild->step;
        else if ((wild->age & 7) == 0) {
            step_aside(sys, wild);
            if (!wild->species) continue;
        }
        if (!wild->resident) {
            /* Notice range: 3 tiles, further when the player runs or rides,
             * closer when standing still; watchful and bold ones see further. */
            int seeRange = NOTICE_TILES + (s_loud ? 2 : !moving ? -1 : 0) + (wild->quirk == QUIRK_WATCHFUL ? 1 : 0) +
                           (wild->bold ? 2 : 0);
            if (wild->nap) {
                /* Napping: a loud player close by, or one right next to it, wakes it. */
                if (range <= 2 || (s_loud && range <= seeRange)) {
                    wild->nap = 0;
                    notice(wild, feed, s_loud);
                }
            } else if (!wild->noticed && range <= seeRange) {
                BOOL startled = s_loud && range > 1;
                notice(wild, feed, startled);
                if (startled) wild_alarm(wild, i);
            } else if (wild->noticed && range > seeRange + 4) {
                wild->noticed = FALSE;
                wild->backOff = wild->bold = FALSE;
            }
            if (!wild->species) continue;
        }
        if (wild->step < STEP_FRAMES) continue;
        if (wild->nap) {
            if (wild->resident && range <= 2) wild->nap = 0;
            else --wild->nap;
        } else if (!wild->resident && !wild->noticed && !wild->hop) {
            /* Idle life: water ones jump now and then (Magikarp a lot), land
             * ones hop; unaware ones nearby call out now and then. */
            if (wild->habitat == ENCTYPE_SURF) {
                if (wild_random((wild->species == SPECIES_MAGIKARP ? 90 : 300) / (rain ? 3 : 1)) == 0) start_hop(wild, 12);
            } else if (wild_random(600) == 0) {
                start_hop(wild, 8);
            } else if (range <= 7 && !s_callCool && wild_random(1500) == 0 && !PokeVoice_IsPlayingAny()) {
                PokeVoice_Play(wild->species, wild->form, 64, 0, 0, 0, 0, NULL);
                start_hop(wild, 8);
                s_callCool = CALL_COOLDOWN;
            }
        }
        if (wild->nap) continue;
        if (wild->wait) --wild->wait;
        else if (range > 2 && (night || shelter) && wild_random(shelter >= 2 ? 3 : 5) == 0) {
            wild->nap = 120 + wild_random(180);
            wild->noticed = FALSE;
            wild->bang = 0;
        }
        else wander(sys, wild, feed->gridX, feed->gridZ, night || shelter);
    }
}

BOOL PbW2_WildPartnerNotices(void) {
    return s_noticed && s_draw;
}

static fx32 hop_height(const FieldWild *wild) {
    if (!wild->hop || !wild->hopLen) return 0;
    unsigned p = wild->hopLen - wild->hop, len = wild->hopLen;
    return (fx32)(((s64)4 * p * (len - p) * (3 * FX32_ONE)) / ((s64)len * len));
}

void PbW2_WildDraw(void) {
    if (!s_draw || !g_PbW2FollowerFeed.valid) return;
    static const int frames[4] = {0, 2, 6, 4};
    for (unsigned i = 0; i < WILD_COUNT; ++i) {
        FieldWild *wild = &s_wild[i];
        if (!wild->species) continue;
        VecFx32 pos = wild->from;
        pos.x += (wild->to.x - pos.x) * (int)wild->step / STEP_FRAMES;
        pos.y += (wild->to.y - pos.y) * (int)wild->step / STEP_FRAMES;
        pos.z += (wild->to.z - pos.z) * (int)wild->step / STEP_FRAMES;
        int frame = frames[wild->dir];
        BOOL walking = wild->step < STEP_FRAMES;
        if (!wild->nap) frame += (wild->age >> (walking ? 3 : 5)) & 1;
        fx32 half = (wild->side * 7 / 16) * FX32_ONE;
        if (wild->age < 12) half = half * (int)(wild->age + 1) / 13;
        unsigned flags = 0;
        BOOL inGrass = wild->grass && !walking;
        if (wild->habitat != ENCTYPE_SURF && !wild->grass) flags |= PBW2_FSPR_SHADOW;
        if (inGrass) flags |= PBW2_FSPR_GRASS;
        if (wild->bang) flags |= PBW2_FSPR_BANG;
        if (wild->nap) flags |= PBW2_FSPR_ZZ;
        if (wild->shiny) flags |= PBW2_FSPR_SPARKLE;
        PbW2_DrawFieldSpriteFx(i + 1, wild->side, frame, pos, half, hop_height(wild), flags, wild->age);
    }
}

GameEvent *PbW2_WildCheckContact(Field *field, BOOL stepped, BOOL interact) {
    int mode = wild_mode();
    if (!mode || s_field != field || s_zone != Field_GetPlayerStateZoneID(field)) return NULL;
    EncountSystem *sys = Field_GetEncountSystem(field);
    FieldPlayer *player = Field_GetPlayer(field);
    FieldActor *actor = FieldPlayer_GetActor(player);
    if (!actor || !sys || GameData_CheckPairFlag(sys->gameData)) return NULL;
    u16 dir = GetActorFaceDir(actor);
    int x = GetGPosX(actor), z = GetGPosZ(actor);
    if (interact && dir <= DIR_RIGHT) {
        x += GetDirectionVectorCompX(dir);
        z += GetDirectionVectorCompZ(dir);
    }
    for (unsigned i = 0; i < WILD_COUNT; ++i) {
        FieldWild *wild = &s_wild[i];
        if (!wild->species || wild->x != x || wild->z != z || wild->age < 12 ||
            wild->step < STEP_FRAMES / 2 || distance(GetActorPosY(actor) - wild->to.y, 0) >= FX32_CONST(8)) continue;
        if (wild->resident) {
            if (mode == 2 && interact && dir <= DIR_RIGHT) {
                wild->dir = GetInverseDirection(dir);
                wild->wait = 90;
                PokeVoice_Play(wild->species, wild->form, 64, 0, 0, 0, 0, NULL);
            }
            return NULL;
        }
        if (!stepped && !interact) return NULL;
        PokeParty *party = GameData_GetParty(sys->gameData);
        unsigned lead = PokeParty_GetFirstBattleReady(party);
        if (lead >= (unsigned)PokeParty_GetPkmCount(party)) return NULL;
        if (!EncountSave_IsRepelDepleted(SaveControl_GetEncountSave(GameData_GetSaveControl(sys->gameData))) &&
            PokeParty_GetParam(PokeParty_GetPkm(party, lead), PKM_PARAM_LEVEL, NULL) >
                PokeParty_GetParam(&wild->pkm, PKM_PARAM_LEVEL, NULL)) return NULL;
        BtlFieldStatus status;
        SaveBtlFieldStatus(&status, sys->gameData, field);
        PokeParty *foes = PokeParty_Create(HEAPID_FIELDMAP);
        PokeParty_AddPkm(foes, &wild->pkm);
        BtlSetup *setup = BtlSetup_Create(4);
        BtlSetup_SetWildNormal(setup, sys->gameData, foes, &status, FALSE, 4);
        GFL_HeapFree(foes);
        BtlSetup_SetFlag(setup, wild->battleFlags);
        u8 nIndex = wild->nIndex;
        Log_Line("WILD", "contact species=%u flags=%lu", wild->species, (unsigned long)wild->battleFlags);
        *wild = (FieldWild){0};
        FieldPlayer_ForceBrake(player);
        return EventWildBattleCall_CreateCore(sys->gsys, field, setup, 0, ENCOUNT_MODE_NORMAL, nIndex);
    }
    return NULL;
}
