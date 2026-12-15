/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PBW2_LOG_H
#define PBW2_LOG_H

#include <stdbool.h>

/* RAM-buffered logger. Log_Line/Log_Error never touch the SD card: lines
 * are formatted once into a 1 MB ring buffer in memory and reach log.txt
 * only at flush points (clean exit, an error line, an overlay-load safe
 * point when the ring is half full, or the ring approaching full). A
 * hardware test run therefore pays zero SD I/O and zero per-line stdio
 * cost during gameplay.
 *
 * Mode comes from logger.cfg in the game dir ("mode=quiet" or
 * "mode=verbose"). Default is quiet on hardware builds and verbose on
 * emulator test builds (PBW2_NO_SPEEDUP), so the tester's flow is
 * unchanged. Quiet keeps errors, boot/exit markers and the PERF summary
 * lines; everything else is counted and reported in one summary line at
 * close instead of being written. */

/* True when the SD log target is usable. Rotates the previous run's
 * log.txt (to log_crash.txt when that run failed — flag or failure
 * keyword outside the "[LOG] previous run:" line — else log_prev.txt) and appends this boot's line to both
 * health.txt ("boot N prev=...") and log_health.txt. */
bool Log_Init(void);
/* Flush, write the close marker and the run's health record. */
void Log_Close(void);
/* Drain the ring buffer to log.txt now. Cold paths only. */
void Log_Flush(void);
/* True while a flush is writing to the card. Advisory signal for
 * background SD users (zone prefetch) to defer their own reads. */
bool Log_IsFlushing(void);
/* Flush when the ring is at least half full. Called from overlay
 * loads on the game thread — a moment the game is already reading the
 * card. Build 13 split the time-based drip out of this function (see
 * Log_DripFlush): the drip was the only game-visible host-behavior
 * change in the Build 10-12 window that regressed battles, so the
 * game thread is back to Build 9 flush semantics. */
void Log_SafePoint(void);
/* Time-based drip: flush a non-empty ring when ~10 s have passed
 * since the last flush. Host main loop only (once per frame; the tick
 * check keeps it to one comparison on frames that do not flush), so a
 * run that never exits cleanly still leaves a log.txt behind without
 * the game thread ever doing time-based SD I/O. */
void Log_DripFlush(void);
/* Off-thread drip (io worker, core 2): call every worker poll. The
 * first call hands every time/threshold flush to the worker; from then
 * on Log_DripFlush, Log_SafePoint and the near-full intake path only
 * ask for a flush. Cold-path flushes stay synchronous. */
void Log_WorkerDrip(void);
/* The io worker is stopping: flushing returns to the old callers. */
void Log_WorkerDripEnd(void);
bool Log_Verbose(void);

void Log_Line(const char *tag, const char *fmt, ...);
/* An error line: always kept in both modes, marks the run failed (so
 * its log is preserved as log_crash.txt at the next boot even when the
 * run exits clean), and flushes the ring immediately so a following
 * hard crash cannot take the log with it. Cold paths only. */
void Log_Error(const char *tag, const char *fmt, ...);

#endif
