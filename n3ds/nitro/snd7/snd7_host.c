/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host side of the original ARM7 sound driver (setting audio_driver =
 * ORIGINAL). The driver itself is the NitroSDK ARM7 sound code as
 * decompiled by pret/pokediamond (src/ beside this file, see
 * THIRD_PARTY.md); every one of its global names gets an Snd7_ prefix
 * from snd7_rename.h so it links beside the ARM9 NitroSDK sound library.
 *
 * This file stands in for the parts of the DS the driver touches:
 *  - the OS calls it makes: the message queue for PXI packets, the tick
 *    count, and alarms (run on the mixer's sample clock, see below),
 *  - the PXI FIFO both ways (command packets in, alarm words out),
 *  - the two ARM7 BIOS sound tables (snd7_bios.c, and the ARM9 copy of
 *    the volume table) and the bias calls,
 *  - the DS sound hardware: channels, mixer, output stage and capture
 *    (see "the DS sound hardware" below).
 *
 * Only the audio worker thread runs the driver, its alarms and the mixer;
 * the game thread only posts PXI words into the message queue (locked). */
#include "OS_alarm.h"
#include "OS_message.h"
#include "OS_system.h"
#include "OS_tick.h"
#include "PM.h"
#include "PXI_fifo.h"
#include "SND_alarm.h"
#include "SND_command.h"
#include "SND_exChannel.h"
#include "SND_global.h"
#include "SND_main.h"
#include "SND_seq.h"
#include "SND_util.h"
#include "SND_work.h"
#include "registers.h"
#include "syscall.h"

#include <string.h>

#include "snd7_host.h"
#include "snd7_host_bios.h"

/* Same layout as the DS (see the OSTick note in snd7_host_types.h): the
 * ARM9 library reads SNDDriverInfo with fixed offsets. */
_Static_assert(sizeof(struct SNDExChannel) == 0x54, "SNDExChannel size");
_Static_assert(sizeof(struct SNDPlayer) == 0x24, "SNDPlayer size");
_Static_assert(sizeof(struct SNDTrack) == 0x40, "SNDTrack size");
_Static_assert(sizeof(struct SNDWork) == 0x1180, "SNDWork size");
_Static_assert(sizeof(struct SNDDriverInfo) == 0x11E0, "SNDDriverInfo size");
_Static_assert(sizeof(struct SNDSharedWork) == 0x280, "SNDSharedWork size");

/* ---- DS sound registers ---- */
volatile u32 SND7_HostRegs[0x120 / 4];
volatile u32 SND7_HostPowCnt2;
static volatile u16 s_restart;

volatile u32 *SND7_HostSetupReg(int off) {
    s_restart |= (u16)(1u << ((off >> 4) & 15));
    return &SND7_HostRegs[(off & 0xF0) / 4];
}

static volatile u8 s_capRestart;
volatile u32 *SND7_HostCaptureSetupReg(int off) {
    s_capRestart |= (u8)(1u << ((off >> 3) & 1));
    return &SND7_HostRegs[(0x110 + (off & 8)) / 4];
}

/* ---- OS ---- */
OSIntrMode OS_DisableInterrupts(void) { return 0; }
OSIntrMode OS_RestoreInterrupts(OSIntrMode state) { return state; }
void OS_SpinWait(u32 cycle) { (void)cycle; }
static OSTick s_clock; /* advanced by SndDriver7_Render, see the alarms below */
OSTick OS_GetTick(void) { return s_clock; }

/* Driver alarms (SND_alarm.c: the timers NitroSystem streams and
 * NNS_SndAllocAlarm users get). The DS OS fires them from its timer
 * interrupt; here they run on the host clock below, which advances 16 OS
 * ticks (1024 bus cycles) per mixed output sample, so they fire at their
 * DS sample position. Only the audio worker touches them. */
static OSAlarm *s_alarms;

void OS_CreateAlarm(OSAlarm *alarm) { memset(alarm, 0, sizeof *alarm); }

static void alarm_unlink(OSAlarm *alarm) {
    for (OSAlarm **p = &s_alarms; *p; p = &(*p)->next)
        if (*p == alarm) {
            *p = alarm->next;
            break;
        }
    alarm->next = alarm->prev = NULL;
    alarm->handler = NULL;
}

static void alarm_insert(OSAlarm *alarm) {
    OSAlarm **p = &s_alarms;
    while (*p && (*p)->fire <= alarm->fire) p = &(*p)->next;
    alarm->next = *p;
    *p = alarm;
}

void OS_CancelAlarm(OSAlarm *alarm) { alarm_unlink(alarm); }

void OS_SetAlarm(OSAlarm *alarm, OSTick tick, OSAlarmHandler handler, void *arg) {
    alarm_unlink(alarm);
    alarm->handler = handler;
    alarm->arg = arg;
    alarm->period = 0;
    alarm->fire = s_clock + tick; /* NitroSDK: ticks from now */
    alarm_insert(alarm);
}

void OS_SetPeriodicAlarm(OSAlarm *alarm, OSTick start, OSTick period, OSAlarmHandler handler, void *arg) {
    alarm_unlink(alarm);
    alarm->handler = handler;
    alarm->arg = arg;
    alarm->period = period ? period : 1;
    alarm->start = start;
    alarm->fire = start; /* NitroSDK: absolute start tick */
    alarm_insert(alarm);
}

static void alarms_run(void) {
    while (s_alarms && s_alarms->fire <= s_clock) {
        OSAlarm *alarm = s_alarms;
        OSAlarmHandler handler = alarm->handler;
        void *arg = alarm->arg;
        s_alarms = alarm->next;
        alarm->next = NULL;
        if (alarm->period) {
            alarm->fire += alarm->period;
            alarm_insert(alarm);
        } else {
            alarm->handler = NULL;
        }
        if (handler) handler(arg);
    }
}

void OS_InitMessageQueue(OSMessageQueue *mq, OSMessage *msgArray, s32 msgCount) {
    mq->msgArray = msgArray;
    mq->msgCount = msgCount;
    mq->firstIndex = 0;
    mq->usedCount = 0;
}

BOOL OS_SendMessage(OSMessageQueue *mq, OSMessage msg, s32 flags) {
    (void)flags;
    BOOL ok = FALSE;
    SndDrvHost_Lock();
    if (mq->usedCount < mq->msgCount) {
        mq->msgArray[(mq->firstIndex + mq->usedCount) % mq->msgCount] = msg;
        mq->usedCount++;
        ok = TRUE;
    }
    SndDrvHost_Unlock();
    if (!ok) SndDrvHost_Note("PXI message queue full: a command packet was dropped");
    return ok;
}

BOOL OS_ReceiveMessage(OSMessageQueue *mq, OSMessage *msg, s32 flags) {
    (void)flags;
    BOOL ok = FALSE;
    SndDrvHost_Lock();
    if (mq->usedCount > 0) {
        *msg = mq->msgArray[mq->firstIndex];
        mq->firstIndex = (mq->firstIndex + 1) % mq->msgCount;
        mq->usedCount--;
        ok = TRUE;
    }
    SndDrvHost_Unlock();
    return ok;
}

void PMi_SetControl(u8 ctrl) { (void)ctrl; }
void PMi_ResetControl(u8 ctrl) { (void)ctrl; }

/* SND_main.c (the ARM7 sound thread) is not used: snd_driver7 runs the
 * same steps from the audio worker. These are its other entry points. */
void SND_SendWakeupMessage(void) {}
void SND_StartIntervalTimer(void) {}
void SND_StopIntervalTimer(void) {}
void SNDi_LockMutex(void) {}
void SNDi_UnlockMutex(void) {}

/* ---- PXI ---- */
static PXIFifoCallback s_arm7Recv;

void PXI_SetFifoRecvCallback(s32 fifotag, PXIFifoCallback callback) {
    if (fifotag == PXI_FIFO_TAG_SOUND) s_arm7Recv = callback;
}

s32 PXI_SendWordByFifo(s32 fifotag, u32 data, BOOL err) {
    /* Only the alarm handler replies (the alarm's index and id), and the
     * ARM9 sound library's FIFO callback runs it like the DS interrupt. */
    if (fifotag == PXI_FIFO_TAG_SOUND && !err) SndDrvHost_PxiToArm9(data);
    return 0;
}

/* ---- BIOS ---- */
u8 SVC_GetVolumeTable(int idx) { return SndDrvHost_VolumeTable(idx); }
u16 SVC_GetPitchTable(int idx) { return SND7_BiosPitchTable[idx < 0 ? 0 : idx > 767 ? 767 : idx]; }
/* The BIOS ramps SOUNDBIAS to 200h or to 0; the ramp itself is not heard
 * (it runs while sound is off around sleep), so the value is set at once. */
void SVC_SoundBiasSet(int step) { (void)step; SND7_REG(u16, 0x4000504) = 0x200; }
void SVC_SoundBiasReset(int step) { (void)step; SND7_REG(u16, 0x4000504) = 0; }

/* ---- the DS sound hardware ----
 * Modelled from GBATEK "DS Sound": channels 0-15 (PCM8, PCM16, IMA-ADPCM,
 * PSG duty on 8-13, noise on 14-15), start delays (PSG 1, PCM 3, ADPCM 11
 * samples), one-shot end (busy clears at the start of the last sample,
 * Hold keeps the last sample), the channel/mixer bit widths (16.8 after
 * volume, divider and pan; 20.8 mixer; master volume N/128/64; fraction
 * stripped; SOUNDBIAS added; clipped to the 10-bit 0..3FFh output), the
 * output selectors and Ch1/Ch3-to-mixer bits of SOUNDCNT, and both capture
 * units with channel addition and their two documented capture bugs. The
 * DS mixes at 1.04876 MHz and outputs 10 bits by PWM at 32.768 kHz; this
 * steps every channel per output sample at 32728.5 Hz (512 timer counts,
 * as the driver's timers count) and holds each sample, with no filter: the
 * DS has none before its PWM output (the speaker/amp response is not
 * modelled). The 10-bit result is sent as 16-bit PCM ((out - 200h) << 6). */
typedef struct {
    bool running; /* the channel is stepping */
    bool ending;  /* one-shot: last sample fetched, busy bit already cleared */
    u8 delay;     /* start delay samples left */
    u32 pos;      /* PCM8: byte, PCM16: halfword, ADPCM: nibble after the header */
    u32 acc;      /* timer counts since the last step */
    s32 sample;   /* current output, 16-bit range */
    s32 adpcmValue, adpcmIndex, loopValue, loopIndex;
    bool loopSaved;
    u32 lfsr, psgStep;
} Snd7Voice;

typedef struct {
    u32 acc, pos;
    bool was; /* bit 7 at the last sample */
} Snd7Capture;

static Snd7Voice s_voice[16];
static Snd7Capture s_cap[2];
static Snd7Stats s_stats;

static const s16 kAdpcmStep[89] = {
    7,     8,     9,     10,    11,    12,    13,    14,    16,    17,    19,    21,    23,    25,    28,
    31,    34,    37,    41,    45,    50,    55,    60,    66,    73,    80,    88,    97,    107,   118,
    130,   143,   157,   173,   190,   209,   230,   253,   279,   307,   337,   371,   408,   449,   494,
    544,   598,   658,   724,   796,   876,   963,   1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,
    2272,  2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,  5894,  6484,  7132,  7845,  8630,
    9493,  10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
static const s8 kAdpcmIndex[8] = {-1, -1, -1, -1, 2, 4, 6, 8};

static void voice_start(int ch, Snd7Voice *v, u32 cnt) {
    memset(v, 0, sizeof *v);
    v->running = true;
    v->lfsr = 0x7FFF;
    unsigned format = (cnt >> 29) & 3;
    v->delay = format == 3 ? 1 : format == 2 ? 11 : 3;
    if (format == 2) {
        const u8 *src = (const u8 *)(uintptr_t)SND7_HostRegs[ch * 4 + 1];
        if (src) {
            v->adpcmValue = (s16)(src[0] | (src[1] << 8));
            v->adpcmIndex = (src[2] & 0x7F) > 88 ? 88 : (src[2] & 0x7F);
        }
    }
}

/* One timer overflow. */
static void voice_step(int ch, Snd7Voice *v, u32 cnt) {
    if (v->ending) {
        /* End of the last sample period: Hold keeps the level. */
        v->running = false;
        v->ending = false;
        if (!(cnt & 0x8000)) v->sample = 0;
        return;
    }
    if (v->delay) {
        v->delay--;
        v->sample = 0;
        return;
    }
    unsigned format = (cnt >> 29) & 3;
    if (format == 3) {
        if (ch >= 14) {
            if (v->lfsr & 1) {
                v->lfsr = (v->lfsr >> 1) ^ 0x6000;
                v->sample = -0x7FFF;
            } else {
                v->lfsr >>= 1;
                v->sample = 0x7FFF;
            }
        } else if (ch >= 8) {
            unsigned duty = (cnt >> 24) & 7;
            v->psgStep = (v->psgStep + 1) & 7;
            v->sample = v->psgStep >= 7 - duty ? 0x7FFF : -0x7FFF;
        } else {
            v->sample = 0;
        }
        return;
    }
    const u8 *src = (const u8 *)(uintptr_t)SND7_HostRegs[ch * 4 + 1];
    u32 loopStartBytes = (u32)(SND7_HostRegs[ch * 4 + 2] >> 16) * 4u;
    u32 totalBytes = loopStartBytes + (SND7_HostRegs[ch * 4 + 3] & 0x3FFFFF) * 4u;
    unsigned repeat = (cnt >> 27) & 3;
    if (!src || totalBytes < 16) { /* GBATEK: under 4 words hangs silently */
        v->sample = 0;
        return;
    }
    u32 end, loopStart;
    switch (format) {
    case 0: end = totalBytes; loopStart = loopStartBytes; break;
    case 1: end = totalBytes / 2; loopStart = loopStartBytes / 2; break;
    default:
        end = (totalBytes - 4) * 2;
        loopStart = loopStartBytes > 4 ? (loopStartBytes - 4) * 2 : 0;
        break;
    }
    if (v->pos >= end) {
        v->pos = loopStart < end ? loopStart : 0;
        if (format == 2 && v->loopSaved) {
            v->adpcmValue = v->loopValue;
            v->adpcmIndex = v->loopIndex;
        }
    }
    switch (format) {
    case 0:
        v->sample = (s8)src[v->pos] * 256;
        break;
    case 1:
        v->sample = (s16)(src[v->pos * 2] | (src[v->pos * 2 + 1] << 8));
        break;
    default: {
        if (v->pos == loopStart && !v->loopSaved) {
            v->loopSaved = true;
            v->loopValue = v->adpcmValue;
            v->loopIndex = v->adpcmIndex;
        }
        unsigned nibble = (src[4 + (v->pos >> 1)] >> ((v->pos & 1) * 4)) & 15;
        s32 step = kAdpcmStep[v->adpcmIndex];
        s32 diff = step / 8;
        if (nibble & 1) diff += step / 4;
        if (nibble & 2) diff += step / 2;
        if (nibble & 4) diff += step;
        if (nibble & 8) {
            v->adpcmValue -= diff;
            if (v->adpcmValue < -0x7FFF) v->adpcmValue = -0x7FFF;
        } else {
            v->adpcmValue += diff;
            if (v->adpcmValue > 0x7FFF) v->adpcmValue = 0x7FFF;
        }
        v->adpcmIndex += kAdpcmIndex[nibble & 7];
        if (v->adpcmIndex < 0) v->adpcmIndex = 0;
        if (v->adpcmIndex > 88) v->adpcmIndex = 88;
        v->sample = v->adpcmValue;
        break;
    }
    }
    v->pos++;
    if (v->pos >= end && repeat != 1) {
        /* One-shot (or manual): the busy bit clears at the start of the
         * last sample period; the sample still plays to its end. */
        SND7_HostRegs[ch * 4] &= ~0x80000000u;
        v->ending = true;
    }
}

/* 16.8 capture value to the stored integer (GBATEK "Capture Clipping/Rounding"). */
static s32 cap_round(s32 v, unsigned fracBits) {
    s32 q = v >> fracBits; /* floor */
    if (v < 0 && (v & (1 << (fracBits - 1)))) q += 1; /* MSB of the fraction set: toward zero */
    return q;
}

static void capture_step(int x, s32 mixer168, s32 a168, s32 b168, bool aOn) {
    volatile u8 *cnt = &SND7_REG(u8, 0x4000508 + x);
    u8 c = *cnt;
    Snd7Capture *cap = &s_cap[x];
    bool start = (c & 0x80) && (!cap->was || (s_capRestart & (1u << x)));
    cap->was = (c & 0x80) != 0;
    s_capRestart &= (u8)~(1u << x);
    if (!(c & 0x80)) return;
    if (start) cap->pos = cap->acc = 0;
    u32 period = 0x10000u - SND7_REG(u16, 0x4000408 + (2 * x + 1) * 0x10); /* ch(b)'s timer */
    cap->acc += 512;
    if (cap->acc < period) return;
    cap->acc -= period;
    if (cap->acc >= period) cap->acc %= period;
    s32 v;
    if (c & 2) {
        /* Source ch(a), with the two capture bugs. */
        if (c & 1) {
            v = (aOn ? a168 : 0) + b168;
            v = (s32)(s16)((v >> 8) & 0xFFFF) * 256 + (v & 0xFF); /* overflow bug: AND FFFFh */
        } else {
            v = a168;
            if (a168 < 0 && b168 < 0) v = -0x8000 * 256; /* both-negative bug */
        }
    } else {
        v = mixer168;
        if (v > 0x7FFF * 256 + 255) v = 0x7FFF * 256 + 255;
        if (v < -0x8000 * 256) v = -0x8000 * 256;
    }
    u8 *dst = (u8 *)(uintptr_t)SND7_REG(u32, 0x4000510 + x * 8);
    u32 len = SND7_REG(u16, 0x4000514 + x * 8);
    u32 bytes = (len ? len : 1) * 4u;
    if (!dst) return;
    if (c & 8) {
        dst[cap->pos] = (u8)(s8)cap_round(v, 16);
        cap->pos += 1;
    } else {
        s32 q = cap_round(v, 8);
        dst[cap->pos] = (u8)q;
        dst[cap->pos + 1] = (u8)(q >> 8);
        cap->pos += 2;
    }
    if (cap->pos >= bytes) {
        cap->pos = 0;
        if (c & 4) *cnt = c & ~0x80; /* one-shot */
    }
}

/* ---- entry points (not renamed: see snd7_host.h) ---- */
static bool s_inited;

void SndDriver7_Init(void) {
    if (s_inited) return;
    s_inited = true;
    memset((void *)SND7_HostRegs, 0, sizeof SND7_HostRegs);
    memset(s_voice, 0, sizeof s_voice);
    memset(s_cap, 0, sizeof s_cap);
    s_alarms = NULL;
    s_clock = 0;
    /* The DS boots with the speakers on and SOUNDBIAS at 200h. */
    SND7_HostPowCnt2 = 1;
    SND7_REG(u16, 0x4000504) = 0x200;
    /* SND_Init + the start of SndThread (SND_main.c in the decomp). */
    SND_CommandInit();
    SND_ExChannelInit();
    SND_SeqInit();
    SND_AlarmInit();
    SND_Enable();
    SND_SetOutputSelector(0, 0, 0, 0);
    SND_SetMasterVolume(0x7F);
}

void SndDriver7_PxiFromArm9(u32 data) {
    if (s_arm7Recv) s_arm7Recv(PXI_FIFO_TAG_SOUND, data, FALSE);
}

/* One pass of the driver's sound thread for the 5.21 ms interval alarm
 * (SndThread in the decomp's SND_main.c, message 1 = update). */
void SndDriver7_Tick(void) {
    SND_UpdateExChannel();
    SND_CommandProc();
    SND_SeqMain(TRUE);
    SND_ExChannelMain(TRUE);
    SND_UpdateSharedWork();
    (void)SND_CalcRandom();
    s_stats.ticks++;
}

void SndDriver7_Render(s16 *out, unsigned frames, bool add) {
    static const u8 kDivShift[4] = {0, 1, 2, 4};
    u16 restart = s_restart;
    s_restart = 0;
    unsigned sounding = 0;
    for (int ch = 0; ch < 16; ++ch) {
        Snd7Voice *v = &s_voice[ch];
        u32 cnt = SND7_HostRegs[ch * 4];
        if (!(cnt & 0x80000000u)) {
            /* Stopped by the driver (a one-shot finishing on its own keeps
             * running to the end of its last sample: v->ending). */
            if (!v->ending) {
                if (v->running) v->sample = 0;
                v->running = false;
            }
            if (v->running) ++sounding;
            continue;
        }
        if (!v->running || v->ending || (restart & (1u << ch))) voice_start(ch, v, cnt);
        ++sounding;
    }
    if (sounding > s_stats.voicesMax) s_stats.voicesMax = sounding;

    for (unsigned f = 0; f < frames; ++f) {
        s_clock += 16; /* 1024 bus cycles per output sample */
        if (s_alarms) alarms_run();
        u16 soundcnt = SND7_REG(u16, 0x4000500);
        u8 cap0 = SND7_REG(u8, 0x4000508), cap1 = SND7_REG(u8, 0x4000509);
        s32 pre[16];       /* after volume and divider, 16.8 */
        s64 preFine[16];   /* 16.11, for panning */
        bool on[16];
        for (int ch = 0; ch < 16; ++ch) {
            Snd7Voice *v = &s_voice[ch];
            u32 cnt = SND7_HostRegs[ch * 4];
            if (v->running) {
                u32 period = 0x10000u - (SND7_HostRegs[ch * 4 + 2] & 0xFFFF);
                v->acc += 512;
                while (v->running && v->acc >= period) {
                    v->acc -= period;
                    voice_step(ch, v, cnt);
                }
            }
            on[ch] = v->running || v->sample != 0;
            s32 vol = cnt & 127;
            if (vol == 127) vol = 128;
            preFine[ch] = (s64)((v->sample * 16) >> kDivShift[(cnt >> 8) & 3]) * vol; /* 16.11 */
            pre[ch] = (s32)(preFine[ch] >> 3);
        }
        /* Channel addition: ch(b) into ch(a) when SNDCAPx bit0 and bit7. */
        bool add01 = (cap0 & 0x81) == 0x81, add23 = (cap1 & 0x81) == 0x81;
        bool b1ToMixer = !(soundcnt & 0x1000), b3ToMixer = !(soundcnt & 0x2000);
        s64 mixL = 0, mixR = 0, ch1L = 0, ch1R = 0, ch3L = 0, ch3R = 0;
        for (int ch = 0; ch < 16; ++ch) {
            if (!on[ch] && !(ch == 0 && add01) && !(ch == 2 && add23)) continue;
            s64 val = preFine[ch];
            if (ch == 0 && add01 && on[0] && b1ToMixer) val += preFine[1];
            if (ch == 2 && add23 && on[2] && b3ToMixer) val += preFine[3];
            s32 pan = (SND7_HostRegs[ch * 4] >> 16) & 127;
            if (pan == 127) pan = 128;
            s64 l = (val * (128 - pan)) >> 10; /* 16.18 -> 16.8, rounding down */
            s64 r = (val * pan) >> 10;
            if (ch == 1) { ch1L = l; ch1R = r; }
            if (ch == 3) { ch3L = l; ch3R = r; }
            if (ch == 1 && (add01 || !b1ToMixer)) continue;
            if (ch == 3 && (add23 || !b3ToMixer)) continue;
            mixL += l;
            mixR += r;
        }
        capture_step(0, (s32)(mixL > 0x7FFFFFF ? 0x7FFFFFF : mixL < -0x8000000 ? -0x8000000 : mixL), pre[0], pre[1],
                     on[0]);
        capture_step(1, (s32)(mixR > 0x7FFFFFF ? 0x7FFFFFF : mixR < -0x8000000 ? -0x8000000 : mixR), pre[2], pre[3],
                     on[2]);
        s64 selL, selR;
        switch ((soundcnt >> 8) & 3) {
        case 0: selL = mixL; break;
        case 1: selL = ch1L; break;
        case 2: selL = ch3L; break;
        default: selL = ch1L + ch3L; break;
        }
        switch ((soundcnt >> 10) & 3) {
        case 0: selR = mixR; break;
        case 1: selR = ch1R; break;
        case 2: selR = ch3R; break;
        default: selR = ch1R + ch3R; break;
        }
        s32 master = soundcnt & 127;
        if (master == 127) master = 128;
        if (!(soundcnt & 0x8000)) master = 0; /* Master Enable off: bias only */
        s32 bias = SND7_REG(u16, 0x4000504) & 0x3FF;
        s32 l10 = (s32)((selL * master) >> 21), r10 = (s32)((selR * master) >> 21); /* 14.0 */
        s32 lvl = (l10 < 0 ? -l10 : l10) << 6;
        if (lvl > s_stats.peak) s_stats.peak = lvl;
        l10 += bias;
        r10 += bias;
        if (l10 < 0 || l10 > 0x3FF || r10 < 0 || r10 > 0x3FF) s_stats.clipped++;
        l10 = l10 < 0 ? 0 : l10 > 0x3FF ? 0x3FF : l10;
        r10 = r10 < 0 ? 0 : r10 > 0x3FF ? 0x3FF : r10;
        s32 left = (l10 - 0x200) * 64, right = (r10 - 0x200) * 64;
        if (add) {
            left += out[f * 2];
            right += out[f * 2 + 1];
            left = left > 32767 ? 32767 : left < -32768 ? -32768 : left;
            right = right > 32767 ? 32767 : right < -32768 ? -32768 : right;
        }
        out[f * 2] = (s16)left;
        out[f * 2 + 1] = (s16)right;
    }
}

void SndDriver7_Stats(Snd7Stats *stats) {
    *stats = s_stats;
    memset(&s_stats, 0, sizeof s_stats);
}
