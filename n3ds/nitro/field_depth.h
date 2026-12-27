/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>

/* SoulSilver's DEEP / POP anchors, using reciprocal W already available
 * in B2W2 after clipping. Each frame uses one curve for both eyes. */
typedef struct {
    unsigned n;
    float iw, depth;
} FieldDepthBin;

typedef struct {
    FieldDepthBin bins[224], centre;
    unsigned samples, mode, missed;
    float plane, gain;
} FieldDepth;

static inline void field_depth_add(FieldDepth *d, float iw, float z, int centre) {
    if (!(iw > 0 && iw < 1000 && z >= 0 && z <= 1)) return;
    /* Ascending distance, at eight bins per power of two. */
    uint32_t bits;
    memcpy(&bits, &iw, sizeof bits);
    int index = (135 << 3) - (int)(bits >> 20);
    if (index < 0) index = 0;
    if (index > 223) index = 223;
    FieldDepthBin *bin = &d->bins[index];
    bin->n++;
    bin->iw += iw;
    bin->depth += 1 - z;
    ++d->samples;
    if (centre) {
        d->centre.n++;
        d->centre.iw += iw;
        d->centre.depth += 1 - z;
    }
}

static inline const FieldDepthBin *field_depth_at(const FieldDepth *d, unsigned percentile) {
    unsigned left = d->samples * percentile / 100;
    for (int i = 0; i < 224; ++i) {
        if (d->bins[i].n > left) return &d->bins[i];
        left -= d->bins[i].n;
    }
    return NULL;
}

static inline int field_depth_fit(FieldDepth *d) {
    if (d->samples < 64 || (d->mode == 2 && d->centre.n < 8)) return 0;
    const FieldDepthBin *nearBin = field_depth_at(d, 3);
    const FieldDepthBin *mid = field_depth_at(d, 50);
    const FieldDepthBin *farBin = field_depth_at(d, 90);
    if (!nearBin || !mid || !farBin) return 0;
    const FieldDepthBin *anchor = d->mode == 2 ? &d->centre : nearBin;
    float a = anchor->iw / anchor->n, b = farBin->iw / farBin->n;
    float za = anchor->depth / anchor->n, zb = farBin->depth / farBin->n;
    if (!(a > 0 && b <= 0.95f * a && za > zb)) return 0;
    /* Reject mixed projections. On one perspective camera 1-z is
     * linear in reciprocal W, even for a tilted floor. */
    float prediction = za + (mid->iw / mid->n - a) * (zb - za) / (b - a);
    if (fabsf(mid->depth / mid->n - prediction) > (za - zb) * 0.1f) return 0;
    float gain = 0.85f * a / (a - b);
    if (gain > 2.5f) gain = 2.5f;
    float front = (nearBin->iw / nearBin->n) / a - 1;
    if (d->mode == 2 && front * gain > 0.5f) gain = 0.5f / front;
    float weight = d->gain > 0 ? 0.1f : 1.0f;
    d->gain += weight * (gain - d->gain);
    d->plane += weight * (a - d->plane);
    return 1;
}

static inline void field_depth_begin(FieldDepth *d, unsigned mode) {
    if (mode != d->mode) {
        memset(d, 0, sizeof *d);
        d->mode = mode;
        return;
    }
    if (!mode) return;
    if (field_depth_fit(d)) d->missed = 0;
    else if (d->gain > 0 && ++d->missed > 30) d->gain = 0;
    memset(d->bins, 0, sizeof d->bins);
    d->centre = (FieldDepthBin){0};
    d->samples = 0;
}

static inline float field_depth_shift(const FieldDepth *d, float iw) {
    float par = d->gain * (1 - iw / d->plane);
    float low = d->mode == 2 ? -0.5f : 0.0f;
    if (par < low) return low;
    return par > 1 ? 1 : par;
}
