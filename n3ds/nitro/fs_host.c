/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Files from the staged NitroFS tree on the card:
 *   sdmc:/3ds/black2_3ds/nitrofs/   or white2_3ds
 * which is a copy of extract/<game>_us/files. The bytes are not in git.
 * Opening is by path. The ROM's archive tables are not required for that.
 * No Frigate source is copied. */
#include "nitro/fs.h"
#include "config.h"
#include "fs_prefetch.h"
#include "host.h"
#include "log.h"
#include "save_shim.h"
#include "workers.h"

#include <3ds.h>

#if defined(PBW2_WHITE2)
#define PBW2_SD_DIR "sdmc:/3ds/white2_3ds"
#else
#define PBW2_SD_DIR "sdmc:/3ds/black2_3ds"
#endif

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/lock.h>

static int s_ready;
static char s_root[96];

/* Nitro can keep many logical handles open. Keep a smaller pool of SD
 * handles so field archives leave room for audio, overlays and the log.
 * The pool must stay well under the 3DS FS service's own open-file
 * budget (shared with audio, overlays, the save and the log): a raise
 * to 32 wedged Continue on hardware (Nov 27, 2026) - the title flow
 * pinned pool handles until the FS service refused the field's first
 * archive open (a/1/2/6, zone entities) before the pool itself was
 * full, so no eviction ever ran. The emulator's host FS has no such
 * budget, which is why it never reproduced there. */
enum { SD_CACHE_SIZE = 8 };
typedef struct {
    char *path;
    FILE *fp;
    uint64_t used;
    long length; /* -1 until first measured; files never change size. */
} CachedFile;

static CachedFile s_cache[SD_CACHE_SIZE];
static uint64_t s_useCount;
__LOCK_INIT(static, s_cacheLock)

static CachedFile *find_file(const char *path) {
    for (unsigned i = 0; i < SD_CACHE_SIZE; ++i) {
        if (s_cache[i].fp && strcmp(s_cache[i].path, path) == 0) return &s_cache[i];
    }
    return NULL;
}

/* A free slot if one exists, else the LRU entry. With occupiedOnly,
 * the LRU occupied entry even when a slot is free. */
static CachedFile *cache_slot(int occupiedOnly) {
    CachedFile *lru = NULL;
    for (unsigned i = 0; i < SD_CACHE_SIZE; ++i) {
        if (!s_cache[i].fp) {
            if (!occupiedOnly) return &s_cache[i];
        } else if (!lru || s_cache[i].used < lru->used) {
            lru = &s_cache[i];
        }
    }
    return lru;
}

static void cache_evict(CachedFile *entry) {
    if (entry->fp) fclose(entry->fp);
    free(entry->path);
    *entry = (CachedFile){0};
}

static CachedFile *cache_file(const char *path) {
    CachedFile *entry = find_file(path);
    if (entry) {
        entry->used = ++s_useCount;
        return entry;
    }
    char *copy = strdup(path);
    if (!copy) return NULL;
    FILE *fp = NULL;
    for (int attempt = 0; attempt < 2 && !fp; ++attempt) {
        /* First attempt takes a free slot or evicts the LRU entry.
         * If the open is still refused, the FS service's handle
         * budget is the likely cause, so the retry evicts an
         * occupied entry to free a real handle first. A genuine
         * error (e.g. no such file) simply fails twice. */
        entry = cache_slot(attempt > 0);
        if (!entry) break;
        cache_evict(entry);
        fp = fopen(path, "rb");
    }
    if (!fp) {
        int error = errno;
        free(copy);
        errno = error;
        return NULL;
    }
    *entry = (CachedFile){copy, fp, ++s_useCount, -1};
    return entry;
}

static void root_path(void) {
    snprintf(s_root, sizeof s_root, "%s/nitrofs", PBW2_SD_DIR);
}

/* Content cache: NitroFS files are immutable at runtime, so their
 * bytes can be cached forever. 256 blocks of 32 KB (8 MB of the New
 * 3DS's 256 MB) with LRU eviction and one block of readahead -
 * archive-style access re-reads headers and directories constantly,
 * and every one of those reads used to hit the SD card. All users
 * hold s_cacheLock, like the handle cache. */
enum { BLOCK_BYTES = 32 * 1024, BLOCK_COUNT = 256 };
/* Set on a block the prefetch worker staged and the game thread
 * adopted; cleared (and counted) on the first real hit, which is
 * what makes pfUsed/pfFetched computable from a run log. */
enum { BLOCK_FLAG_PF_UNUSED = 1u };
typedef struct {
    char path[160];
    uint32_t block;
    uint32_t bytes;
    uint32_t flags;
    uint64_t used;
    uint8_t data[BLOCK_BYTES];
} ContentBlock;
static ContentBlock s_blocks[BLOCK_COUNT];
static uint64_t s_blockUse;
static uint32_t s_blockHits, s_blockFills;

/* Fill-time instrument (mining find #5, minimal form): every
 * block_fill that reaches the card accumulates its fseek+fread time
 * here, and PbW2_FsTakeFillStats drains the pair once per PERF2
 * window. Fills run on the game thread under s_cacheLock, and so
 * does the drain, so no extra synchronisation is needed. */
static uint32_t s_fillCount;
static uint64_t s_fillTicks;

/* Autopsy support (Build 30): the slowest single fill since the last
 * drain, with its path and block, so a [SPIKE] line can name the file
 * that missed instead of leaving only a fillms total. Bounded by
 * design: one record, replaced only by a slower fill. Same thread
 * and lock as the counters above. */
static char s_slowPath[160];
static uint32_t s_slowBlock;
static uint64_t s_slowTicks;

/* Per-frame fill accounting (perf round 3): the window counters
 * above cannot attribute fills to the one frame the [SPIKE] autopsy
 * names — a window's fillms may belong to any of its ~120 frames.
 * These accumulate over a single game frame and are drained by
 * LogFramePhases once per frame (game thread, same lock discipline
 * as the window pair). */
static uint32_t s_fillCountFrame;
static uint64_t s_fillTicksFrame;

/* Deferred readahead (perf round 3): block_get used to fill block+1
 * synchronously before returning, so every cache miss cost TWO card
 * reads serialized into the caller's frame — in battle, where reads
 * jump between NARC members, the second read was speculative and
 * the caller (mid-animation load) paid for it anyway. The want is
 * recorded here instead and serviced at the head of the next cached
 * read on the same file, microseconds before a sequential reader
 * actually needs the block; a random reader never pays for a block
 * it does not touch. One deep, most-recent-wins; game thread under
 * s_cacheLock, like every fill. */
static char s_raPath[160];
static uint32_t s_raBlock;
static bool s_raPending;

/* Zone prefetch hooks, defined in the prefetch section below (after
 * the cache it stages into): every successful fill is offered to
 * the learner, and a hit on an adopted-but-unused block counts the
 * prefetch as used. Both no-op cheaply while the feature is off. */
static void pf_learn(const char *path, uint32_t block, uint32_t fileSize);
static void pf_note_used(ContentBlock *slot);

void PbW2_FsTakeFillStats(uint32_t *fills, uint32_t *usec) {
    if (fills) *fills = s_fillCount;
    if (usec) *usec = (uint32_t)(s_fillTicks * 1000000ull / SYSCLOCK_ARM11);
    s_fillCount = 0;
    s_fillTicks = 0;
}

void PbW2_FsTakeFrameFillStats(uint32_t *fills, uint32_t *usec) {
    if (fills) *fills = s_fillCountFrame;
    if (usec) *usec = (uint32_t)(s_fillTicksFrame * 1000000ull / SYSCLOCK_ARM11);
    s_fillCountFrame = 0;
    s_fillTicksFrame = 0;
}

uint32_t PbW2_FsTakeSlowestFill(char *path, unsigned cap, uint32_t *block) {
    uint32_t usec = (uint32_t)(s_slowTicks * 1000000ull / SYSCLOCK_ARM11);
    if (path && cap) snprintf(path, cap, "%s", s_slowPath);
    if (block) *block = s_slowBlock;
    s_slowPath[0] = '\0';
    s_slowBlock = 0;
    s_slowTicks = 0;
    return usec;
}

static ContentBlock *block_find(const char *path, uint32_t block) {
    for (unsigned i = 0; i < BLOCK_COUNT; ++i) {
        if (s_blocks[i].bytes && s_blocks[i].block == block && strcmp(s_blocks[i].path, path) == 0) {
            s_blocks[i].used = ++s_blockUse;
            ++s_blockHits;
            pf_note_used(&s_blocks[i]);
            return &s_blocks[i];
        }
    }
    return NULL;
}

static ContentBlock *block_victim(void) {
    ContentBlock *victim = &s_blocks[0];
    for (unsigned i = 0; i < BLOCK_COUNT; ++i) {
        if (!s_blocks[i].bytes) return &s_blocks[i];
        if (s_blocks[i].used < victim->used) victim = &s_blocks[i];
    }
    return victim;
}

/* Fill one block from the file; returns NULL when the block starts
 * at or past EOF or the read fails (caller falls back to fread). */
static ContentBlock *block_fill(CachedFile *entry, const char *path, uint32_t block) {
    uint64_t start = (uint64_t)block * BLOCK_BYTES;
    if (entry->length < 0 || start >= (uint64_t)entry->length) return NULL;
    uint64_t fillStart = svcGetSystemTick();
    if (fseek(entry->fp, (long)start, SEEK_SET) != 0) return NULL;
    ContentBlock *slot = block_victim();
    size_t want = BLOCK_BYTES;
    if (start + want > (uint64_t)entry->length) want = (size_t)(entry->length - start);
    clearerr(entry->fp);
    size_t got = fread(slot->data, 1, want, entry->fp);
    uint64_t fillTicks = svcGetSystemTick() - fillStart;
    s_fillTicks += fillTicks;
    ++s_fillCount;
    s_fillTicksFrame += fillTicks;
    ++s_fillCountFrame;
    if (fillTicks > s_slowTicks) {
        s_slowTicks = fillTicks;
        s_slowBlock = block;
        snprintf(s_slowPath, sizeof s_slowPath, "%s", path);
    }
    if (!got || ferror(entry->fp)) return NULL;
    snprintf(slot->path, sizeof slot->path, "%s", path);
    slot->block = block;
    slot->bytes = (uint32_t)got;
    slot->flags = 0;
    slot->used = ++s_blockUse;
    if (++s_blockFills % 1024 == 0)
        Log_Line("FS", "content cache: %u hits, %u fills", s_blockHits, s_blockFills);
    pf_learn(path, block, (uint32_t)entry->length);
    return slot;
}

/* Presence test without block_find's LRU/hit side effects, for the
 * deferred-readahead service below. */
static bool block_present(const char *path, uint32_t block) {
    for (unsigned i = 0; i < BLOCK_COUNT; ++i) {
        if (s_blocks[i].bytes && s_blocks[i].block == block && strcmp(s_blocks[i].path, path) == 0)
            return true;
    }
    return false;
}

static ContentBlock *block_get(CachedFile *entry, const char *path, uint32_t block) {
    ContentBlock *found = block_find(path, block);
    if (found) return found;
    found = block_fill(entry, path, block);
    if (found) {
        /* Record the sequential readahead as a want instead of
         * filling it inline (see s_raPending's comment): the next
         * cached read on this file services it at its head. */
        snprintf(s_raPath, sizeof s_raPath, "%s", path);
        s_raBlock = block + 1;
        s_raPending = true;
    }
    return found;
}

/* ------------------------------------------------------------------ */
/* Zone prefetch (design: prefetch-audit.md SS2; mining find #4).     */
/* Platinum's learned stage/adopt design (romcache3ds.c in the        */
/* 3ds-platinum port), adapted to this cache:                         */
/*                                                                    */
/* - LEARN: fills during the first 4 s after a zone note are         */
/*   recorded as (file, block-range) sets per zone, with an MRU       */
/*   neighbour graph learned from observed transitions.               */
/* - STAGE: ONE worker, created once at boot via workers.c, reads     */
/*   neighbour-zone blocks into staging buffers with PRIVATE stdio    */
/*   handles — never cache_file()'s pool (the FS handle budget is     */
/*   the fifth budget; see the SD_CACHE_SIZE comment) — and only      */
/*   behind the idle-ok gates. It never takes s_cacheLock and never   */
/*   touches s_blocks. SoulSilver's per-lifecycle pfThread            */
/*   recreation (the Nov 23 reslimit-leak suspect's shape) is         */
/*   deliberately not copied.                                         */
/* - ADOPT: the game thread, the only writer of s_blocks, installs    */
/*   at most 4 staged blocks per call at the FS_ReadFile head and     */
/*   on the field-frame cadence.                                      */
/*                                                                    */
/* Memory (audit SS1.4): ZERO new arena — s_blocks is the adopt       */
/* target. New resident memory is one-time Pool C (C malloc heap):    */
/* staging data 256 KiB + zone table ~212 KiB + path table ~41 KiB,   */
/* under 0.5 MiB total, all fail-soft (any allocation failure leaves  */
/* the feature off and the game untouched). Nothing comes out of      */
/* the game's 16 MiB arena. Persistence is worker-only (temp +        */
/* rename), validated by per-file size fingerprints on load.          */
/* ------------------------------------------------------------------ */

enum {
    PF_FILES = 256,  /* path table entries */
    PF_ZONES = 1024, /* zone records, indexed by zone id */
    PF_RANGES = 32,  /* learned ranges per zone */
    PF_NEIGH = 8,    /* neighbours per zone, MRU first */
    PF_SLOTS = 8,    /* staging buffers */
    PF_BUDGET = 64,  /* staging attempts per zone entry (1/4 of the cache) */
    PF_PATH_LEN = 160, /* matches ContentBlock.path */
    PF_LEARN_MS = 4000,
    PF_QUIET_MS = 150,
    PF_SAVE_MS = 10000,
    PF_PERSIST_MS = 60000,
};

typedef struct {
    uint16_t file;
    uint16_t start;
    uint16_t count;
} PfRange;

typedef struct {
    uint8_t nRanges;
    uint8_t nNeigh;
    uint16_t neigh[PF_NEIGH];
    PfRange ranges[PF_RANGES];
} PfZone;

typedef struct {
    char path[PF_PATH_LEN];
    uint32_t size;
} PfFile;

enum { PF_SLOT_EMPTY = 0, PF_SLOT_FILLING = 1, PF_SLOT_READY = 2 };
typedef struct {
    volatile uint8_t state;
    uint16_t file;
    uint32_t block;
    uint32_t bytes;
} PfSlotMeta;

static volatile bool s_pfOn;     /* tables live + worker running: gates every entry point */
static PfZone *s_pfZones;        /* calloc, Pool C */
static PfFile *s_pfFiles;        /* calloc, Pool C */
static unsigned s_pfFileCount;
static uint8_t *s_pfStageData;   /* PF_SLOTS * BLOCK_BYTES, malloc, Pool C */
static PfSlotMeta s_pfSlots[PF_SLOTS];
__LOCK_INIT(static, s_pfLock)

static volatile int s_pfZone = -1;       /* current zone; the game thread writes */
static volatile uint64_t s_pfLearnUntil; /* learn-window deadline, ticks */
static volatile int s_pfBudget;          /* staging attempts left this zone entry */
static volatile uint64_t s_lastFsTick;   /* last FS_OpenFile/FS_ReadFile tick */
static volatile bool s_pfDirty;          /* learned table changed since persist */
static uint32_t s_pfFetched, s_pfAdopted, s_pfUsed;
static unsigned s_pfLearnedBlocks; /* blocks learned in the zone being left */
/* Attempted-this-entry list, so a bad or already-staged block cannot
 * spin the worker. Guarded by s_pfLock, like the tables. */
static uint16_t s_pfPickedFile[PF_BUDGET];
static uint32_t s_pfPickedBlock[PF_BUDGET];
static unsigned s_pfPickedCount;

static uint64_t pf_ticks(uint64_t ms) {
    return ms * (SYSCLOCK_ARM11 / 1000);
}

/* s_pfLock held (or the worker alone before s_pfOn). Find-or-add a
 * path-table entry; -1 when the table is full. */
static int pf_file_index(const char *path, uint32_t size, bool create) {
    for (unsigned i = 0; i < s_pfFileCount; ++i) {
        if (strcmp(s_pfFiles[i].path, path) == 0) {
            if (size) s_pfFiles[i].size = size;
            return (int)i;
        }
    }
    if (!create || s_pfFileCount >= PF_FILES) return -1;
    PfFile *entry = &s_pfFiles[s_pfFileCount];
    snprintf(entry->path, sizeof entry->path, "%s", path);
    entry->size = size;
    return (int)s_pfFileCount++;
}

static void pf_learn(const char *path, uint32_t block, uint32_t fileSize) {
    if (!s_pfOn || block > 0xffff || svcGetSystemTick() >= s_pfLearnUntil) return;
    int zone = s_pfZone;
    if (zone < 0 || zone >= PF_ZONES) return;
    __lock_acquire(s_pfLock);
    int file = pf_file_index(path, fileSize, true);
    if (file >= 0) {
        PfZone *rec = &s_pfZones[zone];
        /* Platinum's merge rules: extend on adjacency, record a block
         * already inside a range as learned-nothing, else append,
         * else drop. */
        bool grew = false, known = false;
        for (unsigned i = 0; i < rec->nRanges && !known; ++i) {
            PfRange *r = &rec->ranges[i];
            if (r->file != (uint16_t)file) continue;
            if ((uint32_t)r->start + r->count == block) {
                if (r->count < 0xffff) ++r->count;
                grew = known = true;
            } else if ((uint32_t)r->start == block + 1) {
                --r->start;
                if (r->count < 0xffff) ++r->count;
                grew = known = true;
            } else if (block >= r->start && block < (uint32_t)r->start + r->count) {
                known = true;
            }
        }
        if (!known && rec->nRanges < PF_RANGES) {
            PfRange *r = &rec->ranges[rec->nRanges++];
            r->file = (uint16_t)file;
            r->start = (uint16_t)block;
            r->count = 1;
            grew = true;
        }
        if (grew) {
            ++s_pfLearnedBlocks;
            s_pfDirty = true;
        }
    }
    __lock_release(s_pfLock);
}

static void pf_note_used(ContentBlock *slot) {
    if (slot->flags & BLOCK_FLAG_PF_UNUSED) {
        slot->flags &= ~BLOCK_FLAG_PF_UNUSED;
        ++s_pfUsed;
    }
}

/* s_pfLock held. MRU-push a neighbour edge. */
static void pf_neigh_add(PfZone *rec, uint16_t zone) {
    for (unsigned i = 0; i < rec->nNeigh; ++i) {
        if (rec->neigh[i] == zone) {
            memmove(&rec->neigh[1], &rec->neigh[0], i * sizeof rec->neigh[0]);
            rec->neigh[0] = zone;
            return;
        }
    }
    unsigned n = rec->nNeigh < PF_NEIGH ? rec->nNeigh + 1 : PF_NEIGH;
    memmove(&rec->neigh[1], &rec->neigh[0], (n - 1) * sizeof rec->neigh[0]);
    rec->neigh[0] = zone;
    rec->nNeigh = (uint8_t)n;
    s_pfDirty = true;
}

void PbW2_PrefetchNoteZone(int zone) {
    if (!s_pfOn || zone < 0 || zone >= PF_ZONES || zone == s_pfZone) return;
    int prev = s_pfZone;
    unsigned learnedPrev = s_pfLearnedBlocks;
    s_pfZone = zone;
    __lock_acquire(s_pfLock);
    if (prev >= 0) pf_neigh_add(&s_pfZones[prev], (uint16_t)zone);
    s_pfBudget = PF_BUDGET;
    s_pfPickedCount = 0;
    s_pfLearnedBlocks = 0;
    s_pfLearnUntil = svcGetSystemTick() + pf_ticks(PF_LEARN_MS);
    __lock_release(s_pfLock);
    /* The totals line is the kill-criteria evidence (audit SS3.4):
     * pfUsed/pfFetched after two sessions on the same loop decides
     * whether this feature lives. Log_Line is ring-buffered; the
     * game thread never writes SD here. */
    Log_Line("FS", "prefetch zone %d -> %d: learned %u blocks in zone %d; totals fetched=%u adopted=%u used=%u",
             prev, zone, learnedPrev, prev, s_pfFetched, s_pfAdopted, s_pfUsed);
}

/* Presence check without block_find's LRU/hit side effects, for the
 * adopt path. s_cacheLock held. */
static ContentBlock *block_peek(const char *path, uint32_t block) {
    for (unsigned i = 0; i < BLOCK_COUNT; ++i) {
        if (s_blocks[i].bytes && s_blocks[i].block == block && strcmp(s_blocks[i].path, path) == 0)
            return &s_blocks[i];
    }
    return NULL;
}

void PbW2_FsPrefetchAdopt(void) {
    if (!s_pfOn) return;
    bool any = false;
    for (unsigned i = 0; i < PF_SLOTS; ++i) any = any || s_pfSlots[i].state == PF_SLOT_READY;
    if (!any) return; /* the common call costs one volatile scan */
    __lock_acquire(s_cacheLock);
    unsigned consumed = 0;
    for (unsigned i = 0; i < PF_SLOTS && consumed < 4; ++i) {
        PfSlotMeta *meta = &s_pfSlots[i];
        if (meta->state != PF_SLOT_READY) continue;
        char path[PF_PATH_LEN];
        __lock_acquire(s_pfLock);
        snprintf(path, sizeof path, "%s", s_pfFiles[meta->file].path);
        __lock_release(s_pfLock);
        if (!block_peek(path, meta->block)) {
            ContentBlock *slot = block_victim();
            memcpy(slot->data, s_pfStageData + (size_t)i * BLOCK_BYTES, meta->bytes);
            snprintf(slot->path, sizeof slot->path, "%s", path);
            slot->block = meta->block;
            slot->bytes = meta->bytes;
            slot->flags = BLOCK_FLAG_PF_UNUSED;
            slot->used = ++s_blockUse;
            ++s_pfAdopted;
        }
        /* A block that arrived by other means while staged is
         * discarded here (Platinum's rule); either way the slot is
         * consumed. The fence orders the data copy before the
         * EMPTY store the worker claims from. */
        __sync_synchronize();
        meta->state = PF_SLOT_EMPTY;
        ++consumed;
    }
    __lock_release(s_cacheLock);
}

/* All four idle-ok gates (audit SS2.2): the game has not read for
 * 150 ms, no save is writing or landed within 10 s, the logger is
 * not flushing. (The fourth gate — zone unchanged — is checked
 * across the read itself in pf_stage_one.) */
static bool pf_idle_ok(void) {
    uint64_t now = svcGetSystemTick();
    if (now - s_lastFsTick < pf_ticks(PF_QUIET_MS)) return false;
    if (Save_WriteInProgress()) return false;
    if (now - Save_LastWriteTick() < pf_ticks(PF_SAVE_MS)) return false;
    if (Log_IsFlushing()) return false;
    return true;
}

/* s_pfLock held. */
static bool pf_picked(uint16_t file, uint32_t block) {
    for (unsigned i = 0; i < s_pfPickedCount; ++i) {
        if (s_pfPickedFile[i] == file && s_pfPickedBlock[i] == block) return true;
    }
    return false;
}

/* One staging step: pick the first not-yet-attempted neighbour block
 * and read it into a free staging slot with a private handle.
 * Returns true when a read was attempted (the caller sleeps less). */
static bool pf_stage_one(void) {
    if (s_pfBudget <= 0) return false;
    int zone = s_pfZone;
    if (zone < 0 || zone >= PF_ZONES) return false;
    /* The worker is the only writer of EMPTY -> FILLING, and adopt
     * only consumes READY slots, so claiming by state is safe. */
    int slot = -1;
    for (unsigned i = 0; i < PF_SLOTS; ++i) {
        if (s_pfSlots[i].state == PF_SLOT_EMPTY) {
            slot = (int)i;
            break;
        }
    }
    if (slot < 0) return false;
    uint16_t file = 0;
    uint32_t block = 0, fileSize = 0;
    char path[PF_PATH_LEN];
    bool found = false;
    __lock_acquire(s_pfLock);
    PfZone *rec = &s_pfZones[zone];
    for (unsigned n = 0; n < rec->nNeigh && !found; ++n) {
        PfZone *nz = &s_pfZones[rec->neigh[n]];
        for (unsigned r = 0; r < nz->nRanges && !found; ++r) {
            PfRange *range = &nz->ranges[r];
            for (uint32_t b = 0; b < range->count && !found; ++b) {
                uint32_t blk = (uint32_t)range->start + b;
                if (pf_picked(range->file, blk)) continue;
                /* Advisory skip of blocks already in staging (the
                 * slot metas are adopt-touched too; adopt's peek is
                 * the authoritative check). */
                bool staged = false;
                for (unsigned s = 0; s < PF_SLOTS; ++s) {
                    if (s_pfSlots[s].state != PF_SLOT_EMPTY && s_pfSlots[s].file == range->file &&
                        s_pfSlots[s].block == blk) {
                        staged = true;
                        break;
                    }
                }
                if (staged) continue;
                file = range->file;
                block = blk;
                found = true;
            }
        }
    }
    if (found) {
        if (s_pfPickedCount < PF_BUDGET) {
            s_pfPickedFile[s_pfPickedCount] = file;
            s_pfPickedBlock[s_pfPickedCount] = block;
            ++s_pfPickedCount;
        }
        snprintf(path, sizeof path, "%s", s_pfFiles[file].path);
        fileSize = s_pfFiles[file].size;
    }
    __lock_release(s_pfLock);
    if (!found) return false;
    --s_pfBudget; /* attempts are budgeted, so a bad block cannot spin us */
    PfSlotMeta *meta = &s_pfSlots[slot];
    meta->file = file;
    meta->block = block;
    meta->bytes = 0;
    __sync_synchronize();
    meta->state = PF_SLOT_FILLING;
    uint64_t start = (uint64_t)block * BLOCK_BYTES;
    size_t got = 0;
    if (fileSize && start < fileSize) {
        FILE *fp = fopen(path, "rb");
        if (fp) {
            size_t want = BLOCK_BYTES;
            if (start + want > fileSize) want = (size_t)(fileSize - start);
            if (fseek(fp, (long)start, SEEK_SET) == 0)
                got = fread(s_pfStageData + (size_t)slot * BLOCK_BYTES, 1, want, fp);
            fclose(fp);
        }
    }
    if (!got || s_pfZone != zone) {
        /* Read failed, or the zone moved on while we read (the
         * fourth gate): drop the block. */
        meta->state = PF_SLOT_EMPTY;
        return true;
    }
    meta->bytes = (uint32_t)got;
    __sync_synchronize();
    meta->state = PF_SLOT_READY;
    ++s_pfFetched;
    return true;
}

/* ---- persistence: worker-only, temp + rename (audit SS2.4) ---- */

#define PF_BIN_PATH PBW2_SD_DIR "/prefetch.bin"
#define PF_BIN_TMP PBW2_SD_DIR "/prefetch.bin.tmp"
enum { PF_BIN_MAGIC = 0x31424650 /* "PFB1" */, PF_BIN_VERSION = 1 };

static bool pf_wr(FILE *fp, const void *src, size_t n) {
    return fwrite(src, 1, n, fp) == n;
}

static bool pf_rd(FILE *fp, void *dst, size_t n) {
    return fread(dst, 1, n, fp) == n;
}

static long pf_file_size(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return -1;
    long size = fseek(fp, 0, SEEK_END) == 0 ? ftell(fp) : -1;
    fclose(fp);
    return size;
}

static void pf_persist(void) {
    /* Snapshot under the lock (two fast memcpys), write outside it:
     * the learner runs on the game thread and must never wait on
     * SD. The snapshot is a transient Pool C allocation, freed on
     * return; the resident budget in the audit is unaffected. */
    PfZone *zones = malloc(sizeof(PfZone) * PF_ZONES);
    PfFile *files = malloc(sizeof(PfFile) * PF_FILES);
    if (!zones || !files) {
        free(zones);
        free(files);
        return;
    }
    __lock_acquire(s_pfLock);
    memcpy(zones, s_pfZones, sizeof(PfZone) * PF_ZONES);
    memcpy(files, s_pfFiles, sizeof(PfFile) * PF_FILES);
    unsigned fileCount = s_pfFileCount;
    __lock_release(s_pfLock);
    uint16_t zoneCount = 0;
    for (unsigned z = 0; z < PF_ZONES; ++z) {
        if (zones[z].nRanges || zones[z].nNeigh) ++zoneCount;
    }
    FILE *fp = fopen(PF_BIN_TMP, "wb");
    bool ok = fp != NULL;
    if (ok) {
        uint32_t magic = PF_BIN_MAGIC;
        uint16_t version = PF_BIN_VERSION, fc = (uint16_t)fileCount;
        ok = pf_wr(fp, &magic, 4) && pf_wr(fp, &version, 2) && pf_wr(fp, &fc, 2) && pf_wr(fp, &zoneCount, 2);
    }
    for (unsigned i = 0; ok && i < fileCount; ++i) {
        uint16_t len = (uint16_t)strlen(files[i].path);
        ok = pf_wr(fp, &len, 2) && pf_wr(fp, &files[i].size, 4) && pf_wr(fp, files[i].path, len);
    }
    for (unsigned z = 0; ok && z < PF_ZONES; ++z) {
        if (!zones[z].nRanges && !zones[z].nNeigh) continue;
        uint16_t id = (uint16_t)z;
        ok = pf_wr(fp, &id, 2) && pf_wr(fp, &zones[z].nRanges, 1) && pf_wr(fp, &zones[z].nNeigh, 1) &&
             pf_wr(fp, zones[z].neigh, (size_t)zones[z].nNeigh * 2) &&
             pf_wr(fp, zones[z].ranges, (size_t)zones[z].nRanges * sizeof(PfRange));
    }
    if (fp) fclose(fp);
    free(zones);
    free(files);
    if (ok && rename(PF_BIN_TMP, PF_BIN_PATH) == 0) {
        s_pfDirty = false;
    } else if (fp) {
        remove(PF_BIN_TMP);
    }
}

/* Worker-only, before s_pfOn: no other thread can observe the
 * tables yet, so no lock is taken here. A bad, foreign or truncated
 * file is ignored wholesale; a file whose recorded size no longer
 * matches the staged tree loses its ranges (the builder re-stages
 * the tree between versions — sizes are its fingerprint). */
static void pf_load(void) {
    FILE *fp = fopen(PF_BIN_PATH, "rb");
    if (!fp) return;
    uint32_t magic = 0;
    uint16_t version = 0, fileCount = 0, zoneCount = 0;
    bool ok = pf_rd(fp, &magic, 4) && magic == PF_BIN_MAGIC && pf_rd(fp, &version, 2) &&
              version == PF_BIN_VERSION && pf_rd(fp, &fileCount, 2) && pf_rd(fp, &zoneCount, 2) &&
              fileCount <= PF_FILES;
    int remap[PF_FILES];
    for (unsigned i = 0; i < PF_FILES; ++i) remap[i] = -1;
    for (unsigned i = 0; ok && i < fileCount; ++i) {
        uint16_t len = 0;
        uint32_t size = 0;
        char path[PF_PATH_LEN];
        ok = pf_rd(fp, &len, 2) && pf_rd(fp, &size, 4) && len < sizeof path && pf_rd(fp, path, len);
        if (!ok) break;
        path[len] = '\0';
        if (pf_file_size(path) == (long)size) remap[i] = pf_file_index(path, size, true);
    }
    for (unsigned i = 0; ok && i < zoneCount; ++i) {
        uint16_t id = 0;
        uint8_t nRanges = 0, nNeigh = 0;
        uint16_t neigh[PF_NEIGH];
        PfRange ranges[PF_RANGES];
        ok = pf_rd(fp, &id, 2) && pf_rd(fp, &nRanges, 1) && pf_rd(fp, &nNeigh, 1) && nRanges <= PF_RANGES &&
             nNeigh <= PF_NEIGH && pf_rd(fp, neigh, (size_t)nNeigh * 2) &&
             pf_rd(fp, ranges, (size_t)nRanges * sizeof(PfRange));
        if (!ok || id >= PF_ZONES) continue;
        PfZone *rec = &s_pfZones[id];
        rec->nNeigh = nNeigh;
        memcpy(rec->neigh, neigh, (size_t)nNeigh * 2);
        for (unsigned r = 0; r < nRanges; ++r) {
            if (ranges[r].file < PF_FILES && remap[ranges[r].file] >= 0) {
                PfRange *dst = &rec->ranges[rec->nRanges++];
                *dst = ranges[r];
                dst->file = (uint16_t)remap[ranges[r].file];
            }
        }
    }
    fclose(fp);
    if (!ok) {
        memset(s_pfZones, 0, sizeof(PfZone) * PF_ZONES);
        memset(s_pfFiles, 0, sizeof(PfFile) * PF_FILES);
        s_pfFileCount = 0;
        Log_Line("FS", "zone prefetch: prefetch.bin unreadable; starting empty");
    }
}

static void pf_worker_main(void *arg) {
    Worker *worker = arg;
    s_pfZones = calloc(PF_ZONES, sizeof(PfZone));
    s_pfFiles = calloc(PF_FILES, sizeof(PfFile));
    s_pfStageData = malloc((size_t)PF_SLOTS * BLOCK_BYTES);
    if (!s_pfZones || !s_pfFiles || !s_pfStageData) {
        /* Fail-soft (audit SS1.4): the feature turns itself off and
         * the game is untouched. s_pfOn stays false, so no entry
         * point ever dereferences the tables. */
        Log_Line("FS", "zone prefetch: allocation failed; feature off");
        free(s_pfZones);
        free(s_pfFiles);
        free(s_pfStageData);
        s_pfZones = NULL;
        s_pfFiles = NULL;
        s_pfStageData = NULL;
    } else {
        pf_load();
        unsigned zonesWithData = 0;
        for (unsigned z = 0; z < PF_ZONES; ++z) {
            if (s_pfZones[z].nRanges || s_pfZones[z].nNeigh) ++zonesWithData;
        }
        Log_Line("FS", "zone prefetch: worker ready (%u files, %u zones learned)",
                 s_pfFileCount, zonesWithData);
        __sync_synchronize();
        s_pfOn = true; /* entry points open last */
    }
    uint64_t lastPersist = svcGetSystemTick();
    while (Worker_Run(worker)) {
        bool did = false;
        if (s_pfOn && pf_idle_ok()) did = pf_stage_one();
        uint64_t now = svcGetSystemTick();
        if (s_pfOn && s_pfDirty && now - lastPersist >= pf_ticks(PF_PERSIST_MS) && pf_idle_ok()) {
            pf_persist();
            lastPersist = now;
            did = true;
        }
        svcSleepThread(did ? 2000000LL : 30000000LL);
    }
}

void PbW2_PrefetchStart(void) {
    if (!PbW2_ConfigGetBool("zone_prefetch", false)) return;
    if (!Workers_Start("prefetch", pf_worker_main, 0x3F, 2, NULL)) {
        Log_Line("FS", "zone prefetch: worker refused; feature off");
    }
}

static const char *bare_path(const char *path) {
    if (!path) {
        return NULL;
    }
    if (strncmp(path, "rom:", 4) == 0) {
        path += 4;
    }
    while (*path == '/') {
        path++;
    }
    return path;
}

#if defined(PBW2_LINK_GAME)
void FSi_InitOverlay(void);
#endif

void FS_Init(u32 dma) {
    (void)dma;
    root_path();
    s_ready = 1;
#if defined(PBW2_LINK_GAME)
    FSi_InitOverlay();
#endif
}

u32 FS_TryLoadTable(void *memory, u32 size) {
    (void)memory;
    (void)size;
    /* Path opens do not need the ROM's fat/fnt. */
    return 0;
}

void FS_InitFile(FSFile *file) {
    memset(file, 0, sizeof *file);
}

BOOL FS_OpenFile(FSFile *file, const char *path) {
    const char *bare;
    char full[256];
    long end = -1;
    FS_InitFile(file);
    if (!s_ready) {
        FS_Init(0);
    }
    bare = bare_path(path);
    if (!bare || !bare[0]) {
        file->error = FS_RESULT_INVALID_PARAMETER;
        return FALSE;
    }
    if (snprintf(full, sizeof full, "%s/%s", s_root, bare) >= sizeof full) {
        file->error = FS_RESULT_INVALID_PARAMETER;
        return FALSE;
    }
    __lock_acquire(s_cacheLock);
    CachedFile *entry = cache_file(full);
    int error = entry ? 0 : errno;
    if (entry && entry->length < 0 && fseek(entry->fp, 0, SEEK_END) == 0) {
        entry->length = ftell(entry->fp);
    }
    if (entry) end = entry->length;
    __lock_release(s_cacheLock);
    if (!entry) {
        file->error = error == ENOENT ? FS_RESULT_NO_ENTRY : FS_RESULT_FAILURE;
        Log_Line("FS", "open failed: %s (errno %d)", bare, error);
        return FALSE;
    }
    if (end < 0 || end > INT32_MAX || !(file->argument = strdup(full))) {
        file->error = FS_RESULT_FAILURE;
        return FALSE;
    }
    file->body.file.bottom = (s32)end;
    file->prop = &file->body;
    file->stat = FS_FILE_STATUS_IS_FILE;
    file->error = FS_RESULT_SUCCESS;
    s_lastFsTick = svcGetSystemTick();
    return TRUE;
}

s32 FS_ReadFile(FSFile *file, void *dest, s32 size) {
    if (!file || !FS_IsFile(file) || size < 0 || (size > 0 && !dest)) {
        if (file) {
            file->error = FS_RESULT_INVALID_PARAMETER;
        }
        return -1;
    }
    FSFileRange *range = &file->body.file;
    s32 remaining = range->bottom - range->position;
    if (size > remaining) {
        size = remaining;
    }
    file->error = FS_RESULT_SUCCESS;
    if (size == 0) {
        return 0;
    }
    /* Exit-path breadcrumb + park point (round 2): a game thread in
     * a long load (zone entry, overlay chain) can spend seconds
     * calling reads back to back without returning to the frame
     * loop's waits. Stamp the phase and check the park here, at the
     * head of the read — before the cache lock below is taken, so a
     * parked thread never holds it. One atomic load per read during
     * play. */
    Pbw2_HostGamePhaseSet(PBW2_PHASE_FS_READ);
    Pbw2_HostParkPoint();
    if (file->argument) {
        /* Adopt staged prefetch blocks before serving the read
         * (Platinum adopts at the head of its read path), and stamp
         * the FS activity the staging gates watch. Both no-op
         * cheaply while the feature is off. */
        PbW2_FsPrefetchAdopt();
        s_lastFsTick = svcGetSystemTick();
        __lock_acquire(s_cacheLock);
        /* One-entry memo: reads are heavily sequential on one file,
         * so the last resolved handle is usually this one. The check
         * anchors on the live entry's own path string - an evicted
         * or reused slot simply fails the compare. */
        static CachedFile *memo;
        CachedFile *entry = NULL;
        if (memo && memo->fp && strcmp(memo->path, file->argument) == 0) {
            entry = memo;
            entry->used = ++s_useCount;
        } else {
            entry = cache_file(file->argument);
            if (entry) memo = entry;
        }
        if (!entry) {
            __lock_release(s_cacheLock);
            file->error = FS_RESULT_FAILURE;
            return -1;
        }
        /* Service the deferred readahead want (perf round 3): a
         * miss on this file during the previous read asked for the
         * next block; fill it now, at this read's head, if it is
         * still uncached. A want left by a different file is simply
         * dropped — the readahead was speculative. */
        if (s_raPending) {
            bool sameFile = strcmp(s_raPath, file->argument) == 0;
            uint32_t want = s_raBlock;
            s_raPending = false;
            if (sameFile && entry->length >= 0 && !block_present(file->argument, want))
                block_fill(entry, file->argument, want);
        }
        /* Serve from the content cache when the length is known;
         * any block that cannot be filled falls back to fread for
         * the remainder of the read. */
        s32 done = 0;
        if (entry->length >= 0 && strlen(file->argument) < sizeof ((ContentBlock *)0)->path) {
            while (done < size) {
                uint32_t at = (uint32_t)(range->position + done);
                ContentBlock *block = block_get(entry, file->argument, at / BLOCK_BYTES);
                if (!block) break;
                unsigned offset = at % BLOCK_BYTES;
                if (offset >= block->bytes) break;
                unsigned chunk = block->bytes - offset;
                if (chunk > (unsigned)(size - done)) chunk = (unsigned)(size - done);
                memcpy((u8 *)dest + done, block->data + offset, chunk);
                done += (s32)chunk;
            }
        }
        if (done < size) {
            if (fseek(entry->fp, range->position + done, SEEK_SET) != 0) {
                __lock_release(s_cacheLock);
                file->error = FS_RESULT_FAILURE;
                range->position += done;
                return done ? done : -1;
            }
            clearerr(entry->fp);
            s32 rest = (s32)fread((u8 *)dest + done, 1, (size_t)(size - done), entry->fp);
            if (ferror(entry->fp)) file->error = FS_RESULT_FAILURE;
            done += rest;
        }
        size = done;
        __lock_release(s_cacheLock);
    } else {
        /* Memory files borrow their bytes for the lifetime of the handle. */
        const u8 *bytes = file->arg.readFile.buffer;
        memmove(dest, bytes + range->position, (size_t)size);
    }
    range->position += size;
    return size;
}

BOOL FS_SeekFile(FSFile *file, s32 offset, FSSeekFileMode whence) {
    if (!file || !FS_IsFile(file)) {
        return FALSE;
    }
    FSFileRange *range = &file->body.file;
    s64 position = offset;
    if (whence == FS_SEEK_END) {
        position += range->bottom;
    } else if (whence != FS_SEEK_SET) {
        position += range->position;
    }
    if (position < 0 || position > range->bottom) {
        file->error = FS_RESULT_INVALID_PARAMETER;
        return FALSE;
    }
    range->position = (s32)position;
    file->error = FS_RESULT_SUCCESS;
    return TRUE;
}

BOOL FS_CloseFile(FSFile *file) {
    if (!file || !FS_IsFile(file)) {
        return FALSE;
    }
    free(file->argument);
    FS_InitFile(file);
    file->error = FS_RESULT_SUCCESS;
    return TRUE;
}

u32 FS_GetFileLength(FSFile *file) {
    return file && FS_IsFile(file) ? (u32)file->body.file.bottom : 0;
}

u32 FS_GetLength(FSFile *file) {
    return FS_GetFileLength(file);
}

u32 FS_GetFilePosition(FSFile *file) {
    return file && FS_IsFile(file) ? (u32)file->body.file.position : 0;
}

BOOL FS_CreateFileFromMemory(FSFile *file, void *data, u32 size) {
    FS_InitFile(file);
    if ((data == NULL && size != 0) || size > INT32_MAX) {
        file->error = FS_RESULT_INVALID_PARAMETER;
        return FALSE;
    }
    file->arg.readFile.buffer = data;
    file->body.file.bottom = (s32)size;
    file->prop = &file->body;
    file->stat = FS_FILE_STATUS_IS_FILE;
    file->error = FS_RESULT_SUCCESS;
    return TRUE;
}

int pbw2_fs_probe(u32 *size_out) {
    FSFile file;
    BOOL ok;
    if (!s_ready) {
        FS_Init(0);
    }
    ok = FS_OpenFile(&file, "a/0/0/2");
    if (!ok) {
        if (size_out) {
            *size_out = 0;
        }
        return 0;
    }
    if (size_out) {
        *size_out = FS_GetLength(&file);
    }
    FS_CloseFile(&file);
    return 1;
}
