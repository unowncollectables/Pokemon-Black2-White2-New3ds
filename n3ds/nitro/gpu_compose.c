/* SPDX-License-Identifier: GPL-3.0-or-later */
/* GPU 2D compositor, stage 0: eligibility census (grok/mega-perf).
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
#include "log.h"
#include "scene.h"
#include "nitro/gx.h"

#include <stdio.h>
#include <string.h>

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
} Census;

static bool s_enabled;
static Census s_census[2];

void PbW2_GpuComposeSetEnabled(bool enabled) {
    if (enabled != s_enabled)
        Log_Line("GPUC", "GPU compositor census: %s (setting gpu_compose, SYSTEM tab; stage 0 draws nothing)",
                 enabled ? "on" : "off");
    s_enabled = enabled;
}

bool PbW2_GpuComposeEnabled(void) {
    return s_enabled;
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

static unsigned classify(const u8 *regs, int is_sub, const u16 *oam, bool *has3d) {
    unsigned vetoes = 0;
    u32 dc = reg32(regs, 0);
    unsigned bgOn = (dc >> 8) & 15;
    *has3d = !is_sub && (dc & REG_GX_DISPCNT_BG02D3D_MASK) && (bgOn & 1);
    if (((dc >> 16) & 3) != 1) vetoes |= 1u << VETO_DISPLAY_MODE;
    /* Mode 0 is four text BGs. Higher modes make BG2/BG3 affine or
     * bitmap; they veto only when that BG is actually shown. */
    unsigned bgmode = dc & 7;
    if ((bgmode >= 1 && (bgOn & 8)) || (bgmode >= 2 && (bgOn & 4)) || bgmode == 6) vetoes |= 1u << VETO_BG_MODE;
    if (dc & 0x40000000u) vetoes |= 1u << VETO_EXT_PALETTE;
    if (dc & 0xe000u) vetoes |= 1u << VETO_WINDOW;
    u16 bldcnt = reg16(regs, 0x50);
    unsigned effect = bldcnt & REG_G2_BLDCNT_EFFECT_MASK;
    if (effect && (bldcnt & 0x3f)) vetoes |= 1u << VETO_EFFECT;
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
            else if (mode == 2) vetoes |= 1u << VETO_OBJ_WINDOW;
            else if (mode == 3) vetoes |= 1u << VETO_OBJ_BITMAP;
        }
    }
    return vetoes;
}

void PbW2_GpuComposeCensus(const u8 *regs, int is_sub, const u16 *oam) {
    if (!s_enabled) return;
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
    for (unsigned v = 0; v < VETO_COUNT; ++v)
        if (vetoes & (1u << v)) ++c->veto[v];
    if (c->frames < WINDOW_FRAMES) return;
    char line[256];
    int n = 0;
    for (unsigned v = 0; v < VETO_COUNT && n < (int)sizeof line - 24; ++v)
        if (c->veto[v]) n += snprintf(line + n, sizeof line - (size_t)n, " %s=%u", kVetoNames[v], c->veto[v]);
    if (!n) snprintf(line, sizeof line, " none");
    Log_Line("GPUC", "%s engine (overlay %u): %u/%u frames in the stage-1 subset (%u with 3D on BG0, %u of them wide); vetoes:%s",
             is_sub ? "sub" : "main", (unsigned)PbW2_SceneCurrentOverlay(), c->eligible, c->frames, c->with3d,
             c->wide3d, line);
    memset(c, 0, sizeof *c);
}

#endif
