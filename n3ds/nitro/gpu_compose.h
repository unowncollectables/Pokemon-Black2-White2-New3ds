/* SPDX-License-Identifier: GPL-3.0-or-later */
/* GPU 2D compositor. Stage 0 (grok/mega-perf): eligibility census.
 * Stage 2 (grok/mega-perf-5): eligible native field frames composed
 * and presented on the GPU (gc_atlas.h, g3_pica.c). Port target:
 * SoulSilver/Platinum 3DS platform/gpucomp.c (GPL-3.0,
 * unowncollectables/soulsilver3ds and 3ds-platinum). Setting
 * gpu_compose (SYSTEM tab): 0 off, 1 census, 2 draw (default). */
#pragma once

#include "types.h"
#include <stdbool.h>

#if defined(PBW2_LINK_GAME)
struct GcFrame;

enum { GPUC_OFF = 0, GPUC_CENSUS = 1, GPUC_DRAW = 2 };
void PbW2_GpuComposeSetLevel(int level);
void PbW2_GpuComposeSetWindows(bool allowed);
/* Setting gpu_compose_bright (SYSTEM, default on): brightness effects
 * (BLDCNT increase/decrease with BLDY > 0: the battle's 3D dimming,
 * 0x00c1, and field fades, 0x00c8) compose on the GPU, and the CPU
 * compose keeps the native top for them (ds2d_compose.c). Off: both
 * paths exactly as before. */
void PbW2_GpuComposeSetBright(bool allowed);
void PbW2_GpuComposeSetBottomAlpha(bool allowed);
bool PbW2_GpuComposeBrightAllowed(void);
int PbW2_GpuComposeLevel(void);
/* The census runs at level 1 and 2. */
bool PbW2_GpuComposeEnabled(void);
/* Classifies one engine compose against the subset the GPU compositor
 * will handle first. regs = the engine's 0x70-byte register block,
 * oam = its 128-entry OAM copy (NULL when OBJs are off). Counts only. */
void PbW2_GpuComposeCensus(const u8 *regs, int is_sub, const u16 *oam);

/* Present thread, every present: whether the present can show a GPU
 * composed top picture right now (draw level, flat, main engine on
 * the top LCD, wide field on) and whether sharp text is in use (the
 * GPU pass does not stamp native text, so a frame with glyphs stays
 * on the CPU). Read by the game thread. */
void PbW2_GpuComposeSetPresentState(bool allowed, bool sharpText);
bool PbW2_GpuComposePresentAllowed(void);
/* Game thread, for a native (400x240) GPU frame about to finish:
 * builds *frame from the live main-engine state if the draw level is
 * on and the frame is in the stage-2 subset. False = CPU path. */
bool PbW2_GpuComposeBuildFrame(struct GcFrame *frame);
/* The 3D slider (setting gpu_compose_stereo). Present thread, every
 * present: whether it would show a GPU-composed stereo pair (draw
 * level, slider up, wide field, sharp scaling, the setting on). Game
 * thread, for a stereo frame rendered at DS resolution (320x192 per
 * eye) about to finish: builds *frame - the 2D layers both eyes share -
 * from the live main-engine state, as BuildFrame does, without an
 * acting alpha blend; layerDepth = stereo_2d would offset 2D layers per
 * eye (both stay on the CPU, as the pair must equal the CPU stereo
 * picture pixel for pixel). The raster then
 * notes a built pair it kept on the CPU for translucent 3D. */
void PbW2_GpuComposeSetStereoState(bool allowed);
bool PbW2_GpuComposeStereoAllowed(void);
bool PbW2_GpuComposeBuildStereoFrame(struct GcFrame *frame, bool layerDepth);
void PbW2_GpuComposeNoteStereoTranslucent(void);
/* Setting gpu_compose_stereo_blend (present thread, every present): a
 * stereo pair may also carry an acting alpha blend, a brightness effect
 * or translucent 3D, which the GPU blends in 8 bits where the CPU stereo
 * path uses five (pixels can be one level apart, as on the flat path). */
void PbW2_GpuComposeSetStereoBlend(bool allowed);
bool PbW2_GpuComposeStereoBlend(void);
/* Present thread: a GPU-composed picture was shown (fresh = a picture
 * not shown before) or the present had to fall back. Counters only. */
void PbW2_GpuComposeNoteShown(bool fresh);
void PbW2_GpuComposeNoteFallback(void);
/* The bottom screen (setting gpu_compose_bottom, gpu_compose.c has the
 * subset). Present thread, every present: whether the present would
 * show a GPU-composed bottom (bottom drawn, filling the LCD with sharp
 * scaling) and whether sharp text is in use on it. A built top frame
 * then carries the sub engine's frame in GcFrame.bottom. */
void PbW2_GpuComposeSetBottomState(bool allowed, bool sharpText);
void PbW2_GpuComposeNoteBottomShown(void);
#endif
