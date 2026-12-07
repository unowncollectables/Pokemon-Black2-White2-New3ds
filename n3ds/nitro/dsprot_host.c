/* SPDX-License-Identifier: GPL-3.0-or-later */
/* DS Protect's overlay-337 entry points, answered the way a genuine
 * cartridge answers them (build 100 follow-up; always on, no setting).
 *
 * The game guards each call: it checksums the first 37 words of
 * DSProt_CallRunChecksN against DSPROT_CHECKSUM and, on a match, calls it
 * (lib/dsprot/include/dsprot/dsprot.h). The real function runs the
 * emulator/flashcart checks, which a genuine cart passes, and then calls
 * the first of the game's callback pair (DSProt_Callbacks[DSProt_NopIndex],
 * the "nop" one) with the caller's two arguments and returns its result
 * (lib/dsprot/src/dsprot_run_multi.c: DSProt_RunQueueMulti). The tamper
 * callback only runs when a check fails.
 *
 * Until now these were void link stubs whose code could never match the
 * checksum, so every call site took the tamper branch: a get_mt vblank
 * task added at boot and per battle (two extra MT draws per vblank, each)
 * and a 4 KiB GAMEEVENT allocation x2 leaked per map change. Here each
 * stub's first 37 words are a fixed pattern that checksums to
 * DSPROT_CHECKSUM, so every call site takes its genuine path unchanged:
 *   words 0-1   ldr ip,[pc,#0x8c] ; bx ip   (the jump to the host function)
 *   words 2-35  nop (mov r0,r0), never reached
 *   word  36    0x242f5246: solved so the 37-word checksum matches
 *   word  37    the host function's address (outside the checksummed words,
 *               so the loader's relocation of it cannot change the sum)
 * The pattern holds no relocated or layout-dependent word, so the sum is
 * the same in every build. DSProt_Init re-verifies it once and logs a kept
 * error if it ever differs. */
#include "dsprot/dsprot.h"
#include "types.h"

extern void Log_Error(const char *tag, const char *fmt, ...);

/* The genuine result of every passing DSProt_RunChecksN. */
void *PbW2_DSProtGenuineRun(void *arg0, void *arg1);
void *PbW2_DSProtGenuineRun(void *arg0, void *arg1) {
    return DSProt_Callbacks[DSProt_NopIndex & 1](arg0, arg1);
}

#define DSPROT_STUB(name)                                                                                              \
    ".arm\n"                                                                                                           \
    ".balign 4\n"                                                                                                      \
    ".global " #name "\n"                                                                                              \
    ".type " #name ",%function\n" #name ":\n"                                                                          \
    "  .word 0xe59fc08c\n"                                                                                             \
    "  .word 0xe12fff1c\n"                                                                                             \
    "  .rept 34\n"                                                                                                     \
    "  .word 0xe1a00000\n"                                                                                             \
    "  .endr\n"                                                                                                        \
    "  .word 0x242f5246\n"                                                                                             \
    "  .word PbW2_DSProtGenuineRun\n"                                                                                  \
    ".size " #name ",.-" #name "\n"

__asm__(".pushsection .text.dsprot_host,\"ax\",%progbits\n" DSPROT_STUB(DSProt_CallRunChecks1)
            DSPROT_STUB(DSProt_CallRunChecks2) DSPROT_STUB(DSProt_CallRunChecks3)
                DSPROT_STUB(DSProt_CallRunChecks4) ".popsection\n");

static u32 stub_checksum(const void *function) {
    const u32 *code = function;
    u32 checksum = 0;
    for (u32 i = 0x25; i != 0; i--, code++) {
        u32 r = i & 31; /* the game's loop compiles to ror by register */
        checksum ^= r ? (*code >> r) | (*code << (32 - r)) : *code;
    }
    return checksum;
}

void DSProt_Init(void) {
    static int checked;
    if (checked) return;
    checked = 1;
    const void *stubs[4] = {(const void *)DSProt_CallRunChecks1, (const void *)DSProt_CallRunChecks2,
                            (const void *)DSProt_CallRunChecks3, (const void *)DSProt_CallRunChecks4};
    for (int n = 0; n < 4; ++n) {
        u32 sum = stub_checksum(stubs[n]);
        if (sum != DSPROT_CHECKSUM)
            Log_Error("DSPROT", "stub %d checksum %08lx != %08lx: its call sites take the tamper path", n + 1,
                      (unsigned long)sum, (unsigned long)DSPROT_CHECKSUM);
    }
}
