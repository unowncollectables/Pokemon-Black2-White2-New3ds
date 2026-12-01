/* SPDX-License-Identifier: GPL-3.0-or-later */
/* GPU 2D compositor stage 1 groundwork: tile atlas + quad builder. See
 * gc_atlas.h. Design after SoulSilver's gpucomp.c (GPL-3.0-or-later,
 * unowncollectables/Pokemon-HeartGold-SoulSilver-New3ds
 * soulsilver3ds/platform/gpucomp.c; see n3ds/THIRD_PARTY.md). */
#include "gc_atlas.h"

#include "game_text.h"

#include <string.h>

void PbW2_GcAtlasReset(GcAtlas *atlas) {
    atlas->used = 0;
    atlas->lookups = atlas->hits = 0;
    atlas->text = false;
    memset(atlas->hash, 0, sizeof atlas->hash);
}

static unsigned key_hash(const u8 *source, u8 key) {
    uintptr_t v = (uintptr_t)source >> 5;
    return (unsigned)((v * 2654435761u) ^ (key * 40503u)) & (GC_HASH - 1);
}

/* Finds the slot for (source, key), or claims a new one and reports it
 * through *fresh for the caller to decode. -1 when the atlas is full. */
static int atlas_lookup(GcAtlas *atlas, const u8 *source, u8 key, bool *fresh) {
    ++atlas->lookups;
    unsigned h = key_hash(source, key);
    for (;;) {
        unsigned entry = atlas->hash[h];
        if (!entry) break;
        if (atlas->keySource[entry - 1] == source && atlas->keyPalette[entry - 1] == key) {
            ++atlas->hits;
            *fresh = false;
            return (int)entry - 1;
        }
        h = (h + 1) & (GC_HASH - 1);
    }
    if (atlas->used == GC_ATLAS_SLOTS) return -1;
    unsigned slot = atlas->used++;
    atlas->hash[h] = (u16)(slot + 1);
    atlas->keySource[slot] = source;
    atlas->keyPalette[slot] = key;
    *fresh = true;
    return (int)slot;
}

static int atlas_slot(GcAtlas *atlas, const GcTextBg *bg, unsigned tile, unsigned paletteRow) {
    const u8 *source = bg->indexed256 ? bg->chars + tile * 64 : bg->chars + tile * 32;
    u8 key = bg->indexed256 ? 16 : (u8)paletteRow;
    bool fresh;
    int found = atlas_lookup(atlas, source, key, &fresh);
    if (found < 0 || !fresh) return found;
    unsigned slot = (unsigned)found;
    GcTile *t = &atlas->tiles[slot];
    t->opaque = 0;
    for (unsigned ty = 0; ty < 8; ++ty) {
        for (unsigned tx = 0; tx < 8; ++tx) {
            unsigned index;
            if (bg->indexed256) index = source[ty * 8 + tx];
            else index = (source[ty * 4 + tx / 2] >> (4 * (tx & 1))) & 15;
            u16 color = 0;
            if (index) {
                color = bg->indexed256 ? bg->colors[index] : bg->colors[paletteRow * 16 + index];
                t->opaque |= 1ull << (ty * 8 + tx);
            }
            t->texel[ty * 8 + tx] = color;
        }
    }
    if (bg->liveChars && t->opaque && !atlas->text) {
        unsigned size = bg->indexed256 ? 64 : 32;
        const u8 *live = bg->liveChars + tile * size;
        u32 details[8];
        for (unsigned ty = 0; ty < 8 && !atlas->text; ++ty)
            atlas->text = PbW2_TextTileRow(source, live, size, ty, details) != 0;
    }
    return (int)slot;
}

int PbW2_GcBuildTextBg(const GcTextBg *bg, GcAtlas *atlas, GcQuad *quads, unsigned max) {
    if (!bg->enabled) return 0;
    unsigned count = 0;
    unsigned wrapX = bg->pw * 8 - 1, wrapY = bg->ph * 8 - 1;
    /* Every screen pixel of an 8-row cell maps into the same map row,
     * because the wrap masks are multiples of 8 (compose_text_bg's
     * per-row lookup, hoisted to the cell). */
    for (int y0 = -(int)(bg->vofs & 7); y0 < 192; y0 += 8) {
        unsigned vofs = ((unsigned)(y0 + 7) + bg->vofs) & wrapY; /* the cell's last row */
        unsigned row = vofs / 8;
        const u16 *mapRow = bg->map + (row >> 5) * (bg->pw >> 5) * 1024 + (row & 31) * 32;
        for (int x0 = -(int)(bg->hofs & 7); x0 < 256; x0 += 8) {
            unsigned hofs = ((unsigned)(x0 + 7) + bg->hofs) & wrapX;
            u16 sc = mapRow[(hofs >> 8) * 1024 + ((hofs >> 3) & 31)];
            int slot = atlas_slot(atlas, bg, sc & 1023, sc >> 12);
            if (slot < 0) return -1;
            if (!atlas->tiles[slot].opaque) continue;
            if (count == max) return -1;
            quads[count++] = (GcQuad){ (short)x0, (short)y0, (u16)slot, (sc & 0x0400) != 0, (sc & 0x0800) != 0 };
        }
    }
    return (int)count;
}

/* A bitmap tile: the 8x8 texels from (tx, ty) of the bitmap, keyed by
 * the address of its first texel (keys 64 direct, 65 indexed: apart
 * from the BG keys 0-16 and the OBJ keys 32-48). */
static int bitmap_slot(GcAtlas *atlas, const GcBitmapBg *bg, unsigned tx, unsigned ty) {
    unsigned bytes = bg->direct ? 2 : 1;
    const u8 *source = bg->bitmap + ((size_t)ty * bg->width + tx) * bytes;
    bool fresh;
    int found = atlas_lookup(atlas, source, bg->direct ? 64 : 65, &fresh);
    if (found < 0 || !fresh) return found;
    GcTile *t = &atlas->tiles[found];
    t->opaque = 0;
    for (unsigned y = 0; y < 8; ++y) {
        const u8 *row = source + (size_t)y * bg->width * bytes;
        for (unsigned x = 0; x < 8; ++x) {
            u16 color = 0;
            if (bg->direct) {
                u16 c;
                memcpy(&c, row + x * 2, 2);
                if (c & 0x8000) {
                    color = (u16)(((c & 31) << 11) | (((c >> 5) & 31) << 6) | ((c >> 10) & 31));
                    t->opaque |= 1ull << (y * 8 + x);
                }
            } else if (row[x]) {
                color = bg->colors[row[x]];
                t->opaque |= 1ull << (y * 8 + x);
            }
            t->texel[y * 8 + x] = color;
        }
    }
    return found;
}

int PbW2_GcBuildBitmapBg(const GcBitmapBg *bg, GcAtlas *atlas, GcQuad *quads, unsigned max) {
    if (!bg->enabled) return 0;
    if (bg->pa != 0x100 || bg->pb || bg->pc || bg->pd != 0x100) return -2;
    /* Identity: screen (x, y) shows texel (x + ox, y + oy), as
     * map_bitmap_uv computes it. The bitmap's 8x8 tiles then land on
     * the screen whole, at (T - ox, U - oy) for tile corners T, U that
     * are multiples of 8; sizes are multiples of 8, so a tile is wholly
     * inside or wholly outside the bitmap, and wrapping (sizes are
     * powers of two) keeps it whole. */
    int ox = bg->rx >> 8, oy = bg->ry >> 8;
    unsigned count = 0;
    for (int u = oy & ~7; u < oy + 192; u += 8) {
        int ty = u;
        if (bg->wrap) ty &= (int)bg->height - 1;
        else if (ty < 0 || ty >= (int)bg->height) continue;
        for (int t = ox & ~7; t < ox + 256; t += 8) {
            int tx = t;
            if (bg->wrap) tx &= (int)bg->width - 1;
            else if (tx < 0 || tx >= (int)bg->width) continue;
            int slot = bitmap_slot(atlas, bg, (unsigned)tx, (unsigned)ty);
            if (slot < 0) return -1;
            if (!atlas->tiles[slot].opaque) continue;
            if (count == max) return -1;
            quads[count++] = (GcQuad){ (short)(t - ox), (short)(u - oy), (u16)slot, 0, 0 };
        }
    }
    return (int)count;
}

/* An OBJ tile: rows at (start + row * rowBytes) & 0x3ffff, the address
 * draw_obj_tile_row computes for each row (the wrap can fall inside a
 * tile). Key: the masked start and the palette (32 + row for 4bpp, 48
 * for 8bpp - apart from every BG key, which are 0-16). */
static int obj_slot(GcAtlas *atlas, const GcObjScene *scene, unsigned start, bool bpp8, unsigned paletteRow) {
    start &= 0x3ffffu;
    u8 key = bpp8 ? 48 : (u8)(32 + paletteRow);
    bool fresh;
    int found = atlas_lookup(atlas, scene->vram + start, key, &fresh);
    if (found < 0 || !fresh) return found;
    GcTile *t = &atlas->tiles[found];
    t->opaque = 0;
    unsigned rowBytes = bpp8 ? 8 : 4;
    for (unsigned ty = 0; ty < 8; ++ty) {
        const u8 *row = scene->vram + ((start + ty * rowBytes) & 0x3ffffu);
        for (unsigned tx = 0; tx < 8; ++tx) {
            unsigned ci = bpp8 ? row[tx] : (row[tx >> 1] >> (4 * (tx & 1))) & 15;
            u16 color = 0;
            if (ci) {
                color = scene->colors[bpp8 ? ci : paletteRow * 16 + ci];
                t->opaque |= 1ull << (ty * 8 + tx);
            }
            t->texel[ty * 8 + tx] = color;
        }
    }
    return found;
}

static int build_objs(const GcObjScene *scene, int priority, GcAtlas *atlas, GcQuad *quads, unsigned max);
bool PbW2_GcObjWindowSkip;

int PbW2_GcBuildObjs(const GcObjScene *scene, unsigned priority, GcAtlas *atlas, GcQuad *quads, unsigned max) {
    return build_objs(scene, (int)priority, atlas, quads, max);
}

/* priority -1: the OBJ-window OBJs (mode 2) of every priority. */
int PbW2_GcBuildObjWindow(const GcObjScene *scene, GcAtlas *atlas, GcQuad *quads, unsigned max) {
    return build_objs(scene, -1, atlas, quads, max);
}

static int build_objs(const GcObjScene *scene, int priority, GcAtlas *atlas, GcQuad *quads, unsigned max) {
    static const u8 spw[3][4] = {{8, 16, 32, 64}, {16, 32, 32, 64}, {8, 8, 16, 32}};
    static const u8 sph[3][4] = {{8, 16, 32, 64}, {8, 8, 16, 32}, {16, 32, 32, 64}};
    unsigned count = 0;
    for (int i = 127; i >= 0; --i) {
        const u16 *a = scene->oam + i * 4;
        unsigned shape = a[0] >> 14;
        if (shape > 2 || (a[0] & 0x300) == 0x200) continue; /* prepare_obj_scene's skip */
        unsigned mode = (a[0] >> 10) & 3;
        if (priority < 0) {
            if (mode != 2) continue;
            if (a[0] & 0x100) return -1; /* affine OBJ window */
        } else {
            /* OBJ window: its own list, never drawn (PbW2_GcBuildObjWindow).
             * Without the windows setting the frame stays on the CPU, as
             * before mega-perf-10. */
            if (mode == 2) {
                if (!PbW2_GcObjWindowSkip) return -1;
                continue;
            }
            if ((int)((a[2] >> 10) & 3) != priority) continue;
            if ((a[0] & 0x100) || mode != 0) return -1; /* affine, semi-transparent, bitmap */
        }
        unsigned size = a[1] >> 14;
        int width = spw[shape][size], height = sph[shape][size];
        bool hflip = (a[1] & 0x1000) != 0, vflip = (a[1] & 0x2000) != 0;
        bool bpp8 = (a[0] & 0x2000) != 0;
        unsigned tileBytes = bpp8 ? 64 : 32;
        unsigned tileBase = (a[2] & 0x3ffu) << scene->tileShift;
        unsigned tileRowBytes = scene->oneDimensional ? (unsigned)(width >> 3) * tileBytes : 0x400;
        unsigned paletteRow = bpp8 ? 0 : a[2] >> 12;
        int xs = a[1] & 0x1ff, ypos = a[0] & 255;
        if (xs >= 256) xs -= 512;
        if (ypos >= 192) ypos -= 256;
        int cols = width >> 3, rows = height >> 3;
        for (int r = 0; r < rows; ++r) {
            int y = ypos + 8 * r;
            if (y + 8 <= 0 || y >= 192) continue;
            int sr = vflip ? rows - 1 - r : r;
            for (int c = 0; c < cols; ++c) {
                int x = xs + 8 * c;
                if (x + 8 <= 0 || x >= 256) continue;
                int sc = hflip ? cols - 1 - c : c;
                int slot = obj_slot(atlas, scene, tileBase + (unsigned)sr * tileRowBytes + (unsigned)sc * tileBytes, bpp8,
                                    paletteRow);
                if (slot < 0) return -1;
                if (!atlas->tiles[slot].opaque) continue;
                if (count == max) return -1;
                quads[count++] = (GcQuad){ (short)x, (short)y, (u16)slot, hflip, vflip };
            }
        }
    }
    return (int)count;
}

void PbW2_GcRasterQuads(const GcAtlas *atlas, const GcQuad *quads, unsigned count, u16 *out) {
    for (unsigned q = 0; q < count; ++q) {
        const GcQuad *quad = &quads[q];
        const GcTile *tile = &atlas->tiles[quad->slot];
        for (int dy = 0; dy < 8; ++dy) {
            int y = quad->y + dy;
            if (y < 0 || y >= 192) continue;
            unsigned ty = quad->vflip ? 7 - dy : dy;
            for (int dx = 0; dx < 8; ++dx) {
                int x = quad->x + dx;
                if (x < 0 || x >= 256) continue;
                unsigned tx = quad->hflip ? 7 - dx : dx;
                if (tile->opaque & (1ull << (ty * 8 + tx))) out[y * 256 + x] = tile->texel[ty * 8 + tx];
            }
        }
    }
}
