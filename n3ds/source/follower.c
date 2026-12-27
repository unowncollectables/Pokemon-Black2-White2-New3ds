/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Followers Stage 1 (followers-design.md SS6.1): a port-layer,
 * render-only follower for Black 2 / White 2, shaped after Nate's
 * proven Platinum model (pspoke-patches/p3ds_follower.h):
 *
 * - NOT a game FieldActor. No actor is created, nothing collides,
 *   scripts cannot find it, and it writes NOTHING to the party, the
 *   event work, or the save. All state is port RAM below.
 * - Identity and field state come only from the game-side
 *   publication feed (include/pbw2_follower_feed.h, feed v2).
 * - Movement is a one-tile breadcrumb: when the player's tile
 *   changes, the follower walks to the tile the player just left,
 *   interpolated by the player's own step progress (derived from
 *   world positions, exactly like Platinum).
 * - Drawn as one textured quad through the normal G3 path right
 *   after the actor billboard draw (the hook in
 *   FieldRenderPhase2_Fieldmap), so stereo depth and wide view come
 *   for free. The texture is port-owned, served by the rasterizer
 *   through the magic TEXIMAGE address (see g3_raster.h).
 * - Stage 1 scope fence: field-only. On a zone change the trail
 *   resets and the follower hides for that frame (the SS5 respawn +
 *   ball pop are Stage 3); bike/surf/dive and script-owned-field
 *   frames hide it (their full hide/return rules are Stage 4).
 * - Behaviour Stage 2 (SS5B, this file's behaviour sections +
 *   follower_behaviour.c): ball-pop respawn (grow-in + arc) and an
 *   idle respawn behind a stationary player, ledge and catch-up
 *   hop arcs, talk-to reactions (feed-published A edge + facing
 *   tile; cry via the game's PokeVoice_Play; reaction line staged
 *   for the present-side overlay), the heal-transition reaction,
 *   and grass find arming. All of it rides the same `follower`
 *   config gate and writes nothing anywhere. NOT in Stage 2: the
 *   indoor/huge rule -- the decomp exposes no decoded indoor
 *   signal (the zone header's mapType byte has no named values or
 *   comparisons anywhere in the tree), and guessing at it would
 *   hide followers in the wrong places.
 *
 * Sprite sourcing (SS3, BYO-ROM): the coverage gate below decides
 * the tier BEFORE any lookup -- the native TPoke lookup is never
 * called for an uncovered combination (SS2.8's OOB trap). Floor
 * species (the 103 TPoke-missing) get their strip converted at
 * RUNTIME from the user's own ROM filesystem (the staged nitrofs
 * copy of a/0/0/4 + a/0/1/6), using the floor pipeline's conversion
 * rules (floor-pipeline/PIPELINE.md): front battle sprite down,
 * back up, mirrored front right, front left, 1 px bob as frame 2,
 * shiny palette from battle data. No extracted asset is ever
 * committed or shipped; the strip exists only in port RAM.
 * Between the native tier and the floor sits the credited fan tier
 * (design SS0.3): if the user supplied the fan overworld sprite pack
 * to the builder, followers_fan.bin in the SD game folder holds
 * build-time-converted strips for the 103 floor species (allowlisted
 * fan art only, credited in FOLLOWER_CREDITS.txt). The floor branch
 * consults it first; the runtime conversion is the fallback for
 * species/forms the pack does not cover, and for every build made
 * without the pack it behaves exactly as it did before the fan tier
 * existed.
 * Native-tier sprites resolve through the ROM's TPoke and actor
 * archives. Their field palettes lack a shiny variant.
 */
#include "follower.h"
#include "field_notes.h"

#include "config.h"
#include "follower_behaviour.h"
#include "g3_raster.h"
#include "constants/directions.h"
#include "field/actor/field_actor_config.h"
#include "log.h"
#include "pbw2_follower_feed.h"

#include "nitro/fx.h"
#include "nitro/gx.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The feed instance the game side publishes into. */
PbW2FollowerFeed g_PbW2FollowerFeed;

/* NNS_G3dGlb's head, layout from lib/nnsys/include/nnsys/g3d.h --
 * only the camera matrix is needed (world -> view for the quad). */
typedef struct {
    u32 cmd0;
    u32 mtxmodeProj;
    MtxFx44 projMtx;
    u32 mtxmodePosVec;
    MtxFx43 cameraMtx;
} PbW2GlbHead;
extern PbW2GlbHead NNS_G3dGlb;
_Static_assert(offsetof(PbW2GlbHead, cameraMtx) == 76, "NNS_G3dGlb cameraMtx offset");

extern void NNS_G3dGeFlushBuffer(void);

#define TILE_FX (16 * FX32_ONE)
/* FLD_PLAYER_EXSTATE_* (include/field/player/player_state.h) */
#define EXSTATE_NONE 0
/* PAD_BUTTON_A (include/gfl/key.h) */
#define PBW2_PAD_A 0x1
/* The game's own cry call (include/gfl/sound.h), as the Pokedex
 * and the summary screen use it: centre pan, no chorus. Declared
 * here with an opaque chatter type so this file need not pull the
 * sound header's include chain into the shell build. */
typedef struct PokeVoiceChatterInfo PokeVoiceChatterInfo;
extern u32 PokeVoice_Play(u32 species, u32 form, u32 pan, u32 chorus, u32 chorusVolume, u32 chorusSpeed, u32 reverse,
                          const PokeVoiceChatterInfo *chatterInfo);

/* ------------------------- coverage gate ------------------------- */
/* SS2.8: the gate is a port-owned table checked before any sprite
 * lookup. The floor set is exactly the 103 TPoke-missing species of
 * followers-design.md SS2.4. Everything else in 1..649 is native
 * TPoke tier; anything outside is no follower at all. */
static const u16 s_floorSpecies[] = {
    494, 495, 496, 497, 498, 499, 500, 501, 502, 503, 504, 506, 508, 509,
    512, 514, 516, 517, 518, 520, 521, 522, 524, 526, 528, 530, 532, 534,
    536, 537, 540, 541, 543, 544, 547, 549, 551, 552, 554, 555, 557, 560,
    562, 563, 565, 566, 567, 568, 570, 571, 573, 574, 576, 577, 579, 581,
    582, 584, 585, 586, 589, 590, 591, 592, 593, 595, 597, 598, 599, 601,
    602, 603, 604, 606, 608, 609, 611, 612, 614, 615, 617, 620, 623, 625,
    627, 629, 633, 634, 635, 636, 637, 638, 639, 640, 641, 642, 643, 644,
    645, 646, 647, 648, 649,
};

enum PbW2FollowerTier {
    TIER_NONE = 0,
    TIER_NATIVE_TPOKE,
    TIER_FLOOR,
};

static enum PbW2FollowerTier PbW2_FollowerCoverage(u16 species, u8 form, u8 sex) {
    (void)form;
    (void)sex;
    if (species < 1 || species > 649) return TIER_NONE;
    for (unsigned i = 0; i < sizeof s_floorSpecies / sizeof s_floorSpecies[0]; ++i)
        if (s_floorSpecies[i] == species) return TIER_FLOOR;
    return TIER_NATIVE_TPOKE;
}

/* ------------------------- follower state ------------------------- */
/* Port RAM only (the Platinum P3DS_FolMem pattern): survives the
 * overlay reloads around battles because nothing here is the game's. */
static struct {
    int valid;          /* follower placed on the trail */
    u16 zone;           /* zone the trail belongs to */
    u32 mapGeneration;
    s16 px, pz;         /* player tile at last update */
    VecFx32 ppos;       /* player position at last update */
    VecFx32 lpos;       /* player position when it last stood on (px,pz) */
    VecFx32 from, to;   /* follower walks from -> to during this step */
    VecFx32 cur;        /* follower's current world position */
    int steps;          /* tiles in the current step (1, 2 for a ledge) */
    int dir;            /* facing, DIR_* */
    unsigned anim;      /* frame clock */
    int moving;
    /* Loaded sprite identity. */
    int loaded;         /* a strip is registered with the rasterizer */
    u16 species;
    u8 form, sex;
    int shiny;
    int failedSpecies;  /* species whose load failed; don't retry every frame */
    /* Behaviour Stage 2 (SS5B) -- port RAM only, like everything
     * else in this struct. See the behaviour section below. */
    unsigned hiddenFrames; /* consecutive frames not drawn */
    unsigned popT;         /* ball-pop clock: 0..18, 18 = settled */
    unsigned idleFrames;   /* frames the player has stood still */
    VecFx32 lastPos;       /* player position last frame (idle check) */
    int hopKind;           /* current step's arc: 0 none, 1 ledge, 2 catch-up */
    unsigned emoteT;       /* frames left in the emote hop pattern */
    int emoteKind;         /* PBW2_FOL_EMOTE_* while emoteT runs */
    unsigned talkCooldown; /* frames before another talk can trigger */
    int healedPending;     /* a heal transition was seen (SS5B.1) */
    int findPending;       /* a grass find is armed (SS5B.1) */
    unsigned grassSteps;   /* consecutive steps in grass */
    u16 seenHp, seenMaxHp; /* last party snapshot's lead vitals */
    u32 seenStatus;
    u16 seenSpecies;
    u8 seenSlot;
    int seenValid;
} s_fol;

static u8 s_stripIndices[512 * 64 / 2];
static unsigned s_frameSize = 32;
static u16 s_stripPalNormal[16], s_stripPalShiny[16];
static unsigned s_followerSide; /* frame side of the follower's own strip (slot 0) */
/* Content height (texels) of the registered strip's down-facing
 * frames, measured at registration: how far the sprite actually
 * reaches up its frame. Drives the gap rule's big-sprite term in
 * PbW2_FollowerDraw. */
static unsigned s_stripContentH;

static fx32 fol_abs(fx32 v) { return v < 0 ? -v : v; }

/* ------------------- runtime floor extraction ------------------- */
/* The floor pipeline (extract_floor.py) re-implemented for runtime:
 * NARC member access by index via fseek (the archives stay on SD;
 * only the members for one species are read), LZ10/LZ11, single-cell
 * NCGR decode, NCLR palettes, and the PIPELINE.md conversion rules.
 * Paths follow the staged nitrofs layout of the game's SD dir. */
#ifdef PBW2_WHITE2
#define FOL_SD_DIR "sdmc:/3ds/white2_3ds"
#else
#define FOL_SD_DIR "sdmc:/3ds/black2_3ds"
#endif
#define FOL_POKEGRA_PATH FOL_SD_DIR "/nitrofs/a/0/0/4"
#define FOL_PERSONAL_PATH FOL_SD_DIR "/nitrofs/a/0/1/6"
#define FOL_TPOKE_PATH FOL_SD_DIR "/nitrofs/a/2/0/8"
#define FOL_ACTORS_PATH FOL_SD_DIR "/nitrofs/a/0/4/7"
#define FOL_GRAPHICS_PATH FOL_SD_DIR "/nitrofs/a/0/4/8"

typedef struct {
    FILE *file;
    u32 count;
    u32 gmif; /* absolute offset of the GMIF data */
    u32 dataSize;
    u32 *entries; /* (start,end) pairs relative to gmif */
} Narc;

static void narc_close(Narc *narc) {
    if (narc->file) fclose(narc->file);
    free(narc->entries);
    memset(narc, 0, sizeof *narc);
}

static int narc_open(Narc *narc, const char *path) {
    memset(narc, 0, sizeof *narc);
    narc->file = fopen(path, "rb");
    if (!narc->file) return 0;
    if (fseek(narc->file, 0, SEEK_END) != 0) goto fail;
    long fileSize = ftell(narc->file);
    if (fileSize < 16 || fseek(narc->file, 0, SEEK_SET) != 0) goto fail;
    u8 header[16];
    if (fread(header, 1, sizeof header, narc->file) != sizeof header || memcmp(header, "NARC", 4) != 0) goto fail;
    for (u32 pos = 16; pos + 8 <= (u32)fileSize;) {
        u8 chunk[8];
        if (fseek(narc->file, (long)pos, SEEK_SET) != 0 || fread(chunk, 1, 8, narc->file) != 8) goto fail;
        u32 size;
        memcpy(&size, chunk + 4, 4);
        if (size < 8 || size > (u32)fileSize - pos) goto fail;
        if (memcmp(chunk, "BTAF", 4) == 0) {
            u8 countBuf[4];
            if (size < 12 || narc->entries || fread(countBuf, 1, 4, narc->file) != 4) goto fail;
            narc->count = countBuf[0] | ((u32)countBuf[1] << 8);
            if (!narc->count || narc->count > (size - 12) / 8) goto fail;
            narc->entries = malloc(narc->count * 8);
            if (!narc->entries) goto fail;
            if (fread(narc->entries, 8, narc->count, narc->file) != narc->count) goto fail;
        } else if (memcmp(chunk, "GMIF", 4) == 0 && narc->entries) {
            narc->gmif = pos + 8;
            narc->dataSize = size - 8;
            return 1;
        }
        pos += size;
    }
fail:
    narc_close(narc);
    return 0;
}

static u8 *narc_member(Narc *narc, u32 index, u32 *outSize) {
    if (index >= narc->count) return NULL;
    u32 start = narc->entries[2 * index], end = narc->entries[2 * index + 1];
    if (end < start || end > narc->dataSize) return NULL;
    u8 *buf = malloc(end - start ? end - start : 1);
    if (!buf) return NULL;
    if (fseek(narc->file, (long)(narc->gmif + start), SEEK_SET) != 0 ||
        (end > start && fread(buf, 1, end - start, narc->file) != end - start)) {
        free(buf);
        return NULL;
    }
    *outSize = end - start;
    return buf;
}

/* Nitro LZ10/LZ11 (the decomp's tools/data/nitro_2d.py algorithm). */
static u8 *lz_decode(const u8 *src, u32 srcSize, u32 *outSize) {
    if (srcSize < 4 || (src[0] != 0x10 && src[0] != 0x11)) {
        u8 *copy = malloc(srcSize ? srcSize : 1);
        if (copy) memcpy(copy, src, srcSize);
        *outSize = srcSize;
        return copy;
    }
    int kind = src[0];
    u32 size = src[1] | (src[2] << 8) | (src[3] << 16);
    u32 cursor = 4;
    if (size == 0) {
        if (srcSize < 8) return NULL;
        memcpy(&size, src + 4, 4);
        cursor = 8;
    }
    u8 *out = malloc(size ? size : 1);
    if (!out) return NULL;
    u32 len = 0;
    while (len < size) {
        if (cursor >= srcSize) goto fail;
        u8 flags = src[cursor++];
        for (int bit = 7; bit >= 0 && len < size; --bit) {
            if (!(flags & (1u << bit))) {
                if (cursor >= srcSize) goto fail;
                out[len++] = src[cursor++];
                continue;
            }
            if (cursor + 2 > srcSize) goto fail;
            unsigned first = src[cursor], second = src[cursor + 1];
            cursor += 2;
            unsigned length, distance;
            if (kind == 0x10) {
                length = (first >> 4) + 3;
                distance = (((first & 15) << 8) | second) + 1;
            } else if (first >> 4 == 0) {
                if (cursor >= srcSize) goto fail;
                unsigned third = src[cursor++];
                length = (((first & 15) << 4) | (second >> 4)) + 0x11;
                distance = (((second & 15) << 8) | third) + 1;
            } else if (first >> 4 == 1) {
                if (cursor + 2 > srcSize) goto fail;
                unsigned third = src[cursor], fourth = src[cursor + 1];
                cursor += 2;
                length = (((first & 15) << 12) | (second << 4) | (third >> 4)) + 0x111;
                distance = (((third & 15) << 8) | fourth) + 1;
            } else {
                length = (first >> 4) + 1;
                distance = (((first & 15) << 8) | second) + 1;
            }
            if (distance > len) goto fail;
            for (unsigned i = 0; i < length && len < size; ++i) {
                out[len] = out[len - distance];
                ++len;
            }
        }
    }
    *outSize = size;
    return out;
fail:
    free(out);
    return NULL;
}

/* A Nitro resource (NCGR/NCLR): LZ-decode and check the section. */
static u8 *resource(const u8 *blob, u32 blobSize, const char *magic, const char *section, u32 *outSize) {
    u8 *raw = lz_decode(blob, blobSize, outSize);
    if (!raw) return NULL;
    if (*outSize < 20 || memcmp(raw, magic, 4) != 0 || memcmp(raw + 16, section, 4) != 0) {
        free(raw);
        return NULL;
    }
    return raw;
}

/* Single-cell 96x96 NCGR -> 96x96 palette indices (extract_floor.py). */
static int single_cell_pixels(const u8 *blob, u32 blobSize, u8 out[96 * 96]) {
    u32 rawSize;
    u8 *raw = resource(blob, blobSize, "RGCN", "RAHC", &rawSize);
    if (!raw) return 0;
    u32 size;
    memcpy(&size, raw + 40, 4);
    if (size != 0x1200 || rawSize < 48 + size) {
        free(raw);
        return 0;
    }
    const u8 *chars = raw + 48;
    /* The four OBJs of a 96x96 single cell, in storage order. */
    static const u8 objs[4][4] = { {0, 0, 64, 64}, {64, 0, 32, 64}, {0, 64, 64, 32}, {64, 64, 32, 32} };
    u8 tiles[144][32];
    unsigned stored = 0;
    for (unsigned o = 0; o < 4; ++o) {
        for (unsigned y = objs[o][1]; y < objs[o][1] + objs[o][3]; y += 8)
            for (unsigned x = objs[o][0]; x < objs[o][0] + objs[o][2]; x += 8) {
                unsigned tiled = (y / 8) * 12 + x / 8;
                memcpy(tiles[tiled], chars + stored * 32, 32);
                ++stored;
            }
    }
    unsigned cursor = 0;
    for (unsigned ty = 0; ty < 96; ty += 8)
        for (unsigned tx = 0; tx < 96; tx += 8)
            for (unsigned y = 0; y < 8; ++y)
                for (unsigned x = 0; x < 8; x += 2) {
                    u8 value = ((const u8 *)tiles)[cursor++];
                    out[(ty + y) * 96 + tx + x] = value & 15;
                    out[(ty + y) * 96 + tx + x + 1] = value >> 4;
                }
    free(raw);
    return 1;
}

static int palette16(const u8 *blob, u32 blobSize, u16 out[16]) {
    u32 rawSize;
    u8 *raw = resource(blob, blobSize, "RLCN", "TTLP", &rawSize);
    if (!raw) return 0;
    u32 size;
    memcpy(&size, raw + 32, 4);
    if (size < 32 || rawSize < 40 + 32) {
        free(raw);
        return 0;
    }
    memcpy(out, raw + 40, 32);
    free(raw);
    return 1;
}

/* One 96x96 view -> a 32x32 frame: crop to the shared union box,
 * nearest-neighbour on palette indices (never colours), bottom-centre
 * anchored. The bob frame is the same frame shifted 1 px up. */
static void convert_view(const u8 *pixels, const int box[4], double scale, int mirror, int bob, u8 frame[32 * 32]) {
    memset(frame, 0, 32 * 32);
    int bw = box[2] - box[0], bh = box[3] - box[1];
    int nw = (int)(bw * scale + 0.5);
    int nh = (int)(bh * scale + 0.5);
    if (nw < 1) nw = 1;
    if (nh < 1) nh = 1;
    int ox = (32 - nw) / 2, oy = 32 - nh - (bob ? 1 : 0);
    for (int y = 0; y < nh; ++y) {
        int sy = box[1] + y * bh / nh;
        for (int x = 0; x < nw; ++x) {
            int sx = box[0] + (mirror ? (nw - 1 - x) * bw / nw : x * bw / nw);
            int dx = ox + x, dy = oy + y;
            if ((unsigned)dx < 32 && (unsigned)dy < 32) frame[dy * 32 + dx] = pixels[sy * 96 + sx];
        }
    }
}

static void sprite_bbox(const u8 *pixels, int box[4]) {
    box[0] = 96; box[1] = 96; box[2] = 0; box[3] = 0;
    for (int i = 0; i < 96 * 96; ++i) {
        if (!pixels[i]) continue;
        int x = i % 96, y = i / 96;
        if (x < box[0]) box[0] = x;
        if (y < box[1]) box[1] = y;
        if (x + 1 > box[2]) box[2] = x + 1;
        if (y + 1 > box[3]) box[3] = y + 1;
    }
}

/* Build the 256x32 controller-14 strip for a floor species from the
 * user's own ROM filesystem. Returns 1 on success. */
static int PbW2_FollowerLoadFloor(u16 species, u8 form, u8 sex) {
    Narc pokegra = {0}, personal = {0};
    int ok = 0;
    u8 *frontMember = NULL, *backMember = NULL, *palMember = NULL, *shinyMember = NULL, *recMember = NULL;
    u8 *front = malloc(96 * 96), *back = malloc(96 * 96);
    if (!front || !back) goto done;
    if (!narc_open(&pokegra, FOL_POKEGRA_PATH)) {
        Log_Line("FOL", "pokegra narc open failed (%s)", FOL_POKEGRA_PATH);
        goto done;
    }
    if (!narc_open(&personal, FOL_PERSONAL_PATH)) {
        Log_Line("FOL", "personal narc open failed");
        goto done;
    }
    u32 recSize;
    recMember = narc_member(&personal, species, &recSize);
    if (!recMember || recSize < 0x22) goto done;
    u16 spriteOffset;
    memcpy(&spriteOffset, recMember + 0x1E, 2);
    u8 formCount = recMember[0x20];
    u8 flags = recMember[0x21];
    int paletteForms = (flags & 0x80) != 0, noFlip = (flags & 0x40) != 0;
    if (form >= formCount) goto done;
    u32 base, palBase = 0;
    if (form == 0 || paletteForms) {
        base = (u32)species * 20;
        if (paletteForms && form) palBase = 0x3AB9 + (spriteOffset + form - 1) * 2;
    } else {
        base = 0x3584 + (spriteOffset + form - 1) * 20;
    }
    u32 frontSlot = base + (sex == 1 ? 1 : 0), backSlot = base + 9 + (sex == 1 ? 1 : 0);
    u32 fSize, bSize, pSize, sSize;
    frontMember = narc_member(&pokegra, frontSlot, &fSize);
    if (sex == 1 && (!frontMember || fSize == 0)) {
        free(frontMember);
        frontMember = narc_member(&pokegra, base, &fSize);
        backSlot = base + 9;
    }
    backMember = narc_member(&pokegra, backSlot, &bSize);
    if (!frontMember || !backMember) goto done;
    if (palBase) {
        palMember = narc_member(&pokegra, palBase, &pSize);
        shinyMember = narc_member(&pokegra, palBase + 1, &sSize);
    } else {
        palMember = narc_member(&pokegra, base + 18, &pSize);
        shinyMember = narc_member(&pokegra, base + 19, &sSize);
    }
    if (!palMember || !shinyMember) goto done;
    if (!single_cell_pixels(frontMember, fSize, front) || !single_cell_pixels(backMember, bSize, back)) goto done;
    if (!palette16(palMember, pSize, s_stripPalNormal) || !palette16(shinyMember, sSize, s_stripPalShiny)) goto done;
    {
        int fb[4], bb[4], uni[4];
        sprite_bbox(front, fb);
        sprite_bbox(back, bb);
        if (fb[2] == 0 || bb[2] == 0) goto done;
        uni[0] = fb[0] < bb[0] ? fb[0] : bb[0];
        uni[1] = fb[1] < bb[1] ? fb[1] : bb[1];
        uni[2] = fb[2] > bb[2] ? fb[2] : bb[2];
        uni[3] = fb[3] > bb[3] ? fb[3] : bb[3];
        double scale = 32.0 / (uni[2] - uni[0]);
        double scaleY = 32.0 / (uni[3] - uni[1]);
        if (scaleY < scale) scale = scaleY;
        if (scale > 2.0) scale = 2.0;
        /* Frame order (controller 14): up, down, right, left pairs;
         * frame 2 of each pair is the 1 px bob. Sides are the front
         * (right mirrored unless the species is noFlip). */
        u8 frames[8][32 * 32];
        convert_view(back, uni, scale, 0, 0, frames[0]);
        convert_view(back, uni, scale, 0, 1, frames[1]);
        convert_view(front, uni, scale, 0, 0, frames[2]);
        convert_view(front, uni, scale, 0, 1, frames[3]);
        convert_view(front, uni, scale, !noFlip, 0, frames[4]);
        convert_view(front, uni, scale, !noFlip, 1, frames[5]);
        convert_view(front, uni, scale, 0, 0, frames[6]);
        convert_view(front, uni, scale, 0, 1, frames[7]);
        memset(s_stripIndices, 0, sizeof s_stripIndices);
        for (unsigned f = 0; f < 8; ++f)
            for (unsigned i = 0; i < 32 * 32; ++i) {
                unsigned at = f * 32 + (i % 32) + (i / 32) * 256;
                u8 index = frames[f][i] & 15;
                if (at & 1) s_stripIndices[at / 2] |= index << 4;
                else s_stripIndices[at / 2] |= index;
            }
    }
    ok = 1;
done:
    free(frontMember);
    free(backMember);
    free(palMember);
    free(shinyMember);
    free(recMember);
    free(front);
    free(back);
    narc_close(&pokegra);
    narc_close(&personal);
    return ok;
}

/* ----------------- credited fan tier (build-time pack) ----------------- */
/* followers_fan.bin (written by the builder's fan_sprites.py) holds one
 * directory entry per (species, form): u16 species, u8 form, u8 reserved,
 * u32 normal record offset, u32 shiny record offset. A record is a u8
 * frame size (32 or 64) followed by a floor-format strip -- 8 frames of
 * 4bpp indices in s_stripIndices' own layout -- and its 16-colour RGB555
 * palette. The pack carries a separate strip per shininess (its shiny
 * art is not a palette swap), so the record for the lead's own shininess
 * is loaded and its palette registered in both palette slots. Sex is not
 * keyed: the pack has one gender's art for the three gender-variant
 * species. Any failure -- no file, bad header, species/form absent --
 * returns 0 and the runtime floor conversion runs, unchanged. */
#define FOL_FAN_PATH FOL_SD_DIR "/followers_fan.bin"

static int PbW2_FollowerLoadFan(u16 species, u8 form, int shiny) {
    FILE *file = fopen(FOL_FAN_PATH, "rb");
    if (!file) return 0;
    int ok = 0;
    u8 header[8];
    if (fread(header, 1, sizeof header, file) != sizeof header || memcmp(header, "PBFN", 4) != 0) goto done;
    {
        unsigned version = header[4] | ((unsigned)header[5] << 8);
        unsigned count = header[6] | ((unsigned)header[7] << 8);
        if (version != 1 || count == 0 || count > 256) goto done;
        /* The directory follows the header. Read once per cold lookup
         * instead of seeking on SD for every species we skip. */
        static u8 directory[256][12];
        if (fread(directory, 12, count, file) != count) goto done;
        for (unsigned i = 0; i < count; ++i) {
            const u8 *dir = directory[i];
            u32 offset;
            u8 frameSizeByte;
            u16 palette[16];
            unsigned bytes;
            if ((dir[0] | ((unsigned)dir[1] << 8)) != species || dir[2] != form) continue;
            memcpy(&offset, dir + (shiny ? 8 : 4), 4);
            if (fseek(file, (long)offset, SEEK_SET) != 0) goto done;
            if (fread(&frameSizeByte, 1, 1, file) != 1) goto done;
            if (frameSizeByte != 32 && frameSizeByte != 64) goto done;
            bytes = 4u * frameSizeByte * frameSizeByte;
            if (fread(s_stripIndices, 1, bytes, file) != bytes ||
                fread(palette, 2, 16, file) != 16) goto done;
            memcpy(s_stripPalNormal, palette, sizeof palette);
            memcpy(s_stripPalShiny, palette, sizeof palette);
            s_frameSize = frameSizeByte;
            ok = 1;
            break;
        }
    }
done:
    fclose(file);
    return ok;
}

static u16 little16(const u8 *bytes) {
    return bytes[0] | ((u16)bytes[1] << 8);
}

static u32 little32(const u8 *bytes) {
    return little16(bytes) | ((u32)little16(bytes + 2) << 16);
}

static u8 *read_member(const char *path, unsigned index, u32 *size) {
    Narc archive;
    if (!narc_open(&archive, path)) return NULL;
    u8 *member = narc_member(&archive, index, size);
    narc_close(&archive);
    return member;
}

static bool native_actor(u16 species, u8 form, u8 sex, FieldActorConfig *config) {
    u32 size;
    u8 *member = read_member(FOL_TPOKE_PATH, 0, &size);
    if (!member) return false;
    u8 *entries = lz_decode(member, size, &size);
    free(member);
    if (!entries) return false;

    unsigned uid = 0;
    for (unsigned i = 0; i + 8 <= size; i += 8) {
        const u8 *entry = entries + i;
        unsigned entrySex = little16(entry + 2);
        if (little16(entry) == species && (entrySex == 2 || entrySex == sex) && little16(entry + 4) == form) {
            uid = little16(entry + 6);
            break;
        }
    }
    free(entries);
    if (!uid) return false;

    member = read_member(FOL_ACTORS_PATH, 0, &size);
    if (!member) return false;
    bool found = false;
    if (size >= 4) {
        u32 records = little32(member);
        if (records <= (size - 4) / sizeof(*config)) {
            const u8 *record = member + 4;
            for (unsigned i = 0; i < records; ++i, record += sizeof(*config)) {
                if (little16(record) == uid) {
                    memcpy(config, record, sizeof(*config));
                    found = true;
                    break;
                }
            }
        }
    }
    free(member);
    return found;
}

static bool decode_field_strip(const u8 *data, u32 bytes, unsigned side, unsigned controller) {
    /* BTX0's TEX0 offset table and texture dictionary are the same
     * layout used by tools/data/field_actor_data.py. */
    if (bytes < 20 || memcmp(data, "BTX0", 4)) return false;
    unsigned block = little32(data + 16);
    if (block > bytes || bytes - block < 0x44 || memcmp(data + block, "TEX0", 4)) return false;
    const u8 *tex = data + block;
    unsigned span = little32(tex + 4);
    if (span > bytes - block || span < 0x44) return false;
    unsigned texels = little32(tex + 20), palette = little32(tex + 56);
    if (texels > span || palette > span || span - palette < 32) return false;
    unsigned expected = controller == 13 ? 6 : 8;
    unsigned count = tex[0x3d];
    unsigned records = 0x3c + 8 + 4 * (count + 1) + 4;
    if (count != expected || records > span || 8 * count > span - records) return false;

    const u8 *frames[8];
    for (unsigned i = 0; i < count; ++i) {
        unsigned params = little32(tex + records + 8 * i);
        unsigned dimensions = little32(tex + records + 8 * i + 4);
        unsigned offset = (params & 0xffffu) * 8;
        if (((params >> 26) & 7) != GX_TEXFMT_PLTT16 || (dimensions & 0x7ff) != side ||
            ((dimensions >> 11) & 0x7ff) != side || offset > span - texels ||
            side * side / 2 > span - texels - offset) return false;
        frames[i] = tex + texels + offset;
    }

    /* Use the existing up/down/right/left strip order. Controller 13
     * draws the right side by mirroring its left-side frames. */
    for (unsigned y = 0; y < side; ++y) {
        for (unsigned i = 0; i < 8; ++i) {
            bool flip = controller == 13 && (i == 4 || i == 5);
            unsigned sourceFrame = i;
            if (i >= 6 || flip) sourceFrame = 4 + (i & 1);
            else if (i >= 4) sourceFrame = i + 2;
            const u8 *src = frames[sourceFrame] + y * side / 2;
            u8 *dst = s_stripIndices + (y * 8 + i) * side / 2;
            if (!flip) {
                memcpy(dst, src, side / 2);
                continue;
            }
            for (unsigned x = 0; x < side / 2; ++x) {
                u8 pair = src[side / 2 - 1 - x];
                dst[x] = (pair >> 4) | (pair << 4);
            }
        }
    }
    for (unsigned i = 0; i < 16; ++i)
        s_stripPalNormal[i] = s_stripPalShiny[i] = little16(tex + palette + 2 * i);
    return true;
}

static int PbW2_FollowerLoadNative(u16 species, u8 form, u8 sex) {
    FieldActorConfig config;
    if (!native_actor(species, form, sex, &config) || config.entityType != 1 ||
        (config.spriteControllerType != 13 && config.spriteControllerType != 14) ||
        (config.billboardSize != ACTOR_BILLBOARD_SIZE_32 && config.billboardSize != ACTOR_BILLBOARD_SIZE_64)) return 0;
    unsigned side = config.billboardSize == ACTOR_BILLBOARD_SIZE_64 ? 64 : 32;
    u32 size;
    u8 *data = read_member(FOL_GRAPHICS_PATH, config.rscIndices.res1, &size);
    if (!data) return 0;
    bool ok = decode_field_strip(data, size, side, config.spriteControllerType);
    free(data);
    if (ok) s_frameSize = side;
    return ok;
}

static FieldWalker s_walker;

void PbW2_FollowerCheckSlot(unsigned slot, unsigned pid, int eligible) {
    FieldNotes_CheckWalker(&s_walker, slot, pid, eligible);
}

unsigned PbW2_FollowerPinned(void) {
    if (s_walker.slot && (s_walker.configured != PbW2_ConfigGetInt("follower_slot", 0) ||
        !PbW2_ConfigGetBool("field_notes", false) || !PbW2_ConfigGetBool("follower", true)))
        s_walker.slot = 0;
    return s_walker.slot;
}

void PbW2_FollowerChoose(unsigned slot, unsigned pid) {
    if (slot >= PBW2_FOLLOWER_PARTY_SLOTS) return;
    s_walker = (FieldWalker){PbW2_FollowerPinned() == slot + 1 ? 0 : slot + 1, pid,
                             PbW2_ConfigGetInt("follower_slot", 0)};
}

unsigned PbW2_FollowerEffectiveSlot(const PbW2FollowerFeed *feed) {
    unsigned lead = feed->leadSlot;
    int want = (int)PbW2_FollowerPinned();
    if (!want) want = PbW2_ConfigGetInt("follower_slot", 0);
    if (want >= 1 && want <= (int)PBW2_FOLLOWER_PARTY_SLOTS) {
        unsigned i = (unsigned)(want - 1);
        const PbW2FollowerPartySlot *s = &feed->party[i];
        if (s->present && !s->egg && s->hp != 0) return i;
    }
    return lead;
}

/* The wild slot number changes when a companion joins or a group
 * respawns. Keep six decoded strips on the game side, never pointers
 * into renderer storage. Slot zero uses the scratch strip to measure
 * the follower's height, so it always follows the original path. */
typedef struct {
    u8 indices[sizeof s_stripIndices];
    u16 palette[16];
    u16 species;
    u8 form, sex, shiny, side;
} WildStrip;

static WildStrip s_recent[6];
static unsigned s_nextStrip, s_stripHits, s_stripMisses;

unsigned PbW2_LoadFieldSprite(unsigned slot, u16 species, u8 form, u8 sex, BOOL shiny) {
    enum PbW2FollowerTier tier = PbW2_FollowerCoverage(species, form, sex);
    if (tier == TIER_NONE || slot >= PBW2_FIELD_SPRITE_SLOTS) return 0;
    if (slot) {
        for (unsigned i = 0; i < sizeof s_recent / sizeof s_recent[0]; ++i) {
            const WildStrip *strip = &s_recent[i];
            if (strip->side && strip->species == species && strip->form == form &&
                strip->sex == sex && strip->shiny == !!shiny) {
                PbW2_G3SetFieldSprite(slot, strip->indices, strip->palette, strip->side);
                if ((++s_stripHits & 7u) == 1)
                    Log_Line("WILD", "sprite cache hits=%u misses=%u", s_stripHits, s_stripMisses);
                return strip->side;
            }
        }
        ++s_stripMisses;
    }
    if (!(tier == TIER_NATIVE_TPOKE && !shiny && PbW2_FollowerLoadNative(species, form, sex)) &&
        !PbW2_FollowerLoadFan(species, form, shiny)) {
        s_frameSize = 32;
        if (!PbW2_FollowerLoadFloor(species, form, sex)) return 0;
    }
    const u16 *palette = shiny ? s_stripPalShiny : s_stripPalNormal;
    if (slot) {
        WildStrip *strip = &s_recent[s_nextStrip++ % (sizeof s_recent / sizeof s_recent[0])];
        strip->species = species;
        strip->form = form;
        strip->sex = sex;
        strip->shiny = !!shiny;
        strip->side = s_frameSize;
        memcpy(strip->indices, s_stripIndices, 4u * s_frameSize * s_frameSize);
        memcpy(strip->palette, palette, sizeof strip->palette);
    }
    PbW2_G3SetFieldSprite(slot, s_stripIndices, palette, s_frameSize);
    return s_frameSize;
}

/* Resolve the selected Pokémon to a registered strip, on change
 * only. Returns 1 when a sprite is ready to draw. */
static int follower_resolve_sprite(const PbW2FollowerPartySlot *lead) {
    if (s_fol.loaded && s_fol.species == lead->species && s_fol.form == lead->form &&
        s_fol.sex == lead->sex && s_fol.shiny == (lead->shiny != 0)) {
        return 1;
    }
    if (s_fol.failedSpecies == (int)lead->species && s_fol.shiny == (lead->shiny != 0) && s_fol.form == lead->form && s_fol.sex == lead->sex) {
        return 0;
    }
    s_followerSide = PbW2_LoadFieldSprite(0, lead->species, lead->form, lead->sex, lead->shiny);
    s_fol.species = lead->species;
    s_fol.form = lead->form;
    s_fol.sex = lead->sex;
    s_fol.shiny = lead->shiny != 0;
    if (!s_followerSide) {
        s_fol.loaded = 0;
        s_fol.failedSpecies = (int)lead->species;
        Log_Line("FOL", "species %u: no sprite loaded (stays in its Ball)", lead->species);
        return 0;
    }
    s_fol.failedSpecies = -1;
    /* Measure the strip's content height once, here, while the shared
     * decode buffer still holds the follower's strip (wild sprites
     * reuse it later): the first row with a visible texel in either
     * down-facing frame (frames 2-3), counted up from the frame's
     * feet. Index 0 is transparent. */
    unsigned side = s_followerSide;
    s_stripContentH = 0;
    for (int frame = 2; frame < 4; ++frame) {
        for (unsigned y = 0; y < side; ++y) {
            int any = 0;
            for (unsigned x = 0; x < side && !any; ++x) {
                unsigned i = y * (8 * side) + frame * side + x;
                any = ((s_stripIndices[i / 2] >> (4 * (i & 1))) & 15) != 0;
            }
            if (any) {
                if (side - y > s_stripContentH) s_stripContentH = side - y;
                break;
            }
        }
    }
    s_fol.loaded = 1;
    Log_Line("FOL", "follower species %u form %u sex %u shiny %d -> strip registered",
             lead->species, lead->form, lead->sex, s_fol.shiny);
    return 1;
}

/* ----------------- Behaviour Stage 2 helpers (SS5B) ----------------- */
/* The hop language: every behaviour arc is a parabola over its own
 * window, in world units. Ledge and catch-up arcs ride the step's
 * own progress in the draw below; emote and ball-pop arcs run on
 * their own clocks here. No new rendering surface, no new assets --
 * the follower's body language is the emote channel. */
static fx32 fol_parabola(unsigned p, unsigned len, fx32 height) {
    if (p >= len || len == 0) return 0;
    return (fx32)(((s64)4 * (s64)p * (s64)(len - p) * (s64)height) / ((s64)len * (s64)len));
}

static unsigned fol_emote_duration(int kind) {
    switch (kind) {
    case PBW2_FOL_EMOTE_HAPPY:
    case PBW2_FOL_EMOTE_FIND:
        return 32;
    case PBW2_FOL_EMOTE_EXCITED:
    case PBW2_FOL_EMOTE_WORRIED:
        return 24;
    default:
        return 16; /* CALM */
    }
}

static fx32 fol_emote_offset(void) {
    unsigned total = fol_emote_duration(s_fol.emoteKind);
    unsigned phase = total - s_fol.emoteT; /* 0..total-1 while running */
    switch (s_fol.emoteKind) {
    case PBW2_FOL_EMOTE_HAPPY: /* two hops */
        return fol_parabola(phase % 16, 16, 3 * FX32_ONE);
    case PBW2_FOL_EMOTE_EXCITED: /* two fast, higher hops */
        return fol_parabola(phase % 12, 12, 4 * FX32_ONE);
    case PBW2_FOL_EMOTE_WORRIED: /* one slow, low hop */
        return fol_parabola(phase, 24, 3 * FX32_ONE / 2);
    case PBW2_FOL_EMOTE_FIND: /* hop, pause, hop -- presenting */
        if (phase < 12) return fol_parabola(phase, 12, 3 * FX32_ONE);
        if (phase < 20) return 0;
        return fol_parabola(phase - 20, 12, 3 * FX32_ONE);
    default: /* CALM: one small hop */
        return fol_parabola(phase, 16, 2 * FX32_ONE);
    }
}

void PbW2_FollowerCheer(void) {
    if (!s_fol.valid || s_fol.emoteT) return;
    s_fol.emoteKind = PBW2_FOL_EMOTE_HAPPY;
    s_fol.emoteT = fol_emote_duration(PBW2_FOL_EMOTE_HAPPY);
}

/* Grass tile classes (field/map/fieldmap.h), for find arming. */
static int fol_is_grass(u16 tileClass) {
    return tileClass == 0x04 || tileClass == 0x05 || tileClass == 0x06 || tileClass == 0x07 ||
           tileClass == 0x08 || tileClass == 0x09 || tileClass == 0x21 || tileClass == 0x22 ||
           tileClass == 0x24;
}

/* ------------------------- draw ------------------------- */

static void follower_reset_trail(const PbW2FollowerFeed *feed) {
    s_fol.valid = 0;
    s_fol.moving = 0;
    s_fol.idleFrames = 0;
    s_fol.hopKind = 0;
    s_fol.px = feed->gridX;
    s_fol.pz = feed->gridZ;
    s_fol.ppos = feed->worldPos;
    s_fol.lpos = feed->worldPos;
    s_fol.lastPos = feed->worldPos;
}

/* Whistle uses the normal reaction and cooldown. No synthetic pad
 * presses, actor movement, collision overrides or delayed map actions. */
int PbW2_FollowerCall(Field *field, unsigned slot) {
    const PbW2FollowerFeed *feed = &g_PbW2FollowerFeed;
    if (!feed->valid || feed->storyPartner || feed->scriptOwnsField || feed->exState != EXSTATE_NONE ||
        slot >= PBW2_FOLLOWER_PARTY_SLOTS || slot != PbW2_FollowerEffectiveSlot(feed) ||
        !s_fol.valid || s_fol.moving || s_fol.idleFrames < 3 || s_fol.talkCooldown ||
        s_fol.mapGeneration != feed->mapGeneration || s_fol.zone != feed->zoneId ||
        !s_fol.seenValid || s_fol.seenSlot != slot) return 0;
    const PbW2FollowerPartySlot *partner = &feed->party[slot];
    if (!partner->present || partner->egg || !partner->hp || partner->species != s_fol.species ||
        partner->form != s_fol.form) return 0;
    s_fol.emoteKind = PbW2_FollowerBehaviourTalk(feed, partner, PbW2_FollowerTerrainClass(field, &s_fol.cur),
                                                 s_fol.healedPending, s_fol.findPending);
    s_fol.healedPending = s_fol.findPending = 0;
    s_fol.emoteT = fol_emote_duration(s_fol.emoteKind);
    PokeVoice_Play(s_fol.species, s_fol.form, 64, 0, 0, 0, 0, NULL);
    s_fol.talkCooldown = 90;
    return 1;
}

void PbW2_FollowerDraw(Field *field) {
    /* The config store caches reads in RAM, so this is a cheap
     * per-frame check and an in-menu toggle lands the moment the
     * menu closes and writes the key through. */
    static int s_cfg = -1;
    int cfg = PbW2_ConfigGetBool("follower", true) ? 1 : 0;
    if (cfg != s_cfg) {
        s_cfg = cfg;
        Log_Line("FOL", "follower=%d", s_cfg);
    }
    if (!s_cfg) {
        s_walker.slot = 0;
        follower_reset_trail(&g_PbW2FollowerFeed);
        s_fol.hiddenFrames = 0;
        s_fol.seenValid = 0;
        return;
    }
    const PbW2FollowerFeed *feed = &g_PbW2FollowerFeed;
    if (!feed->valid) {
        follower_reset_trail(feed);
        s_fol.hiddenFrames++;
        return;
    }
    /* Reset the trail even when a reload keeps the same zone ID. */
    if (feed->zoneId != s_fol.zone || feed->mapGeneration != s_fol.mapGeneration) {
        s_fol.zone = feed->zoneId;
        s_fol.mapGeneration = feed->mapGeneration;
        follower_reset_trail(feed);
        s_fol.hiddenFrames = 15;
        return;
    }
    if (feed->exState != EXSTATE_NONE || feed->scriptOwnsField || feed->storyPartner) {
        follower_reset_trail(feed);
        s_fol.hiddenFrames++;
        return;
    }
    unsigned slot = PbW2_FollowerEffectiveSlot(feed);
    if (slot >= PBW2_FOLLOWER_PARTY_SLOTS || !feed->party[slot].present || feed->party[slot].egg ||
        feed->party[slot].hp == 0) {
        s_fol.seenValid = 0;
        follower_reset_trail(feed);
        s_fol.hiddenFrames++;
        return;
    }
    const PbW2FollowerPartySlot *partner = &feed->party[slot];
    if (!follower_resolve_sprite(partner)) {
        follower_reset_trail(feed);
        s_fol.hiddenFrames++;
        return;
    }

    /* Breadcrumb trail (Platinum model): on a tile change the
     * follower walks to the tile the player just left. */
    VecFx32 pos = feed->worldPos;
    int x = feed->gridX, z = feed->gridZ;

    /* ---- Behaviour Stage 2 bookkeeping (SS5B; port RAM only) ---- */
    /* Idle: the player standing still in a walk state. */
    if (pos.x == s_fol.lastPos.x && pos.z == s_fol.lastPos.z) s_fol.idleFrames++;
    else s_fol.idleFrames = 0;
    s_fol.lastPos = pos;
    /* Heal transition (SS5B.2: derivable from the party snapshot,
     * no game hook): the lead was hurt or statused at the last
     * snapshot and is now fully healed, with a real HP jump. The
     * next talk is the healed reaction, and the respawn below pops
     * with a happy emote -- the Pokemon Center moment. */
    if (!s_fol.seenValid || s_fol.seenSlot != slot || s_fol.seenSpecies != partner->species) {
        s_fol.healedPending = 0;
        s_fol.findPending = 0;
        s_fol.grassSteps = 0;
        s_fol.emoteT = 0;
        s_fol.talkCooldown = 0;
    } else if ((s_fol.seenHp < s_fol.seenMaxHp || s_fol.seenStatus != 0) &&
               partner->maxHp > 0 && partner->hp == partner->maxHp && partner->status == 0 &&
               partner->hp - s_fol.seenHp >= partner->maxHp / 4) {
        s_fol.healedPending = 1;
        Log_Line("FOL", "heal transition seen (species %u) -- healed reaction armed", partner->species);
    }
    s_fol.seenHp = partner->hp;
    s_fol.seenMaxHp = partner->maxHp;
    s_fol.seenStatus = partner->status;
    s_fol.seenSpecies = partner->species;
    s_fol.seenSlot = (u8)slot;
    s_fol.seenValid = 1;
    /* An idle player can get the follower back without leaving the tile.
     * Retry periodically if the surrounding tiles are occupied. */
    VecFx32 returnPos;
    if (!s_fol.valid && s_fol.idleFrames >= 25 && (s_fol.idleFrames - 25) % 15 == 0 &&
        PbW2_FollowerFindReturnTile(field, &returnPos)) {
        s_fol.cur = returnPos;
        s_fol.from = returnPos;
        s_fol.to = returnPos;
        s_fol.steps = 1;
        s_fol.dir = feed->faceDir <= DIR_RIGHT ? (int)feed->faceDir : s_fol.dir;
        s_fol.valid = 1;
        s_fol.popT = 0; /* ball pop on the way back in */
        s_fol.px = x;
        s_fol.pz = z;
        s_fol.lpos = pos;
        if (s_fol.healedPending) {
            s_fol.emoteKind = PBW2_FOL_EMOTE_HAPPY;
            s_fol.emoteT = fol_emote_duration(PBW2_FOL_EMOTE_HAPPY);
        }
        Log_Line("FOL", "respawn beside idle player (hidden %u frames)", s_fol.hiddenFrames);
    }

    if (x != s_fol.px || z != s_fol.pz) {
        int dx = x - s_fol.px, dz = z - s_fol.pz;
        int ad = (dx < 0 ? -dx : dx) + (dz < 0 ? -dz : dz);
        if (ad > 2 || (dx && dz)) {
            follower_reset_trail(feed);
            s_fol.hiddenFrames = 15;
            return;
        } else {
            VecFx32 left = s_fol.ppos; /* where the player just stood */
            int wasMoving = s_fol.moving; /* previous step unfinished = it fell behind */
            if (!s_fol.valid) {
                s_fol.cur = left;
                s_fol.valid = 1;
                /* Ball pop when returning from a real absence
                 * (door / warp / bike / script), not on the very
                 * first seed of a trail. */
                s_fol.popT = s_fol.hiddenFrames >= 15 ? 0 : 18;
            }
            s_fol.from = s_fol.cur;
            s_fol.to = left;
            s_fol.steps = ad;
            /* Hop language: a two-tile step is a ledge (SS5) and
             * gets the big arc; a step that starts before the last
             * one finished is the catch-up hop (SS5B.1). */
            s_fol.hopKind = ad == 2 ? 1 : (wasMoving ? 2 : 0);
            /* Find arming (SS5B.1): a long walk through grass can
             * arm one find reaction, delivered on the next talk.
             * Reaction event only -- port RAM, never a bag write. */
            if (fol_is_grass(PbW2_FollowerTerrainClass(field, &left))) {
                if (++s_fol.grassSteps >= 90) {
                    s_fol.findPending = 1;
                    s_fol.grassSteps = 0;
                }
            } else {
                s_fol.grassSteps = 0;
            }
            fx32 mdx = s_fol.to.x - s_fol.from.x, mdz = s_fol.to.z - s_fol.from.z;
            if (fol_abs(mdx) > 3 * TILE_FX || fol_abs(mdz) > 3 * TILE_FX) s_fol.from = s_fol.to;
            mdx = s_fol.to.x - s_fol.from.x;
            mdz = s_fol.to.z - s_fol.from.z;
            if (mdx || mdz) {
                s_fol.dir = fol_abs(mdx) >= fol_abs(mdz) ? (mdx < 0 ? DIR_LEFT : DIR_RIGHT)
                                                        : (mdz < 0 ? DIR_UP : DIR_DOWN);
            } else {
                s_fol.dir = dz < 0 ? DIR_UP : dz > 0 ? DIR_DOWN : dx < 0 ? DIR_LEFT : DIR_RIGHT;
            }
            s_fol.lpos = left;
        }
        s_fol.px = x;
        s_fol.pz = z;
    }
    s_fol.ppos = pos;
    if (!s_fol.valid) return;

    /* Standing still (turning in place) turns the follower too. */
    if (s_fol.from.x == s_fol.to.x && s_fol.from.z == s_fol.to.z) {
        s_fol.dir = feed->faceDir <= DIR_RIGHT ? (int)feed->faceDir : s_fol.dir;
    }

    /* Talk-to (SS5B.1): the player is idle, facing the follower's
     * tile, and pressed A this frame (the feed publishes the pad
     * edge). The follower turns to face the player, plays its cry
     * through the game's own cry call, hops its emote, and the
     * reaction module stages the port-authored line. The game
     * itself finds no actor on that tile, so nothing else consumes
     * the press. Port overlay only: no state change anywhere. */
    if (s_fol.talkCooldown) s_fol.talkCooldown--;
    if ((feed->pressedKeys & PBW2_PAD_A) && s_fol.talkCooldown == 0 && s_fol.idleFrames >= 3 && !s_fol.moving) {
        int fx = x, fz = z;
        if (feed->faceDir == DIR_UP) fz -= 1;
        else if (feed->faceDir == DIR_DOWN) fz += 1;
        else if (feed->faceDir == DIR_LEFT) fx -= 1;
        else if (feed->faceDir == DIR_RIGHT) fx += 1;
        if (fx == (int)(s_fol.cur.x / TILE_FX) && fz == (int)(s_fol.cur.z / TILE_FX)) {
            u16 terrain = PbW2_FollowerTerrainClass(field, &s_fol.cur);
            int emote = PbW2_FollowerBehaviourTalk(feed, partner, terrain, s_fol.healedPending, s_fol.findPending);
            s_fol.healedPending = 0;
            s_fol.findPending = 0;
            s_fol.emoteKind = emote;
            s_fol.emoteT = fol_emote_duration(emote);
            if (feed->faceDir <= DIR_RIGHT) s_fol.dir = (int)feed->faceDir ^ 1;
            PokeVoice_Play(s_fol.species, s_fol.form, 64, 0, 0, 0, 0, NULL);
            s_fol.talkCooldown = 90;
            Log_Line("FOL", "talk: species %u emote %d", s_fol.species, emote);
        }
    }

    /* Interpolate by the player's own step progress. */
    fx32 done = fol_abs(pos.x - s_fol.lpos.x) + fol_abs(pos.z - s_fol.lpos.z);
    fx32 len = s_fol.steps * TILE_FX;
    fx32 t = len > 0 ? (fx32)(((s64)done << 12) / len) : FX32_ONE;
    if (t > FX32_ONE) t = FX32_ONE;
    if (t < 0) t = 0;
    s_fol.moving = t < FX32_ONE && (s_fol.from.x != s_fol.to.x || s_fol.from.z != s_fol.to.z);
    s_fol.cur.x = s_fol.from.x + (fx32)(((s64)(s_fol.to.x - s_fol.from.x) * t) >> 12);
    s_fol.cur.y = s_fol.from.y + (fx32)(((s64)(s_fol.to.y - s_fol.from.y) * t) >> 12);
    s_fol.cur.z = s_fol.from.z + (fx32)(((s64)(s_fol.to.z - s_fol.from.z) * t) >> 12);
    if (!s_fol.moving) s_fol.from = s_fol.cur;
    /* Never stand on the player (first frame after a reversal). */
    if (fol_abs(s_fol.cur.x - pos.x) < 4 * FX32_ONE && fol_abs(s_fol.cur.z - pos.z) < 4 * FX32_ONE && !s_fol.moving) return;
    s_fol.anim++;

    /* Behaviour Stage 2 arcs: ledge / catch-up hops ride this
     * step's progress t; emote and ball-pop arcs run on their own
     * clocks. The largest arc wins, so a talking follower that is
     * also mid-ledge never gets two lifts stacked. */
    fx32 yOff = 0;
    if (s_fol.hopKind && s_fol.moving) {
        fx32 par = (fx32)(((s64)4 * t * (FX32_ONE - t)) >> 12); /* 0..FX32_ONE */
        fx32 off = (fx32)(((s64)(s_fol.hopKind == 1 ? 5 * FX32_ONE : 3 * FX32_ONE) * par) >> 12);
        if (off > yOff) yOff = off;
    }
    if (s_fol.emoteT) {
        fx32 off = fol_emote_offset();
        if (off > yOff) yOff = off;
        s_fol.emoteT--;
    }
    if (s_fol.popT < 18) {
        fx32 off = fol_parabola(s_fol.popT, 18, 3 * FX32_ONE);
        if (off > yOff) yOff = off;
    }

    /* Draw a bottom-centred quad at the follower's feet, sized like the
     * game's own billboards (below). The strip stores up, down, right
     * and left frame pairs. */
    static const int kFrameBase[4] = { 0, 2, 6, 4 }; /* DIR_UP, DOWN, LEFT, RIGHT */
    int dir = s_fol.dir & 3;
    int frame = kFrameBase[dir] + ((s_fol.anim >> (s_fol.moving ? 3 : 4)) & 1);
    VecFx32 centre = s_fol.cur;
    /* Gap push-back (Platinum's follower_gap, adapted): a sprite drawn
     * at native size still reaches over the player when it stands one
     * tile behind, worst north of the player where it rises over the
     * player's head. Push the DRAW position (never the trail or logic
     * position) away from the player along the follow direction.
     * Platinum's magnitudes are texels; B2W2 draws a texel at 7/8
     * world units (the billboard scale below), so texel pushes scale
     * by 7/8. Where Platinum hardcodes a big/tall species list, this
     * measures the registered strip instead: a sprite filling at
     * least 3/4 of its frame height earns the extra push. */
    {
        fx32 ddx = s_fol.cur.x - pos.x, ddz = s_fol.cur.z - pos.z;
        int north = ddz < -2 * FX32_ONE && fol_abs(ddx) <= fol_abs(ddz);
        int big = s_stripContentH * 4 >= s_followerSide * 3;
        int g = (s_followerSide == 64 ? (north ? 12 : 8) : (north ? 8 : 4)) + (big ? 8 : 0);
        fx32 push = (fx32)(((s64)g * 7 * FX32_ONE) / 8);
        if (ddx > 2 * FX32_ONE) centre.x += push;
        else if (ddx < -2 * FX32_ONE) centre.x -= push;
        if (ddz > 2 * FX32_ONE) centre.z += push;
        else if (ddz < -2 * FX32_ONE) centre.z -= push;
    }
    /* The game's billboard actors (src/gfl/billboard.c, field scene in
     * field_actor_billboard.c) draw an N-texel face at BILLBOARD_SCALES
     * N/16 times the 7.0 scene scale across a 2-unit quad: N * 7/8
     * world units. One world unit per texel (the old code) rendered
     * every follower 8/7 the size of the game's own actor for the same
     * frame — and floor-tier battle art is fitted edge-to-edge, so it
     * read larger still (Nate, Run 4: the Snivy towers over the
     * player). Half-extent = N * 7/16, exact for N = 32 and 64. */
    fx32 half = (fx32)((s_followerSide * 7 / 16) * FX32_ONE);
    /* Ball pop: grow in from a quarter size over the pop clock.
     * Scaling `half` scales the quad and its centre height
     * together, so the feet stay planted while it grows. */
    if (s_fol.popT < 18) {
        fx32 scale = FX32_ONE / 4 + (fx32)(((s64)(FX32_ONE * 3 / 4) * s_fol.popT) / 18);
        half = (fx32)(((s64)half * scale) >> 12);
        s_fol.popT++;
    }
    PbW2_DrawFieldSprite(0, s_followerSide, frame, centre, half, yOff);
    s_fol.hiddenFrames = 0;
}

/* Visible-wild extras for the shared field-sprite draw. The shapes follow
 * SoulSilver3ds's wild draw (GPL-3.0, unowncollectables/Pokemon-HeartGold-
 * SoulSilver-New3ds, hook 0110/0111/0218: SS3DS_WildShadow, SS3DS_WildBang,
 * SS3DS_WildZz, the tall-grass crop and the shiny twinkle). Port-drawn
 * polygons only: no texture, no asset. */
static void fol_draw_shadow(const VecFx32 *ground, fx32 half) {
    static const fx32 kCos[9] = { 4096, 2896, 0, -2896, -4096, -2896, 0, 2896, 4096 };
    static const fx32 kSin[9] = { 0, 2896, 4096, 2896, 0, -2896, -4096, -2896, 0 };
    const MtxFx43 *cm = (const MtxFx43 *)&NNS_G3dGlb.cameraMtx;
    VecFx32 c;
    MTX_MultVec43(ground, cm, &c);
    fx32 r = (fx32)(((s64)half * 3) / 7); /* ~6 world units for a 32 px sprite */
    fx16 px[9], py[9], pz[9];
    for (int k = 0; k < 9; k++) {
        fx32 dx = FX_Mul(r, kCos[k]), dz = FX_Mul(r, kSin[k]) * 2 / 3;
        px[k] = (fx16)((FX_Mul(dx, cm->m[0][0]) + FX_Mul(dz, cm->m[2][0])) / 16);
        py[k] = (fx16)((FX_Mul(dx, cm->m[0][1]) + FX_Mul(dz, cm->m[2][1])) / 16);
        pz[k] = (fx16)((FX_Mul(dx, cm->m[0][2]) + FX_Mul(dz, cm->m[2][2])) / 16);
    }
    G3_PushMtx();
    G3_Identity();
    G3_Translate(c.x, c.y, c.z);
    G3_Scale(16 * FX32_ONE, 16 * FX32_ONE, 16 * FX32_ONE);
    G3_PolygonAttr(GX_LIGHTMASK_NONE, GX_POLYGONMODE_MODULATE, GX_CULL_NONE, 2, 12, 0);
    G3_TexImageParam(GX_TEXFMT_NONE, GX_TEXGEN_NONE, GX_TEXSIZE_S8, GX_TEXSIZE_T8, GX_TEXREPEAT_NONE, GX_TEXFLIP_NONE,
                     GX_TEXPLTTCOLOR0_USE, 0);
    G3_Color(GX_RGB(0, 0, 0));
    G3_Begin(GX_BEGIN_TRIANGLES);
    for (int k = 0; k < 8; k++) {
        G3_Vtx(0, 0, 0);
        G3_Vtx(px[k], py[k], pz[k]);
        G3_Vtx(px[k + 1], py[k + 1], pz[k + 1]);
    }
    G3_End();
    G3_PopMtx(1);
}

/* White "!" with a dark edge above the head; the unit is half the sprite. */
static void fol_draw_bang(void) {
    const fx16 u = FX16_ONE / 16, y0 = FX16_ONE + u * 2;
    G3_TexImageParam(GX_TEXFMT_NONE, GX_TEXGEN_NONE, GX_TEXSIZE_S8, GX_TEXSIZE_T8, GX_TEXREPEAT_NONE, GX_TEXFLIP_NONE,
                     GX_TEXPLTTCOLOR0_USE, 0);
    for (int pass = 0; pass < 2; pass++) {
        fx16 e = pass ? 0 : u / 2, z = pass ? FX16_ONE / 8 : FX16_ONE / 16;
        G3_Color(pass ? GX_RGB(31, 31, 31) : GX_RGB(4, 4, 6));
        G3_Begin(GX_BEGIN_QUADS);
        G3_Vtx(-u - e, y0 + u * 9 + e, z); /* bar */
        G3_Vtx(-u - e, y0 + u * 3 - e, z);
        G3_Vtx(u + e, y0 + u * 3 - e, z);
        G3_Vtx(u + e, y0 + u * 9 + e, z);
        G3_Vtx(-u - e, y0 + u * 2 + e, z); /* dot */
        G3_Vtx(-u - e, y0 - e, z);
        G3_Vtx(u + e, y0 - e, z);
        G3_Vtx(u + e, y0 + u * 2 + e, z);
        G3_End();
    }
    G3_Color(GX_RGB(31, 31, 31));
}

/* Two small "z" marks drifting up beside a napping Pokemon's head. */
static void fol_draw_zz(unsigned anim) {
    const fx16 u = FX16_ONE / 16, z = FX16_ONE / 8;
    G3_TexImageParam(GX_TEXFMT_NONE, GX_TEXGEN_NONE, GX_TEXSIZE_S8, GX_TEXSIZE_T8, GX_TEXREPEAT_NONE, GX_TEXFLIP_NONE,
                     GX_TEXPLTTCOLOR0_USE, 0);
    G3_Color(GX_RGB(31, 31, 31));
    for (int k = 0; k < 2; k++) {
        int ph = (int)((anim >> 2) + (unsigned)k * 8) % 16;
        fx16 s = (fx16)(u * (k ? 3 : 2)), x0 = (fx16)(FX16_ONE / 2 + u * (2 + k * 3) + u * ph / 8),
             y0 = (fx16)(FX16_ONE / 2 + u * (ph + k * 4));
        G3_Begin(GX_BEGIN_QUADS);
        G3_Vtx(x0, y0 + s * 2, z); /* top bar */
        G3_Vtx(x0, y0 + s * 2 - u / 2, z);
        G3_Vtx(x0 + s * 2, y0 + s * 2 - u / 2, z);
        G3_Vtx(x0 + s * 2, y0 + s * 2, z);
        G3_Vtx(x0 + s * 2 - u / 2, y0 + s * 2, z); /* diagonal */
        G3_Vtx(x0, y0 + u / 2, z);
        G3_Vtx(x0 + u / 2, y0 + u / 2, z);
        G3_Vtx(x0 + s * 2, y0 + s * 2, z);
        G3_Vtx(x0, y0 + u / 2, z); /* bottom bar */
        G3_Vtx(x0, y0, z);
        G3_Vtx(x0 + s * 2, y0, z);
        G3_Vtx(x0 + s * 2, y0 + u / 2, z);
        G3_End();
    }
}

/* Two twinkling stars beside a shiny Pokemon. */
static void fol_draw_sparkle(unsigned anim) {
    if (((anim >> 2) & 3) == 3) return;
    const fx16 u = FX16_ONE / 16, z = FX16_ONE / 8;
    G3_TexImageParam(GX_TEXFMT_NONE, GX_TEXGEN_NONE, GX_TEXSIZE_S8, GX_TEXSIZE_T8, GX_TEXREPEAT_NONE, GX_TEXFLIP_NONE,
                     GX_TEXPLTTCOLOR0_USE, 0);
    G3_Color(GX_RGB(31, 31, 20));
    for (int k = 0; k < 2; k++) {
        fx16 cx = (fx16)(k ? -FX16_ONE * 3 / 4 : FX16_ONE * 3 / 4), cy = (fx16)(k ? FX16_ONE / 5 : FX16_ONE * 4 / 5);
        fx16 l = (fx16)(u * (((anim >> 3) + (unsigned)k) & 1 ? 3 : 2)), w = u / 2;
        G3_Begin(GX_BEGIN_QUADS);
        G3_Vtx(cx - l, cy + w, z); /* horizontal arm */
        G3_Vtx(cx - l, cy - w, z);
        G3_Vtx(cx + l, cy - w, z);
        G3_Vtx(cx + l, cy + w, z);
        G3_Vtx(cx - w, cy + l, z); /* vertical arm */
        G3_Vtx(cx - w, cy - l, z);
        G3_Vtx(cx + w, cy - l, z);
        G3_Vtx(cx + w, cy + l, z);
        G3_End();
    }
    G3_Color(GX_RGB(31, 31, 31));
}

void PbW2_DrawFieldSprite(unsigned slot, unsigned side, int frame, VecFx32 centre, fx32 half, fx32 yOff) {
    PbW2_DrawFieldSpriteFx(slot, side, frame, centre, half, yOff, 0, 0);
}

void PbW2_DrawFieldSpriteFx(unsigned slot, unsigned side, int frame, VecFx32 centre, fx32 half, fx32 yOff,
                            unsigned flags, unsigned anim) {
    VecFx32 view, pos = g_PbW2FollowerFeed.worldPos, ground = centre;
    centre.y += half + yOff;
    MTX_MultVec43(&centre, &NNS_G3dGlb.cameraMtx, &view);
    view.y += 3 * FX32_ONE; /* field sprites sit ~3 px lower in their cell */
    /* Never in front of the player (Platinum's follower_behind): a
     * follower on the tile south of the player is nearer the camera,
     * and its sprite then covers the player's legs. Within 1.5 tiles,
     * clamp the quad's view depth to just behind the player's own
     * sprite centre (feet + half its 28-unit drawn height), so the
     * player always overlaps it, like HGSS. Visible wild Pokémon share
 * this draw and the same rule. */
    if (fol_abs(ground.x - pos.x) < 24 * FX32_ONE && fol_abs(ground.z - pos.z) < 24 * FX32_ONE) {
        VecFx32 pcentre = pos, pview;
        pcentre.y += 14 * FX32_ONE;
        MTX_MultVec43(&pcentre, &NNS_G3dGlb.cameraMtx, &pview);
        if (view.z > pview.z - 2 * FX32_ONE) view.z = pview.z - 2 * FX32_ONE;
    }

    NNS_G3dGeFlushBuffer();
    G3_MtxMode(GX_MTXMODE_POSITION_VECTOR);
    if (flags & PBW2_FSPR_SHADOW) {
        VecFx32 flat = ground;
        flat.y += FX32_ONE / 2;
        fol_draw_shadow(&flat, half);
    }
    G3_PushMtx();
    G3_Identity();
    G3_Translate(view.x, view.y, view.z);
    G3_Scale(half, half, half);
    G3_PolygonAttr(GX_LIGHTMASK_NONE, GX_POLYGONMODE_MODULATE, GX_CULL_NONE, 0, 31, GX_POLYGON_ATTR_MISC_FOG);
    GXTexSizeS sizeS = side == 64 ? GX_TEXSIZE_S512 : GX_TEXSIZE_S256;
    GXTexSizeT sizeT = side == 64 ? GX_TEXSIZE_T64 : GX_TEXSIZE_T32;
    G3_TexImageParam(GX_TEXFMT_PLTT16, GX_TEXGEN_NONE, sizeS, sizeT,
                     GX_TEXREPEAT_NONE, GX_TEXFLIP_NONE, GX_TEXPLTTCOLOR0_TRNS, PBW2_FIELD_SPRITE_ADDRESS(slot));
    G3_TexPlttBase(0, GX_TEXFMT_PLTT16);
    G3_Color(GX_RGB(31, 31, 31));
    fx32 textureSide = side * FX32_ONE;
    fx32 s0 = frame * textureSide, s1 = s0 + textureSide;
    fx16 hw = FX16_ONE;
    /* Standing in tall grass: the lower 30% is not drawn, so it stands in
     * the grass instead of on top of it (SoulSilver3ds hook 0110). */
    fx16 by = (flags & PBW2_FSPR_GRASS) ? (fx16)(-hw + hw * 3 / 5) : (fx16)-hw;
    fx32 bt = (flags & PBW2_FSPR_GRASS) ? textureSide * 7 / 10 : textureSide;
    G3_Begin(GX_BEGIN_QUADS);
    G3_TexCoord(s0, 0); G3_Vtx(-hw, hw, 0);
    G3_TexCoord(s0, bt); G3_Vtx(-hw, by, 0);
    G3_TexCoord(s1, bt); G3_Vtx(hw, by, 0);
    G3_TexCoord(s1, 0); G3_Vtx(hw, hw, 0);
    G3_End();
    if (flags & PBW2_FSPR_BANG) fol_draw_bang();
    if (flags & PBW2_FSPR_ZZ) fol_draw_zz(anim);
    if (flags & PBW2_FSPR_SPARKLE) fol_draw_sparkle(anim);
    G3_PopMtx(1);
}
