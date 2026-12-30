/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host test for the 60 fps field's math (nitro/fps60.c): pairing two
 * ticks' runs, the halfway vertex against a halfway camera, the camera
 * matrix for unpaired runs, the step-down and its return, and that
 * 60-tick content gets no in-between picture. Runs on the PC, no 3DS:
 *
 *   cc -O2 -DPBW2_FPS60_HOST_TEST -In3ds/nitro n3ds/tests/fps60_host.c n3ds/nitro/fps60.c -lm -o fps60_host
 *   ./fps60_host
 */
#include "fps60.h"
#include "native_wide.h"
#include "field_transition.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
static uint64_t s_tick;
uint64_t Fps60Test_Tick(void) { return s_tick; }

/* DS emit_vertex + viewport_vertex, float version. */
static void project(const int32_t m[16], const int16_t xyz[3], unsigned width, uint32_t vp, float v[9]) {
    float c[4];
    for (int i = 0; i < 4; ++i) {
        long long sum = (long long)xyz[0] * m[0 * 4 + i] + (long long)xyz[1] * m[1 * 4 + i] +
                        (long long)xyz[2] * m[2 * 4 + i] + 4096LL * m[3 * 4 + i];
        c[i] = (float)sum / (4096.0f * 4096.0f);
    }
    unsigned x0 = vp & 255, y0 = (vp >> 8) & 255, x1 = (vp >> 16) & 255, y1 = vp >> 24;
    float sx = (x1 - x0 + 1) * 0.5f, sy = (y1 - y0 + 1) * 0.5f;
    float iw = 1.0f / c[3];
    v[0] = (width - 256) / 2 + x0 + sx * (c[0] * iw + 1);
    v[1] = 192 - y0 - sy * (c[1] * iw + 1);
    v[2] = (c[2] * iw + 1) * 0.5f;
    v[3] = iw;
    v[4] = 3.0f * iw; v[5] = 5.0f * iw; v[6] = v[7] = v[8] = 31.0f * iw;
}

/* A camera: perspective-ish matrix with a translation (fx32). */
static void camera(int32_t m[16], double tx, double tz, double ty) {
    double p[16] = {1.2, 0, 0, 0, 0, 1.6, 0, 0, 0, 0, -1.01, -1, tx * 1.2, ty * 1.6, tz * -1.01 - 0.2, tz};
    for (int i = 0; i < 16; ++i) m[i] = (int32_t)lround(p[i] * 4096.0);
}

static int fails;
static void check(const char *what, double got, double want, double tol) {
    if (fabs(got - want) > tol) { printf("FAIL %s: got %f want %f\n", what, got, want); ++fails; }
}

/* Match the four dp4s in g3_mid.v.pica against the CPU path, including
 * perspective division, camera fallback, and the stored depth sign. */
static void check_mid(uint16_t run, const float v[9], unsigned width, bool wBuffer) {
    float rows[16], m[9];
    memcpy(m, v, sizeof m);
    PbW2_Fps60MidVertex(run, m);
    if (!PbW2_Fps60MidMatrix(run, wBuffer, rows)) {
        if (!wBuffer) { printf("FAIL shader matrix rejected\n"); ++fails; }
        return;
    }
    float w = 1 / v[3], mw = 1 / m[3];
    float in[] = {(v[0] * 2 / width - 1) * w, (v[1] / 96 - 1) * w,
                  wBuffer ? 0.25f - w : -v[2] * w, w};
    float want[] = {(m[0] * 2 / width - 1) * mw, (m[1] / 96 - 1) * mw,
                    wBuffer ? 0.25f - mw : -m[2] * mw, mw};
    for (int i = 0; i < 4; ++i) {
        float out = 0;
        for (int j = 0; j < 4; ++j) out += rows[4 * i + j] * in[j];
        check("shader", out, want[i], 0.0001);
    }
    NativeWide_MidMatrix(rows);
    in[0] *= 0.8f;
    in[1] *= 0.8f;
    for (int i = 0; i < 4; ++i) {
        float out = 0;
        for (int j = 0; j < 4; ++j) out += rows[4 * i + j] * in[j];
        check("native shader", out, i < 2 ? 0.8f * want[i] : want[i], 0.0001);
    }
}

int main(void) {
    const uint32_t vp = 0 | (0 << 8) | (255u << 16) | (191u << 24);
    const int16_t verts[4][3] = {{-4096, 0, 0}, {4096, 0, 0}, {0, 4096, -8192}, {2048, -2048, 4096}};
    int32_t a[16], b[16], mid[16];
    camera(a, 0.0, 10.0, 0.0);
    camera(b, 1.0, 9.0, 0.5);
    camera(mid, 0.5, 9.5, 0.25);
    PbW2_Fps60SetMode(1);
    PbW2_Fps60EndFrame(true, false); /* start recording */
    float rows[16];
    if (PbW2_Fps60MidMatrix(FPS60_NO_RUN, false, rows)) ++fails;
    /* tick 1: camera a; also an extra mesh that will vanish */
    for (int i = 0; i < 4; ++i) PbW2_Fps60Run(a, vp, verts[i]);
    s_tick = 1000;
    if (PbW2_Fps60Prepare(true, true, 320)) { printf("FAIL first frame prepared\n"); ++fails; }
    PbW2_Fps60EndFrame(true, false);
    /* tick 2: camera b */
    uint16_t runs[4];
    for (int i = 0; i < 4; ++i) runs[i] = PbW2_Fps60Run(b, vp, verts[i]);
    s_tick += (uint64_t)(33.3 * 268111.856);
    if (!PbW2_Fps60Prepare(true, true, 320)) { printf("FAIL second frame not prepared\n"); ++fails; }
    for (int i = 0; i < 4; ++i) {
        float v[9], want[9];
        project(b, verts[i], 320, vp, v);
        project(mid, verts[i], 320, vp, want);
        /* the halfway clip position: average of the two clip positions,
         * which for this test equals the halfway camera (linear in tx, tz) */
        check_mid(runs[i], v, 320, false);
        check_mid(runs[i], v, 320, true);
        check_mid(FPS60_NO_RUN, v, 320, false);
        PbW2_Fps60MidVertex(runs[i], v);
        for (int k = 0; k < 4; ++k) check("pos", v[k], want[k], k == 3 ? 1e-4 : 0.05);
        check("s", v[4] / v[3], 3.0, 1e-3);
        check("r", v[6] / v[3], 31.0, 1e-3);
    }
    /* unpaired run (NO_RUN) uses camera K */
    {
        float v[9], want[9];
        project(b, verts[0], 320, vp, v);
        project(mid, verts[0], 320, vp, want);
        PbW2_Fps60MidVertex(FPS60_NO_RUN, v);
        check("cam", v[0], want[0], 0.05);
    }
    PbW2_Fps60EndFrame(true, false);
    /* step-down: slow frames */
    for (int f = 0; f < 70; ++f) {
        for (int i = 0; i < 4; ++i) PbW2_Fps60Run((f & 1) ? a : b, vp, verts[i]);
        s_tick += (uint64_t)(40.0 * 268111.856);
        PbW2_Fps60Prepare(true, true, 320);
        PbW2_Fps60EndFrame(true, false);
    }
    for (int i = 0; i < 4; ++i) PbW2_Fps60Run(a, vp, verts[i]);
    s_tick += (uint64_t)(33.3 * 268111.856);
    if (PbW2_Fps60Prepare(true, true, 320)) { printf("FAIL not resting after slow frames\n"); ++fails; }
    PbW2_Fps60EndFrame(true, false);
    /* steady again: back on after the rest */
    int on = 0;
    for (int f = 0; f < 200; ++f) {
        for (int i = 0; i < 4; ++i) PbW2_Fps60Run((f & 1) ? a : b, vp, verts[i]);
        s_tick += (uint64_t)(33.3 * 268111.856);
        if (PbW2_Fps60Prepare(true, true, 320) && !on) { on = f; }
        PbW2_Fps60EndFrame(true, false);
    }
    if (!on) { printf("FAIL never came back on\n"); ++fails; } else printf("back on after %d frames\n", on);
    if (!on || on > 6) { printf("FAIL slow recovery %d\n", on); ++fails; }
    /* Loading spikes and repeated slow sections must never accumulate
     * an escalating lockout. Alternate intervals with measured field jitter. */
    for (int round = 0; round < 8; ++round) {
        for (int f = 0; f < 70; ++f) {
            for (int i = 0; i < 4; ++i) PbW2_Fps60Run((f & 1) ? a : b, vp, verts[i]);
            double ms = f < 20 ? 40.0 : f == 36 ? 330.0 : f % 10 == 0 ? 50.0 : 33.4;
            s_tick += (uint64_t)(ms * 268111.856);
            bool drawn = PbW2_Fps60Prepare(true, 1, 320);
            if ((f == 19 && drawn) || (ms >= 50.0 && drawn) || (f >= 27 && ms < 36 && !drawn)) {
                printf("FAIL cadence round %d frame %d\n", round, f);
                ++fails;
            }
            PbW2_Fps60EndFrame(true, false);
        }
    }
    /* Repeated three-refresh intervals can use GPU-only field poses.
     * Pauses, reused pictures, stereo and failed plans must disarm them. */
    PbW2_Fps60Reset();
    for (int f = 0; f < 120; ++f) {
        for (int i = 0; i < 4; ++i) PbW2_Fps60Run((f & 1) ? a : b, vp, verts[i]);
        bool shader = f != 24;
        bool gc = f != 40;
        bool reused = f == 56;
        double ms = f == 72 ? 75.0 : f == 92 ? 16.7 : f >= 108 ? 33.4 : 50.0;
        s_tick += (uint64_t)(ms * 268111.856);
        bool ok = PbW2_Fps60PrepareGpu(gc, 1, 320, shader);
        bool extra = PbW2_Fps60ShaderOnly();
        if (f == 12) {
            if (!extra) ++fails;
            PbW2_Fps60ShaderDeclined();
            if (PbW2_Fps60ShaderOnly()) ++fails;
        }
        if (f == 84) PbW2_Fps60NoteNoSet();
        if ((f < 6 && ok) || (ok && ms == 50.0 && !extra) ||
            ((f == 13 || f == 24 || f == 25 || f == 40 || f == 41 || f == 57 ||
              f == 72 || f == 73 || f == 85 || f == 92 || f == 93) && ok) ||
            ((f == 10 || f == 20 || f == 34 || f == 51 || f == 67 || f == 82 || f == 103) && !extra) ||
            (f >= 114 && (!ok || extra))) {
            printf("FAIL adaptive frame %d\\n",f);
            ++fails;
        }
        PbW2_Fps60EndFrame(true, reused);
    }
    for (int f = 0; f < 20; ++f) {
        for (int i = 0; i < 4; ++i) PbW2_Fps60Run((f & 1) ? a : b, vp, verts[i]);
        s_tick += (uint64_t)((f == 13 ? 50.0 : 33.4) * 268111.856);
        if (PbW2_Fps60PrepareGpu(true, 1, 320, true) && f == 13) ++fails;
        PbW2_Fps60EndFrame(true, false);
    }
    /* Exercise seamless travel, backtracking and a same-zone reload.
     * Signal the boundary while geometry is being recorded. */
    FieldTransition crossing = {0};
    for (unsigned pass = 0; pass < 4; ++pass) {
        unsigned zone = pass == 1 ? 444 : 446;
        unsigned generation = pass == 3 ? 2 : 1;
        for (unsigned f = 0; f < 42; ++f) {
            bool edge = f >= 36;
            bool changed = FieldTransition_Update(&crossing, zone, generation, edge);
            if (changed != (f == 0 || f == 36)) ++fails;
            for (int i = 0; i < 4; ++i) {
                PbW2_Fps60Run((f & 1) ? a : b, vp, verts[i]);
                if (i == 1 && (changed || edge)) PbW2_Fps60Transition();
            }
            s_tick += (uint64_t)((pass & 1 ? 50.0 : 33.4) * 268111.856);
            bool ok = PbW2_Fps60PrepareGpu(true, 1, 320, true);
            if ((ok && (edge || f < 12)) || (!ok && f >= 20 && !edge)) ++fails;
            PbW2_Fps60EndFrame(true, false);
        }
    }
    PbW2_Fps60Reset();
    /* two copies of one mesh drawn in the other order next tick: each
     * pairs with its own copy (the one that moved least) */
    {
        int32_t p1[16], p2[16], n1[16], n2[16];
        camera(p1, -3.0, 10.0, 0.0);
        camera(p2, 3.0, 10.0, 0.0);
        camera(n1, -2.8, 10.0, 0.0);
        camera(n2, 2.6, 10.0, 0.0);
        for (int i = 0; i < 4; ++i) PbW2_Fps60Run(p1, vp, verts[i]);
        for (int i = 0; i < 4; ++i) PbW2_Fps60Run(p2, vp, verts[i]);
        s_tick += (uint64_t)(33.3 * 268111.856);
        PbW2_Fps60Prepare(true, true, 320);
        PbW2_Fps60EndFrame(true, false);
        uint16_t r2 = 0, r1 = 0;
        for (int i = 0; i < 4; ++i) r2 = PbW2_Fps60Run(n2, vp, verts[i]);
        for (int i = 0; i < 4; ++i) r1 = PbW2_Fps60Run(n1, vp, verts[i]);
        s_tick += (uint64_t)(33.3 * 268111.856);
        if (!PbW2_Fps60Prepare(true, true, 320)) { printf("FAIL swapped copies not prepared\n"); ++fails; }
        int32_t m1[16], m2[16];
        camera(m1, -2.9, 10.0, 0.0);
        camera(m2, 2.8, 10.0, 0.0);
        float v[9], want[9];
        project(n2, verts[1], 320, vp, v);
        project(m2, verts[1], 320, vp, want);
        PbW2_Fps60MidVertex(r2, v);
        check("copy 2", v[0], want[0], 0.05);
        project(n1, verts[1], 320, vp, v);
        project(m1, verts[1], 320, vp, want);
        PbW2_Fps60MidVertex(r1, v);
        check("copy 1", v[0], want[0], 0.05);
        PbW2_Fps60EndFrame(true, false);
    }
    /* 60-tick content never prepared */
    int any = 0;
    for (int f = 0; f < 10; ++f) {
        for (int i = 0; i < 4; ++i) PbW2_Fps60Run((f & 1) ? a : b, vp, verts[i]);
        s_tick += (uint64_t)(16.7 * 268111.856);
        any |= PbW2_Fps60Prepare(true, true, 320);
        PbW2_Fps60EndFrame(true, false);
    }
    if (any) { printf("FAIL 60-tick frames prepared\n"); ++fails; }
    /* 60 fps battles (battle60) on, field fps60 off: battle frames
     * (scene 2) at the 30-a-second cadence are prepared, field
     * frames (scene 1) are not, and the first battle frame after the
     * field is never paired with a field frame. */
    PbW2_Fps60SetMode(0);
    PbW2_Fps60SetBattle(1);
    any = 0;
    for (int f = 0; f < 6; ++f) {
        for (int i = 0; i < 4; ++i) PbW2_Fps60Run((f & 1) ? a : b, vp, verts[i]);
        s_tick += (uint64_t)(33.4 * 268111.856);
        any |= PbW2_Fps60Prepare(true, 1, 320);
        PbW2_Fps60EndFrame(true, false);
    }
    if (any) { printf("FAIL field frames prepared with only battle60 on\n"); ++fails; }
    {
        int first = -1, prepared = 0;
        for (int f = 0; f < 6; ++f) {
            for (int i = 0; i < 4; ++i) PbW2_Fps60Run((f & 1) ? a : b, vp, verts[i]);
            s_tick += (uint64_t)(33.4 * 268111.856);
            bool on = PbW2_Fps60Prepare(true, 2, 256);
            if (f == 0) first = on;
            prepared += on;
            PbW2_Fps60EndFrame(true, false);
        }
        if (first) { printf("FAIL first battle frame paired with the field\n"); ++fails; }
        if (prepared < 3) { printf("FAIL battle frames prepared %d of 6\n", prepared); ++fails; }
    }
    /* Battle-only, including two/three-refresh mixes and recovery.
     * A rejected GPU plan, changed viewport or disabled setting must
     * break the streak and cannot fall back to CPU work at 50 ms. */
    PbW2_Fps60Reset();
    for (int f = 0; f < 150; ++f) {
        if (f == 78) PbW2_Fps60SetBattle(0);
        if (f == 80) PbW2_Fps60SetBattle(1);
        if (f == 92) PbW2_Fps60Transition();
        int scene = f == 106 ? 1 : 2;
        double ms = f < 24 ? (f % 3 ? 50.0 : 33.33) : f < 40 ? 44.7 : f == 68 ? 66.67 : f >= 128 ? 33.33 : 50.0;
        for (int i = 0; i < 4; ++i) PbW2_Fps60Run((f & 1) ? a : b, vp, verts[i]);
        s_tick += (uint64_t)(ms * 268111.856);
        bool ok = PbW2_Fps60PrepareGpu(f != 58, scene, f == 48 ? 256 : 320, f != 38);
        bool extra = PbW2_Fps60ShaderOnly();
        if ((f >= 16 && f < 38) || f == 46 || f == 56 || f == 66 || f == 76 ||
            f == 90 || f == 104 || f == 116 || f == 126) {
            if (!ok || !extra) { printf("FAIL missing battle pose %d\n", f); ++fails; }
        }
        if (f == 116) {
            PbW2_Fps60ShaderDeclined();
            if (PbW2_Fps60ShaderOnly()) ++fails;
        }
        if ((f == 38 || f == 39 || f == 48 || f == 49 || f == 58 || f == 59 ||
             f == 68 || f == 69 || (f >= 78 && f <= 81) || f == 92 || f == 93 ||
             f == 106 || f == 107 || f == 117) && ok) {
            printf("FAIL unsafe battle pose %d\n", f);
            ++fails;
        }
        if (f >= 136 && (!ok || extra)) ++fails;
        PbW2_Fps60EndFrame(true, false);
    }
    PbW2_Fps60SetBattle(0);
    any = 0;
    for (int f = 0; f < 4; ++f) {
        for (int i = 0; i < 4; ++i) PbW2_Fps60Run((f & 1) ? a : b, vp, verts[i]);
        s_tick += (uint64_t)(33.4 * 268111.856);
        any |= PbW2_Fps60Prepare(true, 2, 256);
        PbW2_Fps60EndFrame(true, false);
    }
    if (any) { printf("FAIL battle frames prepared with battle60 off\n"); ++fails; }
    /* Start in sustained pressure, then repeat one three-refresh frame
     * every four, five or six updates. Compare both scene settings. */
    for (int scene = 1; scene <= 2; ++scene) {
        PbW2_Fps60SetMode(scene == 1);
        PbW2_Fps60SetBattle(scene == 2);
        for (int period = 4; period <= 6; ++period) {
            for (int shader = 0; shader <= 1; ++shader) {
                PbW2_Fps60Reset();
                for (int f = -36; f < 96; ++f) {
                    bool late = f < 0 || f % period == 0;
                    for (int i = 0; i < 4; ++i) PbW2_Fps60Run((f & 1) ? a : b, vp, verts[i]);
                    /* One overrun must skip only its own picture. */
                    bool overrun = period == 4 && shader && f == 70;
                    double ms = overrun ? 56.0 : late ? 50.0 : 33.33;
                    s_tick += (uint64_t)(ms * 268111.856);
                    bool ok = PbW2_Fps60PrepareGpu(true, scene, 320, shader);
                    bool gpuOnly = PbW2_Fps60ShaderOnly();
                    if (f >= 12) {
                        /* Five steady intervals restore ordinary pictures.
                         * Shorter runs still need the shader under pressure. */
                        bool expected = !overrun && (period == 6 ? !late : shader != 0);
                        if (ok != expected || gpuOnly != (expected && period < 6)) {
                            printf("FAIL recovery scene %d period %d shader %d frame %d\n",
                                   scene, period, shader, f);
                            ++fails;
                        }
                    }
                    PbW2_Fps60EndFrame(true, false);
                }
            }
        }
    }
    PbW2_Fps60SetBattle(0);
    printf(fails ? "%d failures\n" : "all passed\n", fails);
    return fails != 0;
}
