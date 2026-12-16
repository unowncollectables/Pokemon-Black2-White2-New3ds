/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "game_text.h"
#include "vram_host_api.h"

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

enum { TILE_RECORDS = 4096 };
typedef struct {
    uintptr_t address;
    u32 signature;
    u64 ink;
    u32 details[64];
} TextTile;

typedef struct {
    uintptr_t address;
    u64 ink;
    u8 colors[64];
    u32 details[64];
} BitmapTile;

static BitmapTile s_bitmapTiles[TILE_RECORDS];
static TextTile s_vramTiles[TILE_RECORDS];
/* A sleeping lock, not a spin (build 98 hang). Tile rows are read by the
 * compose worker (core 2, priority 0x30) and the row-split helper (core 2,
 * 0x2C) at once: a helper spinning while the compose worker held the lock
 * kept the holder off its core forever (the 3DS scheduler never runs the
 * lower priority while the higher is runnable), and the present loop then
 * waited on both. LightLock waiters sleep, so the holder always finishes.
 * 1 is LightLock_Init's unlocked value; libctru's LightLock is an s32. */
typedef int32_t PbW2LightLock;
extern void LightLock_Lock(PbW2LightLock *lock);
extern void LightLock_Unlock(PbW2LightLock *lock);
extern int LightLock_TryLock(PbW2LightLock *lock); /* 0 = taken */
extern void HangWatch_GameWait(const char *site);
static PbW2LightLock s_vramLock = 1;
static volatile uint32_t s_vramLockOwner; /* [HANG] diagnostics: caller that took it last */

/* Takes s_vramLock; owner is the caller's return address for [HANG]. */
static inline void vram_lock(uint32_t owner) {
    if (LightLock_TryLock(&s_vramLock)) {
        HangWatch_GameWait("text tile lock");
        LightLock_Lock(&s_vramLock);
        HangWatch_GameWait(0);
    }
    s_vramLockOwner = owner;
}

int32_t PbW2_TextLockInfo(uint32_t *owner) {
    *owner = s_vramLockOwner;
    return __atomic_load_n(&s_vramLock, __ATOMIC_RELAXED);
}
static u32 s_vramRevision;

u32 PbW2_TextVramRevision(void) {
    return __atomic_load_n(&s_vramRevision, __ATOMIC_ACQUIRE);
}

/* Sharp text reuse (setting text_reuse, off by default). A text box
 * that waits for a button still uploads its window, so every upload
 * moved the revision and the ink pass cache, keyed on it, never hit
 * (build 122: 0 reused in 240 passes, every time). With the setting
 * on, a tile whose record would be written with the same address, ink,
 * signature and details it already has is left as it is and the
 * revision does not move: the records the compose reads are the same,
 * and the tile's VRAM bytes are compared by the cache itself. */
static bool s_keepSameUploads;
static u32 s_sameUploads;

void PbW2_TextSetKeepSameUploads(bool on) {
    __atomic_store_n(&s_keepSameUploads, on, __ATOMIC_RELEASE);
}

u32 PbW2_TextSameUploads(void) {
    return __atomic_load_n(&s_sameUploads, __ATOMIC_RELAXED);
}

static unsigned slot_for(const void *tile) {
    uintptr_t address = (uintptr_t)tile;
    return ((address >> 5) ^ (address >> 17)) & (TILE_RECORDS - 1);
}

static u32 tile_signature(const u8 *tile, unsigned size) {
    u32 hash = size;
    for (unsigned i = 0; i < size; ++i) hash = (hash ^ tile[i]) * 16777619u;
    return hash;
}

static const u8 *bitmap_tile(const GFLBitmap *bitmap, unsigned x, unsigned y) {
    return bitmap->pixels + ((y / 8) * ((bitmap->width + 7) / 8) + x / 8) * bitmap->tileSize;
}

void PbW2_TextMarkGlyph(const GFLBitmap *bitmap, const GFLBitmap *glyph, int x, int y, unsigned width, unsigned height) {
    if ((bitmap->tileSize != 32 && bitmap->tileSize != 64) || glyph->tileSize != 32) return;
    for (unsigned gy = 0; gy < height && gy < glyph->height; ++gy) {
        int dy = y + (int)gy;
        if (dy < 0 || dy >= bitmap->height) continue;
        for (unsigned gx = 0; gx < width && gx < glyph->width; ++gx) {
            int dx = x + (int)gx;
            if (dx < 0 || dx >= bitmap->width) continue;
            const u8 *glyphTile = bitmap_tile(glyph, gx, gy);
            unsigned color = (glyphTile[(gy & 7) * 4 + (gx & 7) / 2] >> ((gx & 1) * 4)) & 15;
            if (!color) continue;
            const u8 *tile = bitmap_tile(bitmap, dx, dy);
            BitmapTile *record = &s_bitmapTiles[slot_for(tile)];
            if (record->address != (uintptr_t)tile) {
                record->address = (uintptr_t)tile;
                record->ink = 0;
            }
            unsigned pixel = (dy & 7) * 8 + (dx & 7);
            unsigned under = bitmap->tileSize == 64 ? tile[pixel] : (tile[pixel / 2] >> ((pixel & 1) * 4)) & 15;
            u64 bit = (u64)1 << pixel;
            if ((record->ink & bit) && under == record->colors[pixel]) under = record->details[pixel] & 255;
            record->details[pixel] = under | ((gx & 31) << 16) | ((gy & 31) << 21);
            /* Native stamping used to require a non-zero underlay, which
             * silently excluded every window printed over a transparent
             * bitmap fill (e.g. the bag item description, filled with 0):
             * those glyphs fell back to the filtered scaled path and picked
             * up a colour fringe from the backdrop. Mark them native too,
             * flagging the transparent underlay so the compositor restores
             * the real composed background instead of palette[0]. */
            if (gx < 32 && gy < 32) {
                record->details[pixel] |= PBW2_TEXT_NATIVE;
                if (!under) record->details[pixel] |= PBW2_TEXT_CLEAR_UNDER;
            }
            record->colors[pixel] = color;
            record->ink |= (u64)1 << pixel;
        }
    }
}

void PbW2_TextForgetBitmap(const GFLBitmap *bitmap) {
    if (!bitmap->pixels || (bitmap->tileSize != 32 && bitmap->tileSize != 64)) return;
    unsigned tiles = ((bitmap->width + 7) / 8) * ((bitmap->height + 7) / 8);
    for (unsigned i = 0; i < tiles; ++i) {
        const u8 *tile = bitmap->pixels + i * bitmap->tileSize;
        BitmapTile *record = &s_bitmapTiles[slot_for(tile)];
        if (record->address == (uintptr_t)tile) record->address = 0;
    }
}

void PbW2_TextUpload(const GFLBitmap *bitmap, const void *base, unsigned first, unsigned size) {
    unsigned stride = bitmap->tileSize;
    if (!base || (stride != 32 && stride != 64)) return;
    for (unsigned off = 0; off + stride <= size; off += stride) {
        const u8 *tile = bitmap->pixels + off;
        const BitmapTile *source = &s_bitmapTiles[slot_for(tile)];
        const u8 *dest = PbW2_VramMap((const u8 *)base + first * stride + off);
        if (!dest) continue;
        TextTile *record = &s_vramTiles[slot_for(dest)];
        u64 ink = source->address == (uintptr_t)tile ? source->ink : 0;
        /* A later bitmap write may have replaced part of the glyph. */
        for (u64 pending = ink; pending; pending &= pending - 1) {
            unsigned pixel = __builtin_ctzll(pending);
            unsigned color = stride == 64 ? tile[pixel] : (tile[pixel / 2] >> ((pixel & 1) * 4)) & 15;
            if (color != source->colors[pixel]) ink &= ~((u64)1 << pixel);
        }
        if (source->address == (uintptr_t)tile) s_bitmapTiles[slot_for(tile)].ink = ink;
        u32 signature = ink ? tile_signature(tile, stride) : 0;
        vram_lock((uint32_t)(uintptr_t)__builtin_return_address(0));
        if (ink && __atomic_load_n(&s_keepSameUploads, __ATOMIC_ACQUIRE) && record->address == (uintptr_t)dest &&
            record->ink == ink && record->signature == signature &&
            !memcmp(record->details, source->details, sizeof record->details)) {
            __atomic_add_fetch(&s_sameUploads, 1, __ATOMIC_RELAXED);
        } else if (ink) {
            record->ink = ink;
            memcpy(record->details, source->details, sizeof record->details);
            record->signature = signature;
            __atomic_store_n(&record->address, (uintptr_t)dest, __ATOMIC_RELAXED);
            __atomic_add_fetch(&s_vramRevision, 1, __ATOMIC_RELEASE);
        } else if (record->address == (uintptr_t)dest) {
            __atomic_store_n(&record->address, 0, __ATOMIC_RELAXED);
            __atomic_add_fetch(&s_vramRevision, 1, __ATOMIC_RELEASE);
        }
        LightLock_Unlock(&s_vramLock);
    }
}

u8 PbW2_TextTileRow(const u8 *tile, const u8 *liveAddress, unsigned size, unsigned row, u32 details[8]) {
    TextTile *record = &s_vramTiles[slot_for(liveAddress)];
    if (__atomic_load_n(&record->address, __ATOMIC_RELAXED) != (uintptr_t)liveAddress) return 0;
    vram_lock((uint32_t)(uintptr_t)__builtin_return_address(0));
    u8 ink = record->address == (uintptr_t)liveAddress ? record->ink >> (row * 8) : 0;
    if (ink) memcpy(details, record->details + row * 8, 8 * sizeof(*details));
    u32 signature = record->signature;
    LightLock_Unlock(&s_vramLock);
    return ink && signature == tile_signature(tile, size) ? ink : 0;
}
