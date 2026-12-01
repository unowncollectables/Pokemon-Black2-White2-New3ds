#!/usr/bin/env python3
"""Emit minimal Nitro link helpers (no duplicate OS/GX/MI from host .c files)."""

from __future__ import annotations

from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "n3ds" / "nitro" / "nitro_stubs.c"

BODY = """
#include "types.h"
#include "stub_log.h"
#include <string.h>

void *__memcpy(void *dst, const void *src, size_t n) {
    return memcpy(dst, src, n);
}

u32 _u32_div_f(u32 a, u32 b) {
    return b ? a / b : 0;
}

/* SVC_GetCRC16 (BIOS SWI 0x0E): CRC-16 with the reflected polynomial
 * 0xA001 seeded with `start`, as declared in nitro/svc.h. The old stub had
 * the wrong signature and wrote 0 through its first argument; no linked
 * caller uses it today (os_deliverArg and nwm are not linked), so this
 * only makes any future caller correct. */
u16 SVC_GetCRC16(u32 start, const void *data, u32 length) {
    const u8 *p = (const u8 *)data;
    u32 crc = start & 0xffff;
    if (!p) return (u16)crc;
    for (u32 i = 0; i < length; ++i) {
        crc ^= p[i];
        for (unsigned bit = 0; bit < 8; ++bit) crc = (crc & 1) ? (crc >> 1) ^ 0xA001u : crc >> 1;
    }
    return (u16)crc;
}

typedef s32 (*MATHCompareFunc)(void *a, void *b);

static void qsort_swap(u8 *a, u8 *b, u32 width) {
    for (u32 i = 0; i < width; ++i) {
        u8 t = a[i];
        a[i] = b[i];
        b[i] = t;
    }
}

/* MATH_QSort: a C port of the SDK's assembly (lib/nitro/src/math/math.c,
 * MWCC asm, not compiled for the 3DS). The old stub returned without
 * sorting, so the bag's sort buttons (bag_item.c, itemmenu.c) did
 * nothing. This keeps the SDK's exact steps — middle-element pivot
 * chosen with the same shift, the same scan/swap order and the same
 * range push order — so ties land where the DS puts them. The caller's
 * stackBuffer is not needed: the ranges live on this function's stack
 * (smaller range popped first, so at most bitlen(num) are pending). */
void MATH_QSort(void *head, u32 num, u32 width, MATHCompareFunc comp, void *stackBuffer) {
    (void)stackBuffer;
    if (num <= 1 || !head || !width || !comp) return;
    u8 *stack[2 * 40];
    unsigned top = 0;
    const unsigned shift = 32u - (unsigned)__builtin_clz(width);
    stack[top++] = (u8 *)head;
    stack[top++] = (u8 *)head + (num - 1) * width;
    while (top) {
        u8 *hi = stack[--top];
        u8 *lo = stack[--top];
        if ((u32)(hi - lo) == width) {
            if (comp(lo, hi) > 0) qsort_swap(lo, hi, width);
            continue;
        }
        qsort_swap(lo + (((u32)(hi - lo)) >> shift) * width, lo, width);
        u8 *i = lo + width, *j = hi;
        for (;;) {
            while (i < hi && comp(i, lo) < 0) i += width;
            while (comp(j, lo) > 0) j -= width;
            if (i >= j) break;
            qsort_swap(i, j, width);
            i += width;
            j -= width;
            if (i > j) break;
        }
        qsort_swap(lo, j, width);
        /* Push the larger side first so the smaller is sorted next. */
        if (top + 4 > sizeof stack / sizeof stack[0]) return; /* unreachable: depth <= 32 */
        if (j - lo > hi - j) {
            if ((u32)(j - lo) > width) { stack[top++] = lo; stack[top++] = j - width; }
            if ((u32)(hi - j) > width) { stack[top++] = j + width; stack[top++] = hi; }
        } else {
            if ((u32)(hi - j) > width) { stack[top++] = j + width; stack[top++] = hi; }
            if ((u32)(j - lo) > width) { stack[top++] = lo; stack[top++] = j - width; }
        }
    }
}

u32 MATH_CountPopulation(u32 mask) {
    u32 count = 0;
    while (mask) {
        count += mask & 1u;
        mask >>= 1;
    }
    return count;
}
"""


def main() -> int:
    OUT.write_text("/* SPDX-License-Identifier: GPL-3.0-or-later */\n" + BODY.strip() + "\n", newline="\n")
    print(f"wrote {OUT.relative_to(ROOT)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
