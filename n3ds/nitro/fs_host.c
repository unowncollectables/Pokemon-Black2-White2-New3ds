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

/* File lengths by path, kept apart from the 8-handle pool above.
 * NitroFS files never change size, so once a file's length is known
 * FS_OpenFile needs no SD handle, and a read served whole from the
 * content cache needs none either (fs_read_file_body's fast path).
 * The field touches more archives than the pool holds, so before this
 * a re-open or a cached read of an evicted file paid an fopen on the
 * card (several ms each on hardware; 10 to 20 per zone swap and map
 * load). Round-robin replacement, s_cacheLock held. */
enum { LENGTH_MEMO_SIZE = 256 };
static struct {
    char *path;
    long length;
} s_lengthMemo[LENGTH_MEMO_SIZE];
static unsigned s_lengthMemoNext;

static long length_memo_find(const char *path) {
    for (unsigned i = 0; i < LENGTH_MEMO_SIZE; ++i) {
        if (s_lengthMemo[i].path && strcmp(s_lengthMemo[i].path, path) == 0) return s_lengthMemo[i].length;
    }
    return -1;
}

static void length_memo_add(const char *path, long length) {
    char *copy = strdup(path);
    if (!copy) return;
    unsigned i = s_lengthMemoNext++ % LENGTH_MEMO_SIZE;
    free(s_lengthMemo[i].path);
    s_lengthMemo[i].path = copy;
    s_lengthMemo[i].length = length;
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
 * 3DS's 256 MB) with LRU eviction - archive-style access re-reads
 * headers and directories constantly, and every one of those reads
 * used to hit the SD card. Misses covering multiple blocks are grouped in
 * one card read (block_fill_run, below). All users hold
 * s_cacheLock, like the handle cache. */
enum { BLOCK_BYTES = 32 * 1024, BLOCK_COUNT = 256, BLOCK_BUCKETS = 512 };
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
    uint32_t hash;
    uint16_t next;
} ContentBlock;
static ContentBlock s_blocks[BLOCK_COUNT];
static uint8_t s_blockData[BLOCK_COUNT][BLOCK_BYTES];
/* A link is the slot index plus one; zero ends a chain. */
static uint16_t s_blockBuckets[BLOCK_BUCKETS];
static uint64_t s_blockUse;
static uint32_t s_blockHits, s_blockFills;

/* Fill-time instrument (mining find #5, minimal form): every
 * block_fill that reaches the card accumulates its fseek+fread time
 * here, and PbW2_FsTakeFillStats drains the pair once per PERF2
 * window. Keep profiling state per caller so concurrent audio or
 * loader traffic cannot enter a game frame's totals. */
static __thread uint32_t s_fillCount;
static __thread uint64_t s_fillTicks;

/* One slowest SD read per caller, drained at each frame boundary. */
static __thread PbW2_FsFillInfo s_slowFill;
static __thread uint64_t s_slowTicks;

/* Per-frame fill accounting (perf round 3): the window counters
 * above cannot attribute fills to the one frame the [SPIKE] autopsy
 * names — a window's fillms may belong to any of its ~120 frames.
 * These accumulate over a single game frame and are drained by
 * LogFramePhases once per frame on the game thread. */
static __thread uint32_t s_fillCountFrame;
static __thread uint64_t s_fillTicksFrame;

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

void PbW2_FsTakeFrameSlowestFill(PbW2_FsFillInfo *fill) {
    if (fill) {
        if (s_slowTicks) {
            *fill = s_slowFill;
            fill->usec = (uint32_t)(s_slowTicks * 1000000ull / SYSCLOCK_ARM11);
        } else {
            *fill = (PbW2_FsFillInfo){0};
        }
    }
    s_slowTicks = 0;
}

static void block_note_fill(const char *path, uint32_t block, uint32_t bytes, uint32_t count, uint64_t ticks) {
    s_fillTicks += ticks;
    s_fillCount += count;
    s_fillTicksFrame += ticks;
    s_fillCountFrame += count;
    if (ticks > s_slowTicks) {
        s_slowTicks = ticks;
        s_slowFill.block = block;
        s_slowFill.bytes = bytes;
        snprintf(s_slowFill.path, sizeof s_slowFill.path, "%s", path);
    }
}

static uint32_t block_hash(const char *path, uint32_t block) {
    uint32_t hash = 2166136261u;
    for (const unsigned char *p = (const unsigned char *)path; *p; ++p)
        hash = (hash ^ *p) * 16777619u;
    return (hash ^ block) * 16777619u;
}

static uint8_t *block_data(const ContentBlock *slot) {
    return s_blockData[slot - s_blocks];
}

/* All index accesses hold s_cacheLock. A full key comparison keeps
 * paths and block numbers distinct even when their hashes collide. */
static ContentBlock *block_peek(const char *path, uint32_t block) {
    uint32_t hash = block_hash(path, block);
    for (uint16_t link = s_blockBuckets[hash % BLOCK_BUCKETS]; link;) {
        ContentBlock *slot = &s_blocks[link - 1];
        if (slot->hash == hash && slot->block == block && strcmp(slot->path, path) == 0) return slot;
        link = slot->next;
    }
    return NULL;
}

static void block_invalidate(ContentBlock *slot) {
    if (!slot->bytes) return;
    uint16_t index = (uint16_t)(slot - s_blocks + 1);
    uint16_t *link = &s_blockBuckets[slot->hash % BLOCK_BUCKETS];
    while (*link != index) link = &s_blocks[*link - 1].next;
    *link = slot->next;
    slot->bytes = 0;
}

static void block_install(ContentBlock *slot, const char *path, uint32_t block, uint32_t bytes, uint32_t flags) {
    block_invalidate(slot);
    snprintf(slot->path, sizeof slot->path, "%s", path);
    slot->block = block;
    slot->bytes = bytes;
    slot->flags = flags;
    slot->used = ++s_blockUse;
    slot->hash = block_hash(path, block);
    uint16_t *bucket = &s_blockBuckets[slot->hash % BLOCK_BUCKETS];
    slot->next = *bucket;
    *bucket = (uint16_t)(slot - s_blocks + 1);
}

static ContentBlock *block_find(const char *path, uint32_t block) {
    ContentBlock *slot = block_peek(path, block);
    if (!slot) return NULL;
    slot->used = ++s_blockUse;
    ++s_blockHits;
    pf_note_used(slot);
    return slot;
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
    /* A failed read can have overwritten part of the old block. */
    block_invalidate(slot);
    size_t got = fread(block_data(slot), 1, want, entry->fp);
    block_note_fill(path, block, (uint32_t)got, 1, svcGetSystemTick() - fillStart);
    if (got != want || ferror(entry->fp)) return NULL;
    block_install(slot, path, block, (uint32_t)got, 0);
    if (++s_blockFills % 1024 == 0)
        Log_Line("FS", "content cache: %u hits, %u fills", s_blockHits, s_blockFills);
    pf_learn(path, block, (uint32_t)entry->length);
    return slot;
}

/* Coalesce only blocks the current reader needs, in runs of up to
 * 512 KiB. A short NARC member or stream read can otherwise look like
 * a continuing sequential run and pay for up to 16 blocks on the
 * game thread. The zone worker can still fetch ahead independently. */
enum { RA_MAX_BLOCKS = 16 };
static uint8_t *s_raBuf;
static int s_raCfg = -1;

static bool ra_enabled(void) {
    if (s_raCfg < 0) {
        s_raCfg = PbW2_ConfigGetBool("fs_readahead", true) ? 1 : 0;
        Log_Line("FS", "fs_readahead=%d (demand-only run fills: up to %u blocks / %u KiB in one card read)",
                 s_raCfg, RA_MAX_BLOCKS, RA_MAX_BLOCKS * BLOCK_BYTES / 1024);
    }
    return s_raCfg != 0;
}

static uint8_t *ra_buf(void) {
    if (!s_raBuf) {
        s_raBuf = malloc((size_t)RA_MAX_BLOCKS * BLOCK_BYTES);
        if (!s_raBuf) {
            /* Fail-soft: no scratch, no runs; single fills forever,
             * exactly the old path. */
            s_raCfg = 0;
            Log_Line("FS", "fs_readahead: run buffer allocation failed; single fills");
        }
    }
    return s_raBuf;
}

/* Read a contiguous run into scratch before installing complete blocks. */
static ContentBlock *block_fill_run(CachedFile *entry, const char *path, uint32_t block, uint32_t needBlocks) {
    uint8_t *buf = needBlocks > 1 && ra_enabled() ? ra_buf() : NULL;
    if (!buf) return block_fill(entry, path, block);
    uint64_t start = (uint64_t)block * BLOCK_BYTES;
    if (entry->length < 0 || start >= (uint64_t)entry->length) return NULL;
    uint32_t maxBlock = (uint32_t)(((uint64_t)entry->length + BLOCK_BYTES - 1) / BLOCK_BYTES);
    uint32_t run = needBlocks;
    if (run > RA_MAX_BLOCKS) run = RA_MAX_BLOCKS;
    if (run > maxBlock - block) run = maxBlock - block;
    /* Stop at the first block already resident: re-reading it would
     * waste the card and evict colder blocks for nothing. */
    uint32_t k = 0;
    while (k < run && !block_peek(path, block + k)) ++k;
    if (!k) return NULL; /* unreachable: `block` itself just missed */
    size_t want = (size_t)k * BLOCK_BYTES;
    if (start + want > (uint64_t)entry->length) want = (size_t)(entry->length - start);
    uint64_t fillStart = svcGetSystemTick();
    if (fseek(entry->fp, (long)start, SEEK_SET) != 0) return NULL;
    clearerr(entry->fp);
    size_t got = fread(buf, 1, want, entry->fp);
    uint64_t fillTicks = svcGetSystemTick() - fillStart;
    if (!got || ferror(entry->fp)) return NULL;
    uint32_t whole = (uint32_t)(got / BLOCK_BYTES);
    if ((got % BLOCK_BYTES) && start + got >= (uint64_t)entry->length) ++whole; /* short EOF tail block */
    if (!whole) return NULL;
    if (whole > k) whole = k;
    block_note_fill(path, block, (uint32_t)got, whole, fillTicks);
    ContentBlock *first = NULL;
    for (uint32_t i = 0; i < whole; ++i) {
        ContentBlock *slot = block_victim();
        uint64_t bstart = (uint64_t)(block + i) * BLOCK_BYTES;
        size_t bytes = BLOCK_BYTES;
        if (bstart + bytes > (uint64_t)entry->length) bytes = (size_t)(entry->length - bstart);
        memcpy(block_data(slot), buf + (size_t)i * BLOCK_BYTES, bytes);
        block_install(slot, path, block + i, (uint32_t)bytes, 0);
        if (!i) first = slot;
        pf_learn(path, block + i, (uint32_t)entry->length);
    }
    uint32_t fillsBefore = s_blockFills;
    s_blockFills += whole;
    if (s_blockFills / 1024 != fillsBefore / 1024)
        Log_Line("FS", "content cache: %u hits, %u fills", s_blockHits, s_blockFills);
    return first;
}

static ContentBlock *block_get(CachedFile *entry, const char *path, uint32_t block, uint32_t needBlocks) {
    ContentBlock *found = block_find(path, block);
    return found ? found : block_fill_run(entry, path, block, needBlocks);
}

/* ------------------------------------------------------------------ */
/* Zone prefetch (design: prefetch-audit.md SS2; mining find #4).     */
/* Platinum's learned stage/adopt design (romcache3ds.c in the        */
/* 3ds-platinum port), adapted to this cache. ss-perf-mining added     */
/* SoulSilver romcache's two later refinements: the battle             */
/* pseudo-zone (miss ring filed at battle start, served first) and     */
/* the worker's resident-block skip + persistent handle.               */
/*                                                                    */
/* - LEARN: initial loads and up to eight later small-file misses    */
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

/* Battle pseudo-zone (ss-perf-mining; SoulSilver romcache3ds.c's
 * BZ): zone id PF_ZONES-1 is reserved — never a real field zone
 * (Gen 5 zone ids stay far below it) — and holds the block ranges
 * battles stream, filed from the always-on miss ring at battle
 * start so the worker can fetch them during field idle time ahead
 * of the NEXT encounter. It persists in prefetch.bin like any
 * other zone and is served first by the worker. */
enum { PF_BATTLE_ZONE = PF_ZONES - 1, PF_RING = 64, PF_BATTLE_WINDOW_MS = 3000 };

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
static unsigned s_pfLateBlocks; /* small files first used after map entry */
static unsigned s_pfLearnedBlocks; /* blocks learned in the zone being left */
/* Miss ring (guarded by s_pfLock): every fill while the feature is
 * on, learn window or not — the battle pseudo-zone's raw material.
 * SoulSilver keeps the identical always-on ring. */
static struct {
    uint16_t file;
    uint32_t block;
    uint64_t tick;
} s_pfRing[PF_RING];
static unsigned s_pfRingN;
static bool s_pfWasBattle; /* game thread: last filed battle state */
/* The worker's one private SD handle, kept across staging steps
 * (SoulSilver's worker keeps its FILE* too). Worker-only. */
static FILE *s_pfFp;
static char s_pfFpPath[PF_PATH_LEN];
/* Attempted-this-entry list, so a bad or already-staged block cannot
 * spin the worker. Guarded by s_pfLock, like the tables. */
/* Boot prefetch (SoulSilver romcache3ds.c "lastzone.bin", perf pass
 * 2026-11-14): the worker only stages NEIGHBOURS of the current zone,
 * and there is no current zone until the first map loads, so the
 * first map entry after boot always streams from SD. lastzone.bin
 * (2 bytes) remembers the zone the last session was in; until the
 * first zone note the worker stages THAT zone's own learned blocks,
 * then the battle pseudo-zone, during the title screen's idle time.
 * Config key boot_prefetch (SYSTEM tab), default on; it needs
 * zone_prefetch on. Budget: no new memory (the same 8 staging slots
 * and s_blocks adopt target), the same PF_BUDGET of 64 attempts
 * (1/4 of the cache) a zone entry gets, the same idle gates, and the
 * worker's one private handle; lastzone.bin is written worker-only
 * (temp + rename) at most once a minute, only when the zone changed. */
#define PF_LZ_PATH PBW2_SD_DIR "/lastzone.bin"
#define PF_LZ_TMP PBW2_SD_DIR "/lastzone.bin.tmp"
static volatile int s_pfStartZone = -1; /* worker-written before s_pfOn */
static int s_pfLzSaved = -1;            /* worker-only */
static unsigned s_pfBootFetched;        /* staged while in boot mode */
/* grok/fs47-fixes: sized past PF_BUDGET because already-resident
 * blocks are now recorded here too (they are skipped outside
 * s_pfLock, see pf_stage_one), so they are never re-scanned. */
enum { PF_PICKED_MAX = 512 };
static uint16_t s_pfPickedFile[PF_PICKED_MAX];
static uint32_t s_pfPickedBlock[PF_PICKED_MAX];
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

/* s_pfLock held. Platinum's merge rules: extend on adjacency,
 * record a block already inside a range as learned-nothing, else
 * append, else drop. Returns true when the zone's set grew. */
static bool pf_range_add(PfZone *rec, int file, uint32_t block) {
    if (block > 0xffff) return false;
    for (unsigned i = 0; i < rec->nRanges; ++i) {
        PfRange *r = &rec->ranges[i];
        if (r->file != (uint16_t)file) continue;
        if ((uint32_t)r->start + r->count == block) {
            if (r->count < 0xffff) ++r->count;
            return true;
        }
        if ((uint32_t)r->start == block + 1) {
            --r->start;
            if (r->count < 0xffff) ++r->count;
            return true;
        }
        if (block >= r->start && block < (uint32_t)r->start + r->count) return false;
    }
    if (rec->nRanges >= PF_RANGES) return false;
    PfRange *r = &rec->ranges[rec->nRanges++];
    r->file = (uint16_t)file;
    r->start = (uint16_t)block;
    r->count = 1;
    return true;
}

static void pf_learn(const char *path, uint32_t block, uint32_t fileSize) {
    if (!s_pfOn || block > 0xffff) return;
    __lock_acquire(s_pfLock);
    int file = pf_file_index(path, fileSize, true);
    if (file >= 0) {
        /* The miss ring is fed by EVERY fill, learn window or not:
         * it is the battle pseudo-zone's raw material. (This also
         * means path-table entries are now created outside the
         * learn window; the table is capped and a full table simply
         * stops learning, as before.) */
        unsigned ri = s_pfRingN++ % PF_RING;
        s_pfRing[ri].file = (uint16_t)file;
        s_pfRing[ri].block = block;
        s_pfRing[ri].tick = svcGetSystemTick();
        int zone = s_pfZone;
        /* Small event archives can first be touched well after arrival.
         * Keep their misses in the existing neighbour budget for next
         * time, without teaching the zone about large audio streams. */
        bool late = s_pfRing[ri].tick >= s_pfLearnUntil;
        if (zone >= 0 && zone < PF_ZONES && zone != PF_BATTLE_ZONE &&
            (!late || (fileSize <= 2 * BLOCK_BYTES && s_pfLateBlocks < 8 && !s_pfWasBattle)) &&
            pf_range_add(&s_pfZones[zone], file, block)) {
            if (late) ++s_pfLateBlocks;
            ++s_pfLearnedBlocks;
            s_pfDirty = true;
        }
    }
    __lock_release(s_pfLock);
}

/* Game thread (from PbW2_FsPrefetchAdopt, which runs at every
 * FS_ReadFile head and on the field-frame cadence): on the rising
 * edge of the battle bracket, file the last PF_BATTLE_WINDOW_MS of
 * fills under the battle pseudo-zone — those are the blocks the
 * battle that just started had to stream (its intro loads land
 * inside the window) — so the worker keeps them resident for the
 * next encounter. SoulSilver files the identical ring at the
 * identical moment (battleLearn in romcache3ds.c). */
#if defined(PBW2_LINK_GAME)
extern bool PbW2_G3RasterInBattle(void);
#else
/* The default shell links no rasterizer and never battles. */
static bool PbW2_G3RasterInBattle(void) { return false; }
#endif
static void pf_battle_file(void) {
    bool inBattle = PbW2_G3RasterInBattle();
    if (inBattle == s_pfWasBattle) return;
    s_pfWasBattle = inBattle;
    if (!inBattle) return;
    uint64_t now = svcGetSystemTick();
    uint64_t window = pf_ticks(PF_BATTLE_WINDOW_MS);
    unsigned filed = 0, ranges;
    __lock_acquire(s_pfLock);
    unsigned n = s_pfRingN < PF_RING ? s_pfRingN : PF_RING;
    for (unsigned i = 0; i < n; ++i) {
        unsigned idx = (s_pfRingN - 1 - i) % PF_RING;
        if (now - s_pfRing[idx].tick > window) continue;
        if (pf_range_add(&s_pfZones[PF_BATTLE_ZONE], s_pfRing[idx].file, s_pfRing[idx].block)) {
            ++filed;
            s_pfDirty = true;
        }
    }
    ranges = s_pfZones[PF_BATTLE_ZONE].nRanges;
    __lock_release(s_pfLock);
    Log_Line("FS", "prefetch battle start: %u recent fills filed, battle zone %u ranges", filed, ranges);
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
    if (!s_pfOn || zone < 0 || zone >= PF_ZONES || zone == PF_BATTLE_ZONE || zone == s_pfZone) return;
    int prev = s_pfZone;
    if (prev < 0 && s_pfStartZone >= 0) {
        /* First zone after boot: boot mode ends here. The verdict
         * evidence is whether the session really resumed in the
         * remembered zone, and how much the title screen staged. */
        Log_Line("FS", "boot prefetch: first zone %d (remembered %d, %s); %u blocks staged at boot, totals adopted=%u used=%u",
                 zone, s_pfStartZone, zone == s_pfStartZone ? "match" : "miss", s_pfBootFetched, s_pfAdopted,
                 s_pfUsed);
    }
    __lock_acquire(s_pfLock);
    unsigned learnedPrev = s_pfLearnedBlocks;
    s_pfZone = zone;
    s_pfLateBlocks = 0;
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

void PbW2_FsPrefetchAdopt(void) {
    if (!s_pfOn) return;
    pf_battle_file();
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
        uint32_t length = s_pfFiles[meta->file].size;
        __lock_release(s_pfLock);
        /* pf_load checks persisted sizes on this card. Live sizes come
         * from cache_file. Reuse that result so an adopted block can
         * satisfy the first open without an SD seek on the game thread. */
        if (length && length <= INT32_MAX && length_memo_find(path) < 0)
            length_memo_add(path, (long)length);
        if (!block_peek(path, meta->block)) {
            ContentBlock *slot = block_victim();
            memcpy(block_data(slot), s_pfStageData + (size_t)i * BLOCK_BYTES, meta->bytes);
            block_install(slot, path, meta->block, meta->bytes, BLOCK_FLAG_PF_UNUSED);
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

/* s_pfLock held. First stageable block of one zone's learned set:
 * not attempted this entry, not already in staging, and — the test
 * SoulSilver's worker makes (slotOf[b] < 0) that this port was
 * missing — not already resident in the content cache. Run 25's
 * fetched=14 / adopted=0 / used=0 was the missing test: every
 * staged block was already resident (shared archives are learned
 * under many zones), so adopt discarded each one on arrival. */
static bool pf_pick_from_zone(PfZone *z, uint16_t *fileOut, uint32_t *blockOut) {
    for (unsigned r = 0; r < z->nRanges; ++r) {
        PfRange *range = &z->ranges[r];
        for (uint32_t b = 0; b < range->count; ++b) {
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
            /* The caller tests residency outside s_pfLock. */
            *fileOut = range->file;
            *blockOut = blk;
            return true;
        }
    }
    return false;
}

/* One staging step: pick the first stageable block — the battle
 * pseudo-zone first (SoulSilver's serve order: its blocks are the
 * next encounter's stream), then the current zone's neighbours in
 * MRU order — and read it into a free staging slot with the
 * worker's private handle. Returns true when a read was attempted
 * (the caller sleeps less). */
static bool pf_stage_one(void) {
    if (s_pfBudget <= 0) return false;
    int zone = s_pfZone;
    /* Boot mode: no zone yet, a remembered one to warm (budget was
     * armed only when boot_prefetch is on and the zone has data). */
    bool boot = zone < 0 && s_pfStartZone >= 0;
    if (boot) zone = s_pfStartZone;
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
    /* Pick under s_pfLock (cheap: no cache walk), test residency
     * outside it. A resident pick is recorded as picked and the next
     * candidate tried; at most PF_RESIDENT_STEP of them per step so a
     * fully-resident zone costs one short burst, then a sleep. Boot
     * mode (boot prefetch) picks the remembered zone's own blocks
     * first, then the battle pseudo-zone, and no neighbours. */
    enum { PF_RESIDENT_STEP = 16 };
    for (unsigned tries = 0;; ++tries) {
        if (tries >= PF_RESIDENT_STEP) return true; /* sleep briefly, resume next step */
        found = false;
        __lock_acquire(s_pfLock);
        if ((boot ? s_pfZone >= 0 : s_pfZone != zone)) {
            __lock_release(s_pfLock);
            return false;
        }
        if (s_pfPickedCount < PF_PICKED_MAX) {
            if (boot) found = pf_pick_from_zone(&s_pfZones[zone], &file, &block); /* its own blocks first */
            if (!found) found = pf_pick_from_zone(&s_pfZones[PF_BATTLE_ZONE], &file, &block);
            if (!found && !boot) {
                PfZone *rec = &s_pfZones[zone];
                for (unsigned n = 0; n < rec->nNeigh && !found; ++n)
                    found = pf_pick_from_zone(&s_pfZones[rec->neigh[n]], &file, &block);
            }
        }
        if (found) {
            s_pfPickedFile[s_pfPickedCount] = file;
            s_pfPickedBlock[s_pfPickedCount] = block;
            ++s_pfPickedCount;
            snprintf(path, sizeof path, "%s", s_pfFiles[file].path);
            fileSize = s_pfFiles[file].size;
        }
        __lock_release(s_pfLock);
        if (!found) {
            static bool bootDoneLogged; /* worker-only */
            if (boot && !bootDoneLogged) {
                bootDoneLogged = true;
                Log_Line("FS", "boot prefetch: zone %d warm, %u blocks staged before the first zone (adopted so far %u)",
                         zone, s_pfBootFetched, s_pfAdopted);
            }
            return false;
        }
        /* Back off if a foreground read holds the cache. Adoption
         * rechecks before installing a staged block. */
        if (__lock_try_acquire(s_cacheLock) != 0) return true;
        bool resident = block_peek(path, block) != NULL;
        __lock_release(s_cacheLock);
        if (!resident) break;
    }
    __lock_acquire(s_pfLock);
    if ((boot ? s_pfZone >= 0 : s_pfZone != zone) || s_pfBudget <= 0) {
        __lock_release(s_pfLock);
        return false;
    }
    --s_pfBudget;
    __lock_release(s_pfLock);
    PfSlotMeta *meta = &s_pfSlots[slot];
    meta->file = file;
    meta->block = block;
    meta->bytes = 0;
    __sync_synchronize();
    meta->state = PF_SLOT_FILLING;
    uint64_t start = (uint64_t)block * BLOCK_BYTES;
    size_t got = 0;
    if (fileSize && start < fileSize) {
        /* One private handle kept across steps (SoulSilver's worker
         * keeps its FILE* too): an fopen/fclose per block churned
         * the FS service's handle budget and slowed staging.
         * Reopened when the target file changes or a read fails. */
        if (!s_pfFp || strcmp(s_pfFpPath, path) != 0) {
            if (s_pfFp) fclose(s_pfFp);
            s_pfFp = fopen(path, "rb");
            if (s_pfFp) {
                snprintf(s_pfFpPath, sizeof s_pfFpPath, "%s", path);
            } else {
                s_pfFpPath[0] = '\0';
            }
        }
        if (s_pfFp) {
            size_t want = BLOCK_BYTES;
            if (start + want > fileSize) want = (size_t)(fileSize - start);
            if (fseek(s_pfFp, (long)start, SEEK_SET) == 0)
                got = fread(s_pfStageData + (size_t)slot * BLOCK_BYTES, 1, want, s_pfFp);
            if (got != want || ferror(s_pfFp)) got = 0;
            if (!got) {
                fclose(s_pfFp);
                s_pfFp = NULL;
                s_pfFpPath[0] = '\0';
            }
        }
    }
    if (!got || (boot ? s_pfZone >= 0 && s_pfZone != zone : s_pfZone != zone)) {
        /* Read failed, or the zone moved on while we read (the
         * fourth gate): drop the block. A boot-mode block survives
         * the first zone note when that zone is the remembered one. */
        meta->state = PF_SLOT_EMPTY;
        return true;
    }
    meta->bytes = (uint32_t)got;
    __sync_synchronize();
    meta->state = PF_SLOT_READY;
    ++s_pfFetched;
    if (boot) ++s_pfBootFetched;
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

/* Worker-only, before s_pfOn (tables loaded). */
static void pf_lz_load(void) {
    bool on = PbW2_ConfigGetBool("boot_prefetch", true);
    int zone = -1;
    FILE *fp = fopen(PF_LZ_PATH, "rb");
    if (fp) {
        uint16_t v = 0;
        if (pf_rd(fp, &v, 2) && v < PF_ZONES && v != PF_BATTLE_ZONE) {
            s_pfLzSaved = v; /* it is on SD already: no rewrite until the zone changes */
            if (s_pfZones[v].nRanges) zone = v;
        }
        fclose(fp);
    }
    unsigned blocks = 0;
    if (zone >= 0) {
        for (unsigned r = 0; r < s_pfZones[zone].nRanges; ++r) blocks += s_pfZones[zone].ranges[r].count;
    }
    if (on && zone >= 0) {
        s_pfStartZone = zone;
        s_pfBudget = PF_BUDGET;
    }
    Log_Line("FS", "boot prefetch: %s (setting boot_prefetch, SYSTEM tab); last session zone %d, %u blocks learned%s",
             on ? "on" : "off", s_pfLzSaved, blocks,
             on && zone >= 0 ? " (staged during the title screen, budget 64)" : "");
}

/* Worker-only: remember the current zone for the next boot. */
static void pf_lz_persist(void) {
    int zone = s_pfZone;
    if (zone < 0 || zone >= PF_ZONES || zone == s_pfLzSaved) return;
    uint16_t v = (uint16_t)zone;
    FILE *fp = fopen(PF_LZ_TMP, "wb");
    if (!fp) return;
    bool ok = pf_wr(fp, &v, 2);
    if (fclose(fp) != 0) ok = false;
    if (ok) {
        remove(PF_LZ_PATH);
        ok = rename(PF_LZ_TMP, PF_LZ_PATH) == 0;
    } else {
        remove(PF_LZ_TMP);
    }
    if (ok) s_pfLzSaved = zone;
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
        pf_lz_load();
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
    uint64_t lastLz = lastPersist;
    while (Worker_Run(worker)) {
        bool did = false;
        if (s_pfOn && pf_idle_ok()) did = pf_stage_one();
        uint64_t now = svcGetSystemTick();
        if (s_pfOn && s_pfDirty && now - lastPersist >= pf_ticks(PF_PERSIST_MS) && pf_idle_ok()) {
            pf_persist();
            lastPersist = now;
            did = true;
        }
        /* lastzone.bin is written whether or not boot_prefetch is on,
         * so turning it on has a zone to warm at the next launch. */
        if (s_pfOn && s_pfZone >= 0 && s_pfZone != s_pfLzSaved && now - lastLz >= pf_ticks(PF_PERSIST_MS) &&
            pf_idle_ok()) {
            pf_lz_persist();
            lastLz = now;
            did = true;
        }
        svcSleepThread(did ? 2000000LL : 30000000LL);
    }
}

void PbW2_PrefetchStart(void) {
    if (!PbW2_ConfigGetBool("zone_prefetch", true)) return;
    if (!Workers_Start("prefetch", pf_worker_main, 0x3F, Workers_HelperCore(), NULL)) {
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
    CachedFile *entry = NULL;
    int error = 0;
    end = length_memo_find(full);
    if (end < 0) {
        entry = cache_file(full);
        error = entry ? 0 : errno;
        if (entry && entry->length < 0 && fseek(entry->fp, 0, SEEK_END) == 0) {
            entry->length = ftell(entry->fp);
        }
        if (entry) end = entry->length;
        if (end >= 0) length_memo_add(full, end);
    }
    __lock_release(s_cacheLock);
    if (end < 0 && !entry) {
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

static s32 fs_read_file_body(FSFile *file, void *dest, s32 size) {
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
        /* Fast path: copy what the content cache already holds before
         * resolving an SD handle, so a read served whole from cached
         * blocks never pays an fopen for a handle the 8-entry pool
         * evicted (see s_lengthMemo). A read that runs into a missing
         * block continues below from where this stopped. */
        s32 done = 0;
        if (strlen(file->argument) < sizeof ((ContentBlock *)0)->path) {
            while (done < size) {
                uint32_t at = (uint32_t)(range->position + done);
                ContentBlock *block = block_find(file->argument, at / BLOCK_BYTES);
                if (!block) break;
                unsigned offset = at % BLOCK_BYTES;
                if (offset >= block->bytes) break;
                unsigned chunk = block->bytes - offset;
                if (chunk > (unsigned)(size - done)) chunk = (unsigned)(size - done);
                memcpy((u8 *)dest + done, block_data(block) + offset, chunk);
                done += (s32)chunk;
            }
            if (done == size) {
                __lock_release(s_cacheLock);
                range->position += size;
                return size;
            }
        }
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
        /* A logical NitroFS handle already knows this immutable file's
         * length. Reopening the OS handle needs no seek to EOF. */
        if (entry->length < 0) entry->length = range->bottom;
        /* Serve from the content cache when the length is known;
         * any block that cannot be filled falls back to fread for
         * the remainder of the read. */
        if (entry->length >= 0 && strlen(file->argument) < sizeof ((ContentBlock *)0)->path) {
            while (done < size) {
                uint32_t at = (uint32_t)(range->position + done);
                /* Blocks this read still spans, so a run fill can
                 * cover the read's own need in one card read. */
                uint32_t need = (uint32_t)(((at % BLOCK_BYTES) + (uint32_t)(size - done) +
                                            BLOCK_BYTES - 1) /
                                           BLOCK_BYTES);
                ContentBlock *block = block_get(entry, file->argument, at / BLOCK_BYTES, need);
                if (!block) break;
                unsigned offset = at % BLOCK_BYTES;
                if (offset >= block->bytes) break;
                unsigned chunk = block->bytes - offset;
                if (chunk > (unsigned)(size - done)) chunk = (unsigned)(size - done);
                memcpy((u8 *)dest + done, block_data(block) + offset, chunk);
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

/* Update split (upd_prof.h): every FS_ReadFile's count, bytes and wall
 * time, cache hits included, so the SPIKE autopsy can tell game CPU
 * from reads served out of the content cache (the fills counters only
 * see reads that reached the card). Counters only. */
static __thread uint32_t s_readCalls, s_readBytes;
static __thread uint64_t s_readTicks;

void PbW2_FsTakeFrameReadStats(uint32_t *calls, uint32_t *bytes, uint32_t *usec) {
    if (calls) *calls = s_readCalls;
    if (bytes) *bytes = s_readBytes;
    if (usec) *usec = (uint32_t)(s_readTicks * 1000000ull / SYSCLOCK_ARM11);
    s_readCalls = 0;
    s_readBytes = 0;
    s_readTicks = 0;
}

s32 FS_ReadFile(FSFile *file, void *dest, s32 size) {
    uint64_t start = svcGetSystemTick();
    s32 got = fs_read_file_body(file, dest, size);
    s_readTicks += svcGetSystemTick() - start;
    ++s_readCalls;
    if (got > 0) s_readBytes += (uint32_t)got;
    return got;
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
