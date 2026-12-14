/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host test for the faster 3D slider (setting stereo_fast, g3_replay.c):
 * with the setting off, every frame records while the slider is up, as
 * before; with it on, a frame records only when the last publish could
 * have been replayed, and a CPU publish brings recording back. Replay
 * still runs for a recorded CPU frame.
 *
 * Build and run from the repository root:
 *   gcc -O2 -DPBW2_N3DS -DPBW2_LINK_GAME=1 -In3ds/tests/g3_handoff -In3ds/nitro -In3ds/source \
 *       -Ilib/nitro/include -Ilib/twl/include n3ds/tests/stereo_fast.c -o /tmp/stereo_fast && /tmp/stereo_fast
 */
#include "../nitro/g3_replay.c"

#include <stdio.h>

/* ---- What g3_replay.c calls ---- */
static unsigned s_commands, s_replayPublishes;
size_t PbW2_G3InterceptStateSize(void) {
    return 16;
}
void PbW2_G3InterceptStateSave(void *dst) {
    memset(dst, 0, 16);
}
void PbW2_G3InterceptStateRestore(const void *src) {
    (void)src;
}
void PbW2_G3InterceptReplayBegin(float ndcShiftX) {
    (void)ndcShiftX;
}
void PbW2_G3InterceptReplayEnd(void) {}
void PbW2_G3Command(u32 opcode, const u32 *params) {
    (void)opcode, (void)params;
    ++s_commands;
}
size_t PbW2_G3RasterStateSize(void) {
    return 16;
}
void PbW2_G3RasterStateSave(void *dst) {
    memset(dst, 0, 16);
}
void PbW2_G3RasterStateRestore(const void *src) {
    (void)src;
}
void PbW2_G3RasterPublishReplay(void) {
    ++s_replayPublishes;
}
void Log_Line(const char *tag, const char *fmt, ...) {
    (void)tag, (void)fmt;
}

/* ---- One frame: commands while recording, a publish, the swap ---- */
static bool frame(bool cpuFrame) {
    bool recorded = PbW2_G3ReplayRecording();
    u32 args[2] = { 1, 2 };
    if (recorded) PbW2_G3ReplayRecord(0x23, args, 2);
    PbW2_G3ReplayNotePublish(cpuFrame, false);
    PbW2_G3ReplayFrameSwapped();
    return recorded;
}

static int s_fail;
static void expect(bool ok, const char *what) {
    if (!ok) {
        printf("FAIL: %s\n", what);
        ++s_fail;
    }
}

int main(void) {
    PbW2_G3ReplayInit();
    PbW2_G3ReplaySetArmed(true);
    PbW2_G3ReplayFrameSwapped(); /* opens the first armed frame */

    /* Setting off: GPU frames record, CPU frames record and replay. */
    PbW2_G3ReplaySetSkipGpu(false);
    unsigned recorded = 0;
    for (int i = 0; i < 10; ++i) recorded += frame(false);
    expect(recorded == 10, "off: every GPU frame records");
    expect(PbW2_G3ReplayTakeSkipped() == 0, "off: nothing skipped");
    s_replayPublishes = 0;
    frame(true);
    frame(true);
    expect(s_replayPublishes == 2, "off: CPU frames replay");

    /* Setting on: after a GPU publish recording stops. */
    PbW2_G3ReplaySetSkipGpu(true);
    frame(false);
    recorded = 0;
    for (int i = 0; i < 10; ++i) recorded += frame(false);
    expect(recorded == 0, "on: GPU frames do not record");
    expect(PbW2_G3ReplayTakeSkipped() == 11, "on: skipped frames counted");

    /* A CPU publish arms the next frame; recorded CPU frames replay. */
    s_replayPublishes = 0;
    expect(!frame(true), "on: first CPU frame after GPU frames is not recorded");
    expect(frame(true), "on: the next CPU frame records");
    expect(s_replayPublishes == 1, "on: a recorded CPU frame replays");

    /* Slider down: nothing records whatever the setting. */
    PbW2_G3ReplaySetArmed(false);
    frame(true);
    expect(!frame(true), "slider down: no recording");

    printf(s_fail ? "%d failures\n" : "all checks pass\n", s_fail);
    return s_fail != 0;
}
