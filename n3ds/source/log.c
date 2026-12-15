/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "log.h"

#include "../build_number.h"
#include "pbw2_port.h"

#include <3ds.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* The old logger formatted every line twice (vsnprintf, then fprintf
 * re-formatting), mirrored it to printf, and fflush'd the SD file on
 * EVERY line. Log call sites sit on the game thread, the audio thread
 * and the present path, so a hardware run paid an SD write + flush per
 * line — the 49,887-line hardware log in docs/HANDOFF.md is 49,887 SD
 * flushes, most of them mid-gameplay. This logger keeps the exact line
 * format and call sites but changes the transport:
 *
 * - one vsnprintf into a 1 MB ring buffer in RAM (LightLock-guarded,
 *   records are u16 length + payload, never split across the wrap);
 * - no printf except in verbose mode (the emulator flow reads stdout);
 * - no SD I/O at all from line intake. The ring reaches log.txt only
 *   at flush points: Log_Close, Log_Error (which also marks the run
 *   failed), Log_SafePoint when the ring is >= 50% full (called from
 *   overlay loads — a moment the game is already reading the card), a
 *   forced flush at >= 7/8 full so a verbose firehose loses a bounded
 *   tail instead of wrapping silently — and, since Run 4 (Nov 27
 *   2026) left no log.txt at all, a time-based drip: the host main
 *   loop calls Log_DripFlush every frame and it flushes whenever the
 *   ring holds anything and ~10 s have passed since the last flush.
 *   (Build 13 moved the drip out of Log_SafePoint: it was the only
 *   game-visible host-behavior change in the Build 10-12 window that
 *   regressed battles, and overlay loads call Log_SafePoint on the
 *   game thread — the battle's three overlays included.)
 *   A quiet session may never fill the ring halfway, and a run that
 *   never reaches Log_Close (Home close, power off, a game-thread
 *   wedge while the main thread keeps presenting) used to take its
 *   whole log with it; now the worst case is a bounded ~10 s tail.
 *   Overflow past that drops the oldest records and counts them; the
 *   count is written into the flushed log.
 *
 * Failure preservation (union of the logger design and the port-over
 * Stage 2b preservation, REQ-7 + REQ-15): Log_Error rewrites
 * log_failed.flag with the run's error count. At boot, the previous
 * log.txt is classified — failed (flag present, or a failure keyword
 * anywhere in the log but the logger's own "[LOG] previous run:"
 * line), clean (reached "[LOG] close"), or dirty
 * (neither: killed, crashed or powered off) — and renamed to
 * log_crash.txt (failed) or log_prev.txt (clean/dirty) BEFORE anything
 * can overwrite it. Two append-only health records are kept:
 * health.txt in the port-over form ("boot N prev=<state>", whose line
 * count is the boot number reported in the "[LOG] previous run:" line)
 * and log_health.txt in the logger form ("[boot] prev=<state>
 * prev_errors=N mode=..." / "[exit] result=..."; its vocabulary calls
 * the dirty state "crash" and the first boot "none"). */

#define LOG_RING_BYTES (1024u * 1024u)
#define LOG_LINE_MAX 512u
/* Periodic-flush cadence for the Log_SafePoint drip (see below). */
#define LOG_FLUSH_INTERVAL_TICKS (10ull * SYSCLOCK_ARM11)

static u8 s_ring[LOG_RING_BYTES];
static LightLock s_lock;
static bool s_ready;
static bool s_verbose =
#if defined(PBW2_NO_SPEEDUP)
    true; /* emulator test builds: tester flow unchanged */
#else
    false; /* hardware builds default to quiet */
#endif
static size_t s_head;      /* write position */
static size_t s_tail;      /* oldest record position */
static size_t s_used;      /* bytes held, including wrap padding */
static size_t s_wrap_dead; /* dead bytes at the ring end before the wrap */
static unsigned s_kept;
static unsigned s_suppressed;
static unsigned s_dropped;
static unsigned s_errors;
static u64 s_last_flush_tick;
/* Set only while Log_Flush is inside its fopen/fwrite/fclose section,
 * so background SD users (the prefetch worker) can stay off the card
 * while a flush is on it. Advisory by design: a missed overlap costs
 * one 32 KiB read of contention, never correctness. */
static volatile bool s_flushing;

/* Off-thread drip (grok/log-flush-offthread). Two costs of the old
 * flush, both hardware-only:
 *  - Log_Flush held s_lock (the line-intake lock) across its whole
 *    fopen/fwrite/fclose, so every thread that logged while a flush
 *    was on the card — the game thread, the audio worker, the
 *    present loop — blocked on Log_Line for the full SD write
 *    (hundreds of KiB of verbose ring every ~10 s);
 *  - the time drip ran on the present loop (main thread), so that
 *    same SD write sat inside a present, between two vblank edges.
 * Now: s_lock is held only to copy at most LOG_FLUSH_CHUNK bytes of
 * whole records out of the ring (a memcpy, microseconds); the SD
 * write happens outside it, chunk by chunk, so a game-thread block
 * fill queues behind at most one 32 KiB write instead of the whole
 * flush. s_flushLock serializes flushers so file order is kept.
 * Once the io worker (io_thread.c, core 2) calls Log_WorkerDrip,
 * it owns every time/threshold flush: the present loop's drip and
 * the game thread's safe point / near-full path only raise
 * s_flushWanted. Cold paths (Log_Error, Log_Close, exit ladders,
 * worker joins) still flush synchronously, unchanged. */
#define LOG_FLUSH_CHUNK (32u * 1024u)
static LightLock s_flushLock;
static char s_flushBuf[LOG_FLUSH_CHUNK];
static volatile bool s_workerDrip;
static volatile bool s_flushWanted;
static unsigned s_flushCount, s_flushKiB;
static u64 s_flushTicks, s_flushMaxTicks, s_flushStatTick;

static void path_of(char *buf, size_t size, const char *name) {
    snprintf(buf, size, "%s/%s", PBW2_SD_DIR, name);
}

/* ---- ring primitives (lock held) ---- */

/* Advance the tail past the oldest record. Returns false when empty. */
static bool ring_drop_oldest(void) {
    if (!s_used) {
        return false;
    }
    if (s_wrap_dead && s_tail == LOG_RING_BYTES - s_wrap_dead) {
        s_used -= s_wrap_dead;
        s_tail = 0;
        s_wrap_dead = 0;
        if (!s_used) {
            return false;
        }
    }
    u16 len;
    memcpy(&len, s_ring + s_tail, sizeof len);
    size_t rec = sizeof len + len;
    s_tail += rec;
    if (s_tail >= LOG_RING_BYTES) {
        s_tail = 0;
    }
    s_used -= rec;
    ++s_dropped;
    return true;
}

static void ring_store(const char *line, size_t len) {
    size_t need = sizeof(u16) + len;
    for (;;) {
        size_t tailspace = LOG_RING_BYTES - s_head;
        size_t dead = tailspace < need ? tailspace : 0;
        if (s_used + dead + need <= LOG_RING_BYTES) {
            if (dead) {
                s_wrap_dead = dead;
                s_used += dead;
                s_head = 0;
            }
            break;
        }
        if (!ring_drop_oldest()) {
            return; /* record larger than the ring; cannot happen (<= 514) */
        }
    }
    u16 stored = (u16)len;
    memcpy(s_ring + s_head, &stored, sizeof stored);
    memcpy(s_ring + s_head + sizeof stored, line, len);
    s_head += sizeof stored + len;
    if (s_head >= LOG_RING_BYTES) {
        s_head = 0;
    }
    s_used += sizeof stored + len;
    ++s_kept;
}

/* ---- file side (cold paths only) ---- */

void Log_Flush(void) {
    if (!s_ready) {
        return;
    }
    LightLock_Lock(&s_flushLock);
    LightLock_Lock(&s_lock);
    bool any = s_used || s_dropped;
    LightLock_Unlock(&s_lock);
    if (!any) {
        LightLock_Unlock(&s_flushLock);
        return;
    }
    char path[128];
    path_of(path, sizeof path, "log.txt");
    u64 start = svcGetSystemTick();
    FILE *fp = fopen(path, "a");
    if (!fp) {
        LightLock_Unlock(&s_flushLock);
        return; /* keep the ring; a later flush can retry */
    }
    s_flushing = true;
    size_t total = 0;
    for (;;) {
        size_t n = 0;
        LightLock_Lock(&s_lock);
        if (s_dropped) {
            int w = snprintf(s_flushBuf, sizeof s_flushBuf, "[LOG] %u earlier line(s) dropped (ring overflow)\n",
                             s_dropped);
            n = w > 0 ? (size_t)w : 0;
            s_dropped = 0;
        }
        while (s_used) {
            if (s_wrap_dead && s_tail == LOG_RING_BYTES - s_wrap_dead) {
                s_used -= s_wrap_dead;
                s_tail = 0;
                s_wrap_dead = 0;
                continue;
            }
            u16 len;
            memcpy(&len, s_ring + s_tail, sizeof len);
            if (n + len + 1 > sizeof s_flushBuf) break;
            memcpy(s_flushBuf + n, s_ring + s_tail + sizeof len, len);
            s_flushBuf[n + len] = '\n';
            n += len + 1u;
            s_tail += sizeof len + len;
            if (s_tail >= LOG_RING_BYTES) {
                s_tail = 0;
            }
            s_used -= sizeof len + len;
        }
        if (!s_used) {
            s_head = s_tail = s_wrap_dead = 0;
        }
        LightLock_Unlock(&s_lock);
        if (!n) {
            break;
        }
        fwrite(s_flushBuf, 1, n, fp);
        total += n;
    }
    fclose(fp);
    s_flushing = false;
    u64 now = svcGetSystemTick();
    s_last_flush_tick = now;
    u64 took = now - start;
    ++s_flushCount;
    s_flushKiB += (unsigned)((total + 1023) / 1024);
    s_flushTicks += took;
    if (took > s_flushMaxTicks) s_flushMaxTicks = took;
    LightLock_Unlock(&s_flushLock);
}

bool Log_IsFlushing(void) {
    return s_flushing;
}

void Log_SafePoint(void) {
    if (!s_ready) {
        return;
    }
    if (s_used * 2 >= LOG_RING_BYTES) {
        if (s_workerDrip) {
            s_flushWanted = true; /* the io worker writes it */
        } else {
            Log_Flush();
        }
    }
}

void Log_DripFlush(void) {
    if (!s_ready || s_workerDrip) {
        return; /* the io worker owns the drip once it has started */
    }
    if (s_used * 2 >= LOG_RING_BYTES) {
        Log_Flush();
        return;
    }
    /* Time-based drip: flush a non-empty ring every ~10 s so a run
     * that never reaches Log_Close still leaves a log.txt behind.
     * Host main loop only — the game thread's safe points went back
     * to threshold-only in Build 13 (battle soft-lock bisect: the
     * drip was the only game-visible host-behavior change in the
     * Build 10-12 regression window, and overlay loads call
     * Log_SafePoint on the game thread, the battle's included). */
    if (s_used && svcGetSystemTick() - s_last_flush_tick >= LOG_FLUSH_INTERVAL_TICKS) {
        Log_Flush();
    }
}

void Log_WorkerDrip(void) {
    if (!s_ready) {
        return;
    }
    s_workerDrip = true;
    u64 now = svcGetSystemTick();
    bool due = s_flushWanted || s_used * 2 >= LOG_RING_BYTES ||
               (s_used && now - s_last_flush_tick >= LOG_FLUSH_INTERVAL_TICKS);
    if (due) {
        s_flushWanted = false;
        Log_Flush();
    }
    /* One cost line a minute: how long the card writes took and that
     * they ran on the worker. The verdict for this branch is the
     * present/frame stats around the 10 s drips, this line only says
     * the drips happened off the present loop. */
    if (!s_flushStatTick) s_flushStatTick = now;
    if (now - s_flushStatTick >= 60ull * SYSCLOCK_ARM11 && s_flushCount) {
        unsigned count = s_flushCount, kib = s_flushKiB;
        unsigned avg = (unsigned)(s_flushTicks * 1000ull / ((u64)count * SYSCLOCK_ARM11));
        unsigned max = (unsigned)(s_flushMaxTicks * 1000ull / SYSCLOCK_ARM11);
        s_flushCount = s_flushKiB = 0;
        s_flushTicks = s_flushMaxTicks = 0;
        s_flushStatTick = now;
        Log_Line("PERF", "logflush: %u flushes, %u KiB, avg %u ms, max %u ms (io worker, intake lock held per 32 KiB chunk only)",
                 count, kib, avg, max);
    }
}

void Log_WorkerDripEnd(void) {
    s_workerDrip = false;
}

bool Log_Verbose(void) {
    return s_verbose;
}

/* ---- line intake ---- */

enum LogLevel { LOG_INFO, LOG_ERROR };

static void log_store_line(enum LogLevel level, const char *tag, const char *fmt, va_list ap) {
    char line[LOG_LINE_MAX];
    /* An error line says so after its tag, so the one line that
     * marked a run failed can be found in log_crash.txt. */
    int n = snprintf(line, sizeof line, level == LOG_ERROR ? "[%s] ERROR: " : "[%s] ", tag);
    if (n < 0) {
        n = 0;
    }
    if ((size_t)n >= sizeof line) {
        n = (int)sizeof line - 1;
    }
    vsnprintf(line + n, sizeof line - (size_t)n, fmt, ap);
    size_t len = strlen(line);

    if (s_verbose || level == LOG_ERROR || !strcmp(tag, "3DS")) {
        printf("%s\n", line);
    }
    if (!s_ready) {
        return;
    }
    LightLock_Lock(&s_lock);
    ring_store(line, len);
    bool near_full = s_used * 8 >= LOG_RING_BYTES * 7;
    LightLock_Unlock(&s_lock);
    if (near_full) {
        if (s_workerDrip) {
            s_flushWanted = true; /* never an SD write on a logging thread */
        } else {
            Log_Flush();
        }
    }
}

static bool keep_line(enum LogLevel level, const char *tag) {
    if (s_verbose || level == LOG_ERROR) {
        return true;
    }
    /* Quiet mode: errors, boot/exit markers, the PERF summaries and
     * the Build 13 battle-state probe lines, and the (rate-limited)
     * 3D slider transitions, and the Overworld Pokemon (WILD) lines. */
    return !strcmp(tag, "PERF") || !strcmp(tag, "3DS") || !strcmp(tag, "BTL") || !strcmp(tag, "STEREO") ||
           !strcmp(tag, "WILD");
}

void Log_Line(const char *tag, const char *fmt, ...) {
    if (!keep_line(LOG_INFO, tag)) {
        if (s_ready) {
            ++s_suppressed;
        }
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    log_store_line(LOG_INFO, tag, fmt, ap);
    va_end(ap);
}

void Log_Error(const char *tag, const char *fmt, ...) {
    ++s_errors;
    va_list ap;
    va_start(ap, fmt);
    log_store_line(LOG_ERROR, tag, fmt, ap);
    va_end(ap);
    if (!s_ready) {
        return;
    }
    /* Mark the run failed on the card, then drain the ring so a hard
     * crash after this point cannot take the log with it. */
    char path[128];
    path_of(path, sizeof path, "log_failed.flag");
    FILE *fp = fopen(path, "w");
    if (fp) {
        fprintf(fp, "%u\n", s_errors);
        fclose(fp);
    }
    Log_Flush();
}

/* ---- boot / shutdown ---- */

static void read_mode_config(void) {
    char path[128];
    path_of(path, sizeof path, "logger.cfg");
    FILE *fp = fopen(path, "r");
    if (!fp) {
        return;
    }
    char buf[256];
    size_t got = fread(buf, 1, sizeof buf - 1, fp);
    fclose(fp);
    buf[got] = '\0';
    char *mode = strstr(buf, "mode");
    if (!mode) {
        return;
    }
    if (strstr(mode, "verbose")) {
        s_verbose = true;
    } else if (strstr(mode, "quiet")) {
        s_verbose = false;
    }
}

/* The previous run's log is evidence: a crash report is useless if
 * the next boot destroys it. Classify it on the union of both
 * preservation schemes: the logger's log_failed.flag and tail check,
 * plus the port-over whole-log scan for a close marker and failure
 * keywords (a run that logged a failure is worth keeping as a crash
 * log even if it exited clean). */
static bool line_is_failure(const char *line) {
    return strstr(line, "exception") || strstr(line, "Exception") ||
           strstr(line, "crash") || strstr(line, "Crash") ||
           strstr(line, "failed") || strstr(line, "Failed");
}

/* Classify and rotate the previous run's log.txt. Returns the fate
 * string in the port-over vocabulary (first/clean/dirty/failed) for
 * the "[LOG] previous run:" line and health.txt; *prev_errors gets
 * the flagged run's error count. The logger-vocabulary fate for
 * log_health.txt is derived from it in Log_Init. */
static const char *rotate_previous(unsigned *prev_errors) {
    *prev_errors = 0;
    char log_path[128], dest_path[128], flag_path[128];
    path_of(log_path, sizeof log_path, "log.txt");
    path_of(flag_path, sizeof flag_path, "log_failed.flag");

    bool flagged = false;
    FILE *fp = fopen(flag_path, "r");
    if (fp) {
        flagged = true;
        if (fscanf(fp, "%u", prev_errors) != 1) {
            *prev_errors = 0;
        }
        fclose(fp);
    }

    fp = fopen(log_path, "r");
    if (!fp) {
        remove(flag_path);
        return flagged ? "failed" : "first";
    }
    bool closed = false, failure = flagged;
    char line[256];
    while (fgets(line, sizeof line, fp)) {
        /* Skip this logger's own report on the run before: its word
         * "failed" there would mark every later run failed too, and
         * each such run would replace the real failure's log_crash.txt
         * with a clean log. */
        if (!strncmp(line, "[LOG] previous run:", 19)) continue;
        if (strstr(line, "[LOG] close")) closed = true;
        if (line_is_failure(line)) failure = true;
    }
    fclose(fp);

    const char *fate = failure ? "failed" : closed ? "clean" : "dirty";
    path_of(dest_path, sizeof dest_path, failure ? "log_crash.txt" : "log_prev.txt");
    remove(dest_path);
    rename(log_path, dest_path);
    remove(flag_path);
    return fate;
}

static void health_append(const char *fmt, ...) {
    char path[128];
    path_of(path, sizeof path, "log_health.txt");
    FILE *fp = fopen(path, "a");
    if (!fp) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    vfprintf(fp, fmt, ap);
    va_end(ap);
    fclose(fp);
}

bool Log_Init(void) {
    LightLock_Init(&s_lock);
    LightLock_Init(&s_flushLock);
    mkdir("sdmc:/3ds", 0777);
    mkdir(PBW2_SD_DIR, 0777);
    read_mode_config();
    unsigned prev_errors = 0;
    const char *fate = rotate_previous(&prev_errors);
    s_ready = true;
    s_last_flush_tick = svcGetSystemTick();
    /* Port-over health record (health.txt): one "boot N prev=..." line
     * per boot; the line count is the boot number the previous-run
     * line reports. */
    char health_path[128];
    path_of(health_path, sizeof health_path, "health.txt");
    unsigned boots = 0;
    FILE *health = fopen(health_path, "r");
    if (health) {
        int c;
        while ((c = fgetc(health)) != EOF)
            if (c == '\n') ++boots;
        fclose(health);
    }
    health = fopen(health_path, "a");
    if (health) {
        fprintf(health, "boot %u prev=%s\n", boots + 1, fate);
        fclose(health);
    }
    /* Logger health record (log_health.txt): same event in the
     * logger vocabulary — dirty is "crash", first boot is "none". */
    const char *health_fate = !strcmp(fate, "dirty") ? "crash"
                            : !strcmp(fate, "first") ? "none" : fate;
    health_append("[boot] prev=%s prev_errors=%u mode=%s\n", health_fate, prev_errors,
                  s_verbose ? "verbose" : "quiet");
    Log_Line("3DS", "%s port log (build %d, %s, %s)", PBW2_GAME_NAME, PBW2_BUILD_NUMBER, PBW2_BUILD_COMMIT,
             __DATE__);
    Log_Line("3DS", "optimised library trees: %s (-O2; PBW2_GAME_OPT_LIBS=none = all game C at -O0)",
             PBW2_GAME_OPT_LIBS);
    Log_Line("3DS", "optimised game trees: %s (-O2; PBW2_GAME_OPT_SRC=none = src/ at -O0)",
             PBW2_GAME_OPT_SRC);
    Log_Line("LOG", "previous run: %s (boot %u)", fate, boots + 1);
    Log_Line("3DS", "logger: %s mode, %u KiB RAM ring, flush at exit/error and every ~10 s",
             s_verbose ? "verbose" : "quiet", LOG_RING_BYTES / 1024u);
    /* SD is usable when the health record accepted the boot line. */
    char path[128];
    path_of(path, sizeof path, "log_health.txt");
    FILE *probe = fopen(path, "a");
    if (probe) {
        fclose(probe);
        return true;
    }
    return false;
}

void Log_Close(void) {
    if (!s_ready) {
        return;
    }
    /* Summary and close marker bypass the quiet filter. */
    char line[LOG_LINE_MAX];
    snprintf(line, sizeof line, "[LOG] run summary: kept=%u suppressed=%u errors=%u dropped=%u",
             s_kept, s_suppressed, s_errors, s_dropped);
    LightLock_Lock(&s_lock);
    ring_store(line, strlen(line));
    ring_store("[LOG] close", strlen("[LOG] close"));
    LightLock_Unlock(&s_lock);
    unsigned dropped = s_dropped;
    Log_Flush();
    health_append("[exit] result=%s errors=%u dropped=%u\n", s_errors ? "failed" : "clean",
                  s_errors, dropped);
    s_ready = false;
}
