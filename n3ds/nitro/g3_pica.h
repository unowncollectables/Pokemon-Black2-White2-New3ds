/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PBW2_G3_PICA_H
#define PBW2_G3_PICA_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    float x, y, z, w;
    float s, t;
    float r, g, b, a;
} PicaVertex;

typedef uint32_t (*PicaTexel)(const void *source, unsigned x, unsigned y);

typedef struct {
    uint32_t param, palette, banks, revision[7];
} PicaTextureKey;

typedef struct {
    unsigned width, height, mode;
    const void *source;
    PicaTexel texel;
    PicaTextureKey key;
    /* Optional bulk converter (readback-perf lane): fills tiles
     * (width*height u32 in PICA morton order) and *alpha with
     * exactly what the per-texel walk would produce, returning
     * true, or returns false to use the per-texel walk. lane
     * (0 .. PICA_UPLOAD_LANES-1) names the thread converting, so a
     * converter with scratch memory keeps one scratch per lane. */
    bool (*bulk)(const void *source, uint32_t *tiles, unsigned *alpha, unsigned lane);
} PicaTexture;

typedef enum {
    PICA_ALPHA_VISIBLE,
    PICA_ALPHA_OPAQUE,
} PicaAlphaTest;

/* 1024 slots (raised from 256, readback-perf lane): the field
 * working set is mostly small textures -- the emulator session
 * that motivated this sat at ~2.3 MiB of the 16 MiB byte budget
 * with every one of the 256 slots live, evicting on EVERY upload.
 * The byte budget was never the binding constraint in the field;
 * the slot count was. Lookups check a slot hint first, then scan the
 * resident tags on a miss (see g3_pica.c).
 * The bigger texture cache (setting tex_cache_plus, off by default)
 * uses all PICA_TEXTURE_SLOTS; off keeps PICA_TEXTURE_SLOTS_STOCK, the
 * 1024 slots above. PbW2_PicaTextureSlots says which is in use. */
enum { PICA_TEXTURE_SLOTS = 4096, PICA_TEXTURE_SLOTS_STOCK = 1024 };

enum {
    PICA_TEX_ALPHA_OPAQUE = 1u << 0,
    PICA_TEX_ALPHA_FRACTIONAL = 1u << 1,
};

bool PbW2_PicaInit(void);
void PbW2_PicaExit(void);
void PbW2_PicaSetOptions(bool enabled, bool skipEdges);
/* Sets the async-readback toggle (Build 24) independently, so the
 * existing two-argument callers (settings, fidelity tests) are
 * untouched. Logged on change. */
void PbW2_PicaSetAsync(bool async);
bool PbW2_PicaSkipEdges(void);
bool PbW2_PicaEnabled(void);
bool PbW2_PicaBegin(unsigned alphaRef);
void PbW2_PicaInvalidate(void);
/* Fences and drops any in-flight async frame and abandons pair
 * staging WITHOUT evicting the texture cache. Zone transitions use
 * this: since Build 30 the cache key is content-bearing, so
 * resident entries self-validate against the recomputed key and
 * stale ones age out via the LRU (see g3_pica.c). */
void PbW2_PicaDropPending(void);
/* Scene boundary: invalidate halfway pictures without disturbing a fence. */
void PbW2_PicaDiscardMid(void);
int PbW2_PicaUpload(const PicaTexture *texture);
/* Upload split (setting upload_split): between Begin and End, a
 * cache miss reserves its slot at once and its conversion waits for
 * End, which converts every waiting texture on the calling thread and
 * up to two helper threads at once. Same pixels, same slots; only the
 * wall time of a frame with many misses (door and zone loads) drops.
 * A waiting texture is finished before anything can read it (alpha,
 * variety, draw, eviction), so a missed End is slow, never wrong.
 * Outside Begin/End, or with the setting off, uploads convert inline
 * as before. */
enum { PICA_UPLOAD_LANES = 3 };
void PbW2_PicaUploadBatchBegin(void);
void PbW2_PicaUploadBatchEnd(void);
void PbW2_PicaSetUploadSplit(bool enabled);
/* Bigger texture cache (setting tex_cache_plus): 4096 slots found by
 * a hash index and a use-ordered list, keyed by texture content rather
 * than by when its VRAM was last written. Takes effect at the next
 * frame begin, which empties the cache once. Logged on change. */
void PbW2_PicaSetTextureCachePlus(bool enabled);
/* Slots the texture cache uses now: 1024, or 4096 with the setting on. */
unsigned PbW2_PicaTextureSlots(void);
unsigned PbW2_PicaTextureAlpha(int texture);
/* Diagnostics: how varied a resident texture's uploaded RGBA8 data is.
 * Returns the number of distinct texels in an even sample (capped at
 * 64) and, through dominantPct, the share of the most common one. */
unsigned PbW2_PicaTextureVariety(int texture, unsigned *dominantPct);
/* DS 3D fog on the PICA fog unit (setting gpu_fog). SetFog, before a
 * frame's triangles: enabled, the fog factor (1 = no fog, 0 = fog
 * colour) at stored depth i/128 for i = 0..128, and the fog colour as
 * 0xBBGGRR; disabled, the frame draws without fog. SetTriangleFog
 * marks the following triangles with their polygon's fog bit. */
void PbW2_PicaSetFog(bool enabled, const float factor[129], uint32_t rgb);
void PbW2_PicaSetTriangleFog(bool fog);
bool PbW2_PicaTriangle(const PicaVertex vertex[3], int texture, PicaAlphaTest test,
                      bool decal, unsigned translucentId, bool writeDepth);
void PbW2_PicaSetNativeFine(uint16_t *fine);
void PbW2_PicaSetNativeUnit(bool unit);
/* Readback split (setting readback_split): half the readback convert
 * on a core-2 worker; same picture. Frames converted split so far. */
void PbW2_PicaSetReadbackSplit(bool enabled);
unsigned PbW2_PicaSplitFrames(void);
void PbW2_PicaSetFrameWidth(unsigned width, uint16_t *native, uint8_t *centreAlpha, uint8_t *nativeAlpha);
bool PbW2_PicaFinish(uint32_t clearColor, float clearDepth, uint16_t *result);
/* 60 fps field (fps60.c): the triangles submitted since PbW2_PicaBegin
 * are the in-between picture, the ones after it the real picture. A
 * GPU-composed finish composes both into compositor sets; every other
 * finish draws only the real one. Return false and discard the first
 * walk if it was incomplete or if both pictures would not fit. */
bool PbW2_PicaFinishMid(bool complete);

/* Plan matrix spans before emitting any geometry. Vertex offsets are
 * assigned during the real walk, after skipped or doubled triangles. */
void PbW2_PicaSetMidShader(bool enabled);
bool PbW2_PicaMidShader(void);
bool PbW2_PicaPlanMid(unsigned triangle, const float rows[16]);
unsigned PbW2_PicaMarkMid(unsigned triangle);
void PbW2_PicaUseMidPlan(void);
/* Slider-up 3D in one pass (setting stereo_one_pass, off by default):
 * for a GPU-composed stereo frame, the raster walks the left eye, calls
 * MarkRightEye, then walks the right eye into the same arena; the next
 * PbW2_PicaFinish draws and composes both eyes in one GPU frame with
 * no wait between them. MarkRightEye returns false (walk nothing more)
 * when both eyes would not fit. TakeBothEyes: whether the last finish
 * drew both eyes; when false the raster walks the right eye itself, as
 * before. */
void PbW2_PicaSetStereoOnePass(bool enabled);
bool PbW2_PicaStereoOnePass(void);
bool PbW2_PicaMarkRightEye(void);
bool PbW2_PicaTakeBothEyes(void);
/* Async readback (Build 24, SoulSilver's gpu3d_async pattern): with the
 * gpu_async toggle on, PbW2_PicaFinish only queues the draw + display
 * transfer and returns; the fence, cache invalidate and CPU convert for
 * that frame run in PbW2_PicaResolvePending, which the raster calls at
 * the top of the NEXT publish — before any texture upload or eviction
 * that could disturb the in-flight frame. The converted centre image
 * is then available via PbW2_PicaResolvedCentre (the native image, if
 * any, was converted into the native buffer captured at queue time).
 * The 3D layer therefore shows one publish late. In sync mode no frame
 * is ever pending and both functions are inert. */
bool PbW2_PicaResolvePending(void);
const uint16_t *PbW2_PicaResolvedCentre(void);
bool PbW2_PicaAsyncPending(void);
/* Whether the gpu_async toggle is currently in force, and whether the
 * stereo pair path's buffers exist (their init allocation is allowed
 * to fail without taking the GPU path down with it). */
bool PbW2_PicaAsyncEnabled(void);
bool PbW2_PicaPairReady(void);
/* Stereo pair-async: with gpu_async on, a stereo frame (WIDTH, or
 * WIDE_WIDTH since the perf-round2 lane) submits both eyes as one
 * pending unit instead of force-syncing each eye.
 * PbW2_PicaStagePairLeft replaces the left eye's PbW2_PicaFinish (it
 * only records the eye; nothing is submitted), PbW2_PicaBeginPairRight
 * replaces the right eye's PbW2_PicaBegin (the arena and batch table
 * continue, so both eyes land in one command list), and
 * PbW2_PicaFinishPairRight submits the pair and queues it as a single
 * pending frame. PbW2_PicaResolvePending then converts both eyes, and
 * PbW2_PicaResolvedPair / PbW2_PicaResolvedCentreRight report the
 * right eye alongside the left — the pair publishes atomically under
 * one generation, or not at all. Any stage/finish failure happens
 * before GPU submission and degrades to the force-sync stereo path. */
bool PbW2_PicaStagePairLeft(uint32_t clearColor, float clearDepth, uint16_t *result);
bool PbW2_PicaBeginPairRight(unsigned alphaRef);
bool PbW2_PicaFinishPairRight(uint32_t clearColor, float clearDepth, uint16_t *result);
/* Pair-async failure reasons (perf round 3): every refusal in the
 * stage/finish path and every capacity refusal in PbW2_PicaTriangle
 * records its reason here, so the raster's degrade line can name
 * why a frame fell back to force-sync instead of the old once-per-
 * boot silence. The raster drains the record before each pair
 * attempt and reads it after a failed one; the value is the LAST
 * refusal of the attempt, which is the step that actually failed.
 * Codes are stable log vocabulary (g3_raster.c maps them to names). */
enum {
    PBW2_PAIR_FAIL_NONE = 0,   /* no refusal recorded / walk failed elsewhere */
    PBW2_PAIR_FAIL_STAGED,     /* a pair was already staged */
    PBW2_PAIR_FAIL_NO_BATCHES, /* left eye produced no batches */
    PBW2_PAIR_FAIL_NATIVE,     /* native frame: flat-only, never pairs */
    PBW2_PAIR_FAIL_WIDE_ALLOC, /* wide (right-eye) buffers unavailable */
    PBW2_PAIR_FAIL_NO_PAIRBUF, /* WIDTH pair buffers missing / bad width */
    PBW2_PAIR_FAIL_ASYNC_OFF,  /* gpu_async off or a force-sync frame */
    PBW2_PAIR_FAIL_PENDING,    /* previous frame's fence did not complete */
    PBW2_PAIR_FAIL_NOT_STAGED, /* finish/begin without a staged pair */
    PBW2_PAIR_FAIL_FRAME_BEGIN,/* C3D_FrameBegin refused the submission */
    PBW2_PAIR_FAIL_ARENA,      /* vertex/batch arena capacity across two eyes */
    PBW2_PAIR_FAIL_COUNT
};
int PbW2_PicaPairFail(void);

/* Why the GPU path refused a whole frame (grok/battle-fallback-fix).
 * PICA records the step that failed in its last call. The raster
 * adds its own content refusals and logs the counts ([GPU] gpu frame
 * refused / refusals). Codes are stable log vocabulary. */
enum {
    PBW2_GPU_REFUSE_NONE = 0,
    PBW2_GPU_REFUSE_UPLOAD_SIZE,      /* texture wider/taller than 1024 or over the whole budget */
    PBW2_GPU_REFUSE_UPLOAD_SLOTS,     /* every cache slot referenced this frame */
    PBW2_GPU_REFUSE_UPLOAD_BUDGET,    /* this frame's textures alone exceed the cache budget */
    PBW2_GPU_REFUSE_UPLOAD_LINEAR,    /* C3D_TexInit: no linear memory even after evicting */
    PBW2_GPU_REFUSE_NO_BATCHES,       /* nothing visible reached the GPU batch list */
    PBW2_GPU_REFUSE_WIDE_ALLOC,       /* wide target/readback allocation failed */
    PBW2_GPU_REFUSE_PENDING,          /* previous async frame's fence did not complete */
    PBW2_GPU_REFUSE_FRAME_BEGIN,      /* C3D_FrameBegin refused */
    PBW2_GPU_REFUSE_DISABLED,         /* PICA not ready */
    PBW2_GPU_REFUSE_ARENA,            /* vertex/batch arena full */
    PBW2_GPU_REFUSE_DECAL_FRACTIONAL, /* textured decal with fractional texel alpha */
    PBW2_GPU_REFUSE_ALPHATEST_FRACTIONAL, /* alpha test + translucent polygon + fractional texel alpha */
    PBW2_GPU_REFUSE_VRAM_CHANGED,     /* texture VRAM changed between submission and an immediate swap */
    PBW2_GPU_REFUSE_PAIR,             /* stereo pair stage/finish (other) */
    PBW2_GPU_REFUSE_FOG_WBUFFER,      /* GPU fog in a W-buffer frame (depth units differ) */
    PBW2_GPU_REFUSE_COUNT
};
/* Returns and clears the PICA side's last refusal code. */
int PbW2_PicaTakeRefusal(void);
/* Texture cache size, linear heap free space, cumulative upload
 * failures and the number of extra evictions the linear-memory retry
 * made (all for the refusal log line). */
void PbW2_PicaMemoryStats(unsigned *cacheKiB, unsigned *linearFreeKiB, unsigned *uploadFails,
                          unsigned *linearEvictions);
bool PbW2_PicaResolvedPair(void);
const uint16_t *PbW2_PicaResolvedCentreRight(void);
/* Forces the next PbW2_PicaFinish to run synchronously (DS capture
 * frames must read back the frame they capture, not the previous one).
 * Consumed by that Finish call. */
void PbW2_PicaSetForceSync(bool force);


/* In-frame GPU present (grok/gpu-present, setting gpu_present; see the
 * lane's comment in g3_pica.c). Present thread only, except where
 * noted; the game thread does all citro3d work inside its own frames.
 * Available: requests the lane (allocated by the game thread at its
 * next PbW2_PicaBegin) and reports whether it is ready. BeginFill:
 * claims a set to stage this present into (-1: none free).
 * Stage: copies one eye's srcW x 192 RGB565 picture (srcW 256 or 320)
 * into the set, to be drawn into the landscape rect (rx, ry, rw, rh).
 * Publish: hands the set to the game thread (or frees it if nothing
 * was staged). NewestDone: the most recent finished set, or -1.
 * Output: one eye's finished 240x400 framebuffer image (cache
 * invalidated). Counters: sets emitted / fenced by the game thread. */
bool PbW2_GpPresentAvailable(void);
int PbW2_GpPresentBeginFill(uint32_t seq);
void PbW2_GpPresentStage(int set, int eye, const uint16_t *src, unsigned srcW, unsigned rx, unsigned ry,
                         unsigned rw, unsigned rh);
void PbW2_GpPresentPublish(int set, bool sharp);
int PbW2_GpPresentNewestDone(uint32_t *seq, unsigned *eyes, bool *sharp, unsigned *srcW);
const uint16_t *PbW2_GpPresentOutput(int set, int eye);
void PbW2_GpPresentCounters(unsigned *emitted, unsigned *fenced, unsigned *idleFrames);
/* Game thread, before its vblank wait: the lane's own non-blocking
 * C3D frame for scenes without a 3D layer (see g3_pica.c). */
void PbW2_PicaPresentIdle(void);

/* GPU compositor stage 1 pass (grok/mega-perf-4; see g3_pica.c): draws
 * count atlas quads in list order over the backdrop (RGB565) into a
 * 256x192 RGB565 picture. Game thread, outside any frame; false when
 * the pass cannot run (no GPU, a frame in flight, too many quads, or
 * no memory). Test harness only. */
struct GcAtlas;
struct GcQuad;
struct GcFrame;
bool PbW2_PicaGcCompose(const struct GcAtlas *atlas, const struct GcQuad *quads, unsigned count, uint16_t backdrop,
                        uint16_t *out);
/* Stage 2 (grok/mega-perf-5): game thread. Arm: the next native
 * PbW2_PicaFinish composes *frame over its 3D layer on the GPU and
 * skips the readback (the frame must stay valid until that finish
 * returns). TakeGcFinish: whether the last finish did that (and
 * clears it). Recompose: compose *frame again over the 3D layer the
 * last composed finish copied (a reused 3D frame), in a frame of its
 * own; false if it cannot. */
void PbW2_PicaArmGc(const struct GcFrame *frame);
bool PbW2_PicaTakeGcFinish(void);
bool PbW2_PicaGcRecompose(const struct GcFrame *frame);
/* Stereo (setting gpu_compose_stereo): game thread. Arms *frame for
 * one eye of a stereo pair rendered at DS resolution (320x192 wide):
 * the next PbW2_PicaFinish draws the eye's 3D layer into the held
 * texture and composes *frame over it, sampled 5/4 nearest like the
 * 2D layers. Eye 0 claims a set and waits for its pass (the right
 * eye's walk reuses the vertex arena); eye 1 writes the same set's
 * right picture and queues the set. LeftDone: eye 0 was composed and
 * the set waits for eye 1. Cancel drops a half-built pair. */
void PbW2_PicaArmGcStereo(const struct GcFrame *frame, int eye);
bool PbW2_PicaGcStereoLeftDone(void);
void PbW2_PicaGcStereoCancel(void);
/* Present thread: the newest finished composed picture (-1 if none),
 * then Acquire it for reading (NULL if the game thread reclaimed it
 * meanwhile; retry NewestDone) and Release it after the copy. The
 * picture is 240x400 RGB5A1 in top-framebuffer layout. */
int PbW2_GcNewestDone(uint32_t *seq);
const uint16_t *PbW2_GcAcquire(int set, uint32_t seq, bool stereo);
/* The MASTER_BRIGHT value the set's frame was built with (read after a
 * successful acquire). */
uint16_t PbW2_GcBright(int set);
/* Whether the set's frame shows sharp-text glyph tiles (GcFrame.text):
 * the present then stamps the native glyphs over the picture. */
bool PbW2_GcText(int set);
/* The set's bottom-screen picture (GcFrame.bottom), 240x320 RGB5A1 in
 * bottom-framebuffer layout, and its MASTER_BRIGHT; NULL when the set
 * has none. Read between Acquire and Release, like the top. */
const uint16_t *PbW2_GcBottom(int set, uint16_t *bright);
/* The set's right-eye picture (a stereo set), same layout as the top;
 * NULL for a flat set. Read between Acquire and Release. */
const uint16_t *PbW2_GcRight(int set);
bool PbW2_GcStereo(int set);
void PbW2_GcRelease(void);
void PbW2_GcCounters(unsigned *emitted, unsigned *fenced, unsigned *recomposed, unsigned *refused);

#endif
