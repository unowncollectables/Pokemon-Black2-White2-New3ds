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
typedef struct {
    uint32_t active;
    uint64_t fifoTicks;
    uint32_t fifoCalls, fifoWords, fifoCmds, directCmds, matrixCmds;
    uint32_t vertices, litNormals;
    uint32_t trisIn, trisOffscreen, trisClipped, trisCulled, trisGpu, trisCpu;
} PbW2_G3ProfCounters;
extern PbW2_G3ProfCounters PbW2_G3Prof;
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
