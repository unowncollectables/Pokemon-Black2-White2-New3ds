/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "g3_raster.h"
#include <stdint.h>
#include "btl_prof.h"
#include "g3_fast.h"
#include "field_depth.h"
#include "native_wide.h"
#include "fps60.h"
#include "g3_intercept.h"

#include "g3_replay.h"
#include "host.h"
#include "nitro/gx.h"
#include "vram_host.h"
#ifdef PBW2_GPU_GEOMETRY
#include "g3_pica.h"
#include "gc_atlas.h"
#include "gpu_compose.h"
#include "log.h"
#endif

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { WIDTH = 256, HEIGHT = 192, PIXELS = WIDTH * HEIGHT, WIDE_WIDTH = 320, MAX_PIXELS = WIDE_WIDTH * HEIGHT };

typedef struct {
    float x, y, z, w, s, t;
    float r, g, b;
} Vertex;

typedef struct {
    Vertex vertex;
    unsigned outside;
    u16 run; /* 60 fps field: the vertex's run (fps60.c) */
} ClipVertex;

typedef struct {
    const u8 *bank[4];
} TextureSlot;

typedef struct {
    TextureSlot tiles[4];
    TextureSlot palette[6];
    unsigned param, format, width, height, address, paletteAddress;
#ifdef PBW2_GPU_GEOMETRY
    PicaTextureKey key;
#endif
} Texture;

typedef struct {
    u16 color[MAX_PIXELS];
    float depth[MAX_PIXELS];
    u8 translucentId[MAX_PIXELS];
    u8 opaqueId[MAX_PIXELS];
    u8 shadowMask[MAX_PIXELS];
    u8 fogAlpha[MAX_PIXELS];
} Frame;

#ifdef PBW2_GPU_GEOMETRY
/* GPU compositor stage 2 (grok/mega-perf-5): the frame the game
 * thread builds for a GPU-composed native frame, and whether the
 * published frame is one (its picture then exists only as the GPU
 * compositor's output; s_display keeps the last read-back image). */
static GcFrame s_gcFrame;
static bool s_publishedGc;
/* The frame's stereo pair goes to the GPU compositor (setting
 * gpu_compose_stereo): built in render_with_pica, dropped by the left
 * eye's walk on translucent 3D (see render_eye_with_pica). */
static bool s_gcStereo;
/* The last render_eye_with_pica drew both stereo eyes in one finish
 * (setting stereo_one_pass). */
static bool s_eyesOnePass;
enum { NATIVE_BUFFERS = 3 };
static u16 s_nativeFrames[NATIVE_BUFFERS][PBW2_NATIVE_TOP_WIDTH * PBW2_NATIVE_TOP_HEIGHT];
static u8 s_nativeAlpha[NATIVE_BUFFERS][PBW2_NATIVE_TOP_WIDTH * PBW2_NATIVE_TOP_HEIGHT];
/* Each native pixel's low colour bits (PbW2_G3OverFine). */
static u16 s_nativeFine[NATIVE_BUFFERS][PBW2_NATIVE_TOP_WIDTH * PBW2_NATIVE_TOP_HEIGHT];
static u8 s_drawAlpha[2][MAX_PIXELS], s_displayAlpha[2][MAX_PIXELS];
static bool s_hasAlpha[2];
static unsigned s_nativeDisplayed, s_nativeDraw;
static unsigned s_nativeReader = NATIVE_BUFFERS;
static bool s_nativeFrame, s_haveNative;
static bool s_unitBuffer[NATIVE_BUFFERS];
/* Async readback (Build 24): display state of the GPU frame currently
 * in flight, recorded when it is queued and applied when it resolves
 * at the next publish. */
static unsigned s_pendingAsyncWidth, s_pendingAsyncNativeDraw;
static bool s_pendingAsyncNative;
static int s_pendingAsyncScene;
#endif
static unsigned s_width = WIDTH, s_displayWidth = WIDTH;
static bool s_frameCapture, s_publishedCapture;
static unsigned char s_wideEnabled;
static bool s_widePrimitive;
static int s_nativeWide;
static bool s_unitTop, s_expandField;

void PbW2_G3SetNativeWide(int mode) {
    __atomic_store_n(&s_nativeWide, mode, __ATOMIC_RELAXED);
}

bool PbW2_G3NativeUnit(void) {
#ifdef PBW2_GPU_GEOMETRY
    return s_nativeReader < NATIVE_BUFFERS && s_unitBuffer[s_nativeReader];
#else
    return false;
#endif
}

void PbW2_G3SetWide(bool enabled) {
    __atomic_store_n(&s_wideEnabled, enabled, __ATOMIC_RELAXED);
}

bool PbW2_G3WideCamera(void) {
    /* The wide camera follows wide_field. The POWCNT routing bit
     * (0x04000304 bit 15) no longer narrows the render: when the bit
     * was low the frame was rasterized 256-wide, leaving no margins
     * in memory for the compositor to present, so flat frames fell
     * to bare centre even with wide_field on (uniformity drop D1,
     * class K2). Rendering wide costs ~25% more raster on frames
     * whose margins are then discarded (main engine routed to the
     * bottom screen, whose present path cannot show sides).
     * The box test conservatively includes native margins, so
     * geometry can pass the game's culling before it needs to
     * be drawn. This decision is shared: start_frame samples
     * s_width once for both the flat frame and the stereo eye
     * frames, so stereo renders follow the toggle the same way. */
    return __atomic_load_n(&s_wideEnabled, __ATOMIC_RELAXED) != 0;
}

bool PbW2_G3WideEnabled(void) {
    return __atomic_load_n(&s_wideEnabled, __ATOMIC_RELAXED) != 0;
}

/* The drawing frame(s). Buffer 0 is the canonical (left-eye) frame
 * every pre-stereo path knows; buffer 1 is the parallax model's
 * right-eye frame, drawn only while a frame's stereo state is active
 * and published into s_displayRight at swap time. s_drawing points
 * at the buffer the rasterizer is currently writing — buffer 0 at
 * every frame boundary and outside the right-eye sub-pass of
 * draw_triangle / replay_on_cpu, which restore it before returning. */
static Frame s_frameBuffers[2];
static Frame *s_drawing = &s_frameBuffers[0];
/* The shadow-mask run flag belongs to the frame being drawn (see
 * raster_triangle); buffer 1 gets its own so the two eyes' polygon
 * sequences cannot clear each other's mask. The canonical flag is
 * s_previousShadowMask (part of the replay state snapshot). */
static bool s_prevShadowRight;
static bool s_previousShadowMask;

static bool *prev_shadow_flag(void) {
    return s_drawing == &s_frameBuffers[1] ? &s_prevShadowRight : &s_previousShadowMask;
}
static u16 s_display[MAX_PIXELS];
/* Stereo (present-driven): the published frame's depth, for the
 * compositor's per-eye sampling. Only filled at swap time when
 * s_publishDepth is set, and only meaningful when s_displayHasDepth
 * (CPU-rasterized Z-buffer frames; GPU readback and W-buffer frames
 * publish colour only and the compositor falls back to a uniform
 * layer shift for them). */
static float s_displayDepth[MAX_PIXELS];
static bool s_publishDepth, s_displayHasDepth;
static float s_displayDepthRef = 1.0f;
/* GX record/replay (g3_replay.c): the right-eye geometry frame,
 * rendered by replaying the published frame's recorded command
 * stream with a shifted projection. Valid only for the publish
 * generation in s_rightGeneration; the compositor's stereo entry
 * point checks the pairing under the display lock and falls back to
 * reprojection of s_display on any mismatch. Written only by
 * PbW2_G3RasterPublishReplay, on the game thread at swap time. */
static u16 s_displayRight[MAX_PIXELS];
static unsigned s_rightWidth = WIDTH;
static unsigned s_rightGeneration;
static bool s_rightValid;
/* Stereo parallax (SoulSilver per-vertex model): the transform
 * publish — the right-eye frame rendered from the same triangle
 * stream with per-vertex parallax shifts, paired with the publish
 * generation like the replay frame but tracked separately, because
 * CompositeStereo's precedence (transform > replay > reprojection)
 * must know which producer owns s_displayRight. Written only in
 * publish_swap's locked copy, only for frames whose sampled stereo
 * state was active. */
static unsigned s_xformWidth = WIDTH;
static unsigned s_xformGeneration;
static bool s_xformValid;
/* Parallax inputs. The enabled flag and the 2D mode are written by
 * settings (apply_display), the shift by present on every present;
 * all three are atomics the game thread samples once per frame in
 * start_frame. The battle flag and the field-frame counter are
 * written on the game thread itself (battle proc hooks, the
 * follower feed's publication point), so they need no atomics. */
static unsigned char s_parallaxEnabled;
static int s_stereo2dMode;
static unsigned char s_stereoShiftPx;
static unsigned char s_battleNote;
static unsigned s_fieldFrameNotes;
static unsigned s_fieldNotesSeen;
/* The frame's sampled stereo state (start_frame): constant for the
 * whole frame, so a mid-frame slider move cannot tear a frame
 * between two disparities. s_frameStereoActive is the master gate —
 * when it is false, no shift is computed or applied anywhere and
 * every path below is the pre-parallax one. */
static bool s_frameStereoActive;
static int s_frameSd;
static bool s_frameBattle;
static int s_frameScene = PBW2_G3_SCENE_OTHER;
static int s_frameStereo2d;
static unsigned s_fieldLook;
static FieldDepth s_fieldDepth;

void PbW2_G3RasterSetFieldLook(int mode) {
    unsigned value = mode == 1 || mode == 2 ? (unsigned)mode : 0;
    __atomic_store_n(&s_fieldLook, value, __ATOMIC_RELAXED);
}
/* Per-draw battle zone override: set by emit_vertex around the two
 * submit_triangle calls that make up ONE quad (or one quad of a
 * quad strip), cleared immediately after. The battle lock's foe
 * offset is a per-DRAW quantity — SoulSilver grades it once per
 * draw — but a quad reaches submit_triangle as two triangles, and
 * deriving the zone from each triangle's own mean screen y lets
 * the two halves of a single sprite or backdrop panel take
 * OPPOSITE zones and shear along the shared diagonal by 2e
 * (the split through a battle sprite and the field
 * behind it). While this is set, submit_triangle takes the zone
 * from the whole draw's mean screen y instead of the triangle's.
 * Only the zone SIGN is carried; the magnitude is computed in
 * submit_triangle from the frame's own s_frameSd, as before. */
static bool s_drawZoneOverride;
static bool s_drawZoneFoe;
/* The published frame's scene class (publish_swap, under the display
 * lock): the compositor's stereo_2d gate reads this. */
static int s_displayScene = PBW2_G3_SCENE_OTHER;

void PbW2_G3RasterSetParallaxEnabled(bool enabled) {
    __atomic_store_n(&s_parallaxEnabled, enabled ? 1 : 0, __ATOMIC_RELAXED);
}

bool PbW2_G3RasterParallaxEnabled(void) {
    return __atomic_load_n(&s_parallaxEnabled, __ATOMIC_RELAXED) != 0;
}

void PbW2_G3RasterSetStereoShift(int px) {
    if (px < 0) px = 0;
    if (px > 6) px = 6;
    __atomic_store_n(&s_stereoShiftPx, (unsigned char)px, __ATOMIC_RELAXED);
}

void PbW2_G3RasterSetStereo2dMode(int mode) {
    if (mode < 0) mode = 0;
    if (mode > 2) mode = 2;
    __atomic_store_n(&s_stereo2dMode, mode, __ATOMIC_RELAXED);
}

void PbW2_G3RasterNoteBattle(bool inBattle) {
    s_battleNote = inBattle ? 1 : 0;
}

bool PbW2_G3NativeBounds(void) {
    int mode = __atomic_load_n(&s_nativeWide, __ATOMIC_RELAXED);
    return (mode == 1 || mode == 2) && !s_battleNote;
}

bool PbW2_G3RasterInBattle(void) {
    return s_battleNote != 0;
}

void PbW2_G3RasterNoteFieldFrame(void) {
    ++s_fieldFrameNotes;
}

int PbW2_G3PublishedScene(void) {
    return s_displayScene;
}

/* Stereo path instrumentation (Build 23): the last (mode, magnitude)
 * PbW2_G3RasterCompositeStereo logged — 0 uniform reprojection,
 * 1 depth-graded reprojection, 2 record/replay, 3 parallax
 * transform — so the log names the active stereo path once per
 * change instead of once per frame. Reset when depth publish is
 * switched off (the slider-down transition), so the next engagement
 * logs its path again. */
static int s_stereoLogMode = -1, s_stereoLogMag = -1;
/* Bumps on every publish that replaces s_display (and on reset).
 * The compositor's main-engine frame cache keys on it: while the
 * generation is unchanged, the published 3D layer is unchanged. */
static unsigned s_publishGeneration;

unsigned PbW2_G3PublishedGeneration(void) {
    return s_publishGeneration;
}

void PbW2_G3RasterSetDepthPublish(bool enabled) {
    s_publishDepth = enabled;
    if (!enabled) s_stereoLogMode = s_stereoLogMag = -1;
}
/* The game publishes a complete frame. Only the presentation thread reads it.
 * 1 is LightLock_Init's unlocked value. */
typedef int32_t PbW2LightLock; /* libctru LightLock (s32); <3ds.h> is not included here */
extern void LightLock_Lock(PbW2LightLock *lock);
extern void LightLock_Unlock(PbW2LightLock *lock);
extern int LightLock_TryLock(PbW2LightLock *lock); /* 0 = taken */
extern void HangWatch_GameWait(const char *site);
static PbW2LightLock s_displayLock = 1;
static volatile uint32_t s_displayLockOwner; /* [HANG] diagnostics: caller that took it last */
static int s_frameStarted;
static unsigned s_primitive, s_count;
static int s_inPrimitive;
static ClipVertex s_strip[4];
/* Screen-vertex cache (gx_fast, the "tri" stage; grok/mega-perf-4).
 * A strip or quad submits each strip vertex in up to three triangles,
 * and the reference viewport transform (viewport_vertex) recomputes it
 * every time: a divide and ~12 multiply-adds per vertex. Its result is a
 * pure function of the clip-space vertex, the VIEWPORT word and the
 * frame width, so an unclipped triangle can take the result computed on
 * the vertex's first submit. Each entry is tagged with the viewport and
 * width it was computed under; emit_vertex drops the entry when it
 * rewrites the strip slot, and a snapshot restore or reset drops all
 * four. state 0 = empty, 1 = transformed, 2 = rejected (w too small:
 * the reference drops the whole triangle). */
static struct {
    Vertex screen;
    u32 viewport;
    unsigned width;
    unsigned char state;
} s_stripScreen[4];
static s16 s_xyz[3];
/* GX texture coordinates use signed 12.4 fixed point. */
static s16 s_rawTexcoord[2], s_texcoord[2];
static u16 s_vertexColor, s_diffuse, s_ambient, s_specular, s_emission;
static unsigned s_lightMask;
static bool s_useShininess;
static u8 s_shininess[128];
typedef struct {
    s16 direction[3];
    s32 specularReciprocal;
    u16 color;
} LightState;
static LightState s_lights[4];
/* Lighting memo (gx_fast, the "lit" stage): the last NORMAL's colour,
 * keyed on everything lit_color reads - the normal word's 30 bits, the
 * vector matrix's 3x3 part (compared in place) and the light mask - and
 * dropped by every write to the rest of its inputs (materials, lights,
 * shininess; Reset and the snapshot restore). A repeated normal under
 * an unchanged matrix and light set (flat-shaded faces, strips sharing
 * a normal, multi-pass draws) skips the nine 64-bit products and the
 * per-light loop. */
/* grok/mega-perf-10: 256 colours instead of one. Battle models use
 * smooth per-vertex normals, so consecutive NORMALs almost never repeat
 * but the same normals recur
 * across a model's strips. The table is direct-mapped on the normal
 * word; an entry counts only under the current generation, which moves
 * on every drop and whenever the vector matrix differs from the one the
 * generation was keyed on. Exactly lit_color's result either way. */
enum { LIT_MEMO_SIZE = 256 };
static struct {
    bool valid; /* m below is the generation's matrix */
    u32 gen;
    fx32 m[3][3];
    struct {
        u32 gen, normal;
        u16 color;
        u8 lightMask;
    } e[LIT_MEMO_SIZE];
} s_litMemo;
static u32 s_polygon, s_texture, s_palette, s_viewport;
static u32 s_clearColor;
static unsigned s_clearDepth;
static bool s_requestedWBuffer, s_wBuffer;
static bool s_alphaTest;
static unsigned s_alphaRef;
static bool s_highlight;
static u16 s_toon[32];
static bool s_edgeEnabled;
static u16 s_edgeColors[8];
typedef struct {
    /* gpu: this frame's fog draws on the PICA fog unit (setting
     * gpu_fog) instead of sending the frame to the software path. */
    bool enabled, alphaOnly, gpu;
    unsigned offset, shift;
    u32 color;
    u8 density[32];
} FogState;
static FogState s_fog;
/* Setting gpu_fog (SYSTEM tab, default on): fog frames (rain, haze)
 * stay on the GPU. Off sends them to the software rasterizer, as
 * before (4 fps in the field in the rain on hardware).
 *
 * The settings menu applies this on the host (present) thread, not the
 * game thread. It used to drain the g3_thread queue from there, which
 * races the game thread's recording: the drain's target went stale and
 * it waited forever, freezing the screen while the game and sound ran
 * on after a settings change.
 * The setter now only stores the wish; start_frame, which runs in queue
 * order on whichever thread rasterizes, takes it for the next frame. */
static bool s_gpuFogSetting = true;
static bool s_gpuFogWant = true;

void PbW2_G3RasterSetGpuFog(bool enabled) {
    bool was = __atomic_exchange_n(&s_gpuFogWant, enabled, __ATOMIC_RELAXED);
    if (was != enabled)
        Log_Line("GPU", "fog on the GPU: %s (setting gpu_fog, SYSTEM tab)", enabled ? "on" : "off");
}

/* Faster triangle walk (setting gpu_walk_fast, SYSTEM tab, off by
 * default): render_eye_with_pica's walk builds three PICA vertices per triangle
 * with six float divisions each (1/W, the two viewport scales and the
 * three colour channels). With it on, five become multiplications by
 * reciprocals computed once an eye; only 1/W stays a division. The
 * results can differ from the divisions in the last bit of a 32-bit
 * float, which the GPU's 24-bit vertex floats do not keep. */
static bool s_walkFast;

void PbW2_G3RasterSetWalkFast(bool enabled) {
    if (enabled != __atomic_load_n(&s_walkFast, __ATOMIC_RELAXED))
        Log_Line("GPU", "faster triangle walk: %s (setting gpu_walk_fast, SYSTEM tab)", enabled ? "on" : "off");
    __atomic_store_n(&s_walkFast, enabled, __ATOMIC_RELAXED);
}

#ifdef PBW2_GPU_GEOMETRY
/* One line per new fog setup (the first eight of a boot) and a count
 * every 600 GPU fog frames, so a log shows when rain or haze is up. */
static void log_gpu_fog(void) {
    static unsigned frames, lines;
    static u32 lastColor = ~0u, lastOffset = ~0u;
    ++frames;
    if (lines < 8 && (s_fog.color != lastColor || s_fog.offset != lastOffset)) {
        ++lines;
        lastColor = s_fog.color;
        lastOffset = s_fog.offset;
        Log_Line("GPU", "fog on the GPU: colour %05x alpha %u, offset %04x, shift %u, density %u..%u, clear fog %u "
                 "(setting gpu_fog, SYSTEM tab)",
                 (unsigned)(s_fog.color & 0x7fff), (unsigned)((s_fog.color >> 16) & 31), s_fog.offset >> 9,
                 s_fog.shift, s_fog.density[0], s_fog.density[31],
                 (s_clearColor & REG_G3X_CLEAR_COLOR_F_MASK) ? 1u : 0u);
    }
    if (frames % 600 == 0) Log_Line("GPU", "fog on the GPU: %u fog frames so far", frames);
}
#endif
enum { FOG_ENABLED = 0x80, FOG_CLEAR_DEPTH = 0x40 };
#ifdef PBW2_GPU_GEOMETRY
enum { GPU_TRIANGLES_MAX = 8192, GPU_TEXTURES_MAX = 256 };
typedef struct {
    Vertex vertex[3];
    /* Stereo parallax: the per-vertex eye shifts submit_triangle
     * computed for this triangle (screen pixels; zero while the
     * model is inactive). Part of the struct on purpose: the
     * frame-reuse memcmp in render_with_pica covers them, so a
     * slider move invalidates reuse exactly like a geometry change. */
    float shL[3], shR[3];
    u32 polygon;
    unsigned material;
    /* 60 fps field: each vertex's run (fps60.c), FPS60_NO_RUN when
     * the setting is off. runPad keeps the struct free of unwritten
     * padding, which the frame-reuse memcmp would compare. */
    u16 run[3], runPad;
} GpuTriangle;

typedef struct {
    unsigned triangles, materials, width, alphaRef, flags;
    u32 clearColor, clearDepth;
    u32 fog; /* fog_key(): a frame reuses only under the same fog */
} PicaFrameKey;

static GpuTriangle s_geometry[2][GPU_TRIANGLES_MAX];
static GpuTriangle *s_gpuTriangles = s_geometry[0], *s_previousTriangles = s_geometry[1];
static PicaFrameKey s_previousFrame;
static PicaTextureKey s_previousTextures[GPU_TEXTURES_MAX];
static bool s_previousGpuFrame, s_reusedFrame;
static Texture s_gpuMaterials[GPU_TEXTURES_MAX];
static unsigned s_gpuCount, s_gpuMaterialCount, s_lastMaterial;
/* 60 fps field: the runs of the triangle being submitted, and whether
 * this frame draws the in-between picture (fps60.c). */
static u16 s_triRuns[3] = {FPS60_NO_RUN, FPS60_NO_RUN, FPS60_NO_RUN};
static bool s_fps60Frame;
/* Material memo (gx_fast, the "tri" stage). On GPU frames a triangle
 * needs only its material index, but texture_state() builds the whole
 * 224-byte Texture (bank tables and seven bank revisions) and
 * gpu_material() compares its key, per submitted triangle. The memo
 * keeps the inputs of the last gpu_material() call and its answer. The
 * key is a pure function of TEXIMAGE_PARAM, PLTT_BASE, the VRAMCNT A-G
 * mappings and the bank revisions (texture_state's cache argument: an
 * unchanged global VRAM revision, read before the build, means
 * unchanged bank revisions), and gpu_material() of an unchanged key
 * against an append-only material list returns the same index and
 * leaves s_lastMaterial as it is. s_materialGen moves whenever the list
 * or s_lastMaterial is reset or edited (frame start, snapshot restore,
 * the publish-time rebinding), which drops the memo. */
typedef struct {
    u32 gen, texture, palette, revision;
    u8 vramcnt[8];
} MaterialInputs;
static struct {
    bool valid;
    MaterialInputs in;
    unsigned material;
} s_matMemo;
static u32 s_materialGen;
static unsigned s_sceneSwaps;
#ifdef PBW2_GPU_GEOMETRY
/* First-GPU-frame material snapshot (scene_snapshot_diff). */
enum { SCENE_SNAP_MAX = 64 };
static struct {
    unsigned count;
    bool taken;
    PicaTextureKey key[SCENE_SNAP_MAX];
    u32 param[SCENE_SNAP_MAX], palette[SCENE_SNAP_MAX];
} s_sceneSnap;
#endif
static u32 s_gpuSourceBanks;
static bool s_gpuFrame;
static bool s_deferSwap, s_pendingSwap;
/* The pending swap is one the g3_thread runner reached that the
 * direct path would have published at its SWAP_BUFFERS (not a held
 * GPU swap): the game thread publishes it at its next drain. */
static bool s_pendingSwapDirect;
/* Sampled-timing counters for the [PERF2] gx split (btl_prof.h). */
static u32 s_triSample, s_texSample, s_vtxSample, s_litSample;
static u32 s_pendingSwapFlags;
enum {
    GPU_FALLBACK_EDGE = 1u << 0,
    GPU_FALLBACK_FOG = 1u << 1,
    GPU_FALLBACK_TOON = 1u << 2,
    GPU_FALLBACK_SHADOW = 1u << 3,
    GPU_FALLBACK_CAPACITY = 1u << 4,
    GPU_FALLBACK_BATCH = 1u << 5,
};

static unsigned s_fallbackReported;

static void report_gpu_fallback(unsigned reason, const char *name) {
    if (s_fallbackReported & reason) return;
    s_fallbackReported |= reason;
    Log_Line("GPU", "software geometry fallback: %s", name);
}

static void report_geometry_rate(bool gpu, bool reused) {
    extern u64 svcGetSystemTick(void);
    const u64 ticksPerSecond = 268111856;
    static u64 windowStart;
    static unsigned frames, gpuFrames, reusedFrames;
    u64 now = svcGetSystemTick();
    if (!windowStart) {
        windowStart = now;
        return;
    }
    gpuFrames += gpu && !reused;
    reusedFrames += reused;
    ++frames;
    u64 elapsed = now - windowStart;
    if (elapsed >= 4 * ticksPerSecond) {
        unsigned rate = (unsigned)(frames * ticksPerSecond * 10 / elapsed);
        /* The fallback mask rides the periodic line so one read of a
         * diagnostics show which scenes are leaving the GPU path
         * (1 edge, 2 fog, 4 toon, 8 shadow, 16 capacity, 32 batch). */
        Log_Line("PERF", "GX swaps %u.%u fps (%u GPU, %u CPU, %u reused, fallback 0x%02x)",
                 rate / 10, rate % 10, gpuFrames, frames - gpuFrames - reusedFrames, reusedFrames,
                 s_fallbackReported);
        windowStart = now;
        frames = gpuFrames = reusedFrames = 0;
    }
}
#endif

/* A sleeping lock, not a spin (build 98 hang): the published frame is
 * locked by the g3 worker (core 2, priority 0x31) and by the compose
 * worker (core 2, 0x30) for the stereo right eye. The 3DS scheduler
 * never runs a lower-priority thread while a higher one on the same
 * core is runnable, so a compose worker spinning on a lock the g3
 * worker held could spin forever: the present loop then waited on the
 * compose job and the game thread on the g3 queue. LightLock waiters
 * sleep in the kernel, so the holder always gets the core back. */
__attribute__((noinline)) static void lock_display(void) {
    if (LightLock_TryLock(&s_displayLock)) {
        /* Contended (slow path only): name the wait for the watchdog. */
        HangWatch_GameWait("g3 display lock");
        LightLock_Lock(&s_displayLock);
        HangWatch_GameWait(NULL);
    }
    s_displayLockOwner = (uint32_t)(uintptr_t)__builtin_return_address(0);
}

int32_t PbW2_G3DisplayLockInfo(uint32_t *owner) {
    *owner = s_displayLockOwner;
    return __atomic_load_n(&s_displayLock, __ATOMIC_RELAXED);
}

static void unlock_display(void) {
    LightLock_Unlock(&s_displayLock);
}

void PbW2_G3RasterSetWBuffer(bool enabled) {
    PbW2_G3DeferDrain(); /* queued commands first (g3_thread) */
    s_requestedWBuffer = enabled;
}

void PbW2_G3RasterReset(void) {
    field_depth_begin(&s_fieldDepth, 0);
    PbW2_G3DeferDrain(); /* queued commands first (g3_thread) */
    s_requestedWBuffer = false;
    lock_display();
    memset(s_display, 0, sizeof s_display);
    s_publishGeneration++;
    s_displayWidth = WIDTH;
    s_publishedCapture = false;
    s_rightValid = false;
    s_xformValid = false;
    s_displayScene = PBW2_G3_SCENE_OTHER;
#ifdef PBW2_GPU_GEOMETRY
    s_haveNative = false;
    s_hasAlpha[0] = s_hasAlpha[1] = false;
    s_previousGpuFrame = false;
#endif
    unlock_display();
    s_frameStarted = s_inPrimitive = 0;
#ifdef PBW2_GPU_GEOMETRY
    s_gpuCount = 0;
    s_sceneSwaps = 0;
    s_sceneSnap.taken = false;
    PbW2_Fps60Reset();
    s_fps60Frame = false;
    ++s_materialGen;
    s_deferSwap = s_pendingSwap = s_pendingSwapDirect = false;
#endif
    s_count = 0;
    memset(s_stripScreen, 0, sizeof s_stripScreen);
    memset(s_xyz, 0, sizeof s_xyz);
    memset(s_rawTexcoord, 0, sizeof s_rawTexcoord);
    memset(s_texcoord, 0, sizeof s_texcoord);
    s_polygon = (31u << 16) | (3u << 6);
    s_vertexColor = 0x7fff;
    s_diffuse = s_ambient = s_specular = s_emission = 0;
    s_lightMask = 0;
    s_useShininess = false;
    memset(s_shininess, 0, sizeof s_shininess);
    memset(s_lights, 0, sizeof s_lights);
    s_litMemo.valid = false;
    s_texture = s_palette = 0;
    s_viewport = GX_PACK_VIEWPORT_PARAM(0, 0, WIDTH - 1, HEIGHT - 1);
    PbW2_G3ReplayInvalidate();
}

/* Defined below; the replay publish mirrors publish_swap's tail. */
static void start_frame(void);
static void apply_edge_colors(void);
static void apply_fog(void);

/* GX record/replay: the rasterizer's complete per-frame state — every
 * attribute and register snapshot a command can observe. Deliberately
 * NOT included: the published display state (s_display and its kin —
 * replay publishes to its own buffer), host configuration
 * (s_wideEnabled, s_publishDepth, s_requestedWBuffer, the deferred
 * swap flags — replay eligibility already excludes deferred swaps),
 * diagnostics (s_sceneSwaps, the fallback mask, the rate window —
 * the replay publish must not re-fire them), the GPU batch and reuse
 * state (replay is CPU-frame-only; on CPU frames the batch arrays
 * are never read, and start_frame resets their counters, which ARE
 * included below), and the follower texture (read-only while a frame
 * renders). s_drawing is excluded for the reason given in
 * g3_replay.c: its contents are dead after publish. */
typedef struct {
    unsigned width;
    bool frameCapture, widePrimitive, unitTop, expandField;
    int frameStarted, inPrimitive;
    unsigned primitive, count;
    ClipVertex strip[4];
    s16 xyz[3];
    s16 rawTexcoord[2], texcoord[2];
    u16 vertexColor, diffuse, ambient, specular, emission;
    unsigned lightMask;
    bool useShininess;
    u8 shininess[128];
    LightState lights[4];
    u32 polygon, texture, palette, viewport;
    u32 clearColor;
    unsigned clearDepth;
    bool wBuffer, previousShadowMask;
    bool alphaTest;
    unsigned alphaRef;
    bool highlight;
    u16 toon[32];
    bool edgeEnabled;
    u16 edgeColors[8];
    FogState fog;
#ifdef PBW2_GPU_GEOMETRY
    unsigned gpuCount, gpuMaterialCount, lastMaterial;
    u32 gpuSourceBanks;
    bool gpuFrame, reusedFrame, nativeFrame;
#endif
} RasterState;

size_t PbW2_G3RasterStateSize(void) {
    return sizeof(RasterState);
}

void PbW2_G3RasterStateSave(void *dst) {
    PbW2_G3DeferDrain(); /* queued commands first (g3_thread) */
    RasterState *state = dst;
    state->width = s_width;
    state->frameCapture = s_frameCapture;
    state->unitTop = s_unitTop;
    state->expandField = s_expandField;
    state->widePrimitive = s_widePrimitive;
    state->frameStarted = s_frameStarted;
    state->inPrimitive = s_inPrimitive;
    state->primitive = s_primitive;
    state->count = s_count;
    memcpy(state->strip, s_strip, sizeof state->strip);
    memcpy(state->xyz, s_xyz, sizeof state->xyz);
    memcpy(state->rawTexcoord, s_rawTexcoord, sizeof state->rawTexcoord);
    memcpy(state->texcoord, s_texcoord, sizeof state->texcoord);
    state->vertexColor = s_vertexColor;
    state->diffuse = s_diffuse;
    state->ambient = s_ambient;
    state->specular = s_specular;
    state->emission = s_emission;
    state->lightMask = s_lightMask;
    state->useShininess = s_useShininess;
    memcpy(state->shininess, s_shininess, sizeof state->shininess);
    memcpy(state->lights, s_lights, sizeof state->lights);
    state->polygon = s_polygon;
    state->texture = s_texture;
    state->palette = s_palette;
    state->viewport = s_viewport;
    state->clearColor = s_clearColor;
    state->clearDepth = s_clearDepth;
    state->wBuffer = s_wBuffer;
    state->previousShadowMask = s_previousShadowMask;
    state->alphaTest = s_alphaTest;
    state->alphaRef = s_alphaRef;
    state->highlight = s_highlight;
    memcpy(state->toon, s_toon, sizeof state->toon);
    state->edgeEnabled = s_edgeEnabled;
    memcpy(state->edgeColors, s_edgeColors, sizeof state->edgeColors);
    state->fog = s_fog;
#ifdef PBW2_GPU_GEOMETRY
    state->gpuCount = s_gpuCount;
    state->gpuMaterialCount = s_gpuMaterialCount;
    state->lastMaterial = s_lastMaterial;
    state->gpuSourceBanks = s_gpuSourceBanks;
    state->gpuFrame = s_gpuFrame;
    state->reusedFrame = s_reusedFrame;
    state->nativeFrame = s_nativeFrame;
#endif
}

void PbW2_G3RasterStateRestore(const void *src) {
    PbW2_G3DeferDrain(); /* queued commands first (g3_thread) */
    const RasterState *state = src;
    s_width = state->width;
    s_frameCapture = state->frameCapture;
    s_unitTop = state->unitTop;
    s_expandField = state->expandField;
    s_widePrimitive = state->widePrimitive;
    s_frameStarted = state->frameStarted;
    s_inPrimitive = state->inPrimitive;
    s_primitive = state->primitive;
    s_count = state->count;
    memcpy(s_strip, state->strip, sizeof s_strip);
    memset(s_stripScreen, 0, sizeof s_stripScreen);
    memcpy(s_xyz, state->xyz, sizeof s_xyz);
    memcpy(s_rawTexcoord, state->rawTexcoord, sizeof s_rawTexcoord);
    memcpy(s_texcoord, state->texcoord, sizeof s_texcoord);
    s_vertexColor = state->vertexColor;
    s_diffuse = state->diffuse;
    s_ambient = state->ambient;
    s_specular = state->specular;
    s_emission = state->emission;
    s_lightMask = state->lightMask;
    s_useShininess = state->useShininess;
    memcpy(s_shininess, state->shininess, sizeof s_shininess);
    memcpy(s_lights, state->lights, sizeof s_lights);
    s_litMemo.valid = false;
    s_polygon = state->polygon;
    s_texture = state->texture;
    s_palette = state->palette;
    s_viewport = state->viewport;
    s_clearColor = state->clearColor;
    s_clearDepth = state->clearDepth;
    s_wBuffer = state->wBuffer;
    s_previousShadowMask = state->previousShadowMask;
    s_alphaTest = state->alphaTest;
    s_alphaRef = state->alphaRef;
    s_highlight = state->highlight;
    memcpy(s_toon, state->toon, sizeof s_toon);
    s_edgeEnabled = state->edgeEnabled;
    memcpy(s_edgeColors, state->edgeColors, sizeof s_edgeColors);
    s_fog = state->fog;
#ifdef PBW2_GPU_GEOMETRY
    s_gpuCount = state->gpuCount;
    s_gpuMaterialCount = state->gpuMaterialCount;
    s_lastMaterial = state->lastMaterial;
    ++s_materialGen;
    s_gpuSourceBanks = state->gpuSourceBanks;
    s_gpuFrame = state->gpuFrame;
    s_reusedFrame = state->reusedFrame;
    s_nativeFrame = state->nativeFrame;
#endif
}

/* The replay's publish: publish_swap's CPU tail (finish the software
 * frame, copy it out under the display lock) with none of its side
 * effects — no generation bump, no rate/scene logging, no GPU reuse
 * bookkeeping. The result lands in the right-eye buffer, paired with
 * the generation the live pass just published. Called by g3_replay.c
 * only, after a recorded stream has been re-executed. */
void PbW2_G3RasterPublishReplay(void) {
    PbW2_G3DeferDrain(); /* queued commands first (g3_thread) */
    start_frame();
    apply_edge_colors();
    apply_fog();
    lock_display();
#ifdef PBW2_GPU_GEOMETRY
    s_hasAlpha[1] = false;
#endif
    s_rightWidth = s_width;
    memcpy(s_displayRight, s_drawing->color, s_width * HEIGHT * sizeof(*s_displayRight));
    s_rightGeneration = s_publishGeneration;
    s_rightValid = true;
    unlock_display();
}

static float clear_w(void) {
    return ((s_clearDepth << 9) | 511) / 4096.0f;
}

static float software_clear_depth(void) {
    if (s_wBuffer) return clear_w();
    /* The default cleared depth admits fragments on the far plane. */
    return s_clearDepth == 0x7fff ? 2.0f : s_clearDepth / 32767.0f;
}

void PbW2_G3RasterTraceScene(void) {
    PbW2_G3DeferDrain(); /* queued commands first (g3_thread) */
#ifdef PBW2_GPU_GEOMETRY
    s_sceneSwaps = 0;
    s_sceneSnap.taken = false;
#endif
}

static void clear_software_frame(void) {
    u16 color = s_clearColor & 0x7fff;
    if ((s_clearColor >> 16) & 31) color |= 0x8000;
    float depth = software_clear_depth();
    memset(s_drawing->translucentId, 0, s_width * HEIGHT);
    memset(s_drawing->opaqueId, (s_clearColor >> 24) & 63, s_width * HEIGHT);
    memset(s_drawing->shadowMask, 0, s_width * HEIGHT);
    *prev_shadow_flag() = false;
    if (s_fog.enabled) {
        unsigned fogAlpha = ((s_clearColor >> 16) & 31) | FOG_CLEAR_DEPTH;
        if (s_clearColor & REG_G3X_CLEAR_COLOR_F_MASK) fogAlpha |= FOG_ENABLED;
        memset(s_drawing->fogAlpha, fogAlpha, s_width * HEIGHT);
    }
    for (unsigned i = 0; i < s_width * HEIGHT; ++i) {
        s_drawing->color[i] = color;
        s_drawing->depth[i] = depth;
    }
}

/* Deferred submission's copies (g3_raster.h); NULL = live. */
static PbW2_G3FrameRegs s_deferRegs;
static bool s_deferRegsOn;
static u8 s_deferVramcnt[7];
static bool s_deferVramcntOn;

void PbW2_G3RasterUseFrameRegs(const PbW2_G3FrameRegs *regs) {
    s_deferRegsOn = regs != NULL;
    if (regs) s_deferRegs = *regs;
}

void PbW2_G3RasterUseVramcnt(const u8 *vramcnt) {
    s_deferVramcntOn = vramcnt != NULL;
    if (vramcnt) memcpy(s_deferVramcnt, vramcnt, sizeof s_deferVramcnt);
}

bool PbW2_G3RasterSwapPending(void) {
    return s_pendingSwap;
}

/* VRAMCNT A-G (bank 0-6) as the raster should see it. */
static inline u8 vram_ctl(unsigned bank) {
    if (s_deferVramcntOn) return s_deferVramcnt[bank];
    return PBW2_VU8(0x04000240 + bank); /* VRAMCNT_A-G are 0x240-0x246 */
}

/* Everything start_frame samples from outside the raster: the 3D
 * registers, the scene notes and the display settings. Reads only;
 * the field-note comparison stays in start_frame. */
void PbW2_G3RasterCaptureFrameRegs(PbW2_G3FrameRegs *r) {
    memset(r, 0, sizeof *r);
    r->wide = PbW2_G3WideCamera();
    r->capture = (reg_GX_DISPCAPCNT & REG_GX_DISPCAPCNT_E_MASK) != 0;
    r->clearColor = reg_G3X_CLEAR_COLOR;
    r->clearDepth = reg_G3X_CLEAR_DEPTH & 0x7fff;
    r->disp3dcnt = reg_G3X_DISP3DCNT;
    r->alphaRef = PBW2_VU16(0x04000340) & 31;
    for (unsigned i = 0; i < 32; ++i) r->toon[i] = PBW2_VU16(0x04000380 + 2 * i) & 0x7fff;
    for (unsigned i = 0; i < 8; ++i) r->edge[i] = PBW2_VU16(0x04000330 + 2 * i) & 0x7fff;
    r->fogOffset = reg_G3X_FOG_OFFSET & 0x7fff;
    r->fogColor = reg_G3X_FOG_COLOR;
    for (unsigned i = 0; i < 32; ++i) r->fogDensity[i] = PBW2_VU8(0x04000360 + i) & 127;
    r->battle = s_battleNote != 0;
    r->fieldNotes = s_fieldFrameNotes;
    r->stereo2d = (u8)__atomic_load_n(&s_stereo2dMode, __ATOMIC_RELAXED);
    r->parallax = __atomic_load_n(&s_parallaxEnabled, __ATOMIC_RELAXED) != 0;
    r->stereoShift = __atomic_load_n(&s_stereoShiftPx, __ATOMIC_RELAXED);
    r->replaying = PbW2_G3ReplayReplaying();
#ifdef PBW2_GPU_GEOMETRY
    r->pica = PbW2_PicaEnabled();
    r->picaSkipEdges = PbW2_PicaSkipEdges();
#endif
}

static void start_frame(void) {
    if (s_frameStarted) return;
    s_gpuFogSetting = __atomic_load_n(&s_gpuFogWant, __ATOMIC_RELAXED);
    PbW2_G3FrameRegs live;
    const PbW2_G3FrameRegs *r = &s_deferRegs;
    if (!s_deferRegsOn) {
        PbW2_G3RasterCaptureFrameRegs(&live);
        r = &live;
    }
    s_width = r->wide ? WIDE_WIDTH : WIDTH;
    s_frameCapture = r->capture;
    s_clearColor = r->clearColor;
    s_clearDepth = r->clearDepth;
    u16 control = r->disp3dcnt;
    s_alphaTest = (control & REG_G3X_DISP3DCNT_ATE_MASK) != 0;
    s_alphaRef = s_alphaTest ? r->alphaRef : 0;
    s_highlight = (control & REG_G3X_DISP3DCNT_THS_MASK) != 0;
    for (unsigned i = 0; i < 32; ++i) s_toon[i] = r->toon[i];
    s_edgeEnabled = (control & REG_G3X_DISP3DCNT_EME_MASK) != 0;
    if (s_edgeEnabled) {
        for (unsigned i = 0; i < 8; ++i) s_edgeColors[i] = r->edge[i];
    }
    s_fog.enabled = s_fog.gpu = false;
    if (control & REG_G3X_DISP3DCNT_FME_MASK) {
        s_fog.alphaOnly = (control & REG_G3X_DISP3DCNT_FMOD_MASK) != 0;
        s_fog.shift = (control & REG_G3X_DISP3DCNT_FOG_SHIFT_MASK) >> REG_G3X_DISP3DCNT_FOG_SHIFT_SHIFT;
        s_fog.offset = r->fogOffset << 9;
        s_fog.color = r->fogColor;
        for (unsigned i = 0; i < 32; ++i) {
            s_fog.density[i] = r->fogDensity[i];
            s_fog.enabled |= s_fog.density[i] != 0;
        }
    }
    s_frameStarted = 1;
    s_wBuffer = s_requestedWBuffer;
    /* Stereo parallax: sample the frame's stereo state once, here,
     * so it is constant for every triangle of the frame. The model
     * stays inactive unless the toggle is on, the slider is up
     * (present's shift > 0), the frame is not a DS capture (the game
     * reads those back — a shifted capture would corrupt the game's
     * own transitions) and the GX replay is not re-executing the
     * frame (its vertices arrive already shifted by the replay
     * projection; shifting them again would double the disparity).
     * The scene class is sampled unconditionally: it is published
     * with the frame for the compositor's stereo_2d gate. */
    int previousScene = s_frameScene;
    s_frameBattle = r->battle;
    if (s_frameBattle) {
        s_frameScene = PBW2_G3_SCENE_BATTLE;
    } else if (r->fieldNotes != s_fieldNotesSeen) {
        s_frameScene = PBW2_G3_SCENE_FIELD;
    } else {
        s_frameScene = PBW2_G3_SCENE_OTHER;
    }
    if (s_frameScene != previousScene) {
#ifdef PBW2_GPU_GEOMETRY
        PbW2_PicaDiscardMid();
#endif
    }
    s_fieldNotesSeen = r->fieldNotes;
    s_frameStereo2d = r->stereo2d;
    s_frameSd = 0;
    s_frameStereoActive = false;
    if (r->parallax && !s_frameCapture && !r->replaying) {
        int sd = r->stereoShift;
        if (sd > 0) {
            s_frameSd = sd;
            s_frameStereoActive = true;
        }
    }
    s_unitTop = NativeWide_UsesUnit(__atomic_load_n(&s_nativeWide, __ATOMIC_RELAXED),
                                    r->wide && !s_frameCapture, s_frameScene == PBW2_G3_SCENE_FIELD,
                                    s_frameScene == PBW2_G3_SCENE_BATTLE);
    s_expandField = s_unitTop && s_frameScene == PBW2_G3_SCENE_FIELD && !s_frameStereoActive;
    /* Sample once before either eye. Scene changes and the slider
     * reset the samples before the next field can consume them. */
    unsigned look = s_frameStereoActive && s_frameScene == PBW2_G3_SCENE_FIELD
                        ? __atomic_load_n(&s_fieldLook, __ATOMIC_RELAXED) : 0;
    field_depth_begin(&s_fieldDepth, look);
#ifdef PBW2_GPU_GEOMETRY
    if (look) {
        static unsigned frames, mapped;
        mapped += s_fieldDepth.gain > 0;
        if (++frames == 300) {
            Log_Line("PERF", "field depth: %u/%u frames adapted, look %u", mapped, frames, look);
            frames = mapped = 0;
        }
    }
    s_reusedFrame = false;
    s_gpuFrame = r->pica;
    if (s_gpuFrame && s_edgeEnabled && !r->picaSkipEdges) {
        report_gpu_fallback(GPU_FALLBACK_EDGE, "edge marking");
        s_gpuFrame = false;
    }
    if (s_gpuFrame && s_fog.enabled) {
        /* The PICA fog unit fogs colour only and indexes Z depth: an
         * alpha-only fog and a W-buffer frame keep the software fog. */
        s_fog.gpu = s_gpuFogSetting && !s_fog.alphaOnly && !s_wBuffer;
        if (s_fog.gpu) {
            log_gpu_fog();
        } else if (s_clearColor & REG_G3X_CLEAR_COLOR_F_MASK) {
            report_gpu_fallback(GPU_FALLBACK_FOG, !s_gpuFogSetting ? "fog (setting gpu_fog off)"
                                                  : s_fog.alphaOnly ? "fog (alpha only)"
                                                                    : "fog (W-buffer)");
            s_gpuFrame = false;
        }
    }
    s_gpuCount = s_gpuMaterialCount = s_lastMaterial = 0;
    ++s_materialGen;
    s_gpuSourceBanks = 0;
    if (s_gpuFrame) return;
#endif
    clear_software_frame();
    if (s_frameStereoActive) {
        /* The right eye starts from the same clear as the left. */
        s_drawing = &s_frameBuffers[1];
        clear_software_frame();
        s_drawing = &s_frameBuffers[0];
    }
}

static void add_texture_bank(TextureSlot *slot, const u8 *bank) {
    for (unsigned i = 0; i < 4; ++i) {
        if (!slot->bank[i]) {
            slot->bank[i] = bank;
            return;
        }
    }
}

static void bind_texture(Texture *t) {
    const u8 texBanks[] = {vram_ctl(0), vram_ctl(1), vram_ctl(2), vram_ctl(3)};
    for (unsigned bank = 0; bank < 4; ++bank) {
        u8 control = texBanks[bank];
        if ((control & 0x87) == 0x83) {
            add_texture_bank(&t->tiles[(control >> 3) & 3],
                             PbW2_VramMap((void *)(uintptr_t)(HW_LCDC_VRAM_A + bank * 0x20000)));
        }
    }
    if ((vram_ctl(4) & 0x87) == 0x83) {
        const u8 *base = PbW2_VramMap((void *)HW_LCDC_VRAM_E);
        for (unsigned i = 0; i < 4; ++i) add_texture_bank(&t->palette[i], base + 0x4000 * i);
    }
    const u8 palBanks[] = {vram_ctl(5), vram_ctl(6)};
    for (unsigned bank = 0; bank < 2; ++bank) {
        u8 control = palBanks[bank];
        if ((control & 0x87) == 0x83) {
            unsigned offset = (control >> 3) & 3;
            unsigned slot = (offset & 1) + ((offset & 2) << 1);
            add_texture_bank(&t->palette[slot],
                             PbW2_VramMap((void *)(uintptr_t)(HW_LCDC_VRAM_F + bank * 0x4000)));
        }
    }
#ifdef PBW2_GPU_GEOMETRY
    if (s_gpuFrame) {
        const u8 regs[] = {texBanks[0], texBanks[1], texBanks[2], texBanks[3],
                           vram_ctl(4), palBanks[0], palBanks[1]};
        for (unsigned bank = 0; bank < 7; ++bank) {
            if ((regs[bank] & 0x87) == 0x83) {
                t->key.banks |= (((regs[bank] >> 3) & 3) | 4) << (4 * bank);
                t->key.revision[bank] = PbW2_VramBankRevision(bank);
            }
        }
    }
#endif
}

static Texture texture_state_uncached(void) {
    Texture t = {0};
    t.param = s_texture;
    t.format = (s_texture >> 26) & 7;
    t.width = 8u << ((s_texture >> 20) & 7);
    t.height = 8u << ((s_texture >> 23) & 7);
    t.address = (s_texture & 0xffffu) << 3;
    t.paletteAddress = (s_palette & 0x1fffu) << (t.format == GX_TEXFMT_PLTT4 ? 3 : 4);
#ifdef PBW2_GPU_GEOMETRY
    if (s_gpuFrame && t.format) {
        t.key.param = t.param;
        t.key.palette = t.paletteAddress;
    }
#endif
    if (t.format) bind_texture(&t);
    return t;
}

/* Texture-state cache (grok/battle-texstate-cache, row removed;
 * settings.c keeps it off). texture_state() runs once
 * per submitted triangle; its result is a pure function of the
 * TEXIMAGE_PARAM and PLTT_BASE words, whether the frame is a GPU frame
 * (which adds the PICA key), the VRAMCNT A-G bank mappings (which
 * banks bind_texture maps, and where) and, for GPU frames, the bank
 * revisions it stamps into the key. Every LCDC write that can move a
 * bank revision first bumps the global VRAM revision, so an unchanged
 * global revision means unchanged bank revisions. While all of those
 * inputs match the previous call, the previous result is returned:
 * the same Texture, byte for byte, without rebuilding the bank tables
 * and re-reading seven bank revisions per triangle. Game thread only
 * (the rasterizer's submission path). */
static struct {
    bool valid, gpu;
    u32 texture, palette, revision;
    u8 vramcnt[7];
    Texture result;
} s_texStateCache;
static bool s_texStateCacheOn;
static unsigned s_texStateHits, s_texStateMisses;

/* Settings side (any thread): only the flag is shared; the game
 * thread drops the cached entry itself whenever it sees the flag off. */
void PbW2_G3RasterSetTexStateCache(bool enabled) {
    bool was = __atomic_exchange_n(&s_texStateCacheOn, enabled, __ATOMIC_RELAXED);
    if (was != enabled)
        Log_Line("GPU", "texture-state cache: %s (no setting; kept off)", enabled ? "on" : "off");
}

/* One line per 100000 cached lookups: how often the cache served. */
static void texture_state_report(void) {
    if (s_texStateHits + s_texStateMisses < 100000) return;
    Log_Line("GPU", "texture-state cache: %u hits, %u misses (last %u triangles)",
             s_texStateHits, s_texStateMisses, s_texStateHits + s_texStateMisses);
    s_texStateHits = s_texStateMisses = 0;
}

static Texture texture_state(void) {
    if (!__atomic_load_n(&s_texStateCacheOn, __ATOMIC_RELAXED)) {
        s_texStateCache.valid = false;
        return texture_state_uncached();
    }
    const u8 vramcnt[7] = {vram_ctl(0), vram_ctl(1), vram_ctl(2), vram_ctl(3),
                           vram_ctl(4), vram_ctl(5), vram_ctl(6)};
#ifdef PBW2_GPU_GEOMETRY
    bool gpu = s_gpuFrame;
#else
    bool gpu = false;
#endif
    /* Read before the result is built: a write racing the build moves
     * the revision past this value, so the next call misses. */
    u32 revision = PbW2_VramRevision();
    if (s_texStateCache.valid && s_texStateCache.texture == s_texture && s_texStateCache.palette == s_palette &&
        s_texStateCache.gpu == gpu && s_texStateCache.revision == revision &&
        !memcmp(s_texStateCache.vramcnt, vramcnt, sizeof vramcnt)) {
        ++s_texStateHits;
        texture_state_report();
        return s_texStateCache.result;
    }
    ++s_texStateMisses;
    texture_state_report();
    Texture t = texture_state_uncached();
    s_texStateCache.valid = true;
    s_texStateCache.gpu = gpu;
    s_texStateCache.texture = s_texture;
    s_texStateCache.palette = s_palette;
    s_texStateCache.revision = revision;
    memcpy(s_texStateCache.vramcnt, vramcnt, sizeof vramcnt);
    s_texStateCache.result = t;
    return t;
}

static u8 texture_byte(const Texture *t, unsigned addr) {
    const TextureSlot *slot = &t->tiles[(addr >> 17) & 3];
    unsigned offset = addr & 0x1ffff;
    if (!slot->bank[0]) return 0;
    /* Banks mapped to the same GX slot drive the data bus together. */
    u8 value = slot->bank[0][offset];
    for (unsigned i = 1; i < 4 && slot->bank[i]; ++i) value |= slot->bank[i][offset];
    return value;
}

static u16 palette_color(const Texture *t, unsigned addr) {
    unsigned slot = addr >> 14;
    if (slot >= 6 || !t->palette[slot].bank[0]) return 0;
    unsigned offset = addr & 0x3ffe;
    const TextureSlot *palette = &t->palette[slot];
    const u8 *p = palette->bank[0] + offset;
    unsigned color = p[0] | (p[1] << 8);
    for (unsigned i = 1; i < 4 && palette->bank[i]; ++i) {
        p = palette->bank[i] + offset;
        color |= p[0] | (p[1] << 8);
    }
    return color & 0x7fff;
}

static u16 weighted_color(u16 a, u16 b, unsigned wa, unsigned wb, unsigned shift) {
    u16 result = 0;
    for (unsigned c = 0; c < 15; c += 5) {
        unsigned channel = (((a >> c) & 31) * wa + ((b >> c) & 31) * wb) >> shift;
        result |= (channel > 31 ? 31 : channel) << c;
    }
    return result;
}

static int texture_coord(float coord, int size, unsigned repeat, unsigned flip) {
    /* Interpolated coordinates stay within the signed GX texture range.
     * Correct the truncate for negative fractional coordinates. */
    int n = (int)coord;
    n -= coord < n;
    if (!repeat) {
        if (n < 0) return 0;
        return n >= size ? size - 1 : n;
    }
    if (flip && (n & size)) return (size - 1) - (n & (size - 1));
    return n & (size - 1);
}

static unsigned descriptor_address(unsigned block) {
    return 0x20000 + ((block & 0x1fffc) >> 1) + ((block & 0x40000) ? 0x10000 : 0);
}

/* Followers Stage 1: port-owned follower strip (see g3_raster.h).
 * Written by the follower module on the game thread before it submits
 * the quad; read here on the same submission path (CPU raster) and at
 * swap time on the PICA upload path, still before any other follower
 * write can land. */
typedef struct {
    u8 indices[512 * 64 / 2];
    u16 palette[16];
    unsigned side;
    u32 generation;
} FieldSpriteTexture;

static FieldSpriteTexture s_fieldSprites[PBW2_FIELD_SPRITE_SLOTS];

void PbW2_G3SetFieldSprite(unsigned slot, const u8 *indices, const u16 *palette, unsigned side) {
    if (slot >= PBW2_FIELD_SPRITE_SLOTS || (side != 32 && side != 64)) return;
    FieldSpriteTexture *sprite = &s_fieldSprites[slot];
    memcpy(sprite->indices, indices, 4 * side * side);
    memcpy(sprite->palette, palette, sizeof sprite->palette);
    sprite->side = side;
    sprite->generation++;
}

static const FieldSpriteTexture *field_sprite_texture(const Texture *t) {
    unsigned offset = PBW2_FOLLOWER_TEX_ADDR - t->address;
    if (offset >= 8 * PBW2_FIELD_SPRITE_SLOTS || (offset & 7) || t->format != GX_TEXFMT_PLTT16) return NULL;
    const FieldSpriteTexture *sprite = &s_fieldSprites[offset / 8];
    return sprite->side && t->width == 8 * sprite->side && t->height == sprite->side ? sprite : NULL;
}

static u16 texture_pixel(const Texture *t, unsigned x, unsigned y, unsigned *alpha) {
    *alpha = 31;
    if (!t->format) return 0x7fff;
    const FieldSpriteTexture *sprite = field_sprite_texture(t);
    if (sprite) {
        unsigned i = y * t->width + x;
        unsigned index = (sprite->indices[i / 2] >> (4 * (i & 1))) & 15;
        if (index == 0 && (t->param & (1u << 29))) *alpha = 0;
        return sprite->palette[index] & 0x7fff;
    }
    unsigned i = y * t->width + x;
    unsigned index;
    switch (t->format) {
    case GX_TEXFMT_DIRECT: {
        unsigned addr = t->address + 2 * i;
        u16 rgba = texture_byte(t, addr) | (texture_byte(t, addr + 1) << 8);
        *alpha = (rgba & 0x8000) ? 31 : 0;
        return rgba & 0x7fff;
    }
    case GX_TEXFMT_COMP4x4: {
        unsigned block = t->address + ((y / 4) * (t->width / 4) + x / 4) * 4;
        unsigned info = descriptor_address(block);
        unsigned descriptor = texture_byte(t, info) | (texture_byte(t, info + 1) << 8);
        unsigned addr = t->paletteAddress + (descriptor & 0x3fff) * 4;
        unsigned mode = descriptor >> 14;
        /* Slot 1 holds descriptors and returns zero when addressed as a
         * compressed texel stream. Texture addresses wrap after slot 3. */
        u8 texels = (block & 0x60000) == 0x20000 ? 0 : texture_byte(t, block + (y & 3));
        index = (texels >> (2 * (x & 3))) & 3;
        if (index == 3 && mode < 2) { *alpha = 0; return 0; }
        if (index >= 2 && (mode & 1)) {
            u16 a = palette_color(t, addr), b = palette_color(t, addr + 2);
            if (mode == 1) return weighted_color(a, b, 1, 1, 1);
            return index == 2 ? weighted_color(a, b, 5, 3, 3) : weighted_color(a, b, 3, 5, 3);
        }
        return palette_color(t, addr + 2 * index);
    }
    case GX_TEXFMT_PLTT4:
        index = (texture_byte(t, t->address + i / 4) >> (2 * (i & 3))) & 3;
        break;
    case GX_TEXFMT_PLTT16:
        index = (texture_byte(t, t->address + i / 2) >> (4 * (i & 1))) & 15;
        break;
    case GX_TEXFMT_A3I5:
        index = texture_byte(t, t->address + i);
        *alpha = (index >> 5) * 4 + (index >> 6);
        return palette_color(t, t->paletteAddress + 2 * (index & 31));
    case GX_TEXFMT_A5I3:
        index = texture_byte(t, t->address + i);
        *alpha = index >> 3;
        return palette_color(t, t->paletteAddress + 2 * (index & 7));
    default:
        index = texture_byte(t, t->address + i);
        break;
    }
    if (index == 0 && (t->param & (1u << 29))) *alpha = 0;
    return palette_color(t, t->paletteAddress + 2 * index);
}

static u16 sample_texture(const Texture *t, float s, float v, unsigned *alpha) {
    if (!t->format) {
        *alpha = 31;
        return 0x7fff;
    }
    unsigned x = texture_coord(s, t->width, t->param & (1u << 16), t->param & (1u << 18));
    unsigned y = texture_coord(v, t->height, t->param & (1u << 17), t->param & (1u << 19));
    return texture_pixel(t, x, y, alpha);
}

/* The x clip limit for one vertex: the wide camera's 1.25 factor,
 * widened further while the parallax model is active so a vertex
 * whose shifted position crosses the screen edge is clipped by the
 * same planes in both eyes instead of vanishing from one of them.
 * The shift is at most sd screen pixels = sd/128 of clip range,
 * scaled by w like every clip-space x. Inactive, this is exactly
 * the historical limit. Shared by plane_distance and emit_vertex's
 * outside classification so the two can never disagree. The stereo
 * allowance ADDS to the base limit: taking the max against the
 * narrow-frame allowance (w + sd/128 w) silently nullified it
 * whenever the wide camera was on (1.25 w is always larger), so in
 * wide stereo frames the backdrop was still clipped at exactly the
 * presented edge — and each eye's per-vertex shift (far content
 * moves a full sd px outward) then vacated an sd-wide strip of
 * clear colour on the eye's inner edge. With
 * the allowance on top, submitted backdrop geometry survives the
 * clip out to 1.25 + sd/128 and the shifted eyes stay covered to
 * the edge. Narrow stereo frames are unchanged (their base is w,
 * where max and sum already agreed). */
static float clip_limit_x(const Vertex *v) {
    float limit = s_widePrimitive ? (s_expandField ? 1.5625f : 1.25f) * v->w : v->w;
    if (s_frameStereoActive) {
        limit += (float)s_frameSd * (v->w * (1.0f / 128.0f));
    }
    return limit;
}

static inline float clip_limit_y(const Vertex *v) {
    return s_expandField && s_widePrimitive ? 1.25f * v->w : v->w;
}

static float plane_distance(const Vertex *v, unsigned plane) {
    float coordinate = plane < 2 ? v->x : (plane < 4 ? v->y : v->z);
    float limit = plane < 2 ? clip_limit_x(v) : plane < 4 ? clip_limit_y(v) : v->w;
    return limit + ((plane & 1) ? -coordinate : coordinate);
}

static Vertex interpolate(Vertex a, Vertex b, float t) {
    return (Vertex){
        a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t,
        a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t,
        a.s + (b.s - a.s) * t, a.t + (b.t - a.t) * t,
        a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t,
    };
}

static float edge(Vertex a, Vertex b, float x, float y) {
    return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x);
}

static bool textured_decal(const Texture *texture, u32 polygon) {
    return texture->format && ((polygon >> 4) & 3) == GX_POLYGONMODE_DECAL;
}

static unsigned translucent_id(u32 polygon) {
    /* Leave zero for clear and opaque pixels, including polygons with ID zero. */
    return 64 | ((polygon >> 24) & 63);
}

static unsigned decal_channel(unsigned texture, unsigned vertex, unsigned alpha) {
    if (alpha == 0) return vertex;
    if (alpha == 31) return texture;
    /* GX interpolates the nonzero channels in six bits before truncation. */
    unsigned tex6 = 2 * texture + (texture != 0);
    unsigned vtx6 = 2 * vertex + (vertex != 0);
    return (tex6 * alpha + vtx6 * (31 - alpha)) >> 6;
}

static unsigned color6(unsigned channel) {
    return 2 * channel + (channel != 0);
}

static u16 toon_color(u16 texel, float intensity, bool textured) {
    unsigned red = intensity > 0.0f ? (unsigned)(2.0f * intensity + 1.001f) : 0;
    if (red > 63) red = 63;
    u16 tableColor = s_toon[red >> 1];
    u16 color = 0;
    for (unsigned shift = 0; shift < 15; shift += 5) {
        unsigned table = color6((tableColor >> shift) & 31);
        unsigned channel = s_highlight ? red : table;
        if (textured) channel = ((color6((texel >> shift) & 31) + 1) * (channel + 1) - 1) >> 6;
        if (s_highlight) channel += table;
        color |= (channel > 63 ? 31 : channel >> 1) << shift;
    }
    return color;
}

static unsigned fog_density(unsigned depth) {
    if (depth <= s_fog.offset) return s_fog.density[0] == 127 ? 128 : s_fog.density[0];
    u32 coordinate = ((depth - s_fog.offset) >> 2) << s_fog.shift;
    unsigned step = coordinate >> 17;
    unsigned density = s_fog.density[31];
    if (step <= 31) {
        unsigned fraction = coordinate & 0x1ffff;
        unsigned left = s_fog.density[step == 0 ? 0 : step - 1];
        density = (left * (0x20000 - fraction) + s_fog.density[step] * fraction) >> 17;
    }
    return density == 127 ? 128 : density;
}

static bool edge_against(unsigned i, unsigned id, float depth) {
    return s_drawing->opaqueId[i] != id && s_drawing->depth[i] > depth;
}

static void apply_edge_colors(void) {
    if (!s_edgeEnabled) return;
#ifdef PBW2_GPU_GEOMETRY
    /* GPU frames honor the user's no-outlines setting; CPU fallback
     * frames used to ignore it, so the picture gained and lost its
     * outlines as scenes alternated renderers. Match the GPU path:
     * with GPU geometry enabled and outlines off, draw none here. */
    if (PbW2_PicaEnabled() && PbW2_PicaSkipEdges()) return;
#endif
    unsigned clearId = (s_clearColor >> 24) & 63;
    float clearDepth = software_clear_depth();
    for (unsigned y = 0; y < HEIGHT; ++y) {
        for (unsigned x = 0; x < s_width; ++x) {
            unsigned i = y * s_width + x;
            if (!(s_drawing->color[i] & 0x8000)) continue;
            unsigned id = s_drawing->opaqueId[i];
            float depth = s_drawing->depth[i];
            bool perimeter = !x || !y || x == s_width - 1 || y == HEIGHT - 1;
            if ((perimeter && id != clearId && clearDepth > depth) ||
                (x && edge_against(i - 1, id, depth)) ||
                (x + 1 < s_width && edge_against(i + 1, id, depth)) ||
                (y && edge_against(i - s_width, id, depth)) ||
                (y + 1 < HEIGHT && edge_against(i + s_width, id, depth))) {
                s_drawing->color[i] = 0x8000 | s_edgeColors[id >> 3];
            }
        }
    }
}

static void apply_fog(void) {
    if (!s_fog.enabled) return;
    for (unsigned i = 0; i < s_width * HEIGHT; ++i) {
        unsigned attr = s_drawing->fogAlpha[i];
        if (!(attr & FOG_ENABLED)) continue;
        unsigned z;
        if (attr & FOG_CLEAR_DEPTH) z = (s_clearDepth << 9) | 511;
        else if (s_wBuffer) z = (unsigned)(4096.0f * s_drawing->depth[i]);
        else z = (unsigned)fmaxf(0.0f, s_drawing->depth[i] * 16777216.0f - 512.0f);
        unsigned density = fog_density(z);
        unsigned keep = 128 - density;
        unsigned alpha = ((attr & 31) * keep + ((s_fog.color >> 16) & 31) * density) >> 7;
        u16 color = s_drawing->color[i] & 0x7fff;
        if (!s_fog.alphaOnly) {
            u16 shaded = 0;
            for (unsigned shift = 0; shift < 15; shift += 5) {
                unsigned from = color6((color >> shift) & 31);
                unsigned to = color6((s_fog.color >> shift) & 31);
                shaded |= ((from * keep + to * density) >> 8) << shift;
            }
            color = shaded;
        }
        s_drawing->color[i] = color | (alpha != 0 ? 0x8000 : 0);
    }
}

#ifdef PBW2_GPU_GEOMETRY
/* GPU fog (setting gpu_fog). The PICA fog unit takes the fog factor
 * (1 = fragment, 0 = fog colour) from a 128-entry LUT indexed by the
 * stored depth, which is the DS Z (vertex z after the depth map, see
 * render_eye_with_pica), so entry i is the DS density at 24-bit depth
 * i << 17, converted as apply_fog converts a software depth. A
 * fragment takes the fog by its own polygon's fog bit; the DS ANDs
 * the bits of a pixel's opaque and translucent polygons and fogs the
 * blended pixel once, which differs only where a translucent polygon
 * and the one behind it disagree. The fog's alpha is left out: the
 * unit blends colour only. SoulSilver's fog3d=1 is the same model. */
static void set_pica_fog(void) {
    if (!s_fog.gpu) {
        PbW2_PicaSetFog(false, NULL, 0);
        return;
    }
    float factor[129];
    for (unsigned i = 0; i <= 128; ++i) {
        unsigned z = i == 128 ? 0xffffff : i << 17;
        z = z > 512 ? z - 512 : 0;
        factor[i] = 1.0f - fog_density(z) / 128.0f;
    }
    u32 c = s_fog.color;
    u32 rgb = ((c & 31) * 255 / 31) | (((c >> 5) & 31) * 255 / 31) << 8 | (((c >> 10) & 31) * 255 / 31) << 16;
    PbW2_PicaSetFog(true, factor, rgb);
}

/* The clear plane's fog, as apply_fog gives a cleared pixel: one
 * colour at the clear depth, alpha included. */
static u32 fogged_clear(u32 clear) {
    if (!(clear & REG_G3X_CLEAR_COLOR_F_MASK)) return clear;
    unsigned density = fog_density((s_clearDepth << 9) | 511), keep = 128 - density;
    unsigned alpha = (((clear >> 16) & 31) * keep + ((s_fog.color >> 16) & 31) * density) >> 7;
    u32 result = (clear & ~(0x1fu << 16 | 0x7fffu)) | alpha << 16;
    for (unsigned shift = 0; shift < 15; shift += 5) {
        unsigned from = color6((clear >> shift) & 31), to = color6((s_fog.color >> shift) & 31);
        result |= ((from * keep + to * density) >> 8) << shift;
    }
    return result;
}

/* Reuse key: two frames under different fog never share an image. */
static u32 fog_key(void) {
    if (!s_fog.gpu) return 0;
    u32 key = 2166136261u;
    const u32 words[3] = {s_fog.offset, s_fog.shift, s_fog.color};
    for (unsigned i = 0; i < 3; ++i) key = (key ^ words[i]) * 16777619u;
    for (unsigned i = 0; i < 32; ++i) key = (key ^ s_fog.density[i]) * 16777619u;
    return key | 1;
}
#endif

static void raster_triangle(Vertex a, Vertex b, Vertex c, const Texture *texture, u32 polygon) {
    float area = edge(a, b, c.x, c.y);
    if (fabsf(area) < 0.001f || !(polygon & (area < 0 ? 0x80u : 0x40u))) return;
    unsigned polygonAlpha = (polygon >> 16) & 31;
    if (polygonAlpha <= s_alphaRef) return;
    bool decal = textured_decal(texture, polygon);
    unsigned mode = (polygon >> 4) & 3;
    bool toon = mode == GX_POLYGONMODE_TOON;
    bool shadow = mode == GX_POLYGONMODE_SHADOW;
    unsigned polygonId = (polygon >> 24) & 63;
    bool shadowMask = shadow && polygonId == 0;
    if (shadowMask && !*prev_shadow_flag())
        memset(s_drawing->shadowMask, 0, s_width * HEIGHT);
    *prev_shadow_flag() = shadowMask;
    unsigned translucentId = translucent_id(polygon);
    int left = (int)fmaxf(0, floorf(fminf(a.x, fminf(b.x, c.x))));
    int right = (int)fminf(s_width - 1, ceilf(fmaxf(a.x, fmaxf(b.x, c.x))));
    int top = (int)fmaxf(0, floorf(fminf(a.y, fminf(b.y, c.y))));
    int bottom = (int)fminf(HEIGHT - 1, ceilf(fmaxf(a.y, fmaxf(b.y, c.y))));
    float invArea = 1.0f / area;
    float ux = c.y - b.y, vx = a.y - c.y;
    bool textured = texture->format != GX_TEXFMT_NONE;
    bool constantW = a.w == 1.0f && b.w == 1.0f && c.w == 1.0f;
    for (int y = top; y <= bottom; ++y) {
        float rowU = (c.x - b.x) * (y + 0.5f - b.y);
        float rowV = (a.x - c.x) * (y + 0.5f - c.y);
        for (int x = left; x <= right; ++x) {
            float u = (rowU - ux * (x + 0.5f - b.x)) * invArea;
            float v = (rowV - vx * (x + 0.5f - c.x)) * invArea;
            float w = 1.0f - u - v;
            if (u < 0.0f || v < 0.0f || w < 0.0f) continue;
            unsigned pixel = y * s_width + x;
            float clipW = 1.0f;
            float depth;
            if (s_wBuffer) {
                /* Interpolate 1/W in screen space to recover clip-space W. */
                if (!constantW) clipW = 1.0f / (a.w * u + b.w * v + c.w * w);
                depth = clipW;
            } else {
                depth = a.z * u + b.z * v + c.z * w;
            }
            bool depthPass = depth <= s_drawing->depth[pixel];
            if (shadowMask) {
                if (!depthPass) s_drawing->shadowMask[pixel] = 1;
                continue;
            }
            if (!depthPass) continue;
            if (shadow) {
                unsigned last = s_drawing->translucentId[pixel];
                if (!s_drawing->shadowMask[pixel] || (last ? last & 63 : s_drawing->opaqueId[pixel]) == polygonId)
                    continue;
            }

            if (!s_wBuffer && !constantW) clipW = 1.0f / (a.w * u + b.w * v + c.w * w);
            unsigned ta = 31;
            u16 texel = 0x7fff;
            if (textured) {
                texel = sample_texture(texture, (a.s * u + b.s * v + c.s * w) * clipW,
                                       (a.t * u + b.t * v + c.t * w) * clipW, &ta);
            }
            unsigned alpha = decal ? polygonAlpha : ((ta + 1) * (polygonAlpha + 1) - 1) >> 5;
            if (alpha <= s_alphaRef) continue;
            if (alpha < 31 && s_drawing->translucentId[pixel] == translucentId) continue;

            float red = (a.r * u + b.r * v + c.r * w) * clipW;
            unsigned r = (unsigned)(red + 0.5f);
            unsigned g = (unsigned)((a.g * u + b.g * v + c.g * w) * clipW + 0.5f);
            unsigned bl = (unsigned)((a.b * u + b.b * v + c.b * w) * clipW + 0.5f);
            u16 color;
            if (toon) {
                color = toon_color(texel, red, textured);
            } else if (decal) {
                color = decal_channel(texel & 31, r, ta)
                      | decal_channel((texel >> 5) & 31, g, ta) << 5
                      | decal_channel((texel >> 10) & 31, bl, ta) << 10;
            } else if (textured) {
                color = ((texel & 31) * r + 15) / 31
                      | ((((texel >> 5) & 31) * g + 15) / 31) << 5
                      | ((((texel >> 10) & 31) * bl + 15) / 31) << 10;
            } else {
                color = r | (g << 5) | (bl << 10);
            }
            u16 below = s_drawing->color[pixel];
            if (alpha < 31 && (below & 0x8000)) color = weighted_color(color, below, alpha + 1, 31 - alpha, 5);
            bool depthWrite = alpha == 31 || (polygon & (1u << 11));
            if (s_fog.enabled) {
                unsigned old = s_drawing->fogAlpha[pixel];
                unsigned coverage = alpha;
                bool fog = (polygon & GX_POLYGON_ATTR_MISC_FOG) != 0;
                if (alpha < 31) {
                    fog = fog && (old & FOG_ENABLED);
                    if ((old & 31) > coverage) coverage = old & 31;
                }
                unsigned clearDepth = depthWrite ? 0 : old & FOG_CLEAR_DEPTH;
                s_drawing->fogAlpha[pixel] = coverage | clearDepth | (fog ? FOG_ENABLED : 0);
            }
            s_drawing->color[pixel] = color | 0x8000;
            s_drawing->translucentId[pixel] = alpha < 31 ? translucentId : 0;
            if (alpha == 31) s_drawing->opaqueId[pixel] = polygonId;
            if (depthWrite) s_drawing->depth[pixel] = depth;
        }
    }
}

#ifdef PBW2_GPU_GEOMETRY
static void replay_on_cpu(void) {
    clear_software_frame();
    for (unsigned i = 0; i < s_gpuCount; ++i) {
        const GpuTriangle *tri = &s_gpuTriangles[i];
        const Vertex *v = tri->vertex;
        if (s_frameStereoActive) {
            Vertex a = v[0], b = v[1], c = v[2];
            a.x += tri->shL[0];
            b.x += tri->shL[1];
            c.x += tri->shL[2];
            raster_triangle(a, b, c, &s_gpuMaterials[tri->material], tri->polygon);
        } else {
            raster_triangle(v[0], v[1], v[2], &s_gpuMaterials[tri->material], tri->polygon);
        }
    }
    if (s_frameStereoActive) {
        /* The batch carries the eye shifts, so a GPU frame that fell
         * back to software still produces its right eye. */
        s_drawing = &s_frameBuffers[1];
        clear_software_frame();
        for (unsigned i = 0; i < s_gpuCount; ++i) {
            const GpuTriangle *tri = &s_gpuTriangles[i];
            const Vertex *v = tri->vertex;
            Vertex a = v[0], b = v[1], c = v[2];
            a.x += tri->shR[0];
            b.x += tri->shR[1];
            c.x += tri->shR[2];
            raster_triangle(a, b, c, &s_gpuMaterials[tri->material], tri->polygon);
        }
        s_drawing = &s_frameBuffers[0];
    }
    s_gpuCount = 0;
    s_gpuFrame = false;
}

static uint32_t gpu_texel(const void *source, unsigned x, unsigned y) {
    unsigned alpha;
    u16 pixel = texture_pixel(source, x, y, &alpha);
    return ((pixel & 31) * 255u / 31) << 24 | (((pixel >> 5) & 31) * 255u / 31) << 16
           | (((pixel >> 10) & 31) * 255u / 31) << 8 | alpha * 255 / 31;
}

/* Bulk texture conversion for the PICA upload (readback-perf lane).
 * The per-texel walk above pays a function call, a format switch, a
 * follower-struct compare and up to four bank-pointer chases for
 * every texel of every cache miss; in a texture-heavy zone that is
 * the dominant upload cost. This converter materialises the exact
 * byte stream texture_byte()/palette_color() would read (per slot:
 * bank[0] is the base, banks 1..3 OR in, a slot with no bank[0]
 * reads as zero, tile addresses wrap at 0x80000), pre-converts the
 * palette to RGBA8 once, and scatters the same morton tile order
 * PbW2_PicaUpload's walk produces. Output tiles and the alpha
 * classification are byte-identical to the per-texel path (proven
 * by a dual-run memcmp harness in the emulator, since removed).
 * Formats whose decode is not a plain indexed/DIRECT read
 * (COMP4x4), the follower strip (port RAM, not VRAM) and spans over
 * the scratch size return false and keep the per-texel path. */
enum { BULK_SPAN_MAX = 256 * 1024 };
/* One scratch per upload lane (upload_split converts on up to three
 * threads at once). Lane 0, the calling thread, keeps the static
 * buffer; the helper lanes allocate theirs on first use, and a lane
 * whose allocation fails takes the per-texel walk instead. */
static u8 s_bulkSpan0[BULK_SPAN_MAX];
static u8 *s_bulkSpanLane[PICA_UPLOAD_LANES] = {s_bulkSpan0};
static u8 s_bulkPalLane[PICA_UPLOAD_LANES][512];

static u32 bulk_rgba(u16 color, unsigned alpha) {
    return ((color & 31) * 255u / 31) << 24 | (((color >> 5) & 31) * 255u / 31) << 16
           | (((color >> 10) & 31) * 255u / 31) << 8 | alpha * 255 / 31;
}

static bool bulk_span_tiles(const Texture *t, unsigned address, unsigned bytes, u8 *out) {
    if (bytes > BULK_SPAN_MAX) return false;
    while (bytes) {
        const TextureSlot *slot = &t->tiles[(address >> 17) & 3];
        unsigned offset = address & 0x1ffff;
        unsigned chunk = 0x20000 - offset;
        if (chunk > bytes) chunk = bytes;
        if (!slot->bank[0]) {
            memset(out, 0, chunk);
        } else if (!slot->bank[1]) {
            memcpy(out, slot->bank[0] + offset, chunk);
        } else {
            for (unsigned i = 0; i < chunk; ++i) {
                u8 value = slot->bank[0][offset + i];
                for (unsigned b = 1; b < 4 && slot->bank[b]; ++b) value |= slot->bank[b][offset + i];
                out[i] = value;
            }
        }
        out += chunk;
        address += chunk;
        bytes -= chunk;
    }
    return true;
}

static void bulk_span_palette(const Texture *t, unsigned address, unsigned bytes, u8 *out) {
    while (bytes) {
        unsigned slotIndex = address >> 14;
        unsigned offset = address & 0x3fff;
        unsigned chunk = 0x4000 - offset;
        if (chunk > bytes) chunk = bytes;
        if (slotIndex >= 6 || !t->palette[slotIndex].bank[0]) {
            memset(out, 0, chunk);
        } else if (!t->palette[slotIndex].bank[1]) {
            memcpy(out, t->palette[slotIndex].bank[0] + offset, chunk);
        } else {
            const TextureSlot *slot = &t->palette[slotIndex];
            for (unsigned i = 0; i < chunk; ++i) {
                u8 value = slot->bank[0][offset + i];
                for (unsigned b = 1; b < 4 && slot->bank[b]; ++b) value |= slot->bank[b][offset + i];
                out[i] = value;
            }
        }
        out += chunk;
        address += chunk;
        bytes -= chunk;
    }
}

static bool gpu_bulk_convert(const void *source, u32 *tiles, unsigned *alphaOut, unsigned lane) {
    const Texture *t = source;
    if (lane >= PICA_UPLOAD_LANES) return false;
    if (!s_bulkSpanLane[lane]) s_bulkSpanLane[lane] = malloc(BULK_SPAN_MAX);
    u8 *span = s_bulkSpanLane[lane];
    u8 *pal = s_bulkPalLane[lane];
    if (!span) return false;
    unsigned width = t->width, height = t->height;
    unsigned count = width * height;
    unsigned spanBytes, paletteBytes;
    switch (t->format) {
    case GX_TEXFMT_PLTT4: spanBytes = count / 4; paletteBytes = 8; break;
    case GX_TEXFMT_PLTT16: spanBytes = count / 2; paletteBytes = 32; break;
    case GX_TEXFMT_PLTT256: spanBytes = count; paletteBytes = 512; break;
    case GX_TEXFMT_A3I5: spanBytes = count; paletteBytes = 64; break;
    case GX_TEXFMT_A5I3: spanBytes = count; paletteBytes = 16; break;
    case GX_TEXFMT_DIRECT: spanBytes = 2 * count; paletteBytes = 0; break;
    default: return false;
    }
    if (field_sprite_texture(t)) return false;
    if (!bulk_span_tiles(t, t->address, spanBytes, span)) return false;
    u32 palRgba[256];
    if (paletteBytes) {
        bulk_span_palette(t, t->paletteAddress, paletteBytes, pal);
        /* A3I5/A5I3 alpha is per-texel, so their palette entries are
         * stored with a zero alpha byte and the scatter ORs the real
         * alpha in. The PLTT formats carry final alpha in the table,
         * including the index-0 transparency rule (param bit 29),
         * which texture_pixel applies per texel after the palette
         * fetch -- baking it into entry 0 is the same result. */
        bool perTexelAlpha = t->format == GX_TEXFMT_A3I5 || t->format == GX_TEXFMT_A5I3;
        bool color0Transparent = (t->param & (1u << 29)) != 0;
        unsigned entries = paletteBytes / 2;
        for (unsigned i = 0; i < entries; ++i) {
            u16 color = (u16)((pal[2 * i] | (pal[2 * i + 1] << 8)) & 0x7fff);
            unsigned alpha = perTexelAlpha ? 0 : (color0Transparent && i == 0 ? 0 : 31);
            palRgba[i] = bulk_rgba(color, alpha);
        }
    }
    unsigned alpha = 0;
    for (unsigned y = height; y > 0; y -= 8) {
        for (unsigned x = 0; x < width; x += 8) {
            for (unsigned morton = 0; morton < 64; ++morton) {
                unsigned dx = (morton & 1) | ((morton >> 1) & 2) | ((morton >> 2) & 4);
                unsigned dy = ((morton >> 1) & 1) | ((morton >> 2) & 2) | ((morton >> 3) & 4);
                unsigned i = (y - 1 - dy) * width + (x + dx);
                u32 rgba;
                switch (t->format) {
                case GX_TEXFMT_PLTT4:
                    rgba = palRgba[(span[i >> 2] >> (2 * (i & 3))) & 3];
                    break;
                case GX_TEXFMT_PLTT16:
                    rgba = palRgba[(span[i >> 1] >> (4 * (i & 1))) & 15];
                    break;
                case GX_TEXFMT_PLTT256:
                    rgba = palRgba[span[i]];
                    break;
                case GX_TEXFMT_A3I5: {
                    unsigned byte = span[i];
                    unsigned a5 = (byte >> 5) * 4 + (byte >> 6);
                    rgba = palRgba[byte & 31] | (a5 * 255 / 31);
                    break;
                }
                case GX_TEXFMT_A5I3: {
                    unsigned byte = span[i];
                    rgba = palRgba[byte & 7] | ((byte >> 3) * 255 / 31);
                    break;
                }
                default: { /* GX_TEXFMT_DIRECT */
                    u16 color = (u16)(span[2 * i] | (span[2 * i + 1] << 8));
                    rgba = bulk_rgba(color & 0x7fff, (color & 0x8000) ? 31 : 0);
                    break;
                }
                }
                unsigned texelAlpha = rgba & 255;
                if (texelAlpha == 255) alpha |= PICA_TEX_ALPHA_OPAQUE;
                else if (texelAlpha) alpha |= PICA_TEX_ALPHA_FRACTIONAL;
                *tiles++ = rgba;
            }
        }
    }
    *alphaOut = alpha;
    return true;
}

static u32 range_revision(const TextureSlot *slots, unsigned bankSize, unsigned count, unsigned address, unsigned size) {
    u32 latest = 0;
    while (size && address / bankSize < count) {
        unsigned slot = address / bankSize;
        unsigned offset = address % bankSize;
        unsigned chunk = bankSize - offset;
        if (chunk > size) chunk = size;
        for (unsigned i = 0; i < 4 && slots[slot].bank[i]; ++i) {
            u32 revision = PbW2_VramRangeRevision(slots[slot].bank[i] + offset, chunk);
            if (revision > latest) latest = revision;
        }
        address += chunk;
        size -= chunk;
    }
    return latest;
}

/* Content validation for the derived key (Build 30). The revision
 * stamps above prove "a noted write touched this span"; they cannot
 * prove the bytes are what the stamp claims, because noting is a
 * convention every writer must remember (PbW2_VramMap hands out raw
 * writable pointers into the texture arrays). Platinum's GetTextureImpl
 * answers the same distrust by comparing raw bytes; here the key
 * itself becomes content-bearing: FNV-1a hashes of exactly the spans
 * revision[0]/[1]/[2] cover ride in the previously unused slots
 * revision[4] (texel + COMP4x4 descriptor bytes) and revision[5]
 * (palette bytes), so the PICA upload hit test, the frame-reuse
 * compare and the material compare all validate content with no
 * consumer change. The hash only has to be a deterministic function
 * of the bytes within this process: chunk boundaries derive from the
 * texture address and bank mapping, both already in the key. Cost is
 * bounded by the referenced spans (word-stepped), once per material
 * per publish -- never per triangle. */
static u32 span_hash(u32 hash, const u8 *p, unsigned bytes) {
    while (bytes && ((uintptr_t)p & 3)) {
        hash = (hash ^ *p++) * 16777619u;
        --bytes;
    }
    while (bytes >= 4) {
        u32 word;
        memcpy(&word, p, 4);
        hash = (hash ^ word) * 16777619u;
        p += 4;
        bytes -= 4;
    }
    while (bytes) {
        hash = (hash ^ *p++) * 16777619u;
        --bytes;
    }
    return hash;
}

static u32 span_hash_zero(u32 hash, unsigned bytes) {
    while (bytes--) hash *= 16777619u;
    return hash;
}

/* range_revision's walk, hashing the bytes texture_byte would sample:
 * the OR of every bank mapped into the slot. */
static u32 range_hash(const TextureSlot *slots, unsigned bankSize, unsigned count,
                      unsigned address, unsigned size, u32 hash) {
    while (size && address / bankSize < count) {
        unsigned slot = address / bankSize;
        unsigned offset = address % bankSize;
        unsigned chunk = bankSize - offset;
        if (chunk > size) chunk = size;
        const TextureSlot *s = &slots[slot];
        if (s->bank[0] && !s->bank[1]) {
            hash = span_hash(hash, s->bank[0] + offset, chunk);
        } else if (s->bank[0]) {
            for (unsigned i = 0; i < chunk; ++i) {
                u8 value = s->bank[0][offset + i];
                for (unsigned bank = 1; bank < 4 && s->bank[bank]; ++bank) value |= s->bank[bank][offset + i];
                hash = (hash ^ value) * 16777619u;
            }
        } else {
            hash = span_hash_zero(hash, chunk);
        }
        address += chunk;
        size -= chunk;
    }
    return hash;
}

/* The palette walk, hashing the bytes palette_color would read: per
 * slot, the last bank of the contiguous mapped prefix wins; slots at
 * or beyond 6 read as zero. */
static u32 palette_range_hash(const Texture *tex, unsigned address, unsigned size, u32 hash) {
    while (size) {
        unsigned slot = address >> 14;
        if (slot >= 6) {
            hash = span_hash_zero(hash, size);
            break;
        }
        unsigned offset = address & 0x3fff;
        unsigned chunk = 0x4000 - offset;
        if (chunk > size) chunk = size;
        const TextureSlot *s = &tex->palette[slot];
        const u8 *bank = NULL;
        for (unsigned i = 0; i < 4 && s->bank[i]; ++i) bank = s->bank[i];
        hash = bank ? span_hash(hash, bank + offset, chunk) : span_hash_zero(hash, chunk);
        address += chunk;
        size -= chunk;
    }
    return hash;
}

/* The game often submits field materials in the same order on the next
 * frame. Only the descriptor table determines a compressed texture's
 * palette span. Palette colors and texel indices have separate revisions. */
typedef struct {
    TextureSlot descriptorSlot;
    unsigned address, bytes;
    u32 revision;
    unsigned paletteOffset, paletteBytes;
} CompressedPaletteSpan;

static CompressedPaletteSpan s_paletteSpans[GPU_TEXTURES_MAX];

/* Zone transition (called from GFL_G3DSysCreate): texture VRAM is about
 * to be rewritten wholesale. The raster-side palette spans and the
 * previous-frame reuse state name the old zone's mappings, so they
 * still reset here. The PICA texture cache no longer resets with
 * them (readback-perf lane): since Build 30 its key is content, not
 * a write-order stamp, so resident entries self-validate against
 * the recomputed key and stale ones age out via the LRU -- see
 * PbW2_PicaDropPending. Fix v1 put this call in PbW2_G3RasterReset,
 * but REQ-18 proved RasterReset never runs per entry -- its only
 * caller is PbW2_G3InterceptInit (boot-time). */
void PbW2_G3RasterInvalidateZone(void) {
    PbW2_G3DeferDrain(); /* queued commands first (g3_thread) */
#ifdef PBW2_GPU_GEOMETRY
    PbW2_PicaDropPending();
    memset(s_paletteSpans, 0, sizeof s_paletteSpans);
    s_previousGpuFrame = false;
#endif
    /* A frame spanning a zone change sampled two different VRAM
     * mappings; it must never be replayed. */
    PbW2_G3ReplayInvalidate();
}

static PicaTextureKey texture_cache_key(const Texture *tex, unsigned material) {
    PicaTextureKey key = tex->key;
    memset(key.revision, 0, sizeof key.revision);
    unsigned count = tex->width * tex->height;
    unsigned bytes = count, paletteBytes = 0, palette = tex->paletteAddress;
    switch (tex->format) {
    case GX_TEXFMT_PLTT4: bytes = count / 4; paletteBytes = 8; break;
    case GX_TEXFMT_PLTT16: bytes = count / 2; paletteBytes = 32; break;
    case GX_TEXFMT_PLTT256: paletteBytes = 512; break;
    case GX_TEXFMT_A3I5: paletteBytes = 64; break;
    case GX_TEXFMT_A5I3: paletteBytes = 16; break;
    case GX_TEXFMT_DIRECT: bytes = 2 * count; break;
    case GX_TEXFMT_COMP4x4: bytes = count / 4; break;
    }
    unsigned firstChunk = 0x80000 - tex->address;
    if (firstChunk > bytes) firstChunk = bytes;
    key.revision[0] = range_revision(tex->tiles, 0x20000, 4, tex->address, firstChunk);
    if (firstChunk < bytes) {
        u32 wrapped = range_revision(tex->tiles, 0x20000, 4, 0, bytes - firstChunk);
        if (wrapped > key.revision[0]) key.revision[0] = wrapped;
    }
    u32 texelHash = range_hash(tex->tiles, 0x20000, 4, tex->address, firstChunk, 2166136261u);
    if (firstChunk < bytes) texelHash = range_hash(tex->tiles, 0x20000, 4, 0, bytes - firstChunk, texelHash);
    if (tex->format == GX_TEXFMT_COMP4x4) {
        /* Each compressed block names its own palette. Track the referenced
         * interval and the descriptor table as well as the texel indices. */
        for (unsigned block = tex->address; block < tex->address + bytes;) {
            unsigned chunk = 0x20000 - (block & 0x1ffff);
            if (chunk > tex->address + bytes - block) chunk = tex->address + bytes - block;
            unsigned descriptor = descriptor_address(block);
            u32 revision = range_revision(tex->tiles, 0x20000, 4, descriptor, chunk / 2);
            if (revision > key.revision[1]) key.revision[1] = revision;
            texelHash = range_hash(tex->tiles, 0x20000, 4, descriptor, chunk / 2, texelHash);
            block += chunk;
        }
        CompressedPaletteSpan *span = &s_paletteSpans[material];
        if (memcmp(&span->descriptorSlot, &tex->tiles[1], sizeof span->descriptorSlot) || span->address != tex->address ||
            span->bytes != bytes || span->revision != key.revision[1]) {
            unsigned minPalette = 0x10000, maxPalette = 0;
            for (unsigned block = tex->address; block < tex->address + bytes; block += 4) {
                unsigned descriptor = descriptor_address(block);
                unsigned base = (texture_byte(tex, descriptor) | texture_byte(tex, descriptor + 1) << 8) & 0x3fff;
                if (4 * base < minPalette) minPalette = 4 * base;
                if (4 * base + 8 > maxPalette) maxPalette = 4 * base + 8;
            }
            *span = (CompressedPaletteSpan){tex->tiles[1], tex->address, bytes, key.revision[1],
                                            minPalette, maxPalette - minPalette};
        }
        palette += span->paletteOffset;
        paletteBytes = span->paletteBytes;
    }
    key.revision[2] = range_revision(tex->palette, 0x4000, 6, palette, paletteBytes);
    key.revision[5] = palette_range_hash(tex, palette, paletteBytes, 2166136261u);
    /* The follower texture's texels live in port RAM, not VRAM, so no
     * VRAM revision can see them change; its generation is the key. */
    const FieldSpriteTexture *sprite = field_sprite_texture(tex);
    if (sprite) {
        key.revision[3] = sprite->generation;
        /* Fold the strip's real bytes in as well, so the content slots
         * cover what sampling actually reads for this texture. */
        texelHash = span_hash(texelHash, sprite->indices, 4 * sprite->side * sprite->side);
        texelHash = span_hash(texelHash, (const u8 *)sprite->palette, sizeof sprite->palette);
    }
    key.revision[4] = texelHash;
    return key;
}

static bool same_texture(const Texture *a, const Texture *b) {
    return !memcmp(&a->key, &b->key, sizeof a->key);
}

static unsigned gpu_material(const Texture *texture) {
    if (s_gpuMaterialCount && same_texture(texture, &s_gpuMaterials[s_lastMaterial])) return s_lastMaterial;
    unsigned i = 0;
    while (i < s_gpuMaterialCount && !same_texture(texture, &s_gpuMaterials[i])) ++i;
    if (i == GPU_TEXTURES_MAX) return i;
    if (i == s_gpuMaterialCount) {
        s_gpuMaterials[s_gpuMaterialCount++] = *texture;
        for (unsigned bank = 0; bank < 7; ++bank) {
            if (texture->key.banks & (4u << (4 * bank))) s_gpuSourceBanks |= 1u << bank;
        }
    }
    s_lastMaterial = i;
    return i;
}

/* The whole number of repeat periods that brings a triangle's smallest
 * coordinate into [0, period). Negative coordinates were always moved up
 * (the DS floor rule for negative texels); large positive ones are now
 * moved down as well. The sampled texel is the same either way -- a
 * whole period of a repeating or mirrored axis -- but the PICA's texture
 * unit keeps far fewer bits of a large coordinate than the host GPU
 * Azahar renders with, so map geometry whose UVs sit many periods from
 * zero sampled one texel per triangle on hardware (the flat "playdoh"
 * interiors) while every emulator frame looked right. */
static float repeat_shift(float a, float b, float c, float period) {
    float min = fminf(a, fminf(b, c));
    if (min >= 0.0f && min < period) return 0.0f;
    return -floorf(min / period) * period;
}

/* Scene diagnostics for the "playdoh interiors" hunt: which scene
 * frames after a zone entry log their state. The first four and the
 * eighth as before, plus frames 60 and 300 so a change after load
 * ("textures show for a second, then go flat") lands in the log. */
/* How many distinct colours the 3D layer on screen has (opaque pixels
 * only). A textured room is hundreds; the flat "playdoh" look is a few
 * dozen. Trace frames only. */
static void log_shown_variety(unsigned frame) {
    /* A GPU-composed frame read nothing back, so s_display still holds
     * an older image, often a fade's single colour. */
    if (__atomic_load_n(&s_publishedGc, __ATOMIC_RELAXED) && !(s_nativeFrame && s_haveNative)) {
        Log_Line("GPU", "scene frame %u: 3D layer on screen was composed on the GPU and not read back; no colour count",
                 frame);
        return;
    }
    static u32 seen[32768 / 32];
    memset(seen, 0, sizeof seen);
    unsigned colours = 0, opaque = 0, pixels = s_width * HEIGHT;
    lock_display();
    /* Native (wide-field) frames publish into the native buffers, not
     * the centre layer. */
    const u16 *layer = s_display;
    if (s_nativeFrame && s_haveNative) {
        layer = s_nativeFrames[s_nativeDisplayed];
        pixels = PBW2_NATIVE_TOP_WIDTH * PBW2_NATIVE_TOP_HEIGHT;
    }
    for (unsigned i = 0; i < pixels; ++i) {
        u16 p = layer[i];
        if (!(p & 0x8000)) continue;
        ++opaque;
        unsigned c = p & 0x7fff;
        if (!(seen[c >> 5] & (1u << (c & 31)))) {
            seen[c >> 5] |= 1u << (c & 31);
            ++colours;
        }
    }
    unlock_display();
    Log_Line("GPU", "scene frame %u: 3D layer on screen has %u colours over %u%% opaque pixels (%s%s)", frame,
             colours, pixels ? opaque * 100 / pixels : 0, s_gpuFrame ? "GPU" : "software",
             layer == s_display ? "" : ", native");
}

static bool scene_trace_frame(unsigned swaps) {
    return swaps < 4 || swaps == 7 || swaps == 59 || swaps == 299;
}

/* Material snapshot taken on scene frame 4 of a zone (the first
 * traced GPU frame from 4 on),
 * compared on the later traced frames: one line naming how many
 * materials kept, changed (same TEXIMAGE/PLTT words, different
 * content or banks) or are new, with the first few changes spelled
 * out. Trace frames only, so the steady-state cost is zero. */

static void scene_snapshot_diff(unsigned frame, const PicaTextureKey *textures) {
    /* Frames 2-3 can still be the zone's first, partial scene. */
    if (frame < 4) return;
    if (!s_sceneSnap.taken) {
        unsigned n = s_gpuMaterialCount < SCENE_SNAP_MAX ? s_gpuMaterialCount : SCENE_SNAP_MAX;
        for (unsigned i = 0; i < n; ++i) {
            s_sceneSnap.key[i] = textures[i];
            s_sceneSnap.param[i] = s_gpuMaterials[i].param;
            s_sceneSnap.palette[i] = s_gpuMaterials[i].paletteAddress;
        }
        s_sceneSnap.count = n;
        s_sceneSnap.taken = true;
        return;
    }
    unsigned same = 0, changed = 0, fresh = 0, logged = 0;
    for (unsigned i = 0; i < s_gpuMaterialCount; ++i) {
        const Texture *tex = &s_gpuMaterials[i];
        if (!tex->format) continue;
        int match = -1;
        for (unsigned j = 0; j < s_sceneSnap.count; ++j) {
            if (s_sceneSnap.param[j] == tex->param && s_sceneSnap.palette[j] == tex->paletteAddress) {
                match = (int)j;
                if (!memcmp(&s_sceneSnap.key[j], &textures[i], sizeof textures[i])) break;
            }
        }
        if (match < 0) {
            ++fresh;
            continue;
        }
        if (!memcmp(&s_sceneSnap.key[match], &textures[i], sizeof textures[i])) {
            ++same;
            continue;
        }
        ++changed;
        if (logged++ < 4) {
            const PicaTextureKey *a = &s_sceneSnap.key[match], *b = &textures[i];
            Log_Line("GPU", "scene frame %u: material %u changed since load: fmt=%u %ux%u addr=%05x pal=%05x "
                     "banks %08x->%08x texel %08x->%08x pal %08x->%08x",
                     frame, i, tex->format, tex->width, tex->height, tex->address, tex->paletteAddress,
                     (unsigned)a->banks, (unsigned)b->banks, (unsigned)a->revision[4], (unsigned)b->revision[4],
                     (unsigned)a->revision[5], (unsigned)b->revision[5]);
        }
    }
    Log_Line("GPU", "scene frame %u: materials vs frame 4: %u same, %u changed, %u new (of %u)",
             frame, same, changed, fresh, s_gpuMaterialCount);
}

/* Refused-frame reason for the [GPU] refusal log (g3_pica.h codes).
 * Content refusals are named here; PICA-side failures take the code
 * the PICA call recorded, falling back to the given default. */
static int s_refuseReason;

static bool refuse(int reason) {
    s_refuseReason = reason;
    return false;
}

static bool refuse_pica(int fallback) {
    int reason = PbW2_PicaTakeRefusal();
    s_refuseReason = reason != PBW2_GPU_REFUSE_NONE ? reason : fallback;
    return false;
}

/* One eye's PICA render of the current batch into target (a drawing
 * buffer's colour array). The batch holds the reference (unshifted)
 * geometry; the right eye adds each vertex's stored parallax shift
 * before the clip-space reconstruction, so the GPU path gets the
 * same per-vertex model as the CPU rasterizer with no shader
 * change. Texture uploads are content-keyed, so the second eye's
 * uploads are all cache hits. */
/* pairRole: 0 = an ordinary eye (its own submission), 1 = the left
 * eye of a stereo pair being staged for pair-async, 2 = the right
 * eye, whose finish submits the staged pair as one pending unit. */
/* Game-thread cost of drawing one 3D frame with the GPU, by part
 * (build 117: in the Floccesy Pokemon Center, with about 1,250 GPU
 * triangles a frame against 250-290 on routes, the main loop's render
 * time doubled while the 3D worker's wait did not). A tick read at
 * each part's edge, every frame; the [PERF] "3D frame draw" line
 * gives the averages. */
extern u64 svcGetSystemTick(void);
static struct {
    u64 upload, walk, finish;
} s_drawCur;
static struct {
    u64 total, upload, walk, finish, tris;
    unsigned frames;
} s_drawProf;

/* The GPU hand-over at the end of an eye, timed. */
static bool draw_finished(u64 since, bool ok) {
    s_drawCur.finish += svcGetSystemTick() - since;
    return ok;
}

/* A drawn frame (render_with_pica's success): add it, and log the
 * averages every 240 frames. */
static void draw_prof_frame(u64 start) {
    s_drawProf.total += svcGetSystemTick() - start;
    s_drawProf.upload += s_drawCur.upload;
    s_drawProf.walk += s_drawCur.walk;
    s_drawProf.finish += s_drawCur.finish;
    s_drawProf.tris += s_gpuCount;
    if (++s_drawProf.frames < 240) return;
    unsigned n = s_drawProf.frames;
    u64 parts = s_drawProf.upload + s_drawProf.walk + s_drawProf.finish;
    u64 setup = s_drawProf.total > parts ? s_drawProf.total - parts : 0;
    Log_Line("PERF",
             "3D frame draw on the game thread, %u frames: %u triangles avg, %u us a frame = setup %u + textures %u + "
             "triangle walk %u + finish %u (setting gpu_walk_fast %s)",
             n, (unsigned)(s_drawProf.tris / n), (unsigned)(s_drawProf.total / 268u / n),
             (unsigned)(setup / 268u / n), (unsigned)(s_drawProf.upload / 268u / n),
             (unsigned)(s_drawProf.walk / 268u / n), (unsigned)(s_drawProf.finish / 268u / n),
             __atomic_load_n(&s_walkFast, __ATOMIC_RELAXED) ? "on" : "off");
    memset(&s_drawProf, 0, sizeof s_drawProf);
}

/* Preflight before writing either picture. A triangle whose three
 * vertices use different transforms stays on the CPU halfway path. */
static bool plan_mid_shader(bool wBuffer) {
    unsigned prev = ~0u;
    for (unsigned i = 0; i < s_gpuCount; ++i) {
        const u16 *runs = s_gpuTriangles[i].run;
        if (runs[0] != runs[1] || runs[0] != runs[2]) return false;
        if (runs[0] == prev) continue;
        float rows[16];
        if (!PbW2_Fps60MidMatrix(runs[0], wBuffer, rows)) return false;
        if (s_unitTop && s_nativeFrame) NativeWide_MidMatrix(rows);
        if (!PbW2_PicaPlanMid(i, rows)) return false;
        prev = runs[0];
    }
    return s_gpuCount != 0;
}

static bool render_eye_with_pica(int eye, u16 *target, const PicaTextureKey *textures, bool wBuffer,
                                 float depthScale, float clearDepth, bool trace, int pairRole) {
    u64 eyeStart = svcGetSystemTick();
    if (pairRole == 2 ? !PbW2_PicaBeginPairRight(s_alphaRef) : !PbW2_PicaBegin(s_alphaRef))
        return refuse_pica(pairRole ? PBW2_GPU_REFUSE_PAIR : PBW2_GPU_REFUSE_DISABLED);
    set_pica_fog();
    int gpuSlots[GPU_TEXTURES_MAX];
    u8 materialAlpha[GPU_TEXTURES_MAX];
    float invWidth[GPU_TEXTURES_MAX], invHeight[GPU_TEXTURES_MAX];
    unsigned formats = 0, textured = 0, blank = 0;
    float uvRaw = 0.0f, uvSent = 0.0f, wMin = 1e30f, wMax = 0.0f;
    unsigned modeTris[4] = {0}, plainTris = 0, translucentTris = 0;
    bool translucent3d = false;
    /* Alpha is available once all queued texture conversions finish.
     * Reading it during upload would drain the batch one texture at a time. */
    PbW2_PicaUploadBatchBegin();
    for (unsigned i = 0; i < s_gpuMaterialCount; ++i) {
        const Texture *tex = &s_gpuMaterials[i];
        gpuSlots[i] = -1;
        /* GX dimensions are powers of two, so their reciprocals are exact. */
        invWidth[i] = 1.0f / tex->width;
        invHeight[i] = 1.0f / tex->height;
        if (tex->format) {
            PicaTexture image = {tex->width, tex->height, tex->param, tex, gpu_texel, textures[i], gpu_bulk_convert};
            gpuSlots[i] = PbW2_PicaUpload(&image);
            if (gpuSlots[i] < 0) {
                PbW2_PicaUploadBatchEnd();
                return refuse_pica(PBW2_GPU_REFUSE_UPLOAD_LINEAR);
            }
            if (trace) {
                formats |= 1u << tex->format;
                ++textured;
            }
        }
    }
    PbW2_PicaUploadBatchEnd();
    for (unsigned i = 0; i < s_gpuMaterialCount; ++i) {
        materialAlpha[i] = PbW2_PicaTextureAlpha(gpuSlots[i]);
        if (trace && !materialAlpha[i]) ++blank;
    }
    u64 walkStart = svcGetSystemTick();
    s_drawCur.upload += walkStart - eyeStart;
    /* gpu_walk_fast: the reciprocals the divisions below use. */
    bool walkFast = __atomic_load_n(&s_walkFast, __ATOMIC_RELAXED);
    const float scaleX = 2.0f / s_width, scaleY = 2.0f / HEIGHT, colorScale = 1.0f / 31.0f;
    /* 60 fps field (fps60.c): the in-between picture is a first walk of
     * the same triangles with each vertex moved halfway back to last
     * tick; the second walk is the real picture, as before. A failure
     * in the first walk only drops the in-between picture. */
    bool mid = eye == 0 && !pairRole && s_fps60Frame, midFailed = false;
    bool shaderMid = false;
    unsigned nextSpan = 0;
    if (mid) {
        PbW2_Fps60MidBegin();
        if (PbW2_PicaMidShader()) {
            static unsigned attempted, accepted;
            shaderMid = plan_mid_shader(wBuffer);
            accepted += shaderMid;
            if (++attempted == 240) {
                Log_Line("PERF", "GPU halfway: %u/%u frames reused vertex data, %u shader plans rejected",
                         accepted, attempted, attempted - accepted);
                attempted = accepted = 0;
            }
            if (shaderMid) {
                PbW2_Fps60MidEnd(true);
                mid = false;
            }
        }
        /* A late frame has no budget for a second CPU vertex walk. */
        if (mid && PbW2_Fps60ShaderOnly()) {
            PbW2_Fps60ShaderDeclined();
            mid = false;
        }
    }
    u32 clear = s_fog.gpu ? fogged_clear(s_clearColor) : s_clearColor;
    u32 color = ((clear & 31) * 255 / 31) << 24 | (((clear >> 5) & 31) * 255 / 31) << 16
                | (((clear >> 10) & 31) * 255 / 31) << 8 | ((clear >> 16) & 31) * 255 / 31;
    /* Store a premultiplied clear colour, like the blended PICA fragments. */
    unsigned coverage = color & 255;
    if (coverage != 255) {
        unsigned r = (color >> 24) * coverage / 255;
        unsigned g = ((color >> 16) & 255) * coverage / 255;
        unsigned b = ((color >> 8) & 255) * coverage / 255;
        color = (r << 24) | (g << 16) | (b << 8) | coverage;
    }
    /* Slider-up 3D in one pass (setting stereo_one_pass): a composed
     * stereo frame walks the right eye straight after the left, into
     * the same arena, and one finish draws both (see the end of the
     * walk). walkEye is the eye the walk is building. */
    bool onePass = eye == 0 && !pairRole && s_gcStereo && !s_fps60Frame && PbW2_PicaStereoOnePass();
    int walkEye = eye;
    bool stats;
    s_eyesOnePass = false;
walk:
    stats = trace && !mid && walkEye == eye;
    for (unsigned i = 0; i < s_gpuCount; ++i) {
        if (shaderMid && i == nextSpan) nextSpan = PbW2_PicaMarkMid(i);
        const GpuTriangle *tri = &s_gpuTriangles[i];
        unsigned material = tri->material;
        const Texture *tex = &s_gpuMaterials[material];
        u32 polygon = tri->polygon;
        unsigned alpha = (polygon >> 16) & 31;
        unsigned textureAlpha = materialAlpha[material];
        if (alpha < 31 || (textureAlpha & PICA_TEX_ALPHA_FRACTIONAL)) translucent3d = true;
        bool decal = textured_decal(tex, polygon);
        /* Zero-alpha decal texels still draw the polygon colour. The
         * real-frame trace also measures geometry for invisible materials. */
        if (!textureAlpha && !decal && !stats) continue;
        float alphaFloat = alpha / 31.0f;
        PicaVertex vertex[3];
        for (unsigned j = 0; j < 3; ++j) {
            const Vertex *p = &tri->vertex[j];
            Vertex moved;
            if (mid) {
                float v[9] = {p->x, p->y, p->z, p->w, p->s, p->t, p->r, p->g, p->b};
                PbW2_Fps60MidVertex(tri->run[j], v);
                moved = (Vertex){v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8]};
                p = &moved;
            }
            /* Recreate clip-space coordinates so PICA performs the same
             * perspective division for colors and texture coordinates. */
            float w = 1.0f / p->w;
            float px = p->x;
            if (s_frameStereoActive) px += walkEye ? tri->shR[j] : tri->shL[j];
            if (walkFast) {
                float wc = w * colorScale;
                vertex[j] = (PicaVertex){
                    (px * scaleX - 1.0f) * w, (p->y * scaleY - 1.0f) * w,
                    wBuffer ? depthScale - w : -p->z * w, w,
                    p->s * w * invWidth[material], p->t * w * invHeight[material],
                    p->r * wc, p->g * wc, p->b * wc, alphaFloat,
                };
                continue;
            }
            vertex[j] = (PicaVertex){
                (px / (s_width / 2.0f) - 1.0f) * w, (p->y / (HEIGHT / 2.0f) - 1.0f) * w,
                /* After division this gives depth 1 - scale / W. PICA
                 * interpolates 1/W in screen space, preserving W order. */
                wBuffer ? depthScale - w : -p->z * w, w,
                p->s * w * invWidth[material], p->t * w * invHeight[material],
                p->r * w / 31.0f, p->g * w / 31.0f, p->b * w / 31.0f, alphaFloat,
            };
        }
        /* Keep interpolation in DS coordinates until the final GPU projection. */
        if (s_unitTop && s_nativeFrame) {
            for (unsigned j = 0; j < 3; ++j) {
                vertex[j].x *= 0.8f;
                vertex[j].y *= 0.8f;
            }
        }
        /* Keep repeating coordinates nonnegative. Moving an entire
         * triangle by a whole repeat period preserves perspective and
         * the DS floor rule for texels at negative coordinates. */
        if (stats) {
            for (unsigned j = 0; j < 3; ++j) {
                float as = fabsf(vertex[j].s), at = fabsf(vertex[j].t);
                if (as > uvRaw) uvRaw = as;
                if (at > uvRaw) uvRaw = at;
                if (vertex[j].w < wMin) wMin = vertex[j].w;
                if (vertex[j].w > wMax) wMax = vertex[j].w;
            }
            ++modeTris[(polygon >> 4) & 3];
            if (!tex->format) ++plainTris;
            if (alpha < 31) ++translucentTris;
        }
        if (tex->param & (1u << 16)) {
            float shift = repeat_shift(vertex[0].s, vertex[1].s, vertex[2].s,
                                       tex->param & (1u << 18) ? 2.0f : 1.0f);
            for (unsigned j = 0; j < 3; ++j) vertex[j].s += shift;
        }
        if (tex->param & (1u << 17)) {
            float shift = repeat_shift(vertex[0].t, vertex[1].t, vertex[2].t,
                                       tex->param & (1u << 19) ? 2.0f : 1.0f);
            for (unsigned j = 0; j < 3; ++j) vertex[j].t += shift;
        }
        if (stats) {
            for (unsigned j = 0; j < 3; ++j) {
                float as = fabsf(vertex[j].s), at = fabsf(vertex[j].t);
                if (as > uvSent) uvSent = as;
                if (at > uvSent) uvSent = at;
            }
        }
        int slot = gpuSlots[material];
        PbW2_PicaSetTriangleFog((polygon & GX_POLYGON_ATTR_MISC_FOG) != 0);
        bool translucentDepth = (polygon & (1u << 11)) != 0;
        unsigned translucentId = translucent_id(polygon);
        if (decal) {
            /* PICA interpolation agrees at the endpoints. Fractional GX decals
             * need the software path for their fixed-point color rounding. */
            if (textureAlpha & PICA_TEX_ALPHA_FRACTIONAL) {
                if (mid) {
                    midFailed = true;
                    break;
                }
                return refuse(PBW2_GPU_REFUSE_DECAL_FRACTIONAL);
            }
            if (!PbW2_PicaTriangle(vertex, slot, PICA_ALPHA_VISIBLE, true, alpha < 31 ? translucentId : 0,
                                   alpha == 31 || translucentDepth)) {
                if (mid) {
                    midFailed = true;
                    break;
                }
                return refuse_pica(PBW2_GPU_REFUSE_ARENA);
            }
            continue;
        }
        if (!textureAlpha) continue;
        /* GX truncates the product in five bits. An active alpha test
         * needs the software result if both factors can be fractional. */
        if (s_alphaTest && alpha < 31 && (textureAlpha & PICA_TEX_ALPHA_FRACTIONAL)) {
            if (mid) {
                midFailed = true;
                break;
            }
            return refuse(PBW2_GPU_REFUSE_ALPHATEST_FRACTIONAL);
        }
        bool blend = alpha < 31 || (textureAlpha & PICA_TEX_ALPHA_FRACTIONAL);
        if (alpha == 31 &&
            textureAlpha == (PICA_TEX_ALPHA_OPAQUE | PICA_TEX_ALPHA_FRACTIONAL)) {
            /* Reject alpha zero in the first pass. The opaque pass replaces
             * full-alpha pixels and resets their stencil even if they drew
             * in the first pass. */
            if (!PbW2_PicaTriangle(vertex, slot, PICA_ALPHA_VISIBLE, false, translucentId, translucentDepth)
                || !PbW2_PicaTriangle(vertex, slot, PICA_ALPHA_OPAQUE, false, 0, true)) {
                if (mid) {
                    midFailed = true;
                    break;
                }
                return refuse_pica(PBW2_GPU_REFUSE_ARENA);
            }
        } else if (!PbW2_PicaTriangle(vertex, slot, PICA_ALPHA_VISIBLE, false, blend ? translucentId : 0,
                                     !blend || translucentDepth)) {
            if (mid) {
                midFailed = true;
                break;
            }
            return refuse_pica(PBW2_GPU_REFUSE_ARENA);
        }
    }
    if (shaderMid) PbW2_PicaUseMidPlan();
    if (mid) {
        bool kept = PbW2_PicaFinishMid(!midFailed);
        PbW2_Fps60MidEnd(kept);
        mid = false;
        goto walk;
    }
    /* The left eye is walked: the right eye follows in the same arena
     * when the frame stays composed (the check below that turns
     * partial 3D alpha back to the CPU decides the same way after the
     * second walk) and both eyes fit. Otherwise the left eye finishes
     * alone and the caller walks the right eye, as before. */
    if (onePass && walkEye == 0 &&
        (PbW2_GpuComposeStereoBlend() || !(translucent3d || (coverage != 0 && coverage != 255))) &&
        PbW2_PicaMarkRightEye()) {
        walkEye = 1;
        goto walk;
    }
    u64 finishStart = svcGetSystemTick();
    s_drawCur.walk += finishStart - walkStart;
    if (eye == 0 && s_nativeFrame) {
        lock_display();
        for (s_nativeDraw = 0; s_nativeDraw < NATIVE_BUFFERS; ++s_nativeDraw) {
            if (s_nativeDraw != s_nativeDisplayed && s_nativeDraw != s_nativeReader) break;
        }
        s_unitBuffer[s_nativeDraw] = s_unitTop;
        unlock_display();
    }
    bool native = eye == 0 && s_nativeFrame;
    PbW2_PicaSetFrameWidth(s_width, native ? s_nativeFrames[s_nativeDraw] : NULL, s_drawAlpha[eye],
                           native ? s_nativeAlpha[s_nativeDraw] : NULL);
    PbW2_PicaSetNativeFine(native ? s_nativeFine[s_nativeDraw] : NULL);
    PbW2_PicaSetNativeUnit(native && s_unitTop);
    /* A capture frame must read back its own pixels, not the previous
     * frame's: force this finish synchronous under async readback.
     * Stereo frames force it too — unless this eye is part of a
     * pair-async submission, where the pair itself is the pending
     * unit and publishing together is the pair's whole construction. */
    PbW2_PicaSetForceSync(s_frameCapture || (s_frameStereoActive && !pairRole));
    if (trace && eye == 0) {
        Log_Line("GPU", "scene frame %u: %u triangles, %u/%u materials textured (%u transparent), formats=%02x, width=%u%s; "
                 "max |uv| %.1f periods as built, %.1f sent",
                 s_sceneSwaps + 1, s_gpuCount, textured, s_gpuMaterialCount, blank, formats, s_width,
                 s_nativeFrame ? " native" : "", (double)uvRaw, (double)uvSent);
        Log_Line("GPU", "scene frame %u: %s-buffer W %.2f..%.2f (depth scale %.3f, clear %.4f); triangles by mode "
                 "modulate=%u decal=%u toon=%u shadow=%u, untextured=%u, translucent=%u",
                 s_sceneSwaps + 1, wBuffer ? "W" : "Z", (double)wMin, (double)wMax, (double)depthScale,
                 (double)clearDepth, modeTris[0], modeTris[1], modeTris[2], modeTris[3], plainTris,
                 translucentTris);
        /* The larger textures (room shells, floors, sprites) with their
         * formats and how varied their uploaded texels are: a texture
         * uploaded flat (one colour) points at its VRAM source, a varied
         * one drawn flat points at sampling. */
        unsigned flat = 0, shown = 0;
        for (unsigned i = 0; i < s_gpuMaterialCount; ++i) {
            const Texture *tex = &s_gpuMaterials[i];
            if (!tex->format) continue;
            unsigned dominant, variety = PbW2_PicaTextureVariety(gpuSlots[i], &dominant);
            if (variety <= 1) ++flat;
            if (shown == 8 || tex->width * tex->height < 32 * 32) continue;
            ++shown;
            Log_Line("GPU", "scene frame %u: material %u fmt=%u %ux%u param=%08x pal=%05x slot=%d alpha=%u "
                     "texels %u%s distinct (top %u%%)",
                     s_sceneSwaps + 1, i, tex->format, tex->width, tex->height, tex->param, tex->paletteAddress,
                     gpuSlots[i], materialAlpha[i], variety, variety >= 64 ? "+" : "", dominant);
        }
        Log_Line("GPU", "scene frame %u: %u of %u textured materials uploaded as a single colour",
                 s_sceneSwaps + 1, flat, textured);
    }
    if (pairRole == 1)
        return draw_finished(finishStart, PbW2_PicaStagePairLeft(color, clearDepth, target)) ||
               refuse(PBW2_GPU_REFUSE_PAIR);
    if (pairRole == 2)
        return draw_finished(finishStart, PbW2_PicaFinishPairRight(color, clearDepth, target)) ||
               refuse(PBW2_GPU_REFUSE_PAIR);
    /* GPU compositor stage 2 (gpu_compose = draw): a native frame whose
     * 2D state is in the GPU subset is composed on the GPU; the finish
     * then skips the readback and publish_swap publishes it as a
     * GPU-composed frame. */
    /* Translucent 3D composes too: the CPU's native blend
     * (PbW2_G3OverFine) is the compositor's 8-bit blend (test-g3's
     * translucent stage). */
    /* Stereo on the GPU compositor: each eye composes the same 2D frame
     * over its own 3D layer. Partial 3D alpha stays on the CPU: the GPU
     * blends it in 8 bits, the CPU stereo path (PbW2_G3Over, DS
     * resolution) in RGB565, so those pixels could differ by a level.
     * The left eye's walk decides, before anything is submitted.
     * gpu_compose_stereo_blend accepts that level, as the flat path
     * does. */
    if (s_gcStereo && eye == 0 && !PbW2_GpuComposeStereoBlend() && (translucent3d || (coverage != 0 && coverage != 255))) {
        s_gcStereo = false;
        PbW2_GpuComposeNoteStereoTranslucent();
    }
    if (s_gcStereo && eye == 1 && !PbW2_PicaGcStereoLeftDone()) s_gcStereo = false;
    if (s_gcStereo) {
        s_gcFrame.unitScale = s_unitTop;
        PbW2_PicaArmGcStereo(&s_gcFrame, eye);
    } else if (native && PbW2_GpuComposeBuildFrame(&s_gcFrame)) {
        s_gcFrame.unitScale = s_unitTop;
        PbW2_PicaArmGc(&s_gcFrame);
    }
    if (!draw_finished(finishStart, PbW2_PicaFinish(color, clearDepth, target)))
        return refuse_pica(PBW2_GPU_REFUSE_FRAME_BEGIN);
    s_eyesOnePass = walkEye == 1 && PbW2_PicaTakeBothEyes();
    return true;
}

/* Log names for the pair-async refusal codes (g3_pica.h), indexed
 * by PBW2_PAIR_FAIL_*: stable vocabulary for the degrade line. */
static const char *pair_fail_name(int reason) {
    static const char *const names[PBW2_PAIR_FAIL_COUNT] = {
        "walk", "already-staged", "no-batches", "native-frame", "wide-alloc",
        "no-pair-buffers", "async-off", "pending-fence", "not-staged",
        "frame-begin", "arena-capacity",
    };
    if (reason < 0 || reason >= PBW2_PAIR_FAIL_COUNT) reason = 0;
    return names[reason];
}

/* A reused 3D frame keeps the published image. When that image is a
 * GPU-composed frame, its 2D layers are only in the composed picture,
 * so they are composed again over the held 3D layer (the 2D state may
 * have moved while the 3D did not); if this frame is no longer in the
 * GPU subset, the reuse is declined and the frame renders and reads
 * back normally. */
static bool reuse_keeps_gc(void) {
    if (!__atomic_load_n(&s_publishedGc, __ATOMIC_RELAXED)) return true;
    if (!s_nativeFrame || !PbW2_GpuComposeBuildFrame(&s_gcFrame)) return false;
    s_gcFrame.unitScale = s_unitTop;
    return PbW2_PicaGcRecompose(&s_gcFrame);
}

static bool render_with_pica(u32 swapFlags, bool afterVBlank) {
    s_refuseReason = PBW2_GPU_REFUSE_NONE;
    (void)PbW2_PicaTakeRefusal(); /* drain a stale record */
    if (!s_gpuCount) return false;
    u64 drawStart = svcGetSystemTick();
    memset(&s_drawCur, 0, sizeof s_drawCur);
    PicaTextureKey textures[GPU_TEXTURES_MAX] = {0};
    /* Stereo frames render both eyes at DS resolution into the two
     * drawing buffers: the native frame is a single-viewpoint render
     * (Build 23's scoped exclusion), so it stays flat-only. */
    s_nativeFrame = s_width == WIDE_WIDTH && !(reg_GX_DISPCAPCNT & REG_GX_DISPCAPCNT_E_MASK) &&
                    !s_frameStereoActive;
    PicaFrameKey frame = {
        s_gpuCount, s_gpuMaterialCount, s_width, s_alphaRef, s_alphaTest | (s_nativeFrame << 1) | ((swapFlags & 3) << 2) | (s_unitTop << 4) | (s_expandField << 5),
        s_clearColor, s_clearDepth, fog_key(),
    };
    bool trace = scene_trace_frame(s_sceneSwaps);
    ++s_materialGen; /* the loop below may rebind materials' banks */
    Texture bindings = {0};
    unsigned changedAtVBlank = 0;
    if (afterVBlank) bind_texture(&bindings);
    for (unsigned i = 0; i < s_gpuMaterialCount; ++i) {
        Texture *tex = &s_gpuMaterials[i];
        if (!tex->format) continue;
        if (afterVBlank) {
            if (trace && (tex->key.banks != bindings.key.banks ||
                memcmp(tex->key.revision, bindings.key.revision, sizeof tex->key.revision)))
                ++changedAtVBlank;
            if (tex->key.banks != bindings.key.banks) {
                memcpy(tex->tiles, bindings.tiles, sizeof tex->tiles);
                memcpy(tex->palette, bindings.palette, sizeof tex->palette);
                tex->key.banks = bindings.key.banks;
            }
        } else {
            /* Outside a queued VBlank swap, keep submission-time inputs. */
            for (unsigned bank = 0; bank < 7; ++bank) {
                if ((tex->key.banks & (4u << (4 * bank))) &&
                    tex->key.revision[bank] != PbW2_VramBankRevision(bank))
                    return refuse(PBW2_GPU_REFUSE_VRAM_CHANGED);
            }
        }
        textures[i] = texture_cache_key(tex, i);
    }
    if (trace) scene_snapshot_diff(s_sceneSwaps + 1, textures);
    if (trace && afterVBlank)
        Log_Line("GPU", "scene frame %u: VBlank changed banks for %u queued materials",
                 s_sceneSwaps + 1, changedAtVBlank);
    /* Reuse the last published image only when all render inputs agree.
     * Texture revision keys include palette and compressed descriptor data. */
    if (s_previousGpuFrame && !memcmp(&frame, &s_previousFrame, sizeof frame) &&
        !memcmp(textures, s_previousTextures, s_gpuMaterialCount * sizeof(*textures)) &&
        !memcmp(s_gpuTriangles, s_previousTriangles, s_gpuCount * sizeof(*s_gpuTriangles)) &&
        reuse_keeps_gc()) {
        s_reusedFrame = true;
        if (trace) Log_Line("GPU", "scene frame %u: reuses previous 3D output", s_sceneSwaps + 1);
        return true;
    }
    /* 60 fps field and battles (fps60.c): a new field or battle frame
     * that the GPU compositor can carry gets an in-between picture
     * before it, when its scene's setting is on. */
    bool canCompose = s_nativeFrame && !s_frameStereoActive && !s_frameCapture &&
                      __atomic_load_n(&s_publishedGc, __ATOMIC_RELAXED);
    s_fps60Frame = PbW2_Fps60PrepareGpu(canCompose, s_frameScene, s_width, PbW2_PicaMidShader());

    bool wBuffer = (swapFlags & (GX_BUFFERMODE_W << 1)) != 0;
    /* The swap chose W after start_frame saw Z: fog by depth units the
     * fog LUT does not use, so the frame takes the software fog. */
    if (wBuffer && s_fog.gpu) return refuse(PBW2_GPU_REFUSE_FOG_WBUFFER);
    float depthScale = 0.0f;
    float clearDepth = s_clearDepth / 32767.0f;
    if (wBuffer) {
        float clearW = clear_w();
        float maxInvW = 1.0f / clearW;
        for (unsigned i = 0; i < s_gpuCount; ++i) {
            const Vertex *v = s_gpuTriangles[i].vertex;
            for (unsigned j = 0; j < 3; ++j) {
                if (v[j].w > maxInvW) maxInvW = v[j].w;
            }
        }
        depthScale = 0.5f / maxInvW;
        clearDepth = 1.0f - depthScale / clearW;
    }

    /* Stereo pair-async: with gpu_async on, the pair is submitted
     * as one pending unit instead of force-syncing both eyes. This
     * was built for WIDTH frames (menus — where the sync readback
     * tax is felt); the perf-round2 lane extends it to WIDE_WIDTH
     * frames, which is where battles and the wide field actually
     * render under wide_field, so the path finally reaches the
     * frames it was built for. For wide frames the pica side
     * enforces readiness itself inside PbW2_PicaStagePairLeft (its
     * right-eye buffers are allocated there, before any GPU
     * submission), so this gate only pre-checks the WIDTH pair's
     * init-time buffers. If the pair cannot be staged or submitted
     * (allocation failure, or arena capacity across two eyes),
     * degrade to exactly the force-sync stereo rendering below —
     * never to a half-submitted pair. */
    /* A stereo frame the GPU compositor can show: both eyes render at
     * DS resolution as below, each into the compositor's held texture
     * with no readback (g3_pica.c's gc_take_armed). The 2D frame is
     * built once, from the live state, for both eyes. */
    s_gcStereo = s_frameStereoActive && s_width == WIDE_WIDTH &&
                 PbW2_GpuComposeBuildStereoFrame(&s_gcFrame,
                                                 s_frameStereo2d > 0 && s_frameScene != PBW2_G3_SCENE_FIELD);
    bool pairAsync = !s_gcStereo && s_frameStereoActive && !s_frameCapture &&
                     (s_width == WIDTH || s_width == WIDE_WIDTH) &&
                     PbW2_PicaAsyncEnabled() &&
                     (s_width != WIDTH || PbW2_PicaPairReady());
    if (pairAsync) {
        (void)PbW2_PicaPairFail(); /* drain any stale refusal record */
        if (render_eye_with_pica(0, s_frameBuffers[0].color, textures, wBuffer, depthScale, clearDepth, trace, 1) &&
            render_eye_with_pica(1, s_frameBuffers[1].color, textures, wBuffer, depthScale, clearDepth, trace, 2)) {
            /* Queued as one pending pair; publish_swap records it via
             * PbW2_PicaAsyncPending like any async frame. */
        } else {
            /* Perf round 3: name the refusal. The old line fired
             * once per boot and claimed stereo "stays force-sync";
             * in fact the degrade is per-frame and the next frame
             * retries after a temporary texture-cache eviction storm.
             * Log the first occurrence of each reason with its
             * running count; the counts themselves ride the next
             * occurrence of another reason, so a log reader can
             * always tell a one-off from a pattern. */
            int reason = PbW2_PicaPairFail();
            static unsigned s_pairFailSeen, s_pairFailCount[PBW2_PAIR_FAIL_COUNT];
            if (reason < 0 || reason >= PBW2_PAIR_FAIL_COUNT) reason = PBW2_PAIR_FAIL_NONE;
            ++s_pairFailCount[reason];
            if (!(s_pairFailSeen & (1u << reason))) {
                s_pairFailSeen |= 1u << reason;
                Log_Line("GPU", "stereo pair async could not stage a pair (reason %s, occurrence %u); this frame degrades to force-sync, pair-async retries next frame",
                         pair_fail_name(reason), s_pairFailCount[reason]);
            }
            pairAsync = false;
        }
    }
    if (!pairAsync) {
        if (!render_eye_with_pica(0, s_frameBuffers[0].color, textures, wBuffer, depthScale, clearDepth, trace, 0))
            return false;
        /* A one-pass stereo frame already drew and composed its right eye. */
        if (s_frameStereoActive && !s_eyesOnePass &&
            !render_eye_with_pica(1, s_frameBuffers[1].color, textures, wBuffer, depthScale, clearDepth, trace, 0)) {
            PbW2_PicaGcStereoCancel(); /* a composed left eye publishes nothing alone */
            return false;
        }
    }
    s_previousGpuFrame = true;
    s_previousFrame = frame;
    memcpy(s_previousTextures, textures, s_gpuMaterialCount * sizeof(*textures));
    draw_prof_frame(drawStart);
    GpuTriangle *finished = s_gpuTriangles;
    s_gpuTriangles = s_previousTriangles;
    s_previousTriangles = finished;
    return true;
}
#endif

/* The CPU path's draw: while the parallax model is inactive this is
 * exactly the historical single raster_triangle call on the caller's
 * vertices. While active, the left eye is rasterized into buffer 0
 * with the shL shifts and the right eye into buffer 1 with shR; the
 * drawing pointer is restored before returning, so every other
 * consumer keeps seeing buffer 0. */
static void raster_cpu_pair(Vertex a, Vertex b, Vertex c, const Texture *texture, u32 polygon,
                            const float shL[3], const float shR[3]) {
    if (!s_frameStereoActive) {
        raster_triangle(a, b, c, texture, polygon);
        return;
    }
    Vertex la = a, lb = b, lc = c;
    la.x += shL[0];
    lb.x += shL[1];
    lc.x += shL[2];
    raster_triangle(la, lb, lc, texture, polygon);
    Vertex ra = a, rb = b, rc = c;
    ra.x += shR[0];
    rb.x += shR[1];
    rc.x += shR[2];
    s_drawing = &s_frameBuffers[1];
    raster_triangle(ra, rb, rc, texture, polygon);
    s_drawing = &s_frameBuffers[0];
}

#ifdef PBW2_GPU_GEOMETRY
/* The material memo's inputs, read in texture_state's order: the
 * global VRAM revision first, so a write racing a build misses next
 * time. */
static void material_inputs(MaterialInputs *in) {
    memset(in, 0, sizeof *in);
    in->revision = PbW2_VramRevision();
    in->gen = s_materialGen;
    in->texture = s_texture;
    in->palette = s_palette;
    for (unsigned bank = 0; bank < 7; ++bank) in->vramcnt[bank] = vram_ctl(bank);
}
#endif

static void draw_triangle(const Vertex *a, const Vertex *b, const Vertex *c, Texture *texture, bool *textureReady,
                          const float shL[3], const float shR[3]) {
#ifdef PBW2_GPU_GEOMETRY
    if (s_gpuFrame) {
        float area = edge(*a, *b, c->x, c->y);
        unsigned alpha = (s_polygon >> 16) & 31;
        if (fabsf(area) < 0.001f || !(s_polygon & (area < 0 ? 0x80u : 0x40u)) || alpha <= s_alphaRef) {
            ++PbW2_G3Prof.trisCulled;
            return;
        }
    }
#endif
    u64 texStart = PbW2_GxSampleStart(&s_texSample);
#ifdef PBW2_GPU_GEOMETRY
    /* Material memo (gx_fast): a GPU-batched triangle whose texture
     * inputs match the last lookup reuses its material index without
     * building the Texture. Triangles that fall back to the CPU (toon,
     * shadow, fog, a full batch) still build it below. */
    unsigned memoMaterial = GPU_TEXTURES_MAX + 1;
    MaterialInputs inputs = {0};
    bool memoInputs = false;
    if (s_gpuFrame && PbW2_G3Fast) {
        unsigned mode = (s_polygon >> 4) & 3;
        if (mode != GX_POLYGONMODE_TOON && mode != GX_POLYGONMODE_SHADOW &&
            !(s_fog.enabled && !s_fog.gpu && (s_polygon & GX_POLYGON_ATTR_MISC_FOG))) {
            material_inputs(&inputs);
            memoInputs = true;
            if (s_matMemo.valid && !memcmp(&s_matMemo.in, &inputs, sizeof inputs)) {
                memoMaterial = s_matMemo.material;
                ++PbW2_G3Prof.fastMatHits;
            }
        }
    }
    /* The memo may only learn from a Texture built after its inputs
     * were read (a fan's later triangles reuse an earlier build). */
    bool builtAfterInputs = false;
    if (memoMaterial > GPU_TEXTURES_MAX && !*textureReady) {
        builtAfterInputs = memoInputs;
#else
    if (!*textureReady) {
#endif
        *texture = texture_state();
        *textureReady = true;
    }
#ifdef PBW2_GPU_GEOMETRY
    if (s_gpuFrame) {
        unsigned mode = (s_polygon >> 4) & 3;
        if (mode == GX_POLYGONMODE_TOON || mode == GX_POLYGONMODE_SHADOW ||
            (s_fog.enabled && !s_fog.gpu && (s_polygon & GX_POLYGON_ATTR_MISC_FOG))) {
            PbW2_GxSampleEnd(texStart, &PbW2_G3Prof.estTexTicks);
            if (mode == GX_POLYGONMODE_TOON) report_gpu_fallback(GPU_FALLBACK_TOON, "toon or highlight shading");
            else if (mode == GX_POLYGONMODE_SHADOW) report_gpu_fallback(GPU_FALLBACK_SHADOW, "shadow polygons");
            else report_gpu_fallback(GPU_FALLBACK_FOG, !s_gpuFogSetting ? "fog (setting gpu_fog off)"
                                                       : s_fog.alphaOnly ? "fog (alpha only)"
                                                                         : "fog (W-buffer)");
            replay_on_cpu();
            ++PbW2_G3Prof.trisCpu;
            raster_cpu_pair(*a, *b, *c, texture, s_polygon, shL, shR);
            return;
        }
        unsigned material;
        if (memoMaterial <= GPU_TEXTURES_MAX) {
            material = memoMaterial;
#ifdef PBW2_G3_SELFCHECK
            /* Reference: build the Texture and look it up. Same index,
             * and gpu_material leaves the list alone on a repeat. */
            Texture ref = texture_state();
            unsigned last = s_lastMaterial, count = s_gpuMaterialCount;
            ++PbW2_G3SelfCheckRuns;
            if (gpu_material(&ref) != material || last != s_lastMaterial || count != s_gpuMaterialCount)
                ++PbW2_G3SelfCheckFails;
#endif
        } else {
            material = gpu_material(texture);
            /* The memo always describes the latest lookup, or nothing. */
            s_matMemo.valid = builtAfterInputs;
            if (builtAfterInputs) {
                s_matMemo.in = inputs;
                s_matMemo.material = material;
            }
        }
        PbW2_GxSampleEnd(texStart, &PbW2_G3Prof.estTexTicks);
        texStart = 0;
        if (s_gpuCount < GPU_TRIANGLES_MAX && material < GPU_TEXTURES_MAX) {
            unsigned i = s_gpuCount++;
            s_gpuTriangles[i].vertex[0] = *a;
            s_gpuTriangles[i].vertex[1] = *b;
            s_gpuTriangles[i].vertex[2] = *c;
            s_gpuTriangles[i].shL[0] = shL[0];
            s_gpuTriangles[i].shL[1] = shL[1];
            s_gpuTriangles[i].shL[2] = shL[2];
            s_gpuTriangles[i].shR[0] = shR[0];
            s_gpuTriangles[i].shR[1] = shR[1];
            s_gpuTriangles[i].shR[2] = shR[2];
            s_gpuTriangles[i].material = material;
            s_gpuTriangles[i].polygon = s_polygon;
            s_gpuTriangles[i].run[0] = s_triRuns[0];
            s_gpuTriangles[i].run[1] = s_triRuns[1];
            s_gpuTriangles[i].run[2] = s_triRuns[2];
            s_gpuTriangles[i].runPad = 0;
            ++PbW2_G3Prof.trisGpu;
            return;
        }
        report_gpu_fallback(GPU_FALLBACK_CAPACITY, "geometry batch capacity");
        replay_on_cpu();
        texStart = 0;
        if (!*textureReady) {
            *texture = texture_state();
            *textureReady = true;
        }
    }
#endif
    PbW2_GxSampleEnd(texStart, &PbW2_G3Prof.estTexTicks);
    ++PbW2_G3Prof.trisCpu;
    raster_cpu_pair(*a, *b, *c, texture, s_polygon, shL, shR);
}

/* The viewport transform of one clipped vertex (perspective divide,
 * DS viewport, depth to [0, 1]); false when w is too small, which drops
 * the whole triangle. The one definition both the reference loop and
 * the strip cache use, so their arithmetic is the same instructions. */
static inline bool viewport_vertex(Vertex *v, unsigned x0, unsigned y0, float sx, float sy) {
    if (v->w < 0.000001f) return false;
    v->w = 1.0f / v->w;
    v->x = (s_width - WIDTH) / 2 + x0 + sx * (v->x * v->w + 1.0f);
    v->y = HEIGHT - y0 - sy * (v->y * v->w + 1.0f);
    v->z = (v->z * v->w + 1.0f) * 0.5f;
    v->s *= v->w; v->t *= v->w;
    v->r *= v->w; v->g *= v->w; v->b *= v->w;
    return true;
}

static void submit_triangle_impl(const ClipVertex *a, const ClipVertex *b, const ClipVertex *c) {
    ++PbW2_G3Prof.trisIn;
    if (a->outside & b->outside & c->outside) {
        ++PbW2_G3Prof.trisOffscreen;
        return;
    }
    Vertex vertices[12], scratch[12];
    Vertex *input = vertices;
    unsigned count = 3;
    unsigned outside = a->outside | b->outside | c->outside;
    /* gx_fast: an unclipped triangle's screen vertices come from the
     * strip cache below, so the clip-space copies are not needed. */
    bool fastScreen = PbW2_G3Fast && !outside;
    if (!fastScreen) {
        input[0] = a->vertex;
        input[1] = b->vertex;
        input[2] = c->vertex;
    }
    if (outside) {
        ++PbW2_G3Prof.trisClipped;
        Vertex *output = scratch;
        for (unsigned plane = 0; plane < 6; ++plane) {
            /* Clipping interpolates along an edge. A plane containing all
             * three original vertices also contains every generated vertex. */
            if (!(outside & (1u << plane))) continue;
            unsigned clipped = 0;
            Vertex prev = input[count - 1];
            float d = plane_distance(&prev, plane);
            for (unsigned i = 0; i < count; ++i) {
                Vertex cur = input[i];
                float e = plane_distance(&cur, plane);
                if ((d < 0) != (e < 0)) output[clipped++] = interpolate(prev, cur, d / (d - e));
                if (e >= 0) output[clipped++] = cur;
                prev = cur;
                d = e;
            }
            count = clipped;
            if (count < 3) return;
            Vertex *previous = input;
            input = output;
            output = previous;
        }
    }
    unsigned x0 = s_viewport & 255, y0 = (s_viewport >> 8) & 255;
    unsigned x1 = (s_viewport >> 16) & 255, y1 = (s_viewport >> 24) & 255;
    if (x0 > x1 || y0 > y1) return;
    float sx = (x1 - x0 + 1) * 0.5f, sy = (y1 - y0 + 1) * 0.5f;
    if (fastScreen) {
        /* gx_fast: every vertex is a strip slot; take or fill its cached
         * transform (s_stripScreen). Same helper, same inputs, same bits. */
        const ClipVertex *slots[3] = {a, b, c};
        for (unsigned i = 0; i < 3; ++i) {
            unsigned k = (unsigned)(slots[i] - s_strip);
            if (s_stripScreen[k].state && s_stripScreen[k].viewport == s_viewport &&
                s_stripScreen[k].width == s_width) {
                ++PbW2_G3Prof.fastScreenHits;
#ifdef PBW2_G3_SELFCHECK
                Vertex ref = slots[i]->vertex;
                bool ok = viewport_vertex(&ref, x0, y0, sx, sy);
                ++PbW2_G3SelfCheckRuns;
                if (ok != (s_stripScreen[k].state == 1) || (ok && memcmp(&ref, &s_stripScreen[k].screen, sizeof ref)))
                    ++PbW2_G3SelfCheckFails;
#endif
            } else {
                s_stripScreen[k].screen = slots[i]->vertex;
                s_stripScreen[k].state = viewport_vertex(&s_stripScreen[k].screen, x0, y0, sx, sy) ? 1 : 2;
                s_stripScreen[k].viewport = s_viewport;
                s_stripScreen[k].width = s_width;
            }
            if (s_stripScreen[k].state != 1) return;
            input[i] = s_stripScreen[k].screen;
        }
    } else {
        for (unsigned i = 0; i < count; ++i) {
            if (!viewport_vertex(&input[i], x0, y0, sx, sy)) return;
        }
    }
    start_frame();
    /* Stereo parallax (SoulSilver's g3soft model): per-vertex eye
     * shifts from the post-divide depth — after the viewport
     * transform above, input[i].z IS zf = 0.5 * (z / w) + 0.5 (0
     * near, 1 far) and 1 / input[i].w recovers the clip w. Computed
     * once here so the CPU rasterizer and the PICA batch consume the
     * same numbers. While the model is inactive the shifts stay
     * exactly zero and no consumer's behaviour changes. */
    float shL[12] = {0}, shR[12] = {0};
    if (s_frameStereoActive) {
        if (s_frameBattle) {
            /* Battle lock: parallax 0.25 expressed as an integer
             * split — the left eye is the reference and the right
             * eye takes (sd + 1) / 2 px, the same shift stereo_2d
             * gives the priority-3 backdrop, so battlers sit on
             * their platforms. FOE DEEPER adds a foe offset.
             * SoulSilver grades it continuously by the draw's mean
             * screen x, but Gen 5's backdrop is continuous 3D
             * scenery: a per-polygon gradient shifted every polygon
             * by its own amount and sheared the stage along polygon
             * boundaries. The offset is therefore
             * quantised to two zones stepped on the draw's mean
             * screen y against the battle split row: every
             * foe-zone polygon takes the gradient's deep endpoint
             * +(sd + 1) / 3 and every player-zone polygon its
             * shallow endpoint -(sd + 1) / 3, so all polygons in a
             * zone share one identical shift and cannot shear
             * against each other. The single remaining step sits
             * at the horizon row, where the 2D row split steps
             * too. A straddling polygon takes its mean's zone
             * wholesale — the same mean rule SS already uses.
             * The mean is the DRAW's mean: a quad arrives here as
             * two triangles, and when emit_vertex submits a quad
             * it arms s_drawZoneOverride with the zone of the
             * whole quad's mean, so both halves take the same
             * zone. Without that, the two triangles' own means
             * straddle the split row for any tall quad (the
             * player's back sprite above all: top ~65, feet
             * ~175 puts one triangle's mean on each side) and
             * the draw shears along its diagonal. */
            float base = (float)((s_frameSd + 1) / 2);
            float e = 0.0f;
            if (s_frameStereo2d == 2) {
                float zone = (float)(s_frameSd + 1) / 3.0f;
                if (s_drawZoneOverride) {
                    e = s_drawZoneFoe ? zone : -zone;
                } else {
                    float meanY = 0.0f;
                    for (unsigned i = 0; i < count; ++i) meanY += input[i].y;
                    meanY /= (float)count;
                    e = meanY < (float)PBW2_BATTLE_SPLIT_ROW ? zone : -zone;
                }
            }
            for (unsigned i = 0; i < count; ++i) shR[i] = base + e;
        } else {
            float par[12];
            if (s_fieldDepth.mode) {
                bool centre = fabsf(input[0].x - s_width * 0.5f) < 25.6f &&
                              fabsf(input[0].y - HEIGHT * 0.5f) < 24.0f;
                field_depth_add(&s_fieldDepth, input[0].w, input[0].z, centre);
            }
            bool degenerate = false;
            for (unsigned i = 0; i < count; ++i) {
                float zf = input[i].z;
                float wClip = 1.0f / input[i].w;
                if (wClip < 1e-3f || zf < -0.001f || zf > 1.001f) degenerate = true;
                float z2 = zf * zf, z4 = z2 * z2;
                par[i] = s_fieldDepth.gain > 0 ? field_depth_shift(&s_fieldDepth, input[i].w)
                                               : 0.3f + 0.7f * z4 * z4;
            }
            if (degenerate) {
                /* One bad vertex flattens the whole triangle to the
                 * uniform parallax so it cannot shear between
                 * the eyes. */
                float uniform = s_fieldDepth.gain > 0 ? 0.25f : 0.65f;
                for (unsigned i = 0; i < count; ++i) par[i] = uniform;
            } else if ((s_texture >> 26) & 7) {
                /* Sprite rule: a small textured quad (<= 64 x 64
                 * texels) takes one parallax from its feet — the
                 * lowest vertex on screen — so the sprite cannot
                 * shear against the ground it stands on. */
                unsigned texWidth = 8u << ((s_texture >> 20) & 7);
                unsigned texHeight = 8u << ((s_texture >> 23) & 7);
                if (texWidth <= 64 && texHeight <= 64) {
                    unsigned feet = 0;
                    for (unsigned i = 1; i < count; ++i)
                        if (input[i].y > input[feet].y) feet = i;
                    for (unsigned i = 0; i < count; ++i) par[i] = par[feet];
                }
            }
            for (unsigned i = 0; i < count; ++i) {
                shL[i] = -(float)s_frameSd * par[i];
                shR[i] = (float)s_frameSd * par[i];
            }
        }
    }
    Texture texture;
    bool textureReady = false;
#ifdef PBW2_GPU_GEOMETRY
    /* 60 fps field: an unclipped triangle keeps its vertices' runs; the
     * vertices of a clipped one take its first vertex's. */
    s_triRuns[0] = a->run;
    s_triRuns[1] = outside ? a->run : b->run;
    s_triRuns[2] = outside ? a->run : c->run;
#endif
    for (unsigned i = 2; i < count; ++i) {
        const float triL[3] = {shL[0], shL[i - 1], shL[i]};
        const float triR[3] = {shR[0], shR[i - 1], shR[i]};
        draw_triangle(&input[0], &input[i - 1], &input[i], &texture, &textureReady, triL, triR);
    }
}

/* Sampled-timing shell for [PERF2] gx split (btl_prof.h). */

static void submit_triangle(const ClipVertex *a, const ClipVertex *b, const ClipVertex *c) {
    u64 start = PbW2_GxSampleStart(&s_triSample);
    submit_triangle_impl(a, b, c);
    PbW2_GxSampleEnd(start, &PbW2_G3Prof.estTriTicks);
}

static s64 matrix_dot(const MtxFx44 *matrix, const s16 vector[3], unsigned axis) {
    return (s64)vector[0] * matrix->m[0][axis] + (s64)vector[1] * matrix->m[1][axis]
         + (s64)vector[2] * matrix->m[2][axis];
}

/* Arm the per-draw battle zone override for one quad: the zone is
 * decided by the mean of the quad's four screen-space y values —
 * the same viewport transform submit_triangle applies — so the
 * quad's two triangles cannot take opposite zones. Returns false
 * (override left disarmed) if any vertex is degenerate, matching
 * the cases submit_triangle rejects outright. */
static bool arm_draw_zone(const ClipVertex *v0, const ClipVertex *v1,
                          const ClipVertex *v2, const ClipVertex *v3) {
    const ClipVertex *quad[4] = {v0, v1, v2, v3};
    unsigned y0 = (s_viewport >> 8) & 255, y1 = (s_viewport >> 24) & 255;
    float sy = (y1 - y0 + 1) * 0.5f;
    float meanY = 0.0f;
    for (unsigned i = 0; i < 4; ++i) {
        float w = quad[i]->vertex.w;
        if (w < 0.000001f && w > -0.000001f) return false;
        meanY += (float)HEIGHT - (float)y0 - sy * (quad[i]->vertex.y / w + 1.0f);
    }
    meanY *= 0.25f;
    s_drawZoneFoe = meanY < (float)PBW2_BATTLE_SPLIT_ROW;
    s_drawZoneOverride = true;
    return true;
}

/* Clip-vertex memo (gx_fast, the "vtx" stage; grok/mega-perf-6). A
 * vertex's clip coordinates are a pure function of its three 4.12
 * coordinates and the clip matrix, and field geometry submits the
 * same corner again and again (quads and strips sharing edges, tiles
 * sharing corners) under one matrix. 256 direct-mapped entries
 * keyed on the coordinates, tagged with an epoch that moves whenever the clip
 * matrix content differs from the memo's copy (compared in full on
 * every vertex, like the lighting memo), so a hit returns the floats
 * the transform below would compute. test-g3 self-checks every hit. */
enum { VTX_MEMO = 256 };
static struct {
    u32 xy, epoch;
    s32 z;
    float c[4];
} s_vtxMemo[VTX_MEMO];
static MtxFx44 s_vtxMemoClip;
static u32 s_vtxMemoEpoch;

static void emit_vertex(const MtxFx44 *clip, const MtxFx44 *tex) {
    if (!s_inPrimitive) return;
    ++PbW2_G3Prof.vertices;
    u64 vtxStart = PbW2_GxSampleStart(&s_vtxSample);
    float c[4];
    bool memoHit = false;
    unsigned memoSlot = 0;
    u32 memoXy = 0;
    if (PbW2_G3Fast) {
        if (!s_vtxMemoEpoch || memcmp(clip, &s_vtxMemoClip, sizeof s_vtxMemoClip)) {
            s_vtxMemoClip = *clip;
            if (++s_vtxMemoEpoch == 0) {
                memset(s_vtxMemo, 0, sizeof s_vtxMemo);
                s_vtxMemoEpoch = 1;
            }
        }
        memoXy = (u16)s_xyz[0] | ((u32)(u16)s_xyz[1] << 16);
        u32 h = memoXy * 0x9e3779b1u ^ (u32)(u16)s_xyz[2] * 0x85ebca6bu;
        memoSlot = h >> 24;
        if (s_vtxMemo[memoSlot].epoch == s_vtxMemoEpoch && s_vtxMemo[memoSlot].xy == memoXy &&
            s_vtxMemo[memoSlot].z == s_xyz[2]) {
            memcpy(c, s_vtxMemo[memoSlot].c, sizeof c);
            memoHit = true;
            ++PbW2_G3Prof.fastVtxHits;
        }
    }
    if (memoHit) {
#ifdef PBW2_G3_SELFCHECK
        for (unsigned i = 0; i < 4; ++i) {
            s64 sum = (s64)s_xyz[0] * clip->m[0][i] + (s64)s_xyz[1] * clip->m[1][i] +
                      (s64)s_xyz[2] * clip->m[2][i] + (s64)FX32_ONE * clip->m[3][i];
            float ref = (float)sum * (1.0f / (FX32_ONE * FX32_ONE));
            ++PbW2_G3SelfCheckRuns;
            if (memcmp(&ref, &c[i], sizeof ref)) ++PbW2_G3SelfCheckFails;
        }
#endif
    } else if (PbW2_G3Fast) {
        /* Same bits as the loop below without the __aeabi_l2f call
         * (g3_fast.h; gx_fast, the "vtx" stage). */
        for (unsigned i = 0; i < 4; ++i) {
            s64 sum = (s64)s_xyz[0] * clip->m[0][i] + (s64)s_xyz[1] * clip->m[1][i] +
                      (s64)s_xyz[2] * clip->m[2][i] + (s64)FX32_ONE * clip->m[3][i];
            c[i] = g3_fx64_to_float_scaled(sum);
#ifdef PBW2_G3_SELFCHECK
            float ref = (float)sum * (1.0f / (FX32_ONE * FX32_ONE));
            ++PbW2_G3SelfCheckRuns;
            if (memcmp(&ref, &c[i], sizeof ref)) ++PbW2_G3SelfCheckFails;
#endif
        }
        s_vtxMemo[memoSlot].xy = memoXy;
        s_vtxMemo[memoSlot].z = s_xyz[2];
        s_vtxMemo[memoSlot].epoch = s_vtxMemoEpoch;
        memcpy(s_vtxMemo[memoSlot].c, c, sizeof c);
    } else {
        for (unsigned i = 0; i < 4; ++i) {
            s64 sum = (s64)s_xyz[0] * clip->m[0][i] + (s64)s_xyz[1] * clip->m[1][i] +
                      (s64)s_xyz[2] * clip->m[2][i] + (s64)FX32_ONE * clip->m[3][i];
            c[i] = (float)sum * (1.0f / (FX32_ONE * FX32_ONE));
        }
    }
    s16 uv[2] = {s_texcoord[0], s_texcoord[1]};
    if ((s_texture >> 30) == GX_TEXGEN_VERTEX) {
        /* The generator uses the original vertex, before modelview and clip. */
        for (unsigned i = 0; i < 2; ++i) {
            uv[i] = (s16)(s_rawTexcoord[i] + (matrix_dot(tex, s_xyz, i) >> 24));
        }
    }
    Vertex v = {c[0], c[1], c[2], c[3], uv[0] / 16.0f, uv[1] / 16.0f,
                s_vertexColor & 31, (s_vertexColor >> 5) & 31, (s_vertexColor >> 10) & 31};
    /* A strip or quad can submit a vertex more than once. Its clip
     * coordinates are already fixed at emission, so classify it once. */
    float limit = clip_limit_x(&v), limitY = clip_limit_y(&v);
    unsigned outside = (v.x < -limit) | ((v.x > limit) << 1)
                     | ((v.y < -limitY) << 2) | ((v.y > limitY) << 3)
                     | ((v.z < -v.w) << 4) | ((v.z > v.w) << 5);
    ClipVertex *current = &s_strip[s_count & 3];
    *current = (ClipVertex){v, outside, FPS60_NO_RUN};
#ifdef PBW2_GPU_GEOMETRY
    if (PbW2_Fps60Recording() && !PbW2_G3ReplayReplaying()) current->run = PbW2_Fps60Run(clip, s_viewport, s_xyz);
#endif
    s_stripScreen[s_count & 3].state = 0;
    ++s_count;
    PbW2_GxSampleEnd(vtxStart, &PbW2_G3Prof.estVtxTicks);
    switch (s_primitive) {
    case GX_BEGIN_TRIANGLES:
        if (s_count == 3) { submit_triangle(&s_strip[0], &s_strip[1], current); s_count = 0; }
        break;
    case GX_BEGIN_QUADS:
        if (s_count == 4) {
            bool armed = arm_draw_zone(&s_strip[0], &s_strip[1], &s_strip[2], current);
            submit_triangle(&s_strip[0], &s_strip[1], &s_strip[2]);
            submit_triangle(&s_strip[0], &s_strip[2], current);
            if (armed) s_drawZoneOverride = false;
            s_count = 0;
        }
        break;
    case GX_BEGIN_TRIANGLE_STRIP:
        if (s_count >= 3) {
            const ClipVertex *a = &s_strip[(s_count - 3) & 3], *b = &s_strip[(s_count - 2) & 3];
            if (s_count & 1) submit_triangle(a, b, current);
            else submit_triangle(b, a, current);
        }
        break;
    case GX_BEGIN_QUAD_STRIP:
        if (s_count >= 4 && !(s_count & 1)) {
            const ClipVertex *a = &s_strip[(s_count - 4) & 3], *b = &s_strip[(s_count - 3) & 3];
            const ClipVertex *c = &s_strip[(s_count - 2) & 3];
            bool armed = arm_draw_zone(a, b, c, current);
            submit_triangle(a, b, current);
            submit_triangle(a, current, c);
            if (armed) s_drawZoneOverride = false;
        }
        break;
    }
}

static int signed_field(u32 value, unsigned bits) {
    int sign = 1 << (bits - 1);
    return (int)((value & (2 * sign - 1)) ^ sign) - sign;
}

static void unpack_vector(u32 packed, s16 xyz[3]) {
    for (unsigned i = 0; i < 3; ++i) xyz[i] = signed_field(packed >> (10 * i), 10);
}

static void set_light_vector(u32 packed, const MtxFx44 *matrix) {
    unsigned light = packed >> 30;
    s16 xyz[3];
    unpack_vector(packed, xyz);
    int z = 0;
    for (unsigned i = 0; i < 3; ++i) {
        z = matrix_dot(matrix, xyz, i) >> FX32_SHIFT;
        s_lights[light].direction[i] = signed_field(-z, 11);
    }
    int denominator = 512 - signed_field(z, 11);
    s_lights[light].specularReciprocal = denominator ? (1 << 18) / denominator : 0;
}

static u16 lit_color(const s16 xyz[3], const MtxFx44 *matrix) {
    if (!s_lightMask) return s_emission;
    int normal[3];
    for (unsigned i = 0; i < 3; ++i) normal[i] = signed_field(matrix_dot(matrix, xyz, i) >> FX32_SHIFT, 11);
    u32 channels[3] = { (s_emission & 31u) << 14, ((s_emission >> 5) & 31u) << 14, (s_emission >> 10) << 14 };
    for (unsigned mask = s_lightMask; mask; mask &= mask - 1) {
        unsigned i = __builtin_ctz(mask);
        const s16 *dir = s_lights[i].direction;
        int dot = ((normal[0] * dir[0]) >> 9) + ((normal[1] * dir[1]) >> 9) + ((normal[2] * dir[2]) >> 9);
        int diffuse = 0, shine = 0;
        if (dot > 0) {
            diffuse = signed_field(dot, 11);
            int half = signed_field(dot + normal[2], 11);
            int squared = ((half * half) >> 10) & 1023;
            int specular = ((squared * s_lights[i].specularReciprocal) >> 8) - 512;
            if (specular > 0) shine = signed_field(specular, 14);
            if (shine < 0) shine = 0;
            if (shine > 511) shine = 511;
        }
        if (s_useShininess) shine = 2 * s_shininess[shine >> 2];
        for (unsigned c = 0; c < 3; ++c) {
            unsigned shift = 5 * c;
            int light = (s_lights[i].color >> shift) & 31;
            int direct = ((s_diffuse >> shift) & 31) * light * diffuse;
            int ambient = (s_ambient >> shift) & 31;
            int specular = (s_specular >> shift) & 31;
            /* GX stores the diffuse product in 20 bits before accumulating. */
            channels[c] += ((u32)direct & 0xfffff) + light * (512 * ambient + specular * shine);
        }
    }
    u16 color = 0;
    for (unsigned c = 0; c < 3; ++c) {
        unsigned value = channels[c] >> 14;
        color |= (value > 31 ? 31 : value) << (5 * c);
    }
    return color;
}

#ifdef PBW2_GPU_GEOMETRY
/* Always-on refusal diagnostics (grok/battle-fallback-fix). The old
 * "software geometry fallback" line fires once per boot and names no
 * reason, and the PICA upload/eviction window line only prints on GPU
 * frames, so a session that fell to software for good went silent.
 * Each reason's first refusal is logged with the frame's state; while
 * refusals continue, a summary of the counts is logged at most every
 * four seconds (and once more when GPU frames resume). */
static void log_refusal_summary(bool resumed);
static unsigned s_refuseCounts[PBW2_GPU_REFUSE_COUNT], s_refuseWindowTotal, s_refuseSeen;
static u64 s_refuseWindowStart;
#define REFUSE_TICKS_PER_SECOND 268111856ull /* ARM11 system tick, as report_geometry_rate */
extern u64 svcGetSystemTick(void);

static const char *refuse_name(int reason) {
    static const char *const names[PBW2_GPU_REFUSE_COUNT] = {
        "unknown", "upload-size", "upload-slots", "upload-budget", "upload-linear",
        "no-batches", "wide-alloc", "pending-fence", "frame-begin", "pica-disabled",
        "arena", "decal-fractional", "alphatest-fractional", "vram-changed", "stereo-pair", "fog-wbuffer",
    };
    if (reason < 0 || reason >= PBW2_GPU_REFUSE_COUNT) reason = 0;
    return names[reason];
}

static void note_refusal(int reason) {
    if (reason < 0 || reason >= PBW2_GPU_REFUSE_COUNT) reason = PBW2_GPU_REFUSE_NONE;
    ++s_refuseCounts[reason];
    ++s_refuseWindowTotal;
    u64 now = svcGetSystemTick();
    if (!s_refuseWindowStart) s_refuseWindowStart = now;
    if (!(s_refuseSeen & (1u << reason))) {
        s_refuseSeen |= 1u << reason;
        unsigned cacheKiB, linearKiB, uploadFails, linearEvictions;
        PbW2_PicaMemoryStats(&cacheKiB, &linearKiB, &uploadFails, &linearEvictions);
        Log_Line("GPU", "gpu frame refused: %s (first time; capture=%d alphaTest=%d width=%u tris=%u materials=%u; "
                        "texture cache %u KiB, linear free %u KiB, upload fails %u, linear-retry evictions %u); "
                        "this frame draws in software, the next frame retries the GPU",
                 refuse_name(reason), s_frameCapture ? 1 : 0, s_alphaTest ? 1 : 0, s_width, s_gpuCount,
                 s_gpuMaterialCount, cacheKiB, linearKiB, uploadFails, linearEvictions);
    }
    if (now - s_refuseWindowStart >= REFUSE_TICKS_PER_SECOND * 4) log_refusal_summary(false);
}

static void log_refusal_summary(bool resumed) {
    if (!s_refuseWindowTotal) return;
    char counts[256];
    size_t used = 0;
    counts[0] = 0;
    for (int i = 0; i < PBW2_GPU_REFUSE_COUNT && used < sizeof counts; ++i) {
        if (!s_refuseCounts[i]) continue;
        int n = snprintf(counts + used, sizeof counts - used, "%s%s=%u", used ? " " : "", refuse_name(i),
                         s_refuseCounts[i]);
        if (n < 0) break;
        used += (size_t)n;
    }
    unsigned cacheKiB, linearKiB, uploadFails, linearEvictions;
    PbW2_PicaMemoryStats(&cacheKiB, &linearKiB, &uploadFails, &linearEvictions);
    Log_Line("GPU", "gpu frame refusals: %u in %u ms (%s); texture cache %u KiB, linear free %u KiB, "
                    "upload fails %u, linear-retry evictions %u%s",
             s_refuseWindowTotal,
             (unsigned)((svcGetSystemTick() - s_refuseWindowStart) * 1000ull / REFUSE_TICKS_PER_SECOND), counts,
             cacheKiB, linearKiB, uploadFails, linearEvictions, resumed ? "; GPU frames resumed" : "");
    memset(s_refuseCounts, 0, sizeof s_refuseCounts);
    s_refuseWindowTotal = 0;
    s_refuseWindowStart = 0;
}
#endif

static void publish_swap(u32 flags, bool afterVBlank) {
#ifndef PBW2_GPU_GEOMETRY
    (void)flags;
    (void)afterVBlank;
#endif
    /* Exit park point (round 2): every frame publish funnels through
     * here on the game thread, before any resolve/finish below can
     * enter a GPU fence — one atomic load while no shutdown is in
     * progress. See host.h. */
    Pbw2_HostParkPoint();
    start_frame();
#ifdef PBW2_GPU_GEOMETRY
    /* Async readback (Build 24): resolve the previous GPU frame first —
     * before anything in this publish can upload or evict a texture it
     * samples — and publish its image now. The 3D layer runs one
     * publish behind (SoulSilver's gpu3d_async trade). In sync mode
     * nothing is ever pending and this is a no-op. The display state
     * set here describes the frame actually going on screen, which is
     * what the compositor's published-frame accessors promise. */
    if (PbW2_PicaResolvePending()) {
        lock_display();
        s_haveNative = s_pendingAsyncNative;
        if (s_haveNative) s_nativeDisplayed = s_pendingAsyncNativeDraw;
        s_displayWidth = s_pendingAsyncWidth;
        s_publishedCapture = false; /* Capture frames force the sync path, so a pending frame is never one. */
        s_hasAlpha[0] = true;
        memcpy(s_displayAlpha[0], s_drawAlpha[0], s_pendingAsyncWidth * HEIGHT);
        memcpy(s_display, PbW2_PicaResolvedCentre(), s_pendingAsyncWidth * HEIGHT * sizeof(*s_display));
        s_displayHasDepth = false; /* GPU frames never publish depth. */
        s_displayScene = s_pendingAsyncScene;
        __atomic_store_n(&s_publishedGc, false, __ATOMIC_RELAXED);
        s_publishGeneration++;
        if (PbW2_PicaResolvedPair()) {
            /* The pair publishes atomically with its left eye: same
             * lock, same generation. CompositeStereo's pairing check
             * (s_xformGeneration == s_publishGeneration) can only
             * ever see the two eyes of one frame together — a pair
             * that failed to resolve published neither eye. */
            s_hasAlpha[1] = true;
            memcpy(s_displayAlpha[1], s_drawAlpha[1], s_pendingAsyncWidth * HEIGHT);
            memcpy(s_displayRight, PbW2_PicaResolvedCentreRight(),
                   s_pendingAsyncWidth * HEIGHT * sizeof(*s_displayRight));
            s_xformWidth = s_pendingAsyncWidth;
            s_xformGeneration = s_publishGeneration;
            s_xformValid = true;
        }
        unlock_display();
    } else if (PbW2_PicaAsyncPending()) {
        /* Failed fence. Keep the pending image and its original scene,
         * width and eye metadata together for the next publish. */
        PbW2_Fps60EndFrame(false, true);
        s_fps60Frame = false;
        s_previousGpuFrame = false;
        s_frameStarted = s_inPrimitive = 0;
        return;
    }
    if (s_gpuFrame && !render_with_pica(flags, afterVBlank)) {
        if (s_gpuCount) {
            report_gpu_fallback(GPU_FALLBACK_BATCH, "batch requires software rendering");
            note_refusal(s_refuseReason);
        }
        s_wBuffer = (flags & (GX_BUFFERMODE_W << 1)) != 0;
        replay_on_cpu();
    }
    if (s_gpuFrame && s_refuseWindowTotal) log_refusal_summary(true);
    if (!s_gpuFrame) {
#endif
        apply_edge_colors();
        apply_fog();
        if (s_frameStereoActive) {
            /* The right eye's frame takes the same post passes. */
            s_drawing = &s_frameBuffers[1];
            apply_edge_colors();
            apply_fog();
            s_drawing = &s_frameBuffers[0];
        }
#ifdef PBW2_GPU_GEOMETRY
    }
    if (!s_gpuFrame && scene_trace_frame(s_sceneSwaps))
        Log_Line("GPU", "scene frame %u: software, width=%u", s_sceneSwaps + 1, s_width);
    if (scene_trace_frame(s_sceneSwaps)) log_shown_variety(s_sceneSwaps + 1);
    if (s_sceneSwaps < 1000) ++s_sceneSwaps;
    report_geometry_rate(s_gpuFrame, s_reusedFrame);
    if (!s_gpuFrame) s_previousGpuFrame = false;
    /* 60 fps field: this frame's runs become the previous frame's. */
    PbW2_Fps60EndFrame(s_gpuFrame, s_reusedFrame);
    s_fps60Frame = false;
    if (s_reusedFrame) {
        s_frameStarted = s_inPrimitive = 0;
        return;
    }
    /* A GPU frame queued for async readback is not in s_drawing yet:
     * record the display state it will publish with when it resolves
     * at the next publish, and skip the copy below — the image on
     * screen remains the resolved frame published above (or earlier). */
    bool queuedAsync = PbW2_PicaAsyncPending();
    if (queuedAsync) {
        s_pendingAsyncWidth = s_width;
        s_pendingAsyncNative = s_nativeFrame;
        s_pendingAsyncNativeDraw = s_nativeDraw;
        s_pendingAsyncScene = s_frameScene;
    }
#endif
#ifdef PBW2_GPU_GEOMETRY
    if (!queuedAsync) {
#endif
    bool composedOnGpu = false;
    lock_display();
#ifdef PBW2_GPU_GEOMETRY
    s_hasAlpha[0] = s_gpuFrame;
    s_hasAlpha[1] = s_gpuFrame && s_frameStereoActive;
    if (s_hasAlpha[0]) memcpy(s_displayAlpha[0], s_drawAlpha[0], s_width * HEIGHT);
    if (s_hasAlpha[1]) memcpy(s_displayAlpha[1], s_drawAlpha[1], s_width * HEIGHT);
    s_haveNative = s_gpuFrame && s_nativeFrame;
    if (s_haveNative) s_nativeDisplayed = s_nativeDraw;
#endif
    s_displayWidth = s_width;
    s_publishedCapture = s_frameCapture;
#ifdef PBW2_GPU_GEOMETRY
    /* A GPU-composed frame read nothing back: s_display keeps the last
     * read-back image (the CPU compositor's fallback for a present
     * that cannot show the composed picture) and no native frame is
     * published. */
    composedOnGpu = s_gpuFrame && PbW2_PicaTakeGcFinish();
    __atomic_store_n(&s_publishedGc, composedOnGpu, __ATOMIC_RELAXED);
    if (composedOnGpu) s_haveNative = false;
    else
#endif
    memcpy(s_display, s_drawing->color, s_width * HEIGHT * sizeof(*s_display));
    /* Stereo depth publish: only CPU Z-buffer frames carry a depth
     * buffer the compositor can grade the per-eye shift with. */
    s_displayHasDepth = s_publishDepth && !s_wBuffer;
#ifdef PBW2_GPU_GEOMETRY
    if (s_gpuFrame) s_displayHasDepth = false;
#endif
    if (s_displayHasDepth) {
        float ref = software_clear_depth();
        s_displayDepthRef = (ref > 0.0f && ref < 1.5f) ? ref : 1.0f;
        memcpy(s_displayDepth, s_drawing->depth, s_width * HEIGHT * sizeof(*s_displayDepth));
    }
    s_displayScene = s_frameScene;
    s_publishGeneration++;
    /* Stereo parallax: publish the right-eye frame rendered with
     * this frame's triangles, paired with the generation just
     * minted. A frame whose stereo state was inactive leaves any
     * older pairing stale by generation, exactly like the replay
     * frame's. */
    /* A stereo pair composed on the GPU read nothing back (as above):
     * s_displayRight keeps its last image, now stale by generation. */
    if (s_frameStereoActive && !composedOnGpu) {
        memcpy(s_displayRight, s_frameBuffers[1].color, s_width * HEIGHT * sizeof(*s_displayRight));
        s_xformWidth = s_width;
        s_xformGeneration = s_publishGeneration;
        s_xformValid = true;
    }
    unlock_display();
#ifdef PBW2_GPU_GEOMETRY
    }
#endif
    s_frameStarted = s_inPrimitive = 0;
    /* GX record/replay: report the publish. Only a synchronous,
     * CPU-rendered, non-capture publish can be replayed (see
     * g3_replay.c); a deferred publish also taints the frame now
     * being recorded. The reused-frame early return above never
     * reaches this, so a reused frame keeps the previous publish's
     * right-eye pairing, exactly like its colour image. */
    {
        bool replayEligible = !afterVBlank && !s_publishedCapture;
#ifdef PBW2_GPU_GEOMETRY
        replayEligible = replayEligible && !s_gpuFrame && !s_reusedFrame;
#endif
        /* A frame the parallax transform already rendered per-eye
         * never needs the replay (the transform is the same
         * geometry with true per-vertex depth, and it covers GPU
         * frames the replay cannot touch); suppressing it here is
         * what makes CompositeStereo's transform > replay
         * precedence hold at the source. */
        replayEligible = replayEligible && !s_frameStereoActive;
        PbW2_G3ReplayNotePublish(replayEligible, afterVBlank);
    }
}

/* What the frame actually on screen is, as published by the last
 * swap. Compose decides side extension from this, never from live
 * registers: the routing bit and capture state are sampled at three
 * different times today, so transition frames could extend a narrow
 * frame or squeeze a wide one for a frame or two. */
bool PbW2_G3PublishedWide(void) {
    return s_displayWidth == WIDE_WIDTH;
}

bool PbW2_G3PublishedNative(void) {
    return !s_publishedCapture;
}

bool PbW2_G3PublishedGc(void) {
    return __atomic_load_n(&s_publishedGc, __ATOMIC_RELAXED);
}

void PbW2_G3RasterDeferSwap(bool enabled) {
    /* g3_thread: opening the window is recorded, and closing it runs
     * the queue first (g3_intercept.c). */
    if (PbW2_G3DeferSwapWindow(enabled)) return;
    PbW2_G3DeferDrain(); /* queued commands first (g3_thread) */
#ifdef PBW2_GPU_GEOMETRY
    s_deferSwap = enabled;
    if (!enabled && s_pendingSwap) {
        bool direct = s_pendingSwapDirect;
        s_pendingSwap = s_pendingSwapDirect = false;
        publish_swap(s_pendingSwapFlags, !direct);
    }
#else
    (void)enabled;
#endif
}

/* SWAP_BUFFERS as the g3_thread runner reaches it (DEFER_SWAP): the
 * 0x50 case below, with the capture bit the game thread saw, except
 * that it never publishes. A swap the direct path would have held is
 * held as usual; any other is held for the game thread too, marked to
 * publish at its next drain as at a SWAP_BUFFERS (PbW2_G3RasterPublish-
 * QueuedSwap). The game thread records a swap only with none pending,
 * so there is nothing to publish first. */
void PbW2_G3RasterQueuedSwap(u32 flags, bool capture) {
#ifdef PBW2_GPU_GEOMETRY
    s_pendingSwapDirect = !(s_deferSwap && s_gpuFrame && s_frameStarted && s_gpuCount && !capture);
#else
    (void)capture;
    s_pendingSwapDirect = true;
#endif
    s_pendingSwap = true;
    s_pendingSwapFlags = flags;
    s_inPrimitive = 0;
}

void PbW2_G3RasterPublishQueuedSwap(void) {
    if (!s_pendingSwap || !s_pendingSwapDirect) return;
    s_pendingSwap = s_pendingSwapDirect = false;
    publish_swap(s_pendingSwapFlags, false);
}

void PbW2_G3RasterCommand(u32 op, const u32 *p, const MtxFx44 *clip,
                         const MtxFx44 *texture, const MtxFx44 *vector) {
    switch (op) {
    case 0x20: s_vertexColor = p[0] & 0x7fff; return;
    case G3OP_NORMAL: {
        u64 litStart = PbW2_GxSampleStart(&s_litSample);
        s16 normal[3];
        unpack_vector(p[0], normal);
        if ((s_texture >> 30) == GX_TEXGEN_NORMAL) {
            for (unsigned i = 0; i < 2; ++i) {
                s_texcoord[i] = (s16)(s_rawTexcoord[i] + (matrix_dot(texture, normal, i) >> 21));
            }
        }
        if (s_lightMask) ++PbW2_G3Prof.litNormals;
        if (s_lightMask && PbW2_G3Fast) {
            u32 key = p[0] & 0x3fffffffu;
            if (!s_litMemo.valid || s_litMemo.m[0][0] != vector->m[0][0] || s_litMemo.m[0][1] != vector->m[0][1] ||
                s_litMemo.m[0][2] != vector->m[0][2] || s_litMemo.m[1][0] != vector->m[1][0] ||
                s_litMemo.m[1][1] != vector->m[1][1] || s_litMemo.m[1][2] != vector->m[1][2] ||
                s_litMemo.m[2][0] != vector->m[2][0] || s_litMemo.m[2][1] != vector->m[2][1] ||
                s_litMemo.m[2][2] != vector->m[2][2]) {
                for (unsigned r = 0; r < 3; ++r)
                    for (unsigned c = 0; c < 3; ++c) s_litMemo.m[r][c] = vector->m[r][c];
                s_litMemo.valid = true;
                if (++s_litMemo.gen == 0) {
                    memset(s_litMemo.e, 0, sizeof s_litMemo.e);
                    s_litMemo.gen = 1;
                }
            }
            unsigned slot = (key * 0x9e3779b1u) >> 24;
            if (s_litMemo.e[slot].gen == s_litMemo.gen && s_litMemo.e[slot].normal == key &&
                s_litMemo.e[slot].lightMask == s_lightMask) {
                s_vertexColor = s_litMemo.e[slot].color;
                ++PbW2_G3Prof.fastLitHits;
#ifdef PBW2_G3_SELFCHECK
                ++PbW2_G3SelfCheckRuns;
                if (lit_color(normal, vector) != s_vertexColor) ++PbW2_G3SelfCheckFails;
#endif
            } else {
                s_vertexColor = lit_color(normal, vector);
                s_litMemo.e[slot].gen = s_litMemo.gen;
                s_litMemo.e[slot].normal = key;
                s_litMemo.e[slot].lightMask = (u8)s_lightMask;
                s_litMemo.e[slot].color = s_vertexColor;
            }
        } else {
            s_vertexColor = lit_color(normal, vector);
        }
        PbW2_GxSampleEnd(litStart, &PbW2_G3Prof.estLitTicks);
        return;
    }
    case G3OP_TEXCOORD: {
        s_rawTexcoord[0] = (s16)p[0];
        s_rawTexcoord[1] = (s16)(p[0] >> 16);
        if ((s_texture >> 30) == GX_TEXGEN_TEXCOORD) {
            /* GX reads the texture matrix with the command, before any vertex. */
            const s16 vector[3] = { s_rawTexcoord[0], s_rawTexcoord[1], 1 };
            for (unsigned i = 0; i < 2; ++i) {
                s_texcoord[i] = (s16)((matrix_dot(texture, vector, i) + texture->m[3][i]) >> 12);
            }
        } else {
            memcpy(s_texcoord, s_rawTexcoord, sizeof s_texcoord);
        }
        return;
    }
    case 0x23:
        s_xyz[0] = (s16)p[0]; s_xyz[1] = (s16)(p[0] >> 16); s_xyz[2] = (s16)p[1];
        break;
    case 0x24:
        unpack_vector(p[0], s_xyz);
        for (unsigned i = 0; i < 3; ++i) s_xyz[i] *= 64;
        break;
    case 0x25: s_xyz[0] = (s16)p[0]; s_xyz[1] = (s16)(p[0] >> 16); break;
    case 0x26: s_xyz[0] = (s16)p[0]; s_xyz[2] = (s16)(p[0] >> 16); break;
    case 0x27: s_xyz[1] = (s16)p[0]; s_xyz[2] = (s16)(p[0] >> 16); break;
    case 0x28:
        for (unsigned i = 0; i < 3; ++i) s_xyz[i] = (s16)(s_xyz[i] + signed_field(p[0] >> (10 * i), 10));
        break;
    case G3OP_POLYGON_ATTR: s_polygon = p[0]; return;
    case G3OP_TEXIMAGE_PARAM: s_texture = p[0]; return;
    case 0x2b: s_palette = p[0]; return;
    case G3OP_DIF_AMB:
        s_litMemo.valid = false;
        s_diffuse = p[0] & 0x7fff;
        s_ambient = (p[0] >> 16) & 0x7fff;
        if (p[0] & 0x8000) s_vertexColor = s_diffuse;
        return;
    case G3OP_SPE_EMI:
        s_litMemo.valid = false;
        s_specular = p[0] & 0x7fff;
        s_emission = (p[0] >> 16) & 0x7fff;
        s_useShininess = (p[0] & 0x8000) != 0;
        return;
    case G3OP_LIGHT_VECTOR: s_litMemo.valid = false; set_light_vector(p[0], vector); return;
    case G3OP_LIGHT_COLOR: s_litMemo.valid = false; s_lights[p[0] >> 30].color = p[0] & 0x7fff; return;
    case 0x34: /* SHININESS delivers four table entries per FIFO word. */
        s_litMemo.valid = false;
        for (unsigned i = 0; i < sizeof s_shininess; ++i) s_shininess[i] = p[i / 4] >> (8 * (i & 3));
        return;
    case G3OP_BEGIN:
#ifdef PBW2_GPU_GEOMETRY
        if (s_pendingSwap) PbW2_G3RasterDeferSwap(false);
#endif
        start_frame();
        s_widePrimitive = s_width == WIDE_WIDTH && s_viewport == GX_PACK_VIEWPORT_PARAM(0, 0, WIDTH - 1, HEIGHT - 1);
        s_primitive = p[0] & 3;
        s_lightMask = s_polygon & 15;
        s_count = 0;
        s_inPrimitive = 1;
        return;
    case G3OP_END: s_inPrimitive = 0; return;
    case 0x50:
#ifdef PBW2_GPU_GEOMETRY
        if (s_pendingSwap) PbW2_G3RasterDeferSwap(false);
        if (s_deferSwap && s_gpuFrame && s_frameStarted && s_gpuCount &&
            !(reg_GX_DISPCAPCNT & REG_GX_DISPCAPCNT_E_MASK)) {
            s_pendingSwap = true;
            s_pendingSwapFlags = p[0];
            s_inPrimitive = 0;
            return;
        }
#endif
        publish_swap(p[0], false);
        return;
    case 0x60: s_viewport = p[0]; return;
    default: return;
    }
    emit_vertex(clip, texture);
}

/* The reprojection sampling offset for one source pixel, in source
 * columns: out[x] samples src[x + off], so a feature appears at
 * x - off. Sign convention, from the module's documented model (the
 * 3D world behind the screen plane, 2D layers at screen depth):
 * disparity — a feature's right-eye position minus its left-eye
 * position — is positive behind the screen. The right eye
 * (eyeShiftPx > 0) therefore needs off <= 0 at the far plane: far
 * pixels take off = -eyeShiftPx, for a far disparity of
 * +2*eyeShiftPx — the same sign and magnitude as the record/replay
 * path's right-eye clip translation (+2*eyeShiftPx, g3_replay.c).
 * Near pixels cross in front with the opposite sign, and the offset
 * vanishes at the convergence depth 0.35. Builds 18-22 shipped this
 * offset with the opposite sign, which put the far plane in front of
 * the screen and near geometry behind it. */
static int stereo_sample_offset(int eyeShiftPx, bool hasDepth, float depthNorm) {
    if (!hasDepth) return -eyeShiftPx;
    return -(int)lroundf(eyeShiftPx * (depthNorm - 0.35f) * (1.0f / 0.65f));
}

/* The composite body, with the display lock held by the caller.
 * src/srcWidth/srcHasDepth select the published image to sample:
 * s_display for the live frame, s_displayRight for the replayed
 * right-eye geometry frame. The native-frame handoff only ever
 * applies to the live frame (GPU frames are never replayed). */
static bool composite_body(u16 *rgb565, const u8 *window, u8 *planes, u16 *rawColors, u16 *sides, u16 backdrop,
                           const u16 **native, u32 *ink, int eyeShiftPx,
                           const u16 *src, unsigned srcWidth, bool srcHasDepth) {
    if (native) *native = NULL;
#ifdef PBW2_GPU_GEOMETRY
    if (native && src == s_display && s_haveNative && s_nativeReader == NATIVE_BUFFERS) {
        s_nativeReader = s_nativeDisplayed;
        *native = s_nativeFrames[s_nativeReader];
    }
#endif
    const u8 *alpha = NULL;
#ifdef PBW2_GPU_GEOMETRY
    unsigned eye = src == s_displayRight;
    if (s_hasAlpha[eye]) alpha = s_displayAlpha[eye];
#endif
    const int rowBase = (int)(srcWidth - WIDTH) / 2;
    for (unsigned y = 0; y < HEIGHT; ++y) {
        const u16 *row = src + y * srcWidth + (srcWidth - WIDTH) / 2;
        if (sides && srcWidth == WIDE_WIDTH) {
            for (int x = 0; x < 64; ++x) {
                int cx = x < 32 ? x - 32 : WIDTH + x - 32;
                int sample = cx;
                u16 p = row[cx];
                if (eyeShiftPx) {
                    /* The margins are world content too: in an eye
                     * pass they take the centre's per-eye offset
                     * (same rule; graded by the margin pixel's own
                     * depth), so the wide image present assembles
                     * from sides + centre is one continuous sampling
                     * of the source, not a shifted centre glued to
                     * unshifted edges. Flat passes (eyeShiftPx == 0)
                     * and the replay branch (shift 0: the margins are
                     * the replayed frame's own) are untouched. */
                    int off;
                    if (srcHasDepth) {
                        float dn = s_displayDepth[y * srcWidth + rowBase + cx] / s_displayDepthRef;
                        if (dn < 0.0f) dn = 0.0f;
                        else if (dn > 1.0f) dn = 1.0f;
                        off = stereo_sample_offset(eyeShiftPx, true, dn);
                    } else {
                        off = stereo_sample_offset(eyeShiftPx, false, 0.0f);
                    }
                    int sx = cx + off;
                    u16 shifted = (sx >= -rowBase && sx < (int)srcWidth - rowBase) ? row[sx] : 0;
                    if (shifted & 0x8000) { p = shifted; sample = sx; }
                }
                unsigned edge = x < 32 ? 0 : WIDTH - 1;
                bool visible = !window || (window[y * WIDTH + edge] & GX_WND_PLANEMASK_BG0);
                u16 sideColor = visible && (p & 0x8000) ? ((p & 31) << 11) | ((p & 0x3e0) << 1) | ((p >> 10) & 31) : backdrop;
                sides[y * 64 + x] = alpha && visible && (p & 0x8000) ?
                    PbW2_G3Over(sideColor, backdrop, alpha[y * srcWidth + rowBase + sample]) : sideColor;
            }
        }
        for (unsigned x = 0; x < WIDTH; ++x) {
            unsigned i = y * WIDTH + x;
            int sample = x;
            u16 pixel;
            if (eyeShiftPx) {
                /* Stereo: sample the 3D layer at a per-eye offset
                 * (stereo_sample_offset, above, for the sign
                 * convention). With published depth the offset is
                 * graded (near pixels cross in front of the screen
                 * plane, far pixels recede, convergence at depth
                 * 0.35); without it the whole layer recedes
                 * uniformly. An invalid (transparent) shifted sample
                 * falls back to the unshifted pixel, so silhouettes
                 * never tear open. */
                int off;
                if (srcHasDepth) {
                    float dn = s_displayDepth[y * srcWidth + rowBase + (int)x] / s_displayDepthRef;
                    if (dn < 0.0f) dn = 0.0f;
                    else if (dn > 1.0f) dn = 1.0f;
                    off = stereo_sample_offset(eyeShiftPx, true, dn);
                } else {
                    off = stereo_sample_offset(eyeShiftPx, false, 0.0f);
                }
                int sx = (int)x + off;
                pixel = (sx >= -rowBase && sx < (int)srcWidth - rowBase) ? row[sx] : 0;
                if (!(pixel & 0x8000)) pixel = row[x];
                else sample = sx;
            } else {
                pixel = row[x];
            }
            if ((pixel & 0x8000) && (!window || (window[i] & GX_WND_PLANEMASK_BG0))) {
                u16 color = ((pixel & 31) << 11) | ((pixel & 0x03e0) << 1) | ((pixel >> 10) & 31);
                if (alpha) color = PbW2_G3Over(color, rgb565[i], alpha[y * srcWidth + rowBase + sample]);
                rgb565[i] = color;
                if (ink) ink[i] = 0;
                if (planes) planes[i] = GX_WND_PLANEMASK_BG0;
                if (rawColors) rawColors[i] = color;
            }
        }
    }
    bool wide = sides && srcWidth == WIDE_WIDTH;
    return wide;
}

bool PbW2_G3RasterComposite(u16 *rgb565, const u8 *window, u8 *planes, u16 *rawColors, u16 *sides, u16 backdrop,
                            const u16 **native, u32 *ink, int eyeShiftPx) {
    lock_display();
    bool wide = composite_body(rgb565, window, planes, rawColors, sides, backdrop, native, ink, eyeShiftPx,
                               s_display, s_displayWidth, s_displayHasDepth);
    unlock_display();
    return wide;
}

/* Stereo entry point (ds2d_compose, eye passes only): when the
 * record/replay layer produced a right-eye geometry frame for the
 * currently published generation, the right eye samples it directly
 * (a true second viewpoint, no reprojection) and the left eye is the
 * live frame unshifted — the live frame is the reference eye, and
 * the replay was shifted by the full inter-eye separation. On any
 * mismatch (GPU frame, deferred swap, capture, overflow, slider
 * just raised) this is exactly PbW2_G3RasterComposite with the
 * caller's shift: the depth-graded reprojection path. */
bool PbW2_G3RasterCompositeStereo(u16 *rgb565, const u8 *window, u8 *planes, u16 *rawColors, u16 *sides,
                                  u16 backdrop, const u16 **native, u32 *ink, int eyeShiftPx) {
    lock_display();
    bool wide;
    /* Precedence: parallax transform > record/replay > reprojection.
     * The transform pair is two true renders (the live frame carries
     * the left eye's shifts, s_displayRight the right eye's), so
     * both eyes sample their own render unshifted — the same
     * consumption shape as the replay branch below. */
    bool transform = eyeShiftPx && s_xformValid && s_xformGeneration == s_publishGeneration &&
                     s_xformWidth == s_displayWidth;
    bool replay = !transform && eyeShiftPx && s_rightValid && s_rightGeneration == s_publishGeneration &&
                  s_rightWidth == s_displayWidth;
    bool hasDepth = s_displayHasDepth;
    if (transform) {
        if (eyeShiftPx > 0)
            wide = composite_body(rgb565, window, planes, rawColors, sides, backdrop, native, ink, 0,
                                  s_displayRight, s_xformWidth, false);
        else
            wide = composite_body(rgb565, window, planes, rawColors, sides, backdrop, native, ink, 0,
                                  s_display, s_displayWidth, false);
    } else if (replay) {
        if (eyeShiftPx > 0)
            wide = composite_body(rgb565, window, planes, rawColors, sides, backdrop, native, ink, 0,
                                  s_displayRight, s_rightWidth, false);
        else
            wide = composite_body(rgb565, window, planes, rawColors, sides, backdrop, native, ink, 0,
                                  s_display, s_displayWidth, false);
    } else {
        wide = composite_body(rgb565, window, planes, rawColors, sides, backdrop, native, ink, eyeShiftPx,
                              s_display, s_displayWidth, s_displayHasDepth);
    }
    unlock_display();
    if (eyeShiftPx) {
        /* One unambiguous line per change of the stereo path or its
         * magnitude — engagement, slider moves, renderer/depth
         * transitions — naming the path actually compositing the
         * eyes and the disparity in use. With the GPU renderer
         * frames are replay-ineligible and publish no depth. */
        int mode = transform ? 3 : (replay ? 2 : (hasDepth ? 1 : 0));
        int mag = eyeShiftPx < 0 ? -eyeShiftPx : eyeShiftPx;
        if (mode != s_stereoLogMode || mag != s_stereoLogMag) {
            s_stereoLogMode = mode;
            s_stereoLogMag = mag;
            if (mode == 3)
                Log_Line("GX", "stereo path: transform (per-vertex parallax), eye shift +/-%d px", mag);
            else if (mode == 2)
                Log_Line("GX", "stereo path: record/replay (true right-eye geometry), projection shift %d px", 2 * mag);
            else if (mode == 1)
                Log_Line("GX", "stereo path: reprojection (depth-graded), eye shift +/-%d px", mag);
            else
                Log_Line("GX", "stereo path: reprojection (uniform — no depth published), eye shift +/-%d px", mag);
        }
    }
    return wide;
}

const u8 *PbW2_G3NativeAlpha(void) {
#ifdef PBW2_GPU_GEOMETRY
    if (s_nativeReader < NATIVE_BUFFERS) return s_nativeAlpha[s_nativeReader];
#endif
    return NULL;
}

const u16 *PbW2_G3NativeFine(void) {
#ifdef PBW2_GPU_GEOMETRY
    if (s_nativeReader < NATIVE_BUFFERS) return s_nativeFine[s_nativeReader];
#endif
    return NULL;
}

void PbW2_G3ReleaseNative(void) {
#ifdef PBW2_GPU_GEOMETRY
    lock_display();
    s_nativeReader = NATIVE_BUFFERS;
    unlock_display();
#endif
}

void PbW2_G3RasterCapture(u16 *rgb555) {
    lock_display();
    for (unsigned y = 0; y < HEIGHT; ++y)
        memcpy(rgb555 + y * WIDTH, s_display + y * s_displayWidth + (s_displayWidth - WIDTH) / 2, WIDTH * sizeof(*rgb555));
    unlock_display();
}

u32 PbW2_G3RasterGpuSourceBanks(void) {
#ifdef PBW2_GPU_GEOMETRY
    return s_gpuSourceBanks;
#else
    return 0;
#endif
}

void PbW2_G3RasterBeforeLcdcWrite(u32 address, u32 bytes) {
#ifdef PBW2_GPU_GEOMETRY
    u32 banks = PbW2_VramLcdcBankMask(address, bytes);
    /* g3_vram_skip: a write to memory no queued record can read (2D
     * graphics, or banks the 3D does not map) needs no drain, and the
     * check below could not fire for it either: the GPU frame's source
     * banks are among the banks the queue may read. */
    if (PbW2_G3DeferVramWrite(banks)) return;
#endif
    PbW2_G3DeferDrain(); /* queued commands first (g3_thread) */
#ifdef PBW2_GPU_GEOMETRY
    /* The CPU backend samples at submission. Resolve queued geometry while
     * its original texture bytes are still present. */
    if (!s_pendingSwap && s_frameStarted && s_gpuFrame && s_gpuCount && (s_gpuSourceBanks & banks)) {
        replay_on_cpu();
    }
#else
    (void)address;
    (void)bytes;
#endif
}
