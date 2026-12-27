/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include "nitro/fx.h"
#include <stdbool.h>
#include <stddef.h>

enum { PBW2_NATIVE_TOP_WIDTH = 400, PBW2_NATIVE_TOP_HEIGHT = 240 };

/* The battle stereo split row (DS screen rows): the horizon between
 * the foe zone and the player zone, shared by the 3D battle lock's
 * foe offset (g3_raster.c submit_triangle) and the 2D FOE DEEPER row
 * split (ds2d_compose.c compose_text_bg) so both step at the same
 * row. Derived from the decomp's battle scene: the stage grounds
 * stand at z = +5.449 (player) and z = -12.718 (foe) --
 * GROUND_POSITIONS in src/battle/graphic/btlv_stage.c -- and the
 * default battle camera (btlv_camera.c: pos (6.7, 6.7, 17.3),
 * target (0, 2.6, 0), perspective cot = 0xf97/0x399 per
 * MTX_PerspectiveW) projects the ground-plane midpoint between
 * them (z = -3.63) to DS row 128.9. Cross-check in SoulSilver's
 * edge terms (its 128 = foe platform ends ~120, yours starts
 * ~140): for ground radii of 5-7 units the inter-platform gap
 * spans rows ~115-146, midpoint 130-132. Hence 130. */
enum { PBW2_BATTLE_SPLIT_ROW = 130 };

void PbW2_G3SetWide(bool enabled);
void PbW2_G3SetNativeWide(int mode);
bool PbW2_G3NativeUnit(void);
bool PbW2_G3WideCamera(void);
bool PbW2_G3NativeBounds(void);
/* The wide toggle itself (DISPLAY_WIDE_FIELD), without the per-frame
 * camera conditions: the 2D layout path keys off the toggle alone. */
bool PbW2_G3WideEnabled(void);
/* The published frame's shape, for compose-time decisions. */
bool PbW2_G3PublishedWide(void);
bool PbW2_G3PublishedNative(void);
/* Whether the published frame was composed on the GPU (gpu_compose =
 * draw, grok/mega-perf-5): its picture is the GPU compositor's output
 * (PbW2_GcNewestDone), and the published 3D image is the last one
 * read back. */
bool PbW2_G3PublishedGc(void);

void PbW2_G3RasterReset(void);
/* A new G3D system (zone/scene transition): drop the PICA texture cache
 * and the raster side's cross-zone survivors. Called from
 * GFL_G3DSysCreate, which FieldRoutine_Open runs once per zone entry. */
void PbW2_G3RasterInvalidateZone(void);
/* Software rasterization can begin before the GX swap command. */
void PbW2_G3RasterSetWBuffer(bool enabled);
/* Hold a queued GPU swap until the VBlank texture transfers finish. */
void PbW2_G3RasterDeferSwap(bool enabled);
/* Restart bounded renderer diagnostics at the start of a field zone. */
void PbW2_G3RasterTraceScene(void);
void PbW2_G3RasterCommand(u32 opcode, const u32 *args, const MtxFx44 *clip,
                         const MtxFx44 *texture, const MtxFx44 *vector);

/* Deferred submission (g3_thread, g3_intercept.c). The raster reads a
 * few inputs that the game thread can change between recording a
 * command and the raster running it: the 3D registers and settings
 * that start_frame samples, and the VRAMCNT bank mappings that every
 * textured triangle reads. The recorder captures them on the game
 * thread and hands the raster its copy; NULL (the default, and after
 * every drain) means read them live, exactly as before. */
typedef struct {
    u32 clearColor, fogColor;
    u16 clearDepth, disp3dcnt, alphaRef, fogOffset;
    u16 toon[32], edge[8];
    u8 fogDensity[32];
    u8 capture, wide, battle, stereo2d, parallax, stereoShift, replaying, pica, picaSkipEdges;
    unsigned fieldNotes;
} PbW2_G3FrameRegs;
void PbW2_G3RasterCaptureFrameRegs(PbW2_G3FrameRegs *out);
void PbW2_G3RasterUseFrameRegs(const PbW2_G3FrameRegs *regs);
/* The seven VRAMCNT A-G bytes, or NULL for the live registers. */
void PbW2_G3RasterUseVramcnt(const u8 *vramcnt);
/* A swap held by DeferSwap, or by the g3_thread runner, and not yet
 * published. */
bool PbW2_G3RasterSwapPending(void);
/* Banks A-G (bit 0 = A) whose texture bytes the GPU frame being built
 * still reads at publish; 0 without GPU geometry. Read it only while
 * the raster is idle (no g3 worker run in progress). */
u32 PbW2_G3RasterGpuSourceBanks(void);
/* SWAP_BUFFERS run by the g3_thread runner (never publishes), and the
 * game thread's publish of one that the direct path would have
 * published at once (after every drain). */
void PbW2_G3RasterQueuedSwap(u32 flags, bool capture);
void PbW2_G3RasterPublishQueuedSwap(void);
/* The single presenter can borrow the native frame until it finishes composing. */
/* eyeShiftPx (stereo, present-driven): 0 = flat (the historical path,
 * byte-identical). >0 = right eye, <0 = left eye; magnitude is the
 * per-eye disparity in DS pixels at the far plane. The 3D layer is
 * sampled with a depth-graded offset when the published frame carries
 * depth (CPU-rasterized Z-buffer frames), and with a uniform offset
 * otherwise (GPU frames, W-buffer frames) — the SoulSilver layer-shift
 * model: the 3D world sits behind the screen plane, 2D layers and HUD
 * stay at screen depth. */
bool PbW2_G3RasterComposite(u16 *rgb565, const u8 *window, u8 *planes, u16 *rawColors, u16 *sides, u16 backdrop,
                            const u16 **native, u32 *ink, int eyeShiftPx);
/* Stereo composite: like PbW2_G3RasterComposite, but with true
 * per-eye geometry when a right-eye frame is published for the
 * current generation. Precedence: the parallax transform frame
 * (both eyes rendered with per-vertex shifts; each eye sampled
 * unshifted from its own render) over the GX record/replay frame
 * (right eye: the replayed frame; left eye: the live frame
 * unshifted). Any mismatch falls back to the reprojection above. */
bool PbW2_G3RasterCompositeStereo(u16 *rgb565, const u8 *window, u8 *planes, u16 *rawColors, u16 *sides,
                                  u16 backdrop, const u16 **native, u32 *ink, int eyeShiftPx);
/* GX record/replay support (g3_replay.c): opaque save/restore of the
 * rasterizer's per-frame state, and the replay's side-effect-free
 * publish into the right-eye buffer. */
size_t PbW2_G3RasterStateSize(void);
void PbW2_G3RasterStateSave(void *dst);
void PbW2_G3RasterStateRestore(const void *src);
void PbW2_G3RasterPublishReplay(void);
/* Stereo: ask the rasterizer to publish per-pixel depth alongside the
 * colour frame at swap time (CPU Z-buffer frames only). Off by
 * default; present enables it only while the 3D slider is up. */
void PbW2_G3RasterSetDepthPublish(bool enabled);

/* Stereo parallax (the SoulSilver per-vertex model, port-mining find
 * #3): when enabled and the 3D slider is up, every triangle is drawn
 * twice — once per eye — with each vertex shifted in screen x by
 * sd * parOf(z), parOf(z) = 0.3 + 0.7 * z^8 over the post-divide
 * depth, so disparity is born at the vertex instead of reprojected
 * from a published picture. The right-eye frame is published beside
 * the live frame and PbW2_G3RasterCompositeStereo prefers it over
 * both the record/replay frame and the reprojection. Default on
 * (the stereo_parallax settings toggle); with it off, or with the
 * slider at zero, every frame takes the historical path unchanged.
 * SetParallaxEnabled / SetStereo2dMode are written by settings,
 * SetStereoShift by present on every present (0 = slider down). */
void PbW2_G3RasterSetParallaxEnabled(bool enabled);
/* Texture-state cache (off: its g3_tex_cache row was removed after
 * build 47 measured 9 hits per 100,000 triangles):
 * reuse the previous triangle's decoded texture binding while its
 * inputs are unchanged. Same result, less work per triangle. */
void PbW2_G3RasterSetTexStateCache(bool enabled);
/* Setting gpu_fog (default on): fog frames draw on the PICA fog unit;
 * off sends them to the software rasterizer, as before. */
void PbW2_G3RasterSetGpuFog(bool enabled);
/* Faster triangle walk (setting gpu_walk_fast, SYSTEM tab, default off):
 * reciprocal multiplications instead of five of the six float divisions
 * per vertex when the GPU draws a 3D frame. */
void PbW2_G3RasterSetWalkFast(bool enabled);
bool PbW2_G3RasterParallaxEnabled(void);
void PbW2_G3RasterSetStereoShift(int px);
/* 2D-layer depth mode for the parallax model family (SoulSilver's
 * stereo_2d): 0 = off, 1 = gentle per-priority shifts, 2 = FOE
 * DEEPER (SS's shipped mode 4: gentle + the battle foe offset and
 * the priority-3 row split). Consumed by the rasterizer (battle foe
 * offset) and by the compositor (PbW2_ComposeSetStereo2dMode). */
void PbW2_G3RasterSetStereo2dMode(int mode);
void PbW2_G3RasterSetFieldLook(int mode);
/* Game-thread scene signals for the parallax model: battle entry /
 * exit (BtlMain_ProcInit / ProcExit) and field-frame advancement
 * (the follower feed's publication point in fieldmap.c). */
void PbW2_G3RasterNoteBattle(bool inBattle);
bool PbW2_G3RasterInBattle(void);
void PbW2_G3RasterNoteFieldFrame(void);
/* Scene classes, published with each frame: the compositor's
 * stereo_2d gate keys off the class of the frame on screen, not the
 * game's current state. */
enum { PBW2_G3_SCENE_OTHER = 0, PBW2_G3_SCENE_FIELD = 1, PBW2_G3_SCENE_BATTLE = 2 };
int PbW2_G3PublishedScene(void);
/* Monotonic counter of published-frame replacements. While it is
 * unchanged, the published 3D layer (PbW2_G3RasterComposite's source)
 * is unchanged. */
unsigned PbW2_G3PublishedGeneration(void);
/* PICA has already weighted the foreground by its coverage. */
static inline u16 PbW2_G3Over(u16 fg, u16 bg, unsigned alpha) {
    if (alpha == 255) return fg;
    unsigned weight = 255 - alpha;
    unsigned r = (fg >> 11) + (((bg >> 11) * weight + 127) / 255);
    unsigned g = ((fg >> 5) & 63) + ((((bg >> 5) & 63) * weight + 127) / 255);
    unsigned b = (fg & 31) + (((bg & 31) * weight + 127) / 255);
    return ((r > 31 ? 31 : r) << 11) | ((g > 63 ? 63 : g) << 5) | (b > 31 ? 31 : b);
}
/* The 3D layer over the 2D picture on the native (400x240) top, as
 * the GPU compositor's blend computes it (grok/mega-perf-6): the 3D
 * pixel's full 8-bit colour c (its RGB555 bits + the low bits kept in
 * the native fine plane), the layer under it widened to 8 bits the
 * way the GPU pass uploads it (r,b: x<<3|x>>2; green from its 565
 * value: g<<2|g>>4), then per channel round(c + d*(255-a)/255),
 * clamped to 255 and cut to 5 bits like the RGB5A1 output transfer;
 * green's low 565 bit is 0. Equal to PbW2_G3Over's result within 2
 * levels (Over blends the already-truncated 5-bit colour). Display
 * path only. */
static inline u16 PbW2_G3OverFine(u16 px555, u16 fine, u16 bg, unsigned alpha) {
    if (alpha == 255) return (u16)(((px555 & 31) << 11) | (((px555 >> 5) & 31) << 6) | ((px555 >> 10) & 31));
    unsigned c[3] = {((px555 & 31) << 3) | (fine & 7), (((px555 >> 5) & 31) << 3) | ((fine >> 3) & 7),
                     (((px555 >> 10) & 31) << 3) | ((fine >> 6) & 7)};
    unsigned r = bg >> 11, g = (bg >> 5) & 63, b = bg & 31;
    unsigned d[3] = {(r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)};
    unsigned w = 255 - alpha, o[3];
    for (int i = 0; i < 3; ++i) {
        unsigned v = (c[i] * 255 + d[i] * w + 127) / 255;
        o[i] = (v > 255 ? 255 : v) >> 3;
    }
    return (u16)((o[0] << 11) | (o[1] << 6) | o[2]);
}
const u8 *PbW2_G3NativeAlpha(void);
const u16 *PbW2_G3NativeFine(void);
void PbW2_G3ReleaseNative(void);
/* Copy the DS 3D layer, including the validity bit used for capture. */
void PbW2_G3RasterCapture(u16 *rgb555);
/* Called on the geometry thread before an upload overwrites LCDC memory. */
void PbW2_G3RasterBeforeLcdcWrite(u32 address, u32 bytes);

/* Followers Stage 1: the port-owned follower texture. The follower
 * quad is submitted with this magic TEXIMAGE address (a PLTT16
 * texture there would run past the end of texture VRAM, so no real
 * draw can use it, as in the Platinum port).
 * texture_pixel() serves texels from the registered strip instead of
 * VRAM, on both the CPU rasterizer and the PICA upload path
 * (gpu_texel funnels through texture_pixel). The strip contains eight
 * square PLTT16 frames, with 32- or 64-pixel sides.
 * `generation` increments on every identity/palette change and is
 * folded into the PICA cache key so a cached upload can never go
 * stale across a follower change. */
#define PBW2_FOLLOWER_TEX_ADDR 0x7FFF8u
#define PBW2_FIELD_SPRITE_ADDRESS(slot) (PBW2_FOLLOWER_TEX_ADDR - (slot) * 8u)
#define PBW2_FIELD_SPRITE_SLOTS 7
void PbW2_G3SetFieldSprite(unsigned slot, const u8 *indices, const u16 *palette, unsigned frameSize);
