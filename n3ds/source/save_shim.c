/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "save_shim.h"

#include "log.h"
#include "pbw2_port.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

enum { SAVE_FLASH_BYTES = 512 * 1024, SAVE_ERASE_CHUNK = 4096 };
#ifndef PBW2_SAVE_PATH
#define PBW2_SAVE_PATH PBW2_SD_DIR "/" PBW2_SAVE_FILE
#endif

static const char s_savePath[] = PBW2_SAVE_PATH;
static const char s_temporaryPath[] = PBW2_SAVE_PATH ".tmp";

extern uint64_t svcGetSystemTick(void);
static volatile uint32_t s_saveGeneration;
static volatile uint64_t s_lastWriteTick;
static volatile bool s_writeInProgress;

/* Write-burst accounting (hitch audit): a game save is dozens of
 * stepped Save_GameWrite calls, each paying fopen + fwrite + fflush +
 * fsync + fclose on the game thread, and none of it is visible to the
 * FS fill instrument (fills count content-cache reads only). Price the
 * burst here instead: accumulate per-call totals, and emit one line
 * when the burst has been quiet for the same 2 s settle the save
 * backup poll uses. Diagnostics only; no behaviour change. */
static const uint64_t kTicksPerSecond = 268111856;
static uint32_t s_burstCalls;
static uint32_t s_burstBytes;
static uint64_t s_burstTicks;
static uint64_t s_burstSyncTicks;
static uint64_t s_burstSlowTicks;
static uint64_t s_burstLastTick;

static uint32_t ticks_to_ms(uint64_t ticks) {
    return (uint32_t)(ticks * 1000ull / kTicksPerSecond);
}

static void save_burst_flush_if_settled(void) {
    if (!s_burstCalls) return;
    if (svcGetSystemTick() - s_burstLastTick < 2 * kTicksPerSecond) return;
    Log_Line("SAVE", "write burst: %u calls, %u bytes, %u ms total, %u ms in fflush+fsync, slowest call %u ms",
             s_burstCalls, s_burstBytes, ticks_to_ms(s_burstTicks), ticks_to_ms(s_burstSyncTicks),
             ticks_to_ms(s_burstSlowTicks));
    s_burstCalls = 0;
    s_burstBytes = 0;
    s_burstTicks = 0;
    s_burstSyncTicks = 0;
    s_burstSlowTicks = 0;
}

bool Save_WriteInProgress(void) {
    return s_writeInProgress;
}

uint32_t Save_Generation(void) {
    return s_saveGeneration;
}

uint64_t Save_LastWriteTick(void) {
    return s_lastWriteTick;
}

void Save_Init(void) {
    FILE *file = fopen(s_savePath, "rb");
    if (!file) {
        if (errno == ENOENT)
            Log_Line("SAVE", "no %s", PBW2_SAVE_FILE);
        else
            Log_Error("SAVE", "cannot open %s (errno %d)", PBW2_SAVE_FILE, errno);
        return;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        Log_Line("SAVE", "found %s, left untouched", PBW2_SAVE_FILE);
        return;
    }
    long bytes = ftell(file);
    fclose(file);
    Log_Line("SAVE", "found %s, %ld bytes, left untouched", PBW2_SAVE_FILE, bytes);
}

static bool flash_range(uint32_t offset, uint32_t size) {
    return offset <= SAVE_FLASH_BYTES && size <= SAVE_FLASH_BYTES - offset;
}

static bool seek_flash(FILE *file, uint32_t offset) {
    return fseek(file, 0, SEEK_END) == 0 && ftell(file) == SAVE_FLASH_BYTES &&
           fseek(file, offset, SEEK_SET) == 0;
}

static bool write_erased_flash(FILE *file) {
    uint8_t erased[SAVE_ERASE_CHUNK];
    memset(erased, 0xff, sizeof erased);
    for (unsigned i = 0; i < SAVE_FLASH_BYTES / sizeof erased; ++i) {
        if (fwrite(erased, 1, sizeof erased, file) != sizeof erased) return false;
    }
    return true;
}

/* Cached handle for the existing-save path (hitch audit Fix A2).
 * A save burst is ~150 stepped writes; opening and closing the file
 * per write pays a FAT directory lookup on fopen and a directory-
 * entry update on fclose for every single block, on the game thread.
 * The handle stays open across writes instead. Durability is
 * unchanged: every call still ends in fflush + fsync before it
 * returns, all writes are in place inside the fixed 512 KB file (so
 * the directory entry never needs updating), and seek_flash still
 * revalidates the file size on every call. The new-save tmp+rename
 * flow keeps its own open/close exactly as before. On any failure
 * the cached handle is closed and dropped, and the next call falls
 * back to a fresh open. */
static FILE *s_writeFile;

/* Reads share the cached handle (save pause fix). The game's save
 * first compares the whole save with the card in 256-byte reads,
 * about 600 of them, and each one used to pay its own fopen and
 * fclose on the game thread. Reads now go through the same "r+b"
 * handle the writes keep open: opening for update changes nothing
 * in the file, and one handle means one stdio buffer, so a read
 * after a write always sees it (newlib's fseek on an update stream
 * flushes and drops its buffer). A handle that fails is dropped and
 * the read is retried once on a fresh open; if "r+b" is refused the
 * read falls back to a one-off "rb" open, exactly as before. */
static FILE *open_cached_save(void) {
    if (!s_writeFile) s_writeFile = fopen(s_savePath, "r+b");
    return s_writeFile;
}

static void drop_cached_save(void) {
    if (s_writeFile) fclose(s_writeFile);
    s_writeFile = NULL;
}

bool Save_GameRead(uint32_t offset, void *data, uint32_t size) {
    save_burst_flush_if_settled();
    if (!flash_range(offset, size) || (size && !data)) return false;
    if (!size) return true;
    for (int attempt = 0; attempt < 2; ++attempt) {
        FILE *file = open_cached_save();
        if (!file) break;
        if (seek_flash(file, offset) && fread(data, 1, size, file) == size) return true;
        drop_cached_save();
    }
    FILE *file = fopen(s_savePath, "rb");
    if (!file) {
        if (errno != ENOENT) return false;
        memset(data, 0xff, size);
        return true;
    }
    bool read = seek_flash(file, offset) && fread(data, 1, size, file) == size;
    return fclose(file) == 0 && read;
}

bool Save_GameWrite(uint32_t offset, const void *data, uint32_t size) {
    save_burst_flush_if_settled();
    if (!flash_range(offset, size) || (size && !data)) return false;
    if (!size) return true;
    uint64_t callStart = svcGetSystemTick();
    FILE *file = s_writeFile;
    if (!file) file = fopen(s_savePath, "r+b");
    bool newSave = !file && errno == ENOENT;
    if (newSave) file = fopen(s_temporaryPath, "wb");
    if (!file) return false;

    /* Existing saves keep the game's incremental write ordering. Publish
     * a new file only after its full erased flash and first write are saved. */
    s_writeInProgress = true;
    bool seeked = (!newSave || write_erased_flash(file)) && seek_flash(file, offset) &&
                  fwrite(data, 1, size, file) == size;
    uint64_t syncStart = svcGetSystemTick();
    bool written = seeked && fflush(file) == 0 && fsync(fileno(file)) == 0;
    uint64_t syncTicks = svcGetSystemTick() - syncStart;
    if (newSave) {
        written = fclose(file) == 0 && written;
    } else if (written) {
        s_writeFile = file; /* keep open for the next stepped write */
    } else {
        fclose(file);
        if (s_writeFile == file) s_writeFile = NULL;
    }
    s_writeInProgress = false;
    {
        uint64_t callTicks = svcGetSystemTick() - callStart;
        ++s_burstCalls;
        s_burstBytes += size;
        s_burstTicks += callTicks;
        s_burstSyncTicks += syncTicks;
        if (callTicks > s_burstSlowTicks) s_burstSlowTicks = callTicks;
        s_burstLastTick = svcGetSystemTick();
    }
    if (newSave) {
        if (written) written = rename(s_temporaryPath, s_savePath) == 0;
        if (!written) remove(s_temporaryPath);
        if (written) Log_Line("SAVE", "created %s (%u bytes)", PBW2_SAVE_FILE, SAVE_FLASH_BYTES);
    }
    if (written) {
        ++s_saveGeneration;
        s_lastWriteTick = svcGetSystemTick();
    }
    return written;
}

/* Save pacing (save pause fix). The game's save is a state machine
 * that the DS ran one step per frame, because a card write took a
 * frame or more: it compares 2 KB of the card per frame, then spends
 * two frames on each changed block, both copies, CRCs and footer.
 * Here each step is a synchronous SD call, so SaveData_SaveStep runs
 * further steps in the same frame while the frame's save work is
 * under budget. The steps, their order, their data and the fflush +
 * fsync that ends every write are unchanged; only fewer frames pass
 * between them. A step is never interrupted, so a frame can run one
 * step past the budget, as a single step does today. */
enum { SAVE_STEP_BUDGET_MS = 10 };
static uint64_t s_stepFrameStart;
static uint64_t s_stepSaveStart;
static uint32_t s_stepFrames;
static uint32_t s_stepCount; /* extra steps run inside a frame */

void Save_StepFrameBegin(void) {
    s_stepFrameStart = svcGetSystemTick();
    if (!s_stepFrames) s_stepSaveStart = s_stepFrameStart;
    ++s_stepFrames;
}

bool Save_StepFrameHasTime(void) {
    ++s_stepCount;
    return svcGetSystemTick() - s_stepFrameStart < SAVE_STEP_BUDGET_MS * kTicksPerSecond / 1000;
}

void Save_StepSaveEnd(const char *outcome) {
    if (!s_stepFrames) return;
    Log_Line("SAVE", "save %s: %u steps in %u frames, %u ms", outcome, s_stepFrames + s_stepCount, s_stepFrames,
             ticks_to_ms(svcGetSystemTick() - s_stepSaveStart));
    s_stepFrames = 0;
    s_stepCount = 0;
}
