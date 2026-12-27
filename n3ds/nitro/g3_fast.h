/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Output-identical fast paths for the GX geometry decoder and the
 * rasterizer's per-vertex work (grok/mega-perf-3). Each helper here is
 * a pure function with a reference it must match bit for bit; the host
 * test n3ds/tests/g3_fast.c fuzzes every one against that reference
 * (gcc -O2 n3ds/tests/g3_fast.c && ./a.out), and test-g3 builds the
 * rasterizer with PBW2_G3_SELFCHECK, which re-runs the reference beside
 * every fast result and counts disagreements. Plain C, no libctru, so
 * the host test can include it directly. The whole-packet walk follows
 * the packed-command layout of SoulSilver's g3packet.c (GPL-3.0-or-later,
 * unowncollectables/Pokemon-HeartGold-SoulSilver-New3ds; see
 * n3ds/THIRD_PARTY.md); the code is B2W2's own. */
#pragma once

#include <stdint.h>

/* (float)v * (1.0f / (1 << 24)), exactly as emit_vertex computes it.
 *
 * The reference converts the s64 with libgcc's __aeabi_l2f (ARM11 VFPv2
 * has no 64-bit integer conversion), which rounds to nearest, ties to
 * even, independent of FPSCR, then multiplies by 2^-24. The multiply
 * by a power of two is exact: the smallest non-zero |v| (1) gives
 * 2^-24 and the largest (2^63) gives 2^39, both normal floats, so it
 * only lowers the exponent by 24. This builds that float's bits
 * directly: sign, the exponent of the leading one less 24, and the top
 * 24 significant bits rounded to nearest even. A carry out of the
 * rounding (mantissa 0xFFFFFF + 1) runs into the exponent field, which
 * is exactly the renormalised result. No library call and no FPU
 * rounding mode is involved, so the VFP's run-time rounding mode (the
 * 3DS starts threads in round-toward-zero) cannot change the result -
 * the reason a VFP double route was rejected. */
static inline float g3_fx64_to_float_scaled(int64_t v) {
    union { uint32_t u; float f; } out;
    if (v == 0) {
        out.u = 0;
        return out.f;
    }
    uint32_t sign = 0;
    uint64_t m = (uint64_t)v;
    if (v < 0) {
        sign = 0x80000000u;
        m = 0 - m;
    }
    uint32_t hi = (uint32_t)(m >> 32), lo = (uint32_t)m;
    /* Normalize to one ARM word. Keep eight rounding bits and fold
     * every discarded bit into the low bit. The shift of lo is split
     * so a leading one in bit 63 never requests a 32-bit C shift. */
    unsigned top;
    uint32_t word;
    if (hi) {
        unsigned n = (unsigned)__builtin_clz(hi);
        top = 63 - n;
        word = (hi << n) | ((lo >> 1) >> (31 - n));
        word |= (lo << n) != 0;
    } else {
        unsigned n = (unsigned)__builtin_clz(lo);
        top = 31 - n;
        word = lo << n;
    }
    uint32_t mant = word >> 8;
    /* Adding 127 rounds up above half. At exactly half only an odd
     * retained mantissa contributes the extra bit needed to carry. */
    mant += ((word & 255u) + 127u + (mant & 1u)) >> 8;
    /* mant carries the implicit one at bit 23, so the exponent field
     * is written one lower; a rounding carry to bit 24 bumps it. */
    out.u = sign + ((uint32_t)(top + 127 - 24 - 1) << 23) + mant;
    return out.f;
}

/* Whole-packet dispatch for the GXFIFO decoder (the "rest" stage).
 *
 * The word-at-a-time decoder (PbW2_G3FifoWord) copies every argument
 * into its packet buffer and re-checks the opcode table once per word.
 * When a packed command word and all of its arguments are already in
 * the caller's buffer, this runs the same four commands, in the same
 * order, with the same argument words, straight from the buffer.
 * Returns the words consumed (opcode word + arguments), or 0 when the
 * packet is not complete within `words` - the caller then feeds those
 * words through the word decoder, which handles the split exactly as
 * before. Only called when the word decoder is idle (no packet open),
 * so the two never interleave. A command with no arguments receives a
 * pointer it never reads, as before (the word decoder passed its stale
 * buffer). */
typedef void (*G3PacketSink)(uint32_t opcode, const uint32_t *args);

static inline unsigned g3_packet_whole(const uint32_t *p, unsigned words, const uint8_t *argTable,
                                       unsigned tableSize, G3PacketSink sink) {
    uint32_t ops = p[0];
    unsigned need = 1;
    for (unsigned k = 0; k < 4; ++k) {
        uint32_t op = (ops >> (8 * k)) & 255;
        need += op < tableSize ? argTable[op] : 0;
    }
    if (need > words) return 0;
    const uint32_t *a = p + 1;
    for (unsigned k = 0; k < 4; ++k) {
        uint32_t op = (ops >> (8 * k)) & 255;
        sink(op, a);
        a += op < tableSize ? argTable[op] : 0;
    }
    return need;
}
