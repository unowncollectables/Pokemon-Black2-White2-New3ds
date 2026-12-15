#include "speedcheck.h"

#include <3ds.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "config.h"
#include "log.h"
#include "workers.h"

typedef struct SpeedJob {
    int kind;                /* 0 integer, 1 64-bit multiply, 2 double divide */
    u64 ticks;
    volatile u32 sink;
    volatile double start;   /* 1.0, read at run time so the compiler can't fold the loop */
} SpeedJob;

static void SpeedJobMain(void *arg) {
    SpeedJob *job = (SpeedJob *)arg;
    u64 t0 = svcGetSystemTick();
    u32 i;
    if (job->kind == 0) {
        u32 x = 12345;
        for (i = 0; i < 4000000u; i++) { x = x * 1103515245u + 12345u; x ^= x >> 7; }
        job->sink = x;
    } else if (job->kind == 1) {
        s64 acc = 1; s32 a = 4096, b = -3000;
        for (i = 0; i < 2000000u; i++) { acc += (s64)a * b; a = (s32)(acc >> 12) | 1; b += 7; }
        job->sink = (u32)acc;
    } else {
        double d = job->start;
        for (i = 0; i < 300000u; i++) d = (d + 1.5) / (d * 0.5 + 2.0);
        job->sink = (u32)(d * 1000.0);
    }
    job->ticks = svcGetSystemTick() - t0;
    threadExit(0);
}

/* Steal probe: spin reading the tick for 200 ms and add up every gap
 * between two reads longer than 50 us, i.e. time this thread was not
 * running although it never yielded. That is the share of the core
 * other threads (the system's included) took at this priority. */
typedef struct StealProbe {
    u64 stolen, maxGap;
    u32 gaps;
} StealProbe;

static void StealProbeMain(void *arg) {
    StealProbe *probe = (StealProbe *)arg;
    const u64 window = SYSCLOCK_ARM11 / 5, threshold = SYSCLOCK_ARM11 / 20000;
    u64 start = svcGetSystemTick(), last = start;
    for (;;) {
        u64 now = svcGetSystemTick();
        u64 gap = now - last;
        if (gap > threshold) {
            probe->stolen += gap;
            ++probe->gaps;
            if (gap > probe->maxGap) probe->maxGap = gap;
        }
        last = now;
        if (now - start >= window) break;
    }
    threadExit(0);
}

/* The three jobs on one core; ms[kind] = milliseconds, or -1 if no thread could start there. */
static void TimeCore(int core, s32 priority, double ms[3]) {
    for (int kind = 0; kind < 3; kind++) {
        static SpeedJob job;
        memset(&job, 0, sizeof job);
        job.kind = kind;
        job.start = 1.0;
        Thread t = threadCreate(SpeedJobMain, &job, 16 * 1024, priority, core, false);
        if (!t) { ms[kind] = -1.0; continue; }
        threadJoin(t, UINT64_MAX);
        threadFree(t);
        ms[kind] = (double)job.ticks * 1000.0 / SYSCLOCK_ARM11;
    }
}

void PbW2_SpeedCheck(void) {
    bool n3ds = false;
    APT_CheckNew3DS(&n3ds);
    if (!n3ds) return;   /* Old 3DS: nothing to check */
    if (!PbW2_ConfigGetBool("speedcheck", true)) { Log_Line("PERF", "speedcheck=0: skipped"); return; }

    /* The request itself, each step's result kept for the log. Same call chain as osSetSpeedupEnable. */
    osSetSpeedupEnable(true);
    Result svc = ptmSysmInit(), set = -1;
    if (R_SUCCEEDED(svc)) { set = PTMSYSM_ConfigureNew3DSCPU(3); ptmSysmExit(); }
    if (R_FAILED(svc))
        Log_Line("PERF", "speed-up request: ptm:sysm not available to this program (%08lx); an installed CIA's exheader flags may still apply, see the verdict below", (unsigned long)svc);
    else if (R_FAILED(set))
        Log_Line("PERF", "speed-up request: ptm:sysm refused it (%08lx); an installed CIA's exheader flags may still apply, see the verdict below", (unsigned long)set);
    else
        Log_Line("PERF", "speed-up (804 MHz + L2): asked for and accepted");

    /* Timing: integer job is 4M rounds of ~7 cycles: ~35 ms at 804 MHz, ~105 ms at 268 MHz.
     * Core 0 first (the shell's own core), then core 2, then core 3. With core_layout CLASSIC core 2
     * runs the workers and core 3 the game thread; GAME CORE 2 swaps them (workers.h). */
    s32 prio = 0x2F;
    double ms[3][3] = {{0}};
    int used = 0;
    char line[256];
    static const int cores[3] = {0, 2, 3};
    for (int i = 0; i < 3; i++) {
        int core = cores[i];
        TimeCore(core, prio, ms[i]);
        used += snprintf(line + used, sizeof line - (size_t)used, "%score %d: %.1f / %.1f / %.1f", i ? "; " : "", core, ms[i][0], ms[i][1], ms[i][2]);
        if (used >= (int)sizeof line) break;
    }
    Log_Line("PERF", "core speed, ms for the same jobs (integer / 64-bit mul / double div; integer ~35 ms at 804 MHz, ~105 at 268; -1 = no thread; core %d runs the game thread): %s", Workers_GameCore(), line);
    /* Which core runs what (setting core_layout, next launch). */
    Log_Line("3DS", "core layout %s: game thread core %d, 3D worker and audio core %d, other helpers core %d",
             Workers_CoreLayout() == 1 ? "GAME CORE 2" : "CLASSIC", Workers_GameCore(), Workers_G3Core(),
             Workers_HelperCore());

    /* Steal probe on the cores the port runs on, at the game thread's
     * priority: how much of each core other threads take while the
     * port's own threads are not running yet (field stutter audit). */
    used = 0;
    for (int i = 0; i < 3; i++) {
        static StealProbe probe;
        memset(&probe, 0, sizeof probe);
        Thread t = threadCreate(StealProbeMain, &probe, 16 * 1024, 0x30, cores[i], false);
        if (!t) {
            used += snprintf(line + used, sizeof line - (size_t)used, "%score %d: no thread", i ? "; " : "", cores[i]);
        } else {
            threadJoin(t, UINT64_MAX);
            threadFree(t);
            used += snprintf(line + used, sizeof line - (size_t)used, "%score %d: %.1f ms in %lu gaps, longest %.2f ms",
                             i ? "; " : "", cores[i], (double)probe.stolen * 1000.0 / SYSCLOCK_ARM11,
                             (unsigned long)probe.gaps, (double)probe.maxGap * 1000.0 / SYSCLOCK_ARM11);
        }
        if (used >= (int)sizeof line) break;
    }
    Log_Line("PERF", "core steal, 200 ms spin at priority 0x30 (time taken by other threads): %s", line);

    /* One-line verdict from the shell core's integer job. */
    if (ms[0][0] > 0) {
        const char *v = ms[0][0] < 55.0 ? "804 MHz (speed-up is ON)" : (ms[0][0] > 80.0 ? "~268 MHz (speed-up is NOT working)" : "in between (check the lines above)");
        Log_Line("PERF", "verdict: core 0 runs at %s", v);
    }
}
