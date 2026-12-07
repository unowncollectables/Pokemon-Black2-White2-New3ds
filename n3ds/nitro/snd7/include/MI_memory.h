/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PBW2_SND7_MI_MEMORY_H
#define PBW2_SND7_MI_MEMORY_H
#include "nitro/types.h"
#include <string.h>
static inline void MI_CpuCopy32(const void *src, void *dst, u32 size) { memcpy(dst, src, size); }
static inline void MI_CpuFill32(void *dst, u32 data, u32 size) {
    u32 *p = (u32 *)dst;
    for (u32 i = 0; i < size / 4; ++i) p[i] = data;
}
static inline void MI_CpuClear32(void *dst, u32 size) { memset(dst, 0, size); }
#endif
