/* SPDX-License-Identifier: GPL-3.0-or-later */
/* GPU 2D compositor, stage 0: eligibility census (grok/mega-perf);
 * stage 2: the frame builder for GPU-composed native frames
 * (grok/mega-perf-5, see PbW2_GpuComposeBuildFrame below).
 *
 * The compositor to be ported is SoulSilver/Platinum 3DS
 * platform/gpucomp.c (GPL-3.0; Pokemon Platinum 3DS run 60 onwards and
 * SoulSilver 3DS, unowncollectables). Its stage 1 composes only frames
 * that use a simple subset of the DS 2D engine: text BGs (no affine,
 * bitmap or extended palettes), the 3D layer on BG0, plain OBJs (no
 * affine, semi-transparent, window or bitmap OBJs), no windows, no
 * colour effects, no master brightness, no mosaic, no capture, display
 * mode 1. Everything else stays on the CPU compositor.
 *
 * Before any drawing code goes in, this stage measures how many B2W2
 * frames (field, battle, menus) fall inside that subset and which
 * feature vetoes the rest, so stage 1 targets the subset the game
 * actually uses. It reads the register block and OAM copy the CPU
 * compose already made; it writes only its own counters. Each engine
 * keeps its own counters (main and sub can compose concurrently). */
#include "gpu_compose.h"

#if defined(PBW2_LINK_GAME)

#include "g3_raster.h"
#include "gc_atlas.h"
#include "log.h"
#include "vram_host.h"
#include "nitro/hw.h"
#include "scene.h"
#include "nitro/gx.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern u8 pbw2_io[];
extern uint64_t svcGetSystemTick(void);
/* The ARM11 system tick rate (libctru's GPUC_TICKS_PER_SEC). */
enum { GPUC_TICKS_PER_SEC = 268111856 };

enum {
    VETO_DISPLAY_MODE,
    VETO_BG_MODE,
    VETO_EXT_PALETTE,
    VETO_WINDOW,
    VETO_EFFECT,
    VETO_MASTER_BRIGHT,
    VETO_MOSAIC,
    VETO_CAPTURE,
    VETO_OBJ_AFFINE,
    VETO_OBJ_SEMI,
    VETO_OBJ_WINDOW,
    VETO_OBJ_BITMAP,
    VETO_COUNT,
    WINDOW_FRAMES = 240,
};

static const char *const kVetoNames[VETO_COUNT] = {
    "dispmode", "bgmode", "extpltt", "window", "effect", "bright",
    "mosaic", "capture", "obj-affine", "obj-semi", "obj-window", "obj-bitmap",
};

typedef struct {
    unsigned frames, eligible, with3d, wide3d;
    unsigned veto[VETO_COUNT];
    /* The last effect veto's BLDCNT / BLDALPHA / BLDY, so the log says
     * which blend the field uses (the blending stage's target). */
    u16 effectCnt, effectAlpha, effectY;
} Census;

static int s_level;
static Census s_census[2];

void PbW2_GpuComposeSetLevel(int level) {
    if (level < GPUC_OFF || level > GPUC_DRAW) level = GPUC_OFF;
    if (level != __atomic_load_n(&s_level, __ATOMIC_RELAXED))
        Log_Line("GPUC", "GPU compositor: %s (setting gpu_compose, SYSTEM tab)",
                 level == GPUC_DRAW     ? "draw (eligible native field frames composed and presented on the GPU) + census"
                 : level == GPUC_CENSUS ? "census only (draws nothing)"
                                        : "off");
    __atomic_store_n(&s_level, level, __ATOMIC_RELAXED);
}

int PbW2_GpuComposeLevel(void) {
    return __atomic_load_n(&s_level, __ATOMIC_RELAXED);
}

bool PbW2_GpuComposeEnabled(void) {
    return PbW2_GpuComposeLevel() != GPUC_OFF;
}

static u16 reg16(const u8 *regs, unsigned off) {
    u16 v;
    memcpy(&v, regs + off, sizeof v);
    return v;
}

static u32 reg32(const u8 *regs, unsigned off) {
    u32 v;
    memcpy(&v, regs + off, sizeof v);
    return v;
}

/* Alpha blending the GPU pass draws (grok/mega-perf-9): one BG among
 * BG1..BG3 as the only shown first target, not itself a second target,
 * and BG0 (the 3D layer) not a first target. (OBJs as a first target
 * change nothing: compose_engine blends only semi-transparent OBJs,
 * which classify keeps on the CPU.) Then every blended pixel is that layer's over the
 * raw colour beneath it, exactly compose_engine's rule; the stencil
 * pass reproduces it. Returns the first-target BG (1..3), 0 when the
 * effect changes nothing (no shown first target, or no second target),
 * -1 when the GPU pass cannot draw it. */
static int alpha_plan(u32 dc, u16 bldcnt) {
    if ((bldcnt & REG_G2_BLDCNT_EFFECT_MASK) != REG_G2_BLDCNT_EFFECT_ALPHA) return 0;
    unsigned first = bldcnt & 0x3f, second = (bldcnt >> 8) & 0x3f;
    if (!first || !second) return 0; /* compose_engine's layerAlpha is off */
    if (first & 0x01) return -1;
    unsigned shown = first & 0x0e & ((dc >> 8) & 15);
    if (!shown) return 0;
    if (shown & (shown - 1)) return -1;
    if (shown & second) return -1;
    return shown == 2 ? 1 : shown == 4 ? 2 : 3;
}

/* Windows on the GPU pass (grok/mega-perf-10, setting
 * gpu_compose_windows, default on): off keeps the window and
 * obj-window vetoes exactly as before. */
static bool s_windowsAllowed;
void PbW2_GpuComposeSetWindows(bool allowed) {
    if (allowed != __atomic_load_n(&s_windowsAllowed, __ATOMIC_RELAXED))
        Log_Line("GPUC", "GPU compositor windows: %s (setting gpu_compose_windows, SYSTEM tab)",
                 allowed ? "on (window and OBJ-window frames compose on the GPU)" : "off");
    __atomic_store_n(&s_windowsAllowed, allowed, __ATOMIC_RELAXED);
    __atomic_store_n(&PbW2_GcObjWindowSkip, allowed, __ATOMIC_RELAXED);
}

/* Brightness effects on the GPU pass (setting gpu_compose_bright,
 * default on): off keeps the effect veto exactly as before. */
static bool s_brightAllowed;
void PbW2_GpuComposeSetBright(bool allowed) {
    if (allowed != __atomic_load_n(&s_brightAllowed, __ATOMIC_RELAXED))
        Log_Line("GPUC", "GPU compositor effects: %s (setting gpu_compose_bright, SYSTEM tab)",
                 allowed ? "on (brightness up/down frames compose on the GPU; the CPU keeps the native top for them)"
                         : "off");
    __atomic_store_n(&s_brightAllowed, allowed, __ATOMIC_RELAXED);
}

bool PbW2_GpuComposeBrightAllowed(void) {
    return __atomic_load_n(&s_brightAllowed, __ATOMIC_RELAXED);
}

/* BG2/BG3 in this mode is a text BG, or a bitmap BG (modes 3-5 with
 * the colour-mode bit), as ds2d_compose.c's draw_bg_layer tells them
 * apart; false for affine and extended tile BGs. */
static bool plain_or_bitmap_bg(unsigned bgmode, unsigned bg, u16 cnt) {
    bool extended = (bg == 2 && bgmode == 5) || (bg == 3 && bgmode >= 3 && bgmode <= 5);
    if (extended) return (cnt & 0x80u) != 0;
    return !((bg == 3 && bgmode == 1) || (bg >= 2 && bgmode == 2) || (bg == 2 && bgmode == 4));
}

static unsigned classify(const u8 *regs, int is_sub, const u16 *oam, bool *has3d) {
    unsigned vetoes = 0;
    u32 dc = reg32(regs, 0);
    unsigned bgOn = (dc >> 8) & 15;
    *has3d = !is_sub && (dc & REG_GX_DISPCNT_BG02D3D_MASK) && (bgOn & 1);
    if (((dc >> 16) & 3) != 1) vetoes |= 1u << VETO_DISPLAY_MODE;
    /* Mode 0 is four text BGs. Higher modes make BG2/BG3 affine or
     * bitmap; they veto only when that BG is actually shown, and a
     * bitmap BG (the door fade-in's captured room) does not: the pass
     * draws it when its transform is the identity (WHY_AFFINE if not). */
    unsigned bgmode = dc & 7;
    for (unsigned bg = 2; bg < 4; ++bg)
        if ((bgOn & (1u << bg)) && !plain_or_bitmap_bg(bgmode, bg, reg16(regs, 8 + bg * 2)))
            vetoes |= 1u << VETO_BG_MODE;
    if (bgmode == 6) vetoes |= 1u << VETO_BG_MODE;
    if (dc & 0x40000000u) vetoes |= 1u << VETO_EXT_PALETTE;
    bool windows = __atomic_load_n(&s_windowsAllowed, __ATOMIC_RELAXED);
    if ((dc & 0xe000u) && !windows) vetoes |= 1u << VETO_WINDOW;
    /* A colour effect vetoes only when compose_engine would act on it
     * (grok/mega-perf-7). Its terms: brightness up/down needs a
     * non-zero BLDY factor (layerBrightness / bg0Brightness); alpha
     * acts on the layers when it has first and second targets
     * (layerAlpha) and on the 3D layer when BG0 is either target
     * (bg0Alpha). Anything else composes exactly as with no effect -
     * the field's usual BLDCNT 0x0081 / 0x0088 with BLDY 0 included. */
    u16 bldcnt = reg16(regs, 0x50);
    unsigned effect = bldcnt & REG_G2_BLDCNT_EFFECT_MASK;
    bool brightnessActs = (effect == REG_G2_BLDCNT_EFFECT_INCREASE || effect == REG_G2_BLDCNT_EFFECT_DECREASE) &&
                          (bldcnt & 0x3f) && (reg16(regs, 0x54) & 31);
    /* Alpha: since mega-perf-9 the GPU pass blends one first-target BG
     * over second targets (alpha_plan); the rest stays on the CPU. */
    bool alphaActs = alpha_plan(dc, bldcnt) < 0;
    /* Brightness: the main engine's GPU pass draws it with the setting
     * on (PbW2_GpuComposeBuildFrame); the bottom pass never does. */
    if (brightnessActs && !is_sub && PbW2_GpuComposeBrightAllowed()) brightnessActs = false;
    if (brightnessActs || alphaActs) vetoes |= 1u << VETO_EFFECT;
    u16 bright = reg16(regs, 0x6c);
    if ((bright & 0xc000) && (bright & 31)) vetoes |= 1u << VETO_MASTER_BRIGHT;
    if (reg16(regs, 0x4c)) {
        for (unsigned bg = 0; bg < 4; ++bg)
            if ((bgOn & (1u << bg)) && (reg16(regs, 8 + bg * 2) & 0x40)) vetoes |= 1u << VETO_MOSAIC;
    }
    /* DISPCAPCNT is main-engine I/O outside the 0x70-byte block regs
     * may be a copy of; read the live register like capture_main. */
    if (!is_sub && (reg_GX_DISPCAPCNT & REG_GX_DISPCAPCNT_E_MASK)) vetoes |= 1u << VETO_CAPTURE;
    if (oam && (dc & 0x1000u)) {
        for (unsigned i = 0; i < 128; ++i) {
            u16 a0 = oam[i * 4];
            if ((a0 & 0x300) == 0x200) continue; /* hidden */
            unsigned mode = (a0 >> 10) & 3;
            if (a0 & 0x100) vetoes |= 1u << VETO_OBJ_AFFINE;
            if (mode == 1) vetoes |= 1u << VETO_OBJ_SEMI;
            else if (mode == 2 && !windows) vetoes |= 1u << VETO_OBJ_WINDOW;
            else if (mode == 3) vetoes |= 1u << VETO_OBJ_BITMAP;
        }
    }
    return vetoes;
}

void PbW2_GpuComposeCensus(const u8 *regs, int is_sub, const u16 *oam) {
    if (!PbW2_GpuComposeEnabled()) return;
    Census *c = &s_census[is_sub ? 1 : 0];
    bool has3d;
    unsigned vetoes = classify(regs, is_sub, oam, &has3d);
    ++c->frames;
    c->with3d += has3d;
    /* Wide 3D (wide_field) needs the side margins, which stage 1 of
     * SoulSilver's compositor does not draw: counted apart so the log
     * says how many eligible frames are also wide. */
    c->wide3d += has3d && PbW2_G3PublishedWide();
    if (!vetoes) ++c->eligible;
    if (vetoes & (1u << VETO_EFFECT)) {
        c->effectCnt = reg16(regs, 0x50);
        c->effectAlpha = reg16(regs, 0x52);
        c->effectY = reg16(regs, 0x54);
    }
    for (unsigned v = 0; v < VETO_COUNT; ++v)
        if (vetoes & (1u << v)) ++c->veto[v];
    if (c->frames < WINDOW_FRAMES) return;
    char line[256];
    int n = 0;
    for (unsigned v = 0; v < VETO_COUNT && n < (int)sizeof line - 24; ++v)
        if (c->veto[v]) n += snprintf(line + n, sizeof line - (size_t)n, " %s=%u", kVetoNames[v], c->veto[v]);
    if (!n) snprintf(line, sizeof line, " none");
    if (c->veto[VETO_EFFECT] && n < (int)sizeof line - 48)
        snprintf(line + n, sizeof line - (size_t)n, " (last effect bldcnt=%04x bldalpha=%04x bldy=%04x)", c->effectCnt,
                 c->effectAlpha, c->effectY);
    Log_Line("GPUC", "%s engine (overlay %u): %u/%u frames in the stage-1 subset (%u with 3D on BG0, %u of them wide); vetoes:%s",
             is_sub ? "sub" : "main", (unsigned)PbW2_SceneCurrentOverlay(), c->eligible, c->frames, c->with3d,
             c->wide3d, line);
    memset(c, 0, sizeof *c);
}


/* ---- Stage 2: GPU-composed native frames (grok/mega-perf-5) ----
 *
 * The game thread asks, for each native (400x240, wide field) GPU
 * frame it is about to finish, whether the frame can be composed on
 * the GPU instead of being read back for the CPU compositor. The
 * answer uses the live main-engine state at that moment - the state
 * the DS would scan out at the end of the frame - and the subset is
 * stage 1's (census-clean: text BGs, plain OBJs, no windows, effects,
 * master brightness, mosaic, capture or extended palettes), the 3D
 * layer on BG0, the engine in graphics display mode and routed to the
 * top LCD, and nothing the present cannot show: the present thread
 * publishes whether it can show a GPU picture (flat, wide field, draw
 * level) and whether sharp text is on, in which case any glyph tile in
 * the frame keeps it on the CPU (the native text stamp is CPU-only).
 *
 * The quads follow compose_engine's loop exactly: priorities 3..0,
 * within a priority BG3..BG0 (BG0, the 3D layer, wins a tie among BGs)
 * and then that priority's OBJs. Everything drawn before BG0 is
 * behind the 3D layer. */
static bool s_presentAllowed, s_presentSharpText, s_presentStereoAllowed, s_presentStereoBlend;

enum {
    WHY_LEVEL, WHY_PRESENT, WHY_BLANK, WHY_ROUTE, WHY_NO3D, WHY_SUBSET, WHY_NOT_TEXT, WHY_FULL, WHY_TEXT,
    WHY_BLEND, WHY_WINDOW_EDGE, WHY_AFFINE, WHY_WINDOW, WHY_EFFECT, WHY_STEREO_2D, WHY_STEREO_BLEND, WHY_COUNT,
};
static const char *const kWhyNames[WHY_COUNT] = {
    "level", "present", "blank", "bottom-lcd", "no-3d", "subset", "non-text-bg", "atlas-full", "sharp-text",
    "blend-unavailable", "window-edge", "bitmap-transform", "window", "effect", "stereo-2d-depth", "stereo-blend",
};
static struct {
    unsigned asked, built, why[WHY_COUNT];
    uint64_t buildTicks;
    unsigned shown, fresh, fallback; /* present thread, atomics */
    /* Stereo (gpu_compose_stereo): pairs asked and built, and built
     * pairs the raster then kept on the CPU for translucent 3D. */
    unsigned stereoAsked, stereoBuilt, stereoTranslucent;
} s_draw;

void PbW2_GpuComposeSetPresentState(bool allowed, bool sharpText) {
    __atomic_store_n(&s_presentAllowed, allowed, __ATOMIC_RELAXED);
    __atomic_store_n(&s_presentSharpText, sharpText, __ATOMIC_RELAXED);
}

bool PbW2_GpuComposePresentAllowed(void) {
    return __atomic_load_n(&s_presentAllowed, __ATOMIC_RELAXED);
}

void PbW2_GpuComposeSetStereoState(bool allowed) {
    __atomic_store_n(&s_presentStereoAllowed, allowed, __ATOMIC_RELAXED);
}

bool PbW2_GpuComposeStereoAllowed(void) {
    return __atomic_load_n(&s_presentStereoAllowed, __ATOMIC_RELAXED);
}

void PbW2_GpuComposeSetStereoBlend(bool allowed) {
    __atomic_store_n(&s_presentStereoBlend, allowed, __ATOMIC_RELAXED);
}

bool PbW2_GpuComposeStereoBlend(void) {
    return __atomic_load_n(&s_presentStereoBlend, __ATOMIC_RELAXED);
}

void PbW2_GpuComposeNoteStereoTranslucent(void) {
    ++s_draw.stereoTranslucent;
}

void PbW2_GpuComposeNoteShown(bool fresh) {
    __atomic_fetch_add(&s_draw.shown, 1, __ATOMIC_RELAXED);
    if (fresh) __atomic_fetch_add(&s_draw.fresh, 1, __ATOMIC_RELAXED);
}

void PbW2_GpuComposeNoteFallback(void) {
    __atomic_fetch_add(&s_draw.fallback, 1, __ATOMIC_RELAXED);
}

static void draw_window(void) {
    if (s_draw.asked < WINDOW_FRAMES) return;
    char line[160];
    int n = 0;
    for (unsigned w = 0; w < WHY_COUNT && n < (int)sizeof line - 24; ++w)
        if (s_draw.why[w]) n += snprintf(line + n, sizeof line - (size_t)n, " %s=%u", kWhyNames[w], s_draw.why[w]);
    if (!n) snprintf(line, sizeof line, " none");
    unsigned buildUs = s_draw.built ? (unsigned)(s_draw.buildTicks * 1000000ull /
                                                 ((uint64_t)s_draw.built * GPUC_TICKS_PER_SEC))
                                    : 0;
    Log_Line("GPUC", "draw (overlay %u): %u/%u native frames GPU-composed (build avg %u us); presents shown=%u fresh=%u "
                     "cpu-fallback=%u; stereo pairs %u/%u (translucent 3D on cpu %u); cpu because:%s",
             (unsigned)PbW2_SceneCurrentOverlay(), s_draw.built, s_draw.asked, buildUs,
             __atomic_exchange_n(&s_draw.shown, 0, __ATOMIC_RELAXED),
             __atomic_exchange_n(&s_draw.fresh, 0, __ATOMIC_RELAXED),
             __atomic_exchange_n(&s_draw.fallback, 0, __ATOMIC_RELAXED), s_draw.stereoBuilt, s_draw.stereoAsked,
             s_draw.stereoTranslucent, line);
    s_draw.asked = s_draw.built = 0;
    s_draw.stereoAsked = s_draw.stereoBuilt = s_draw.stereoTranslucent = 0;
    s_draw.buildTicks = 0;
    memset(s_draw.why, 0, sizeof s_draw.why);
}

static bool build_fail(unsigned why) {
    ++s_draw.why[why];
    draw_window();
    return false;
}

/* One axis of a window rectangle, as apply_window_rect reads it: [a, b)
 * or, when a > b, [0, b) and [a, limit). */
static unsigned window_spans(unsigned a, unsigned b, unsigned limit, short spans[2][2]) {
    unsigned n = 0;
    if (a == b) return 0;
    if (a < b) {
        if (a < limit) spans[n][0] = (short)a, spans[n][1] = (short)(b < limit ? b : limit), ++n;
    } else {
        if (b) spans[n][0] = 0, spans[n][1] = (short)(b < limit ? b : limit), ++n;
        if (a < limit) spans[n][0] = (short)a, spans[n][1] = (short)limit, ++n;
    }
    return n;
}

/* The frame's window regions (rectangles + OBJ-window quads). False
 * when a region reaches DS column 0 or 255 and its BG0 bit (or, with a
 * brightness effect, its effect bit) differs from the outside's: compose samples the wide margins' 3D through the edge
 * pixel's window, which the GPU pass does not model. */
static bool build_windows(GcFrame *frame, const u8 *regs, u32 dc, const GcObjScene *objects) {
    unsigned enabled = (dc >> 13) & 7;
    frame->windows = enabled != 0;
    frame->owCount = frame->rectCount = 0;
    if (!frame->windows) return true;
    u16 inside = reg16(regs, 0x48), outside = reg16(regs, 0x4a);
    frame->regionLayers[0] = outside & 0x3f;
    frame->regionLayers[1] = (outside >> 8) & 0x3f;
    frame->regionLayers[2] = (inside >> 8) & 0x3f;
    frame->regionLayers[3] = inside & 0x3f;
    frame->regionsUsed = 1;
    bool edge = false;
    /* With a brightness effect the margins also take the edge pixel's
     * effect bit, which the GPU pass does not model either. */
    unsigned edgeBits = frame->layerBright ? 0x21 : 0x01;
    /* compose builds an OBJ window from OAM even with OBJs off; the GPU
     * pass needs the readable OBJ scene, so no scene means the CPU. */
    if ((enabled & 4) && !objects) return false;
    if ((enabled & 4) && objects) {
        int n = PbW2_GcBuildObjWindow(objects, &frame->atlas, frame->owQuads, GC_WINDOW_OBJ_QUADS);
        if (n < 0) return false;
        frame->owCount = (unsigned)n;
        frame->regionsUsed |= 2;
        for (int q = 0; q < n; ++q)
            if (frame->owQuads[q].x <= 0 || frame->owQuads[q].x + 8 > 255) edge = edge || (frame->regionLayers[1] & edgeBits) != (frame->regionLayers[0] & edgeBits);
    }
    for (int w = 1; w >= 0; --w) {
        if (!(enabled & (1u << w))) continue;
        unsigned region = w ? 2 : 3;
        frame->regionsUsed |= (u8)(1u << region);
        u16 h = reg16(regs, 0x40 + 2 * w), v = reg16(regs, 0x44 + 2 * w);
        short xs[2][2], ys[2][2];
        unsigned nx = window_spans(h >> 8, h & 255, 256, xs), ny = window_spans(v >> 8, v & 255, 192, ys);
        for (unsigned iy = 0; iy < ny; ++iy)
            for (unsigned ix = 0; ix < nx; ++ix) {
                if (xs[ix][0] >= xs[ix][1] || ys[iy][0] >= ys[iy][1]) continue;
                frame->rects[frame->rectCount].x0 = xs[ix][0];
                frame->rects[frame->rectCount].x1 = xs[ix][1];
                frame->rects[frame->rectCount].y0 = ys[iy][0];
                frame->rects[frame->rectCount].y1 = ys[iy][1];
                frame->rects[frame->rectCount].region = (u8)region;
                ++frame->rectCount;
                if ((xs[ix][0] == 0 || xs[ix][1] == 256) &&
                    (frame->regionLayers[region] & edgeBits) != (frame->regionLayers[0] & edgeBits))
                    edge = true;
            }
    }
    return !edge;
}

/* One engine's layers as quads into frame (atlas and count reset by
 * the caller), in compose_engine's order: priorities 3..0, within a
 * priority BG3..BG0 and then that priority's OBJs. On the main engine
 * BG0 is the 3D layer and only marks backCount; on the sub engine it
 * is a BG like the others. Returns WHY_COUNT when every layer was
 * built, else the reason the frame stays on the CPU. */
static unsigned build_layers(GcFrame *frame, const u8 *regs, int is_sub, bool sharpText, int blendBg,
                             unsigned second, const GcObjScene *objects) {
    u32 dc = reg32(regs, 0);
    GcAtlas *atlas = &frame->atlas;
    for (int pri = 3; pri >= 0; --pri) {
        for (int bg = 3; bg >= 0; --bg) {
            if (!(dc & (0x100u << bg)) || (reg16(regs, 8 + bg * 2) & 3u) != (unsigned)pri) continue;
            if (bg == 0 && !is_sub) {
                frame->backCount = frame->count;
                continue;
            }
            static GcTextBg layer;
            static GcBitmapBg bitmap;
            int n;
            if (PbW2_ComposeTextBgSource(regs, is_sub, bg, &layer)) {
                if (sharpText) layer.liveChars = layer.chars;
                n = PbW2_GcBuildTextBg(&layer, atlas, frame->quads + frame->count, GC_FRAME_QUADS - frame->count);
            } else if (PbW2_ComposeBitmapBgSource(regs, is_sub, bg, &bitmap)) {
                n = PbW2_GcBuildBitmapBg(&bitmap, atlas, frame->quads + frame->count, GC_FRAME_QUADS - frame->count);
                if (n == -2) return WHY_AFFINE;
            } else {
                return WHY_NOT_TEXT;
            }
            if (n < 0) return WHY_FULL;
            if (n && frame->runCount < sizeof frame->runs / sizeof frame->runs[0]) {
                frame->runs[frame->runCount].start = (u16)frame->count;
                frame->runs[frame->runCount].count = (u16)n;
                frame->runs[frame->runCount].second = (second >> bg) & 1;
                frame->runs[frame->runCount].first = bg == blendBg;
                frame->runs[frame->runCount].layer = (u8)(1u << bg);
                ++frame->runCount;
            }
            frame->count += (unsigned)n;
        }
        if (objects) {
            int n = PbW2_GcBuildObjs(objects, (unsigned)pri, atlas, frame->quads + frame->count,
                                     GC_FRAME_QUADS - frame->count);
            if (n < 0) return WHY_FULL;
            if (n && frame->runCount < sizeof frame->runs / sizeof frame->runs[0]) {
                frame->runs[frame->runCount].start = (u16)frame->count;
                frame->runs[frame->runCount].count = (u16)n;
                frame->runs[frame->runCount].second = (second >> 4) & 1;
                frame->runs[frame->runCount].first = 0;
                frame->runs[frame->runCount].layer = 0x10;
                ++frame->runCount;
            }
            frame->count += (unsigned)n;
        }
    }
    return WHY_COUNT;
}

/* ---- The bottom screen (setting gpu_compose_bottom) ----
 *
 * With a GPU-composed top, the sub engine (routed to the bottom LCD,
 * as the top build requires) is built into a second frame from the
 * same live state, and the GPU pass draws it at 5/4 over the whole
 * 320x240 bottom LCD. That is the CPU bottom exactly when the present
 * scales it the same way: bottom fill on (the 4:3 picture fills the
 * LCD) and sharp scaling on (nearest sampling, the pass's own map).
 * The present publishes whether it does (PbW2_GpuComposeSetBottomState);
 * the present then skips the sub engine's compose and its scaler.
 *
 * Subset: the top's (text and identity bitmap BGs, plain OBJs, no
 * mosaic or extended palettes; master brightness applied by the
 * present), without windows, with optional single-layer alpha,
 * and without sharp-text glyph tiles while sharp text is on
 * (the native glyph stamp needs the CPU compose). */
static GcFrame s_bottomFrame;
static bool s_bottomAllowed, s_bottomSharpText, s_bottomAlpha;

void PbW2_GpuComposeSetBottomAlpha(bool allowed) {
    __atomic_store_n(&s_bottomAlpha, allowed, __ATOMIC_RELAXED);
}
static struct {
    unsigned asked, built, why[WHY_COUNT];
    uint64_t buildTicks;
    unsigned shown; /* present thread, atomic */
} s_bottom;

void PbW2_GpuComposeSetBottomState(bool allowed, bool sharpText) {
    __atomic_store_n(&s_bottomAllowed, allowed, __ATOMIC_RELAXED);
    __atomic_store_n(&s_bottomSharpText, sharpText, __ATOMIC_RELAXED);
}

void PbW2_GpuComposeNoteBottomShown(void) {
    __atomic_fetch_add(&s_bottom.shown, 1, __ATOMIC_RELAXED);
}

static const GcFrame *bottom_fail(unsigned why) {
    ++s_bottom.why[why];
    return NULL;
}

static void bottom_window(void) {
    if (s_bottom.asked < WINDOW_FRAMES) return;
    char line[160];
    int n = 0;
    for (unsigned w = 0; w < WHY_COUNT && n < (int)sizeof line - 24; ++w)
        if (s_bottom.why[w]) n += snprintf(line + n, sizeof line - (size_t)n, " %s=%u", kWhyNames[w], s_bottom.why[w]);
    if (!n) snprintf(line, sizeof line, " none");
    unsigned buildUs = s_bottom.built ? (unsigned)(s_bottom.buildTicks * 1000000ull /
                                                   ((uint64_t)s_bottom.built * GPUC_TICKS_PER_SEC))
                                      : 0;
    Log_Line("GPUC", "bottom (overlay %u): %u/%u GPU-composed with the top (build avg %u us); presents shown=%u; "
                     "cpu because:%s (setting gpu_compose_bottom, SYSTEM tab)",
             (unsigned)PbW2_SceneCurrentOverlay(), s_bottom.built, s_bottom.asked, buildUs,
             __atomic_exchange_n(&s_bottom.shown, 0, __ATOMIC_RELAXED), line);
    s_bottom.asked = s_bottom.built = 0;
    s_bottom.buildTicks = 0;
    memset(s_bottom.why, 0, sizeof s_bottom.why);
}

/* Game thread, after the top frame was built: the sub engine's frame,
 * or NULL (the bottom stays on the CPU). */
static const GcFrame *build_bottom_frame(void) {
    if (!__atomic_load_n(&s_bottomAllowed, __ATOMIC_RELAXED)) return NULL;
    ++s_bottom.asked;
    uint64_t start = svcGetSystemTick();
    const u8 *regs = pbw2_io + 0x1000;
    u32 dc = reg32(regs, 0);
    if (dc & 0x80u) return bottom_fail(WHY_BLANK);
    const u16 *oam = (dc & 0x1000u) ? (const u16 *)PbW2_VramMap((void *)HW_DB_OAM) : NULL;
    bool has3d;
    if (classify(regs, 1, oam, &has3d) & ~(1u << VETO_MASTER_BRIGHT)) return bottom_fail(WHY_SUBSET);
    /* The sub engine has no 3D layer; its BG0 must be a plain BG. */
    if ((dc & REG_GX_DISPCNT_BG02D3D_MASK) && (dc & 0x100u)) return bottom_fail(WHY_SUBSET);
    if (dc & 0xe000u) return bottom_fail(WHY_WINDOW);
    u16 bldcnt = reg16(regs, 0x50);
    int blendBg = alpha_plan(dc, bldcnt);
    if (blendBg < 0 || (blendBg && !__atomic_load_n(&s_bottomAlpha, __ATOMIC_RELAXED)))
        return bottom_fail(WHY_EFFECT);
    unsigned second = (bldcnt >> 8) & 63;
    GcFrame *frame = &s_bottomFrame;
    PbW2_GcAtlasReset(&frame->atlas);
    frame->count = frame->backCount = 0;
    frame->runCount = 0;
    frame->blend = blendBg > 0;
    frame->windows = false;
    frame->backdropSecond = (second >> 5) & 1;
    if (frame->blend) {
        unsigned alpha = reg16(regs, 0x52);
        unsigned a = alpha & 31, b = (alpha >> 8) & 31;
        frame->eva = a > 16 ? 16 : a;
        frame->evb = b > 16 ? 16 : b;
    }
    frame->layerBright = 0;
    frame->owCount = frame->rectCount = 0;
    frame->bottom = NULL;
    static GcObjScene objects;
    bool haveObjs = oam && PbW2_ComposeObjSource(regs, 1, &objects);
    bool sharpText = __atomic_load_n(&s_bottomSharpText, __ATOMIC_RELAXED);
    unsigned why = build_layers(frame, regs, 1, sharpText, blendBg, second, haveObjs ? &objects : NULL);
    if (why != WHY_COUNT) return bottom_fail(why);
    if (frame->atlas.text) return bottom_fail(WHY_TEXT);
    if (frame->blend) {
        bool visible = false;
        for (unsigned r = 0; r < frame->runCount; ++r)
            visible |= frame->runs[r].first != 0;
        frame->blend = visible;
    }
    frame->text = false;
    const u16 *palette = (const u16 *)PbW2_VramMap((void *)HW_DB_BG_PLTT);
    u16 c = palette[0];
    frame->backdrop = (u16)(((c & 31) << 11) | (((c >> 5) & 31) << 6) | ((c >> 10) & 31));
    frame->bright = reg16(regs, 0x6c);
    s_bottom.buildTicks += svcGetSystemTick() - start;
    ++s_bottom.built;
    return frame;
}

static const GcFrame *build_bottom(void) {
    const GcFrame *frame = build_bottom_frame();
    bottom_window();
    return frame;
}

/* stereo: a pair of DS-resolution eyes (gpu_compose_stereo) rather than
 * a flat native frame; the present must be showing the matching kind.
 * layerDepth: the frame's stereo_2d offsets would move 2D layers per
 * eye on the CPU path (not drawn here: both eyes share one 2D frame). */
static bool build_frame(GcFrame *frame, bool stereo, bool layerDepth) {
    if (PbW2_GpuComposeLevel() != GPUC_DRAW) return false;
    ++s_draw.asked;
    if (stereo) ++s_draw.stereoAsked;
    if (!__atomic_load_n(stereo ? &s_presentStereoAllowed : &s_presentAllowed, __ATOMIC_RELAXED))
        return build_fail(WHY_PRESENT);
    if (layerDepth) return build_fail(WHY_STEREO_2D);
    uint64_t start = svcGetSystemTick();
    const u8 *regs = pbw2_io;
    u32 dc = reg32(regs, 0);
    frame->bottom = NULL;
    if (dc & 0x80u) return build_fail(WHY_BLANK);
    if (!(reg16(pbw2_io, 0x304) & 0x8000u)) return build_fail(WHY_ROUTE);
    const u16 *oam = (dc & 0x1000u) ? (const u16 *)PbW2_VramMap((void *)HW_OAM) : NULL;
    bool has3d;
    /* Master brightness is applied to the finished GPU picture by the
     * present, with compose's own function (PbW2_MasterBright565). */
    if (classify(regs, 0, oam, &has3d) & ~(1u << VETO_MASTER_BRIGHT)) return build_fail(WHY_SUBSET);
    if (!has3d) return build_fail(WHY_NO3D);
    bool sharpText = __atomic_load_n(&s_presentSharpText, __ATOMIC_RELAXED);
    GcAtlas *atlas = &frame->atlas;
    PbW2_GcAtlasReset(atlas);
    frame->count = frame->backCount = 0;
    u16 bldcnt = reg16(regs, 0x50);
    int blendBg = alpha_plan(dc, bldcnt);
    if (blendBg > 0 && !PbW2_PicaGcCanBlend()) return build_fail(WHY_BLEND);
    /* An acting alpha blend agrees with the CPU only within a level
     * (the native top re-blends to approach it; the DS-resolution
     * stereo compose blends in five bits): stereo stays exact unless
     * gpu_compose_stereo_blend accepts that level, as the flat path
     * does (the field's haze blends every frame, so without it the 3D
     * slider kept the whole field on the CPU at 15-18 fps). */
    bool stereoBlend = stereo && __atomic_load_n(&s_presentStereoBlend, __ATOMIC_RELAXED);
    if (stereo && !stereoBlend && blendBg > 0) return build_fail(WHY_STEREO_BLEND);
    unsigned second = (bldcnt >> 8) & 0x3f;
    frame->blend = blendBg > 0;
    frame->runCount = 0;
    frame->eva = frame->evb = 0;
    frame->backdropSecond = frame->bg0Second = 0;
    /* Brightness (setting gpu_compose_bright; classify vetoes it when
     * off): compose_engine's layerBrightness terms. The pass keeps "the
     * pixel's top layer is a target" in the stencil, as alpha keeps
     * "is a second target", and brightens or darkens those pixels last. */
    unsigned effect = bldcnt & REG_G2_BLDCNT_EFFECT_MASK, factor = reg16(regs, 0x54) & 31;
    frame->layerBright = 0;
    frame->brightFactor = 0;
    if ((effect == REG_G2_BLDCNT_EFFECT_INCREASE || effect == REG_G2_BLDCNT_EFFECT_DECREASE) && (bldcnt & 0x3f) &&
        factor) {
        if (!PbW2_PicaGcCanBlend()) return build_fail(WHY_BLEND);
        frame->layerBright = effect == REG_G2_BLDCNT_EFFECT_INCREASE ? GC_BRIGHT_UP : GC_BRIGHT_DOWN;
        frame->brightFactor = (u8)(factor > 16 ? 16 : factor);
        /* The GPU's 8-bit brightness is within a level of compose's:
         * stereo stays exact, as for an acting blend. */
        if (stereo && !stereoBlend) return build_fail(WHY_STEREO_BLEND);
        second = bldcnt & 0x3f;
        frame->backdropSecond = (second >> 5) & 1;
        frame->bg0Second = second & 1;
    }
    if (frame->blend) {
        u16 alpha = reg16(regs, 0x52);
        unsigned eva = alpha & 31, evb = (alpha >> 8) & 31;
        frame->eva = (u8)(eva > 16 ? 16 : eva);
        frame->evb = (u8)(evb > 16 ? 16 : evb);
        frame->backdropSecond = (second >> 5) & 1;
        frame->bg0Second = second & 1;
    }
    static GcObjScene objects;
    bool haveObjs = oam && PbW2_ComposeObjSource(regs, 0, &objects);
    unsigned why = build_layers(frame, regs, 0, sharpText, blendBg, second, haveObjs ? &objects : NULL);
    if (why != WHY_COUNT) return build_fail(why);
    if (!build_windows(frame, regs, dc, haveObjs ? &objects : NULL)) return build_fail(WHY_WINDOW_EDGE);
    /* Sharp text: drawn at DS resolution here; the present stamps the
     * native glyphs over it (PbW2_GcText). Until then such frames
     * stayed on the CPU (cpu because: sharp-text), which in battle
     * was nearly every frame. */
    frame->text = atlas->text;
    /* The present stamps sharp glyphs over the finished picture without
     * the effect: a brightened BG keeps such frames on the CPU (whose
     * native text is off under the effect). */
    if (frame->text && frame->layerBright && (second & 0x1e)) return build_fail(WHY_EFFECT);
    const u16 *palette = (const u16 *)PbW2_VramMap((void *)HW_BG_PLTT);
    u16 c = palette[0];
    frame->backdrop = (u16)(((c & 31) << 11) | (((c >> 5) & 31) << 6) | ((c >> 10) & 31));
    frame->bright = reg16(regs, 0x6c);
    s_draw.buildTicks += svcGetSystemTick() - start;
    ++s_draw.built;
    if (stereo) ++s_draw.stereoBuilt;
    draw_window();
    /* Timed and logged apart ([GPUC] bottom). */
    frame->bottom = build_bottom();
    return true;
}

bool PbW2_GpuComposeBuildFrame(GcFrame *frame) {
    return build_frame(frame, false, false);
}

bool PbW2_GpuComposeBuildStereoFrame(GcFrame *frame, bool layerDepth) {
    return build_frame(frame, true, layerDepth);
}

#endif
