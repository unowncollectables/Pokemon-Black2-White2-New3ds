/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "audio.h"

#include "config.h"
#include "mix_lead.h"
#include "log.h"
#include "workers.h"

#include <3ds.h>

#if defined(PBW2_LINK_GAME)

#include "types.h"
#include "nitro/snd.h"
#include "seq_player.h"
#include "strm_pcm.h"
#include "wave_out.h"
#include "snd_driver7.h"
#include "snd7/snd7_host.h"

#include <stdio.h>
#include <string.h>

enum { STREAM_CHANNEL = 0, BUFFER_COUNT = 3, BUFFER_FRAMES = 2048 };
/* CPU mixer output (setting audio_mixer): NDSP 23, the last channel,
 * which the mixer mode leaves free (no voice uses NDSP then). One
 * buffer per driver tick, 170 or 171 frames (174592 / 1024 = 170.5 at
 * 32728.5 Hz, the DS mixer rate and NDSP's own). MIX_LEAD_DEFAULT
 * ticks are kept queued: ~31 ms ahead, so a 25 ms audio-thread stall
 * still plays through. */
enum { MIX_CHANNEL = 23, MIX_BUFFERS = 24, MIX_FRAMES_MAX = 171, MIX_LEAD_DEFAULT = 6 };
typedef enum { STREAM_IDLE, STREAM_START, STREAM_STOP } StreamCommand;

static struct {
    LightLock lock;
    StreamCommand command;
    char archive[128];
    unsigned id, offsetMs, fadeFrames, positionMs;
    bool ready;
} s_request;

static bool s_ndsp;
static s16 *s_pcm;
static s16 *s_mixPcm;
static bool s_mixer;
/* Setting audio_driver = ORIGINAL (snd_driver7.c): the NitroSDK ARM7
 * driver ticks and its 16 channels are mixed on the MIX_CHANNEL path
 * below, whether or not the port's CPU mixer (audio_mixer) is on. */
static bool s_origDriver;
static unsigned s_mixLead = MIX_LEAD_DEFAULT;
static unsigned s_adaptive, s_mixTarget, s_mixUnderruns;

void Audio_SetAdaptiveLead(bool on) {
    __atomic_store_n(&s_adaptive, on, __ATOMIC_RELAXED);
}

unsigned Audio_MixTarget(void) {
    return __atomic_load_n(&s_mixTarget, __ATOMIC_RELAXED);
}

unsigned Audio_MixUnderruns(void) {
    return __atomic_load_n(&s_mixUnderruns, __ATOMIC_RELAXED);
}
/* NNS_SndSetMonoFlag / NNS_SndSetMasterVolume (were link stubs that did
 * nothing): the game's Options "Sound: Mono" and its mute/unmute calls
 * now reach NDSP. Remembered so a call made before ndspInit applies. */
static volatile bool s_mono;
static volatile int s_masterVolume = 127;
/* Setting audio_dsp_limiter (SYSTEM, default off). libctru starts the
 * DSP in NDSP_CLIP_SOFT, a limiter that rides the gain of the whole
 * mix: a loud sound pulls the music down with it. The DS has no such
 * stage, only a plain clamp, so the port runs NDSP_CLIP_NORMAL. The
 * SoulSilver port found the dip on hardware (Azahar does not emulate
 * the limiter). On = the old soft mode, for a side-by-side listen. */
static volatile bool s_dspLimiter;

static void apply_clipping(void) {
    static int logged = -1;
    ndspSetClippingMode(s_dspLimiter ? NDSP_CLIP_SOFT : NDSP_CLIP_NORMAL);
    if (logged != (int)s_dspLimiter) {
        logged = (int)s_dspLimiter;
        Log_Line("AUDIO", "dsp clipping %s (setting audio_dsp_limiter)",
                 s_dspLimiter ? "SOFT: the 3DS limiter rides the whole mix (old behaviour)"
                              : "NORMAL: plain clamp like the DS");
    }
}

void Audio_SetDspLimiter(bool on) {
    s_dspLimiter = on;
    if (s_ndsp) apply_clipping();
}

/* The stream's gain as the NNS stream player sets it: the fader
 * (127 -> 0 over a fade, linear in its 0..127 index) and the archive
 * volume each go through SNDi_DecibelTable, their sum through
 * SND_CalcChannelVolume (a 7-bit volume, 127 counting as 128, and a
 * data shift of 1, 2, 4 or 16). A stereo stream pans its channels
 * hard left and right (full level on each side); a mono one plays
 * centred, which is half level on each side. */
static float stream_gain(unsigned fader, unsigned volume, unsigned channels) {
    static const unsigned divisors[] = {1, 2, 4, 16};
    u16 packed = SND_CalcChannelVolume(SNDi_DecibelTable[fader & 127] + SNDi_DecibelTable[volume & 127]);
    unsigned level = packed & 127;
    if (level == 127) level = 128;
    float gain = (float)level / (128.0f * (float)divisors[(packed >> 8) & 3]);
    return channels == 1 ? gain * 0.5f : gain;
}

bool Audio_StreamStart(const char *archive, unsigned stream, unsigned offsetMs) {
    if (!s_request.ready || !archive || strlen(archive) >= sizeof s_request.archive) return false;
    LightLock_Lock(&s_request.lock);
    strcpy(s_request.archive, archive);
    s_request.id = stream;
    s_request.offsetMs = offsetMs;
    s_request.fadeFrames = 0;
    s_request.positionMs = offsetMs ? offsetMs : 1;
    s_request.command = STREAM_START;
    LightLock_Unlock(&s_request.lock);
    return true;
}

void Audio_StreamStop(unsigned fadeFrames) {
    if (!s_request.ready) return;
    LightLock_Lock(&s_request.lock);
    s_request.fadeFrames = fadeFrames;
    if (!fadeFrames) s_request.positionMs = 0;
    /* The title can request a fade before the worker has opened the stream. */
    if (s_request.command != STREAM_START || !fadeFrames) s_request.command = STREAM_STOP;
    LightLock_Unlock(&s_request.lock);
}

unsigned Audio_StreamPosition(void) {
    if (!s_request.ready) return 0;
    LightLock_Lock(&s_request.lock);
    unsigned pos = s_request.positionMs;
    LightLock_Unlock(&s_request.lock);
    return pos;
}

static void set_mix(float volume) {
    float mix[12] = {volume, volume};
    ndspChnSetMix(STREAM_CHANNEL, mix);
}

static u64 monotonic_ms(void) {
    return svcGetSystemTick() / (SYSCLOCK_ARM11 / 1000u);
}

/* The CPU mixer keeps a target number of driver ticks queued, running
 * the sequencer one driver tick before mixing each block, so the
 * music advances in exact output time. An empty queue after the start
 * is an underrun (a gap the listener hears); it is counted and
 * logged with the mix peak every 10 s. */
static void mix_pump(void) {
    static ndspWaveBuf buffers[MIX_BUFFERS];
    static unsigned next, ticks, underruns, blocks;
    static bool started;
    static u64 windowStart;
    static u64 mixTicksMax;
    unsigned queued = 0;
    for (unsigned i = 0; i < MIX_BUFFERS; ++i)
        if (buffers[i].status == NDSP_WBUF_QUEUED || buffers[i].status == NDSP_WBUF_PLAYING) ++queued;
    if (started && !queued) {
        ++underruns;
        __atomic_store_n(&s_mixUnderruns, Audio_MixUnderruns() + 1, __ATOMIC_RELAXED);
    }
    static MixLead lead;
    bool adaptive = __atomic_load_n(&s_adaptive, __ATOMIC_RELAXED);
    unsigned target = MixLead_Target(&lead, s_mixLead, MIX_BUFFERS - 2, queued, ticks, started, adaptive);
    __atomic_store_n(&s_mixTarget, target, __ATOMIC_RELAXED);
    while (queued < target) {
        ndspWaveBuf *buf = &buffers[next];
        if (buf->status == NDSP_WBUF_QUEUED || buf->status == NDSP_WBUF_PLAYING) break;
        unsigned frames = 170 + (ticks++ & 1);
        s16 *samples = s_mixPcm + next * MIX_FRAMES_MAX * 2;
        u64 begin = svcGetSystemTick();
        if (s_origDriver) {
            /* Cries and other wave voices: on the port's CPU mixer when
             * it is on, else on their own NDSP channels. */
            if (s_mixer) WaveOut_SoftMixRender(samples, frames);
            SndDriver7_Tick();
            SndDriver7_Render(samples, frames, s_mixer);
        } else {
            SeqPlayer_TickDriver();
            WaveOut_SoftMixRender(samples, frames);
        }
        u64 spent = svcGetSystemTick() - begin;
        if (spent > mixTicksMax) mixTicksMax = spent;
        memset(buf, 0, sizeof *buf);
        buf->data_pcm16 = samples;
        buf->nsamples = frames;
        DSP_FlushDataCache(samples, frames * 2 * sizeof *samples);
        ndspChnWaveBufAdd(MIX_CHANNEL, buf);
        next = (next + 1) % MIX_BUFFERS;
        ++queued;
        ++blocks;
        started = true;
    }
    u64 now = svcGetSystemTick();
    if (!windowStart) windowStart = now;
    if (now - windowStart >= 10ull * SYSCLOCK_ARM11) {
        static const char *const kLoudness[] = {"ORIGINAL", "CLEAN", "LOUD", "MAX"};
        WaveOutMixStats stats;
        WaveOut_SoftMixStats(&stats);
        Log_Line("AUDIO", "mixer 10s: peak %d of 32767 (DS level), out %d, clamped samples %u, loudness %s, "
                 "limiter min %d%%, voices max %u, underruns %u, blocks %u, slowest block %llu us",
                 stats.peak, stats.outPeak, stats.clipped, kLoudness[stats.loudness & 3], stats.limiterMinPercent,
                 stats.voicesMax, underruns, blocks, (unsigned long long)(mixTicksMax * 1000000ull / SYSCLOCK_ARM11));
        if (s_origDriver) {
            Snd7Stats d;
            SndDriver7_Stats(&d);
            Log_Line("AUDIO", "original driver 10s: ticks %lu, channels max %lu, peak %ld, clamped %lu",
                     (unsigned long)d.ticks, (unsigned long)d.voicesMax, (long)d.peak, (unsigned long)d.clipped);
        }
        windowStart = now;
        underruns = blocks = 0;
        mixTicksMax = 0;
    }
}

static void Audio_Thread(void *arg) {
    Worker *worker = arg;
    ndspWaveBuf buffers[BUFFER_COUNT] = {0};
    u64 bufferStart[BUFFER_COUNT] = {0};
    StrmPcm *stream = NULL;
    unsigned writeIndex = 0, rate = 0, baseMs = 0;
    u64 framesQueued = 0, fadeBegin = 0, fadeEnd = 0;
    unsigned volume = 0, channels = 2;
    bool eof = false;
    ndspChnSetFormat(STREAM_CHANNEL, NDSP_FORMAT_STEREO_PCM16);
    ndspChnSetInterp(STREAM_CHANNEL, NDSP_INTERP_LINEAR);

    const u64 period = SYSCLOCK_ARM11 / 200;
    u64 nextUpdate = svcGetSystemTick() + period;
    while (Worker_Run(worker)) {
        LightLock_Lock(&s_request.lock);
        StreamCommand command = s_request.command;
        unsigned fadeFrames = s_request.fadeFrames;
        unsigned id = s_request.id;
        unsigned offsetMs = s_request.offsetMs;
        char archive[sizeof s_request.archive];
        if (command == STREAM_START) memcpy(archive, s_request.archive, sizeof archive);
        s_request.command = STREAM_IDLE;
        s_request.fadeFrames = 0;
        LightLock_Unlock(&s_request.lock);

        /* Share a single worker without letting an SD open or a run of
         * reads monopolize it. The adaptive path tops up the mix before
         * a stream change and checks the 5 ms budget between reads. */
        bool protectMix = (s_mixer || s_origDriver) && __atomic_load_n(&s_adaptive, __ATOMIC_RELAXED);
        if (protectMix && command == STREAM_START) mix_pump();
        u64 mixDeadline = nextUpdate;
        if (command == STREAM_START || (command == STREAM_STOP && !fadeFrames)) {
            ndspChnWaveBufClear(STREAM_CHANNEL);
            StrmPcm_Close(stream);
            stream = NULL;
            memset(buffers, 0, sizeof buffers);
            writeIndex = 0;
            fadeEnd = framesQueued = 0;
            eof = false;
        }
        if (command == STREAM_START) {
            stream = StrmPcm_Open(archive, id, offsetMs);
            if (stream) {
                rate = StrmPcm_Rate(stream);
                baseMs = offsetMs;
                volume = StrmPcm_Volume(stream);
                channels = StrmPcm_Channels(stream);
                ndspChnSetRate(STREAM_CHANNEL, rate);
                set_mix(stream_gain(127, volume, channels));
                Log_Line("AUDIO", "stream %u started at %u Hz", id, rate);
            } else {
                Log_Line("AUDIO", "stream %u unavailable", id);
            }
        }
        if (stream && fadeFrames && !fadeEnd) {
            fadeBegin = monotonic_ms();
            fadeEnd = fadeBegin + ((u64)fadeFrames * 1000 + 59) / 60;
        }
        if (stream && fadeEnd) {
            u64 now = monotonic_ms();
            if (now >= fadeEnd) {
                ndspChnWaveBufClear(STREAM_CHANNEL);
                StrmPcm_Close(stream);
                stream = NULL;
            } else {
                unsigned fader = (unsigned)(127 * (fadeEnd - now) / (fadeEnd - fadeBegin));
                set_mix(stream_gain(fader, volume, channels));
            }
        }

        unsigned pos = 0;
        if (stream) {
            for (unsigned i = 0; i < BUFFER_COUNT && !eof; ++i) {
                ndspWaveBuf *buf = &buffers[writeIndex];
                if (buf->status != NDSP_WBUF_FREE && buf->status != NDSP_WBUF_DONE) break;
                if (protectMix && svcGetSystemTick() >= mixDeadline) {
                    mix_pump();
                    mixDeadline = svcGetSystemTick() + period;
                }
                s16 *samples = s_pcm + writeIndex * BUFFER_FRAMES * 2;
                unsigned count = StrmPcm_ReadStereo(stream, samples, BUFFER_FRAMES);
                eof = count < BUFFER_FRAMES;
                if (!count) break;
                buf->data_pcm16 = samples;
                buf->nsamples = count;
                bufferStart[writeIndex] = framesQueued;
                framesQueued += count;
                DSP_FlushDataCache(samples, count * 2 * sizeof *samples);
                ndspChnWaveBufAdd(STREAM_CHANNEL, buf);
                writeIndex = (writeIndex + 1) % BUFFER_COUNT;
            }
            bool pending = false;
            pos = baseMs ? baseMs : 1;
            for (unsigned i = 0; i < BUFFER_COUNT; ++i) {
                if (buffers[i].status == NDSP_WBUF_QUEUED || buffers[i].status == NDSP_WBUF_PLAYING) pending = true;
                if (buffers[i].status == NDSP_WBUF_PLAYING) {
                    pos = baseMs + (bufferStart[i] + ndspChnGetSamplePos(STREAM_CHANNEL)) * 1000 / rate;
                    if (!pos) pos = 1;
                }
            }
            if (eof && !pending) {
                StrmPcm_Close(stream);
                stream = NULL;
                pos = 0;
            }
        }
        LightLock_Lock(&s_request.lock);
        if (s_request.command == STREAM_IDLE) s_request.positionMs = pos;
        LightLock_Unlock(&s_request.lock);
        if (s_mixer || s_origDriver) mix_pump();
        else SeqPlayer_Tick();
        /* Keep the worker on a 5 ms clock even when refilling takes time. */
        u64 tick = svcGetSystemTick();
        if (tick < nextUpdate) {
            svcSleepThread((s64)((nextUpdate - tick) * 1000000000ull / SYSCLOCK_ARM11));
            nextUpdate += period;
        } else {
            /* The sequencer already caught up to wall time. Rephase after a stall. */
            nextUpdate = tick + period;
        }
    }

    ndspChnWaveBufClear(STREAM_CHANNEL);
    if (s_mixer || s_origDriver) ndspChnWaveBufClear(MIX_CHANNEL);
    StrmPcm_Close(stream);
}

#endif

bool Audio_IsNdspReady(void) {
#ifdef PBW2_LINK_GAME
    return s_ndsp;
#else
    return false;
#endif
}

void Audio_Start(void) {
#ifdef PBW2_LINK_GAME
    SeqPlayer_Init();
    Result result = ndspInit();
    if (R_FAILED(result)) {
        Log_Error("AUDIO", "ndspInit failed: 0x%08lx", (unsigned long)result);
        return;
    }
    s_ndsp = true;
    s_pcm = linearAlloc(BUFFER_COUNT * BUFFER_FRAMES * 2 * sizeof *s_pcm);
    if (!s_pcm) {
        Log_Error("AUDIO", "could not allocate PCM buffers");
        Audio_NdspExit();
        return;
    }
    /* Setting audio_mixer (SYSTEM, default on), read once here. */
    s_mixer = PbW2_ConfigGetBool("audio_mixer", true);
    Audio_SetAdaptiveLead(PbW2_ConfigGetBool("audio_adaptive", false));
    /* Setting audio_driver (AUDIO, default 1 = ORIGINAL), read once here. */
    s_origDriver = PbW2_ConfigGetInt("audio_driver", 1) == 1;
    if (s_mixer || s_origDriver) {
        s_mixPcm = linearAlloc(MIX_BUFFERS * MIX_FRAMES_MAX * 2 * sizeof *s_mixPcm);
        if (!s_mixPcm) {
            Log_Error("AUDIO", "could not allocate mixer buffers; one NDSP channel per voice, port sound driver");
            s_mixer = false;
            s_origDriver = false;
        }
    }
    if (s_mixer || s_origDriver) {
        int lead = PbW2_ConfigGetInt("audio_mix_lead", MIX_LEAD_DEFAULT);
        s_mixLead = lead < 2 ? 2 : lead > MIX_BUFFERS - 2 ? MIX_BUFFERS - 2 : (unsigned)lead;
        ndspChnReset(MIX_CHANNEL);
        ndspChnSetFormat(MIX_CHANNEL, NDSP_FORMAT_STEREO_PCM16);
        ndspChnSetInterp(MIX_CHANNEL, NDSP_INTERP_NONE);
        ndspChnSetRate(MIX_CHANNEL, 33513982.0f / 1024.0f);
        float mix[12] = {1.0f, 1.0f};
        ndspChnSetMix(MIX_CHANNEL, mix);
        if (s_mixer)
            Log_Line("AUDIO", "CPU mixer on: DS sound chip math at 32728 Hz, sequencer on the driver tick, "
                     "%u ticks queued (setting audio_mixer)", s_mixLead);
    }
    /* The ARM7 driver must be up before the worker ticks it and before
     * the game thread's NNS_SndInit sends it the first command packet. */
    if (s_origDriver) SndDriver_EnableOriginal();
    WaveOut_SetSoftMix(s_mixer);
    WaveOut_Init();
    ndspSetOutputMode(s_mono ? NDSP_OUTPUT_MONO : NDSP_OUTPUT_STEREO);
    s_dspLimiter = PbW2_ConfigGetBool("audio_dsp_limiter", false);
    apply_clipping();
    ndspSetMasterVol((float)s_masterVolume / 127.0f);
    LightLock_Init(&s_request.lock);
    s_request.ready = Workers_Start("audio", Audio_Thread, 0x20, Workers_AudioCore(), NULL);
    if (!s_request.ready && s_origDriver) {
        Log_Error("AUDIO", "audio worker did not start; original sound driver off, port driver used");
        s_origDriver = false;
        SndDriver_DisableOriginal();
    }
    if (s_request.ready) SeqPlayer_SetAudioThreadTick(true);
    else if (s_mixer) {
        /* Nothing would pump the mixer, so voices would never finish
         * and the game would wait on its cries: fall back to NDSP. */
        Log_Error("AUDIO", "audio worker did not start; CPU mixer off, one NDSP channel per voice");
        s_mixer = false;
        WaveOut_SetSoftMix(false);
    }
#endif
}

void Audio_NdspExit(void) {
#ifdef PBW2_LINK_GAME
    if (s_ndsp) {
        ndspExit();
        WaveOut_Shutdown();
        if (s_pcm) linearFree(s_pcm);
        s_pcm = NULL;
        if (s_mixPcm) linearFree(s_mixPcm);
        s_mixPcm = NULL;
        s_ndsp = false;
        s_request.ready = false;
        /* Hand the sequence tick back to the game thread, so music
         * keeps advancing (with the old game-thread timing) if the
         * audio worker ever goes away. */
        SeqPlayer_SetAudioThreadTick(false);
    }
#endif
}

#ifdef PBW2_LINK_GAME
/* Nitro: "puts every channel in the centre". NDSP's mono output mode
 * downmixes every voice the same way, so the in-game Mono option works. */
void NNS_SndSetMonoFlag(int flag) {
    bool mono = flag != 0;
    if (mono != s_mono) Log_Line("AUDIO", "output %s (game Options sound setting)", mono ? "mono" : "stereo");
    s_mono = mono;
    if (s_ndsp) ndspSetOutputMode(mono ? NDSP_OUTPUT_MONO : NDSP_OUTPUT_STEREO);
}

/* Nitro master volume 0..127, linear on the whole mix. */
void NNS_SndSetMasterVolume(int volume) {
    if (volume < 0) volume = 0;
    if (volume > 127) volume = 127;
    s_masterVolume = volume;
    if (s_ndsp) ndspSetMasterVol((float)volume / 127.0f);
}
#endif
