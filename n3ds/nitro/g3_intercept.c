/* SPDX-License-Identifier: GPL-3.0-or-later */
/* DS GXFIFO decoder and geometry engine matrix state.
 * Packet shortcut layout adapted from unowncollectables/Pokemon-HeartGold-SoulSilver-New3ds
 * (soulsilver3ds/platform/g3packet.c, GPL-3.0). */
#include "g3_intercept.h"

#if defined(PBW2_LINK_GAME)

#include "btl_prof.h"
#include "g3_fast.h"
#include "g3_raster.h"
#include "g3_replay.h"
#include "log.h"
#include "nitro/gx.h"
#include "types.h"
#include "workers.h"

#include <3ds.h>
#include <stdlib.h>
#include <string.h>
/* [HANG] breadcrumb for game-thread waits (hang_watch.c). */
extern void HangWatch_GameWait(const char *site);

/* Packed commands are consumed in FIFO order, including commands split across writes. */
static const u8 s_arguments[0x73] = {
    [0x10] = 1, [0x12] = 1, [0x13] = 1, [0x14] = 1,
    [0x16] = 16, [0x17] = 12, [0x18] = 16, [0x19] = 12, [0x1a] = 9, [0x1b] = 3, [0x1c] = 3,
    [0x20] = 1, [0x21] = 1, [0x22] = 1, [0x23] = 2, [0x24] = 1, [0x25] = 1,
    [0x26] = 1, [0x27] = 1, [0x28] = 1, [0x29] = 1, [0x2a] = 1, [0x2b] = 1,
    [0x30] = 1, [0x31] = 1, [0x32] = 1, [0x33] = 1, [0x34] = 32, [0x40] = 1,
    [0x50] = 1, [0x60] = 1, [0x70] = 3, [0x71] = 2, [0x72] = 1,
};

static struct {
    u32 opcodes;
    unsigned remaining;
    unsigned count;
    u32 args[32];
} s_packet;
static MtxFx44 s_matrix[4];
static MtxFx44 s_positionStack[32], s_vectorStack[32];
static MtxFx44 s_projectionStack, s_textureStack;
static unsigned s_mode, s_depth;
static MtxFx44 s_clip;
static int s_clipDirty;

/* GX fast paths (g3_intercept.h). */
unsigned char PbW2_G3Fast = 1;
#ifdef PBW2_G3_SELFCHECK
unsigned PbW2_G3SelfCheckFails, PbW2_G3SelfCheckRuns;
#endif

void PbW2_G3SetFastPaths(bool enabled) {
    unsigned char was = __atomic_exchange_n(&PbW2_G3Fast, enabled ? 1 : 0, __ATOMIC_RELAXED);
    if (was != (enabled ? 1 : 0))
        Log_Line("GPU", "gx fast paths: %s (setting gx_fast, SYSTEM tab)", enabled ? "on" : "off");
}

/* Clip-matrix cache per position-stack slot (the "mtx" stage).
 *
 * The clip matrix is position x projection (plus the replay eye shift),
 * rebuilt with a 64-multiply MTX_Concat44 on the first vertex after any
 * matrix change. Skinned models RESTORE a stored bone matrix before each
 * bone's vertices (battle: ~1,100 matrix commands a frame), so the same
 * few products are rebuilt over and over. Each slot remembers the clip
 * matrix last built while the position matrix was a copy of that slot,
 * tagged with s_clipEpoch. The epoch moves whenever anything else the
 * product depends on can have changed: a projection load/mult/restore,
 * replay begin/end (eye shift), the snapshot restore and init. A slot's
 * cache is dropped when the slot is overwritten (STORE / PUSH) - unless
 * the clip matrix is current at that moment, in which case it is the
 * product for exactly the stored contents and is kept. RESTORE / POP
 * of a slot whose tag matches therefore gets the identical bits
 * MTX_Concat44 would produce, without the multiplies. s_posSlot names
 * the slot the current position matrix is a copy of (-1 after any
 * position change), so a rebuild after RESTORE can fill the slot. */
static MtxFx44 s_slotClip[32];
static u32 s_slotClipEpoch[32]; /* 0 = never valid; the epoch starts at 1 */
static u32 s_clipEpoch = 1;
static int s_posSlot = -1;

/* Deferred submission (g3_intercept.h): false whenever s_clip, the
 * texture or the vector matrix may differ from the copy last recorded. */
static bool s_mtxSent;
static void defer_init(void);

static void clip_cache_invalidate(void) {
    if (++s_clipEpoch == 0) {
        /* Wrapped: clear every tag so no stale slot can match. */
        memset(s_slotClipEpoch, 0, sizeof s_slotClipEpoch);
        s_clipEpoch = 1;
    }
    s_posSlot = -1;
}

/* GX record/replay (g3_replay.c): while s_replaying is set, commands
 * are being re-executed from a recorded stream — test commands are
 * suppressed and the clip matrix carries the right eye's projection
 * shift. s_recActive caches the recorder's state so the per-command
 * cost while recording is off is a single branch. */
static bool s_replaying;
static float s_replayShift;
static bool s_recActive;
static void calibrate_sample_bias(void);

/* The intercept's complete state, for the recorder's frame-start /
 * frame-end snapshots. The packet decoder state is excluded: it is
 * always empty at a command boundary, and replay feeds whole commands
 * directly, bypassing the decoder. */
typedef struct {
    MtxFx44 matrix[4];
    MtxFx44 positionStack[32], vectorStack[32];
    MtxFx44 projectionStack, textureStack;
    MtxFx44 clip;
    unsigned mode, depth;
    int clipDirty;
} InterceptState;

size_t PbW2_G3InterceptStateSize(void) {
    return sizeof(InterceptState);
}

void PbW2_G3InterceptStateSave(void *dst) {
    InterceptState *state = dst;
    memcpy(state->matrix, s_matrix, sizeof state->matrix);
    memcpy(state->positionStack, s_positionStack, sizeof state->positionStack);
    memcpy(state->vectorStack, s_vectorStack, sizeof state->vectorStack);
    state->projectionStack = s_projectionStack;
    state->textureStack = s_textureStack;
    state->clip = s_clip;
    state->mode = s_mode;
    state->depth = s_depth;
    state->clipDirty = s_clipDirty;
}

/* 3D hand-off (PbW2_G3SetHandoff). The game thread keeps its matrix
 * state as always (G3X_GetClipMtx, G3X_GetVectorMtx and the box test
 * read it) but runs only the matrix and box test commands; the queue
 * carries the command stream itself, whole FIFO sends as one record,
 * and the runner keeps its own copy of the matrix state (s_hand) and
 * runs every command on it. The copy starts from a snapshot of the
 * game thread's state (DEFER_HSYNC) whenever the two may differ, and
 * every HAND_CHECK_EVERY records the game thread sends its matrices
 * for the runner to compare (DEFER_HCHECK); a difference is counted
 * and the next record resends the snapshot. */
static unsigned char s_handWanted;  /* setting g3_handoff */
static bool s_handSynced;           /* game thread: s_hand matches the game thread's state */
static unsigned s_handSinceCheck;   /* game thread */
static unsigned char s_handResync;  /* the runner sets it after a failed check */
static unsigned s_handMismatches;   /* the runner adds, the log line reads and clears */
static InterceptState s_hand;       /* the runner's copy */
static struct {
    unsigned blocks, blockWords, commands, syncs, checks, splitPackets, stereoFrames;
} s_handStats;
enum { HAND_SYNC_WORDS = (sizeof(InterceptState) + 3) / 4, HAND_CHECK_WORDS = 64 + 2, HAND_CHECK_EVERY = 32 };

void PbW2_G3InterceptStateRestore(const void *src) {
    const InterceptState *state = src;
    s_handSynced = false;
    memcpy(s_matrix, state->matrix, sizeof s_matrix);
    memcpy(s_positionStack, state->positionStack, sizeof s_positionStack);
    memcpy(s_vectorStack, state->vectorStack, sizeof s_vectorStack);
    s_projectionStack = state->projectionStack;
    s_textureStack = state->textureStack;
    s_clip = state->clip;
    s_mode = state->mode;
    s_depth = state->depth;
    s_clipDirty = state->clipDirty;
    s_mtxSent = false;
    clip_cache_invalidate();
}

void PbW2_G3InterceptReplayBegin(float ndcShiftX) {
    s_replaying = true;
    s_replayShift = ndcShiftX;
    s_clipDirty = 1;
    clip_cache_invalidate();
}

void PbW2_G3InterceptReplayEnd(void) {
    s_replaying = false;
    s_replayShift = 0.0f;
    s_clipDirty = 1;
    clip_cache_invalidate();
}

void PbW2_G3InterceptInit(void) {
    memset(&s_packet, 0, sizeof s_packet);
    s_handSynced = false;
    for (unsigned i = 0; i < 4; ++i) {
        MTX_Identity44_(&s_matrix[i]);
    }
    for (unsigned i = 0; i < 32; ++i) {
        s_positionStack[i] = s_matrix[GX_MTXMODE_POSITION];
        s_vectorStack[i] = s_matrix[GX_MTXMODE_POSITION_VECTOR];
    }
    s_projectionStack = s_matrix[GX_MTXMODE_PROJECTION];
    s_textureStack = s_matrix[GX_MTXMODE_TEXTURE];
    s_mode = GX_MTXMODE_PROJECTION;
    s_depth = 0;
    s_clipDirty = 1;
    s_replaying = false;
    s_replayShift = 0.0f;
    s_recActive = false;
    memset(s_slotClipEpoch, 0, sizeof s_slotClipEpoch);
    s_clipEpoch = 1;
    s_posSlot = -1;
    s_mtxSent = false;
    PbW2_G3RasterReset();
    PbW2_G3ReplayInit();
    calibrate_sample_bias();
    defer_init();
}

/* Battle draw detail counters (btl_prof.h). Game thread only. */
PbW2_G3ProfCounters PbW2_G3Prof;
uint32_t PbW2_GxSampleBias;
uint8_t PbW2_GxSampleOn;

/* The cheapest of 64 back-to-back tick-read pairs: the fixed cost a
 * sampled split measurement carries on top of the work it times. */
static void calibrate_sample_bias(void) {
    uint64_t best = ~0ull;
    for (unsigned i = 0; i < 64; ++i) {
        uint64_t a = svcGetSystemTick();
        uint64_t b = svcGetSystemTick();
        if (b - a < best) best = b - a;
    }
    PbW2_GxSampleBias = (uint32_t)best;
    PbW2_GxSampleOn = Log_Verbose();
}
static bool s_inFifo;

static void store_matrix(unsigned index, int restore) {
    unsigned mode = s_mode;
    s_mtxSent = false;
    if (restore) s_clipDirty = 1;
    if (mode == GX_MTXMODE_PROJECTION || mode == GX_MTXMODE_TEXTURE) {
        MtxFx44 *saved = mode == GX_MTXMODE_PROJECTION ? &s_projectionStack : &s_textureStack;
        if (restore) s_matrix[mode] = *saved;
        else *saved = s_matrix[mode];
        if (restore && mode == GX_MTXMODE_PROJECTION) clip_cache_invalidate();
    } else if (restore) {
        s_matrix[GX_MTXMODE_POSITION] = s_positionStack[index];
        s_matrix[GX_MTXMODE_POSITION_VECTOR] = s_vectorStack[index];
        s_posSlot = (int)index;
        if (PbW2_G3Fast && s_slotClipEpoch[index] == s_clipEpoch) {
            s_clip = s_slotClip[index];
            s_clipDirty = 0;
            ++PbW2_G3Prof.fastClipHits;
#ifdef PBW2_G3_SELFCHECK
            MtxFx44 ref;
            G3X_GetClipMtx(&ref);
            ++PbW2_G3SelfCheckRuns;
            if (memcmp(&ref, &s_clip, sizeof ref)) ++PbW2_G3SelfCheckFails;
#endif
        }
    } else {
        s_positionStack[index] = s_matrix[GX_MTXMODE_POSITION];
        s_vectorStack[index] = s_matrix[GX_MTXMODE_POSITION_VECTOR];
        /* The slot now holds the current position matrix: its cached
         * product is the current clip matrix if that is up to date,
         * and unknown otherwise. */
        if (!s_clipDirty) {
            s_slotClip[index] = s_clip;
            s_slotClipEpoch[index] = s_clipEpoch;
        } else {
            s_slotClipEpoch[index] = 0;
        }
        s_posSlot = (int)index;
    }
}

/* Sampled-timing counters for the [PERF2] gx split (btl_prof.h). */
static u32 s_mtxSample, s_cmdSample;

static void update_clip_matrix(void) {
    if (s_clipDirty) {
        u64 start = PbW2_GxSampleStart(&s_mtxSample);
        G3X_GetClipMtx(&s_clip);
        s_clipDirty = 0;
        s_mtxSent = false;
        if (s_posSlot >= 0) {
            s_slotClip[s_posSlot] = s_clip;
            s_slotClipEpoch[s_posSlot] = s_clipEpoch;
        }
        PbW2_GxSampleEnd(start, &PbW2_G3Prof.estMtxTicks);
    }
}

static void box_test(const u32 *params) {
    update_clip_matrix();
    s32 origin[3] = {(s16)params[0], (s16)(params[0] >> 16), (s16)params[1]};
    s32 extent[3] = {(s16)(params[1] >> 16), (s16)params[2], (s16)(params[2] >> 16)};
    unsigned outside = 0x3f;
    bool wide = PbW2_G3WideCamera();
    /* The game submits boxes before the worker sees this frame.
     * Keep the larger field frustum here. Per-primitive clipping still
     * restricts captures, stereo and non-field views to their own size. */
    bool expand = wide && PbW2_G3NativeBounds();
    for (unsigned corner = 0; corner < 8 && outside; ++corner) {
        s64 clip[4];
        for (unsigned column = 0; column < 4; ++column) {
            clip[column] = (s64)FX32_ONE * s_clip.m[3][column];
            for (unsigned axis = 0; axis < 3; ++axis) {
                s32 coordinate = origin[axis];
                if (corner & (1u << axis)) coordinate += extent[axis];
                clip[column] += (s64)coordinate * s_clip.m[axis][column];
            }
        }
        for (unsigned axis = 0; axis < 3; ++axis) {
            s64 limit = wide && axis == 0 ? clip[3] * 5 / 4 : clip[3];
            if (expand && axis < 2) limit = limit * 5 / 4;
            if (clip[axis] >= -limit) outside &= ~(1u << (2 * axis));
            if (clip[axis] <= limit) outside &= ~(2u << (2 * axis));
        }
    }
    /* Keep intersecting boxes for the rasterizer to clip per primitive. */
    reg_G3X_GXSTAT &= ~(REG_G3X_GXSTAT_TB_MASK | REG_G3X_GXSTAT_TR_MASK);
    if (!outside) reg_G3X_GXSTAT |= REG_G3X_GXSTAT_TR_MASK;
}

/* ---- Deferred raster submission (g3_intercept.h) ----
 *
 * The queue is a flat array of u32 records, each a header word
 * (kind | opcode << 8 | words << 16) and its payload:
 *   DEFER_CMD      a raster command's arguments, as PbW2_G3Command got them
 *   DEFER_MTX      the clip, texture and vector matrices (48 words)
 *   DEFER_VRAMCNT  VRAMCNT A-G (2 words)
 *   DEFER_REGS     PbW2_G3FrameRegs (start_frame's inputs)
 *   DEFER_SWAPMODE PbW2_G3RasterDeferSwap(true), no payload
 *   DEFER_SWAP     SWAP_BUFFERS: its parameter and the capture bit (2 words)
 * A drain replays the records in order into PbW2_G3RasterCommand with
 * the matrices from the last DEFER_MTX, then hands the raster back to
 * the live registers. The records are what the direct path would have
 * passed or read at the same point in the stream, so the raster's
 * output is unchanged; test-g3 runs its whole suite this way too
 * (test-g3-defer). Game thread only in mode 1.
 *
 * The frame's swap. The main loop opens a swap window with
 * PbW2_G3RasterDeferSwap(true) before GFL_G3DSysCheckSwapBuffers and
 * closes it with DeferSwap(false) after the VBlank wait, where a held
 * GPU swap publishes. Inside the window both the DeferSwap(true) and
 * the SWAP_BUFFERS are recorded instead of drained, so the runner
 * finishes the frame while the game thread waits for the VBlank, and
 * the game thread waits for the runner only when the window closes
 * to avoid draining at each swap. A swap
 * the raster would have published at once (not a held GPU swap)
 * publishes on the game thread at its next drain, since publish_swap
 * draws with citro3d. Capture frames and stereo replay frames keep the
 * synchronous swap. */
/* Hand-off records (PbW2_G3SetHandoff), run on the runner's own matrix
 * state s_hand:
 *   DEFER_HSYNC    the game thread's InterceptState, copied into s_hand
 *   DEFER_HFIFO    whole FIFO packets as the game sent them
 *   DEFER_HCMD     one command, as PbW2_G3Command got it
 *   DEFER_HCHECK   the game thread's four matrices, mode and depth */
enum {
    DEFER_CMD,
    DEFER_MTX,
    DEFER_VRAMCNT,
    DEFER_REGS,
    DEFER_SWAPMODE,
    DEFER_SWAP,
    DEFER_HSYNC,
    DEFER_HFIFO,
    DEFER_HCMD,
    DEFER_HCHECK,
    DEFER_WRAP
};
enum { DEFER_WORDS = 1u << 18, DEFER_MASK = DEFER_WORDS - 1 }; /* 1 MiB: several frames of field geometry */
enum { DEFER_REGS_WORDS = (sizeof(PbW2_G3FrameRegs) + 3) / 4 };
/* Mode 2 hands records to the worker in batches of this many words,
 * not one at a time: one release store and at most one wake per batch
 * instead of per command. */
enum { DEFER_BATCH = 512 };
/* Polls of an empty queue before the worker sleeps (about 50 us), so
 * the next batch rarely needs a wake. */
enum { DEFER_SPIN = 4000 };
#ifndef PBW2_G3_DEFER_DEFAULT
#define PBW2_G3_DEFER_DEFAULT 0
#endif
static int s_defer, s_deferWant = PBW2_G3_DEFER_DEFAULT; /* active mode, requested mode */
static u32 *s_deferQueue;
/* A single-producer ring. s_q.head and s_q.tail count words ever written
 * and run (a record's position is its count & DEFER_MASK; a DEFER_WRAP
 * header pads to the end of the array). The game thread writes records
 * and advances s_q.head; in mode 2 it publishes s_q.head to s_q.pub with
 * release, a batch at a time. The runner (the worker in mode 2, the
 * game thread itself in mode 1) runs them and publishes s_q.tail.
 *
 * Each counter has a cache line of its own: the game
 * thread writes head on every record and the worker wrote tail on
 * every record, so on one line the two cores took the line from each
 * other about 8,000 times a field frame. tailSeen is the last tail the
 * game thread read (game thread only; it only lags the real tail).
 * ARM11 MPCore lines are 32 bytes; 64 is room to spare. */
#define DEFER_LINE 64
static struct {
    u32 head __attribute__((aligned(DEFER_LINE)));
    u32 tailSeen;
    u32 pub __attribute__((aligned(DEFER_LINE)));
    u32 tail __attribute__((aligned(DEFER_LINE)));
    /* Microseconds the worker spent running records (it adds, the
     * game thread reads and clears at the log line). */
    u32 busyUs;
} s_q __attribute__((aligned(DEFER_LINE)));
/* 3D queue fast path (setting g3_queue_fast, SYSTEM tab, default off;
 * g3_intercept.h): the game thread reads the tail only when the space
 * it last saw runs out, the worker publishes its tail every
 * DEFER_TAIL_BATCH words and at the end of a run instead of after
 * every record, and the vertex's VRAM bank check reads two words. Off
 * runs the code as before. Same records, same order, same picture. */
static unsigned char s_queueFast;
enum { DEFER_TAIL_BATCH = 2048 };
static bool s_deferDraining;
/* Records went out since the last drain, so the raster may still be
 * reading recorded registers instead of the live ones. */
static bool s_deferDirty;
static bool s_deferVramSent, s_deferRegsSent;
/* The VRAM bank bytes last recorded (7, in words so the fast path can
 * compare two words; the eighth byte stays 0 on both paths). */
static u32 s_deferVramcnt[2];
static PbW2_G3FrameRegs s_deferRegs;
/* The raster may hold a swap (a held GPU swap, or a recorded swap
 * waiting for the game thread to publish it): the next BEGIN or SWAP
 * drains and runs directly, so citro3d stays on this thread. Exact
 * after every drain, and set when a swap is recorded. */
static bool s_deferSwapHeld;
/* Between DeferSwap(true) and DeferSwap(false) (game thread). */
static bool s_deferSwapWindow;
/* Why the game thread waited for the runner. */
enum { DRAIN_RASTER, DRAIN_FRAME, DRAIN_SWAP, DRAIN_BEGIN, DRAIN_FULL, DRAIN_REASONS };
static struct {
    unsigned records, swapsQueued;
    unsigned drains[DRAIN_REASONS];
    u64 waitTicks[DRAIN_REASONS];
} s_deferStats;
/* Every wait above, never reset (the SPIKE line takes per-frame
 * differences). */
static u64 s_deferWaitTotal;
/* VRAM writes while 3D work is queued (setting g3_vram_skip, off by
 * default). A write normally drains the whole queue first, so records
 * recorded before it never see its bytes. Most writes in a field
 * VBlank are 2D graphics (BG and OBJ memory, outside banks A-G) or go
 * to banks the 3D does not map, which no record can read; with the
 * setting on those go ahead while the worker keeps running, and the
 * frame's own drain waits for it later, as before.
 * s_deferTexBanks holds every bank A-G a queued record may read: set
 * when the queue goes from empty to busy (the worker is idle then) to
 * the GPU frame's source banks and the 3D banks of the live VRAMCNT,
 * then widened by the 3D banks of each VRAMCNT and frame register
 * record. Game thread only. */
static unsigned char s_vramSkip;
static u32 s_deferTexBanks;
static struct {
    unsigned outside, other, texture, skipped;
} s_vramWrites;
/* The runner's matrices: the last DEFER_MTX it ran (worker-written,
 * on lines of their own). */
static struct {
    MtxFx44 clip, texture, vector;
} s_run __attribute__((aligned(DEFER_LINE)));
/* Mode 2: work and completion events with one waiter per direction. */
static Worker *s_deferWorker;
static Handle s_deferEvent, s_deferDone;
static u32 s_deferSleep, s_deferWaiting;
/* This thread is running records: the worker, or the game thread in a
 * mode 1 run. Raster calls made from a record must not drain or
 * record again. */
static __thread bool t_deferRunning;
/* The thread that records (the game thread). Only it may drain: the
 * queue head, the dirty flag and the resend flags are its own, and a
 * drain from another thread waits on a head that the recorder keeps
 * moving past during settings changes. */
static __thread bool t_deferRecorder;

/* Banks A-G (bit 0 = A) that VRAMCNT maps for the 3D: MST 3 is the
 * texture image for A-D and the texture palette for E-G. */
static u32 vramcnt_3d_banks(const u8 *vramcnt) {
    u32 banks = 0;
    for (unsigned bank = 0; bank < 7; ++bank) {
        unsigned value = vramcnt[bank], mst = value & (bank < 2 ? 3u : 7u);
        if ((value & 0x80) && mst == 3) banks |= 1u << bank;
    }
    return banks;
}

static u32 live_3d_banks(void) {
    u8 vramcnt[7];
    for (unsigned bank = 0; bank < 7; ++bank) vramcnt[bank] = PBW2_VU8(0x04000240 + bank);
    return vramcnt_3d_banks(vramcnt);
}

void PbW2_G3SetVramWriteSkip(bool enabled) {
    unsigned char was = __atomic_exchange_n(&s_vramSkip, enabled ? 1 : 0, __ATOMIC_RELAXED);
    if (was != (enabled ? 1 : 0))
        Log_Line("G3THR", "fewer 3D waits on VRAM writes: %s (setting g3_vram_skip, SYSTEM tab)", enabled ? "on" : "off");
}

void PbW2_G3SetDeferMode(int mode) {
    if (mode < 0 || mode > 2) mode = 0;
    int was = __atomic_exchange_n(&s_deferWant, mode, __ATOMIC_RELAXED);
    if (was != mode) Log_Line("G3THR", "g3_thread=%d requested (applies at the next swap)", mode);
}

int PbW2_G3DeferMode(void) {
    return s_defer;
}

void PbW2_G3SetQueueFast(bool enabled) {
    unsigned char was = __atomic_exchange_n(&s_queueFast, enabled ? 1 : 0, __ATOMIC_RELAXED);
    if (was != (enabled ? 1 : 0))
        Log_Line("G3THR", "3D queue fast path: %s (setting g3_queue_fast, SYSTEM tab)", enabled ? "on" : "off");
}

bool PbW2_G3QueueFast(void) {
    return s_queueFast != 0;
}

/* Run records up to head (the runner only). */
static void hand_run_command(u32 opcode, const u32 *p);
static void hand_run_block(const u32 *p, unsigned words);
static void hand_run_check(const u32 *p);

static void defer_run_until(u32 head) {
    u32 tail = __atomic_load_n(&s_q.tail, __ATOMIC_ACQUIRE);
    /* g3_queue_fast: publish the tail every DEFER_TAIL_BATCH words and
     * at the end, not after every record. The game thread waits only
     * for the whole queue (defer_wait_empty), which the last store
     * covers; a lagging tail only shows it less free space. */
    bool batch = __atomic_load_n(&s_queueFast, __ATOMIC_RELAXED) != 0;
    u32 published = tail;
    bool wasRunning = t_deferRunning;
    t_deferRunning = true;
    while (tail != head) {
        u32 pos = tail & DEFER_MASK;
        u32 header = s_deferQueue[pos];
        unsigned kind = header & 0xff, words = header >> 16;
        const u32 *payload = s_deferQueue + pos + 1;
        switch (kind) {
        case DEFER_CMD:
            PbW2_G3RasterCommand((header >> 8) & 0xff, payload, &s_run.clip, &s_run.texture, &s_run.vector);
            break;
        case DEFER_MTX:
            memcpy(&s_run.clip, payload, sizeof s_run.clip);
            memcpy(&s_run.texture, payload + 16, sizeof s_run.texture);
            memcpy(&s_run.vector, payload + 32, sizeof s_run.vector);
            break;
        case DEFER_VRAMCNT:
            PbW2_G3RasterUseVramcnt((const u8 *)payload);
            break;
        case DEFER_REGS: {
            PbW2_G3FrameRegs regs;
            memcpy(&regs, payload, sizeof regs);
            PbW2_G3RasterUseFrameRegs(&regs);
            break;
        }
        case DEFER_SWAPMODE:
            PbW2_G3RasterDeferSwap(true);
            break;
        case DEFER_SWAP:
            PbW2_G3RasterQueuedSwap(payload[0], payload[1] != 0);
            break;
        case DEFER_HSYNC:
            memcpy(&s_hand, payload, sizeof s_hand);
            break;
        case DEFER_HFIFO:
            hand_run_block(payload, words);
            break;
        case DEFER_HCMD:
            hand_run_command((header >> 8) & 0xff, payload);
            break;
        case DEFER_HCHECK:
            hand_run_check(payload);
            break;
        case DEFER_WRAP:
            words = DEFER_WORDS - pos - 1;
            break;
        }
        tail += 1 + words;
        if (!batch || tail - published >= DEFER_TAIL_BATCH) {
            __atomic_store_n(&s_q.tail, tail, __ATOMIC_RELEASE);
            published = tail;
        }
    }
    if (tail != published) __atomic_store_n(&s_q.tail, tail, __ATOMIC_RELEASE);
    t_deferRunning = wasRunning;
}

/* Mode 2: hand everything recorded so far to the worker, and wake it
 * if it sleeps. The SEQ_CST pair (s_q.pub here, s_deferSleep in the
 * worker) means either the worker sees the new head before it sleeps
 * or this sees its sleep flag. */
static void defer_flush(void) {
    if (s_q.pub == s_q.head) return;
    __atomic_store_n(&s_q.pub, s_q.head, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&s_deferSleep, __ATOMIC_SEQ_CST) && __atomic_exchange_n(&s_deferSleep, 0, __ATOMIC_SEQ_CST))
        svcSignalEvent(s_deferEvent);
}

/* The game thread also advances the tail in mode 1. A parked
 * worker may see an older published head even though the queue is
 * empty. Only a head ahead of the tail belongs to the worker. */
static bool defer_pending(u32 head) {
    return (s32)(head - __atomic_load_n(&s_q.tail, __ATOMIC_ACQUIRE)) > 0;
}

static void defer_notify_waiter(void) {
    if (s_deferDone && __atomic_exchange_n(&s_deferWaiting, 0, __ATOMIC_ACQ_REL))
        svcSignalEvent(s_deferDone);
}

/* Game thread: until the runner has run everything recorded. Returns
 * the ticks it waited. */
static u64 defer_wait_empty(void) {
    u32 head = s_q.head;
    if (s_defer != 2) {
        defer_run_until(head);
        return 0;
    }
    defer_flush();
    if (!defer_pending(head)) return 0;
    u64 start = svcGetSystemTick();
    bool warned = false;
    unsigned spins = 0;
    HangWatch_GameWait("g3 queue drain");
    while (defer_pending(head)) {
        if (s_deferDone) {
            /* If the worker already finished, the exchange acquires
             * its completion and the tail check sees it. Otherwise
             * the worker sees this waiter and signals the event. */
            __atomic_exchange_n(&s_deferWaiting, 1, __ATOMIC_ACQ_REL);
            if (!defer_pending(head)) break;
            if (R_SUCCEEDED(svcWaitSynchronization(s_deferDone, 2000000ll))) continue;
        } else {
            /* The completion event is optional. Keep the old polling
             * path if the OS cannot allocate another event. */
            if (++spins < 2000) {
                __asm__ volatile("yield");
                continue;
            }
            spins = 0;
            svcSleepThread(20000);
        }
        if (__atomic_exchange_n(&s_deferSleep, 0, __ATOMIC_SEQ_CST)) svcSignalEvent(s_deferEvent);
        if (!warned && svcGetSystemTick() - start > 2ull * 268111856u) {
            warned = true;
            Log_Error("G3THR", "worker has not finished the queue in 2 s (%u words left); still waiting",
                      head - __atomic_load_n(&s_q.tail, __ATOMIC_ACQUIRE));
        }
    }
    if (s_deferDone) __atomic_store_n(&s_deferWaiting, 0, __ATOMIC_RELAXED);
    HangWatch_GameWait(NULL);
    return svcGetSystemTick() - start;
}

static void defer_drain(unsigned reason) {
    if (t_deferRunning || s_deferDraining || !s_deferDirty) return;
    if (!t_deferRecorder) {
        static bool warned;
        if (!warned) {
            warned = true;
            Log_Error("G3THR", "drain asked from a thread that does not record (reason %u); skipped", reason);
        }
        return;
    }
    s_deferDraining = true;
    ++s_deferStats.drains[reason];
    {
        u64 waited = defer_wait_empty();
        s_deferStats.waitTicks[reason] += waited;
        s_deferWaitTotal += waited;
    }
    PbW2_G3RasterUseVramcnt(NULL);
    PbW2_G3RasterUseFrameRegs(NULL);
    /* A recorded swap that would have published at its SWAP_BUFFERS
     * publishes now, on this thread, before whatever drained. */
    PbW2_G3RasterPublishQueuedSwap();
    s_deferSwapHeld = PbW2_G3RasterSwapPending();
    /* The next record starts from nothing: resend every input. */
    s_mtxSent = s_deferVramSent = s_deferRegsSent = false;
    s_deferDirty = false;
    s_deferDraining = false;
}

uint64_t PbW2_G3DeferWaitTicks(void) {
    return s_deferWaitTotal;
}

void PbW2_G3DeferDrain(void) {
    defer_drain(DRAIN_RASTER);
}

bool PbW2_G3DeferVramWrite(u32 banks) {
    /* Nothing queued (the drain is a no-op), or not the recording
     * thread: the old path. */
    if (!s_defer || t_deferRunning || !t_deferRecorder || !s_deferDirty || s_deferDraining) return false;
    /* The live mapping too: a record that ran on the live registers
     * (no VRAMCNT record since they last matched) can read those. */
    if (banks & (s_deferTexBanks | live_3d_banks())) {
        ++s_vramWrites.texture;
        return false;
    }
    if (banks) ++s_vramWrites.other;
    else ++s_vramWrites.outside;
    if (!__atomic_load_n(&s_vramSkip, __ATOMIC_RELAXED)) return false;
    ++s_vramWrites.skipped;
    return true;
}

/* Space for one record of 1 + words, contiguous. A full queue waits
 * for the runner (mode 1 runs it here); the raster keeps the recorded
 * inputs, since the records after it still need them. */
static u32 *defer_reserve(unsigned kind, unsigned opcode, unsigned words) {
    t_deferRecorder = true;
    u32 need = 1 + words;
    u32 pos = s_q.head & DEFER_MASK;
    u32 pad = pos + need > DEFER_WORDS ? DEFER_WORDS - pos : 0;
    /* g3_queue_fast: the free space last seen is enough most of the
     * time, so the worker's line is read only when it runs out. The
     * tail only grows, so a stale one only underestimates the room. */
    if (!s_queueFast || DEFER_WORDS - (s_q.head - s_q.tailSeen) < pad + need) {
        s_q.tailSeen = __atomic_load_n(&s_q.tail, __ATOMIC_ACQUIRE);
        if (DEFER_WORDS - (s_q.head - s_q.tailSeen) < pad + need) {
            ++s_deferStats.drains[DRAIN_FULL];
            u64 waited = defer_wait_empty();
            s_deferStats.waitTicks[DRAIN_FULL] += waited;
            s_deferWaitTotal += waited;
            s_q.tailSeen = s_q.head;
        }
    }
    if (pad) {
        s_deferQueue[pos] = DEFER_WRAP;
        s_q.head += pad;
        pos = 0;
    }
    u32 *record = s_deferQueue + pos;
    record[0] = kind | (opcode << 8) | (words << 16);
    /* The first record since the queue ran empty: the runner is idle,
     * so the raster's GPU frame can be read here. */
    if (!s_deferDirty) s_deferTexBanks = PbW2_G3RasterGpuSourceBanks() | live_3d_banks();
    s_deferDirty = true;
    return record + 1;
}

/* Publish the record defer_reserve gave out (mode 2: a batch at a time). */
static void defer_publish(unsigned words) {
    s_q.head += 1 + words;
    if (s_defer == 2 && s_q.head - s_q.pub >= DEFER_BATCH) defer_flush();
}

/* Inputs the next raster command will read, recorded only when they
 * changed since the last record. Matrices: every command that takes
 * them (vertex, normal, texcoord, light vector; the rest ignore the
 * pointers, and sending them is harmless). */
static void defer_input_regs(u32 opcode);

static void defer_inputs(u32 opcode) {
    if (!s_mtxSent) {
        u32 *out = defer_reserve(DEFER_MTX, 0, 48);
        memcpy(out, &s_clip, sizeof s_clip);
        memcpy(out + 16, &s_matrix[GX_MTXMODE_TEXTURE], sizeof(MtxFx44));
        memcpy(out + 32, &s_matrix[GX_MTXMODE_POSITION_VECTOR], sizeof(MtxFx44));
        defer_publish(48);
        s_mtxSent = true;
    }
    defer_input_regs(opcode);
}

/* VRAMCNT before a vertex and the frame registers before a BEGIN, each
 * only when it changed since the last record. */
static void defer_input_regs(u32 opcode) {
    if (opcode >= G3OP_VTX_16 && opcode <= 0x28) {
        /* Triangles complete on a vertex and bind textures there. */
        if (s_queueFast) {
            /* g3_queue_fast: VRAMCNT A-G as two little-endian words
             * (0x247 is WRAMCNT, masked off): the same seven bytes. */
            u32 lo = PBW2_VU32(0x04000240), hi = PBW2_VU32(0x04000244) & 0x00ffffffu;
            if (!s_deferVramSent || lo != s_deferVramcnt[0] || hi != s_deferVramcnt[1]) {
                s_deferVramcnt[0] = lo;
                s_deferVramcnt[1] = hi;
                u32 *out = defer_reserve(DEFER_VRAMCNT, 0, 2);
                out[0] = lo;
                out[1] = hi;
                s_deferTexBanks |= vramcnt_3d_banks((const u8 *)s_deferVramcnt);
                defer_publish(2);
                s_deferVramSent = true;
            }
        } else {
            u8 vramcnt[7];
            for (unsigned bank = 0; bank < 7; ++bank) vramcnt[bank] = PBW2_VU8(0x04000240 + bank);
            if (!s_deferVramSent || memcmp(vramcnt, s_deferVramcnt, sizeof vramcnt)) {
                memcpy(s_deferVramcnt, vramcnt, sizeof vramcnt);
                u32 *out = defer_reserve(DEFER_VRAMCNT, 0, 2);
                s_deferTexBanks |= vramcnt_3d_banks(vramcnt);
                out[0] = out[1] = 0;
                memcpy(out, vramcnt, sizeof vramcnt);
                defer_publish(2);
                s_deferVramSent = true;
            }
        }
    } else if (opcode == G3OP_BEGIN) {
        /* start_frame runs on the first BEGIN of a frame. */
        PbW2_G3FrameRegs regs;
        PbW2_G3RasterCaptureFrameRegs(&regs);
        if (!s_deferRegsSent || memcmp(&regs, &s_deferRegs, sizeof regs)) {
            s_deferRegs = regs;
            u32 *out = defer_reserve(DEFER_REGS, 0, DEFER_REGS_WORDS);
            /* start_frame may read the clear image from the live mapping. */
            s_deferTexBanks |= live_3d_banks();
            memcpy(out, &regs, sizeof regs);
            defer_publish(DEFER_REGS_WORDS);
            s_deferRegsSent = true;
        }
    }
}

bool PbW2_G3DeferSwapWindow(bool enabled) {
    if (t_deferRunning) return false; /* the runner, running DEFER_SWAPMODE */
    if (!enabled) {
        /* The window closes: everything recorded runs, then the raster
         * publishes a held swap (the caller). */
        s_deferSwapWindow = false;
        defer_drain(DRAIN_FRAME);
        return false;
    }
    s_deferSwapWindow = s_defer != 0;
    if (!s_deferSwapWindow) return false;
    defer_reserve(DEFER_SWAPMODE, 0, 0);
    defer_publish(0);
    return true;
}

/* SWAP_BUFFERS inside the swap window, recorded. Not with a swap
 * already held (publishing it needs this thread), a capture (the
 * raster reads its result back at the swap) or stereo replay (the
 * replay of the closed frame runs right after the swap). */
static bool defer_queue_swap(const u32 *p) {
    bool capture = (reg_GX_DISPCAPCNT & REG_GX_DISPCAPCNT_E_MASK) != 0;
    if (!s_deferSwapWindow || s_deferSwapHeld || capture || s_recActive) return false;
    u32 *out = defer_reserve(DEFER_SWAP, 0x50, 2);
    out[0] = p[0];
    out[1] = capture;
    defer_publish(2);
    if (s_defer == 2) defer_flush();
    s_deferSwapHeld = true;
    ++s_deferStats.swapsQueued;
    return true;
}

static void defer_command(u32 opcode, const u32 *p) {
    bool swap = opcode == 0x50;
    if (swap && defer_queue_swap(p)) return;
    if (swap || (s_deferSwapHeld && opcode == G3OP_BEGIN)) {
        /* The swap, and a BEGIN that publishes a held swap, run on
         * this thread after the queue: publish_swap draws with citro3d
         * and reads the live registers, as it always has. */
        defer_drain(swap ? DRAIN_SWAP : DRAIN_BEGIN);
        PbW2_G3RasterCommand(opcode, p, &s_clip, &s_matrix[GX_MTXMODE_TEXTURE],
                            &s_matrix[GX_MTXMODE_POSITION_VECTOR]);
        s_deferSwapHeld = PbW2_G3RasterSwapPending();
        return;
    }
    defer_inputs(opcode);
    unsigned argc = opcode < sizeof s_arguments ? s_arguments[opcode] : 0;
    u32 *out = defer_reserve(DEFER_CMD, opcode, argc);
    memcpy(out, p, argc * sizeof(u32));
    defer_publish(argc);
    ++s_deferStats.records;
}

/* Mode 2's worker: runs whatever is published, polls an empty queue a
 * little, then sleeps on the wake event (50 ms at most, so
 * Workers_Shutdown's run flag is seen). */
static void defer_worker_main(void *arg) {
    Worker *worker = arg;
    unsigned idle = 0;
    while (Worker_Run(worker)) {
        u32 head = __atomic_load_n(&s_q.pub, __ATOMIC_ACQUIRE);
        if (defer_pending(head)) {
            u64 start = svcGetSystemTick();
            defer_run_until(head);
            defer_notify_waiter();
            __atomic_fetch_add(&s_q.busyUs, (u32)((svcGetSystemTick() - start) / 268u), __ATOMIC_RELAXED);
            idle = 0;
            continue;
        }
        if (++idle < DEFER_SPIN) {
            __asm__ volatile("yield");
            continue;
        }
        idle = 0;
        __atomic_store_n(&s_deferSleep, 1, __ATOMIC_SEQ_CST);
        if (defer_pending(__atomic_load_n(&s_q.pub, __ATOMIC_SEQ_CST))) {
            __atomic_store_n(&s_deferSleep, 0, __ATOMIC_SEQ_CST);
            continue;
        }
        svcWaitSynchronization(s_deferEvent, 50000000ll);
        __atomic_store_n(&s_deferSleep, 0, __ATOMIC_SEQ_CST);
    }
}

static bool defer_start_worker(void) {
    if (s_deferWorker) return true;
    if (!s_deferEvent && R_FAILED(svcCreateEvent(&s_deferEvent, RESET_ONESHOT))) {
        s_deferEvent = 0;
        return false;
    }
    if (!s_deferDone && R_FAILED(svcCreateEvent(&s_deferDone, RESET_ONESHOT))) {
        s_deferDone = 0;
        Log_Line("G3THR", "completion event unavailable; polling the worker");
    }
    /* Core 2, below the compositor (0x30): the worker takes the time
     * the presenter leaves, and never delays a present. With
     * core_layout GAME CORE 2 it runs on core 0, below the present
     * loop, so the game thread has core 2 alone. 64 KiB stack, as the
     * game thread has, for the rasterizer's software paths. */
    return Workers_StartStack("g3", defer_worker_main, 0x31, Workers_G3Core(), 64 * 1024, &s_deferWorker);
}

/* Apply a requested mode (init, and every swap). */
static void defer_apply(void) {
    int want = __atomic_load_n(&s_deferWant, __ATOMIC_RELAXED);
    if (want != s_defer) {
        defer_drain(DRAIN_RASTER);
        if (want && !s_deferQueue) {
            s_deferQueue = malloc(DEFER_WORDS * sizeof(u32));
            if (!s_deferQueue) {
                Log_Error("G3THR", "queue allocation failed (%u KiB): g3_thread stays off",
                          (unsigned)(DEFER_WORDS * sizeof(u32) / 1024));
                want = 0;
            }
        }
        if (want == 2 && !defer_start_worker()) {
            Log_Error("G3THR", "worker thread could not start: g3_thread runs deferred on the game thread");
            want = 1;
        }
        __atomic_store_n(&s_deferWant, want, __ATOMIC_RELAXED);
        s_defer = want;
        __atomic_store_n(&s_q.pub, s_q.head, __ATOMIC_RELEASE);
        s_mtxSent = s_deferVramSent = s_deferRegsSent = false;
        s_deferSwapHeld = PbW2_G3RasterSwapPending();
        static const char *const names[] = {"direct", "deferred on the game thread", "on the g3 worker"};
        if (s_defer == 2) {
            Log_Line("G3THR", "g3_thread=%d active (%s, core %d)", s_defer, names[s_defer], Workers_G3Core());
        } else {
            Log_Line("G3THR", "g3_thread=%d active (%s)", s_defer, names[s_defer]);
        }
    }
}

/* PbW2_G3InterceptInit: the raster was just reset (and drained), so no
 * swap is held and the window is closed. */
static void defer_init(void) {
    s_deferSwapWindow = false;
    s_deferSwapHeld = PbW2_G3RasterSwapPending();
    defer_apply();
}

static unsigned defer_us(u64 ticks) {
    return (unsigned)(ticks * 1000000ull / 268111856u);
}

/* At every swap: apply a mode change, and log the queue's use. The
 * waits are by reason: frame (the swap window closing after the
 * VBlank wait), swap and begin (a synchronous swap), raster (any
 * other raster call) and full (no room in the queue). */
static void defer_frame_end(void) {
    defer_apply();
    static unsigned frames;
    if (s_defer == 2 && s_recActive && __atomic_load_n(&s_handWanted, __ATOMIC_RELAXED)) ++s_handStats.stereoFrames;
    if (s_defer && ++frames >= 600) {
        const unsigned *n = s_deferStats.drains;
        const u64 *t = s_deferStats.waitTicks;
        Log_Line("G3THR",
                 "%u frames: %u commands deferred, %u swaps queued; waits frame %u (%u us) swap %u (%u us) "
                 "begin %u (%u us) raster %u (%u us) full %u (%u us); worker busy %u us",
                 frames, s_deferStats.records, s_deferStats.swapsQueued, n[DRAIN_FRAME], defer_us(t[DRAIN_FRAME]),
                 n[DRAIN_SWAP], defer_us(t[DRAIN_SWAP]), n[DRAIN_BEGIN], defer_us(t[DRAIN_BEGIN]), n[DRAIN_RASTER],
                 defer_us(t[DRAIN_RASTER]), n[DRAIN_FULL], defer_us(t[DRAIN_FULL]),
                 __atomic_exchange_n(&s_q.busyUs, 0, __ATOMIC_RELAXED));
        /* VRAM writes made while 3D work was queued: to memory outside
         * banks A-G (2D graphics), to banks the queue cannot read, and
         * to banks it can (those always wait). With g3_vram_skip on, the
         * first two kinds went ahead without waiting. */
        Log_Line("G3THR",
                 "%u frames: VRAM writes with 3D queued: %u to 2D memory, %u to banks the 3D does not use, "
                 "%u to 3D texture banks (waited); %u went ahead without waiting (setting g3_vram_skip %s)",
                 frames, s_vramWrites.outside, s_vramWrites.other, s_vramWrites.texture, s_vramWrites.skipped,
                 __atomic_load_n(&s_vramSkip, __ATOMIC_RELAXED) ? "on" : "off");
        memset(&s_vramWrites, 0, sizeof s_vramWrites);
        /* 3D hand-off: what went to the worker as it came, the state
         * copies and checks, and why commands took the old path. */
        Log_Line("G3THR",
                 "%u frames: 3D hand-off %s: %u FIFO blocks (%u words) and %u single commands handed over; "
                 "%u state copies, %u checks, %u mismatches; %u packets split across sends; %u frames on the "
                 "old path for the 3D slider, %u slider frames not recorded (setting stereo_fast)",
                 frames, __atomic_load_n(&s_handWanted, __ATOMIC_RELAXED) ? "on" : "off", s_handStats.blocks,
                 s_handStats.blockWords, s_handStats.commands, s_handStats.syncs, s_handStats.checks,
                 __atomic_exchange_n(&s_handMismatches, 0, __ATOMIC_RELAXED), s_handStats.splitPackets,
                 s_handStats.stereoFrames, PbW2_G3ReplayTakeSkipped());
        memset(&s_handStats, 0, sizeof s_handStats);
        frames = 0;
        memset(&s_deferStats, 0, sizeof s_deferStats);
    }
}

/* ab = a * b for an affine a (column 3 is 0,0,0,FX32_ONE), written into b.
 * Output-identical to MTX_Concat44(a, b, b): for rows 0-2 the a[r][3]
 * term is zero, and for row 3 a[3][3] * b[3][j] is b[3][j] << 12, so
 * floor((x + (b << 12)) / 4096) == (x >> 12) + b exactly. 36 multiplies
 * instead of 64, and no zero terms (grok/mega-perf). */
static void concat_affine(const MtxFx44 *a, MtxFx44 *b) {
    MtxFx44 in = *b;
    for (unsigned r = 0; r < 4; ++r) {
        fx32 a0 = a->m[r][0], a1 = a->m[r][1], a2 = a->m[r][2];
        for (unsigned j = 0; j < 4; ++j) {
            fx64 sum = (fx64)a0 * in.m[0][j] + (fx64)a1 * in.m[1][j] + (fx64)a2 * in.m[2][j];
            if (r == 3) sum += (fx64)in.m[3][j] << FX32_SHIFT;
            b->m[r][j] = (fx32)(sum >> FX32_SHIFT);
        }
    }
}

/* ---- 3D hand-off, the runner's side ----
 * g3_command_impl's matrix commands on s_hand, written out again
 * without the game thread's extras (clip cache, profiling, records):
 * the same arithmetic in the same order, so the same bits. The clip
 * matrix is rebuilt on the first vertex after a change, as
 * G3X_GetClipMtx builds it (no replay eye shift: the hand-off is off
 * while stereo replay records). */
static void hand_store(unsigned index, int restore) {
    unsigned mode = s_hand.mode;
    if (restore) s_hand.clipDirty = 1;
    if (mode == GX_MTXMODE_PROJECTION || mode == GX_MTXMODE_TEXTURE) {
        MtxFx44 *saved = mode == GX_MTXMODE_PROJECTION ? &s_hand.projectionStack : &s_hand.textureStack;
        if (restore) s_hand.matrix[mode] = *saved;
        else *saved = s_hand.matrix[mode];
    } else if (restore) {
        s_hand.matrix[GX_MTXMODE_POSITION] = s_hand.positionStack[index];
        s_hand.matrix[GX_MTXMODE_POSITION_VECTOR] = s_hand.vectorStack[index];
    } else {
        s_hand.positionStack[index] = s_hand.matrix[GX_MTXMODE_POSITION];
        s_hand.vectorStack[index] = s_hand.matrix[GX_MTXMODE_POSITION_VECTOR];
    }
}

static void hand_run_command(u32 opcode, const u32 *p) {
    MtxFx44 matrix;
    unsigned mode = s_hand.mode == GX_MTXMODE_POSITION_VECTOR ? GX_MTXMODE_POSITION : s_hand.mode;
    int load = opcode <= G3OP_MTX_LOAD_4x3;
    switch (opcode) {
    case G3OP_MTX_MODE:
        s_hand.mode = p[0] & 3;
        return;
    case G3OP_MTX_PUSH:
        hand_store(s_hand.depth, 0);
        if (mode == GX_MTXMODE_POSITION) s_hand.depth = (s_hand.depth + 1) & 31;
        return;
    case G3OP_MTX_POP:
        if (mode == GX_MTXMODE_POSITION) {
            int offset = (int)(p[0] & 63);
            if (offset >= 32) offset -= 64;
            s_hand.depth = (s_hand.depth - offset) & 31;
        }
        hand_store(s_hand.depth, 1);
        return;
    case G3OP_MTX_STORE:
    case G3OP_MTX_RESTORE:
        hand_store(p[0] & 31, opcode == G3OP_MTX_RESTORE);
        return;
    case G3OP_MTX_IDENTITY:
        MTX_Identity44_(&matrix);
        break;
    case G3OP_MTX_LOAD_4x4:
    case G3OP_MTX_MULT_4x4:
        memcpy(&matrix, p, sizeof matrix);
        break;
    case G3OP_MTX_LOAD_4x3:
    case G3OP_MTX_MULT_4x3:
    case G3OP_MTX_MULT_3x3: {
        unsigned rows = opcode == G3OP_MTX_MULT_3x3 ? 3 : 4;
        MTX_Identity44_(&matrix);
        for (unsigned i = 0; i < rows; ++i) {
            memcpy(matrix.m[i], p + 3 * i, 3 * sizeof(u32));
        }
        break;
    }
    case G3OP_MTX_SCALE:
    case G3OP_MTX_TRANS:
        MTX_Identity44_(&matrix);
        for (unsigned i = 0; i < 3; ++i) {
            matrix.m[opcode == G3OP_MTX_SCALE ? i : 3][i] = (fx32)p[i];
        }
        break;
    case G3OP_BOX_TEST:
        return; /* the game thread answered it */
    default:
        if (opcode >= G3OP_VTX_16 && opcode <= 0x28 && s_hand.clipDirty) {
            MTX_Concat44(&s_hand.matrix[GX_MTXMODE_POSITION], &s_hand.matrix[GX_MTXMODE_PROJECTION], &s_hand.clip);
            s_hand.clipDirty = 0;
        }
        PbW2_G3RasterCommand(opcode, p, &s_hand.clip, &s_hand.matrix[GX_MTXMODE_TEXTURE],
                            &s_hand.matrix[GX_MTXMODE_POSITION_VECTOR]);
        return;
    }
    if (mode != GX_MTXMODE_TEXTURE) s_hand.clipDirty = 1;
    if (load) s_hand.matrix[mode] = matrix;
    else if (opcode != G3OP_MTX_MULT_4x4) concat_affine(&matrix, &s_hand.matrix[mode]);
    else MTX_Concat44(&matrix, &s_hand.matrix[mode], &s_hand.matrix[mode]);

    if (s_hand.mode == GX_MTXMODE_POSITION_VECTOR && opcode != G3OP_MTX_SCALE && opcode != G3OP_MTX_TRANS) {
        for (unsigned i = 0; i < 3; ++i) {
            matrix.m[3][i] = matrix.m[i][3] = 0;
        }
        matrix.m[3][3] = FX32_ONE;
        MtxFx44 *vector = &s_hand.matrix[GX_MTXMODE_POSITION_VECTOR];
        if (load) *vector = matrix;
        else concat_affine(&matrix, vector);
    }
}

/* Whole packets only: the game thread cut the block at packet ends. */
static void hand_run_block(const u32 *p, unsigned words) {
    for (unsigned i = 0; i < words;) {
        u32 ops = p[i++];
        for (unsigned k = 0; k < 4; ++k, ops >>= 8) {
            u32 op = ops & 255;
            hand_run_command(op, p + i);
            i += op < sizeof s_arguments ? s_arguments[op] : 0;
        }
    }
}

static void hand_run_check(const u32 *p) {
    if (memcmp(p, s_hand.matrix, sizeof s_hand.matrix) || p[64] != s_hand.mode || p[65] != s_hand.depth) {
        __atomic_fetch_add(&s_handMismatches, 1, __ATOMIC_RELAXED);
        __atomic_store_n(&s_handResync, 1, __ATOMIC_RELEASE);
    }
}

static void g3_command_impl(u32 opcode, const u32 *p) {
    /* Replay suppression: the test commands must not re-run. BOX_TEST
     * writes GXSTAT bits the game reads back, and under the shifted
     * projection its answer could differ from the live test the
     * recorded geometry was submitted under; POS_TEST / VEC_TEST are
     * no-ops in the rasterizer already. None of them affects a pixel. */
    if (s_replaying && (opcode == G3OP_BOX_TEST || opcode == 0x71 || opcode == 0x72)) return;
    MtxFx44 matrix;
    unsigned mode = s_mode == GX_MTXMODE_POSITION_VECTOR ? GX_MTXMODE_POSITION : s_mode;
    int load = opcode <= G3OP_MTX_LOAD_4x3;
    if (opcode >= 0x10 && opcode <= 0x1c) s_mtxSent = false;
    if (opcode >= 0x10 && opcode <= 0x1c) ++PbW2_G3Prof.matrixCmds;
    switch (opcode) {
    case G3OP_MTX_MODE:
        s_mode = p[0] & 3;
        return;
    case G3OP_MTX_PUSH:
        store_matrix(s_depth, 0);
        if (mode == GX_MTXMODE_POSITION) s_depth = (s_depth + 1) & 31;
        return;
    case G3OP_MTX_POP:
        if (mode == GX_MTXMODE_POSITION) {
            int offset = (int)(p[0] & 63);
            if (offset >= 32) offset -= 64;
            s_depth = (s_depth - offset) & 31;
        }
        store_matrix(s_depth, 1);
        return;
    case G3OP_MTX_STORE:
    case G3OP_MTX_RESTORE:
        store_matrix(p[0] & 31, opcode == G3OP_MTX_RESTORE);
        return;
    case G3OP_MTX_IDENTITY:
        MTX_Identity44_(&matrix);
        break;
    case G3OP_MTX_LOAD_4x4:
    case G3OP_MTX_MULT_4x4:
        memcpy(&matrix, p, sizeof matrix);
        break;
    case G3OP_MTX_LOAD_4x3:
    case G3OP_MTX_MULT_4x3:
    case G3OP_MTX_MULT_3x3: {
        unsigned rows = opcode == G3OP_MTX_MULT_3x3 ? 3 : 4;
        MTX_Identity44_(&matrix);
        for (unsigned i = 0; i < rows; ++i) {
            memcpy(matrix.m[i], p + 3 * i, 3 * sizeof(u32));
        }
        break;
    }
    case G3OP_MTX_SCALE:
    case G3OP_MTX_TRANS:
        MTX_Identity44_(&matrix);
        for (unsigned i = 0; i < 3; ++i) {
            matrix.m[opcode == G3OP_MTX_SCALE ? i : 3][i] = (fx32)p[i];
        }
        break;
    case G3OP_BOX_TEST:
        box_test(p);
        return;
    default:
        if (opcode >= G3OP_VTX_16 && opcode <= 0x28) update_clip_matrix();
        if (s_defer && !s_replaying) {
            defer_command(opcode, p);
            return;
        }
        PbW2_G3RasterCommand(opcode, p, &s_clip, &s_matrix[GX_MTXMODE_TEXTURE],
                            &s_matrix[GX_MTXMODE_POSITION_VECTOR]);
        return;
    }
    if (mode != GX_MTXMODE_TEXTURE) s_clipDirty = 1;
    if (mode == GX_MTXMODE_PROJECTION) clip_cache_invalidate();
    else if (mode == GX_MTXMODE_POSITION) s_posSlot = -1;
    /* Every MULT except 4x4 is built from the identity, so its column 3
     * is (0,0,0,1) and the affine concat gives the same bits. */
    if (load) s_matrix[mode] = matrix;
    else if (opcode != G3OP_MTX_MULT_4x4) concat_affine(&matrix, &s_matrix[mode]);
    else MTX_Concat44(&matrix, &s_matrix[mode], &s_matrix[mode]);

    if (s_mode == GX_MTXMODE_POSITION_VECTOR && opcode != G3OP_MTX_SCALE && opcode != G3OP_MTX_TRANS) {
        for (unsigned i = 0; i < 3; ++i) {
            matrix.m[3][i] = matrix.m[i][3] = 0;
        }
        matrix.m[3][3] = FX32_ONE;
        MtxFx44 *vector = &s_matrix[GX_MTXMODE_POSITION_VECTOR];
        if (load) *vector = matrix;
        else concat_affine(&matrix, vector); /* column 3 was just set to (0,0,0,1) */
    }
}

/* ---- 3D hand-off, the game thread's side ---- */
void PbW2_G3SetHandoff(bool enabled) {
    unsigned char was = __atomic_exchange_n(&s_handWanted, enabled ? 1 : 0, __ATOMIC_RELAXED);
    if (was != (enabled ? 1 : 0))
        Log_Line("G3THR", "3D hand-off: %s (setting g3_handoff, SYSTEM tab; works with 3D worker thread ON)",
                 enabled ? "on" : "off");
}

/* Only on the worker (the game thread would gain nothing in mode 1),
 * and not while stereo replay records or replays: the replay re-runs
 * the recorded commands on the game thread's state. */
static bool hand_active(void) {
    return s_defer == 2 && !s_replaying && !s_recActive && !t_deferRunning &&
           __atomic_load_n(&s_handWanted, __ATOMIC_RELAXED);
}

/* Before the game thread runs any command of a new hand-off record:
 * the runner's copy is brought up to date first, so the snapshot holds
 * the state before the record's commands. Never with a block open. */
static void hand_prepare(void) {
    if (__atomic_exchange_n(&s_handResync, 0, __ATOMIC_ACQUIRE)) s_handSynced = false;
    if (!s_handSynced) {
        u32 *out = defer_reserve(DEFER_HSYNC, 0, HAND_SYNC_WORDS);
        PbW2_G3InterceptStateSave(out);
        defer_publish(HAND_SYNC_WORDS);
        s_handSynced = true;
        s_handSinceCheck = 0;
        ++s_handStats.syncs;
    }
    /* Records of the old path after these resend their matrices. */
    s_mtxSent = false;
}

static void hand_after_record(void) {
    if (++s_handSinceCheck < HAND_CHECK_EVERY) return;
    s_handSinceCheck = 0;
    u32 *out = defer_reserve(DEFER_HCHECK, 0, HAND_CHECK_WORDS);
    memcpy(out, s_matrix, sizeof s_matrix);
    out[64] = s_mode;
    out[65] = s_depth;
    defer_publish(HAND_CHECK_WORDS);
    ++s_handStats.checks;
}

/* The game thread's own part of a command: the matrices (for G3X_Get*
 * and later box tests) and the box test's answer in GXSTAT. */
static inline bool hand_game_side(u32 opcode) {
    return (opcode >= 0x10 && opcode <= 0x1c) || opcode == G3OP_BOX_TEST;
}

static void hand_command(u32 opcode, const u32 *p) {
    hand_prepare();
    if (hand_game_side(opcode)) g3_command_impl(opcode, p);
    if (opcode == G3OP_BOX_TEST) return;
    defer_input_regs(opcode);
    unsigned argc = opcode < sizeof s_arguments ? s_arguments[opcode] : 0;
    u32 *out = defer_reserve(DEFER_HCMD, opcode, argc);
    memcpy(out, p, argc * sizeof(u32));
    defer_publish(argc);
    ++s_handStats.commands;
    hand_after_record();
}

static void hand_emit_block(const u32 *p, unsigned words, bool vertex, bool begin) {
    if (!words) return;
    if (vertex) defer_input_regs(G3OP_VTX_16);
    if (begin) defer_input_regs(G3OP_BEGIN);
    u32 *out = defer_reserve(DEFER_HFIFO, 0, words);
    memcpy(out, p, words * sizeof(u32));
    defer_publish(words);
    defer_flush();
    ++s_handStats.blocks;
    s_handStats.blockWords += words;
    hand_after_record();
}

/* A FIFO send with the hand-off active: whole packets go over in
 * blocks, after the game thread ran their matrix and box test
 * commands. A packet with a SWAP_BUFFERS, or a BEGIN that publishes a
 * held swap, runs through PbW2_G3Command as before, and a packet the
 * send ends in the middle of waits word by word for the next send.
 * Returns the words used; fewer than words when the hand-off turned
 * off at a swap (the caller decodes the rest the old way). */
enum { HAND_BLOCK_MAX = 8192 };

static u32 hand_fifo(const u32 *p, u32 words) {
    u32 i = 0;
    while (i < words && s_packet.remaining) PbW2_G3FifoWord(p[i++]);
    u32 start = i;
    bool vertex = false, begin = false;
    while (i < words) {
        u32 ops = p[i];
        unsigned need = 1;
        bool special = false;
        for (unsigned k = 0; k < 4; ++k) {
            u32 op = (ops >> (8 * k)) & 255;
            need += op < sizeof s_arguments ? s_arguments[op] : 0;
            if (op == 0x50 || (op == G3OP_BEGIN && s_deferSwapHeld)) special = true;
        }
        if (need > words - i) break;
        if (special || i - start + need > HAND_BLOCK_MAX) {
            hand_emit_block(p + start, i - start, vertex, begin);
            start = i;
            vertex = begin = false;
            if (special) {
                for (unsigned j = 0; j < need; ++j) PbW2_G3FifoWord(p[i++]);
                start = i;
                if (!hand_active()) return i;
                continue;
            }
        }
        if (i == start) hand_prepare();
        const u32 *a = p + i + 1;
        for (unsigned k = 0; k < 4; ++k) {
            u32 op = (ops >> (8 * k)) & 255;
            if (hand_game_side(op)) g3_command_impl(op, a);
            vertex |= op >= G3OP_VTX_16 && op <= 0x28;
            begin |= op == G3OP_BEGIN;
            a += op < sizeof s_arguments ? s_arguments[op] : 0;
        }
        i += need;
    }
    hand_emit_block(p + start, i - start, vertex, begin);
    if (i < words) {
        ++s_handStats.splitPackets;
        while (i < words) PbW2_G3FifoWord(p[i++]);
    }
    return i;
}

/* The single GX command entry point — and the record/replay layer's
 * record point (see g3_replay.c for the audit). Commands are recorded
 * post-decoder, exactly as executed; SWAP_BUFFERS is the frame
 * delimiter and is never recorded: the recorder is notified after it
 * has been fully processed, which is also where a replay of the
 * just-closed frame runs. Replayed commands enter here too (the
 * recorder feeds them) and skip both hooks. */
void PbW2_G3Command(u32 opcode, const u32 *p) {
    /* A matrix command the runner's copy does not see. */
    bool matrixCmd = opcode >= 0x10 && opcode <= 0x1c;
    if (s_replaying) {
        if (matrixCmd) s_handSynced = false;
        g3_command_impl(opcode, p);
        return;
    }
    if (opcode == 0x50) { /* G3OP_SWAP_BUFFERS */
        g3_command_impl(opcode, p);
        PbW2_G3ReplayFrameSwapped();
        defer_frame_end();
        s_recActive = PbW2_G3ReplayRecording();
        return;
    }
    if (hand_active() && !(opcode == G3OP_BEGIN && s_deferSwapHeld)) {
        hand_command(opcode, p);
        return;
    }
    if (matrixCmd) s_handSynced = false;
    if (s_inFifo) ++PbW2_G3Prof.fifoCmds;
    else ++PbW2_G3Prof.directCmds;
    if (s_recActive)
        PbW2_G3ReplayRecord(opcode, p, opcode < sizeof s_arguments ? s_arguments[opcode] : 0);
    /* Command-level split (btl_prof.h), FIFO commands only. */
    u64 cmdStart = s_inFifo ? PbW2_GxSampleStart(&s_cmdSample) : 0;
    if (opcode >= 0x10 && opcode <= 0x1c) {
        u64 start = PbW2_GxSampleStart(&s_mtxSample);
        g3_command_impl(opcode, p);
        PbW2_GxSampleEnd(start, &PbW2_G3Prof.estMtxTicks);
        PbW2_GxSampleEnd(cmdStart, &PbW2_G3Prof.estCmdMtxTicks);
        return;
    }
    g3_command_impl(opcode, p);
    PbW2_GxSampleEnd(cmdStart, opcode >= 0x23 && opcode <= 0x28 ? &PbW2_G3Prof.estCmdVtxTicks
                                                                 : &PbW2_G3Prof.estCmdOtherTicks);
}

void PbW2_G3FifoWord(u32 word) {
    if (s_packet.remaining == 0) {
        s_packet.opcodes = word;
        s_packet.remaining = 4;
    } else {
        s_packet.args[s_packet.count++] = word;
    }

    while (s_packet.remaining) {
        u32 op = s_packet.opcodes & 255;
        unsigned needed = op < sizeof s_arguments ? s_arguments[op] : 0;
        if (s_packet.count < needed) return;
        PbW2_G3Command(op, s_packet.args);
        s_packet.opcodes >>= 8;
        --s_packet.remaining;
        s_packet.count = 0;
    }
}

void PbW2_G3RecordFifo(const void *src, u32 words) {
    const u32 *p = src;
    /* Always timed (grok/field-perf): two tick reads per packed send
     * (~200 a frame). The battle draw phases read deltas between their
     * own snapshots, so ticks outside them change nothing there; the
     * main loop's [PERF2] gx line reads the per-window total for the
     * field. Nested sends (none today) are timed by the outermost
     * call only. */
    bool timed = !s_inFifo;
    uint64_t start = timed ? svcGetSystemTick() : 0;
    bool outer = !s_inFifo;
    s_inFifo = true;
    /* Whole-packet dispatch (g3_fast.h): while no packet is open, a
     * packed word whose arguments are all in this send runs straight
     * from the buffer; a packet split across sends, and everything
     * with gx_fast off, goes through the word decoder as before. */
    bool fast = PbW2_G3Fast;
    u32 i = 0;
    if (outer && p && hand_active()) i = hand_fifo(p, words);
    while (p && i < words) {
        /* gx_fast: ask for the display list's cache line 128 bytes
         * ahead (PLD is a hint; no architectural effect). The lists are
         * built in FCRAM by the game just before the send. */
        if (fast && i + 32 < words) __builtin_prefetch(p + i + 32, 0, 0);
        if (fast && s_packet.remaining == 0) {
            unsigned used = g3_packet_whole(p + i, words - i, s_arguments, sizeof s_arguments, PbW2_G3Command);
            if (used) {
                i += used;
                ++PbW2_G3Prof.fastPackets;
                continue;
            }
        }
        PbW2_G3FifoWord(p[i++]);
    }
    if (outer) s_inFifo = false;
    ++PbW2_G3Prof.fifoCalls;
    PbW2_G3Prof.fifoWords += words;
    if (timed) PbW2_G3Prof.fifoTicks += svcGetSystemTick() - start;
}

int G3X_GetClipMtx(MtxFx44 *dest) {
    MTX_Concat44(&s_matrix[GX_MTXMODE_POSITION], &s_matrix[GX_MTXMODE_PROJECTION], dest);
    if (s_replaying && s_replayShift != 0.0f) {
        /* Per-eye geometry: shift clip X by a fraction of clip W, so
         * the perspective divide moves every vertex by the same NDC
         * offset — a true second viewpoint of the recorded scene,
         * not a layer shift. Only the replay's private clip matrix
         * (a local copy here, or the intercept's cached s_clip via
         * update_clip_matrix) is modified; the game-visible matrix
         * state is the restored snapshot and ReplayEnd clears this
         * before any live command can observe it. */
        for (unsigned row = 0; row < 4; ++row)
            dest->m[row][0] += (fx32)(s_replayShift * (float)dest->m[row][3]);
    }
    return 0;
}

int G3X_GetVectorMtx(MtxFx33 *dest) {
    for (unsigned i = 0; i < 3; ++i) {
        memcpy(dest->m[i], s_matrix[GX_MTXMODE_POSITION_VECTOR].m[i], sizeof dest->m[i]);
    }
    return 0;
}

void PbW2_G3Compose(int is_main, u16 *fb_rgb565) {
    if (is_main && fb_rgb565 != NULL) PbW2_G3RasterComposite(fb_rgb565, NULL, NULL, NULL, NULL, 0, NULL, NULL, 0);
}

#endif
