/* SPDX-License-Identifier: GPL-3.0-or-later */
/* GPU 2D compositor, stage 1 groundwork (grok/mega-perf-3): the tile
 * atlas and quad builder for text BG layers (OBJs since mega-perf-5),
 * CPU side only; g3_pica.c draws the quads. The design follows SoulSilver's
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
 * compose_text_bg produces for the same layer.
 *
 * Status (grok/mega-perf-5): OBJ quads (PbW2_GcBuildObjs) and whole
 * frames (GcFrame, built by gpu_compose.c in compose order) feed the
 * stage-2 GPU pass in g3_pica.c, on screen with gpu_compose = DRAW. */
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
    /* Sharp-text check (mega-perf-5): when set, every tile the build
     * decodes is looked up in game_text's glyph records (the live
     * address of the same tile, as compose_text_bg passes it) and a
     * hit sets the atlas's text flag - the CPU path would stamp that
     * tile at native resolution, which the GPU pass does not do. */
    const u8 *liveChars;
} GcTextBg;

/* The OBJ inputs draw_obj_layer reads (ds2d_compose.c fills it through
 * PbW2_ComposeObjSource): an OAM copy, the engine's OBJ VRAM window
 * (addresses wrap at 256 KiB like the CPU path's & 0x3ffff), the OBJ
 * palette in RGB565 and the character mapping. */
/* One bitmap BG (BG2/BG3 in modes 3-5 with the colour-mode bit), as
 * compose_bitmap_bg reads it (ds2d_compose.c fills it through
 * PbW2_ComposeBitmapBgSource). The field's door fade-in shows its
 * capture of the old room as a direct-colour bitmap on BG2 (mode 5)
 * and blends it over the new room's 3D. */
typedef struct {
    bool enabled;
    bool direct;     /* 16-bit direct colour (bit 15 = opaque), else 8-bit palette indices */
    bool wrap;       /* BGxCNT area-over bit */
    const u8 *bitmap;
    u16 colors[256]; /* palette for 8-bit bitmaps, already RGB565 */
    unsigned width, height;
    s16 pa, pb, pc, pd;
    s32 rx, ry;      /* reference point, 1/256 px */
} GcBitmapBg;

typedef struct {
    u16 oam[128 * 4];
    const u8 *vram;
    u16 colors[256];
    bool oneDimensional;
    unsigned tileShift;
} GcObjScene;

enum {
    GC_ATLAS_SLOTS = 1024,
    GC_QUADS_MAX = 33 * 25,
    /* One frame's quads: four BG layers plus OBJs (mega-perf-5). A
     * frame that needs more stays on the CPU compositor. */
    GC_FRAME_QUADS = 4096,
    GC_WINDOW_OBJ_QUADS = 512, /* OBJ-window quads per frame */
    GC_HASH = 2048,
};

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
    /* Key -> slot + 1 (0 empty), open addressing (mega-perf-5: the
     * linear scan was fine for the test harness, not for a frame of
     * ~3000 lookups on the game thread). */
    u16 hash[GC_HASH];
    /* Set when a decoded BG tile carries sharp-text glyphs (see
     * GcTextBg.liveChars). */
    bool text;
} GcAtlas;

/* One GPU-composed frame (mega-perf-5): the main engine's layers as
 * atlas quads in the CPU compositor's drawing order. Quads
 * [0, backCount) lie behind the 3D layer (BG0), [backCount, count) in
 * front of it. Positions are DS pixels; the GPU pass scales them by
 * 5/4 into the centre of the 400x240 native frame. */
enum { GC_BRIGHT_UP = 1, GC_BRIGHT_DOWN = 2 };
typedef struct GcFrame {
    GcAtlas atlas;
    GcQuad quads[GC_FRAME_QUADS];
    unsigned count, backCount;
    u16 backdrop;
    /* MASTER_BRIGHT (0x0400006C) as the frame was built: applied by the
     * present to the finished picture, as compose applies it to the
     * native top (grok/mega-perf-7). */
    u16 bright;
    /* A BG tile carries sharp-text glyphs (GcAtlas.text): the GPU pass
     * draws it at DS resolution like any tile, and the present stamps
     * the native-resolution glyphs over the finished picture from an
     * ink pass (ds2d_compose.c), as it does over a CPU-composed top. */
    bool text;
    /* 2D alpha blend (grok/mega-perf-9). runs[] are the frame's layers
     * in drawing order (one BG layer, or one priority's OBJs, each),
     * with whether the layer is a second target and whether it is the
     * one first-target BG; the pass keeps "the pixel below is a second
     * target" in the stencil buffer and blends the first-target layer
     * with constant factors eva/16, evb/16 where it is set. blend is
     * false for frames without an acting alpha effect (the pass is the
     * old one, unchanged). */
    bool blend;
    u8 eva, evb;
    u8 backdropSecond, bg0Second;
    unsigned runCount;
    struct {
        u16 start, count;
        u8 second, first;
        u8 layer; /* window plane bit: 1 << bg, or 0x10 for OBJs */
    } runs[20];
    /* Windows (grok/mega-perf-10, setting gpu_compose_windows). Region
     * 0 = outside, 1 = OBJ window, 2 = window 1, 3 = window 0 (later
     * wins, as build_window_mask applies them). The pass writes each
     * pixel's region into stencil bits 2-3 from the OBJ-window quads
     * and the window rectangles, then draws every layer (and the 3D
     * layer) only in the regions whose WININ/WINOUT bits enable it.
     * windows is false without windows (the pass is unchanged). */
    bool windows;
    u8 regionLayers[4];
    u8 regionsUsed;
    unsigned owCount, rectCount;
    GcQuad owQuads[GC_WINDOW_OBJ_QUADS];
    struct {
        short x0, y0, x1, y1; /* DS pixels, end exclusive */
        u8 region;
    } rects[8];
    /* Brightness effect (setting gpu_compose_bright): GC_BRIGHT_UP or
     * GC_BRIGHT_DOWN by brightFactor/16 (BLDY, at most 16) on the pixels
     * whose top layer is a BLDCNT target (compose_engine's
     * layerBrightness). The runs' second flags, bg0Second and
     * backdropSecond then mark the targets; the pass keeps them in
     * stencil bit 0 and applies the effect last. 0 = no effect. */
    u8 layerBright, brightFactor;
    /* The bottom screen (setting gpu_compose_bottom): the sub engine's
     * frame, built with this one when it is in the bottom subset (no
     * 3D, windows or acting effects), drawn by the same pass at 5/4
     * over the whole 320x240 bottom LCD and presented beside this
     * frame's top picture. NULL = the bottom stays on the CPU. Only
     * quads, count, backdrop and bright are used. */
    const struct GcFrame *bottom;
    bool unitScale; /* top UI at 1:1 */
} GcFrame;

/* g3_pica.c: whether the GPU pass can draw a blended frame (its
 * target has the stencil it needs). */
bool PbW2_PicaGcCanBlend(void);
void PbW2_GcAtlasReset(GcAtlas *atlas);
/* Builds the quads for one layer into quads[]; returns their count,
 * or -1 if the atlas filled (the caller falls back to the CPU layer). */
int PbW2_GcBuildTextBg(const GcTextBg *bg, GcAtlas *atlas, GcQuad *quads, unsigned max);
/* Builds the quads for one bitmap BG with an identity transform (any
 * reference point): one quad per 8x8 bitmap tile on screen, keyed by
 * the tile's address. Returns -1 when the atlas or quad list fills,
 * -2 when the transform is not the identity (rotated or scaled). */
int PbW2_GcBuildBitmapBg(const GcBitmapBg *bg, GcAtlas *atlas, GcQuad *quads, unsigned max);
/* Builds the quads for one OBJ priority list, in draw_obj_layer's
 * order (descending OAM index, so the lower index lands on top), for
 * plain OBJs only: an affine, semi-transparent, window or bitmap OBJ
 * in the list makes it return -1, as does a full atlas or quad list.
 * One quad per visible 8x8 tile of each OBJ, flips carried by the
 * quad and by the tile order. */
int PbW2_GcBuildObjs(const GcObjScene *scene, unsigned priority, GcAtlas *atlas, GcQuad *quads, unsigned max);
/* The OBJ-window OBJs (mode 2, every priority) as quads of their
 * opaque tiles; -1 on overflow or an affine OBJ window. */
int PbW2_GcBuildObjWindow(const GcObjScene *scene, GcAtlas *atlas, GcQuad *quads, unsigned max);
/* Set with gpu_compose_windows: PbW2_GcBuildObjs skips mode-2 OBJs
 * instead of refusing the frame. */
extern bool PbW2_GcObjWindowSkip;
/* The reference raster of a quad list onto out (256x192 RGB565). */
void PbW2_GcRasterQuads(const GcAtlas *atlas, const GcQuad *quads, unsigned count, u16 *out);

#if defined(PBW2_LINK_GAME)
/* ds2d_compose.c: fill *bg for an engine's text BG; false if the layer
 * is not a text layer in this mode. And the reference: compose_text_bg
 * alone for that layer onto out (no blending, no stereo split). */
bool PbW2_ComposeTextBgSource(const u8 *regs, int is_sub, int bgIndex, GcTextBg *bg);
void PbW2_ComposeTextBgReference(const u8 *regs, int is_sub, int bgIndex, u16 *out);
/* The same for a bitmap BG: false if the layer is not a bitmap in this
 * mode; the reference is compose_bitmap_bg alone for that layer. */
bool PbW2_ComposeBitmapBgSource(const u8 *regs, int is_sub, int bgIndex, GcBitmapBg *bg);
void PbW2_ComposeBitmapBgReference(const u8 *regs, int is_sub, int bgIndex, u16 *out);
/* Fill *scene for an engine's OBJs; false if OBJs are off or use the
 * extended OBJ palette. */
bool PbW2_ComposeObjSource(const u8 *regs, int is_sub, GcObjScene *scene);
#endif
