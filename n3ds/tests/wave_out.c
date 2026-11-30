/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "nnsys/snd.h"
#include "wave_out.h"

#include <3ds.h>
#include <stdio.h>
#include <string.h>

static ndspWaveBuf *s_queue[2];
static unsigned s_count;
static u16 s_format;
static float s_rate, s_left, s_right;
static unsigned s_logLines;

bool Audio_IsNdspReady(void) { return true; }
void Log_Line(const char *tag, const char *fmt, ...) { (void)tag; (void)fmt; ++s_logLines; }
static int s_formatId = -1;
void __wrap_ndspChnSetFormat(int id, u16 format) { s_formatId = id; s_format = format; }
void __wrap_ndspChnSetInterp(int id, ndspInterpType type) { (void)id; (void)type; }
void __wrap_ndspChnSetRate(int id, float rate) { (void)id; s_rate = rate; }
void __wrap_ndspChnSetMix(int id, float mix[12]) { (void)id; s_left = mix[0]; s_right = mix[1]; }
u32 __wrap_ndspChnGetSamplePos(int id) { (void)id; return 0; }
Result __wrap_DSP_FlushDataCache(const void *data, u32 size) { (void)data; (void)size; return 0; }

void __wrap_ndspChnWaveBufAdd(int id, ndspWaveBuf *buf) {
    (void)id;
    if (s_count < 2) s_queue[s_count++] = buf;
    buf->status = NDSP_WBUF_QUEUED;
}

void __wrap_ndspChnWaveBufClear(int id) {
    (void)id;
    for (unsigned i = 0; i < s_count; ++i) s_queue[i]->status = NDSP_WBUF_DONE;
    s_count = 0;
}

static const char *check_waves(void) {
    const s8 pcm[] = {-90, -20, 30, 80, 100};
    NNSSndWaveOutHandle wave = NNS_SndWaveOutAllocChannel(15);
    if (!NNS_SndWaveOutStart(wave, NNS_SND_WAVE_FORMAT_PCM8, pcm, TRUE, 3, 5, 16000, 127, 32768, 64) ||
        s_format != NDSP_FORMAT_PCM8 || s_count != 2 || s_queue[0]->looping || !s_queue[1]->looping ||
        s_queue[0]->nsamples != 3 || s_queue[1]->nsamples != 2 ||
        memcmp(s_queue[0]->data_pcm8, pcm, 3) || memcmp(s_queue[1]->data_pcm8, pcm + 3, 2) ||
        ((uintptr_t)s_queue[1]->data_vaddr & 3)) return "PCM8 intro and aligned sustain";

    if (s_left != 0.5f || s_right != 0.5f) return "centered DS pan splits gain evenly";
    WaveOut_SetPan(wave, 0);
    if (s_left != 1.0f || s_right != 0.0f) return "live hard-left pan";
    WaveOut_SetPan(wave, 127);
    if (s_left != 0.0f || s_right != 1.0f) return "live hard-right pan";

    s_queue[0]->status = NDSP_WBUF_DONE;
    if (!NNS_SndWaveOutIsPlaying(wave)) return "sustain plays after intro";
    if (NNS_SndWaveOutStart(wave, NNS_SND_WAVE_FORMAT_PCM8, pcm, TRUE, 5, 5, 16000, 127, 32768, 64) ||
        !NNS_SndWaveOutIsPlaying(wave)) return "invalid restart preserves playing wave";

    const s8 fast[] = {100, -100, 30, 70, -70, -30, 80};
    const s8 expectedIntro[] = {0, 30};
    const s8 expectedLoop[] = {0, 25};
    if (!NNS_SndWaveOutStart(wave, NNS_SND_WAVE_FORMAT_PCM8, fast, TRUE, 3, 7, 32000, 127, 65536, 64) ||
        s_count != 2 || s_rate != 32000 || s_queue[0]->nsamples != 2 || s_queue[1]->nsamples != 2 ||
        memcmp(s_queue[0]->data_pcm8, expectedIntro, 2) || memcmp(s_queue[1]->data_pcm8, expectedLoop, 2))
        return "high-rate filtering preserves the original loop start";
    if (!NNS_SndWaveOutStart(wave, NNS_SND_WAVE_FORMAT_PCM8, fast, FALSE, 0, 1, 32000, 127, 131072, 64) ||
        s_count != 1 || s_queue[0]->nsamples != 1 || s_queue[0]->data_pcm8[0] != 100)
        return "one-sample high-rate voices stay audible";

    const u8 adpcm[] = {100, 0, 0, 0, 0x71, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    const s16 lead[] = {101, 112, 114, 113, 114, 115, 116, 117};
    const s16 sustain[] = {118, 119, 119, 119, 119, 119, 119, 119};
    if (!NNS_SndWaveOutStart(wave, (NNSSndWaveFormat)2, adpcm, TRUE, 16, 24, 16000, 127, 32768, 64) ||
        s_format != NDSP_FORMAT_PCM16 || s_count != 2 || !s_queue[1]->looping ||
        s_queue[0]->nsamples != 8 || s_queue[1]->nsamples != 8 ||
        memcmp(s_queue[0]->data_pcm16, lead, sizeof lead) ||
        memcmp(s_queue[1]->data_pcm16, sustain, sizeof sustain)) return "ADPCM predictor and loop offset";

    /* audio_low_notes (mega-perf-10): off keeps the 4 kHz floor, on
     * plays down to 256 Hz (the DS timer's own minimum is ~255.7 Hz). */
    if (!NNS_SndWaveOutStart(wave, NNS_SND_WAVE_FORMAT_PCM8, pcm, FALSE, 0, 5, 2000, 127, 32768, 64) ||
        s_rate != 4000.0f) return "low notes off: 4 kHz floor unchanged";
    PbW2_WaveOutSetLowNotes(true);
    if (!NNS_SndWaveOutStart(wave, NNS_SND_WAVE_FORMAT_PCM8, pcm, FALSE, 0, 5, 2000, 127, 32768, 64) ||
        s_rate != 2000.0f) return "low notes on: 2 kHz plays at 2 kHz";
    if (!NNS_SndWaveOutStart(wave, NNS_SND_WAVE_FORMAT_PCM8, pcm, FALSE, 0, 5, 200, 127, 32768, 64) ||
        s_rate != 256.0f) return "low notes on: 256 Hz floor";
    PbW2_WaveOutSetLowNotes(false);

    NNS_SndWaveOutStop(wave);
    if (s_count || NNS_SndWaveOutIsPlaying(wave)) return "stopped wave";
    NNS_SndWaveOutFreeChannel(wave);

    unsigned before = s_logLines;
    wave = WaveOut_AllocSequenceChannel(15);
    if (!NNS_SndWaveOutStart(wave, NNS_SND_WAVE_FORMAT_PCM8, pcm, FALSE, 0, 5, 16000, 127, 32768, 64) ||
        s_count != 1 || !NNS_SndWaveOutIsPlaying(wave)) return "sequence channel plays";
    NNS_SndWaveOutSetVolume(wave, (3 << 8) | 64);
    if (s_left != 0.015625f || s_right != 0.015625f) return "quiet sequence voice uses its DS divider";
    NNS_SndWaveOutStop(wave);
    NNS_SndWaveOutFreeChannel(wave);
    if (s_count || s_logLines != before) return "sequence channel avoids note logs";

    /* Overflow voices: host-only slots past the DS map. Overflow 0
     * must land on NDSP 17 (stream 0 + DS 1..16 precede it), the
     * game-facing alloc stays 16 wide, and out-of-range overflow
     * indexes are refused. */
    if (NNS_SndWaveOutAllocChannel(16) || WaveOut_AllocSequenceChannel(16) ||
        WaveOut_AllocSequenceOverflowChannel(7) || WaveOut_AllocSequenceOverflowChannel(-1))
        return "channel ranges stay in their lanes";
    wave = WaveOut_AllocSequenceOverflowChannel(0);
    if (!wave || WaveOut_AllocSequenceOverflowChannel(0)) return "overflow voice allocates once";
    s_formatId = -1;
    if (!NNS_SndWaveOutStart(wave, NNS_SND_WAVE_FORMAT_PCM8, pcm, FALSE, 0, 5, 16000, 127, 32768, 64) ||
        s_formatId != 17 || s_count != 1 || !NNS_SndWaveOutIsPlaying(wave))
        return "overflow voice plays on NDSP 17";
    NNS_SndWaveOutStop(wave);
    NNS_SndWaveOutFreeChannel(wave);
    if (s_count || !WaveOut_AllocSequenceOverflowChannel(0)) return "overflow voice frees for reuse";
    WaveOut_Shutdown();
    return NULL;
}

/* Wave PCM arena (grok/linear-budget): 23 voices of 200,000-sample
 * waves overflow the 2 MiB arena; the overflow voices fall back to their
 * own buffers and every voice still gets its exact PCM. A larger wave
 * after all voices finished is served by reclaiming idle blocks. */
static s8 s_big[300000];
static const char *check_arena(void) {
    NNSSndWaveOutHandle voices[23];
    ndspWaveBuf *bufs[23];
    WaveOut_Init();
    for (unsigned i = 0; i < sizeof s_big; ++i) s_big[i] = (s8)(i * 7 + (i >> 9));
    for (unsigned i = 0; i < 23; ++i) {
        voices[i] = i < 16 ? WaveOut_AllocSequenceChannel((int)i) : WaveOut_AllocSequenceOverflowChannel((int)i - 16);
        s_count = 0;
        if (!voices[i] ||
            !NNS_SndWaveOutStart(voices[i], NNS_SND_WAVE_FORMAT_PCM8, s_big + i, FALSE, 0, 200000, 16000, 127, 32768, 64) ||
            s_count != 1 || s_queue[0]->nsamples != 200000 || memcmp(s_queue[0]->data_pcm8, s_big + i, 200000))
            return "arena: every voice starts with its exact PCM";
        bufs[i] = s_queue[0];
    }
    for (unsigned i = 0; i < 23; ++i)
        for (unsigned j = 0; j < i; ++j)
            if (bufs[i]->data_vaddr == bufs[j]->data_vaddr) return "arena: live voices never share a buffer";
    for (unsigned i = 0; i < 23; ++i) bufs[i]->status = NDSP_WBUF_DONE;
    s_count = 0;
    if (!NNS_SndWaveOutStart(voices[0], NNS_SND_WAVE_FORMAT_PCM8, s_big, FALSE, 0, 300000, 16000, 127, 32768, 64) ||
        s_count != 1 || memcmp(s_queue[0]->data_pcm8, s_big, 300000))
        return "arena: a larger wave reclaims idle blocks";
    for (unsigned i = 0; i < 23; ++i) NNS_SndWaveOutFreeChannel(voices[i]);
    WaveOut_Shutdown();
    return NULL;
}

int main(void) {
    archiveMountSdmc();
    const char *failure = check_arena(); /* first: check_waves leaves voices allocated */
    WaveOut_Init();
    if (!failure) failure = check_waves();
    FILE *out = fopen("sdmc:/wave-out-test.txt", "w");
    if (out) {
        fprintf(out, "%s\n", failure ? failure : "PASS");
        fclose(out);
    }
    for (;;) svcSleepThread(1000000000ll);
}
