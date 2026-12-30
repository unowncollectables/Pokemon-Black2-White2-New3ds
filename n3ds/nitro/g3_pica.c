/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "g3_pica.h"

#include "fps60.h"
#include "gc_atlas.h"
#include "gc_bottom_alpha.h"

#include "host.h"
#include "log.h"
#include "workers.h"

#include <3ds.h>
#include <citro3d.h>
#include <stdlib.h>
#include <string.h>
/* [HANG] breadcrumb for game-thread waits (hang_watch.c). */
extern void HangWatch_GameWait(const char *site);

enum { WIDTH = 256, HEIGHT = 192, LCD_WIDTH = 400, LCD_HEIGHT = 240, VERTICES = 24576, BATCHES = 1024 };
/* A stereo GPU-composed eye: the wide field's DS-resolution render. */
enum { GC_STEREO_SRC_W = 320 };
/* A stereo eye's 3D layer is drawn as 40x40-pixel tiles (32x32 DS
 * pixels each), so the texture coordinate is interpolated over short
 * spans and keeps its 0.1-texel lead; the flat native layer is one
 * quad sampled 1:1. */
enum { GC_3D_TILE = 40, GC_3D_QUADS_MAX = (LCD_WIDTH / GC_3D_TILE) * (LCD_HEIGHT / GC_3D_TILE) };
/* 16 MiB (raised from 8, readback-perf lane): heavy field zones
 * sustain ~280 uploads per 120-frame window, part streaming and
 * part LRU thrash against the old budget. Textures allocate from
 * the linear heap; the init log below prints the free headroom and
 * the window line's failure counter must stay zero -- a TexInit
 * failure is counted there, so the diagnostics can measure
 * whether the heap sustains this budget. */
enum { TEXTURE_CACHE_BYTES = 16 * 1024 * 1024 };
/* Linear memory the texture cache leaves free for everyone else (see
 * PbW2_PicaUpload). Same margin as the gpu_present budget gate. */
enum { LINEAR_HEADROOM = 1024 * 1024 };

extern const u8 _binary_g3_pass_shbin_start[], _binary_g3_pass_shbin_end[];

typedef struct {
    unsigned first, count;
    int texture;
    PicaAlphaTest test;
    unsigned translucentId;
    bool decal, writeDepth, fog;
} Batch;

/* DS 3D fog on the PICA fog unit (setting gpu_fog, SoulSilver's
 * fog3d=1): the raster samples the DS density table into the 128-entry
 * fog LUT, indexed by the stored depth (the DS 24-bit Z over 2^24), and
 * marks each triangle with its polygon's fog bit. Each batch turns the
 * unit on or off; the fog colour blends into the fragment before the
 * framebuffer blend. s_fogFrame is this frame's state, set before its
 * finish; emit_eye always leaves the unit off for later passes. */
static bool s_fogFrame, s_triangleFog;
static C3D_FogLut s_fogLut;
static float s_fogFactor[129];
static uint32_t s_fogColor;

static DVLB_s *s_shader;
static shaderProgram_s s_program;

/* The real frame keeps its original batch boundaries. Only the halfway
 * draw splits batches at matrix changes. Bound extra uniforms/draws. */
extern const u8 _binary_g3_mid_shbin_start[], _binary_g3_mid_shbin_end[];
static DVLB_s *s_midShader;
static shaderProgram_s s_midProgram;
static int s_midUniform = -1;
static bool s_midWanted, s_midPlanned, s_emittingMid;
enum { MID_SPANS = 96 };
typedef struct {
    unsigned triangle, vertex;
    float rows[16];
} MidSpan;
static MidSpan s_spans[MID_SPANS];
static unsigned s_spanCount, s_spanCursor;

static C3D_RenderTarget *s_target;
static unsigned s_renderWidth = WIDTH;
static u16 *s_native;
static u8 *s_centreAlpha, *s_nativeAlpha;
static C3D_RenderTarget *s_wideTarget;
static u32 *s_widePixels;
/* Stereo pair-async: the right eye's own render target and readback
 * buffer, so a stereo pair can be submitted as one command list and
 * fenced once (see PbW2_PicaStagePairLeft). Either may be NULL if its
 * allocation failed at init; the pair path then stays unavailable and
 * stereo keeps the force-sync path. */
static C3D_RenderTarget *s_targetRight;
static u32 *s_pixelsRight;
/* Wide pair-async (perf-round2): the right eye's wide target and
 * readback buffer, the wide counterparts of the pair above (the mono
 * wide target/readback, s_wideTarget/s_widePixels, serves the left
 * eye). Lazily allocated by wide_pair_ready() on the first wide
 * stereo frame; a failure retires the wide pair path for the boot
 * and wide stereo keeps the force-sync path. */
static C3D_RenderTarget *s_wideTargetRight;
static u32 *s_widePixelsRight;
static bool s_widePairUnavailable;

/* The native frame's low colour bits (3 per channel), for the exact
 * 3D-over-2D blend (PbW2_G3OverFine). NULL: not kept. */
static u16 *s_nativeFine;
static bool s_nativeUnit;
void PbW2_PicaSetNativeUnit(bool unit) {
    s_nativeUnit = unit;
}

void PbW2_PicaSetNativeFine(u16 *fine) {
    s_nativeFine = fine;
}

void PbW2_PicaSetFrameWidth(unsigned width, u16 *native, u8 *centreAlpha, u8 *nativeAlpha) {
    s_renderWidth = width;
    s_nativeUnit = false;
    s_native = native;
    s_centreAlpha = centreAlpha;
    s_nativeAlpha = nativeAlpha;
}
static PicaVertex *s_vertices;
static u32 *s_pixels;
static struct {
    C3D_Tex texture;
    PicaTextureKey key;
    uint64_t frame;
    unsigned bytes, alpha;
} s_texture[PICA_TEXTURE_SLOTS];
/* One-word pre-filter for the lookup scan: a slot whose tag
 * differs cannot hold the key, so the 40-byte memcmp only runs
 * on tag matches. The tag mixes every key field (including both
 * content hashes), so collisions are rare and always resolved by
 * the memcmp -- the tag never decides a hit, only a miss. */
static u32 s_textureTag[PICA_TEXTURE_SLOTS];
/* The high byte of the tag selects a likely resident slot. An eviction
 * may leave a stale hint, so both lookup paths check the resident key. */
static u16 s_textureHint[256];
static unsigned s_textureScanHits;
static u32 key_tag(const PicaTextureKey *key) {
    u32 tag = key->param ^ key->palette ^ key->banks;
    for (unsigned i = 0; i < 7; ++i) tag ^= key->revision[i];
    return tag * 2654435761u | 1u;
}

/* Bigger texture cache (setting tex_cache_plus, off by default).
 *
 * Both modes index by content so a miss can check for an earlier
 * write stamp in the same chain. Stock keeps 1024 slots and checks
 * the full key including all stamps. Both allocate the lowest free
 * slot and pin every hit until the next frame.
 *
 * Plus uses 4096 slots, drops revision[0..3] and keeps the
 * content hashes revision[4..6] (texel and palette bytes, see
 * texture_cache_key in g3_raster.c), so a texture whose VRAM was
 * written again with bytes already cached -- an animated tile coming
 * round to a frame it showed before -- is a hit rather than a new
 * upload. Switching modes empties the cache at the next begin. */
enum { TEX_NONE = 0xffff, TEX_BUCKET_SHIFT = 20, TEX_BUCKETS = 1u << (32 - TEX_BUCKET_SHIFT) };
static bool s_texPlus;
static unsigned char s_texPlusWanted; /* Settings write it, PbW2_PicaBegin applies it. */
static unsigned s_texSlots = PICA_TEXTURE_SLOTS_STOCK;
static u16 s_texBucket[TEX_BUCKETS], s_texChain[PICA_TEXTURE_SLOTS];
static u16 s_lruPrev[PICA_TEXTURE_SLOTS], s_lruNext[PICA_TEXTURE_SLOTS];
static u16 s_lruHead = TEX_NONE, s_lruTail = TEX_NONE;
static u32 s_texUsed[PICA_TEXTURE_SLOTS / 32];
static unsigned s_texUsedCount;

/* Miss diagnostics for the [GPU] window line, kept in both modes:
 * each resident texture's content tag (key_tag with the write stamps
 * dropped), and a ring of the content tags evicted lately. A miss
 * whose content is still resident under an older stamp would have
 * been a hit with the setting on; one whose content was evicted
 * lately is a re-upload that more slots would have saved. */
enum { TEX_EVICTED_RING = 512 };
static u32 s_textureContent[PICA_TEXTURE_SLOTS];
static u32 s_evictedTags[TEX_EVICTED_RING];
static unsigned s_evictedNext;
static unsigned s_missWindow, s_missSameWindow, s_missRecentWindow;

static PicaTextureKey content_key(const PicaTextureKey *key) {
    PicaTextureKey content = *key;
    for (unsigned i = 0; i < 4; ++i) content.revision[i] = 0;
    return content;
}

static bool same_content(const PicaTextureKey *a, const PicaTextureKey *b) {
    return a->param == b->param && a->palette == b->palette && a->banks == b->banks &&
           a->revision[4] == b->revision[4] && a->revision[5] == b->revision[5] && a->revision[6] == b->revision[6];
}

static void lru_unlink(unsigned slot) {
    u16 prev = s_lruPrev[slot], next = s_lruNext[slot];
    if (prev != TEX_NONE) s_lruNext[prev] = next;
    else s_lruHead = next;
    if (next != TEX_NONE) s_lruPrev[next] = prev;
    else s_lruTail = prev;
}

static void lru_front(unsigned slot) {
    s_lruPrev[slot] = TEX_NONE;
    s_lruNext[slot] = s_lruHead;
    if (s_lruHead != TEX_NONE) s_lruPrev[s_lruHead] = slot;
    else s_lruTail = slot;
    s_lruHead = slot;
}

/* A slot joins the index when its upload commits. */
static void tex_index_add(unsigned slot, u32 tag) {
    u16 *bucket = &s_texBucket[tag >> TEX_BUCKET_SHIFT];
    s_texChain[slot] = *bucket;
    *bucket = slot;
    lru_front(slot);
    s_texUsed[slot / 32] |= 1u << (slot % 32);
    ++s_texUsedCount;
}

/* And leaves it when evicted (its tag still set). */
static void tex_index_remove(unsigned slot, u32 tag) {
    u16 *link = &s_texBucket[tag >> TEX_BUCKET_SHIFT];
    while (*link != TEX_NONE && *link != slot) link = &s_texChain[*link];
    if (*link == slot) *link = s_texChain[slot];
    lru_unlink(slot);
    s_texUsed[slot / 32] &= ~(1u << (slot % 32));
    --s_texUsedCount;
}

static void tex_index_reset(void) {
    memset(s_texBucket, 0xff, sizeof s_texBucket);
    s_lruHead = s_lruTail = TEX_NONE;
    memset(s_texUsed, 0, sizeof s_texUsed);
    s_texUsedCount = 0;
}

static unsigned tex_free_slot(void) {
    if (s_texUsedCount >= s_texSlots) return PICA_TEXTURE_SLOTS;
    for (unsigned word = 0; word < s_texSlots / 32; ++word) {
        if (~s_texUsed[word]) return word * 32 + (unsigned)__builtin_ctz(~s_texUsed[word]);
    }
    return PICA_TEXTURE_SLOTS;
}
static Batch s_batch[BATCHES];
static unsigned s_vertexCount, s_batchCount, s_cacheBytes, s_uploads, s_hits;
static unsigned s_invalidations;
/* Perf splits for the [GPU] window line (readback-perf lane): the
 * upload conversion time and bytes accumulate per upload; the
 * readback fence vs invalidate+convert times accumulate per resolved
 * or sync-finished frame. finish_stats drains all four each window. */
static uint64_t s_uploadConvTicks;
static unsigned s_uploadBytesWindow, s_uploadsWindow;
static uint64_t s_fenceTicks, s_convertTicks, s_invalidateTicks;
static unsigned s_splitCount;
static unsigned s_evictionsWindow, s_uploadFailWindow, s_bulkWindow;
static unsigned s_uploadHist[4];
static unsigned s_alphaRef;
static uint64_t s_frame;
static bool s_ready;
static void finish_uploads(void);
static bool s_uploadBatchOpen; /* Upload split: misses wait for PbW2_PicaUploadBatchEnd. */
static void gc_pass_free(bool deleteTarget);
static void gc_fenced(void);
static void gc_abandon(void);
struct GcFrame;
static const struct GcFrame *gc_take_armed(bool native, bool wideDs);
static bool gc_stereo_left_wait(void);
static int gc_taken_eye(void);
static void gc_take_right_eye(void);
static bool gc_emit(const struct GcFrame *frame);
static void gc_emit_mid(const struct GcFrame *frame, C3D_RenderTarget *target, uint32_t clearColor, float clearDepth,
                        unsigned height, unsigned batches);
static C3D_RenderTarget *gc_held_target(void);
static int gc_queued(void);
static void gc_note_finish(void);
static unsigned s_options;
enum { PICA_ENABLED = 1u << 0, PICA_SKIP_EDGES = 1u << 1, PICA_ASYNC = 1u << 2 };

/* Async readback state (Build 24): at most one frame is ever pending —
 * the raster resolves it at the top of the next publish, before any
 * upload or eviction, so the readback buffer is fenced before reuse
 * exactly as the sync path's own fence guarantees. The pending frame's
 * centre image converts into s_stage (never into the caller's result
 * buffer: by resolve time that buffer may hold a CPU-rendered frame);
 * its native image converts into the native buffer captured here. */
typedef struct {
    bool active;
    /* A stereo pair queued as ONE pending unit: both eyes were drawn
     * by a single command list under one fence, and both convert at
     * this resolve, so the raster publishes them under one generation
     * and the compositor can never pair a left from one frame with a
     * right from another. pixelsRight/centreAlphaRight are the right
     * eye's readback buffer and coverage plane; native is always NULL
     * for a pair (the native frame is flat-only). */
    bool pair;
    u32 *pixels;
    u32 *pixelsRight;
    unsigned stride, height, outputWidth, renderWidth;
    u16 *native;
    u8 *centreAlpha, *nativeAlpha;
    u8 *centreAlphaRight;
    uint64_t queueTicks;
    u16 *nativeFine;
    bool unitScale;
} PicaPending;

static PicaPending s_pending;
enum { GP_SETS = 3, GP_STAGE_W = 512, GP_SRC_W = 320, GP_SRC_H = 192, GP_FB_W = 240, GP_FB_H = 400 };
enum { GP_FREE = 0, GP_FILLING, GP_STAGED, GP_QUEUED, GP_DONE };
static struct {
    int ready;   /* 1 once allocated (release-published), -1 retired */
    int wanted;  /* set by the present thread to request allocation */
    C3D_RenderTarget *target;
    C3D_Tex texture;
    bool textureInit;
    int queued; /* set index in flight with the open/pending frame, -1 none */
    struct {
        int state;
        uint32_t seq;
        unsigned eyes;
        bool sharp;
        unsigned srcW;              /* 256 or 320 source columns */
        unsigned rx, ry, rw, rh;    /* landscape destination rect */
        PicaVertex *quad;           /* this set's 6 vertices (linear) */
        u16 *stage[2];
        u16 *out[2];
    } set[GP_SETS];
    unsigned emitted, fenced, dropped, idleFrames;
} s_gp = { .queued = -1 };
static bool s_arenaBusy;
static void gp_fenced(void);
static void gp_abandon(void);
static void gp_ensure(void);
static void gp_free_buffers(bool deleteTarget);
static u16 s_stage[LCD_WIDTH * LCD_HEIGHT];
/* LCD_WIDTH wide so a wide pair's right eye (outputWidth up to the
 * 320-wide frame) fits; the 256-wide pair uses its first rows. */
static u16 s_stageRight[LCD_WIDTH * HEIGHT];
static bool s_resolvedPair;
static bool s_forceSync;

/* Pair staging: the left eye's batches sit in the shared vertex arena
 * and batch table, unsubmitted, while the right eye's walk appends its
 * own after them; PbW2_PicaFinishPairRight then submits both eyes in
 * one command list. The record below is everything the combined
 * submission and the later resolve need about the left eye. A fresh
 * PbW2_PicaBegin abandons a staged pair (its arena contents are reset
 * by that same call), which is what makes a failed right-eye walk
 * safe to degrade from. */
typedef struct {
    bool staged;
    unsigned batchSplit;
    uint32_t clearColor;
    float clearDepth;
    uint16_t *result;
    uint8_t *centreAlpha;
    unsigned outputWidth, renderWidth;
    uint64_t start;
} PicaPairStage;

static PicaPairStage s_pairStage;
static bool s_pairForceNewBatch;
/* 60 fps field (fps60.c): the walk drew the in-between picture's
 * triangles first, in batches [0, s_midBatches); the real picture's
 * follow. Cleared by every PbW2_PicaBegin. */
static bool s_midMarked;
static unsigned s_midBatches;
/* Slider-up 3D in one pass (setting stereo_one_pass, off by default):
 * a GPU-composed stereo frame's walk drew the left eye's triangles
 * first, in batches [0, s_eyeBatches), and the right eye's follow.
 * PbW2_PicaFinish then draws and composes both eyes in one GPU frame
 * instead of finishing the left eye and waiting for it before the
 * right eye's walk. Cleared by every PbW2_PicaBegin. */
static bool s_onePass;
static bool s_eyeMarked;
static unsigned s_eyeBatches;
static bool s_eyesDone;
static unsigned s_onePassFrames, s_onePassDeclined;
static unsigned s_pairQueued;
/* Last pair-path refusal (PBW2_PAIR_FAIL_*), for the raster's
 * degrade line. Written at each refusal below; drained and read
 * through PbW2_PicaPairFail. */
static int s_pairFail;

int PbW2_PicaPairFail(void) {
    int reason = s_pairFail;
    s_pairFail = PBW2_PAIR_FAIL_NONE;
    return reason;
}

bool PbW2_PicaInit(void) {
    if (!C3D_Init(C3D_DEFAULT_CMDBUF_SIZE)) return false;
    tex_index_reset();
    s_ready = true;
    s_target = C3D_RenderTargetCreate(WIDTH, HEIGHT, GPU_RB_RGBA8, GPU_RB_DEPTH24_STENCIL8);
    s_vertices = linearAlloc(sizeof(*s_vertices) * VERTICES);
    s_pixels = linearAlloc(WIDTH * HEIGHT * sizeof(*s_pixels));
    /* Pair-async buffers: optional — an allocation failure here only
     * retires the pair path (PbW2_PicaPairReady), never the GPU path. */
    s_pixelsRight = linearAlloc(WIDTH * HEIGHT * sizeof(*s_pixelsRight));
    if (s_pixelsRight)
        s_targetRight = C3D_RenderTargetCreate(WIDTH, HEIGHT, GPU_RB_RGBA8, GPU_RB_DEPTH24_STENCIL8);
    s_shader = DVLB_ParseFile((u32 *)_binary_g3_pass_shbin_start,
                              _binary_g3_pass_shbin_end - _binary_g3_pass_shbin_start);
    if (!s_target || !s_vertices || !s_pixels || !s_shader) {
        PbW2_PicaExit();
        return false;
    }
    shaderProgramInit(&s_program);
    shaderProgramSetVsh(&s_program, &s_shader->DVLE[0]);
    s_midShader = DVLB_ParseFile((u32 *)_binary_g3_mid_shbin_start,
                                  _binary_g3_mid_shbin_end - _binary_g3_mid_shbin_start);
    if (s_midShader && R_SUCCEEDED(shaderProgramInit(&s_midProgram)) &&
        R_SUCCEEDED(shaderProgramSetVsh(&s_midProgram, &s_midShader->DVLE[0])))
        s_midUniform = shaderInstanceGetUniformLocation(s_midProgram.vertexShader, "mid");
    Log_Line("GPU", "PICA init: linear free %u KiB, texture cache budget %u KiB",
             (unsigned)(linearSpaceFree() / 1024), TEXTURE_CACHE_BYTES / 1024);
    return true;
}

/* Refusal record (see g3_pica.h): the step that failed in the last
 * PICA call, read and cleared by the raster after a refused frame. */
static int s_refusal;
static unsigned s_uploadFailTotal, s_linearEvictions;

int PbW2_PicaTakeRefusal(void) {
    int reason = s_refusal;
    s_refusal = PBW2_GPU_REFUSE_NONE;
    return reason;
}

void PbW2_PicaMemoryStats(unsigned *cacheKiB, unsigned *linearFreeKiB, unsigned *uploadFails,
                          unsigned *linearEvictions) {
    *cacheKiB = s_cacheBytes / 1024;
    *linearFreeKiB = (unsigned)(linearSpaceFree() / 1024);
    *uploadFails = s_uploadFailTotal;
    *linearEvictions = s_linearEvictions;
}

static void evict(unsigned i) {
    if (!s_texture[i].bytes) return;
    ++s_evictionsWindow;
    tex_index_remove(i, s_textureContent[i]);
    s_evictedTags[s_evictedNext++ % TEX_EVICTED_RING] = s_textureContent[i];
    s_textureContent[i] = 0;
    C3D_TexDelete(&s_texture[i].texture);
    s_cacheBytes -= s_texture[i].bytes;
    s_texture[i].bytes = 0;
    /* Leave no stale record behind: the slot must not carry the evicted
     * texture's key, frame stamp or alpha into its next life. */
    memset(&s_texture[i].key, 0, sizeof s_texture[i].key);
    s_textureTag[i] = 0;
    s_texture[i].frame = 0;
    s_texture[i].alpha = 0;
}

/* Zone transitions no longer drop the texture cache: since Build 30
 * the key is content-bearing, so resident entries self-validate and
 * stale ones age out via the LRU. See PbW2_PicaDropPending. (The
 * evict-all PbW2_PicaInvalidate remains for any caller that truly
 * needs a cold cache.) Hits/uploads stay cumulative so performance
 * comparisons across entries still work; invalidations counts the
 * full resets themselves. */
static bool pica_async(void) {
    return (__atomic_load_n(&s_options, __ATOMIC_RELAXED) & PICA_ASYNC) != 0;
}

bool PbW2_PicaAsyncEnabled(void) {
    return pica_async();
}

bool PbW2_PicaPairReady(void) {
    return s_targetRight && s_pixelsRight;
}

/* Waits until the pending frame's draw + transfer have completed (the
 * same FrameBegin/End pair the sync path fences with: beginning a
 * frame waits for its predecessor, including the transfer). Returns
 * false when the fence could not be run, leaving the frame pending. */
static bool fence_pending(void) {
    if (!C3D_FrameBegin(0)) return false;
    gp_fenced(); /* FrameBegin waited for every queued job: the GPU present set rode in it */
    C3D_FrameEnd(GX_CMDLIST_FLUSH);
    return true;
}

/* Drops the pending frame without converting it (zone transitions and
 * shutdown): the fence still runs, so no later work can race the
 * in-flight transfer or sample a texture being evicted. */
static void drop_pending(void) {
    if (!s_pending.active) return;
    fence_pending();
    s_pending.active = false;
}

void PbW2_PicaInvalidate(void) {
    if (s_arenaBusy && !fence_pending()) return;
    /* A pending async frame may still be sampling resident textures;
     * fence it before any eviction (the playdoh lesson). */
    drop_pending();
    finish_uploads();
    s_pairStage.staged = false;
    for (unsigned i = 0; i < PICA_TEXTURE_SLOTS; ++i) evict(i);
    s_cacheBytes = 0;
    ++s_invalidations;
}

/* Zone transitions (readback-perf lane): fence and drop any
 * in-flight frame and abandon pair staging, but leave the texture
 * cache resident. Since Build 30 the upload key is content-bearing
 * (FNV-1a hashes of the texel and palette spans folded into the
 * key), so after a transition a resident entry is only ever hit
 * when the material's recomputed key -- bank mapping, revision
 * stamps and both content hashes -- still matches, which is the
 * same proof the hit test already trusts within a zone. Entries
 * the new zone does not reference age out through the normal LRU.
 * The pre-Build-30 evict-all existed because the key was then a
 * write-order stamp that could not make that proof; it also forced
 * a full re-upload of every texture shared between zones (field
 * tilesets, actor sprites) on every crossing. */
void PbW2_PicaDropPending(void) {
    PbW2_PicaDiscardMid();
    drop_pending();
    s_pairStage.staged = false;
}

/* Flush each shutdown milestone after the main loop stops. */
static void pica_exit_step(const char *what) {
    Log_Line("3DS", "exit: %s", what);
    Log_Flush();
}

void PbW2_PicaExit(void) {
    if (!s_ready) return;
    finish_uploads();
    /* Round 3: the unparked shutdown state, decided once. A park was
     * requested (so this is Shutdown, not the PicaInit failure path)
     * and the game side never parked because it was
     * still fenced inside its own C3D frame fence when the deadline
     * expired, i.e. GSP event delivery is starved and the GX command
     * queue can never drain. In that state two of the teardown steps
     * below are waits on exactly that queue:
     *   - C3D_RenderTargetDelete on a non-linked target (the port
     *     never calls C3D_RenderTargetSetOutput, so all three of its
     *     targets are non-linked) runs C3Di_WaitAndClearQueue(-1) =
     *     gxCmdQueueWait(queue, -1) without a timeout.
     *   - C3D_Fini's C3Di_RenderQueueExit opens with the same
     *     WaitAndClearQueue(-1).
     * (Both verified in the citro3d 1.7.1 source and in the shipped
     * libcitro3d.a: mvn r2/r3 = -1 into gxCmdQueueWait.) On the
     * unparked path those calls are skipped whole — process exit
     * reclaims the targets and the GPU session anyway, and hanging
     * the exit on a queue that cannot drain was the defect. Every
     * other step (the frees: pure free()/linearFree chains, read in
     * full) runs on both paths, and the parked path is step-for-step
     * the round-2 teardown, just with finer step lines. */
    bool parked = Pbw2_HostGameParkCount() > 0;
    bool skipGpuWaits = Pbw2_HostGameParkRequested() && !parked;
    if (s_pending.active) {
        if (parked) {
            /* The game side is parked, so nothing new can be queued
             * behind the pending frame, and the park itself proves
             * the frame's waits can still complete (the thread got
             * out of them). Fence as before. */
            pica_exit_step("pica: fencing pending frame (game side parked)");
            drop_pending();
            pica_exit_step("pica: pending frame fenced");
        } else {
            /* The fence is fence_pending's C3D_FrameBegin — a wait
             * on GSP events (gxCmdQueueWait / gspWaitForAnyEvent in
             * citro3d's render queue). An unparked game side at this
             * point means the thread is stuck inside exactly that
             * class of unbounded wait,
             * i.e. GSP event delivery is already starved — the fence
             * would hang the exit on the same dead wait, and the
             * ladder would end here with the process never exiting.
             * The pending frame can never complete in that state;
             * process teardown discards it either way. Drop it
             * unfenced, say so on the card, and let the ladder run. */
            pica_exit_step("pica: pending frame dropped UNFENCED (game side never parked; "
                           "the fence waits on the same starved GSP events)");
            s_pending.active = false;
            gp_abandon();
        }
    }
    for (unsigned i = 0; i < PICA_TEXTURE_SLOTS; ++i) evict(i);
    pica_exit_step("pica: texture cache evicted");
    /* GPU present lane (grok/gpu-present): retire it first so no
     * present can read a freed buffer, then free its buffers; its
     * render target's delete is a queue wait like every other
     * target's, so it obeys the same unparked-exit skip. */
    if (__atomic_load_n(&s_gp.ready, __ATOMIC_ACQUIRE) == 1) {
        __atomic_store_n(&s_gp.ready, -1, __ATOMIC_RELEASE);
        gp_free_buffers(!skipGpuWaits);
        pica_exit_step(skipGpuWaits ? "pica: gpu present buffers freed, target delete SKIPPED"
                                    : "pica: gpu present buffers freed, target deleted");
    }
    gc_pass_free(!skipGpuWaits);
    if (s_midShader) {
        if (s_midProgram.vertexShader) shaderProgramFree(&s_midProgram);
        DVLB_Free(s_midShader);
        s_midShader = NULL;
        s_midUniform = -1;
    }
    if (s_shader) {
        if (s_program.vertexShader) shaderProgramFree(&s_program);
        DVLB_Free(s_shader);
    }
    pica_exit_step("pica: shader freed");
    if (s_widePixels) linearFree(s_widePixels);
    if (s_wideTarget && !skipGpuWaits) {
        C3D_RenderTargetDelete(s_wideTarget);
        pica_exit_step("pica: wide target deleted");
    }
    if (s_widePixelsRight) linearFree(s_widePixelsRight);
    if (s_wideTargetRight && !skipGpuWaits) {
        C3D_RenderTargetDelete(s_wideTargetRight);
        pica_exit_step("pica: wide right target deleted");
    }
    if (s_pixelsRight) linearFree(s_pixelsRight);
    if (s_targetRight && !skipGpuWaits) {
        C3D_RenderTargetDelete(s_targetRight);
        pica_exit_step("pica: right target deleted");
    }
    if (s_pixels) linearFree(s_pixels);
    if (s_vertices) linearFree(s_vertices);
    if (s_target && !skipGpuWaits) {
        C3D_RenderTargetDelete(s_target);
        pica_exit_step("pica: main target deleted");
    }
    if (skipGpuWaits) {
        pica_exit_step("pica: render target deletes SKIPPED (game side never parked; "
                       "C3D_RenderTargetDelete waits on the starved GX command queue — "
                       "the OS reclaims the targets at process exit)");
    } else {
        pica_exit_step("pica: targets and shader freed");
    }
    if (skipGpuWaits) {
        s_ready = false;
        pica_exit_step("pica: C3D_Fini SKIPPED (C3Di_RenderQueueExit opens with the "
                       "same queue wait; the OS reclaims the GPU at process exit)");
    } else {
        pica_exit_step("pica: C3D_Fini begin");
        C3D_Fini();
        s_ready = false;
        pica_exit_step("pica: C3D_Fini done");
    }
}

static bool s_initTried;

void PbW2_PicaSetOptions(bool enabled, bool skipEdges) {
    unsigned previous = __atomic_load_n(&s_options, __ATOMIC_RELAXED);
    unsigned options = (enabled ? PICA_ENABLED : 0) | (skipEdges ? PICA_SKIP_EDGES : 0)
                       | (previous & PICA_ASYNC);
    __atomic_store_n(&s_options, options, __ATOMIC_RELAXED);
    /* Turning the GPU off re-arms the one-shot setup: a failed first
     * attempt used to latch for the whole session, so the toggle
     * could never bring the GPU back after a transient setup miss. */
    if (!enabled) s_initTried = false;
}

void PbW2_PicaSetAsync(bool async) {
    unsigned previous = __atomic_load_n(&s_options, __ATOMIC_RELAXED);
    unsigned options = async ? (previous | PICA_ASYNC) : (previous & ~PICA_ASYNC);
    if (options == previous) return;
    __atomic_store_n(&s_options, options, __ATOMIC_RELAXED);
    Log_Line("GPU", "async readback %s (3D layer one publish late when on)", async ? "on" : "off");
}

bool PbW2_PicaSkipEdges(void) {
    return (__atomic_load_n(&s_options, __ATOMIC_RELAXED) & PICA_SKIP_EDGES) != 0;
}

bool PbW2_PicaEnabled(void) {
    if (!(__atomic_load_n(&s_options, __ATOMIC_RELAXED) & PICA_ENABLED)) return false;
    if (!s_ready && !s_initTried) {
        s_initTried = true;
        if (!PbW2_PicaInit()) Log_Error("GPU", "PICA200 setup failed, using the CPU rasterizer");
    }
    return s_ready;
}

static void set_alpha_ref(unsigned alphaRef) {
    /* A midpoint between consecutive GX alpha values tolerates either
     * rounding direction in PICA's eight-bit alpha conversion. */
    if (alphaRef == 0) s_alphaRef = 3;
    else s_alphaRef = alphaRef == 31 ? 255 : ((2 * alphaRef + 1) * 255) / 62;
}

/* Applies the bigger texture cache setting between frames: the cache
 * is emptied (fenced, as PbW2_PicaInvalidate always is) so no slot
 * outlives the mode that keyed and indexed it, then refills from the
 * next frame's textures in the new mode. */
static void tex_plus_switch(void) {
    bool on = __atomic_load_n(&s_texPlusWanted, __ATOMIC_ACQUIRE) != 0;
    /* Begin has already fenced any readers. */
    PbW2_PicaInvalidate();
    s_texPlus = on;
    s_texSlots = on ? PICA_TEXTURE_SLOTS : PICA_TEXTURE_SLOTS_STOCK;
    tex_index_reset();
    Log_Line("GPU", "bigger texture cache: %s, %u slots (setting tex_cache_plus, SYSTEM tab)", on ? "on" : "off",
             s_texSlots);
}

void PbW2_PicaSetTextureCachePlus(bool enabled) {
    __atomic_store_n(&s_texPlusWanted, enabled ? 1 : 0, __ATOMIC_RELEASE);
}

unsigned PbW2_PicaTextureSlots(void) {
    return s_texSlots;
}

bool PbW2_PicaBegin(unsigned alphaRef) {
    if (!PbW2_PicaEnabled()) {
        s_refusal = PBW2_GPU_REFUSE_DISABLED;
        return false;
    }
    /* GPU composition can still own the vertices and textures even
     * without a CPU readback pending. Wait before the walk overwrites
     * either, unless the idle or sync path fenced it already. */
    if (s_pending.active || (s_arenaBusy && !fence_pending())) {
        s_refusal = PBW2_GPU_REFUSE_FRAME_BEGIN;
        return false;
    }
    gp_ensure();
    s_uploadBatchOpen = false;
    finish_uploads();
    if (__atomic_load_n(&s_texPlusWanted, __ATOMIC_ACQUIRE) != s_texPlus) tex_plus_switch();
    ++s_frame;
    s_batchCount = s_vertexCount = 0;
    s_fogFrame = s_triangleFog = false; /* PbW2_PicaSetFog turns it on */
    /* A fresh walk abandons any staged pair: the arena and batch
     * table it pointed into are reset by this same call. */
    s_pairStage.staged = false;
    s_pairForceNewBatch = false;
    s_midMarked = false;
    s_midPlanned = false;
    s_spanCount = s_spanCursor = 0;
    s_eyeMarked = false;
    set_alpha_ref(alphaRef);
    return true;
}

void PbW2_PicaSetMidShader(bool enabled) {
    __atomic_store_n(&s_midWanted, enabled, __ATOMIC_RELAXED);
}

bool PbW2_PicaMidShader(void) {
    return __atomic_load_n(&s_midWanted, __ATOMIC_RELAXED) && s_midUniform >= 0;
}

bool PbW2_PicaPlanMid(unsigned triangle, const float rows[16]) {
    if (s_spanCount && !memcmp(s_spans[s_spanCount - 1].rows, rows, sizeof s_spans[0].rows)) return true;
    if (s_spanCount == MID_SPANS) return false;
    MidSpan *span = &s_spans[s_spanCount++];
    span->triangle = triangle;
    memcpy(span->rows, rows, sizeof span->rows);
    return true;
}

unsigned PbW2_PicaMarkMid(unsigned triangle) {
    if (s_spanCursor < s_spanCount && s_spans[s_spanCursor].triangle == triangle)
        s_spans[s_spanCursor++].vertex = s_vertexCount;
    return s_spanCursor < s_spanCount ? s_spans[s_spanCursor].triangle : ~0u;
}

void PbW2_PicaUseMidPlan(void) {
    s_midPlanned = s_spanCount && s_spanCursor == s_spanCount;
}

bool PbW2_PicaFinishMid(bool complete) {
    /* Only positions, colours and UVs differ between the two walks.
     * The real picture needs the same number of vertices and batches. */
    s_midMarked = complete && s_vertexCount <= VERTICES / 2 && s_batchCount <= BATCHES / 2;
    if (s_midMarked) {
        s_midBatches = s_batchCount;
    } else {
        s_batchCount = s_vertexCount = 0;
    }
    s_pairForceNewBatch = s_midMarked;
    return s_midMarked;
}

void PbW2_PicaSetStereoOnePass(bool enabled) {
    bool was = __atomic_exchange_n(&s_onePass, enabled, __ATOMIC_RELAXED);
    if (was != enabled)
        Log_Line("GPU", "slider-up 3D in one pass: %s (setting stereo_one_pass, SYSTEM tab)", enabled ? "on" : "off");
}

bool PbW2_PicaStereoOnePass(void) {
    return __atomic_load_n(&s_onePass, __ATOMIC_RELAXED);
}

bool PbW2_PicaMarkRightEye(void) {
    /* Both walks build the same triangles, so the right eye needs as
     * many vertices and batches as the left: both must fit. */
    s_eyeMarked = !s_midMarked && s_batchCount && s_vertexCount <= VERTICES / 2 && s_batchCount <= BATCHES / 2;
    if (s_eyeMarked) {
        s_eyeBatches = s_batchCount;
        s_pairForceNewBatch = true;
    } else {
        ++s_onePassDeclined;
    }
    return s_eyeMarked;
}

bool PbW2_PicaTakeBothEyes(void) {
    bool both = s_eyesDone;
    s_eyesDone = false;
    return both;
}

static GPU_TEXTURE_WRAP_PARAM wrap(unsigned repeat, unsigned mirror) {
    return repeat ? (mirror ? GPU_MIRRORED_REPEAT : GPU_REPEAT) : GPU_CLAMP_TO_EDGE;
}

static unsigned oldest_unreferenced(void) {
    unsigned oldest = s_lruTail;
    if (oldest == TEX_NONE || s_texture[oldest].frame == s_frame) return PICA_TEXTURE_SLOTS;
    if (s_texPlus) return oldest;
    /* Preserve stock's lowest-slot tie break within the oldest frame. */
    for (unsigned i = s_lruPrev[oldest]; i != TEX_NONE && s_texture[i].frame == s_texture[oldest].frame;
         i = s_lruPrev[i]) {
        if (i < oldest) oldest = i;
    }
    return oldest;
}

static int upload_fail(int reason) {
    ++s_uploadFailWindow;
    ++s_uploadFailTotal;
    s_refusal = reason;
    return -1;
}

/* One texture's RGBA8 conversion into tiles: the bulk converter when
 * it takes the texture, else the per-texel walk. Reads only the
 * texture source and writes only tiles, so lanes may run it at once
 * on different textures. Returns whether the bulk converter ran. */
static bool convert_texture(const void *source, PicaTexel texel,
                            bool (*bulk)(const void *, uint32_t *, unsigned *, unsigned), u32 *tiles,
                            unsigned width, unsigned height, unsigned lane, unsigned *alphaOut) {
    unsigned alpha = 0;
    if (bulk && bulk(source, tiles, &alpha, lane)) {
        *alphaOut = alpha;
        return true;
    }
    alpha = 0;
    /* Walk complete PICA tiles so writes stay within contiguous cache lines.
     * PICA's origin is below the image while DS T starts at the top. */
    for (unsigned y = height; y > 0; y -= 8) {
        for (unsigned x = 0; x < width; x += 8) {
            for (unsigned morton = 0; morton < 64; ++morton) {
                unsigned dx = (morton & 1) | ((morton >> 1) & 2) | ((morton >> 2) & 4);
                unsigned dy = ((morton >> 1) & 1) | ((morton >> 2) & 2) | ((morton >> 3) & 4);
                u32 rgba = texel(source, x + dx, y - 1 - dy);
                unsigned texelAlpha = rgba & 255;
                if (texelAlpha == 255) alpha |= PICA_TEX_ALPHA_OPAQUE;
                else if (texelAlpha) alpha |= PICA_TEX_ALPHA_FRACTIONAL;
                *tiles++ = rgba;
            }
        }
    }
    *alphaOut = alpha;
    return false;
}

/* Upload split (setting upload_split, SYSTEM tab, default ON). A door
 * or zone load misses the cache for most of a new area's textures in
 * one walk (~2 MB of conversion, the bulk of the 0.2 s door hitch),
 * and every miss converted inline, one after another, on the game
 * thread. Between PbW2_PicaUploadBatchBegin and End the raster's
 * material loop now only reserves each miss's slot (same slot choice,
 * same eviction, same key), and End converts the waiting textures on
 * the calling thread plus two helpers (core 2 and core 0), largest
 * first, each lane claiming the next texture from one shared counter.
 * The calling thread always claims too, so a helper that is busy or
 * never wakes costs nothing: the caller simply converts everything,
 * as before. A texture a helper has claimed is always waited for.
 *
 * Same code, same input, same output buffer per texture: the pixels
 * and alpha classes are identical to the inline path. The tiles are
 * flushed for the GPU by the calling thread after the join, the same
 * way the compose worker's core-2 frames reach the GPU (Build 19).
 *
 * Waiting textures are pinned (frame == s_frame), so nothing inside
 * the batch can evict them; every path that reads or evicts texture
 * data (alpha, variety, emit_eye, Begin, Invalidate, Exit) finishes
 * the batch first. */
typedef struct {
    const void *source;
    PicaTexel texel;
    bool (*bulk)(const void *, uint32_t *, unsigned *, unsigned);
    u32 *tiles;
    unsigned width, height, slot, bytes, alpha;
    bool converted;
} UploadJob;
enum { UPLOAD_HELPERS = PICA_UPLOAD_LANES - 1, UPLOAD_SPLIT_MIN_BYTES = 64 * 1024 };
static UploadJob s_uploadJobs[PICA_TEXTURE_SLOTS];
static const UploadJob *s_uploadOrder[PICA_TEXTURE_SLOTS];
static unsigned s_uploadJobCount, s_uploadJobBytes, s_uploadJobTotal, s_uploadJobNext;
static bool s_uploadSplit = true, s_uploadTried;
static Worker *s_uploadWorker[UPLOAD_HELPERS];
static Handle s_uploadKick[UPLOAD_HELPERS], s_uploadDone[UPLOAD_HELPERS];
static int s_uploadPosted[UPLOAD_HELPERS];
static unsigned s_uploadLaneJobs[PICA_UPLOAD_LANES], s_uploadBatches, s_uploadSplitBatches;
static unsigned s_uploadWorstUs, s_uploadWorstKiB;

static void upload_run_jobs(unsigned lane) {
    for (;;) {
        unsigned i = __atomic_fetch_add(&s_uploadJobNext, 1, __ATOMIC_ACQ_REL);
        if (i >= s_uploadJobTotal) return;
        UploadJob *job = (UploadJob *)s_uploadOrder[i];
        job->converted = convert_texture(job->source, job->texel, job->bulk, job->tiles, job->width, job->height,
                                         lane, &job->alpha);
        ++s_uploadLaneJobs[lane];
    }
}

static void upload_helper(Worker *worker, unsigned helper) {
    while (Worker_Run(worker)) {
        if (R_FAILED(svcWaitSynchronization(s_uploadKick[helper], 50000000LL))) continue;
        if (!__atomic_exchange_n(&s_uploadPosted[helper], 0, __ATOMIC_ACQUIRE)) continue;
        upload_run_jobs(helper + 1);
        __atomic_thread_fence(__ATOMIC_RELEASE);
        svcSignalEvent(s_uploadDone[helper]);
    }
}

static void upload_helper_core2(void *arg) {
    upload_helper(arg, 0);
}

static void upload_helper_core0(void *arg) {
    upload_helper(arg, 1);
}

/* Starts the helpers once. A helper that cannot start leaves its lane
 * empty; the batch still converts on the lanes that exist. */
static void upload_split_ensure(void) {
    if (s_uploadTried) return;
    s_uploadTried = true;
    static const ThreadFunc entry[UPLOAD_HELPERS] = {upload_helper_core2, upload_helper_core0};
    /* The helper core (2, or 3 with core_layout GAME CORE 2) and core 0. */
    const int core[UPLOAD_HELPERS] = {Workers_HelperCore(), 0};
    static const char *const name[UPLOAD_HELPERS] = {"texconv2", "texconv0"};
    static const char *const name3[UPLOAD_HELPERS] = {"texconv3", "texconv0"};
    unsigned started = 0;
    for (unsigned i = 0; i < UPLOAD_HELPERS; ++i) {
        if (R_FAILED(svcCreateEvent(&s_uploadKick[i], RESET_ONESHOT)) ||
            R_FAILED(svcCreateEvent(&s_uploadDone[i], RESET_ONESHOT)))
            continue;
        /* The readback split's priority: above the compose (0x30) and
         * 3D (0x31) workers, below audio (0x20) and IO (0x28). The game
         * thread is waiting on these conversions. */
        if (Workers_Start(core[0] == 3 ? name3[i] : name[i], entry[i], 0x2C, core[i], &s_uploadWorker[i])) ++started;
    }
    Log_Line("GPU", "upload split: %u of %u helper threads started", started, UPLOAD_HELPERS);
}

static int upload_order_larger(const void *a, const void *b) {
    unsigned x = (*(const UploadJob *const *)a)->bytes, y = (*(const UploadJob *const *)b)->bytes;
    return x < y ? 1 : x > y ? -1 : 0;
}

static void finish_uploads(void) {
    unsigned count = s_uploadJobCount;
    if (!count) return;
    uint64_t start = svcGetSystemTick();
    for (unsigned i = 0; i < count; ++i) s_uploadOrder[i] = &s_uploadJobs[i];
    bool split = count > 1 && s_uploadJobBytes >= UPLOAD_SPLIT_MIN_BYTES;
    if (split) {
        upload_split_ensure();
        qsort(s_uploadOrder, count, sizeof *s_uploadOrder, upload_order_larger);
    }
    s_uploadJobTotal = count;
    __atomic_store_n(&s_uploadJobNext, 0, __ATOMIC_RELEASE);
    bool posted[UPLOAD_HELPERS] = {false};
    if (split) {
        for (unsigned i = 0; i < UPLOAD_HELPERS; ++i) {
            if (!s_uploadWorker[i]) continue;
            svcClearEvent(s_uploadDone[i]);
            __atomic_store_n(&s_uploadPosted[i], 1, __ATOMIC_RELEASE);
            svcSignalEvent(s_uploadKick[i]);
            posted[i] = true;
        }
    }
    upload_run_jobs(0);
    for (unsigned i = 0; i < UPLOAD_HELPERS; ++i) {
        /* Not yet taken: withdraw it, every texture is already claimed. */
        if (!posted[i] || __atomic_exchange_n(&s_uploadPosted[i], 0, __ATOMIC_ACQUIRE)) continue;
        HangWatch_GameWait("texture upload helper");
        svcWaitSynchronization(s_uploadDone[i], U64_MAX);
        HangWatch_GameWait(NULL);
    }
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    for (unsigned i = 0; i < count; ++i) {
        const UploadJob *job = &s_uploadJobs[i];
        s_texture[job->slot].alpha = job->alpha;
        C3D_TexFlush(&s_texture[job->slot].texture);
        if (job->converted) ++s_bulkWindow;
    }
    uint64_t ticks = svcGetSystemTick() - start;
    s_uploadConvTicks += ticks;
    unsigned us = (unsigned)(ticks * 1000000ull / SYSCLOCK_ARM11);
    if (us > s_uploadWorstUs) {
        s_uploadWorstUs = us;
        s_uploadWorstKiB = s_uploadJobBytes / 1024;
    }
    ++s_uploadBatches;
    if (split) ++s_uploadSplitBatches;
    s_uploadJobCount = 0;
    s_uploadJobBytes = 0;
}

void PbW2_PicaUploadBatchBegin(void) {
    finish_uploads();
    s_uploadBatchOpen = true;
}

void PbW2_PicaUploadBatchEnd(void) {
    s_uploadBatchOpen = false;
    finish_uploads();
}

void PbW2_PicaSetUploadSplit(bool enabled) {
    if (enabled != s_uploadSplit)
        Log_Line("GPU", "upload split: %s (setting upload_split, SYSTEM tab)", enabled ? "on" : "off");
    /* Read only when a miss is reserved: a batch already waiting still
     * finishes at its End. */
    s_uploadSplit = enabled;
}

static bool texture_matches(unsigned slot, u32 tag, const PicaTextureKey *key) {
    return s_textureTag[slot] == tag && s_texture[slot].bytes
        && !memcmp(&s_texture[slot].key, key, sizeof *key);
}

static unsigned find_texture(u32 tag, const PicaTextureKey *key, u32 contentTag) {
    u16 *hint = &s_textureHint[tag >> 24];
    if (texture_matches(*hint, tag, key)) return *hint;
    for (unsigned i = s_texBucket[contentTag >> TEX_BUCKET_SHIFT]; i != TEX_NONE; i = s_texChain[i]) {
        if (texture_matches(i, tag, key)) {
            *hint = i;
            ++s_textureScanHits;
            return i;
        }
    }
    return PICA_TEXTURE_SLOTS;
}

int PbW2_PicaUpload(const PicaTexture *texture) {
    unsigned width = texture->width, height = texture->height;
    if (width > 1024 || height > 1024) return upload_fail(PBW2_GPU_REFUSE_UPLOAD_SIZE);
    /* With the bigger cache on, the key is the content key (no write
     * stamps); off, it is the key exactly as given. */
    const PicaTextureKey key = s_texPlus ? content_key(&texture->key) : texture->key;
    u32 tag = key_tag(&key);
    const PicaTextureKey content = s_texPlus ? key : content_key(&texture->key);
    const u32 contentTag = s_texPlus ? tag : key_tag(&content);
    unsigned slot = find_texture(tag, &key, contentTag);
    if (slot < PICA_TEXTURE_SLOTS) {
        s_texture[slot].frame = s_frame;
        if (s_lruHead != slot) {
            lru_unlink(slot);
            lru_front(slot);
        }
        ++s_hits;
        return slot;
    }
    ++s_missWindow;
    bool counted = false;
    if (!s_texPlus) {
        for (unsigned i = s_texBucket[contentTag >> TEX_BUCKET_SHIFT]; i != TEX_NONE && !counted; i = s_texChain[i]) {
            if (s_textureContent[i] == contentTag && s_texture[i].bytes && same_content(&s_texture[i].key, &content)) {
                ++s_missSameWindow;
                counted = true;
            }
        }
    }
    for (unsigned i = 0; i < TEX_EVICTED_RING && !counted; ++i) {
        if (s_evictedTags[i] == contentTag) {
            ++s_missRecentWindow;
            counted = true;
        }
    }
    unsigned bytes = width * height * 4;
    if (bytes > TEXTURE_CACHE_BYTES) return upload_fail(PBW2_GPU_REFUSE_UPLOAD_SIZE);
    /* Choose the slot and prove the byte budget before evicting anything.
     * A free slot is kept even when the cache is over budget -- the budget
     * is then met by evicting other unreferenced slots, not by throwing
     * the free slot away and evicting a live victim instead. And a failing
     * upload must leave the resident set untouched: the old code evicted
     * the chosen slot (then further LRU slots) before it could discover
     * every remaining slot was pinned this frame, permanently thinning
     * the cache on each failure -- a ratchet that guaranteed harder
     * eviction work on every later zone entry. */
    slot = tex_free_slot();
    if (slot == PICA_TEXTURE_SLOTS) {
        slot = oldest_unreferenced();
        if (slot == PICA_TEXTURE_SLOTS) return upload_fail(PBW2_GPU_REFUSE_UPLOAD_SLOTS);
    }
    /* Only count pinned bytes if replacing the chosen slot would still
     * put us over budget. The slot is either empty or from an older frame. */
    if (s_cacheBytes - s_texture[slot].bytes + bytes > TEXTURE_CACHE_BYTES) {
        unsigned pinnedBytes = 0;
        for (unsigned i = 0; i < s_texSlots; ++i) {
            if (s_texture[i].frame == s_frame) pinnedBytes += s_texture[i].bytes;
        }
        if (pinnedBytes + bytes > TEXTURE_CACHE_BYTES) return upload_fail(PBW2_GPU_REFUSE_UPLOAD_BUDGET);
    }

    C3D_Tex *tex = &s_texture[slot].texture;
    /* A victim is always fully evicted and re-initialised, never overwritten
     * in place: the previous frame is not fenced on every publish path (the
     * frame-reuse early return submits no Pica work at all), so the previous
     * command list may still be sampling the victim's data. Overwriting it
     * in place rendered flat single-colour materials while every host-side
     * counter reported success (the "playdoh interiors" bug). Eviction is
     * already the slow path; an alloc/free per eviction is acceptable. */
    evict(slot);
    while (s_cacheBytes + bytes > TEXTURE_CACHE_BYTES) {
        unsigned oldest = oldest_unreferenced();
        if (oldest == PICA_TEXTURE_SLOTS) return upload_fail(PBW2_GPU_REFUSE_UPLOAD_BUDGET); /* Unreachable: the budget was proven above. */
        evict(oldest);
    }
    /* Linear memory may run out before the byte budget.
     * The budget counts only this cache, but the same linear heap also
     * holds the present lane, the wide readback buffers, the vertex
     * arena and the wave player's 512 KiB PCM buffers, and the cache's
     * own churn fragments it. A C3D_TexInit that failed used to fail
     * the frame with the cache still below budget, so nothing was ever
     * evicted and every later frame failed the same way: the sticky
     * software fallback. Now: keep LINEAR_HEADROOM free for the other
     * linear users, and when the allocation still fails, evict the
     * least recently used unreferenced textures one at a time and
     * retry. The cache is content-keyed, so evicting changes no pixel,
     * only how often a texture is re-uploaded. */
    while (linearSpaceFree() < (size_t)bytes + LINEAR_HEADROOM) {
        unsigned oldest = oldest_unreferenced();
        if (oldest == PICA_TEXTURE_SLOTS) break;
        evict(oldest);
        ++s_linearEvictions;
    }
    while (!C3D_TexInit(tex, width, height, GPU_RGBA8)) {
        unsigned oldest = oldest_unreferenced();
        if (oldest == PICA_TEXTURE_SLOTS) return upload_fail(PBW2_GPU_REFUSE_UPLOAD_LINEAR);
        evict(oldest);
        ++s_linearEvictions;
    }
    s_cacheBytes += bytes;
    uint64_t convStart = svcGetSystemTick();
    bool deferred = s_uploadBatchOpen && s_uploadSplit;
    unsigned alpha = 0;
    bool converted = false;
    if (deferred) {
        UploadJob *job = &s_uploadJobs[s_uploadJobCount++];
        *job = (UploadJob){texture->source, texture->texel, texture->bulk, tex->data,
                           width, height, slot, bytes, 0, false};
        s_uploadJobBytes += bytes;
    } else {
        converted = convert_texture(texture->source, texture->texel, texture->bulk, tex->data, width, height, 0,
                                    &alpha);
        C3D_TexFlush(tex);
        s_uploadConvTicks += svcGetSystemTick() - convStart;
        if (converted) ++s_bulkWindow;
    }
    s_uploadBytesWindow += bytes;
    ++s_uploadsWindow;
    ++s_uploadHist[bytes < 16384 ? 0 : bytes < 65536 ? 1 : bytes < 262144 ? 2 : 3];
    C3D_TexSetFilter(tex, GPU_NEAREST, GPU_NEAREST);
    unsigned mode = texture->mode;
    C3D_TexSetWrap(tex, wrap(mode & (1u << 16), mode & (1u << 18)), wrap(mode & (1u << 17), mode & (1u << 19)));
    s_texture[slot].key = key;
    s_textureTag[slot] = tag;
    s_textureContent[slot] = contentTag;
    s_textureHint[tag >> 24] = slot;
    tex_index_add(slot, contentTag);
    s_texture[slot].frame = s_frame;
    s_texture[slot].bytes = bytes;
    /* A deferred texture's alpha is written by finish_uploads. */
    s_texture[slot].alpha = alpha;
    ++s_uploads;
    return slot;
}

unsigned PbW2_PicaTextureVariety(int texture, unsigned *dominantPct) {
    finish_uploads();
    *dominantPct = 0;
    if (texture < 0 || texture >= PICA_TEXTURE_SLOTS || !s_texture[texture].bytes) return 0;
    const u32 *data = s_texture[texture].texture.data;
    unsigned count = s_texture[texture].bytes / 4, step = count > 4096 ? count / 4096 : 1, samples = 0;
    u32 seen[64];
    unsigned hits[64], distinct = 0;
    for (unsigned i = 0; i < count; i += step, ++samples) {
        u32 texel = data[i];
        unsigned j = 0;
        while (j < distinct && seen[j] != texel) ++j;
        if (j < distinct) {
            ++hits[j];
        } else if (distinct < 64) {
            seen[distinct] = texel;
            hits[distinct++] = 1;
        }
    }
    unsigned most = 0;
    for (unsigned j = 0; j < distinct; ++j) if (hits[j] > most) most = hits[j];
    *dominantPct = samples ? most * 100 / samples : 0;
    return distinct;
}

unsigned PbW2_PicaTextureAlpha(int texture) {
    if (s_uploadJobCount) finish_uploads();
    return texture < 0 ? PICA_TEX_ALPHA_OPAQUE : s_texture[texture].alpha;
}

void PbW2_PicaSetFog(bool enabled, const float factor[129], uint32_t rgb) {
    s_fogFrame = enabled;
    s_triangleFog = false;
    if (!enabled) return;
    s_fogColor = rgb;
    if (!memcmp(s_fogFactor, factor, sizeof s_fogFactor)) return;
    memcpy(s_fogFactor, factor, sizeof s_fogFactor);
    /* FogLut_FromArray takes the 128 values, then the 128 deltas to
     * the next entry (the last one to the far plane's value). */
    float data[256];
    for (unsigned i = 0; i < 128; ++i) {
        data[i] = factor[i];
        data[128 + i] = factor[i + 1] - factor[i];
    }
    FogLut_FromArray(&s_fogLut, data);
}

void PbW2_PicaSetTriangleFog(bool fog) {
    s_triangleFog = fog;
}

bool PbW2_PicaTriangle(const PicaVertex vertex[3], int texture, PicaAlphaTest test,
                      bool decal, unsigned translucentId, bool writeDepth) {
    if (s_vertexCount + 3 > VERTICES) {
        s_pairFail = PBW2_PAIR_FAIL_ARENA;
        s_refusal = PBW2_GPU_REFUSE_ARENA;
        return false;
    }
    Batch *batch = s_batchCount ? &s_batch[s_batchCount - 1] : NULL;
    /* The right eye of a staged pair always opens a fresh batch, even
     * when its first triangle's state matches the left eye's last
     * batch: the batch table is split at the eye boundary when the
     * pair is submitted, and a merged batch would straddle it. */
    if (s_pairForceNewBatch) {
        batch = NULL;
        s_pairForceNewBatch = false;
    }
    bool fog = s_fogFrame && s_triangleFog;
    if (!batch || batch->texture != texture || batch->test != test || batch->translucentId != translucentId
        || batch->writeDepth != writeDepth || batch->decal != decal || batch->fog != fog) {
        if (s_batchCount == BATCHES) {
            s_pairFail = PBW2_PAIR_FAIL_ARENA;
            s_refusal = PBW2_GPU_REFUSE_ARENA;
            return false;
        }
        batch = &s_batch[s_batchCount++];
        *batch = (Batch){s_vertexCount, 0, texture, test, translucentId, decal, writeDepth, fog};
    }
    for (unsigned i = 0; i < 3; ++i) s_vertices[s_vertexCount++] = vertex[i];
    batch->count += 3;
    return true;
}

/* Converts a fenced readback buffer into DS RGB5551 pixels. With a
 * native destination the centre image is resampled from each native
 * row in the same pass, while the row is still hot: the resample's
 * source-row map ((10y+5)/8) rises by 1 or 2 per result row, so each
 * native row feeds at most one centre row and no second pass over the
 * native buffer is needed. Pixel output is identical to the old
 * two-pass version. */
typedef struct {
    const u32 *pixels;
    unsigned stride, height, outputWidth, renderWidth;
    u16 *native, *centre;
    u8 *centreAlpha, *nativeAlpha;
    u16 *nativeFine;
    bool unitScale;
} ConvertJob;

static int16_t s_rowMap[LCD_HEIGHT];

/* Converts result rows [y0, y1). Rows are independent: each native row
 * writes its own output rows and at most one centre row (s_rowMap is
 * one-to-one), so any split of the range gives the same picture. */
static void convert_rows(const ConvertJob *job, unsigned y0, unsigned y1) {
    const u32 *pixels = job->pixels;
    unsigned stride = job->stride, height = job->height, outputWidth = job->outputWidth;
    unsigned renderWidth = job->renderWidth;
    u16 *native = job->native, *centre = job->centre, *nativeFine = job->nativeFine;
    u8 *centreAlpha = job->centreAlpha, *nativeAlpha = job->nativeAlpha;
    u16 *output = native ? native : centre;
    const int16_t *rowMap = s_rowMap;
    /* Prefetch the next row before converting the current one. The render
     * targets are exactly as tall as the longest viewport they serve. */
    for (unsigned y = y0; y < y1; ++y) {
        if (y + 1 < height) __builtin_prefetch(pixels + (y + 1) * stride, 0, 0);
        const u32 *src = pixels + y * stride;
        u8 *alpha = (native ? nativeAlpha : centreAlpha) + y * outputWidth;
        u16 *dst = output + y * outputWidth;
        u16 *fine = native && nativeFine ? nativeFine + y * outputWidth : NULL;
        for (unsigned x = 0; x < outputWidth; x += 8) {
            /* Stream ahead within the row: the readback was just
             * invalidated, so every line comes from FCRAM. 8 pixels
             * are one 32-byte line; ask for the line 256 bytes ahead
             * (a hint only: the output is unchanged). */
            __builtin_prefetch(src + x + 64, 0, 0);
            for (unsigned j = 0; j < 8; ++j) {
                u32 rgba = src[x + j];
                alpha[x + j] = rgba & 255;
                dst[x + j] = ((rgba >> 27) & 31) | ((rgba >> 14) & 0x3e0) | ((rgba >> 1) & 0x7c00)
                             | ((rgba & 255) > 3 ? 0x8000 : 0);
            }
            if (fine) {
                /* The three bits each channel loses above, kept for the
                 * exact 3D-over-2D blend (PbW2_G3OverFine). */
                for (unsigned j = 0; j < 8; ++j) {
                    u32 rgba = src[x + j];
                    fine[x + j] = (u16)(((rgba >> 24) & 7) | ((rgba >> 13) & 0x38) | ((rgba >> 2) & 0x1c0));
                }
            }
        }
        if (native) {
            /* 1:1 readback takes the centre 320x192 without resampling. */
            if (job->unitScale) {
                if (y >= 24 && y < 216) {
                    unsigned row = (y - 24) * renderWidth;
                    memcpy(centre + row, dst + 40, renderWidth * sizeof(*dst));
                    memcpy(centreAlpha + row, alpha + 40, renderWidth);
                }
                continue;
            }
            int centreRow = rowMap[y];
            if (centreRow >= 0) {
                /* Map DS pixel centers to the nearest native sample for legacy capture. */
                u16 *dstRow = centre + centreRow * renderWidth;
                for (unsigned x = 0; x < renderWidth; ++x) {
                    unsigned nx = (10 * x + 5) / 8;
                    dstRow[x] = dst[nx];
                    centreAlpha[centreRow * renderWidth + x] = alpha[nx];
                }
            }
        }
    }
}

/* Readback split (grok/mega-perf-6; setting readback_split, SYSTEM
 * tab, default OFF): the convert's upper half of the rows runs on a
 * core-2 worker while the calling thread converts the lower half, and
 * the call returns only when both halves are done. Same rows, same
 * code, same output buffers: the picture is identical (test-g3
 * "Readback split"). The 3D frame is not delayed: the convert still
 * happens at the same point, in about half the time.
 *
 * Why not the whole convert off the game thread: the worker would
 * need to know when the readback transfer has finished, and the only
 * safe signal is citro3d's frame fence, which only the game thread
 * may wait on (the libctru gx queue runs up to three commands at
 * once, so a marker command queued after the transfer can finish
 * first).
 *
 * Watchdog (the compose worker's rule): a job the worker has not
 * claimed in 150 ms is taken back and converted inline, and the split
 * is off for the rest of the boot. A claimed job is always waited for. */
static bool s_splitEnabled, s_splitTried, s_splitDead;
static Worker *s_splitWorker;
static Handle s_splitKick, s_splitDone;
static ConvertJob s_splitJob;
static unsigned s_splitY0, s_splitY1;
static int s_splitPosted;
static unsigned s_splitFrames;

static void split_worker_main(void *arg) {
    Worker *worker = arg;
    while (Worker_Run(worker)) {
        if (R_FAILED(svcWaitSynchronization(s_splitKick, 50000000LL))) continue;
        if (!__atomic_exchange_n(&s_splitPosted, 0, __ATOMIC_ACQUIRE)) continue;
        convert_rows(&s_splitJob, s_splitY0, s_splitY1);
        __atomic_thread_fence(__ATOMIC_RELEASE);
        svcSignalEvent(s_splitDone);
    }
}

static bool split_ensure(void) {
    if (s_splitWorker) return true;
    if (s_splitTried) return false;
    s_splitTried = true;
    if (R_FAILED(svcCreateEvent(&s_splitKick, RESET_ONESHOT)) ||
        R_FAILED(svcCreateEvent(&s_splitDone, RESET_ONESHOT))) {
        Log_Line("GPU", "readback split: event create failed, convert stays on one thread");
        return false;
    }
    /* Above the compose worker (0x30) on the same core: the game
     * thread is waiting on this half. */
    if (!Workers_Start("readback", split_worker_main, 0x2C, Workers_HelperCore(), &s_splitWorker)) {
        Log_Line("GPU", "readback split: worker start failed, convert stays on one thread");
        return false;
    }
    return true;
}

void PbW2_PicaSetReadbackSplit(bool enabled) {
    if (enabled != s_splitEnabled)
        Log_Line("GPU", "readback split worker: %s (setting readback_split, SYSTEM tab)", enabled ? "on" : "off");
    s_splitEnabled = enabled;
}

unsigned PbW2_PicaSplitFrames(void) {
    return s_splitFrames;
}

static void convert_frame(const u32 *pixels, unsigned stride, unsigned height,
                          unsigned outputWidth, unsigned renderWidth,
                          u16 *native, u16 *centre, u8 *centreAlpha, u8 *nativeAlpha, u16 *nativeFine, bool unitScale) {
    static bool rowMapReady;
    if (native && !rowMapReady) {
        for (unsigned y = 0; y < LCD_HEIGHT; ++y) s_rowMap[y] = -1;
        for (unsigned y = 0; y < HEIGHT; ++y) s_rowMap[(10 * y + 5) / 8] = (int16_t)y;
        rowMapReady = true;
    }
    ConvertJob job = {pixels, stride, height, outputWidth, renderWidth, native, centre, centreAlpha, nativeAlpha,
                      nativeFine, unitScale};
    if (!s_splitEnabled || s_splitDead || height < 16 || !split_ensure()) {
        convert_rows(&job, 0, height);
        return;
    }
    unsigned mid = height / 2;
    s_splitJob = job;
    s_splitY0 = mid;
    s_splitY1 = height;
    svcClearEvent(s_splitDone);
    __atomic_store_n(&s_splitPosted, 1, __ATOMIC_RELEASE);
    svcSignalEvent(s_splitKick);
    convert_rows(&job, 0, mid);
    if (R_SUCCEEDED(svcWaitSynchronization(s_splitDone, 150000000LL))) {
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        ++s_splitFrames;
        return;
    }
    if (__atomic_exchange_n(&s_splitPosted, 0, __ATOMIC_ACQUIRE)) {
        s_splitDead = true;
        Log_Line("GPU", "readback split worker unresponsive (150 ms): half converted inline, split off for this boot");
        convert_rows(&job, mid, height);
        return;
    }
    HangWatch_GameWait("readback split helper");
    svcWaitSynchronization(s_splitDone, U64_MAX);
    HangWatch_GameWait(NULL);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    ++s_splitFrames;
}

static void finish_stats(uint64_t ticks, uint64_t queueTicks, uint64_t resolveTicks) {
    static bool reported;
    static uint64_t totalTicks;
    static unsigned sampleCount;
    static uint64_t asyncQueueTicks, asyncResolveTicks;
    static unsigned asyncCount;
    totalTicks += ticks;
    ++sampleCount;
    if (queueTicks || resolveTicks) {
        asyncQueueTicks += queueTicks;
        asyncResolveTicks += resolveTicks;
        ++asyncCount;
    }
    if (!reported) {
        Log_Line("GPU", "first PICA200 frame (%u triangles, %u batches, %u uploads)", s_vertexCount / 3,
                 s_batchCount, s_uploads);
        reported = true;
    }
    if (s_frame == 2 || sampleCount == 120) {
        unsigned averageUs = totalTicks * 1000000ull / ((uint64_t)sampleCount * SYSCLOCK_ARM11);
        Log_Line("GPU", "texture cache: %u hits, %u uploads, %u invalidations, frame and readback avg %u us (%u frames), %u hits via slot hint",
                 s_hits, s_uploads, s_invalidations, averageUs, sampleCount, s_hits - s_textureScanHits);
        if (asyncCount) {
            Log_Line("GPU", "async readback: queue avg %u us, resolve avg %u us (%u frames)",
                     (unsigned)(asyncQueueTicks * 1000000ull / ((uint64_t)asyncCount * SYSCLOCK_ARM11)),
                     (unsigned)(asyncResolveTicks * 1000000ull / ((uint64_t)asyncCount * SYSCLOCK_ARM11)),
                     asyncCount);
            asyncQueueTicks = asyncResolveTicks = 0;
            asyncCount = 0;
        }
        if (s_pairQueued) {
            Log_Line("GPU", "stereo pair readback: %u pairs queued in window", s_pairQueued);
            s_pairQueued = 0;
        }
        if (s_onePassFrames || s_onePassDeclined) {
            Log_Line("GPU", "slider-up 3D in one pass: %u frames drew both eyes at once, %u took two passes "
                     "(setting stereo_one_pass)", s_onePassFrames, s_onePassDeclined);
            s_onePassFrames = s_onePassDeclined = 0;
        }
        if (s_uploadsWindow || s_evictionsWindow || s_uploadFailWindow) {
            Log_Line("GPU", "uploads this window: %u (%u KiB), conversion total %u us, bulk %u, evictions %u, failures %u, cache %u KiB, sizes <16K %u <64K %u <256K %u big %u",
                     s_uploadsWindow, s_uploadBytesWindow / 1024,
                     (unsigned)(s_uploadConvTicks * 1000000ull / SYSCLOCK_ARM11),
                     s_bulkWindow, s_evictionsWindow, s_uploadFailWindow, s_cacheBytes / 1024,
                     s_uploadHist[0], s_uploadHist[1], s_uploadHist[2], s_uploadHist[3]);
            /* Why the window's misses missed: content already cached
             * under an older VRAM write stamp (a hit with the bigger
             * cache on), or content evicted lately (a hit with more
             * slots). The rest are textures not seen lately. */
            Log_Line("GPU", "texture misses this window: %u, %u same picture already cached under an older VRAM write, %u re-uploads of a texture evicted lately (bigger texture cache %s, %u slots)",
                     s_missWindow, s_missSameWindow, s_missRecentWindow, s_texPlus ? "on" : "off", s_texSlots);
            s_missWindow = s_missSameWindow = s_missRecentWindow = 0;
            s_uploadConvTicks = 0;
            s_uploadBytesWindow = 0;
            s_uploadsWindow = 0;
            s_bulkWindow = 0;
            s_evictionsWindow = 0;
            s_uploadFailWindow = 0;
            if (s_uploadBatches) {
                /* Upload split: batches converted on several threads, the
                 * textures each lane converted (caller, core 2, core 0),
                 * and the window's slowest batch. */
                Log_Line("GPU", "upload split: %u of %u batches split, textures by lane %u/%u/%u, worst batch %u us (%u KiB)",
                         s_uploadSplitBatches, s_uploadBatches, s_uploadLaneJobs[0], s_uploadLaneJobs[1],
                         s_uploadLaneJobs[2], s_uploadWorstUs, s_uploadWorstKiB);
                s_uploadBatches = s_uploadSplitBatches = 0;
                s_uploadLaneJobs[0] = s_uploadLaneJobs[1] = s_uploadLaneJobs[2] = 0;
                s_uploadWorstUs = s_uploadWorstKiB = 0;
            }
            s_uploadHist[0] = s_uploadHist[1] = s_uploadHist[2] = s_uploadHist[3] = 0;
        }
        if (s_splitCount) {
            /* invalidate+convert stays the total for comparison with
             * older logs; the bracket splits out the cache invalidate
             * (a GSP call over the whole readback buffer). */
            Log_Line("GPU", "readback split: fence avg %u us, invalidate+convert avg %u us (invalidate %u) (%u frames)",
                     (unsigned)(s_fenceTicks * 1000000ull / ((uint64_t)s_splitCount * SYSCLOCK_ARM11)),
                     (unsigned)(s_convertTicks * 1000000ull / ((uint64_t)s_splitCount * SYSCLOCK_ARM11)),
                     (unsigned)(s_invalidateTicks * 1000000ull / ((uint64_t)s_splitCount * SYSCLOCK_ARM11)),
                     s_splitCount);
            s_fenceTicks = s_convertTicks = s_invalidateTicks = 0;
            s_splitCount = 0;
        }
        totalTicks = 0;
        sampleCount = 0;
    }
}

void PbW2_PicaSetForceSync(bool force) {
    s_forceSync = force;
}

bool PbW2_PicaAsyncPending(void) {
    return s_pending.active;
}

const uint16_t *PbW2_PicaResolvedCentre(void) {
    return s_stage;
}

bool PbW2_PicaResolvePending(void) {
    if (!s_pending.active) return false;
    uint64_t start = svcGetSystemTick();
    if (!fence_pending()) return false; /* Still in flight; retry next publish. */
    uint64_t fenceTicks = svcGetSystemTick() - start;
    uint64_t invalidateStart = svcGetSystemTick();
    GSPGPU_InvalidateDataCache(s_pending.pixels, s_pending.stride * s_pending.height * sizeof(*s_pending.pixels));
    s_invalidateTicks += svcGetSystemTick() - invalidateStart;
    convert_frame(s_pending.pixels, s_pending.stride, s_pending.height, s_pending.outputWidth,
                  s_pending.renderWidth, s_pending.native, s_stage, s_pending.centreAlpha, s_pending.nativeAlpha,
                  s_pending.nativeFine, s_pending.unitScale);
    if (s_pending.pair) {
        /* The right eye converts in the same resolve, from the same
         * fence: the pair is never half-converted, so the raster can
         * publish both eyes under one generation (see the pending
         * record's comment). */
        GSPGPU_InvalidateDataCache(s_pending.pixelsRight,
                                   s_pending.stride * s_pending.height * sizeof(*s_pending.pixelsRight));
        convert_frame(s_pending.pixelsRight, s_pending.stride, s_pending.height, s_pending.outputWidth,
                      s_pending.renderWidth, NULL, s_stageRight, s_pending.centreAlphaRight, NULL, NULL, false);
    }
    s_resolvedPair = s_pending.pair;
    uint64_t resolveTicks = svcGetSystemTick() - start;
    s_fenceTicks += fenceTicks;
    s_convertTicks += resolveTicks - fenceTicks;
    ++s_splitCount;
    uint64_t queueTicks = s_pending.queueTicks;
    s_pending.active = false;
    finish_stats(queueTicks + resolveTicks, queueTicks, resolveTicks);
    return true;
}

bool PbW2_PicaResolvedPair(void) {
    return s_resolvedPair;
}

const uint16_t *PbW2_PicaResolvedCentreRight(void) {
    return s_stageRight;
}

/* Emits one eye's clear + batch draws into the open frame. All render
 * state is (re)written per eye: a stereo pair submits both eyes in one
 * command list, and the second eye's draws must not inherit the first
 * eye's batch-state tracking. The batch range is [first, last) so the
 * pair can split the shared batch table at the eye boundary. */
static void emit_eye(C3D_RenderTarget *target, uint32_t clearColor, float clearDepth,
                     unsigned viewportWidth, unsigned height, unsigned first, unsigned last) {
    s_arenaBusy = true;
    finish_uploads();
    C3D_RenderTargetClear(target, C3D_CLEAR_ALL, clearColor, (unsigned)(0xffffff * clearDepth));
    C3D_FrameDrawOn(target);
    C3D_SetViewport(0, 0, viewportWidth, height);
    C3D_BindProgram(s_emittingMid ? &s_midProgram : &s_program);
    unsigned span = 0, loaded = ~0u;
    C3D_AttrInfo *attrs = C3D_GetAttrInfo();
    AttrInfo_Init(attrs);
    AttrInfo_AddLoader(attrs, 0, GPU_FLOAT, 4);
    AttrInfo_AddLoader(attrs, 1, GPU_FLOAT, 2);
    AttrInfo_AddLoader(attrs, 2, GPU_FLOAT, 4);
    C3D_BufInfo *buffers = C3D_GetBufInfo();
    BufInfo_Init(buffers);
    BufInfo_Add(buffers, s_vertices, sizeof(*s_vertices), 3, 0x210);
    C3D_CullFace(GPU_CULL_NONE);
    C3D_DepthMap(true, -1.0f, 0.0f);
    C3D_StencilOp(GPU_STENCIL_KEEP, GPU_STENCIL_KEEP, GPU_STENCIL_REPLACE);
    for (unsigned i = 1; i < 6; ++i) C3D_TexEnvInit(C3D_GetTexEnv(i));
    C3D_FogGasMode(GPU_NO_FOG, GPU_PLAIN_DENSITY, false);
    if (s_fogFrame) {
        C3D_FogLutBind(&s_fogLut);
        C3D_FogColor(s_fogColor);
    }
    const Batch *previous = NULL;
    for (unsigned i = first; i < last; ++i) {
        const Batch *batch = &s_batch[i];
        if (s_fogFrame && batch->fog != (previous ? previous->fog : false))
            C3D_FogGasMode(batch->fog ? GPU_FOG : GPU_NO_FOG, GPU_PLAIN_DENSITY, false);
        if (!previous || batch->test != previous->test) {
            switch (batch->test) {
            case PICA_ALPHA_VISIBLE: C3D_AlphaTest(true, GPU_GREATER, s_alphaRef); break;
            case PICA_ALPHA_OPAQUE: C3D_AlphaTest(true, GPU_EQUAL, 255); break;
            }
        }
        bool textured = batch->texture >= 0;
        if (textured && (!previous || batch->texture != previous->texture)) {
            C3D_TexBind(0, &s_texture[batch->texture].texture);
        }
        if (!previous || textured != (previous->texture >= 0) || batch->decal != previous->decal) {
            C3D_TexEnv *env = C3D_GetTexEnv(0);
            C3D_TexEnvInit(env);
            if (batch->decal) {
                C3D_TexEnvSrc(env, C3D_RGB, GPU_TEXTURE0, GPU_PRIMARY_COLOR, GPU_TEXTURE0);
                C3D_TexEnvOpRgb(env, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_ALPHA);
                C3D_TexEnvFunc(env, C3D_RGB, GPU_INTERPOLATE);
                C3D_TexEnvSrc(env, C3D_Alpha, GPU_PRIMARY_COLOR, 0, 0);
                C3D_TexEnvFunc(env, C3D_Alpha, GPU_REPLACE);
            } else if (textured) {
                C3D_TexEnvSrc(env, C3D_Both, GPU_PRIMARY_COLOR, GPU_TEXTURE0, 0);
                C3D_TexEnvFunc(env, C3D_Both, GPU_MODULATE);
            } else {
                C3D_TexEnvSrc(env, C3D_Both, GPU_PRIMARY_COLOR, 0, 0);
                C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
            }
        }
        bool blend = batch->translucentId != 0;
        if (!previous || batch->translucentId != previous->translucentId) {
            C3D_StencilTest(true, blend ? GPU_NOTEQUAL : GPU_ALWAYS, batch->translucentId, 0x7f, 0x7f);
        }
        if (!previous || blend != (previous->translucentId != 0)) {
            if (blend) {
                C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_ONE, GPU_ONE_MINUS_SRC_ALPHA);
            } else {
                C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
            }
        }
        if (!previous || batch->writeDepth != previous->writeDepth) {
            C3D_DepthTest(true, GPU_LEQUAL, batch->writeDepth ? GPU_WRITE_ALL : GPU_WRITE_COLOR);
        }
        if (!s_emittingMid) {
            C3D_DrawArrays(GPU_TRIANGLES, batch->first, batch->count);
        } else {
            unsigned end = batch->first + batch->count;
            for (unsigned at = batch->first; at < end;) {
                /* Empty spans can share an offset when textures are blank. */
                while (span + 1 < s_spanCount && s_spans[span + 1].vertex <= at) ++span;
                if (loaded != span) {
                    for (int row = 0; row < 4; ++row) {
                        const float *v = s_spans[span].rows + 4 * row;
                        C3D_FVUnifSet(GPU_VERTEX_SHADER, s_midUniform + row, v[0], v[1], v[2], v[3]);
                    }
                    loaded = span;
                }
                unsigned stop = end;
                if (span + 1 < s_spanCount && s_spans[span + 1].vertex < end)
                    stop = s_spans[span + 1].vertex;
                C3D_DrawArrays(GPU_TRIANGLES, at, stop - at);
                at = stop;
            }
        }
        previous = batch;
    }
    /* The compositor passes that follow in this frame draw unfogged. */
    if (s_fogFrame) C3D_FogGasMode(GPU_NO_FOG, GPU_PLAIN_DENSITY, false);
}

/* The wide target + readback pair (left eye / mono), allocated on
 * first use. Returns false when the allocation fails; the caller
 * treats the frame as unrenderable on the GPU path, as before. */
static bool ensure_wide(void) {
    if (s_wideTarget) return true;
    s_widePixels = linearAlloc(LCD_WIDTH * LCD_HEIGHT * sizeof(*s_widePixels));
    if (!s_widePixels) return false;
    s_wideTarget = C3D_RenderTargetCreate(LCD_WIDTH, LCD_HEIGHT, GPU_RB_RGBA8, GPU_RB_DEPTH24_STENCIL8);
    if (!s_wideTarget) {
        linearFree(s_widePixels);
        s_widePixels = NULL;
        return false;
    }
    return true;
}

/* The wide pair's right-eye target + readback. Budget audit: one
 * 400x240 RGBA8 readback buffer (375 KiB linear — the init log's
 * linear-free headroom is ~22 MiB) and one 400x240 colour+depth
 * render target (~750 KiB of the 6 MiB VRAM, alongside the ~1.1 MiB
 * of targets already resident). A failure is sticky for the boot:
 * staging simply reports false and wide stereo degrades to the
 * force-sync path, so the allocation can never take the GPU path
 * down with it. */
static bool wide_pair_ready(void) {
    if (s_wideTargetRight && s_widePixelsRight) return true;
    if (s_widePairUnavailable) return false;
    s_widePixelsRight = linearAlloc(LCD_WIDTH * LCD_HEIGHT * sizeof(*s_widePixelsRight));
    if (s_widePixelsRight)
        s_wideTargetRight = C3D_RenderTargetCreate(LCD_WIDTH, LCD_HEIGHT, GPU_RB_RGBA8, GPU_RB_DEPTH24_STENCIL8);
    if (!s_wideTargetRight || !s_widePixelsRight) {
        if (s_widePixelsRight) {
            linearFree(s_widePixelsRight);
            s_widePixelsRight = NULL;
        }
        if (s_wideTargetRight) {
            C3D_RenderTargetDelete(s_wideTargetRight);
            s_wideTargetRight = NULL;
        }
        s_widePairUnavailable = true;
        Log_Line("GPU", "stereo pair async: wide right-eye buffers unavailable; wide stereo stays force-sync");
        return false;
    }
    return true;
}

/* ---- In-frame GPU present (grok/gpu-present, setting gpu_present) ----
 *
 * The present loop (core 0) composes the top screen on the CPU and, at
 * the usual settings (wide_field + sharp_pixels), upscales the 320x192
 * wide picture to the 400x240 LCD with a CPU loop - the [PRES2]
 * leftdraw/rightdraw segments.
 * SoulSilver's GPU present (gpuscale.c) was rejected for B2W2 because
 * the game thread owns citro3d: a core-0 present would have to take a
 * mutex over the whole C3D context and inherit the game thread's
 * ~13-15 ms render tail (grok-perf-catalogue.md).
 *
 * This lane transfers ownership instead of sharing it. The present
 * thread never touches citro3d: it copies the composed 320x192
 * picture into a linear staging buffer and publishes it (STAGED).
 * The game thread, inside the C3D frame it opens anyway for the 3D
 * layer (PbW2_PicaFinish / PbW2_PicaFinishPairRight), appends three
 * GPU jobs per eye after its own readback transfer: a display
 * transfer that tiles the staging picture into a 512x256 RGB565
 * texture, one textured quad into a 240x400 RGB565 target (the LCD's
 * rotated column-major layout), and a display transfer of that target
 * into a linear output buffer laid out exactly like a top-screen
 * framebuffer. The set is QUEUED; the frame's own fence (the async
 * resolve at the next publish, or the sync fence) marks it DONE, and
 * the present thread then copies the 192000-byte output into the
 * framebuffer with one memcpy instead of running the scaler.
 *
 * Ordering: the GX command queue runs its entries strictly in order,
 * so the texture transfer completes before the quad's command list
 * and the quad before the output transfer. Cache: the present thread
 * flushes each staging buffer before publishing; it invalidates each
 * output before reading it; the quad's vertices are constant and
 * flushed once. State: the quad overwrites only render state that
 * emit_eye re-writes for every eye before its first draw (program,
 * attributes, buffers, viewport, cull, tex env 0-5, alpha/stencil/
 * depth tests, blend, texture unit 0), so the 3D layer's next frame is
 * unaffected. Memory: all buffers are allocated here, on the game
 * thread, the first time the present asks for the lane, from the
 * linear heap - three sets of two eyes of staging (192 KiB) and output
 * (187.5 KiB), one texture (256 KiB) and one colour-only target
 * (187.5 KiB): 2.7 MiB, logged with the linear headroom left. Any
 * failure retires the lane for the boot and the CPU path carries on.
 * Teardown: PbW2_PicaExit frees the buffers and deletes the target
 * under the same unparked-exit guard as every other render target. */

static void gp_free_buffers(bool deleteTarget) {
    for (unsigned i = 0; i < GP_SETS; ++i) {
        for (unsigned e = 0; e < 2; ++e) {
            if (s_gp.set[i].stage[e]) linearFree(s_gp.set[i].stage[e]);
            if (s_gp.set[i].out[e]) linearFree(s_gp.set[i].out[e]);
            s_gp.set[i].stage[e] = s_gp.set[i].out[e] = NULL;
        }
        if (s_gp.set[i].quad) linearFree(s_gp.set[i].quad);
        s_gp.set[i].quad = NULL;
    }
    if (s_gp.textureInit) C3D_TexDelete(&s_gp.texture);
    s_gp.textureInit = false;
    if (s_gp.target && deleteTarget) C3D_RenderTargetDelete(s_gp.target);
    s_gp.target = NULL;
}

/* Game thread, outside any frame (PbW2_PicaBegin). */
static void gp_ensure(void) {
    if (!__atomic_load_n(&s_gp.wanted, __ATOMIC_ACQUIRE)) return;
    if (__atomic_load_n(&s_gp.ready, __ATOMIC_RELAXED) != 0) return;
    unsigned before = (unsigned)(linearSpaceFree() / 1024);
    /* Budget gate. The lane must never
     * take memory the 3D path is already counting on: the texture
     * cache may grow to TEXTURE_CACHE_BYTES of linear memory, and the
     * wide target/readback pair (left, and the right eye for stereo)
     * is allocated lazily on first use. Without a reserved texture
     * budget, readback and texture allocations can fail. The
     * lane only allocates when, after it, the cache's unused budget,
     * the not-yet-allocated wide buffers and a 1 MiB margin still fit
     * in linear memory, and the not-yet-created wide targets plus a
     * 512 KiB margin still fit in VRAM. Otherwise it is declined for
     * the boot and the CPU path draws every top picture. */
    {
        enum { WIDE_READBACK = LCD_WIDTH * LCD_HEIGHT * 4, WIDE_TARGET_VRAM = LCD_WIDTH * LCD_HEIGHT * 8 };
        size_t laneLinear = (size_t)GP_SETS * 2 * (GP_STAGE_W * GP_SRC_H + GP_FB_W * GP_FB_H) * sizeof(u16) +
                            (size_t)GP_SETS * 6 * sizeof(PicaVertex) + 64 * 1024;
        size_t laneVram = (size_t)GP_STAGE_W * 256 * sizeof(u16) + (size_t)GP_FB_W * GP_FB_H * sizeof(u16);
        size_t texReserve = s_cacheBytes < TEXTURE_CACHE_BYTES ? TEXTURE_CACHE_BYTES - s_cacheBytes : 0;
        size_t wideLinear = (s_widePixels ? 0 : WIDE_READBACK) +
                            (s_widePixelsRight || s_widePairUnavailable ? 0 : WIDE_READBACK);
        size_t wideVram = (s_wideTarget ? 0 : WIDE_TARGET_VRAM) +
                          (s_wideTargetRight || s_widePairUnavailable ? 0 : WIDE_TARGET_VRAM);
        size_t linFree = linearSpaceFree(), vramFree = vramSpaceFree();
        size_t linNeed = laneLinear + texReserve + wideLinear + 1024 * 1024;
        size_t vramNeed = laneVram + wideVram + 512 * 1024;
        if (linFree < linNeed || vramFree < vramNeed) {
            __atomic_store_n(&s_gp.ready, -1, __ATOMIC_RELEASE);
            Log_Line("PRES", "gpu present: declined, not enough memory beside the 3D path (linear free %u KiB, needs %u: "
                             "lane %u + texture cache reserve %u + wide buffers %u + margin 1024; vram free %u KiB, needs %u); "
                             "CPU present continues",
                     (unsigned)(linFree / 1024), (unsigned)(linNeed / 1024), (unsigned)(laneLinear / 1024),
                     (unsigned)(texReserve / 1024), (unsigned)(wideLinear / 1024), (unsigned)(vramFree / 1024),
                     (unsigned)(vramNeed / 1024));
            return;
        }
    }
    bool ok = true;
    for (unsigned i = 0; i < GP_SETS && ok; ++i) {
        for (unsigned e = 0; e < 2 && ok; ++e) {
            s_gp.set[i].stage[e] = linearAlloc(GP_STAGE_W * GP_SRC_H * sizeof(u16));
            s_gp.set[i].out[e] = linearAlloc(GP_FB_W * GP_FB_H * sizeof(u16));
            ok = s_gp.set[i].stage[e] && s_gp.set[i].out[e];
        }
    }
    for (unsigned i = 0; i < GP_SETS && ok; ++i) {
        s_gp.set[i].quad = linearAlloc(6 * sizeof(PicaVertex));
        ok = s_gp.set[i].quad != NULL;
    }
    /* VRAM, not linear: only the GPU writes (tiling transfer) and reads it. */
    if (ok) ok = s_gp.textureInit = C3D_TexInitVRAM(&s_gp.texture, GP_STAGE_W, 256, GPU_RGB565);
    if (ok) {
        s_gp.target = C3D_RenderTargetCreate(GP_FB_W, GP_FB_H, GPU_RB_RGB565, -1);
        ok = s_gp.target != NULL;
    }
    if (!ok) {
        gp_free_buffers(true);
        __atomic_store_n(&s_gp.ready, -1, __ATOMIC_RELEASE);
        Log_Line("PRES", "gpu present: allocation failed (linear free %u KiB); lane retired, CPU present continues",
                 before);
        return;
    }
    C3D_TexSetWrap(&s_gp.texture, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    for (unsigned i = 0; i < GP_SETS; ++i) s_gp.set[i].state = GP_FREE;
    s_gp.queued = -1;
    __atomic_store_n(&s_gp.ready, 1, __ATOMIC_RELEASE);
    Log_Line("PRES", "gpu present: lane allocated (%u KiB linear; linear free %u KiB -> %u KiB; texture cache %u of %u KiB in use)",
             before - (unsigned)(linearSpaceFree() / 1024), before, (unsigned)(linearSpaceFree() / 1024),
             s_cacheBytes / 1024, TEXTURE_CACHE_BYTES / 1024);
}

/* One set's quad, in the pass shader's clip space. The target is the
 * LCD's 240x400 rotated buffer and the output transfer flips
 * vertically like the 3D readback, so landscape (X, Y) lands at clip
 * (1 - 2Y/240, 1 - 2X/400). The texture holds the picture's 192 rows
 * at t in [0, 0.75] (flipped by the tiling transfer: the top row is
 * t = 0.75) and its srcW columns at s in [0, srcW/512]. The sampling
 * point is nudged a sixty-fourth of a source texel right and down so
 * that output pixel centres falling exactly on a texel edge (every
 * fifth one at 320->400, 256->320 and 192->240) pick the same texel
 * as the CPU scaler's nearest tables, (2x+1)*src/(2*dst) rounded
 * down: the nearest-filter picture is meant to be the CPU sharp
 * picture, pixel for pixel. */
static void gp_build_quad(int set) {
    const float ds = (1.0f / 64.0f) / GP_STAGE_W, dt = (1.0f / 64.0f) / 256.0f;
    const float s0 = ds, s1 = (float)s_gp.set[set].srcW / GP_STAGE_W + ds;
    /* The FLIP_VERT tiling transfer lands the 192 picture rows at the
     * high-t end of the 256-row texture with the picture's top row at
     * the low end: the top samples t = 64/256, the bottom t = 1. */
    const float tTop = (float)(256 - GP_SRC_H) / 256.0f + dt, tBot = 1.0f + dt;
    float x0 = (float)s_gp.set[set].rx, x1 = (float)(s_gp.set[set].rx + s_gp.set[set].rw);
    float y0 = (float)s_gp.set[set].ry, y1 = (float)(s_gp.set[set].ry + s_gp.set[set].rh);
    float cxTop = 1.0f - 2.0f * y0 / GP_FB_W, cxBot = 1.0f - 2.0f * y1 / GP_FB_W;
    float cyL = 1.0f - 2.0f * x0 / GP_FB_H, cyR = 1.0f - 2.0f * x1 / GP_FB_H;
    /* z sits inside the PICA clip volume, -w <= z <= 0: a positive z
     * clipped the whole quad and the output was the clear colour (the
     * black top screen whenever the lane was the one showing). The
     * clip-y axis runs right-to-left on the LCD, so s runs s1 -> s0
     * from cyL to cyR (checked against the CPU path in the emulator). */
    PicaVertex tl = {cxTop, cyL, -0.5f, 1.0f, s1, tTop, 1, 1, 1, 1};
    PicaVertex tr = {cxTop, cyR, -0.5f, 1.0f, s0, tTop, 1, 1, 1, 1};
    PicaVertex bl = {cxBot, cyL, -0.5f, 1.0f, s1, tBot, 1, 1, 1, 1};
    PicaVertex br = {cxBot, cyR, -0.5f, 1.0f, s0, tBot, 1, 1, 1, 1};
    PicaVertex *q = s_gp.set[set].quad;
    q[0] = tl; q[1] = tr; q[2] = bl;
    q[3] = bl; q[4] = tr; q[5] = br;
    GSPGPU_FlushDataCache(q, 6 * sizeof(PicaVertex));
}

/* Game thread, inside an open frame, after the 3D layer's readback
 * transfer has been queued. Claims the newest STAGED set. */
static void gp_emit(void) {
    if (__atomic_load_n(&s_gp.ready, __ATOMIC_ACQUIRE) != 1 || s_gp.queued >= 0) return;
    int best = -1;
    uint32_t bestSeq = 0;
    for (int i = 0; i < GP_SETS; ++i) {
        if (__atomic_load_n(&s_gp.set[i].state, __ATOMIC_ACQUIRE) != GP_STAGED) continue;
        uint32_t seq = s_gp.set[i].seq;
        if (best < 0 || (int32_t)(seq - bestSeq) > 0) best = i, bestSeq = seq;
    }
    if (best < 0) return;
    int expect = GP_STAGED;
    if (!__atomic_compare_exchange_n(&s_gp.set[best].state, &expect, GP_QUEUED, false, __ATOMIC_ACQ_REL,
                                     __ATOMIC_ACQUIRE))
        return; /* the present thread reclaimed it meanwhile */
    unsigned eyes = s_gp.set[best].eyes;
    gp_build_quad(best);
    bool partial = s_gp.set[best].rx || s_gp.set[best].ry || s_gp.set[best].rw != GP_FB_H ||
                   s_gp.set[best].rh != GP_FB_W;
    GPU_TEXTURE_FILTER_PARAM filter = s_gp.set[best].sharp ? GPU_NEAREST : GPU_LINEAR;
    C3D_TexSetFilter(&s_gp.texture, filter, filter);
    const u32 tileFlags = GX_TRANSFER_FLIP_VERT(1) | GX_TRANSFER_OUT_TILED(1)
                          | GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGB565)
                          | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB565);
    const u32 outFlags = GX_TRANSFER_FLIP_VERT(1) | GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGB565)
                         | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB565);
    for (unsigned e = 0; e < 2; ++e) {
        if (!(eyes & (1u << e))) continue;
        /* Everything queued so far (the 3D layer's command list and
         * readback, or the previous eye's output transfer) is ahead
         * of this texture transfer in the GX queue. */
        GX_DisplayTransfer((u32 *)s_gp.set[best].stage[e], GX_BUFFER_DIM(GP_STAGE_W, GP_SRC_H),
                           (u32 *)s_gp.texture.data, GX_BUFFER_DIM(GP_STAGE_W, GP_SRC_H), tileFlags);
        /* A rect narrower than the LCD (the 256-wide centre at
         * 320x240) leaves margins the CPU path clears to black. */
        if (partial) C3D_RenderTargetClear(s_gp.target, C3D_CLEAR_COLOR, 0, 0);
        C3D_FrameDrawOn(s_gp.target);
        C3D_SetViewport(0, 0, GP_FB_W, GP_FB_H);
        C3D_BindProgram(&s_program);
        C3D_AttrInfo *attrs = C3D_GetAttrInfo();
        AttrInfo_Init(attrs);
        AttrInfo_AddLoader(attrs, 0, GPU_FLOAT, 4);
        AttrInfo_AddLoader(attrs, 1, GPU_FLOAT, 2);
        AttrInfo_AddLoader(attrs, 2, GPU_FLOAT, 4);
        C3D_BufInfo *buffers = C3D_GetBufInfo();
        BufInfo_Init(buffers);
        BufInfo_Add(buffers, s_gp.set[best].quad, sizeof(PicaVertex), 3, 0x210);
        C3D_CullFace(GPU_CULL_NONE);
        C3D_AlphaTest(false, GPU_ALWAYS, 0);
        C3D_StencilTest(false, GPU_ALWAYS, 0, 0, 0);
        C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
        C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
        for (unsigned i = 1; i < 6; ++i) C3D_TexEnvInit(C3D_GetTexEnv(i));
        C3D_TexEnv *env = C3D_GetTexEnv(0);
        C3D_TexEnvInit(env);
        C3D_TexEnvSrc(env, C3D_Both, GPU_TEXTURE0, 0, 0);
        C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
        C3D_TexBind(0, &s_gp.texture);
        C3D_DrawArrays(GPU_TRIANGLES, 0, 6);
        C3D_FrameSplit(GX_CMDLIST_FLUSH);
        GX_DisplayTransfer((u32 *)s_gp.target->frameBuf.colorBuf, GX_BUFFER_DIM(GP_FB_W, GP_FB_H),
                           (u32 *)s_gp.set[best].out[e], GX_BUFFER_DIM(GP_FB_W, GP_FB_H), outFlags);
    }
    s_gp.queued = best;
    ++s_gp.emitted;
}

/* Game thread: the frame the queued set rode in has been fenced. */
static void gp_fenced(void) {
    s_arenaBusy = false;
    gc_fenced(); /* the GPU compositor's set rode in the same frame */
    if (s_gp.queued < 0) return;
    __atomic_store_n(&s_gp.set[s_gp.queued].state, GP_DONE, __ATOMIC_RELEASE);
    s_gp.queued = -1;
    ++s_gp.fenced;
}

/* Game thread: the frame was dropped without a fence (unparked exit
 * only) - the set's output is not trustworthy. Never reused after. */
static void gp_abandon(void) {
    gc_abandon();
    if (s_gp.queued < 0) return;
    s_gp.queued = -1;
    ++s_gp.dropped;
}

/* Game thread, between frames (OS_WaitIrq, just before its vblank
 * wait): scenes with no 3D layer never open a C3D frame, so the lane
 * gets its own tiny one here - and in 3D scenes it lets a set staged
 * since the last 3D frame start without waiting for the next one.
 * Never waits: C3D_FRAME_NONBLOCK returns at once if the GPU is still
 * busy, and nothing runs while a 3D frame is pending (its resolve at
 * the next publish is the fence that frame is owed) or a stereo pair
 * is half staged. The NONBLOCK begin succeeding proves every earlier
 * job finished, so it is also the fence for the previous idle set. */
void PbW2_PicaPresentIdle(void) {
    if (!s_ready) return;
    gp_ensure();
    bool lane = __atomic_load_n(&s_gp.ready, __ATOMIC_ACQUIRE) == 1;
    if (s_pending.active || s_pairStage.staged) return;
    bool staged = false;
    for (int i = 0; lane && i < GP_SETS; ++i)
        staged |= __atomic_load_n(&s_gp.set[i].state, __ATOMIC_ACQUIRE) == GP_STAGED;
    /* A GPU-composed frame's set (mega-perf-5) is fenced here too, so
     * the present can show it before the next 3D frame begins. */
    if (!staged && s_gp.queued < 0 && gc_queued() < 0) return;
    if (!C3D_FrameBegin(C3D_FRAME_NONBLOCK)) return;
    gp_fenced();
    if (lane) gp_emit();
    C3D_FrameEnd(GX_CMDLIST_FLUSH);
    ++s_gp.idleFrames;
}

bool PbW2_GpPresentAvailable(void) {
    int ready = __atomic_load_n(&s_gp.ready, __ATOMIC_ACQUIRE);
    if (ready == 0) __atomic_store_n(&s_gp.wanted, 1, __ATOMIC_RELEASE);
    return ready == 1;
}

int PbW2_GpPresentBeginFill(uint32_t seq) {
    if (__atomic_load_n(&s_gp.ready, __ATOMIC_ACQUIRE) != 1) return -1;
    /* Never take the newest DONE set (it is what the screen shows
     * until something newer is DONE). Prefer FREE, then the oldest
     * STAGED (superseded before the game thread took it), then an
     * older DONE. */
    int newestDone = -1;
    uint32_t newestSeq = 0;
    for (int i = 0; i < GP_SETS; ++i) {
        if (__atomic_load_n(&s_gp.set[i].state, __ATOMIC_ACQUIRE) == GP_DONE &&
            (newestDone < 0 || (int32_t)(s_gp.set[i].seq - newestSeq) > 0))
            newestDone = i, newestSeq = s_gp.set[i].seq;
    }
    static const int order[] = {GP_FREE, GP_STAGED, GP_DONE};
    for (unsigned k = 0; k < 3; ++k) {
        int pick = -1;
        for (int i = 0; i < GP_SETS; ++i) {
            if (i == newestDone) continue;
            if (__atomic_load_n(&s_gp.set[i].state, __ATOMIC_ACQUIRE) != order[k]) continue;
            if (pick < 0 || (int32_t)(s_gp.set[i].seq - s_gp.set[pick].seq) < 0) pick = i;
        }
        if (pick < 0) continue;
        int expect = order[k];
        if (__atomic_compare_exchange_n(&s_gp.set[pick].state, &expect, GP_FILLING, false, __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE)) {
            s_gp.set[pick].seq = seq;
            s_gp.set[pick].eyes = 0;
            return pick;
        }
    }
    return -1;
}

void PbW2_GpPresentStage(int set, int eye, const uint16_t *src, unsigned srcW, unsigned rx, unsigned ry,
                         unsigned rw, unsigned rh) {
    if (set < 0 || set >= GP_SETS || eye < 0 || eye > 1 || srcW > GP_SRC_W) return;
    if (rx + rw > GP_FB_H || ry + rh > GP_FB_W) return;
    u16 *dst = s_gp.set[set].stage[eye];
    s_gp.set[set].srcW = srcW;
    s_gp.set[set].rx = rx, s_gp.set[set].ry = ry, s_gp.set[set].rw = rw, s_gp.set[set].rh = rh;
    for (unsigned y = 0; y < GP_SRC_H; ++y) memcpy(dst + y * GP_STAGE_W, src + y * srcW, srcW * sizeof(u16));
    GSPGPU_FlushDataCache(dst, GP_STAGE_W * GP_SRC_H * sizeof(u16));
    s_gp.set[set].eyes |= 1u << eye;
}

void PbW2_GpPresentPublish(int set, bool sharp) {
    if (set < 0 || set >= GP_SETS) return;
    s_gp.set[set].sharp = sharp;
    __atomic_store_n(&s_gp.set[set].state, s_gp.set[set].eyes ? GP_STAGED : GP_FREE, __ATOMIC_RELEASE);
}

int PbW2_GpPresentNewestDone(uint32_t *seq, unsigned *eyes, bool *sharp, unsigned *srcW) {
    if (__atomic_load_n(&s_gp.ready, __ATOMIC_ACQUIRE) != 1) return -1;
    int best = -1;
    for (int i = 0; i < GP_SETS; ++i) {
        if (__atomic_load_n(&s_gp.set[i].state, __ATOMIC_ACQUIRE) != GP_DONE) continue;
        if (best < 0 || (int32_t)(s_gp.set[i].seq - s_gp.set[best].seq) > 0) best = i;
    }
    if (best >= 0) {
        *seq = s_gp.set[best].seq;
        *eyes = s_gp.set[best].eyes;
        *sharp = s_gp.set[best].sharp;
        *srcW = s_gp.set[best].srcW;
    }
    return best;
}

const uint16_t *PbW2_GpPresentOutput(int set, int eye) {
    if (set < 0 || set >= GP_SETS || eye < 0 || eye > 1) return NULL;
    u16 *out = s_gp.set[set].out[eye];
    GSPGPU_InvalidateDataCache(out, GP_FB_W * GP_FB_H * sizeof(u16));
    return out;
}

void PbW2_GpPresentCounters(unsigned *emitted, unsigned *fenced, unsigned *idleFrames) {
    *idleFrames = __atomic_load_n(&s_gp.idleFrames, __ATOMIC_RELAXED);
    *emitted = __atomic_load_n(&s_gp.emitted, __ATOMIC_RELAXED);
    *fenced = __atomic_load_n(&s_gp.fenced, __ATOMIC_RELAXED);
}

bool PbW2_PicaFinish(uint32_t clearColor, float clearDepth, uint16_t *result) {
    /* Exit park point (round 2): the fences below are C3D_FrameBegin
     * waits on GSP events — the last place the game thread can be
     * stopped before entering one. One atomic load during play. */
    Pbw2_HostParkPoint();
    u64 start = svcGetSystemTick();
    /* GPU compositor stage 2 (setting gpu_compose = draw): a native
     * frame the raster armed with a composed 2D frame is composed and
     * presented on the GPU instead of being read back (see the stage-2
     * notes at the end of this file). Taken first, so an early return
     * below never leaves it armed; the first use allocates. */
    /* Stereo (gpu_compose_stereo): an eye of a 320-wide DS-resolution
     * pair composes the same way, its 3D layer sampled 5/4. */
    const struct GcFrame *gcFrame = gc_take_armed(s_renderWidth > WIDTH && s_native != NULL,
                                                  s_renderWidth == GC_STEREO_SRC_W && s_native == NULL);
    /* 60 fps field: the in-between picture's batches come first; every
     * path below draws only the real picture's, [first, s_batchCount),
     * except the GPU-composed one, which also composes the in-between
     * (native frames only: never a stereo eye). */
    unsigned first = s_midMarked ? s_midBatches : 0;
    bool mid = s_midMarked && gcFrame && s_native != NULL && first > 0;
    s_midMarked = false;
    /* Slider-up 3D in one pass: the left eye's batches end at
     * s_eyeBatches and the right eye's follow. Both are drawn below
     * only when the left eye was taken as a composed stereo eye;
     * every other path draws the left eye alone, and the raster walks
     * the right eye again as before. */
    unsigned last = s_eyeMarked ? s_eyeBatches : s_batchCount;
    bool bothEyes = s_eyeMarked && gcFrame && gc_taken_eye() == 0;
    if (s_eyeMarked && !bothEyes) ++s_onePassDeclined;
    s_eyeMarked = false;
    s_eyesDone = false;
    if (last <= first) {
        s_refusal = PBW2_GPU_REFUSE_NO_BATCHES;
        return false;
    }
    /* The ordinary DS viewport has its own smaller target. Wide capture
     * uses a 320-wide viewport in the same allocation as native widescreen. */
    bool wide = s_renderWidth > WIDTH;
    if (wide && !ensure_wide()) {
        s_refusal = PBW2_GPU_REFUSE_WIDE_ALLOC;
        return false;
    }
    bool async = pica_async() && !s_forceSync;
    s_forceSync = false;
    /* Never queue over an unresolved frame. The raster resolves at the
     * top of every publish, so this is only a safety net. */
    if (async && s_pending.active && !PbW2_PicaResolvePending()) {
        s_refusal = PBW2_GPU_REFUSE_PENDING;
        return false;
    }
    if (!C3D_FrameBegin(0)) {
        s_refusal = PBW2_GPU_REFUSE_FRAME_BEGIN;
        return false;
    }
    gp_fenced();
    C3D_RenderTarget *target = gcFrame ? gc_held_target() : wide ? s_wideTarget : s_target;
    u32 *pixels = wide ? s_widePixels : s_pixels;
    unsigned stride = wide ? LCD_WIDTH : WIDTH;
    unsigned height = s_native ? LCD_HEIGHT : HEIGHT;
    unsigned targetHeight = wide ? LCD_HEIGHT : HEIGHT;
    GSPGPU_FlushDataCache(s_vertices, s_vertexCount * sizeof(*s_vertices));
    if (s_midPlanned && gcFrame && s_native && !bothEyes) {
        s_emittingMid = true;
        gc_emit_mid(gcFrame, target, clearColor, clearDepth, height, last);
        s_emittingMid = false;
    } else if (mid) {
        gc_emit_mid(gcFrame, target, clearColor, clearDepth, height, first);
    }
    s_midPlanned = false;
    emit_eye(target, clearColor, clearDepth, s_native ? LCD_WIDTH : s_renderWidth, height, first, last);
    bool rightFailed = false;
    if (gcFrame && gc_emit(gcFrame)) {
        if (bothEyes) {
            /* The right eye, in the same frame: the GPU runs the
             * command list in order, so its 3D layer draws into the
             * held texture after the left eye's composed picture has
             * been transferred out (as the 60 fps in-between picture
             * does before the real one), then composes into the same
             * set's right picture and queues the set. */
            gc_take_right_eye();
            emit_eye(target, clearColor, clearDepth, s_renderWidth, height, last, s_batchCount);
            if (gc_emit(gcFrame)) {
                s_eyesDone = true;
                ++s_onePassFrames;
            } else {
                rightFailed = true;
            }
        }
        /* No readback: the frame's picture is the composed set, DONE
         * at the next fence; the raster publishes it as a GPU-composed
         * frame (PbW2_PicaTakeGcFinish). */
        gp_emit();
        C3D_FrameEnd(GX_CMDLIST_FLUSH);
        /* A stereo left eye: the right eye's walk refills the vertex
         * arena and the pass target, so wait for this pass first (the
         * CPU stereo path force-syncs each eye the same way). A
         * one-pass pair queued both eyes, so there is nothing to wait
         * for. */
        if (!gc_stereo_left_wait()) {
            s_refusal = PBW2_GPU_REFUSE_FRAME_BEGIN;
            return false;
        }
        if (rightFailed) {
            /* Never happens (the right eye reuses the left eye's set),
             * but a half-built pair must not publish. */
            PbW2_PicaGcStereoCancel();
            s_refusal = PBW2_GPU_REFUSE_FRAME_BEGIN;
            return false;
        }
        gc_note_finish();
        finish_stats(svcGetSystemTick() - start, 0, 0);
        return true;
    }
    /* Wide non-native frames draw only HEIGHT of the wide target's
     * LCD_HEIGHT rows; with the vertical flip the image occupies the
     * last height rows of the full transfer block, and convert_frame
     * only ever reads those rows. Transfer just them: the source
     * offset is a whole number of tile rows (the framebuffer's tile
     * row is stride*8 pixels, so (targetHeight-height)*stride lands
     * exactly on a tile boundary) and the flip is relative to the
     * transferred block, so the output rows are identical to the
     * first height rows of the full transfer -- 48 fewer rows of GPU
     * copy and FCRAM writes on every wide field frame. Pixel-identical
     * in the emulator A/B (readback-perf.md). The diagnostics'
     * readback split shows the fence saving. */
    u32 *srcBuf = (u32 *)target->frameBuf.colorBuf;
    u32 dims = GX_BUFFER_DIM(stride, targetHeight);
    if (wide && targetHeight > height) {
        srcBuf += (targetHeight - height) * stride;
        dims = GX_BUFFER_DIM(stride, height);
    }
    u32 flags = GX_TRANSFER_FLIP_VERT(1) | GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8)
                | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGBA8);
    /* Vertex and texture writes are flushed where they are made. Flush
     * only the command list here, then enqueue the readback after it. */
    C3D_FrameSplit(GX_CMDLIST_FLUSH);
    GX_DisplayTransfer(srcBuf, dims, pixels, dims, flags);
    gp_emit();
    C3D_FrameEnd(GX_CMDLIST_FLUSH);
    unsigned outputWidth = s_native ? LCD_WIDTH : s_renderWidth;
    if (async) {
        /* Queue only: the fence + convert run at the next publish's
         * resolve, after a full frame of game update has given the GPU
         * time to finish. The draw + transfer wait leaves the game
         * thread's serial path — that is the entire saving. */
        s_pending = (PicaPending){true, false, pixels, NULL, stride, height, outputWidth, s_renderWidth,
                                  s_native, s_centreAlpha, s_nativeAlpha, NULL, svcGetSystemTick() - start};
        s_pending.nativeFine = s_native ? s_nativeFine : NULL;
        s_pending.unitScale = s_nativeUnit;
        return true;
    }
    /* Beginning the next frame waits for its predecessor, including the transfer. */
    uint64_t fenceStart = svcGetSystemTick();
    if (!C3D_FrameBegin(0)) {
        s_refusal = PBW2_GPU_REFUSE_FRAME_BEGIN;
        return false;
    }
    gp_fenced();
    C3D_FrameEnd(GX_CMDLIST_FLUSH);
    uint64_t fenceTicks = svcGetSystemTick() - fenceStart;
    uint64_t invalidateStart = svcGetSystemTick();
    GSPGPU_InvalidateDataCache(pixels, stride * height * sizeof(*pixels));
    s_invalidateTicks += svcGetSystemTick() - invalidateStart;
    convert_frame(pixels, stride, height, outputWidth, s_renderWidth, s_native, result, s_centreAlpha, s_nativeAlpha,
                  s_native ? s_nativeFine : NULL, s_nativeUnit);
    s_fenceTicks += fenceTicks;
    s_convertTicks += svcGetSystemTick() - fenceStart - fenceTicks;
    ++s_splitCount;
    finish_stats(svcGetSystemTick() - start, 0, 0);
    return true;
}

/* Stereo pair-async: the left eye's finish becomes a stage, not a
 * submission. Nothing is drawn yet — the batches and vertices stay
 * in the shared arena and the right eye's walk appends after them.
 * Returns false when the pair cannot be staged (no batches, pair
 * buffers missing, async revoked, or a previous frame still in
 * flight and unresolvable); the caller then degrades to the
 * force-sync stereo path, and the next PbW2_PicaBegin abandons the
 * arena state staged here. Wide frames (renderWidth > WIDTH: the
 * 320-wide battles and field under wide_field) stage against the
 * wide targets; their right-eye buffers are allocated here, on
 * first use, so every failure still happens before any GPU
 * submission. The native frame never stages: it is flat-only. */
bool PbW2_PicaStagePairLeft(uint32_t clearColor, float clearDepth, uint16_t *result) {
    if (s_pairStage.staged) {
        s_pairFail = PBW2_PAIR_FAIL_STAGED;
        return false;
    }
    if (!s_batchCount) {
        s_pairFail = PBW2_PAIR_FAIL_NO_BATCHES;
        return false;
    }
    if (s_native) {
        s_pairFail = PBW2_PAIR_FAIL_NATIVE;
        return false;
    }
    if (s_renderWidth > WIDTH) {
        if (s_renderWidth > LCD_WIDTH) {
            s_pairFail = PBW2_PAIR_FAIL_NO_PAIRBUF;
            return false;
        }
        if (!ensure_wide() || !wide_pair_ready()) {
            s_pairFail = PBW2_PAIR_FAIL_WIDE_ALLOC;
            return false;
        }
    } else {
        if (s_renderWidth != WIDTH) {
            s_pairFail = PBW2_PAIR_FAIL_NO_PAIRBUF;
            return false;
        }
        if (!s_targetRight || !s_pixelsRight) {
            s_pairFail = PBW2_PAIR_FAIL_NO_PAIRBUF;
            return false;
        }
    }
    if (!pica_async() || s_forceSync) {
        s_pairFail = PBW2_PAIR_FAIL_ASYNC_OFF;
        return false;
    }
    /* Same safety net as PbW2_PicaFinish: never stage over an
     * unresolved frame. The raster resolves at the top of every
     * publish, so this only fires on a fence failure there. */
    if (s_pending.active && !PbW2_PicaResolvePending()) {
        s_pairFail = PBW2_PAIR_FAIL_PENDING;
        return false;
    }
    s_pairFail = PBW2_PAIR_FAIL_NONE;
    s_pairStage = (PicaPairStage){true, s_batchCount, clearColor, clearDepth, result,
                                  s_centreAlpha, s_renderWidth, s_renderWidth, svcGetSystemTick()};
    return true;
}

/* The right eye's begin: continues the staged pair's arena and batch
 * table instead of resetting them (and does not advance the texture
 * cache's frame stamp — both eyes are one game frame). The first
 * triangle submitted after this call always opens a fresh batch. */
bool PbW2_PicaBeginPairRight(unsigned alphaRef) {
    if (!s_pairStage.staged) {
        s_pairFail = PBW2_PAIR_FAIL_NOT_STAGED;
        return false;
    }
    if (!PbW2_PicaEnabled()) return false;
    set_alpha_ref(alphaRef);
    s_pairForceNewBatch = true;
    return true;
}

/* Submits the staged pair as ONE command list — left eye into its
 * target and readback buffer, right eye into its own, one FrameEnd —
 * and queues the pair as a single pending unit (or, if async was
 * revoked between the eyes, fences and converts both eyes on the
 * spot, exactly as two sync finishes would have). Every failure
 * return happens before any GPU submission, so the caller can safely
 * degrade to re-rendering both eyes on the force-sync path. */
bool PbW2_PicaFinishPairRight(uint32_t clearColor, float clearDepth, uint16_t *result) {
    /* Exit park point (round 2): same reasoning as PbW2_PicaFinish —
     * the stereo pair's finish enters the same C3D fences. */
    Pbw2_HostParkPoint();
    if (!s_pairStage.staged) {
        s_pairFail = PBW2_PAIR_FAIL_NOT_STAGED;
        return false;
    }
    uint64_t start = s_pairStage.start;
    bool async = pica_async() && !s_forceSync;
    s_forceSync = false;
    if (async && s_pending.active && !PbW2_PicaResolvePending()) {
        s_pairFail = PBW2_PAIR_FAIL_PENDING;
        s_pairStage.staged = false;
        return false;
    }
    if (!C3D_FrameBegin(0)) {
        s_pairFail = PBW2_PAIR_FAIL_FRAME_BEGIN;
        s_pairStage.staged = false;
        return false;
    }
    gp_fenced();
    GSPGPU_FlushDataCache(s_vertices, s_vertexCount * sizeof(*s_vertices));
    /* Wide pairs draw into the wide targets (LCD_HEIGHT tall, of
     * which only HEIGHT rows are drawn) and transfer just the drawn
     * rows, with the same tile-row trim as PbW2_PicaFinish's wide
     * path; WIDTH pairs use the 256-wide targets as before. */
    bool wide = s_pairStage.renderWidth > WIDTH;
    unsigned stride = wide ? LCD_WIDTH : WIDTH;
    C3D_RenderTarget *targetL = wide ? s_wideTarget : s_target;
    C3D_RenderTarget *targetR = wide ? s_wideTargetRight : s_targetRight;
    u32 *pixelsL = wide ? s_widePixels : s_pixels;
    u32 *pixelsR = wide ? s_widePixelsRight : s_pixelsRight;
    u32 *srcL = (u32 *)targetL->frameBuf.colorBuf;
    u32 *srcR = (u32 *)targetR->frameBuf.colorBuf;
    if (wide) {
        srcL += (LCD_HEIGHT - HEIGHT) * LCD_WIDTH;
        srcR += (LCD_HEIGHT - HEIGHT) * LCD_WIDTH;
    }
    u32 dims = GX_BUFFER_DIM(stride, HEIGHT);
    u32 flags = GX_TRANSFER_FLIP_VERT(1) | GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8)
                | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGBA8);
    emit_eye(targetL, s_pairStage.clearColor, s_pairStage.clearDepth,
             s_pairStage.renderWidth, HEIGHT, 0, s_pairStage.batchSplit);
    C3D_FrameSplit(GX_CMDLIST_FLUSH);
    GX_DisplayTransfer(srcL, dims, pixelsL, dims, flags);
    emit_eye(targetR, clearColor, clearDepth, s_renderWidth, HEIGHT,
             s_pairStage.batchSplit, s_batchCount);
    C3D_FrameSplit(GX_CMDLIST_FLUSH);
    GX_DisplayTransfer(srcR, dims, pixelsR, dims, flags);
    gp_emit();
    C3D_FrameEnd(GX_CMDLIST_FLUSH);
    if (async) {
        /* Queue only: one fence at the next publish's resolve covers
         * both eyes' draws and transfers, and both converts run
         * there — the pair reaches the screen one publish late,
         * together, or not at all. */
        s_pending = (PicaPending){true, true, pixelsL, pixelsR, stride, HEIGHT,
                                  s_pairStage.outputWidth, s_pairStage.renderWidth, NULL,
                                  s_pairStage.centreAlpha, NULL, s_centreAlpha,
                                  svcGetSystemTick() - start};
        s_pairStage.staged = false;
        ++s_pairQueued;
        static bool pairReported;
        if (!pairReported) {
            pairReported = true;
            Log_Line("GPU", "stereo pair async engaged: both eyes in one submission, one fence");
        }
        if (wide) {
            static bool widePairReported;
            if (!widePairReported) {
                widePairReported = true;
                Log_Line("GPU", "stereo pair async engaged (wide): %u-wide eyes queued as one pending pair",
                         s_pairStage.renderWidth);
            }
        }
        return true;
    }
    /* Beginning the next frame waits for its predecessor, including the transfers. */
    if (!C3D_FrameBegin(0)) {
        s_pairFail = PBW2_PAIR_FAIL_FRAME_BEGIN;
        s_pairStage.staged = false;
        return false;
    }
    gp_fenced();
    C3D_FrameEnd(GX_CMDLIST_FLUSH);
    GSPGPU_InvalidateDataCache(pixelsL, stride * HEIGHT * sizeof(*pixelsL));
    convert_frame(pixelsL, stride, HEIGHT, s_pairStage.outputWidth, s_pairStage.renderWidth,
                  NULL, s_pairStage.result, s_pairStage.centreAlpha, NULL, NULL, false);
    GSPGPU_InvalidateDataCache(pixelsR, stride * HEIGHT * sizeof(*pixelsR));
    convert_frame(pixelsR, stride, HEIGHT, s_renderWidth, s_renderWidth,
                  NULL, result, s_centreAlpha, NULL, NULL, false);
    s_pairStage.staged = false;
    finish_stats(svcGetSystemTick() - start, 0, 0);
    return true;
}

/* ---- GPU compositor (grok/mega-perf-4 stage 1, grok/mega-perf-5 stage 2) ----
 *
 * Draws the DS 2D layers the way SoulSilver's gpucomp.c does: decoded
 * 8x8 tiles in one atlas texture and one textured quad per visible
 * tile cell (gc_atlas.c builds both), over the backdrop, with texel 0
 * discarded by the alpha test. The atlas holds the compose path's
 * RGB565 values expanded by bit replication into RGBA8, the texture
 * environment replaces and blending is off, so a truncating RGBA8 ->
 * RGB565 conversion undoes the replication exactly.
 *
 * Stage 1 (PbW2_PicaGcCompose): a 256x192 test pass, read back and
 * compared against compose_text_bg (test-g3).
 *
 * Stage 2 (PbW2_PicaArmGc + PbW2_PicaFinish): a native wide field
 * frame (400x240 3D layer) composed and presented without the CPU.
 * Inside the game thread's own C3D frame:
 *   1. The 3D layer renders into a 512x256 RGBA8 VRAM texture (a render
 *      target made from it, with its own depth/stencil) through a
 *      400x240 viewport instead of into the wide target - the 3D layer
 *      as a texture, no readback. (A GX_TextureCopy of the wide target
 *      was tried first: Azahar scrambles it, so it cannot be verified
 *      off hardware; render-to-texture is the standard citro3d path.)
 *   2. Into a 240x400 RGBA8 target (the LCD's rotated layout, as the
 *      gpu_present lane): clear to the backdrop; the quads behind BG0,
 *      scaled 5/4 into the 320x240 centre; the 3D texture 1:1 over the
 *      whole 400x240 (alpha test > 3, premultiplied "over" blend); the
 *      quads in front. The 40-pixel margins get only the backdrop and
 *      the 3D layer, like compose_engine's native loop.
 *   3. A display transfer of that target into a linear RGB5A1 output
 *      laid out like a top framebuffer. RGB5A1 keeps the five bits per
 *      channel the CPU path keeps (it converts the 3D layer RGBA8 ->
 *      RGB555 -> RGB565 with green's low bit clear); the present
 *      thread widens it to RGB565 while copying it to the framebuffer
 *      (PbW2_GcAcquire / Present), which is the whole present cost.
 * The frame skips the 3D readback transfer and its CPU conversion
 * and the present skips the CPU compose of the main engine
 * and its native-frame loop.
 *
 * Exactness: quad edges sit 1/16 pixel before the 5/4-scaled DS edges,
 * so no pixel centre lies on an edge (scaled edges fall on quarter
 * pixels) and each output pixel is covered by the quad of the DS pixel
 * (8x+4)/10 maps it to - the CPU loop's nearest map. Texture
 * coordinates sample 0.1 DS pixel past that point, so a pixel centre
 * that maps exactly onto a texel edge (every fifth one) picks the CPU
 * map's texel with 0.1 texel of margin. The 3D texture is sampled 1:1
 * at texel centres. Partial 3D alpha (4..254: translucent polygons)
 * is blended by the GPU in 8 bits per channel where the CPU path
 * blends in RGB565 (PbW2_G3Over): those pixels can differ by a level;
 * test-g3 measures it separately ("blending stage").
 *
 * Ownership: the game thread does all of the above; the present thread
 * only reads finished outputs. Three output sets: the game thread
 * writes a set that is neither queued, nor the newest finished one,
 * nor the one the present is reading (a Dekker handshake on
 * reading/state). A set is DONE when the frame it rode in is fenced
 * (gp_fenced at the next C3D_FrameBegin, or the idle frame).
 *
 * State: the pass overwrites only render state emit_eye re-writes per
 * eye (as gp_emit), plus the scissor, which it disables again. Memory,
 * allocated on first use behind a budget gate like gpu_present's:
 * atlas 256 KiB + vertices ~384 KiB + three outputs 562.5 KiB linear,
 * 3D texture 512 KiB + its depth 512 KiB + target 375 KiB VRAM. */
enum {
    /* + the 3D layer's quad, the OBJ-window quads and up to 8 window
     * rectangles (grok/mega-perf-10) */
    GC_PASS_QUADS = GC_FRAME_QUADS + GC_3D_QUADS_MAX + GC_WINDOW_OBJ_QUADS + 8,
    GC_ATLAS_DIM = 256,
    /* Three sets; a fourth is allocated the first time the 60 fps
     * field draws an in-between picture (gcr_extra_ensure). */
    GCR_BASE_SETS = 3,
    GCR_SETS = 4,
    GCR_FB_W = 240,
    GCR_FB_H = 400,
    GC_HELD_W = 512,
    GC_HELD_H = 256,
};
enum { GCR_FREE = 0, GCR_QUEUED, GCR_DONE, GCR_MID };
static struct {
    bool init, failed;
    C3D_Tex atlas;
    float *verts; /* x, y, s, t per vertex, six per quad */
    /* stage 1 test pass only */
    C3D_RenderTarget *target;
    u32 *pixels;
} s_gc;

static struct {
    int ready; /* 0 not tried, 1 allocated, -1 declined or failed (game thread) */
    C3D_Tex held;               /* the 3D layer: a native gc frame renders into it */
    bool heldInit;
    C3D_RenderTarget *heldTarget; /* held as a render target (+ its depth/stencil) */
    C3D_RenderTarget *target;
    int claimed;                /* set chosen when the frame was taken, -1 none */
    struct {
        u16 *out;
        int state;
        uint32_t seq;
        u16 bright; /* the frame's MASTER_BRIGHT, for the present */
        bool text;  /* the frame shows sharp-text glyph tiles */
        /* The bottom screen (GcFrame.bottom): 240x320 RGB5A1 in
         * bottom-framebuffer layout, written by the same frame. */
        u16 *bottomOut, *bottomUnder;
        bool resolveBottom;
        u8 bottomEva, bottomEvb;
        bool hasBottom;
        u16 bottomBright;
        /* Stereo (gpu_compose_stereo): the right eye's picture, same
         * layout as out (out holds the left eye). */
        u16 *outRight;
        bool stereo;
        bool mid; /* halfway picture still eligible across the current scene */
    } set[GCR_SETS];
    int queued;  /* set riding in the open or last unfenced frame */
    int queuedMid; /* the in-between set riding with it, -1 none */
    int reading; /* set the present thread is reading */
    uint32_t seq;
    uint32_t shownSeq; /* the last set the present acquired (present thread) */
    bool extraFailed;
    const GcFrame *armed;
    /* Stereo: the eye the armed frame is for (-1 flat), the eye the
     * running finish took, and the set a composed left eye left for
     * the right eye (-1 none). stereoReady as ready, for outRight. */
    int armedEye, takenEye, stereoSet, stereoReady;
    bool lastFinishGc;
    unsigned emitted, fenced, recomposed, refused;
} s_gcr = { .queued = -1, .queuedMid = -1, .reading = -1, .claimed = -1, .armedEye = -1, .takenEye = -1,
            .stereoSet = -1 };

/* The bottom screen's pass (setting gpu_compose_bottom): its own atlas
 * and vertices (the top pass's are still queued when it is built) and
 * a 240x320 target in the bottom LCD's rotated layout. Allocated on
 * first use behind its own budget gate; game thread only. */
enum { GCB_FB_H = 320 };
static struct {
    int ready; /* 0 not tried, 1 allocated, -1 declined or failed */
    C3D_Tex atlas;
    bool atlasInit;
    float *verts;
    C3D_RenderTarget *target;
} s_gcb;

static C3D_RenderTarget *gc_held_target(void) {
    return s_gcr.heldTarget;
}

static int gc_queued(void) {
    return s_gcr.queued;
}

static int gc_taken_eye(void) {
    return s_gcr.takenEye;
}

/* Slider-up 3D in one pass: after a composed left eye, the same
 * finish composes the right eye into the set the left eye left. */
static void gc_take_right_eye(void) {
    s_gcr.takenEye = 1;
    s_gcr.claimed = s_gcr.stereoSet;
}

static void gc_note_finish(void) {
    /* A stereo left eye is not a finished frame until its right eye. */
    if (s_gcr.stereoSet < 0) s_gcr.lastFinishGc = true;
}

/* After a composed stereo left eye's FrameEnd: wait for that frame
 * (FrameBegin waits for its predecessor, as the sync readback path
 * relies on). No-op for any other finish. */
static bool gc_stereo_left_wait(void) {
    if (s_gcr.stereoSet < 0) return true;
    if (!C3D_FrameBegin(0)) {
        PbW2_PicaGcStereoCancel();
        return false;
    }
    gp_fenced();
    C3D_FrameEnd(GX_CMDLIST_FLUSH);
    return true;
}

/* Retire both completed and in-flight halfway pictures. Leave ownership
 * and GPU fences alone: a reader may still be copying one of these. */
void PbW2_PicaDiscardMid(void) {
    for (int i = 0; i < GCR_SETS; ++i)
        __atomic_store_n(&s_gcr.set[i].mid, false, __ATOMIC_RELEASE);
}

static void gc_fenced(void) {
    int mid = s_gcr.queuedMid;
    if (mid >= 0) {
        /* An interrupted pair must never promote a halfway picture to
         * the newest real frame. Publish the real frame last. */
        if (s_gcr.queued == mid) s_gcr.queued = -1;
        bool paired = s_gcr.queued >= 0 && !s_gcr.set[s_gcr.queued].stereo;
        __atomic_store_n(&s_gcr.set[mid].state, paired ? GCR_MID : GCR_FREE, __ATOMIC_RELEASE);
    }
    s_gcr.queuedMid = -1;
    if (s_gcr.queued < 0) return;
    __atomic_store_n(&s_gcr.set[s_gcr.queued].state, GCR_DONE, __ATOMIC_RELEASE);
    s_gcr.queued = -1;
    ++s_gcr.fenced;
}

static void gc_abandon(void) {
    if (s_gcr.queuedMid >= 0) __atomic_store_n(&s_gcr.set[s_gcr.queuedMid].state, GCR_FREE, __ATOMIC_RELEASE);
    s_gcr.queuedMid = -1;
    if (s_gcr.queued < 0) return;
    __atomic_store_n(&s_gcr.set[s_gcr.queued].state, GCR_FREE, __ATOMIC_RELEASE);
    s_gcr.queued = -1;
}

static void gc_core_free(void) {
    if (!s_gc.init) return;
    C3D_TexDelete(&s_gc.atlas);
    if (s_gc.verts) linearFree(s_gc.verts);
    s_gc.verts = NULL;
    s_gc.init = false;
}

static void gcb_free(bool deleteTarget) {
    for (unsigned i = 0; i < GCR_SETS; ++i) {
        if (s_gcr.set[i].bottomOut) linearFree(s_gcr.set[i].bottomOut);
        s_gcr.set[i].bottomOut = NULL;
        if (s_gcr.set[i].bottomUnder) linearFree(s_gcr.set[i].bottomUnder);
        s_gcr.set[i].bottomUnder = NULL;
        s_gcr.set[i].hasBottom = false;
    }
    if (s_gcb.target && deleteTarget) C3D_RenderTargetDelete(s_gcb.target);
    s_gcb.target = NULL;
    if (s_gcb.atlasInit) C3D_TexDelete(&s_gcb.atlas);
    s_gcb.atlasInit = false;
    if (s_gcb.verts) linearFree(s_gcb.verts);
    s_gcb.verts = NULL;
}

static void gc_pass_free(bool deleteTarget) {
    if (s_gc.target && deleteTarget) C3D_RenderTargetDelete(s_gc.target);
    s_gc.target = NULL;
    if (s_gc.pixels) linearFree(s_gc.pixels);
    s_gc.pixels = NULL;
    for (unsigned i = 0; i < GCR_SETS; ++i) {
        if (s_gcr.set[i].out) linearFree(s_gcr.set[i].out);
        s_gcr.set[i].out = NULL;
        if (s_gcr.set[i].outRight) linearFree(s_gcr.set[i].outRight);
        s_gcr.set[i].outRight = NULL;
        s_gcr.set[i].stereo = false;
    }
    s_gcr.stereoSet = -1;
    if (s_gcr.stereoReady == 1) s_gcr.stereoReady = 0;
    if (s_gcr.heldTarget && deleteTarget) C3D_RenderTargetDelete(s_gcr.heldTarget);
    s_gcr.heldTarget = NULL;
    if (s_gcr.heldInit) C3D_TexDelete(&s_gcr.held);
    s_gcr.heldInit = false;
    if (s_gcr.target && deleteTarget) C3D_RenderTargetDelete(s_gcr.target);
    s_gcr.target = NULL;
    s_gcr.queued = s_gcr.queuedMid = -1;
    s_gcr.extraFailed = false;
    if (s_gcr.ready == 1) s_gcr.ready = 0;
    gcb_free(deleteTarget);
    if (s_gcb.ready == 1) s_gcb.ready = 0;
    gc_core_free();
}

/* The atlas and vertex buffer, shared by both stages. */
static bool gc_core_init(void) {
    if (s_gc.init) return true;
    if (s_gc.failed || !s_ready) return false;
    s_gc.verts = linearAlloc(GC_PASS_QUADS * 6 * 4 * sizeof(float));
    if (s_gc.verts && C3D_TexInit(&s_gc.atlas, GC_ATLAS_DIM, GC_ATLAS_DIM, GPU_RGBA8)) {
        C3D_TexSetFilter(&s_gc.atlas, GPU_NEAREST, GPU_NEAREST);
        C3D_TexSetWrap(&s_gc.atlas, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
        s_gc.init = true;
        return true;
    }
    /* C3D_TexDelete on a failed init is not safe: free by hand. */
    if (s_gc.verts) linearFree(s_gc.verts);
    s_gc.verts = NULL;
    s_gc.failed = true;
    Log_Line("GPUC", "compose pass: allocation failed (linear free %u KiB)", (unsigned)(linearSpaceFree() / 1024));
    return false;
}

static bool gc_pass_init(void) {
    if (!gc_core_init()) return false;
    if (s_gc.target) return true;
    s_gc.pixels = linearAlloc(WIDTH * HEIGHT * sizeof(u32));
    if (s_gc.pixels) s_gc.target = C3D_RenderTargetCreate(WIDTH, HEIGHT, GPU_RB_RGBA8, -1);
    if (!s_gc.target) {
        if (s_gc.pixels) linearFree(s_gc.pixels);
        s_gc.pixels = NULL;
        Log_Line("GPUC", "compose test pass: allocation failed");
        return false;
    }
    return true;
}

static u32 gc_rgba(u16 c, bool opaque) {
    unsigned r = c >> 11, g = (c >> 5) & 63, b = c & 31;
    return ((r << 3 | r >> 2) << 24) | ((g << 2 | g >> 4) << 16) | ((b << 3 | b >> 2) << 8) | (opaque ? 255u : 0u);
}

/* Atlas slot s is the 8x8 texel block (s % 32, s / 32) in DS texel
 * order (t = row / 256, rows downward), stored in the tile layout
 * PbW2_PicaUpload's walk writes: block rows from the bottom, Morton
 * order inside a block, each block row flipped. */
static void gc_fill_atlas(const GcAtlas *atlas, C3D_Tex *tex) {
    static u8 s_morton[64];
    if (!s_morton[1]) {
        for (unsigned m = 0; m < 64; ++m) {
            unsigned dx = (m & 1) | ((m >> 1) & 2) | ((m >> 2) & 4);
            unsigned dy = ((m >> 1) & 1) | ((m >> 2) & 2) | ((m >> 3) & 4);
            s_morton[m] = (u8)((7 - dy) * 8 + dx);
        }
    }
    u32 *data = tex->data;
    for (unsigned slot = 0; slot < atlas->used; ++slot) {
        const GcTile *tile = &atlas->tiles[slot];
        unsigned bx = slot % (GC_ATLAS_DIM / 8), by = slot / (GC_ATLAS_DIM / 8);
        u32 *block = data + ((GC_ATLAS_DIM / 8 - 1 - by) * (GC_ATLAS_DIM / 8) + bx) * 64;
        for (unsigned m = 0; m < 64; ++m) {
            unsigned i = s_morton[m];
            block[m] = gc_rgba(tile->texel[i], (tile->opaque >> i) & 1);
        }
    }
    /* Slot rows fill the texture from its end (block row 31 first). */
    if (atlas->used) {
        unsigned rows = (atlas->used + 31) / 32;
        size_t first = (size_t)(GC_ATLAS_DIM / 8 - rows) * (GC_ATLAS_DIM / 8) * 64;
        GSPGPU_FlushDataCache(data + first, (size_t)rows * (GC_ATLAS_DIM / 8) * 64 * sizeof(u32));
    }
}

static void gc_quad_uv(const GcQuad *quad, float *u0, float *u1, float *t0, float *t1) {
    const float inv = 1.0f / GC_ATLAS_DIM;
    unsigned slot = quad->slot;
    *u0 = (float)((slot % 32) * 8 + (quad->hflip ? 8 : 0)) * inv;
    *u1 = (float)((slot % 32) * 8 + (quad->hflip ? 0 : 8)) * inv;
    *t0 = (float)((slot / 32) * 8 + (quad->vflip ? 8 : 0)) * inv;
    *t1 = (float)((slot / 32) * 8 + (quad->vflip ? 0 : 8)) * inv;
}

static void gc_bind_pass_state_verts(const float *verts) {
    C3D_BindProgram(&s_program);
    C3D_AttrInfo *attrs = C3D_GetAttrInfo();
    AttrInfo_Init(attrs);
    AttrInfo_AddLoader(attrs, 0, GPU_FLOAT, 2);
    AttrInfo_AddLoader(attrs, 1, GPU_FLOAT, 2);
    AttrInfo_AddFixed(attrs, 2);
    C3D_FixedAttribSet(2, 1.0f, 1.0f, 1.0f, 1.0f);
    C3D_BufInfo *buffers = C3D_GetBufInfo();
    BufInfo_Init(buffers);
    BufInfo_Add(buffers, verts, 4 * sizeof(float), 2, 0x10);
    C3D_CullFace(GPU_CULL_NONE);
    C3D_StencilTest(false, GPU_ALWAYS, 0, 0, 0);
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_AlphaTest(true, GPU_GREATER, 0);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    for (unsigned i = 1; i < 6; ++i) C3D_TexEnvInit(C3D_GetTexEnv(i));
    C3D_TexEnv *env = C3D_GetTexEnv(0);
    C3D_TexEnvInit(env);
    C3D_TexEnvSrc(env, C3D_Both, GPU_TEXTURE0, 0, 0);
    C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
}

static void gc_bind_pass_state(void) {
    gc_bind_pass_state_verts(s_gc.verts);
}

bool PbW2_PicaGcCompose(const GcAtlas *atlas, const GcQuad *quads, unsigned count, uint16_t backdrop,
                        uint16_t *out) {
    if (count > GC_PASS_QUADS || atlas->used > (GC_ATLAS_DIM / 8) * (GC_ATLAS_DIM / 8)) return false;
    if (s_pending.active || s_pairStage.staged) return false;
    if (!gc_pass_init()) return false;
    gc_fill_atlas(atlas, &s_gc.atlas);
    float *v = s_gc.verts;
    for (unsigned q = 0; q < count; ++q) {
        const GcQuad *quad = &quads[q];
        float u0, u1, t0, t1;
        gc_quad_uv(quad, &u0, &u1, &t0, &t1);
        /* Clip space as the 3D layer's: x / 128 - 1, y / 96 - 1 (DS
         * rows downward; the flipped readback restores the order). */
        float x0 = quad->x / 128.0f - 1.0f, x1 = (quad->x + 8) / 128.0f - 1.0f;
        float y0 = quad->y / 96.0f - 1.0f, y1 = (quad->y + 8) / 96.0f - 1.0f;
        const float corner[6][4] = {
            {x0, y0, u0, t0}, {x1, y0, u1, t0}, {x0, y1, u0, t1},
            {x0, y1, u0, t1}, {x1, y0, u1, t0}, {x1, y1, u1, t1},
        };
        memcpy(v, corner, sizeof corner);
        v += 24;
    }
    GSPGPU_FlushDataCache(s_gc.verts, count * 6 * 4 * sizeof(float));
    if (!C3D_FrameBegin(0)) return false;
    gp_fenced();
    u32 clear = gc_rgba(backdrop, true);
    C3D_RenderTargetClear(s_gc.target, C3D_CLEAR_COLOR, clear, 0);
    C3D_FrameDrawOn(s_gc.target);
    C3D_SetViewport(0, 0, WIDTH, HEIGHT);
    gc_bind_pass_state();
    C3D_TexBind(0, &s_gc.atlas);
    if (count) C3D_DrawArrays(GPU_TRIANGLES, 0, count * 6);
    C3D_FrameSplit(GX_CMDLIST_FLUSH);
    u32 dims = GX_BUFFER_DIM(WIDTH, HEIGHT);
    GX_DisplayTransfer((u32 *)s_gc.target->frameBuf.colorBuf, dims, s_gc.pixels, dims,
                       GX_TRANSFER_FLIP_VERT(1) | GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) |
                           GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGBA8));
    C3D_FrameEnd(GX_CMDLIST_FLUSH);
    /* The next frame's begin waits for this one, transfer included. */
    if (!C3D_FrameBegin(0)) return false;
    gp_fenced();
    C3D_FrameEnd(GX_CMDLIST_FLUSH);
    GSPGPU_InvalidateDataCache(s_gc.pixels, WIDTH * HEIGHT * sizeof(u32));
    for (unsigned i = 0; i < WIDTH * HEIGHT; ++i) {
        u32 p = s_gc.pixels[i];
        out[i] = (u16)(((p >> 27) << 11) | (((p >> 18) & 63) << 5) | ((p >> 11) & 31));
    }
    return true;
}

/* ---- Stage 2 ---- */

/* Game thread, outside any frame. Budget gate as gp_ensure's: the
 * texture cache's unused budget, the wide buffers not yet allocated
 * and a 1 MiB margin must still fit in linear memory after the lane,
 * and the wide targets not yet created plus 512 KiB in VRAM. */
static bool gcr_ensure(void) {
    if (s_gcr.ready) return s_gcr.ready == 1;
    enum { WIDE_READBACK = LCD_WIDTH * LCD_HEIGHT * 4, WIDE_TARGET_VRAM = LCD_WIDTH * LCD_HEIGHT * 8 };
    size_t laneLinear = (size_t)GCR_BASE_SETS * GCR_FB_W * GCR_FB_H * sizeof(u16) +
                        (s_gc.init ? 0 : (size_t)GC_ATLAS_DIM * GC_ATLAS_DIM * 4 + (size_t)GC_PASS_QUADS * 96) +
                        64 * 1024;
    size_t laneVram = (size_t)GC_HELD_W * GC_HELD_H * 8 + (size_t)GCR_FB_W * GCR_FB_H * 4;
    size_t texReserve = s_cacheBytes < TEXTURE_CACHE_BYTES ? TEXTURE_CACHE_BYTES - s_cacheBytes : 0;
    size_t wideLinear = (s_widePixels ? 0 : WIDE_READBACK) +
                        (s_widePixelsRight || s_widePairUnavailable ? 0 : WIDE_READBACK);
    size_t wideVram = (s_wideTarget ? 0 : WIDE_TARGET_VRAM) +
                      (s_wideTargetRight || s_widePairUnavailable ? 0 : WIDE_TARGET_VRAM);
    size_t linFree = linearSpaceFree(), vramFree = vramSpaceFree();
    size_t linNeed = laneLinear + texReserve + wideLinear + 1024 * 1024;
    size_t vramNeed = laneVram + wideVram + 512 * 1024;
    if (linFree < linNeed || vramFree < vramNeed) {
        s_gcr.ready = -1;
        Log_Line("GPUC", "draw: declined, not enough memory beside the 3D path (linear free %u KiB, needs %u; "
                         "vram free %u KiB, needs %u); the CPU compositor carries on",
                 (unsigned)(linFree / 1024), (unsigned)(linNeed / 1024), (unsigned)(vramFree / 1024),
                 (unsigned)(vramNeed / 1024));
        return false;
    }
    unsigned before = (unsigned)(linFree / 1024);
    bool ok = gc_core_init();
    for (unsigned i = 0; i < GCR_BASE_SETS && ok; ++i) {
        s_gcr.set[i].out = linearAlloc(GCR_FB_W * GCR_FB_H * sizeof(u16));
        s_gcr.set[i].state = GCR_FREE;
        ok = s_gcr.set[i].out != NULL;
    }
    if (ok) ok = s_gcr.heldInit = C3D_TexInitVRAM(&s_gcr.held, GC_HELD_W, GC_HELD_H, GPU_RGBA8);
    if (ok) {
        s_gcr.heldTarget = C3D_RenderTargetCreateFromTex(&s_gcr.held, GPU_TEXFACE_2D, 0, GPU_RB_DEPTH24_STENCIL8);
        ok = s_gcr.heldTarget != NULL;
    }
    if (ok) {
        s_gcr.target = C3D_RenderTargetCreate(GCR_FB_W, GCR_FB_H, GPU_RB_RGBA8, -1);
        ok = s_gcr.target != NULL;
    }
    if (!ok) {
        for (unsigned i = 0; i < GCR_SETS; ++i) {
            if (s_gcr.set[i].out) linearFree(s_gcr.set[i].out);
            s_gcr.set[i].out = NULL;
        }
        if (s_gcr.target) C3D_RenderTargetDelete(s_gcr.target);
        s_gcr.target = NULL;
        if (s_gcr.heldTarget) C3D_RenderTargetDelete(s_gcr.heldTarget);
        s_gcr.heldTarget = NULL;
        if (s_gcr.heldInit) C3D_TexDelete(&s_gcr.held);
        s_gcr.heldInit = false;
        s_gcr.ready = -1;
        Log_Line("GPUC", "draw: allocation failed (linear free %u KiB); the CPU compositor carries on", before);
        return false;
    }
    C3D_TexSetFilter(&s_gcr.held, GPU_NEAREST, GPU_NEAREST);
    C3D_TexSetWrap(&s_gcr.held, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    s_gcr.queued = s_gcr.queuedMid = -1;
    __atomic_store_n(&s_gcr.reading, -1, __ATOMIC_SEQ_CST);
    s_gcr.ready = 1;
    Log_Line("GPUC", "draw: buffers allocated (linear free %u KiB -> %u KiB, vram free %u KiB)", before,
             (unsigned)(linearSpaceFree() / 1024), (unsigned)(vramSpaceFree() / 1024));
    return true;
}

/* Game thread, outside any frame, after gcr_ensure: the bottom pass's
 * buffers. The same budget terms as gcr_ensure's (the texture cache's
 * unused budget and a 1 MiB margin in linear, 512 KiB in VRAM); a
 * decline leaves the bottom on the CPU for the rest of the session. */
static bool gcb_ensure(void) {
    if (s_gcb.ready) return s_gcb.ready == 1;
    if (s_gcr.ready != 1) return false;
    size_t outBytes = (size_t)GCR_FB_W * GCB_FB_H * sizeof(u16);
    size_t laneLinear = (size_t)GCR_BASE_SETS * outBytes + (size_t)GC_ATLAS_DIM * GC_ATLAS_DIM * 4 +
                        (size_t)GC_FRAME_QUADS * 96 + 64 * 1024;
    size_t laneVram = (size_t)GCR_FB_W * GCB_FB_H * 4;
    size_t texReserve = s_cacheBytes < TEXTURE_CACHE_BYTES ? TEXTURE_CACHE_BYTES - s_cacheBytes : 0;
    size_t linFree = linearSpaceFree(), vramFree = vramSpaceFree();
    size_t linNeed = laneLinear + texReserve + 1024 * 1024, vramNeed = laneVram + 512 * 1024;
    if (linFree < linNeed || vramFree < vramNeed) {
        s_gcb.ready = -1;
        Log_Line("GPUC", "bottom: declined, not enough memory (linear free %u KiB, needs %u; vram free %u KiB, "
                         "needs %u); the bottom screen stays on the CPU compositor",
                 (unsigned)(linFree / 1024), (unsigned)(linNeed / 1024), (unsigned)(vramFree / 1024),
                 (unsigned)(vramNeed / 1024));
        return false;
    }
    unsigned before = (unsigned)(linFree / 1024);
    s_gcb.verts = linearAlloc((size_t)GC_FRAME_QUADS * 6 * 4 * sizeof(float));
    bool ok = s_gcb.verts != NULL;
    if (ok) ok = s_gcb.atlasInit = C3D_TexInit(&s_gcb.atlas, GC_ATLAS_DIM, GC_ATLAS_DIM, GPU_RGBA8);
    for (unsigned i = 0; i < GCR_SETS && ok; ++i) {
        if (!s_gcr.set[i].out) continue; /* the fourth set, not allocated yet */
        s_gcr.set[i].bottomOut = linearAlloc(outBytes);
        s_gcr.set[i].hasBottom = false;
        ok = s_gcr.set[i].bottomOut != NULL;
    }
    if (ok) {
        s_gcb.target = C3D_RenderTargetCreate(GCR_FB_W, GCB_FB_H, GPU_RB_RGBA8, -1);
        ok = s_gcb.target != NULL;
    }
    if (!ok) {
        gcb_free(true);
        s_gcb.ready = -1;
        Log_Line("GPUC", "bottom: allocation failed (linear free %u KiB); the bottom screen stays on the CPU "
                         "compositor", before);
        return false;
    }
    C3D_TexSetFilter(&s_gcb.atlas, GPU_NEAREST, GPU_NEAREST);
    C3D_TexSetWrap(&s_gcb.atlas, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    s_gcb.ready = 1;
    Log_Line("GPUC", "bottom: buffers allocated (linear free %u KiB -> %u KiB, vram free %u KiB)", before,
             (unsigned)(linearSpaceFree() / 1024), (unsigned)(vramSpaceFree() / 1024));
    return true;
}

/* Game thread, outside any frame, after gcr_ensure: the right-eye
 * pictures of a stereo set (setting gpu_compose_stereo), four times
 * 187.5 KiB linear, on first use. The same budget terms as
 * gcb_ensure's; a decline keeps stereo on the CPU for the session. */
static bool gcs_ensure(void) {
    if (s_gcr.stereoReady) return s_gcr.stereoReady == 1;
    if (s_gcr.ready != 1) return false;
    size_t outBytes = (size_t)GCR_FB_W * GCR_FB_H * sizeof(u16);
    size_t texReserve = s_cacheBytes < TEXTURE_CACHE_BYTES ? TEXTURE_CACHE_BYTES - s_cacheBytes : 0;
    size_t linFree = linearSpaceFree();
    size_t linNeed = (size_t)GCR_SETS * outBytes + texReserve + 1024 * 1024;
    if (linFree < linNeed) {
        s_gcr.stereoReady = -1;
        Log_Line("GPUC", "stereo: declined, not enough memory (linear free %u KiB, needs %u); the 3D slider stays "
                         "on the CPU compositor",
                 (unsigned)(linFree / 1024), (unsigned)(linNeed / 1024));
        return false;
    }
    bool ok = true;
    for (unsigned i = 0; i < GCR_SETS && ok; ++i) {
        s_gcr.set[i].outRight = linearAlloc(outBytes);
        ok = s_gcr.set[i].outRight != NULL;
    }
    if (!ok) {
        for (unsigned i = 0; i < GCR_SETS; ++i) {
            if (s_gcr.set[i].outRight) linearFree(s_gcr.set[i].outRight);
            s_gcr.set[i].outRight = NULL;
        }
        s_gcr.stereoReady = -1;
        Log_Line("GPUC", "stereo: allocation failed (linear free %u KiB); the 3D slider stays on the CPU compositor",
                 (unsigned)(linFree / 1024));
        return false;
    }
    s_gcr.stereoReady = 1;
    Log_Line("GPUC", "stereo: right-eye buffers allocated (linear free %u KiB -> %u KiB)", (unsigned)(linFree / 1024),
             (unsigned)(linearSpaceFree() / 1024));
    return true;
}

/* Inside the open frame, before the top pass: the bottom frame's
 * quads at 5/4 over the whole 240x320 target (landscape column 5/4 x,
 * the top pass's exact edge and sampling offsets), over the backdrop,
 * then its own output transfer into the set. No 3D layer or windows. */
static void gc_quad_vertices_on(const GcQuad *quad, float *v, float left, float fbH, bool unit);

static void gcb_transfer(u16 *out) {
    /* Flush before every hand-off, including the snapshot before the
     * first-target layer. See gc_emit_blend. */
    C3D_FrameSplit(GX_CMDLIST_FLUSH);
    GX_DisplayTransfer((u32 *)s_gcb.target->frameBuf.colorBuf, GX_BUFFER_DIM(GCR_FB_W, GCB_FB_H),
                       (u32 *)out, GX_BUFFER_DIM(GCR_FB_W, GCB_FB_H),
                       GX_TRANSFER_FLIP_VERT(1) | GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) |
                           GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB5A1));
}

/* Keep each snapshot with its own output set through stereo, halfway
 * pictures and repeated presents. An omitted bottom uses CPU composition. */
static bool gcb_snapshot(int set) {
    if (s_gcr.set[set].bottomUnder) return true;
    size_t bytes = (size_t)GCR_FB_W * GCB_FB_H * sizeof(u16);
    size_t reserve = s_cacheBytes < TEXTURE_CACHE_BYTES ? TEXTURE_CACHE_BYTES - s_cacheBytes : 0;
    if (linearSpaceFree() < bytes + reserve + LINEAR_HEADROOM) return false;
    s_gcr.set[set].bottomUnder = linearAlloc(bytes);
    return s_gcr.set[set].bottomUnder != NULL;
}

static void gc_emit_bottom(const GcFrame *bottom, int set) {
    s_gcr.set[set].hasBottom = false;
    if (!bottom || s_gcb.ready != 1 || !s_gcr.set[set].bottomOut || bottom->count > GC_FRAME_QUADS) return;
    s_gcr.set[set].resolveBottom = false;
    if (bottom->blend && !gcb_snapshot(set)) return;
    s_gcr.set[set].bottomBright = bottom->bright;
    gc_fill_atlas(&bottom->atlas, &s_gcb.atlas);
    float *v = s_gcb.verts;
    for (unsigned q = 0; q < bottom->count; ++q) {
        gc_quad_vertices_on(&bottom->quads[q], v, 0.0f, GCB_FB_H, false);
        v += 24;
    }
    if (bottom->count) GSPGPU_FlushDataCache(s_gcb.verts, bottom->count * 6 * 4 * sizeof(float));
    C3D_RenderTargetClear(s_gcb.target, C3D_CLEAR_COLOR, gc_rgba(bottom->backdrop,
                          !bottom->blend || bottom->backdropSecond), 0);
    C3D_FrameDrawOn(s_gcb.target);
    C3D_SetViewport(0, 0, GCR_FB_W, GCB_FB_H);
    gc_bind_pass_state_verts(s_gcb.verts);
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    C3D_TexBind(0, &s_gcb.atlas);
    if (!bottom->blend) {
        if (bottom->count) C3D_DrawArrays(GPU_TRIANGLES, 0, bottom->count * 6);
    } else {
        /* Before the single first target, alpha records second-target
         * membership. Take a snapshot, then tag first-target pixels
         * with zero and anything above them with one. Alpha testing
         * still rejects holes before the output alpha is written. */
        bool above = false;
        for (unsigned r = 0; r < bottom->runCount; ++r) {
            bool first = bottom->runs[r].first;
            if (first) {
                gcb_transfer(s_gcr.set[set].bottomUnder);
                above = true;
            }
            bool tag = above ? !first : bottom->runs[r].second;
            C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO,
                           tag ? GPU_ONE : GPU_ZERO, GPU_ZERO);
            C3D_DrawArrays(GPU_TRIANGLES, bottom->runs[r].start * 6, bottom->runs[r].count * 6);
        }
        s_gcr.set[set].resolveBottom = above;
        s_gcr.set[set].bottomEva = bottom->eva;
        s_gcr.set[set].bottomEvb = bottom->evb;
    }
    gcb_transfer(s_gcr.set[set].bottomOut);
    s_gcr.set[set].hasBottom = true;
}

static uint32_t gcr_seq(int i) {
    return __atomic_load_n(&s_gcr.set[i].seq, __ATOMIC_RELAXED);
}

static int gcr_newest_done(void) {
    int best = -1;
    for (int i = 0; i < GCR_SETS; ++i) {
        if (__atomic_load_n(&s_gcr.set[i].state, __ATOMIC_ACQUIRE) != GCR_DONE) continue;
        if (best < 0 || (int32_t)(gcr_seq(i) - gcr_seq(best)) > 0) best = i;
    }
    return best;
}

/* The two transfers of a pair are consecutive, including at uint32 wrap.
 * A newer real picture supersedes any older unshown midpoint. */
static bool gcr_unshown_mid(int i, int newest) {
    if (newest < 0 || __atomic_load_n(&s_gcr.set[i].state, __ATOMIC_ACQUIRE) != GCR_MID ||
        !__atomic_load_n(&s_gcr.set[i].mid, __ATOMIC_ACQUIRE)) return false;
    uint32_t seq = gcr_seq(i);
    return seq + 1u == gcr_seq(newest) &&
           (int32_t)(seq - __atomic_load_n(&s_gcr.shownSeq, __ATOMIC_ACQUIRE)) > 0;
}

/* Game thread: a set to write - not queued, not the newest finished
 * one (it stays showable), not the one the present is reading, not a
 * 60 fps field in-between picture still waiting for its refresh. */
static int gcr_claim(void) {
    int newest = gcr_newest_done();
    for (int i = 0; i < GCR_SETS; ++i) {
        if (i == newest || i == s_gcr.queued || i == s_gcr.queuedMid || i == s_gcr.claimed || i == s_gcr.stereoSet ||
            !s_gcr.set[i].out || gcr_unshown_mid(i, newest))
            continue;
        __atomic_store_n(&s_gcr.set[i].state, GCR_FREE, __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&s_gcr.reading, __ATOMIC_SEQ_CST) == i) continue;
        return i;
    }
    return -1;
}

/* Landscape (X, Y) on the 400x240 LCD -> the rotated target's clip
 * space: clip (1 - 2Y/240, 2X/400 - 1), so the output transfer lands
 * landscape column X at framebuffer column X (test-g3 checks it). */
static inline void gc_clip_on(float x, float y, float fbH, float *cx, float *cy) {
    *cx = 1.0f - 2.0f * y / GCR_FB_W;
    *cy = 2.0f * x / fbH - 1.0f;
}

static inline void gc_clip(float x, float y, float *cx, float *cy) {
    gc_clip_on(x, y, GCR_FB_H, cx, cy);
}

/* One atlas quad's six vertices, scaled 5/4 to landscape column
 * left + 5/4 x on a target fbH columns wide: the native centre of the
 * top (40, 400) or the whole bottom LCD (0, 320). */
static void gc_quad_vertices_on(const GcQuad *quad, float *v, float left, float fbH, bool unit) {
    const float scale = unit ? 1.0f : 1.25f, edge = 1.0f / 16.0f, bias = 0.1f / GC_ATLAS_DIM;
    float u0, u1, t0, t1;
    gc_quad_uv(quad, &u0, &u1, &t0, &t1);
    /* The sampling point runs 0.1 DS pixel ahead along each axis
     * in DS order; for a flipped quad that is backwards in s or t. */
    float du = quad->hflip ? -bias : bias, dt = quad->vflip ? -bias : bias;
    /* Corners at the scaled DS edges minus 1/16 pixel; the texture
     * coordinate there is the DS position at that point (+0.1):
     * -1/16 pixel is -0.05 DS pixel, so the corner samples the
     * tile edge + 0.05 DS pixel along the quad's direction. */
    float shift = (edge / scale) / GC_ATLAS_DIM;
    float su = quad->hflip ? shift : -shift, st = quad->vflip ? shift : -shift;
    float X0 = left + scale * quad->x - edge, X1 = X0 + 8.0f * scale;
    float Y0 = (unit ? 24.0f : 0.0f) + scale * quad->y - edge, Y1 = Y0 + 8.0f * scale;
    float a0 = u0 + su + du, a1 = u1 + su + du, b0 = t0 + st + dt, b1 = t1 + st + dt;
    float c[4][2];
    gc_clip_on(X0, Y0, fbH, &c[0][0], &c[0][1]);
    gc_clip_on(X1, Y0, fbH, &c[1][0], &c[1][1]);
    gc_clip_on(X0, Y1, fbH, &c[2][0], &c[2][1]);
    gc_clip_on(X1, Y1, fbH, &c[3][0], &c[3][1]);
    const float corner[6][4] = {
        {c[0][0], c[0][1], a0, b0}, {c[1][0], c[1][1], a1, b0}, {c[2][0], c[2][1], a0, b1},
        {c[2][0], c[2][1], a0, b1}, {c[1][0], c[1][1], a1, b0}, {c[3][0], c[3][1], a1, b1},
    };
    memcpy(v, corner, sizeof corner);
}

static void gc_quad_vertices(const GcQuad *quad, float *v, bool unit) {
    gc_quad_vertices_on(quad, v, unit ? 72.0f : 40.0f, GCR_FB_H, unit);
}

static void gc_clip_ui(const GcFrame *frame) {
    if (frame->unitScale) C3D_SetScissor(GPU_SCISSOR_NORMAL, 24, 72, GCR_FB_W - 24, 328);
    else C3D_SetScissor(GPU_SCISSOR_NORMAL, 0, 40, GCR_FB_W, 360);
}

/* The frame's vertices: its quads scaled into the native centre, then
 * the 3D layer's quad. */
/* One quad of the held 3D texture: landscape rectangle (X0, Y0) -
 * (X1, Y1) sampling texture rectangle (s0, t0) - (s1, t1). */
static void gc_held_quad(float *v, float X0, float Y0, float X1, float Y1, float s0, float t0, float s1, float t1) {
    float c[4][2];
    gc_clip(X0, Y0, &c[0][0], &c[0][1]);
    gc_clip(X1, Y0, &c[1][0], &c[1][1]);
    gc_clip(X0, Y1, &c[2][0], &c[2][1]);
    gc_clip(X1, Y1, &c[3][0], &c[3][1]);
    const float corner[6][4] = {
        {c[0][0], c[0][1], s0, t0}, {c[1][0], c[1][1], s1, t0}, {c[2][0], c[2][1], s0, t1},
        {c[2][0], c[2][1], s0, t1}, {c[1][0], c[1][1], s1, t0}, {c[3][0], c[3][1], s1, t1},
    };
    memcpy(v, corner, sizeof corner);
}

/* Quads of the 3D layer in the vertex buffer, after the frame's. */
static unsigned s_gc3dQuads = 1;

static void gc_build_vertices(const GcFrame *frame, bool stereo) {
    float *v = s_gc.verts;
    const bool unit = frame->unitScale;
    const float scale = unit ? 1.0f : 1.25f, edge = 1.0f / 16.0f;
    const float left = unit ? 72.0f : 40.0f, top = unit ? 24.0f : 0.0f;
    for (unsigned q = 0; q < frame->count; ++q) {
        gc_quad_vertices(&frame->quads[q], v, unit);
        v += 24;
    }
    /* The 3D layer: rendered into the held texture with a 400x240
     * viewport at the window origin, so it fills t in [0, 240/256]
     * (memory starts at high t; window row y is texture row y);
     * native row Y is window row Y (test-g3 checks it). */
    if (!stereo) {
        gc_held_quad(v, 0.0f, 0.0f, 400.0f, 240.0f, 0.0f, 0.0f, 400.0f / GC_HELD_W, (float)LCD_HEIGHT / GC_HELD_H);
        v += 24;
        s_gc3dQuads = 1;
    } else if (unit) {
        /* Each stereo source is 320x192, centred at 1:1. */
        gc_held_quad(v, 40.0f, 24.0f, 360.0f, 216.0f, 0.0f, 0.0f, 320.0f / GC_HELD_W, 192.0f / GC_HELD_H);
        v += 24;
        s_gc3dQuads = 1;
    } else {
        /* A stereo eye: the 320x192 DS-resolution render (viewport at
         * the same origin) stretched 5/4 over the LCD. Pixel centre
         * X + 0.5 samples DS column 0.8 X + 0.4 + 0.1: the 2D quads'
         * nearest map with their 0.1-pixel lead, so a centre whose
         * 0.8 X + 0.4 is whole takes the CPU scaler's column
         * (2X + 1) * 320 / 800; rows alike. */
        for (unsigned ty = 0; ty < LCD_HEIGHT; ty += GC_3D_TILE) {
            for (unsigned tx = 0; tx < LCD_WIDTH; tx += GC_3D_TILE) {
                float X0 = (float)tx, Y0 = (float)ty, X1 = X0 + GC_3D_TILE, Y1 = Y0 + GC_3D_TILE;
                gc_held_quad(v, X0, Y0, X1, Y1, (0.8f * X0 + 0.1f) / GC_HELD_W, (0.8f * Y0 + 0.1f) / GC_HELD_H,
                             (0.8f * X1 + 0.1f) / GC_HELD_W, (0.8f * Y1 + 0.1f) / GC_HELD_H);
                v += 24;
            }
        }
        s_gc3dQuads = GC_3D_QUADS_MAX;
    }
    /* Windows: the OBJ-window quads (texture as the layers'), then the
     * rectangles (constant colour, so any texture coordinate). */
    unsigned extra = 0;
    if (frame->windows) {
        for (unsigned q = 0; q < frame->owCount; ++q) {
            gc_quad_vertices(&frame->owQuads[q], v, unit);
            v += 24;
        }
        for (unsigned r = 0; r < frame->rectCount; ++r) {
            float X0 = left + scale * frame->rects[r].x0 - edge, X1 = left + scale * frame->rects[r].x1 - edge;
            float Y0 = top + scale * frame->rects[r].y0 - edge, Y1 = top + scale * frame->rects[r].y1 - edge;
            float c[4][2];
            gc_clip(X0, Y0, &c[0][0], &c[0][1]);
            gc_clip(X1, Y0, &c[1][0], &c[1][1]);
            gc_clip(X0, Y1, &c[2][0], &c[2][1]);
            gc_clip(X1, Y1, &c[3][0], &c[3][1]);
            const float corner[6][4] = {
                {c[0][0], c[0][1], 0, 0}, {c[1][0], c[1][1], 0, 0}, {c[2][0], c[2][1], 0, 0},
                {c[2][0], c[2][1], 0, 0}, {c[1][0], c[1][1], 0, 0}, {c[3][0], c[3][1], 0, 0},
            };
            memcpy(v, corner, sizeof corner);
            v += 24;
        }
        extra = frame->owCount + frame->rectCount;
    }
    GSPGPU_FlushDataCache(s_gc.verts, (frame->count + s_gc3dQuads + extra) * 6 * 4 * sizeof(float));
}

bool PbW2_PicaGcCanBlend(void) {
    return s_gcr.ready != 1 || (s_gcr.heldTarget && s_gcr.heldTarget->frameBuf.depthBuf);
}

/* The pass target into the set: the left (or flat) picture, or a
 * stereo right eye's. A stereo left eye is not queued: its set waits
 * for the right eye (s_gcr.stereoSet). */
static void gc_queue_output(int set) {
    int eye = s_gcr.takenEye;
    C3D_FrameSplit(GX_CMDLIST_FLUSH);
    GX_DisplayTransfer((u32 *)s_gcr.target->frameBuf.colorBuf, GX_BUFFER_DIM(GCR_FB_W, GCR_FB_H),
                       (u32 *)(eye == 1 ? s_gcr.set[set].outRight : s_gcr.set[set].out),
                       GX_BUFFER_DIM(GCR_FB_W, GCR_FB_H),
                       GX_TRANSFER_FLIP_VERT(1) | GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) |
                           GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB5A1));
    if (eye == 0) {
        s_gcr.stereoSet = set;
        return;
    }
    s_gcr.stereoSet = -1;
    __atomic_store_n(&s_gcr.set[set].seq, ++s_gcr.seq, __ATOMIC_RELAXED);
    __atomic_store_n(&s_gcr.set[set].state, GCR_QUEUED, __ATOMIC_RELEASE);
    s_gcr.queued = set;
    ++s_gcr.emitted;
}

/* One run of quads (a BG layer or a priority's OBJs). Stencil value:
 * bit 0 = "the pixel's top layer is a second target"; the first-target
 * layer's blended half also sets bit 1 (INCR 1 -> 2) so its unblended
 * half, which tests "low two bits are 0", cannot draw the same pixel
 * again. Every other layer replaces bit 0 with its own flag.
 * With windows (mega-perf-10) bits 2-3 hold the pixel's window region:
 * the run draws once per region that enables its layer, testing those
 * bits, and writes only bit 0 so the region survives. Without windows
 * the tests and writes are exactly mega-perf-9's. */
static void gc_draw_region(const GcFrame *frame, unsigned start, unsigned count, unsigned second, bool first,
                           unsigned region, bool effect) {
    unsigned regionMask = frame->windows ? 0x0c : 0, ref = region << 2;
    unsigned writeMask = frame->windows ? 0x01 : 0xff;
    if (!first || !effect) {
        C3D_StencilTest(true, frame->windows ? GPU_EQUAL : GPU_ALWAYS, (int)(ref | second), (int)regionMask,
                        (int)writeMask);
        C3D_StencilOp(GPU_STENCIL_KEEP, GPU_STENCIL_KEEP, GPU_STENCIL_REPLACE);
        C3D_DrawArrays(GPU_TRIANGLES, (int)start * 6, (int)count * 6);
        return;
    }
    /* Over a second target: src * eva/16 + dst * evb/16, saturating. */
    C3D_StencilTest(true, GPU_EQUAL, (int)(ref | 1), (int)(regionMask | 0x01), 0xff);
    C3D_StencilOp(GPU_STENCIL_KEEP, GPU_STENCIL_KEEP, GPU_STENCIL_INCR);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_CONSTANT_ALPHA, GPU_CONSTANT_COLOR, GPU_ONE, GPU_ZERO);
    C3D_DrawArrays(GPU_TRIANGLES, (int)start * 6, (int)count * 6);
    /* Over anything else: the layer's own colour (alpha_plan makes the
     * first-target layer never a second target, so 0 stays 0). */
    C3D_StencilTest(true, GPU_EQUAL, (int)ref, (int)(regionMask | 0x03), 0xff);
    C3D_StencilOp(GPU_STENCIL_KEEP, GPU_STENCIL_KEEP, GPU_STENCIL_KEEP);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    C3D_DrawArrays(GPU_TRIANGLES, (int)start * 6, (int)count * 6);
}

/* For each region the frame uses whose window bits enable layer
 * (no windows: region 0, everything enabled, effect on). */
static void gc_draw_layer(const GcFrame *frame, unsigned start, unsigned count, unsigned second, bool first,
                          unsigned layer) {
    if (!frame->windows) {
        gc_draw_region(frame, start, count, second, first, 0, true);
        return;
    }
    for (unsigned r = 0; r < 4; ++r) {
        if (!(frame->regionsUsed & (1u << r)) || !(frame->regionLayers[r] & layer)) continue;
        gc_draw_region(frame, start, count, second, first, r, (frame->regionLayers[r] & 0x20) != 0);
    }
}

static void gc_draw_runs(const GcFrame *frame, unsigned from, unsigned to) {
    for (unsigned r = 0; r < frame->runCount; ++r) {
        unsigned start = frame->runs[r].start;
        if (start < from || start >= to) continue;
        gc_draw_layer(frame, start, frame->runs[r].count, frame->runs[r].second, frame->runs[r].first,
                      frame->runs[r].layer);
    }
}

/* Stencil-only draws of the window regions into bits 2-3: OBJ-window
 * quads (their opaque texels), then window 1 and window 0 rectangles
 * (a constant opaque colour), each replacing the region. */
static void gc_draw_window_regions(const GcFrame *frame) {
    /* Colour unchanged (src * 0 + dst * 1); only the stencil is written. */
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ZERO, GPU_ONE, GPU_ZERO, GPU_ONE);
    C3D_StencilOp(GPU_STENCIL_KEEP, GPU_STENCIL_KEEP, GPU_STENCIL_REPLACE);
    unsigned first = frame->count + s_gc3dQuads;
    if (frame->owCount) {
        C3D_StencilTest(true, GPU_ALWAYS, 1 << 2, 0, 0x0c);
        C3D_DrawArrays(GPU_TRIANGLES, (int)first * 6, (int)frame->owCount * 6);
    }
    C3D_TexEnv *env = C3D_GetTexEnv(0);
    C3D_TexEnvSrc(env, C3D_Both, GPU_CONSTANT, 0, 0);
    C3D_TexEnvColor(env, 0xffffffffu);
    for (unsigned r = 0; r < frame->rectCount; ++r) {
        C3D_StencilTest(true, GPU_ALWAYS, frame->rects[r].region << 2, 0, 0x0c);
        C3D_DrawArrays(GPU_TRIANGLES, (int)(first + frame->owCount + r) * 6, 6);
    }
    /* C3D_GetTexEnv again: it is what marks the stage dirty, and the
     * draws above already uploaded (and cleaned) the constant one. */
    env = C3D_GetTexEnv(0);
    C3D_TexEnvSrc(env, C3D_Both, GPU_TEXTURE0, 0, 0);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
}

/* The brightness effect (setting gpu_compose_bright), after every
 * layer: the 3D layer's whole-screen quad in a constant colour (white
 * to brighten, black to darken) mixed in by brightFactor/16 over the
 * pixels whose stencil bit 0 says their top layer is a target, and,
 * with windows, whose region enables the effect. compose_engine's
 * apply_layer_brightness: c + (63 - c) * f / 16 up, c - c * f / 16
 * down; the GPU does it in 8 bits, at most one level apart per 5-bit
 * channel (test-g3 "GPU compose brightness"). */
static void gc_draw_brightness(const GcFrame *frame) {
    u32 k = (u32)(frame->brightFactor * 255.0f / 16.0f + 0.5f);
    C3D_BlendingColor((k << 24) | (k << 16) | (k << 8) | k);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_CONSTANT_COLOR, GPU_ONE_MINUS_CONSTANT_COLOR, GPU_ZERO, GPU_ONE);
    C3D_TexEnv *env = C3D_GetTexEnv(0);
    C3D_TexEnvSrc(env, C3D_Both, GPU_CONSTANT, 0, 0);
    C3D_TexEnvColor(env, frame->layerBright == GC_BRIGHT_UP ? 0xffffffffu : 0xff000000u);
    C3D_StencilOp(GPU_STENCIL_KEEP, GPU_STENCIL_KEEP, GPU_STENCIL_KEEP);
    if (!frame->windows) {
        C3D_StencilTest(true, GPU_EQUAL, 1, 0x01, 0);
        C3D_DrawArrays(GPU_TRIANGLES, (int)frame->count * 6, (int)s_gc3dQuads * 6);
    } else {
        for (unsigned r = 0; r < 4; ++r) {
            if (!(frame->regionsUsed & (1u << r)) || !(frame->regionLayers[r] & 0x20)) continue;
            C3D_StencilTest(true, GPU_EQUAL, (int)((r << 2) | 1), 0x0d, 0);
            C3D_DrawArrays(GPU_TRIANGLES, (int)frame->count * 6, (int)s_gc3dQuads * 6);
        }
    }
    /* C3D_GetTexEnv again marks the stage dirty (see
     * gc_draw_window_regions). */
    env = C3D_GetTexEnv(0);
    C3D_TexEnvSrc(env, C3D_Both, GPU_TEXTURE0, 0, 0);
    C3D_AlphaTest(true, GPU_GREATER, 0);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
}

/* gc_emit for a frame with an alpha blend (grok/mega-perf-9) or windows
 * (mega-perf-10). The stencil is the held target's depth/stencil
 * buffer, borrowed: the 3D layer is finished with it by now (its
 * commands are split off first, so the clear below cannot overtake
 * them) and the next 3D frame clears it again. The borrowed buffer is
 * bound only for this pass. */
static bool gc_emit_blend(const GcFrame *frame, int set) {
    /* GX_CMDLIST_FLUSH, as every other split here: the split hands the
     * command list to the GPU, which reads it from memory, so it must
     * be flushed out of the CPU data cache first. #50 split with flags
     * 0: on hardware the GPU could read a stale list and hang, which
     * can freeze the first battle. Azahar has no data cache, so test-g3 could
     * not see it. */
    C3D_FrameSplit(GX_CMDLIST_FLUSH);
    C3D_FrameBufDepth(&s_gcr.target->frameBuf, s_gcr.heldTarget->frameBuf.depthBuf, GPU_RB_DEPTH24_STENCIL8);
    C3D_RenderTargetClear(s_gcr.target, C3D_CLEAR_ALL, gc_rgba(frame->backdrop, true),
                          (u32)frame->backdropSecond << 24);
    C3D_FrameDrawOn(s_gcr.target);
    s_gcr.target->frameBuf.depthBuf = NULL; /* the context keeps its copy */
    C3D_SetViewport(0, 0, GCR_FB_W, GCR_FB_H);
    gc_bind_pass_state();
    float eva = frame->eva * 255.0f / 16.0f, evb = frame->evb * 255.0f / 16.0f;
    u32 a = (u32)(eva + 0.5f), b = (u32)(evb + 0.5f);
    C3D_BlendingColor((a << 24) | (b << 16) | (b << 8) | b);
    gc_clip_ui(frame);
    C3D_TexBind(0, &s_gc.atlas);
    if (frame->windows) gc_draw_window_regions(frame);
    gc_draw_runs(frame, 0, frame->backCount);
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    C3D_TexBind(0, &s_gcr.held);
    C3D_AlphaTest(true, GPU_GREATER, 3);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ONE_MINUS_SRC_ALPHA, GPU_ONE, GPU_ONE_MINUS_SRC_ALPHA);
    if (!frame->windows) {
        C3D_StencilTest(true, GPU_ALWAYS, frame->bg0Second, 0xff, 0xff);
        C3D_StencilOp(GPU_STENCIL_KEEP, GPU_STENCIL_KEEP, GPU_STENCIL_REPLACE);
        C3D_DrawArrays(GPU_TRIANGLES, frame->count * 6, (int)s_gc3dQuads * 6);
    } else {
        C3D_StencilOp(GPU_STENCIL_KEEP, GPU_STENCIL_KEEP, GPU_STENCIL_REPLACE);
        for (unsigned r = 0; r < 4; ++r) {
            if (!(frame->regionsUsed & (1u << r)) || !(frame->regionLayers[r] & 1)) continue;
            C3D_StencilTest(true, GPU_EQUAL, (int)((r << 2) | frame->bg0Second), 0x0c, 0x01);
            C3D_DrawArrays(GPU_TRIANGLES, frame->count * 6, (int)s_gc3dQuads * 6);
        }
    }
    C3D_AlphaTest(true, GPU_GREATER, 0);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    if (frame->count > frame->backCount) {
        gc_clip_ui(frame);
        C3D_TexBind(0, &s_gc.atlas);
        gc_draw_runs(frame, frame->backCount, frame->count);
        C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    }
    if (frame->layerBright) gc_draw_brightness(frame);
    C3D_StencilTest(false, GPU_ALWAYS, 0, 0, 0);
    gc_queue_output(set);
    return true;
}

/* Inside an open frame, after the 3D layer is in the held texture
 * (emit_eye drew this frame's layer there, or a reused 3D frame
 * re-composes over the last one). Queues the set claimed when the
 * frame was taken (or claims one). */
static bool gc_emit(const GcFrame *frame) {
    int set = s_gcr.claimed >= 0 ? s_gcr.claimed : gcr_claim();
    s_gcr.claimed = -1;
    if (set < 0) return false;
    /* A stereo right eye reuses its left eye's set, atlas, vertices
     * and bottom picture: the 2D layers are the same in both eyes
     * (gpu_compose.c keeps stereo_2d's per-eye offsets on the CPU),
     * only the 3D layer in the held texture differs. */
    if (s_gcr.takenEye != 1) {
        s_gcr.set[set].bright = frame->bright;
        s_gcr.set[set].text = frame->text;
        __atomic_store_n(&s_gcr.set[set].mid, false, __ATOMIC_RELAXED);
        s_gcr.set[set].stereo = s_gcr.takenEye == 0;
        gc_emit_bottom(frame->bottom, set);
        gc_fill_atlas(&frame->atlas, &s_gc.atlas);
        gc_build_vertices(frame, s_gcr.takenEye == 0);
    }
    if (frame->blend || frame->windows || frame->layerBright) return gc_emit_blend(frame, set);
    C3D_RenderTargetClear(s_gcr.target, C3D_CLEAR_COLOR, gc_rgba(frame->backdrop, true), 0);
    C3D_FrameDrawOn(s_gcr.target);
    C3D_SetViewport(0, 0, GCR_FB_W, GCR_FB_H);
    gc_bind_pass_state();
    /* The DS picture occupies the 320 centre columns: landscape X in
     * [40, 360) is target row 399 - X, rows [40, 360). */
    gc_clip_ui(frame);
    C3D_TexBind(0, &s_gc.atlas);
    if (frame->backCount) C3D_DrawArrays(GPU_TRIANGLES, 0, frame->backCount * 6);
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    C3D_TexBind(0, &s_gcr.held);
    /* compose_engine: a 3D pixel shows when its alpha is above 3 (the
     * readback's validity bit), "over" the layers behind it with its
     * premultiplied colour. */
    C3D_AlphaTest(true, GPU_GREATER, 3);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ONE_MINUS_SRC_ALPHA, GPU_ONE, GPU_ONE_MINUS_SRC_ALPHA);
    C3D_DrawArrays(GPU_TRIANGLES, frame->count * 6, (int)s_gc3dQuads * 6);
    C3D_AlphaTest(true, GPU_GREATER, 0);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    if (frame->count > frame->backCount) {
        gc_clip_ui(frame);
        C3D_TexBind(0, &s_gc.atlas);
        C3D_DrawArrays(GPU_TRIANGLES, frame->backCount * 6, (frame->count - frame->backCount) * 6);
        C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    }
    gc_queue_output(set);
    return true;
}

/* 60 fps field: the fourth set, allocated on the first in-between
 * picture (one more top picture, and a bottom one when the bottom pass
 * is on: about 340 KiB of linear memory). */
static void gcr_extra_ensure(void) {
    int i = GCR_SETS - 1;
    if (s_gcr.set[i].out || s_gcr.extraFailed) return;
    size_t bytes = (size_t)GCR_FB_W * GCR_FB_H * sizeof(u16) +
                   (s_gcb.ready == 1 ? (size_t)GCR_FB_W * GCB_FB_H * sizeof(u16) : 0);
    if (linearSpaceFree() < bytes + 2 * 1024 * 1024) {
        s_gcr.extraFailed = true;
        Log_Line("FPS60", "no memory for a fourth compositor set (linear free %u KiB); in-between pictures use three",
                 (unsigned)(linearSpaceFree() / 1024));
        return;
    }
    u16 *bottom = s_gcb.ready == 1 ? linearAlloc((size_t)GCR_FB_W * GCB_FB_H * sizeof(u16)) : NULL;
    u16 *out = linearAlloc((size_t)GCR_FB_W * GCR_FB_H * sizeof(u16));
    if (!out || (s_gcb.ready == 1 && !bottom)) {
        if (out) linearFree(out);
        if (bottom) linearFree(bottom);
        s_gcr.extraFailed = true;
        return;
    }
    s_gcr.set[i].bottomOut = bottom;
    s_gcr.set[i].hasBottom = false;
    __atomic_store_n(&s_gcr.set[i].mid, false, __ATOMIC_RELAXED);
    __atomic_store_n(&s_gcr.set[i].state, GCR_FREE, __ATOMIC_RELEASE);
    s_gcr.set[i].out = out;
}

/* 60 fps field (fps60.c): inside PbW2_PicaFinish's open frame, before
 * the real picture. Draws the in-between batches [0, batches) into the
 * held 3D target and composes them with this frame's 2D into a set of
 * their own; the real picture then draws into the same target, after
 * this set's transfer in the GPU's queue. No set free: no in-between. */
static void gc_emit_mid(const GcFrame *frame, C3D_RenderTarget *target, uint32_t clearColor, float clearDepth,
                        unsigned height, unsigned batches) {
    gcr_extra_ensure();
    int realSet = s_gcr.claimed;
    int set = gcr_claim();
    if (set < 0) {
        PbW2_Fps60NoteNoSet();
        return;
    }
    emit_eye(target, clearColor, clearDepth, LCD_WIDTH, height, 0, batches);
    s_gcr.claimed = set;
    if (gc_emit(frame)) {
        __atomic_store_n(&s_gcr.set[set].mid, true, __ATOMIC_RELEASE);
        s_gcr.queuedMid = set;
    }
    s_gcr.claimed = realSet;
}

void PbW2_PicaArmGc(const GcFrame *frame) {
    s_gcr.armed = frame;
    s_gcr.armedEye = -1;
}

void PbW2_PicaArmGcStereo(const GcFrame *frame, int eye) {
    s_gcr.armed = frame;
    s_gcr.armedEye = eye ? 1 : 0;
}

bool PbW2_PicaGcStereoLeftDone(void) {
    return s_gcr.stereoSet >= 0;
}

/* The left eye's set was never queued (its state is FREE), so only the
 * bookkeeping goes; nothing was published from it. */
void PbW2_PicaGcStereoCancel(void) {
    s_gcr.stereoSet = -1;
    s_gcr.lastFinishGc = false;
}

bool PbW2_PicaTakeGcFinish(void) {
    bool gc = s_gcr.lastFinishGc;
    s_gcr.lastFinishGc = false;
    return gc;
}

/* PbW2_PicaFinish's stage-2 decision, before its FrameBegin: the armed
 * frame is taken only for a native frame with the lane allocated and
 * no set already riding an unfenced frame. A stereo eye is taken for
 * a 320-wide DS-resolution frame (wideDs) instead: the left eye claims
 * a set as a flat frame does, the right eye takes the set its left eye
 * was composed into. */
static const GcFrame *gc_take_armed(bool native, bool wideDs) {
    const GcFrame *frame = s_gcr.armed;
    int eye = s_gcr.armedEye;
    s_gcr.armed = NULL;
    s_gcr.armedEye = -1;
    s_gcr.takenEye = -1;
    if (eye == 1) {
        int set = s_gcr.stereoSet;
        if (!frame || !wideDs || set < 0) {
            PbW2_PicaGcStereoCancel();
            return NULL;
        }
        s_gcr.claimed = set;
        s_gcr.takenEye = 1;
        return frame;
    }
    s_gcr.stereoSet = -1; /* a left eye or a flat frame starts afresh */
    if (!frame || (eye == 0 ? !wideDs : !native)) return NULL;
    if (!gcr_ensure() || (eye == 0 && !gcs_ensure())) {
        ++s_gcr.refused;
        return NULL;
    }
    if (frame->bottom) gcb_ensure();
    /* The set is chosen now: once the 3D layer is drawn into the held
     * texture, the frame has no readback to fall back on. */
    s_gcr.claimed = gcr_claim();
    if (s_gcr.claimed < 0) {
        ++s_gcr.refused;
        return NULL;
    }
    s_gcr.takenEye = eye;
    return frame;
}

bool PbW2_PicaGcRecompose(const GcFrame *frame) {
    if (s_gcr.ready != 1 || s_pending.active || s_pairStage.staged) return false;
    if (frame->bottom) gcb_ensure();
    s_gcr.takenEye = -1;
    s_gcr.stereoSet = -1;
    if (!C3D_FrameBegin(0)) return false;
    gp_fenced();
    bool ok = gc_emit(frame);
    C3D_FrameEnd(GX_CMDLIST_FLUSH);
    if (ok) ++s_gcr.recomposed;
    return ok;
}

/* The set to show: the newest finished one, unless a 60 fps field
 * in-between picture has not been shown yet - it goes first, and its
 * real picture (newer) on the next present. */
int PbW2_GcNewestDone(uint32_t *seq) {
    if (__atomic_load_n(&s_gcr.ready, __ATOMIC_ACQUIRE) != 1) return -1;
    int set = gcr_newest_done();
    if (set < 0) return set;
    for (int i = 0; i < GCR_SETS; ++i) {
        if (gcr_unshown_mid(i, set)) {
            set = i;
            break;
        }
    }
    *seq = gcr_seq(set);
    return set;
}

const uint16_t *PbW2_GcAcquire(int set, uint32_t seq, bool stereo) {
    if (set < 0 || set >= GCR_SETS) return NULL;
    __atomic_store_n(&s_gcr.reading, set, __ATOMIC_SEQ_CST);
    /* A fence or scene change can land between selection and acquire.
     * Validate the pair and both eyes before counting anything shown. */
    int state = __atomic_load_n(&s_gcr.set[set].state, __ATOMIC_SEQ_CST);
    bool mid = state == GCR_MID;
    if ((state != GCR_DONE && !mid) || gcr_seq(set) != seq ||
        (mid && !gcr_unshown_mid(set, gcr_newest_done())) ||
        s_gcr.set[set].stereo != stereo || (stereo && !s_gcr.set[set].outRight)) {
        __atomic_store_n(&s_gcr.reading, -1, __ATOMIC_SEQ_CST);
        return NULL;
    }
    if ((int32_t)(seq - s_gcr.shownSeq) > 0) {
        __atomic_store_n(&s_gcr.shownSeq, seq, __ATOMIC_RELEASE);
        if (mid) PbW2_Fps60NoteShown();
    }
    GSPGPU_InvalidateDataCache(s_gcr.set[set].out, GCR_FB_W * GCR_FB_H * sizeof(u16));
    return s_gcr.set[set].out;
}

const uint16_t *PbW2_GcBottom(int set, uint16_t *bright) {
    if (set < 0 || set >= GCR_SETS || !s_gcr.set[set].hasBottom || !s_gcr.set[set].bottomOut) return NULL;
    GSPGPU_InvalidateDataCache(s_gcr.set[set].bottomOut, GCR_FB_W * GCB_FB_H * sizeof(u16));
    if (s_gcr.set[set].resolveBottom) {
        /* The present owns this set until release. Resolve exactly once
         * and flush before a repeat acquire can invalidate the result. */
        u16 *dst = s_gcr.set[set].bottomOut, *under = s_gcr.set[set].bottomUnder;
        unsigned eva = s_gcr.set[set].bottomEva, evb = s_gcr.set[set].bottomEvb;
        GSPGPU_InvalidateDataCache(under, GCR_FB_W * GCB_FB_H * sizeof(u16));
        u64 begin = svcGetSystemTick();
        for (unsigned i = 0; i < GCR_FB_W * GCB_FB_H; ++i)
            dst[i] = PbW2_BottomBlend(dst[i], under[i], eva, evb);
        GSPGPU_FlushDataCache(dst, GCR_FB_W * GCB_FB_H * sizeof(u16));
        s_gcr.set[set].resolveBottom = false;
        static unsigned count;
        static u64 ticks;
        ticks += svcGetSystemTick() - begin;
        if (++count == 120) {
            Log_Line("PERF", "bottom blend: %u pictures resolved, avg %u us incl flush",
                     count, (unsigned)(ticks / count / 268));
            ticks = count = 0;
        }
    }
    *bright = s_gcr.set[set].bottomBright;
    return s_gcr.set[set].bottomOut;
}

const uint16_t *PbW2_GcRight(int set) {
    if (set < 0 || set >= GCR_SETS || !s_gcr.set[set].stereo || !s_gcr.set[set].outRight) return NULL;
    GSPGPU_InvalidateDataCache(s_gcr.set[set].outRight, GCR_FB_W * GCR_FB_H * sizeof(u16));
    return s_gcr.set[set].outRight;
}

bool PbW2_GcStereo(int set) {
    return set >= 0 && set < GCR_SETS && s_gcr.set[set].stereo;
}

bool PbW2_GcText(int set) {
    return set >= 0 && set < GCR_SETS && s_gcr.set[set].text;
}

uint16_t PbW2_GcBright(int set) {
    return set >= 0 && set < GCR_SETS ? s_gcr.set[set].bright : 0;
}

void PbW2_GcRelease(void) {
    __atomic_store_n(&s_gcr.reading, -1, __ATOMIC_SEQ_CST);
}

void PbW2_GcCounters(unsigned *emitted, unsigned *fenced, unsigned *recomposed, unsigned *refused) {
    *emitted = s_gcr.emitted;
    *fenced = s_gcr.fenced;
    *recomposed = s_gcr.recomposed;
    *refused = s_gcr.refused;
}

#ifdef PBW2_G3_SELFCHECK
/* test-g3 failure evidence: the held 3D texture and the 3D target. */
void PbW2_GcDebugBuffers(const void **held, const void **target3d) {
    *held = s_gcr.heldInit ? s_gcr.held.data : NULL;
    *target3d = s_wideTarget ? s_wideTarget->frameBuf.colorBuf : NULL;
}
#endif
