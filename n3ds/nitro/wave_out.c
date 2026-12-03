/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "audio.h"
#include "log.h"
#include "nnsys/snd.h"
#include "stub_log.h"
#include "wave_out.h"

#include <3ds.h>
#include <string.h>

#ifdef PBW2_LINK_GAME

/* Real NNS_SndWaveOut on NDSP. The game's model is the DS one: a wave
 * plays on a locked DS hardware channel, one buffer, and the game
 * polls IsPlaying until it ends. The host maps DS channel N to NDSP
 * channel N+1 (the stream player owns NDSP 0). The sequence player
 * additionally owns host overflow voices on NDSP 17..23 (see
 * WAVE_OVERFLOW_CHANNELS below). NDSP reads from
 * linear memory that stays alive until the DSP is shut down.
 *
 * Playback rate: the game passes the wave's native rate plus the DS
 * timer "speed" (0x8000 = 1.0x; see the in-tree snd_waveout.c
 * CalcTimer — speed recovers the SWAV timer, and the hardware rate is
 * rate * speed / 0x8000). NDSP gets that effective rate directly.
 * Volume is 0..127, pan 0..127 with 64 at center.
 *
 * Honest failure: when NDSP never came up (HLE, or no DSP service),
 * Start returns FALSE and IsPlaying FALSE, exactly like the silent
 * backend did — the game reports the cry as failed and moves on.
 * Stop / WaitForChannelStop / FreeChannel tolerate a NULL handle and
 * a never-started one, because PokeVoice_ReleaseCore calls all three
 * unconditionally. */

#define WAVE_DS_CHANNELS 16
/* Host overflow voices for the sequence player (polyphony lift):
 * NDSP has 24 channels; the stream player owns NDSP 0 and the DS
 * mapping below takes NDSP 1..16 (DS ch 15 = NDSP 16 is the cry
 * reserve), leaving NDSP 17..23 as host-only voices no DS channel
 * number names. A host voice slot numbers them WAVE_DS_CHANNELS +
 * overflow index, so NDSP channel = WAVE_NDSP_BASE + slot uniformly
 * across both ranges: 24 NDSP - 1 stream - 1 cry = 22 usable
 * sequence voices (15 DS-mapped + 7 overflow). */
#define WAVE_OVERFLOW_CHANNELS 7
#define WAVE_HOST_CHANNELS (WAVE_DS_CHANNELS + WAVE_OVERFLOW_CHANNELS)
#define WAVE_NDSP_BASE 1 /* host slot N -> NDSP ch N+1 */
#define WAVE_PCM_CAPACITY (512u * 1024u) /* 512 KiB: the largest SDAT wave decodes to 451 KiB */
enum { WAVE_FORMAT_IMA_ADPCM = 2, ADPCM_HEADER_SAMPLES = 8 };

struct NNSSndWaveOut {
    /* Host voice slot: the DS channel for game and DS-mapped
     * sequence handles, WAVE_DS_CHANNELS + overflow index for
     * overflow handles. Indexes s_pcm; NDSP ch is slot + 1. */
    int dsCh;
    int ndspCh;
    BOOL inUse;
    BOOL active;
    bool sequenceNote;
    int sampleRate;
    int speed;
    int decim; /* decimation factor (1, 2, 4, 8): the source was downsampled
                * by this much so the NDSP rate stays <= 48 kHz (see the
                * rate comment above wave_raw_rate). SetSpeed divides by it. */
    int volume;
    int pan;
    u64 startTick;
    ndspWaveBuf buf;
    ndspWaveBuf loopBuf;
};

static struct NNSSndWaveOut s_channels[WAVE_HOST_CHANNELS];
static void *s_pcm[WAVE_HOST_CHANNELS];

/* Wave PCM arena (grok/linear-budget). Each voice slot used to take a
 * fixed 512 KiB linear buffer on its first note and keep it for the
 * whole run: 23 slots, up to 11.5 MiB of linear memory, allocated
 * whenever the music first reached a slot. Run 31 sat on the title
 * screen through 398 notes of seq 1004 before the 3D path came up
 * (Run 29: 15 notes), took 7 more slots (7 x 512 KiB = the 3,585 KiB
 * gap), and the GPU present lane declined for lack of linear memory.
 * Those allocations also ran on the audio thread, concurrently with
 * the game thread's texture uploads, and libctru's linear allocator
 * has no lock.
 *
 * Now one arena is taken at audio start (main thread, before the game
 * thread exists) and each slot holds a block sized to its current
 * wave (128-byte granular), reused while the next wave fits. When the
 * arena is full, blocks of slots the DSP is no longer reading are
 * reclaimed; only if that still fails does a slot fall back to its own
 * linearAlloc (the old behaviour, logged). The PCM bytes, rates and
 * buffer layout handed to NDSP are unchanged. Budget: 99% of the
 * ROM's 8,714 waves decode to <= 67 KiB, 8,709 to <= 256 KiB, the
 * largest (GF logo) to 452 KiB; 22 voices of typical waves plus one
 * or two large ones fit in 2 MiB. All of this is under s_waveLock.
 * Run 37 filled 2 MiB once on the title screen (1939 KiB live) and a
 * slot fell back to its own buffer, allocated on the audio thread; the
 * arena is now 3 MiB (linear free stays above 20 MiB in every scene)
 * so that fallback is not taken in normal play. */
#define WAVE_ARENA_BYTES (3u * 1024u * 1024u)
#define WAVE_BLOCK_ALIGN 128u
static u8 *s_arena;
static u32 s_blockOff[WAVE_HOST_CHANNELS], s_blockSize[WAVE_HOST_CHANNELS];
static bool s_pcmHeap[WAVE_HOST_CHANNELS]; /* fallback buffer from linearAlloc */
static u32 s_arenaLive, s_arenaPeak, s_arenaPeakLogged, s_fallbacks, s_reclaims;
static bool wave_pending(const ndspWaveBuf *buf);
/* Serializes the channel table and PCM buffers between the game thread
 * (cry/mic paths) and the audio thread (the sequence tick, which holds
 * the seq lock when it calls in here — order is seq -> wave, and no
 * wave entry point calls back into the sequence player). A
 * zero-initialized LightLock is unlocked, so this needs no init hook. */
static LightLock s_waveLock;

/* CPU mixer (setting audio_mixer, SYSTEM, default off; read at audio
 * start). On: no voice touches NDSP. Each voice is stepped the way
 * the DS sound chip steps a channel, and WaveOut_SoftMixRender sums
 * them into one stereo stream that audio.c queues on its own NDSP
 * channel. That removes the 48 kHz cap and its decimation (the DS has
 * no cap: a 93.5 kHz note just skips samples), the 4 kHz floor, and
 * lets audio.c run the sequencer on the driver's own tick between
 * mixed blocks, so notes start at their DS moment.
 *
 * DS channel math (GBATEK, melonDS; the SoulSilver port's sas mixer):
 * the timer counts at 16756991 Hz from 0x10000 - period, one source
 * sample per period; the mixer runs at 33513982 / 1024 = 32728.5 Hz,
 * the NDSP rate, so each output sample is 512 timer ticks. Nearest
 * sample, no interpolation. A channel adds sample * volume (127 = 128)
 * >> shift (1, 2, 4, 16) * (128 - pan | pan) / 128, PCM8 counted as
 * << 8, and the sum is clamped to 16 bits. Here: factor
 * F = (16 / divisor) * volume * (128 - pan), mix += sample * F >> 10,
 * output = mix >> 8, which is that same product. */
typedef struct {
    const u8 *pcm;
    u32 samples, loopStart;
    u32 pos, frac, period;
    int left, right; /* F for each side */
    bool on, looping, pcm8;
} SoftVoice;
static SoftVoice s_soft[WAVE_HOST_CHANNELS];
static bool s_softMix;
static int s_softPeak, s_softOutPeak;
static unsigned s_softClipped, s_softVoicesMax;

/* Loudness (setting audio_loudness, SYSTEM, needs the CPU mixer; live).
 * 0 ORIGINAL: the DS output stage exactly, a plain 16-bit clamp.
 * 1 CLEAN: DS level, but a look-ahead limiter turns overs down instead
 *   of clipping them (battles peaked at 62677 of 32767 at DS level in
 *   the first hardware log: 1069 clamped samples in 10 s).
 * 2 LOUD: x2 (+6 dB) into the limiter. 3 MAX: x3 (+9.5 dB).
 * The limiter delays the mix by LIM_LOOKAHEAD frames (2 ms) and holds
 * the gain at the smallest any of those frames needs to stay under
 * LIM_CEILING (-0.45 dBFS), approached with a ~10-frame attack, so it
 * is down before the peak leaves the delay; it recovers with a
 * ~180 ms release. Both channels share one gain, so the stereo image
 * holds. A leftover over (none expected) is still clamped and counted. */
#define LIM_LOOKAHEAD 64
#define LIM_CEILING 31000.0f
#define LIM_ATTACK 0.1f
#define LIM_RELEASE (1.0f / 6000.0f)
static volatile int s_loudness;
static int s_limDelay[2 * LIM_LOOKAHEAD];
static float s_limNeed[LIM_LOOKAHEAD];
static unsigned s_limPos;
static float s_limGain = 1.0f, s_limMinGain = 1.0f;
static bool s_limPrimed;

void WaveOut_SetLoudness(int level) {
    s_loudness = level < 0 ? 0 : level > 3 ? 3 : level;
}

/* One frame through the loudness stage; returns the frame to output. */
static void soft_loudness(int *left, int *right) {
    static const float gains[] = {1.0f, 1.0f, 2.0f, 3.0f};
    const int level = s_loudness;
    if (!s_limPrimed) {
        for (unsigned i = 0; i < LIM_LOOKAHEAD; ++i) s_limNeed[i] = 1.0f;
        s_limPrimed = true;
    }
    float inL = (float)*left * gains[level], inR = (float)*right * gains[level];
    float magnitude = inL < 0 ? -inL : inL;
    float magnitudeR = inR < 0 ? -inR : inR;
    if (magnitudeR > magnitude) magnitude = magnitudeR;
    int outL = s_limDelay[2 * s_limPos], outR = s_limDelay[2 * s_limPos + 1];
    s_limDelay[2 * s_limPos] = (int)inL;
    s_limDelay[2 * s_limPos + 1] = (int)inR;
    /* ORIGINAL: no delay, no gain, no limiting. The history keeps
     * filling, so a switch to a limited level plays on from real audio
     * (its first 2 ms at the old level). */
    s_limNeed[s_limPos] = level && magnitude > LIM_CEILING ? LIM_CEILING / magnitude : 1.0f;
    s_limPos = (s_limPos + 1) % LIM_LOOKAHEAD;
    if (level == 0) {
        s_limGain = 1.0f;
        return;
    }
    float target = 1.0f;
    for (unsigned i = 0; i < LIM_LOOKAHEAD; ++i)
        if (s_limNeed[i] < target) target = s_limNeed[i];
    if (target < s_limGain) s_limGain += (target - s_limGain) * LIM_ATTACK;
    else s_limGain += (target - s_limGain) * LIM_RELEASE;
    if (s_limGain < s_limMinGain) s_limMinGain = s_limGain;
    *left = (int)((float)outL * s_limGain + (outL < 0 ? -0.5f : 0.5f));
    *right = (int)((float)outR * s_limGain + (outR < 0 ? -0.5f : 0.5f));
}

void WaveOut_SetSoftMix(bool on) {
    s_softMix = on;
}

bool WaveOut_SoftMixOn(void) {
    return s_softMix;
}

/* The DS timer period for a raw playback rate, in 16756991 Hz ticks. */
static u32 soft_period(float rawRate) {
    float period = 16756991.0f / rawRate + 0.5f;
    if (period < 16.0f) return 16;
    if (period > 65535.0f) return 65535;
    return (u32)period;
}

void WaveOut_Init(void) {
    LightLock_Lock(&s_waveLock);
    if (!s_arena) {
        s_arena = linearAlloc(WAVE_ARENA_BYTES);
        Log_Line("AUDIO", "wave arena: %u KiB %s (linear free now %u KiB)", WAVE_ARENA_BYTES / 1024,
                 s_arena ? "reserved" : "NOT available, per-voice buffers", (unsigned)(linearSpaceFree() / 1024));
    }
    LightLock_Unlock(&s_waveLock);
}

static void wave_release(unsigned slot) {
    if (s_pcm[slot] && s_pcmHeap[slot]) linearFree(s_pcm[slot]);
    s_arenaLive -= s_blockSize[slot];
    s_pcm[slot] = NULL;
    s_pcmHeap[slot] = false;
    s_blockOff[slot] = s_blockSize[slot] = 0;
}

/* First fit over the arena's gaps; at most WAVE_HOST_CHANNELS blocks. */
static bool wave_arena_fit(u32 size, u32 *offset) {
    unsigned order[WAVE_HOST_CHANNELS], n = 0;
    for (unsigned i = 0; i < WAVE_HOST_CHANNELS; ++i) {
        if (!s_blockSize[i]) continue;
        unsigned k = n++;
        while (k && s_blockOff[order[k - 1]] > s_blockOff[i]) {
            order[k] = order[k - 1];
            --k;
        }
        order[k] = i;
    }
    u32 at = 0;
    for (unsigned k = 0; k < n; ++k) {
        if (s_blockOff[order[k]] - at >= size) break;
        at = s_blockOff[order[k]] + s_blockSize[order[k]];
    }
    if (WAVE_ARENA_BYTES - at < size) return false;
    *offset = at;
    return true;
}

/* A PCM buffer of at least `bytes` for `slot`; the slot's own voice
 * has already been cleared. Caller holds s_waveLock. */
static void *wave_buffer(unsigned slot, unsigned bytes) {
    u32 size = (bytes + WAVE_BLOCK_ALIGN - 1) & ~(WAVE_BLOCK_ALIGN - 1);
    if (s_pcm[slot] && (s_pcmHeap[slot] ? WAVE_PCM_CAPACITY + 3 >= bytes : s_blockSize[slot] >= size)) return s_pcm[slot];
    wave_release(slot);
    if (s_arena) {
        u32 offset;
        bool fit = wave_arena_fit(size, &offset);
        if (!fit) {
            /* Reclaim every arena block the DSP has finished reading. */
            for (unsigned i = 0; i < WAVE_HOST_CHANNELS; ++i) {
                if (i == slot || !s_blockSize[i]) continue;
                if (s_soft[i].on || wave_pending(&s_channels[i].buf) || wave_pending(&s_channels[i].loopBuf)) continue;
                wave_release(i);
                ++s_reclaims;
            }
            fit = wave_arena_fit(size, &offset);
        }
        if (fit) {
            s_blockOff[slot] = offset;
            s_blockSize[slot] = size;
            s_pcm[slot] = s_arena + offset;
            s_arenaLive += size;
            if (s_arenaLive > s_arenaPeak) s_arenaPeak = s_arenaLive;
            if (s_arenaPeak >= s_arenaPeakLogged + 256u * 1024u) {
                s_arenaPeakLogged = s_arenaPeak & ~(256u * 1024u - 1);
                Log_Line("AUDIO", "wave arena: peak %u KiB of %u (reclaims %u, fallbacks %u)", s_arenaPeak / 1024,
                         WAVE_ARENA_BYTES / 1024, s_reclaims, s_fallbacks);
            }
            return s_pcm[slot];
        }
    }
    /* Old behaviour as the last resort: a private full-size buffer. */
    s_pcm[slot] = linearAlloc(WAVE_PCM_CAPACITY + 3);
    if (s_pcm[slot]) {
        s_pcmHeap[slot] = true;
        if ((s_fallbacks++ & 63) == 0)
            Log_Line("AUDIO", "wave arena: full (%u KiB live), slot %u took its own %u KiB buffer (fallbacks %u)",
                     s_arenaLive / 1024, slot, (WAVE_PCM_CAPACITY + 3) / 1024, s_fallbacks);
    }
    return s_pcm[slot];
}

void WaveOut_Shutdown(void) {
    LightLock_Lock(&s_waveLock);
    for (unsigned i = 0; i < WAVE_HOST_CHANNELS; ++i) wave_release(i);
    if (s_arena) linearFree(s_arena);
    s_arena = NULL;
    s_arenaLive = 0;
    LightLock_Unlock(&s_waveLock);
}

/* Playback rate, and why it is capped at 48 kHz with decimation instead of
 * just passing the requested rate through (music-tune job, Nov 26, 2026):
 * the DS plays a wave faster than its native rate to raise its pitch, and
 * high notes need far more than 48 kHz (field BGM 1104's worst note needs
 * 93.5 kHz, 11.5 semitones above its wave's defNote). The old code clamped
 * the rate to 48 kHz, so those notes played up to 11.5 semitones FLAT —
 * the "out of tune" Nate hears on hardware. An NDSP rate probe (a bare
 * homebrew stepping ndspChnSetRate through 32k-140k, measured acoustically
 * under LLE) showed the DSP does NOT have a clean ceiling: 93/112/128 kHz
 * play perfectly in tune, but 96/104/120/131/140 kHz come out at 1/2 or
 * 1/3 pitch — an erratic fixed-point resampler artifact in Teakra, with no
 * monotonic pattern, so no rate above 48 kHz can be trusted. The fix is
 * decimation: low-pass and downsample the PCM by a power of two
 * so the rate NDSP sees never exceeds 48 kHz.
 * The extreme notes lose the top octaves of the source spectrum, but the
 * pitch — what the ear hears as "in tune" — becomes exact, on real
 * hardware and in the emulator alike. */
/* Lowest NDSP rate (grok/mega-perf-10, setting audio_low_notes,
 * default on; off = the old 4 kHz floor). The floor made notes below
 * 4 kHz play sharp - up to 48 semitones on end_03 and ~20 on
 * Kyurem's sw_kyurem_01/03 (n3ds/tests/se_rate_clamps.py). The DSP
 * resamples any rate below 48 kHz; the DS timer's own minimum is
 * about 256 Hz, which is the floor with the setting on. */
static volatile bool s_lowNotes;
void PbW2_WaveOutSetLowNotes(bool on) {
    s_lowNotes = on;
}
static float wave_rate_floor(void) {
    return s_lowNotes ? 256.0f : 4000.0f;
}

static float wave_raw_rate(int sampleRate, int speed) {
    return (float)sampleRate * (float)speed / 32768.0f;
}

/* Average each source block before decimating. Use separate blocks for
 * the intro and sustain so restarting the loop uses its original phase. */
static unsigned wave_decimate(void *pcm, unsigned start, unsigned samples, unsigned output,
                              unsigned sampleBytes, unsigned factor) {
    for (unsigned i = 0; i < samples;) {
        unsigned count = samples - i;
        if (count > factor) count = factor;
        int sum = 0;
        if (sampleBytes == 1) {
            s8 *data = pcm;
            for (unsigned j = 0; j < count; ++j) sum += data[start + i + j];
            data[output++] = sum / (int)count;
        } else {
            s16 *data = pcm;
            for (unsigned j = 0; j < count; ++j) sum += data[start + i + j];
            data[output++] = sum / (int)count;
        }
        i += count;
    }
    return output;
}

static void wave_set_mix(struct NNSSndWaveOut *waveOut) {
    static const unsigned divisors[] = {1, 2, 4, 16};
    unsigned volume = waveOut->volume & 127;
    unsigned divisor = divisors[(unsigned)waveOut->volume >> 8];
    /* The DS treats the maximum volume and pan values as 128. */
    if (volume == 127) volume = 128;
    unsigned pan = waveOut->pan == 127 ? 128 : waveOut->pan;
    if (s_softMix) {
        SoftVoice *voice = &s_soft[waveOut->dsCh];
        int factor = (int)(16 / divisor * volume);
        voice->left = factor * (int)(128 - pan);
        voice->right = factor * (int)pan;
        return;
    }
    float gain = (float)volume / (128 * 128 * divisor);
    float mix[12] = {gain * (128 - pan), gain * pan};
    ndspChnSetMix(waveOut->ndspCh, mix);
}

static void decode_ima(s16 *pcm, const u8 *data, unsigned samples) {
    static const u16 stepSizes[] = {
        7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31,
        34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143,
        157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544,
        598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707,
        1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871,
        5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
        15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
    };
    static const s8 indexDeltas[] = {-1, -1, -1, -1, 2, 4, 6, 8};
    int value = (s16)(data[0] | (data[1] << 8));
    int index = data[2] & 127;
    if (index > 88) index = 88;
    data += 4;
    for (unsigned i = 0; i < samples; ++i) {
        unsigned code = (data[i / 2] >> ((i & 1) * 4)) & 15;
        int step = stepSizes[index];
        int delta = step >> 3;
        if (code & 1) delta += step >> 2;
        if (code & 2) delta += step >> 1;
        if (code & 4) delta += step;
        value += (code & 8) ? -delta : delta;
        if (value > 32767) value = 32767;
        if (value < -32767) value = -32767;
        pcm[i] = value;
        index += indexDeltas[code & 7];
        if (index < 0) index = 0;
        if (index > 88) index = 88;
    }
}

static bool wave_pending(const ndspWaveBuf *buf) {
    return buf->status == NDSP_WBUF_QUEUED || buf->status == NDSP_WBUF_PLAYING;
}

/* Whether this voice is still sounding, on either path. */
static bool voice_pending(const struct NNSSndWaveOut *waveOut) {
    if (s_softMix) return s_soft[waveOut->dsCh].on;
    return wave_pending(&waveOut->buf) || wave_pending(&waveOut->loopBuf);
}

static void voice_clear(struct NNSSndWaveOut *waveOut) {
    if (s_softMix) s_soft[waveOut->dsCh].on = false;
    else ndspChnWaveBufClear(waveOut->ndspCh);
}

/* `channel` is a host voice slot (see the dsCh field comment):
 * 0..WAVE_DS_CHANNELS-1 are DS-mapped, the rest are overflow. The
 * public entry points below each validate their own range before
 * calling in, so the game-facing DS API stays 16 channels wide. */
static NNSSndWaveOutHandle alloc_channel(int channel, bool sequenceNote) {
    struct NNSSndWaveOut *waveOut;
    if (channel < 0 || channel >= WAVE_HOST_CHANNELS) return NULL;
    waveOut = &s_channels[channel];
    if (waveOut->inUse) return NULL;
    memset(waveOut, 0, sizeof *waveOut);
    waveOut->dsCh = channel;
    waveOut->ndspCh = WAVE_NDSP_BASE + channel;
    waveOut->inUse = TRUE;
    waveOut->sequenceNote = sequenceNote;
    return waveOut;
}

NNSSndWaveOutHandle NNS_SndWaveOutAllocChannel(int channel) {
    NNSSndWaveOutHandle handle;
    int took = -1;
    PBW2_STUB_LOG("snd", "NNS_SndWaveOutAllocChannel (wave player)");
    Log_Line("AUDIO", "WaveOutAllocChannel ch=%d", channel);
    if (channel < 0 || channel >= WAVE_DS_CHANNELS) return NULL;
    LightLock_Lock(&s_waveLock);
    handle = alloc_channel(channel, false);
    if (!handle) {
        /* Cry-alloc fix (ghost/cry-alloc-fix): the game's wave-out
         * users name a fixed channel per handle (PokeVoice entries
         * own 15/13/11 + chorus 14/12/10), but only channel 15 is
         * reserved against the sequence player — 13 and 11 are
         * ordinary sequence voices, so a note sounding there at the
         * player's send-out made the polite NULL above drop the
         * whole cry (Run 25, Build 39: the player's Snivy cry died
         * on ch=13 twice, identically, while a send-out SE note
         * held it). On the DS the SDK call is a channel LOCK, which
         * cannot fail this way. The port cannot steal a channel out
         * from under the sequence player's bookkeeping, so it does
         * the next best thing: take any other free DS channel,
         * scanning down from the cry reserve so the game's own
         * wave-out territory is preferred. The handle records the
         * slot it actually got, and every later call (Start, Stop,
         * IsPlaying, Free) goes through the handle, so pan, volume
         * and pitch are exactly the caller's — only the physical
         * channel differs, which no caller can observe. FAIL is
         * logged only when all 16 channels are genuinely busy. */
        for (int alt = WAVE_DS_CHANNELS - 1; alt >= 0; --alt) {
            if (alt == channel) continue;
            handle = alloc_channel(alt, false);
            if (handle) {
                took = alt;
                break;
            }
        }
        /* Then a host overflow voice: with audio_ds_voices on, the
         * sequence player keeps to the 16 DS channels, so a cry can
         * find all of them sounding where the DS would lock one. */
        for (int alt = WAVE_DS_CHANNELS; !handle && alt < WAVE_HOST_CHANNELS; ++alt) {
            handle = alloc_channel(alt, false);
            if (handle) took = alt;
        }
    }
    LightLock_Unlock(&s_waveLock);
    if (took >= 0) {
        Log_Line("BTLSE", "wavealloc ch=%d busy, took ch=%d", channel, took);
    } else if (!handle) {
        /* Battle-SE hunt (ghost/battle-se-hunt): a busy DS channel
         * drops the caller's one-shot (cries) with no other trace. */
        Log_Line("BTLSE", "wavealloc FAIL ch=%d (busy)", channel);
    }
    return handle;
}

NNSSndWaveOutHandle WaveOut_AllocSequenceChannel(int channel) {
    NNSSndWaveOutHandle handle;
    if (channel < 0 || channel >= WAVE_DS_CHANNELS) return NULL;
    LightLock_Lock(&s_waveLock);
    handle = alloc_channel(channel, true);
    LightLock_Unlock(&s_waveLock);
    return handle;
}

/* Overflow voices are sequence-player-only and host-named: overflow
 * index i is host slot WAVE_DS_CHANNELS + i (NDSP 17 + i). The game
 * never sees these channel numbers. Allocation runs on the audio
 * thread's sequence tick, like every sequence channel claim. */
NNSSndWaveOutHandle WaveOut_AllocSequenceOverflowChannel(int overflow) {
    NNSSndWaveOutHandle handle;
    if (overflow < 0 || overflow >= WAVE_OVERFLOW_CHANNELS) return NULL;
    LightLock_Lock(&s_waveLock);
    handle = alloc_channel(WAVE_DS_CHANNELS + overflow, true);
    LightLock_Unlock(&s_waveLock);
    return handle;
}

void NNS_SndWaveOutFreeChannel(NNSSndWaveOutHandle handle) {
    struct NNSSndWaveOut *waveOut = handle;
    if (!waveOut) return;
    if (!waveOut->sequenceNote) Log_Line("AUDIO", "WaveOutFreeChannel ch=%d", waveOut->dsCh);
    LightLock_Lock(&s_waveLock);
    if (waveOut->active) voice_clear(waveOut);
    waveOut->active = FALSE;
    waveOut->inUse = FALSE;
    LightLock_Unlock(&s_waveLock);
}

BOOL NNS_SndWaveOutStart(NNSSndWaveOutHandle handle, NNSSndWaveFormat format, const void *data, BOOL loop,
                         int loopStart, int samples, int rate, int volume, int speed, int pan) {
    struct NNSSndWaveOut *waveOut = handle;
    if (waveOut && !waveOut->sequenceNote) {
        PBW2_STUB_LOG("snd", "NNS_SndWaveOutStart (wave player)");
        Log_Line("AUDIO", "WaveOutStart fmt=%d loop=%d loopStart=%d samples=%d rate=%d vol=%d speed=%d pan=%d",
                 (int)format, (int)loop, loopStart, samples, rate, volume, speed, pan);
    }
    LightLock_Lock(&s_waveLock);
    if (!waveOut || !waveOut->inUse || !data || samples <= 0 || rate <= 0 || speed <= 0
        || (loop && (loopStart < 0 || loopStart >= samples))) {
        LightLock_Unlock(&s_waveLock);
        return FALSE;
    }
    bool adpcm = (int)format == WAVE_FORMAT_IMA_ADPCM;
    if (format != NNS_SND_WAVE_FORMAT_PCM8 && format != NNS_SND_WAVE_FORMAT_PCM16 && !adpcm) {
        LightLock_Unlock(&s_waveLock);
        return FALSE;
    }
    if (!loop) loopStart = 0;
    if (adpcm) {
        if (samples <= ADPCM_HEADER_SAMPLES || (samples & 7) || (loopStart & 7)) {
            LightLock_Unlock(&s_waveLock);
            return FALSE;
        }
        samples -= ADPCM_HEADER_SAMPLES;
        loopStart = loopStart >= ADPCM_HEADER_SAMPLES ? loopStart - ADPCM_HEADER_SAMPLES : 0;
    }
    if (!Audio_IsNdspReady()) {
        LightLock_Unlock(&s_waveLock);
        return FALSE;
    }
    unsigned sampleBytes = format == NNS_SND_WAVE_FORMAT_PCM8 ? 1 : 2;
    if ((unsigned)samples > WAVE_PCM_CAPACITY / sampleBytes) {
        LightLock_Unlock(&s_waveLock);
        return FALSE;
    }
    /* Clear this voice before its buffer can move: the old code cleared
     * it here too, just before overwriting the same buffer. */
    if (waveOut->active) voice_clear(waveOut);
    void **pcm = &s_pcm[waveOut->dsCh];
    /* +3: the loop realignment below shifts the sustain up to 3 bytes. */
    if (!wave_buffer((unsigned)waveOut->dsCh, (unsigned)samples * sampleBytes + 3)) {
        waveOut->active = FALSE;
        LightLock_Unlock(&s_waveLock);
        return FALSE;
    }
    unsigned bytes = (unsigned)samples * sampleBytes;
    if (adpcm) decode_ima(*pcm, data, samples);
    else memcpy(*pcm, data, bytes);
    float rawRate = wave_raw_rate(rate, speed);
    if (s_softMix) {
        SoftVoice *voice = &s_soft[waveOut->dsCh];
        waveOut->sampleRate = rate;
        waveOut->speed = speed;
        waveOut->decim = 1;
        if (!waveOut->sequenceNote) volume = volume < 0 ? 0 : volume > 127 ? 127 : volume;
        waveOut->volume = volume & 0x37f;
        waveOut->pan = pan < 0 ? 0 : pan > 127 ? 127 : pan;
        voice->pcm = *pcm;
        voice->samples = (u32)samples;
        voice->loopStart = (u32)loopStart;
        voice->looping = loop;
        voice->pcm8 = sampleBytes == 1;
        voice->pos = 0;
        voice->frac = 0;
        voice->period = soft_period(rawRate);
        wave_set_mix(waveOut);
        voice->on = true;
        waveOut->active = TRUE;
        if (!waveOut->sequenceNote) {
            waveOut->startTick = svcGetSystemTick();
            Log_Line("AUDIO", "WaveOutStart slot=%d mixed at %.0f Hz, %d samples", waveOut->dsCh, (double)rawRate,
                     samples);
        }
        LightLock_Unlock(&s_waveLock);
        return TRUE;
    }
    unsigned decim = 1;
    while (rawRate / (float)decim > 48000.0f && decim < (1u << 30)) decim *= 2;
    if (decim > 1) {
        if (loopStart) {
            unsigned sustain = (unsigned)(samples - loopStart);
            unsigned intro = wave_decimate(*pcm, 0, loopStart, 0, sampleBytes, decim);
            samples = wave_decimate(*pcm, loopStart, sustain, intro, sampleBytes, decim);
            loopStart = intro;
        } else {
            samples = wave_decimate(*pcm, 0, samples, 0, sampleBytes, decim);
        }
        bytes = (unsigned)samples * sampleBytes;
    }
    unsigned introBytes = (unsigned)loopStart * sampleBytes;
    unsigned loopOffset = (introBytes + 3) & ~3u;
    if (loopOffset != introBytes) {
        memmove((u8 *)*pcm + loopOffset, (u8 *)*pcm + introBytes, bytes - introBytes);
    }
    DSP_FlushDataCache(*pcm, bytes + loopOffset - introBytes);
    waveOut->sampleRate = rate;
    waveOut->speed = speed;
    waveOut->decim = (int)decim;
    if (!waveOut->sequenceNote) volume = volume < 0 ? 0 : volume > 127 ? 127 : volume;
    waveOut->volume = volume & 0x37f;
    waveOut->pan = pan < 0 ? 0 : pan > 127 ? 127 : pan;
    ndspChnSetFormat(waveOut->ndspCh,
                     format == NNS_SND_WAVE_FORMAT_PCM8 ? NDSP_FORMAT_PCM8 : NDSP_FORMAT_PCM16);
    /* No interpolation: the DS mixer is zero-order hold (each
     * sample held until the next timer step; the FSS reference
     * player defaults to INTERPOLATION_NONE). Linear interpolation
     * measurably smears exactly the low-rate material this path
     * carries — round 4 (diag/measure-interp.py, LINEAR render at
     * 48 kHz vs the DS held-value waveform): 36.2% of signal RMS
     * waveform error on the 10512 Hz Bulbasaur cry, 20.5% on a
     * 44100 Hz cry, 2.9-35.1% on 22050 Hz SE waves. NDSP's NONE is
     * sample-and-hold, the DS waveform by construction. */
    ndspChnSetInterp(waveOut->ndspCh, NDSP_INTERP_NONE);
    /* Use the RAW rate divided by the decimation factor: the clamped
     * helper would divide 48000 by decim and play an octave flat. By
     * construction raw/decim <= 48000 here. */
    float playRate = rawRate / (float)decim;
    if (playRate > 48000.0f) playRate = 48000.0f;
    if (playRate < wave_rate_floor()) playRate = wave_rate_floor();
    ndspChnSetRate(waveOut->ndspCh, playRate);
    wave_set_mix(waveOut);
    memset(&waveOut->buf, 0, sizeof waveOut->buf);
    memset(&waveOut->loopBuf, 0, sizeof waveOut->loopBuf);
    waveOut->buf.data_vaddr = *pcm;
    waveOut->buf.nsamples = loopStart ? (u32)loopStart : (u32)samples;
    waveOut->buf.looping = loop && !loopStart;
    ndspChnWaveBufAdd(waveOut->ndspCh, &waveOut->buf);
    if (loopStart) {
        waveOut->loopBuf.data_vaddr = (u8 *)*pcm + loopOffset;
        waveOut->loopBuf.nsamples = samples - loopStart;
        waveOut->loopBuf.looping = true;
        ndspChnWaveBufAdd(waveOut->ndspCh, &waveOut->loopBuf);
    }
    waveOut->active = TRUE;
    if (!waveOut->sequenceNote) {
        waveOut->startTick = svcGetSystemTick();
        Log_Line("AUDIO", "WaveOutStart ch=%d playing at %.0f Hz, %d samples%s", waveOut->ndspCh,
                 (double)playRate, samples,
                 decim > 1 ? " (decimated)" : "");
    }
    LightLock_Unlock(&s_waveLock);
    return TRUE;
}

BOOL NNS_SndWaveOutIsPlaying(NNSSndWaveOutHandle handle) {
    struct NNSSndWaveOut *waveOut = handle;
    bool playing;
    if (!waveOut) return FALSE;
    LightLock_Lock(&s_waveLock);
    if (!waveOut->active) {
        LightLock_Unlock(&s_waveLock);
        return FALSE;
    }
    playing = voice_pending(waveOut);
    if (!playing) {
        if (!waveOut->sequenceNote) {
            Log_Line("AUDIO", "WaveOutIsPlaying ch=%d ended status=%d samplePos=%lu after %llu ms", waveOut->dsCh,
                     (int)waveOut->buf.status, (unsigned long)ndspChnGetSamplePos(waveOut->ndspCh),
                     (unsigned long long)((svcGetSystemTick() - waveOut->startTick) / (SYSCLOCK_ARM11 / 1000)));
        }
        waveOut->active = FALSE;
    }
    LightLock_Unlock(&s_waveLock);
    return playing ? TRUE : FALSE;
}

void NNS_SndWaveOutStop(NNSSndWaveOutHandle handle) {
    struct NNSSndWaveOut *waveOut = handle;
    if (!waveOut) return;
    if (!waveOut->sequenceNote) {
        Log_Line("AUDIO", "WaveOutStop ch=%d status=%d samplePos=%lu after %llu ms", waveOut->dsCh,
                 (int)waveOut->buf.status, (unsigned long)ndspChnGetSamplePos(waveOut->ndspCh),
                 (unsigned long long)((svcGetSystemTick() - waveOut->startTick) / (SYSCLOCK_ARM11 / 1000)));
    }
    LightLock_Lock(&s_waveLock);
    if (waveOut->active) voice_clear(waveOut);
    waveOut->active = FALSE;
    LightLock_Unlock(&s_waveLock);
}

void NNS_SndWaveOutWaitForChannelStop(NNSSndWaveOutHandle handle) {
    struct NNSSndWaveOut *waveOut = handle;
    int i;
    if (!waveOut) return;
    /* Do not hold the lock across the sleep loop: the audio thread's
     * tick takes this lock for every note, and blocking it for up to
     * 200 ms would stall the music — the very thing this change fixes.
     * The buf status is driven by NDSP, so polling it unlocked is
     * safe; only the active flag is set under the lock. */
    LightLock_Lock(&s_waveLock);
    if (!waveOut->active) {
        LightLock_Unlock(&s_waveLock);
        return;
    }
    voice_clear(waveOut);
    LightLock_Unlock(&s_waveLock);
    for (i = 0; i < 200; ++i) {
        if (!voice_pending(waveOut)) break;
        svcSleepThread(1000000LL);
    }
    LightLock_Lock(&s_waveLock);
    waveOut->active = FALSE;
    LightLock_Unlock(&s_waveLock);
}

void NNS_SndWaveOutSetVolume(NNSSndWaveOutHandle handle, int volume) {
    struct NNSSndWaveOut *waveOut = handle;
    if (!waveOut) return;
    LightLock_Lock(&s_waveLock);
    if (!waveOut->active) {
        LightLock_Unlock(&s_waveLock);
        return;
    }
    if (!waveOut->sequenceNote) volume = volume < 0 ? 0 : volume > 127 ? 127 : volume;
    waveOut->volume = volume & 0x37f;
    wave_set_mix(waveOut);
    LightLock_Unlock(&s_waveLock);
}

void WaveOut_SetPan(NNSSndWaveOutHandle handle, int pan) {
    struct NNSSndWaveOut *waveOut = handle;
    if (!waveOut) return;
    LightLock_Lock(&s_waveLock);
    if (waveOut->active) {
        waveOut->pan = pan < 0 ? 0 : pan > 127 ? 127 : pan;
        wave_set_mix(waveOut);
    }
    LightLock_Unlock(&s_waveLock);
}

void NNS_SndWaveOutSetSpeed(NNSSndWaveOutHandle handle, int speed) {
    struct NNSSndWaveOut *waveOut = handle;
    if (!waveOut) return;
    LightLock_Lock(&s_waveLock);
    if (!waveOut->active) {
        LightLock_Unlock(&s_waveLock);
        return;
    }
    waveOut->speed = speed;
    if (s_softMix) {
        s_soft[waveOut->dsCh].period = soft_period(wave_raw_rate(waveOut->sampleRate, speed));
        LightLock_Unlock(&s_waveLock);
        return;
    }
    /* Same rule as Start: the raw rate divided by this channel's
     * decimation factor (the buffer was downsampled at Start, so a bend
     * that pushes the raw rate over 48 kHz must not re-clamp to 48 kHz
     * and play flat — it divides back into range). */
    float playRate = wave_raw_rate(waveOut->sampleRate, speed) / (float)(waveOut->decim > 0 ? waveOut->decim : 1);
    if (playRate > 48000.0f) playRate = 48000.0f;
    if (playRate < wave_rate_floor()) playRate = wave_rate_floor();
    ndspChnSetRate(waveOut->ndspCh, playRate);
    LightLock_Unlock(&s_waveLock);
}

/* Mix every sounding voice into `frames` stereo PCM16 frames at the
 * DS mixer rate (see SoftVoice). Called from the audio thread. */
void WaveOut_SoftMixRender(short *out, unsigned frames) {
    static int mix[2 * 512];
    unsigned voices = 0;
    if (frames > 512) frames = 512;
    memset(mix, 0, frames * 2 * sizeof *mix);
    LightLock_Lock(&s_waveLock);
    for (unsigned v = 0; v < WAVE_HOST_CHANNELS; ++v) {
        SoftVoice *voice = &s_soft[v];
        if (!voice->on) continue;
        ++voices;
        const s16 *pcm16 = (const s16 *)voice->pcm;
        const s8 *pcm8 = (const s8 *)voice->pcm;
        u32 pos = voice->pos, frac = voice->frac;
        const u32 period = voice->period, end = voice->samples;
        const int left = voice->left, right = voice->right;
        for (unsigned i = 0; i < frames; ++i) {
            int sample = voice->pcm8 ? pcm8[pos] * 256 : pcm16[pos];
            /* F reaches 2^18 and a sample 2^15, so the product needs 64 bits. */
            mix[2 * i] += (int)(((s64)sample * left) >> 10);
            mix[2 * i + 1] += (int)(((s64)sample * right) >> 10);
            frac += 512;
            while (frac >= period) {
                frac -= period;
                if (++pos >= end) {
                    if (!voice->looping || voice->loopStart >= end) {
                        voice->on = false;
                        break;
                    }
                    pos = voice->loopStart;
                }
            }
            if (!voice->on) break;
        }
        voice->pos = pos;
        voice->frac = frac;
    }
    LightLock_Unlock(&s_waveLock);
    if (voices > s_softVoicesMax) s_softVoicesMax = voices;
    for (unsigned i = 0; i < frames; ++i) {
        int frame[2] = {mix[2 * i] >> 8, mix[2 * i + 1] >> 8};
        for (unsigned c = 0; c < 2; ++c) {
            int magnitude = frame[c] < 0 ? -frame[c] : frame[c];
            if (magnitude > s_softPeak) s_softPeak = magnitude;
        }
        soft_loudness(&frame[0], &frame[1]);
        for (unsigned c = 0; c < 2; ++c) {
            int sample = frame[c];
            if (sample > 32767) {
                sample = 32767;
                ++s_softClipped;
            } else if (sample < -32768) {
                sample = -32768;
                ++s_softClipped;
            }
            int magnitude = sample < 0 ? -sample : sample;
            if (magnitude > s_softOutPeak) s_softOutPeak = magnitude;
            out[2 * i + c] = (s16)sample;
        }
    }
}

void WaveOut_SoftMixStats(WaveOutMixStats *stats) {
    stats->peak = s_softPeak;
    stats->outPeak = s_softOutPeak;
    stats->clipped = s_softClipped;
    stats->voicesMax = s_softVoicesMax;
    stats->limiterMinPercent = (int)(s_limMinGain * 100.0f + 0.5f);
    stats->loudness = s_loudness;
    s_softPeak = s_softOutPeak = 0;
    s_softClipped = 0;
    s_softVoicesMax = 0;
    s_limMinGain = s_limGain;
}

#endif
