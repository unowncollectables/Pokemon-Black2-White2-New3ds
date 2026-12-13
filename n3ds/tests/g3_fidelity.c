/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "btl_prof.h"
#include "ds2d_compose.h"
#include "scene.h"
#include "wide_layout.h"
#include "g3_fast.h"
#include "gc_atlas.h"
#include "gpu_compose.h"
#include "g3_intercept.h"
#include "g3_pica.h"
#include "g3_raster.h"
#include "game_text.h"
#include "nitro/gx.h"
#include "vram_dma.h"
#include "vram_host.h"
#include <citro3d.h>
#include <stdio.h>
#include <string.h>

u8 pbw2_io[0x110000] ATTRIBUTE_ALIGN(32);
static u16 pixels[256 * 192];
void Log_Line(const char *tag, const char *fmt, ...) {
    (void)tag;
    (void)fmt;
}

void Log_Error(const char *tag, const char *fmt, ...) {
    (void)tag;
    (void)fmt;
}

void HangWatch_GameWait(const char *site) {
    (void)site;
}

/* Host hooks the renderer reaches in the game build; the test runs
 * single-threaded with no park requests and no log file. */
void Log_Flush(void) {}
bool Log_Verbose(void) { return false; }
int Pbw2_HostGameParkCount(void) { return 0; }
int Pbw2_HostGameParkRequested(void) { return 0; }
void Pbw2_HostParkPoint(void) {}
/* workers.c reads core_layout; the suite keeps the default (CLASSIC). */
int PbW2_ConfigGetInt(const char *key, int fallback) {
    (void)key;
    return fallback;
}

static void cmd(u32 op, u32 param) {
    PbW2_G3Command(op, &param);
}
static void vertex(s16 x, s16 y, s16 z) {
    const u32 p[] = { (u16)x | ((u32)(u16)y << 16), (u16)z };
    PbW2_G3Command(0x23, p);
}
static void triangle_vertices(s16 depth) {
    vertex(-4096, -2048, depth);
    vertex(2048, -2048, depth);
    vertex(0, 2048, depth);
    cmd(G3OP_END, 0);
}

static void triangle(u16 color, s16 depth) {
    cmd(G3OP_COLOR, color);
    cmd(G3OP_BEGIN, GX_BEGIN_TRIANGLES);
    triangle_vertices(depth);
}

static void lit_triangle(u32 normal) {
    cmd(G3OP_BEGIN, GX_BEGIN_TRIANGLES);
    cmd(G3OP_NORMAL, normal);
    triangle_vertices(0);
}

static const char *checks(void) {
    memset(pbw2_io, 0, sizeof pbw2_io);
    memset(pixels, 0, sizeof pixels);
    unsigned center = 96 * 256 + 128;
    PbW2_VramHostInit();
    PbW2_G3InterceptInit();
    const u32 box[] = { 0xFC00FC00u, 0x0800FC00u, 0x08000800u };
    const u32 outside[] = { 0xFC002000u, 0x0800FC00u, 0x08000800u };
    const u32 intersects[] = { 0xFC000C00u, 0x0800FC00u, 0x08000800u };
    PbW2_G3Command(G3OP_BOX_TEST, box);
    if (!(reg_G3X_GXSTAT & REG_G3X_GXSTAT_TR_MASK))
        return "visible box";
    PbW2_G3Command(G3OP_BOX_TEST, outside);
    if (reg_G3X_GXSTAT & REG_G3X_GXSTAT_TR_MASK)
        return "culled box";
    G3_MtxMode(GX_MTXMODE_POSITION);
    G3_Translate(FX32_ONE, 0, 0);
    PbW2_G3Command(G3OP_BOX_TEST, intersects);
    if (reg_G3X_GXSTAT & REG_G3X_GXSTAT_TR_MASK)
        return "translated box";
    G3_Identity();
    PbW2_G3Command(G3OP_BOX_TEST, intersects);
    if (!(reg_G3X_GXSTAT & REG_G3X_GXSTAT_TR_MASK))
        return "restored matrix";
    reg_G3X_CLEAR_DEPTH = 0x7fff;
    triangle(0x03e0, -2048);
    triangle(0x001f, 0);
    cmd(0x50, 0);
    PbW2_G3Compose(1, pixels);
    if (pixels[center] != 0x07c0 || pixels[0])
        return "clipping or depth";
    reg_GX_VRAMCNT_A = GX_VRAMCNT(3, 0);
    reg_GX_VRAMCNT_E = GX_VRAMCNT(3, 0);
    memset(PbW2_VramMap((void *)HW_LCDC_VRAM_A), 0x11, 32);
    u16 *palette = PbW2_VramMap((void *)HW_LCDC_VRAM_E);
    palette[1] = 0x7c00;
    cmd(G3OP_TEXIMAGE_PARAM, GX_TEXFMT_PLTT16 << 26);
    cmd(0x2b, 0);
    triangle(0x7fff, 0);
    cmd(0x50, 0);
    reg_GX_VRAMCNT_D = GX_VRAMCNT_LCDC;
    reg_GX_DISPCNT = (GX_DISPMODE_VRAM_D << REG_GX_DISPCNT_MODE_SHIFT) | 0x0108;
    PBW2_VU16(0x04000304) = 0x8000;
    reg_GX_DISPCAPCNT = (1u << 31) | (3u << 20) | (3u << 16);
    PbW2_ComposeScreens(pixels, NULL);
    if (pixels[center] != 0x001f || (reg_GX_DISPCAPCNT & (1u << 31)))
        return "composed capture";
    u16 *bankD = PbW2_VramMap((void *)HW_LCDC_VRAM_D);
    if (bankD[center] != 0xfc00)
        return "VRAM capture color";
    const u32 capture = (1u << 31) | (1u << 24) | (3u << 20) | (3u << 16);
    reg_GX_DISPCAPCNT = capture;
    PbW2_ComposeScreens(pixels, NULL);
    if (bankD[0] != 0 || bankD[center] != 0xfc00)
        return "3D capture validity";
    bankD[0] = 0x83e0;
    bankD[center] = 0x001f;
    reg_GX_DISPCAPCNT = capture | (2u << 29) | (16u << 8) | 16u;
    PbW2_ComposeScreens(pixels, NULL);
    if (bankD[0] != 0x83e0 || bankD[center] != 0xfc00)
        return "capture blend validity";

    u8 *tiles = PbW2_VramMap((void *)HW_LCDC_VRAM_A);
    palette[1] = 0x001f;
    memset(tiles, (31 << 3) | 1, 64);
    tiles[7] = (15 << 3) | 1;
    PbW2_VramNoteLcdcWrite(HW_LCDC_VRAM_A, 64);
    PbW2_VramNoteLcdcWrite(HW_LCDC_VRAM_E, 4);
    cmd(G3OP_TEXIMAGE_PARAM, GX_TEXFMT_A5I3 << 26);
    triangle(0x7fff, -2048);
    cmd(G3OP_TEXIMAGE_PARAM, 0);
    triangle(0x03e0, 0);
    cmd(0x50, 0);
    memset(pixels, 0, sizeof pixels);
    PbW2_G3Compose(1, pixels);
    if (pixels[center] != 0xf800)
        return "opaque texel depth";

    memset(tiles, (15 << 3) | 1, 64);
    tiles[7] = (31 << 3) | 1;
    PbW2_VramNoteLcdcWrite(HW_LCDC_VRAM_A, 64);
    cmd(G3OP_TEXIMAGE_PARAM, GX_TEXFMT_A5I3 << 26);
    triangle(0x7fff, -2048);
    cmd(G3OP_TEXIMAGE_PARAM, 0);
    triangle(0x03e0, 0);
    cmd(0x50, 0);
    memset(pixels, 0, sizeof pixels);
    PbW2_G3Compose(1, pixels);
    if (pixels[center] != 0x07c0)
        return "fractional texel depth";

    memset(tiles, 0x11, 32);
    PbW2_VramNoteLcdcWrite(HW_LCDC_VRAM_A, 32);
    cmd(G3OP_TEXIMAGE_PARAM, GX_TEXFMT_PLTT16 << 26);
    triangle(0x7fff, -2048);
    const u16 newPalette[] = { 0, 0x03e0 };
    if (!PbW2_TryDmaCopy32(newPalette, palette, sizeof newPalette))
        return "LCDC DMA";
    triangle(0x7fff, 0);
    cmd(0x50, 0);
    memset(pixels, 0, sizeof pixels);
    PbW2_G3Compose(1, pixels);
    if (pixels[center] != 0xf800)
        return "palette rewrite during submission";

    /* Sample past the right edge of an asymmetric texture with mirror on. */
    memset(tiles, 0x11, 32);
    tiles[3] = 0x21;
    palette[2] = 0x7c00;
    PbW2_VramNoteLcdcWrite(HW_LCDC_VRAM_A, 32);
    PbW2_VramNoteLcdcWrite(HW_LCDC_VRAM_E, 6);
    const u32 pltt16 = GX_TEXFMT_PLTT16 << 26;
    cmd(0x22, 8 * 16 + 8);
    cmd(G3OP_TEXIMAGE_PARAM, pltt16 | (1u << 16) | (1u << 18));
    triangle(0x7fff, 0);
    cmd(0x50, 0);
    memset(pixels, 0, sizeof pixels);
    PbW2_G3Compose(1, pixels);
    if (pixels[center] != 0x001f)
        return "S mirror";

    cmd(G3OP_TEXIMAGE_PARAM, pltt16 | (1u << 16));
    triangle(0x7fff, 0);
    cmd(0x50, 0);
    memset(pixels, 0, sizeof pixels);
    PbW2_G3Compose(1, pixels);
    if (pixels[center] != 0x07c0)
        return "S repeat";

    /* Check both axes and a negative coordinate against the same VRAM data. */
    tiles[28] = 0x12;
    PbW2_VramNoteLcdcWrite(HW_LCDC_VRAM_A, 32);
    cmd(0x22, (136u << 16) | 8u);
    cmd(G3OP_TEXIMAGE_PARAM, pltt16 | (1u << 17) | (1u << 19));
    triangle(0x7fff, 0);
    cmd(0x50, 0);
    PbW2_G3Compose(1, pixels);
    if (pixels[center] != 0x001f)
        return "T mirror";

    cmd(0x22, 0xfff8);
    cmd(G3OP_TEXIMAGE_PARAM, pltt16 | (1u << 16));
    triangle(0x7fff, 0);
    cmd(0x50, 0);
    PbW2_G3Compose(1, pixels);
    if (pixels[center] != 0x001f)
        return "negative S repeat";

    cmd(G3OP_TEXIMAGE_PARAM, pltt16 | (1u << 16) | (1u << 18));
    triangle(0x7fff, 0);
    cmd(0x50, 0);
    PbW2_G3Compose(1, pixels);
    if (pixels[center] != 0x07c0)
        return "negative S mirror";

    /* Only S=1, T=1 samples blue. Change the texture matrix between
     * issuing TEXCOORD or NORMAL and drawing the triangle. */
    memset(tiles, 0x11, 32);
    tiles[4] = 0x21;
    palette[1] = 0x03e0;
    palette[2] = 0x7c00;
    PbW2_VramNoteLcdcWrite(HW_LCDC_VRAM_A, 32);
    PbW2_VramNoteLcdcWrite(HW_LCDC_VRAM_E, 6);
    G3_MtxMode(GX_MTXMODE_TEXTURE);
    G3_Identity();
    G3_Translate(16 * FX32_ONE, 16 * FX32_ONE, 0);
    cmd(G3OP_TEXIMAGE_PARAM, pltt16 | ((u32)GX_TEXGEN_TEXCOORD << 30));
    cmd(G3OP_TEXCOORD, 0);
    G3_Identity();
    triangle(0x7fff, 0);
    cmd(0x50, 0);
    PbW2_G3Compose(1, pixels);
    if (pixels[center] != 0x001f)
        return "TEXCOORD latches texture matrix";

    u32 matrix[16] = {0};
    matrix[0] = matrix[1] = (u32)(-32 * FX32_ONE);
    PbW2_G3Command(G3OP_MTX_LOAD_4x4, matrix);
    cmd(G3OP_TEXIMAGE_PARAM, pltt16 | ((u32)GX_TEXGEN_NORMAL << 30));
    cmd(G3OP_TEXCOORD, 0);
    cmd(G3OP_NORMAL, 0x300); /* x = -0.5 */
    G3_Identity();
    triangle(0x7fff, 0);
    cmd(0x50, 0);
    PbW2_G3Compose(1, pixels);
    if (pixels[center] != 0x001f)
        return "NORMAL latches generated coordinates";

    cmd(G3OP_TEXIMAGE_PARAM, pltt16 | ((u32)GX_TEXGEN_VERTEX << 30));
    cmd(G3OP_TEXCOORD, 0);
    matrix[0] = matrix[1] = 0;
    matrix[8] = matrix[9] = (u32)(-32 * FX32_ONE);
    PbW2_G3Command(G3OP_MTX_LOAD_4x4, matrix);
    triangle(0x7fff, -2048);
    cmd(0x50, 0);
    PbW2_G3Compose(1, pixels);
    if (pixels[center] != 0x001f)
        return "vertex generates texture coordinates at submission";
    G3_Identity();
    G3_MtxMode(GX_MTXMODE_POSITION);

    /* Change a 4x4 block descriptor while reusing its texel indices. */
    reg_GX_VRAMCNT_B = GX_VRAMCNT(3, 1);
    u16 *descriptors = PbW2_VramMap((void *)HW_LCDC_VRAM_B);
    memset(tiles, 0xe4, 16);
    palette[3] = 0x7c00;
    descriptors[0] = 0;
    PbW2_VramNoteLcdcWrite(HW_LCDC_VRAM_A, 16);
    PbW2_VramNoteLcdcWrite(HW_LCDC_VRAM_B, 2);
    PbW2_VramNoteLcdcWrite(HW_LCDC_VRAM_E, 8);
    cmd(0x22, 56);
    cmd(G3OP_TEXIMAGE_PARAM, GX_TEXFMT_COMP4x4 << 26);
    triangle(0x7fff, -2048);
    cmd(G3OP_TEXIMAGE_PARAM, 0);
    triangle(0x03e0, 0);
    cmd(0x50, 0);
    PbW2_G3Compose(1, pixels);
    if (pixels[center] != 0x07c0)
        return "4x4 transparent descriptor";

    descriptors[0] = 2u << 14;
    PbW2_VramNoteLcdcWrite(HW_LCDC_VRAM_B, 2);
    cmd(G3OP_TEXIMAGE_PARAM, GX_TEXFMT_COMP4x4 << 26);
    triangle(0x7fff, -2048);
    cmd(G3OP_TEXIMAGE_PARAM, 0);
    triangle(0x03e0, 0);
    cmd(0x50, 0);
    PbW2_G3Compose(1, pixels);
    if (pixels[center] != 0x001f)
        return "4x4 opaque descriptor";

    /* Move the palette to a different VRAM page, then edit just its color. */
    for (unsigned i = 0; i < 4; ++i) descriptors[i] = (2u << 14) | 64;
    PbW2_VramNoteLcdcWrite(HW_LCDC_VRAM_B, 8);
    cmd(G3OP_TEXIMAGE_PARAM, GX_TEXFMT_COMP4x4 << 26);
    for (unsigned i = 0; i < 2; ++i) {
        palette[128 + 3] = i ? GX_RGB(0, 31, 0) : GX_RGB(31, 0, 0);
        PbW2_VramNoteLcdcWrite(HW_LCDC_VRAM_E + 262, 2);
        triangle(0x7fff, 0);
        cmd(0x50, 0);
        PbW2_G3RasterCapture(pixels);
        if (pixels[center] != (0x8000 | palette[128 + 3]))
            return "4x4 palette writes after a descriptor moves the palette span";
    }

    const u32 opaque = (31u << 16) | (3u << 6);
    const u32 decal = opaque | (GX_POLYGONMODE_DECAL << 4);
    cmd(0x22, 0);
    cmd(G3OP_TEXIMAGE_PARAM, GX_TEXFMT_A5I3 << 26);
    palette[1] = 0x7c00;
    memset(tiles, 1, 64);
    PbW2_VramNoteLcdcWrite(HW_LCDC_VRAM_E, 4);
    PbW2_VramNoteLcdcWrite(HW_LCDC_VRAM_A, 64);
    cmd(G3OP_POLYGON_ATTR, decal);
    triangle(0x001f, -2048);
    cmd(G3OP_POLYGON_ATTR, opaque);
    cmd(G3OP_TEXIMAGE_PARAM, 0);
    triangle(0x03e0, 0);
    cmd(0x50, 0);
    PbW2_G3Compose(1, pixels);
    if (pixels[center] != 0xf800)
        return "decal zero texel alpha";

    memset(tiles, (31 << 3) | 1, 64);
    PbW2_VramNoteLcdcWrite(HW_LCDC_VRAM_A, 64);
    cmd(G3OP_TEXIMAGE_PARAM, GX_TEXFMT_A5I3 << 26);
    triangle(0x001f, 0);
    cmd(G3OP_POLYGON_ATTR, decal);
    triangle(0x001f, -2048);
    cmd(0x50, 0);
    PbW2_G3Compose(1, pixels);
    if (pixels[center] != 0x001f)
        return "decal full texel alpha";

    memset(tiles, (15 << 3) | 1, 64);
    PbW2_VramNoteLcdcWrite(HW_LCDC_VRAM_A, 64);
    triangle(0x001f, 0);
    cmd(0x50, 0);
    PbW2_G3Compose(1, pixels);
    if (pixels[center] != ((15u << 11) | 14u))
        return "decal fractional texel alpha";

    const u32 translucent = (15u << 16) | (3u << 6);
    reg_G3X_CLEAR_COLOR = 31u << 16;
    cmd(G3OP_TEXIMAGE_PARAM, 0);
    cmd(G3OP_POLYGON_ATTR, translucent);
    triangle(0x001f, 0);
    triangle(0x03e0, -2048);
    cmd(0x50, 0);
    PbW2_G3Compose(1, pixels);
    if (pixels[center] != (15u << 11))
        return "translucent polygons with the same ID";

    triangle(0x001f, 0);
    cmd(G3OP_POLYGON_ATTR, translucent | (63u << 24));
    triangle(0x03e0, -2048);
    cmd(0x50, 0);
    PbW2_G3Compose(1, pixels);
    if ((pixels[center] & 0x07ff) != (15u << 6) || !(pixels[center] & 0xf800))
        return "translucent polygons with different IDs";

    cmd(G3OP_POLYGON_ATTR, translucent);
    triangle(0x001f, 0);
    cmd(G3OP_POLYGON_ATTR, opaque);
    triangle(0x7c00, -1024);
    cmd(G3OP_POLYGON_ATTR, translucent);
    triangle(0x001f, -2048);
    cmd(0x50, 0);
    PbW2_G3Compose(1, pixels);
    if ((pixels[center] & 0xffe0) != (15u << 11) || !(pixels[center] & 31))
        return "opaque pixel resets translucent ID";

    memset(tiles, 1, 64);
    tiles[1] = (15 << 3) | 1;
    tiles[2] = (31 << 3) | 1;
    PbW2_VramNoteLcdcWrite(HW_LCDC_VRAM_A, 64);
    cmd(G3OP_TEXIMAGE_PARAM, GX_TEXFMT_A5I3 << 26);
    cmd(G3OP_POLYGON_ATTR, opaque);
    triangle(0x7fff, 0);
    cmd(G3OP_TEXIMAGE_PARAM, 0);
    cmd(G3OP_POLYGON_ATTR, translucent);
    triangle(0x001f, -2048);
    cmd(0x50, 0);
    PbW2_G3Compose(1, pixels);
    if (pixels[center] != (15u << 11))
        return "zero-alpha texel leaves translucent ID alone";

    cmd(G3OP_TEXCOORD, 16);
    cmd(G3OP_TEXIMAGE_PARAM, GX_TEXFMT_A5I3 << 26);
    cmd(G3OP_POLYGON_ATTR, opaque | (1u << 11));
    triangle(0x7fff, -2048);
    cmd(G3OP_TEXIMAGE_PARAM, 0);
    cmd(G3OP_POLYGON_ATTR, opaque);
    triangle(0x03e0, 0);
    cmd(0x50, 0);
    PbW2_G3Compose(1, pixels);
    if (pixels[center] != 15)
        return "fractional texel writes depth when requested";

    G3X_AlphaTest(TRUE, 15);
    cmd(G3OP_TEXIMAGE_PARAM, GX_TEXFMT_A5I3 << 26);
    triangle(0x7fff, -2048);
    cmd(G3OP_TEXIMAGE_PARAM, 0);
    triangle(0x03e0, 0);
    cmd(0x50, 0);
    PbW2_G3Compose(1, pixels);
    if (pixels[center] != 0x07c0)
        return "alpha test rejects equality";

    tiles[1] = (16 << 3) | 1;
    PbW2_VramNoteLcdcWrite(HW_LCDC_VRAM_A, 64);
    cmd(G3OP_TEXIMAGE_PARAM, GX_TEXFMT_A5I3 << 26);
    triangle(0x7fff, 0);
    cmd(0x50, 0);
    PbW2_G3Compose(1, pixels);
    if (pixels[center] != 16)
        return "alpha test accepts the next alpha value";

    G3X_AlphaTest(FALSE, 0);
    tiles[1] = (15 << 3) | 1;
    PbW2_VramNoteLcdcWrite(HW_LCDC_VRAM_A, 64);
    triangle(0x7fff, 0);
    cmd(0x50, 0);
    PbW2_G3Compose(1, pixels);
    if (pixels[center] != 15)
        return "disabled alpha test ignores reference";

    G3X_AlphaTest(TRUE, 0);
    tiles[1] = (2 << 3) | 1;
    PbW2_VramNoteLcdcWrite(HW_LCDC_VRAM_A, 64);
    cmd(G3OP_POLYGON_ATTR, (8u << 16) | (3u << 6) | (1u << 11));
    triangle(0x7fff, -2048);
    cmd(G3OP_TEXIMAGE_PARAM, 0);
    cmd(G3OP_POLYGON_ATTR, opaque);
    triangle(0x03e0, 0);
    cmd(0x50, 0);
    PbW2_G3Compose(1, pixels);
    if (pixels[center] != 0x07c0)
        return "alpha test uses the GX modulation result";

    G3X_AlphaTest(TRUE, 31);
    triangle(0x7fff, 0);
    cmd(0x50, 0);
    PbW2_G3Compose(1, pixels);
    if (pixels[center] != 0)
        return "maximum alpha reference rejects even opaque polygons";
    G3X_AlphaTest(FALSE, 0);

    cmd(G3OP_POLYGON_ATTR, opaque | 1);
    cmd(G3OP_DIF_AMB, 31u | ((10u << 5) << 16));
    cmd(G3OP_LIGHT_COLOR, 0x7fff);
    cmd(G3OP_LIGHT_VECTOR, 0x200); /* light points along -X */
    lit_triangle(0x1ff);
    cmd(0x50, 0);
    PbW2_G3Compose(1, pixels);
    if (pixels[center] != ((29u << 11) | (9u << 6)))
        return "diffuse and ambient light";

    lit_triangle(0x200);
    cmd(0x50, 0);
    PbW2_G3Compose(1, pixels);
    if (pixels[center] != (9u << 6))
        return "normal facing away from the light";

    /* Change the vector matrix after loading the light, then restore
     * only the position matrix so the triangle stays in the same place. */
    const u32 reflectedNormal[16] = {
        (u32)-FX32_ONE, 0, 0, 0,
        0, FX32_ONE, 0, 0,
        0, 0, FX32_ONE, 0,
        0, 0, 0, FX32_ONE,
    };
    G3_MtxMode(GX_MTXMODE_POSITION_VECTOR);
    PbW2_G3Command(G3OP_MTX_LOAD_4x4, reflectedNormal);
    G3_MtxMode(GX_MTXMODE_POSITION);
    G3_Identity();
    lit_triangle(0x1ff);
    cmd(0x50, 0);
    PbW2_G3Compose(1, pixels);
    if (pixels[center] != (9u << 6))
        return "normal uses the vector matrix and the light direction stays latched";

    G3_MtxMode(GX_MTXMODE_POSITION_VECTOR);
    G3_Identity();
    G3_MtxMode(GX_MTXMODE_POSITION);
    G3_Translate(FX32_ONE / 4, 0, 0);
    lit_triangle(0x1ff);
    cmd(0x50, 0);
    PbW2_G3Compose(1, pixels);
    if (pixels[center] != ((29u << 11) | (9u << 6)))
        return "translation leaves the normal unchanged";
    G3_Identity();

    u32 shininess[32];
    for (unsigned i = 0; i < 32; ++i) shininess[i] = 0x80808080;
    PbW2_G3Command(0x34, shininess);
    cmd(G3OP_DIF_AMB, 0);
    cmd(G3OP_SPE_EMI, 0xfc00);
    lit_triangle(0x1ff);
    cmd(0x50, 0);
    PbW2_G3Compose(1, pixels);
    if (pixels[center] != 15)
        return "shininess table colors a specular highlight";

    cmd(G3OP_SPE_EMI, 10u << 26);
    cmd(G3OP_POLYGON_ATTR, opaque);
    lit_triangle(0x1ff);
    cmd(0x50, 0);
    PbW2_G3Compose(1, pixels);
    if (pixels[center] != 10)
        return "emission with no enabled lights";

    /* A 256x128 capture at 0x18000 wraps inside its 128 KiB bank. */
    reg_G3X_CLEAR_COLOR = 0x001f | (31u << 16);
    cmd(0x50, 0);
    bankD[0x4000] = 0x83e0;
    bankD[0xbfff] = 0x83e0;
    reg_GX_DISPCAPCNT = (1u << 31) | (1u << 24) | (2u << 20) | (3u << 18) | (3u << 16);
    PbW2_ComposeScreens(pixels, NULL);
    if (bankD[0] != 0x801f || bankD[0x3fff] != 0x801f || bankD[0xc000] != 0x801f ||
        bankD[0xffff] != 0x801f || bankD[0x4000] != 0x83e0 || bankD[0xbfff] != 0x83e0)
        return "capture write wrap";

    PBW2_VU16(0x04000304) = 0;
    bankD[0] = 0;
    reg_GX_DISPCAPCNT = capture;
    PbW2_ComposeScreens(pixels, NULL);
    if (bankD[0] != 0x801f || (reg_GX_DISPCAPCNT & (1u << 31)))
        return "capture continues when the main LCD is hidden";

    /* BG3 is red. An OBJ window with clear right-hand texels lets half
     * the sprite reveal BG3 and must never draw its green palette. */
    PBW2_VU16(0x04000304) = 0x8000;
    reg_GX_VRAMCNT_A = GX_VRAMCNT(1, 0);
    reg_GX_VRAMCNT_B = GX_VRAMCNT(2, 0);
    u8 *bgVram = PbW2_VramMap((void *)HW_BG_VRAM);
    u8 *objVram = PbW2_VramMap((void *)HW_OBJ_VRAM);
    u16 *bgPalette = PbW2_VramMap((void *)HW_BG_PLTT);
    u16 *objPalette = PbW2_VramMap((void *)HW_OBJ_PLTT);
    u16 *oam = PbW2_VramMap((void *)HW_OAM);
    for (unsigned i = 0; i < 128; ++i) oam[4 * i] = 0x0200;
    oam[0] = 40 | (GX_OAM_MODE_OBJWND << 10);
    oam[1] = 48;
    oam[2] = 0;
    memset(objVram, 0, 32);
    for (unsigned y = 0; y < 8; ++y) objVram[y * 4] = objVram[y * 4 + 1] = 0x11;
    memset(bgVram + 32, 0x11, 32);
    u16 *map = PbW2_VramMap((void *)(HW_BG_VRAM + 0x800));
    for (unsigned i = 0; i < 1024; ++i) map[i] = 1;
    bgPalette[0] = 0;
    bgPalette[1] = 0x001f;
    objPalette[1] = 0x03e0;
    PBW2_VU16(0x0400000e) = 1u << REG_G2_BG0CNT_SCREENBASE_SHIFT;
    reg_G2_WINOUT = GX_WND_PLANEMASK_BG3 << 8;
    reg_GX_DISPCNT = (1u << 16) | 0x1800 | (GX_WNDMASK_OW << 13);
    PbW2_ComposeScreens(pixels, NULL);
    if (pixels[39 * 256 + 48] || pixels[40 * 256 + 52] || pixels[40 * 256 + 48] != 0xf800)
        return "OBJ window texels restrict BG3 without drawing the sprite";

    oam[0] |= 0x0300;
    oam[3] = oam[15] = 0x100;
    oam[7] = oam[11] = 0;
    PbW2_ComposeScreens(pixels, NULL);
    if (pixels[40 * 256 + 48] || pixels[44 * 256 + 56] || pixels[44 * 256 + 52] != 0xf800)
        return "double-size affine OBJ window centers the mask";
    oam[0] &= ~0x0300;

    reg_GX_DISPCNT |= (GX_WNDMASK_W0 | GX_WNDMASK_W1) << 13;
    reg_G2_WIN0H = (50u << 8) | 54u;
    reg_G2_WIN0V = (40u << 8) | 48u;
    reg_G2_WIN1H = (51u << 8) | 56u;
    reg_G2_WIN1V = reg_G2_WIN0V;
    reg_G2_WININ = GX_WND_PLANEMASK_BG3 << 8;
    PbW2_ComposeScreens(pixels, NULL);
    if (pixels[40 * 256 + 49] != 0xf800 || pixels[40 * 256 + 51] || pixels[40 * 256 + 55] != 0xf800)
        return "rectangular window precedence over the OBJ window";

    reg_GX_DISPCNT = (1u << 16) | 0x108 | (GX_WNDMASK_W0 << 13);
    reg_G2_WIN0H = (250u << 8) | 4u;
    reg_G2_WIN0V = (190u << 8) | 5u;
    reg_G2_WININ = GX_WND_PLANEMASK_BG0;
    reg_G2_WINOUT = 0;
    reg_G3X_CLEAR_COLOR = 0x03e0 | (31u << 16);
    cmd(0x50, 0);
    PbW2_ComposeScreens(pixels, NULL);
    if (pixels[0] != 0x07c0 || pixels[191 * 256 + 255] != 0x07c0 || pixels[5 * 256] || pixels[10])
        return "wrapped window masks the 3D layer";

    reg_GX_DISPCNT = (1u << 16) | 0x1900;
    PBW2_VU16(0x04000008) = 2u << REG_G2_BG0CNT_SCREENBASE_SHIFT;
    u16 *bg0Map = PbW2_VramMap((void *)(HW_BG_VRAM + 0x1000));
    for (unsigned i = 0; i < 1024; ++i) bg0Map[i] = 2;
    memset(bgVram + 64, 0x22, 32);
    bgPalette[2] = 0x7c00;
    oam[0] = 40;
    oam[2] = 1u << 10;
    PbW2_ComposeScreens(pixels, NULL);
    if (pixels[0] != 0x001f || pixels[40 * 256 + 48] != 0x001f)
        return "BG0 wins a BG tie and obscures a lower-priority sprite";
    oam[2] = 0;
    PbW2_ComposeScreens(pixels, NULL);
    if (pixels[40 * 256 + 48] != 0x07c0)
        return "sprite appears over a BG at the same priority";

    reg_GX_DISPCNT &= ~0x0800u;
    oam[2] = 1u << 10;
    PBW2_VU16(0x04000050) = REG_G2_BLDCNT_EFFECT_ALPHA | GX_WND_PLANEMASK_BG0 | (GX_WND_PLANEMASK_OBJ << 8);
    PBW2_VU16(0x04000052) = 0x0808;
    PbW2_ComposeScreens(pixels, NULL);
    if (pixels[0] != 0x001f || pixels[40 * 256 + 48] != 0x03cf)
        return "BG alpha blend uses the sprite immediately behind it";
    oam[2] = 0;

    PBW2_VU16(0x04000050) = REG_G2_BLDCNT_EFFECT_INCREASE | GX_WND_PLANEMASK_BG0;
    PBW2_VU16(0x04000054) = 8;
    PbW2_ComposeScreens(pixels, NULL);
    if (pixels[0] != 0x841f || pixels[40 * 256 + 48] != 0x07c0)
        return "brightness targets the top BG and leaves an untargeted OBJ alone";

    reg_GX_DISPCNT |= 1u << 13;
    PBW2_VU16(0x04000040) = 8;
    PBW2_VU16(0x04000044) = 8;
    PBW2_VU16(0x04000048) = 0x1f;
    PBW2_VU16(0x0400004a) = 0x3f;
    PbW2_ComposeScreens(pixels, NULL);
    if (pixels[0] != 0x001f || pixels[8] != 0x841f)
        return "a window can disable its brightness effect";

    reg_GX_DISPCNT = 1u << 16;
    bgPalette[0] = GX_RGB(31, 0, 0);
    PBW2_VU16(0x04000050) = REG_G2_BLDCNT_EFFECT_DECREASE | (1u << 5);
    PbW2_ComposeScreens(pixels, NULL);
    if (pixels[0] != 0x7800) return "the backdrop can be darkened";

    reg_GX_DISPCNT |= 0x0108;
    PBW2_VU16(0x04000050) = REG_G2_BLDCNT_EFFECT_DECREASE | GX_WND_PLANEMASK_BG0;
    PbW2_G3InterceptInit();
    reg_G3X_CLEAR_COLOR = 0;
    reg_G3X_CLEAR_DEPTH = 0x7fff;
    triangle(GX_RGB(0, 31, 0), 0);
    cmd(0x50, 0);
    PbW2_ComposeScreens(pixels, NULL);
    if (pixels[center] != 0x03e0 || pixels[0] != 0xf800)
        return "brightness distinguishes visible BG0 geometry from the backdrop";
    PBW2_VU16(0x04000050) = 0;

    PbW2_G3InterceptInit();
    reg_G3X_CLEAR_COLOR = 0;
    reg_G3X_CLEAR_DEPTH = 0x7fff;
    reg_G3X_DISP3DCNT = 0;
    PBW2_VU16(0x04000380 + 2 * 10) = GX_RGB(0, 31, 2);
    u32 toon = (GX_POLYGONMODE_TOON << 4) | (3u << 6) | (31u << 16);
    cmd(G3OP_POLYGON_ATTR, toon);
    triangle(GX_RGB(10, 2, 22), 0);
    cmd(0x50, 0);
    PbW2_G3RasterCapture(pixels);
    if (pixels[center] != (0x8000 | GX_RGB(0, 31, 2))) return "toon table replaces vertex color";

    reg_G3X_DISP3DCNT = REG_G3X_DISP3DCNT_THS_MASK;
    triangle(GX_RGB(10, 2, 22), 0);
    cmd(0x50, 0);
    PbW2_G3RasterCapture(pixels);
    if (pixels[center] != (0x8000 | GX_RGB(10, 31, 13))) return "highlight adds and saturates";

    reg_G3X_FOG_COLOR = GX_RGB(0, 0, 31) | (31u << 16);
    reg_G3X_FOG_OFFSET = 0x39ff;
    reg_G3X_DISP3DCNT = REG_G3X_DISP3DCNT_FME_MASK;
    PBW2_VU8(0x04000360) = 0;
    PBW2_VU8(0x04000361) = 127;
    cmd(G3OP_POLYGON_ATTR, (3u << 6) | (31u << 16) | GX_POLYGON_ATTR_MISC_FOG);
    triangle(GX_RGB(31, 0, 0), 0);
    cmd(0x50, 0);
    PbW2_G3RasterCapture(pixels);
    if (pixels[center] != (0x8000 | GX_RGB(15, 0, 15)) || pixels[0] != 0)
        return "fog density interpolates by depth";

    reg_G3X_FOG_OFFSET = 0;
    reg_G3X_DISP3DCNT = REG_G3X_DISP3DCNT_FME_MASK | (10u << REG_G3X_DISP3DCNT_FOG_SHIFT_SHIFT);
    PBW2_VU8(0x04000361) = 0;
    PBW2_VU8(0x04000367) = 127;
    PbW2_G3RasterSetWBuffer(true);
    triangle(GX_RGB(31, 0, 0), 0);
    cmd(0x50, GX_BUFFERMODE_W << 1);
    PbW2_G3RasterCapture(pixels);
    PbW2_G3RasterSetWBuffer(false);
    if (pixels[center] != (0x8000 | GX_RGB(0, 0, 31))) return "W-buffer fog uses clip-space W";

    reg_G3X_DISP3DCNT |= REG_G3X_DISP3DCNT_FMOD_MASK;
    reg_G3X_FOG_COLOR = GX_RGB(0, 0, 31);
    for (unsigned i = 0; i < 32; ++i) PBW2_VU8(0x04000360 + i) = 127;
    triangle(GX_RGB(31, 0, 0), 0);
    cmd(0x50, 0);
    PbW2_G3RasterCapture(pixels);
    if (pixels[center] != GX_RGB(31, 0, 0)) return "alpha-only fog preserves color and clears visibility";

    reg_G3X_DISP3DCNT &= ~REG_G3X_DISP3DCNT_FMOD_MASK;
    reg_G3X_CLEAR_COLOR = REG_G3X_CLEAR_COLOR_F_MASK;
    reg_G3X_FOG_COLOR |= 31u << 16;
    cmd(G3OP_POLYGON_ATTR, (3u << 6) | (31u << 16));
    triangle(GX_RGB(31, 0, 0), 0);
    cmd(0x50, 0);
    PbW2_G3RasterCapture(pixels);
    if (pixels[center] != (0x8000 | GX_RGB(31, 0, 0)) || pixels[0] != (0x8000 | GX_RGB(0, 0, 31)))
        return "fog applies only to marked geometry and clear pixels";

    reg_G3X_CLEAR_COLOR = 0;
    reg_G3X_DISP3DCNT = REG_G3X_DISP3DCNT_ABE_MASK;
    u32 mask = opaque | (GX_POLYGONMODE_SHADOW << 4);
    u32 shadow = (3u << 6) | (GX_POLYGONMODE_SHADOW << 4) | (15u << 16);
    for (unsigned id = 0; id <= 2; ++id) {
        cmd(G3OP_POLYGON_ATTR, opaque | (1u << 24));
        triangle(GX_RGB(31, 0, 0), 0);
        cmd(G3OP_POLYGON_ATTR, mask);
        triangle(GX_RGB(0, 31, 0), 2048);
        if (id != 0) {
            cmd(G3OP_POLYGON_ATTR, shadow | (id << 24));
            triangle(0, -2048);
        }
        cmd(0x50, 0);
        PbW2_G3RasterCapture(pixels);
        if (pixels[center] != (0x8000 | GX_RGB(id == 2 ? 15 : 31, 0, 0)) || pixels[0] != 0)
            return "shadow mask is invisible and rejects the occluder's polygon ID";
    }

    cmd(G3OP_POLYGON_ATTR, opaque | (1u << 24));
    triangle(GX_RGB(31, 0, 0), 0);
    cmd(G3OP_POLYGON_ATTR, mask);
    triangle(0, -2048);
    cmd(G3OP_POLYGON_ATTR, shadow | (2u << 24));
    triangle(0, -2048);
    cmd(0x50, 0);
    PbW2_G3RasterCapture(pixels);
    if (pixels[center] != (0x8000 | GX_RGB(31, 0, 0))) return "shadow mask requires depth failure";

    reg_GX_VRAMCNT_A = GX_VRAMCNT(3, 0);
    memset(tiles, 0, 32);
    PbW2_VramNoteLcdcWrite(HW_LCDC_VRAM_A, 32);
    cmd(G3OP_POLYGON_ATTR, opaque | (1u << 24));
    triangle(GX_RGB(31, 0, 0), 0);
    cmd(G3OP_POLYGON_ATTR, mask);
    triangle(0, 2048);
    cmd(G3OP_TEXIMAGE_PARAM, (GX_TEXFMT_PLTT16 << 26) | (1u << 29));
    cmd(G3OP_POLYGON_ATTR, shadow | (2u << 24));
    triangle(0, -2048);
    cmd(0x50, 0);
    PbW2_G3RasterCapture(pixels);
    if (pixels[center] != (0x8000 | GX_RGB(31, 0, 0))) return "shadow texture index zero remains transparent";
    cmd(G3OP_TEXIMAGE_PARAM, 0);

    reg_G3X_DISP3DCNT = REG_G3X_DISP3DCNT_EME_MASK;
    PBW2_VU16(0x04000332) = GX_RGB(0, 31, 0);
    cmd(G3OP_POLYGON_ATTR, opaque | (8u << 24));
    for (unsigned clearId = 0; clearId <= 8; clearId += 8) {
        reg_G3X_CLEAR_COLOR = clearId << 24;
        triangle(GX_RGB(31, 0, 0), 0);
        cmd(0x50, 0);
        PbW2_G3RasterCapture(pixels);
        unsigned marked = 0;
        for (unsigned i = 0; i < 256 * 192; ++i) {
            if (pixels[i] == (0x8000 | GX_RGB(0, 31, 0))) ++marked;
        }
        if (pixels[center] != (0x8000 | GX_RGB(31, 0, 0)) ||
            (clearId == 0 ? marked == 0 : marked != 0))
            return "edge marking uses the nearer polygon ID and leaves the interior untouched";
    }

    /* A partially visible tile crosses both screen-block boundaries. */
    reg_GX_DISPCNT = (1u << 16) | 0x100;
    PBW2_VU16(0x04000050) = 0;
    PBW2_VU16(0x04000008) = (3u << 14) | (2u << REG_G2_BG0CNT_SCREENBASE_SHIFT);
    PBW2_VU16(0x04000010) = 254;
    PBW2_VU16(0x04000012) = 255;
    memset(bg0Map, 0, 4 * 1024 * sizeof(*bg0Map));
    bg0Map[31 * 32 + 31] = 4 | (2u << 12) | (1u << 10) | (1u << 11);
    bg0Map[1024 + 31 * 32] = bg0Map[31 * 32 + 31];
    bg0Map[3072] = 4 | (2u << 12);
    bgPalette[0] = 0;
    bgPalette[33] = 0x03e0;
    memset(bgVram + 4 * 32, 0, 32);
    bgVram[4 * 32 + 3] = 0x10;
    bgVram[4 * 32] = 0x01;
    PbW2_ComposeScreens(pixels, NULL);
    if (pixels[0] || pixels[1] != 0x07c0 || pixels[2] != 0x07c0 || pixels[3] || pixels[258] != 0x07c0)
        return "scrolled 4bpp text tiles preserve flips, palette bank and transparency";

    PBW2_VU16(0x04000008) |= 0x80;
    bgPalette[200] = 0x7c00;
    memset(bgVram + 4 * 64, 0, 64);
    bgVram[4 * 64] = bgVram[4 * 64 + 7] = 200;
    PbW2_ComposeScreens(pixels, NULL);
    PBW2_VU16(0x04000010) = PBW2_VU16(0x04000012) = 0;
    if (pixels[0] || pixels[1] != 0x001f || pixels[2] != 0x001f || pixels[3] || pixels[258] != 0x001f)
        return "scrolled 8bpp text tiles use the full palette across screen blocks";

    /* BG2 in mode 4 has byte map entries even with bit 7 set. Size 3
     * reaches tiles past row and column 511. Mode 5 uses halfword entries. */
    reg_GX_DISPCNT = (1u << 16) | 0x400 | GX_BGMODE_4;
    PBW2_VU16(0x0400000c) = (3u << 14) | (8u << 8) | 0x80;
    PBW2_VU16(0x04000020) = PBW2_VU16(0x04000026) = 256;
    PBW2_VU16(0x04000022) = PBW2_VU16(0x04000024) = 0;
    PBW2_VU32(0x04000028) = PBW2_VU32(0x0400002c) = 512u << 8;
    PbW2_NoteBgAffineWrite((u32)(uintptr_t)(pbw2_io + 0x20));
    bgVram[0x4000 + 64 * 128 + 64] = 7;
    bgVram[7 * 64] = 200;
    PbW2_ComposeScreens(pixels, NULL);
    if (pixels[0] != 0x001f) return "mode 4 BG2 regular affine map at (512,512)";
    reg_GX_DISPCNT = (1u << 16) | 0x400 | GX_BGMODE_5;
    PBW2_VU16(0x0400000c) &= ~0x80;
    ((u16 *)(void *)(bgVram + 0x4000))[64 * 128 + 64] = 7 | 0x400;
    bgVram[7 * 64 + 7] = 33;
    PbW2_ComposeScreens(pixels, NULL);
    if (pixels[0] != 0x07c0) return "mode 5 BG2 extended tile with horizontal flip";

    /* Sample a flipped bitmap, then cross the left edge with and without wrap. */
    reg_GX_DISPCNT = (1u << 16) | 0x400 | GX_BGMODE_5;
    PBW2_VU16(0x0400000c) = 0x84;
    PBW2_VU16(0x04000020) = (u16)-256;
    PBW2_VU16(0x04000022) = 1280;
    PBW2_VU16(0x04000024) = 0;
    PBW2_VU16(0x04000026) = 256;
    PBW2_VU32(0x04000028) = 384;
    PBW2_VU32(0x0400002c) = 0;
    PbW2_NoteBgAffineWrite((u32)(uintptr_t)(pbw2_io + 0x20));
    u16 *direct = (u16 *)(void *)bgVram;
    bgPalette[0] = GX_RGB(0, 31, 0);
    direct[0] = 0x8000;
    direct[1] = 0x801f;
    direct[127] = direct[128 + 6] = 0xfc00;
    PbW2_ComposeScreens(pixels, NULL);
    if (pixels[0] != 0xf800 || pixels[1] || pixels[2] != 0x07c0 || pixels[256] != 0x001f)
        return "signed bitmap transform, opaque black and clipped left edge";
    PBW2_VU16(0x0400000c) = 0x80 | (1u << REG_G2_BG2CNT_AREAOVER_SHIFT);
    bgVram[0] = 0;
    bgVram[1] = bgVram[127] = bgVram[128 + 6] = 200;
    PbW2_ComposeScreens(pixels, NULL);
    if (pixels[0] != 0x001f || pixels[1] != 0x07c0 || pixels[2] != 0x001f || pixels[256] != 0x001f)
        return "indexed bitmap transform preserves palette zero and wraps at bitmap width";

    PbW2_G3InterceptInit();
    reg_GX_VRAMCNT_A = GX_VRAMCNT(3, 0);
    reg_GX_VRAMCNT_E = GX_VRAMCNT(3, 0);
    reg_G3X_DISP3DCNT = 0;
    reg_G3X_CLEAR_COLOR = 0;
    reg_G3X_CLEAR_DEPTH = 0x7fff;
    palette[1] = GX_RGB(0, 31, 0);
    for (unsigned y = 0; y < 8; ++y) {
        memset(tiles + y * 4, 0, 2);
        memset(tiles + y * 4 + 2, 0x11, 2);
    }
    PbW2_VramNoteLcdcWrite(HW_LCDC_VRAM_A, 32);
    PbW2_VramNoteLcdcWrite(HW_LCDC_VRAM_E, 4);
    G3_TexImageParam(GX_TEXFMT_PLTT16, GX_TEXGEN_TEXCOORD, 0, 0, 0, 0, 1, 0);
    G3_Begin(GX_BEGIN_QUADS);
    G3_WRITE_COMMAND(reg_G3_TEXCOORD, G3OP_TEXCOORD, GX_ST(0, 0));
    G3_Vtx(-FX32_ONE, FX32_ONE, 0);
    G3_WRITE_COMMAND(reg_G3_TEXCOORD, G3OP_TEXCOORD, GX_ST(0, 8 * FX32_ONE));
    G3_Vtx(-FX32_ONE, -FX32_ONE, 0);
    G3_WRITE_COMMAND(reg_G3_TEXCOORD, G3OP_TEXCOORD, GX_ST(8 * FX32_ONE, 8 * FX32_ONE));
    G3_Vtx(FX32_ONE, -FX32_ONE, 0);
    G3_WRITE_COMMAND(reg_G3_TEXCOORD, G3OP_TEXCOORD, GX_ST(8 * FX32_ONE, 0));
    G3_Vtx(FX32_ONE, FX32_ONE, 0);
    G3_End();
    cmd(0x50, 0);
    PbW2_G3RasterCapture(pixels);
    if (pixels[96 * 256 + 64] || pixels[96 * 256 + 192] != (0x8000 | GX_RGB(0, 31, 0)))
        return "packed sprite coordinates sample outside transparent texel zero";
    return NULL;
}
/* The precision and geometry effect cases also exercise software fallback. */
extern bool __real_PbW2_PicaFinish(uint32_t clear, float depth, uint16_t *pixels);
static unsigned s_gpuFrames;

bool __wrap_PbW2_PicaFinish(uint32_t clear, float depth, uint16_t *pixels) {
    bool complete = __real_PbW2_PicaFinish(clear, depth, pixels);
    if (complete)
        ++s_gpuFrames;
    return complete;
}

static bool check_battle_coverage(void) {
    memset(pbw2_io, 0, sizeof pbw2_io);
    PbW2_G3InterceptInit();
    reg_G3X_CLEAR_DEPTH = 0x7fff;
    reg_G3X_DISP3DCNT = REG_G3X_DISP3DCNT_ABE_MASK;
    unsigned prev = 32;
    for (unsigned alpha = 4; alpha <= 28; alpha += 8) {
        cmd(G3OP_POLYGON_ATTR, (alpha << 16) | (3u << 6));
        triangle(0, 0);
        cmd(0x50, 0);
        for (unsigned i = 0; i < 256 * 192; ++i) pixels[i] = 0xf800;
        PbW2_G3RasterComposite(pixels, NULL, NULL, NULL, NULL, 0, NULL, NULL, 0);
        unsigned red = pixels[96 * 256 + 128] >> 11;
        if (red >= prev || !red || pixels[0] != 0xf800) return false;
        prev = red;
    }
    return true;
}

static bool check_optional_edges(void) {
    PbW2_PicaSetOptions(true, true);
    PbW2_G3InterceptInit();
    reg_G3X_DISP3DCNT = REG_G3X_DISP3DCNT_EME_MASK;
    reg_G3X_CLEAR_COLOR = 0;
    reg_G3X_CLEAR_DEPTH = 0x7fff;
    PBW2_VU16(0x04000332) = GX_RGB(0, 31, 0);
    u32 opaque = (31u << 16) | (3u << 6) | (8u << 24);
    unsigned before = s_gpuFrames;
    cmd(G3OP_POLYGON_ATTR, opaque);
    triangle(GX_RGB(31, 0, 0), 0);
    cmd(0x50, 0);
    if (s_gpuFrames != before + 1) return false;
    PbW2_G3RasterCapture(pixels);
    if (pixels[96 * 256 + 128] != (0x8000 | GX_RGB(31, 0, 0))) return false;
    for (unsigned i = 0; i < 256 * 192; ++i) {
        if (pixels[i] == (0x8000 | GX_RGB(0, 31, 0))) return false;
    }

    /* Re-enable outlines before checking the software path. */
    PbW2_PicaSetOptions(true, false);
    cmd(G3OP_POLYGON_ATTR, opaque | (GX_POLYGONMODE_TOON << 4));
    triangle(GX_RGB(31, 0, 0), 0);
    cmd(0x50, 0);
    if (s_gpuFrames != before + 1) return false;
    PbW2_G3RasterCapture(pixels);
    for (unsigned i = 0; i < 256 * 192; ++i) {
        if (pixels[i] == (0x8000 | GX_RGB(0, 31, 0))) return true;
    }
    return false;
}

static bool check_wide_frame(bool gpu, bool capture) {
    static u16 sides[64 * 192];
    const u16 *native;
    memset(pbw2_io, 0, sizeof pbw2_io);
    PbW2_G3InterceptInit();
    PBW2_VU16(0x04000304) = 0x8000;
    reg_G3X_CLEAR_DEPTH = 0x7fff;
    PbW2_G3SetWide(true);
    PbW2_PicaSetOptions(gpu, false);
    if (capture) reg_GX_DISPCAPCNT = REG_GX_DISPCAPCNT_E_MASK;
    unsigned before = s_gpuFrames;
    cmd(G3OP_POLYGON_ATTR, (31u << 16) | (3u << 6));
    cmd(G3OP_COLOR, GX_RGB(31, 0, 0));
    cmd(G3OP_BEGIN, GX_BEGIN_TRIANGLES);
    vertex(-5080, -2048, 0);
    vertex(-4120, -2048, 0);
    vertex(-4608, 2048, 0);
    cmd(G3OP_END, 0);
    cmd(0x50, 0);
    memset(pixels, 0, sizeof pixels);
    bool wide = PbW2_G3RasterComposite(pixels, NULL, NULL, NULL, sides, 0, &native, NULL, 0);
    bool nativeCorrect = (native != NULL) == (gpu && !capture) &&
                         (!native || native[120 * 400 + 20] == (0x8000 | GX_RGB(31, 0, 0)));
    if (native) PbW2_G3ReleaseNative();
    if (!nativeCorrect) return false;
    PbW2_G3RasterCapture(pixels);
    for (unsigned i = 0; i < 256 * 192; ++i)
        if (pixels[i] & 0x8000) return false;

    if (capture) {
        reg_GX_DISPCAPCNT = 0;
        PbW2_G3SetWide(false);
        return wide && sides[96 * 64 + 16] == 0xf800 && !sides[96 * 64 + 48] && s_gpuFrames == before + 1;
    }

    reg_GX_DISPCNT = (1u << REG_GX_DISPCNT_MODE_SHIFT) | REG_GX_DISPCNT_BG02D3D_MASK | 0x100u;
    u16 *palette = PbW2_VramMap((void *)HW_BG_PLTT);
    palette[0] = GX_RGB(0, 0, 31);
    PbW2_ComposeScreens(pixels, NULL);
    const u16 *top = PbW2_NativeTop();
    if (gpu && (!top || top[120 * 400 + 20] != 0xf800 || top[120 * 400 + 200] != 0x001f))
        return false;
    if (!gpu && top) return false;

    /* Master brightness affects both the native polygon and its backdrop. */
    PBW2_VU16(0x0400006c) = REG_GX_MASTER_BRIGHT_MODE_DOWN | 16;
    PbW2_ComposeScreens(pixels, NULL);
    top = PbW2_NativeTop();
    if (gpu && (!top || top[120 * 400 + 20] || top[120 * 400 + 200])) return false;

    if (!wide || sides[96 * 64 + 16] != 0xf800 || sides[96 * 64 + 48] || s_gpuFrames != before + gpu)
        return false;

    PBW2_VU16(0x0400006c) = 0;
    reg_GX_DISPCNT |= 1u << 13; /* Window 0, with an empty rectangle. */
    PBW2_VU16(0x0400004a) = GX_WND_PLANEMASK_BG0;
    PbW2_ComposeScreens(pixels, NULL);
    const u16 *windowedSides = PbW2_TopSides();
    top = PbW2_NativeTop();
    if (!windowedSides || windowedSides[96 * 64 + 16] != 0xf800 ||
        (top != NULL) != gpu || (top && top[120 * 400 + 20] != 0xf800)) return false;
    PBW2_VU16(0x0400004a) = 0;
    PbW2_ComposeScreens(pixels, NULL);
    top = PbW2_NativeTop();
    if (PbW2_TopSides()[96 * 64 + 16] != 0x001f || (top && top[120 * 400 + 20] != 0x001f)) return false;
    reg_GX_DISPCNT &= ~(1u << 13);

    if (gpu) {
        reg_GX_DISPCNT |= 0x200u;
        PBW2_VU16(0x0400006c) = 0;
        PBW2_VU16(0x04000008) = 1;
        PBW2_VU16(0x0400000a) = 2u << REG_G2_BG0CNT_SCREENBASE_SHIFT;
        reg_GX_VRAMCNT_A = GX_VRAMCNT(1, 0);
        u8 *vram = PbW2_VramMap((void *)HW_BG_VRAM);
        u16 *map = (u16 *)(vram + 0x1000);
        memset(vram, 0, 64);
        memset(map, 0, 0x800);
        map[12 * 32 + 16] = 1;
        memset(vram + 32, 0x11, 32);
        palette[1] = GX_RGB(0, 31, 0);
        triangle(GX_RGB(31, 0, 0), 0);
        cmd(0x50, 0);
        PbW2_ComposeScreens(pixels, NULL);
        top = PbW2_NativeTop();
        if (!top || top[121 * 400 + 201] != 0x07c0 || top[121 * 400 + 197] != 0xf800)
            return false;
        reg_GX_DISPCNT |= 1u << 13;
        PBW2_VU16(0x04000040) = (100u << 8) | 128u;
        PBW2_VU16(0x04000044) = (90u << 8) | 110u;
        PBW2_VU16(0x04000048) = GX_WND_PLANEMASK_BG0;
        PBW2_VU16(0x0400004a) = GX_WND_PLANEMASK_BG1;
        PbW2_ComposeScreens(pixels, NULL);
        top = PbW2_NativeTop();
        if (!top || top[121 * 400 + 201] != 0x07c0 || top[121 * 400 + 197] != 0xf800 ||
            top[121 * 400 + 185] != 0xf800 || top[121 * 400 + 165] != 0xf800 ||
            top[121 * 400 + 164] != 0x001f) return false;
    }
    PbW2_G3SetWide(false);
    return true;
}

static bool check_sharp_text(void) {
    static u32 ink[256 * 192];
    u8 glyphPixels[32] = { 0x01 };
    u8 windowPixels[32] = { 0x22 };
    GFLBitmap glyph = { glyphPixels, 8, 8, 32, GFL_BITMAP_WRAPPED };
    GFLBitmap window = { windowPixels, 8, 8, 32, GFL_BITMAP_WRAPPED };
    memset(pbw2_io, 0, sizeof pbw2_io);
    reg_GX_VRAMCNT_A = GX_VRAMCNT(1, 0);
    PBW2_VU16(0x04000304) = 0x8000;
    reg_GX_DISPCNT = (1u << REG_GX_DISPCNT_MODE_SHIFT) | 0x100u;
    PBW2_VU16(0x04000008) = 2u << REG_G2_BG0CNT_SCREENBASE_SHIFT;
    u8 *vram = PbW2_VramMap((void *)HW_BG_VRAM);
    u16 *map = (u16 *)(vram + 0x1000);
    u16 *palette = PbW2_VramMap((void *)HW_BG_PLTT);
    memset(vram, 0, 64);
    memset(map, 0, 0x800);
    map[0] = 1;
    palette[1] = GX_RGB(31, 0, 0);
    palette[2] = GX_RGB(0, 31, 0);
    PbW2_TextMarkGlyph(&window, &glyph, 0, 0, 8, 8);
    windowPixels[0] = 0x21;
    memcpy(vram + 32, windowPixels, sizeof windowPixels);
    PbW2_TextUpload(&window, vram, 1, sizeof windowPixels);
    PbW2_ComposeScreensWithText(pixels, NULL, ink, NULL);
    if (ink[0] != (PBW2_TEXT_NATIVE | PBW2_TEXT_INK | 0x07c0u) || ink[1] || pixels[0] != 0xf800 || pixels[1] != 0x07c0) return false;
    reg_GX_DISPCNT |= 1u << 13;
    PBW2_VU16(0x04000040) = 8;
    PBW2_VU16(0x04000044) = 8;
    PBW2_VU16(0x04000048) = GX_WND_PLANEMASK_BG0;
    PBW2_VU16(0x0400004a) = 0;
    PbW2_ComposeScreensWithText(pixels, NULL, ink, NULL);
    if (!(ink[0] & PBW2_TEXT_NATIVE) || pixels[0] != 0xf800) return false;
    PBW2_VU16(0x04000048) = 0;
    PbW2_ComposeScreensWithText(pixels, NULL, ink, NULL);
    if (ink[0] || pixels[0] == 0xf800) return false;
    reg_GX_DISPCNT &= ~(1u << 13);

    vram[32] = 0x22;
    PbW2_ComposeScreensWithText(pixels, NULL, ink, NULL);
    if (ink[0] || pixels[0] != 0x07c0) return false;
    windowPixels[0] = 0x22;
    PbW2_TextUpload(&window, vram, 1, sizeof windowPixels);
    PbW2_ComposeScreensWithText(pixels, NULL, ink, NULL);
    PbW2_TextForgetBitmap(&window);
    if (ink[0]) return false;

    /* A clear window has no plane at the DS sample where the native
     * glyph lands. The foreground ink must still use the real backdrop. */
    memset(glyphPixels, 0, sizeof glyphPixels);
    glyphPixels[3] = 0x10;
    memset(windowPixels, 0, sizeof windowPixels);
    palette[0] = GX_RGB(0, 0, 31);
    PbW2_TextMarkGlyph(&window, &glyph, 0, 0, 8, 8);
    windowPixels[3] = 0x10;
    memcpy(vram + 32, windowPixels, sizeof windowPixels);
    PbW2_TextUpload(&window, vram, 1, sizeof windowPixels);
    PbW2_ComposeScreensWithText(pixels, NULL, ink, NULL);
    PbW2_TextForgetBitmap(&window);
    return ink[7] == (PBW2_TEXT_NATIVE | PBW2_TEXT_INK | PBW2_TEXT_CLEAR_UNDER | (7u << 16) | 0x001fu) &&
           pixels[6] == 0x001f && pixels[7] == 0xf800;
}

/* Settings-persistence fix (mega-perf-8): an alpha effect the game
 * leaves armed with BG0 only as a SECOND target (field BLDCNT 0x1b44
 * after battles) must keep the native top, exactly: untouched pixels
 * equal the no-effect native top, pixels a first-target layer blends
 * over the 3D layer take the DS composite. BG0 as a first target
 * still vetoes. Sharp text keeps native glyphs except the ones the
 * effect actually blends. */
static u16 armed_mix(u16 a, u16 b, unsigned eva, unsigned evb) {
    unsigned r = ((a >> 11) * eva + (b >> 11) * evb) >> 4;
    unsigned g = (((a >> 6) & 31) * eva + ((b >> 6) & 31) * evb) >> 4;
    unsigned bl = ((a & 31) * eva + (b & 31) * evb) >> 4;
    return (u16)(((r > 31 ? 31 : r) << 11) | ((g > 31 ? 31 : g) << 6) | (bl > 31 ? 31 : bl));
}

static const u16 *armed_frame(u16 bldcnt, u16 bldalpha) {
    PBW2_VU16(0x04000050) = bldcnt;
    PBW2_VU16(0x04000052) = bldalpha;
    triangle(GX_RGB(31, 0, 0), 0);
    cmd(0x50, 0);
    PbW2_ComposeScreens(pixels, NULL);
    return PbW2_NativeTop();
}

static const char *check_armed_alpha(void) {
    static u16 refTop[400 * 240], refPix[256 * 192];
    memset(pbw2_io, 0, sizeof pbw2_io);
    PbW2_G3InterceptInit();
    PBW2_VU16(0x04000304) = 0x8000;
    reg_G3X_CLEAR_DEPTH = 0x7fff;
    PbW2_G3SetWide(true);
    PbW2_PicaSetOptions(true, false);
    reg_GX_DISPCNT = (1u << REG_GX_DISPCNT_MODE_SHIFT) | REG_GX_DISPCNT_BG02D3D_MASK | 0x100u | 0x200u;
    u16 *palette = PbW2_VramMap((void *)HW_BG_PLTT);
    palette[0] = GX_RGB(0, 0, 31);
    PBW2_VU16(0x04000008) = 1;
    PBW2_VU16(0x0400000a) = 2u << REG_G2_BG0CNT_SCREENBASE_SHIFT;
    reg_GX_VRAMCNT_A = GX_VRAMCNT(1, 0);
    u8 *vram = PbW2_VramMap((void *)HW_BG_VRAM);
    u16 *map = (u16 *)(vram + 0x1000);
    memset(vram, 0, 64);
    memset(map, 0, 0x800);
    map[12 * 32 + 15] = 1; /* DS x 120..127: over the red triangle (native x 197 -> DS 126) */
    memset(vram + 32, 0x11, 32);
    palette[1] = GX_RGB(0, 31, 0);
    const char *failure = NULL;
    const u16 *top = armed_frame(0, 0);
    if (!top) failure = "no native top without an effect";
    else {
        memcpy(refTop, top, sizeof refTop);
        memcpy(refPix, pixels, sizeof refPix);
    }
    /* 0x1b44: BG2 first (disabled here), BG0 among the second targets. */
    if (!failure) {
        top = armed_frame(0x1b44, 0x0410);
        if (!top) failure = "0x1b44 dropped the native top";
        else if (memcmp(top, refTop, sizeof refTop) || memcmp(pixels, refPix, sizeof refPix))
            failure = "0x1b44 changed the picture";
    }
    /* BG1 first over BG0 second: the covered pixels blend at DS
     * resolution, the rest stays the native 3D. */
    if (!failure) {
        top = armed_frame(0x0142, 0x0808);
        u16 expect = armed_mix(0x07c0, 0xf800, 8, 8);
        if (!top) failure = "BG0-second blend dropped the native top";
        else if (pixels[97 * 256 + 126] != expect) {
            static char why[96];
            snprintf(why, sizeof why, "DS composite blend wrong (%04x, expected %04x; left %04x right %04x bldcnt %04x)",
                     pixels[97 * 256 + 126], expect, pixels[97 * 256 + 118], pixels[97 * 256 + 129], PBW2_VU16(0x04000050));
            failure = why;
        }
        else if (top[121 * 400 + 197] != expect) failure = "covered native pixel not the DS blend";
        else if (top[121 * 400 + 201] != refTop[121 * 400 + 201] || top[60 * 400 + 20] != refTop[60 * 400 + 20])
            failure = "uncovered native pixel changed";
        for (unsigned i = 0; !failure && i < 256 * 192; ++i)
            if (pixels[i] != refPix[i] &&
                !((i / 256) >= 96 && (i / 256) < 104 && (i % 256) >= 120 && (i % 256) < 128))
                failure = "DS composite changed outside the blended tile";
    }
    /* BG0 as a first target still vetoes the native top. */
    if (!failure && armed_frame(0x0141, 0x0808)) failure = "BG0-first alpha kept the native top";
    PBW2_VU16(0x04000050) = 0;
    PBW2_VU16(0x04000052) = 0;
    PbW2_G3SetWide(false);
    if (failure) return failure;

    /* Sharp text under an armed effect. */
    static u32 ink[256 * 192];
    u8 glyphPixels[32] = { 0x01 };
    u8 windowPixels[32] = { 0x22 };
    GFLBitmap glyph = { glyphPixels, 8, 8, 32, GFL_BITMAP_WRAPPED };
    GFLBitmap window = { windowPixels, 8, 8, 32, GFL_BITMAP_WRAPPED };
    memset(pbw2_io, 0, sizeof pbw2_io);
    reg_GX_VRAMCNT_A = GX_VRAMCNT(1, 0);
    PBW2_VU16(0x04000304) = 0x8000;
    reg_GX_DISPCNT = (1u << REG_GX_DISPCNT_MODE_SHIFT) | 0x100u;
    PBW2_VU16(0x04000008) = 2u << REG_G2_BG0CNT_SCREENBASE_SHIFT;
    memset(vram, 0, 64);
    memset(map, 0, 0x800);
    map[0] = 1;
    palette[0] = 0;
    palette[1] = GX_RGB(31, 0, 0);
    palette[2] = GX_RGB(0, 31, 0);
    PbW2_TextMarkGlyph(&window, &glyph, 0, 0, 8, 8);
    windowPixels[0] = 0x21;
    memcpy(vram + 32, windowPixels, sizeof windowPixels);
    PbW2_TextUpload(&window, vram, 1, sizeof windowPixels);
    u32 nativeInk = PBW2_TEXT_NATIVE | PBW2_TEXT_INK | 0x07c0u;
    PbW2_ComposeScreensWithText(pixels, NULL, ink, NULL);
    if (ink[0] != nativeInk) failure = "sharp text baseline";
    PBW2_VU16(0x04000050) = 0x2044; /* BG2 first (nothing there), backdrop second */
    PBW2_VU16(0x04000052) = 0x0808;
    if (!failure) {
        PbW2_ComposeScreensWithText(pixels, NULL, ink, NULL);
        if (ink[0] != nativeInk || pixels[0] != 0xf800) failure = "armed no-op effect dropped sharp text";
    }
    PBW2_VU16(0x04000050) = 0x2041; /* the text layer itself blends onto the backdrop */
    if (!failure) {
        PbW2_ComposeScreensWithText(pixels, NULL, ink, NULL);
        if (ink[0] & PBW2_TEXT_NATIVE) failure = "blended glyph kept the native stamp";
        else if (pixels[0] != armed_mix(0xf800, 0, 8, 8)) failure = "blended glyph colour";
    }
    PbW2_TextForgetBitmap(&window);
    PBW2_VU16(0x04000050) = 0;
    PBW2_VU16(0x04000052) = 0;
    return failure;
}

static bool check_wrapped_texture(void) {
    const unsigned center = 96 * 256 + 128;
    u16 texels[] = {0x801f, 0x801f};
    memset(pbw2_io, 0, sizeof pbw2_io);
    PbW2_VramHostInit();
    PbW2_G3InterceptInit();
    PbW2_PicaSetOptions(true, false);
    reg_GX_VRAMCNT_A = GX_VRAMCNT(3, 0);
    reg_GX_VRAMCNT_D = GX_VRAMCNT(3, 3);
    reg_G3X_CLEAR_DEPTH = 0x7fff;
    void *address = (void *)(HW_LCDC_VRAM_A + 8);
    if (!PbW2_TryDmaCopy32(texels, address, sizeof texels)) return false;
    u32 revision = PbW2_VramBankRevision(0);
    if (!PbW2_TryDmaCopy32(texels, address, sizeof texels) || PbW2_VramBankRevision(0) != revision)
        return false;

    unsigned before = s_gpuFrames;
    cmd(G3OP_TEXIMAGE_PARAM, (GX_TEXFMT_DIRECT << 26) | 0xffffu);
    cmd(G3OP_TEXCOORD, 16u << 16);
    triangle(0x7fff, 0);
    cmd(0x50, 0);
    PbW2_G3RasterCapture(pixels);
    if (pixels[center] != 0x801f) return false;

    texels[0] = texels[1] = 0xfc00;
    if (!PbW2_TryDmaCopy32(texels, address, sizeof texels) || PbW2_VramBankRevision(0) == revision)
        return false;
    triangle(0x7fff, 0);
    cmd(0x50, 0);
    PbW2_G3RasterCapture(pixels);
    return pixels[center] == 0xfc00 && s_gpuFrames == before + 2;
}

static bool check_overlapping_texture(bool gpu) {
    const unsigned center = 96 * 256 + 128;
    const u16 white = GX_RGB(31, 31, 31);
    const u16 magenta = GX_RGB(31, 0, 31);
    memset(pbw2_io, 0, sizeof pbw2_io);
    PbW2_VramHostInit();
    PbW2_G3InterceptInit();
    PbW2_PicaSetOptions(gpu, false);
    unsigned before = s_gpuFrames;

    reg_GX_VRAMCNT_A = GX_VRAMCNT(3, 0);
    reg_GX_VRAMCNT_B = GX_VRAMCNT(3, 0);
    reg_GX_VRAMCNT_C = GX_VRAMCNT(3, 1);
    reg_GX_VRAMCNT_D = GX_VRAMCNT(3, 1);
    reg_GX_VRAMCNT_E = GX_VRAMCNT(3, 0);
    reg_GX_VRAMCNT_F = GX_VRAMCNT(3, 0);
    reg_GX_VRAMCNT_G = GX_VRAMCNT(3, 0);
    reg_G3X_CLEAR_DEPTH = 0x7fff;

    u32 tilesA[8], tilesB[8];
    const u16 indexC[] = {0x8000, 0x8000, 0x8000, 0x8000};
    const u16 indexD[] = {1, 1, 1, 1};
    PbW2_TryDmaCopy32(indexC, (void *)HW_LCDC_VRAM_C, sizeof indexC);
    PbW2_TryDmaCopy32(indexD, (void *)HW_LCDC_VRAM_D, sizeof indexD);
    for (unsigned compressed = 0; compressed < 2; ++compressed) {
        memset(tilesA, compressed ? 0x55 : 0x11, sizeof tilesA);
        memset(tilesB, compressed ? 0xaa : 0x22, sizeof tilesB);
        PbW2_TryDmaCopy32(tilesA, (void *)HW_LCDC_VRAM_A, sizeof tilesA);
        PbW2_TryDmaCopy32(tilesB, (void *)HW_LCDC_VRAM_B, sizeof tilesB);
        unsigned index = compressed ? 5 : 3;
        u16 paletteE[16] = {0}, paletteF[16] = {0}, paletteG[16] = {0};
        paletteE[index] = GX_RGB(31, 0, 0);
        paletteF[index] = GX_RGB(0, 31, 0);
        paletteG[index] = GX_RGB(0, 0, 31);
        PbW2_TryDmaCopy32(paletteE, (void *)HW_LCDC_VRAM_E, sizeof paletteE);
        PbW2_TryDmaCopy32(paletteG, (void *)HW_LCDC_VRAM_G, sizeof paletteG);
        cmd(G3OP_TEXIMAGE_PARAM, (compressed ? GX_TEXFMT_COMP4x4 : GX_TEXFMT_PLTT16) << 26);
        for (unsigned changed = 0; changed < 2; ++changed) {
            if (changed) paletteF[index] = 0;
            PbW2_TryDmaCopy32(paletteF, (void *)HW_LCDC_VRAM_F, sizeof paletteF);
            triangle(white, 0);
            cmd(0x50, 0);
            PbW2_G3RasterCapture(pixels);
            if (pixels[center] != (0x8000 | (changed ? magenta : white))) return false;
        }
    }
    return s_gpuFrames == before + (gpu ? 4 : 0);
}

static bool check_vblank_textures(void) {
    const unsigned center = 96 * 256 + 128;
    const u16 red = GX_RGB(31, 0, 0);
    const u16 green = GX_RGB(0, 31, 0);
    const u16 blue = GX_RGB(0, 0, 31);
    const u32 texels[] = {0x11111111, 0x11111111};
    u16 palette[] = {0, red};
    memset(pbw2_io, 0, sizeof pbw2_io);
    PbW2_VramHostInit();
    PbW2_G3InterceptInit();
    PbW2_PicaSetOptions(true, false);
    unsigned before = s_gpuFrames;

    reg_GX_VRAMCNT_A = GX_VRAMCNT(3, 0);
    reg_GX_VRAMCNT_E = GX_VRAMCNT(3, 0);
    reg_G3X_CLEAR_DEPTH = 0x7fff;
    PbW2_TryDmaCopy32(texels, (void *)HW_LCDC_VRAM_A, sizeof texels);
    PbW2_TryDmaCopy32(palette, (void *)HW_LCDC_VRAM_E, sizeof palette);
    cmd(G3OP_TEXIMAGE_PARAM, GX_TEXFMT_PLTT16 << 26);
    triangle(0x7fff, 0);
    cmd(0x50, 0);
    PbW2_G3RasterCapture(pixels);
    if (pixels[center] != (0x8000 | red)) return false;

    PbW2_G3RasterDeferSwap(true);
    triangle(0x7fff, 0);
    cmd(0x50, 0);
    PbW2_G3RasterCapture(pixels);
    if (s_gpuFrames != before + 1 || pixels[center] != (0x8000 | red)) return false;
    palette[1] = green;
    PbW2_TryDmaCopy32(palette, (void *)HW_LCDC_VRAM_E, sizeof palette);
    PbW2_G3RasterDeferSwap(false);
    PbW2_G3RasterCapture(pixels);
    if (pixels[center] != (0x8000 | green)) return false;

    PbW2_G3RasterDeferSwap(true);
    triangle(0x7fff, 0);
    cmd(0x50, 0);
    reg_GX_VRAMCNT_E = 0;
    reg_GX_VRAMCNT_F = GX_VRAMCNT(3, 0);
    palette[1] = blue;
    PbW2_TryDmaCopy32(palette, (void *)HW_LCDC_VRAM_F, sizeof palette);
    PbW2_G3RasterDeferSwap(false);
    PbW2_G3RasterCapture(pixels);
    if (pixels[center] != (0x8000 | blue)) return false;

    PbW2_G3RasterDeferSwap(true);
    triangle(0x7fff, -2048);
    reg_GX_DISPCAPCNT = REG_GX_DISPCAPCNT_E_MASK;
    cmd(0x50, 0);
    bool captureReady = s_gpuFrames == before + 4;
    PbW2_G3RasterDeferSwap(false);
    return captureReady;
}

static unsigned s_textureAllocations;

bool __real_C3D_TexInitWithParams(C3D_Tex *texture, C3D_TexCube *cube, C3D_TexInitParams params);

bool __wrap_C3D_TexInitWithParams(C3D_Tex *texture, C3D_TexCube *cube, C3D_TexInitParams params) {
    ++s_textureAllocations;
    return __real_C3D_TexInitWithParams(texture, cube, params);
}

static uint32_t test_texel(const void *source, unsigned x, unsigned y) {
    (void)x;
    (void)y;
    return *(const uint32_t *)source;
}

/* Alternating polygon IDs force one batch per triangle. A single ID
 * fills the vertex buffer while using only one batch per picture. */
static bool check_mid_capacity(unsigned triangles, bool alternateIds, bool expectMid) {
    PicaVertex vertices[3] = {0};
    if (!PbW2_PicaBegin(0)) return false;
    for (unsigned picture = 0; picture < 2; ++picture) {
        for (unsigned i = 0; i < triangles; ++i) {
            unsigned id = alternateIds ? 1 + (i & 1) : 1;
            if (!PbW2_PicaTriangle(vertices, -1, PICA_ALPHA_VISIBLE, false, id, true)) return false;
        }
        if (picture == 0 && PbW2_PicaFinishMid(true) != expectMid) return false;
    }
    return true;
}

static bool check_texture_tag_collision(void) {
    uint32_t color = 0xff0000ff;
    PicaTexture a = { .width = 8, .height = 8, .source = &color, .texel = test_texel };
    PicaTexture b = a;
    /* Swapping these two fields preserves their XOR in key_tag. */
    a.key.param = b.key.palette = 1;
    a.key.palette = b.key.param = 2;
    PbW2_PicaInvalidate();
    if (!PbW2_PicaBegin(0)) return false;
    int first = PbW2_PicaUpload(&a);
    int second = PbW2_PicaUpload(&b);
    return first >= 0 && second >= 0 && first != second &&
           PbW2_PicaUpload(&a) == first && PbW2_PicaUpload(&b) == second;
}

static int s_evictStep;
static unsigned s_evictInfo[3];
static bool check_pica_storage_eviction(void) {
    s_evictStep = 0;
    uint32_t color = 0xff0000ff;
    PicaTexture texture = { .width = 8, .height = 8, .source = &color, .texel = test_texel };
    PbW2_PicaInvalidate();
    if (!PbW2_PicaBegin(0)) return (s_evictStep = 1, false);
    for (unsigned i = 0; i < PbW2_PicaTextureSlots(); ++i) {
        texture.key.param = 0x10000000 | i;
        if (PbW2_PicaUpload(&texture) < 0) return (s_evictStep = 2, false);
    }
    unsigned allocations = s_textureAllocations;
    texture.key.param++;
    if (PbW2_PicaUpload(&texture) >= 0) return (s_evictStep = 3, false); /* Every slot is pinned this frame. */

    if (!PbW2_PicaBegin(0)) return (s_evictStep = 4, false);
    color = 0x0000ff80;
    int slot = PbW2_PicaUpload(&texture);
    /* The victim is deleted and re-initialised, never overwritten in place:
     * exactly one fresh allocation, holding the new texture's data. */
    if (slot < 0 || PbW2_PicaTextureAlpha(slot) != PICA_TEX_ALPHA_FRACTIONAL ||
        s_textureAllocations != allocations + 1) return (s_evictStep = 5, false);

    /* A zone change keeps the cache resident (Build 30: the game's keys
     * carry content hashes, so an unchanged key is a proven hit). */
    PbW2_G3RasterInvalidateZone();
    if (!PbW2_PicaBegin(0)) return (s_evictStep = 6, false);
    if (PbW2_PicaUpload(&texture) != slot || s_textureAllocations != allocations + 1)
        return (s_evictStep = 7, false);

    /* The full invalidation evicts everything: the same key re-uploads
     * into a freshly initialised texture with the new contents. */
    PbW2_PicaInvalidate();
    if (!PbW2_PicaBegin(0)) return (s_evictStep = 8, false);
    color = 0xff0000ff;
    slot = PbW2_PicaUpload(&texture);
    s_evictInfo[0] = (unsigned)slot;
    s_evictInfo[1] = slot >= 0 ? (unsigned)PbW2_PicaTextureAlpha(slot) : 99u;
    s_evictInfo[2] = s_textureAllocations - allocations;
    s_evictStep = 99;
    return slot >= 0 && PbW2_PicaTextureAlpha(slot) == PICA_TEX_ALPHA_OPAQUE &&
           s_textureAllocations == allocations + 2;
}

static bool check_pinned_native_frame(void) {
    unsigned center = 120 * PBW2_NATIVE_TOP_WIDTH + 200;
    memset(pbw2_io, 0, sizeof pbw2_io);
    PbW2_G3InterceptInit();
    PBW2_VU16(0x04000304) = 0x8000;
    reg_G3X_CLEAR_DEPTH = 0x7fff;
    PbW2_G3SetWide(true);
    PbW2_PicaSetOptions(true, false);
    triangle(GX_RGB(31, 0, 0), 0);
    cmd(0x50, 0);

    const u16 *held;
    PbW2_G3RasterComposite(pixels, NULL, NULL, NULL, NULL, 0, &held, NULL, 0);
    if (!held) return false;
    triangle(GX_RGB(0, 31, 0), 0);
    cmd(0x50, 0);
    triangle(GX_RGB(0, 0, 31), 0);
    cmd(0x50, 0);
    bool correct = held[center] == 0x801f;
    PbW2_G3ReleaseNative();

    const u16 *latest;
    PbW2_G3RasterComposite(pixels, NULL, NULL, NULL, NULL, 0, &latest, NULL, 0);
    correct = correct && latest && latest[center] == 0xfc00;
    if (latest) PbW2_G3ReleaseNative();
    PbW2_G3SetWide(false);
    return correct;
}

static bool check_clipped_objs(void) {
    memset(pbw2_io, 0, sizeof pbw2_io);
    PbW2_VramHostInit();
    PBW2_VU16(0x04000304) = 0x8000;
    reg_GX_DISPCNT = (1u << REG_GX_DISPCNT_MODE_SHIFT) | 0x1010u;
    u16 *oam = PbW2_VramMap((void *)HW_OAM);
    for (unsigned i = 0; i < 128; ++i) oam[4 * i] = 0x0200;
    u8 *tiles = PbW2_VramMap((void *)HW_OBJ_VRAM);
    u16 *palette = PbW2_VramMap((void *)HW_OBJ_PLTT);
    palette[1] = GX_RGB(31, 0, 0);
    palette[2] = GX_RGB(0, 31, 0);
    tiles[2 * 4 + 2] = 0x10; /* Flipped source (5,2) at LCD position (0,0). */
    memset(tiles + 32, 0x22, 32);
    oam[0] = 254;
    oam[1] = 510 | 0x1000;
    oam[2] = 0;
    oam[4] = 254;
    oam[5] = 510;
    oam[6] = 1;
    PbW2_ComposeScreens(pixels, NULL);
    return pixels[0] == 0xf800 && pixels[1] == 0x07c0 &&
           pixels[5 * 256 + 5] == 0x07c0 && !pixels[6 * 256] && !pixels[6];
}

static bool check_obj_tile_rows(void) {
    u16 *oam = PbW2_VramMap((void *)HW_OAM);
    u8 *tiles = PbW2_VramMap((void *)HW_OBJ_VRAM);
    u16 *palette = PbW2_VramMap((void *)HW_OBJ_PLTT);
    u16 *bgPalette = PbW2_VramMap((void *)HW_BG_PLTT);
    bgPalette[0] = 0;
    for (unsigned i = 0; i < 128; ++i) oam[4 * i] = 0x0200;
    for (unsigned i = 0; i < 256; ++i) palette[i] = i * 113u;
    for (unsigned i = 0; i < 2048; ++i) tiles[i] = ((i / 8) % 3) ? i * 19u : 0;
    for (unsigned dim = 0; dim < 2; ++dim) {
        reg_GX_DISPCNT = (1u << 16) | 0x1000 | (dim << 4);
        for (unsigned depth = 0; depth < 2; ++depth) {
            for (unsigned flip = 0; flip < 4; ++flip) {
                oam[0] = 253 | (depth << 13);
                oam[1] = 509 | (1u << 14) | (flip << 12);
                oam[2] = 2u << 12;
                PbW2_ComposeScreens(pixels, NULL);
                for (int y = 0; y < 16; ++y) {
                    for (int x = 0; x < 16; ++x) {
                        unsigned px = (flip & 1) ? 15 - (x + 3) : x + 3;
                        unsigned py = (flip & 2) ? 15 - (y + 3) : y + 3;
                        unsigned ci = 0;
                        if (x < 13 && y < 13) {
                            unsigned size = depth ? 64 : 32;
                            unsigned tile = (py / 8) * (dim ? 2 * size : 1024) + (px / 8) * size;
                            unsigned ix = (py % 8) * 8 + px % 8;
                            ci = depth ? tiles[tile + ix] : (tiles[tile + ix / 2] >> (4 * (ix % 2))) & 15;
                        }
                        u16 color = ci ? palette[depth ? ci : 32 + ci] : 0;
                        u16 expected = ((color & 31) << 11) | ((color & 0x3e0) << 1) | ((color >> 10) & 31);
                        if (expected != pixels[y * 256 + x]) return false;
                    }
                }
            }
        }
    }
    return true;
}

static bool check_sub_cache(void) {
    static u16 bottom[256 * 192];
    static u32 ink[256 * 192];
    u8 glyphPixels[32] = {0x01};
    u8 windowPixels[32] = {0x22};
    GFLBitmap glyph = {glyphPixels, 8, 8, 32, GFL_BITMAP_WRAPPED};
    GFLBitmap window = {windowPixels, 8, 8, 32, GFL_BITMAP_WRAPPED};
    memset(pbw2_io, 0, sizeof pbw2_io);
    PbW2_VramHostInit();
    PBW2_VU16(0x04000304) = 0x8000;
    PBW2_VU32(0x04001000) = (1u << REG_GX_DISPCNT_MODE_SHIFT) | 0x1010u | 0x100u;
    PBW2_VU16(0x04001008) = 2u << REG_G2_BG0CNT_SCREENBASE_SHIFT;

    u16 *oam = PbW2_VramMap((void *)HW_DB_OAM);
    for (unsigned i = 0; i < 128; ++i) oam[i * 4] = 0x0200;
    u8 *vram = PbW2_VramMap((void *)HW_DB_BG_VRAM);
    u16 *map = (u16 *)(vram + 0x1000);
    map[0] = 1;
    u16 *palette = PbW2_VramMap((void *)HW_DB_BG_PLTT);
    palette[1] = GX_RGB(31, 0, 0);
    palette[2] = GX_RGB(0, 31, 0);
    vram[32] = 0x21;
    PbW2_ComposeScreensWithText(NULL, bottom, NULL, ink);
    if (bottom[0] != 0xf800 || ink[0]) return false;
    PbW2_ComposeScreensWithText(NULL, bottom, NULL, ink);

    /* Glyph metadata can change while the displayed VRAM bytes stay identical. */
    PbW2_TextMarkGlyph(&window, &glyph, 0, 0, 8, 8);
    windowPixels[0] = 0x21;
    PbW2_TextUpload(&window, vram, 1, sizeof windowPixels);
    PbW2_ComposeScreensWithText(NULL, bottom, NULL, ink);
    if (bottom[0] != 0xf800 || !(ink[0] & PBW2_TEXT_NATIVE)) return false;
    PbW2_ComposeScreensWithText(NULL, bottom, NULL, ink);

    vram[32] = 0x22; /* Direct VRAM mutation must invalidate cached pixels. */
    PbW2_ComposeScreensWithText(NULL, bottom, NULL, ink);
    if (bottom[0] != 0x07c0 || ink[0]) return false;

    u8 *obj = PbW2_VramMap((void *)HW_DB_OBJ_VRAM);
    u16 *objPalette = PbW2_VramMap((void *)HW_DB_OBJ_PLTT);
    objPalette[1] = GX_RGB(0, 0, 31);
    obj[0] = 0x11;
    oam[0] = 0;
    PbW2_ComposeScreensWithText(NULL, bottom, NULL, ink);
    PbW2_TextForgetBitmap(&window);
    return bottom[0] == 0x001f;
}

static bool check_frame_reuse(void) {
    const unsigned center = 96 * 256 + 128;
    const u16 red[] = {0, GX_RGB(31, 0, 0)};
    const u16 blue[] = {0, GX_RGB(0, 0, 31)};
    memset(pbw2_io, 0, sizeof pbw2_io);
    PbW2_VramHostInit();
    PbW2_G3InterceptInit();
    PbW2_PicaSetOptions(true, false);
    reg_GX_VRAMCNT_A = GX_VRAMCNT(3, 0);
    reg_GX_VRAMCNT_E = GX_VRAMCNT(3, 0);
    reg_G3X_CLEAR_DEPTH = 0x7fff;
    memset(PbW2_VramMap((void *)HW_LCDC_VRAM_A), 0x11, 32);
    PbW2_VramNoteLcdcWrite(HW_LCDC_VRAM_A, 32);
    if (!PbW2_TryDmaCopy32(red, (void *)HW_LCDC_VRAM_E, sizeof red)) return false;
    cmd(G3OP_TEXIMAGE_PARAM, GX_TEXFMT_PLTT16 << 26);
    unsigned before = s_gpuFrames;
    for (unsigned i = 0; i < 8; ++i) {
        triangle(0x7fff, 0);
        cmd(0x50, 0);
        PbW2_G3RasterCapture(pixels);
        if (pixels[center] != 0x801f) return false;
    }
    if (s_gpuFrames != before + 1) return false;

    if (!PbW2_TryDmaCopy32(blue, (void *)HW_LCDC_VRAM_E, sizeof blue)) return false;
    triangle(0x7fff, 0);
    cmd(0x50, 0);
    PbW2_G3RasterCapture(pixels);
    if (s_gpuFrames != before + 2 || pixels[center] != 0xfc00) return false;

    /* A software frame replaces the published image, invalidating reuse. */
    PbW2_PicaSetOptions(false, false);
    triangle(0x7fff, 0);
    cmd(0x50, 0);
    PbW2_PicaSetOptions(true, false);
    triangle(0x7fff, 0);
    cmd(0x50, 0);
    PbW2_G3RasterCapture(pixels);
    if (s_gpuFrames != before + 3 || pixels[center] != 0xfc00) return false;

    reg_G3X_CLEAR_COLOR = (31u << 16) | GX_RGB(0, 31, 0);
    triangle(0x7fff, 0);
    cmd(0x50, 0);
    PbW2_G3RasterCapture(pixels);
    return s_gpuFrames == before + 4 && pixels[0] == 0x83e0;
}

static const char *check_buffer_depth(bool gpu, bool edges) {
    PbW2_PicaSetOptions(gpu, false);
    memset(pbw2_io, 0, sizeof pbw2_io);
    PbW2_G3InterceptInit();
    if (edges) reg_G3X_DISP3DCNT = REG_G3X_DISP3DCNT_EME_MASK;
    const unsigned before = s_gpuFrames;
    const unsigned center = 96 * 256 + 128;
    G3_MtxMode(GX_MTXMODE_PROJECTION);
    const u32 red[] = {
        FX32_ONE, 0, 0, 0, 0, FX32_ONE, 0, 0,
        0, 0, FX32_ONE, 0, 0, 0, FX32_ONE / 2, FX32_ONE,
    };
    const u32 green[] = {
        2 * FX32_ONE, 0, 0, 0, 0, 2 * FX32_ONE, 0, 0,
        0, 0, FX32_ONE, 0, 0, 0, (u32)-FX32_ONE, 2 * FX32_ONE,
    };
    for (unsigned i = 0; i < 3; ++i) {
        PbW2_G3RasterSetWBuffer(i != 0);
        reg_G3X_CLEAR_DEPTH = i == 2 ? 6 : 0x7fff;
        PbW2_G3Command(G3OP_MTX_LOAD_4x4, red);
        triangle(GX_RGB(31, 0, 0), 0);
        PbW2_G3Command(G3OP_MTX_LOAD_4x4, green);
        triangle(GX_RGB(0, 31, 0), 0);
        cmd(0x50, i == 0 ? GX_BUFFERMODE_Z << 1 : GX_BUFFERMODE_W << 1);
        PbW2_G3RasterCapture(pixels);
        const u16 expected[] = {0x8000 | GX_RGB(0, 31, 0), 0x8000 | GX_RGB(31, 0, 0), 0};
        if (pixels[center] != expected[i]) return i == 0 ? "Z order" : i == 1 ? "W order" : "W clear depth";
    }
    const u32 sloped[] = {
        FX32_ONE, 0, 0, FX32_ONE, 0, FX32_ONE, 0, 0,
        0, 0, FX32_ONE, 0, 0, 0, 0, 2 * FX32_ONE,
    };
    reg_G3X_CLEAR_DEPTH = 0x7fff;
    PbW2_G3Command(G3OP_MTX_LOAD_4x4, green);
    triangle(GX_RGB(0, 31, 0), 0);
    PbW2_G3Command(G3OP_MTX_LOAD_4x4, sloped);
    triangle(GX_RGB(31, 0, 0), 0);
    cmd(0x50, GX_BUFFERMODE_W << 1);
    PbW2_G3RasterCapture(pixels);
    if (pixels[center - 6] != (0x8000 | GX_RGB(31, 0, 0)) ||
        pixels[center + 6] != (0x8000 | GX_RGB(0, 31, 0))) return "interpolated W depth";

    if (gpu && !edges) {
        /* A fractional decal is rejected after the GPU batch is collected. */
        PbW2_G3RasterSetWBuffer(false);
        reg_GX_VRAMCNT_A = GX_VRAMCNT(3, 0);
        reg_GX_VRAMCNT_E = GX_VRAMCNT(3, 0);
        u8 *tiles = PbW2_VramMap((void *)HW_LCDC_VRAM_A);
        u16 *palette = PbW2_VramMap((void *)HW_LCDC_VRAM_E);
        memset(tiles, (15u << 3) | 1, 64);
        palette[1] = GX_RGB(31, 0, 0);
        PbW2_VramNoteLcdcWrite(HW_LCDC_VRAM_A, 64);
        PbW2_VramNoteLcdcWrite(HW_LCDC_VRAM_E, 4);

        PbW2_G3Command(G3OP_MTX_LOAD_4x4, green);
        triangle(GX_RGB(0, 31, 0), 0);
        PbW2_G3Command(G3OP_MTX_LOAD_4x4, red);
        cmd(G3OP_POLYGON_ATTR, (31u << 16) | (3u << 6) | (GX_POLYGONMODE_DECAL << 4));
        cmd(G3OP_TEXIMAGE_PARAM, GX_TEXFMT_A5I3 << 26);
        triangle(GX_RGB(31, 0, 0), 0);
        cmd(0x50, GX_BUFFERMODE_W << 1);
        PbW2_G3RasterCapture(pixels);
        if (pixels[center] != (0x8000 | GX_RGB(30, 0, 0))) return "W depth on batch fallback";
    }
    return s_gpuFrames == before + (gpu && !edges ? 4 : 0) ? NULL : "GPU frame count";
}

/* GX fast paths (gx_fast, grok/mega-perf-3). Two checks:
 * 1. g3_fx64_to_float_scaled against the real __aeabi_l2f on the ARM11:
 *    4M random 64-bit sums of every magnitude, bit for bit.
 * 2. Random GX streams - matrix stacks with STORE / RESTORE / PUSH / POP,
 *    lights, materials, repeated normals, textures, every primitive kind -
 *    packed into FIFO sends cut at random points, rendered once with
 *    gx_fast off and once on. Every frame must match pixel for pixel,
 *    the self-check (PBW2_G3_SELFCHECK: each fast result re-derived by
 *    its reference) must count no disagreement, and every fast path
 *    must have been taken. */
static u64 s_fuzz;
static u32 fuzz32(void) {
    s_fuzz ^= s_fuzz << 13; s_fuzz ^= s_fuzz >> 7; s_fuzz ^= s_fuzz << 17;
    return (u32)(s_fuzz >> 16);
}
static u64 fuzz64(void) { return ((u64)fuzz32() << 32) | fuzz32(); }

static bool check_fast_float(void) {
    s_fuzz = 0x2545f4914f6cdd1dull;
    for (unsigned i = 0; i < 4000000; ++i) {
        s64 v = (s64)(fuzz64() >> (fuzz32() & 63));
        if (fuzz32() & 1) v = -v;
        if (i < 64) v = (s64)1 << i;
        float ref = (float)v * (1.0f / (FX32_ONE * FX32_ONE));
        float got = g3_fx64_to_float_scaled(v);
        if (memcmp(&ref, &got, sizeof ref)) return false;
    }
    return true;
}

enum { FUZZ_WORDS = 1 << 15, FUZZ_FRAMES = 24 };
static u32 s_fuzzList[FUZZ_WORDS];
static unsigned s_fuzzLen;
static u32 s_fuzzHash[FUZZ_FRAMES];
static unsigned long s_fuzzDrawn; /* non-zero pixels compared, proof the frames hold geometry */
static unsigned s_fuzzGroup, s_fuzzGroupAt;

static const u8 kFuzzArgs[0x73] = {
    [0x10] = 1, [0x12] = 1, [0x13] = 1, [0x14] = 1,
    [0x16] = 16, [0x17] = 12, [0x18] = 16, [0x19] = 12, [0x1a] = 9, [0x1b] = 3, [0x1c] = 3,
    [0x20] = 1, [0x21] = 1, [0x22] = 1, [0x23] = 2, [0x24] = 1, [0x25] = 1,
    [0x26] = 1, [0x27] = 1, [0x28] = 1, [0x29] = 1, [0x2a] = 1, [0x2b] = 1,
    [0x30] = 1, [0x31] = 1, [0x32] = 1, [0x33] = 1, [0x34] = 32, [0x40] = 1,
    [0x50] = 1, [0x60] = 1, [0x70] = 3, [0x71] = 2, [0x72] = 1,
};

/* Appends one command to the packed list: up to four opcodes share a
 * word, a group closes at random (the rest of its opcodes stay NOP). */
static void fuzz_cmd(u32 op, const u32 *args) {
    if (s_fuzzGroup == 0 || s_fuzzGroup == 4 || fuzz32() % 3 == 0) {
        s_fuzzGroupAt = s_fuzzLen++;
        s_fuzzList[s_fuzzGroupAt] = 0;
        s_fuzzGroup = 0;
    }
    s_fuzzList[s_fuzzGroupAt] |= op << (8 * s_fuzzGroup++);
    for (unsigned i = 0; i < kFuzzArgs[op]; ++i) s_fuzzList[s_fuzzLen++] = args[i];
}
static void fuzz_cmd1(u32 op, u32 a) { fuzz_cmd(op, &a); }

static fx32 fuzz_fx(int range) { return (fx32)(fuzz32() % (2u * range + 1)) - range; }

static void fuzz_matrix(unsigned mode) {
    u32 a[16] = {0};
    unsigned kind = fuzz32() % 7;
    if (kind == 0) { fuzz_cmd(0x15, NULL); return; }
    if (kind == 1 || kind == 2) { /* scale / translate */
        for (unsigned i = 0; i < 3; ++i) a[i] = kind == 1 ? FX32_ONE + fuzz_fx(1024) : fuzz_fx(1536);
        fuzz_cmd(kind == 1 ? 0x1b : 0x1c, a);
        return;
    }
    unsigned op = (u32[]){0x16, 0x17, 0x18, 0x19, 0x1a}[fuzz32() % 5];
    unsigned n = kFuzzArgs[op];
    for (unsigned i = 0; i < n; ++i) a[i] = fuzz_fx(1024);
    /* Near-identity rotation part keeps geometry on screen. */
    unsigned cols = (op == 0x16 || op == 0x18) ? 4 : 3;
    for (unsigned d = 0; d < 3; ++d) a[d * cols + d] += FX32_ONE;
    if (cols == 4) {
        a[15] = FX32_ONE;
        if (mode != GX_MTXMODE_PROJECTION) a[3] = a[7] = a[11] = 0;
    }
    fuzz_cmd(op, a);
}

/* Recently sent full vertices, resent now and then the way shared
 * corners are (the clip-vertex memo's hits). Reset per fuzz run so the
 * reference and fast runs see the same stream. */
static u32 recent[8][2];
static unsigned recentCount;
static void fuzz_vertex(void) {
    u32 a[2];
    unsigned kind = fuzz32() % 8;
    s16 x = fuzz_fx(3000), y = fuzz_fx(3000), z = fuzz_fx(2000);
    if (kind < 2 && recentCount) {
        unsigned pick = fuzz32() % (recentCount < 8 ? recentCount : 8);
        fuzz_cmd(0x23, recent[pick]);
    } else if (kind < 5) {
        a[0] = (u16)x | ((u32)(u16)y << 16); a[1] = (u16)z; fuzz_cmd(0x23, a);
        recent[recentCount++ & 7][0] = a[0];
        recent[(recentCount - 1) & 7][1] = a[1];
    }
    else if (kind == 5) fuzz_cmd1(0x24, ((x >> 6) & 1023) | (((y >> 6) & 1023) << 10) | (((z >> 6) & 1023) << 20));
    else if (kind == 6) fuzz_cmd1(0x25, (u16)x | ((u32)(u16)y << 16));
    else fuzz_cmd1(0x28, (fuzz32() & 0x3fffffff));
}

static void fuzz_viewport(void) {
    unsigned x0 = fuzz32() % 64, y0 = fuzz32() % 48;
    unsigned x1 = fuzz32() % 4 ? 255 - fuzz32() % 64 : 255, y1 = fuzz32() % 4 ? 191 - fuzz32() % 48 : 191;
    fuzz_cmd1(0x60, x0 | (y0 << 8) | (x1 << 16) | (y1 << 24));
}

static u32 fuzz_normal(void) {
    static const u32 normals[] = { 0x000001ff, 0x0007fc00, 0x1ff00000, 0x2ff7fdff, 0x15a56a5a };
    return fuzz32() % 3 ? normals[fuzz32() % 5] : fuzz32() & 0x3fffffff;
}

static void fuzz_frame(void) {
    fuzz_cmd1(0x10, GX_MTXMODE_PROJECTION);
    fuzz_cmd(0x15, NULL);
    if (fuzz32() & 1) fuzz_matrix(GX_MTXMODE_PROJECTION);
    if (fuzz32() % 4 == 0) fuzz_cmd(0x11, NULL);
    fuzz_cmd1(0x10, GX_MTXMODE_POSITION_VECTOR);
    fuzz_cmd(0x15, NULL);
    /* A small bone set stored in slots, as skinned models do. */
    unsigned bones = 1 + fuzz32() % 6;
    for (unsigned b = 0; b < bones; ++b) {
        fuzz_matrix(GX_MTXMODE_POSITION_VECTOR);
        if (fuzz32() & 1) fuzz_cmd1(0x13, b + 1);
        else { fuzz_cmd(0x11, NULL); }
    }
    for (unsigned l = 0; l < 4; ++l) {
        fuzz_cmd1(0x32, (l << 30) | (fuzz32() & 0x3fffffff));
        fuzz_cmd1(0x33, (l << 30) | (fuzz32() & 0x7fff));
    }
    unsigned draws = 4 + fuzz32() % 10;
    for (unsigned d = 0; d < draws; ++d) {
        unsigned r = fuzz32() % 10;
        if (r < 4) fuzz_cmd1(0x14, 1 + fuzz32() % bones);
        else if (r < 5) fuzz_cmd1(0x12, fuzz32() % 3);
        else if (r < 6) fuzz_matrix(fuzz32() & 1 ? GX_MTXMODE_POSITION : GX_MTXMODE_POSITION_VECTOR);
        else if (r < 7) { fuzz_cmd1(0x10, GX_MTXMODE_PROJECTION); fuzz_cmd1(0x12, 1); fuzz_cmd1(0x10, GX_MTXMODE_POSITION_VECTOR); }
        if (fuzz32() % 3 == 0) fuzz_cmd1(0x30, fuzz32() & 0xffff7fff);
        if (fuzz32() % 4 == 0) fuzz_cmd1(0x31, fuzz32());
        if (fuzz32() % 8 == 0) { u32 t[32]; for (unsigned i = 0; i < 32; ++i) t[i] = fuzz32(); fuzz_cmd(0x34, t); }
        if (fuzz32() % 6 == 0) fuzz_cmd1(0x32, ((fuzz32() & 3) << 30) | (fuzz32() & 0x3fffffff));
        u32 lights = fuzz32() % 4 ? 1 + fuzz32() % 15 : 0;
        u32 alpha = fuzz32() % 5 ? 31 : 8 + fuzz32() % 20;
        fuzz_cmd1(0x29, lights | (3u << 6) | (alpha << 16) | ((u32)(fuzz32() % 8 == 0) << 4));
        u32 tex = 0;
        switch (fuzz32() % 4) {
        case 1: tex = (GX_TEXFMT_PLTT16 << 26) | (1u << 20) | (1u << 23); break;
        case 2: tex = (GX_TEXFMT_PLTT16 << 26) | (2u << 20) | (2u << 23) | 8; break;
        case 3: tex = (GX_TEXFMT_A5I3 << 26) | (1u << 20) | (1u << 23) | 16; break;
        }
        fuzz_cmd1(0x2a, tex);
        fuzz_cmd1(0x2b, fuzz32() % 2);
        /* Viewport changes (the strip screen cache's key), now and then
         * also between a primitive's vertices. */
        if (fuzz32() % 5 == 0) fuzz_viewport();
        unsigned prim = fuzz32() % 4;
        fuzz_cmd1(0x40, prim);
        unsigned verts = (prim == 1 || prim == 3) ? 4 + 2 * (fuzz32() % 4) : 3 + fuzz32() % 6;
        u32 normal = fuzz_normal();
        for (unsigned v = 0; v < verts; ++v) {
            if (fuzz32() % 4 == 0) fuzz_cmd1(0x14, 1 + fuzz32() % bones);
            if (lights && fuzz32() % 4) {
                if (fuzz32() % 3 == 0) normal = fuzz_normal();
                fuzz_cmd1(0x21, normal);
            } else if (fuzz32() % 3 == 0) {
                fuzz_cmd1(0x20, fuzz32() & 0x7fff);
            }
            if (tex) fuzz_cmd1(0x22, (fuzz32() & 0x00ff00ff));
            if (fuzz32() % 24 == 0) fuzz_viewport();
            fuzz_vertex();
        }
        fuzz_cmd(0x41, NULL);
    }
    fuzz_cmd1(0x50, 0);
}

static unsigned fuzz_run(bool gpu, bool fast, u32 seed) {
    recentCount = 0;
    memset(pbw2_io, 0, sizeof pbw2_io);
    PbW2_VramHostInit();
    PbW2_G3InterceptInit();
    PbW2_PicaSetOptions(gpu, false);
    PbW2_G3SetFastPaths(fast);
    reg_GX_VRAMCNT_A = GX_VRAMCNT(3, 0);
    reg_GX_VRAMCNT_E = GX_VRAMCNT(3, 0);
    reg_G3X_CLEAR_DEPTH = 0x7fff;
    reg_G3X_DISP3DCNT = REG_G3X_DISP3DCNT_ABE_MASK | REG_G3X_DISP3DCNT_TME_MASK;
    u8 *tiles = PbW2_VramMap((void *)HW_LCDC_VRAM_A);
    u16 *pal = PbW2_VramMap((void *)HW_LCDC_VRAM_E);
    s_fuzz = 0x9e3779b97f4a7c15ull ^ seed;
    for (unsigned i = 0; i < 4096; ++i) tiles[i] = fuzz32();
    for (unsigned i = 0; i < 64; ++i) pal[i] = fuzz32() & 0x7fff;
    PbW2_VramNoteLcdcWrite(HW_LCDC_VRAM_A, 4096);
    PbW2_VramNoteLcdcWrite(HW_LCDC_VRAM_E, 128);
    for (unsigned f = 0; f < FUZZ_FRAMES; ++f) {
        s_fuzzLen = 0;
        s_fuzzGroup = 0;
        fuzz_frame();
        /* Random send cuts, mid-packet included. */
        for (unsigned i = 0; i < s_fuzzLen;) {
            unsigned len = 1 + fuzz32() % (f & 1 ? 6 : 300);
            if (len > s_fuzzLen - i) len = s_fuzzLen - i;
            PbW2_G3RecordFifo(s_fuzzList + i, len);
            i += len;
        }
        PbW2_G3RasterCapture(pixels);
        u32 h = 2166136261u;
        for (unsigned i = 0; i < 256 * 192; ++i) {
            h = (h ^ pixels[i]) * 16777619u;
            s_fuzzDrawn += fast && (pixels[i] & 0x7fff);
        }
        if (!fast) s_fuzzHash[f] = h;
        else if (s_fuzzHash[f] != h) return f + 1;
    }
    return 0;
}

static const char *check_fast_paths(bool gpu, char *detail, size_t size) {
    PbW2_G3SelfCheckFails = PbW2_G3SelfCheckRuns = 0;
    s_fuzzDrawn = 0;
    PbW2_G3ProfCounters before = PbW2_G3Prof;
    for (u32 seed = 1; seed <= 12; ++seed) {
        fuzz_run(gpu, false, seed);
        unsigned bad = fuzz_run(gpu, true, seed);
        if (bad) {
            snprintf(detail, size, "seed %lu frame %u differs", (unsigned long)seed, bad - 1);
            PbW2_G3SetFastPaths(true);
            return detail;
        }
    }
    PbW2_G3SetFastPaths(true);
    const PbW2_G3ProfCounters *now = &PbW2_G3Prof;
    snprintf(detail, size,
             "%lu drawn pixels equal; self-checks %u, disagreements %u; packets %lu clip %lu lit %lu material %lu "
             "screen %lu vtx %lu",
             s_fuzzDrawn, PbW2_G3SelfCheckRuns, PbW2_G3SelfCheckFails, (unsigned long)(now->fastPackets - before.fastPackets),
             (unsigned long)(now->fastClipHits - before.fastClipHits),
             (unsigned long)(now->fastLitHits - before.fastLitHits),
             (unsigned long)(now->fastMatHits - before.fastMatHits),
             (unsigned long)(now->fastScreenHits - before.fastScreenHits),
             (unsigned long)(now->fastVtxHits - before.fastVtxHits));
    if (PbW2_G3SelfCheckFails || s_fuzzDrawn < 10000) return detail;
    if (now->fastScreenHits == before.fastScreenHits || now->fastVtxHits == before.fastVtxHits) return detail;
    if (now->fastPackets == before.fastPackets || now->fastClipHits == before.fastClipHits ||
        now->fastLitHits == before.fastLitHits || (gpu && now->fastMatHits == before.fastMatHits))
        return detail;
    return NULL;
}

/* GPU compositor stage 1 groundwork (gc_atlas.h): random engine states,
 * every text BG turned into atlas quads and drawn by the reference quad
 * raster, must equal compose_text_bg's pixels for that layer. */
static GcAtlas s_atlas;
static GcQuad s_quads[GC_QUADS_MAX];
static u16 s_refLayer[256 * 192], s_quadLayer[256 * 192];

static const char *check_gc_atlas(char *detail, size_t size) {
    unsigned layers = 0, quadsTotal = 0, drawn = 0, overflow = 0;
    s_fuzz = 0x5851f42d4c957f2dull;
    for (unsigned state = 0; state < 160; ++state) {
        memset(pbw2_io, 0, sizeof pbw2_io);
        PbW2_VramHostInit();
        u8 *bgVram = PbW2_VramMap((void *)HW_BG_VRAM);
        u8 *subVram = PbW2_VramMap((void *)HW_DB_BG_VRAM);
        u16 *pltt = PbW2_VramMap((void *)HW_BG_PLTT);
        u16 *subPltt = PbW2_VramMap((void *)HW_DB_BG_PLTT);
        /* Sparse tile data (many transparent texels, some empty tiles). */
        for (unsigned i = 0; i < 0x30000; ++i) {
            u8 v = fuzz32() % 3 ? (u8)fuzz32() : 0;
            bgVram[i] = v;
            if (i < 0x20000) subVram[i] = v ^ 0x5a;
        }
        for (unsigned i = 0; i < 256; ++i) { pltt[i] = fuzz32() & 0x7fff; subPltt[i] = fuzz32() & 0x7fff; }
        for (int is_sub = 0; is_sub < 2; ++is_sub) {
            u8 *regs = pbw2_io + (is_sub ? 0x1000 : 0);
            u32 dc = (1u << 16) | (0xfu << 8); /* graphics display, BG mode 0, all BGs on */
            if (!is_sub && (fuzz32() & 1)) dc |= 1u << 3; /* BG0 = 3D: skipped by both */
            if (!is_sub) dc |= (fuzz32() % 2) << 24 | (fuzz32() % 2) << 27; /* char / screen 64K offsets */
            memcpy(regs, &dc, 4);
            for (int bg = 0; bg < 4; ++bg) {
                u16 cnt = (u16)(((fuzz32() % 4) << 14) | ((fuzz32() & 1) << 7) | ((fuzz32() % 4) << 2) |
                                ((8 + fuzz32() % 16) << 8));
                u16 hofs = fuzz32() & 0x1ff, vofs = fuzz32() & 0x1ff;
                memcpy(regs + 8 + bg * 2, &cnt, 2);
                memcpy(regs + 0x10 + bg * 4, &hofs, 2);
                memcpy(regs + 0x12 + bg * 4, &vofs, 2);
            }
            for (int bg = 0; bg < 4; ++bg) {
                GcTextBg layer;
                if (!PbW2_ComposeTextBgSource(regs, is_sub, bg, &layer)) return "text layer not recognised";
                for (unsigned i = 0; i < 256 * 192; ++i) s_refLayer[i] = s_quadLayer[i] = 0x1234;
                PbW2_ComposeTextBgReference(regs, is_sub, bg, s_refLayer);
                PbW2_GcAtlasReset(&s_atlas);
                int n = PbW2_GcBuildTextBg(&layer, &s_atlas, s_quads, GC_QUADS_MAX);
                if (n < 0) { ++overflow; continue; }
                PbW2_GcRasterQuads(&s_atlas, s_quads, (unsigned)n, s_quadLayer);
                if (memcmp(s_refLayer, s_quadLayer, sizeof s_refLayer)) {
                    snprintf(detail, size, "state %u engine %d BG%d differs", state, is_sub, bg);
                    return detail;
                }
                ++layers;
                quadsTotal += (unsigned)n;
                for (unsigned i = 0; i < 256 * 192; ++i) drawn += s_refLayer[i] != 0x1234;
            }
        }
    }
    snprintf(detail, size, "%u layers, %u quads, %u drawn pixels equal, %u atlas overflows", layers, quadsTotal, drawn,
             overflow);
    return drawn < 100000 ? detail : NULL;
}

/* GPU compositor stage 1 pass (g3_pica.c, grok/mega-perf-4): random
 * main-engine states with four prioritised text BGs. Reference: the
 * backdrop, then compose_text_bg for each enabled layer from the back
 * (priority 3, highest BG number first) to the front - the DS order for
 * text BGs. GPU: the same layers' atlas quads in the same order, drawn
 * by the PICA pass and read back. Every pixel must be equal. Map
 * entries use 64 tile numbers and four palette rows so four layers fit
 * one atlas. */
static GcQuad s_passQuads[4 * GC_QUADS_MAX];
static u16 s_passRef[256 * 192], s_passGpu[256 * 192];

static const char *check_gc_pica(char *detail, size_t size) {
    unsigned states = 0, quadsTotal = 0, differ = 0, skipped = 0;
    unsigned long covered = 0;
    s_fuzz = 0x2545f4914f6cdd1dull;
    for (unsigned state = 0; state < 48; ++state) {
        memset(pbw2_io, 0, sizeof pbw2_io);
        PbW2_VramHostInit();
        u8 *bgVram = PbW2_VramMap((void *)HW_BG_VRAM);
        u16 *pltt = PbW2_VramMap((void *)HW_BG_PLTT);
        for (unsigned i = 0; i < 0x30000; i += 2) {
            u16 v = fuzz32() % 3 ? (u16)(fuzz32() & 0x3c3f) : 0;
            memcpy(bgVram + i, &v, 2);
        }
        for (unsigned i = 0; i < 256; ++i) pltt[i] = fuzz32() & 0x7fff;
        u8 *regs = pbw2_io;
        u32 dc = (1u << 16) | ((fuzz32() & 0xfu) << 8);
        memcpy(regs, &dc, 4);
        for (int bg = 0; bg < 4; ++bg) {
            u16 cnt = (u16)(((fuzz32() % 4) << 14) | ((fuzz32() & 1) << 7) | ((fuzz32() % 4) << 2) |
                            ((8 + fuzz32() % 16) << 8) | (fuzz32() % 4));
            u16 hofs = fuzz32() & 0x1ff, vofs = fuzz32() & 0x1ff;
            memcpy(regs + 8 + bg * 2, &cnt, 2);
            memcpy(regs + 0x10 + bg * 4, &hofs, 2);
            memcpy(regs + 0x12 + bg * 4, &vofs, 2);
        }
        u16 backdrop = (u16)(fuzz32() & 0xffff);
        for (unsigned i = 0; i < 256 * 192; ++i) s_passRef[i] = backdrop;
        PbW2_GcAtlasReset(&s_atlas);
        unsigned count = 0;
        bool overflow = false;
        for (int prio = 3; prio >= 0 && !overflow; --prio) {
            for (int bg = 3; bg >= 0; --bg) {
                u16 cnt;
                memcpy(&cnt, regs + 8 + bg * 2, 2);
                if ((cnt & 3) != (unsigned)prio) continue;
                GcTextBg layer;
                if (!PbW2_ComposeTextBgSource(regs, 0, bg, &layer)) return "text layer not recognised";
                if (!layer.enabled) continue;
                PbW2_ComposeTextBgReference(regs, 0, bg, s_passRef);
                int n = PbW2_GcBuildTextBg(&layer, &s_atlas, s_passQuads + count, 4 * GC_QUADS_MAX - count);
                if (n < 0) { overflow = true; break; }
                count += (unsigned)n;
            }
        }
        if (overflow) { ++skipped; continue; }
        if (!PbW2_PicaGcCompose(&s_atlas, s_passQuads, count, backdrop, s_passGpu)) return "compose pass refused";
        for (unsigned i = 0; i < 256 * 192; ++i) {
            differ += s_passRef[i] != s_passGpu[i];
            covered += s_passRef[i] != backdrop;
        }
        if (differ) {
            unsigned first = 0;
            while (s_passRef[first] == s_passGpu[first]) ++first;
            snprintf(detail, size, "state %u: %u pixels differ, first (%u,%u) ref %04x gpu %04x", state, differ,
                     first % 256, first / 256, s_passRef[first], s_passGpu[first]);
            return detail;
        }
        ++states;
        quadsTotal += count;
    }
    snprintf(detail, size, "%u frames, %u quads, %lu layer pixels equal (all 49152 per frame compared), %u atlas overflows",
             states, quadsTotal, covered, skipped);
    return states >= 32 && covered > 500000 ? NULL : detail;
}

/* Random OAM for the OBJ checks: `live` ordinary OBJs (4bpp/8bpp, every
 * shape and size, flips, palette rows, random priority when prio < 0),
 * the rest disabled. Positions include partly offscreen and wrapped
 * coordinates. */
static void random_oam(unsigned live, int prio) {
    u16 *oam = PbW2_VramMap((void *)HW_OAM);
    for (unsigned i = 0; i < 128; ++i) {
        oam[4 * i] = 0x0200;
        oam[4 * i + 1] = oam[4 * i + 2] = 0;
    }
    for (unsigned n = 0; n < live; ++n) {
        unsigned i = fuzz32() % 128;
        unsigned shape = fuzz32() % 3, size = fuzz32() % 4;
        if (size == 3 && (fuzz32() & 1)) size = fuzz32() % 3; /* fewer 64-pixel OBJs */
        oam[4 * i] = (u16)((fuzz32() & 255) | (shape << 14) | ((fuzz32() % 3 == 0) << 13));
        oam[4 * i + 1] = (u16)((fuzz32() & 0x1ff) | ((fuzz32() & 3) << 12) | (size << 14));
        unsigned p = prio < 0 ? fuzz32() % 4 : (unsigned)prio;
        oam[4 * i + 2] = (u16)((fuzz32() % 384) | (p << 10) | ((fuzz32() & 15) << 12));
    }
}

/* GPU compositor stage 2 (grok/mega-perf-5), OBJs: random OBJ-only
 * main-engine states (1D and 2D mapping, 1D boundaries 32 and 64),
 * composed on the CPU (PbW2_ComposeScreens, the shipping path) and as
 * OBJ atlas quads (PbW2_GcBuildObjs, priorities 3 -> 0) drawn by the
 * PICA pass. Every pixel must be equal. */
static const char *check_gc_objs(char *detail, size_t size) {
    unsigned states = 0, quadsTotal = 0, skipped = 0;
    unsigned long covered = 0;
    s_fuzz = 0x9e3779b97f4a7c15ull;
    static GcObjScene scene;
    for (unsigned state = 0; state < 48; ++state) {
        memset(pbw2_io, 0, sizeof pbw2_io);
        PbW2_VramHostInit();
        PBW2_VU16(0x04000304) = 0x8000;
        unsigned dim = fuzz32() & 1;
        reg_GX_DISPCNT = (1u << 16) | 0x1000u | (dim << 4) | (dim ? (fuzz32() & 1) << REG_GX_DISPCNT_EXOBJ_SHIFT : 0);
        u8 *tiles = PbW2_VramMap((void *)HW_OBJ_VRAM);
        for (unsigned i = 0; i < 0x20000; ++i) tiles[i] = fuzz32() % 3 ? (u8)fuzz32() : 0;
        u16 *objPltt = PbW2_VramMap((void *)HW_OBJ_PLTT);
        u16 *bgPltt = PbW2_VramMap((void *)HW_BG_PLTT);
        for (unsigned i = 0; i < 256; ++i) objPltt[i] = fuzz32() & 0x7fff;
        bgPltt[0] = fuzz32() & 0x7fff;
        random_oam(30 + fuzz32() % 40, -1);
        PbW2_ComposeScreens(s_passRef, NULL);
        if (!PbW2_ComposeObjSource(pbw2_io, 0, &scene)) return "OBJ source not recognised";
        PbW2_GcAtlasReset(&s_atlas);
        unsigned count = 0;
        bool overflow = false;
        for (int prio = 3; prio >= 0; --prio) {
            int n = PbW2_GcBuildObjs(&scene, (unsigned)prio, &s_atlas, s_passQuads + count, 4 * GC_QUADS_MAX - count);
            if (n < 0) { overflow = true; break; }
            count += (unsigned)n;
        }
        if (overflow) { ++skipped; continue; }
        u16 backdrop = s_passRef[0];
        u16 b555 = bgPltt[0];
        backdrop = (u16)(((b555 & 31) << 11) | ((b555 & 0x3e0) << 1) | ((b555 >> 10) & 31));
        if (!PbW2_PicaGcCompose(&s_atlas, s_passQuads, count, backdrop, s_passGpu)) return "compose pass refused";
        unsigned differ = 0;
        for (unsigned i = 0; i < 256 * 192; ++i) {
            differ += s_passRef[i] != s_passGpu[i];
            covered += s_passRef[i] != backdrop;
        }
        if (differ) {
            unsigned first = 0;
            while (s_passRef[first] == s_passGpu[first]) ++first;
            snprintf(detail, size, "state %u (dim %u): %u pixels differ, first (%u,%u) ref %04x gpu %04x", state, dim,
                     differ, first % 256, first / 256, s_passRef[first], s_passGpu[first]);
            return detail;
        }
        ++states;
        quadsTotal += count;
    }
    snprintf(detail, size, "%u frames, %u OBJ quads, %lu OBJ pixels equal (all 49152 per frame compared), %u overflows",
             states, quadsTotal, covered, skipped);
    return states >= 32 && covered > 200000 ? NULL : detail;
}

/* Stage 2 end to end: a native widescreen frame (400x240) with the 3D
 * layer on BG0, a text BG1 and OBJs at random priorities, drawn once
 * with gpu_compose = draw (3D copied into the held texture, 2D atlas
 * quads scaled 5:4 over it, wide margins, the output transfer) and
 * once with it off (readback + the CPU native-top compose). The GPU
 * picture is taken the way present takes it (PbW2_ComposeScreens ->
 * PbW2_ComposeGcTop) and converted like draw_gc_top. */
static u16 s_gcRef[400 * 240], s_gcPic[400 * 240];

static void gc_scene_triangles(u32 alpha, u16 seed) {
    cmd(G3OP_POLYGON_ATTR, (alpha << 16) | (3u << 6));
    cmd(G3OP_COLOR, GX_RGB(31, seed & 31, 0));
    cmd(G3OP_BEGIN, GX_BEGIN_TRIANGLES);
    vertex(-5080, -2048, 0); /* reaches the left margin */
    vertex(-4120, -2048, 0);
    vertex(-4608, 2048, 0);
    cmd(G3OP_END, 0);
    cmd(G3OP_POLYGON_ATTR, (alpha << 16) | (3u << 6) | (1u << 24));
    cmd(G3OP_COLOR, GX_RGB(seed & 31, 31, (seed >> 5) & 31));
    cmd(G3OP_BEGIN, GX_BEGIN_TRIANGLES);
    vertex(-3000, -1800, 0);
    vertex(3600, -1200, 0);
    vertex(400, 1900, 0);
    cmd(G3OP_END, 0);
    cmd(G3OP_POLYGON_ATTR, (alpha << 16) | (3u << 6) | (2u << 24));
    cmd(G3OP_COLOR, GX_RGB(0, (seed >> 3) & 31, 31));
    cmd(G3OP_BEGIN, GX_BEGIN_TRIANGLES);
    vertex(4100, -2048, 0); /* reaches the right margin */
    vertex(5100, 0, 0);
    vertex(4300, 2048, 0);
    cmd(G3OP_END, 0);
    cmd(0x50, 0);
}

static bool gc_take_picture(void) {
    /* Fence every queued composition (the present's idle frame does
     * this in the game), so the newest finished picture is the last
     * one composed. */
    for (int i = 0; i < 200; ++i) {
        unsigned emitted, fenced, recomposed, refused;
        PbW2_GcCounters(&emitted, &fenced, &recomposed, &refused);
        if (fenced == emitted) break;
        PbW2_PicaPresentIdle();
        svcSleepThread(1000000);
    }
    PbW2_ComposeScreens(pixels, NULL);
    u32 seq = 0;
    const u16 *pic = PbW2_ComposeGcTop(&seq);
    if (!pic) return false;
    for (unsigned x = 0; x < 400; ++x)
        for (unsigned y = 0; y < 240; ++y) {
            u16 w = pic[x * 240 + 239 - y];
            s_gcPic[y * 400 + x] = (u16)((w & 0xffc0u) | ((w >> 1) & 0x1fu));
        }
    PbW2_MasterBright565(s_gcPic, 400 * 240, PbW2_ComposeGcTopBright());
    PbW2_ComposeReleaseGcTop();
    return true;
}

static bool gc_reference(u32 alpha, u16 seed) {
    PbW2_GpuComposeSetLevel(GPUC_OFF);
    gc_scene_triangles(alpha, seed);
    PbW2_ComposeScreens(pixels, NULL);
    const u16 *top = PbW2_NativeTop();
    if (!top) return false;
    memcpy(s_gcRef, top, sizeof s_gcRef);
    return true;
}

static unsigned gc_diff(unsigned *first, unsigned *maxDelta) {
    unsigned differ = 0;
    *maxDelta = 0;
    for (unsigned i = 0; i < 400 * 240; ++i) {
        if (s_gcRef[i] == s_gcPic[i]) continue;
        if (!differ) *first = i;
        ++differ;
        u16 a = s_gcRef[i], b = s_gcPic[i];
        int d[3] = { (a >> 11) - (b >> 11), ((a >> 5) & 63) - ((b >> 5) & 63), (a & 31) - (b & 31) };
        for (int c = 0; c < 3; ++c) {
            unsigned m = (unsigned)(d[c] < 0 ? -d[c] : d[c]);
            if (m > *maxDelta) *maxDelta = m;
        }
    }
    return differ;
}

/* Failure evidence for the box: both pictures, raw 400x240 RGB565. */
void PbW2_GcDebugBuffers(const void **held, const void **target3d);
static void gc_dump(void) {
    const void *held, *target3d;
    PbW2_GcDebugBuffers(&held, &target3d);
    FILE *d;
    if (held && (d = fopen("sdmc:/gc-held.bin", "wb"))) { fwrite(held, 512 * 256 * 4, 1, d); fclose(d); }
    if (target3d && (d = fopen("sdmc:/gc-3d.bin", "wb"))) { fwrite(target3d, 400 * 240 * 4, 1, d); fclose(d); }
    d = fopen("sdmc:/gc-ref.bin", "wb");
    if (d) { fwrite(s_gcRef, sizeof s_gcRef, 1, d); fclose(d); }
    d = fopen("sdmc:/gc-pic.bin", "wb");
    if (d) { fwrite(s_gcPic, sizeof s_gcPic, 1, d); fclose(d); }
}

static void gc_frame_setup(void) {
    memset(pbw2_io, 0, sizeof pbw2_io);
    PbW2_VramHostInit();
    PbW2_G3InterceptInit();
    PBW2_VU16(0x04000304) = 0x8000;
    reg_G3X_CLEAR_DEPTH = 0x7fff;
    PbW2_G3SetWide(true);
    PbW2_PicaSetOptions(true, false);
    reg_GX_DISPCNT = (1u << REG_GX_DISPCNT_MODE_SHIFT) | REG_GX_DISPCNT_BG02D3D_MASK | 0x100u | 0x200u | 0x1000u |
                     0x10u;
    reg_GX_VRAMCNT_A = GX_VRAMCNT(1, 0);
    u8 *vram = PbW2_VramMap((void *)HW_BG_VRAM);
    for (unsigned i = 0; i < 0x1000; ++i) vram[i] = fuzz32() % 3 ? (u8)fuzz32() : 0;
    u16 *map = (u16 *)(void *)(vram + 0x1000);
    for (unsigned i = 0; i < 1024; ++i) map[i] = fuzz32() % 4 ? (u16)((fuzz32() % 128) | ((fuzz32() & 0xf) << 12) | ((fuzz32() & 3) << 10)) : 0;
    u16 *palette = PbW2_VramMap((void *)HW_BG_PLTT);
    for (unsigned i = 0; i < 256; ++i) palette[i] = fuzz32() & 0x7fff;
    PBW2_VU16(0x04000008) = (u16)(fuzz32() % 4);
    PBW2_VU16(0x0400000a) = (u16)((2u << REG_G2_BG0CNT_SCREENBASE_SHIFT) | (fuzz32() % 4));
    PBW2_VU16(0x04000014) = (u16)(fuzz32() & 0x1ff);
    PBW2_VU16(0x04000016) = (u16)(fuzz32() & 0x1ff);
    u8 *tiles = PbW2_VramMap((void *)HW_OBJ_VRAM);
    for (unsigned i = 0; i < 0x20000; ++i) tiles[i] = fuzz32() % 3 ? (u8)fuzz32() : 0;
    u16 *objPltt = PbW2_VramMap((void *)HW_OBJ_PLTT);
    for (unsigned i = 0; i < 256; ++i) objPltt[i] = fuzz32() & 0x7fff;
    random_oam(4 + fuzz32() % 10, -1);
}

/* GPU compositor bottom screen (setting gpu_compose_bottom): a random
 * sub-engine state (four text BGs with random priorities and scroll,
 * plain OBJs, master brightness) beside a GPU-composed native top. The
 * frame's bottom picture, taken the way present takes it
 * (PbW2_ComposeGcBottom, converted like draw_gc_bottom), must equal the
 * CPU path: the sub engine composed (PbW2_ComposeScreens) and scaled to
 * 320x240 by draw_scaled's nearest map (bottom fill + sharp scaling).
 * A sub engine with a window enabled must stay on the CPU. */
static u16 s_gcBotRef[320 * 240], s_gcBotPic[320 * 240];

/* Atlas budget: 64 tiles x 4 palette rows across the four BGs (the
 * frame's 1024 slots), and few enough OBJs for the quad list. */
static void gc_bottom_setup(void) {
    PBW2_VU32(0x04001000) = (1u << REG_GX_DISPCNT_MODE_SHIFT) | 0xf00u | 0x1000u | 0x10u;
    u8 *vram = PbW2_VramMap((void *)HW_DB_BG_VRAM);
    for (unsigned i = 0; i < 0x4000; ++i) vram[i] = fuzz32() % 3 ? (u8)fuzz32() : 0;
    for (unsigned bg = 0; bg < 4; ++bg) {
        u16 *map = (u16 *)(void *)(vram + 0x4000 + bg * 0x800);
        for (unsigned i = 0; i < 1024; ++i)
            map[i] = fuzz32() % 4 ? (u16)((fuzz32() % 64) | ((fuzz32() & 3) << 12) | ((fuzz32() & 3) << 10)) : 0;
        PBW2_VU16(0x04001008 + bg * 2) = (u16)(((8u + bg) << REG_G2_BG0CNT_SCREENBASE_SHIFT) | (fuzz32() % 4));
        PBW2_VU16(0x04001010 + bg * 4) = (u16)(fuzz32() & 0x1ff);
        PBW2_VU16(0x04001012 + bg * 4) = (u16)(fuzz32() & 0x1ff);
    }
    u16 *palette = PbW2_VramMap((void *)HW_DB_BG_PLTT);
    for (unsigned i = 0; i < 256; ++i) palette[i] = fuzz32() & 0x7fff;
    u8 *tiles = PbW2_VramMap((void *)HW_DB_OBJ_VRAM);
    for (unsigned i = 0; i < 0x20000; ++i) tiles[i] = fuzz32() % 3 ? (u8)fuzz32() : 0;
    u16 *objPltt = PbW2_VramMap((void *)HW_DB_OBJ_PLTT);
    for (unsigned i = 0; i < 256; ++i) objPltt[i] = fuzz32() & 0x7fff;
    /* random_oam fills the main OAM; the sub engine takes a copy. */
    random_oam(4 + fuzz32() % 6, -1);
    memcpy(PbW2_VramMap((void *)HW_DB_OAM), PbW2_VramMap((void *)HW_OAM), 1024);
    PBW2_VU16(0x0400106c) = (u16)(((fuzz32() & 3) << 14) | (fuzz32() % 20));
}

/* The newest GPU frame's bottom picture, as present takes and draws it. */
static bool gc_take_bottom(void) {
    for (int i = 0; i < 200; ++i) {
        unsigned emitted, fenced, recomposed, refused;
        PbW2_GcCounters(&emitted, &fenced, &recomposed, &refused);
        if (fenced == emitted) break;
        PbW2_PicaPresentIdle();
        svcSleepThread(1000000);
    }
    PbW2_ComposeScreens(pixels, NULL);
    u16 bright = 0;
    const u16 *pic = PbW2_ComposeGcBottom(&bright);
    if (!pic) {
        PbW2_ComposeReleaseGcTop();
        return false;
    }
    for (unsigned x = 0; x < 320; ++x)
        for (unsigned y = 0; y < 240; ++y) {
            u16 w = pic[x * 240 + 239 - y];
            s_gcBotPic[y * 320 + x] = (u16)((w & 0xffc0u) | ((w >> 1) & 0x1fu));
        }
    PbW2_MasterBright565(s_gcBotPic, 320 * 240, bright);
    PbW2_ComposeReleaseGcTop();
    return true;
}

static const char *check_gc_bottom(char *detail, size_t size) {
    static u16 bottom[256 * 192];
    unsigned frames = 0, faded = 0;
    s_fuzz = 0x3c6ef372fe94f82bull;
    PbW2_GpuComposeSetPresentState(true, false);
    PbW2_GpuComposeSetBottomState(true, false);
    for (unsigned state = 0; state < 16; ++state) {
        gc_frame_setup();
        gc_bottom_setup();
        u16 bright = PBW2_VU16(0x0400106c);
        if ((bright & 0xc000) == 0x4000 || (bright & 0xc000) == 0x8000) faded += (bright & 31) != 0;
        u16 seed = (u16)fuzz32();
        PbW2_GpuComposeSetLevel(GPUC_DRAW);
        gc_scene_triangles(31, seed);
        if (!PbW2_G3PublishedGc() || !gc_take_bottom()) {
            snprintf(detail, size, "state %u (sub dispcnt %08lx): no GPU bottom picture", state,
                     (unsigned long)PBW2_VU32(0x04001000));
            return detail;
        }
        PbW2_GpuComposeSetLevel(GPUC_OFF);
        PbW2_ComposeScreens(NULL, bottom);
        for (unsigned y = 0; y < 240; ++y)
            for (unsigned x = 0; x < 320; ++x)
                s_gcBotRef[y * 320 + x] = bottom[((2 * y + 1) * 192 / 480) * 256 + (2 * x + 1) * 256 / 640];
        unsigned differ = 0, first = 0;
        for (unsigned i = 0; i < 320 * 240; ++i)
            if (s_gcBotRef[i] != s_gcBotPic[i] && !differ++) first = i;
        if (differ) {
            FILE *d = fopen("sdmc:/gc-bottom-ref.bin", "wb");
            if (d) { fwrite(s_gcBotRef, sizeof s_gcBotRef, 1, d); fclose(d); }
            d = fopen("sdmc:/gc-bottom-pic.bin", "wb");
            if (d) { fwrite(s_gcBotPic, sizeof s_gcBotPic, 1, d); fclose(d); }
            snprintf(detail, size, "state %u (bright %04x): %u pixels differ, first (%u,%u) cpu %04x gpu %04x", state,
                     bright, differ, first % 320, first / 320, s_gcBotRef[first], s_gcBotPic[first]);
            return detail;
        }
        ++frames;
    }
    /* A window on the sub engine keeps the bottom on the CPU (the top
     * still composes on the GPU). */
    gc_frame_setup();
    gc_bottom_setup();
    PBW2_VU32(0x04001000) |= 0x2000u;
    PbW2_GpuComposeSetLevel(GPUC_DRAW);
    gc_scene_triangles(31, 0x1234);
    bool kept = PbW2_G3PublishedGc() && !gc_take_bottom();
    PbW2_GpuComposeSetLevel(GPUC_OFF);
    PbW2_GpuComposeSetBottomState(false, false);
    PbW2_GpuComposeSetPresentState(false, false);
    PbW2_G3SetWide(false);
    if (!kept) return "a sub engine with a window got a GPU bottom picture";
    snprintf(detail, size, "%u frames equal (%u with an active master brightness), window frame kept on the CPU", frames,
             faded);
    return frames == 16 && faded ? NULL : detail;
}

/* GPU compositor stereo (setting gpu_compose_stereo): with the 3D
 * slider up, each eye renders at DS resolution (320x192 wide) with the
 * parallax transform's per-vertex shifts. The GPU pair - both eyes'
 * pictures, taken the way present takes them (PbW2_ComposeGcTop /
 * PbW2_ComposeGcTopRight, converted like draw_gc_top) - must equal the
 * CPU stereo path: each eye composed with its eye shift (left -s, right
 * +s), assembled from the wide sides and the centre as draw_top_eye
 * does, and scaled to 400x240 by draw_scaled's nearest map (sharp
 * scaling). Translucent 3D must stay on the CPU. */
static u16 s_gcStereoPic[2][400 * 240];

static bool gc_take_stereo(void) {
    for (int i = 0; i < 200; ++i) {
        unsigned emitted, fenced, recomposed, refused;
        PbW2_GcCounters(&emitted, &fenced, &recomposed, &refused);
        if (fenced == emitted) break;
        PbW2_PicaPresentIdle();
        svcSleepThread(1000000);
    }
    PbW2_ComposeScreens(pixels, NULL);
    const u16 *eyes[2] = {PbW2_ComposeGcTop(NULL), PbW2_ComposeGcTopRight()};
    if (!eyes[0] || !eyes[1]) {
        PbW2_ComposeReleaseGcTop();
        return false;
    }
    u16 bright = PbW2_ComposeGcTopBright();
    for (unsigned e = 0; e < 2; ++e) {
        for (unsigned x = 0; x < 400; ++x)
            for (unsigned y = 0; y < 240; ++y) {
                u16 w = eyes[e][x * 240 + 239 - y];
                s_gcStereoPic[e][y * 400 + x] = (u16)((w & 0xffc0u) | ((w >> 1) & 0x1fu));
            }
        PbW2_MasterBright565(s_gcStereoPic[e], 400 * 240, bright);
    }
    PbW2_ComposeReleaseGcTop();
    return true;
}

/* The CPU stereo eye (GPU compositor off, the frame already published):
 * compose with the eye's shift, sides + centre, nearest 5/4. */
static bool gc_stereo_reference(int shift) {
    static u16 wide[320 * 192];
    PbW2_ComposeSetEyeShift(shift);
    PbW2_ComposeScreens(pixels, NULL);
    const u16 *sides = PbW2_TopSides();
    if (!sides) return false;
    for (unsigned y = 0; y < 192; ++y) {
        memcpy(wide + y * 320, sides + y * 64, 32 * sizeof(u16));
        memcpy(wide + y * 320 + 32, pixels + y * 256, 256 * sizeof(u16));
        memcpy(wide + y * 320 + 288, sides + y * 64 + 32, 32 * sizeof(u16));
    }
    for (unsigned y = 0; y < 240; ++y)
        for (unsigned x = 0; x < 400; ++x)
            s_gcRef[y * 400 + x] = wide[((2 * y + 1) * 192 / 480) * 320 + (2 * x + 1) * 320 / 800];
    return true;
}

static const char *check_gc_stereo(char *detail, size_t size) {
    enum { SHIFT = 4 };
    unsigned frames = 0, eyesDiffer = 0;
    s_fuzz = 0x5be0cd19137e2179ull;
    PbW2_G3RasterSetParallaxEnabled(true);
    PbW2_G3RasterSetStereoShift(SHIFT);
    PbW2_GpuComposeSetStereoState(true);
    const char *failure = NULL;
    for (unsigned state = 0; state < 8 && !failure; ++state) {
        gc_frame_setup();
        u16 seed = (u16)fuzz32();
        u16 bright = (u16)(state & 1 ? ((fuzz32() & 1 ? 1u : 2u) << 14) | (fuzz32() % 17) : 0);
        PBW2_VU16(0x0400006c) = bright;
        /* A different frame first, so the composed pair is never a reuse. */
        PbW2_ComposeSetEyeShift(-SHIFT);
        PbW2_GpuComposeSetLevel(GPUC_OFF);
        gc_scene_triangles(31, (u16)(seed ^ 0x5555));
        PbW2_GpuComposeSetLevel(GPUC_DRAW);
        gc_scene_triangles(31, seed);
        if (!PbW2_G3PublishedGc() || !gc_take_stereo()) {
            snprintf(detail, size, "state %u: stereo pair not composed on the GPU", state);
            failure = detail;
            break;
        }
        PbW2_GpuComposeSetLevel(GPUC_OFF);
        gc_scene_triangles(31, seed);
        for (unsigned e = 0; e < 2 && !failure; ++e) {
            if (!gc_stereo_reference(e ? SHIFT : -SHIFT)) {
                failure = "no CPU wide sides for a stereo eye";
                break;
            }
            memcpy(s_gcPic, s_gcStereoPic[e], sizeof s_gcPic);
            unsigned first = 0, maxDelta = 0;
            unsigned differ = gc_diff(&first, &maxDelta);
            if (differ) {
                gc_dump();
                snprintf(detail, size,
                         "state %u %s eye (bright %04x): %u pixels differ, first (%u,%u) cpu %04x gpu %04x", state,
                         e ? "right" : "left", bright, differ, first % 400, first / 400, s_gcRef[first],
                         s_gcPic[first]);
                failure = detail;
            }
        }
        if (failure) break;
        eyesDiffer += memcmp(s_gcStereoPic[0], s_gcStereoPic[1], sizeof s_gcStereoPic[0]) != 0;
        ++frames;
    }
    /* Translucent 3D stays on the CPU (8-bit GPU blend vs the stereo
     * path's RGB565 one). */
    bool kept = false;
    if (!failure) {
        gc_frame_setup();
        PBW2_VU16(0x0400006c) = 0;
        PbW2_ComposeSetEyeShift(-SHIFT);
        PbW2_GpuComposeSetLevel(GPUC_DRAW);
        gc_scene_triangles(31, 0x0f0f);
        gc_scene_triangles(15, 0x1234);
        kept = !PbW2_G3PublishedGc();
    }
    /* gpu_compose_stereo_blend: the same translucent pair composes on
     * the GPU (one level from the CPU's, so not compared here). */
    bool blended = false;
    if (!failure) {
        PbW2_GpuComposeSetStereoBlend(true);
        gc_frame_setup();
        PBW2_VU16(0x0400006c) = 0;
        PbW2_ComposeSetEyeShift(-SHIFT);
        PbW2_GpuComposeSetLevel(GPUC_DRAW);
        gc_scene_triangles(31, 0x0f0e);
        gc_scene_triangles(15, 0x1235);
        blended = PbW2_G3PublishedGc() && gc_take_stereo();
        PbW2_GpuComposeSetStereoBlend(false);
    }
    PbW2_GpuComposeSetLevel(GPUC_OFF);
    PbW2_ComposeSetEyeShift(0);
    PbW2_GpuComposeSetStereoState(false);
    PbW2_G3RasterSetStereoShift(0);
    PbW2_G3RasterSetParallaxEnabled(false);
    PbW2_G3SetWide(false);
    if (failure) return failure;
    if (!kept) return "a translucent stereo frame was composed on the GPU";
    if (!blended) return "with gpu_compose_stereo_blend, a translucent stereo pair stayed on the CPU";
    snprintf(detail, size,
             "%u pairs equal per eye (%u with eyes that differ), translucent 3D kept on the CPU (on the GPU with "
             "stereo blends)",
             frames,
             eyesDiffer);
    return frames == 8 && eyesDiffer ? NULL : detail;
}

/* GPU compositor effects (mega-perf-7): colour effects compose_engine
 * does not act on (brightness with BLDY 0, alpha without both target
 * sets and without BG0) and master brightness (every mode and factor,
 * applied by the present) must compose on the GPU and equal the CPU
 * native top; an acting effect must stay on the CPU. */
static const char *check_gc_effects(char *detail, size_t size) {
    unsigned frames = 0, refused = 0, faded = 0;
    s_fuzz = 0x6a09e667f3bcc908ull;
    PbW2_GpuComposeSetPresentState(true, false);
    for (unsigned state = 0; state < 24; ++state) {
        gc_frame_setup();
        u16 seed = (u16)fuzz32();
        u16 bldcnt, bldalpha = (u16)(fuzz32() & 0x1f1f), bldy = 0;
        switch (state % 4) {
        case 0: bldcnt = (u16)(0x0080 | (fuzz32() & 0x3f) | (fuzz32() & 0x3f00)); break; /* brighten, BLDY 0 */
        case 1: bldcnt = (u16)(0x00c0 | (fuzz32() & 0x3f) | (fuzz32() & 0x3f00)); bldy = (u16)(fuzz32() & 0xffe0); break;
        case 2: bldcnt = (u16)(0x0040 | (fuzz32() & 0x3e)); break; /* alpha, no second target, no BG0 */
        default: bldcnt = (u16)(0x0040 | ((fuzz32() & 0x3e) << 8)); break; /* alpha, no first target */
        }
        u16 bright = (u16)(((fuzz32() & 3) << 14) | (fuzz32() % 20));
        PBW2_VU16(0x04000050) = bldcnt;
        PBW2_VU16(0x04000052) = bldalpha;
        PBW2_VU16(0x04000054) = bldy;
        PBW2_VU16(0x0400006c) = bright;
        if ((bright & 0xc000) == 0x4000 || (bright & 0xc000) == 0x8000) faded += (bright & 31) != 0;
        PbW2_GpuComposeSetLevel(GPUC_OFF);
        gc_scene_triangles(31, (u16)(seed ^ 0x5555));
        PbW2_ComposeScreens(pixels, NULL);
        PbW2_GpuComposeSetLevel(GPUC_DRAW);
        gc_scene_triangles(state & 1 ? 15 : 31, seed);
        if (!PbW2_G3PublishedGc() || !gc_take_picture()) {
            snprintf(detail, size, "state %u (bldcnt %04x bright %04x): not composed on the GPU", state, bldcnt, bright);
            return detail;
        }
        if (!gc_reference(state & 1 ? 15 : 31, seed)) return "no CPU native reference";
        unsigned first = 0, maxDelta = 0;
        unsigned differ = gc_diff(&first, &maxDelta);
        if (differ) {
            gc_dump();
            snprintf(detail, size, "state %u (bldcnt %04x bright %04x): %u pixels differ, first (%u,%u) cpu %04x gpu %04x",
                     state, bldcnt, bright, differ, first % 400, first / 400, s_gcRef[first], s_gcPic[first]);
            return detail;
        }
        ++frames;
        /* An acting effect (BG1 brightened, BLDY > 0) stays on the CPU. */
        PBW2_VU16(0x04000050) = 0x0082;
        PBW2_VU16(0x04000054) = (u16)(1 + fuzz32() % 16);
        PbW2_GpuComposeSetLevel(GPUC_DRAW);
        gc_scene_triangles(31, (u16)(seed ^ 0x77));
        if (PbW2_G3PublishedGc()) {
            snprintf(detail, size, "state %u: an acting brightness effect was GPU-composed", state);
            return detail;
        }
        ++refused;
    }
    PbW2_GpuComposeSetLevel(GPUC_OFF);
    PbW2_GpuComposeSetPresentState(false, false);
    PbW2_G3SetWide(false);
    snprintf(detail, size, "%u frames equal (no-op effects; %u with an active master brightness), %u acting effects kept on the CPU",
             frames, faded, refused);
    return frames == 24 && refused == 24 && faded ? NULL : detail;
}

/* GPU compositor alpha blend (mega-perf-9): BG1 as the first target
 * over random second-target sets (BG0 = the 3D layer, OBJ, backdrop),
 * random EVA/EVB, BG1 in front of or behind the 3D layer, and the
 * battle's literal BLDCNT 0x3d42. Every pixel the CPU did not blend
 * must be identical; blended pixels may differ by the approved 8-bit
 * blend rule (at most 2 levels per 5-bit channel). */
const u8 *PbW2_ComposeBlendedMask(void);
static const char *check_gc_alpha(char *detail, size_t size) {
    static u8 mask[256 * 192];
    unsigned frames = 0, blendedPixels = 0, roundDiffer = 0, maxDelta = 0;
    s_fuzz = 0x3c6ef372fe94f82bull;
    PbW2_GpuComposeSetPresentState(true, false);
    for (unsigned state = 0; state < 20; ++state) {
        gc_frame_setup();
        u16 seed = (u16)fuzz32();
        u16 second = (u16)(fuzz32() & 0x3d);
        if (!second) second = 0x01;
        u16 bldcnt = state == 0 ? 0x3d42 : (u16)(0x0042 | (second << 8));
        u16 bldalpha = state == 0 ? 0x0a06 : (u16)((fuzz32() % 18) | ((fuzz32() % 18) << 8));
        PBW2_VU16(0x04000050) = bldcnt;
        PBW2_VU16(0x04000052) = bldalpha;
        PBW2_VU16(0x04000054) = 0;
        PBW2_VU16(0x0400006c) = 0;
        u32 alpha3d = state & 1 ? 15 : 31;
        PbW2_GpuComposeSetLevel(GPUC_OFF);
        gc_scene_triangles(31, (u16)(seed ^ 0x5555));
        PbW2_ComposeScreens(pixels, NULL);
        PbW2_GpuComposeSetLevel(GPUC_DRAW);
        gc_scene_triangles(alpha3d, seed);
        if (!PbW2_G3PublishedGc() || !gc_take_picture()) {
            snprintf(detail, size, "state %u (bldcnt %04x bldalpha %04x): not composed on the GPU", state, bldcnt,
                     bldalpha);
            return detail;
        }
        if (!gc_reference(alpha3d, seed)) return "no CPU native reference";
        const u8 *cpuMask = PbW2_ComposeBlendedMask();
        if (!cpuMask) return "CPU compose saw no alpha effect";
        memcpy(mask, cpuMask, sizeof mask);
        for (unsigned y = 0; y < 240; ++y)
            for (unsigned x = 0; x < 400; ++x) {
                unsigned n = y * 400 + x;
                bool blended = x >= 40 && x < 360 && mask[((8 * y + 4) / 10) * 256 + (8 * (x - 40) + 4) / 10];
                blendedPixels += blended;
                u16 a = s_gcRef[n], b = s_gcPic[n];
                if (a == b) continue;
                int d[3] = { (a >> 11) - (b >> 11), ((a >> 6) & 31) - ((b >> 6) & 31), (a & 31) - (b & 31) };
                unsigned m = 0;
                for (int c = 0; c < 3; ++c) {
                    unsigned v = (unsigned)(d[c] < 0 ? -d[c] : d[c]);
                    if (v > m) m = v;
                }
                if (m > maxDelta) maxDelta = m;
                if (!blended || m > 2) {
                    gc_dump();
                    snprintf(detail, size, "state %u (bldcnt %04x bldalpha %04x): (%u,%u) cpu %04x gpu %04x (%s)",
                             state, bldcnt, bldalpha, x, y, a, b, blended ? "blended, over 2 levels" : "not blended");
                    return detail;
                }
                ++roundDiffer;
            }
        ++frames;
    }
    PbW2_GpuComposeSetLevel(GPUC_OFF);
    PbW2_GpuComposeSetPresentState(false, false);
    PbW2_G3SetWide(false);
    snprintf(detail, size, "%u frames GPU-composed with an alpha blend; %u blended pixels, %u differ by rounding (max %u level%s)",
             frames, blendedPixels, roundDiffer, maxDelta, maxDelta == 1 ? "" : "s");
    return frames == 20 && blendedPixels ? NULL : detail;
}

/* GPU compositor bitmap BGs: the field's door fade-in shows its
 * capture of the old room as a direct-colour bitmap on BG2 (mode 5),
 * blended over the new room's 3D. Random bitmaps (direct and 8-bit,
 * 128 and 256 square, wrapping or not, transparent texels) at random
 * reference points, BG2 or BG3, with and without the fade's BG2-over-BG0
 * alpha. Every layer's quads must raster to compose_bitmap_bg's pixels;
 * every frame must be GPU-composed and equal the CPU native top
 * (blended pixels within 2 levels); a scaled bitmap must stay on the
 * CPU. */
static void gc_bitmap_layer(unsigned bg, bool direct, unsigned sizeCode, bool wrap, bool identity) {
    u16 cnt = (u16)(0x80u | (direct ? 4u : 0u) | (sizeCode << 14) | (wrap ? 0x2000u : 0u) | (4u << 8) |
                    (fuzz32() % 4));
    PBW2_VU16(0x04000008 + bg * 2) = cnt;
    u8 *vram = PbW2_VramMap((void *)HW_BG_VRAM);
    unsigned side = sizeCode ? 256 : 128;
    unsigned bytes = side * side * (direct ? 2 : 1);
    for (unsigned i = 0; i < bytes; i += direct ? 2 : 1) {
        bool clear = fuzz32() % 4 == 0;
        if (direct) {
            u16 c = (u16)((fuzz32() & 0x7fff) | (clear ? 0 : 0x8000));
            memcpy(vram + 0x10000 + i, &c, 2);
        } else {
            vram[0x10000 + i] = clear ? 0 : (u8)(1 + fuzz32() % 255);
        }
    }
    u32 base = 0x04000020 + (bg - 2) * 0x10;
    s32 rx = (s32)(fuzz32() % (side * 2 * 256)) - (s32)(side * 256);
    s32 ry = (s32)(fuzz32() % (side * 2 * 256)) - (s32)(side * 256);
    if (fuzz32() % 3 == 0) rx = ry = 0;
    PBW2_VU16(base) = identity ? 0x100 : 0x80;
    PBW2_VU16(base + 2) = 0;
    PBW2_VU16(base + 4) = 0;
    PBW2_VU16(base + 6) = 0x100;
    PBW2_VU32(base + 8) = (u32)rx & 0x0fffffffu;
    PBW2_VU32(base + 12) = (u32)ry & 0x0fffffffu;
    PbW2_NoteBgAffineWrite((u32)(uintptr_t)(pbw2_io + 0x20 + (bg - 2) * 0x10));
}

static const char *check_gc_bitmap(char *detail, size_t size) {
    static u8 mask[256 * 192];
    unsigned layers = 0, layerPixels = 0, frames = 0, blendedPixels = 0, roundDiffer = 0, maxDelta = 0;
    s_fuzz = 0x9e3779b97f4a7c15ull;
    PbW2_GpuComposeSetPresentState(true, false);
    for (unsigned state = 0; state < 24; ++state) {
        gc_frame_setup();
        unsigned bg = state % 3 == 2 ? 3 : 2;
        bool direct = state < 4 || (fuzz32() & 1);
        unsigned sizeCode = fuzz32() & 1;
        bool wrap = (fuzz32() & 1) != 0;
        bool scaled = state == 23;
        gc_bitmap_layer(bg, direct, sizeCode, wrap, !scaled);
        /* BG1 off, as in the fade (and so a 256-square bitmap's 825
         * tiles fit the atlas); OBJs only over the small bitmaps. */
        reg_GX_DISPCNT = (reg_GX_DISPCNT & ~(7u | 0x200u | (sizeCode ? 0x1000u : 0u))) | 5u | (0x100u << bg);
        bool blend = bg == 2 && (state & 1);
        u16 bldcnt = blend ? 0x0144 : 0;
        u16 bldalpha = blend ? (u16)((fuzz32() % 17) | ((fuzz32() % 17) << 8)) : 0;
        PBW2_VU16(0x04000050) = bldcnt;
        PBW2_VU16(0x04000052) = bldalpha;
        PBW2_VU16(0x04000054) = 0;
        PBW2_VU16(0x0400006c) = 0;

        /* The layer alone: quads against compose_bitmap_bg. */
        GcBitmapBg layer;
        if (!PbW2_ComposeBitmapBgSource(pbw2_io, 0, (int)bg, &layer)) return "bitmap layer not recognised";
        for (unsigned i = 0; i < 256 * 192; ++i) s_refLayer[i] = s_quadLayer[i] = 0x1234;
        PbW2_ComposeBitmapBgReference(pbw2_io, 0, (int)bg, s_refLayer);
        static GcQuad quads[GC_FRAME_QUADS];
        PbW2_GcAtlasReset(&s_atlas);
        int n = PbW2_GcBuildBitmapBg(&layer, &s_atlas, quads, GC_FRAME_QUADS);
        if (scaled) {
            if (n != -2) return "a scaled bitmap was turned into quads";
        } else {
            if (n < 0) {
                snprintf(detail, size, "state %u: bitmap quads overflowed (%d)", state, n);
                return detail;
            }
            PbW2_GcRasterQuads(&s_atlas, quads, (unsigned)n, s_quadLayer);
            if (memcmp(s_refLayer, s_quadLayer, sizeof s_refLayer)) {
                snprintf(detail, size, "state %u: BG%u %s %ux%u%s quads differ from the CPU layer", state, bg,
                         direct ? "direct" : "8-bit", layer.width, layer.height, wrap ? " wrapping" : "");
                return detail;
            }
            ++layers;
            for (unsigned i = 0; i < 256 * 192; ++i) layerPixels += s_refLayer[i] != 0x1234;
        }

        /* The whole frame on the GPU against the CPU native top. */
        u16 seed = (u16)fuzz32();
        PbW2_GpuComposeSetLevel(GPUC_OFF);
        gc_scene_triangles(31, (u16)(seed ^ 0x5555));
        PbW2_ComposeScreens(pixels, NULL);
        PbW2_GpuComposeSetLevel(GPUC_DRAW);
        gc_scene_triangles(31, seed);
        if (scaled) {
            if (PbW2_G3PublishedGc()) return "a scaled bitmap frame was GPU-composed";
            continue;
        }
        if (!PbW2_G3PublishedGc() || !gc_take_picture()) {
            snprintf(detail, size, "state %u (BG%u, bldcnt %04x): not composed on the GPU", state, bg, bldcnt);
            return detail;
        }
        if (!gc_reference(31, seed)) return "no CPU native reference";
        const u8 *cpuMask = blend ? PbW2_ComposeBlendedMask() : NULL;
        if (cpuMask) memcpy(mask, cpuMask, sizeof mask);
        else memset(mask, 0, sizeof mask);
        for (unsigned y = 0; y < 240; ++y)
            for (unsigned x = 0; x < 400; ++x) {
                unsigned i = y * 400 + x;
                bool blended = x >= 40 && x < 360 && mask[((8 * y + 4) / 10) * 256 + (8 * (x - 40) + 4) / 10];
                blendedPixels += blended;
                u16 a = s_gcRef[i], b = s_gcPic[i];
                if (a == b) continue;
                int d[3] = { (a >> 11) - (b >> 11), ((a >> 6) & 31) - ((b >> 6) & 31), (a & 31) - (b & 31) };
                unsigned m = 0;
                for (int c = 0; c < 3; ++c) {
                    unsigned v = (unsigned)(d[c] < 0 ? -d[c] : d[c]);
                    if (v > m) m = v;
                }
                if (m > maxDelta) maxDelta = m;
                if (!blended || m > 2) {
                    gc_dump();
                    snprintf(detail, size, "state %u (BG%u, bldcnt %04x bldalpha %04x): (%u,%u) cpu %04x gpu %04x (%s)",
                             state, bg, bldcnt, bldalpha, x, y, a, b, blended ? "blended, over 2 levels" : "not blended");
                    return detail;
                }
                ++roundDiffer;
            }
        ++frames;
    }
    PbW2_GpuComposeSetLevel(GPUC_OFF);
    PbW2_GpuComposeSetPresentState(false, false);
    PbW2_G3SetWide(false);
    snprintf(detail, size, "%u layers (%u pixels) and %u frames equal; %u blended pixels, %u differ by rounding (max %u)",
             layers, layerPixels, frames, blendedPixels, roundDiffer, maxDelta);
    return layers == 23 && frames == 23 && blendedPixels ? NULL : detail;
}

/* GPU compositor sharp text: a frame whose text BG carries glyph tiles
 * composes on the GPU (it stayed on the CPU before), and the compose's
 * ink pass over the GPU top must give the native-text ink the CPU
 * compose gives over its native top - same pixels, same restore
 * colours, same stamp offsets - with the text layer in front of the 3D
 * layer, OBJs and random map entries (flips, palettes) included. */
static const char *check_gc_sharp_text(char *detail, size_t size) {
    static u32 inkCpu[256 * 192], inkGpu[256 * 192];
    u8 glyphPixels[32], windowPixels[32];
    GFLBitmap glyph = { glyphPixels, 8, 8, 32, GFL_BITMAP_WRAPPED };
    GFLBitmap window = { windowPixels, 8, 8, 32, GFL_BITMAP_WRAPPED };
    unsigned frames = 0, nativePixels = 0;
    s_fuzz = 0x1f83d9abfb41bd6bull;
    PbW2_GpuComposeSetPresentState(true, true);
    for (unsigned state = 0; state < 8; ++state) {
        gc_frame_setup();
        PBW2_VU16(0x04000008) = 3; /* 3D layer at the back */
        PBW2_VU16(0x0400000a) = (u16)(2u << REG_G2_BG0CNT_SCREENBASE_SHIFT);
        /* Tile 1 of the text BG: a message-window tile (background
         * index 2) with glyph pixels (index 1) marked as text. */
        memset(glyphPixels, 0, sizeof glyphPixels);
        memset(windowPixels, 0x22, sizeof windowPixels);
        for (unsigned p = 0; p < 64; ++p) {
            if (fuzz32() % 3) continue;
            glyphPixels[p / 2] |= (u8)(1u << (4 * (p & 1)));
            windowPixels[p / 2] = (u8)((windowPixels[p / 2] & ~(0xfu << (4 * (p & 1)))) | (1u << (4 * (p & 1))));
        }
        PbW2_TextMarkGlyph(&window, &glyph, 0, 0, 8, 8);
        u8 *vram = PbW2_VramMap((void *)HW_BG_VRAM);
        memcpy(vram + 32, windowPixels, sizeof windowPixels);
        PbW2_TextUpload(&window, vram, 1, sizeof windowPixels);
        u16 *map = (u16 *)(void *)(vram + 0x1000);
        for (unsigned i = 0; i < 1024; ++i)
            if (fuzz32() % 2) map[i] = (u16)(1 | ((fuzz32() & 3) << 10) | ((fuzz32() & 0xf) << 12));
        u16 seed = (u16)fuzz32();

        PbW2_GpuComposeSetLevel(GPUC_OFF);
        gc_scene_triangles(31, seed);
        PbW2_ComposeScreensWithText(pixels, NULL, inkCpu, NULL);
        unsigned native = 0;
        for (unsigned i = 0; i < 256 * 192; ++i) native += (inkCpu[i] & PBW2_TEXT_NATIVE) != 0;
        if (!native) {
            PbW2_TextForgetBitmap(&window);
            snprintf(detail, size, "state %u: the CPU compose stamped no native text", state);
            return detail;
        }

        gc_scene_triangles(31, (u16)(seed ^ 0x5555));
        PbW2_ComposeScreens(pixels, NULL);
        PbW2_GpuComposeSetLevel(GPUC_DRAW);
        gc_scene_triangles(31, seed);
        if (!PbW2_G3PublishedGc()) {
            PbW2_TextForgetBitmap(&window);
            snprintf(detail, size, "state %u: frame with sharp text not composed on the GPU", state);
            return detail;
        }
        for (int i = 0; i < 200; ++i) {
            unsigned emitted, fenced, recomposed, refused;
            PbW2_GcCounters(&emitted, &fenced, &recomposed, &refused);
            if (fenced == emitted) break;
            PbW2_PicaPresentIdle();
            svcSleepThread(1000000);
        }
        PbW2_ComposeScreensWithText(pixels, NULL, inkGpu, NULL);
        bool gpuTop = PbW2_ComposeGcTop(NULL) != NULL;
        PbW2_ComposeReleaseGcTop();
        PbW2_TextForgetBitmap(&window);
        if (!gpuTop) {
            snprintf(detail, size, "state %u: no GPU-composed top to stamp over", state);
            return detail;
        }
        for (unsigned i = 0; i < 256 * 192; ++i) {
            if (inkCpu[i] == inkGpu[i]) continue;
            snprintf(detail, size, "state %u: ink (%u,%u) cpu %08lx gpu %08lx", state, i % 256, i / 256,
                     (unsigned long)inkCpu[i], (unsigned long)inkGpu[i]);
            return detail;
        }
        nativePixels += native;
        ++frames;
    }
    PbW2_GpuComposeSetLevel(GPUC_OFF);
    PbW2_GpuComposeSetPresentState(false, false);
    PbW2_G3SetWide(false);
    snprintf(detail, size, "%u frames GPU-composed with sharp text; %u native glyph pixels, ink equal to the CPU's",
             frames, nativePixels);
    return frames == 8 ? NULL : detail;
}

/* GPU compositor windows (mega-perf-10): random WIN0/WIN1 rectangles
 * (wrapping ones too), OBJ windows from mode-2 OBJs, random WININ /
 * WINOUT layer and effect bits, with and without a BG1 alpha blend.
 * Every non-blended pixel must equal the CPU native top; blended
 * pixels may differ by the 8-bit blend rule (at most 2 levels). */
static const char *check_gc_windows(char *detail, size_t size) {
    static u8 mask[256 * 192];
    unsigned frames = 0, refused = 0, blendFrames = 0, owFrames = 0, roundDiffer = 0, maxDelta = 0;
    s_fuzz = 0x510e527fade682d1ull;
    PbW2_GpuComposeSetPresentState(true, false);
    PbW2_GpuComposeSetWindows(true);
    for (unsigned state = 0; state < 24; ++state) {
        gc_frame_setup();
        u16 seed = (u16)fuzz32();
        bool bg0Everywhere = !(state & 1);
        unsigned enable = 1 + fuzz32() % 7; /* W0, W1, OW */
        if (!bg0Everywhere) enable &= 3;
        if (!enable) enable = 1;
        reg_GX_DISPCNT |= enable << 13;
        if (enable & 4) {
            owFrames++;
            u16 *oam = PbW2_VramMap((void *)HW_OAM);
            for (unsigned i = 0; i < 128; ++i)
                if ((oam[4 * i] & 0x300) != 0x200 && fuzz32() % 3 == 0) oam[4 * i] |= 0x0800;
        }
        for (unsigned w = 0; w < 2; ++w) {
            unsigned l, r, t, b;
            if (bg0Everywhere) {
                l = fuzz32() & 255, r = fuzz32() & 255, t = fuzz32() % 200, b = fuzz32() % 200;
            } else {
                l = 8 + fuzz32() % 120, r = l + 1 + fuzz32() % 100, t = fuzz32() % 192, b = fuzz32() % 192;
            }
            PBW2_VU16(0x04000040 + 2 * w) = (u16)((l << 8) | r);
            PBW2_VU16(0x04000044 + 2 * w) = (u16)((t << 8) | b);
        }
        u16 in = (u16)(fuzz32() & 0x3f3f), out = (u16)(fuzz32() & 0x3f3f);
        if (bg0Everywhere) in |= 0x0101, out |= 0x0101;
        PBW2_VU16(0x04000048) = in;
        PBW2_VU16(0x0400004a) = out;
        bool blend = (state % 4) >= 2;
        u16 bldcnt = blend ? (u16)(0x0042 | ((fuzz32() & 0x3d) | 1) << 8) : 0;
        u16 bldalpha = (u16)((fuzz32() % 17) | ((fuzz32() % 17) << 8));
        PBW2_VU16(0x04000050) = bldcnt;
        PBW2_VU16(0x04000052) = bldalpha;
        PBW2_VU16(0x04000054) = 0;
        PBW2_VU16(0x0400006c) = 0;
        u32 alpha3d = state & 2 ? 15 : 31;
        PbW2_GpuComposeSetLevel(GPUC_OFF);
        gc_scene_triangles(31, (u16)(seed ^ 0x5555));
        PbW2_ComposeScreens(pixels, NULL);
        PbW2_GpuComposeSetLevel(GPUC_DRAW);
        gc_scene_triangles(alpha3d, seed);
        if (!PbW2_G3PublishedGc() || !gc_take_picture()) {
            ++refused;
            continue;
        }
        if (!gc_reference(alpha3d, seed)) return "no CPU native reference";
        const u8 *cpuMask = PbW2_ComposeBlendedMask();
        if (cpuMask) memcpy(mask, cpuMask, sizeof mask);
        else memset(mask, 0, sizeof mask);
        blendFrames += cpuMask != NULL;
        for (unsigned y = 0; y < 240; ++y)
            for (unsigned x = 0; x < 400; ++x) {
                unsigned n = y * 400 + x;
                u16 a = s_gcRef[n], b = s_gcPic[n];
                if (a == b) continue;
                bool blended = x >= 40 && x < 360 && mask[((8 * y + 4) / 10) * 256 + (8 * (x - 40) + 4) / 10];
                int d[3] = { (a >> 11) - (b >> 11), ((a >> 6) & 31) - ((b >> 6) & 31), (a & 31) - (b & 31) };
                unsigned m = 0;
                for (int c = 0; c < 3; ++c) {
                    unsigned v = (unsigned)(d[c] < 0 ? -d[c] : d[c]);
                    if (v > m) m = v;
                }
                if (m > maxDelta) maxDelta = m;
                if (!blended || m > 2) {
                    gc_dump();
                    snprintf(detail, size,
                             "state %u (win %u in %04x out %04x bldcnt %04x): (%u,%u) cpu %04x gpu %04x (%s)", state,
                             enable, in, out, bldcnt, x, y, a, b, blended ? "blended, over 2 levels" : "not blended");
                    PbW2_GpuComposeSetWindows(false);
                    return detail;
                }
                ++roundDiffer;
            }
        ++frames;
    }
    /* Must stay on the CPU: window 0 reaching DS column 0 with BG0 off
     * inside and on outside (the margins follow the edge pixel), and
     * any window with the setting off. */
    for (unsigned c = 0; c < 2; ++c) {
        gc_frame_setup();
        u16 seed = (u16)fuzz32();
        reg_GX_DISPCNT |= 1u << 13;
        PBW2_VU16(0x04000040) = (u16)((0 << 8) | 100);
        PBW2_VU16(0x04000044) = (u16)((10 << 8) | 150);
        PBW2_VU16(0x04000048) = c ? 0x3f : 0x3e;
        PBW2_VU16(0x0400004a) = 0x3f;
        PBW2_VU16(0x04000050) = 0;
        PbW2_GpuComposeSetWindows(c == 0);
        PbW2_GpuComposeSetLevel(GPUC_DRAW);
        gc_scene_triangles(31, seed);
        if (PbW2_G3PublishedGc()) {
            PbW2_GpuComposeSetWindows(false);
            return c ? "windows composed on the GPU with the setting off" : "edge window with its own BG0 bit composed on the GPU";
        }
    }
    PbW2_GpuComposeSetWindows(false);
    PbW2_GpuComposeSetLevel(GPUC_OFF);
    PbW2_GpuComposeSetPresentState(false, false);
    PbW2_G3SetWide(false);
    snprintf(detail, size,
             "%u frames on the GPU (%u OBJ-window, %u blend), %u refused; %u px rounding (max %u); edge/off on CPU",
             frames, owFrames, blendFrames, refused, roundDiffer, maxDelta);
    return frames >= 20 ? NULL : detail;
}

/* GPU compositor brightness effects (setting gpu_compose_bright): the
 * battle's literal BLDCNT 0x00c1 / BLDY 6 (the 3D layer darkened during
 * move animations), the field's 0x00c8 (BG3 darkened), and random
 * brighten/darken targets and factors (BLDY up to 20, clamped to 16),
 * BG1 and OBJs in front of or behind the 3D layer, translucent 3D, and
 * windows whose effect bits differ. The CPU keeps the native top for
 * these with the setting on and records which native pixels it
 * brightened; those may differ from the GPU picture by one level per
 * 5-bit channel (8-bit GPU blending), every other pixel must be equal.
 * With the setting off a brightness frame must stay on the CPU, and the
 * battle's 0x00c1 must leave the CPU without a native top as before. */
static const char *check_gc_brightness(char *detail, size_t size) {
    static u8 mask[400 * 240];
    unsigned frames = 0, refused = 0, windowFrames = 0, brightened = 0, roundDiffer = 0, maxDelta = 0;
    s_fuzz = 0x9b05688c2b3e6c1full;
    PbW2_GpuComposeSetPresentState(true, false);
    PbW2_GpuComposeSetBright(true);
    for (unsigned state = 0; state < 24; ++state) {
        gc_frame_setup();
        u16 seed = (u16)fuzz32();
        u16 bldcnt, bldy;
        if (state == 0) bldcnt = 0x00c1, bldy = 6;
        else if (state == 1) bldcnt = 0x00c8, bldy = 1;
        else {
            u16 targets = (u16)(fuzz32() & 0x3f);
            if (!targets) targets = 0x01;
            bldcnt = (u16)((fuzz32() & 1 ? 0x0080 : 0x00c0) | targets);
            bldy = (u16)(1 + fuzz32() % 20);
        }
        bool windows = state >= 16;
        PbW2_GpuComposeSetWindows(windows);
        if (windows) {
            reg_GX_DISPCNT |= (1u + fuzz32() % 3) << 13;
            for (unsigned w = 0; w < 2; ++w) {
                unsigned l = 8 + fuzz32() % 120, r = l + 1 + fuzz32() % 100, t = fuzz32() % 192, b = fuzz32() % 192;
                PBW2_VU16(0x04000040 + 2 * w) = (u16)((l << 8) | r);
                PBW2_VU16(0x04000044 + 2 * w) = (u16)((t << 8) | b);
            }
            PBW2_VU16(0x04000048) = (u16)((fuzz32() & 0x3f3f) | 0x0101);
            PBW2_VU16(0x0400004a) = (u16)((fuzz32() & 0x3f3f) | 0x0101);
        }
        PBW2_VU16(0x04000050) = bldcnt;
        PBW2_VU16(0x04000052) = 0;
        PBW2_VU16(0x04000054) = bldy;
        PBW2_VU16(0x0400006c) = 0;
        u32 alpha3d = state & 1 ? 15 : 31;
        PbW2_GpuComposeSetLevel(GPUC_OFF);
        gc_scene_triangles(31, (u16)(seed ^ 0x5555));
        PbW2_ComposeScreens(pixels, NULL);
        PbW2_GpuComposeSetLevel(GPUC_DRAW);
        gc_scene_triangles(alpha3d, seed);
        if (!PbW2_G3PublishedGc() || !gc_take_picture()) {
            if (!windows) {
                snprintf(detail, size, "state %u (bldcnt %04x bldy %u): not composed on the GPU", state, bldcnt, bldy);
                PbW2_GpuComposeSetBright(false);
                PbW2_GpuComposeSetWindows(false);
                return detail;
            }
            ++refused;
            continue;
        }
        if (!gc_reference(alpha3d, seed)) {
            PbW2_GpuComposeSetBright(false);
            return "no CPU native reference";
        }
        const u8 *cpuMask = PbW2_ComposeNativeBrightMask();
        if (!cpuMask) {
            PbW2_GpuComposeSetBright(false);
            return "CPU compose did not brighten its native top";
        }
        memcpy(mask, cpuMask, sizeof mask);
        windowFrames += windows;
        for (unsigned n = 0; n < 400 * 240; ++n) {
            brightened += mask[n];
            u16 a = s_gcRef[n], b = s_gcPic[n];
            if (a == b) continue;
            int d[3] = { (a >> 11) - (b >> 11), ((a >> 6) & 31) - ((b >> 6) & 31), (a & 31) - (b & 31) };
            unsigned m = 0;
            for (int c = 0; c < 3; ++c) {
                unsigned v = (unsigned)(d[c] < 0 ? -d[c] : d[c]);
                if (v > m) m = v;
            }
            if (m > maxDelta) maxDelta = m;
            if (!mask[n] || m > 1) {
                gc_dump();
                snprintf(detail, size, "state %u (bldcnt %04x bldy %u%s): (%u,%u) cpu %04x gpu %04x (%s)", state,
                         bldcnt, bldy, windows ? " windows" : "", n % 400, n / 400, a, b,
                         mask[n] ? "brightened, over 1 level" : "not brightened");
                PbW2_GpuComposeSetBright(false);
                PbW2_GpuComposeSetWindows(false);
                return detail;
            }
            ++roundDiffer;
        }
        ++frames;
    }
    PbW2_GpuComposeSetWindows(false);
    /* Setting off: the battle's dimming stays on the CPU, which composes
     * it at DS resolution as before (no native top). */
    gc_frame_setup();
    PbW2_GpuComposeSetBright(false);
    PBW2_VU16(0x04000050) = 0x00c1;
    PBW2_VU16(0x04000054) = 6;
    PbW2_GpuComposeSetLevel(GPUC_DRAW);
    gc_scene_triangles(31, 0x1234);
    if (PbW2_G3PublishedGc()) return "a brightness effect was GPU-composed with the setting off";
    PbW2_GpuComposeSetLevel(GPUC_OFF);
    gc_scene_triangles(31, 0x1234);
    PbW2_ComposeScreens(pixels, NULL);
    if (PbW2_NativeTop() || PbW2_ComposeNativeBrightMask()) return "the CPU kept a native top for 0x00c1 with the setting off";
    PbW2_GpuComposeSetPresentState(false, false);
    PbW2_G3SetWide(false);
    snprintf(detail, size,
             "%u frames on the GPU (%u with windows), %u refused (window edge); %u brightened px, %u differ by rounding (max %u); off stays on CPU",
             frames, windowFrames, refused, brightened, roundDiffer, maxDelta);
    return frames >= 20 && brightened ? NULL : detail;
}

/* Wide edge layouts (mega-perf-7): the surveyed uniform screens get the
 * edge-extension table (centre untouched, strips repeat the edge
 * columns); unsurveyed or non-uniform screens get none. */
static bool check_wide_edge(char *detail, size_t size) {
    static const struct { uint32_t overlay; int isTop, mainUpper; bool want; } cases[] = {
        {33, 1, 1, true}, {33, 0, 1, true}, {80, 0, 1, true}, {162, 0, 1, true}, {264, 0, 1, true},
        {170, 0, 1, true}, {149, 0, 1, true}, {170, 1, 1, false}, {170, 0, 0, false},
        {80, 1, 1, false}, {301, 0, 0, false}, {301, 1, 0, false}, {74, 0, 1, false}, {162, 1, 1, false},
        {80, 0, 0, false},
    };
    static u16 src[WL_DS_WIDTH * WL_HEIGHT], dst[WL_WIDE_WIDTH * WL_HEIGHT];
    for (unsigned i = 0; i < WL_DS_WIDTH * WL_HEIGHT; ++i) src[i] = (u16)fuzz32();
    unsigned checked = 0;
    for (unsigned c = 0; c < sizeof cases / sizeof cases[0]; ++c) {
        PbW2_SceneOverlayLoaded(cases[c].overlay);
        PbW2_WideSetFrameContext(cases[c].mainUpper);
        unsigned count = 0;
        const char *name = NULL;
        const WlPart *parts = cases[c].isTop ? PbW2_WideLayoutTop(&count, &name) : PbW2_WideLayoutBottom(&count, &name);
        PbW2_SceneOverlayUnloaded(cases[c].overlay);
        if (!!parts != cases[c].want) {
            snprintf(detail, size, "overlay %lu %s: layout %s", (unsigned long)cases[c].overlay,
                     cases[c].isTop ? "top" : "bottom", parts ? "unexpected" : "missing");
            return false;
        }
        if (!parts) continue;
        PbW2_WideApplyLayout(src, dst, parts, count);
        for (unsigned y = 0; y < WL_HEIGHT; ++y)
            for (unsigned x = 0; x < WL_WIDE_WIDTH; ++x) {
                int sx = (int)x - WL_LEFT;
                u16 want = src[y * WL_DS_WIDTH + (sx < 0 ? 0 : sx > WL_DS_WIDTH - 1 ? WL_DS_WIDTH - 1 : sx)];
                if (dst[y * WL_WIDE_WIDTH + x] != want) {
                    snprintf(detail, size, "%s: (%u,%u) wrong", name, x, y);
                    return false;
                }
            }
        ++checked;
    }
    PbW2_WideSetFrameContext(1);
    snprintf(detail, size, "%u edge screens exact, %u screens without a table", checked,
             (unsigned)(sizeof cases / sizeof cases[0]) - checked);
    return true;
}

static unsigned s_splitRan, s_splitDiffer, s_splitChecked;
static const char *check_gc_frame(char *detail, size_t size, char *blendDetail, size_t blendSize) {
    unsigned frames = 0, recomposed = 0, mutations = 0;
    unsigned long compared = 0;
    unsigned blendFrames = 0, blendDiffer = 0, blendMax = 0, blendVisible = 0;
    bool blendFailed = false;
    s_fuzz = 0x2f6b3b1c8d3a5e77ull;
    PbW2_GpuComposeSetPresentState(true, false);
    for (unsigned state = 0; state < 12; ++state) {
        gc_frame_setup();
        u16 seed = (u16)fuzz32();
        /* A different frame first, so the composed frame is never a reuse. */
        PbW2_GpuComposeSetLevel(GPUC_OFF);
        gc_scene_triangles(31, (u16)(seed ^ 0x5555));
        PbW2_ComposeScreens(pixels, NULL);

        PbW2_GpuComposeSetLevel(GPUC_DRAW);
        gc_scene_triangles(31, seed);
        if (!PbW2_G3PublishedGc()) {
            snprintf(detail, size, "state %u: frame not composed on the GPU", state);
            return detail;
        }
        if (!gc_take_picture()) {
            snprintf(detail, size, "state %u: no composed picture", state);
            return detail;
        }
        if (!gc_reference(31, seed)) return "no CPU native reference";
        unsigned first = 0, maxDelta = 0;
        unsigned differ = gc_diff(&first, &maxDelta);
        if (differ) {
            gc_dump();
            snprintf(detail, size, "state %u: %u pixels differ, first (%u,%u) cpu %04x gpu %04x", state, differ,
                     first % 400, first / 400, s_gcRef[first], s_gcPic[first]);
            return detail;
        }
        ++frames;
        compared += 400 * 240;

        /* Reused 3D frame: same triangles, BG1 scrolled: the 2D layers
         * are composed again over the held 3D texture. */
        PbW2_GpuComposeSetLevel(GPUC_DRAW);
        gc_scene_triangles(31, (u16)(seed ^ 0x2a));
        unsigned emitted0, fenced0, recomposed0, refused0;
        PbW2_GcCounters(&emitted0, &fenced0, &recomposed0, &refused0);
        PBW2_VU16(0x04000014) = (u16)((PBW2_VU16(0x04000014) + 3) & 0x1ff);
        gc_scene_triangles(31, (u16)(seed ^ 0x2a));
        unsigned emitted1, fenced1, recomposed1, refused1;
        PbW2_GcCounters(&emitted1, &fenced1, &recomposed1, &refused1);
        if (recomposed1 == recomposed0 || !gc_take_picture()) {
            snprintf(detail, size, "state %u: reused frame not recomposed", state);
            return detail;
        }
        if (!gc_reference(31, (u16)(seed ^ 0x2a))) return "no CPU native reference";
        differ = gc_diff(&first, &maxDelta);
        if (differ) {
            snprintf(detail, size, "state %u recompose: %u pixels differ, first (%u,%u) cpu %04x gpu %04x", state,
                     differ, first % 400, first / 400, s_gcRef[first], s_gcPic[first]);
            return detail;
        }
        ++recomposed;

        /* Mutation: the comparison must see a one-pixel BG1 scroll. */
        PbW2_GpuComposeSetLevel(GPUC_DRAW);
        gc_scene_triangles(31, seed);
        if (!gc_take_picture()) return "mutation: no composed picture";
        PBW2_VU16(0x04000014) = (u16)((PBW2_VU16(0x04000014) + 1) & 0x1ff);
        if (!gc_reference(31, seed)) return "no CPU native reference";
        if (!gc_diff(&first, &maxDelta)) {
            snprintf(detail, size, "state %u: a one-pixel scroll went unnoticed", state);
            return detail;
        }
        ++mutations;

        /* Translucent 3D (mega-perf-6): the CPU's 3D-over-2D blend
         * (PbW2_G3OverFine) computes the GPU compositor's 8-bit blend,
         * so a translucent frame must be GPU-composed and equal the
         * CPU picture pixel for pixel. Polygon alpha varies by state. */
        static const u32 kBlendAlpha[4] = {15, 7, 23, 1};
        u32 blendAlpha = kBlendAlpha[state & 3];
        u16 blendSeed = (u16)(seed ^ 1);
        PbW2_GpuComposeSetLevel(GPUC_DRAW);
        gc_scene_triangles(blendAlpha, blendSeed);
        if (!PbW2_G3PublishedGc() || !gc_take_picture()) {
            snprintf(blendDetail, blendSize, "FAIL state %u alpha %lu: translucent frame not GPU-composed", state,
                     (unsigned long)blendAlpha);
            blendFailed = true;
            continue;
        }
        if (!gc_reference(blendAlpha, blendSeed)) return "no CPU native reference";
        unsigned d = gc_diff(&first, &maxDelta);
        blendDiffer += d;
        if (maxDelta > blendMax) blendMax = maxDelta;
        if (d && !blendFailed) {
            snprintf(blendDetail, blendSize, "FAIL state %u alpha %lu: %u pixels differ, first (%u,%u) cpu %04x gpu %04x",
                     state, (unsigned long)blendAlpha, d, first % 400, first / 400, s_gcRef[first], s_gcPic[first]);
            blendFailed = true;
            gc_dump();
        }
        /* Readback split (mega-perf-6): the same frame converted on
         * two threads composes to the same picture. A different
         * frame before each, so neither is a reused frame. */
        PbW2_GpuComposeSetLevel(GPUC_OFF);
        gc_scene_triangles(31, (u16)(seed ^ 0x7777));
        PbW2_PicaSetReadbackSplit(true);
        unsigned splitBefore = PbW2_PicaSplitFrames();
        if (!gc_reference(blendAlpha, blendSeed)) return "no CPU native reference";
        PbW2_PicaSetReadbackSplit(false);
        s_splitRan += PbW2_PicaSplitFrames() - splitBefore;
        memcpy(s_gcPic, s_gcRef, sizeof s_gcPic);
        gc_scene_triangles(31, (u16)(seed ^ 0x7777));
        if (!gc_reference(blendAlpha, blendSeed)) return "no CPU native reference";
        s_splitDiffer += gc_diff(&first, &maxDelta);
        ++s_splitChecked;
        /* The blend must show: the same scene drawn opaque differs. */
        memcpy(s_gcPic, s_gcRef, sizeof s_gcPic);
        if (!gc_reference(31, blendSeed)) return "no CPU native reference";
        blendVisible += gc_diff(&first, &maxDelta);
        ++blendFrames;
    }
    PbW2_GpuComposeSetLevel(GPUC_OFF);
    PbW2_GpuComposeSetPresentState(false, false);
    PbW2_G3SetWide(false);
    if (!blendFailed && blendFrames == 12 && blendVisible)
        snprintf(blendDetail, blendSize, "PASS %u translucent frames equal (alpha 1/7/15/23; %u pixels blended)",
                 blendFrames, blendVisible);
    else if (!blendFailed)
        snprintf(blendDetail, blendSize, "FAIL %u translucent frames, %u pixels differ (max %u), %u blended",
                 blendFrames, blendDiffer, blendMax, blendVisible);
    snprintf(detail, size, "%u frames + %u recomposed frames equal (%lu pixels compared, 400x240 each), %u mutations caught",
             frames, recomposed, compared, mutations);
    return frames == 12 && recomposed == 12 && mutations == 12 ? NULL : detail;
}

/* 2D draw split (setting compose_split): the present runs the two
 * bands of each layer run on two cores. This runner draws both on this
 * thread with the bottom band first, so a band that read or wrote
 * another band's rows would change the picture these checks expect. */
static unsigned s_rowSplitRuns;

static bool test_row_runner(PbW2_ComposeRowsFn fn, void *ctx) {
    fn(ctx, 1);
    fn(ctx, 0);
    ++s_rowSplitRuns;
    return true;
}

static bool check_row_split(void) {
    PbW2_ComposeSetRowRunner(test_row_runner);
    PbW2_ComposeSetRowSplit(true);
    s_rowSplitRuns = 0;
    bool ok = check_clipped_objs();
    ok &= check_obj_tile_rows();
    ok &= check_sharp_text();
    ok &= check_armed_alpha() == NULL;
    ok &= check_wide_frame(false, false);
    PbW2_ComposeSetRowSplit(false);
    PbW2_ComposeSetRowRunner(NULL);
    return ok && s_rowSplitRuns > 0;
}

static const char *check_defer_mode_transitions(void) {
    const int saved = PbW2_G3DeferMode();
    const int modes[] = {2, 1, 0, 2};
    const char *failure = NULL;
    PbW2_PicaSetOptions(false, false);
    for (unsigned i = 0; i < sizeof modes / sizeof modes[0]; ++i) {
        PbW2_G3SetDeferMode(modes[i]);
        failure = checks();
        if (failure) break;
        if (PbW2_G3DeferMode() != modes[i]) {
            failure = "requested raster mode did not start";
            break;
        }
        /* The parked worker can wake on its 50 ms timeout, including
         * while the game thread owns the deferred queue. */
        svcSleepThread(60000000ll);
        failure = checks();
        if (failure) break;
    }
    PbW2_G3SetDeferMode(saved);
    PbW2_G3InterceptInit();
    return failure;
}

int main(void) {
    gfxInitDefault();
    archiveMountSdmc();
    FILE *f = fopen("sdmc:/g3-fidelity.txt", "w");
    if (f) {
        PbW2_PicaSetOptions(false, false);
        const char *failure = checks();
        if (!failure && s_gpuFrames)
            failure = "unexpected GPU work";
        fprintf(f, "CPU %s%s\n", failure ? "FAIL " : "PASS", failure ? failure : "");

        PbW2_PicaSetOptions(true, false);
        failure = PbW2_PicaEnabled() ? checks() : "GPU initialization";
        if (!failure && s_gpuFrames != 33)
            failure = "unexpected GPU frame count";
        fprintf(f, "PICA200 %s%s (%u GPU frames)\n", failure ? "FAIL " : "PASS", failure ? failure : "", s_gpuFrames);
        fprintf(f, "Battle shadow coverage %s\n", check_battle_coverage() ? "PASS" : "FAIL");
        fprintf(f, "Optional GPU outlines %s\n", check_optional_edges() ? "PASS" : "FAIL");
        fprintf(f, "Wide camera CPU %s\n", check_wide_frame(false, false) ? "PASS" : "FAIL");
        fprintf(f, "Wide camera PICA200 %s\n", check_wide_frame(true, false) ? "PASS" : "FAIL");
        fprintf(f, "Wide camera capture %s\n", check_wide_frame(true, true) ? "PASS" : "FAIL");
        fprintf(f, "Sharp text tiles %s\n", check_sharp_text() ? "PASS" : "FAIL");
        {
            const char *armed = check_armed_alpha();
            fprintf(f, "Armed alpha keeps native top and sharp text %s%s\n", armed ? "FAIL " : "PASS", armed ? armed : "");
        }
        fprintf(f, "Wrapped texture and upload reuse %s\n", check_wrapped_texture() ? "PASS" : "FAIL");
        {
            bool ok = check_pica_storage_eviction();
            fprintf(f, "PICA texture eviction re-init %s", ok ? "PASS" : "FAIL");
            if (!ok) fprintf(f, " (step %d; slot %u alpha %u allocs +%u)", s_evictStep, s_evictInfo[0], s_evictInfo[1], s_evictInfo[2]);
            fprintf(f, "\n");
        }
        fprintf(f, "Colliding texture keys %s\n", check_texture_tag_collision() ? "PASS" : "FAIL");
        fprintf(f, "FPS60 reserves real frame batches %s\n",
                check_mid_capacity(512, true, true) && check_mid_capacity(513, true, false) ? "PASS" : "FAIL");
        fprintf(f, "FPS60 reserves real frame vertices %s\n",
                check_mid_capacity(4096, false, true) && check_mid_capacity(4097, false, false) ? "PASS" : "FAIL");
        fprintf(f, "Pinned native frame %s\n", check_pinned_native_frame() ? "PASS" : "FAIL");
        fprintf(f, "Clipped OBJ priority %s\n", check_clipped_objs() ? "PASS" : "FAIL");
        fprintf(f, "Clipped tile rows and flips %s\n", check_obj_tile_rows() ? "PASS" : "FAIL");
        fprintf(f, "Sub-screen input cache %s\n", check_sub_cache() ? "PASS" : "FAIL");
        fprintf(f, "PICA frame reuse %s\n", check_frame_reuse() ? "PASS" : "FAIL");
        failure = check_buffer_depth(true, false);
        fprintf(f, "PICA Z and W depth %s%s\n", failure ? "FAIL " : "PASS", failure ? failure : "");
        failure = check_buffer_depth(false, false);
        fprintf(f, "CPU Z and W depth %s%s\n", failure ? "FAIL " : "PASS", failure ? failure : "");
        failure = check_buffer_depth(true, true);
        fprintf(f, "Edge-marking fallback Z and W depth %s%s\n", failure ? "FAIL " : "PASS", failure ? failure : "");
        fprintf(f, "Overlapping texture banks CPU %s\n", check_overlapping_texture(false) ? "PASS" : "FAIL");
        fprintf(f, "Overlapping texture banks PICA %s\n", check_overlapping_texture(true) ? "PASS" : "FAIL");
        fprintf(f, "Post-VBlank GPU textures %s\n", check_vblank_textures() ? "PASS" : "FAIL");
        fprintf(f, "GX fast float conversion %s\n", check_fast_float() ? "PASS" : "FAIL");
        static char detail[160];
        failure = check_fast_paths(false, detail, sizeof detail);
        fprintf(f, "GX fast paths CPU %s %s\n", failure ? "FAIL" : "PASS", detail);
        failure = check_fast_paths(true, detail, sizeof detail);
        fprintf(f, "GX fast paths PICA200 %s %s\n", failure ? "FAIL" : "PASS", detail);
        failure = check_gc_atlas(detail, sizeof detail);
        fprintf(f, "GPU compose atlas vs text BG %s %s\n", failure ? "FAIL" : "PASS", detail);
        PbW2_PicaSetOptions(true, false);
        failure = PbW2_PicaEnabled() ? check_gc_pica(detail, sizeof detail) : "GPU initialization";
        fprintf(f, "GPU compose pass vs CPU layers %s %s\n", failure ? "FAIL" : "PASS", failure ? failure : detail);
        failure = PbW2_PicaEnabled() ? check_gc_objs(detail, sizeof detail) : "GPU initialization";
        fprintf(f, "GPU compose OBJs vs CPU %s %s\n", failure ? "FAIL" : "PASS", failure ? failure : detail);
        static char blendDetail[160];
        blendDetail[0] = 0;
        failure = PbW2_PicaEnabled() ? check_gc_frame(detail, sizeof detail, blendDetail, sizeof blendDetail)
                                     : "GPU initialization";
        fprintf(f, "GPU compose native frame vs CPU %s %s\n", failure ? "FAIL" : "PASS", failure ? failure : detail);
        fprintf(f, "GPU compose translucent 3D vs CPU %s\n", blendDetail[0] ? blendDetail : "FAIL not run");
        failure = PbW2_PicaEnabled() ? check_gc_effects(detail, sizeof detail) : "GPU initialization";
        fprintf(f, "GPU compose effects and master brightness vs CPU %s %s\n", failure ? "FAIL" : "PASS",
                failure ? failure : detail);
        failure = PbW2_PicaEnabled() ? check_gc_alpha(detail, sizeof detail) : "GPU initialization";
        fprintf(f, "GPU compose alpha blend vs CPU %s %s\n", failure ? "FAIL" : "PASS", failure ? failure : detail);
        failure = PbW2_PicaEnabled() ? check_gc_windows(detail, sizeof detail) : "GPU initialization";
        fprintf(f, "GPU compose windows vs CPU %s %s\n", failure ? "FAIL" : "PASS", failure ? failure : detail);
        failure = PbW2_PicaEnabled() ? check_gc_brightness(detail, sizeof detail) : "GPU initialization";
        fprintf(f, "GPU compose brightness vs CPU %s %s\n", failure ? "FAIL" : "PASS", failure ? failure : detail);
        failure = PbW2_PicaEnabled() ? check_gc_bitmap(detail, sizeof detail) : "GPU initialization";
        fprintf(f, "GPU compose bitmap BGs vs CPU %s %s\n", failure ? "FAIL" : "PASS", failure ? failure : detail);
        failure = PbW2_PicaEnabled() ? check_gc_sharp_text(detail, sizeof detail) : "GPU initialization";
        fprintf(f, "GPU compose sharp text ink vs CPU %s %s\n", failure ? "FAIL" : "PASS", failure ? failure : detail);
        failure = PbW2_PicaEnabled() ? check_gc_bottom(detail, sizeof detail) : "GPU initialization";
        fprintf(f, "GPU compose bottom screen vs CPU %s %s\n", failure ? "FAIL" : "PASS", failure ? failure : detail);
        failure = PbW2_PicaEnabled() ? check_gc_stereo(detail, sizeof detail) : "GPU initialization";
        fprintf(f, "GPU compose stereo pair vs CPU %s %s\n", failure ? "FAIL" : "PASS", failure ? failure : detail);
        fprintf(f, "Wide edge layouts %s %s\n", check_wide_edge(detail, sizeof detail) ? "PASS" : "FAIL", detail);
        fprintf(f, "Readback split identical %s (%u frames compared, %u converted split, %u pixels differ)\n",
                s_splitChecked == 12 && s_splitRan == 12 && !s_splitDiffer ? "PASS" : "FAIL", s_splitChecked,
                s_splitRan, s_splitDiffer);
        {
            bool ok = check_row_split();
            fprintf(f, "2D draw split, bands swapped %s (%u split runs)\n", ok ? "PASS" : "FAIL", s_rowSplitRuns);
        }
        failure = check_defer_mode_transitions();
        fprintf(f, "Raster worker mode switches %s%s\n", failure ? "FAIL " : "PASS", failure ? failure : "");
        fclose(f);
    }
    for (;;)
        svcSleepThread(1000000000);
}
