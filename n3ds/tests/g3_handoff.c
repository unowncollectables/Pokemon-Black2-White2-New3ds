/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host test for the 3D hand-off (setting g3_handoff, g3_intercept.c):
 * the same random 3D command stream runs through the real intercept
 * with the hand-off off, on, and switched on and off between sends,
 * all with g3_thread ON (a real worker thread), and every call the
 * rasterizer gets must be the same: opcode, arguments, the matrices
 * the command reads, the VRAMCNT and frame registers in force. The
 * game thread's own reads (box test answers, G3X_GetClipMtx,
 * G3X_GetVectorMtx) must match too, and the hand-off's own check must
 * count no mismatch.
 *
 * Build and run from the repository root (the intercept's two ARM
 * "yield" hints become x86 "pause"):
 *   sed 's/"yield"/"pause"/' n3ds/nitro/g3_intercept.c > /tmp/g3i_host.c
 *   gcc -O2 -pthread -DPBW2_N3DS -DPBW2_LINK_GAME=1 -DG3I_SRC='"/tmp/g3i_host.c"' \
 *       -In3ds/tests/g3_handoff -In3ds/nitro -In3ds/source -Ilib/nitro/include -Ilib/twl/include \
 *       n3ds/tests/g3_handoff.c -o /tmp/g3_handoff && /tmp/g3_handoff [seeds] [frames] [fast]
 *
 * The stream: field-like frames of FIFO sends (whole packets, packets
 * split across sends, swaps and held-swap BEGINs inside a send) and
 * direct commands, matrix commands of every kind, box tests, VRAMCNT
 * and frame register changes between sends, swap windows, frames that
 * stereo replay records (the old path) and a replay of them. */
#include G3I_SRC

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

u8 pbw2_io[0x10000];

/* ---- libctru, workers, log ---- */
typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    int signaled, used;
} Event;
static Event s_events[8];

Result svcCreateEvent(Handle *out, ResetType type) {
    (void)type;
    for (unsigned i = 0; i < 8; ++i) {
        if (s_events[i].used) continue;
        s_events[i].used = 1;
        pthread_mutex_init(&s_events[i].lock, NULL);
        pthread_cond_init(&s_events[i].cond, NULL);
        *out = i + 1;
        return 0;
    }
    return -1;
}
Result svcSignalEvent(Handle h) {
    Event *e = &s_events[h - 1];
    pthread_mutex_lock(&e->lock);
    e->signaled = 1;
    pthread_cond_signal(&e->cond);
    pthread_mutex_unlock(&e->lock);
    return 0;
}
Result svcWaitSynchronization(Handle h, s64 ns) {
    Event *e = &s_events[h - 1];
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += ns / 1000000000;
    until.tv_nsec += ns % 1000000000;
    if (until.tv_nsec >= 1000000000) until.tv_nsec -= 1000000000, ++until.tv_sec;
    pthread_mutex_lock(&e->lock);
    while (!e->signaled) {
        if (pthread_cond_timedwait(&e->cond, &e->lock, &until)) break;
    }
    int got = e->signaled;
    e->signaled = 0;
    pthread_mutex_unlock(&e->lock);
    return got ? 0 : -1;
}
void svcSleepThread(s64 ns) {
    struct timespec t = {ns / 1000000000, ns % 1000000000};
    nanosleep(&t, NULL);
}
u64 svcGetSystemTick(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return ((u64)t.tv_sec * 1000000000u + (u64)t.tv_nsec) * 268 / 1000;
}

struct Worker {
    pthread_t thread;
    ThreadFunc fn;
    int run;
};
/* Set from the command line: every run with g3_queue_fast on. */
static bool s_queueFastRuns;
static Worker s_worker;
static void *worker_entry(void *arg) {
    s_worker.fn(arg);
    return NULL;
}
bool Workers_StartStack(const char *name, ThreadFunc fn, int prio, int core, size_t stack, Worker **out) {
    (void)name, (void)prio, (void)core, (void)stack;
    s_worker.fn = fn;
    s_worker.run = 1;
    *out = &s_worker;
    return pthread_create(&s_worker.thread, NULL, worker_entry, &s_worker) == 0;
}
bool Worker_Run(Worker *w) {
    return __atomic_load_n(&w->run, __ATOMIC_ACQUIRE);
}
int Workers_G3Core(void) {
    return 2;
}
void Workers_Shutdown(void) {
    __atomic_store_n(&s_worker.run, 0, __ATOMIC_RELEASE);
    if (s_deferEvent) svcSignalEvent(s_deferEvent);
    pthread_join(s_worker.thread, NULL);
}

bool Log_Verbose(void) {
    return false;
}
static bool s_quiet;
/* Mismatches from the hand-off's own 600-frame log lines (the line
 * reads and clears the counter). */
static unsigned s_loggedMismatches;
void Log_Line(const char *tag, const char *fmt, ...) {
    char line[1024];
    va_list a;
    va_start(a, fmt);
    vsnprintf(line, sizeof line, fmt, a);
    va_end(a);
    const char *m = strstr(line, " checks, ");
    unsigned n;
    if (strstr(line, "3D hand-off") && m && sscanf(m + 9, "%u mismatches", &n) == 1) s_loggedMismatches += n;
    if (!s_quiet) fprintf(stderr, "[%s] %s\n", tag, line);
}
void Log_Error(const char *tag, const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    fprintf(stderr, "ERROR [%s] ", tag);
    vfprintf(stderr, fmt, a);
    fputc('\n', stderr);
    va_end(a);
}
void HangWatch_GameWait(const char *site) {
    (void)site;
}

/* Deterministic matrix helpers (the real ones are NitroSDK's; both
 * paths call the same function, which is all this test needs). */
void MTX_Identity44_(MtxFx44 *m) {
    memset(m, 0, sizeof *m);
    for (unsigned i = 0; i < 4; ++i) m->m[i][i] = FX32_ONE;
}
void MTX_Concat44(const MtxFx44 *a, const MtxFx44 *b, MtxFx44 *ab) {
    MtxFx44 t;
    for (unsigned r = 0; r < 4; ++r) {
        for (unsigned c = 0; c < 4; ++c) {
            s64 sum = 0;
            for (unsigned k = 0; k < 4; ++k) sum += (s64)a->m[r][k] * b->m[k][c];
            t.m[r][c] = (fx32)(sum >> 12);
        }
    }
    *ab = t;
}

/* ---- The logs all runs must agree on: the rasterizer's calls (the
 * runner, or the game thread after a drain) and the game thread's own
 * reads, kept apart since the worker runs alongside the game thread. */
enum { LOG_MAX = 1 << 25 };
typedef struct {
    u32 *w;
    size_t n;
} Log;
static Log s_raster, s_game;
static void log_to(Log *log, u32 w) {
    if (log->n < LOG_MAX) log->w[log->n++] = w;
}
static void log_put(u32 w) {
    log_to(&s_raster, w);
}
static void log_words_to(Log *log, const void *p, size_t bytes) {
    const u32 *w = p;
    for (size_t i = 0; i < bytes / 4; ++i) log_to(log, w[i]);
}
static void log_words(const void *p, size_t bytes) {
    log_words_to(&s_raster, p, bytes);
}

/* ---- The rasterizer, recording what it is given ---- */
static u8 s_rasterVram[7];
static bool s_rasterVramSet;
static PbW2_G3FrameRegs s_rasterRegs;
static bool s_rasterRegsSet;
static int s_swapPending; /* atomic */
static bool s_holdSwaps;  /* the driver's choice, per frame */
static PbW2_G3FrameRegs s_liveRegs;
static pthread_t s_gameThread;
static unsigned s_liveReads; /* atomic: live inputs read off the game thread */

void PbW2_G3RasterCommand(u32 opcode, const u32 *args, const MtxFx44 *clip, const MtxFx44 *texture,
                          const MtxFx44 *vector) {
    unsigned argc = opcode < sizeof s_arguments ? s_arguments[opcode] : 0;
    log_put(0xC0DE0000u | opcode);
    for (unsigned i = 0; i < argc; ++i) log_put(args[i]);
    if (opcode >= G3OP_VTX_16 && opcode <= 0x28) {
        log_words(clip, sizeof *clip);
        /* Inputs in force: a recorded copy, or the live registers on
         * the game thread (never live on the worker). */
        if (s_rasterVramSet) {
            u32 v[2] = {0, 0};
            memcpy(v, s_rasterVram, 7);
            log_words(v, 8);
        } else if (pthread_equal(pthread_self(), s_gameThread)) {
            u32 v[2] = {0, 0};
            for (unsigned b = 0; b < 7; ++b) ((u8 *)v)[b] = pbw2_io[0x240 + b];
            log_words(v, 8);
        } else {
            log_put(0xBADBAD01);
            __atomic_fetch_add(&s_liveReads, 1, __ATOMIC_RELAXED);
        }
    }
    if (opcode == G3OP_TEXCOORD) log_words(texture, sizeof *texture);
    if (opcode == G3OP_NORMAL || opcode == G3OP_LIGHT_VECTOR) log_words(vector, sizeof *vector);
    if (opcode == G3OP_BEGIN) {
        if (s_rasterRegsSet) log_words(&s_rasterRegs, sizeof s_rasterRegs);
        else if (pthread_equal(pthread_self(), s_gameThread)) log_words(&s_liveRegs, sizeof s_liveRegs);
        else log_put(0xBADBAD02), __atomic_fetch_add(&s_liveReads, 1, __ATOMIC_RELAXED);
        /* A BEGIN publishes a held swap. */
        __atomic_store_n(&s_swapPending, 0, __ATOMIC_RELEASE);
    }
    if (opcode == 0x50) __atomic_store_n(&s_swapPending, s_holdSwaps, __ATOMIC_RELEASE);
}
void PbW2_G3RasterCaptureFrameRegs(PbW2_G3FrameRegs *out) {
    *out = s_liveRegs;
}
void PbW2_G3RasterUseFrameRegs(const PbW2_G3FrameRegs *regs) {
    s_rasterRegsSet = regs != NULL;
    if (regs) s_rasterRegs = *regs;
}
void PbW2_G3RasterUseVramcnt(const u8 *vramcnt) {
    s_rasterVramSet = vramcnt != NULL;
    if (vramcnt) memcpy(s_rasterVram, vramcnt, 7);
}
bool PbW2_G3RasterSwapPending(void) {
    return __atomic_load_n(&s_swapPending, __ATOMIC_ACQUIRE);
}
void PbW2_G3RasterQueuedSwap(u32 flags, bool capture) {
    log_put(0x5A5A0000u | (capture ? 1 : 0));
    log_put(flags);
    __atomic_store_n(&s_swapPending, s_holdSwaps, __ATOMIC_RELEASE);
}
void PbW2_G3RasterPublishQueuedSwap(void) {}
u32 PbW2_G3RasterGpuSourceBanks(void) {
    return 0;
}
void PbW2_G3RasterDeferSwap(bool enabled) {
    log_put(0xDEF50000u | enabled);
}
void PbW2_G3RasterReset(void) {}
bool PbW2_G3RasterComposite(u16 *rgb565, const u8 *window, u8 *planes, u16 *rawColors, u16 *sides, u16 backdrop,
                            const u16 **native, u32 *ink, int eyeShiftPx) {
    (void)rgb565, (void)window, (void)planes, (void)rawColors, (void)sides, (void)backdrop, (void)native;
    (void)ink, (void)eyeShiftPx;
    return false;
}
static bool s_wide;
bool PbW2_G3NativeBounds(void) {
    return false;
}

bool PbW2_G3WideCamera(void) {
    return s_wide;
}

/* ---- Stereo replay: frames the driver marks as recorded ---- */
static bool s_recordNext, s_recording;
void PbW2_G3ReplayInit(void) {}
bool PbW2_G3ReplayRecording(void) {
    return s_recording;
}
void PbW2_G3ReplayRecord(u32 opcode, const u32 *args, unsigned argc) {
    (void)opcode, (void)args, (void)argc;
}
void PbW2_G3ReplayFrameSwapped(void) {
    s_recording = s_recordNext;
}
unsigned PbW2_G3ReplayTakeSkipped(void) {
    return 0;
}

/* ---- The stream ---- */
static u64 s_rng;
static u32 rnd(void) {
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 7;
    s_rng ^= s_rng << 17;
    return (u32)(s_rng >> 16);
}
/* The switching draws from its own generator, so all three runs build the same stream. */
static u64 s_rngSwitch = 0x2545f4914f6cdd1dull;
static u32 rnd_switch(void) {
    s_rngSwitch ^= s_rngSwitch << 13;
    s_rngSwitch ^= s_rngSwitch >> 7;
    s_rngSwitch ^= s_rngSwitch << 17;
    return (u32)(s_rngSwitch >> 16);
}
static u32 rnd_fx(void) {
    return (u32)((s32)(rnd() % 0x20000) - 0x10000);
}

/* One command's arguments. */
static void make_args(u32 op, u32 *a) {
    unsigned n = op < sizeof s_arguments ? s_arguments[op] : 0;
    for (unsigned i = 0; i < n; ++i) a[i] = rnd_fx();
    switch (op) {
    case G3OP_MTX_MODE: a[0] = rnd() & 3; break;
    case G3OP_MTX_POP: a[0] = rnd() % 3 ? 1 : rnd() & 63; break;
    case G3OP_MTX_STORE:
    case G3OP_MTX_RESTORE: a[0] = rnd() & 31; break;
    case G3OP_BOX_TEST:
        for (unsigned i = 0; i < 3; ++i) a[i] = rnd() & 0x03ff03ffu;
        break;
    default: break;
    }
}

static u32 pick_op(void) {
    static const u8 ops[] = {
        0x10, 0x10, 0x11, 0x11, 0x12, 0x12, 0x13, 0x14, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x1b, 0x1c,
        0x1c, 0x20, 0x21, 0x22, 0x23, 0x23, 0x23, 0x24, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x2b, 0x30,
        0x31, 0x32, 0x33, 0x34, 0x40, 0x41, 0x60, 0x70, 0x70, 0x71, 0x72, 0x00,
    };
    return ops[rnd() % sizeof ops];
}

/* A packet of 1-4 commands into buf; returns its words. */
static unsigned make_packet(u32 *buf, bool withSwap) {
    unsigned count = 1 + rnd() % 4, n = 1, swapAt = withSwap ? rnd() % count : 4;
    u32 ops = 0;
    for (unsigned k = 0; k < count; ++k) {
        u32 op = k == swapAt ? 0x50 : pick_op();
        ops |= op << (8 * k);
        make_args(op, buf + n);
        n += op < sizeof s_arguments ? s_arguments[op] : 0;
    }
    buf[0] = ops;
    return n;
}

/* After a send or a direct command: what the game would read back. */
static void game_reads(void) {
    MtxFx44 clip;
    MtxFx33 vec;
    G3X_GetClipMtx(&clip);
    G3X_GetVectorMtx(&vec);
    log_to(&s_game, reg_G3X_GXSTAT & 3);
    log_words_to(&s_game, &clip, sizeof clip);
    log_words_to(&s_game, &vec, sizeof vec);
}

/* Game thread time inside FIFO sends (a rough host figure). */
static u64 s_sendTicks, s_sendWords;

/* The rest of a packet a send left open, carried to the next send. */
static u32 s_carry[256];
static unsigned s_carryN;

static void fifo_send(bool allowSwap) {
    static u32 buf[1 << 16];
    unsigned n = 0;
    memcpy(buf, s_carry, s_carryN * 4);
    n = s_carryN;
    s_carryN = 0;
    unsigned packets = 1 + rnd() % (rnd() % 8 == 0 ? 2000 : 120);
    unsigned swapAt = allowSwap ? rnd() % packets : packets;
    for (unsigned i = 0; i < packets; ++i) n += make_packet(buf + n, i == swapAt);
    if (rnd() % 6 == 0) {
        /* End the send inside the last packet. */
        unsigned last = 1 + rnd() % 3;
        if (last < n) {
            s_carryN = last;
            memcpy(s_carry, buf + n - last, last * 4);
            n -= last;
        }
    }
    u64 t0 = svcGetSystemTick();
    PbW2_G3RecordFifo(buf, n);
    s_sendTicks += svcGetSystemTick() - t0;
    s_sendWords += n;
}

static void direct_command(void) {
    u32 a[32];
    u32 op = pick_op();
    make_args(op, a);
    PbW2_G3Command(op, a);
}

static void finish_open_packet(void) {
    if (!s_carryN) return;
    PbW2_G3RecordFifo(s_carry, s_carryN);
    s_carryN = 0;
}

/* Mode: 0 hand-off off, 1 on, 2 switched at random between sends. */
static void run(int handMode, u64 seed, const char *path, unsigned frames) {
    s_rng = seed;
    s_raster.w = malloc(LOG_MAX * sizeof(u32));
    s_game.w = malloc(LOG_MAX * sizeof(u32));
    s_raster.n = s_game.n = 0;
    s_gameThread = pthread_self();
    s_quiet = true;
    memset(pbw2_io, 0, sizeof pbw2_io);
    PbW2_G3SetDeferMode(2);
    PbW2_G3SetQueueFast(s_queueFastRuns);
    PbW2_G3SetHandoff(handMode == 1);
    PbW2_G3InterceptInit();
    static u8 replayState[sizeof(InterceptState)];
    unsigned replays = 0;
    for (unsigned f = 0; f < frames; ++f) {
        s_wide = rnd() & 1;
        s_holdSwaps = rnd() % 3 == 0;
        s_recordNext = rnd() % 5 == 0;
        unsigned sends = 2 + rnd() % 30;
        for (unsigned s = 0; s < sends; ++s) {
            if (handMode == 2 && rnd_switch() % 4 == 0) PbW2_G3SetHandoff(rnd_switch() & 1);
            if (rnd() % 5 == 0) pbw2_io[0x240 + rnd() % 7] = (u8)rnd();
            if (rnd() % 7 == 0) s_liveRegs.clearColor = rnd(), s_liveRegs.disp3dcnt = (u16)rnd();
            if (rnd() % 9 == 0) PbW2_G3DeferDrain(); /* a VRAM write */
            if (rnd() % 3 == 0) {
                unsigned n = 1 + rnd() % 40;
                finish_open_packet();
                for (unsigned i = 0; i < n; ++i) direct_command();
            } else {
                fifo_send(rnd() % 6 == 0);
            }
            game_reads();
        }
        finish_open_packet();
        /* The frame's swap, in a swap window or not, in a FIFO send or
         * as a direct command. */
        bool window = rnd() & 1;
        if (window) PbW2_G3DeferSwapWindow(true);
        u32 swap = rnd() & 3;
        if (rnd() & 1) {
            u32 pkt[2] = {0x50, swap};
            PbW2_G3RecordFifo(pkt, 2);
        } else {
            PbW2_G3Command(0x50, &swap);
        }
        if (window) PbW2_G3DeferSwapWindow(false);
        game_reads();
        /* A recorded frame replays for the second eye, on the game
         * thread, between snapshots (as g3_replay.c does). */
        if (s_recording && rnd() & 1) {
            PbW2_G3DeferDrain();
            PbW2_G3InterceptStateSave(replayState);
            PbW2_G3InterceptReplayBegin(0.03f);
            unsigned n = 1 + rnd() % 30;
            for (unsigned i = 0; i < n; ++i) direct_command();
            PbW2_G3InterceptReplayEnd();
            PbW2_G3InterceptStateRestore(replayState);
            ++replays;
        }
    }
    PbW2_G3DeferDrain();
    FILE *out = fopen(path, "wb");
    fwrite(s_raster.w, 4, s_raster.n, out);
    fwrite(s_game.w, 4, s_game.n, out);
    fclose(out);
    unsigned mismatches = s_loggedMismatches + __atomic_load_n(&s_handMismatches, __ATOMIC_RELAXED);
    unsigned bad = __atomic_load_n(&s_liveReads, __ATOMIC_RELAXED);
    printf("  hand-off %s: %zu raster and %zu game log words, %u blocks (%u words), %u single commands, %u state copies, %u checks, "
           "%u mismatches, %u split packets, %u replays, %u live reads on the worker; game thread %.1f ns a FIFO word\n",
           handMode == 0 ? "off     " : handMode == 1 ? "on      " : "switched", s_raster.n, s_game.n, s_handStats.blocks,
           s_handStats.blockWords, s_handStats.commands, s_handStats.syncs, s_handStats.checks,
           mismatches, s_handStats.splitPackets, replays, bad,
           s_sendWords ? (double)s_sendTicks * 1000.0 / 268.0 / (double)s_sendWords : 0.0);
    fflush(stdout);
    Workers_Shutdown();
    _exit(mismatches || bad ? 3 : 0);
}

static int run_child(int handMode, u64 seed, const char *path, unsigned frames) {
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) run(handMode, seed, path, frames);
    int status;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 99;
}

static long compare(const char *a, const char *b) {
    FILE *fa = fopen(a, "rb"), *fb = fopen(b, "rb");
    long index = 0;
    for (;; ++index) {
        u32 x, y;
        size_t na = fread(&x, 4, 1, fa), nb = fread(&y, 4, 1, fb);
        if (!na && !nb) {
            index = -1;
            break;
        }
        if (na != nb || x != y) break;
    }
    fclose(fa);
    fclose(fb);
    return index;
}

int main(int argc, char **argv) {
    unsigned seeds = argc > 1 ? (unsigned)atoi(argv[1]) : 6;
    unsigned frames = argc > 2 ? (unsigned)atoi(argv[2]) : 400;
    /* "fast": every run with the 3D queue fast path (g3_queue_fast) on. */
    s_queueFastRuns = argc > 3 && !strcmp(argv[3], "fast");
    int fails = 0;
    for (unsigned s = 0; s < seeds; ++s) {
        u64 seed = 0x9e3779b97f4a7c15ull ^ ((u64)s * 0x100000001b3ull) ^ 1;
        printf("seed %u\n", s);
        int r0 = run_child(0, seed, "/tmp/g3h_off.bin", frames);
        int r1 = run_child(1, seed, "/tmp/g3h_on.bin", frames);
        int r2 = run_child(2, seed, "/tmp/g3h_sw.bin", frames);
        long d1 = compare("/tmp/g3h_off.bin", "/tmp/g3h_on.bin");
        long d2 = compare("/tmp/g3h_off.bin", "/tmp/g3h_sw.bin");
        if (r0 || r1 || r2 || d1 >= 0 || d2 >= 0) {
            ++fails;
            printf("  FAIL: exits %d %d %d; first difference on at word %ld, switched at word %ld\n", r0, r1, r2,
                   d1, d2);
        }
    }
    printf(fails ? "FAILED (%d seeds)\n" : "all seeds match\n", fails);
    return fails != 0;
}
