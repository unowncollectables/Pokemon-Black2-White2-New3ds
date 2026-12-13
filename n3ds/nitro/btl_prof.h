/* Battle per-phase timing ([PERF] battle phases), diagnostics only.
 *
 * The PERF2 main-loop line folds the whole battle into update=. This
 * splits it: the battle proc's server/client/view work and, inside
 * BtlvEffect_Main, each manager's update and each draw (CPU emission
 * time; the GPU's own time stays in PERF2 render=). Pure reads of the
 * system tick: no game state is touched, so logic and timing stay
 * bit-identical. One line per ~4 s of battle frames, plus the worst
 * frame's dominant phase. Implementation in src/moveeffect/btlv_effect.c. */
#ifndef PBW2_BTL_PROF_H
#define PBW2_BTL_PROF_H

#ifdef PBW2_N3DS
#include <stdint.h>

enum {
    BTLPROF_SERVER,
    BTLPROF_CLIENTS,
    BTLPROF_VIEWTCB,
    BTLPROF_EFFVM,
    BTLPROF_IDLE,
    BTLPROF_EFFTCB,
    BTLPROF_MCSS,
    BTLPROF_STAGE,
    BTLPROF_FIELD,
    BTLPROF_CAMERA,
    BTLPROF_GAUGE,
    BTLPROF_CLACT,
    BTLPROF_DRAWSTAGE,
    BTLPROF_DRAWFIELD,
    BTLPROF_DRAWMCSS,
    BTLPROF_PARTICLES,
    BTLPROF_SWAP,
    BTLPROF_COUNT
};

extern uint64_t PbW2_BtlProfLast;
extern uint64_t PbW2_BtlProfFrame[BTLPROF_COUNT];
extern uint64_t svcGetSystemTick(void);

/* Battle draw detail (grok/battle-drawprof): GX command and
 * geometry counters, kept by the intercept (g3_intercept.c) and the
 * rasterizer (g3_raster.c) on the game thread. The counts are plain
 * increments that always run; fifoTicks (time inside the FIFO decoder
 * for packed sends: display lists and NNS command buffers) is only
 * measured while `active` is set, which the battle view sets around
 * each of its 3D draw phases. A phase's share is the difference of
 * two snapshots. Diagnostics only: nothing here feeds back into the
 * game or the picture. */
typedef struct __attribute__((aligned(64))) {
    /* Written on the game thread (the GX decoder, g3_intercept.c). */
    uint32_t active;
    uint64_t fifoTicks;
    uint32_t fifoCalls, fifoWords, fifoCmds, directCmds, matrixCmds;
    /* GX fast-path use on the decoder side (grok/mega-perf-3, setting
     * gx_fast): packets dispatched whole, clip matrices reused on
     * RESTORE / POP. Counts only. */
    uint32_t fastPackets, fastClipHits;
    /* Sampled split (grok/mega-perf-2, verbose log mode only): one call
     * in 64 of each kind is timed and charged x64, so the estimate
     * costs ~1/64 of the tick reads a full split would. mtx = matrix
     * commands and clip-matrix rebuilds (decoder side). */
    uint64_t estMtxTicks;
    /* Command-level split of FIFO commands (grok/mega-perf-4, verbose
     * only, sampled like the est* stages): each FIFO command's whole
     * execution, by class - matrix (0x10-0x1c), vertex (0x23-0x28,
     * including its triangle submission and any clip rebuild) and every
     * other command. fifoTicks minus their sum is the decoder and
     * dispatch around the commands. */
    uint64_t estCmdMtxTicks, estCmdVtxTicks, estCmdOtherTicks;
    /* Written by the rasterizer (g3_raster.c), which runs on the 3D
     * worker with g3_thread ON: a cache line of their own, so the two
     * cores do not take one line from each other on every command
     * (claude/map-draw). */
    uint32_t vertices __attribute__((aligned(64)));
    uint32_t litNormals;
    uint32_t trisIn, trisOffscreen, trisClipped, trisCulled, trisGpu, trisCpu;
    /* Sampled split, rasterizer side: vtx = vertex transform and
     * classify (emit_vertex before assembly), lit = NORMAL (lighting),
     * tri = triangle submission (clip, viewport, parallax, batch), tex
     * = the texture_state + gpu_material share of tri. */
    uint64_t estVtxTicks, estLitTicks, estTriTicks, estTexTicks;
    /* GX fast-path use, rasterizer side: lit normals served by the
     * lighting memo, triangles whose material came from the material
     * memo, screen and clip vertex reuse. Counts only. */
    uint32_t fastLitHits, fastMatHits, fastScreenHits, fastVtxHits;
} PbW2_G3ProfCounters;
extern PbW2_G3ProfCounters PbW2_G3Prof;
/* Frame split for the SPIKE line (src/system/main.c): cumulative
 * ticks the game thread spent in the LZ decoder (mi_host.c) and
 * waiting for the deferred 3D worker (g3_intercept.c). Diagnostics
 * only. */
extern uint64_t PbW2_UncompressTicks;
uint64_t PbW2_G3DeferWaitTicks(void);
/* Sampled split helpers: start returns 0 (no tick read) for 63 calls
 * in 64, and always when the log is not in verbose mode; end charges
 * a sampled call's ticks x64 to acc. */
extern uint8_t PbW2_GxSampleOn;
static inline uint64_t PbW2_GxSampleStart(uint32_t *counter) {
    return (!PbW2_GxSampleOn || (++*counter & 63u)) ? 0 : svcGetSystemTick();
}
/* Ticks a back-to-back pair of tick reads costs, measured once at
 * intercept init and subtracted from every sample. */
extern uint32_t PbW2_GxSampleBias;
static inline void PbW2_GxSampleEnd(uint64_t start, uint64_t *acc) {
    if (start) {
        uint64_t d = svcGetSystemTick() - start;
        *acc += (d > PbW2_GxSampleBias ? d - PbW2_GxSampleBias : 0) << 6;
    }
}
/* Per-ground draw time inside BtlvStage_Draw (btlv_stage.c). */
extern uint64_t PbW2_BtlStageActorTicks[2];

/* Start a frame's measurement (top of the battle main loop). */
static inline void PbW2_BtlProfBegin(void) {
    PbW2_BtlProfLast = svcGetSystemTick();
}
/* Charge the time since the previous mark to phase p. */
static inline void PbW2_BtlProfMark(int p) {
    uint64_t now = svcGetSystemTick();
    PbW2_BtlProfFrame[p] += now - PbW2_BtlProfLast;
    PbW2_BtlProfLast = now;
}
/* Skip the time since the previous mark (not charged anywhere). */
static inline void PbW2_BtlProfSkip(void) {
    PbW2_BtlProfLast = svcGetSystemTick();
}
/* End of the battle frame: fold into the window, log every ~4 s. */
void PbW2_BtlProfEnd(void);

#define BTLPROF_BEGIN() PbW2_BtlProfBegin()
#define BTLPROF_MARK(p) PbW2_BtlProfMark(p)
#define BTLPROF_SKIP() PbW2_BtlProfSkip()
#define BTLPROF_END() PbW2_BtlProfEnd()
#else
#define BTLPROF_BEGIN() ((void)0)
#define BTLPROF_MARK(p) ((void)0)
#define BTLPROF_SKIP() ((void)0)
#define BTLPROF_END() ((void)0)
#endif

#endif
