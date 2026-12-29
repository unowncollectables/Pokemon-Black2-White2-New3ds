/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "present.h"
#include "present_interval.h"

#include <3ds.h>

void Pbw2_GspVblank(void) {
    gspWaitForVBlank();
}

#include "log.h"
#include "pbw2_port.h"
#include "config.h"
#include "present_sharp.h"
#include "settings.h"
#include "companion.h"
#if defined(PBW2_LINK_GAME)
#include "ds2d_compose.h"
#include "gpu_compose.h"
#include "game_present.h"
#include "g3_raster.h"
#include "native_wide.h"
#include "g3_replay.h"
#include "game_text.h"
#include "vram_host.h"
#include "workers.h"
#include "config.h"
#ifdef PBW2_GPU_GEOMETRY
#include "g3_pica.h"
#endif
#endif

#include <3ds.h>
#include <3ds/services/gspgpu.h>
#include <string.h>

static uint32_t s_flags;
static bool s_logged;
/* Stereo: s_drawSide selects which eye landscape_fb returns for the
 * top screen (GFX_LEFT everywhere except the right-eye draw pass).
 * s_stereoOn mirrors the libctru 3D state so gfxSet3D is only called
 * when the 3D slider crosses zero. */
static gfx3dSide_t s_drawSide = GFX_LEFT;
#if defined(PBW2_LINK_GAME)
static bool s_stereoOn; /* the stereo path is game-only */
#endif
enum { GAME_WIDTH = 256, GAME_HEIGHT = 192 };

typedef struct {
    unsigned x, y, width, height;
} GameRect;

static GameRect game_rect(gfxScreen_t screen, unsigned lcdWidth, unsigned lcdHeight, uint32_t options) {
    unsigned width = GAME_WIDTH;
    unsigned height = GAME_HEIGHT;
    if ((options & DISPLAY_LCD_FIT) || (screen == GFX_TOP && (options & (DISPLAY_TOP_FIT | DISPLAY_WIDE_FIELD)))) {
        width = lcdHeight * GAME_WIDTH / GAME_HEIGHT;
        height = lcdHeight;
    }
    return (GameRect){(lcdWidth - width) / 2, (lcdHeight - height) / 2, width, height};
}

static u16 *landscape_fb(gfxScreen_t screen, u16 *stride, u16 *land_w);

void Present_Commit(bool top, bool bottom) {
    s_flags = (top ? PBW2_SCREEN_TOP : 0u) | (bottom ? PBW2_SCREEN_BOTTOM : 0u);
}

uint32_t Present_Flags(void) {
    return s_flags;
}

#if defined(PBW2_LINK_GAME)
static void draw_native_text(gfxScreen_t screen, const u16 *src, unsigned sourceWidth, const u32 *ink,
                             bool restoreLCD);
static void draw_scaled(gfxScreen_t screen, const u16 *src, unsigned sourceWidth, uint32_t options, const u32 *ink);
static void draw_gc_bottom(const u16 *pic, u32 seq, u16 bright);
#endif

#if defined(PBW2_LINK_GAME)
static bool has_text_ink(const u32 *ink) {
    /* Glyph-free scenes can use the plain presenter and bottom-screen cache. */
    if (!ink) return false;
    for (unsigned i = 0; i < GAME_WIDTH * GAME_HEIGHT; i += 4) {
        if (ink[i] | ink[i + 1] | ink[i + 2] | ink[i + 3]) return true;
    }
    return false;
}
#endif

#if defined(PBW2_LINK_GAME)
/* Distinct-frame fingerprint for the present-rate stats (the window
 * below): the composed top picture's FNV-1a hash, refreshed by
 * GxShim_Present on every present. s_topFresh marks that the latest
 * composed picture differs from the previous present's, i.e. this
 * present carries a frame the display has not already shown. */
static PresentPicture s_lastPicture;
static bool s_topFresh;

/* Perf round 3: present-phase timing, accumulated over the presents
 * since the last [PRES2] drain in Present_NoteFrame. The [PERF] line
 * prices a whole present (update and compose) but cannot say where
 * inside GxShim_Present the time went; these segments can — compose
 * (Begin..FinishWide, including the sub-engine join), the left/flat
 * eye draw, the bottom draw, the right-eye compose join wait, and
 * the right-eye draw. Present thread only, like everything here. */
static uint64_t s_phCompose, s_phLeftDraw, s_phBottomDraw, s_phRightJoin, s_phRightDraw;
static unsigned s_phSamples, s_phStereo;

/* Perf round 3: the left eye's draw inputs, snapshotted before the
 * right-eye compose is kicked. The compose module's side/wide
 * outputs (PbW2_TopSides / PbW2_WideTop) are shared statics the
 * right pass regenerates, which is why the right compose used to
 * start only after the left draw had consumed them — serializing
 * the two eyes' presents. The snapshot (24 KiB of sides, 120 KiB of
 * wide layout) costs a fraction of a millisecond and lets the right
 * compose run on the worker while this thread draws the left eye
 * and the bottom screen. draw_top_eye consults the overrides while
 * s_eyeOverrideActive; the centre and ink buffers were always
 * present-owned and need no snapshot. */
static u16 s_leftSides[64 * GAME_HEIGHT];
static u16 s_leftWide[320 * GAME_HEIGHT];
static const u16 *s_eyeSidesOverride, *s_eyeWideOverride;
static bool s_eyeOverrideActive;

/* Perf round 3: wide-bottom reuse. The wide bottom picture changes
 * only when the bottom screen's layout content does (in battle it
 * sits static through whole animations), but the wide path used to
 * re-blit all 320x192 pixels every present. Mirror of the retained
 * bottom cache's discipline for the wide buffer: keep the last
 * drawn picture and the framebuffers it was drawn into; a present
 * whose picture is unchanged and whose draw buffer already holds
 * it skips the blit. Any present that does not take the wide path
 * (settings, clears, flat bottom) breaks the streak, because other
 * writers may have touched those framebuffers meanwhile. */
static u16 s_wideBotPrev[320 * GAME_HEIGHT];
static u16 *s_wideBotFbs[2];
static bool s_wideBotValid;

static uint64_t top_frame_hash(const u16 *pic, const u32 *ink) {
    uint64_t hash = 1469598103934665603ull;
    for (unsigned i = 0; i < GAME_WIDTH * GAME_HEIGHT; i += 2) {
        hash ^= (uint32_t)pic[i] | ((uint32_t)pic[i + 1] << 16);
        hash *= 1099511628211ull;
    }
    if (ink) {
        for (unsigned i = 0; i < GAME_WIDTH * GAME_HEIGHT; i++) {
            hash ^= ink[i];
            hash *= 1099511628211ull;
        }
    }
    return hash;
}
#endif

#if defined(PBW2_LINK_GAME)
/* Compose worker (Build 19, SoulSilver's threaded present): the sub
 * engine's compose — and, in stereo, the right eye's — runs on a
 * core-2 worker while the present thread composes the main engine /
 * draws, instead of every compose running serially on core 0. Core 2
 * already hosts the audio (prio 0x20) and IO (0x28) workers; the
 * compose worker runs at 0x30 so both preempt it and audio is never
 * starved by compose work.
 *
 * Synchronization: one job slot, submitted and joined by the present
 * thread only. A job is always joined inside the present that
 * submitted it, so the slot is never contended and the worker is
 * idle whenever the main loop is outside GxShim_Present (in
 * particular at shutdown, where Workers_Shutdown only has to see the
 * run flag fall — the idle wait below is timed for exactly that).
 * Job arguments are plain pointers to the present's own buffers,
 * written before the kick event is signaled and read by the worker
 * only after it observes the signal; the done event orders the
 * worker's writes back. The composed buffers are disjoint per engine
 * (compose scratch is per-engine since this build), and the two
 * joins are the only points where the threads exchange results.
 *
 * Fallback: if the worker cannot be created, s_composeWorker stays
 * NULL and every job runs inline on the present thread — the
 * pre-Build-19 serial path, unchanged. */
typedef enum {
    CJ_NONE,
    CJ_SUB, /* PbW2_ComposeSubScreen on the job buffers */
    CJ_RIGHT /* second eye of the current present */
} ComposeJobKind;

static Worker *s_composeWorker;
static bool s_composeTried;
/* Hang guard (build 98): set when a join gave up on the worker. Every
 * later job runs inline, so the present loop never waits on it again. */
static bool s_composeWedged;
static Handle s_jobKick, s_jobDone;
/* Written by ComposeJob_Kick before the kick event, claimed by the
 * worker with an atomic exchange, and exchanged again by the join's
 * reclaim path; the events and fences order the plain accesses. */
static ComposeJobKind s_jobKind = CJ_NONE;
static u16 *s_jobTop, *s_jobBottom;
static u32 *s_jobTopInk, *s_jobBottomInk;

static void ComposeJob_Run(ComposeJobKind kind) {
    if (kind == CJ_SUB) {
        PbW2_ComposeSubScreen(s_jobTop, s_jobBottom, s_jobTopInk, s_jobBottomInk);
    } else {
        PbW2_ComposeRightEye(s_jobTop, s_jobTopInk);
    }
}

static void Compose_WorkerMain(void *arg) {
    Worker *worker = arg;
    while (Worker_Run(worker)) {
        /* Timed wait: Workers_Shutdown clears the run flag and joins
         * without signaling, so the idle wait must expire on its own.
         * 50 ms of shutdown latency; kicks wake it immediately. */
        if (R_FAILED(svcWaitSynchronization(s_jobKick, 50000000LL))) continue;
        ComposeJobKind kind = __atomic_exchange_n(&s_jobKind, CJ_NONE, __ATOMIC_ACQUIRE);
        if (kind == CJ_NONE) continue;
        ComposeJob_Run(kind);
        __atomic_thread_fence(__ATOMIC_RELEASE);
        svcSignalEvent(s_jobDone);
    }
}

static bool ComposeWorker_Ensure(void) {
    if (s_composeWedged) return false;
    if (s_composeWorker) return true;
    if (s_composeTried) return false;
    s_composeTried = true;
    if (R_FAILED(svcCreateEvent(&s_jobKick, RESET_ONESHOT)) ||
        R_FAILED(svcCreateEvent(&s_jobDone, RESET_ONESHOT))) {
        Log_Line("GX", "compose worker: event create failed, serial compose");
        return false;
    }
    if (!Workers_Start("compose", Compose_WorkerMain, 0x30, Workers_HelperCore(), &s_composeWorker)) {
        Log_Line("GX", "compose worker: start failed, serial compose");
        return false;
    }
    return true;
}

/* Submits a job to the compose worker. Returns false (job NOT
 * submitted; caller runs it inline) when no worker is available. */
static bool ComposeJob_Kick(ComposeJobKind kind, u16 *top, u16 *bottom, u32 *topInk, u32 *bottomInk) {
    if (!ComposeWorker_Ensure()) return false;
    s_jobTop = top;
    s_jobBottom = bottom;
    s_jobTopInk = topInk;
    s_jobBottomInk = bottomInk;
    svcClearEvent(s_jobDone);
    __atomic_store_n(&s_jobKind, kind, __ATOMIC_RELEASE);
    svcSignalEvent(s_jobKick);
    return true;
}

static void ComposeJob_Join(void) {
    /* The presenter has finished its own work. If core 2 has not
     * picked up the job, run it here, like the row compositor does.
     * The atomic claim gives the buffers to exactly one thread. */
    ComposeJobKind kind = __atomic_exchange_n(&s_jobKind, CJ_NONE, __ATOMIC_ACQUIRE);
    if (kind != CJ_NONE) {
        ComposeJob_Run(kind);
        return;
    }
    /* Once the worker owns the job, wait for its output. */
    if (R_FAILED(svcWaitSynchronization(s_jobDone, 150000000LL))) {
        Log_Line("GX", "compose worker still running after 150 ms");
        /* Bounded (build 98 hang guard): the worker's own locks now
         * sleep instead of spinning, so this should never expire. If
         * it does, present what is in the buffers and compose serially
         * from now on rather than freezing the screen forever. */
        if (R_FAILED(svcWaitSynchronization(s_jobDone, 2000000000LL))) {
            s_composeWedged = true;
            Log_Error("PRES", "compose worker stuck for 2 s: serial compose from now on");
            return;
        }
    }
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
}

/* 2D draw split (setting compose_split, SYSTEM tab, default on): the
 * row runner ds2d_compose calls for the main engine's layers. The
 * present thread (core 0) draws the top band while a helper on core 2
 * draws the bottom band. Runs 47 and 48 showed 2D screens at 24 fps
 * with the game at 60: the main engine's compose alone filled the
 * present. SoulSilver splits its row loops the same way (par.c).
 *
 * The helper's priority is the texture and readback helpers' (0x2C):
 * above the compose worker (0x30) on the same core, so the band is
 * not stuck behind the sub engine's compose, which the present waits
 * for anyway. A post the helper has not taken when the present
 * finishes its own band is withdrawn and drawn inline (the
 * upload split's construction), so a busy core 2 never costs more
 * than the serial compose. If the helper cannot start, every run
 * draws inline. */
static Worker *s_rowWorker;
static bool s_rowTried;
static bool s_rowWedged; /* hang guard, as s_composeWedged */
static Handle s_rowKick, s_rowDone;
static int s_rowPosted;
static PbW2_ComposeRowsFn s_rowFn;
static void *s_rowCtx;
static struct {
    unsigned runs, helper, inline_;
    uint64_t mainTicks, subWaitTicks;
    unsigned samples;
} s_rowStats;

static void RowSplit_WorkerMain(void *arg) {
    Worker *worker = arg;
    while (Worker_Run(worker)) {
        /* Timed wait, as the compose worker's: shutdown joins without signaling. */
        if (R_FAILED(svcWaitSynchronization(s_rowKick, 50000000LL))) continue;
        if (!__atomic_exchange_n(&s_rowPosted, 0, __ATOMIC_ACQUIRE)) continue;
        s_rowFn(s_rowCtx, 1);
        __atomic_thread_fence(__ATOMIC_RELEASE);
        svcSignalEvent(s_rowDone);
    }
}

static bool RowSplit_Ensure(void) {
    if (s_rowWedged) return false;
    if (s_rowWorker) return true;
    if (s_rowTried) return false;
    s_rowTried = true;
    if (R_FAILED(svcCreateEvent(&s_rowKick, RESET_ONESHOT)) ||
        R_FAILED(svcCreateEvent(&s_rowDone, RESET_ONESHOT))) {
        Log_Line("PRES", "2D draw split: event create failed, one core");
        return false;
    }
    if (!Workers_Start("rowsplit", RowSplit_WorkerMain, 0x2C, Workers_HelperCore(), &s_rowWorker)) {
        Log_Line("PRES", "2D draw split: helper start failed, one core");
        return false;
    }
    return true;
}

static bool RowSplit_Run(PbW2_ComposeRowsFn fn, void *ctx) {
    if (!RowSplit_Ensure()) return false;
    s_rowFn = fn;
    s_rowCtx = ctx;
    svcClearEvent(s_rowDone);
    __atomic_store_n(&s_rowPosted, 1, __ATOMIC_RELEASE);
    svcSignalEvent(s_rowKick);
    fn(ctx, 0);
    ++s_rowStats.runs;
    if (__atomic_exchange_n(&s_rowPosted, 0, __ATOMIC_ACQUIRE)) {
        /* Not taken yet: draw the bottom band here. */
        fn(ctx, 1);
        ++s_rowStats.inline_;
        return true;
    }
    /* Bounded (build 98 hang guard), as ComposeJob_Join. */
    if (R_FAILED(svcWaitSynchronization(s_rowDone, 2000000000LL))) {
        s_rowWedged = true;
        Log_Error("PRES", "2D draw split helper stuck for 2 s: one core from now on");
        return true;
    }
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    ++s_rowStats.helper;
    return true;
}

static bool RowSplit_On(void) {
    static int s_logged = -1;
    bool on = PbW2_ConfigGetBool("compose_split", true);
    if ((int)on != s_logged) {
        s_logged = on;
        Log_Line("PRES", "2D draw split: %s (setting compose_split, SYSTEM tab)", on ? "on" : "off");
        PbW2_ComposeSetRowRunner(RowSplit_Run);
    }
    return on;
}
#endif

#if defined(PBW2_LINK_GAME) && defined(PBW2_GPU_GEOMETRY)
/* In-frame GPU present, present side (grok/gpu-present; the GPU side
 * and the ownership argument are in g3_pica.c). Setting gpu_present
 * (SYSTEM tab), default OFF; off, nothing below runs and every top
 * draw is the CPU scaler exactly as before.
 *
 * Scope: the top screen's scaled pictures without sharp-text ink - the
 * 320x192 wide layout and wide sides assembly (every wide_field frame)
 * and the 256x192 centre when a fit or wide setting scales it. Ink
 * frames, the native variant, 1:1 and the bottom screen stay on the
 * CPU path.
 *
 * The lane is one frame deep by construction (the game thread draws
 * the picture inside its next C3D frame; the fence that finishes it
 * runs at the publish after that), so the picture the GPU path shows
 * is a few presents older than the one this present composed.
 *
 * The old WARM mode froze the screen on a copy of a
 * staged picture until the lane caught up. Whenever the game thread
 * ran slower than the present loop (loads, fades, slow scenes) the
 * lane never caught up, and the screen cycled through frozen copies
 * (held= in [PRES2]) - after a fade to black, a black copy. There
 * is no hold any more: every present shows either a FRESH lane
 * picture or the current picture drawn on the CPU, never anything
 * older. Modes:
 *  CPU  - draw the current picture on the CPU (still staging each
 *         present so the lane can start). Switch to GPU only when
 *         the newest DONE set is at most GPP_ENTER_LAG presents old.
 *  GPU  - show the newest DONE set with one memcpy per eye while it
 *         is at most GPP_MAX_LAG presents old; anything older (the
 *         lane stalled or is behind) drops straight to CPU for this
 *         very present.
 * Stereo eyes always come from the same set (the left eye decides). */
enum { GPP_MAX_LAG = 8, GPP_ENTER_LAG = 4, GPP_CPU = 0, GPP_GPU = 2 };
static struct {
    uint32_t seq;
    int fill, show;
    bool eligible, stereo, sharp, started;
    int mode;
    bool modeStereo;
    unsigned srcW;
    /* window counters, drained with [PRES2] */
    unsigned shown, stale, cpu, nofill, lagSum;
    uint64_t stageTicks, copyTicks;
    unsigned stageCount, copyCount;
} s_gpp = {.fill = -1, .show = -1};
static int s_gppSetting = -1;

static void gpp_begin_present(void) {
    s_gpp.started = true;
    ++s_gpp.seq;
    s_gpp.fill = -1;
    s_gpp.show = -1;
    s_gpp.eligible = false;
}

static void gpp_end_present(void) {
    if (!s_gpp.started) return;
    s_gpp.started = false;
    if (s_gpp.fill >= 0) PbW2_GpPresentPublish(s_gpp.fill, s_gpp.sharp);
    s_gpp.fill = -1;
    if (!s_gpp.eligible) s_gpp.mode = GPP_CPU;
}

static bool gpp_blit(int set, int eye) {
    u16 stride, width;
    u16 *fb = landscape_fb(GFX_TOP, &stride, &width);
    if (!fb || stride != 240 || width != 400) return false;
    const u16 *out = PbW2_GpPresentOutput(set, eye);
    if (!out) return false;
    uint64_t t0 = svcGetSystemTick();
    memcpy(fb, out, 240u * 400u * sizeof(u16));
    s_gpp.copyTicks += svcGetSystemTick() - t0;
    ++s_gpp.copyCount;
    return true;
}

/* Returns true when this eye's top picture was shown from the lane
 * (a fresh GPU output); false sends the caller to the plain CPU draw. */
static bool gpp_try(const u16 *src, unsigned srcW, uint32_t options, const u32 *ink, bool stereo) {
    bool on = PbW2_ConfigGetBool("gpu_present", false);
    if ((int)on != s_gppSetting) {
        s_gppSetting = on;
        Log_Line("PRES", "gpu present: %s (setting gpu_present, SYSTEM tab)", on ? "on" : "off");
    }
    if (!on || !s_gpp.started || ink) return false;
    if (!PbW2_GpPresentAvailable()) return false;
    int eye = s_drawSide == GFX_RIGHT ? 1 : 0;
    bool sharp = (options & DISPLAY_SHARP_PIXELS) != 0;
    if (eye == 1 && !s_gpp.eligible) return false; /* left eye went CPU: keep the pair whole */
    if (eye == 0) {
        s_gpp.eligible = true;
        s_gpp.stereo = stereo;
        s_gpp.sharp = sharp;
        s_gpp.fill = PbW2_GpPresentBeginFill(s_gpp.seq);
        if (s_gpp.fill < 0) ++s_gpp.nofill;
    }
    if (eye == 0) s_gpp.srcW = srcW;
    else if (srcW != s_gpp.srcW) return false;
    if (s_gpp.fill >= 0) {
        /* The CPU scaler's own destination rect (draw_scaled): the
         * whole LCD for 320-wide pictures, game_rect for the centre. */
        GameRect rect = srcW == 320 ? (GameRect){0, 0, 400, 240} : game_rect(GFX_TOP, 400, 240, options);
        uint64_t t0 = svcGetSystemTick();
        PbW2_GpPresentStage(s_gpp.fill, eye, src, srcW, rect.x, rect.y, rect.width, rect.height);
        s_gpp.stageTicks += svcGetSystemTick() - t0;
        ++s_gpp.stageCount;
    }
    if (eye == 0) {
        uint32_t doneSeq = 0;
        unsigned doneEyes = 0;
        bool doneSharp = false;
        unsigned doneW = 0;
        int done = PbW2_GpPresentNewestDone(&doneSeq, &doneEyes, &doneSharp, &doneW);
        unsigned need = stereo ? 3u : 1u;
        int32_t lag = (int32_t)(s_gpp.seq - doneSeq);
        bool usable = done >= 0 && (doneEyes & need) == need && doneSharp == sharp && doneW == srcW && lag >= 0;
        if (s_gpp.mode == GPP_GPU && stereo != s_gpp.modeStereo) s_gpp.mode = GPP_CPU;
        if (s_gpp.mode == GPP_GPU && !(usable && lag <= GPP_MAX_LAG)) {
            s_gpp.mode = GPP_CPU;
            if (done >= 0) ++s_gpp.stale;
        }
        if (s_gpp.mode == GPP_CPU && usable && lag <= GPP_ENTER_LAG) {
            s_gpp.mode = GPP_GPU;
            s_gpp.modeStereo = stereo;
        }
        s_gpp.show = s_gpp.mode == GPP_GPU ? done : -1;
        if (s_gpp.show >= 0) s_gpp.lagSum += (unsigned)lag;
    }
    if (s_gpp.mode == GPP_GPU && s_gpp.show >= 0) {
        if (gpp_blit(s_gpp.show, eye)) {
            if (eye == 0) ++s_gpp.shown;
            return true;
        }
        s_gpp.mode = GPP_CPU;
        return false;
    }
    if (eye == 0) ++s_gpp.cpu;
    return false;
}
#endif

#if defined(PBW2_LINK_GAME)
/* The top screen's scaled pictures - the 320-wide ones (wide layout,
 * wide sides) and the 256-wide centre under a fit/wide setting: the
 * GPU present lane when it can take them, else the CPU scaler. */
static void draw_top_lane(const u16 *src, unsigned srcW, uint32_t options, const u32 *ink, bool stereo) {
#ifdef PBW2_GPU_GEOMETRY
    if (gpp_try(src, srcW, options, ink, stereo)) return;
#else
    (void)stereo;
#endif
    draw_scaled(GFX_TOP, src, srcW, options, ink);
}
#endif

#if defined(PBW2_LINK_GAME)
/* Draws the top screen through the configured presentation chain —
 * the first variant the frame offers, in the flat path's order: the
 * wide 2D layout, the GPU native frame, the wide sides assembly, the
 * plain composed centre. Used for the flat draw and for each stereo
 * eye: an eye pass composes its own variants (its FinishWide and its
 * sides/native outputs replace the previous pass's), so the caller
 * draws each eye while that eye's pass is the one the accessors
 * describe — the left eye before the right compose is kicked, the
 * right eye after it joins. Stereo adds per-eye separation and
 * nothing else: the wide layout and the wide field stay exactly as
 * configured (Build 22's stereo draw bypassed every variant and
 * showed the bare centre).
 *
 * The one variant stereo may not use is the native frame: it is a
 * single-viewpoint GPU render (the compositor's native handoff
 * serves the live frame only, and only once per publish), so neither
 * eye can be given a native frame of its own viewpoint; both eyes
 * take the wide sides assembly of the GPU-published frame instead.
 * The GPU renderer itself is untouched by stereo — every frame is
 * still GPU-rendered, with its texture cache and edge settings; only
 * the native-resolution upscale is flat-only. */
/* GPU compositor stage 2: the composed picture is 240x400 RGB5A1 in
 * the top framebuffer's own layout (column-major, the output transfer
 * flips it), so it lands with a per-word 5551 -> 565 conversion: red
 * and green move up one bit, blue stays, green's low bit is 0 — the
 * same values rgb555_to_565 gives the CPU compositor. The alpha bit
 * (bit 0) is dropped. */
static void draw_gc_top(const u16 *pic, u16 bright) {
    u16 stride, width;
    u16 *fb = landscape_fb(GFX_TOP, &stride, &width);
    if (!fb) return;
    if (stride == 240 && width == 400) {
        const u32 *in = (const u32 *)(const void *)pic;
        u32 *out = (u32 *)(void *)fb;
        for (unsigned i = 0; i < 240 * 400 / 2; ++i) {
            u32 w = in[i];
            out[i] = (w & 0xFFC0FFC0u) | ((w >> 1) & 0x001F001Fu);
        }
        /* Master brightness (fades): compose's own function, per pixel,
         * so the layout of the words does not matter. */
        PbW2_MasterBright565(fb, 240 * 400, bright);
        return;
    }
    /* Any other framebuffer shape: unrotate and take the blit. */
    static u16 flat[400 * 240];
    for (unsigned x = 0; x < 400; ++x) {
        for (unsigned y = 0; y < 240; ++y) {
            u16 w = pic[x * 240 + 239 - y];
            flat[y * 400 + x] = (u16)((w & 0xFFC0u) | ((w >> 1) & 0x001Fu));
        }
    }
    PbW2_MasterBright565(flat, 400 * 240, bright);
    Present_BlitRGB565(GFX_TOP, flat, 400, 240);
}

static void draw_top_eye(const u16 *centre, uint32_t options, const u32 *ink, bool stereo, bool unit) {
    const u16 *sides = s_eyeOverrideActive ? s_eyeSidesOverride : PbW2_TopSides();
    const u16 *native = stereo ? NULL : PbW2_NativeTop();
    const u16 *wideTop = s_eyeOverrideActive ? s_eyeWideOverride : PbW2_WideTop();
    /* The chosen variant, logged once per change per eye
     * (presentation uniformity F4): which variant an eye got
     * decides whether the wide/native treatments are visible at
     * all, and the bare-centre fallback is silent by design, so a
     * "the wide dropped" report was previously unanswerable from
     * the log. The line names the inputs that decided it - this
     * chain's own terms, then the compositor's extension-gate
     * terms and the wide camera's POWCNT routing bit, snapshotted
     * by the compose this eye presents. Logging only; the chain
     * itself is unchanged. */
    enum { V_CENTRE, V_SIDES, V_NATIVE, V_WIDE_LAYOUT };
    int variant = wideTop && (options & DISPLAY_WIDE_FIELD) ? V_WIDE_LAYOUT
                  : native && (options & DISPLAY_WIDE_FIELD) ? V_NATIVE
                  : sides && (options & DISPLAY_WIDE_FIELD) ? V_SIDES
                                                             : V_CENTRE;
    static int s_lastVariant[2] = {-1, -1};
    /* Dwell (presentation uniformity SS8): consecutive presents the
     * outgoing variant was held for, appended to the transition line
     * as held=. Transition-only logging cannot otherwise tell a
     * two-frame blip from a ten-minute stretch - the gap that made
     * hardware reports and logs seem to disagree. Centre lines also
     * carry a derived reason= token (first match in gate order), so
     * any future "it went pixely" report is answered by one grep:
     * which reason, for how many presents. Logging only. */
    static unsigned s_dwell[2] = {0, 0};
    int eye = s_drawSide == GFX_RIGHT ? 1 : 0;
    if (variant != s_lastVariant[eye]) {
        unsigned held = s_dwell[eye];
        s_lastVariant[eye] = variant;
        s_dwell[eye] = 1;
        const PbW2_ExtendGate *gate = PbW2_ComposeExtendGate();
        if (variant == V_CENTRE) {
            const char *reason = !(options & DISPLAY_WIDE_FIELD) ? "wide-off"
                                 : !gate->publishedWide          ? "narrow-publish"
                                 : !gate->bg0On3d                ? "no-3d-on-bg0"
                                 : !gate->powcntRouted           ? "main-on-bottom"
                                 : gate->displayMode != 1        ? "display-mode"
                                 : !gate->publishedNative        ? "capture"
                                                                 : "no-output";
            Log_Line("PRES",
                     "top variant %s: centre held=%u reason=%s (wideTop=%d native=%d sides=%d wideField=%d stereo=%d; "
                     "gate wide=%d mode=%d bg0Bright=%d bg0Alpha=%d native=%d bg0On3d=%d powcnt=%d)",
                     eye ? "right" : (stereo ? "left" : "flat"), held, reason,
                     wideTop != NULL, native != NULL, sides != NULL,
                     (options & DISPLAY_WIDE_FIELD) != 0, stereo,
                     gate->publishedWide, gate->displayMode, gate->bg0Brightness,
                     gate->bg0Alpha, gate->publishedNative, gate->bg0On3d,
                     gate->powcntRouted);
        } else {
            Log_Line("PRES",
                     "top variant %s: %s held=%u (wideTop=%d native=%d sides=%d wideField=%d stereo=%d; "
                     "gate wide=%d mode=%d bg0Bright=%d bg0Alpha=%d native=%d bg0On3d=%d powcnt=%d)",
                     eye ? "right" : (stereo ? "left" : "flat"),
                     variant == V_WIDE_LAYOUT ? "wide layout"
                     : variant == V_NATIVE    ? "native"
                                              : "wide sides",
                     held,
                     wideTop != NULL, native != NULL, sides != NULL,
                     (options & DISPLAY_WIDE_FIELD) != 0, stereo,
                     gate->publishedWide, gate->displayMode, gate->bg0Brightness,
                     gate->bg0Alpha, gate->publishedNative, gate->bg0On3d,
                     gate->powcntRouted);
        }
    } else {
        ++s_dwell[eye];
    }
    if (variant == V_WIDE_LAYOUT) {
        if (unit) Present_BlitRGB565(GFX_TOP, wideTop, 320, GAME_HEIGHT);
        else draw_top_lane(wideTop, 320, options, ink, stereo);
    } else if (variant == V_NATIVE) {
        Present_BlitRGB565(GFX_TOP, native, PBW2_NATIVE_TOP_WIDTH, PBW2_NATIVE_TOP_HEIGHT);
        if (ink) draw_native_text(GFX_TOP, centre, GAME_WIDTH, ink, true);
    } else if (variant == V_SIDES) {
        static u16 wide[320 * GAME_HEIGHT];
        for (unsigned y = 0; y < GAME_HEIGHT; ++y) {
            memcpy(wide + y * 320, sides + y * 64, 32 * sizeof(u16));
            memcpy(wide + y * 320 + 32, centre + y * GAME_WIDTH, GAME_WIDTH * sizeof(u16));
            memcpy(wide + y * 320 + 288, sides + y * 64 + 32, 32 * sizeof(u16));
        }
        if (unit) Present_BlitRGB565(GFX_TOP, wide, 320, GAME_HEIGHT);
        else draw_top_lane(wide, 320, options, ink, stereo);
    } else if (unit) {
        Present_BlitRGB565(GFX_TOP, centre, GAME_WIDTH, GAME_HEIGHT);
    } else if (options & (DISPLAY_LCD_FIT | DISPLAY_TOP_FIT | DISPLAY_WIDE_FIELD)) {
        /* Present_DrawGameWithText's scaled branch for the top screen,
         * through the lane. */
        draw_top_lane(centre, GAME_WIDTH, options, ink, stereo);
    } else {
        Present_DrawGameWithText(GFX_TOP, centre, options, ink);
    }
}
#endif


#if defined(PBW2_LINK_GAME)
/* The 3D slider, read once per present. Hardware readings near the bottom
 * of the slider jitter by a few percent, so a bare "> 0" turned stereo on
 * with the slider fully down. Stereo turns on only once the slider reads
 * at or above STEREO_ON_AT for STEREO_ON_FRAMES presents in a row, turns
 * off the moment it falls to STEREO_OFF_AT or below (hysteresis), and the
 * strength is re-mapped so the deadzone does not make the picture jump.
 * A present that carries no top screen (bottom-only) says nothing about
 * the slider: the state is held, so gfxSet3D is not flipped off and back
 * on for it. With the slider down, behaviour is the flat mono path.
 * Returns the effective slider in [0, 1] (0 while stereo is off). */
#define STEREO_ON_AT 0.08f
#define STEREO_OFF_AT 0.03f
#define STEREO_ON_FRAMES 3
static float s_stereoSlider; /* effective, held across bottom-only presents */

static void stereo_log(bool on, float raw) {
    /* Rate limited: at most 8 transition lines per 10 s window; the rest
     * are counted and reported on the next line that gets through. */
    static u64 s_winStart;
    static unsigned s_winLines, s_dropped;
    u64 now = svcGetSystemTick();
    if (s_winStart == 0 || now - s_winStart > 10ull * SYSCLOCK_ARM11) {
        s_winStart = now;
        s_winLines = 0;
    }
    if (s_winLines >= 8) {
        ++s_dropped;
        return;
    }
    ++s_winLines;
    int milli = (int)(raw * 1000.0f + 0.5f);
    if (s_dropped) {
        Log_Line("STEREO", "%s slider=%d.%03d (%u earlier transitions not logged)", on ? "on" : "off", milli / 1000,
                 milli % 1000, s_dropped);
    } else {
        Log_Line("STEREO", "%s slider=%d.%03d", on ? "on" : "off", milli / 1000, milli % 1000);
    }
    s_dropped = 0;
}

static float stereo_slider(bool haveTop) {
    static int s_onRun;
    if (!haveTop) return s_stereoSlider;
    float raw = osGet3DSliderState();
    if (!(raw >= 0.0f)) raw = 0.0f; /* also catches NaN */
    if (raw > 1.0f) raw = 1.0f;
    bool want = s_stereoOn;
    if (s_stereoOn) {
        if (raw <= STEREO_OFF_AT) want = false;
        s_onRun = 0;
    } else if (raw >= STEREO_ON_AT) {
        if (++s_onRun >= STEREO_ON_FRAMES) want = true;
    } else {
        s_onRun = 0;
    }
    if (want != s_stereoOn) {
        gfxSet3D(want);
        s_stereoOn = want;
        PbW2_G3RasterSetDepthPublish(want);
        /* Arm the GX recorder with the same gate: while the slider is up
         * it retains each frame's command stream so the rasterizer can
         * replay it into a true right-eye geometry frame (g3_replay.c).
         * Slider down disarms it and the flat path is exactly as before. */
        PbW2_G3ReplaySetArmed(want);
        stereo_log(want, raw);
    }
    s_stereoSlider = s_stereoOn ? (raw - STEREO_OFF_AT) / (1.0f - STEREO_OFF_AT) : 0.0f;
    if (s_stereoSlider < 0.0f) s_stereoSlider = 0.0f;
    return s_stereoSlider;
}
#endif

void GxShim_Present(uint32_t flags) {
#if defined(PBW2_LINK_GAME)
    static u16 s_top[256 * 192];
    static u16 s_bottom[256 * 192];
    static u32 s_topInk[256 * 192], s_bottomInk[256 * 192];
    static u16 s_topRight[256 * 192];
    static u32 s_topInkRight[256 * 192];
    if (PbW2_VramHostReady()) {
        PbW2_GxDisplayTrace();
        /* Readiness gates the first game frame. Later frames can intentionally blank the LCDs. */
        if (PbW2_GameHasPresented() || PbW2_GameDisplayReady()) {
            u16 *top = (flags & PBW2_SCREEN_TOP) ? s_top : NULL;
            u16 *bottom = (flags & PBW2_SCREEN_BOTTOM) && !Settings_Open() &&
                          !Companion_FieldPanelOpen() ? s_bottom : NULL;
            uint32_t options = Settings_DisplayFlags();
            /* Bottom size (setting bottom_fill, LOOK
             * tab, default on): the bottom LCD is 4:3 like the DS
             * screen, so the 256x192 picture scaled 5/4 covers all of
             * it, as SoulSilver's bottom does. The wide bottom tables
             * made a 320x192 picture with 24-row black bars top and
             * bottom (battle, overlays 33/80/149/162/264), and 1:1 left
             * a frame on every side. 1:1 keeps native-size touch targets. */
            const bool bottomFill = Present_BottomFill();
            uint32_t bottomOptions = bottomFill ? (options | DISPLAY_LCD_FIT) : (options & ~DISPLAY_LCD_FIT);
            /* Sample once for both eyes. A 1:1 glyph is already at its final
             * size and must not get the 5:4 sharp-text overlay. */
            int scene = PbW2_G3PublishedScene();
            bool unitTop = NativeWide_UsesUnit(PbW2_ConfigGetInt("native_wide", 0),
                                               (options & DISPLAY_WIDE_FIELD) != 0,
                                               scene == PBW2_G3_SCENE_FIELD,
                                               scene == PBW2_G3_SCENE_BATTLE);
            bool sharpText = (options & DISPLAY_SHARP_TEXT) != 0;
            u32 *topInk = top && !unitTop && sharpText && (options & (DISPLAY_TOP_FIT | DISPLAY_LCD_FIT | DISPLAY_WIDE_FIELD))
                             ? s_topInk : NULL;
            u32 *bottomInk = bottom && sharpText && (bottomOptions & DISPLAY_LCD_FIT) ? s_bottomInk : NULL;
            /* Stereo: the 3D slider gates everything. While it is up,
             * the top screen is composed and drawn per eye — the 3D
             * layer carries the disparity (ds2d_compose / g3_raster),
             * 2D layers stay at screen depth. While it is down, the
             * flat path runs exactly as before. Per-eye disparity
             * tops out at 6 DS pixels at full slider, SoulSilver's
             * scale. */
            float slider = stereo_slider(top != NULL);
            /* stereo_strength: 0=1X (unchanged), 1=1.5X, 2=2X. Off/0
             * keeps the historical 6-pixel shift. */
            int strength = PbW2_ConfigGetInt("stereo_strength", 0);
            if (strength < 0) strength = 0;
            if (strength > 2) strength = 2;
            float mul = strength == 2 ? 2.0f : strength == 1 ? 1.5f : 1.0f;
            int eyeShift = s_stereoOn ? (int)(6.0f * slider * mul + 0.5f) : 0;
            /* The parallax transform samples its sd from this
             * present-written value every frame (0 while stereo is
             * off, which keeps the flat path untouched). */
            PbW2_G3RasterSetStereoShift(s_stereoOn ? eyeShift : 0);
            if (s_stereoOn) PbW2_G3ReplaySetShiftPx(2 * eyeShift);
            if (s_stereoOn) PbW2_ComposeSetEyeShift(-eyeShift);
            /* Compose in phases (Build 19): Begin samples the frame's
             * LCD routing; the sub engine then composes on the worker
             * while the main engine composes here, and FinishWide
             * applies the wide layouts after the join — the same
             * order the monolithic compose ran, with the two engine
             * composes overlapped. If no worker is available the sub
             * engine composes inline after the main engine, as
             * before. */
            /* GPU compositor stage 2 (gpu_compose = draw): the game
             * thread composes field frames on the GPU only for what
             * this present can show — a flat wide-field top. */
            PbW2_GpuComposeSetPresentState(PbW2_GpuComposeLevel() == GPUC_DRAW && top && !s_stereoOn &&
                                               (options & DISPLAY_WIDE_FIELD),
                                           topInk != NULL);
            /* The 3D slider on the GPU (setting gpu_compose_stereo,
             * SYSTEM tab, default on; only with gpu_compose = DRAW):
             * the stereo eyes (each the 320x192 wide sides picture)
             * are the GPU pass's pictures exactly when the present
             * scales them its way - nearest 5/4 over the whole LCD,
             * sharp scaling on. */
            bool gcStereoOk = PbW2_GpuComposeLevel() == GPUC_DRAW && top && s_stereoOn &&
                              (options & DISPLAY_WIDE_FIELD) && (options & DISPLAY_SHARP_PIXELS) &&
                              PbW2_ConfigGetBool("gpu_compose_stereo", true);
            PbW2_GpuComposeSetStereoState(gcStereoOk);
            /* Stereo pairs with blends or translucent 3D on the GPU
             * too (setting gpu_compose_stereo_blend, SYSTEM tab,
             * default on): up to one level apart from the CPU's. */
            PbW2_GpuComposeSetStereoBlend(gcStereoOk && PbW2_ConfigGetBool("gpu_compose_stereo_blend", true));
            /* The bottom screen on the GPU (setting gpu_compose_bottom,
             * SYSTEM tab, default on; only with gpu_compose = DRAW): a
             * GPU-composed top frame also carries the sub engine's
             * picture when the present scales the bottom the way the
             * GPU pass draws it - filling the 320x240 LCD (bottom
             * fill) with nearest sampling (sharp scaling) - so the
             * pictures are the same pixels. */
            u16 gcbStride = 0, gcbWidth = 0;
            bool gcBottomOk = PbW2_GpuComposeLevel() == GPUC_DRAW && top && bottom && (!s_stereoOn || gcStereoOk) &&
                              bottomFill &&
                              (bottomOptions & DISPLAY_SHARP_PIXELS) && landscape_fb(GFX_BOTTOM, &gcbStride, &gcbWidth) &&
                              gcbStride == 240 && gcbWidth == 320 && PbW2_ConfigGetBool("gpu_compose_bottom", true);
            PbW2_GpuComposeSetBottomState(gcBottomOk, bottomInk != NULL);
            uint64_t phStart = svcGetSystemTick();
            PbW2_ComposeBegin(topInk, bottomInk);
            /* Take the GPU top before the sub engine's compose is
             * kicked: when its frame carries the bottom picture, the
             * sub engine is not composed at all (compose sees no
             * bottom buffer) and the bottom draw shows that picture. */
            const u16 *gcBottom = NULL;
            u16 gcBottomBright = 0;
            u32 gcBottomSeq = 0;
            if (gcBottomOk) {
                PbW2_ComposeTakeGcTop();
                gcBottom = PbW2_ComposeGcBottom(&gcBottomBright);
                if (gcBottom) PbW2_ComposeGcTop(&gcBottomSeq);
            }
            u16 *subBottom = gcBottom ? NULL : bottom;
            if (gcBottom) bottomInk = NULL;
            bool subKicked = false;
            if (PbW2_ComposeMainUpper() ? subBottom : top)
                subKicked = ComposeJob_Kick(CJ_SUB, top, subBottom, topInk, bottomInk);
            uint64_t phMain = svcGetSystemTick();
            PbW2_ComposeSetRowSplit(RowSplit_On());
            PbW2_ComposeMainScreen(top, subBottom, topInk, bottomInk);
            PbW2_ComposeSetRowSplit(false);
            uint64_t phMainEnd = svcGetSystemTick();
            if (subKicked) ComposeJob_Join();
            else PbW2_ComposeSubScreen(top, subBottom, topInk, bottomInk);
            s_rowStats.mainTicks += phMainEnd - phMain;
            s_rowStats.subWaitTicks += svcGetSystemTick() - phMainEnd;
            ++s_rowStats.samples;
            PbW2_ComposeFinishWide(top, subBottom);
            uint64_t phCompose = svcGetSystemTick();
#ifdef PBW2_GPU_GEOMETRY
            if (top) gpp_begin_present();
#endif
            if (!has_text_ink(topInk)) topInk = NULL;
            if (!has_text_ink(bottomInk)) bottomInk = NULL;
            u32 gcSeq = 0;
            if (top && PbW2_ComposeGcTop(&gcSeq)) {
                /* A GPU-composed top: its compositor sequence number
                 * is the freshness fingerprint (the picture was not
                 * composed into top). */
                s_topFresh = PresentPicture_Changed(&s_lastPicture, true, gcSeq);
                PbW2_GpuComposeNoteShown(s_topFresh);
            } else if (top) {
                /* Fingerprint the composed top picture for the FPS
                 * stats: a present whose picture matches the previous
                 * present's is a re-present, not a new frame. */
                uint64_t hash = top_frame_hash(top, topInk);
                s_topFresh = PresentPicture_Changed(&s_lastPicture, false, hash);
            }
            /* Stereo right eye (perf round 3): the compose is kicked
             * BEFORE the left draw, not after it. The kick used to be
             * ordered last because the right pass regenerates the
             * compose module's shared side/wide outputs the left draw
             * reads; those outputs are snapshotted into present-owned
             * buffers below, and draw_top_eye reads the snapshots
             * while the override is active. The wide-bottom pointer
             * is likewise fetched before the kick: the worker's
             * compose resets the top flags and reuses the top scratch,
             * and the bottom draw must use this frame's result - its
             * pixels are compared/copied for the reuse cache at the
             * same point, while the left pass's outputs are still
             * the live ones. The right compose writes only the
             * right-eye buffers and its own wide-top output, neither
             * of which the left or bottom draws read once the
             * snapshots are taken. */
            const u16 *wideBottom = PbW2_WideBottom();
            bool wideBotSame = false;
            if (bottom && wideBottom && (options & DISPLAY_WIDE_FIELD) && !bottomFill) {
                wideBotSame = s_wideBotValid &&
                              !memcmp(wideBottom, s_wideBotPrev, sizeof s_wideBotPrev);
                if (!wideBotSame) {
                    memcpy(s_wideBotPrev, wideBottom, sizeof s_wideBotPrev);
                    s_wideBotValid = true;
                    s_wideBotFbs[0] = s_wideBotFbs[1] = NULL;
                }
            } else {
                /* Any present that does not draw the wide bottom
                 * breaks the reuse streak (see the cache's comment). */
                s_wideBotValid = false;
            }
            /* A stereo GPU-composed top carries both eyes: no right
             * compose (and no snapshot for it). */
            const u16 *gcTop = top ? PbW2_ComposeGcTop(NULL) : NULL;
            const u16 *gcRight = gcTop ? PbW2_ComposeGcTopRight() : NULL;
            bool cpuStereo = s_stereoOn && top && !gcRight;
            if (cpuStereo) {
                const u16 *snapSides = PbW2_TopSides();
                if (snapSides) {
                    memcpy(s_leftSides, snapSides, sizeof s_leftSides);
                    s_eyeSidesOverride = s_leftSides;
                } else {
                    s_eyeSidesOverride = NULL;
                }
                const u16 *snapWide = PbW2_WideTop();
                if (snapWide) {
                    memcpy(s_leftWide, snapWide, sizeof s_leftWide);
                    s_eyeWideOverride = s_leftWide;
                } else {
                    s_eyeWideOverride = NULL;
                }
                s_eyeOverrideActive = true;
            }
            u32 *rightInk = NULL;
            bool rightKicked = false;
            if (cpuStereo) {
                rightInk = !unitTop && sharpText && (options & (DISPLAY_TOP_FIT | DISPLAY_LCD_FIT | DISPLAY_WIDE_FIELD))
                               ? s_topInkRight : NULL;
                PbW2_ComposeSetEyeShift(eyeShift);
                rightKicked = ComposeJob_Kick(CJ_RIGHT, s_topRight, NULL, rightInk, NULL);
                if (!rightKicked)
                    PbW2_ComposeRightEye(s_topRight, rightInk);
            }
            if (gcTop) {
                draw_gc_top(gcTop, PbW2_ComposeGcTopBright());
                /* Sharp text over the GPU picture: the compose's ink
                 * pass left the ink and the DS picture in topInk / top
                 * (only for frames with glyph tiles; else no ink). */
                if (topInk) draw_native_text(GFX_TOP, top, GAME_WIDTH, topInk, true);
                /* A GPU bottom or right eye reads the same set:
                 * released after them. */
                if (!gcBottom && !gcRight) PbW2_ComposeReleaseGcTop();
            } else if (top) {
                /* Through the configured presentation chain (wide
                 * layout / native / wide sides / centre), for the
                 * flat draw and the stereo left eye alike: in stereo
                 * this eye pass's variants come from the snapshots
                 * above, so the draw is unaffected by the right
                 * compose now running on the worker. */
                draw_top_eye(top, options, topInk, s_stereoOn, unitTop);
            }
            s_eyeOverrideActive = false;
            uint64_t phLeftDraw = svcGetSystemTick();
            if (gcBottom) {
                draw_gc_bottom(gcBottom, gcBottomSeq, gcBottomBright);
                PbW2_GpuComposeNoteBottomShown();
                if (!gcRight) PbW2_ComposeReleaseGcTop();
            } else {
                if (bottom && wideBottom && (options & DISPLAY_WIDE_FIELD) && !bottomFill) {
                    Present_DrawBottomCached(NULL, 0, NULL);
                    u16 bStride, bWidth;
                    u16 *bfb = landscape_fb(GFX_BOTTOM, &bStride, &bWidth);
                    bool held = wideBotSame && bfb &&
                                (bfb == s_wideBotFbs[0] || bfb == s_wideBotFbs[1]);
                    if (!held) {
                        Present_BlitRGB565(GFX_BOTTOM, wideBottom, 320, GAME_HEIGHT);
                        if (bfb && bfb != s_wideBotFbs[0]) {
                            s_wideBotFbs[1] = s_wideBotFbs[0];
                            s_wideBotFbs[0] = bfb;
                        }
                    }
                } else {
                    Present_DrawBottomCached(bottom, bottomOptions, bottomInk);
                }
            }
            uint64_t phBottomDraw = svcGetSystemTick();
            uint64_t phRightJoin = phBottomDraw, phEnd = phBottomDraw;
            if (gcRight) {
                /* The right eye of the GPU pair: its own 3D layer under
                 * the same 2D frame, so the same ink stamps it. */
                s_drawSide = GFX_RIGHT;
                draw_gc_top(gcRight, PbW2_ComposeGcTopBright());
                if (topInk) draw_native_text(GFX_TOP, top, GAME_WIDTH, topInk, true);
                s_drawSide = GFX_LEFT;
                PbW2_ComposeReleaseGcTop();
                phEnd = svcGetSystemTick();
            } else if (s_stereoOn && top) {
                /* The bottom screen has no second eye and was already
                 * drawn from the left pass; draw the right eye the
                 * worker composed (or the inline compose above),
                 * through the same presentation chain — the accessors
                 * now describe the right pass's variants. */
                if (rightKicked) ComposeJob_Join();
                phRightJoin = svcGetSystemTick();
                if (!has_text_ink(rightInk)) rightInk = NULL;
                s_drawSide = GFX_RIGHT;
                draw_top_eye(s_topRight, options, rightInk, true, unitTop);
                s_drawSide = GFX_LEFT;
                phEnd = svcGetSystemTick();
            }
#ifdef PBW2_GPU_GEOMETRY
            gpp_end_present();
#endif
            if (s_stereoOn) PbW2_ComposeSetEyeShift(0);
            s_phCompose += phCompose - phStart;
            s_phLeftDraw += phLeftDraw - phCompose;
            s_phBottomDraw += phBottomDraw - phLeftDraw;
            s_phRightJoin += phRightJoin - phBottomDraw;
            s_phRightDraw += phEnd - phRightJoin;
            ++s_phSamples;
            if (s_stereoOn && top) ++s_phStereo;
            pbw2_game_notify_present();
        }
    }
#endif
    if (s_logged) {
        return;
    }
    s_logged = true;
    Log_Line("GX", "present flags top=%d bottom=%d",
             (flags & PBW2_SCREEN_TOP) != 0, (flags & PBW2_SCREEN_BOTTOM) != 0);
}

/* libctru names the GSP buffer width 240 and height 400 (top). On the card
 * that is a column-major landscape picture: landscape sx maps to column, sy to
 * row within the column flipped like consoleDrawChar (sx*stride+(stride-1-sy)). */
static u16 *landscape_fb(gfxScreen_t screen, u16 *stride, u16 *land_w) {
    u16 land_h = 0;
    u16 *fb = (u16 *)gfxGetFramebuffer(screen, screen == GFX_TOP ? s_drawSide : GFX_LEFT, stride, &land_h);
    if (!fb || *stride == 0 || land_h == 0) {
        return NULL;
    }
    *land_w = land_h;
    return fb;
}

static void clear_side_margins(u16 *fb, unsigned stride, unsigned width, unsigned left, unsigned right) {
    if (left) memset(fb, 0, (size_t)stride * left * sizeof(*fb));
    if (right < width) memset(fb + right * stride, 0, (size_t)stride * (width - right) * sizeof(*fb));
}

#if defined(PBW2_LINK_GAME)
bool Present_BottomFill(void) {
    return PbW2_ConfigGetBool("bottom_fill", true);
}

bool Present_TouchToGame(uint16_t px, uint16_t py, uint16_t *x, uint16_t *y) {
    uint32_t options = Settings_DisplayFlags();
    /* The 320x192 wide bottom image centres its 256x192 touch area
     * at native size. Ordinary gameplay follows the LCD fit setting. */
    if (Present_BottomFill()) options |= DISPLAY_LCD_FIT;
    else options &= ~DISPLAY_LCD_FIT;
    GameRect rect = game_rect(GFX_BOTTOM, 320, 240, options);
    if (px < rect.x || px >= rect.x + rect.width || py < rect.y || py >= rect.y + rect.height) return false;
    *x = (2 * (px - rect.x) + 1) * GAME_WIDTH / (2 * rect.width);
    *y = (2 * (py - rect.y) + 1) * GAME_HEIGHT / (2 * rect.height);
    return true;
}

static u16 mix565(u16 a, u16 b, unsigned weight) {
    if (!weight) return a;
    /* 5-bit fixed point for each packed color lane. */
    unsigned other = 32 - weight;
    u32 rb = ((a & 0xf81f) * other + (b & 0xf81f) * weight) >> 5;
    u32 g = ((a & 0x07e0) * other + (b & 0x07e0) * weight) >> 5;
    return (rb & 0xf81f) | (g & 0x07e0);
}

static unsigned sample_axis(unsigned pixel, unsigned output, unsigned input, bool sharp) {
    int fixed = ((2 * pixel + 1) * input * 16) / output - 16;
    /* Linear filtering of a virtual nearest-neighbor 2x image. Only the
     * middle half of each source-pixel interval blends into its neighbor. */
    if (sharp && fixed >= 0) {
        int fraction = (fixed & 31) * 2 - 16;
        if (fraction < 0) fraction = 0;
        if (fraction > 32) fraction = 32;
        fixed = (fixed & ~31) + fraction;
    }
    if (fixed < 0) return 0;
    if (fixed > (int)(input - 1) * 32) return (input - 1) * 32;
    return fixed;
}

static void draw_scaled(gfxScreen_t screen, const u16 *src, unsigned sourceWidth, uint32_t options, const u32 *ink) {
    u16 stride, width;
    u16 *fb = landscape_fb(screen, &stride, &width);
    if (!fb || stride != 240 || width < 320) return;

    GameRect rect = game_rect(screen, width, stride, options);
    if (sourceWidth == 320) rect = (GameRect){0, 0, width, stride};
    /* Scaled modes fill the LCD vertically. Only the side margins need clearing. */
    clear_side_margins(fb, stride, width, rect.x, rect.x + rect.width);
    const u16 *glyphColors = src;
    if (ink) {
        static u16 background[320 * GAME_HEIGHT];
        unsigned left = (sourceWidth - GAME_WIDTH) / 2;
        memcpy(background, src, sourceWidth * GAME_HEIGHT * sizeof(*src));
        for (unsigned y = 0; y < GAME_HEIGHT; ++y) {
            for (unsigned x = 0; x < GAME_WIDTH; ++x) {
                u32 pixel = ink[y * GAME_WIDTH + x];
                if (pixel & PBW2_TEXT_NATIVE) background[y * sourceWidth + left + x] = (u16)pixel;
            }
        }
        src = background;
    }
    bool sharp = (options & DISPLAY_SHARP_PIXELS) != 0;
    /* Both screens reuse the same sampling coordinates until their layout
     * or filter changes. Keep separate tables so switching screens is free. */
    static struct ScaleMap {
        unsigned width, height, sourceWidth;
        bool sharp;
        u16 sampleX[400], sampleY[240], nearestX[400];
        unsigned nearestRow[240];
    } maps[2];
    struct ScaleMap *map = &maps[screen == GFX_TOP];
    if (rect.width > 400 || rect.height > 240) return;
    if (map->width != rect.width || map->height != rect.height ||
        map->sourceWidth != sourceWidth || map->sharp != sharp) {
        map->width = rect.width;
        map->height = rect.height;
        map->sourceWidth = sourceWidth;
        map->sharp = sharp;
        for (unsigned y = 0; y < rect.height; ++y) {
            map->sampleY[y] = sample_axis(y, rect.height, GAME_HEIGHT, sharp);
            map->nearestRow[y] = ((2 * y + 1) * GAME_HEIGHT / (2 * rect.height)) * sourceWidth;
        }
        for (unsigned x = 0; x < rect.width; ++x) {
            map->sampleX[x] = sample_axis(x, rect.width, sourceWidth, sharp);
            map->nearestX[x] = (2 * x + 1) * sourceWidth / (2 * rect.width);
        }
    }
    if (sharp) {
        /* Tiled sharp scaler (grok/present-tiled-scaler): same pixels
         * as the per-column loop below, read row-wise per tile so the
         * source stays in L1 (present_sharp.h has the why). Setting
         * present_tiled (DEBUG tab, default on) keeps the old loop one
         * toggle away for an A/B on hardware: [PRES2] leftdraw= and
         * rightdraw= are the verdict. */
        bool tiled = PbW2_ConfigGetBool("present_tiled", true);
        static int s_loggedTiled = -1;
        if (s_loggedTiled != (int)tiled) {
            s_loggedTiled = (int)tiled;
            Log_Line("PRES", "sharp scaler: %s (setting present_tiled, DEBUG tab)", tiled ? "tiled" : "per-column");
        }
        if (tiled) {
            present_draw_sharp(fb, stride, rect.x, rect.y, rect.width, rect.height, src, map->nearestX,
                               map->nearestRow);
            if (ink) draw_native_text(screen, glyphColors, sourceWidth, ink, false);
            return;
        }
    }
    unsigned offset = (sourceWidth - GAME_WIDTH) / 2;
    for (unsigned x = 0; x < rect.width; ++x) {
        unsigned sx = map->sampleX[x];
        u16 *out = fb + (rect.x + x) * stride + stride - 1 - rect.y;
        unsigned xi = sx >> 5;
        unsigned xn = xi + (xi < sourceWidth - 1);
        bool canSampleInk = ink && xi >= offset && xn < offset + GAME_WIDTH;
        unsigned nearX = map->nearestX[x];
        for (unsigned y = 0; y < rect.height; ++y) {
            if (sharp) {
                /* sharp_pixels on: true nearest-neighbour sampling —
                 * the pixel-centre tables the ink path already uses,
                 * applied to every pixel. One quantisation step, the
                 * SoulSilver present's behaviour. The narrowed-blend
                 * sample_axis path below is now only the sharp-off
                 * path, unchanged. */
                out[-(int)y] = src[map->nearestRow[y] + nearX];
                continue;
            }
            unsigned sy = map->sampleY[y];
            unsigned yi = sy >> 5;
            unsigned yn = yi + (yi < GAME_HEIGHT - 1);
            if (canSampleInk &&
                (ink[yi * GAME_WIDTH + xi - offset] == PBW2_TEXT_INK || ink[yi * GAME_WIDTH + xn - offset] == PBW2_TEXT_INK ||
                 ink[yn * GAME_WIDTH + xi - offset] == PBW2_TEXT_INK || ink[yn * GAME_WIDTH + xn - offset] == PBW2_TEXT_INK)) {
                out[-(int)y] = src[map->nearestRow[y] + nearX];
                continue;
            }
            u16 a = mix565(src[yi * sourceWidth + xi], src[yi * sourceWidth + xn], sx & 31);
            u16 b = mix565(src[yn * sourceWidth + xi], src[yn * sourceWidth + xn], sx & 31);
            out[-(int)y] = mix565(a, b, sy & 31);
        }
    }
    if (ink) draw_native_text(screen, glyphColors, sourceWidth, ink, false);
}

static void draw_native_text(gfxScreen_t screen, const u16 *src, unsigned sourceWidth, const u32 *ink,
                             bool restoreLCD) {
    u16 stride, width;
    u16 *fb = landscape_fb(screen, &stride, &width);
    if (!fb || stride != 240 || width < 320) return;
    unsigned left = (width - 320) / 2;
    unsigned offset = (sourceWidth - GAME_WIDTH) / 2;
    if (restoreLCD) {
        /* Restore the background at each LCD sample copied from a glyph pixel. */
        for (unsigned y = 0; y < GAME_HEIGHT; ++y) {
            for (unsigned x = 0; x < GAME_WIDTH; ++x) {
                u32 pixel = ink[y * GAME_WIDTH + x];
                if (!(pixel & PBW2_TEXT_NATIVE)) continue;
                for (unsigned ny = (5 * y + 1) / 4; ny < (5 * y + 6) / 4; ++ny) {
                    for (unsigned nx = (5 * x + 1) / 4; nx < (5 * x + 6) / 4; ++nx)
                        fb[(left + nx) * stride + stride - 1 - ny] = (u16)pixel;
                }
            }
        }
    }
    for (unsigned y = 0; y < GAME_HEIGHT; ++y) {
        for (unsigned x = 0; x < GAME_WIDTH; ++x) {
            u32 pixel = ink[y * GAME_WIDTH + x];
            if (!(pixel & PBW2_TEXT_NATIVE)) continue;
            unsigned nx = PbW2_TextNativeCoordinate(x, (pixel >> 16) & 31);
            unsigned ny = PbW2_TextNativeCoordinate(y, (pixel >> 21) & 31);
            fb[(left + nx) * stride + stride - 1 - ny] = src[y * sourceWidth + offset + x];
        }
    }
}

void Present_DrawGameWithText(gfxScreen_t screen, const u16 *src, uint32_t options, const u32 *ink) {
    if (!(options & (DISPLAY_LCD_FIT | DISPLAY_TOP_FIT | DISPLAY_WIDE_FIELD)) ||
        (screen == GFX_BOTTOM && !(options & DISPLAY_LCD_FIT))) {
        Present_BlitRGB565(screen, src, GAME_WIDTH, GAME_HEIGHT);
        return;
    }
    draw_scaled(screen, src, GAME_WIDTH, options, ink);
}

void Present_DrawGame(gfxScreen_t screen, const u16 *src, uint32_t options) {
    Present_DrawGameWithText(screen, src, options, NULL);
}

/* Keep track of which of libctru's two LCD buffers contains the latest bottom image. */
static struct {
    u16 image[GAME_WIDTH * GAME_HEIGHT];
    u32 ink[GAME_WIDTH * GAME_HEIGHT];
    u16 *buffers[2];
    uint32_t options;
    bool hasInk, reused;
} s_bottomCache;

/* The GPU-composed bottom (setting gpu_compose_bottom): which of the
 * two bottom buffers already hold the picture of compositor output seq
 * (the present shows each game frame about twice). Any other bottom
 * draw or clear voids it (Present_DrawBottomCached). */
typedef struct {
    u16 *buffers[2];
    u32 seq;
    u16 bright;
    bool valid;
} GcBottomShown;
static GcBottomShown s_gcBottomShown;

/* As draw_gc_top: 240x320 RGB5A1 in the bottom framebuffer's own
 * layout, widened to RGB565 per word, then the sub engine's master
 * brightness with compose's function. The caller checked the
 * framebuffer is 240x320. */
static void draw_gc_bottom(const u16 *pic, u32 seq, u16 bright) {
    GcBottomShown keep = s_gcBottomShown;
    Present_DrawBottomCached(NULL, 0, NULL); /* the CPU bottom cache no longer describes the buffers */
    s_gcBottomShown = keep;
    u16 stride, width;
    u16 *fb = landscape_fb(GFX_BOTTOM, &stride, &width);
    if (!fb || stride != 240 || width != 320) {
        s_gcBottomShown.valid = false;
        return;
    }
    bool same = s_gcBottomShown.valid && s_gcBottomShown.seq == seq && s_gcBottomShown.bright == bright;
    if (same && (fb == s_gcBottomShown.buffers[0] || fb == s_gcBottomShown.buffers[1])) {
        /* Already in this buffer and flushed when it was written. */
        s_bottomCache.reused = true;
        return;
    }
    const u32 *in = (const u32 *)(const void *)pic;
    u32 *out = (u32 *)(void *)fb;
    for (unsigned i = 0; i < 240 * 320 / 2; ++i) {
        u32 w = in[i];
        out[i] = (w & 0xFFC0FFC0u) | ((w >> 1) & 0x001F001Fu);
    }
    PbW2_MasterBright565(fb, 240 * 320, bright);
    if (same) {
        s_gcBottomShown.buffers[1] = fb;
    } else {
        s_gcBottomShown.valid = true;
        s_gcBottomShown.seq = seq;
        s_gcBottomShown.bright = bright;
        s_gcBottomShown.buffers[0] = fb;
        s_gcBottomShown.buffers[1] = NULL;
    }
}

void Present_DrawBottomCached(const u16 *src, uint32_t options, const u32 *ink) {
    s_bottomCache.reused = false;
    s_gcBottomShown.valid = false;
    u16 stride, width;
    u16 *fb = src ? landscape_fb(GFX_BOTTOM, &stride, &width) : NULL;
    if (!fb || stride != 240 || width != 320) {
        s_bottomCache.buffers[0] = s_bottomCache.buffers[1] = NULL;
        if (src) Present_DrawGameWithText(GFX_BOTTOM, src, options, ink);
        return;
    }
    options &= DISPLAY_LCD_FIT | DISPLAY_SHARP_PIXELS;
    bool same = s_bottomCache.buffers[0] && options == s_bottomCache.options &&
                (ink != NULL) == s_bottomCache.hasInk &&
                memcmp(src, s_bottomCache.image, sizeof s_bottomCache.image) == 0 &&
                (!ink || memcmp(ink, s_bottomCache.ink, sizeof s_bottomCache.ink) == 0);
    if (same && (fb == s_bottomCache.buffers[0] || fb == s_bottomCache.buffers[1])) {
        s_bottomCache.reused = true;
        return;
    }
    if (same) {
        s_bottomCache.buffers[1] = fb;
    } else {
        memcpy(s_bottomCache.image, src, sizeof s_bottomCache.image);
        if (ink) memcpy(s_bottomCache.ink, ink, sizeof s_bottomCache.ink);
        s_bottomCache.hasInk = ink != NULL;
        s_bottomCache.options = options;
        s_bottomCache.buffers[0] = fb;
        s_bottomCache.buffers[1] = NULL;
    }
    Present_DrawGameWithText(GFX_BOTTOM, src, options, ink);
}

/* Present-rate window: fed once per main-loop present, closes about
 * every 500 ms so the FPS overlay refreshes ~2x/s, and emits the PERF
 * line about every 8th window in its long-standing format.
 *
 * The FPS figure counts DISTINCT presented frames: a present counts
 * only when GxShim_Present's fingerprint shows the composed top
 * picture changed since the previous present. The pre-Build-18 window
 * counted every host present in a 120-frame window, so when the game
 * produced ~20 new frames/s and the host loop re-presented each one
 * about twice, the counter (and the PERF line) read ~40 - the host
 * loop's present rate, not the rate of new frames reaching the
 * display. (It was never a both-screens sum: one loop iteration
 * commits both screens, and this was called once per iteration.)
 *
 * The frame-work figures (average / worst) deliberately cover ALL
 * presents in the window, re-presents included: they price the host's
 * per-present work, which is what presentation cost cutting moves. */
static PresentStats s_stats;
static bool s_statsValid;

void Present_NoteFrame(uint64_t start, uint64_t flushStart, uint64_t finish) {
    static PresentInterval interval;
    static uint64_t drawTicks, flushTicks, workTicks, worstTicks;
    static unsigned presents, windows;
    bool fresh = false;
    uint64_t work = finish - start;
    drawTicks += flushStart - start;
    flushTicks += finish - flushStart;
    workTicks += work;
    if (work > worstTicks) worstTicks = work;
#if defined(PBW2_LINK_GAME)
    /* The fingerprint only exists in the game build; the shell build
     * never calls this function. */
    if (s_topFresh) {
        s_topFresh = false;
        fresh = true;
    }
#endif
    presents++;
    PresentIntervalStats sample;
    if (!PresentInterval_Note(&interval, finish, fresh, SYSCLOCK_ARM11, &sample)) return;
    PresentStats next;
    next.fps = sample.fps;
    next.worstGapMs10 = sample.worstGapMs10;
    next.slow = sample.slow;
    next.avgFrameMs10 = (unsigned)(workTicks * 10000ull / ((uint64_t)presents * SYSCLOCK_ARM11));
    next.worstFrameMs10 = (unsigned)(worstTicks * 10000ull / (uint64_t)SYSCLOCK_ARM11);
    s_stats = next;
    s_statsValid = true;
    if ((++windows & 7) == 0) {
        unsigned drawUs = drawTicks * 1000000ull / ((uint64_t)presents * SYSCLOCK_ARM11);
        unsigned flushUs = flushTicks * 1000000ull / ((uint64_t)presents * SYSCLOCK_ARM11);
        Log_Line("PERF", "LCD %u fps, update and compose avg %u us, flush and swap avg %u us, "
                 "max gap %u.%u ms, gaps over 50 ms %u", next.fps, drawUs, flushUs,
                 next.worstGapMs10 / 10, next.worstGapMs10 % 10, next.slow);
#if defined(PBW2_LINK_GAME)
        /* Perf round 3: the present's own phase split, drained on
         * the PERF cadence. Averages are per present over every
         * present since the last drain (the segments accumulate in
         * GxShim_Present, which runs once per main-loop present). */
        if (s_phSamples) {
            Log_Line("PRES2", "present avg us: compose=%u leftdraw=%u bottom=%u rightjoin=%u rightdraw=%u (n=%u, stereo %u)",
                     (unsigned)(s_phCompose * 1000000ull / ((uint64_t)s_phSamples * SYSCLOCK_ARM11)),
                     (unsigned)(s_phLeftDraw * 1000000ull / ((uint64_t)s_phSamples * SYSCLOCK_ARM11)),
                     (unsigned)(s_phBottomDraw * 1000000ull / ((uint64_t)s_phSamples * SYSCLOCK_ARM11)),
                     (unsigned)(s_phRightJoin * 1000000ull / ((uint64_t)s_phSamples * SYSCLOCK_ARM11)),
                     (unsigned)(s_phRightDraw * 1000000ull / ((uint64_t)s_phSamples * SYSCLOCK_ARM11)),
                     s_phSamples, s_phStereo);
            s_phCompose = s_phLeftDraw = s_phBottomDraw = s_phRightJoin = s_phRightDraw = 0;
            s_phSamples = s_phStereo = 0;
        }
        /* compose= above, split: the main engine on this thread, then
         * the wait for (or inline run of) the sub engine; and the 2D
         * draw split's runs, by who drew the bottom band. */
        if (s_rowStats.samples) {
            Log_Line("PRES2", "compose split avg us: main=%u subwait=%u; 2D draw split runs=%u helper=%u inline=%u "
                              "(n=%u, setting compose_split, SYSTEM tab)",
                     (unsigned)(s_rowStats.mainTicks * 1000000ull / ((uint64_t)s_rowStats.samples * SYSCLOCK_ARM11)),
                     (unsigned)(s_rowStats.subWaitTicks * 1000000ull / ((uint64_t)s_rowStats.samples * SYSCLOCK_ARM11)),
                     s_rowStats.runs, s_rowStats.helper, s_rowStats.inline_, s_rowStats.samples);
            memset(&s_rowStats, 0, sizeof s_rowStats);
        }
#ifdef PBW2_GPU_GEOMETRY
        /* GPU present lane (setting gpu_present): how many presents
         * the lane showed, dropped as stale, or left to the CPU, how long
         * staging and the framebuffer copy took (they replace the
         * scaler inside leftdraw/rightdraw above), how many presents
         * old the shown picture was, and the game thread's emitted/
         * fenced set counts. Logged only while the setting is on. */
        if (s_gppSetting == 1) {
            unsigned emitted, fenced, idle;
            PbW2_GpPresentCounters(&emitted, &fenced, &idle);
            Log_Line("PRES2", "gpu present: shown=%u stale=%u cpu=%u nofill=%u stage avg us=%u copy avg us=%u "
                              "lag avg presents x10=%u sets emitted=%u fenced=%u idle-frames=%u (setting gpu_present, SYSTEM tab)",
                     s_gpp.shown, s_gpp.stale, s_gpp.cpu, s_gpp.nofill,
                     s_gpp.stageCount ? (unsigned)(s_gpp.stageTicks * 1000000ull / ((uint64_t)s_gpp.stageCount * SYSCLOCK_ARM11)) : 0,
                     s_gpp.copyCount ? (unsigned)(s_gpp.copyTicks * 1000000ull / ((uint64_t)s_gpp.copyCount * SYSCLOCK_ARM11)) : 0,
                     s_gpp.shown ? s_gpp.lagSum * 10 / s_gpp.shown : 0, emitted, fenced, idle);
            s_gpp.shown = s_gpp.stale = s_gpp.cpu = s_gpp.nofill = s_gpp.lagSum = 0;
            s_gpp.stageTicks = s_gpp.copyTicks = 0;
            s_gpp.stageCount = s_gpp.copyCount = 0;
        }
#endif
#endif
    }
    presents = 0;
    drawTicks = flushTicks = workTicks = worstTicks = 0;
}

bool Present_ReadStats(PresentStats *out) {
    if (!s_statsValid) return false;
    *out = s_stats;
    return true;
}

void Present_Flush(void) {
    if (s_stereoOn) {
        /* The retained-bottom shortcut below flushes only the
         * top-left buffer by hand; in stereo both eyes need the
         * full flush. */
        gfxFlushBuffers();
        return;
    }
    if (s_bottomCache.reused) {
        /* The game uses a single RGB565 image at the top. The retained bottom
         * buffer was already flushed when it was last written. */
        u16 stride, width;
        u16 *top = landscape_fb(GFX_TOP, &stride, &width);
        if (top && stride == 240 && width == 400 &&
            R_SUCCEEDED(GSPGPU_FlushDataCache(top, stride * width * sizeof(*top)))) return;
    }
    gfxFlushBuffers();
}

static void clear_screen(gfxScreen_t screen) {
    u16 stride;
    u16 width;
    u16 *fb = landscape_fb(screen, &stride, &width);
    if (fb != NULL) {
        memset(fb, 0, (size_t)stride * width * sizeof(*fb));
    }
    if (screen == GFX_TOP && s_stereoOn) {
        s_drawSide = GFX_RIGHT;
        fb = landscape_fb(screen, &stride, &width);
        if (fb != NULL) {
            memset(fb, 0, (size_t)stride * width * sizeof(*fb));
        }
        s_drawSide = GFX_LEFT;
    }
}

void Present_Clear(uint32_t flags) {
    if (flags & PBW2_SCREEN_BOTTOM) {
        /* The clear rewrites the bottom framebuffer directly: any
         * wide-bottom reuse record for it is void. */
        s_wideBotValid = false;
    }
    if (flags & PBW2_SCREEN_TOP) {
        clear_screen(GFX_TOP);
    }
    if (flags & PBW2_SCREEN_BOTTOM) {
        Present_DrawBottomCached(NULL, 0, NULL);
        clear_screen(GFX_BOTTOM);
    }
}
#endif

void Present_BlitRGB565(gfxScreen_t screen, const uint16_t *pic, int pic_w, int pic_h) {
    u16 stride = 0;
    u16 land_w = 0;
    u16 *fb;
    int ox;
    int oy;
    int y;
    int x;

    if (!pic || pic_w <= 0 || pic_h <= 0) {
        return;
    }
    fb = landscape_fb(screen, &stride, &land_w);
    if (!fb) {
        return;
    }
    /* Landscape height is 240; landscape width is 400 (top) or 320 (bottom). */
    if (stride != GSP_SCREEN_WIDTH || pic_w > land_w || pic_h > stride) {
        return;
    }
    ox = ((int)land_w - pic_w) / 2;
    oy = ((int)stride - pic_h) / 2;
    clear_side_margins(fb, stride, land_w, ox, ox + pic_w);
    unsigned bottom = stride - oy - pic_h;

    for (x = 0; x < pic_w; ++x) {
        u16 *column = fb + (ox + x) * stride;
        if (bottom) memset(column, 0, bottom * sizeof(*column));
        if (oy) memset(column + stride - oy, 0, oy * sizeof(*column));
    }
    /* Work on a short band so neighbouring columns reuse the same source
     * cache lines during the row-major to column-major transpose. */
    for (int row = 0; row < pic_h; row += 16) {
        int end = row + 16 < pic_h ? row + 16 : pic_h;
        for (x = 0; x < pic_w; ++x) {
            u16 *out = fb + (ox + x) * stride + stride - 1 - oy;
            for (y = row; y < end; ++y) out[-y] = pic[y * pic_w + x];
        }
    }
}

void Present_DrawTitle(uint32_t flags, const uint16_t *top, const uint16_t *bottom) {
    if ((flags & PBW2_SCREEN_TOP) != 0 && top != NULL) {
        Present_BlitRGB565(GFX_TOP, top, 256, 192);
    }
    if ((flags & PBW2_SCREEN_BOTTOM) != 0 && bottom != NULL) {
        Present_BlitRGB565(GFX_BOTTOM, bottom, 256, 192);
    }
}
