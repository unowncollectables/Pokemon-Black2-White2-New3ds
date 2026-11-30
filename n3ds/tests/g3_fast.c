/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host test (gcc -O2 n3ds/tests/g3_fast.c && ./a.out): the pure fast
 * paths in nitro/g3_fast.h against their references.
 *   1. g3_fx64_to_float_scaled vs (float)v * (1.0f / (1 << 24)) for
 *      every edge class (powers of two, rounding ties, carries, the
 *      extremes) and 50M random values over all magnitudes. x86's
 *      int64->float conversion rounds to nearest even like libgcc's
 *      __aeabi_l2f; test-g3 repeats the random sweep on the ARM11
 *      against the real __aeabi_l2f.
 *   2. g3_packet_whole vs the word decoder (a copy of PbW2_G3FifoWord)
 *      on random command streams cut at random points: the same
 *      (opcode, argument words) sequence must come out. */
#include "../nitro/g3_fast.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>

static uint64_t s_rng = 0x9e3779b97f4a7c15ull;
static uint64_t rnd(void) {
    s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17;
    return s_rng;
}

static unsigned long s_fails;
static void check_float(int64_t v) {
    float ref = (float)v * (1.0f / 16777216.0f);
    float got = g3_fx64_to_float_scaled(v);
    if (memcmp(&ref, &got, 4)) {
        if (++s_fails < 10) printf("FAIL l2f %lld: ref %a got %a\n", (long long)v, ref, got);
    }
}

/* The decoder's opcode table, copied from g3_intercept.c. */
static const uint8_t s_arguments[0x73] = {
    [0x10] = 1, [0x12] = 1, [0x13] = 1, [0x14] = 1,
    [0x16] = 16, [0x17] = 12, [0x18] = 16, [0x19] = 12, [0x1a] = 9, [0x1b] = 3, [0x1c] = 3,
    [0x20] = 1, [0x21] = 1, [0x22] = 1, [0x23] = 2, [0x24] = 1, [0x25] = 1,
    [0x26] = 1, [0x27] = 1, [0x28] = 1, [0x29] = 1, [0x2a] = 1, [0x2b] = 1,
    [0x30] = 1, [0x31] = 1, [0x32] = 1, [0x33] = 1, [0x34] = 32, [0x40] = 1,
    [0x50] = 1, [0x60] = 1, [0x70] = 3, [0x71] = 2, [0x72] = 1,
};

enum { LOG_MAX = 1 << 16 };
typedef struct { uint32_t n, words[LOG_MAX]; } Log;
static Log s_ref, s_fast, *s_log;
static void sink(uint32_t op, const uint32_t *args) {
    unsigned n = op < sizeof s_arguments ? s_arguments[op] : 0;
    s_log->words[s_log->n++] = op;
    for (unsigned i = 0; i < n; ++i) s_log->words[s_log->n++] = args[i];
}

/* PbW2_G3FifoWord, verbatim apart from the sink. */
static struct { uint32_t opcodes; unsigned remaining, count; uint32_t args[32]; } s_packet;
static void fifo_word(uint32_t word) {
    if (s_packet.remaining == 0) {
        s_packet.opcodes = word;
        s_packet.remaining = 4;
    } else {
        s_packet.args[s_packet.count++] = word;
    }
    while (s_packet.remaining) {
        uint32_t op = s_packet.opcodes & 255;
        unsigned needed = op < sizeof s_arguments ? s_arguments[op] : 0;
        if (s_packet.count < needed) return;
        sink(op, s_packet.args);
        s_packet.opcodes >>= 8;
        --s_packet.remaining;
        s_packet.count = 0;
    }
}

/* PbW2_G3RecordFifo's loop with the fast path, as in g3_intercept.c. */
static void record_fast(const uint32_t *p, unsigned words) {
    unsigned i = 0;
    while (i < words) {
        if (s_packet.remaining == 0) {
            unsigned used = g3_packet_whole(p + i, words - i, s_arguments, sizeof s_arguments, sink);
            if (used) { i += used; continue; }
        }
        fifo_word(p[i++]);
    }
}

static uint32_t random_op(void) {
    static const uint8_t ops[] = { 0x00, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x1b,
                                   0x1c, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x2b,
                                   0x30, 0x31, 0x32, 0x33, 0x34, 0x40, 0x41, 0x50, 0x60, 0x70, 0x71, 0x72, 0x7f, 0xff };
    unsigned r = rnd() % 100;
    if (r < 40) return 0x23; /* vertices dominate real lists */
    if (r < 50) return 0x00;
    return ops[rnd() % sizeof ops];
}

int main(void) {
    /* 1. float conversion */
    check_float(0);
    for (int b = 0; b < 63; ++b) {
        int64_t p = (int64_t)1 << b;
        for (int64_t d = -3; d <= 3; ++d) { check_float(p + d); check_float(-(p + d)); }
        if (b >= 24) { /* ties and near-ties around every rounding point */
            int64_t ulp = (int64_t)1 << (b - 23);
            for (int k = 0; k < 64; ++k) {
                int64_t base = p + (int64_t)(rnd() % (1u << 23)) * ulp;
                for (int64_t d = -1; d <= 1; ++d) { check_float(base + ulp / 2 + d); check_float(-(base + ulp / 2 + d)); }
            }
        }
    }
    check_float(INT64_MAX); check_float(INT64_MIN); check_float(INT64_MIN + 1);
    check_float(0x7fffff8000000000ll); check_float(0xffffff0000000000ll >> 1);
    for (unsigned long i = 0; i < 50000000ul; ++i) {
        uint64_t r = rnd();
        int64_t v = (int64_t)(r >> (rnd() & 63));
        if (rnd() & 1) v = -v;
        check_float(v);
    }
    printf("l2f: %lu failures\n", s_fails);
    unsigned long floatFails = s_fails;

    /* 2. packet dispatch */
    static uint32_t stream[1 << 14];
    unsigned long streams = 0, packetFails = 0;
    for (unsigned iter = 0; iter < 20000; ++iter) {
        unsigned n = 0;
        while (n < (sizeof stream / 4) - 200) {
            uint32_t ops = 0; unsigned args = 0;
            for (unsigned k = 0; k < 4; ++k) {
                uint32_t op = (rnd() % 4 == 0 && k) ? 0 : random_op();
                ops |= op << (8 * k);
                args += op < sizeof s_arguments ? s_arguments[op] : 0;
            }
            stream[n++] = ops;
            for (unsigned a = 0; a < args; ++a) stream[n++] = (uint32_t)rnd();
            if (rnd() % 64 == 0) break;
        }
        /* Cut into random sends, including mid-packet cuts. */
        s_ref.n = s_fast.n = 0;
        memset(&s_packet, 0, sizeof s_packet);
        s_log = &s_ref;
        for (unsigned i = 0; i < n; ++i) fifo_word(stream[i]);
        memset(&s_packet, 0, sizeof s_packet);
        s_log = &s_fast;
        for (unsigned i = 0; i < n;) {
            unsigned len = 1 + rnd() % (iter & 1 ? 8 : 400);
            if (len > n - i) len = n - i;
            record_fast(stream + i, len);
            i += len;
        }
        ++streams;
        if (s_ref.n != s_fast.n || memcmp(s_ref.words, s_fast.words, s_ref.n * 4)) {
            if (++packetFails < 5) printf("FAIL packet stream %u (%u vs %u words)\n", iter, s_ref.n, s_fast.n);
        }
    }
    printf("packet: %lu streams, %lu failures\n", streams, packetFails);
    bool ok = !floatFails && !packetFails;
    printf("%s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
