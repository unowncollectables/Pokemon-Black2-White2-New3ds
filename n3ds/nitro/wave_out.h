/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PBW2_WAVE_OUT_H
#define PBW2_WAVE_OUT_H

/* Real NNS_SndWaveOut on the 3DS NDSP path (see wave_out.c): one NDSP
 * channel per DS hardware channel (DS ch N -> NDSP ch N+1; the stream
 * player owns NDSP ch 0). The host plays PCM8, PCM16 and DS IMA-ADPCM
 * waves and queues a separate sustaining buffer for a nonzero loop
 * point. The NNS_SndWaveOut* entry points are declared in nnsys/snd.h. */

/* Release the linear PCM buffers after ndspExit. */
/* Reserves the wave PCM arena; call once from the main thread at audio start. */
void WaveOut_Init(void);
void WaveOut_Shutdown(void);

#ifdef PBW2_LINK_GAME
struct NNSSndWaveOut;
/* Sequence handles take the Nitro channel volume and shift packed together. */
struct NNSSndWaveOut *WaveOut_AllocSequenceChannel(int channel);
/* Host overflow voices (NDSP 17..23, past the DS channel map and
 * the cry reserve): overflow index 0..6. Sequence player only. */
struct NNSSndWaveOut *WaveOut_AllocSequenceOverflowChannel(int overflow);
void WaveOut_SetPan(struct NNSSndWaveOut *handle, int pan);
/* Setting audio_low_notes: lowest playback rate 256 Hz instead of 4 kHz. */
void PbW2_WaveOutSetLowNotes(_Bool on);
/* Setting audio_mixer: mix every voice on the CPU with the DS sound
 * chip's math instead of one NDSP channel per voice. Set before the
 * first wave starts (audio start); it does not change while running. */
void WaveOut_SetSoftMix(_Bool on);
_Bool WaveOut_SoftMixOn(void);
/* Mix `frames` (<= 512) stereo PCM16 frames at 32728.5 Hz. */
void WaveOut_SoftMixRender(short *out, unsigned frames);
/* Since the last call (which resets them): peak |sample| of the DS
 * mix and of the output, clamped output samples, most voices sounding
 * at once, and the limiter's lowest gain in percent. */
typedef struct {
    int peak, outPeak;
    unsigned clipped, voicesMax;
    int limiterMinPercent, loudness;
} WaveOutMixStats;
void WaveOut_SoftMixStats(WaveOutMixStats *stats);
/* Setting audio_loudness: 0 ORIGINAL (DS clamp), 1 CLEAN (DS level,
 * limited), 2 LOUD (+6 dB, limited), 3 MAX (+9.5 dB, limited). Live. */
void WaveOut_SetLoudness(int level);
#endif

#endif
