/* SPDX-License-Identifier: GPL-3.0-or-later */
/* GPU 2D compositor, stage 1 groundwork (grok/mega-perf-3): the tile
 * atlas and quad builder for text BG layers, CPU side only. Nothing
 * here draws to the screen and no setting turns it on; the gpu_compose
 * setting is still the stage-0 census. The design follows SoulSilver's
 * gpucomp.c (GPL-3.0-or-later,
 * unowncollectables/Pokemon-HeartGold-SoulSilver-New3ds), which draws
 * BG layers as one textured quad per 8x8 tile cell from a decoded-tile
 * atlas; the code here is B2W2's own, written against ds2d_compose.c's
 * compose_text_bg, which stays the reference.
 *
 * Proof harness: test-g3 builds random engine states (BGxCNT sizes,
 * colour depth, scroll, map entries with flips and palettes, tile
 * data), turns every text BG into quads with PbW2_GcBuildTextBg, draws
 * them with PbW2_GcRasterQuads (what the GPU pass will do: nearest
 * sampling, texel 0 transparent) and requires the exact pixels
 * compose_text_bg produces for the same layer. Stage 1 proper (the
 * game-thread draw into the gpu_present target, its own toggle level)
 * builds on this. */
#pragma once

#include "types.h"
#include <stdbool.h>

/* One text BG layer, as compose_text_bg reads it (ds2d_compose.c
 * fills it through PbW2_ComposeTextBgSource). */
typedef struct {
    bool enabled;
    const u16 *map;   /* screen blocks, 32x32 entries each */
    const u8 *chars;  /* character base */
    u16 colors[256];  /* layer palette, already RGB565 */
    unsigned pw, ph;  /* map size in tiles (32 or 64) */
    unsigned hofs, vofs;
    bool indexed256;
} GcTextBg;

enum { GC_ATLAS_SLOTS = 1024, GC_QUADS_MAX = 33 * 25 };

/* A decoded 8x8 tile: RGB565 texels and an opacity bit per texel
 * (texel index 0 is transparent). Unflipped; quads carry the flips. */
typedef struct {
    u16 texel[64];
    u64 opaque;
} GcTile;

typedef struct GcQuad {
    short x, y;      /* top-left on the 256x192 screen, may be negative */
    u16 slot;        /* atlas slot */
    u8 hflip, vflip;
} GcQuad;

typedef struct GcAtlas {
    GcTile tiles[GC_ATLAS_SLOTS];
    /* Slot keys for in-build de-duplication: character data address,
     * 4bpp palette row (16 for 8bpp). */
    const u8 *keySource[GC_ATLAS_SLOTS];
    u8 keyPalette[GC_ATLAS_SLOTS];
    unsigned used;
    unsigned lookups, hits;
} GcAtlas;

void PbW2_GcAtlasReset(GcAtlas *atlas);
/* Builds the quads for one layer into quads[]; returns their count,
 * or -1 if the atlas filled (the caller falls back to the CPU layer). */
int PbW2_GcBuildTextBg(const GcTextBg *bg, GcAtlas *atlas, GcQuad *quads, unsigned max);
/* The reference raster of a quad list onto out (256x192 RGB565). */
void PbW2_GcRasterQuads(const GcAtlas *atlas, const GcQuad *quads, unsigned count, u16 *out);

#if defined(PBW2_LINK_GAME)
/* ds2d_compose.c: fill *bg for an engine's text BG; false if the layer
 * is not a text layer in this mode. And the reference: compose_text_bg
 * alone for that layer onto out (no blending, no stereo split). */
bool PbW2_ComposeTextBgSource(const u8 *regs, int is_sub, int bgIndex, GcTextBg *bg);
void PbW2_ComposeTextBgReference(const u8 *regs, int is_sub, int bgIndex, u16 *out);
#endif
