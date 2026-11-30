/* SPDX-License-Identifier: GPL-3.0-or-later */
/* GPU 2D compositor stage 1 groundwork: tile atlas + quad builder. See
 * gc_atlas.h. Design after SoulSilver's gpucomp.c (GPL-3.0-or-later,
 * unowncollectables/Pokemon-HeartGold-SoulSilver-New3ds
 * soulsilver3ds/platform/gpucomp.c; see n3ds/THIRD_PARTY.md). */
#include "gc_atlas.h"

#include <string.h>

void PbW2_GcAtlasReset(GcAtlas *atlas) {
    atlas->used = 0;
    atlas->lookups = atlas->hits = 0;
}

static int atlas_slot(GcAtlas *atlas, const GcTextBg *bg, unsigned tile, unsigned paletteRow) {
    const u8 *source = bg->indexed256 ? bg->chars + tile * 64 : bg->chars + tile * 32;
    u8 key = bg->indexed256 ? 16 : (u8)paletteRow;
    ++atlas->lookups;
    for (unsigned i = atlas->used; i-- > 0;) {
        if (atlas->keySource[i] == source && atlas->keyPalette[i] == key) {
            ++atlas->hits;
            return (int)i;
        }
    }
    if (atlas->used == GC_ATLAS_SLOTS) return -1;
    unsigned slot = atlas->used++;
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
    atlas->keySource[slot] = source;
    atlas->keyPalette[slot] = key;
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
