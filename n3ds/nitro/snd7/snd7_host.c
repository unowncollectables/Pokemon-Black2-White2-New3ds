/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host side of the original ARM7 sound driver (setting audio_driver =
 * ORIGINAL). The driver itself is the NitroSDK ARM7 sound code as
 * decompiled by pret/pokediamond (src/ beside this file, see
 * THIRD_PARTY.md); every one of its global names gets an Snd7_ prefix
 * from snd7_rename.h so it links beside the ARM9 NitroSDK sound library.
 *
 * This file stands in for the parts of the DS the driver touches:
 *  - the OS calls it makes (message queue for PXI packets, ticks; its
 *    alarms are not used by this game and are logged once if they are),
 *  - the PXI FIFO between the ARM9 sound library and the driver,
 *  - the two ARM7 BIOS sound tables (volume from the ARM9 copy of the same
 *    table, pitch computed),
 *  - the DS sound hardware: 16 channels of register state that a software
 *    mixer reads the way the DS mixer does (PCM8/PCM16/IMA-ADPCM, PSG
 *    square waves on 8-13, noise on 14-15, timer stepping at 16.76 MHz,
 *    7-bit volume, data shift, 7-bit pan, master volume, 16-bit clamp),
 *    rendered at 32728.5 Hz (one output sample per 512 timer counts).
 *
 * Only the audio worker thread runs the driver and the mixer; the game
 * thread only posts PXI words into the message queue (locked). */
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

#include <math.h>
#include <string.h>

#include "snd7_host.h"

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

/* ---- OS ---- */
OSIntrMode OS_DisableInterrupts(void) { return 0; }
OSIntrMode OS_RestoreInterrupts(OSIntrMode state) { return state; }
void OS_SpinWait(u32 cycle) { (void)cycle; }
OSTick OS_GetTick(void) { return SndDrvHost_DsTicks(); }

void OS_CreateAlarm(OSAlarm *alarm) { memset(alarm, 0, sizeof *alarm); }
void OS_CancelAlarm(OSAlarm *alarm) { (void)alarm; }
void OS_SetAlarm(OSAlarm *alarm, OSTick tick, OSAlarmHandler handler, void *arg) {
    (void)alarm, (void)tick, (void)handler, (void)arg;
    SndDrvHost_Note("driver alarm requested (not used by this game; ignored)");
}
void OS_SetPeriodicAlarm(OSAlarm *alarm, OSTick start, OSTick period, OSAlarmHandler handler, void *arg) {
    OS_SetAlarm(alarm, start + period, handler, arg);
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
    (void)fifotag, (void)data, (void)err;
    /* Only driver alarms reply to the ARM9, and they are not used. */
    SndDrvHost_Note("driver reply to the ARM9 (alarm) dropped");
    return 0;
}

/* ---- BIOS ---- */
static u16 s_pitchTable[768];

u8 SVC_GetVolumeTable(int idx) { return SndDrvHost_VolumeTable(idx); }
u16 SVC_GetPitchTable(int idx) { return s_pitchTable[idx < 0 ? 0 : idx > 767 ? 767 : idx]; }
void SVC_SoundBiasSet(int step) { (void)step; }
void SVC_SoundBiasReset(int step) { (void)step; }

/* ---- mixer state ---- */
typedef struct {
    bool running;
    u32 pos;      /* PCM8: byte, PCM16: halfword, ADPCM: nibble after the header */
    u32 acc;      /* timer counts since the last sample step */
    s32 sample;   /* current output of the channel, 16-bit range */
    s32 adpcmValue, adpcmIndex, loopValue, loopIndex;
    bool loopSaved;
    u32 lfsr, psgStep;
} Snd7Voice;

static Snd7Voice s_voice[16];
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
    if (((cnt >> 29) & 3) == 2) {
        const u8 *src = (const u8 *)(uintptr_t)SND7_HostRegs[ch * 4 + 1];
        if (src) {
            v->adpcmValue = (s16)(src[0] | (src[1] << 8));
            v->adpcmIndex = src[2] > 88 ? 88 : src[2];
        }
    }
}

static void voice_stop(int ch, Snd7Voice *v) {
    v->running = false;
    v->sample = 0;
    SND7_HostRegs[ch * 4] &= ~0x80000000u; /* the busy bit the driver polls */
}

/* One timer overflow: fetch the next sample. Returns false at a one-shot end. */
static bool voice_step(int ch, Snd7Voice *v, u32 cnt) {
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
        return true;
    }
    const u8 *src = (const u8 *)(uintptr_t)SND7_HostRegs[ch * 4 + 1];
    u32 loopStartBytes = (u32)(SND7_HostRegs[ch * 4 + 2] >> 16) * 4u;
    u32 totalBytes = loopStartBytes + (SND7_HostRegs[ch * 4 + 3] & 0x3FFFFF) * 4u;
    unsigned repeat = (cnt >> 27) & 3;
    if (!src) return false;
    u32 end, loopStart;
    switch (format) {
    case 0: end = totalBytes; loopStart = loopStartBytes; break;
    case 1: end = totalBytes / 2; loopStart = loopStartBytes / 2; break;
    default:
        end = totalBytes > 4 ? (totalBytes - 4) * 2 : 0;
        loopStart = loopStartBytes > 4 ? (loopStartBytes - 4) * 2 : 0;
        break;
    }
    if (v->pos >= end) {
        if (repeat != 1 || loopStart >= end) return false;
        v->pos = loopStart;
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
    return true;
}

/* ---- entry points (not renamed: see snd7_host.h) ---- */
static bool s_inited;

void SndDriver7_Init(void) {
    if (s_inited) return;
    s_inited = true;
    for (int i = 0; i < 768; ++i) {
        double v = 65536.0 * pow(2.0, (double)i / 768.0) - 65536.0;
        s_pitchTable[i] = (u16)(v + 0.5);
    }
    memset((void *)SND7_HostRegs, 0, sizeof SND7_HostRegs);
    memset(s_voice, 0, sizeof s_voice);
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
    u32 master = ((volatile u8 *)SND7_HostRegs)[0x100];
    bool enabled = (((volatile u8 *)SND7_HostRegs)[0x101] & 0x80) != 0;
    u16 restart = s_restart;
    s_restart = 0;
    if (master == 127) master = 128;
    unsigned sounding = 0;
    u32 cnts[16];
    for (int ch = 0; ch < 16; ++ch) {
        Snd7Voice *v = &s_voice[ch];
        u32 cnt = SND7_HostRegs[ch * 4];
        cnts[ch] = cnt;
        if (!(cnt & 0x80000000u)) {
            v->running = false;
            v->sample = 0;
            continue;
        }
        if (!v->running || (restart & (1u << ch))) voice_start(ch, v, cnt);
        ++sounding;
    }
    if (sounding > s_stats.voicesMax) s_stats.voicesMax = sounding;
    for (unsigned f = 0; f < frames; ++f) {
        s32 left = 0, right = 0;
        for (int ch = 0; ch < 16; ++ch) {
            Snd7Voice *v = &s_voice[ch];
            if (!v->running) continue;
            u32 cnt = cnts[ch];
            u32 period = 0x10000u - ((SND7_HostRegs[ch * 4 + 2]) & 0xFFFF);
            v->acc += 512;
            while (v->acc >= period) {
                v->acc -= period;
                if (!voice_step(ch, v, cnt)) {
                    voice_stop(ch, v);
                    break;
                }
            }
            if (!v->running) continue;
            static const u8 kShift[4] = {0, 1, 2, 4};
            s32 vol = cnt & 127, pan = (cnt >> 16) & 127;
            if (vol == 127) vol = 128;
            if (pan == 127) pan = 128;
            s32 data = (v->sample >> kShift[(cnt >> 8) & 3]) * vol >> 7;
            left += data * (128 - pan) >> 7;
            right += data * pan >> 7;
        }
        if (!enabled) left = right = 0;
        left = left * (s32)master >> 7;
        right = right * (s32)master >> 7;
        if (left > s_stats.peak) s_stats.peak = left;
        if (-left > s_stats.peak) s_stats.peak = -left;
        if (add) {
            left += out[f * 2];
            right += out[f * 2 + 1];
        }
        if (left > 32767 || left < -32768 || right > 32767 || right < -32768) s_stats.clipped++;
        out[f * 2] = (s16)(left > 32767 ? 32767 : left < -32768 ? -32768 : left);
        out[f * 2 + 1] = (s16)(right > 32767 ? 32767 : right < -32768 ? -32768 : right);
    }
}

void SndDriver7_Stats(Snd7Stats *stats) {
    *stats = s_stats;
    memset(&s_stats, 0, sizeof s_stats);
}
