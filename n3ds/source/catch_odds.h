/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdint.h>

/* The game samples critical on [0,256), each shake on [0,65536).
 * A critical throw needs one successful shake, a normal one needs three.
 * Return tenths of a percent. Reserve 100.0 for a guaranteed catch. */
static inline unsigned PbW2_CatchTenths(unsigned shake, unsigned critical) {
    if (shake >= 65536) return 1000;
    if (critical > 256) critical = 256;
    uint64_t s = shake;
    uint64_t sum = ((s * critical) << 32) + s * s * s * (256 - critical);
    /* Drop eight low bits before scaling to keep the product in 64 bits. */
    unsigned result = (unsigned)((((sum >> 8) * 1000) + (UINT64_C(1) << 47)) >> 48);
    return result > 999 ? 999 : result;
}
