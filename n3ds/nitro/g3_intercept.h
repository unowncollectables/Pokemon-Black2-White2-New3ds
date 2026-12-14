/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include "types.h"

#include <stdbool.h>
#include <stddef.h>

void PbW2_G3FifoWord(u32 word);
void PbW2_G3Command(u32 opcode, const u32 *params);

/* Whether the 3D queue fast path (setting g3_queue_fast) is on; see
 * PbW2_G3SetQueueFast below. Declared outside the PBW2_LINK_GAME block
 * because src/system/main.c reads it for its [PERF] map draw line, and
 * the game's C is compiled without PBW2_LINK_GAME. */
bool PbW2_G3QueueFast(void);

#if defined(PBW2_LINK_GAME)

void PbW2_G3InterceptInit(void);
void PbW2_G3RecordFifo(const void *src, u32 words);
void PbW2_G3Compose(int is_main, u16 *fb_rgb565);

/* GX record/replay support (g3_replay.c): opaque save/restore of the
 * intercept's full matrix state, and the replay mode in which test
 * commands are suppressed and the clip matrix carries the right
 * eye's projection shift. */
size_t PbW2_G3InterceptStateSize(void);
void PbW2_G3InterceptStateSave(void *dst);
void PbW2_G3InterceptStateRestore(const void *src);
void PbW2_G3InterceptReplayBegin(float ndcShiftX);
void PbW2_G3InterceptReplayEnd(void);

/* Output-identical GX fast paths (grok/mega-perf-3, setting gx_fast,
 * SYSTEM tab, default on): the FIFO whole-packet dispatch and the
 * clip-matrix cache here, and the vertex conversion, lighting memo and
 * material memo in g3_raster.c. Each is proven against its reference
 * (n3ds/tests/g3_fast.c on the host; test-g3 with PBW2_G3_SELFCHECK on
 * the ARM11). Off runs the reference code. Any thread may set it; the
 * game thread reads it once per command. */
void PbW2_G3SetFastPaths(bool enabled);

/* Deferred raster submission (setting g3_thread; SoulSilver's
 * g3_thread, soulsilver3ds/platform/g3soft.cpp). The matrix stack,
 * BOX_TEST and the matrix reads the game makes stay on the game
 * thread; every command the rasterizer runs is recorded instead, with
 * the matrices, 3D registers and VRAMCNT it will read, and run later
 * at a drain point (the end of the frame, after the VBlank wait; a
 * VRAM upload; a full queue; any raster call from outside).
 * 0 = off (direct, as before). 2 (ON, the default) = run on the
 * worker thread on another core. 1 (CHECK) = deferred on the game
 * thread itself: no speed-up, but every frame takes the record
 * path, so test-g3 and a hardware run can prove the records carry all
 * the raster reads. Applies at the next swap. */
void PbW2_G3SetDeferMode(int mode);
int PbW2_G3DeferMode(void);
/* 3D queue fast path (setting g3_queue_fast, SYSTEM tab, default off;
 * claude/map-draw): with g3_thread on, the game thread and the worker
 * touch each other's queue counters far less often (the tail is read
 * only when the free space runs out and published every few thousand
 * words), and the VRAM bank check per vertex reads two words. Same
 * records, same order, same picture. Any thread may set it. */
void PbW2_G3SetQueueFast(bool enabled);
/* 3D hand-off (setting g3_handoff, off by default; g3_thread ON only):
 * the game thread follows only the matrix and box test commands and
 * hands the rest of the 3D command stream to the worker as it came,
 * instead of recording every command with its matrices. Not while
 * stereo replay records a frame (3D slider up). Game thread. */
void PbW2_G3SetHandoff(bool enabled);
/* Run every recorded command now (game thread; no-op when nothing is
 * queued or while a drain is already running). */
void PbW2_G3DeferDrain(void);
/* Before a VRAM write (game thread): banks is the write's mask of
 * banks A-G (bit 0 = A, 0 for BG, OBJ, palette or OAM memory). True
 * when 3D work is queued, setting g3_vram_skip is on and nothing
 * queued can read those banks: the write goes ahead without waiting
 * for the queue. False: drain first, as always. Counts every write
 * made with 3D work queued, for the [G3THR] line. */
bool PbW2_G3DeferVramWrite(u32 banks);
void PbW2_G3SetVramWriteSkip(bool enabled);
/* PbW2_G3RasterDeferSwap's g3_thread side (game thread). Opening the
 * swap window (true) is recorded when deferring, and then returns true:
 * the runner applies it in order. Closing it (false) runs the queue and
 * returns false, so the raster publishes a held swap. */
bool PbW2_G3DeferSwapWindow(bool enabled);
extern unsigned char PbW2_G3Fast;
#ifdef PBW2_G3_SELFCHECK
/* Fast results that disagreed with their reference (test builds). */
extern unsigned PbW2_G3SelfCheckFails, PbW2_G3SelfCheckRuns;
#endif

#endif
