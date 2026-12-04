/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "types.h"
#include "nnsys/snd.h"
#include "nitro/snd.h"
#include "snd_arc.h"
#include "seq_player.h"
#include "wave_out.h"
#include "audio.h"
#include "log.h"
#include "config.h"
#include "stub_log.h"

#include <3ds.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef PBW2_LINK_GAME

/* Real NNS sequence playback on the NDSP path: BGM and every SE.
 *
 * The ARM7 sequence interpreter does not exist in this tree, so the
 * host runs it: the audio worker advances each playing sequence's tick clock from
 * wall time, the event parser walks the SSEQ tracks, and NOTE-ONs
 * resolve program -> instrument (SBNK) -> wave (SWAR) -> a host
 * voice (DS-mapped or overflow, see SEQ_VOICE_SLOTS) through the
 * wave player (wave_out.c). The sequence data is copied
 * at StartSeq time. Active sequences retain their banks and wave
 * archives when the game rolls back the sound heap.
 *
 * Format facts, verified against the staged SDAT (see work-log.md,
 * "Sequence player job"): SSEQ data starts at file offset nDataOffset
 * (0x1C); track 0 follows the 0xFE mask + 0x93 entries; 0x93/CALL/JUMP
 * addresses are indices into the data section. Quarter = 48 ticks;
 * ticks advance at tempo * 0.8 per second. SBNK instruments are
 * SNDInstData/SNDInstParam: type 1 PCM, 2 PSG, 3 NOISE, 16 drum set,
 * 17 key split. A single program's def is the 10-byte param; a
 * drum-set / key-split entry is the 12-byte SNDInstData (type, pad,
 * then the param). SWAVINFO is 12 bytes: type/loop/rate/time/
 * loopStart u16 (words)/loopLen u32 (words); the wave's total
 * length is loopStart + loopLen words. PSG (square, duty from
 * wave[0]) and noise are synthesized â€” the 3DS has no DS PSG
 * hardware. The 0x81 BANKPROG event carries only a program in
 * every real sequence (bank field always 0) â€” the track's bank is
 * the sequence's bank from its SDAT param.
 *
 * Honest degradation: with NDSP down, sequences still advance their
 * tick clock and report playing/not-playing on schedule (notes are
 * skipped, never waited on), so the game never hangs on a sound.
 * A sequence the game waits on reports its real tick and count, and
 * reaches EOT on time. Channel 15 is reserved for the PokeVoice cry
 * path (wave_out.c allocs it directly) â€” sequences never take it.
 * The wave player's linear PCM buffer is 512 KiB per channel: the
 * largest SDAT wave decodes to 451 KiB.
 *
 * Slice A limits (see work-log.md for the sized remainder): no
 * arithmetic opcodes (0xA0-0xBF â€” none appear in any inventoried
 * sequence; a track that hits one stops instead of desyncing), no
 * ADSR envelope is implemented for sampled notes too (the same
 * curve the PSG/noise synth bakes into its buffers, stepped on
 * the tick and applied through the channel volume).
 * Modulation (LFO) and portamento are implemented for sampled
 * notes with the driver's own constants (see the FSS block below
 * seq_sample_speed); the sustain byte converts through the
 * driver's square-law table (round 2). Sampled notes follow track pitch and
 * pitch-bend changes. PSG/noise bakes its envelope at note-on, but
 * its pitch is live too (round 5, audio-round5.md): the 0xE3 sweep
 * glide is rendered into the bake, and post-note-on bend/LFO terms
 * follow as a playback-rate delta, like the sampled path's speed. */

#define SEQ_SLOTS 32
#define SEQ_TRACKS 16
/* Per-track note slots. The driver has no per-track cap at all —
 * a note-on allocates a fresh channel and leaves every sounding
 * note untouched; the port's slots are the bookkeeping mirror of
 * its (wider) host voice pool. 8 covers the measured gate-only
 * concurrency peaks (exactly 4 on the busiest named-patient
 * tracks) with headroom for the release tails the driver lets
 * ring out (audio-round3.md Target 2b). */
#define SEQ_TRACK_NOTES 8
#define SEQ_DS_CHANNELS 16
#define SEQ_CRY_CHANNEL 15
/* Host overflow voices (polyphony lift): the game's channel
 * requests stay SEQ_DS_CHANNELS wide — that width is game design.
 * The HOST voice pool is wider: past the DS-mapped voices sit
 * SEQ_OVERFLOW_CHANNELS extra voices on NDSP 17..23 (wave_out.c).
 * How many voices a player can actually sound at once is
 * mask-dependent: the DS voices its alloc mask names (cry channel
 * excluded) + the 7 overflow + any DS voices its mask does NOT
 * name ("spare" voices, see seq_voice_spare — their NDSP channels
 * are physically idle for this player). Player 0's mask is
 * 0xbffe (DS 1..13 + the cry reserve), so its true total is
 * 13 + 7 + 2 spare = 22 — the first lift counted 15 DS voices
 * and silently gave seq 1104 only 20, which is the residual
 * REQ-21 measured (~6 channel-drops/pass; REQ-21 residual fix).
 * A voice slot indexes s_channels: slots 0..SEQ_DS_CHANNELS-1
 * are DS channels, the rest are overflow.
 * Priority-stealing remains the valve, but only ABOVE this cap:
 * a note steals only when no DS voice, no finished voice, no
 * overflow voice and no spare voice is free; below that, the
 * final resort is truncating the faintest ADSR release tail
 * (seq_alloc_channel step 5).
 *
 * Frame-rate decoupling (Nate, Nov 27): this pool is managed only
 * from seq_note_on / seq_note_off, reached from SeqPlayer_Tick —
 * the audio thread's wall-clock tick (audio.c, 5 ms period,
 * svcGetSystemTick dt), never from a frame/vsync path. No pool
 * decision is paced by frames. (Pre-existing touchpoint, flagged
 * in the work log: StartSeqEx processes a sequence's first events
 * on the game thread, so a sequence's very first notes claim
 * voices there; every later claim/steal/free is audio-thread.) */
#define SEQ_OVERFLOW_CHANNELS 7
#define SEQ_VOICE_SLOTS (SEQ_DS_CHANNELS + SEQ_OVERFLOW_CHANNELS)

/* Setting audio_ds_voices (SYSTEM, default off, live): keep 16
 * hardware-mapped voices with the DS instrument channel restrictions
 * and priority order. A blocked effect can borrow an idle compatible
 * channel or replace a release tail outside its player mask. If the
 * DS synth channels are full, an idle PCM channel can render the effect. */
static volatile bool s_dsVoices;

void SeqPlayer_SetDsVoices(bool on) {
    s_dsVoices = on;
}
#define SEQ_CALL_DEPTH 4
#define SEQ_LOOP_DEPTH 4
#define SEQ_TICKS_PER_QUARTER 48

/* ARM7 sound driver envelope period, paced by the audio clock. */
#define SEQ_ENV_TICK_SECONDS (174592.0f / 33513982.0f)

/* Sample-timer clock for SWAV playback rates (measured audit, round
 * 1: docs/perf/grok-perf-catalogue.md, Sound). The DS channel timer
 * counts at the bus clock / 2 = 33513982 / 2 = 16756991 Hz (NitroSDK
 * SND_TIMER_CLOCK); 16777216 (FSS's 2^24) makes every sampled
 * sequence note 1200*log2(16777216/16756991) = +2.09 cents sharp
 * against the DS, while the cry path (wave_out speed) already plays
 * at the true clock. Setting audio_ds_clock (SYSTEM tab, default
 * on since the owner ran it on hardware, build 47) selects the DS
 * clock for sampled notes and the PSG/noise synth. Read once:
 * takes effect at the next launch. Pitch only - every rate still
 * goes to NDSP, so audio stays on the DSP clock. */
static u32 seq_timer_clock(void) {
    static int s_dsClock = -1;
    if (s_dsClock < 0) {
        s_dsClock = PbW2_ConfigGetBool("audio_ds_clock", true) ? 1 : 0;
        Log_Line("AUDIO", "sample clock: %s (setting audio_ds_clock, SYSTEM tab)",
                 s_dsClock ? "DS 16756991 Hz (true DS pitch)" : "16777216 Hz (+2.09 cents, legacy)");
    }
    return s_dsClock ? 16756991u : 16777216u;
}
#define SEQ_ENV_AMP_RANGE (723 * 128)

/* The DS uses fixed-point attenuation, in 1/1280 dB. Decay and
 * release share the same per-tick rate. */
static int seq_env_fall_rate(unsigned value) {
    if (value == 127) return 65535;
    if (value == 126) return 120 * 128;
    if (value < 50) return 2 * (int)value + 1;
    return (60 * 128) / (126 - (int)value);
}

/* The driver's sustain conversion, tenths of a dB for sustain
 * bytes 0..127: the table the shipped driver itself carries.
 * Round 2 embedded VGMTrans's DECIBEL_SQUARE_TABLE, which equals
 * this table at every byte >= 8 but clamps bytes 1..7 at -480
 * (-48.0 dB). Round 3 (audio-round3.md, Target 5) settled the
 * divergence against the ROM: the ARM7 sound-driver binary in
 * black2.nds stores this table at ARM7 offset 0x114ac, and it
 * matches FSS's Cnv_Sust dump (fincs' FeOS Sound System, from a
 * disassembly of the driver; see n3ds/THIRD_PARTY.md) at all 128
 * entries, while the clamped variant occurs nowhere in the ROM.
 * Byte 0 is the driver's -32768 sentinel: seq_env_init never
 * reads it (sustain 0 maps to the silence floor first), but the
 * volume conversion in seq_volume_attenuation does, and there
 * the sentinel is what makes a 0 volume byte true silence in
 * the driver (the sum clamps at -723). */
static const s16 s_seqSustainSquareDb[128] = {
    -32768, -722, -721, -651, -601, -562, -530, -503,
    -480, -460, -442, -425, -410, -396, -383, -371,
    -360, -349, -339, -330, -321, -313, -305, -297,
    -289, -282, -276, -269, -263, -257, -251, -245,
    -239, -234, -229, -224, -219, -214, -210, -205,
    -201, -196, -192, -188, -184, -180, -176, -173,
    -169, -165, -162, -158, -155, -152, -149, -145,
    -142, -139, -136, -133, -130, -127, -125, -122,
    -119, -116, -114, -111, -109, -106, -103, -101,
    -99, -96, -94, -91, -89, -87, -85, -82,
    -80, -78, -76, -74, -72, -70, -68, -66,
    -64, -62, -60, -58, -56, -54, -52, -50,
    -49, -47, -45, -43, -42, -40, -38, -36,
    -35, -33, -31, -30, -28, -27, -25, -23,
    -22, -20, -19, -17, -16, -14, -13, -11,
    -10, -8, -7, -6, -4, -3, -1, 0,
};

enum {
    SEQ_ENV_ATTACK = 0,
    SEQ_ENV_DECAY,
    SEQ_ENV_SUSTAIN,
    SEQ_ENV_RELEASE,
};

typedef struct {
    int amp;     /* level in driver units: -92544 .. 0 */
    int atkMul;  /* attack: per-tick multiplier in units of 1/256 */
    int decRate;
    int relRate;
    int susAmp;
    u8 phase;
} SeqEnv;

static void seq_env_init(SeqEnv *env, int attack, int decay, int sustain, int release) {
    static const u8 fastAttack[] = {
        0, 1, 5, 14, 26, 38, 51, 63, 73, 84, 92, 100, 109, 116, 123, 127, 132, 137, 143,
    };
    attack &= 127;
    env->atkMul = attack < 109 ? 255 - attack : fastAttack[127 - attack];
    env->decRate = seq_env_fall_rate(decay & 127);
    env->relRate = seq_env_fall_rate(release & 127);
    env->susAmp = sustain == 0 ? -SEQ_ENV_AMP_RANGE : s_seqSustainSquareDb[sustain & 127] * 128;
    env->amp = env->atkMul ? -SEQ_ENV_AMP_RANGE : 0;
    env->phase = env->atkMul ? SEQ_ENV_ATTACK : SEQ_ENV_DECAY;
}

/* One driver tick (~5.21 ms) of the envelope state machine. */
static void seq_env_step(SeqEnv *env) {
    switch (env->phase) {
    case SEQ_ENV_ATTACK:
        env->amp = -((-env->amp * env->atkMul) >> 8);
        if (env->amp == 0) env->phase = SEQ_ENV_DECAY;
        break;
    case SEQ_ENV_DECAY:
        env->amp -= env->decRate;
        if (env->amp <= env->susAmp) {
            env->amp = env->susAmp;
            env->phase = SEQ_ENV_SUSTAIN;
        }
        break;
    case SEQ_ENV_RELEASE:
        env->amp -= env->relRate;
        if (env->amp < -SEQ_ENV_AMP_RANGE) env->amp = -SEQ_ENV_AMP_RANGE;
        break;
    default: /* SEQ_ENV_SUSTAIN: hold */
        break;
    }
}

/* Linear gain for a driver-domain level. */
static float seq_env_gain(float amp) {
    if (amp <= -SEQ_ENV_AMP_RANGE) return 0.0f;
    if (amp >= 0.0f) return 1.0f;
    return powf(10.0f, amp / 25600.0f); /* amp/1280 = dB, /20 for gain */
}

typedef struct {
    NNSSndWaveOutHandle wave;
    int dsCh; /* host voice slot (see SEQ_VOICE_SLOTS); -1 when the
               * note is timed but not sounding (NDSP down) */
    u8 note;
    u8 velocity;
    u8 instrumentPan;
    u32 endTick;
    int samplePitch;
    int key; /* MIDI note including transpose at note-on. */
    bool held;
    u16 sampleTimer;
    /* ADSR envelope (sampled notes; the synth bakes its own into the
     * generated buffer). attack/decay/sustain/release are the
     * instrument's SNDInstParam bytes after track overrides. The
     * curve is the Nitro sound driver's own envelope (SeqEnv
     * below): a level in the driver's decibel domain, stepped on
     * the driver's ~5.21 ms tick on the audio thread's wall clock.
     * envTickAcc carries sub-tick remainders between steps. At the
     * gate end the voice enters the release phase instead of
     * cutting off, keeps its channel through the tail like the
     * real player, and is freed when the envelope reaches silence
     * Baked notes use releaseEndTick to finish their rendered tail. */
    u8 attack, decay, sustain, release;
    SeqEnv env;
    float envTickAcc, releaseSeconds, envLevel;
    u32 releaseEndTick;
    bool enveloped, releasing, naturalEnd, detached;
    int channelVolume, appliedEnvAmp;
    /* Modulation (LFO) and portamento state, latched from the
     * track at note-on like the driver's channels (see the FSS
     * block below seq_sample_speed). modPitch/modPan/modVolDb are
     * the current terms the tick step computed; appliedVolDb /
     * appliedModPan / dynPitch remember what the channel was last
     * told, so the tick step only writes on change. */
    u16 modCounter;  /* 15-bit LFO phase */
    u16 modDelayCnt; /* driver ticks since note-on, vs modDelay */
    u8 modDepth, modSpeed, modType, modRange;
    u16 modDelay;
    u32 modGen; /* track modGen at latch time */
    int modPitch;     /* type 0 term, 1/64 semitones */
    int modPan;       /* type 2 term, pan units */
    int modVolDb;     /* type 1 term in tenths of a dB, as the driver sums it */
    int appliedVolDb;
    int appliedModPan;
    int sweepPitch;   /* glide offset at note-on, 1/64 semitones */
    int sweepOffset;  /* current glide offset, 1/64 semitones */
    u32 sweepLen, sweepCnt;
    BOOL manualSweep; /* sweepLen counts sequence ticks, not driver ticks */
    int dynPitch;     /* last pitch total written to the channel */
    int synthBasePitch; /* synth voices: the pitch term the bake used
                         * (transpose*64 + track pitch at note-on);
                         * the tick step applies only the delta since
                         * then, as a playback rate (round 5) */
    BOOL active;
} SeqNote;

typedef struct {
    BOOL active;
    BOOL muted;
    const u8 *pos;
    u32 wait;
    u8 volume;     /* 0xC1, default 127 */
    u8 expression; /* 0xD5, default 127 */
    u8 pan;        /* 0xC0, default 64 */
    s8 panOffset;  /* Signed adjustment from the game. */
    s8 transpose;  /* 0xC3, default 0 */
    s8 bend;       /* 0xC4, default 0 */
    u8 bendRange;  /* 0xC5, default 2 */
    u8 program;    /* 0x81 */
    u8 priority;   /* 0xC6, default 64 */
    BOOL noteWait;   /* 0xC7, advance by note length when enabled */
    bool waitForNotes; /* A zero-length note waits for the track to fall silent. */
    BOOL tie;      /* 0xC8 */
    u8 attack, decay, sustain, release; /* 0xD0-0xD3 */
    u8 modDepth, modSpeed, modType, modRange; /* 0xCA-0xCD */
    u16 modDelay;  /* 0xE0, in driver ticks */
    u32 modGen;    /* bumped by 0xCA-0xCD / 0xE0 and the API setters */
    BOOL portamento; /* the driver's PortamentoBit: 0xC9/0xCE/0xE3 */
    u8 portaTime;    /* 0xCF */
    BOOL lastCmp;    /* result of the last 0xB8-0xBD compare, read by 0xA2 IF */
    s16 sweepPitch;  /* 0xE3, 1/64 semitones */
    int portaKey;    /* key the next note glides from (incl. transpose) */
    s16 pitch;     /* SetTrackPitch, 64 units per semitone */
    u32 callStack[SEQ_CALL_DEPTH];
    u8 callDepth;
    struct {
        u32 startPos;
        u32 remaining;
    } loopStack[SEQ_LOOP_DEPTH];
    u8 loopDepth;
    SeqNote notes[SEQ_TRACK_NOTES];
} SeqTrack;

typedef struct {
    unsigned refs;
    u8 data[];
} SeqRetiredArchive;

typedef struct {
    const u8 *data;
    SeqRetiredArchive *retired;
} SeqArchiveRef;

typedef struct {
    BOOL inUse;
    int playerNo, seqNo, bankNo, playerPrio;
    /* Bank first, followed by the wave archives in bank slot order. */
    SeqArchiveRef assets[1 + NNS_SND_ARC_BANK_TO_WAVEARC_NUM];
    int channelPrio; /* SDAT SEQ param cpr: base of every note's channel priority */
    NNSSndHandle *handle;
    u8 *seqData;
    u32 seqLen;
    u16 trackMask;
    u32 tempo; /* BPM, default 120 */
    float tickAcc;
    u32 tick;
    int volume; /* SetVolume / 0xC2 master volume, default from seq param */
    int fadeVol; /* fade level 0..127, default 127 */
    int fadeTarget; /* MoveVolume target, -1 = no fade running */
    int fadeFramesLeft, fadeFramesTotal, fadeStartVol;
    u64 fadeStartTick;
    BOOL stopAtFadeEnd;
    BOOL draining;     /* tracks ended naturally; sounding voices ring
                        * out before the slot is freed (round 5) */
    BOOL finishLogged; /* finish lines already emitted (at drain start) */
    u32 drainStartTick;
    BOOL paused;
    int tempoRatio; /* 256 = 1.0 */
    /* SSEQ player variables (0xA0-0xBD command family): one array
     * per sequence instance, every slot initialised to -1 at
     * StartSeqEx, as in the driver (FSS Player: variables[32],
     * memset to -1). */
    s16 variables[32];
    u32 noteCount, droppedNotes;
    u32 calcOps, noiseNotes, psgNotes; /* round-4 instrumentation */
    unsigned unmappedNotes, missingWave, channelUnavailable, queueFailed;
    SeqTrack tracks[SEQ_TRACKS];
} SeqSlot;

typedef struct {
    BOOL inUse;
    int slot, track, noteIdx;
    int priority;
    u64 order;
} SeqChannel;

static SeqSlot s_slots[SEQ_SLOTS];
static SeqChannel s_channels[SEQ_VOICE_SLOTS];
static u64 s_channelOrder;
static NNSSndHeapHandle s_heap; /* stashed by NNS_SndArcPlayerSetup */
static int s_playerVolume[32];
static int s_playableSeqCount[32];
static u32 s_allocChBitFlag[32];
static u64 s_lastTick;
static BOOL s_setupDone;
static BOOL s_ndspDownLogged;
/* Serializes the slot state (s_slots, s_playerVolume,
 * s_playableSeqCount, s_allocChBitFlag, s_lastTick) between the game
 * thread (public entry points) and the audio thread (SeqPlayer_Tick).
 * The tick calls into wave_out while holding this lock, so the order
 * is seq -> wave; the cry/mic paths take only the wave lock, so there
 * is no reverse nesting. LightLock is non-recursive: the three
 * delegating entry points (StartSeq, SetInitialVolume, SetTrackMuteEx)
 * do NOT take it — their targets do. */
static LightLock s_seqLock;
static bool s_audioThreadTick;

void SeqPlayer_Init(void) {
    LightLock_Init(&s_seqLock);
}

void SeqPlayer_SetAudioThreadTick(bool on) {
    __atomic_store_n(&s_audioThreadTick, on, __ATOMIC_RELEASE);
}

/* The game can roll back its sound heap on a BGM change while an
 * effect still has notes to play. Move any referenced file out of
 * that heap before its storage can be recycled. Active sequences
 * share one copy and release it when their slots finish. */
static void seq_preserve_archive_file(const void *mem, u32 size) {
    SeqRetiredArchive *retired = NULL;
    bool attempted = false;
    for (int i = 0; i < SEQ_SLOTS; ++i) {
        SeqSlot *slot = &s_slots[i];
        if (!slot->inUse) continue;
        for (unsigned j = 0; j < sizeof slot->assets / sizeof slot->assets[0]; ++j) {
            SeqArchiveRef *asset = &slot->assets[j];
            if (asset->data != mem) continue;
            if (!attempted) {
                attempted = true;
                retired = malloc(sizeof *retired + size);
                if (retired) {
                    retired->refs = 0;
                    memcpy(retired->data, mem, size);
                } else {
                    Log_Line("AUDIO", "cannot retain %lu-byte archive file for seq=%d",
                             (unsigned long)size, slot->seqNo);
                }
            }
            asset->retired = retired;
            asset->data = retired ? retired->data : NULL;
            if (retired) ++retired->refs;
        }
    }
}

void SeqPlayer_ReleaseArchiveFile(uint32_t fileId, const void *mem, uint32_t size) {
    LightLock_Lock(&s_seqLock);
    seq_preserve_archive_file(mem, size);
    if (NNS_SndArcGetFileAddress(fileId) == mem) NNS_SndArcSetFileAddress(fileId, NULL);
    LightLock_Unlock(&s_seqLock);
}

static void seq_release_assets(SeqSlot *slot) {
    for (unsigned i = 0; i < sizeof slot->assets / sizeof slot->assets[0]; ++i) {
        SeqRetiredArchive *retired = slot->assets[i].retired;
        if (retired && --retired->refs == 0) free(retired);
        slot->assets[i] = (SeqArchiveRef){0};
    }
}

static u16 seq_rd16(const u8 *p) { return (u16)(p[0] | (p[1] << 8)); }

static u32 seq_rd32(const u8 *p) {
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static u32 seq_rd_varlen(const u8 *p, u32 *adv) {
    u32 v = 0, i = 0;
    for (;;) {
        u8 x = p[i++];
        v = (v << 7) | (x & 0x7f);
        if (!(x & 0x80)) break;
        if (i >= 4) break;
    }
    *adv = i;
    return v;
}

static SeqSlot *seq_slot_from_handle(NNSSndHandle *handle) {
    int i;
    if (!handle || !handle->player) return NULL;
    for (i = 0; i < SEQ_SLOTS; ++i) {
        if (s_slots[i].inUse && (struct NNSSndSeqPlayer *)&s_slots[i] == handle->player) return &s_slots[i];
    }
    return NULL;
}

static int seq_count_on_player(int playerNo) {
    int i, n = 0;
    for (i = 0; i < SEQ_SLOTS; ++i) {
        if (s_slots[i].inUse && s_slots[i].playerNo == playerNo) ++n;
    }
    return n;
}

static int seq_count_seq(int seqNo) {
    int i, n = 0;
    for (i = 0; i < SEQ_SLOTS; ++i) {
        if (s_slots[i].inUse && s_slots[i].seqNo == seqNo) ++n;
    }
    return n;
}

/* Resolve one note to a playable wave. Returns FALSE when the note has
 * no instrument (empty program, unloaded bank, oversize sample) â€” the
 * caller skips it. The result is either a sampled wave (PCM/ADPCM
 * from a SWAR) or a synthesized one (PSG square / noise, generated
 * at note-on time â€” the 3DS has no DS PSG hardware).
 *
 * SBNK instrument types (SNDInstData / SNDInstParam, lib/nitro):
 *   1 PCM, 2 PSG, 3 NOISE, 4 DIRECTPCM, 5 NULL, 16 drum set,
 *   17 key split. A single program's def is the 10-byte param
 *   directly; a drum-set / key-split entry is the 12-byte
 *   SNDInstData (type u8, pad u8, then the param), so the wave
 *   fields sit 2 bytes further in.
 * SWAVINFO is 12 bytes: type/loop/rate/time/loopStart u16 (words)/
 * loopLen u32 (words). The wave's total length is
 * loopStart + loopLen words â€” loopLen alone is only the loop
 * section, and using it as the total breaks every looping wave
 * (loopStart lands past the end of the buffer). */
typedef struct {
    int kind; /* 0 sampled, 1 PSG square, 2 noise */
    int format; /* sampled only: 0 PCM8, 1 PCM16, 2 IMA-ADPCM */
    int rate;
    BOOL loop;
    const u8 *data; /* sampled only; ADPCM: points at the 4-byte header */
    u32 samples;    /* sampled only: total samples incl. ADPCM header samples */
    u32 loopStart;  /* sampled only: loop start in samples */
    u16 timer; /* sampled only: SWAV playback period */
    u8 defNote, pan;
    u8 attack, decay, sustain, release;
    int duty; /* PSG only: wave[0], 0-7 -> (duty+1)/8 pulse width */
} SeqWave;

static BOOL seq_resolve_wave(const SeqSlot *slot, int program, int note, SeqWave *out, const char **reason) {
    const u8 *sbnk = slot->assets[0].data;
    u32 nCount, rec, off;
    int frec;
    /* The resolved instrument: type + SNDInstParam fields. */
    int instType;
    u16 wave0, wave1;
    u8 defNote, atk, dec, sus, rel, pan;

    *reason = "bank unloaded";
    if (!sbnk) return FALSE;
    /* The driver skips empty programs and keys outside an instrument.
     * Leave reason unset for that case so it is not counted as a lost wave. */
    *reason = NULL;
    nCount = seq_rd32(sbnk + 0x38);
    if (program < 0 || (u32)program >= nCount) return FALSE;
    rec = seq_rd32(sbnk + 0x3c + 4 * (u32)program);
    frec = (int)(rec & 0xff);
    off = rec >> 8;
    if (frec == 0 || frec == 5) return FALSE;
    if (frec == 1 || frec == 2 || frec == 3 || frec == 4) {
        /* 10-byte SNDInstParam at the record offset. */
        instType = frec;
        wave0 = seq_rd16(sbnk + off);
        wave1 = seq_rd16(sbnk + off + 2);
        defNote = sbnk[off + 4];
        atk = sbnk[off + 5];
        dec = sbnk[off + 6];
        sus = sbnk[off + 7];
        rel = sbnk[off + 8];
        pan = sbnk[off + 9];
    } else if (frec == 16 || frec == 17) {
        /* Drum set / key split: entries are 12-byte SNDInstData. */
        const u8 *def;
        if (frec == 16) {
            int lower = sbnk[off], upper = sbnk[off + 1];
            if (note < lower || note > upper) return FALSE;
            def = sbnk + off + 2 + 12 * (u32)(note - lower);
        } else {
            int i, region = -1;
            for (i = 0; i < 8; ++i) {
                u8 b = sbnk[off + (u32)i];
                if (b == 0) break;
                if (note <= b) {
                    region = i;
                    break;
                }
            }
            if (region < 0) return FALSE;
            def = sbnk + off + 8 + 12 * (u32)region;
        }
        instType = def[0];
        wave0 = seq_rd16(def + 2);
        wave1 = seq_rd16(def + 4);
        defNote = def[6];
        atk = def[7];
        dec = def[8];
        sus = def[9];
        rel = def[10];
        pan = def[11];
    } else {
        *reason = "instrument type";
        return FALSE;
    }
    if (instType == 0 || instType == 5) return FALSE;
    out->defNote = defNote;
    out->pan = pan;
    out->attack = atk;
    out->decay = dec;
    out->sustain = sus;
    out->release = rel;
    if (instType == 2) {
        out->kind = 1; /* PSG square */
        out->duty = (int)wave0;
        return TRUE;
    }
    if (instType == 3) {
        out->kind = 2; /* noise */
        out->duty = 0;
        return TRUE;
    }
    if (instType != 1) {
        *reason = "instrument type";
        return FALSE;
    }
    /* PCM: wave0 = swav, wave1 = swar. */
    {
        u16 swav = wave0, swarNo = wave1;
        u32 nSamp, infoOff;
        const u8 *swar, *info;
        int format, rate, loopStartWords;
        u32 loopLenWords, totalWords;
        *reason = "wave archive reference";
        if (swarNo >= NNS_SND_ARC_BANK_TO_WAVEARC_NUM) return FALSE;
        swar = slot->assets[1 + swarNo].data;
        *reason = "wave archive unloaded";
        if (!swar) return FALSE;
        *reason = "sample index or format";
        nSamp = seq_rd32(swar + 0x38);
        if ((u32)swav >= nSamp) return FALSE;
        infoOff = seq_rd32(swar + 0x3c + 4 * (u32)swav);
        if (!infoOff) return FALSE;
        /* The Musical can replace an entry with a live wave address. */
        info = infoOff < 0x02000000u ? swar + infoOff : (const u8 *)(uintptr_t)infoOff;
        format = info[0];
        if (format < 0 || format > 2) return FALSE;
        out->kind = 0;
        out->format = format;
        out->loop = info[1] ? TRUE : FALSE;
        /* The driver plays the SWAV timer, not the header rate:
         * NoteOn sets TIMER = time, and rate is that value rounded
         * to whole Hz at authoring time (FSS Track::NoteOn). Using
         * rate left every sampled note flat by the rounding —
         * median 0.126% (~2.2 cents), max 0.379% (~6.6 cents)
         * across the SDAT's wave archives (round-4 census). Derive
         * the rate from the timer exactly as the hardware rate
         * falls out: 16777216 / time. (The cry path already does
         * this via its speed derivation; sequences now match.) */
        rate = seq_rd16(info + 2);
        out->timer = seq_rd16(info + 4);
        if (out->timer > 0) {
            u32 clock = seq_timer_clock();
            rate = (int)((clock + out->timer / 2u) / out->timer);
        }
        if (rate <= 0) return FALSE;
        out->rate = rate;
        loopStartWords = seq_rd16(info + 6);
        loopLenWords = seq_rd32(info + 8);
        totalWords = (u32)loopStartWords + loopLenWords;
        out->data = info + 12;
        if (format == 2) {
            out->samples = totalWords * 8; /* 4 bytes/word, 2 samples/byte */
            out->loopStart = (u32)loopStartWords * 8;
            if (out->samples <= 8 || (out->samples & 7) || (out->loopStart & 7)) return FALSE;
            if (out->samples > 262144) return FALSE; /* wave_out 512 KiB cap */
        } else if (format == 1) {
            out->samples = totalWords * 2;
            out->loopStart = (u32)loopStartWords * 2;
            if (out->samples > 262144) return FALSE;
        } else {
            out->samples = totalWords * 4;
            out->loopStart = (u32)loopStartWords * 4;
            if (out->samples > 524288) return FALSE;
        }
        if (out->samples == 0) return FALSE;
        return TRUE;
    }
}

/* DS channel 15 is reserved for the cry path. */
static SeqNote *seq_channel_note(const SeqChannel *channel) {
    return &s_slots[channel->slot].tracks[channel->track].notes[channel->noteIdx];
}

static void seq_free_channel(int ch) {
    SeqChannel *channel = &s_channels[ch];
    SeqNote *note = seq_channel_note(channel);
    NNS_SndWaveOutFreeChannel(note->wave);
    note->active = FALSE;
    note->wave = NULL;
    note->dsCh = -1;
    channel->inUse = FALSE;
}

static NNSSndWaveOutHandle seq_claim_channel(SeqSlot *slot, int trackIdx, int noteIdx, int priority, int ch) {
    NNSSndWaveOutHandle wave = ch < SEQ_DS_CHANNELS
                                   ? WaveOut_AllocSequenceChannel(ch)
                                   : WaveOut_AllocSequenceOverflowChannel(ch - SEQ_DS_CHANNELS);
    if (wave) {
        s_channels[ch] = (SeqChannel){TRUE, (int)(slot - s_slots), trackIdx, noteIdx, priority, s_channelOrder++};
        slot->tracks[trackIdx].notes[noteIdx].dsCh = ch;
    }
    return wave;
}

/* The game's alloc mask names DS channels only; overflow voices are
 * host-owned and always eligible. The cry channel is never eligible. */
static bool seq_voice_eligible(int voice, u32 allowed) {
    return voice >= SEQ_DS_CHANNELS || (allowed & (1u << voice)) != 0;
}

/* A DS voice the requesting player's mask does NOT name (and not the
 * cry reserve) is spare for that player: the mask keeps the game's
 * own allocator off it, so its NDSP channel sits idle while sibling
 * channels saturate. The host pool may claim a spare voice exactly
 * like an overflow voice — free or finished only, never stolen from
 * a sounding note — and a player whose mask DOES name the channel
 * keeps its normal reclaim/steal rights over it. (`allowed` already
 * has the cry bit cleared, hence the explicit cry check.) */
static bool seq_voice_spare(int voice, u32 allowed) {
    return voice < SEQ_DS_CHANNELS && voice != SEQ_CRY_CHANNEL &&
           !(allowed & (1u << voice));
}

/* A voice this note may take or steal under audio_ds_voices. */
static bool seq_voice_ds(int voice, u32 allowed) {
    return voice < SEQ_DS_CHANNELS && (allowed & (1u << voice)) != 0;
}

static const u8 s_dsChannelOrder[SEQ_DS_CHANNELS] = {
    4, 5, 6, 7, 2, 0, 3, 1, 8, 9, 10, 11, 14, 12, 15, 13,
};

static int seq_channel_level(int volume) {
    static const u8 shifts[] = {0, 1, 2, 4};
    return ((volume & 127) << 4) >> shifts[(volume >> 8) & 3];
}

static NNSSndWaveOutHandle seq_claim_idle_ds(SeqSlot *slot, int trackIdx, int noteIdx,
                                               int priority, u32 allowed) {
    for (int i = 0; i < SEQ_DS_CHANNELS; ++i) {
        int ch = s_dsChannelOrder[i];
        if (!(allowed & (1u << ch))) continue;
        if (s_channels[ch].inUse) {
            if (NNS_SndWaveOutIsPlaying(seq_channel_note(&s_channels[ch])->wave)) continue;
            seq_free_channel(ch);
        }
        NNSSndWaveOutHandle wave = seq_claim_channel(slot, trackIdx, noteIdx, priority, ch);
        if (wave) return wave;
    }
    return NULL;
}

static NNSSndWaveOutHandle seq_alloc_channel(SeqSlot *slot, int trackIdx, int noteIdx, int priority,
                                             int kind) {
    u32 mask = s_allocChBitFlag[slot->playerNo];
    const bool dsVoices = s_dsVoices;
    /* NitroSystem leaves the default channel mask in place for zero. */
    u32 allowed = (mask ? mask : 0xffffu) & ~(1u << SEQ_CRY_CHANNEL);
    NNSSndWaveOutHandle wave;
    int victim = -1;
    u32 effectSpare = 0;
    u32 effectPcmSpare = 0;

    if (dsVoices) {
        /* The DS's channel set for this kind of note (SND driver:
         * PCM any channel, PSG 8..13, noise 14..15). The cry channel
         * is the game's only while a cry holds it (its wave-out then
         * owns the slot, so it is not free here). */
        static const u32 kindMask[] = {0xffffu, 0x3f00u, 0xc000u};
        u32 compatible = kindMask[kind];
        allowed = (mask ? mask : 0xffffu) & compatible;
        wave = seq_claim_idle_ds(slot, trackIdx, noteIdx, priority, allowed);
        if (wave) return wave;
        /* The game's SFX players are 1..5. In a saturated player
         * mask, they can borrow a compatible channel before dropping
         * a note. Leave the cry channel available for direct playback. */
        if (slot->playerNo >= 1 && slot->playerNo <= 5) {
            effectSpare = compatible & ~allowed & ~(1u << SEQ_CRY_CHANNEL);
            /* Synth effects already reach the host as PCM. If their
             * DS synth lanes are full, an idle PCM lane can carry them. */
            effectPcmSpare = 0x00ffu & ~compatible;
        }
    }

    /* 1. A free DS-mapped voice in expanded mode. */
    for (int ch = 0; ch < SEQ_DS_CHANNELS && !dsVoices; ++ch) {
        if (!(allowed & (1u << ch)) || s_channels[ch].inUse) continue;
        wave = seq_claim_channel(slot, trackIdx, noteIdx, priority, ch);
        if (wave) return wave;
    }

    /* 2. A voice whose wave already finished, DS slots first, then
     * overflow — reclaiming one keeps the overflow pool in reserve
     * for genuinely simultaneous notes. Spare DS voices (below) are
     * reclaimable on the same terms. */
    for (int ch = 0; ch < SEQ_VOICE_SLOTS && !dsVoices; ++ch) {
        SeqChannel *channel = &s_channels[ch];
        if (!(seq_voice_eligible(ch, allowed) || seq_voice_spare(ch, allowed)) || !channel->inUse) continue;
        if (NNS_SndWaveOutIsPlaying(seq_channel_note(channel)->wave)) continue;
        seq_free_channel(ch);
        wave = seq_claim_channel(slot, trackIdx, noteIdx, priority, ch);
        if (wave) return wave;
    }

    /* 3. A free overflow voice: the polyphony lift proper. Notes
     * that used to drop as channel-unavailable sound here instead. */
    for (int ch = SEQ_DS_CHANNELS; ch < SEQ_VOICE_SLOTS && !dsVoices; ++ch) {
        if (s_channels[ch].inUse) continue;
        wave = seq_claim_channel(slot, trackIdx, noteIdx, priority, ch);
        if (wave) return wave;
    }

    /* 3b. A free spare DS voice (see seq_voice_spare): claimed only
     * after every mask-named and overflow voice is spoken for, so
     * the channels other players name stay untouched while any
     * dedicated host voice remains. */
    for (int ch = 0; ch < SEQ_DS_CHANNELS && !dsVoices; ++ch) {
        if (!seq_voice_spare(ch, allowed) || s_channels[ch].inUse) continue;
        wave = seq_claim_channel(slot, trackIdx, noteIdx, priority, ch);
        if (wave) return wave;
    }

    /* 4. Only with the whole pool sounding does priority-stealing
     * remain, across DS and overflow voices alike: the lowest
     * priority first; among equals the QUIETEST channel, then the
     * oldest in expanded mode. DS mode compares the actual packed
     * channel level and breaks ties in hardware allocation order.
     * Expanded mode retains the existing envelope-based order. A victim
     * must sit at or below the new note's priority: notes never
     * steal up. */
    float victimLevel = 0.0f;
    int channelCount = dsVoices ? SEQ_DS_CHANNELS : SEQ_VOICE_SLOTS;
    for (int i = 0; i < channelCount; ++i) {
        int ch = dsVoices ? s_dsChannelOrder[i] : i;
        SeqChannel *channel = &s_channels[ch];
        SeqNote *cnote;
        float level;
        if (!(dsVoices ? seq_voice_ds(ch, allowed) : seq_voice_eligible(ch, allowed)) || !channel->inUse)
            continue;
        cnote = seq_channel_note(channel);
        if (!NNS_SndWaveOutIsPlaying(cnote->wave)) continue;
        if (channel->priority > priority) continue;
        level = dsVoices ? (float)seq_channel_level(cnote->channelVolume)
                         : cnote->enveloped ? cnote->envLevel : 1.0f;
        if (victim < 0 || channel->priority < s_channels[victim].priority ||
            (channel->priority == s_channels[victim].priority && level < victimLevel) ||
            (!dsVoices && channel->priority == s_channels[victim].priority && level == victimLevel &&
             channel->order < s_channels[victim].order)) {
            victim = ch;
            victimLevel = level;
        }
    }

    if (victim < 0 && effectSpare) {
        wave = seq_claim_idle_ds(slot, trackIdx, noteIdx, priority, effectSpare);
        if (wave) return wave;
        /* A tail can give way here. Notes still in their gate stay
         * with their original player, even when they're quieter. */
        for (int i = 0; i < SEQ_DS_CHANNELS; ++i) {
            int ch = s_dsChannelOrder[i];
            if (!(effectSpare & (1u << ch)) || !s_channels[ch].inUse ||
                s_channels[ch].priority > priority) continue;
            const SeqNote *note = seq_channel_note(&s_channels[ch]);
            if (!note->releasing) continue;
            int level = seq_channel_level(note->channelVolume);
            if (victim < 0 || level < victimLevel) {
                victim = ch;
                victimLevel = (float)level;
            }
        }
    }

    if (victim < 0 && effectPcmSpare) {
        wave = seq_claim_idle_ds(slot, trackIdx, noteIdx, priority, effectPcmSpare);
        if (wave) return wave;
    }

    if (victim < 0 && !dsVoices) {
        /* 5. Final resort: truncate the FAINTEST voice that is already
         * in its ADSR release phase. A releasing voice is past its
         * gate — all that remains is a decaying tail — so trading the
         * quietest tail for a note that would otherwise drop outright
         * loses the least music. Gated (still-sounding) notes are
         * never touched here, and the priority rule above is
         * unchanged: this fires only when it found no victim, i.e.
         * when every alternative is a dropped note. envLevel is the
         * envelope gain the owning note itself maintains, so the
         * choice needs no cross-slot tick comparison. */
        float bestLevel = 0.0f;
        for (int ch = 0; ch < SEQ_VOICE_SLOTS; ++ch) {
            SeqChannel *channel = &s_channels[ch];
            SeqNote *note;
            if (!channel->inUse) continue;
            note = seq_channel_note(channel);
            if (!note->releasing || !note->wave) continue;
            if (!NNS_SndWaveOutIsPlaying(note->wave)) continue;
            if (victim < 0 || note->envLevel < bestLevel ||
                (note->envLevel == bestLevel && channel->priority < s_channels[victim].priority) ||
                (note->envLevel == bestLevel && channel->priority == s_channels[victim].priority &&
                 channel->order < s_channels[victim].order)) {
                victim = ch;
                bestLevel = note->envLevel;
            }
        }
    }

    if (victim < 0) return NULL;
    /* Sequence ticks are local to each song. Compare global note onset order. */
    seq_free_channel(victim);
    return seq_claim_channel(slot, trackIdx, noteIdx, priority, victim);
}

/* The driver's conversion for EVERY 0..127 volume byte in the
 * sequencer — velocity, track volume, expression, the sequence
 * (0xC2 / SetVolume) volume, the player volume and the fade level
 * alike: Cnv_Sust, the square-law table above (FSS Snd_UpdChannel /
 * Chn_UpdateVol / NoteOn; audio-round3.md Target 3). Round 2
 * cleared this sum against the SDK's SND_CalcChannelVolume, but
 * that function's SNDi_DecibelTable is the DIRECT-channel law;
 * the sequencer never uses it (FSS's copy of that table, Cnv_Scale,
 * is defined and never called). The shipped conversion left every
 * component up to +36.0 dB too hot (byte 2; +22.1 dB at byte 10,
 * +5.9 dB at 64; 101 of 127 bytes >= 2 dB), compressing all
 * dynamics: 47% of the SDAT's 253,792 walked notes were >= 2 dB
 * hot on the velocity component alone. The final stage is NOT in
 * question: FSS's getvoltbl is byte-identical to the SDK
 * VolumeTable the port's SND_CalcChannelVolume applies, divisors
 * included, so only this conversion table was wrong. Byte 0
 * converts to the -32768 sentinel, so the sum clamps to true
 * silence exactly as the driver's does. */
static int seq_volume_attenuation(unsigned volume) {
    return s_seqSustainSquareDb[volume > 127 ? 127 : volume];
}

/* The sequence volume stack in tenths of a dB (the SDK's decibel unit). */
static int seq_volume_db(SeqSlot *slot, SeqTrack *track, int velocity) {
    return seq_volume_attenuation(velocity) + seq_volume_attenuation(track->volume) +
           seq_volume_attenuation(track->expression) + seq_volume_attenuation(slot->volume) +
           seq_volume_attenuation(s_playerVolume[slot->playerNo]) + seq_volume_attenuation(slot->fadeVol);
}

static int seq_final_volume(SeqSlot *slot, SeqTrack *track, int velocity) {
    return SND_CalcChannelVolume(seq_volume_db(slot, track, velocity));
}

/* The one place a sounding note's channel volume is written: the
 * sequence volume stack (velocity/track/expression/seq/player/
 * fade) with the note's ADSR envelope gain multiplied in for
 * sampled notes. Every volume change (track controls, fades, tie
 * continuation, the envelope step itself) goes through here so an
 * unrelated update never stomps the envelope. The packed channel
 * volume keeps its shift bits; only the 0..127 part scales, which
 * is the part wave_set_mix treats linearly. */
static bool seq_note_live_envelope(const SeqNote *note) {
    return note->enveloped || note->env.phase == SEQ_ENV_RELEASE;
}

static void seq_apply_note_volume(SeqSlot *slot, SeqTrack *track, SeqNote *note) {
    int volume;
    if (!note->wave) return;
    if (seq_note_live_envelope(note)) {
        /* The driver adds the envelope level (its 1/1280 dB units
         * >> 7) and the type-1 (volume) LFO term (tenths of a dB)
         * to the channel's decibel sum, and only then converts the
         * sum to a 7-bit volume and a data shift. Scaling the
         * already-converted 7-bit volume instead (the old code)
         * left quiet notes and release tails in coarse steps that
         * reached 0 early: a -40 dB tail of a full-volume note was
         * 127 * 0.01 = 1 step, where the driver's data shift
         * (1/16) keeps it at 20 steps. */
        int db = seq_volume_db(slot, track, note->velocity);
        if (note->env.amp <= -SEQ_ENV_AMP_RANGE) db = -32768;
        else db += (note->env.amp >> 7) + note->modVolDb;
        volume = SND_CalcChannelVolume(db);
    } else {
        volume = SND_CalcChannelVolume(seq_volume_db(slot, track, note->velocity) + note->modVolDb);
    }
    note->appliedVolDb = note->modVolDb;
    note->appliedEnvAmp = note->env.amp;
    note->channelVolume = volume;
    NNS_SndWaveOutSetVolume(note->wave, volume);
}

static int seq_note_pan(const SeqTrack *track, unsigned instrumentPan) {
    return track->pan + (int)instrumentPan - 64 + track->panOffset;
}

static void seq_update_track_pan(SeqTrack *track) {
    for (unsigned i = 0; i < SEQ_TRACK_NOTES; ++i) {
        SeqNote *note = &track->notes[i];
        if (note->active && note->wave && !note->releasing)
            WaveOut_SetPan(note->wave, seq_note_pan(track, note->instrumentPan) + note->modPan);
    }
}

static void seq_update_volume(SeqSlot *slot, unsigned trackMask) {
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) {
        if (!(trackMask & (1u << t))) continue;
        SeqTrack *track = &slot->tracks[t];
        for (unsigned n = 0; n < SEQ_TRACK_NOTES; ++n) {
            SeqNote *note = &track->notes[n];
            if (note->active && note->wave) seq_apply_note_volume(slot, track, note);
        }
    }
}

static void seq_note_off(SeqSlot *slot, int trackIdx, int noteIdx) {
    SeqTrack *track = &slot->tracks[trackIdx];
    SeqNote *note = &track->notes[noteIdx];
    if (!note->active) return;
    if (note->dsCh >= 0 && note->dsCh < SEQ_VOICE_SLOTS && s_channels[note->dsCh].inUse &&
        s_channels[note->dsCh].slot == (int)(slot - s_slots) &&
        s_channels[note->dsCh].noteIdx == noteIdx && s_channels[note->dsCh].track == trackIdx) {
        s_channels[note->dsCh].inUse = FALSE;
    }
    if (note->wave) {
        NNS_SndWaveOutFreeChannel(note->wave);
        note->wave = NULL;
    }
    note->active = FALSE;
    note->dsCh = -1;
}

static void seq_lower_note_priority(SeqSlot *slot, int track, int index) {
    const SeqNote *note = &slot->tracks[track].notes[index];
    if (note->dsCh < 0 || note->dsCh >= SEQ_VOICE_SLOTS) return;
    SeqChannel *channel = &s_channels[note->dsCh];
    if (channel->inUse && channel->slot == (int)(slot - s_slots) &&
        channel->track == track && channel->noteIdx == index)
        channel->priority = 1;
}

static void seq_release_note(SeqSlot *slot, int trackIdx, int index, int release, bool detach) {
    SeqNote *note = &slot->tracks[trackIdx].notes[index];
    if (!note->active || note->detached) return;
    if (!note->wave) {
        seq_note_off(slot, trackIdx, index);
        return;
    }
    /* An interrupted baked note fades its current samples with a
     * release-only envelope. The pitch of the baked voice is unchanged. */
    if (!seq_note_live_envelope(note)) note->env.amp = 0;
    unsigned rate = release < 0 ? note->release : (unsigned)release;
    note->env.relRate = seq_env_fall_rate(rate & 127);
    note->env.phase = SEQ_ENV_RELEASE;
    note->held = false;
    note->naturalEnd = false;
    note->releasing = true;
    note->detached = detach;
    seq_lower_note_priority(slot, trackIdx, index);
}

static void seq_release_track_notes(SeqSlot *slot, int trackIdx, int release, bool detach) {
    for (int i = 0; i < SEQ_TRACK_NOTES; ++i) seq_release_note(slot, trackIdx, i, release, detach);
}

/* Synthesize a PSG square wave or noise burst for one note into a
 * static PCM16 scratch buffer (the wave player copies it on Start,
 * so reuse across note-ons is safe). The DS has no PSG hardware on
 * the 3DS; the square wave's duty comes from the instrument's
 * wave[0] ((duty+1)/8, 3 -> 50%), the frequency from the MIDI note,
 * and the ADSR from the instrument param. Returns the sample count;
 * the release tail is included, so the caller stretches the note's
 * end tick by the release time. */
#define SEQ_SYNTH_RATE 32000
#define SEQ_SYNTH_MAX_SAMPLES 262144 /* 512 KiB PCM16 */
static s16 s_synthBuf[SEQ_SYNTH_MAX_SAMPLES];

static int seq_track_pitch(const SeqTrack *track) {
    /* The driver's bend term is (bend x bendRange) >> 1 (FSS
     * Chn_UpdateTune), so the bendRange byte means what it says:
     * full deflection at the default range 2 is +/-2 semitones.
     * Without the shift every bend played at twice the authored
     * deflection — 19,128 bend events SDAT-wide; VS_TRAINER's
     * largest overshot by +1200 cents (audio-round3.md). */
    return track->pitch + (((int)track->bend * (int)track->bendRange) >> 1);
}

static int seq_sample_speed(int pitch) {
    /* Keep the requested pitch until WaveOut knows the sample's rate.
     * A fixed octave cap flattened the opening movie's high melody. */
    float speed = 32768.0f * powf(2.0f, (float)pitch / (12 * 64));
    if (speed < 1.0f) return 1;
    if (speed >= (float)INT32_MAX) return INT32_MAX;
    return (int)speed;
}

static int seq_note_speed(const SeqNote *note, int pitch) {
    int speed = seq_sample_speed(pitch);
    if (!note->sampleTimer) return speed;

    /* Nitro truncates the tuned SWAV period before applying timer limits.
     * Convert that period back to the Q15 speed expected by WaveOut. */
    u32 numerator = (u32)note->sampleTimer << 15;
    u32 period = numerator / (u32)speed;
    if (period < 16) period = 16;
    else if (period > 65535) period = 65535;
    return (int)((numerator + period / 2) / period);
}

/* ---- Modulation (LFO) and portamento ----
 * Round 2 (audio-round2.md) proved these were parsed and never
 * applied: 0xCA-0xCD sat stored on the track, 0xC9/0xCE/0xCF were
 * no-op breaks, 0xE0 was read and discarded. The model and every
 * constant below come from fincs' FeOS Sound System (FSS), the
 * public reverse engineering of the Nitro sound driver obtained
 * from a disassembly of it, as carried by CyberBotX's in_xsf
 * SSEQPlayer (Snd_UpdChannel / Track / Snd_Timer; see
 * n3ds/THIRD_PARTY.md):
 *  - The LFO is per channel in the driver: parameters are copied
 *    from the track at note-on, the phase (15-bit, 0..0x7FFF) and
 *    the delay counter reset there, and a mid-note parameter
 *    change re-copies the values without touching the phase.
 *  - Per driver tick (~5.21 ms, the same tick the envelope steps
 *    on): if the delay counter has not reached modDelay, it
 *    increments and no modulation is produced (the phase does NOT
 *    advance during the delay). Otherwise the term is
 *    Cnv_Sine(phase >> 8) * modRange * modDepth, scaled by type:
 *    pitch (0) (x * 60) >> 14 in 1/64 semitones, volume (1) and
 *    pan (2) >> 8 (tenths of a dB / pan units). The phase then
 *    advances by modSpeed << 6, wrapping at 0x8000 — an LFO rate
 *    of modSpeed * 0.375 Hz (the default speed 16 is ~6 Hz).
 *  - Portamento: at note-on, if the track's portamento bit is
 *    set, the channel's sweep starts at the track's 0xE3 sweep
 *    pitch + (previous key - new key) * 64 (1/64 semitones) and
 *    decays linearly to zero over sweepLen: the note's length in
 *    sequence ticks when portaTime is 0 (counted per sequence
 *    tick), else (|sweep| * portaTime^2) >> 11 driver ticks.
 *    The previous key is the last note's key on the track (60 at
 *    track start); 0xC9 overrides it and sets the bit.
 * Everything advances only from the audio thread's tick
 * accounting (seq_envelope_step / seq_advance), never from a
 * frame path — the standing audio-clock rule. Synth (PSG/noise)
 * notes share the state transitions (portaKey advances at every
 * note-on, as in the driver) but, like pitch bend, the terms do
 * not reach sounding synth voices: their pitch is fixed at
 * note-on by design (see the header comment). */

/* Cnv_Sine from FSS (common.h): quarter-wave table, peak 127,
 * quadrant-folded for arguments 0..127. */
static const s8 s_seqSineLut[33] = {
    0, 6, 12, 19, 25, 31, 37, 43, 49, 54, 60, 65, 71, 76, 81, 85, 90,
    94, 98, 102, 106, 109, 112, 115, 117, 120, 122, 123, 125, 126, 126, 127, 127,
};

static int seq_cnv_sine(int arg) {
    if (arg < 33) return s_seqSineLut[arg];
    if (arg < 66) return s_seqSineLut[66 - arg];
    if (arg < 99) return -s_seqSineLut[arg - 66];
    return -s_seqSineLut[132 - arg];
}

static int seq_sweep_offset(const SeqNote *note) {
    if (note->sweepPitch == 0 || note->sweepLen == 0 || note->sweepCnt > note->sweepLen) return 0;
    return (int)((s64)note->sweepPitch * (s64)(note->sweepLen - note->sweepCnt) /
                 (s64)note->sweepLen);
}

/* Note-on setup for the LFO and the glide (the driver's NoteOn +
 * UpdatePorta): latch the track's modulation parameters, reset
 * phase and delay, compute the sweep from the previous key, then
 * remember this note's key for the next one. */
static void seq_note_start_mod(SeqTrack *track, SeqNote *voice, u32 durationTicks) {
    voice->modCounter = 0;
    voice->modDelayCnt = 0;
    voice->modDepth = track->modDepth;
    voice->modSpeed = track->modSpeed;
    voice->modType = track->modType;
    voice->modRange = track->modRange;
    voice->modDelay = track->modDelay;
    voice->modGen = track->modGen;
    voice->modPitch = 0;
    voice->modPan = 0;
    voice->modVolDb = 0;
    voice->appliedVolDb = 0;
    voice->appliedModPan = 0;
    voice->sweepPitch = track->sweepPitch;
    voice->sweepCnt = 0;
    voice->manualSweep = FALSE;
    voice->sweepLen = 0;
    voice->sweepOffset = 0;
    if (track->portamento) {
        voice->sweepPitch += (track->portaKey - voice->key) * 64;
        if (track->portaTime == 0) {
            voice->sweepLen = durationTicks;
            voice->manualSweep = TRUE;
        } else {
            u32 mag = voice->sweepPitch < 0 ? (u32)-voice->sweepPitch : (u32)voice->sweepPitch;
            voice->sweepLen = (u32)(((u64)mag * (u32)track->portaTime * (u32)track->portaTime) >> 11);
        }
        voice->sweepOffset = seq_sweep_offset(voice);
    }
    track->portaKey = voice->key;
}

/* One driver tick of the LFO and the (non-manual) sweep for one
 * note. Computes the current terms into the note; the caller
 * applies them. Manual sweeps count in seq_advance instead. */
static void seq_mod_step(SeqTrack *track, SeqNote *note) {
    bool modulating;
    if (!note->releasing && note->modGen != track->modGen) {
        /* Mid-note parameter change: re-copy the values only —
         * the phase and delay counter keep running (FSS UpdateMod). */
        note->modDepth = track->modDepth;
        note->modSpeed = track->modSpeed;
        note->modType = track->modType;
        note->modRange = track->modRange;
        note->modDelay = track->modDelay;
        note->modGen = track->modGen;
    }
    modulating = note->modDepth != 0;
    if (modulating && note->modDelayCnt < note->modDelay) {
        ++note->modDelayCnt;
        modulating = false;
    }
    note->modPitch = 0;
    note->modPan = 0;
    note->modVolDb = 0;
    if (modulating) {
        int param = seq_cnv_sine(note->modCounter >> 8) * (int)note->modRange * (int)note->modDepth;
        u32 counter;
        switch (note->modType) {
        /* The driver's per-type scalings (FSS Snd_UpdChannel):
         * pitch (0) takes (param * 60) >> 14 in 1/64 semitones;
         * volume (1) and pan (2) take param >> 8 (tenths of a dB /
         * pan units). Round 2 had pitch and volume swapped
         * (audio-round3.md Target 3b): pitch mod ran 6.8% hot,
         * volume mod 6.3% shallow; pan was already right. */
        case 0: note->modPitch = (param * 60) >> 14; break;
        case 1:
            note->modVolDb = param >> 8;
            break;
        case 2: note->modPan = param >> 8; break;
        default: break;
        }
        counter = (u32)note->modCounter + ((u32)note->modSpeed << 6);
        while (counter >= 0x8000) counter -= 0x8000;
        note->modCounter = (u16)counter;
    }
    note->sweepOffset = seq_sweep_offset(note);
    if (!note->manualSweep && note->sweepPitch != 0 && note->sweepLen != 0 &&
        note->sweepCnt <= note->sweepLen)
        ++note->sweepCnt;
}

static void seq_update_track_pitch(SeqTrack *track) {
    int pitch = seq_track_pitch(track);
    for (unsigned i = 0; i < SEQ_TRACK_NOTES; ++i) {
        SeqNote *note = &track->notes[i];
        if (note->active && note->wave && note->enveloped && !note->releasing) {
            int total = note->samplePitch + pitch + note->modPitch + note->sweepOffset;
            note->dynPitch = total;
            NNS_SndWaveOutSetSpeed(note->wave, seq_note_speed(note, total));
        }
    }
}

static void seq_synth_apply_overrides(SeqWave *wave, const SeqTrack *track) {
    if (track->attack != 0xff) wave->attack = track->attack;
    if (track->decay != 0xff) wave->decay = track->decay;
    if (track->sustain != 0xff) wave->sustain = track->sustain;
    if (track->release != 0xff) wave->release = track->release;
}

/* The driver's sweep offset at a point in a synth note's life, in
 * 1/64 semitones (FSS Channel.cpp: totalAdj += sweepPitch *
 * (len - cnt) / len). Manual sweeps (portaTime 0) count SEQUENCE
 * ticks; automatic ones count driver ticks. The offset is the full
 * sweep at the note's first tick and reaches 0 at cnt == len. */
static int seq_synth_sweep_offset(int total, u32 len, BOOL manual, int drvTick,
                                  float t, float seqTickSeconds) {
    u32 cnt;
    if (total == 0 || len == 0) return 0;
    if (manual) {
        cnt = seqTickSeconds > 0.0f ? (u32)(t / seqTickSeconds) : len;
    } else {
        cnt = drvTick > 0 ? (u32)drvTick : 0;
    }
    if (cnt > len) cnt = len;
    return (int)((s64)total * (s64)(len - cnt) / (s64)len);
}

static const s8 s_dutyTbl[8][8] = { /* FSS wavedutytbl, as +/-1 */
    {-1, -1, -1, -1, -1, -1, -1, 1}, {-1, -1, -1, -1, -1, -1, 1, 1},
    {-1, -1, -1, -1, -1, 1, 1, 1},    {-1, -1, -1, -1, 1, 1, 1, 1},
    {-1, -1, -1, 1, 1, 1, 1, 1},    {-1, -1, 1, 1, 1, 1, 1, 1},
    {-1, 1, 1, 1, 1, 1, 1, 1},    {-1, -1, -1, -1, -1, -1, -1, -1},
};

/* Render one period of the oscillator. A long note loops this buffer
 * while its envelope and pitch are advanced by the sequence clock. */
static int seq_synth_loop(const SeqWave *wave, int key, int *rate, int *loopStart) {
    float frequency = 440.0f * ((float)seq_timer_clock() / 16777216.0f) *
                      powf(2.0f, (float)(key - 69) / 12.0f);
    const int stepsPerCycle = 8;
    *loopStart = 0;
    if (wave->kind == 1) {
        const int samplesPerStep = 8;
        int duty = wave->duty & 7;
        *rate = (int)(frequency * stepsPerCycle * samplesPerStep + 0.5f);
        for (int i = 0; i < stepsPerCycle * samplesPerStep; ++i)
            s_synthBuf[i] = (s16)(s_dutyTbl[duty][i / samplesPerStep] * 32767);
        return stepsPerCycle * samplesPerStep;
    }

    /* The 15-bit noise generator returns to its seed after 32767
     * steps. Keep the initial zero outside the repeating period. */
    *rate = (int)(frequency * stepsPerCycle + 0.5f);
    *loopStart = 1;
    s_synthBuf[0] = 0;
    u32 lfsr = 0x7fffu;
    int sample = *loopStart;
    do {
        s_synthBuf[sample++] = (lfsr & 1u) ? -32767 : 32767;
        lfsr = (lfsr >> 1) ^ ((lfsr & 1u) ? 0x6000u : 0);
    } while (lfsr != 0x7fffu);
    return sample;
}

static u32 seq_synth_note(const SeqWave *wave, int note, int pitch, float noteSeconds,
                          int sweepTotal, u32 sweepLen, BOOL sweepManual,
                          float seqTickSeconds, float *releaseSeconds) {
    if (noteSeconds <= 0.0f || noteSeconds >= (float)SEQ_SYNTH_MAX_SAMPLES / SEQ_SYNTH_RATE)
        return 0;
    /* SOUND_FREQ(440*8) is a timer of 2^24 / 3520 ticks, but the DS
     * timer counts at 16756991 Hz, so key 69 really sounds 2.09 cents
     * under 440 Hz. With the DS clock on, the synth follows it like
     * the sampled notes do; off, it keeps the exact 440 Hz. */
    const float clockScale = (float)seq_timer_clock() / 16777216.0f;
    float freq = 440.0f * clockScale * powf(2.0f, (float)((note - 69) * 64 + pitch) / (12 * 64));
    /* The baked envelope is the driver envelope (SeqEnv), stepped
     * at the driver's tick: the gate spans a whole number of
     * ticks, then the release falls from the level the gate
     * reached. The release length is simulated, not tabled,
     * because it starts from that level, not from full. */
    SeqEnv env;
    u32 gateTicks = (u32)(noteSeconds / SEQ_ENV_TICK_SECONDS + 0.5f);
    u32 relTicks = 0;
    u32 samples;
    u32 i;
    int curTick = 0;
    /* Driver step clock for both PSG voices (FSS Track::NoteOn +
     * Channel.cpp): a PSG/noise channel's timer starts at
     * -SOUND_FREQ(440*8) at key 69 and Timer_Adjust scales it by
     * the note's full pitch, so the waveform advances ONE step at
     * 8*freq and holds its value between steps. Square reads
     * wavedutytbl[duty][step & 7]; noise steps the 15-bit LFSR
     * (seeded 0x7FFF at note-on) and holds psgLast, -0x7FFF when
     * the outgoing bit is 1, +0x7FFF when it is 0. The old
     * renderer stepped the LFSR once per 32000 Hz output sample
     * and ignored pitch: every noise note played at ~key 107's
     * step rate — across the SDAT's 683 SE noise notes (keys
     * 33-120, median 74) a median 6.81x too fast, range
     * 0.48x-72.7x (round-4 census) — and the square's edges were
     * never stepped at all. */
    float stepRate = 8.0f * freq;
    int stepTick = -1; /* driver tick stepRate was last computed for */
    float stepAcc = 0.0f;
    u32 dutyStep = 0;
    u32 lfsr = 0x7FFFu;
    int dutyIdx = wave->duty < 0 ? 0 : wave->duty > 7 ? 7 : wave->duty;
    int hold = wave->kind == 1 ? -1 : 0; /* wavedutytbl[*][0]; psgLast starts 0 */
    seq_env_init(&env, wave->attack, wave->decay, wave->sustain, wave->release);
    {
        SeqEnv probe = env;
        u32 k;
        for (k = 0; k < gateTicks; ++k) seq_env_step(&probe);
        if (probe.amp > -SEQ_ENV_AMP_RANGE && probe.relRate > 0.0f) {
            relTicks = (u32)((probe.amp + SEQ_ENV_AMP_RANGE + probe.relRate - 1) / probe.relRate);
        }
    }
    *releaseSeconds = (float)relTicks * SEQ_ENV_TICK_SECONDS;
    samples = (u32)((noteSeconds + *releaseSeconds) * (float)SEQ_SYNTH_RATE);
    if (samples > SEQ_SYNTH_MAX_SAMPLES) return 0;
    if (samples == 0) return 0;
    /* The envelope only moves once per driver tick, so its gain (a
     * powf) is computed per tick, not per sample: a long note was
     * ~10 ms of powf on the audio thread, the CPU mixer's slowest
     * block in the first hardware log. Same values as before. */
    float envGain = seq_env_gain(env.amp);
    for (i = 0; i < samples; ++i) {
        float t = (float)i / (float)SEQ_SYNTH_RATE;
        int tickIdx = (int)(t / SEQ_ENV_TICK_SECONDS);
        float v;
        if (curTick < tickIdx) {
            while (curTick < tickIdx) {
                ++curTick;
                if (curTick >= (int)gateTicks) env.phase = SEQ_ENV_RELEASE;
                seq_env_step(&env);
            }
            envGain = seq_env_gain(env.amp);
        }
        if (tickIdx != stepTick) {
            /* Round 5: the 0xE3 sweep glide is part of the note, so
             * it is rendered into the bake — the step rate follows
             * the driver's linear sweep curve, recomputed per
             * driver tick. Without a sweep this is the old constant
             * rate, bit-identical. */
            stepTick = tickIdx;
            stepRate = 8.0f * 440.0f * clockScale *
                       powf(2.0f, (float)((note - 69) * 64 + pitch +
                                          seq_synth_sweep_offset(sweepTotal, sweepLen,
                                                                 sweepManual, tickIdx, t,
                                                                 seqTickSeconds)) /
                                      (12 * 64));
        }
        stepAcc += stepRate / (float)SEQ_SYNTH_RATE;
        while (stepAcc >= 1.0f) {
            stepAcc -= 1.0f;
            if (wave->kind == 1) {
                ++dutyStep;
            } else if (lfsr & 1u) {
                lfsr = (lfsr >> 1) ^ 0x6000u;
                hold = -1;
            } else {
                lfsr >>= 1;
                hold = 1;
            }
        }
        v = wave->kind == 1 ? (float)s_dutyTbl[dutyIdx][dutyStep & 7] : (float)hold;
        s_synthBuf[i] = (s16)(v * envGain * 32767.0f);
    }
    return samples;
}

static int seq_note_key(const SeqTrack *track, int note) {
    int key = note + track->transpose;
    return key < 0 ? 0 : key > 127 ? 127 : key;
}

static bool seq_continue_tied_note(SeqSlot *slot, int trackIdx, int note, int velocity,
                                   u32 duration) {
    SeqTrack *track = &slot->tracks[trackIdx];
    for (int i = 0; i < SEQ_TRACK_NOTES; ++i) {
        SeqNote *voice = &track->notes[i];
        if (!voice->active || !voice->held) continue;
        if (voice->wave && !NNS_SndWaveOutIsPlaying(voice->wave)) {
            seq_note_off(slot, trackIdx, i);
            continue;
        }
        int key = seq_note_key(track, note);
        voice->samplePitch += (key - voice->key) * 64;
        voice->key = key;
        voice->note = (u8)note;
        voice->velocity = (u8)velocity;
        /* A tie continuation is a note-on in the driver (NoteOnTie):
         * the LFO restarts and, with portamento on, the voice glides
         * from the previous key instead of jumping. */
        seq_note_start_mod(track, voice, duration);
        if (voice->wave) {
            int total = voice->samplePitch + seq_track_pitch(track) + voice->modPitch +
                        voice->sweepOffset;
            s_channels[voice->dsCh].priority = slot->channelPrio + track->priority;
            voice->dynPitch = total;
            NNS_SndWaveOutSetSpeed(voice->wave, seq_note_speed(voice, total));
            seq_apply_note_volume(slot, track, voice);
        }
        ++slot->noteCount;
        return true;
    }
    return false;
}

static void seq_set_tie(SeqSlot *slot, int trackIdx, bool enabled) {
    /* Nitro releases current notes at either TIE command. The next note
     * starts the new held voice when the command enables ties. */
    seq_release_track_notes(slot, trackIdx, -1, true);
    slot->tracks[trackIdx].tie = enabled;
}

/* Read-only preview of the sweep seq_note_start_mod will latch for
 * a note started now, so the synth bake can render the glide. The
 * math is seq_note_start_mod's own (FSS UpdatePorta): the glide
 * starts at the track's 0xE3 sweep pitch plus the portamento-key
 * term and runs for the note's length in sequence ticks when
 * portaTime is 0 (manual), or (|sweep| * portaTime^2) >> 11 driver
 * ticks otherwise. No glide at all when the portamento bit is off. */
static void seq_synth_sweep_preview(const SeqTrack *track, int key, u32 duration,
                                    int *outTotal, u32 *outLen, BOOL *outManual) {
    int total = track->sweepPitch;
    *outLen = 0;
    *outManual = FALSE;
    if (track->portamento) {
        total += (track->portaKey - key) * 64;
        if (track->portaTime == 0) {
            *outLen = duration;
            *outManual = TRUE;
        } else {
            u32 mag = total < 0 ? (u32)-total : (u32)total;
            *outLen = (u32)(((u64)mag * (u32)track->portaTime * (u32)track->portaTime) >> 11);
        }
    }
    *outTotal = total;
}

static void seq_note_on(SeqSlot *slot, int trackIdx, int note, int velocity, u32 duration) {
    SeqTrack *track = &slot->tracks[trackIdx];
    SeqWave wave;
    int i, freeIdx = -1, oldestIdx = -1;
    u32 oldestEnd = 0xffffffffu;
    int finalVol, pan;
    NNSSndWaveOutHandle waveOut;
    /* Resolved playback parameters (sampled or synthesized). */
    NNSSndWaveFormat format;
    const void *data;
    BOOL loop;
    int loopStart, samples, rate;
    int speed = 0x8000;
    int samplePitch = 0;
    int synthBasePitch = 0;
    u32 endTick;
    float releaseSeconds = 0.0f;
    bool liveEnvelope = true;

    if (track->muted) return;
    /* A zero-volume note can become audible in mid-note when the game
     * fades in an area or proximity music layer. */
    if (track->tie && seq_continue_tied_note(slot, trackIdx, note, velocity, duration)) return;
    int key = seq_note_key(track, note);
    const char *reason;
    if (!seq_resolve_wave(slot, track->program, key, &wave, &reason)) {
        if (!reason) {
            ++slot->unmappedNotes;
            return;
        }
        if (!slot->missingWave)
            Log_Line("AUDIO", "seq=%d missing wave: %s, bank=%d program=%d key=%d track=%d",
                     slot->seqNo, reason, slot->bankNo, track->program, key, trackIdx);
        slot->missingWave++;
        slot->droppedNotes++;
        return;
    }
    /* No same-pitch retrigger cut: the driver allocates a fresh
     * channel for the new note and leaves the earlier note —
     * gated or releasing — completely untouched, so repeated
     * same-pitch hits and overlapping tails ring out subject only
     * to channel stealing. The port used to hard-cut the earlier
     * note instantly, truncating thousands of authored overlaps
     * per song pass (audio-round3.md Target 2b). */
    {
        int releasingIdx = -1;
        for (i = 0; i < SEQ_TRACK_NOTES; ++i) {
            if (!track->notes[i].active) {
                freeIdx = i;
                break;
            }
            if (track->notes[i].releasing && releasingIdx < 0) releasingIdx = i;
            if (track->notes[i].endTick < oldestEnd) {
                oldestEnd = track->notes[i].endTick;
                oldestIdx = i;
            }
        }
        if (freeIdx < 0) {
            /* Reuse prefers a releasing note — the track-local form
             * of the driver's priority-1 rule — over the
             * earliest-ending gated one. */
            int reuseIdx = releasingIdx >= 0 ? releasingIdx : oldestIdx;
            if (reuseIdx < 0) return;
            seq_note_off(slot, trackIdx, reuseIdx);
            freeIdx = reuseIdx;
        }
    }
    /* Track ADSR opcodes (0xD0-0xD3) override the instrument's
     * envelope, for sampled and synthesized notes alike. */
    seq_synth_apply_overrides(&wave, track);
    finalVol = seq_final_volume(slot, track, velocity);
    pan = seq_note_pan(track, wave.pan);
    endTick = slot->tick + duration;
    if (wave.kind == 0) {
        samplePitch = (key - (int)wave.defNote) * 64;
        format = (NNSSndWaveFormat)wave.format;
        data = wave.data;
        loop = wave.loop;
        loopStart = (int)wave.loopStart;
        samples = (int)wave.samples;
        rate = wave.rate;
    } else {
        /* PSG and noise bake the envelope into the generated buffer.
         * Round 5: the note-on sweep glide is baked too (it is fully
         * determined at note-on), and the bake's pitch term is kept
         * on the voice so the tick step can follow later bend/LFO
         * changes as a rate delta. */
        int pitch = track->transpose * 64 + seq_track_pitch(track);
        float noteSeconds = slot->tempo > 0 ? (float)duration / ((float)slot->tempo * 0.8f) : 0.0f;
        int sweepTotal;
        u32 sweepLen;
        BOOL sweepManual;
        float seqTickSeconds = slot->tempo > 0 ? 1.0f / ((float)slot->tempo * 0.8f) : 0.0f;
        seq_synth_sweep_preview(track, key, duration,
                                &sweepTotal, &sweepLen, &sweepManual);
        releaseSeconds = 0.0f;
        u32 synthSamples = track->tie ? 0 : seq_synth_note(&wave, key, seq_track_pitch(track), noteSeconds, sweepTotal,
                                          sweepLen, sweepManual, seqTickSeconds,
                                          &releaseSeconds);
        synthBasePitch = pitch;
        format = NNS_SND_WAVE_FORMAT_PCM16;
        data = s_synthBuf;
        if (synthSamples) {
            liveEnvelope = false;
            loop = FALSE;
            loopStart = 0;
            samples = (int)synthSamples;
            rate = SEQ_SYNTH_RATE;
        } else {
            loop = TRUE;
            samples = seq_synth_loop(&wave, key, &rate, &loopStart);
        }
    }
    ++slot->noteCount;
    if (wave.kind == 2) ++slot->noiseNotes;
    else if (wave.kind == 1) ++slot->psgNotes;
    SeqNote *voice = &track->notes[freeIdx];
    *voice = (SeqNote){
        .dsCh = -1, .note = (u8)note, .velocity = (u8)velocity, .instrumentPan = wave.pan,
        .endTick = endTick, .samplePitch = samplePitch, .synthBasePitch = synthBasePitch,
        .key = key,
        .sampleTimer = wave.kind == 0 ? wave.timer : 0,
        .naturalEnd = duration == 0,
        .held = track->tie && liveEnvelope,
        .attack = wave.attack, .decay = wave.decay, .sustain = wave.sustain,
        .release = wave.release,
        .releaseSeconds = releaseSeconds,
        .releaseEndTick = endTick + (u32)(releaseSeconds * (float)slot->tempo * 0.8f),
        .enveloped = liveEnvelope,
    };
    if (voice->enveloped) {
        seq_env_init(&voice->env, wave.attack, wave.decay, wave.sustain, wave.release);
        voice->envLevel = seq_env_gain(voice->env.amp);
    }
    /* LFO/portamento note-on setup (all note kinds, as in the
     * driver — the track's portaKey advances even for synth notes;
     * voices with live envelopes apply the sweep to playback speed). The channel starts at
     * the sweep's initial offset, not the bare key. If the channel
     * allocation below fails, portaKey is restored: in the driver
     * a note that never gets a channel never becomes the glide
     * origin. */
    int prevPortaKey = track->portaKey;
    seq_note_start_mod(track, voice, duration);
    if (voice->enveloped) {
        int total = samplePitch + seq_track_pitch(track) + voice->sweepOffset;
        speed = seq_note_speed(voice, total);
        voice->dynPitch = total;
    }
    if (!Audio_IsNdspReady()) {
        /* Track timing still advances in the absence of a DSP. */
        if (!s_ndspDownLogged) {
            s_ndspDownLogged = TRUE;
            Log_Line("AUDIO", "SeqPlayer: NDSP down, seq %d silent (timing kept)", slot->seqNo);
        }
        voice->active = TRUE;
        return;
    }
    waveOut = seq_alloc_channel(slot, trackIdx, freeIdx, slot->channelPrio + track->priority, wave.kind);
    if (!waveOut) {
        track->portaKey = prevPortaKey;
        slot->channelUnavailable++;
        slot->droppedNotes++;
        return;
    }
    if (!NNS_SndWaveOutStart(waveOut, format, data, loop, loopStart, samples, rate, finalVol,
                             speed, pan)) {
        NNS_SndWaveOutFreeChannel(waveOut);
        s_channels[voice->dsCh].inUse = FALSE;
        voice->dsCh = -1;
        track->portaKey = prevPortaKey;
        slot->queueFailed++;
        slot->droppedNotes++;
        return;
    }
    voice->active = TRUE;
    voice->wave = waveOut;
    voice->channelVolume = finalVol;
    /* Start from the envelope's first gain rather than the full
     * channel volume Start just set, so a slow attack does not blip
     * at full volume until the first envelope step. */
    if (voice->enveloped) seq_apply_note_volume(slot, track, voice);
}

/* Walk one track's events until a NOTE/REST sets a wait, or the track
 * ends. Zero-wait events (controls, jumps, calls) are consumed inline. */
/* ---- SSEQ calc/variable commands (0xA0-0xBD) ----
 * Round 4 (sfx-audit.md, Defect 2): the parser used to stop the
 * track at any of these bytes on a round-2 assumption that no
 * inventoried sequence uses them. SE sequences do: 60 RANDOM
 * prefixes in the SE regimes alone (randomised pitch bend, volume,
 * pan, rest, transpose), plus one RANDVAR/CMP/IF variation picker;
 * 23 sequences lose notes, SEQ_SE_SW_CHAMPIRIS_05 loses 57 of 58.
 * The semantics below follow the driver as witnessed by FSS /
 * in_xsf Track.cpp (see n3ds/THIRD_PARTY.md):
 *  - 0xA0 RANDOM / 0xA1 FROMVAR are PREFIXES: they name the next
 *    command and replace its value argument with a random value
 *    in [min, max] (two s16 stream words) or with
 *    variables[varNo]. A prefixed note takes its LENGTH from the
 *    prefix value and its velocity from an extra stream byte;
 *    a prefixed var/compare command takes its variable number
 *    from an extra stream byte. Commands whose handler never
 *    reads a substitutable value (jumps, tempo, ...) read their
 *    arguments from the stream as usual and ignore the prefix.
 *  - 0xA2 IF executes the next command only when the track's
 *    last compare (0xB8-0xBD) was true; otherwise that command is
 *    skipped using the driver's command byte counts.
 *  - 0xB0-0xB6 write variables[varNo] (set/add/sub/mul/div with
 *    divide-by-zero skipped, shift, random); 0xB8-0xBD compare.
 * The driver's exact PRNG sequence is not audible; what matters
 * is a uniform draw over the authored range, so a local xorshift
 * seeded from the system tick stands in for it. */
static u32 s_seqRandState;

static u32 seq_rand_u32(void) {
    u32 x = s_seqRandState;
    if (!x) x = (u32)svcGetSystemTick() | 1u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    s_seqRandState = x;
    return x;
}

static int seq_rand_below(int n) { /* uniform 0..n-1, n > 0 */
    return (int)((seq_rand_u32() >> 8) % (u32)n);
}

/* Skip the command at track->pos without executing it (the 0xA2
 * IF false path), using the driver's argument byte counts
 * (in_xsf SseqCommandByteCount). */
static void seq_skip_command(SeqSlot *slot, SeqTrack *track) {
    const u8 *p = track->pos;
    u8 cmd = *p;
    u32 adv;
    if (cmd < 0x80) { /* note: velocity byte + length varlen */
        seq_rd_varlen(p + 2, &adv);
        track->pos += 2 + adv;
        return;
    }
    if (cmd == 0x80 || cmd == 0x81) { /* rest / program varlen */
        seq_rd_varlen(p + 1, &adv);
        track->pos += 1 + adv;
        return;
    }
    if (cmd == 0xA0 || cmd == 0xA1) { /* prefix: sub, [extra], value source */
        const u8 *q = p + 1;
        u8 sub = *q++;
        if (sub < 0x80 || (sub >= 0xB0 && sub <= 0xBD)) ++q;
        q += cmd == 0xA0 ? 4 : 1;
        track->pos = q;
        return;
    }
    if (cmd == 0x93) adv = 4;                        /* open track */
    else if (cmd == 0x94 || cmd == 0x95) adv = 3;    /* goto / call */
    else if (cmd >= 0xB0 && cmd <= 0xBD) adv = 3;    /* var / compare */
    else if (cmd == 0xE0 || cmd == 0xE1 || cmd == 0xE3) adv = 2;
    else if (cmd == 0xFC || cmd == 0xFD || cmd == 0xFF || cmd == 0xA2) adv = 0;
    else adv = 1;                                    /* the 0xC0-0xD7 group */
    track->pos += 1 + adv;
    (void)slot;
}

static void seq_process_events(SeqSlot *slot, int trackIdx) {
    SeqTrack *track = &slot->tracks[trackIdx];
    u32 guard = 0;
    while (track->active && guard++ < 2048) {
        const u8 *p;
        u8 op;
        if (track->pos < slot->seqData || track->pos >= slot->seqData + slot->seqLen) {
            track->active = FALSE;
            break;
        }
        p = track->pos;
        op = *p;
        /* 0xA0 RANDOM / 0xA1 FROMVAR prefix: consume the prefix
         * and dispatch the command it names with its value
         * argument replaced (see the calc-command block above).
         * track->pos ends up past the prefix, at the named
         * command's stream arguments — which, for a substitutable
         * value, are absent by construction. */
        int ovrValue = 0, ovrExtra = 0;
        BOOL hasOvr = FALSE;
        if (op == 0xA0 || op == 0xA1) {
            const u8 *q = p + 1;
            u8 sub = *q++;
            int extra = -1;
            if (sub < 0x80 || (sub >= 0xB0 && sub <= 0xBD)) extra = *q++;
            if (op == 0xA0) {
                int lo = (s16)seq_rd16(q), hi = (s16)seq_rd16(q + 2);
                q += 4;
                ovrValue = hi > lo ? lo + seq_rand_below(hi - lo + 1) : lo;
            } else {
                ovrValue = slot->variables[*q & 31];
                ++q;
            }
            ovrExtra = extra < 0 ? 0 : extra;
            hasOvr = TRUE;
            ++slot->calcOps;
            track->pos = q;
            if (track->pos >= slot->seqData + slot->seqLen) {
                track->active = FALSE;
                break;
            }
            p = track->pos;
            op = sub;
        }
        if (!track->active) break;
        if (op < 0x80) {
            /* NOTE-ON: note, velocity, duration varlen. Under a
             * prefix the velocity is the prefix's extra byte and
             * the duration is the prefix value (no stream args). */
            int note = op, vel;
            u32 dur;
            if (hasOvr) {
                vel = ovrExtra;
                dur = ovrValue > 0 ? (u32)ovrValue : 0;
            } else {
                u32 adv = 0;
                vel = p[1];
                dur = seq_rd_varlen(p + 2, &adv);
                track->pos += 2 + adv;
            }
            seq_note_on(slot, trackIdx, note, vel, dur);
            if (!track->noteWait) continue;
            track->waitForNotes = dur == 0;
            track->wait = dur ? dur : 1;
            return;
        }
        if (op == 0x80) {
            u32 dur;
            if (hasOvr) {
                dur = ovrValue > 0 ? (u32)ovrValue : 0;
            } else {
                u32 adv = 0;
                dur = seq_rd_varlen(p + 1, &adv);
                track->pos += 1 + adv;
            }
            if (!dur) continue;
            track->wait = dur;
            return;
        }
        if (op == 0x81) {
            u32 v;
            if (hasOvr) {
                v = (u32)ovrValue;
            } else {
                u32 adv = 0;
                v = seq_rd_varlen(p + 1, &adv);
                track->pos += 1 + adv;
            }
            track->program = (u8)(v & 0x7f);
            /* The bank field is 0 in every real sequence; the track's
             * bank stays the sequence's bank. A nonzero field is
             * logged once per sequence start (see StartSeqEx). */
            continue;
        }
        if (op == 0x93) {
            track->pos += hasOvr ? 4 : 5;
            continue;
        }
        if (op == 0x94) {
            const u8 *ap = hasOvr ? p : p + 1;
            u32 addr = (u32)ap[0] | ((u32)ap[1] << 8) | ((u32)ap[2] << 16);
            if (addr >= slot->seqLen) {
                track->active = FALSE;
                break;
            }
            track->pos = slot->seqData + addr;
            continue;
        }
        if (op == 0x95) {
            const u8 *ap = hasOvr ? p : p + 1;
            u32 addr = (u32)ap[0] | ((u32)ap[1] << 8) | ((u32)ap[2] << 16);
            if (addr >= slot->seqLen) {
                track->active = FALSE;
                break;
            }
            if (track->callDepth < SEQ_CALL_DEPTH) {
                track->callStack[track->callDepth++] =
                    (u32)(track->pos - slot->seqData) + (hasOvr ? 3 : 4);
            }
            track->pos = slot->seqData + addr;
            continue;
        }
        if (op == 0xFD) {
            if (track->callDepth > 0) {
                track->pos = slot->seqData + track->callStack[--track->callDepth];
            } else {
                track->pos += hasOvr ? 0 : 1;
            }
            continue;
        }
        if (op == 0xFC) {
            track->pos += hasOvr ? 0 : 1;
            if (track->loopDepth > 0) {
                if (track->loopStack[track->loopDepth - 1].remaining > 1) {
                    track->loopStack[track->loopDepth - 1].remaining--;
                    track->pos = slot->seqData + track->loopStack[track->loopDepth - 1].startPos;
                } else {
                    track->loopDepth--;
                }
            }
            continue;
        }
        if (op == 0xA2) {
            /* IF: execute the next command only when the track's
             * last compare was true; skip it otherwise. */
            track->pos += hasOvr ? 0 : 1;
            ++slot->calcOps;
            if (!track->lastCmp) seq_skip_command(slot, track);
            continue;
        }
        if ((op >= 0xB0 && op <= 0xB6) || (op >= 0xB8 && op <= 0xBD)) {
            /* Variable write / compare: varNo byte + s16 value.
             * Under a prefix the varNo is the prefix's extra byte
             * and the value is the prefix value. */
            int varNo, value;
            if (hasOvr) {
                varNo = ovrExtra;
                value = ovrValue;
            } else {
                varNo = p[1];
                value = (s16)seq_rd16(p + 2);
                track->pos += 4;
            }
            varNo &= 31;
            ++slot->calcOps;
            if (op <= 0xB6) {
                int var = slot->variables[varNo];
                switch (op) {
                case 0xB0: var = value; break;
                case 0xB1: var += value; break;
                case 0xB2: var -= value; break;
                case 0xB3: var *= value; break;
                case 0xB4: /* the driver skips divide-by-zero */
                    if (value) var /= value;
                    break;
                case 0xB5:
                    if (value < 0) var = value < -31 ? (var < 0 ? -1 : 0) : var >> -value;
                    else if (value > 31) var = 0;
                    else var = (int)((u32)(u16)var << value);
                    break;
                case 0xB6: /* RANDVAR: uniform draw over [0, value] (sign-aware) */
                    var = value < 0 ? -seq_rand_below(-value + 1) : seq_rand_below(value + 1);
                    break;
                }
                slot->variables[varNo] = (s16)var;
            } else {
                int var = slot->variables[varNo];
                switch (op) {
                case 0xB8: track->lastCmp = var == value; break;
                case 0xB9: track->lastCmp = var >= value; break;
                case 0xBA: track->lastCmp = var > value; break;
                case 0xBB: track->lastCmp = var <= value; break;
                case 0xBC: track->lastCmp = var < value; break;
                case 0xBD: track->lastCmp = var != value; break;
                }
            }
            continue;
        }
        if (op >= 0xA0 && op <= 0xBF) {
            /* 0xB7 / 0xBE / 0xBF are unassigned in the driver and
             * appear in no inventoried sequence. Stop the track
             * rather than desync the parser. */
            Log_Line("AUDIO", "SeqPlayer seq=%d track=%d: arithmetic op 0x%02x, track stopped",
                     slot->seqNo, trackIdx, op);
            track->active = FALSE;
            break;
        }
        if (op >= 0xC0 && op <= 0xD6) {
            /* Under a prefix, the commands the driver substitutes
             * (pan, volume, master volume, transpose, bend, mod
             * depth/speed, portamento time, ADSR, loop count,
             * expression) take the prefix value and have no stream
             * byte; the rest read their byte as usual. */
            BOOL substitutable = op == 0xC0 || op == 0xC1 || op == 0xC2 || op == 0xC3 ||
                                 op == 0xC4 || op == 0xCA || op == 0xCB || op == 0xCF ||
                                 (op >= 0xD0 && op <= 0xD5);
            u8 v;
            if (hasOvr && substitutable) {
                v = (u8)ovrValue;
            } else if (hasOvr) {
                v = p[0];
                track->pos += 1;
            } else {
                v = p[1];
                track->pos += 2;
            }
            switch (op) {
            case 0xC0:
                track->pan = v & 127;
                seq_update_track_pan(track);
                break;
            case 0xC1:
                track->volume = v;
                seq_update_volume(slot, 1u << trackIdx);
                break;
            case 0xC2:
                slot->volume = (int)v;
                seq_update_volume(slot, 0xffff);
                break;
            case 0xC3: track->transpose = (s8)v; break;
            case 0xC4:
                track->bend = (s8)v;
                seq_update_track_pitch(track);
                break;
            case 0xC5:
                track->bendRange = v;
                seq_update_track_pitch(track);
                break;
            case 0xC6: track->priority = v; break;
            case 0xC7: track->noteWait = v != 0; break;
            case 0xC8: seq_set_tie(slot, trackIdx, v != 0); break;
            case 0xC9: /* portamento key: sets the glide origin AND the bit */
                track->portaKey = (int)v + track->transpose;
                track->portamento = TRUE;
                break;
            case 0xCA: track->modDepth = v; track->modGen++; break;
            case 0xCB: track->modSpeed = v; track->modGen++; break;
            case 0xCC: track->modType = v; track->modGen++; break;
            case 0xCD: track->modRange = v; track->modGen++; break;
            case 0xCE: track->portamento = v != 0; break;
            case 0xCF: track->portaTime = v; break;
            case 0xD0: track->attack = v & 127; break;
            case 0xD1: track->decay = v & 127; break;
            case 0xD2: track->sustain = v & 127; break;
            case 0xD3: track->release = v & 127; break;
            case 0xD4: /* LOOP START, count byte */
                if (v == 0) v = 1;
                if (track->loopDepth < SEQ_LOOP_DEPTH) {
                    track->loopStack[track->loopDepth].startPos =
                        (u32)(track->pos - slot->seqData);
                    track->loopStack[track->loopDepth].remaining = v;
                    track->loopDepth++;
                }
                break;
            case 0xD5:
                track->expression = v;
                seq_update_volume(slot, 1u << trackIdx);
                break;
            case 0xD6: break; /* print variable */
            default: break;
            }
            continue;
        }
        if (op == 0xE0 || op == 0xE1 || op == 0xE3) {
            /* Modulation delay and sweep pitch take a prefix value;
             * tempo does not (the driver's TEMPO handler reads the
             * stream even under a prefix). */
            u16 v;
            if (hasOvr && op != 0xE1) {
                v = (u16)ovrValue;
            } else if (hasOvr) {
                v = seq_rd16(p);
                track->pos += 2;
            } else {
                v = seq_rd16(p + 1);
                track->pos += 3;
            }
            if (op == 0xE0) { /* MODULATION DELAY, in driver ticks */
                track->modDelay = v;
                track->modGen++;
            } else if (op == 0xE1) {
                slot->tempo = v ? v : 120; /* TEMPO */
            } else { /* 0xE3 SWEEP PITCH: sets the sweep AND the bit */
                track->sweepPitch = (s16)v;
                track->portamento = TRUE;
            }
            continue;
        }
        if (op == 0xFF) {
            track->active = FALSE;
            break;
        }
        Log_Line("AUDIO", "SeqPlayer seq=%d track=%d: unknown op 0x%02x, track stopped",
                 slot->seqNo, trackIdx, op);
        track->active = FALSE;
        break;
    }
    if (guard >= 2048) {
        Log_Line("AUDIO", "SeqPlayer seq=%d track=%d: event guard hit, track stopped",
                 slot->seqNo, trackIdx);
        track->active = FALSE;
    }
    if (!track->active) {
        for (int i = 0; i < SEQ_TRACK_NOTES; ++i) {
            if (track->notes[i].held || track->notes[i].naturalEnd)
                seq_release_note(slot, trackIdx, i, -1, true);
        }
    }
}

static BOOL seq_slot_has_tracks(SeqSlot *slot) {
    int i;
    for (i = 0; i < SEQ_TRACKS; ++i) {
        if (slot->tracks[i].active) return TRUE;
    }
    return FALSE;
}

/* The finish report lines, emitted exactly once per slot: at the
 * moment the sequence ends (drain start for a natural end, the
 * finish itself for a forced one). */
static void seq_log_finish(SeqSlot *slot) {
    if (slot->finishLogged) return;
    slot->finishLogged = TRUE;
    Log_Line("AUDIO", "SeqPlayer seq=%d finished: %lu notes, %lu dropped, %lu ticks",
             slot->seqNo, (unsigned long)slot->noteCount, (unsigned long)slot->droppedNotes,
             (unsigned long)slot->tick);
    if (slot->unmappedNotes)
        Log_Line("AUDIO", "SeqPlayer seq=%d skipped %u notes with no instrument in its bank",
                 slot->seqNo, slot->unmappedNotes);
    if (slot->droppedNotes)
        Log_Line("AUDIO", "SeqPlayer seq=%d drop reasons: wave=%u channels=%u queue=%u",
                 slot->seqNo, slot->missingWave, slot->channelUnavailable, slot->queueFailed);
    if (slot->calcOps || slot->noiseNotes || slot->psgNotes)
        Log_Line("AUDIO", "SeqPlayer seq=%d sfx detail: calcOps=%lu noise=%lu psg=%lu",
                 slot->seqNo, (unsigned long)slot->calcOps, (unsigned long)slot->noiseNotes,
                 (unsigned long)slot->psgNotes);
}

static void seq_finish_slot(int idx) {
    SeqSlot *slot = &s_slots[idx];
    int t, n;
    if (!slot->inUse) return;
    for (t = 0; t < SEQ_TRACKS; ++t) {
        for (n = 0; n < SEQ_TRACK_NOTES; ++n) seq_note_off(slot, t, n);
    }
    if (slot->handle && slot->handle->player == (struct NNSSndSeqPlayer *)slot) slot->handle->player = NULL;
    seq_log_finish(slot);
    free(slot->seqData);
    seq_release_assets(slot);
    memset(slot, 0, sizeof *slot);
}

/* Round 5: a sequence whose tracks end naturally does not take its
 * sounding notes with it. The driver Releases the channels at
 * sequence end (FSS Player::Stop with bKillSound=false) and the
 * tails ring to silence on their own; the old seq_finish_slot call
 * here hard-stopped every voice at the track end, clipping the
 * authored release tails of exactly the short SEs whose tracks end
 * ticks after their last note (FLD_09 loses ~140 ms of audible
 * decay this way). So a natural end now DRAINS: the finish is
 * logged, the game handle is detached (the sequence is over as far
 * as the game is concerned, as on the DS), and the slot is freed
 * when its last voice ends — enveloped notes release and free at
 * silence in the envelope step, synth buffers play out to their
 * baked end in seq_advance. Anything that needs the slot sooner
 * (a new StartSeq's eviction, an explicit stop) still reaches it
 * through seq_finish_slot and cuts the tail, as a retrigger on
 * the DS steals the channel. The drain is time-bounded so a voice
 * that cannot end cannot hold the slot forever. */
static void seq_begin_drain(int idx) {
    SeqSlot *slot = &s_slots[idx];
    int t, n;
    BOOL anyAlive = FALSE;
    if (!slot->inUse) return;
    for (t = 0; t < SEQ_TRACKS && !anyAlive; ++t) {
        for (n = 0; n < SEQ_TRACK_NOTES; ++n) {
            if (slot->tracks[t].notes[n].active) {
                anyAlive = TRUE;
                break;
            }
        }
    }
    if (!anyAlive) {
        seq_finish_slot(idx);
        return;
    }
    if (!slot->draining) {
        slot->draining = TRUE;
        slot->drainStartTick = slot->tick;
        seq_log_finish(slot);
        if (slot->handle && slot->handle->player == (struct NNSSndSeqPlayer *)slot)
            slot->handle->player = NULL;
        slot->handle = NULL;
    } else if (slot->tick - slot->drainStartTick >
               (u32)((float)slot->tempo * 0.8f * 4.0f) + 64u) {
        seq_finish_slot(idx);
    }
}

static void seq_finish_note_gate(SeqSlot *slot, int t, int n) {
    SeqNote *note = &slot->tracks[t].notes[n];
    if (!note->releasing && (note->enveloped || note->releaseSeconds > 0.0f)) {
        /* Gate end: enter the release phase. PSG and noise
         * already have this decay in their PCM buffer. The voice
         * keeps sounding (and keeps its channel, like
         * the real player) until the tail ends. The
         * envelope step picks the phase up from the
         * releasing flag and falls from the current
         * level, as the driver does. */
        note->releasing = TRUE;
        note->endTick = note->releaseEndTick;
        seq_lower_note_priority(slot, t, n);
    } else {
        seq_note_off(slot, t, n);
    }
}

static bool seq_track_has_playing_notes(const SeqTrack *track) {
    for (int n = 0; n < SEQ_TRACK_NOTES; ++n) {
        const SeqNote *note = &track->notes[n];
        if (note->active && !note->detached && NNS_SndWaveOutIsPlaying(note->wave)) return true;
    }
    return false;
}

static void seq_advance(SeqSlot *slot, float ticks) {
    int t, n;
    u32 whole;
    if (slot->paused) return;
    slot->tickAcc += ticks;
    whole = (u32)slot->tickAcc;
    if (whole == 0) return;
    slot->tickAcc -= (float)whole;
    /* Visit event deadlines in sequence order even when a slow game frame
     * spans several notes. A new note takes its length from its own onset. */
    while (whole) {
        u32 step = whole;
        for (t = 0; t < SEQ_TRACKS; ++t) {
            SeqTrack *track = &slot->tracks[t];
            if (track->active && track->wait < step) step = track->wait;
            for (n = 0; n < SEQ_TRACK_NOTES; ++n) {
                SeqNote *note = &track->notes[n];
                if (note->active && !note->detached && !note->held && !note->naturalEnd &&
                    !(seq_note_live_envelope(note) && note->releasing)) {
                    u32 remaining = note->endTick > slot->tick ? note->endTick - slot->tick : 0;
                    if (remaining < step) step = remaining;
                }
            }
        }
        slot->tick += step;
        whole -= step;
        for (t = 0; t < SEQ_TRACKS; ++t) {
            SeqTrack *track = &slot->tracks[t];
            for (n = 0; n < SEQ_TRACK_NOTES; ++n) {
                SeqNote *note = &track->notes[n];
                /* Manual portamento sweeps (portaTime 0) count
                 * sequence ticks, as the driver's Length flag does —
                 * one per tick elapsed in this step. */
                if (note->active && note->manualSweep && note->sweepCnt < note->sweepLen) {
                    u32 next = note->sweepCnt + step;
                    note->sweepCnt = next > note->sweepLen ? note->sweepLen : next;
                }
                if (note->active && note->naturalEnd) {
                    if (!NNS_SndWaveOutIsPlaying(note->wave)) seq_note_off(slot, t, n);
                    continue;
                }
                if (!note->active || note->detached || note->held || slot->tick < note->endTick ||
                    (seq_note_live_envelope(note) && note->releasing)) continue;
                seq_finish_note_gate(slot, t, n);
            }
        }
        for (t = 0; t < SEQ_TRACKS; ++t) {
            SeqTrack *track = &slot->tracks[t];
            if (!track->active) continue;
            track->wait -= step;
            if (track->wait) continue;
            if (track->waitForNotes) {
                /* A length of zero waits for every sounding voice on this track.
                 * Recheck on the next sequence tick, including after a steal. */
                track->waitForNotes = seq_track_has_playing_notes(track);
                if (track->waitForNotes) track->wait = 1;
            }
            if (!track->wait) seq_process_events(slot, t);
        }
    }
}

static void seq_fade_step(SeqSlot *slot, u64 now) {
    if (slot->fadeTarget < 0 || slot->fadeFramesLeft <= 0) return;
    u64 elapsed = (now - slot->fadeStartTick) * 60 / SYSCLOCK_ARM11;
    int left = elapsed < (u64)slot->fadeFramesTotal ? slot->fadeFramesTotal - (int)elapsed : 0;
    if (left == slot->fadeFramesLeft) return;
    slot->fadeFramesLeft = left;
    if (slot->fadeFramesTotal > 0) {
        int done = slot->fadeFramesTotal - slot->fadeFramesLeft;
        slot->fadeVol = slot->fadeStartVol +
                        (slot->fadeTarget - slot->fadeStartVol) * done / slot->fadeFramesTotal;
    } else {
        slot->fadeVol = slot->fadeTarget;
    }
    if (slot->fadeVol < 0) slot->fadeVol = 0;
    if (slot->fadeVol > 127) slot->fadeVol = 127;
    seq_update_volume(slot, 0xffff);
    if (slot->fadeFramesLeft == 0) {
        slot->fadeVol = slot->fadeTarget;
        slot->fadeTarget = -1;
        if (slot->stopAtFadeEnd && slot->fadeVol == 0) seq_finish_slot((int)(slot - s_slots));
    }
}

static void seq_start_fade(SeqSlot *slot, int target, int frames, BOOL stopAtEnd) {
    if (frames <= 0) {
        slot->fadeVol = target;
        seq_update_volume(slot, 0xffff);
        slot->fadeTarget = -1;
        slot->fadeFramesLeft = 0;
        if (stopAtEnd && target == 0) seq_finish_slot((int)(slot - s_slots));
        return;
    }
    slot->fadeStartTick = svcGetSystemTick();
    slot->fadeStartVol = slot->fadeVol;
    slot->fadeTarget = target;
    slot->fadeFramesTotal = frames;
    slot->fadeFramesLeft = frames;
    slot->stopAtFadeEnd = stopAtEnd;
}

/* Advance the live envelopes by dt wall-clock
 * seconds, in whole driver ticks (~5.21 ms), and re-apply its
 * channel volume when the gain moved. Runs on the audio thread
 * (the ~5 ms polls), so the envelope is paced by the audio clock
 * alone, never by rendered frames. A note whose release reaches
 * the silence floor is freed here. Pre-rendered synth notes
 * normally only update their pitch, pan and volume modulation. */
static void seq_envelope_step(SeqSlot *slot, float dt) {
    int t, n;
    if (dt <= 0.0f) return;
    for (t = 0; t < SEQ_TRACKS; ++t) {
        SeqTrack *track = &slot->tracks[t];
        for (n = 0; n < SEQ_TRACK_NOTES; ++n) {
            SeqNote *note = &track->notes[n];
            if (!note->active || !note->wave) continue;
            bool liveEnvelope = seq_note_live_envelope(note);
            if (liveEnvelope && note->releasing) note->env.phase = SEQ_ENV_RELEASE;
            note->envTickAcc += dt;
            while (note->envTickAcc >= SEQ_ENV_TICK_SECONDS) {
                note->envTickAcc -= SEQ_ENV_TICK_SECONDS;
                if (liveEnvelope) {
                    seq_env_step(&note->env);
                    if (note->env.phase == SEQ_ENV_RELEASE && note->env.amp <= -SEQ_ENV_AMP_RANGE) {
                        seq_note_off(slot, t, n);
                        break;
                    }
                }
                seq_mod_step(track, note);
            }
            if (!note->active) continue;
            if ((liveEnvelope && note->env.amp != note->appliedEnvAmp) || note->modVolDb != note->appliedVolDb) {
                if (liveEnvelope) note->envLevel = seq_env_gain((float)note->env.amp);
                seq_apply_note_volume(slot, track, note);
            }
            /* Pre-rendered synth buffers include the note-on pitch and sweep. */
            int pitch = seq_track_pitch(track) + note->modPitch;
            if (note->enveloped) pitch += note->samplePitch + note->sweepOffset;
            else pitch += track->transpose * 64 - note->synthBasePitch;
            if (pitch != note->dynPitch) {
                note->dynPitch = pitch;
                NNS_SndWaveOutSetSpeed(note->wave, seq_note_speed(note, pitch));
            }
            if (note->modPan != note->appliedModPan) {
                note->appliedModPan = note->modPan;
                WaveOut_SetPan(note->wave, seq_note_pan(track, note->instrumentPan) + note->modPan);
            }
        }
    }
}

/* Backlog drain (audio decoupling audit, finding #2): a tick gap over
 * 100 ms is DRAINED in <=100 ms chunks inside the same tick call, not
 * discarded, so after an audio-thread stall the sequence and its
 * envelopes return to wall time instead of lagging it permanently.
 * The total catch-up in one call is capped at SEQ_CATCHUP_MAX_SECONDS;
 * anything beyond it is dropped AND logged below (never silent). The
 * cap is what makes a pathological stall safe: at most half a second
 * of sequence time is processed per tick call, in bounded 100 ms
 * steps, so the drain is a small multiple of a normal tick's worst
 * case and cannot spiral (drain work is bounded while real time keeps
 * arriving at 1x; an uncapped drain could take longer than the stall
 * it repays and grow the next gap). The catch-up itself is a burst by
 * nature: seq_advance walks the stalled span's event deadlines in
 * order, so notes that began and ended inside the stall are turned on
 * and off within the drain (inaudible), and notes still current start
 * on their wall-time schedule — the audible result is the music back
 * in sync, not a fast-forward. */
#define SEQ_TICK_CHUNK_SECONDS 0.1f
#define SEQ_CATCHUP_MAX_SECONDS 0.5f

/* Sequence ticks per second at tempo 1: the driver adds the tempo to
 * a counter once per driver tick and steps the sequence each time it
 * passes 240, so tempo / (240 * tick seconds) = tempo * 0.79982 per
 * second (the port used 0.8, 0.023% fast). */
#define SEQ_TICKS_PER_TEMPO_SECOND (1.0f / (240.0f * SEQ_ENV_TICK_SECONDS))

/* Fades, then sequences and envelopes over dt, in <= 100 ms chunks. */
static bool seq_run(float dt, u64 now) {
    bool playing = false;
    int i;
    for (i = 0; i < SEQ_SLOTS; ++i) {
        SeqSlot *slot = &s_slots[i];
        if (!slot->inUse) continue;
        seq_fade_step(slot, now);
        if (!slot->inUse) continue;
        if (!slot->paused) playing = true;
    }
    float remaining = dt;
    while (remaining > 0.0f) {
        float chunk = remaining > SEQ_TICK_CHUNK_SECONDS ? SEQ_TICK_CHUNK_SECONDS : remaining;
        remaining -= chunk;
        for (i = 0; i < SEQ_SLOTS; ++i) {
            SeqSlot *slot = &s_slots[i];
            float ticks;
            if (!slot->inUse) continue;
            seq_envelope_step(slot, chunk);
            if (slot->paused) continue;
            playing = true;
            ticks = chunk * (float)slot->tempo * SEQ_TICKS_PER_TEMPO_SECOND * ((float)slot->tempoRatio / 256.0f);
            seq_advance(slot, ticks);
            if (slot->inUse && !seq_slot_has_tracks(slot)) seq_begin_drain(i);
        }
    }
    return playing;
}

/* One driver tick (~5.21 ms of OUTPUT time), for the CPU mixer: audio.c
 * calls it between mixed blocks, so the sequence and its envelopes
 * move in the driver's own steps and every change lands at its exact
 * sample, as on the DS. Fades still follow wall time (game frames). */
void SeqPlayer_TickDriver(void) {
    LightLock_Lock(&s_seqLock);
    u64 now = svcGetSystemTick();
    s_lastTick = now;
    seq_run(SEQ_ENV_TICK_SECONDS, now);
    LightLock_Unlock(&s_seqLock);
}

void SeqPlayer_Tick(void) {
    static u64 windowStart, longestGap, discardedMs;
    static unsigned stalledUpdates;
    u64 now, gap;
    float dt = 0.0f, discarded = 0.0f;
    bool playing;
    LightLock_Lock(&s_seqLock);
    /* now/gap/dt live inside the lock: two threads ticking at once
     * (the startup handover) must not both advance the same span. */
    now = svcGetSystemTick();
    gap = s_lastTick ? now - s_lastTick : 0;
    if (s_lastTick) {
        dt = (float)gap / (float)SYSCLOCK_ARM11;
        if (dt < 0.0f) dt = 0.0f;
        if (dt > SEQ_CATCHUP_MAX_SECONDS) {
            discarded = dt - SEQ_CATCHUP_MAX_SECONDS;
            dt = SEQ_CATCHUP_MAX_SECONDS;
        }
    }
    s_lastTick = now;
    /* Fades are functions of absolute time; seq_run steps them once.
     * A normal ~5 ms tick is a single chunk. */
    playing = seq_run(dt, now);
    if (playing && windowStart) {
        if (gap > longestGap) longestGap = gap;
        if (gap > SYSCLOCK_ARM11 / 10) ++stalledUpdates;
    }
    if (discarded > 0.0f) discardedMs += (u64)(discarded * 1000.0f + 0.5f);
    if (!playing || !windowStart || now - windowStart >= 5ull * SYSCLOCK_ARM11) {
        if (stalledUpdates || discardedMs)
            Log_Line("AUDIO", "sequence updates over 100 ms: %u, longest gap %llu ms, backlog discarded %llu ms",
                     stalledUpdates, (unsigned long long)(longestGap / (SYSCLOCK_ARM11 / 1000)),
                     (unsigned long long)discardedMs);
        windowStart = playing ? now : 0;
        longestGap = 0;
        stalledUpdates = 0;
        discardedMs = 0;
    }
    LightLock_Unlock(&s_seqLock);
}

void NNS_SndMain(void) {
    if (!__atomic_load_n(&s_audioThreadTick, __ATOMIC_ACQUIRE)) SeqPlayer_Tick();
}

/* ---- Player setup ---- */

BOOL NNS_SndArcPlayerSetup(NNSSndHeapHandle heap) {
    int i;
    LightLock_Lock(&s_seqLock);
    s_heap = heap;
    for (i = 0; i < 32; ++i) {
        const NNSSndArcPlayerInfo *info = SndArc_GetPlayerInfo(i);
        s_playerVolume[i] = 127;
        s_playableSeqCount[i] = info && info->seqMax ? info->seqMax : 1;
        s_allocChBitFlag[i] = info ? info->allocChBitFlag : 0xffffu;
    }
    s_setupDone = TRUE;
    LightLock_Unlock(&s_seqLock);
    PBW2_STUB_LOG("snd", "NNS_SndArcPlayerSetup (sequence player)");
    return TRUE;
}

BOOL NNS_SndArcPlayerStartSeqEx(NNSSndHandle *handle, int playerNo, int bankNo, int playerPrio,
                                int seqNo) {
    const NNSSndArcSeqInfo *info;
    const u8 *seqBytes;
    u32 dataOff, fileSize;
    u8 *copy;
    int idx, active, lowest = -1, lowestPrio = 0x7fffffff, i;
    SeqSlot *slot;
    u16 mask = 0;
    u32 t0Start = 0;

    PBW2_STUB_LOG("snd", "NNS_SndArcPlayerStartSeqEx (sequence player)");
    Log_Line("AUDIO", "StartSeqEx player=%d bank=%d prio=%d seq=%d", playerNo, bankNo, playerPrio,
             seqNo);
    LightLock_Lock(&s_seqLock);
    if (!handle || playerNo < 0 || playerNo >= 32) {
        /* Battle-SE hunt (ghost/battle-se-hunt): every silent
         * StartSeqEx refusal below gets a [BTLSE] startfail line, so a
         * requested-but-never-started sequence is visible in the log. */
        Log_Line("BTLSE", "startfail seq=%d reason=badplayer player=%d", seqNo, playerNo);
        LightLock_Unlock(&s_seqLock);
        return FALSE;
    }
    info = SndArc_GetSeqInfo(seqNo);
    if (!info) {
        Log_Line("BTLSE", "startfail seq=%d reason=noinfo", seqNo);
        LightLock_Unlock(&s_seqLock);
        return FALSE;
    }
    if (bankNo < 0) bankNo = (int)info->param.bankNo;
    if (playerPrio < 0) playerPrio = (int)info->param.playerPrio;
    active = seq_count_on_player(playerNo);
    if (active >= s_playableSeqCount[playerNo]) {
        for (i = 0; i < SEQ_SLOTS; ++i) {
            if (s_slots[i].inUse && s_slots[i].playerNo == playerNo &&
                s_slots[i].playerPrio < lowestPrio) {
                lowestPrio = s_slots[i].playerPrio;
                lowest = i;
            }
        }
        if (lowest < 0 || playerPrio < lowestPrio) {
            Log_Line("BTLSE", "startfail seq=%d reason=playerfull player=%d active=%d prio=%d", seqNo, playerNo,
                     active, playerPrio);
            LightLock_Unlock(&s_seqLock);
            return FALSE;
        }
        seq_finish_slot(lowest);
    }
    const NNSSndArcBankInfo *bank = SndArc_GetBankInfo(bankNo);
    if (!bank || !NNS_SndArcLoadSeqEx(seqNo, NNS_SND_ARC_LOAD_SEQ, s_heap) ||
        !SndArc_LoadBank(bankNo, NNS_SND_ARC_LOAD_BANK | NNS_SND_ARC_LOAD_WAVE, s_heap)) {
        Log_Line("BTLSE", "startfail seq=%d reason=loadfail", seqNo);
        LightLock_Unlock(&s_seqLock);
        return FALSE;
    }
    seqBytes = NNS_SndArcGetFileAddress(info->fileId);
    if (!seqBytes) {
        Log_Line("BTLSE", "startfail seq=%d reason=nofileaddr", seqNo);
        LightLock_Unlock(&s_seqLock);
        return FALSE;
    }
    dataOff = seq_rd32(seqBytes + 0x18);
    /* The game can supply a different SSEQ in memory for the Musical. */
    fileSize = seq_rd32(seqBytes + 8);
    if (dataOff < 0x1c || dataOff >= fileSize) {
        Log_Line("BTLSE", "startfail seq=%d reason=badoffset off=%lu size=%lu", seqNo, (unsigned long)dataOff,
                 (unsigned long)fileSize);
        LightLock_Unlock(&s_seqLock);
        return FALSE;
    }
    copy = malloc(fileSize - dataOff);
    if (!copy) {
        Log_Line("BTLSE", "startfail seq=%d reason=nomem", seqNo);
        LightLock_Unlock(&s_seqLock);
        return FALSE;
    }
    memcpy(copy, seqBytes + dataOff, fileSize - dataOff);
    idx = -1;
    for (i = 0; i < SEQ_SLOTS; ++i) {
        if (!s_slots[i].inUse) {
            idx = i;
            break;
        }
    }
    if (idx < 0) {
        Log_Line("BTLSE", "startfail seq=%d reason=noslot", seqNo);
        free(copy);
        LightLock_Unlock(&s_seqLock);
        return FALSE;
    }
    slot = &s_slots[idx];
    memset(slot, 0, sizeof *slot);
    memset(slot->variables, 0xff, sizeof slot->variables); /* driver init: -1 */
    slot->inUse = TRUE;
    slot->playerNo = playerNo;
    slot->seqNo = seqNo;
    slot->bankNo = bankNo;
    slot->assets[0].data = NNS_SndArcGetFileAddress(bank->fileId);
    for (unsigned arc = 0; arc < NNS_SND_ARC_BANK_TO_WAVEARC_NUM; ++arc) {
        u32 fileId = SndArc_GetWaveArcFileId(bank->waveArcNo[arc]);
        slot->assets[1 + arc].data = NNS_SndArcGetFileAddress(fileId);
    }
    slot->playerPrio = playerPrio;
    slot->channelPrio = (int)info->param.channelPrio;
    slot->seqData = copy;
    slot->seqLen = fileSize - dataOff;
    slot->tempo = 120;
    slot->volume = info->param.volume ? (int)info->param.volume : 127;
    slot->fadeVol = 127;
    slot->fadeTarget = -1;
    slot->tempoRatio = 256;
    /* Track table: 0xFE mask + 0x93 entries, or a single track. */
    if (slot->seqLen > 0 && copy[0] == 0xfe && slot->seqLen >= 3) {
        u32 p = 3;
        mask = seq_rd16(copy + 1);
        while (p + 5 <= slot->seqLen && copy[p] == 0x93) {
            int tno = copy[p + 1];
            u32 addr = (u32)copy[p + 2] | ((u32)copy[p + 3] << 8) | ((u32)copy[p + 4] << 16);
            if (tno >= 0 && tno < SEQ_TRACKS && addr < slot->seqLen) {
                slot->tracks[tno].pos = copy + addr;
                slot->tracks[tno].active = TRUE;
            }
            p += 5;
        }
        t0Start = p;
    } else {
        mask = 1;
        t0Start = 0;
    }
    slot->trackMask = mask;
    slot->tracks[0].pos = copy + t0Start;
    slot->tracks[0].active = TRUE;
    for (i = 0; i < SEQ_TRACKS; ++i) {
        SeqTrack *tr = &slot->tracks[i];
        int n;
        tr->noteWait = TRUE;
        tr->volume = 127;
        tr->expression = 127;
        tr->attack = tr->decay = tr->sustain = tr->release = 0xff;
        tr->pan = 64;
        tr->bendRange = 2;
        tr->priority = 64;
        /* The driver's track-clear defaults (FSS Track_ClearState):
         * modulation speed 16, range 1, glide origin key 60; depth,
         * type, delay, portaTime, sweep pitch and the portamento
         * bit all start at 0 from the slot memset. */
        tr->modSpeed = 16;
        tr->modRange = 1;
        tr->portaKey = 60;
        for (n = 0; n < SEQ_TRACK_NOTES; ++n) tr->notes[n].dsCh = -1;
    }
    /* Rebind the handle (the old sequence on it, if any, keeps playing
     * unbound â€” same as NNS_SndHandleReleaseSeq). */
    if (handle->player) {
        SeqSlot *old = seq_slot_from_handle(handle);
        if (old) old->handle = NULL;
    }
    slot->handle = handle;
    handle->player = (struct NNSSndSeqPlayer *)slot;
    for (i = 0; i < SEQ_TRACKS; ++i) {
        if (slot->tracks[i].active) seq_process_events(slot, i);
    }
    Log_Line("AUDIO", "SeqPlayer seq=%d started on player %d, %d tracks, bank %d", seqNo, playerNo,
             __builtin_popcount((unsigned)mask), bankNo);
    LightLock_Unlock(&s_seqLock);
    return TRUE;
}

/* No lock here: StartSeqEx takes it. */
BOOL NNS_SndArcPlayerStartSeq(NNSSndHandle *handle, int seqNo) {
    const NNSSndArcSeqInfo *info;
    PBW2_STUB_LOG("snd", "NNS_SndArcPlayerStartSeq (sequence player)");
    Log_Line("AUDIO", "StartSeq seq=%d", seqNo);
    info = SndArc_GetSeqInfo(seqNo);
    if (!info) return FALSE;
    return NNS_SndArcPlayerStartSeqEx(handle, (int)info->param.playerNo, (int)info->param.bankNo,
                                      (int)info->param.playerPrio, seqNo);
}

/* ---- Player control ---- */

void NNS_SndPlayerStopSeq(NNSSndHandle *handle, int fadeFrame) {
    SeqSlot *slot;
    LightLock_Lock(&s_seqLock);
    slot = seq_slot_from_handle(handle);
    if (!slot) {
        LightLock_Unlock(&s_seqLock);
        return;
    }
    if (fadeFrame > 0) {
        seq_start_fade(slot, 0, fadeFrame, TRUE);
    } else {
        seq_finish_slot((int)(slot - s_slots));
    }
    LightLock_Unlock(&s_seqLock);
}

void NNS_SndPlayerPause(NNSSndHandle *handle, BOOL flag) {
    SeqSlot *slot;
    LightLock_Lock(&s_seqLock);
    slot = seq_slot_from_handle(handle);
    if (slot) {
        if (flag && !slot->paused) {
            for (int t = 0; t < SEQ_TRACKS; ++t) seq_release_track_notes(slot, t, 127, true);
        }
        slot->paused = flag ? TRUE : FALSE;
    }
    LightLock_Unlock(&s_seqLock);
}

void NNS_SndPlayerSetVolume(NNSSndHandle *handle, int volume) {
    SeqSlot *slot;
    LightLock_Lock(&s_seqLock);
    slot = seq_slot_from_handle(handle);
    if (!slot) {
        LightLock_Unlock(&s_seqLock);
        return;
    }
    slot->volume = volume < 0 ? 0 : volume > 127 ? 127 : volume;
    seq_update_volume(slot, 0xffff);
    LightLock_Unlock(&s_seqLock);
}

/* No lock here: SetVolume takes it. */
void NNS_SndPlayerSetInitialVolume(NNSSndHandle *handle, int volume) {
    NNS_SndPlayerSetVolume(handle, volume);
}

void NNS_SndPlayerMoveVolume(NNSSndHandle *handle, int targetVolume, int frames) {
    SeqSlot *slot;
    LightLock_Lock(&s_seqLock);
    slot = seq_slot_from_handle(handle);
    if (!slot) {
        LightLock_Unlock(&s_seqLock);
        return;
    }
    if (targetVolume < 0) targetVolume = 0;
    if (targetVolume > 127) targetVolume = 127;
    seq_start_fade(slot, targetVolume, frames, FALSE);
    LightLock_Unlock(&s_seqLock);
}

void NNS_SndPlayerSetPlayerVolume(int playerNo, int volume) {
    LightLock_Lock(&s_seqLock);
    if (playerNo < 0 || playerNo >= 32) {
        LightLock_Unlock(&s_seqLock);
        return;
    }
    s_playerVolume[playerNo] = volume < 0 ? 0 : volume > 127 ? 127 : volume;
    for (int i = 0; i < SEQ_SLOTS; ++i) {
        if (s_slots[i].inUse && s_slots[i].playerNo == playerNo) seq_update_volume(&s_slots[i], 0xffff);
    }
    LightLock_Unlock(&s_seqLock);
}

void NNS_SndPlayerSetPlayableSeqCount(int playerNo, int seqCount) {
    LightLock_Lock(&s_seqLock);
    if (playerNo < 0 || playerNo >= 32 || seqCount < 1) {
        LightLock_Unlock(&s_seqLock);
        return;
    }
    s_playableSeqCount[playerNo] = seqCount;
    LightLock_Unlock(&s_seqLock);
}

void NNS_SndPlayerSetAllocatableChannel(int playerNo, u32 chBitFlag) {
    LightLock_Lock(&s_seqLock);
    if (playerNo < 0 || playerNo >= 32) {
        LightLock_Unlock(&s_seqLock);
        return;
    }
    s_allocChBitFlag[playerNo] = chBitFlag;
    LightLock_Unlock(&s_seqLock);
}

void NNS_SndPlayerSetChannelPriority(NNSSndHandle *handle, int prio) {
    SeqSlot *slot;
    LightLock_Lock(&s_seqLock);
    slot = seq_slot_from_handle(handle);
    /* In the real library this sets the CHANNEL priority base the
     * driver adds to each track's 0xC6 byte (NNS snd_arc_player.c
     * calls it from StartSeq with the SEQ param's channelPrio).
     * It is not the playerPrio: that field is sequence-admission
     * only, set at StartSeqEx. Until round 3 this setter wrote
     * playerPrio, corrupting admission bookkeeping while the real
     * channel priority never reached the allocator at all. */
    if (slot) slot->channelPrio = prio;
    LightLock_Unlock(&s_seqLock);
}

void NNS_SndPlayerSetTrackMuteEx(NNSSndHandle *handle, u16 trackBitMask, NNSSndSeqMute muteType) {
    LightLock_Lock(&s_seqLock);
    SeqSlot *slot = seq_slot_from_handle(handle);
    if (slot && muteType >= NNS_SND_SEQ_MUTE_OFF && muteType <= NNS_SND_SEQ_MUTE_STOP) {
        for (int t = 0; t < SEQ_TRACKS; ++t) {
            if (!(trackBitMask & (1u << t))) continue;
            slot->tracks[t].muted = muteType != NNS_SND_SEQ_MUTE_OFF;
            if (muteType == NNS_SND_SEQ_MUTE_RELEASE || muteType == NNS_SND_SEQ_MUTE_STOP)
                seq_release_track_notes(slot, t, muteType == NNS_SND_SEQ_MUTE_STOP ? 127 : -1,
                                        muteType == NNS_SND_SEQ_MUTE_STOP);
        }
    }
    LightLock_Unlock(&s_seqLock);
}

void NNS_SndPlayerSetTrackMute(NNSSndHandle *handle, u16 trackBitMask, BOOL flag) {
    NNS_SndPlayerSetTrackMuteEx(handle, trackBitMask, flag ? NNS_SND_SEQ_MUTE_STOP : NNS_SND_SEQ_MUTE_OFF);
}

void NNS_SndPlayerSetTrackVolume(NNSSndHandle *handle, u16 trackBitMask, int volume) {
    SeqSlot *slot;
    int t;
    LightLock_Lock(&s_seqLock);
    slot = seq_slot_from_handle(handle);
    if (!slot) {
        LightLock_Unlock(&s_seqLock);
        return;
    }
    for (t = 0; t < SEQ_TRACKS; ++t) {
        if (trackBitMask & (1u << t)) slot->tracks[t].volume = volume < 0 ? 0 : volume > 127 ? 127 : volume;
    }
    seq_update_volume(slot, trackBitMask);
    LightLock_Unlock(&s_seqLock);
}

void NNS_SndPlayerSetTrackPan(NNSSndHandle *handle, u16 trackBitMask, int pan) {
    SeqSlot *slot;
    int t;
    LightLock_Lock(&s_seqLock);
    slot = seq_slot_from_handle(handle);
    if (!slot) {
        LightLock_Unlock(&s_seqLock);
        return;
    }
    for (t = 0; t < SEQ_TRACKS; ++t) {
        if (trackBitMask & (1u << t)) {
            SeqTrack *track = &slot->tracks[t];
            track->panOffset = pan < -128 ? -128 : pan > 127 ? 127 : pan;
            seq_update_track_pan(track);
        }
    }
    LightLock_Unlock(&s_seqLock);
}

void NNS_SndPlayerSetTrackPitch(NNSSndHandle *handle, u16 trackBitMask, int pitch) {
    SeqSlot *slot;
    int t;
    LightLock_Lock(&s_seqLock);
    slot = seq_slot_from_handle(handle);
    if (!slot) {
        LightLock_Unlock(&s_seqLock);
        return;
    }
    for (t = 0; t < SEQ_TRACKS; ++t) {
        if (trackBitMask & (1u << t)) {
            SeqTrack *track = &slot->tracks[t];
            track->pitch = (s16)pitch;
            seq_update_track_pitch(track);
        }
    }
    LightLock_Unlock(&s_seqLock);
}

void NNS_SndPlayerSetTrackModDepth(NNSSndHandle *handle, u16 trackBitMask, int value) {
    SeqSlot *slot;
    int t;
    LightLock_Lock(&s_seqLock);
    slot = seq_slot_from_handle(handle);
    if (!slot) {
        LightLock_Unlock(&s_seqLock);
        return;
    }
    for (t = 0; t < SEQ_TRACKS; ++t) {
        if (trackBitMask & (1u << t)) {
            slot->tracks[t].modDepth = (u8)value;
            slot->tracks[t].modGen++;
        }
    }
    LightLock_Unlock(&s_seqLock);
}

void NNS_SndPlayerSetTrackModSpeed(NNSSndHandle *handle, u16 trackBitMask, int value) {
    SeqSlot *slot;
    int t;
    LightLock_Lock(&s_seqLock);
    slot = seq_slot_from_handle(handle);
    if (!slot) {
        LightLock_Unlock(&s_seqLock);
        return;
    }
    for (t = 0; t < SEQ_TRACKS; ++t) {
        if (trackBitMask & (1u << t)) {
            slot->tracks[t].modSpeed = (u8)value;
            slot->tracks[t].modGen++;
        }
    }
    LightLock_Unlock(&s_seqLock);
}

void NNS_SndPlayerSetTempoRatio(NNSSndHandle *handle, int ratio) {
    SeqSlot *slot;
    LightLock_Lock(&s_seqLock);
    slot = seq_slot_from_handle(handle);
    if (slot) slot->tempoRatio = ratio > 0 ? ratio : 256;
    LightLock_Unlock(&s_seqLock);
}

u32 NNS_SndPlayerGetTick(NNSSndHandle *handle) {
    SeqSlot *slot;
    u32 tick;
    LightLock_Lock(&s_seqLock);
    slot = seq_slot_from_handle(handle);
    tick = slot ? slot->tick : 0;
    LightLock_Unlock(&s_seqLock);
    return tick;
}

int NNS_SndPlayerCountPlayingSeqByPlayerNo(int playerNo) {
    int n;
    LightLock_Lock(&s_seqLock);
    n = seq_count_on_player(playerNo);
    LightLock_Unlock(&s_seqLock);
    return n;
}

int NNS_SndPlayerCountPlayingSeqBySeqNo(int seqNo) {
    int n;
    LightLock_Lock(&s_seqLock);
    n = seq_count_seq(seqNo);
    LightLock_Unlock(&s_seqLock);
    return n;
}

static void seq_copy_track_info(const SeqSlot *slot, int trackNo, SNDTrackInfo *trackInfo) {
    const SeqTrack *track = &slot->tracks[trackNo];
    int n, chCount = 0;
    memset(trackInfo, 0, sizeof *trackInfo);
    trackInfo->prgNo = track->program;
    trackInfo->volume = track->volume;
    trackInfo->volume2 = (u8)slot->volume;
    trackInfo->pitchBend = track->bend;
    trackInfo->bendRange = track->bendRange;
    trackInfo->pan = (u8)track->pan;
    trackInfo->transpose = track->transpose;
    for (n = 0; n < SEQ_TRACK_NOTES; ++n) {
        if (track->notes[n].active && track->notes[n].dsCh >= 0 && chCount < SND_CHANNEL_NUM) {
            trackInfo->channel[chCount++] = (u8)track->notes[n].dsCh;
        }
    }
    trackInfo->chCount = (u8)chCount;
}

uint16_t SeqPlayer_ReadTracks(NNSSndHandle *handle, SNDTrackInfo *tracks, unsigned count) {
    u16 mask = 0;
    LightLock_Lock(&s_seqLock);
    SeqSlot *slot = seq_slot_from_handle(handle);
    if (slot && tracks) {
        for (unsigned i = 0; i < count && i < SEQ_TRACKS; ++i) {
            if (!slot->tracks[i].active) continue;
            seq_copy_track_info(slot, i, &tracks[i]);
            mask |= 1u << i;
        }
    }
    LightLock_Unlock(&s_seqLock);
    return mask;
}

BOOL NNS_SndPlayerReadDriverTrackInfo(NNSSndHandle *handle, int trackNo, SNDTrackInfo *trackInfo) {
    LightLock_Lock(&s_seqLock);
    SeqSlot *slot = seq_slot_from_handle(handle);
    BOOL active = slot && trackInfo && trackNo >= 0 && trackNo < SEQ_TRACKS && slot->tracks[trackNo].active;
    if (active) seq_copy_track_info(slot, trackNo, trackInfo);
    LightLock_Unlock(&s_seqLock);
    return active;
}

void NNS_SndHandleInit(NNSSndHandle *handle) {
    if (handle) handle->player = NULL;
}

void NNS_SndHandleReleaseSeq(NNSSndHandle *handle) {
    SeqSlot *slot;
    if (!handle) return;
    LightLock_Lock(&s_seqLock);
    slot = seq_slot_from_handle(handle);
    if (slot) slot->handle = NULL;
    handle->player = NULL;
    LightLock_Unlock(&s_seqLock);
}

#endif
