/* SPDX-License-Identifier: GPL-3.0-or-later */
/* 2D engine software compositor. Logic adapted from Pokemon Platinum 3DS
 * widecomp.c (GPL-3.0, unowncollectables/3ds-platinum). */

#pragma once

#include "types.h"
#include <stdbool.h>

#if defined(PBW2_LINK_GAME)

void PbW2_ComposeScreensWithText(u16 *top_rgb565, u16 *bottom_rgb565, u32 *topInk, u32 *bottomInk);
int PbW2_ComposeScreens(u16 *top_rgb565, u16 *bottom_rgb565);
/* The phases PbW2_ComposeScreensWithText runs, exposed for present:
 * Begin (present thread) -> Main and Sub (may run concurrently;
 * compose scratch is per-engine) -> FinishWide (present thread,
 * after both). PbW2_ComposeMainUpper returns the LCD routing Begin
 * sampled for the frame being composed. */
void PbW2_ComposeBegin(u32 *topInk, u32 *bottomInk);
/* CPU right eye after FinishWide. Keep the left pass's LCD routing. */
void PbW2_ComposeRightEye(u16 *top, u32 *ink);
int PbW2_ComposeMainUpper(void);
void PbW2_ComposeMainScreen(u16 *top_rgb565, u16 *bottom_rgb565, u32 *topInk, u32 *bottomInk);
void PbW2_ComposeSubScreen(u16 *top_rgb565, u16 *bottom_rgb565, u32 *topInk, u32 *bottomInk);
void PbW2_ComposeFinishWide(u16 *top_rgb565, u16 *bottom_rgb565);
/* 2D draw split (setting compose_split). A row runner calls
 * fn(ctx, 0) on the calling thread and fn(ctx, 1) on a helper core at
 * the same time, and returns once both have finished; it returns false,
 * having run nothing, when it cannot. Present installs one; with none
 * (test-g3) every compose draws its rows on one thread.
 * PbW2_ComposeSetRowSplit turns the split on for the main-engine
 * composes the present thread runs next (present clears it after its
 * main-screen compose, so the compose worker never splits). */
typedef void (*PbW2_ComposeRowsFn)(void *ctx, unsigned lane);
typedef bool (*PbW2_ComposeRowRunner)(PbW2_ComposeRowsFn fn, void *ctx);
void PbW2_ComposeSetRowRunner(PbW2_ComposeRowRunner runner);
void PbW2_ComposeSetRowSplit(bool on);
/* Stereo: per-eye disparity (DS pixels, signed; >0 right eye, <0 left
 * eye, 0 flat) applied to the 3D layer when the main engine is
 * composed for the top screen. Set before each compose; the flat
 * default is 0 and present restores 0 after its eye passes. */
void PbW2_ComposeSetEyeShift(int shiftPx);
/* Stereo 2D depth mode (SoulSilver's stereo_2d), pushed by settings:
 * 0 = off, 1 = gentle per-priority shifts, 2 = FOE DEEPER (gentle +
 * the battle priority-3 row split). Applied to the right-eye main
 * compose only, as HOFS offsets in a copy of the engine registers,
 * and only while the rasterizer's parallax model is enabled and the
 * published frame is not a field frame. */
void PbW2_ComposeSetStereo2dMode(int mode);
/* Sharp-text reuse (setting text_reuse, SYSTEM tab, off by default):
 * the ink pass over a GPU-composed top reuses its last output while
 * every 2D input it reads is unchanged, instead of drawing the main
 * engine's 2D again for each present. Same picture. */
void PbW2_ComposeSetInkReuse(bool on);
void PbW2_ComposeSetMenuEdges(bool enabled);
const u16 *PbW2_TopSides(void);
const u16 *PbW2_NativeTop(void);
/* Harness: which native top pixels (400x240) the last main compose
 * brightened under setting gpu_compose_bright; NULL if none. */
const u8 *PbW2_ComposeNativeBrightMask(void);
/* GPU compositor stage 2 (gpu_compose = draw): the GPU-composed top
 * picture this compose took instead of composing the main engine
 * (NULL if none): 240x400 RGB5A1 in top-framebuffer layout, with the
 * compositor output's sequence number in *seq. Held until
 * PbW2_ComposeReleaseGcTop (or the next Begin). */
const u16 *PbW2_ComposeGcTop(u32 *seq);
/* With a stereo GPU-composed top (gpu_compose_stereo): the right eye's
 * picture, same layout and lifetime as PbW2_ComposeGcTop's. NULL when
 * the taken top is flat. */
const u16 *PbW2_ComposeGcTopRight(void);
/* The taken GPU picture's MASTER_BRIGHT (0 when none is taken), and
 * compose's master-brightness function over RGB565 pixels: the present
 * applies it to the converted picture exactly as compose applies it to
 * the native top (grok/mega-perf-7). */
u16 PbW2_ComposeGcTopBright(void);
void PbW2_MasterBright565(u16 *fb, unsigned pixels, u16 reg);
void PbW2_ComposeReleaseGcTop(void);
/* The bottom screen (setting gpu_compose_bottom). Present thread,
 * after Begin and before the engine composes: takes the GPU-composed
 * top now (as ComposeMainScreen would, flat with the main engine on
 * top), so the present knows before it kicks the sub engine's compose
 * whether the taken frame carries the bottom picture. ComposeGcBottom
 * returns that picture (240x320 RGB5A1 in bottom-framebuffer layout)
 * and its MASTER_BRIGHT, or NULL; held with the top until
 * PbW2_ComposeReleaseGcTop. */
void PbW2_ComposeTakeGcTop(void);
const u16 *PbW2_ComposeGcBottom(u16 *bright);
/* Snapshot of the inputs to the main engine's wide-extension gate
 * from its most recent compose, kept only for present's
 * variant-change logging: the five extend terms (published wide,
 * DISPCNT display mode, BG0 brightness, BG0 alpha, published
 * native), whether BG0 carried the 3D layer at all, and the wide
 * camera's POWCNT routing bit. Observation only - nothing consumes
 * it for behaviour. */
typedef struct {
    bool publishedWide;
    int displayMode;
    bool bg0Brightness;
    bool bg0Alpha;
    bool publishedNative;
    bool bg0On3d;
    bool powcntRouted;
} PbW2_ExtendGate;
const PbW2_ExtendGate *PbW2_ComposeExtendGate(void);
/* 320x192 wide-layout pictures for the current frame (wide_layout.c),
 * or NULL when the scene has no layout or the layout declined. */
const u16 *PbW2_WideTop(void);
const u16 *PbW2_WideBottom(void);
int PbW2_GameDisplayReady(void);
void PbW2_GxDisplayTrace(void);
/* Game thread, after its V-blank handler: latches a display capture
 * armed into an LCDC bank (see capture_main). */
void PbW2_ComposeLatchCapture(void);

#endif