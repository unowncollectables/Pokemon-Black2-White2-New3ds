/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PBW2_FS_PREFETCH_H
#define PBW2_FS_PREFETCH_H

#include <stdint.h>

/* Zone prefetch + FS fill instrumentation (design:
 * ~/workspace/b2w2-3ds-port/prefetch-audit.md). The implementation
 * lives in fs_host.c, beside the content cache it stages into. */

/* PERF-window fill accounting: returns the number of content-cache
 * block fills that reached the SD card and their total fseek+fread
 * time since the previous call, and resets both. This is mining
 * find #5's fill-time instrument in minimal form: without it, no
 * prefetch effect (or regression) is measurable from a run log.
 * Game thread only (fills happen on the game thread). */
void PbW2_FsTakeFillStats(uint32_t *fills, uint32_t *usec);

/* Per-frame fill accounting (perf round 3): like the window pair
 * above, but drained once per game frame by LogFramePhases so the
 * [SPIKE] autopsy can split the worst frame's own update time into
 * card stall vs game CPU. Game thread only. */
void PbW2_FsTakeFrameFillStats(uint32_t *fills, uint32_t *usec);

/* Autopsy support (Build 30): drains the slowest-single-fill record
 * kept beside the counters above. Copies the fill's path into the
 * caller's buffer (truncated to cap) and its block number out, and
 * returns the fill's fseek+fread time in microseconds (0 when no
 * fill happened since the previous drain). Game thread only. */
/* Update split (upd_prof.h): FS_ReadFile calls, bytes and wall time
 * since the previous call, cache hits included; resets all three.
 * Drained once per game frame by LogFramePhases. */
void PbW2_FsTakeFrameReadStats(uint32_t *calls, uint32_t *bytes, uint32_t *usec);

uint32_t PbW2_FsTakeSlowestFill(char *path, unsigned cap, uint32_t *block);

/* Shell boot, after Settings_Init and the other workers: starts the
 * prefetch worker iff the zone_prefetch config key is on. When the
 * key is off this returns before any allocation or thread exists,
 * and the two entry points below stay inert. */
void PbW2_PrefetchStart(void);

/* Game thread, once per field frame beside PbW2_FollowerPublish:
 * publish-only zone note. Change-detected inside; on a change it
 * records the neighbour edge, opens the 4 s learn window, resets
 * the staging budget and logs the fetched/adopted/used totals. */
void PbW2_PrefetchNoteZone(int zone);

/* Game thread: install at most 4 staged blocks into the content
 * cache. Called at the FS_ReadFile head and on the field-frame
 * cadence beside the zone note. */
void PbW2_FsPrefetchAdopt(void);

#endif
