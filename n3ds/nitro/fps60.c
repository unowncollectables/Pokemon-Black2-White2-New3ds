/* SPDX-License-Identifier: GPL-3.0-or-later */
/* 60 fps field: in-between 3D pictures (setting fps60, PERF tab,
 * default on). 60 fps battles (setting battle60) use them too: with
 * that on, a battle draws its 3D on every second tick
 * (source/battle60.c), the same 30-a-second cadence as the field, and
 * its frames get the same in-between pictures. The two settings are
 * independent; each scene follows its own.
 *
 * The field ticks 30 times a second: each tick draws one 3D picture and
 * the LCD shows it for two refreshes. With this on, the first of the two
 * refreshes shows a picture of the 3D world halfway between the previous
 * tick and this one, and the second shows the real one. The game runs
 * exactly as before: its logic, timing, saves and the 2D layers are not
 * touched. It is SoulSilver's fps60 (docs/archive/FPS60_INBETWEEN.md in
 * that port) rebuilt on this port's renderer.
 *
 * How the halfway picture is made:
 * - Recording (g3_raster.c emit_vertex): every vertex the field draws
 *   belongs to a run, the stretch of vertices drawn under one clip matrix
 *   (position x projection). A run keeps its matrix, its VIEWPORT and a
 *   hash of its object-space vertices, so the same model drawn next tick
 *   has the same hash whatever its matrix.
 * - Pairing (Prepare, once per new 3D frame): each run of this tick is
 *   paired with the previous tick's run of the same hash and vertex
 *   count; among several (map blocks and sprites share meshes) the one
 *   whose matrix moved least wins. A pair gives the run one matrix K that
 *   carries a clip-space vertex of this tick halfway back to where the
 *   same object-space vertex was last tick: c_mid = c * K with
 *   K = (I + Cnow^-1 * Cprev) / 2 (DS row vectors). Skinned and animated
 *   models pair per matrix, so their bones move halfway too. Runs with
 *   no partner (an object that appeared, a mesh that changed) and pairs
 *   that moved more than about a third of the screen (a different
 *   object, a warp) take the camera's K: the K of the biggest paired run,
 *   which is static scenery, so they at least move with the world.
 * - Drawing (g3_raster.c render_eye_with_pica): the frame's triangles are
 *   normally walked twice. With fps60_gpu the raster first checks that
 *   matrix spans can replay the real frame through the halfway shader.
 *   Unsupported adaptive poses are skipped. On ordinary frames a CPU
 *   fallback moves each vertex by its run's K (back
 *   to clip space through the run's viewport, times K, and through the
 *   viewport again) and becomes the in-between picture; the second walk
 *   is the real picture, unchanged. Clipped triangles take their first
 *   vertex's run.
 * - Composing (g3_pica.c PbW2_PicaFinish): both pictures are drawn and
 *   composed with this tick's 2D layers in the same GPU frame, into two
 *   compositor sets. The present shows the in-between set first and the
 *   real set on the next refresh (PbW2_GcNewestDone). The real picture is
 *   therefore on screen one refresh (16.7 ms) later than without fps60.
 *
 * Where it applies: field and battle frames composed on the GPU
 * (DRAW, widescreen, 3D slider down). Normally 24 to 45 ms between
 * source frames. Stable slower movement can use the GPU-only path.
 * Already smooth content, still images and long pauses stay untouched.
 *
 * Step down on sustained pressure, never a single loading spike. The
 * last twelve moving intervals decide when to stop. Five healthy ones
 * in succession are enough to resume, regardless of earlier slowdowns.
 * Each picture still has to pass the cadence and pairing gates.
 *
 * Worst case: a model whose pairing is wrong (two identical meshes that
 * swapped places, a mesh that changed shape) shows in the wrong place for
 * one refresh; triangles culled or clipped in this tick but visible in
 * between are missing for one refresh. */
#include "fps60.h"
#include "field_cadence.h"

#include <math.h>
#include <string.h>

#ifdef PBW2_FPS60_HOST_TEST
uint64_t Fps60Test_Tick(void);
#define FPS60_TICK() Fps60Test_Tick()
static void Log_Line(const char *tag, const char *fmt, ...) {
    (void)tag;
    (void)fmt;
}
#else
#include "log.h"
extern unsigned long long svcGetSystemTick(void);
#define FPS60_TICK() ((uint64_t)svcGetSystemTick())
#endif

enum {
    RUNS = 1536,
    HASH_SLOTS = 4096,
    RING = 12,
    /* One three-refresh update every six leaves only five clean ones.
     * Requiring six here can leave the ordinary path resting forever. */
    RECOVER = 5,
    WIDTH = 256,
    HEIGHT = 192,
};
#define TICKS_PER_MS 268111.856

typedef struct {
    int32_t fx[16]; /* the clip matrix, fx32, row-major */
    uint32_t viewport, hash, verts;
} Run;

typedef struct {
    Run run[RUNS];
    unsigned count;
    bool overflow;
} RunTable;

static RunTable s_tables[2];
static RunTable *s_cur = &s_tables[0], *s_prev = &s_tables[1];
static bool s_prevValid;     /* s_prev is the previous GPU frame's, complete */
static bool s_rec;           /* recording this frame (game thread / drained worker) */
static int s_mode;           /* settings, MODE_* bits, written by the settings, read at frame ends */
static int s_seenScene = -1; /* the scene of the last frame prepared, -1 before the first */
enum { MODE_FIELD = 1, MODE_BATTLE = 2, SCENE_FIELD = 1, SCENE_BATTLE = 2 };

/* This frame's pairing, valid from Prepare to EndFrame. */
static float s_k[RUNS][16];
static uint8_t s_kind[RUNS]; /* 0 as is, 1 own K, 2 camera K */
static float s_camK[16];
static bool s_haveCam;
static uint32_t s_camViewport;
static unsigned s_width = WIDTH;
static bool s_prepared;

static int16_t s_head[HASH_SLOTS];
static int16_t s_next[RUNS];
static bool s_used[RUNS];

/* Cadence and step-down. */
static uint64_t s_lastNew, s_midStart;
static unsigned s_reusedSince;
static float s_ring[RING];
static unsigned s_ringCount, s_ringPos;
static bool s_resting;
static unsigned s_steady;
static FieldCadence s_fieldCadence;
static bool s_shaderOnly;
static unsigned s_transition;
static unsigned s_settle;

void PbW2_Fps60Transition(void) {
    /* The recording tables belong to the geometry worker until publish. */
    __atomic_store_n(&s_transition, 1, __ATOMIC_RELEASE);
}

static struct {
    uint64_t windowStart, midTicks;
    unsigned newFrames, slow, drawn, dropped, noSet, rests, pairedVerts, totalVerts;
    double intervalSum;
    unsigned skipScene, skipGc, skipInterval, skipRest, skipPair;
    unsigned extra, declined, battleExtra, battleDeclined;
} s_stats;
static unsigned s_shown; /* present thread, atomic */

void PbW2_Fps60SetMode(int mode) {
    if (mode)
        __atomic_fetch_or(&s_mode, MODE_FIELD, __ATOMIC_RELAXED);
    else
        __atomic_fetch_and(&s_mode, ~MODE_FIELD, __ATOMIC_RELAXED);
}

void PbW2_Fps60SetBattle(int mode) {
    if (mode)
        __atomic_fetch_or(&s_mode, MODE_BATTLE, __ATOMIC_RELAXED);
    else
        __atomic_fetch_and(&s_mode, ~MODE_BATTLE, __ATOMIC_RELAXED);
}

bool PbW2_Fps60Recording(void) {
    return s_rec;
}

uint16_t PbW2_Fps60Run(const void *clipFx, uint32_t viewport, const int16_t xyz[3]) {
    RunTable *t = s_cur;
    Run *r = t->count ? &t->run[t->count - 1] : NULL;
    if (!r || r->viewport != viewport || memcmp(r->fx, clipFx, sizeof r->fx)) {
        if (t->count == RUNS) {
            t->overflow = true;
            return FPS60_NO_RUN;
        }
        r = &t->run[t->count++];
        memcpy(r->fx, clipFx, sizeof r->fx);
        r->viewport = viewport;
        r->hash = 2166136261u;
        r->verts = 0;
    }
    uint32_t h = r->hash ^ ((uint32_t)(uint16_t)xyz[0] | (uint32_t)(uint16_t)xyz[1] << 16);
    h *= 0x9e3779b1u;
    h ^= (uint16_t)xyz[2];
    h *= 0x85ebca6bu;
    r->hash = h ^ (h >> 15);
    ++r->verts;
    return (uint16_t)(r - t->run);
}

/* out = inverse(m), 4x4 row-major in double; false when singular. */
static bool invert4(const double m[16], double out[16]) {
    double a[4][8];
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            a[r][c] = m[r * 4 + c];
            a[r][c + 4] = r == c;
        }
    }
    double scale = 0.0;
    for (int i = 0; i < 16; ++i) scale = fmax(scale, fabs(m[i]));
    if (scale == 0.0) return false;
    for (int c = 0; c < 4; ++c) {
        int pivot = c;
        for (int r = c + 1; r < 4; ++r)
            if (fabs(a[r][c]) > fabs(a[pivot][c])) pivot = r;
        if (fabs(a[pivot][c]) < scale * 1e-9) return false;
        if (pivot != c) {
            for (int k = 0; k < 8; ++k) {
                double t = a[c][k];
                a[c][k] = a[pivot][k];
                a[pivot][k] = t;
            }
        }
        double inv = 1.0 / a[c][c];
        for (int k = 0; k < 8; ++k) a[c][k] *= inv;
        for (int r = 0; r < 4; ++r) {
            if (r == c || a[r][c] == 0.0) continue;
            double f = a[r][c];
            for (int k = 0; k < 8; ++k) a[r][k] -= f * a[c][k];
        }
    }
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) out[r * 4 + c] = a[r][c + 4];
    return true;
}

/* Where a run's object origin lands on screen (normalised), from its
 * matrix's translation row; false behind the eye. */
static bool origin_ndc(const int32_t fx[16], double *x, double *y) {
    double w = fx[15];
    if (w < 1.0) return false;
    *x = fx[12] / w;
    *y = fx[13] / w;
    return true;
}

/* K = (I + Cnow^-1 * Cprev) / 2 for one pair; false when the pair is
 * not usable (singular matrix, or the object jumped). */
static bool pair_k(const Run *now, const Run *prev, float k[16]) {
    double x0, y0, x1, y1;
    if (origin_ndc(now->fx, &x0, &y0) && origin_ndc(prev->fx, &x1, &y1) &&
        (fabs(x0 - x1) > 0.6 || fabs(y0 - y1) > 0.6))
        return false;
    double cn[16], cp[16], inv[16];
    for (int i = 0; i < 16; ++i) {
        cn[i] = now->fx[i] / 4096.0;
        cp[i] = prev->fx[i] / 4096.0;
    }
    if (!invert4(cn, inv)) return false;
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            double t = 0.0;
            for (int j = 0; j < 4; ++j) t += inv[r * 4 + j] * cp[j * 4 + c];
            k[r * 4 + c] = (float)(0.5 * (t + (r == c)));
        }
    }
    return true;
}

static uint64_t translation_distance(const Run *a, const Run *b) {
    uint64_t d = 0;
    for (int i = 12; i < 16; ++i) {
        int64_t t = (int64_t)a->fx[i] - b->fx[i];
        d += (uint64_t)(t < 0 ? -t : t);
    }
    return d;
}

/* Pairs s_cur with s_prev; returns the share of this frame's vertices
 * whose run found a partner, in percent. */
static unsigned pair_runs(void) {
    memset(s_head, 0xff, sizeof s_head);
    for (unsigned i = 0; i < s_prev->count; ++i) {
        unsigned slot = s_prev->run[i].hash & (HASH_SLOTS - 1);
        s_next[i] = s_head[slot];
        s_head[slot] = (int16_t)i;
        s_used[i] = false;
    }
    uint32_t paired = 0, total = 0, camVerts = 0;
    s_haveCam = false;
    for (unsigned i = 0; i < s_cur->count; ++i) {
        const Run *now = &s_cur->run[i];
        total += now->verts;
        s_kind[i] = 2;
        int best = -1;
        uint64_t bestDistance = 0;
        for (int j = s_head[now->hash & (HASH_SLOTS - 1)]; j >= 0; j = s_next[j]) {
            const Run *prev = &s_prev->run[j];
            if (s_used[j] || prev->hash != now->hash || prev->verts != now->verts) continue;
            uint64_t d = translation_distance(now, prev);
            if (best < 0 || d < bestDistance) {
                best = j;
                bestDistance = d;
            }
        }
        if (best < 0) continue;
        const Run *prev = &s_prev->run[best];
        if (!memcmp(now->fx, prev->fx, sizeof now->fx)) {
            s_kind[i] = 0;
        } else if (pair_k(now, prev, s_k[i])) {
            s_kind[i] = 1;
        } else {
            continue;
        }
        s_used[best] = true;
        paired += now->verts;
        if (now->verts > camVerts) {
            camVerts = now->verts;
            s_camViewport = now->viewport;
            if (s_kind[i] == 1) {
                memcpy(s_camK, s_k[i], sizeof s_camK);
            } else {
                for (int e = 0; e < 16; ++e) s_camK[e] = (e % 5) == 0;
            }
            s_haveCam = true;
        }
    }
    s_stats.pairedVerts += paired;
    s_stats.totalVerts += total;
    return total ? (unsigned)((uint64_t)paired * 100 / total) : 0;
}

static void ring_reset(void) {
    s_ringCount = s_ringPos = s_steady = 0;
}

static void push_interval(float ms) {
    /* Pauses are rejected by the per-frame cadence check. Do not
     * charge a whole doorway or a settings visit to the next walk. */
    s_ring[s_ringPos] = fminf(ms, 50.0f);
    s_ringPos = (s_ringPos + 1) % RING;
    if (s_ringCount < RING) ++s_ringCount;
    if (s_resting) {
        s_steady = ms >= 24.0f && ms <= 36.0f ? s_steady + 1 : 0;
        if (s_steady >= RECOVER) {
            s_resting = false;
            ring_reset();
            Log_Line("FPS60", "back on after %u steady intervals", RECOVER);
            return;
        }
    }
    if (s_ringCount < RING) return;
    float sum = 0.0f;
    unsigned slow = 0;
    for (unsigned i = 0; i < RING; ++i) {
        sum += s_ring[i];
        slow += s_ring[i] > 36.0f;
    }
    float avg = sum / RING;
    if (!s_resting && (avg > 38.5f || slow >= 5)) {
        s_resting = true;
        ++s_stats.rests;
        ring_reset();
        Log_Line("FPS60", "rest: %s %u intervals avg %.1f ms capped, %u over 36 ms",
                 s_seenScene == SCENE_BATTLE ? "battle" : "field", RING, (double)avg, slow);
    } else if (s_resting && avg <= 35.5f && slow <= 2) {
        s_resting = false;
        ring_reset();
        Log_Line("FPS60", "back on: %u intervals avg %.1f ms capped", RING, (double)avg);
    }
}

static void maybe_log(void) {
    uint64_t now = FPS60_TICK();
    if (!s_stats.windowStart) s_stats.windowStart = now;
    if (now - s_stats.windowStart < (uint64_t)(TICKS_PER_MS * 8000.0)) return;
    unsigned shown = __atomic_exchange_n(&s_shown, 0, __ATOMIC_RELAXED);
    if (__atomic_load_n(&s_mode, __ATOMIC_RELAXED) || s_stats.drawn || shown) {
        unsigned n = s_stats.newFrames;
        Log_Line("FPS60",
                 "8 s: %u new 3D frames (avg %.1f ms, %u over 36 ms); in-between drawn %u, shown %u, dropped %u "
                 "(arena %u, no set %u), "
                 "avg cost %u us; paired %u%% of vertices; skipped: scene off %u, not GPU-composed %u, cadence %u, "
                 "resting %u, pairing %u; %s, last scene %s (settings fps60 field, battle60 battle, PERF tab)",
                 n, n ? s_stats.intervalSum / n : 0.0, s_stats.slow, s_stats.drawn, shown, s_stats.dropped + s_stats.noSet,
                 s_stats.dropped, s_stats.noSet,
                 s_stats.drawn ? (unsigned)(s_stats.midTicks / s_stats.drawn * 1000 / (uint64_t)TICKS_PER_MS) : 0,
                 s_stats.totalVerts ? (unsigned)((uint64_t)s_stats.pairedVerts * 100 / s_stats.totalVerts) : 0,
                 s_stats.skipScene, s_stats.skipGc, s_stats.skipInterval, s_stats.skipRest, s_stats.skipPair,
                 s_resting ? "resting" : "on", s_seenScene == SCENE_BATTLE ? "battle" : "field");
    }
    if (s_stats.extra || s_stats.declined)
        Log_Line("FPS60", "adaptive field: %u GPU halfway plans, %u declined", s_stats.extra, s_stats.declined);
    if (s_stats.battleExtra || s_stats.battleDeclined)
        Log_Line("FPS60", "adaptive battle: %u GPU halfway plans, %u declined",
                 s_stats.battleExtra, s_stats.battleDeclined);
    uint64_t start = now;
    memset(&s_stats, 0, sizeof s_stats);
    s_stats.windowStart = start;
}

bool PbW2_Fps60Prepare(bool gc, int scene, unsigned width) {
    return PbW2_Fps60PrepareGpu(gc, scene, width, false);
}

bool PbW2_Fps60ShaderOnly(void) {
    return s_prepared && s_shaderOnly;
}

void PbW2_Fps60ShaderDeclined(void) {
    if (PbW2_Fps60ShaderOnly()) {
        if (s_seenScene == SCENE_BATTLE)
            ++s_stats.battleDeclined;
        else
            ++s_stats.declined;
        s_prepared = false;
        s_fieldCadence = (FieldCadence){0};
    }
}

bool PbW2_Fps60PrepareGpu(bool gc, int scene, unsigned width, bool shader) {
    s_prepared = s_shaderOnly = false;
    uint64_t now = FPS60_TICK();
    float ms = s_lastNew ? (float)((double)(now - s_lastNew) / TICKS_PER_MS) : 0.0f;
    s_lastNew = now;
    unsigned reusedSince = s_reusedSince;
    s_reusedSince = 0;
    int mode = __atomic_load_n(&s_mode, __ATOMIC_RELAXED);
    /* Invalidate history even when the intervening scene is disabled or
     * still settling. No pose or timing sample may cross that boundary. */
    bool changed = scene != s_seenScene;
    s_seenScene = scene;
    bool transition = __atomic_exchange_n(&s_transition, 0, __ATOMIC_ACQ_REL);
    if (changed || transition) {
        ring_reset();
        s_resting = false;
        s_fieldCadence = (FieldCadence){0};
        s_prevValid = false;
    }
    if (transition) s_settle = 12;
    if (s_settle && scene == SCENE_FIELD) {
        if (gc && !reusedSince && ms >= 24.f && ms <= 54.f) --s_settle;
        return false;
    }
    if (changed || transition) ms = 0.0f;
    bool on = (scene == SCENE_FIELD && (mode & MODE_FIELD)) || (scene == SCENE_BATTLE && (mode & MODE_BATTLE));
    bool eligible = on && shader && gc && !reusedSince && s_prevValid && width == 320;
    bool adaptive = FieldCadence_Admit(&s_fieldCadence, eligible, ms);
    if (!on) {
        if (mode) ++s_stats.skipScene;
        return false;
    }
    bool cadence = ms >= 24.0f && ms <= 45.0f;
    /* A gap after reused (unchanged) frames is the scene standing still,
     * not the field running slow. */
    if (ms > 0.0f && (!reusedSince || cadence)) { /* Count only moving intervals. */
        ++s_stats.newFrames;
        s_stats.intervalSum += ms;
        s_stats.slow += ms > 36.0f;
        if (gc) push_interval(ms);
    }
    if (!gc) {
        /* The stereo / CPU path cannot spend time on halfway frames.
         * Start measuring again when the compositor is available. */
        ring_reset();
        s_resting = false;
        ++s_stats.skipGc;
        return false;
    }
    /* While resting, a timely update can use the shader even as the
     * previous late sample ages out. A lone late update still cannot. */
    bool extra = (adaptive && !cadence) || (s_resting && (adaptive || FieldCadence_Timely(&s_fieldCadence)));
    if (!cadence && !extra) {
        ++s_stats.skipInterval;
        return false;
    }
    if (s_resting && !extra) {
        ++s_stats.skipRest;
        return false;
    }
    if (!s_prevValid || !s_cur->count || s_cur->overflow || pair_runs() < (extra ? 90u : 50u) || !s_haveCam) {
        if (extra) s_fieldCadence = (FieldCadence){0};
        ++s_stats.skipPair;
        return false;
    }
    s_width = width;
    s_shaderOnly = extra;
    s_prepared = true;
    return true;
}

/* Reuse the real vertex buffer, following SoulSilver's g3gpu.c. The DS
 * matrix K acts on row vectors. PICA receives (sx*x, -y, -(z+w)/2, w)
 * on the full viewport. Change basis on both sides of K and transpose
 * once per run so four dp4 instructions can replace the CPU vertex walk.
 * W depth has discarded clip Z. Only use it when X, Y and W are
 * independent of Z, preserving depthScale = pica.z + pica.w. */
bool PbW2_Fps60MidMatrix(uint16_t run, bool wBuffer, float rows[16]) {
    if (!s_prepared || !s_width) return false;
    bool known = run < s_cur->count;
    uint32_t vp = known ? s_cur->run[run].viewport : s_camViewport;
    if (vp != 0xbfff0000u) return false;
    if (known && s_kind[run] == 0) {
        memset(rows, 0, 16 * sizeof(float));
        rows[0] = rows[5] = rows[10] = rows[15] = 1.0f;
        return true;
    }
    const float *k = known && s_kind[run] == 1 ? s_k[run] : s_camK;
    if (wBuffer && (k[8] != 0 || k[9] != 0 || k[11] != 0)) return false;
    float sx = (float)WIDTH / s_width;
    for (int j = 0; j < 4; ++j) {
        float c[4];
        for (int i = 0; i < 4; ++i) {
            if (j == 0) c[i] = k[i] / sx;
            if (j == 1) c[i] = -k[4 + i];
            if (j == 2) c[i] = -2 * k[8 + i];
            if (j == 3) c[i] = k[12 + i] - k[8 + i];
        }
        rows[j] = sx * c[0];
        rows[4 + j] = -c[1];
        rows[8 + j] = wBuffer ? (float)(j >= 2) - c[3] : -0.5f * (c[2] + c[3]);
        rows[12 + j] = c[3];
    }
    for (int i = 0; i < 16; ++i)
        if (!isfinite(rows[i]) || fabsf(rows[i]) > 64.0f) return false;
    return true;
}

void PbW2_Fps60MidVertex(uint16_t run, float v[9]) {
    if (!s_prepared) return;
    const float *k;
    uint32_t vp;
    if (run < s_cur->count && s_kind[run] != 2) {
        if (s_kind[run] == 0) return;
        k = s_k[run];
        vp = s_cur->run[run].viewport;
    } else {
        k = s_camK;
        vp = run < s_cur->count ? s_cur->run[run].viewport : s_camViewport;
    }
    float iw = v[3];
    if (!(iw > 0.0f)) return;
    unsigned x0 = vp & 255, y0 = (vp >> 8) & 255, x1 = (vp >> 16) & 255, y1 = (vp >> 24) & 255;
    float sx = (x1 - x0 + 1) * 0.5f, sy = (y1 - y0 + 1) * 0.5f;
    float off = (float)((s_width - WIDTH) / 2 + x0);
    float wc = 1.0f / iw;
    float c[4] = {((v[0] - off) / sx - 1.0f) * wc, ((HEIGHT - y0 - v[1]) / sy - 1.0f) * wc, (2.0f * v[2] - 1.0f) * wc,
                  wc};
    float n[4];
    for (int i = 0; i < 4; ++i) n[i] = c[0] * k[i] + c[1] * k[4 + i] + c[2] * k[8 + i] + c[3] * k[12 + i];
    if (n[3] < 0.000001f) return;
    float niw = 1.0f / n[3];
    v[0] = off + sx * (n[0] * niw + 1.0f);
    v[1] = HEIGHT - y0 - sy * (n[1] * niw + 1.0f);
    v[2] = (n[2] * niw + 1.0f) * 0.5f;
    v[3] = niw;
    float ratio = niw * wc;
    for (int i = 4; i < 9; ++i) v[i] *= ratio;
}

void PbW2_Fps60MidBegin(void) {
    s_midStart = FPS60_TICK();
}

void PbW2_Fps60MidEnd(bool drawn) {
    if (drawn) {
        if (s_shaderOnly) {
            if (s_seenScene == SCENE_BATTLE)
                ++s_stats.battleExtra;
            else
                ++s_stats.extra;
        }
        ++s_stats.drawn;
        s_stats.midTicks += FPS60_TICK() - s_midStart;
    } else {
        if (s_shaderOnly) s_fieldCadence = (FieldCadence){0};
        ++s_stats.dropped;
    }
}

void PbW2_Fps60EndFrame(bool gpu, bool reused) {
    bool complete = s_rec && gpu && !s_cur->overflow;
    RunTable *t = s_prev;
    s_prev = s_cur;
    s_cur = t;
    s_cur->count = 0;
    s_cur->overflow = false;
    s_prevValid = complete;
    s_prepared = false;
    if (reused) ++s_reusedSince;
    /* Record the next frame when its scene's setting is on: the scene
     * of the frame just prepared (any, before the first). */
    int mode = __atomic_load_n(&s_mode, __ATOMIC_RELAXED);
    s_rec = s_seenScene == SCENE_FIELD    ? (mode & MODE_FIELD) != 0
            : s_seenScene == SCENE_BATTLE ? (mode & MODE_BATTLE) != 0
            : s_seenScene < 0             ? mode != 0
                                          : false;
    if (!s_rec || reused || !complete) s_fieldCadence = (FieldCadence){0};
    if (!s_rec) {
        s_resting = false;
        ring_reset();
    }
    maybe_log();
}

void PbW2_Fps60Reset(void) {
    s_tables[0].count = s_tables[1].count = 0;
    s_tables[0].overflow = s_tables[1].overflow = false;
    s_prevValid = s_prepared = false;
    s_fieldCadence = (FieldCadence){0};
    __atomic_store_n(&s_transition, 0, __ATOMIC_RELAXED);
    s_settle = 0;
    s_lastNew = 0;
    s_reusedSince = 0;
    s_resting = false;
    ring_reset();
}

void PbW2_Fps60NoteNoSet(void) {
    s_fieldCadence = (FieldCadence){0};
    ++s_stats.noSet;
}

void PbW2_Fps60NoteShown(void) {
    __atomic_fetch_add(&s_shown, 1, __ATOMIC_RELAXED);
}
