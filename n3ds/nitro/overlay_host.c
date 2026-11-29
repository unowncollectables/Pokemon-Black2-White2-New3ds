/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Load arm9 overlays from staged bins under sdmc:/3ds/<game>_3ds/overlays/. */
#include "log.h"
#include "nitro/fs.h"
#include "nitro/mi.h"
#include "scene.h"
#include "stub_log.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(PBW2_WHITE2)
#define PBW2_SD_DIR "sdmc:/3ds/white2_3ds"
#else
#define PBW2_SD_DIR "sdmc:/3ds/black2_3ds"
#endif

static u8 *s_table;
static u8 **s_loaded;
static u32 s_overlayCount;

/* Pristine image retention (hitch audit Fix B): FS_UnloadOverlay
 * frees the game's copy, so every load used to re-read the .bin from
 * SD -- the battle entry stack (~120 KB across 5 overlays) once per
 * battle, and the 512 B IR-check overlay 52 times in a single battle
 * (Run 21). Those reads are raw stdio: invisible to the fill
 * instrument and exposed to SD latency jitter inside game frames.
 * Keep the as-read bytes in host RAM instead, capped at 4 MiB with
 * LRU eviction, and hand each load a fresh copy. The buffer state a
 * load produces is identical to a fresh SD read -- same bytes, bss
 * zeroed -- so the game's fresh-image semantics are preserved: it
 * can never observe a previous load's mutations, because the
 * retained copy is taken before the game ever sees the image. */
enum { RETAINED_BUDGET = 4 * 1024 * 1024 };
static u8 **s_retained;
static u32 *s_retainedSize;
static uint64_t *s_retainedUsed;
static uint64_t s_retainedClock;
static uint32_t s_retainedBytes;

static void retained_evict_over_budget(u32 keepId) {
    while (s_retainedBytes > RETAINED_BUDGET) {
        u32 victim = UINT32_MAX;
        for (u32 i = 0; i < s_overlayCount; ++i) {
            if (i == keepId || !s_retained[i]) continue;
            if (victim == UINT32_MAX || s_retainedUsed[i] < s_retainedUsed[victim]) victim = i;
        }
        if (victim == UINT32_MAX) break;
        s_retainedBytes -= s_retainedSize[victim];
        free(s_retained[victim]);
        s_retained[victim] = NULL;
        s_retainedSize[victim] = 0;
    }
}

static void retained_store(u32 id, const u8 *image, u32 size) {
    if (s_retained[id] || size > RETAINED_BUDGET) return;
    u8 *copy = (u8 *)malloc(size);
    if (!copy) return;
    memcpy(copy, image, size);
    s_retained[id] = copy;
    s_retainedSize[id] = size;
    s_retainedUsed[id] = ++s_retainedClock;
    s_retainedBytes += size;
    retained_evict_over_budget(id);
}

static void overlay_root(char *out, size_t cap) {
    snprintf(out, cap, "%s/overlays", PBW2_SD_DIR);
}

static BOOL read_file(const char *path, void *dest, u32 size) {
    FILE *fp = fopen(path, "rb");
    size_t n;
    if (!fp) {
        return FALSE;
    }
    n = fread(dest, 1, size, fp);
    fclose(fp);
    return n == size;
}

static BOOL load_header(u32 id, FSOverlayInfo *info) {
    u32 offset;
    if (id >= s_overlayCount) {
        memset(info, 0, sizeof *info);
        info->id = id;
        return FALSE;
    }
    offset = id * FS_OVERLAY_HEADER_SIZE;
    MI_CpuCopy8(s_table + offset, info, FS_OVERLAY_HEADER_SIZE);
    info->target = MI_PROCESSOR_ARM9;
    return info->ramSize != 0;
}

void PBW2_OverlayHostInit(void) {
    char path[160];
    long headerBytes = -1;
    FILE *fp;

    if (s_table) {
        return;
    }
    overlay_root(path, sizeof path);
    snprintf(path + strlen(path), sizeof path - strlen(path), "/arm9_ovt.bin");
    fp = fopen(path, "rb");
    if (!fp) {
        PBW2_STUB_LOG("overlay", "no arm9_ovt.bin at %s", path);
        return;
    }
    if (fseek(fp, 0, SEEK_END) == 0) {
        headerBytes = ftell(fp);
    }
    if (headerBytes < FS_OVERLAY_HEADER_SIZE || headerBytes % FS_OVERLAY_HEADER_SIZE != 0 ||
        fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return;
    }
    u32 count = (u32)headerBytes / FS_OVERLAY_HEADER_SIZE;
    u8 *table = malloc((size_t)headerBytes);
    u8 **loaded = calloc(count, sizeof(*loaded));
    u8 **retained = calloc(count, sizeof(*retained));
    u32 *retainedSize = calloc(count, sizeof(*retainedSize));
    uint64_t *retainedUsed = calloc(count, sizeof(*retainedUsed));
    if (!table || !loaded || !retained || !retainedSize || !retainedUsed ||
        fread(table, 1, (size_t)headerBytes, fp) != (size_t)headerBytes) {
        free(table);
        free(loaded);
        free(retained);
        free(retainedSize);
        free(retainedUsed);
        fclose(fp);
        return;
    }
    fclose(fp);
    s_table = table;
    s_loaded = loaded;
    s_retained = retained;
    s_retainedSize = retainedSize;
    s_retainedUsed = retainedUsed;
    s_overlayCount = count;
    Log_Line("overlay", "arm9_ovt %u entries", (unsigned)count);
}

BOOL FS_LoadOverlayInfo(FSOverlayInfo *info, MIProcessor target, FSOverlayID id) {
    (void)target;
    if (!load_header(id, info)) {
        return FALSE;
    }
    return TRUE;
}

BOOL FS_LoadOverlay(MIProcessor target, FSOverlayID id) {
    FSOverlayInfo info;
    char path[192];
    u32 binarySize;
    u32 dsAddr;
    u8 *hostMem;
    BOOL ok;

    (void)target;
    if (!FS_LoadOverlayInfo(&info, MI_PROCESSOR_ARM9, id)) {
        PBW2_STUB_LOG("FS_LoadOverlay", "id=%u no header", (unsigned)id);
        return FALSE;
    }
    if (s_loaded[id]) {
        return TRUE;
    }
    binarySize = (info.flag & FS_OVERLAY_FLAG_COMP) ? info.compressedSize : info.ramSize;
    if (binarySize == 0 || binarySize > info.ramSize || info.bssSize > UINT32_MAX - info.ramSize) {
        Log_Error("overlay", "GFL_OvlLoad id=%u fail (invalid sizes)", (unsigned)id);
        return FALSE;
    }
    dsAddr = (u32)(uintptr_t)info.ramAddress;
    hostMem = (u8 *)malloc(info.ramSize + info.bssSize);
    if (!hostMem) {
        Log_Error("overlay", "GFL_OvlLoad id=%u fail (nomem)", (unsigned)id);
        return FALSE;
    }
    path[0] = '\0';
    BOOL cached = s_retained[id] && s_retainedSize[id] == binarySize;
    if (cached) {
        MI_CpuCopy8(s_retained[id], hostMem, binarySize);
        s_retainedUsed[id] = ++s_retainedClock;
        ok = TRUE;
    } else {
        overlay_root(path, sizeof path);
        snprintf(path + strlen(path), sizeof path - strlen(path), "/ov%03u.bin", (unsigned)id);
        ok = read_file(path, hostMem, binarySize);
    }
    if (!ok) {
        PBW2_STUB_LOG("FS_LoadOverlay", "id=%u missing %s", (unsigned)id, path);
        free(hostMem);
        Log_Error("overlay", "GFL_OvlLoad id=%u fail (missing bin)", (unsigned)id);
        return FALSE;
    }
    if (!cached) retained_store(id, hostMem, binarySize);
    if (info.bssSize) {
        MI_CpuFill8(hostMem + info.ramSize, 0, info.bssSize);
    }
    s_loaded[id] = hostMem;
    PbW2_SceneOverlayLoaded(id);
    Log_Line("overlay", "GFL_OvlLoad id=%u ok host=%p ds=0x%08x size=%u bss=%u cached=%u", (unsigned)id,
             (void *)hostMem, (unsigned)dsAddr, (unsigned)info.ramSize, (unsigned)info.bssSize,
             cached ? 1u : 0u);
    /* Loading moment: the game is already reading the card. Give the
     * logger its safe point so a long session's RAM ring reaches
     * log.txt in bounded pieces (no-op below half full). */
    Log_SafePoint();
    return TRUE;
}

BOOL FS_UnloadOverlay(MIProcessor target, FSOverlayID id) {
    (void)target;
    if (id >= s_overlayCount || !s_loaded[id]) {
        return FALSE;
    }
    free(s_loaded[id]);
    s_loaded[id] = NULL;
    PbW2_SceneOverlayUnloaded(id);
    Log_Line("overlay", "GFL_OvlUnload id=%u", (unsigned)id);
    return TRUE;
}

void FSi_InitOverlay(void) {
    PBW2_OverlayHostInit();
}
