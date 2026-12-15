/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PBW2_WORKERS_H
#define PBW2_WORKERS_H

#include <3ds.h>
#include <stdbool.h>

typedef struct Worker Worker;

/* Starts a worker. On New 3DS, audio and IO use core 2. If that core is
 * refused, the worker is created on core 0 and the log says so. */
bool Workers_Start(const char *name, ThreadFunc fn, int prio, int core, Worker **out);
/* The same, with its own stack size (Workers_Start uses 32 KiB). */
bool Workers_StartStack(const char *name, ThreadFunc fn, int prio, int core, size_t stack, Worker **out);
bool Worker_Run(Worker *worker);
void Workers_Shutdown(void);
int Workers_Count(void);

/* Which CPU core each thread runs on (setting core_layout, read once at
 * the first call; it takes effect at the next launch).
 *   0 CLASSIC:     game thread on core 3; the 3D worker and every other
 *                  helper on core 2. The layout of every build to 110.
 *   1 GAME CORE 2: game thread alone on core 2; the 3D worker and the
 *                  audio worker on core 0 (below the present loop); the
 *                  other helpers on core 3, the core the 3DS system shares. */
int Workers_CoreLayout(void);
int Workers_GameCore(void);
int Workers_HelperCore(void);
int Workers_G3Core(void);
/* The audio worker's core: the 3D worker's core in both layouts (core 2
 * CLASSIC, core 0 GAME CORE 2), never core 3, which the 3DS system
 * shares (build 117: audio blocks up to 23 ms late there, against
 * 1-2 ms on core 2). */
int Workers_AudioCore(void);

#endif
