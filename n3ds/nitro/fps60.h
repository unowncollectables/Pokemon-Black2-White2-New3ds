/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

/* 60 fps field (setting fps60, SYSTEM tab, default on): an in-between
 * 3D picture halfway between each pair of field ticks. 60 fps battles
 * (setting battle60) use the same pictures between the battle's 3D
 * ticks. fps60.c has the design; g3_raster.c records and draws,
 * g3_pica.c composes and hands the picture to the present. The game
 * itself is untouched. */

#include <stdbool.h>
#include <stdint.h>

enum { FPS60_NO_RUN = 0xffff };

/* Settings (any thread): 0 off, 1 on. Field frames (fps60). */
void PbW2_Fps60SetMode(int mode);
/* Settings (any thread): 0 off, 1 on. Battle frames (battle60). */
void PbW2_Fps60SetBattle(int mode);

/* Game thread (or the 3D worker, which the game thread drains before
 * every publish): true while vertices are being recorded. */
bool PbW2_Fps60Recording(void);

/* One emitted vertex: clipFx is the MtxFx44 the vertex was transformed
 * with (fx32 [4][4]), viewport the VIEWPORT word, xyz the object-space
 * coordinates. Returns the vertex's run (the stretch of vertices drawn
 * under one clip matrix), or FPS60_NO_RUN. */
uint16_t PbW2_Fps60Run(const void *clipFx, uint32_t viewport, const int16_t xyz[3]);

/* Game thread, once per new (not reused) GPU frame, before its render:
 * gc says the frame can be GPU-composed (flat, native wide, last frame
 * composed on the GPU), scene is the frame's PBW2_G3_SCENE_* (1 field,
 * 2 battle), width the 3D width (256 or 320). Pairs this frame's runs
 * with the previous frame's and returns true when the in-between
 * picture is drawn. */
bool PbW2_Fps60Prepare(bool gc, int scene, unsigned width);
/* Adaptive field and battle poses require the GPU matrix shader. If its
 * preflight fails, draw the real picture alone. */
bool PbW2_Fps60PrepareGpu(bool gc, int scene, unsigned width, bool shader);
bool PbW2_Fps60ShaderOnly(void);
void PbW2_Fps60ShaderDeclined(void);

/* The in-between position of one screen-space vertex of the frame just
 * prepared: v = {x, y, z, 1/w, s, t, r, g, b} as the rasterizer keeps
 * it (s..b already divided by w). Moves it in place. */
void PbW2_Fps60MidVertex(uint16_t run, float v[9]);

/* Four shader dot products in PICA coordinates for the prepared run.
 * False asks the raster to use the ordinary CPU halfway walk. */
bool PbW2_Fps60MidMatrix(uint16_t run, bool wBuffer, float rows[16]);

/* Game thread: the in-between pass's CPU cost, around its triangle walk,
 * and whether it was dropped (arena full or no compositor set). */
void PbW2_Fps60MidBegin(void);
void PbW2_Fps60MidEnd(bool drawn);

/* Game thread, at the end of every publish: gpu says the frame was a
 * GPU frame, reused that its 3D output was reused. Starts the next
 * frame's run table. */
void PbW2_Fps60EndFrame(bool gpu, bool reused);

/* Game thread: drop both run tables (raster reset). */
void PbW2_Fps60Reset(void);
/* Safe during a field update, even with a geometry worker recording. */
void PbW2_Fps60Transition(void);

/* Game thread (g3_pica.c): no compositor set was free for the
 * in-between picture of this frame. */
void PbW2_Fps60NoteNoSet(void);

/* Present thread: an in-between picture went to the LCD. */
void PbW2_Fps60NoteShown(void);
