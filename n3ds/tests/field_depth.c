/* SPDX-License-Identifier: GPL-3.0-or-later */
/* cc -O2 -In3ds/nitro n3ds/tests/field_depth.c -lm -o check_depth */
#include "field_depth.h"
#include <assert.h>

static void scene(FieldDepth *d, int bent) {
    for (int i = 0; i < 32; ++i) {
        field_depth_add(d, 0.25f, 0.75f, 0);
        field_depth_add(d, 0.20f, bent ? 0.60f : 0.80f, 1);
        field_depth_add(d, 0.10f, 0.90f, 0);
    }
}

int main(void) {
    FieldDepth d = {0};
    field_depth_begin(&d, 1);
    scene(&d, 0);
    field_depth_begin(&d, 1);
    assert(d.gain > 0 && d.samples == 0);
    assert(field_depth_shift(&d, 0.5f) == 0);
    assert(fabsf(field_depth_shift(&d, 0.1f) - 0.85f) < 0.001f);
    field_depth_begin(&d, 2);
    assert(d.gain == 0);
    scene(&d, 0);
    field_depth_begin(&d, 2);
    assert(d.gain > 0 && fabsf(field_depth_shift(&d, 0.20f)) < 0.001f);
    assert(field_depth_shift(&d, 0.25f) < 0);
    assert(field_depth_shift(&d, 1.0f) == -0.5f);
    assert(field_depth_shift(&d, 0.001f) <= 1);
    for (int i = 0; i < 30; ++i) field_depth_begin(&d, 2);
    assert(d.gain > 0);
    field_depth_begin(&d, 2);
    assert(d.gain == 0);
    field_depth_begin(&d, 1);
    scene(&d, 1);
    field_depth_begin(&d, 1);
    assert(d.gain == 0);
    for (int i = 0; i < 80; ++i) field_depth_add(&d, 0.2f, 0.8f, 0);
    field_depth_begin(&d, 1);
    assert(d.gain == 0);
    field_depth_add(&d, NAN, NAN, 0);
    assert(d.samples == 0);
    field_depth_begin(&d, 0);
    assert(!d.mode && !d.gain);
    return 0;
}
