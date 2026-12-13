#include "types.h"
#include "gfl/g3d.h"
#include "gfl/net.h"
#include "gfl/net_system.h"
#include "gfl/overlay.h"
#include "gfl/proc.h"
#include "gfl/sound.h"
#include "gfl/std.h"
#include "nitro/gx.h"
#include "nitro/hw.h"
#include "nitro/mi.h"
#include "nitro/os.h"
#include "pml/poke_party.h"
#include "pml/species_names.h"
#include "save/config.h"
#include "save/high_link.h"
#include "save/join_avenue.h"
#include "system/boot_proc.h"
#include "system/brightness.h"
#include "system/game_beacon.h"
#include "system/gfl_use.h"
#include "system/machine_use.h"
#include "system/main.h"

#ifdef PBW2_N3DS
#include "btl_prof.h"
#include "fs_prefetch.h"
#include "g3_intercept.h"
#include "g3_raster.h"
#include "host.h"
#include "log.h"
#include "upd_prof.h"
#include "vram_host_api.h"
#include <string.h>
#endif
#include "system/printsys.h"
#include "system/savedata/save_control.h"
#include "system/savedata/trainer_data_savedata.h"
#include "system/text_speed.h"
#include "system/wih_dwc.h"
#include "system/wipe.h"

// The game's main file: the main loop, the game's setup and its per-frame updates. The file name is a guess, as the
// ROM does not embed it. Names from swan (https://github.com/ds-pokemon-hacking/swan, GPL-3.0), except those of the
// statics

static BOOL IsMainMemoryPriorityFree(void);
static void GFLAppIRQHBlank(void);
static void GFLAppIRQVBlank(void);
static void GameUpdateVBlank(void);
static void GameInit(void);
static void GameUpdate(void);
static void setMonoSnd(const Config *config);

// Not static: it is the first object of .bss, and the boot code's parameter block (0x02004fb8), which is not
// decompiled, points at the start of .bss through this symbol
BOOL g_MainMemoryPriorityBlocked;

#ifdef PBW2_N3DS
/* Update split (upd_prof.h): the zones' ticks for the frame in
 * progress, rolled up and cleared by LogFramePhases. */
uint64_t PbW2_UpdProf[UPD_COUNT];

/* One update split as a tree, in two log lines (the log caps a line
 * at 512 bytes): the update's top level and the field's routines.
 * Times are tenths of a millisecond so a 0.3 ms zone and a 45 ms one
 * read on the same line. Zones that nest print inside their parent;
 * "rest" is the parent's time that no child zone covers. */
static void LogUpdateSplit(const char *tag, const char *label, const u64 *z, u64 updateUsec, unsigned frames,
                           u32 readCalls, u32 readBytes, u32 readUsec) {
#define T(ticks) (unsigned)((ticks) / frames / 26811ull) / 10, (unsigned)((ticks) / frames / 26811ull) % 10
#define REST(parent, children) T((parent) > (children) ? (parent) - (children) : 0)
    /* update= comes in microseconds (OS ticks); the zones in system ticks (~268 per us) */
    u64 update = updateUsec * 268111856ull / 1000000ull;
    u64 top = z[UPD_INPUT] + z[UPD_PROCS] + z[UPD_RTC] + z[UPD_GAME];
    u64 gsys = z[UPD_EVENTS] + z[UPD_SUBPROC] + z[UPD_GSTAIL];
    u64 run = z[UPD_R_ZONE] + z[UPD_R_CTRL] + z[UPD_R_MISC] + z[UPD_R_ACTOR] + z[UPD_R_PORT] + z[UPD_R_EFF] +
              z[UPD_R_TASK] + z[UPD_R_G3D] + z[UPD_R_MAP] + z[UPD_R_DRAW];
    u64 alt = z[UPD_A_LOAD] + z[UPD_A_MISC] + z[UPD_A_DRAW];
    Log_Line(tag,
             "%s: update %u.%u = input %u.%u, procs %u.%u [events %u.%u, subproc %u.%u (field %u.%u, other procs "
             "%u.%u), gsys tail %u.%u, rest %u.%u], rtc %u.%u, game %u.%u (sound %u.%u), outside %u.%u; FS reads %u "
             "(%u KiB, %u.%u ms)",
             label, T(update), T(z[UPD_INPUT]), T(z[UPD_PROCS]), T(z[UPD_EVENTS]), T(z[UPD_SUBPROC]), T(z[UPD_FIELD]),
             REST(z[UPD_SUBPROC], z[UPD_FIELD]), T(z[UPD_GSTAIL]), REST(z[UPD_PROCS], gsys), T(z[UPD_RTC]),
             T(z[UPD_GAME]), T(z[UPD_SOUND]), REST(update, top), readCalls / frames, readBytes / frames / 1024,
             readUsec / frames / 1000, readUsec / frames / 100 % 10);
    Log_Line(tag,
             "%s field: run %u.%u (zone %u.%u, ctrl %u.%u, misc %u.%u, actors %u.%u, port %u.%u, effects %u.%u, "
             "tasks %u.%u, g3d %u.%u, map %u.%u, draw %u.%u, rest %u.%u), alt %u.%u (loader %u.%u, misc %u.%u, "
             "draw %u.%u [map %u.%u, objects %u.%u, actors %u.%u, rest %u.%u], rest %u.%u), other routines %u.%u",
             label, T(z[UPD_RUN]), T(z[UPD_R_ZONE]), T(z[UPD_R_CTRL]), T(z[UPD_R_MISC]), T(z[UPD_R_ACTOR]),
             T(z[UPD_R_PORT]), T(z[UPD_R_EFF]), T(z[UPD_R_TASK]), T(z[UPD_R_G3D]), T(z[UPD_R_MAP]), T(z[UPD_R_DRAW]),
             REST(z[UPD_RUN], run), T(z[UPD_ALT]), T(z[UPD_A_LOAD]), T(z[UPD_A_MISC]), T(z[UPD_A_DRAW]),
             T(z[UPD_D_MAP]), T(z[UPD_D_OBJ]), T(z[UPD_D_ACTOR]), T(z[UPD_D_REST]), REST(z[UPD_ALT], alt),
             REST(z[UPD_FIELD], z[UPD_RUN] + z[UPD_ALT]));
#undef REST
#undef T
}

static void LogFramePhases(u64 start, u64 updateEnd, u64 swapEnd, u64 waitEnd, u64 transferEnd, u64 finish) {
    static struct {
        u64 start;
        u64 update;
        u64 submit;
        u64 wait;
        u64 transfers;
        u64 render;
        unsigned samples;
        /* Autopsy (Build 30): the window's worst single frame and
         * its per-phase split, snapshotted when it happened. The
         * PERF2 averages below hide exactly this frame. */
        u64 worstTotal;
        u64 worst[5];
        /* Perf round 3: the worst frame's own fill count/time,
         * snapshotted with its phase split. The window totals in
         * the SPIKE line could not attribute card stall to the
         * spike frame itself; these can. */
        u32 worstFillCount;
        u32 worstFillUsec;
        PbW2_FsFillInfo worstFrameSlowestFill;
        /* The worst frame's update split (field stutter): time
         * waiting for the 3D worker, time in the LZ decoder, bytes
         * loaded into VRAM and 3D commands issued. */
        u64 worstWait, worstUncompress;
        u32 worstVram, worstCmds;
        /* The update split (upd_prof.h): window sums and the worst
         * frame's own zones, with its FS reads (cache hits too). */
        u64 updWin[UPD_COUNT], updWorst[UPD_COUNT];
        u32 readCalls, readBytes, readUsec;
        u32 worstReadCalls, worstReadBytes, worstReadUsec;
        /* Main-loop iterations by how many VBlanks each took (field
         * stutter, setting core_layout): one is on time, two is one
         * VBlank late (a 30 fps field tick shown for 50 ms), three or
         * more is a hitch the eye sees. */
        u32 vblanks[3];
        /* Map drawing (claude/map-draw): main-loop iterations that drew
         * the field map, and the longest one's map draw time. */
        u32 mapDraws;
        u64 mapWorst;
    } profile;
    /* Counter values at the end of the previous frame. */
    static u64 lastWait, lastUncompress;
    static u32 lastVram, lastCmds;
    u64 frameWait = PbW2_G3DeferWaitTicks() - lastWait;
    u64 frameUncompress = PbW2_UncompressTicks - lastUncompress;
    u32 frameVram = PbW2_VramLoadBytes() - lastVram;
    u32 frameCmds = PbW2_G3Prof.fifoCmds + PbW2_G3Prof.directCmds - lastCmds;
    lastWait += frameWait;
    lastUncompress += frameUncompress;
    lastVram += frameVram;
    lastCmds += frameCmds;
    /* Drain this thread's fills so the totals describe the frame
     * that just ended. */
    uint32_t frameFillCount = 0, frameFillUsec = 0;
    PbW2_FsTakeFrameFillStats(&frameFillCount, &frameFillUsec);
    uint32_t frameReadCalls = 0, frameReadBytes = 0, frameReadUsec = 0;
    PbW2_FsTakeFrameReadStats(&frameReadCalls, &frameReadBytes, &frameReadUsec);
    profile.readCalls += frameReadCalls;
    profile.readBytes += frameReadBytes;
    profile.readUsec += frameReadUsec;
    for (unsigned i = 0; i < UPD_COUNT; ++i)
        profile.updWin[i] += PbW2_UpdProf[i];
    if (PbW2_UpdProf[UPD_D_MAP]) {
        ++profile.mapDraws;
        if (PbW2_UpdProf[UPD_D_MAP] > profile.mapWorst)
            profile.mapWorst = PbW2_UpdProf[UPD_D_MAP];
    }
    static PbW2_G3ProfCounters gxSnap;
    if (!profile.samples) {
        profile.start = start;
        gxSnap = PbW2_G3Prof;
    }
    profile.update += updateEnd - start;
    profile.submit += swapEnd - updateEnd;
    profile.wait += waitEnd - swapEnd;
    profile.transfers += transferEnd - waitEnd;
    profile.render += finish - transferEnd;
    ++profile.samples;
    {
        u64 phases[5] = { updateEnd - start, swapEnd - updateEnd, waitEnd - swapEnd, transferEnd - waitEnd,
                          finish - transferEnd };
        u64 total = finish - start;
        {
            /* One 3DS VBlank is 16.715 ms (59.83 Hz). */
            u64 period = OS_MilliSecondsToTicks(16715) / 1000;
            u64 vblanks = (total + period / 2) / period;
            profile.vblanks[vblanks <= 1 ? 0 : vblanks == 2 ? 1 : 2]++;
        }
        if (total > profile.worstTotal) {
            profile.worstTotal = total;
            for (unsigned i = 0; i < 5; ++i)
                profile.worst[i] = phases[i];
            profile.worstFillCount = frameFillCount;
            profile.worstFillUsec = frameFillUsec;
            PbW2_FsTakeFrameSlowestFill(&profile.worstFrameSlowestFill);
            profile.worstWait = frameWait;
            profile.worstUncompress = frameUncompress;
            profile.worstVram = frameVram;
            profile.worstCmds = frameCmds;
            memcpy(profile.updWorst, PbW2_UpdProf, sizeof profile.updWorst);
            profile.worstReadCalls = frameReadCalls;
            profile.worstReadBytes = frameReadBytes;
            profile.worstReadUsec = frameReadUsec;
        } else {
            PbW2_FsTakeFrameSlowestFill(NULL);
        }
    }
    memset(PbW2_UpdProf, 0, sizeof PbW2_UpdProf);
    if (finish - profile.start >= OS_MilliSecondsToTicks(4000)) {
        /* Fill accounting for the same window (find #5's instrument):
         * how many content-cache fills hit the card and what their
         * fseek+fread time totalled, so a PERF2 window can split
         * SD stall from game CPU inside update=. */
        uint32_t fillCount = 0, fillUsec = 0;
        PbW2_FsTakeFillStats(&fillCount, &fillUsec);
        Log_Line(
            "PERF2",
            "main-loop %u samples avg us: update=%u submit=%u wait+irq=%u transfers=%u render=%u fills=%u fillms=%u",
            profile.samples, (unsigned)(OS_TicksToMicroSeconds(profile.update) / profile.samples),
            (unsigned)(OS_TicksToMicroSeconds(profile.submit) / profile.samples),
            (unsigned)(OS_TicksToMicroSeconds(profile.wait) / profile.samples),
            (unsigned)(OS_TicksToMicroSeconds(profile.transfers) / profile.samples),
            (unsigned)(OS_TicksToMicroSeconds(profile.render) / profile.samples), fillCount, fillUsec / 1000);
        /* Update split, window average per frame (upd_prof.h). */
        LogUpdateSplit("PERF2", "update split avg ms", profile.updWin, OS_TicksToMicroSeconds(profile.update),
                       profile.samples, profile.readCalls, profile.readBytes, profile.readUsec);
        /* GX share of the same window (grok/field-perf): the time
         * inside the 3D FIFO decoder (part of update=) and the
         * geometry it produced, per main-loop frame. The field had no
         * split of update= at all. Counter reads only. */
        {
            const PbW2_G3ProfCounters *now = &PbW2_G3Prof;
            unsigned n = profile.samples;
            Log_Line("PERF2", "gx per frame: fifo us=%u sends=%u words=%u vtx=%u tris in=%u gpu=%u cpu=%u",
                     (unsigned)((now->fifoTicks - gxSnap.fifoTicks) / 268ull / n), /* ARM11 ticks, ~268/us */
                     (now->fifoCalls - gxSnap.fifoCalls) / n, (now->fifoWords - gxSnap.fifoWords) / n,
                     (now->vertices - gxSnap.vertices) / n, (now->trisIn - gxSnap.trisIn) / n,
                     (now->trisGpu - gxSnap.trisGpu) / n, (now->trisCpu - gxSnap.trisCpu) / n);
            /* Sampled split of the fifo time above (grok/mega-perf-2,
             * btl_prof.h): estimates, 1 call in 64 timed, verbose log
             * only. tex is part of tri; direct (non-FIFO) commands are
             * included too. */
            Log_Line("PERF2",
                     "gx split est us/frame: vtx=%u lit=%u mtx=%u tri=%u (tex+material=%u) lit normals=%u mtx cmds=%u "
                     "bias=%u ticks",
                     (unsigned)((now->estVtxTicks - gxSnap.estVtxTicks) / 268ull / n),
                     (unsigned)((now->estLitTicks - gxSnap.estLitTicks) / 268ull / n),
                     (unsigned)((now->estMtxTicks - gxSnap.estMtxTicks) / 268ull / n),
                     (unsigned)((now->estTriTicks - gxSnap.estTriTicks) / 268ull / n),
                     (unsigned)((now->estTexTicks - gxSnap.estTexTicks) / 268ull / n),
                     (now->litNormals - gxSnap.litNormals) / n, (now->matrixCmds - gxSnap.matrixCmds) / n,
                     (unsigned)PbW2_GxSampleBias);
            /* GX fast-path use (grok/mega-perf-3, setting gx_fast): how
             * much of the work above each output-identical shortcut took. */
            Log_Line("PERF2",
                     "gx fast per frame: packets=%u of sends=%u clip reuse=%u lit memo=%u/%u material memo=%u/%u "
                     "vtx memo=%u/%u",
                     (now->fastPackets - gxSnap.fastPackets) / n, (now->fifoCalls - gxSnap.fifoCalls) / n,
                     (now->fastClipHits - gxSnap.fastClipHits) / n, (now->fastLitHits - gxSnap.fastLitHits) / n,
                     (now->litNormals - gxSnap.litNormals) / n, (now->fastMatHits - gxSnap.fastMatHits) / n,
                     (now->trisGpu - gxSnap.trisGpu) / n, (now->fastVtxHits - gxSnap.fastVtxHits) / n,
                     (now->vertices - gxSnap.vertices) / n);
            /* Command-level split of the FIFO time (grok/mega-perf-4):
             * what is left after the three classes is the decoder and
             * dispatch, and screen reuse counts triangle vertices served
             * by the strip cache (gx_fast). */
            Log_Line("PERF2",
                     "gx cmd est us/frame: mtx=%u vtx=%u other=%u (fifo minus these = decode+dispatch) screen "
                     "vertex reuse=%u (tris in=%u)",
                     (unsigned)((now->estCmdMtxTicks - gxSnap.estCmdMtxTicks) / 268ull / n),
                     (unsigned)((now->estCmdVtxTicks - gxSnap.estCmdVtxTicks) / 268ull / n),
                     (unsigned)((now->estCmdOtherTicks - gxSnap.estCmdOtherTicks) / 268ull / n),
                     (now->fastScreenHits - gxSnap.fastScreenHits) / n, (now->trisIn - gxSnap.trisIn) / n);
            /* Map drawing cost (claude/map-draw), for comparing the 3D
             * queue fast path off and on: the field map's draw time per
             * frame that drew it (average and worst, in tenths of a ms),
             * the 3D commands per such frame, and the game thread's
             * time per 3D command in the FIFO decoder. */
            if (profile.mapDraws) {
                u32 draws = profile.mapDraws;
                u64 avg = profile.updWin[UPD_D_MAP] / draws / 26811ull; /* system ticks to 0.1 ms */
                u64 worst = profile.mapWorst / 26811ull;
                u32 cmds = (now->fifoCmds - gxSnap.fifoCmds) + (now->directCmds - gxSnap.directCmds);
                u32 fifoCmds = now->fifoCmds - gxSnap.fifoCmds;
                u64 fifoTicks = now->fifoTicks - gxSnap.fifoTicks;
                Log_Line("PERF",
                         "map draw 4 s: %u draws, avg %u.%u ms, worst %u.%u ms; 3D commands %u per draw, %u ns each "
                         "on the game thread (3D queue fast path %s)",
                         (unsigned)draws, (unsigned)(avg / 10), (unsigned)(avg % 10), (unsigned)(worst / 10),
                         (unsigned)(worst % 10), (unsigned)(cmds / draws),
                         fifoCmds ? (unsigned)(fifoTicks * 1000ull / 268ull / fifoCmds) : 0u,
                         PbW2_G3QueueFast() ? "on" : "off");
            }
        }
        /* Main-loop ticks by VBlanks taken, in the quiet log too (tag
         * PERF): the number to compare between core_layout CLASSIC
         * and GAME CORE 2. */
        Log_Line("PERF",
                 "game ticks 4 s: %u on time, %u one VBlank late, %u two or more late; longest %u ms (game thread "
                 "core %d)",
                 (unsigned)profile.vblanks[0], (unsigned)profile.vblanks[1], (unsigned)profile.vblanks[2],
                 (unsigned)(OS_TicksToMicroSeconds(profile.worstTotal) / 1000), GameThread_Core());
        profile.vblanks[0] = profile.vblanks[1] = profile.vblanks[2] = 0;
        /* Report frames that exceed the two-VBlank field cadence by
         * at least one edge. The fill details belong to that frame. */
        {
            if (profile.worstTotal >= OS_MilliSecondsToTicks(50)) {
                static const char *const stageNames[5] = { "update", "submit", "wait+irq", "transfers", "render" };
                unsigned dom = 0;
                for (unsigned i = 1; i < 5; ++i) {
                    if (profile.worst[i] > profile.worst[dom])
                        dom = i;
                }
                Log_Line("SPIKE",
                         "worst frame split: 3D worker waits %u ms, LZ decode %u ms, VRAM loads %u KiB, 3D commands %u",
                         (unsigned)(profile.worstWait / 268111ull), /* ARM11 system ticks */
                         (unsigned)(profile.worstUncompress / 268111ull), (unsigned)(profile.worstVram / 1024),
                         (unsigned)profile.worstCmds);
                LogUpdateSplit("SPIKE", "worst frame update split ms", profile.updWorst,
                               OS_TicksToMicroSeconds(profile.worst[0]), 1, profile.worstReadCalls,
                               profile.worstReadBytes, profile.worstReadUsec);
                Log_Line("SPIKE",
                         "worst frame %u ms, dominant %s (%u ms); frame fills=%u fillms=%u; window fills=%u fillms=%u",
                         (unsigned)(OS_TicksToMicroSeconds(profile.worstTotal) / 1000), stageNames[dom],
                         (unsigned)(OS_TicksToMicroSeconds(profile.worst[dom]) / 1000), profile.worstFillCount,
                         profile.worstFillUsec / 1000, fillCount, fillUsec / 1000);
                const PbW2_FsFillInfo *slowest = &profile.worstFrameSlowestFill;
                if (slowest->usec) {
                    Log_Line("SPIKE", "slowest fill in this frame: %s block %u, %u bytes (%u us)", slowest->path,
                             (unsigned)slowest->block, (unsigned)slowest->bytes, (unsigned)slowest->usec);
                }
            }
            profile.worstTotal = 0;
            profile.worstFillCount = 0;
            profile.worstFillUsec = 0;
        }
        profile.update = profile.submit = profile.wait = profile.transfers = profile.render = 0;
        profile.samples = 0;
        memset(profile.updWin, 0, sizeof profile.updWin);
        profile.readCalls = profile.readBytes = profile.readUsec = 0;
        profile.mapDraws = 0;
        profile.mapWorst = 0;
    }
}
#endif

void main(void) {
    SystemInit();
    GFLAppInit();
    OS_SetIrqFunction(OS_IE_H_BLANK, GFLAppIRQHBlank);
    OS_SetIrqFunction(OS_IE_V_BLANK, GFLAppIRQVBlank);
    OS_EnableIrqMask(OS_IE_V_BLANK | OS_IE_H_BLANK);
    (void)OS_EnableIrq();
    GX_HBlankIntr(TRUE);
    GX_VBlankIntr(TRUE);
    OS_EnableInterrupts();
    GameInit();

    while (TRUE) {
        BOOL priority;
#ifdef PBW2_N3DS
        u64 phaseStart = OS_GetTick();
        /* Exit-path breadcrumb (round 2): stamp each frame phase so
         * a shutdown whose park times out can name where this thread
         * was last seen. One atomic store per phase; the PERF2
         * instrumentation below already pays more per frame. */
        Pbw2_HostGamePhaseSet(PBW2_PHASE_UPDATE);
#endif

        Machine_ProcessExitRequest();
        GFLAppUpdate();
#ifdef PBW2_N3DS
        PBW2_UPD_BEGIN(UPD_GAME);
#endif
        GameUpdate();
        GflUse_NoOpFrameHook();
#ifdef PBW2_N3DS
        PBW2_UPD_END(UPD_GAME);
        u64 updateEnd = OS_GetTick();
        Pbw2_HostGamePhaseSet(PBW2_PHASE_SUBMIT);
        PbW2_G3RasterDeferSwap(true);
#endif
        GFL_G3DSysCheckSwapBuffers();
#ifdef PBW2_N3DS
        u64 swapEnd = OS_GetTick();
#endif

        // The ARM9 has the main memory first while it waits for the VBlank, and the sound thread waits with it
        priority = IsMainMemoryPriorityFree();
        if (priority) {
            MI_SetMainMemoryPriority(MI_PROCESSOR_ARM9);
        }
        if (!OS_IsThreadTerminated(&g_GFLSndThread)) {
            OS_SleepThreadDirect(&g_GFLSndThread, NULL);
        }
#ifdef PBW2_N3DS
        Pbw2_FramePaceDeferDone();
#endif
        OS_WaitIrq(TRUE, OS_IE_V_BLANK);
#ifdef PBW2_N3DS
        u64 waitEnd = OS_GetTick();
#endif
        GameUpdateVBlank();
#ifdef PBW2_N3DS
        u64 transferEnd = OS_GetTick();
        Pbw2_HostGamePhaseSet(PBW2_PHASE_RENDER);
        PbW2_G3RasterDeferSwap(false);
        LogFramePhases(phaseStart, updateEnd, swapEnd, waitEnd, transferEnd, OS_GetTick());
        Pbw2_FramePaceFrameDone();
#endif
        if (!OS_IsThreadTerminated(&g_GFLSndThread)) {
            OS_WakeupThreadDirect(&g_GFLSndThread);
        }
        if (priority) {
            MI_SetMainMemoryPriority(MI_PROCESSOR_ARM7);
        }
    }
}

void SetMainMemoryPriorityBlocked(BOOL blocked) {
    g_MainMemoryPriorityBlocked = blocked;
}

// FALSE while the network, a sound stream or SetMainMemoryPriorityBlocked needs the ARM7 to keep its priority
static BOOL IsMainMemoryPriorityFree(void) {
    if (NetSystem_CountConnected() > 1) {
        return FALSE;
    }
    if (GFL_NetIsInfrared()) {
        return FALSE;
    }
    if (GFL_NetIsWifi()) {
        return FALSE;
    }
    if (GFL_SndStreamCheckInit()) {
        return FALSE;
    }
    if (g_MainMemoryPriorityBlocked == FALSE) {
        return TRUE;
    }
    return FALSE;
}

static void GFLAppIRQHBlank(void) {
    GFL_HBlankTCBUpdate();
}

static void GFLAppIRQVBlank(void) {
    GFL_VBlankExecCallback();
    OS_SetIrqCheckFlag(OS_IE_V_BLANK);
    MI_WaitDma(3);
}

static void GameUpdateVBlank(void) {
    SystemUpdateVBlank();
    GFL_VBlankUpdate();
}

static void GameInit(void) {
#ifdef PBW2_N3DS
    Log_Line("game", "GameInit enter");
#endif
    GFL_OvlLoad(OVERLAY_ID(12));
    GFL_OvlLoad(OVERLAY_ID(27));
    GFL_TextRndInit(0);
    g_MainMemoryPriorityBlocked = FALSE;
    GFL_NetBoot(1, 0, 1, 12);
    setupDownloadPlayConfig(12);
    downloadPlayConfigForWifi();
    GCTX_ProcMgrQueueProc(OVERLAY_NONE, &EVENT_TITLE_FUNCS, NULL);

    SaveControl_Create(7);
    Config_ApplyMsgLanguage(&getTrainerDataBlkAddress(SaveControl_GetInstance())->config);
    saveMainSaveAreaAddress(SaveControl_GetInstance());
    setImportantJABlockAddresses(SaveControl_GetInstance());

    GFL_NetHeapInit();
    GFL_NetErrInit(8);
    GFL_DebugSetAssertFailCallback(AssertFailErrorDisp);
    PML_SpeciesNamesResidentInit(0);
    PML_PersonalInit(0);
    GFL_SndInit();
    PokeVoice_Init(1, getResIDFunc, getWaveInfoFunc);
    setMonoSnd(&getTrainerDataBlkAddress(SaveControl_GetInstance())->config);
#ifdef PBW2_N3DS
    Log_Line("game", "GameInit setMonoSnd done");
#endif
    initKeyBlk();
#ifdef PBW2_N3DS
    Log_Line("game", "GameInit initKeyBlk done");
#endif
    GameBeaconSys_Create(1);
#ifdef PBW2_N3DS
    Log_Line("game", "GameInit GameBeaconSys_Create done");
#endif
    PassPower_Init();
#ifdef PBW2_N3DS
    Log_Line("game", "GameInit return");
#endif
}

static void GameUpdate(void) {
    BrightnessController_Update();
    GFL_WipeMain();
    GFL_NetErrUpdate();
#ifdef PBW2_N3DS
    PBW2_UPD_BEGIN(UPD_SOUND);
#endif
    GFL_SndUpdate();
    PokeVoice_Update();
#ifdef PBW2_N3DS
    PBW2_UPD_END(UPD_SOUND);
#endif
    GameBeaconSys_Update();
    PassPower_Update();
}

// Sets the sound's output from the options
static void setMonoSnd(const Config *config) {
    if (getSoundFlags(config) == 0) {
        GFL_SndSetStereo(TRUE);
    } else {
        GFL_SndSetStereo(FALSE);
    }
}
