/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Software DS 2D compositor. Adapted from widecomp.c (GPL-3.0, 3ds-platinum). */
#include "ds2d_compose.h"

#if defined(PBW2_LINK_GAME)

#include "g3_intercept.h"
#ifdef PBW2_GPU_GEOMETRY
#include "g3_pica.h"
#endif
#include "g3_raster.h"
#include "gc_atlas.h"
#include "gpu_compose.h"
#include "game_text.h"
#include "log.h"
#include "scene.h"
#include "wide_layout.h"
#include "menu_edges.h"
#include "native_wide.h"
#include "nitro/hw.h"
#include "nitro/gx.h"
#include "types.h"
#include "vram_host.h"

#include <string.h>

extern u8 pbw2_io[];

/* Stereo (present-driven): the per-eye disparity for the 3D layer,
 * set via PbW2_ComposeSetEyeShift before a compose. It is consumed
 * only when the main engine is composed into the TOP screen's buffer
 * (s_mainEyeShift), so the bottom screen and the DS capture path
 * always see the flat image. 0 = flat. */
static int s_eyeShiftSetting;
static int s_mainEyeShift;

void PbW2_ComposeSetEyeShift(int shiftPx) {
    s_eyeShiftSetting = shiftPx;
}

/* Stereo 2D depth (settings-pushed mode; see the header). The
 * effective mode is decided per main compose in
 * PbW2_ComposeMainScreen and folded into the main cache key;
 * s_stereo2dSplitE is armed only for the duration of a right-eye
 * battle compose, where compose_text_bg applies it per row to
 * priority-3 layers. */
static int s_stereo2dMode;
static int s_stereo2dEffective;
static int s_stereo2dSplitE;

void PbW2_ComposeSetStereo2dMode(int mode) {
    if (mode < 0) mode = 0;
    if (mode > 2) mode = 2;
    s_stereo2dMode = mode;
}

static u16 rgb555_to_565(u16 c) {
    u32 r = c & 0x1f;
    u32 g = (c >> 5) & 0x1f;
    u32 b = (c >> 10) & 0x1f;
    return (u16)((r << 11) | (g << 6) | b);
}

static u16 reg_u16(const u8 *regs, u32 off) {
    return *(const u16 *)(regs + off);
}

static u32 reg_u32(const u8 *regs, u32 off) {
    return *(const u32 *)(regs + off);
}

enum { SUB_BG_CACHE_BYTES = 0x20000, OBJ_VRAM_BYTES = 0x40000, ENGINE_PIXELS = 256 * 192 };
typedef struct {
    u32 regs[0x70 / sizeof(u32)];
    u32 bgAddress, bgBytes, objAddress, textRevision, hasText;
} SubInputs;

static struct {
    SubInputs inputs;
    u8 bg[SUB_BG_CACHE_BYTES], obj[OBJ_VRAM_BYTES];
    u16 palette[512], oam[512], pixels[ENGINE_PIXELS];
    u32 ink[ENGINE_PIXELS];
    bool valid, replay;
    unsigned cooldown, misses;
} s_subCache;

static const u8 *live_vram_ptr(u32 addr) {
    return PbW2_VramMap((void *)(uintptr_t)addr);
}

static const u8 *vram_ptr(u32 addr) {
    if (s_subCache.replay) {
        const SubInputs *in = &s_subCache.inputs;
        if (addr == HW_DB_BG_PLTT) return (const u8 *)s_subCache.palette;
        if (addr == HW_DB_OBJ_PLTT) return (const u8 *)(s_subCache.palette + 256);
        if (addr == HW_DB_OAM) return (const u8 *)s_subCache.oam;
        if (in->objAddress && addr == in->objAddress) return s_subCache.obj;
        if (addr >= in->bgAddress && addr - in->bgAddress < in->bgBytes)
            return s_subCache.bg + addr - in->bgAddress;
    }
    return live_vram_ptr(addr);
}

static const u16 *engine_bg_pltt(int is_sub) {
    if (is_sub) {
        return (const u16 *)vram_ptr(HW_DB_BG_PLTT);
    }
    return (const u16 *)(void *)PbW2_VramMap((void *)HW_BG_PLTT);
}

static const u16 *engine_obj_pltt(int is_sub) {
    if (is_sub) {
        return (const u16 *)vram_ptr(HW_DB_OBJ_PLTT);
    }
    return (const u16 *)(void *)PbW2_VramMap((void *)HW_OBJ_PLTT);
}

static u32 engine_bg_vram_base(int is_sub) {
    return is_sub ? HW_DB_BG_VRAM : HW_BG_VRAM;
}

static u32 engine_obj_vram_base(int is_sub) {
    return is_sub ? HW_DB_OBJ_VRAM : HW_OBJ_VRAM;
}

static u32 vramcnt_mst(u8 bank) {
    return bank & 7u;
}

static u32 vramcnt_ofs(u8 bank) {
    return ((u32)bank >> REG_GX_VRAMCNT_A_OFS_SHIFT) & 3u;
}

static u32 vramcnt_map_addr(u8 bank, u32 bank_index) {
    u32 mst;
    u32 ofs;

    if ((bank & REG_GX_VRAMCNT_A_E_MASK) == 0) {
        return 0;
    }
    mst = vramcnt_mst(bank);
    ofs = vramcnt_ofs(bank);
    if (bank_index < 2u) {
        if (mst == 1u) {
            return HW_BG_VRAM + ofs * 0x20000u;
        }
        if (mst == 2u) {
            return HW_OBJ_VRAM + ofs * 0x20000u;
        }
        return 0;
    }
    if (bank_index < 4u) {
        if (mst == 1u) {
            return HW_BG_VRAM + ofs * 0x20000u;
        }
        if (mst == 2u) {
            return HW_OBJ_VRAM + ofs * 0x20000u;
        }
        if (mst == 4u) {
            return HW_DB_BG_VRAM + ofs * 0x20000u;
        }
        return 0;
    }
    return 0;
}

static u32 main_bg_linear_addr(u32 byte_off) {
    (void)byte_off;
    return HW_BG_VRAM + byte_off;
}

static void log_vramcnt_banks(const char *tag) {
    u32 vramcnt = *(const u32 *)(pbw2_io + 0x240);
    u32 i;

    for (i = 0; i < 4u; i++) {
        u8 bank = (u8)((vramcnt >> (i * 8u)) & 0xffu);

        Log_Line("GX", "vramcnt %s %c raw=0x%02x mst=%u ofs=%u map=0x%08x", tag, (char)('A' + (int)i),
                 (unsigned)bank, (unsigned)vramcnt_mst(bank), (unsigned)vramcnt_ofs(bank),
                 (unsigned)vramcnt_map_addr(bank, i));
    }
}

#define BMP16_SLOT_BYTES 0x4000u

static u32 bitmap_vram_base_byte(u16 cnt) {
    return (((u32)cnt >> REG_G2_BG0CNT_SCREENBASE_SHIFT) & 0x1fu) * BMP16_SLOT_BYTES;
}

static u32 bitmap_texel_addr(u16 cnt, int is_sub, int width, int tx, int ty, u32 pixel_bytes) {
    return engine_bg_vram_base(is_sub) + bitmap_vram_base_byte(cnt) + ((u32)ty * (u32)width + (u32)tx) * pixel_bytes;
}

static bool extended_bg(u32 mode, int bg) {
    return (bg == 2 && mode == GX_BGMODE_5) ||
           (bg == 3 && mode >= GX_BGMODE_3 && mode <= GX_BGMODE_5);
}

static u32 bg_screen_addr(u32 dc, u16 cnt, int is_sub, u32 bgmode, int bg) {
    u32 base = engine_bg_vram_base(is_sub);
    u32 off;

    if (extended_bg(bgmode, bg) && (cnt & REG_G2_BG0CNT_COLORMODE_MASK)) {
        off = bitmap_vram_base_byte(cnt);
        if (!is_sub) {
            return main_bg_linear_addr(off);
        }
        return base + off;
    }
    off = ((u32)cnt >> REG_G2_BG0CNT_SCREENBASE_SHIFT) & 0x1fu;
    off *= 0x800u;
    if (!is_sub) {
        off += ((dc >> REG_GX_DISPCNT_BGSCREENOFFSET_SHIFT) & 7u) * 0x10000u;
    }
    return base + off;
}

static s32 affine_ref28(u32 v) {
    v &= 0x0fffffffu;
    if (v & 0x08000000u) {
        v |= 0xf0000000u;
    }
    return (s32)v;
}

static void identity_affine(s16 *pa, s16 *pb, s16 *pc, s16 *pd, s32 *rx, s32 *ry) {
    *pa = (s16)0x0100;
    *pb = 0;
    *pc = 0;
    *pd = (s16)0x0100;
    *rx = 0;
    *ry = 0;
}

static void read_bg_affine(int is_sub, int bg, s16 *pa, s16 *pb, s16 *pc, s16 *pd, s32 *rx, s32 *ry) {
    u32 hw = 0x04000000u + (is_sub ? 0x1000u : 0u) + ((bg == 2) ? 0x20u : 0x30u);

    if (!PbW2_BgAffineWritten(is_sub, bg)) {
        identity_affine(pa, pb, pc, pd, rx, ry);
        return;
    }
    *pa = (s16)PBW2_VU16(hw);
    *pb = (s16)PBW2_VU16(hw + 2u);
    *pc = (s16)PBW2_VU16(hw + 4u);
    *pd = (s16)PBW2_VU16(hw + 6u);
    *rx = affine_ref28(PBW2_VU32(hw + 8u));
    *ry = affine_ref28(PBW2_VU32(hw + 12u));
}

static void map_bitmap_uv(s16 pa, s16 pb, s16 pc, s16 pd, s32 rx, s32 ry, int x, int y, s32 *tx, s32 *ty) {
    /* 8.8 affine coeffs; ref in 1/256 px â€” identity => 1:1 screen to texel. */
    if (pa == (s16)0x0100 && pb == 0 && pc == 0 && pd == (s16)0x0100) {
        *tx = x + (rx >> 8);
        *ty = y + (ry >> 8);
        return;
    }
    *tx = (s32)((((s64)rx + (s64)pa * x + (s64)pb * y) >> 8));
    *ty = (s32)((((s64)ry + (s64)pc * x + (s64)pd * y) >> 8));
}

static const u16 *bg_layer_pltt(u32 dc, u16 cnt, int is_sub, int bg) {
    if ((dc & REG_GX_DISPCNT_BG_MASK) != 0) {
        u32 slot = (cnt >> REG_G2_BG0CNT_BGPLTTSLOT_SHIFT) & 1u;
        u32 bank = slot ? HW_LCDC_VRAM_G : HW_LCDC_VRAM_F;
        (void)bg;
        (void)is_sub;
        return (const u16 *)(void *)vram_ptr(bank);
    }
    return engine_bg_pltt(is_sub);
}

static u32 bg_char_addr(u32 dc, u16 cnt, int is_sub) {
    u32 off = ((u32)(cnt >> 2) & 0xfu) * 0x4000u;

    if (!is_sub) {
        off += ((dc >> REG_GX_DISPCNT_BGCHAROFFSET_SHIFT) & 7u) * 0x10000u;
    }
    return engine_bg_vram_base(is_sub) + off;
}

typedef struct {
    u16 colors[256 * 192];
    u8 planes[256 * 192];
    const u8 *window;
    bool track;
    u32 *ink;
    bool nativeText;
    /* Settings-persistence fix (mega-perf-8): with an alpha effect
     * armed, the native handoff keeps planes[] intact (later layers
     * must still blend against BG0) and records "a layer was drawn in
     * front of the 3D layer" here instead; and the pixels the effect
     * actually blended are marked so sharp text downgrades exactly
     * those glyphs. NULL when not in use. */
    u8 *cover;
    u8 *blended;
    /* Native alpha (mega-perf-9): with the native top and an alpha
     * effect, 1 where the visible pixel is a first-target BG drawn
     * straight over the 3D layer's level (nothing in front of BG0 below
     * it). The native top re-blends those pixels over the native-
     * resolution 3D, as the GPU compositor does; NULL when not in use. */
    u8 *overGeo;
    /* Ink pass (s_inkOnly): set once the 3D layer is passed. The 3D
     * pixels are not on the CPU, so a glyph whose restore colour would
     * be the composed colour beneath it (CLEAR_UNDER) where nothing 2D
     * is in front of the 3D layer keeps its DS rendering. */
    bool unknownUnder;
    u16 first;
    u16 second;
    u16 eva;
    u16 evb;
} BgBlend;

/* A band of screen rows a layer is drawn into (setting compose_split).
 * The layer functions below write each pixel only from its own row's
 * inputs, so two bands of one layer can be drawn on two cores at once.
 * lane picks the band's own scratch (0 or 1); kFullBand is the whole
 * screen on lane 0, the path every compose took before the split. */
typedef struct {
    unsigned y0, y1, lane;
} ComposeBand;
static const ComposeBand kFullBand = {0, 192, 0};

static unsigned blend_channel(unsigned a, unsigned b, const BgBlend *blend) {
    unsigned color = (a * blend->eva + b * blend->evb) >> 4;
    return color > 31 ? 31 : color;
}

static inline bool put_bg_pixel(u16 *out, BgBlend *blend, unsigned i, unsigned plane, u16 color) {
    u16 visible = color;
    bool blended = false;
    if (blend != NULL) {
        u8 mask = blend->window ? blend->window[i] : 0x3f;
        if (!(mask & plane)) return false;
        if ((mask & G2_WND_EFFECT) && (blend->first & plane) && (blend->second & blend->planes[i])) {
            blended = true;
            if (blend->blended) blend->blended[i] = 1;
            u16 below = blend->colors[i];
            unsigned r = blend_channel(color >> 11, below >> 11, blend);
            unsigned g = blend_channel((color >> 6) & 31, (below >> 6) & 31, blend);
            unsigned b = blend_channel(color & 31, below & 31, blend);
            visible = (u16)((r << 11) | (g << 6) | b);
        }
        /* A foreground layer blends against the original color of the layer beneath it. */
        if (blend->track) {
            if (blend->first) blend->colors[i] = color;
            blend->planes[i] = (u8)plane;
        }
        if (blend->overGeo) {
            bool over = (mask & G2_WND_EFFECT) && (blend->first & plane) && !blend->cover[i];
            blend->overGeo[i] = over;
            if (over && blend->blended && !blended) {
                /* Natively this pixel may blend (over the 3D layer, or
                 * over what is behind it where the native 3D is clear). */
                blended = true;
                blend->blended[i] = 1;
            }
        }
        if (blend->cover) blend->cover[i] = 1;
    }
    out[i] = visible;
    if (blend && blend->ink) blend->ink[i] = 0;
    return blended;
}

static void put_text_pixel(u16 *out, BgBlend *blend, unsigned i, unsigned plane, u16 color, u32 ink, const u16 *palette) {
    /* The composed colour beneath this text layer, captured before the
     * glyph overwrites it: for a glyph over a transparent underlay this
     * is the only honest background to restore when the native stamp
     * moves the glyph to its native-resolution coordinate. */
    u16 below = out[i];
    bool unknownBelow = blend && blend->unknownUnder && (blend->cover ? !blend->cover[i] : !blend->planes[i]);
    bool blended = put_bg_pixel(out, blend, i, plane, color);
    if (!ink || !blend || !blend->ink || (blend->window && !(blend->window[i] & plane))) return;
    blend->ink[i] = PBW2_TEXT_INK;
    /* A glyph pixel the alpha effect blended keeps its DS rendering:
     * the native stamp would draw the unblended palette colour. */
    if (blend->nativeText && !blended && (ink & PBW2_TEXT_NATIVE)) {
        if ((ink & PBW2_TEXT_CLEAR_UNDER) && unknownBelow) return;
        if (ink & PBW2_TEXT_CLEAR_UNDER)
            /* Keep CLEAR_UNDER in the finished word: it marks the restore
             * colour as composed-frame (not palette) and exempts the pixel
             * from the plane-match downgrade in compose_engine. */
            blend->ink[i] = (ink & ~0xffu) | PBW2_TEXT_INK | below;
        else
            blend->ink[i] = (ink & ~0xffu) | PBW2_TEXT_INK | palette[ink & 255];
    }
}

static void compose_text_bg(const u8 *regs, u32 dc, int is_sub, int bg, u32 bgmode, u16 *out, BgBlend *blend,
                            const ComposeBand *band) {
    u16 cnt = reg_u16(regs, 8 + bg * 2);
    int pw = ((cnt >> 14) & 1) ? 64 : 32;
    int ph = ((cnt >> 14) & 2) ? 64 : 32;
    const u16 *map = (const u16 *)(void *)vram_ptr(bg_screen_addr(dc, cnt, is_sub, bgmode, bg));
    u32 charAddress = bg_char_addr(dc, cnt, is_sub);
    const u8 *chars = vram_ptr(charAddress);
    const u8 *liveChars = live_vram_ptr(charAddress);
    const u16 *pltt = bg_layer_pltt(dc, cnt, is_sub, bg);
    u32 hofs_base = reg_u16(regs, 0x10u + (u32)bg * 4u) & 0x1ffu;
    u32 vofs_base = reg_u16(regs, 0x12u + (u32)bg * 4u) & 0x1ffu;
    const bool indexed256 = (cnt & 0x80u) != 0;
    const unsigned plane = 1u << bg;

    if ((dc & (0x100u << bg)) == 0) {
        return;
    }
    if (bg == 0 && (dc & REG_GX_DISPCNT_BG02D3D_MASK)) {
        return;
    }

    u16 colors[256];
    for (unsigned i = 0; i < 256; i++) colors[i] = rgb555_to_565(pltt[i]);
    for (unsigned y = band->y0; y < band->y1; y++) {
        /* FOE DEEPER row split (SoulSilver stereo_2d mode 4): while
         * armed for a right-eye battle compose, priority-3 layers
         * sit e px deeper above the split row and e px shallower
         * below it. The split row is PBW2_BATTLE_SPLIT_ROW
         * (g3_raster.h), shared with the 3D battle lock's foe
         * zones so both mechanisms step at the same horizon row;
         * the header carries the derivation from the decomp's
         * battle scene. */
        u32 hofs_row = hofs_base;
        if (s_stereo2dSplitE && !is_sub && (cnt & 3) == 3)
            hofs_row = (u32)((int)hofs_base + (y < PBW2_BATTLE_SPLIT_ROW ? -s_stereo2dSplitE : s_stereo2dSplitE)) & 0x1ffu;
        u32 vofs = (y + vofs_base) & (ph * 8 - 1);
        u32 row = vofs / 8;
        const u16 *mapRow = map + (row >> 5) * (pw >> 5) * 1024 + (row & 31) * 32;
        for (unsigned x = 0; x < 256;) {
            u32 hofs = (x + hofs_row) & (pw * 8 - 1);
            /* Large text maps are laid out in 32-by-32 tile screen blocks. */
            u16 sc = mapRow[(hofs >> 8) * 1024 + ((hofs >> 3) & 31)];
            unsigned begin = hofs & 7;
            unsigned count = 8 - begin;
            if (count > 256 - x) count = 256 - x;
            unsigned tile = sc & 1023;
            unsigned ty = (vofs & 7) ^ ((sc & 0x0800) ? 7 : 0);
            unsigned flip = (sc & 0x0400) ? 7 : 0;
            unsigned dst = y * 256 + x;
            x += count;
            if (indexed256) {
                const u8 *source = chars + tile * 64 + ty * 8;
                u32 words[2];
                memcpy(words, source, sizeof words);
                if (!(words[0] | words[1])) continue;
                u32 details[8];
                u8 ink = blend && blend->ink ? PbW2_TextTileRow(source - ty * 8, liveChars + tile * 64, 64, ty, details) : 0;
                bool unflipped = (sc & 0x0c00) == 0;
                unsigned tx = begin ^ flip;
                int step = flip ? -1 : 1;
                if (!blend) {
                    for (unsigned i = 0; i < count; ++i, tx += step) {
                        unsigned color = source[tx];
                        if (color) out[dst + i] = colors[color];
                    }
                } else {
                    for (unsigned i = 0; i < count; ++i, tx += step) {
                        unsigned color = source[tx];
                        if (color) put_text_pixel(out, blend, dst + i, plane, colors[color],
                                                      (ink & (1u << tx)) ? (unflipped ? details[tx] | PBW2_TEXT_INK : PBW2_TEXT_INK) : 0,
                                                      colors);
                    }
                }
            } else {
                const u8 *source = chars + tile * 32 + ty * 4;
                u32 nibbles;
                memcpy(&nibbles, source, sizeof nibbles);
                if (!nibbles) continue;
                u32 details[8];
                u8 ink = blend && blend->ink ? PbW2_TextTileRow(source - ty * 4, liveChars + tile * 32, 32, ty, details) : 0;
                bool unflipped = (sc & 0x0c00) == 0;
                const u16 *palette = colors + (sc >> 12) * 16;
                for (unsigned i = 0; i < count; i++) {
                    unsigned tx = (begin + i) ^ flip;
                    unsigned color = (nibbles >> (tx * 4)) & 15;
                    if (color) put_text_pixel(out, blend, dst + i, plane, palette[color],
                                              (ink & (1u << tx)) ? (unflipped ? details[tx] | PBW2_TEXT_INK : PBW2_TEXT_INK) : 0,
                                              palette);
                }
            }
        }
    }
}

static void bitmap_dims(u16 cnt, int *bw, int *bh) {
    u32 sz = (cnt >> 14) & 3u;
    switch (sz) {
    default:
    case 0:
        *bw = 128;
        *bh = 128;
        break;
    case 1:
        *bw = 256;
        *bh = 256;
        break;
    case 2:
        *bw = 512;
        *bh = 256;
        break;
    case 3:
        *bw = 512;
        *bh = 512;
        break;
    }
}

static struct {
    u32 compose_frames;
    u32 mode5_on_frame;
    u8 logged_at_on;
    u8 logged_delayed;
} s_mode5_diag;

static u32 count_opaque16_at_base(u16 cnt, int bw, int bh) {
    u32 addr = main_bg_linear_addr(bitmap_vram_base_byte(cnt));
    const u16 *p = (const u16 *)(void *)vram_ptr(addr);
    u32 opaque = 0;
    int y;
    int x;

    for (y = 0; y < bh; y++) {
        const u16 *row = &p[(u32)y * (u32)bw];
        for (x = 0; x < bw; x++) {
            if (row[x] & 0x8000u) {
                opaque++;
            }
        }
    }
    return opaque;
}

static void log_mode5_bitmap(const u8 *regs, int bg, u16 cnt, u32 bmp_addr, int is16, int bw, int bh, u32 opaque,
                              const char *phase) {
    u32 screen_base = ((u32)cnt >> REG_G2_BG0CNT_SCREENBASE_SHIFT) & 0x1fu;
    s16 pa;
    s16 pb;
    s16 pc;
    s16 pd;
    s32 rx;
    s32 ry;
    s32 mx;
    s32 my;
    const u16 *samp;
    u16 mid_c;

    read_bg_affine(0, bg, &pa, &pb, &pc, &pd, &rx, &ry);
    map_bitmap_uv(pa, pb, pc, pd, rx, ry, 128, 96, &mx, &my);
    mid_c = 0;
    samp = NULL;
    if (is16) {
        if (mx >= 0 && my >= 0 && mx < bw && my < bh) {
            u32 mid_addr = bitmap_texel_addr(cnt, 0, bw, mx, my, 2);
            const u16 *mp = (const u16 *)(void *)vram_ptr(mid_addr);
            mid_c = mp[0];
        }
        samp = (const u16 *)(void *)vram_ptr(bmp_addr);
    }
    Log_Line("GX",
             "mode5-%s bg%d cnt=0x%04x prio=%u is16=%d screen=%u addr=0x%08x aff=%d PA=%d PB=%d PC=%d PD=%d refX=%d "
             "refY=%d mid=%d,%d samp=0x%04x,0x%04x,0x%04x,0x%04x mid_c=0x%04x opaque=%u",
             phase, bg, (unsigned)cnt, (unsigned)(cnt & 3u), is16, (unsigned)screen_base, (unsigned)bmp_addr,
             PbW2_BgAffineWritten(0, bg), (int)pa, (int)pb, (int)pc, (int)pd, (int)rx, (int)ry, (int)mx, (int)my,
             samp ? (unsigned)samp[0] : 0u, samp ? (unsigned)samp[1] : 0u, samp ? (unsigned)samp[2] : 0u,
             samp ? (unsigned)samp[3] : 0u, (unsigned)mid_c, (unsigned)opaque);
}

static void maybe_log_mode5(const u8 *regs, u32 dc, u32 bgmode, int bg, u16 cnt, u32 bmp_addr, int is16, int bw,
                            int bh) {
    u32 opaque;
    u16 cnt3;
    u32 addr3;

    if (bgmode != GX_BGMODE_5 || bg != 2 || s_mode5_diag.logged_delayed ||
        (s_mode5_diag.logged_at_on && s_mode5_diag.compose_frames - s_mode5_diag.mode5_on_frame < 60u)) {
        return;
    }
    opaque = is16 ? count_opaque16_at_base(cnt, bw, bh) : 0u;
    cnt3 = reg_u16(regs, 0x0e);
    addr3 = bg_screen_addr(dc, cnt3, 0, bgmode, 3);
    if (!s_mode5_diag.logged_at_on) {
        log_vramcnt_banks("on");
        s_mode5_diag.mode5_on_frame = s_mode5_diag.compose_frames;
        s_mode5_diag.logged_at_on = 1;
        log_mode5_bitmap(regs, 2, cnt, bmp_addr, is16, bw, bh, opaque, "on");
        log_mode5_bitmap(regs, 3, cnt3, addr3, 1, 256, 256, count_opaque16_at_base(cnt3, 256, 256), "on");
        return;
    }
    log_vramcnt_banks("+60");
    s_mode5_diag.logged_delayed = 1;
    log_mode5_bitmap(regs, 2, cnt, bmp_addr, is16, bw, bh, opaque, "+60");
    log_mode5_bitmap(regs, 3, cnt3, addr3, 1, 256, 256, count_opaque16_at_base(cnt3, 256, 256), "+60");
}

static void compose_bitmap_bg(const u8 *regs, u32 dc, int is_sub, int bg, u32 bgmode, u16 *out, BgBlend *blend,
                              const ComposeBand *band) {
    u16 cnt = reg_u16(regs, 8 + bg * 2);
    unsigned plane = 1u << bg;
    bool direct = (cnt & 0x0004u) != 0;
    bool wrap = (cnt & (1u << REG_G2_BG2CNT_AREAOVER_SHIFT)) != 0;
    u32 address = engine_bg_vram_base(is_sub) + bitmap_vram_base_byte(cnt);
    const u8 *bitmap = vram_ptr(address);
    const u16 *palette = bg_layer_pltt(dc, cnt, is_sub, bg);
    int width, height;
    s16 pa, pb, pc, pd;
    s32 rx, ry;
    bitmap_dims(cnt, &width, &height);
    /* Once per layer: the band holding row 0 logs. */
    if (band->y0 == 0) maybe_log_mode5(regs, dc, bgmode, bg, cnt, address, direct, width, height);
    read_bg_affine(is_sub, bg, &pa, &pb, &pc, &pd, &rx, &ry);
    rx += pb * (s32)band->y0;
    ry += pd * (s32)band->y0;

    /* The signed 28-bit origin plus 256 steps of either 8.8 coefficient fits in s32. */
    for (unsigned y = band->y0; y < band->y1; ++y, rx += pb, ry += pd) {
        s32 sx = rx, sy = ry;
        for (unsigned x = 0; x < 256; ++x, sx += pa, sy += pc) {
            unsigned tx = (unsigned)(sx >> 8), ty = (unsigned)(sy >> 8);
            if (wrap) {
                tx &= width - 1;
                ty &= height - 1;
            } else if (tx >= (unsigned)width || ty >= (unsigned)height) {
                continue;
            }
            unsigned index = ty * width + tx;
            u16 color;
            if (direct) {
                color = ((const u16 *)(const void *)bitmap)[index];
                if (!(color & 0x8000)) continue;
            } else {
                unsigned entry = bitmap[index];
                if (!entry) continue;
                color = palette[entry];
            }
            put_bg_pixel(out, blend, y * 256 + x, plane, rgb555_to_565(color));
        }
    }
}

/* Affine and extended tile BGs (BG2/BG3 in BG modes 1-4). Hardware
 * decodes these from the BG type, not from the colour-mode bit: the
 * map is a flat row-major array (8-bit entries for affine, 16-bit for
 * extended — tile, flips and palette in the entry), tiles are always
 * 256-colour, and the BGxPA..PD transform maps screen pixels into map
 * pixels. compose_text_bg cannot stand in for them: it walks the map
 * in 32x32 text blocks, decodes the tiles as 16-colour whenever the
 * colour-mode bit is clear (extended tile CNTs clear it:
 * GX_BG_EXTMODE_256x16PLTT is 0) and never applies the transform, so
 * an extended BG — the battle standby screen's ball picture on sub
 * BG3 — came out as smeared garbage across the whole screen. */
/* Converted extended palette, one per engine (see build_window_mask:
 * no scratch is shared between the two engines since Build 19) and
 * one more for the main engine's second band (compose_split): main
 * lane 0, main lane 1, sub. */
static u16 s_affinePltt[3][4096];

static void compose_affine_bg(const u8 *regs, u32 dc, int is_sub, int bg, u32 bgmode, u16 *out, BgBlend *blend,
                              const ComposeBand *band) {
    u16 cnt = reg_u16(regs, 8 + bg * 2);
    unsigned plane = 1u << bg;
    bool extended = extended_bg(bgmode, bg);
    bool wrap = (cnt & (1u << REG_G2_BG2CNT_AREAOVER_SHIFT)) != 0;
    const u8 *mapBytes = vram_ptr(bg_screen_addr(dc, cnt, is_sub, bgmode, bg));
    const u8 *chars = vram_ptr(bg_char_addr(dc, cnt, is_sub));
    int width, height;
    s16 pa, pb, pc, pd;
    s32 rx, ry;

    if ((dc & (0x100u << bg)) == 0) {
        return;
    }
    width = height = 128 << (cnt >> 14);
    int tilesWide = width / 8;

    /* Extended BGs take their colours from the BG extended palette —
     * this BG's own 8 KiB slot — when DISPCNT enables it; otherwise
     * the plain engine palette applies and the map's palette field is
     * meaningless, exactly like a 256-colour text BG. */
    bool useExt = extended && (dc & REG_GX_DISPCNT_BG_MASK) != 0;
    const u16 *extPltt = NULL;
    u16 stdColors[256];
    u16 *affinePltt = s_affinePltt[is_sub ? 2 : band->lane];
    if (useExt) {
        extPltt = (const u16 *)(void *)vram_ptr((is_sub ? HW_LCDC_VRAM_H : HW_LCDC_VRAM_E) + (u32)bg * 0x2000u);
        for (unsigned i = 0; i < 4096; i++) affinePltt[i] = rgb555_to_565(extPltt[i]);
    } else {
        const u16 *pltt = engine_bg_pltt(is_sub);
        for (unsigned i = 0; i < 256; i++) stdColors[i] = rgb555_to_565(pltt[i]);
    }

    read_bg_affine(is_sub, bg, &pa, &pb, &pc, &pd, &rx, &ry);
    rx += pb * (s32)band->y0;
    ry += pd * (s32)band->y0;
    for (unsigned y = band->y0; y < band->y1; ++y, rx += pb, ry += pd) {
        s32 sx = rx, sy = ry;
        for (unsigned x = 0; x < 256; ++x, sx += pa, sy += pc) {
            unsigned tx = (unsigned)(sx >> 8), ty = (unsigned)(sy >> 8);
            if (wrap) {
                tx &= (unsigned)width - 1;
                ty &= (unsigned)height - 1;
            } else if (tx >= (unsigned)width || ty >= (unsigned)height) {
                continue;
            }
            unsigned tile, palNum = 0;
            unsigned px = tx & 7, py = ty & 7;
            if (extended) {
                u16 entry = ((const u16 *)(const void *)mapBytes)[(ty >> 3) * (unsigned)tilesWide + (tx >> 3)];
                tile = entry & 1023;
                if (entry & 0x0400) px = 7 - px;
                if (entry & 0x0800) py = 7 - py;
                palNum = entry >> 12;
            } else {
                tile = mapBytes[(ty >> 3) * (unsigned)tilesWide + (tx >> 3)];
            }
            unsigned index = chars[tile * 64 + py * 8 + px];
            if (!index) continue;
            put_bg_pixel(out, blend, y * 256 + x, plane,
                         useExt ? affinePltt[palNum * 256 + index] : stdColors[index]);
        }
    }
}

/* GPU compositor stage 1 groundwork (gc_atlas.h): the text-layer test
 * of draw_bg_layer below, and compose_text_bg's inputs and output for
 * one layer, for the atlas / quad builder and its pixel-compare
 * harness. Read-only; the compose path does not call these. */
static bool text_layer(u32 bgmode, int bg, u16 cnt) {
    bool extended = extended_bg(bgmode, bg);
    if (extended && (cnt & REG_G2_BG0CNT_COLORMODE_MASK)) return false;
    return !(extended || (bg == 3 && bgmode == 1) || (bg >= 2 && bgmode == 2) || (bg == 2 && bgmode == 4));
}

bool PbW2_ComposeTextBgSource(const u8 *regs, int is_sub, int bgIndex, GcTextBg *bg) {
    u32 dc = reg_u32(regs, 0);
    u32 bgmode = dc & REG_GX_DISPCNT_BGMODE_MASK;
    u16 cnt = reg_u16(regs, 8 + bgIndex * 2);
    memset(bg, 0, sizeof *bg);
    if (!text_layer(bgmode, bgIndex, cnt)) return false;
    bg->enabled = (dc & (0x100u << bgIndex)) && !(bgIndex == 0 && (dc & REG_GX_DISPCNT_BG02D3D_MASK));
    bg->pw = ((cnt >> 14) & 1) ? 64 : 32;
    bg->ph = ((cnt >> 14) & 2) ? 64 : 32;
    bg->map = (const u16 *)(const void *)vram_ptr(bg_screen_addr(dc, cnt, is_sub, bgmode, bgIndex));
    bg->chars = vram_ptr(bg_char_addr(dc, cnt, is_sub));
    const u16 *pltt = bg_layer_pltt(dc, cnt, is_sub, bgIndex);
    for (unsigned i = 0; i < 256; i++) bg->colors[i] = rgb555_to_565(pltt[i]);
    bg->hofs = reg_u16(regs, 0x10u + (u32)bgIndex * 4u) & 0x1ffu;
    bg->vofs = reg_u16(regs, 0x12u + (u32)bgIndex * 4u) & 0x1ffu;
    bg->indexed256 = (cnt & 0x80u) != 0;
    return true;
}

void PbW2_ComposeTextBgReference(const u8 *regs, int is_sub, int bgIndex, u16 *out) {
    u32 dc = reg_u32(regs, 0);
    compose_text_bg(regs, dc, is_sub, bgIndex, dc & REG_GX_DISPCNT_BGMODE_MASK, out, NULL, &kFullBand);
}

bool PbW2_ComposeBitmapBgSource(const u8 *regs, int is_sub, int bgIndex, GcBitmapBg *bg) {
    u32 dc = reg_u32(regs, 0);
    u32 bgmode = dc & REG_GX_DISPCNT_BGMODE_MASK;
    u16 cnt = reg_u16(regs, 8 + bgIndex * 2);
    memset(bg, 0, sizeof *bg);
    /* compose_bitmap_bg's layers only (draw_bg_layer's first case). */
    if (!extended_bg(bgmode, bgIndex) || !(cnt & REG_G2_BG0CNT_COLORMODE_MASK)) return false;
    bg->enabled = (dc & (0x100u << bgIndex)) != 0;
    bg->direct = (cnt & 0x0004u) != 0;
    bg->wrap = (cnt & (1u << REG_G2_BG2CNT_AREAOVER_SHIFT)) != 0;
    bg->bitmap = vram_ptr(engine_bg_vram_base(is_sub) + bitmap_vram_base_byte(cnt));
    int width, height;
    bitmap_dims(cnt, &width, &height);
    bg->width = (unsigned)width;
    bg->height = (unsigned)height;
    if (!bg->direct) {
        const u16 *pltt = bg_layer_pltt(dc, cnt, is_sub, bgIndex);
        for (unsigned i = 0; i < 256; i++) bg->colors[i] = rgb555_to_565(pltt[i]);
    }
    read_bg_affine(is_sub, bgIndex, &bg->pa, &bg->pb, &bg->pc, &bg->pd, &bg->rx, &bg->ry);
    return true;
}

void PbW2_ComposeBitmapBgReference(const u8 *regs, int is_sub, int bgIndex, u16 *out) {
    u32 dc = reg_u32(regs, 0);
    compose_bitmap_bg(regs, dc, is_sub, bgIndex, dc & REG_GX_DISPCNT_BGMODE_MASK, out, NULL, &kFullBand);
}

static void draw_bg_layer(const u8 *regs, u32 dc, int is_sub, int bg, u32 bgmode, u16 *out, BgBlend *blend,
                          const ComposeBand *band) {
    u16 cnt = reg_u16(regs, 8 + bg * 2);

    bool extended = extended_bg(bgmode, bg);
    if (extended && (cnt & REG_G2_BG0CNT_COLORMODE_MASK)) {
        compose_bitmap_bg(regs, dc, is_sub, bg, bgmode, out, blend, band);
    } else if (extended || (bg == 3 && bgmode == 1) || (bg >= 2 && bgmode == 2) || (bg == 2 && bgmode == 4)) {
        /* An affine-family slot that is not a bitmap (bitmaps always
         * carry the colour-mode bit, checked above) is a tile BG. */
        compose_affine_bg(regs, dc, is_sub, bg, bgmode, out, blend, band);
    } else {
        compose_text_bg(regs, dc, is_sub, bg, bgmode, out, blend, band);
    }
}

static u32 engine_obj_vram_mapped(int is_sub) {
    u32 vramcnt;
    u8 bank;
    u32 map;

    if (is_sub) {
        if (s_subCache.replay) return s_subCache.inputs.objAddress;
        vramcnt = *(const u32 *)(pbw2_io + 0x240);
        bank = (u8)((vramcnt >> 24) & 0xffu);
        map = vramcnt_map_addr(bank, 3);
        if (map != 0u && vramcnt_mst(bank) == 2u) {
            return map;
        }
        return HW_DB_OBJ_VRAM;
    }
    vramcnt = *(const u32 *)(pbw2_io + 0x240);
    bank = (u8)(vramcnt & 0xffu);
    map = vramcnt_map_addr(bank, 0);
    if (map != 0u && vramcnt_mst(bank) == 2u) {
        return map;
    }
    return HW_OBJ_VRAM;
}

enum { OBJ_WINDOW_LIST = 4, OBJ_LISTS = 5, OBJ_COUNT = 128 };

typedef struct {
    u16 oam[OBJ_COUNT * 4];
    const u16 *palette;
    const u8 *vram;
    unsigned count[OBJ_LISTS];
    u8 index[OBJ_LISTS][OBJ_COUNT];
    bool oneDimensional;
    unsigned tileShift;
} ObjScene;

static void prepare_obj_scene(ObjScene *scene, u32 dc, int is_sub) {
    memset(scene->count, 0, sizeof scene->count);
    if (!(dc & 0x1000u)) return;
    memcpy(scene->oam, vram_ptr(is_sub ? HW_DB_OAM : HW_OAM), sizeof scene->oam);
    scene->vram = vram_ptr(engine_obj_vram_mapped(is_sub));
    scene->palette = (dc & REG_GX_DISPCNT_O_MASK) ? (const u16 *)vram_ptr(HW_LCDC_VRAM_G) : engine_obj_pltt(is_sub);
    scene->oneDimensional = (dc & REG_GX_DISPCNT_OBJMAP_CH_MASK) != 0;
    scene->tileShift = 5 + (scene->oneDimensional ? (dc >> REG_GX_DISPCNT_EXOBJ_SHIFT) & 3u : 0);
    /* Descending OAM order leaves the lower index on top at a priority tie. */
    for (int i = OBJ_COUNT - 1; i >= 0; --i) {
        const u16 *attributes = scene->oam + i * 4;
        if ((attributes[0] >> 14) > 2 || (attributes[0] & 0x300) == 0x200) continue;
        unsigned mode = (attributes[0] >> 10) & 3;
        unsigned list = mode == GX_OAM_MODE_OBJWND ? OBJ_WINDOW_LIST : (attributes[2] >> 10) & 3;
        scene->index[list][scene->count[list]++] = i;
    }
}

/* The GPU compositor's OBJ inputs (gc_atlas.h): the same OAM, OBJ
 * VRAM window, palette and mapping prepare_obj_scene uses. Read-only. */
bool PbW2_ComposeObjSource(const u8 *regs, int is_sub, GcObjScene *scene) {
    u32 dc = reg_u32(regs, 0);
    if (!(dc & 0x1000u) || (dc & REG_GX_DISPCNT_O_MASK)) return false;
    memcpy(scene->oam, vram_ptr(is_sub ? HW_DB_OAM : HW_OAM), sizeof scene->oam);
    scene->vram = vram_ptr(engine_obj_vram_mapped(is_sub));
    const u16 *palette = engine_obj_pltt(is_sub);
    for (unsigned i = 0; i < 256; ++i) scene->colors[i] = rgb555_to_565(palette[i]);
    scene->oneDimensional = (dc & REG_GX_DISPCNT_OBJMAP_CH_MASK) != 0;
    scene->tileShift = 5 + (scene->oneDimensional ? (dc >> REG_GX_DISPCNT_EXOBJ_SHIFT) & 3u : 0);
    return true;
}

static inline void put_obj_pixel(const ObjScene *scene, u16 *out, BgBlend *blend, u8 *window,
                                 u8 inside, unsigned pixel, unsigned paletteIndex) {
    if (!out) window[pixel] = inside;
    else if (!window || (window[pixel] & GX_WND_PLANEMASK_OBJ)) {
        u16 color = rgb555_to_565(scene->palette[paletteIndex]);
        out[pixel] = color;
        if (blend && blend->ink) blend->ink[pixel] = 0;
        if (blend && blend->track) {
            if (blend->first) blend->colors[pixel] = color;
            blend->planes[pixel] = GX_WND_PLANEMASK_OBJ;
        }
        if (blend && blend->cover) blend->cover[pixel] = 1;
        if (blend && blend->overGeo) blend->overGeo[pixel] = 0;
    }
}

/* An untransformed OBJ uses contiguous eight-pixel tile rows, including
 * when flipped. Skip transparent rows without visiting individual texels. */
static void draw_obj_tile_row(const ObjScene *scene, u16 *out, BgBlend *blend, u8 *window, u8 inside,
                              unsigned dst, unsigned count, unsigned px, bool flipped, unsigned base,
                              bool bpp8, unsigned paletteBase) {
    while (count) {
        unsigned start = px & 7;
        unsigned span = flipped ? start + 1 : 8 - start;
        if (span > count) span = count;
        const u8 *row = scene->vram + ((base + (px >> 3) * (bpp8 ? 64 : 32)) & 0x3ffffu);
        u32 lo;
        memcpy(&lo, row, sizeof lo);
        u32 hi = 0;
        if (bpp8) memcpy(&hi, row + 4, sizeof hi);
        if (lo | hi) {
            for (unsigned i = 0; i < span; ++i) {
                unsigned tx = flipped ? start - i : start + i;
                unsigned ci = bpp8 ? row[tx] : (lo >> (4 * tx)) & 15;
                if (ci) put_obj_pixel(scene, out, blend, window, inside, dst + i, paletteBase + ci);
            }
        }
        px = flipped ? px - span : px + span;
        count -= span;
        dst += span;
    }
}

static void draw_obj_layer(const ObjScene *scene, u16 *out, u8 *window, u8 inside, unsigned list, BgBlend *blend,
                           const ComposeBand *band) {
    static const u8 spw[3][4] = {{8, 16, 32, 64}, {16, 32, 32, 64}, {8, 8, 16, 32}};
    static const u8 sph[3][4] = {{8, 16, 32, 64}, {8, 8, 16, 32}, {16, 32, 32, 64}};
    for (unsigned i = 0; i < scene->count[list]; ++i) {
        const u16 *a = scene->oam + scene->index[list][i] * 4;
        unsigned shape = a[0] >> 14;
        unsigned size = a[1] >> 14;
        int width = spw[shape][size];
        int height = sph[shape][size];
        bool affine = (a[0] & 0x0100u) != 0;
        bool doubleSize = affine && (a[0] & 0x0200u);
        int boxWidth = doubleSize ? 2 * width : width;
        int boxHeight = doubleSize ? 2 * height : height;
        const u16 *matrix = scene->oam + 16 * ((a[1] >> 9) & 31);
        int pa = affine ? (s16)matrix[3] : (a[1] & 0x1000u) ? -256 : 256;
        int pb = affine ? (s16)matrix[7] : 0;
        int pc = affine ? (s16)matrix[11] : 0;
        int pd = affine ? (s16)matrix[15] : (a[1] & 0x2000u) ? -256 : 256;
        int xCenter = affine ? width * 128 : pa < 0 ? (width - 1) * 256 : 0;
        int yCenter = affine ? height * 128 : pd < 0 ? (height - 1) * 256 : 0;
        int xOrigin = affine ? -boxWidth / 2 : 0;
        int yOrigin = affine ? -boxHeight / 2 : 0;
        bool bpp8 = (a[0] & 0x2000) != 0;
        unsigned tile_bytes = bpp8 ? 64 : 32;
        unsigned tile_base = (a[2] & 0x3ffu) << scene->tileShift;
        unsigned tile_row_bytes = scene->oneDimensional ? (width >> 3) * tile_bytes : 0x400;
        int xs = a[1] & 0x1ff;
        int ypos = a[0] & 255;
        if (xs >= 256) xs -= 512;
        if (ypos >= 192) ypos -= 256;
        /* Clip screen bounds once per sprite. Advance the affine origin to
         * the first visible pixel so offscreen work never enters the loop. */
        int left = xs < 0 ? -xs : 0;
        int right = xs + boxWidth > 256 ? 256 - xs : boxWidth;
        int top = ypos < 0 ? -ypos : 0;
        int bottom = ypos + boxHeight > 192 ? 192 - ypos : boxHeight;
        /* The band's rows only (the whole screen unless split). */
        if (top < (int)band->y0 - ypos) top = (int)band->y0 - ypos;
        if (bottom > (int)band->y1 - ypos) bottom = (int)band->y1 - ypos;
        if (left >= right || top >= bottom) continue;
        int sxAtLeft = xCenter + (xOrigin + left) * pa;
        int syAtLeft = yCenter + (xOrigin + left) * pc;
        for (int yo = top; yo < bottom; ++yo) {
            int y = ypos + yo;
            int sx = sxAtLeft + (yOrigin + yo) * pb;
            int sy = syAtLeft + (yOrigin + yo) * pd;
            if (!affine) {
                unsigned py = sy >> 8;
                unsigned base = tile_base + (py >> 3) * tile_row_bytes + (py & 7) * (tile_bytes >> 3);
                draw_obj_tile_row(scene, out, blend, window, inside, y * 256 + xs + left, right - left,
                                  sx >> 8, pa < 0, base, bpp8, bpp8 ? 0 : (a[2] >> 12) * 16u);
                continue;
            }
            for (int xo = left; xo < right; ++xo, sx += pa, sy += pc) {
                int x = xs + xo;
                unsigned addr;
                unsigned px = sx >> 8, py = sy >> 8;
                unsigned ci, paletteIndex;
                if (px >= (unsigned)width || py >= (unsigned)height) continue;
                addr = tile_base + (py >> 3) * tile_row_bytes + (py & 7u) * (tile_bytes >> 3)
                     + (px >> 3) * tile_bytes;
                if (bpp8) {
                    addr += px & 7u;
                    ci = scene->vram[addr & 0x3ffffu];
                    paletteIndex = ci;
                } else {
                    addr += (px & 7u) >> 1;
                    u8 nib = scene->vram[addr & 0x3ffffu];
                    ci = (px & 1) ? (nib >> 4) : (nib & 0x0f);
                    paletteIndex = (a[2] >> 12) * 16u + ci;
                }
                if (ci) put_obj_pixel(scene, out, blend, window, inside, y * 256 + x, paletteIndex);
            }
        }
    }
}

static void apply_window_rect(u8 *window, u16 xBounds, u16 yBounds, u8 mask) {
    unsigned left = xBounds >> 8, right = xBounds & 255;
    unsigned top = yBounds >> 8, bottom = yBounds & 255;
    if (left == right || top == bottom) return;
    for (unsigned y = 0; y < 192; ++y) {
        bool within = top < bottom ? y >= top && y < bottom : y >= top || y < bottom;
        if (!within) continue;
        u8 *row = window + y * 256;
        if (left < right) {
            memset(row + left, mask, right - left);
        } else {
            memset(row, mask, right);
            memset(row + left, mask, 256 - left);
        }
    }
}

static u8 *build_window_mask(const u8 *regs, u32 dc, int is_sub, const ObjScene *objects) {
    /* One mask buffer + rectangle cache per engine: since Build 19
     * the two engines can compose concurrently (the sub engine runs
     * on the compose worker), so no compose scratch may be shared
     * between them. Indexed by is_sub everywhere below. */
    static u8 window[2][256 * 192];
    static u8 lastRegs[2][12];
    static unsigned lastEnabled[2];
    u8 *mask = window[is_sub];
    unsigned enabled = (dc >> 13) & 7;
    if (!enabled) return NULL;
    /* Rectangle masks depend only on WIN0H through WINOUT and the enable bits.
     * An OBJ window also depends on OAM and character data. */
    if (!(enabled & GX_WNDMASK_OW)) {
        if (lastEnabled[is_sub] == enabled &&
            memcmp(lastRegs[is_sub], regs + 0x40, sizeof lastRegs[is_sub]) == 0)
            return mask;
        memcpy(lastRegs[is_sub], regs + 0x40, sizeof lastRegs[is_sub]);
        lastEnabled[is_sub] = enabled;
    } else {
        lastEnabled[is_sub] = 0;
    }
    u16 outside = reg_u16(regs, 0x4a);
    memset(mask, outside & 0x3f, sizeof window[is_sub]);
    if (enabled & GX_WNDMASK_OW) draw_obj_layer(objects, NULL, mask, (outside >> 8) & 0x3f, OBJ_WINDOW_LIST, NULL, &kFullBand);
    /* Window 0 takes precedence over window 1, then over the OBJ window. */
    u16 inside = reg_u16(regs, 0x48);
    if (enabled & GX_WNDMASK_W1) apply_window_rect(mask, reg_u16(regs, 0x42), reg_u16(regs, 0x46), (inside >> 8) & 0x3f);
    if (enabled & GX_WNDMASK_W0) apply_window_rect(mask, reg_u16(regs, 0x40), reg_u16(regs, 0x44), inside & 0x3f);
    return mask;
}

static void apply_master_bright(u16 *fb, unsigned pixels, u16 reg) {
    u16 mode = reg & REG_GX_MASTER_BRIGHT_E_MOD_MASK;
    u32 factor = reg & REG_GX_MASTER_BRIGHT_E_VALUE_MASK;
    int brighten = mode == REG_GX_MASTER_BRIGHT_MODE_UP;

    if (factor == 0 || (!brighten && mode != REG_GX_MASTER_BRIGHT_MODE_DOWN)) {
        return;
    }
    if (factor >= 16) {
        memset(fb, brighten ? 0xff : 0, pixels * sizeof(*fb));
        return;
    }
    /* For a fade to white, darken the complement. Red and blue have
     * enough bits between them to multiply both lanes together. */
    u16 invert = brighten ? 0xffff : 0;
    for (u32 i = 0; i < pixels; ++i) {
        unsigned color = fb[i] ^ invert;
        unsigned rb = (((color & 0xf81f) * factor) >> 4) & 0xf81f;
        unsigned g = (((color & 0x07e0) * factor) >> 4) & 0x07e0;
        fb[i] = (color - (rb | g)) ^ invert;
    }
}

static unsigned layer_brightness(unsigned color, unsigned factor, bool brighten) {
    if (brighten) return color + (((63 - color) * factor + 8) >> 4);
    return color - ((color * factor + 7) >> 4);
}

static u16 brighten_pixel(u16 color, unsigned factor, bool brighten) {
    unsigned r = layer_brightness((color >> 11) * 2, factor, brighten);
    unsigned g = layer_brightness((color >> 5) & 63, factor, brighten);
    unsigned b = layer_brightness((color & 31) * 2, factor, brighten);
    return (u16)(((r >> 1) << 11) | (g << 5) | (b >> 1));
}

static void apply_layer_brightness(u16 *out, const BgBlend *blend, u16 bldcnt, unsigned factor) {
    unsigned targets = bldcnt & 0x3f;
    if (!targets || !factor) return;
    bool brighten = (bldcnt & REG_G2_BLDCNT_EFFECT_MASK) == REG_G2_BLDCNT_EFFECT_INCREASE;
    if (factor > 16) factor = 16;
    for (unsigned i = 0; i < 256 * 192; ++i) {
        if (!(blend->planes[i] & targets) || (blend->window && !(blend->window[i] & G2_WND_EFFECT))) continue;
        out[i] = brighten_pixel(out[i], factor, brighten);
    }
}

/* Display capture latch. A DS captures during the frame after the
 * V-blank that armed it, so a game may hand the destination bank to
 * the texture engine on its very next update: the field's encounter
 * transition (encounter_effect_capture.c) arms a 3D capture into bank
 * D in a V-blank task and maps bank D as a texture the frame after.
 * Here the capture runs at a present, which can come after that
 * update. With gpu_compose = draw it always does: a GPU-composed
 * published frame skips the CPU compose (take_gc_top), so the capture
 * waits for the next read-back frame, by which time bank D is no
 * longer LCDC, the capture was dropped, and the transition drew an
 * empty texture (every texel transparent: no GPU batches, a software
 * frame showing nothing). The game thread latches the armed capture
 * right after its V-blank handler (PbW2_ComposeLatchCapture), while the
 * bank is still the LCDC's, and a latched capture writes the bank even
 * if it has been remapped since. Bank storage is the same either way
 * (PbW2_VramMap), and the write bumps the bank's revision, so the
 * texture caches pick the picture up. */
static u32 s_captureLatch;

void PbW2_ComposeLatchCapture(void) {
    u32 capture = reg_GX_DISPCAPCNT;
    u32 latch = 0;
    if ((capture & REG_GX_DISPCAPCNT_E_MASK) && !(capture & (1u << REG_GX_DISPCAPCNT_SRCB_SHIFT))) {
        const u8 banks[] = {reg_GX_VRAMCNT_A, reg_GX_VRAMCNT_B, reg_GX_VRAMCNT_C, reg_GX_VRAMCNT_D};
        if (banks[(capture >> REG_GX_DISPCAPCNT_DEST_SHIFT) & 3] == GX_VRAMCNT_LCDC) latch = capture;
        else if (__atomic_load_n(&s_captureLatch, __ATOMIC_RELAXED) == capture) return; /* still pending */
    }
    __atomic_store_n(&s_captureLatch, latch, __ATOMIC_RELAXED);
}

static void capture_main(u16 *out, u32 dc) {
    u32 capture = reg_GX_DISPCAPCNT;
    unsigned displayBank = (dc >> 18) & 3;
    unsigned displayMode = (dc & REG_GX_DISPCNT_MODE_MASK) >> REG_GX_DISPCNT_MODE_SHIFT;
    u16 *source = PbW2_VramMap((void *)(uintptr_t)(HW_LCDC_VRAM_A + displayBank * 0x20000));

    if ((capture & REG_GX_DISPCAPCNT_E_MASK) && !(capture & (1u << REG_GX_DISPCAPCNT_SRCB_SHIFT))) {
        static const unsigned heights[] = {128, 64, 128, 192};
        unsigned size = (capture >> REG_GX_DISPCAPCNT_WSIZE_SHIFT) & 3;
        unsigned width = size ? 256 : 128;
        unsigned destBank = (capture >> REG_GX_DISPCAPCNT_DEST_SHIFT) & 3;
        const u8 banks[] = {reg_GX_VRAMCNT_A, reg_GX_VRAMCNT_B, reg_GX_VRAMCNT_C, reg_GX_VRAMCNT_D};
        unsigned mode = (capture >> REG_GX_DISPCAPCNT_MOD_SHIFT) & 3;
        unsigned eva = capture & 31;
        unsigned evb = (capture >> REG_GX_DISPCAPCNT_EVB_SHIFT) & 31;
        unsigned writeOffset = ((capture >> 18) & 3) * 0x4000;
        unsigned readOffset = displayMode == 2 ? 0 : ((capture >> 26) & 3) * 0x4000;
        static u16 capture3d[256 * 192];
        int source3d = (capture & (1u << REG_GX_DISPCAPCNT_SRCA_SHIFT)) != 0;
        if (source3d && mode != 1) {
            PbW2_G3RasterCapture(capture3d);
        }
        if (eva > 16) eva = 16;
        if (evb > 16) evb = 16;
        bool latched = __atomic_load_n(&s_captureLatch, __ATOMIC_RELAXED) == capture;
        if (banks[destBank] == GX_VRAMCNT_LCDC || latched) {
            static unsigned s_latchedLogs;
            if (banks[destBank] != GX_VRAMCNT_LCDC && s_latchedLogs < 4) {
                ++s_latchedLogs;
                Log_Line("GX", "display capture into bank %c written after the game remapped it (VRAMCNT 0x%02x): "
                               "armed while it was LCDC",
                         'A' + destBank, banks[destBank]);
            }
            u32 bankAddress = HW_LCDC_VRAM_A + destBank * 0x20000;
            u16 *dest = PbW2_VramMap((void *)(uintptr_t)bankAddress);
            for (unsigned y = 0; y < heights[size]; ++y) {
                for (unsigned x = 0; x < width; ++x) {
                    unsigned i = y * width + x;
                    u16 rgb = out[y * 256 + x];
                    u16 a = source3d && mode != 1 ? capture3d[y * 256 + x]
                                     : (rgb >> 11) | ((rgb >> 1) & 0x03e0) | ((rgb & 31) << 10) | 0x8000;
                    u16 b = banks[displayBank] == GX_VRAMCNT_LCDC ? source[(readOffset + i) & 0xffff] : 0;
                    u16 pixel = mode == 0 ? a : b;
                    if (mode >= 2) {
                        pixel = (a | b) & 0x8000;
                        unsigned weightA = (a & 0x8000) ? eva : 0;
                        unsigned weightB = (b & 0x8000) ? evb : 0;
                        for (unsigned shift = 0; shift < 15; shift += 5) {
                            unsigned channel = ((((a >> shift) & 31) * weightA) + (((b >> shift) & 31) * weightB)) >> 4;
                            pixel |= (channel > 31 ? 31 : channel) << shift;
                        }
                    }
                    dest[(writeOffset + i) & 0xffff] = pixel;
                }
            }
            unsigned written = width * heights[size];
            unsigned first = 0x10000 - writeOffset;
            if (first > written) first = written;
            PbW2_VramNoteLcdcWrite(bankAddress + 2 * writeOffset, 2 * first);
            if (written > first) PbW2_VramNoteLcdcWrite(bankAddress, 2 * (written - first));
        }
        __atomic_store_n(&s_captureLatch, 0, __ATOMIC_RELAXED);
        if (reg_GX_DISPCAPCNT == capture) reg_GX_DISPCAPCNT = capture & ~REG_GX_DISPCAPCNT_E_MASK;
    }
    if (displayMode == 2) {
        for (unsigned i = 0; i < 256 * 192; ++i) out[i] = rgb555_to_565(source[i]);
    }
}

static u16 s_sides[64 * 192];
static bool s_haveSides, s_haveNativeTop;
static u16 s_nativeTop[PBW2_NATIVE_TOP_WIDTH * PBW2_NATIVE_TOP_HEIGHT];
static u16 s_wideTop[WL_WIDE_WIDTH * WL_HEIGHT], s_wideBottom[WL_WIDE_WIDTH * WL_HEIGHT];
static bool s_haveWideTop, s_haveWideBottom;

const u16 *PbW2_NativeTop(void) {
    return s_haveNativeTop ? s_nativeTop : NULL;
}

static const u16 *s_gcTop, *s_gcTopRight;
static u32 s_gcTopSeq;
static u16 s_gcTopBright;
static bool s_gcTopText;
static int s_gcTopSet = -1;

u16 PbW2_ComposeGcTopBright(void) {
    return s_gcTop ? s_gcTopBright : 0;
}

void PbW2_MasterBright565(u16 *fb, unsigned pixels, u16 reg) {
    apply_master_bright(fb, pixels, reg);
}

const u16 *PbW2_ComposeGcTop(u32 *seq) {
    if (s_gcTop && seq) *seq = s_gcTopSeq;
    return s_gcTop;
}

const u16 *PbW2_ComposeGcTopRight(void) {
    return s_gcTop ? s_gcTopRight : NULL;
}

void PbW2_ComposeReleaseGcTop(void) {
#ifdef PBW2_GPU_GEOMETRY
    if (s_gcTop) PbW2_GcRelease();
#endif
    s_gcTop = s_gcTopRight = NULL;
    s_gcTopSet = -1;
}

/* GPU compositor stage 2: a flat present of a GPU-composed published
 * frame shows the compositor's newest finished picture instead of
 * composing the main engine. Two tries: the game thread may reclaim
 * the newest set between the pick and the acquire. A stereo present
 * (an eye shift set; gpu_compose_stereo) takes only a stereo set, with
 * both eyes, and a flat present only a flat one: a frame composed for
 * the other kind (the slider just moved) stays on the CPU. */
static bool take_gc_top(void) {
#ifdef PBW2_GPU_GEOMETRY
    bool stereo = s_eyeShiftSetting != 0;
    if (PbW2_GpuComposeLevel() != GPUC_DRAW ||
        !(stereo ? PbW2_GpuComposeStereoAllowed() : PbW2_GpuComposePresentAllowed()) || !PbW2_G3PublishedGc())
        return false;
    for (int attempt = 0; attempt < 2; ++attempt) {
        uint32_t seq = 0;
        int set = PbW2_GcNewestDone(&seq);
        if (set < 0) break;
        const u16 *pic = PbW2_GcAcquire(set, seq);
        const u16 *right = pic && stereo ? PbW2_GcRight(set) : NULL;
        if (pic && (PbW2_GcStereo(set) != stereo || (stereo && !right))) {
            PbW2_GcRelease();
            break;
        }
        if (pic) {
            s_gcTop = pic;
            s_gcTopRight = right;
            s_gcTopSeq = seq;
            s_gcTopBright = PbW2_GcBright(set);
            s_gcTopText = PbW2_GcText(set);
            s_gcTopSet = set;
            return true;
        }
    }
    PbW2_GpuComposeNoteFallback();
#endif
    return false;
}

const u16 *PbW2_WideTop(void) {
    return s_haveWideTop ? s_wideTop : NULL;
}

const u16 *PbW2_WideBottom(void) {
    return s_haveWideBottom ? s_wideBottom : NULL;
}

/* A wide 2D layout declines (the centred picture stands) when the
 * engine is not in plain graphics mode, is forced blank, or carries
 * the 3D layer on BG0 — that screen belongs to the 3D wide path.
 * Display capture armed on the main engine declines both screens:
 * capture frames are transitions, and a layout must not flicker. */
static bool layout_declined(const u8 *regs) {
    u32 dc = reg_u32(regs, 0);
    if (dc & 0x80u) return true;
    if (((dc >> REG_GX_DISPCNT_MODE_SHIFT) & 3) != 1) return true;
    if (dc & REG_GX_DISPCNT_BG02D3D_MASK) return true;
    return false;
}

static void log_layout_change(int isTop, const char *name) {
    static const char *s_lastTop, *s_lastBottom;
    const char **last = isTop ? &s_lastTop : &s_lastBottom;
    if (name == *last) return;
    *last = name;
    Log_Line("WIDE", "layout %s: %s", isTop ? "top" : "bottom", name ? name : "none");
}

static bool s_menuEdges;

void PbW2_ComposeSetMenuEdges(bool enabled) {
    s_menuEdges = enabled;
}

static void apply_wide_layouts(int main_upper, u16 *main_fb, u16 *sub_fb) {
    u16 *top_fb = main_upper ? main_fb : sub_fb;
    u16 *bottom_fb = main_upper ? sub_fb : main_fb;
    const u8 *top_regs = main_upper ? pbw2_io : pbw2_io + 0x1000;
    const u8 *bottom_regs = main_upper ? pbw2_io + 0x1000 : pbw2_io;
    unsigned count = 0;
    const char *name = NULL;
    const WlPart *parts;

    PbW2_WideSetFrameContext(main_upper);
    if (!PbW2_G3WideEnabled() || (reg_GX_DISPCAPCNT & REG_GX_DISPCAPCNT_E_MASK)) {
        log_layout_change(1, NULL);
        log_layout_change(0, NULL);
        return;
    }
    parts = PbW2_WideLayoutTop(&count, &name);
    if (top_fb && parts && !layout_declined(top_regs)) {
        PbW2_WideApplyLayout(top_fb, s_wideTop, parts, count);
        s_haveWideTop = true;
        log_layout_change(1, name);
    } else if (top_fb && !parts && !layout_declined(top_regs) &&
               s_menuEdges && PbW2_MenuEdges(top_fb, s_wideTop)) {
        s_haveWideTop = true;
        log_layout_change(1, "flat menu edges");
    } else {
        log_layout_change(1, NULL);
        /* The top screen's 3D frames have their own wide path; only a
         * 2D top (no 3D on BG0) is a table candidate. */
        if (top_fb && !parts && !layout_declined(top_regs)) PbW2_WideSurvey(1, top_fb);
    }
    parts = PbW2_WideLayoutBottom(&count, &name);
    if (bottom_fb && parts && !layout_declined(bottom_regs)) {
        PbW2_WideApplyLayout(bottom_fb, s_wideBottom, parts, count);
        s_haveWideBottom = true;
        log_layout_change(0, name);
    } else {
        log_layout_change(0, NULL);
        if (bottom_fb && !parts && !layout_declined(bottom_regs)) PbW2_WideSurvey(0, bottom_fb);
    }
}

const u16 *PbW2_TopSides(void) {
    return s_haveSides ? s_sides : NULL;
}

/* The last main compose's extension-gate inputs (see the header).
 * Written by compose_engine for the main engine only, read by
 * present when an eye's variant changes. The right-eye compose
 * runs on the compose worker; present reads the snapshot only
 * after joining it, the same discipline as s_haveSides. */
static PbW2_ExtendGate s_extendGate;

const PbW2_ExtendGate *PbW2_ComposeExtendGate(void) {
    return &s_extendGate;
}

/* The main engine's last "pixels the alpha effect blended" mask (DS
 * pixels; NULL without an alpha effect), for the harness. */
static const u8 *s_mainBlended;
const u8 *PbW2_ComposeBlendedMask(void) {
    return s_mainBlended;
}

/* Ink pass for a GPU-composed top (main engine only; the sub engine may
 * compose concurrently on the worker, so every use also checks
 * !is_sub): compose_engine runs its 2D layers as usual for the sharp-
 * text ink and the DS picture the stamp samples its glyph colours
 * from, but treats the 3D layer as unknown - no raster, no native top,
 * no capture, no census. Ink drawn behind the 3D layer downgrades to
 * the DS rendering (the 3D may cover it); layers in front of it get
 * native glyphs exactly as with the native top. */
static bool s_inkOnly;
/* Counts main-engine composes (any thread), so the ink pass's reuse
 * (setting text_reuse) can tell that no other main compose ran since
 * its own: the blend mask and extend gate a compose leaves behind are
 * then still the ones its cached frame left. */
static unsigned s_mainComposeSerial;

/* The harness's record of which native top pixels the last main
 * compose brightened (NULL when it did not use native_brightness). */
static u8 s_nativeBrightMask[PBW2_NATIVE_TOP_WIDTH * PBW2_NATIVE_TOP_HEIGHT];
static const u8 *s_mainBrightMask;
const u8 *PbW2_ComposeNativeBrightMask(void) {
    return s_mainBrightMask;
}

/* Setting gpu_compose_bright: the brightness effect on the native top
 * (s_nativeTop, already composed). A native pixel's top layer is the
 * 2D layer in front of the 3D layer at its DS pixel (planes, front
 * layers only), else BG0 where the native 3D shows (as the native loop
 * decides it), else the layer behind the 3D layer (underPlanes); the
 * margins are the 3D layer or the backdrop, through their DS edge
 * pixel's window, as the native loop draws them. Then the DS planes
 * get BG0 back where the 3D layer shows (bg0Planes) for
 * apply_layer_brightness. */
static void native_brightness(const u16 *geometry, const u8 *window, u8 *planes, const u8 *underPlanes,
                              const u8 *bg0Planes, u16 bldcnt, unsigned factor) {
    unsigned targets = bldcnt & 0x3f;
    bool brighten = (bldcnt & REG_G2_BLDCNT_EFFECT_MASK) == REG_G2_BLDCNT_EFFECT_INCREASE;
    if (factor > 16) factor = 16;
    bool unit = PbW2_G3NativeUnit();
    unsigned left = unit ? 72 : 40;
    for (unsigned y = 0; y < PBW2_NATIVE_TOP_HEIGHT; ++y) {
        unsigned dsRow = NativeWide_Row(unit, y) * 256;
        u16 *row = s_nativeTop + y * PBW2_NATIVE_TOP_WIDTH;
        const u16 *native = geometry + y * PBW2_NATIVE_TOP_WIDTH;
        for (unsigned x = 0; x < PBW2_NATIVE_TOP_WIDTH; ++x) {
            unsigned i = dsRow + NativeWide_Column(unit, x);
            bool shows3d = (native[x] & 0x8000) && (!window || (window[i] & GX_WND_PLANEMASK_BG0));
            unsigned plane;
            if (x < left || x >= 400 - left || (unit && (y < 24 || y >= 216))) plane = shows3d ? GX_WND_PLANEMASK_BG0 : 1u << 5;
            else plane = planes[i] ? planes[i] : shows3d ? GX_WND_PLANEMASK_BG0 : underPlanes[i];
            bool acts = (plane & targets) && (!window || (window[i] & G2_WND_EFFECT));
            s_nativeBrightMask[y * PBW2_NATIVE_TOP_WIDTH + x] = acts;
            if (acts) row[x] = brighten_pixel(row[x], factor, brighten);
        }
    }
    for (unsigned i = 0; i < 256 * 192; ++i)
        if (!planes[i]) planes[i] = bg0Planes[i];
    s_mainBrightMask = s_nativeBrightMask;
}

/* 2D draw split (setting compose_split, SYSTEM tab, default on). The
 * main engine's BG and OBJ layers are drawn in two bands of rows, the
 * top half by the present thread and the bottom half by a helper on
 * core 2, which present installs as the row runner. Each pixel is
 * written from its own row's inputs only (the layer functions above),
 * and each band draws the layers in the same order as the serial
 * compose, so the picture is the same pixels.
 *
 * compose_engine records the layers between the steps that read or
 * write whole frames (the 3D layer) as a run, and draws a run at
 * once: split when the present asked for it for this compose, else
 * on the whole screen exactly as before. The sub engine, the stereo
 * right eye on the compose worker and test-g3 never split. */
static PbW2_ComposeRowRunner s_rowRunner;
static bool s_rowSplitNow;

void PbW2_ComposeSetRowRunner(PbW2_ComposeRowRunner runner) {
    s_rowRunner = runner;
}

void PbW2_ComposeSetRowSplit(bool on) {
    __atomic_store_n(&s_rowSplitNow, on, __ATOMIC_RELAXED);
}

enum { LAYER_OPS_MAX = 4 * 5 };
typedef struct {
    s8 bg; /* -1: the OBJ layer of priority pri */
    u8 pri;
    BgBlend *blend;
} LayerOp;

typedef struct {
    const u8 *regs;
    u32 dc, bgmode;
    int is_sub;
    u16 *out;
    u8 *window;
    const ObjScene *objects;
    unsigned count;
    LayerOp ops[LAYER_OPS_MAX];
} LayerRun;

static void run_layers_band(const LayerRun *run, const ComposeBand *band) {
    for (unsigned i = 0; i < run->count; ++i) {
        const LayerOp *op = &run->ops[i];
        if (op->bg >= 0)
            draw_bg_layer(run->regs, run->dc, run->is_sub, op->bg, run->bgmode, run->out, op->blend, band);
        else
            draw_obj_layer(run->objects, run->out, run->window, 0, op->pri, op->blend, band);
    }
}

static void run_layers_lane(void *ctx, unsigned lane) {
    const ComposeBand band = {lane ? 96u : 0u, lane ? 192u : 96u, lane};
    run_layers_band(ctx, &band);
}

static void add_layer(LayerRun *run, int bg, unsigned pri, BgBlend *blend) {
    LayerOp *op = &run->ops[run->count++];
    op->bg = (s8)bg;
    op->pri = (u8)pri;
    op->blend = blend;
}

static void flush_layers(LayerRun *run) {
    if (!run->count) return;
    if (run->is_sub || !__atomic_load_n(&s_rowSplitNow, __ATOMIC_RELAXED) || !s_rowRunner ||
        !s_rowRunner(run_layers_lane, run))
        run_layers_band(run, &kFullBand);
    run->count = 0;
}

static void compose_engine(const u8 *regs, int is_sub, u16 *out, u32 *ink) {
    /* One blend state per engine: the main and sub engines can
     * compose concurrently since Build 19 (sub on the compose
     * worker), so the blend state is per-engine like the window
     * mask and the affine palette above. */
    static BgBlend s_blends[2];
    BgBlend *bg_blend = &s_blends[is_sub];
    static u16 underGeometry[256 * 192];
    const u16 *nativeFrame = NULL;
    BgBlend *blend = NULL;
    u32 dc = reg_u32(regs, 0);
    u32 bgmode = dc & REG_GX_DISPCNT_BGMODE_MASK;
    u16 backdrop;
    int pri;
    int bg;
    u32 i;

    if (!is_sub) __atomic_add_fetch(&s_mainComposeSerial, 1, __ATOMIC_RELAXED);
    if ((dc & 0x80u) || (dc & REG_GX_DISPCNT_MODE_MASK) == 0) {
        memset(out, 0xff, 256u * 192u * sizeof(*out));
        return;
    }
    backdrop = rgb555_to_565(engine_bg_pltt(is_sub)[0]);
    for (i = 0; i < 256u * 192u; i++) {
        out[i] = backdrop;
    }
    ObjScene objects;
    prepare_obj_scene(&objects, dc, is_sub);
    /* GPU compositor stage 0 (setting gpu_compose, default DRAW): count
     * which frames the GPU path could take. Reads only; one branch
     * when off. */
    bool inkOnly = s_inkOnly && !is_sub;
    if (PbW2_GpuComposeEnabled() && !inkOnly)
        PbW2_GpuComposeCensus(regs, is_sub, (dc & 0x1000u) ? objects.oam : NULL);
    u8 *window = build_window_mask(regs, dc, is_sub, &objects);
    u16 bldcnt = reg_u16(regs, 0x50);
    unsigned effect = bldcnt & REG_G2_BLDCNT_EFFECT_MASK;
    unsigned factor = reg_u16(regs, 0x54) & 31;
    bool layerBrightness = (effect == REG_G2_BLDCNT_EFFECT_INCREASE || effect == REG_G2_BLDCNT_EFFECT_DECREASE)
                           && (bldcnt & 0x3f) && factor;
    bool layerAlpha = effect == REG_G2_BLDCNT_EFFECT_ALPHA && (bldcnt & 0x3f) && (bldcnt & 0x3f00);
    /* Whether BG0 itself takes part in the effect. The wide side
     * extension replaces only BG0 (the 3D layer), so an effect aimed
     * at other layers must not veto it - weather and flash blends
     * strobed the wide picture off and on. An effect that does
     * touch BG0 still vetoes the native handoff below (the
     * unmodified GPU frame would mismatch the modified centre
     * across the whole screen); the side margins are decoupled
     * from these terms - see sidesExtend in the BG0 branch. */
    bool bg0Brightness = (effect == REG_G2_BLDCNT_EFFECT_INCREASE || effect == REG_G2_BLDCNT_EFFECT_DECREASE)
                         && (bldcnt & 0x0001) && factor;
    /* Only BG0 as a FIRST target vetoes the native handoff. BG0 as a
     * second target alone (field BLDCNT 0x1b44 the game leaves armed
     * after battles and other transitions until the field menu
     * rewrites it to 0x0081) changes only pixels where a first-target
     * layer sits in front of the 3D layer; the native top takes those
     * pixels from the DS-resolution composite (cover mask below), so
     * the result is exact. Vetoing it here dropped the native top and
     * sharp text until the player opened the Bag - the long-standing
     * "settings don't stick through transitions" report. */
    bool bg0Alpha = effect == REG_G2_BLDCNT_EFFECT_ALPHA && (bldcnt & 0x0001);
    /* Setting gpu_compose_bright (off: unchanged): a brightness effect
     * keeps the native top, brightened per native pixel by its own top
     * layer (front 2D layer, else the native 3D, else the layer behind
     * it), as the GPU compositor draws it. */
    bool nativeBright = layerBrightness && !is_sub && PbW2_GpuComposeBrightAllowed();
    if (!is_sub) {
        /* Observation only, for present's variant-change logging:
         * the inputs this compose's extension gate is decided by,
         * plus the wide camera's POWCNT routing bit (read from the
         * io block directly - the regs pointer here can be the
         * right-eye compose's 0x70-byte register copy, which does
         * not cover 0x304). */
        s_extendGate.publishedWide = PbW2_G3PublishedWide();
        s_extendGate.displayMode = (int)((dc >> 16) & 3);
        s_extendGate.bg0Brightness = bg0Brightness;
        s_extendGate.bg0Alpha = bg0Alpha;
        s_extendGate.publishedNative = PbW2_G3PublishedNative();
        s_extendGate.bg0On3d = (dc & REG_GX_DISPCNT_BG02D3D_MASK) != 0;
        s_extendGate.powcntRouted = (*(const u16 *)(pbw2_io + 0x304) & 0x8000u) != 0;
    }
    bg_blend->window = window;
    bg_blend->unknownUnder = false;
    bg_blend->track = layerAlpha || layerBrightness;
    bg_blend->first = 0;
    bg_blend->ink = ((dc >> REG_GX_DISPCNT_MODE_SHIFT) & 3) == 1 ? ink : NULL;
    /* Master brightness no longer vetoes native text: compose applies
     * it to the finished frame (and to the native top and sides), and
     * the native stamp samples its colours from that brightened
     * frame, so glyphs fade with everything else. The old veto made
     * sharp text downgrade to the DS-resolution rendering for the
     * whole length of every fade. */
    /* An armed alpha effect no longer vetoes native text wholesale:
     * the glyph pixels it actually blends (and stamp targets it
     * blended) downgrade one by one through bg_blend->blended. */
    static u8 s_blendedMask[2][256 * 192];
    bg_blend->blended = NULL;
    bg_blend->cover = NULL;
    bg_blend->overGeo = NULL;
    static u8 s_underPlanes[256 * 192];
    static u8 s_bg0Planes[256 * 192];
    /* Kept for every alpha frame (mega-perf-9): besides the glyph
     * downgrade it is the harness's record of which pixels blended. */
    if (layerAlpha) {
        memset(s_blendedMask[is_sub], 0, sizeof s_blendedMask[is_sub]);
        bg_blend->blended = s_blendedMask[is_sub];
    }
    if (!is_sub) s_mainBlended = layerAlpha ? s_blendedMask[0] : NULL;
    if (!is_sub && !inkOnly) s_mainBrightMask = NULL;
    bg_blend->nativeText = bg_blend->ink && !layerBrightness &&
                          (is_sub || !(reg_GX_DISPCAPCNT & REG_GX_DISPCAPCNT_E_MASK));
    bg_blend->track |= bg_blend->nativeText;
    if (window || bg_blend->track || bg_blend->ink) blend = bg_blend;
    if (bg_blend->track) memset(bg_blend->planes, 1u << 5, sizeof(bg_blend->planes));
    if (layerAlpha) {
        u16 alpha = reg_u16(regs, 0x52);
        blend = bg_blend;
        blend->first = bldcnt & 0x3f;
        blend->second = (bldcnt >> 8) & 0x3f;
        blend->eva = alpha & 31;
        blend->evb = (alpha >> 8) & 31;
        if (blend->eva > 16) {
            blend->eva = 16;
        }
        if (blend->evb > 16) {
            blend->evb = 16;
        }
        memcpy(blend->colors, out, sizeof(blend->colors));
    }
    LayerRun run = {regs, dc, bgmode, is_sub, out, window, &objects, 0, {{0}}};
    for (pri = 3; pri >= 0; pri--) {
        /* BG0 wins a priority tie among BGs. OBJs with that priority go over them. */
        for (bg = 3; bg >= 0; bg--) {
            u16 cnt = reg_u16(regs, 8 + bg * 2);
            if ((dc & (0x100u << bg)) == 0) {
                continue;
            }
            if ((cnt & 3u) != (u32)pri) {
                continue;
            }
            if (bg == 0 && !is_sub && (dc & REG_GX_DISPCNT_BG02D3D_MASK) && inkOnly) {
                flush_layers(&run);
                /* The 3D layer may cover anything drawn so far. */
                if (bg_blend->ink)
                    for (i = 0; i < 256u * 192u; i++)
                        if (bg_blend->ink[i]) bg_blend->ink[i] = PBW2_TEXT_INK;
                bg_blend->unknownUnder = true;
                bg_blend->track = true;
                if (layerAlpha) {
                    /* As the native handoff: front layers in the cover
                     * mask, and first-target pixels straight over the 3D
                     * level marked blended (the GPU pass blends them). */
                    static u8 s_inkCover[256 * 192], s_inkOverGeo[256 * 192];
                    memset(s_inkCover, 0, sizeof s_inkCover);
                    memset(s_inkOverGeo, 0, sizeof s_inkOverGeo);
                    bg_blend->cover = s_inkCover;
                    bg_blend->overGeo = s_inkOverGeo;
                } else {
                    memset(bg_blend->planes, 0, sizeof bg_blend->planes);
                }
                blend = bg_blend;
            } else if (bg == 0 && !is_sub && (dc & REG_GX_DISPCNT_BG02D3D_MASK)) {
                flush_layers(&run);
                bool extend = PbW2_G3PublishedWide() && ((dc >> 16) & 3) == 1 &&
                              (!bg0Brightness || nativeBright) && !bg0Alpha &&
                              PbW2_G3PublishedNative();
                /* Margin sampling is decoupled from the BG0 blend
                 * terms (battle-stereo-seams Problem 3, fix 2):
                 * those terms belong to the native handoff above,
                 * which substitutes the whole centre with a GPU
                 * frame the 2D effect machinery never touched - an
                 * effect mismatch there corrupts the entire
                 * picture, so its gates stay exactly as they were.
                 * The sides are the 3D layer's own pixels over the
                 * backdrop, sampled by composite_body, whose wide
                 * return still has the final say; vetoing them on
                 * every BG0-touching effect dropped the margins
                 * wholesale for the effect's duration and left the
                 * bare-centre variant (bars, pinched picture). */
                bool sidesExtend = PbW2_G3PublishedWide() && ((dc >> 16) & 3) == 1 &&
                                   PbW2_G3PublishedNative();
                if (extend) memcpy(underGeometry, out, sizeof underGeometry);
                if (extend && (layerAlpha || nativeBright))
                    memcpy(s_underPlanes, bg_blend->planes, sizeof s_underPlanes);
                /* Eye passes (s_mainEyeShift != 0) go through the
                 * stereo entry point, which substitutes the
                 * record/replay layer's right-eye geometry frame
                 * when one is current; the flat path (shift 0) is
                 * the original call, untouched. */
                s_haveSides = s_mainEyeShift
                    ? PbW2_G3RasterCompositeStereo(out, window, bg_blend->track ? bg_blend->planes : NULL,
                                                   layerAlpha ? bg_blend->colors : NULL, sidesExtend ? s_sides : NULL,
                                                   backdrop, extend ? &nativeFrame : NULL, bg_blend->ink,
                                                   s_mainEyeShift)
                    : PbW2_G3RasterComposite(out, window, bg_blend->track ? bg_blend->planes : NULL,
                                             layerAlpha ? bg_blend->colors : NULL, sidesExtend ? s_sides : NULL,
                                             backdrop, extend ? &nativeFrame : NULL, bg_blend->ink,
                                             s_mainEyeShift);
                if (nativeFrame) {
                    /* Subsequent layers sit in front of the 3D layer. */
                    bg_blend->track = true;
                    if (layerAlpha) {
                        /* Keep planes[] for the blend; mark the front
                         * layers in the cover mask instead. */
                        static u8 s_cover[256 * 192];
                        memset(s_cover, 0, sizeof s_cover);
                        bg_blend->cover = s_cover;
                        static u8 s_overGeo[256 * 192];
                        memset(s_overGeo, 0, sizeof s_overGeo);
                        bg_blend->overGeo = s_overGeo;
                    } else {
                        /* nativeBright: the DS-resolution planes (BG0
                         * where the 3D layer shows) come back after
                         * the front layers, for apply_layer_brightness. */
                        if (nativeBright) memcpy(s_bg0Planes, bg_blend->planes, sizeof s_bg0Planes);
                        memset(bg_blend->planes, 0, sizeof bg_blend->planes);
                    }
                    blend = bg_blend;
                }
            } else {
                add_layer(&run, bg, (unsigned)pri, blend);
            }
        }
        add_layer(&run, -1, (unsigned)pri, blend);
    }
    flush_layers(&run);
    if (nativeFrame) {
        bool unit = PbW2_G3NativeUnit();
        const u8 *nativeAlpha = PbW2_G3NativeAlpha();
        const u16 *nativeFine = PbW2_G3NativeFine();
        for (unsigned y = 0; y < PBW2_NATIVE_TOP_HEIGHT; ++y) {
            unsigned dsRow = NativeWide_Row(unit, y) * 256;
            unsigned left = unit ? (y < 24 || y >= 216 ? 200 : 72) : 40;
            u16 *row = s_nativeTop + y * PBW2_NATIVE_TOP_WIDTH;
            const u16 *geometry = nativeFrame + y * PBW2_NATIVE_TOP_WIDTH;
            /* The two margins share their DS edge pixel's window mask. */
            for (unsigned side = 0; side < 2; ++side) {
                unsigned start = side ? 400 - left : 0;
                bool visible = !window || (window[dsRow + (side ? 255 : 0)] & GX_WND_PLANEMASK_BG0);
                for (unsigned x = start; x < start + left; ++x) {
                    u16 pixel = geometry[x];
                    row[x] = visible && (pixel & 0x8000) ? PbW2_G3OverFine(pixel, nativeFine[y * PBW2_NATIVE_TOP_WIDTH + x], backdrop, nativeAlpha[y * PBW2_NATIVE_TOP_WIDTH + x]) : backdrop;
                }
            }
            for (unsigned x = left; x < 400 - left; ++x) {
                unsigned i = dsRow + NativeWide_Column(unit, x);
                u16 pixel = geometry[x];
                if (bg_blend->overGeo && bg_blend->overGeo[i]) {
                    /* A first-target BG straight over the 3D level:
                     * blend it over this native pixel's own layer
                     * beneath (the 3D layer if it shows here, else what
                     * was behind it), as the GPU pass does. */
                    u16 under = underGeometry[i];
                    unsigned belowPlane = s_underPlanes[i];
                    if ((pixel & 0x8000) && (!window || (window[i] & GX_WND_PLANEMASK_BG0))) {
                        under = PbW2_G3OverFine(pixel, nativeFine[y * PBW2_NATIVE_TOP_WIDTH + x], underGeometry[i],
                                                nativeAlpha[y * PBW2_NATIVE_TOP_WIDTH + x]);
                        belowPlane = GX_WND_PLANEMASK_BG0;
                    }
                    u16 front = bg_blend->colors[i];
                    if (bg_blend->second & belowPlane) {
                        unsigned r = blend_channel(front >> 11, under >> 11, bg_blend);
                        unsigned g = blend_channel((front >> 6) & 31, (under >> 6) & 31, bg_blend);
                        unsigned b = blend_channel(front & 31, under & 31, bg_blend);
                        row[x] = (u16)((r << 11) | (g << 6) | b);
                    } else {
                        row[x] = front;
                    }
                } else if (bg_blend->cover ? bg_blend->cover[i] : bg_blend->planes[i]) row[x] = out[i];
                else if ((pixel & 0x8000) && (!window || (window[i] & GX_WND_PLANEMASK_BG0)))
                    row[x] = PbW2_G3OverFine(pixel, nativeFine[y * PBW2_NATIVE_TOP_WIDTH + x], underGeometry[i],
                                             nativeAlpha[y * PBW2_NATIVE_TOP_WIDTH + x]);
                else row[x] = underGeometry[i];
            }
        }
        if (nativeBright) native_brightness(nativeFrame, window, bg_blend->planes, s_underPlanes, s_bg0Planes, bldcnt, factor);
        PbW2_G3ReleaseNative();
        s_haveNativeTop = true;
        apply_master_bright(s_nativeTop, PBW2_NATIVE_TOP_WIDTH * PBW2_NATIVE_TOP_HEIGHT, reg_u16(regs, 0x6cu));
    }
    if (bg_blend->ink) {
        for (unsigned i = 0; i < 256 * 192; ++i) {
            u32 info = ink[i];
            if (!(info & PBW2_TEXT_NATIVE)) continue;
            int x = PbW2_TextNativeCoordinate(i % 256, (info >> 16) & 31);
            int y = PbW2_TextNativeCoordinate(i / 256, (info >> 21) & 31);
            unsigned target = (unsigned)x < 320 && (unsigned)y < 240
                                  ? PbW2_TextSourceCoordinate(y) * 256 + PbW2_TextSourceCoordinate(x) : i;
            bool front = bg_blend->cover ? bg_blend->cover[i] : bg_blend->planes[i];
            bool targetFront = bg_blend->cover ? bg_blend->cover[target] : true;
            if (!bg_blend->nativeText || !front || (unsigned)x >= 320 || (unsigned)y >= 240 ||
                (bg_blend->blended && bg_blend->blended[target]) ||
                (!(info & PBW2_TEXT_CLEAR_UNDER) &&
                 (!targetFront || bg_blend->planes[i] != bg_blend->planes[target])))
                ink[i] = PBW2_TEXT_INK;
        }
    }
    if (layerBrightness) apply_layer_brightness(out, blend, bldcnt, factor);
    if (!is_sub && !inkOnly) capture_main(out, dc);
    if (!is_sub && s_haveSides) apply_master_bright(s_sides, 64 * 192, reg_u16(regs, 0x6cu));
    apply_master_bright(out, 256 * 192, reg_u16(regs, 0x6cu));
}

static bool sub_inputs(SubInputs *in, const u8 *regs, bool hasText) {
    memset(in, 0, sizeof(*in));
    memcpy(in->regs, regs, sizeof in->regs);
    const u8 *snapshot = (const u8 *)in->regs;
    u32 dc = in->regs[0];
    if ((dc & (REG_GX_DISPCNT_BGMODE_MASK | REG_GX_DISPCNT_MODE_MASK | REG_GX_DISPCNT_BG_MASK |
               REG_GX_DISPCNT_O_MASK | REG_GX_DISPCNT_BG02D3D_MASK | 0x80u)) !=
        (1u << REG_GX_DISPCNT_MODE_SHIFT)) return false;

    unsigned first = 0xffffffffu, end = 0;
    for (int bg = 0; bg < 4; ++bg) {
        if (!(dc & (0x100u << bg))) continue;
        u16 cnt = reg_u16(snapshot, 8 + bg * 2);
        unsigned map = bg_screen_addr(dc, cnt, 1, 0, bg);
        unsigned chars = bg_char_addr(dc, cnt, 1);
        unsigned mapEnd = map + 2048 * (1 + ((cnt >> 14) & 1)) * (1 + (cnt >> 15));
        unsigned charsEnd = chars + ((cnt & 0x80u) ? 65536 : 32768);
        if (chars < first) first = chars;
        if (map < first) first = map;
        if (charsEnd > end) end = charsEnd;
        if (mapEnd > end) end = mapEnd;
    }
    if (end) {
        in->bgAddress = first;
        in->bgBytes = end - first;
        if (in->bgBytes > SUB_BG_CACHE_BYTES) return false;
    }
    in->objAddress = (dc & 0x1000u) ? engine_obj_vram_mapped(1) : 0;
    in->hasText = hasText;
    in->textRevision = hasText ? PbW2_TextVramRevision() : 0;
    return true;
}

static bool same_sub_inputs(const SubInputs *in) {
    return !memcmp(in, &s_subCache.inputs, sizeof(*in)) &&
           !memcmp(s_subCache.palette, live_vram_ptr(HW_DB_BG_PLTT), sizeof s_subCache.palette) &&
           (!in->objAddress || (!memcmp(s_subCache.oam, live_vram_ptr(HW_DB_OAM), sizeof s_subCache.oam) &&
                                !memcmp(s_subCache.obj, live_vram_ptr(in->objAddress), sizeof s_subCache.obj))) &&
           (!in->bgBytes || !memcmp(s_subCache.bg, live_vram_ptr(in->bgAddress), in->bgBytes));
}

static void compose_sub(const u8 *regs, u16 *out, u32 *ink) {
    SubInputs in;
    if (s_subCache.cooldown) {
        --s_subCache.cooldown;
        compose_engine(regs, 1, out, ink);
        return;
    }
    if (!sub_inputs(&in, regs, ink != NULL)) {
        s_subCache.valid = false;
        compose_engine(regs, 1, out, ink);
        return;
    }
    if (s_subCache.valid && same_sub_inputs(&in) &&
        (!ink || in.textRevision == PbW2_TextVramRevision())) {
        s_subCache.misses = 0;
    } else {
        /* Give animated screens a few frames before trying to cache again. */
        if (++s_subCache.misses == 3) {
            s_subCache.misses = 0;
            s_subCache.cooldown = 6;
            s_subCache.valid = false;
            compose_engine(regs, 1, out, ink);
            return;
        }
        s_subCache.inputs = in;
        memcpy(s_subCache.palette, live_vram_ptr(HW_DB_BG_PLTT), sizeof s_subCache.palette);
        if (in.bgBytes) memcpy(s_subCache.bg, live_vram_ptr(in.bgAddress), in.bgBytes);
        if (in.objAddress) {
            memcpy(s_subCache.oam, live_vram_ptr(HW_DB_OAM), sizeof s_subCache.oam);
            memcpy(s_subCache.obj, live_vram_ptr(in.objAddress), sizeof s_subCache.obj);
        }
        if (ink) memset(s_subCache.ink, 0, sizeof s_subCache.ink);
        /* Compose from the captured bytes so the cache always describes its own output. */
        s_subCache.replay = true;
        compose_engine((const u8 *)in.regs, 1, s_subCache.pixels, ink ? s_subCache.ink : NULL);
        s_subCache.replay = false;
        s_subCache.valid = !ink || in.textRevision == PbW2_TextVramRevision();
    }
    memcpy(out, s_subCache.pixels, sizeof s_subCache.pixels);
    if (ink) memcpy(ink, s_subCache.ink, sizeof s_subCache.ink);
}

/* Main-engine frame reuse (Lane B P1, SoulSilver's content-validated
 * reuse applied to B2W2's existing sub-engine pattern): the host
 * re-presents unchanged frames roughly twice per game frame, and the
 * main engine — unlike the sub engine — recomposed from scratch every
 * time. When every input the composed picture depends on is
 * byte-identical to the inputs of the cached frame, the cached pixels
 * (+ink) are the composed picture, by construction.
 *
 * Envelope (deliberately the sub cache's proven one, tightened where
 * the main engine has extra inputs): graphics display mode only,
 * all-text BG mode, no extended palettes, no display capture, and the
 * wide/native side outputs declined (they are produced inside
 * compose_engine, so a hit must never skip them). The 3D layer is
 * keyed on the rasterizer's published-frame generation. The stereo
 * eye shift and the effective stereo_2d mode are part of the key
 * (the register snapshot itself carries the applied HOFS offsets).
 *
 * Store discipline differs from the sub cache in one respect: the sub
 * cache composes from a replay snapshot because vram_ptr() redirects
 * its reads; the main engine's reads are not all redirected, so here
 * the inputs are snapshotted, the frame is composed live, and the
 * result is cached only if a full re-compare proves the inputs did
 * not move during the compose. Reuse likewise re-verifies against
 * live memory first. A frame whose inputs move mid-compose is
 * presented exactly as the uncached path presents it — it is simply
 * not cached. */
enum { MAIN_BG_CACHE_BYTES = 0x40000 };
typedef struct {
    u32 regs[0x70 / sizeof(u32)];
    u32 bgAddress, bgBytes, objAddress, textRevision, hasText, generation, hasGeneration;
    s32 eyeShift;
    s32 stereo2d;
} MainInputs;

typedef struct {
    MainInputs inputs;
    u8 bg[MAIN_BG_CACHE_BYTES], obj[OBJ_VRAM_BYTES];
    u16 palette[512], oam[512], pixels[ENGINE_PIXELS];
    u32 ink[ENGINE_PIXELS];
    bool valid;
    unsigned cooldown, misses;
    unsigned serial; /* ink cache only: s_mainComposeSerial after its compose */
} ComposeCache;

static ComposeCache s_mainCache;

/* inkOnly: the inputs of the sharp-text ink pass, which treats the 3D
 * layer as unknown (no raster, no native top, no side outputs), so the
 * 3D layer is neither a reason to decline nor part of the key. */
static bool main_inputs(MainInputs *in, const u8 *regs, bool hasText, bool inkOnly) {
    memset(in, 0, sizeof(*in));
    memcpy(in->regs, regs, sizeof in->regs);
    const u8 *snapshot = (const u8 *)in->regs;
    u32 dc = in->regs[0];
    if (dc & 0x80u) return false; /* forced blank */
    if (dc & REG_GX_DISPCNT_MODE_MASK) return false; /* graphics display only */
    if (dc & REG_GX_DISPCNT_BGMODE_MASK) return false; /* all-text BG mode only */
    if (dc & 0xc0000000u) return false; /* BG/OBJ extended palettes */
    if (reg_GX_DISPCAPCNT & REG_GX_DISPCAPCNT_E_MASK) return false; /* capture active */
    bool bg0_3d = (dc & REG_GX_DISPCNT_BG02D3D_MASK) != 0;
    if (bg0_3d && !inkOnly) {
        /* The wide/native path replaces the composed picture with
         * the renderer's native frame; a cache hit must never skip
         * producing it, so decline exactly when compose_engine
         * would produce side outputs (its own preconditions, on
         * the snapshot regs). Since the sides gate was decoupled
         * from the BG0 blend terms, that is the wider of the two
         * gates: published wide + graphics display mode + a
         * published native frame, regardless of BLDCNT. (The
         * native handoff's gate only adds the blend terms on top
         * of these, so declining here covers it too.) */
        if (PbW2_G3PublishedWide() && ((dc >> 16) & 3) == 1 &&
            PbW2_G3PublishedNative()) return false;
        in->generation = PbW2_G3PublishedGeneration();
        in->hasGeneration = 1;
    }
    unsigned first = 0xffffffffu, end = 0;
    for (int bg = 0; bg < 4; ++bg) {
        if (!(dc & (0x100u << bg))) continue;
        if (bg == 0 && bg0_3d) continue;
        u16 cnt = reg_u16(snapshot, 8 + bg * 2);
        unsigned map = bg_screen_addr(dc, cnt, 0, 0, bg);
        unsigned chars = bg_char_addr(dc, cnt, 0);
        unsigned mapEnd = map + 2048 * (1 + ((cnt >> 14) & 1)) * (1 + (cnt >> 15));
        unsigned charsEnd = chars + ((cnt & 0x80u) ? 65536 : 32768);
        if (chars < first) first = chars;
        if (map < first) first = map;
        if (charsEnd > end) end = charsEnd;
        if (mapEnd > end) end = mapEnd;
    }
    if (end) {
        in->bgAddress = first;
        in->bgBytes = end - first;
        if (in->bgBytes > MAIN_BG_CACHE_BYTES) return false;
    }
    in->objAddress = (dc & 0x1000u) ? engine_obj_vram_mapped(0) : 0;
    in->hasText = hasText;
    in->textRevision = hasText ? PbW2_TextVramRevision() : 0;
    in->eyeShift = s_mainEyeShift;
    in->stereo2d = s_stereo2dEffective;
    return true;
}

static bool same_cache_inputs(const ComposeCache *cache, const MainInputs *in) {
    return !memcmp(in, &cache->inputs, sizeof(*in)) &&
           !memcmp(cache->palette, live_vram_ptr(HW_BG_PLTT), 512) &&
           !memcmp(cache->palette + 256, live_vram_ptr(HW_OBJ_PLTT), 512) &&
           (!in->objAddress || (!memcmp(cache->oam, live_vram_ptr(HW_OAM), sizeof cache->oam) &&
                                !memcmp(cache->obj, live_vram_ptr(in->objAddress), sizeof cache->obj))) &&
           (!in->bgBytes || !memcmp(cache->bg, live_vram_ptr(in->bgAddress), in->bgBytes));
}

/* The input snapshot a cached frame is validated against. */
static void snapshot_inputs(ComposeCache *cache, const MainInputs *in) {
    cache->inputs = *in;
    memcpy(cache->palette, live_vram_ptr(HW_BG_PLTT), 512);
    memcpy(cache->palette + 256, live_vram_ptr(HW_OBJ_PLTT), 512);
    if (in->objAddress) {
        memcpy(cache->oam, live_vram_ptr(HW_OAM), sizeof cache->oam);
        memcpy(cache->obj, live_vram_ptr(in->objAddress), sizeof cache->obj);
    }
    if (in->bgBytes) memcpy(cache->bg, live_vram_ptr(in->bgAddress), in->bgBytes);
}

static void compose_main(const u8 *regs, u16 *out, u32 *ink) {
    MainInputs in;
    if (s_mainCache.cooldown) {
        --s_mainCache.cooldown;
        compose_engine(regs, 0, out, ink);
        return;
    }
    if (!main_inputs(&in, regs, ink != NULL, false)) {
        s_mainCache.valid = false;
        compose_engine(regs, 0, out, ink);
        return;
    }
    if (s_mainCache.valid && same_cache_inputs(&s_mainCache, &in) &&
        (!in.hasGeneration || in.generation == PbW2_G3PublishedGeneration()) &&
        (!ink || in.textRevision == PbW2_TextVramRevision())) {
        s_mainCache.misses = 0;
        memcpy(out, s_mainCache.pixels, sizeof s_mainCache.pixels);
        if (ink) memcpy(ink, s_mainCache.ink, sizeof s_mainCache.ink);
        return;
    }
    /* Give animated screens a few frames before trying to cache again. */
    if (++s_mainCache.misses == 3) {
        s_mainCache.misses = 0;
        s_mainCache.cooldown = 6;
        s_mainCache.valid = false;
        compose_engine(regs, 0, out, ink);
        return;
    }
    snapshot_inputs(&s_mainCache, &in);
    compose_engine(regs, 0, out, ink);
    /* Cache only if a fresh input build still matches the snapshot
     * exactly — registers, spans, generation, text revision — i.e.
     * the inputs provably did not move while the frame composed. */
    MainInputs after;
    if (main_inputs(&after, regs, ink != NULL, false) && !memcmp(&after, &in, sizeof in) &&
        same_cache_inputs(&s_mainCache, &in)) {
        memcpy(s_mainCache.pixels, out, sizeof s_mainCache.pixels);
        if (ink) memcpy(s_mainCache.ink, ink, sizeof s_mainCache.ink);
        s_mainCache.valid = true;
    } else {
        s_mainCache.valid = false;
    }
}

/* Sharp-text ink pass reuse (setting text_reuse, SYSTEM tab, off by
 * default). While a text box or menu shows over a GPU-composed field
 * frame, every present ran the whole main-engine 2D compose again on
 * the CPU for the ink and the DS picture the sharp glyphs take their
 * colours from (2 to 6 ms a present in the Floccesy Pokemon Center,
 * build 117), on the core the 3D worker shares in GAME CORE 2. The
 * ink pass treats the 3D layer as unknown, so its output depends only
 * on the 2D inputs the main cache already validates: registers, BG
 * and OBJ VRAM, palettes, OAM and the text tile records. When all of
 * them are byte-identical to the cached pass's, the cached ink and
 * picture are the pass's output by construction. A hit also needs no
 * other main compose to have run since (s_mainComposeSerial), so the
 * blend mask and extend gate the pass leaves behind are still its
 * own. As the main cache: a frame whose inputs move mid-compose is not
 * cached, and an animated screen rests the cache for a few passes. */
static bool s_inkReuse;
static ComposeCache s_inkCache;
/* Why a pass was drawn and not reused, so a log can show what moves. */
enum {
    INK_MISS_COOLDOWN, /* resting after 3 misses in a row */
    INK_MISS_DECLINED, /* the screen's mode is one the cache never keeps */
    INK_MISS_EMPTY,    /* no cached pass: the first, or the last one moved while drawn */
    INK_MISS_SERIAL,   /* another main-engine compose ran since */
    INK_MISS_REGS,     /* display registers, VRAM spans, eye shift */
    INK_MISS_TEXT,     /* the text tile records changed */
    INK_MISS_PALETTE,
    INK_MISS_SPRITES,  /* OAM or OBJ VRAM */
    INK_MISS_BG,       /* BG character or map VRAM */
    INK_MISS_COUNT
};
static struct {
    unsigned passes, hits, drawn, moved;
    unsigned miss[INK_MISS_COUNT];
    u32 sameUploads;
} s_inkStats;

/* The first check of ink_pass_cached's hit test that fails. */
static int ink_miss_reason(const MainInputs *in) {
    if (!s_inkCache.valid) return INK_MISS_EMPTY;
    if (s_inkCache.serial != __atomic_load_n(&s_mainComposeSerial, __ATOMIC_RELAXED)) return INK_MISS_SERIAL;
    MainInputs key = *in;
    key.textRevision = s_inkCache.inputs.textRevision;
    if (memcmp(&key, &s_inkCache.inputs, sizeof key)) return INK_MISS_REGS;
    if (in->textRevision != s_inkCache.inputs.textRevision || in->textRevision != PbW2_TextVramRevision())
        return INK_MISS_TEXT;
    if (memcmp(s_inkCache.palette, live_vram_ptr(HW_BG_PLTT), 512) ||
        memcmp(s_inkCache.palette + 256, live_vram_ptr(HW_OBJ_PLTT), 512))
        return INK_MISS_PALETTE;
    if (in->objAddress && (memcmp(s_inkCache.oam, live_vram_ptr(HW_OAM), sizeof s_inkCache.oam) ||
                           memcmp(s_inkCache.obj, live_vram_ptr(in->objAddress), sizeof s_inkCache.obj)))
        return INK_MISS_SPRITES;
    return INK_MISS_BG;
}

void PbW2_ComposeSetInkReuse(bool on) {
    if (on != s_inkReuse) Log_Line("PRES", "sharp text reuse: %s (setting text_reuse, SYSTEM tab)", on ? "on" : "off");
    PbW2_TextSetKeepSameUploads(on);
    s_inkReuse = on;
    s_inkCache.valid = false;
    s_inkCache.cooldown = s_inkCache.misses = 0;
}

static void ink_compose(u16 *out, u32 *ink) {
    s_inkOnly = true;
    compose_engine(pbw2_io, 0, out, ink);
    s_inkOnly = false;
    ++s_inkStats.drawn;
}

static void ink_pass_cached(u16 *out, u32 *ink) {
    MainInputs in;
    if (s_inkCache.cooldown) {
        --s_inkCache.cooldown;
        ++s_inkStats.miss[INK_MISS_COOLDOWN];
        ink_compose(out, ink);
        return;
    }
    if (!main_inputs(&in, pbw2_io, true, true)) {
        s_inkCache.valid = false;
        ++s_inkStats.miss[INK_MISS_DECLINED];
        ink_compose(out, ink);
        return;
    }
    if (s_inkCache.valid && s_inkCache.serial == __atomic_load_n(&s_mainComposeSerial, __ATOMIC_RELAXED) &&
        same_cache_inputs(&s_inkCache, &in) && in.textRevision == PbW2_TextVramRevision()) {
        s_inkCache.misses = 0;
        memcpy(out, s_inkCache.pixels, sizeof s_inkCache.pixels);
        memcpy(ink, s_inkCache.ink, sizeof s_inkCache.ink);
        ++s_inkStats.hits;
        return;
    }
    ++s_inkStats.miss[ink_miss_reason(&in)];
    /* Give animated screens a few passes before trying to cache again. */
    if (++s_inkCache.misses == 3) {
        s_inkCache.misses = 0;
        s_inkCache.cooldown = 6;
        s_inkCache.valid = false;
        ink_compose(out, ink);
        return;
    }
    snapshot_inputs(&s_inkCache, &in);
    ink_compose(out, ink);
    MainInputs after;
    if (main_inputs(&after, pbw2_io, true, true) && !memcmp(&after, &in, sizeof in) &&
        same_cache_inputs(&s_inkCache, &in)) {
        memcpy(s_inkCache.pixels, out, sizeof s_inkCache.pixels);
        memcpy(s_inkCache.ink, ink, sizeof s_inkCache.ink);
        s_inkCache.serial = __atomic_load_n(&s_mainComposeSerial, __ATOMIC_RELAXED);
        s_inkCache.valid = true;
    } else {
        s_inkCache.valid = false;
        ++s_inkStats.moved;
    }
}

/* The ink pass over a GPU-composed top: topInk and the DS picture. */
static void ink_pass(u16 *out, u32 *ink) {
    if (s_inkReuse) ink_pass_cached(out, ink);
    else ink_compose(out, ink);
    if (++s_inkStats.passes == 240) {
        Log_Line("PRES",
                 "sharp text over the GPU top: %u passes, %u reused, %u drawn (setting text_reuse %s, SYSTEM tab)",
                 s_inkStats.passes, s_inkStats.hits, s_inkStats.drawn, s_inkReuse ? "on" : "off");
        if (s_inkReuse) {
            const unsigned *m = s_inkStats.miss;
            u32 same = PbW2_TextSameUploads();
            Log_Line("PRES",
                     "sharp text drawn because: resting %u, screen mode %u, nothing cached %u (%u moved while drawn), "
                     "other 2D compose %u, registers %u, text %u, palette %u, sprites %u, BG %u; "
                     "%u text tiles uploaded unchanged",
                     m[INK_MISS_COOLDOWN], m[INK_MISS_DECLINED], m[INK_MISS_EMPTY], s_inkStats.moved,
                     m[INK_MISS_SERIAL], m[INK_MISS_REGS], m[INK_MISS_TEXT], m[INK_MISS_PALETTE],
                     m[INK_MISS_SPRITES], m[INK_MISS_BG], same - s_inkStats.sameUploads);
            s_inkStats.sameUploads = same;
        }
        u32 sameUploads = s_inkStats.sameUploads;
        memset(&s_inkStats, 0, sizeof s_inkStats);
        s_inkStats.sameUploads = sameUploads;
    }
}

/* Frame compose phases (Build 19): PbW2_ComposeScreensWithText is
 * Begin -> Main -> Sub -> FinishWide, in exactly the order the
 * monolithic version ran. Present drives the phases itself so the
 * sub engine can compose on the compose worker while the main
 * engine composes here; the phases share one cached main_upper,
 * sampled in Begin, so every phase of a frame routes the engines
 * the same way even if the game flips the LCD swap mid-present.
 * Contract: Begin runs first, on the present thread; Main and Sub
 * may then run concurrently (their scratch is per-engine); FinishWide
 * runs after both, on the present thread. */
static volatile int s_frameMainUpper;

static bool s_rightPass;

static void compose_begin(u32 *topInk, u32 *bottomInk, bool rightPass) {
    s_rightPass = rightPass;
    if (!rightPass) {
        s_frameMainUpper = (*(const u16 *)(pbw2_io + 0x304) & 0x8000u) != 0;
        s_haveWideBottom = false;
    }
    s_haveSides = s_haveNativeTop = false;
    s_haveWideTop = false;
    PbW2_ComposeReleaseGcTop(); /* safety net: present releases after its blit */
    if (topInk) memset(topInk, 0, 256 * 192 * sizeof(*topInk));
    if (bottomInk) memset(bottomInk, 0, 256 * 192 * sizeof(*bottomInk));
    s_mode5_diag.compose_frames++;
}

void PbW2_ComposeBegin(u32 *topInk, u32 *bottomInk) {
    compose_begin(topInk, bottomInk, false);
}

void PbW2_ComposeTakeGcTop(void) {
    if (s_frameMainUpper && !s_gcTop) take_gc_top();
}

const u16 *PbW2_ComposeGcBottom(u16 *bright) {
#ifdef PBW2_GPU_GEOMETRY
    if (s_gcTop && s_frameMainUpper) return PbW2_GcBottom(s_gcTopSet, bright);
#else
    (void)bright;
#endif
    return NULL;
}

int PbW2_ComposeMainUpper(void) {
    return s_frameMainUpper;
}

void PbW2_ComposeMainScreen(u16 *top_rgb565, u16 *bottom_rgb565, u32 *topInk, u32 *bottomInk) {
    int main_upper = s_frameMainUpper;
    u16 *main_fb = main_upper ? top_rgb565 : bottom_rgb565;

    if (main_fb) {
        /* The eye shift applies only when the main engine lands on
         * the top screen; a swapped or capture-only compose is flat. */
        s_mainEyeShift = (s_eyeShiftSetting && main_upper && top_rgb565) ? s_eyeShiftSetting : 0;
        /* The top LCD only (the bottom LCD composes on the CPU): a flat
         * native top, or both eyes of a stereo pair (take_gc_top). */
        if (!s_rightPass && main_upper && top_rgb565 && (s_gcTop || take_gc_top())) {
            s_mainEyeShift = 0;
            /* Sharp text over a GPU-composed top: the ink pass fills
             * topInk and the DS picture (top_rgb565, glyph colours) for
             * the present's native stamp. */
            if (topInk && s_gcTopText) ink_pass(top_rgb565, topInk);
            return;
        }
        const u8 *regs = pbw2_io + 0;
        /* Stereo 2D depth: right eye only, and only alongside the
         * parallax transform — the gate keys off the PUBLISHED
         * frame's scene class, and field frames are excluded (the
         * field's flat layers ride the 3D layer's depth). The
         * offsets are applied as HOFS -= d in a COPY of the engine
         * registers (SoulSilver's construction): the live registers
         * and the left eye never see them, and the main cache keys
         * on the copy, so the two eyes can never share a cached
         * frame. Per priority: 3 -> (sd+1)/2, 2 -> (sd+2)/4,
         * <= 1 -> 0. BG0 is never offset (it carries the 3D layer
         * or the scene's base plane). */
        s_stereo2dEffective = 0;
        s_stereo2dSplitE = 0;
        u8 regsCopy[0x70];
        if (s_mainEyeShift > 0 && s_stereo2dMode > 0 && PbW2_G3RasterParallaxEnabled() &&
            PbW2_G3PublishedScene() != PBW2_G3_SCENE_FIELD) {
            int sd = s_mainEyeShift;
            memcpy(regsCopy, regs, sizeof regsCopy);
            u32 dc = reg_u32(regsCopy, 0);
            for (int bg = 1; bg < 4; ++bg) {
                if (!(dc & (0x100u << bg))) continue;
                unsigned prio = reg_u16(regsCopy, 8 + bg * 2) & 3u;
                int d = prio == 3 ? (sd + 1) / 2 : prio == 2 ? (sd + 2) / 4 : 0;
                if (!d) continue;
                u16 *hofs = (u16 *)(void *)(regsCopy + 0x10 + bg * 4);
                *hofs = (u16)((*hofs - d) & 0x1ff);
            }
            if (s_stereo2dMode == 2 && PbW2_G3PublishedScene() == PBW2_G3_SCENE_BATTLE)
                s_stereo2dSplitE = (sd + 1) / 3;
            s_stereo2dEffective = s_stereo2dMode;
            regs = regsCopy;
        }
        compose_main(regs, main_fb, main_upper ? topInk : bottomInk);
        s_stereo2dSplitE = 0;
        s_stereo2dEffective = 0;
        s_mainEyeShift = 0;
    } else if (reg_GX_DISPCAPCNT & REG_GX_DISPCAPCNT_E_MASK) {
        /* A hidden main LCD still drives the DS capture unit. */
        static u16 captureMain[256 * 192];
        compose_engine(pbw2_io + 0, 0, captureMain, NULL);
    }
}

void PbW2_ComposeSubScreen(u16 *top_rgb565, u16 *bottom_rgb565, u32 *topInk, u32 *bottomInk) {
    int main_upper = s_frameMainUpper;
    u16 *sub_fb = main_upper ? bottom_rgb565 : top_rgb565;

    if (sub_fb) {
        if (main_upper) compose_sub(pbw2_io + 0x1000, sub_fb, bottomInk);
        else compose_engine(pbw2_io + 0x1000, 1, sub_fb, topInk);
    }
}

/* Weak so test-g3 (no celebrate.c) still links. The game build
 * provides Celeb_DrawRgb565. Particles go on the 256x192 DS picture
 * before wide layouts, so both eyes and the wide centre keep them. */
void Celeb_DrawRgb565(u16 *img, int width, int height, int eye) __attribute__((weak));

void PbW2_ComposeFinishWide(u16 *top_rgb565, u16 *bottom_rgb565) {
    int main_upper = s_frameMainUpper;
    if (top_rgb565 && Celeb_DrawRgb565)
        Celeb_DrawRgb565(top_rgb565, 256, 192, s_eyeShiftSetting);
    apply_wide_layouts(main_upper, main_upper ? top_rgb565 : bottom_rgb565,
                       main_upper ? bottom_rgb565 : top_rgb565);
}

void PbW2_ComposeScreensWithText(u16 *top_rgb565, u16 *bottom_rgb565, u32 *topInk, u32 *bottomInk) {
    PbW2_ComposeBegin(topInk, bottomInk);
    PbW2_ComposeMainScreen(top_rgb565, bottom_rgb565, topInk, bottomInk);
    PbW2_ComposeSubScreen(top_rgb565, bottom_rgb565, topInk, bottomInk);
    PbW2_ComposeFinishWide(top_rgb565, bottom_rgb565);
}

/* The game can change LCD routing during a stereo present. The second
 * eye must use the same engine as the first and leave the bottom
 * layout available for touch. Never take a newer GPU pair mid-frame. */
void PbW2_ComposeRightEye(u16 *top, u32 *ink) {
    compose_begin(ink, NULL, true);
    PbW2_ComposeMainScreen(top, NULL, ink, NULL);
    PbW2_ComposeSubScreen(top, NULL, ink, NULL);
    PbW2_ComposeFinishWide(top, NULL);
    s_rightPass = false;
}

int PbW2_ComposeScreens(u16 *top_rgb565, u16 *bottom_rgb565) {
    PbW2_ComposeScreensWithText(top_rgb565, bottom_rgb565, NULL, NULL);
    return top_rgb565 != NULL || bottom_rgb565 != NULL;
}

int PbW2_GameDisplayReady(void) {
    u32 dc = *(const u32 *)(pbw2_io + 0);
    u32 sub = *(const u32 *)(pbw2_io + 0x1000);
    u32 layers = (dc | sub) & (0x00000f00u | 0x00001000u);
    u32 main_on = (dc & REG_GX_DISPCNT_MODE_MASK) != 0;
    u32 sub_on = (sub & REG_GX_DISPCNT_MODE_MASK) != 0;

    if (PbW2_VramLoadBytes() < 64u) {
        return 0;
    }
    if (!main_on && !sub_on) {
        return 0;
    }
    if (layers == 0) {
        return 0;
    }
    return 1;
}

void PbW2_GxDisplayTrace(void) {
    static u32 s_frames;
    static int s_last_ready = -1;
    int ready = PbW2_GameDisplayReady();

    s_frames++;
    if ((s_frames % 60u) != 0u && ready == s_last_ready) {
        return;
    }
    {
        u32 dc = *(const u32 *)(pbw2_io + 0);
        u32 sub = *(const u32 *)(pbw2_io + 0x1000);
        u32 vramcnt = *(const u32 *)(pbw2_io + 0x240);
        u32 pwr = *(const u32 *)(pbw2_io + 0x304);
        Log_Line("GX",
                 "disp trace vram=%u dc=0x%08x sub=0x%08x bg0-3cnt=0x%04x%04x mbright=0x%04x vramcnt=0x%08x pow=0x%04x ready=%d",
                 (unsigned)PbW2_VramLoadBytes(), (unsigned)dc, (unsigned)sub,
                 (unsigned)*(const u16 *)(pbw2_io + 0x08), (unsigned)*(const u16 *)(pbw2_io + 0x0e),
                 (unsigned)reg_u16(pbw2_io, 0x6cu), (unsigned)vramcnt, (unsigned)(pwr & 0xffffu),
                 ready);
    }
    s_last_ready = ready;
}

#endif
