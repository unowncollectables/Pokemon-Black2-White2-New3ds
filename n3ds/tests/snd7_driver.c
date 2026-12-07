/* SPDX-License-Identifier: GPL-3.0-or-later */
/* test-snd7: the original ARM7 sound driver (nitro/snd7, setting
 * audio_driver = ORIGINAL) on its own. Command packets go in through the
 * PXI hook the way the ARM9 sound library sends them; the driver runs on
 * SndDriver7_Tick and the software DS mixer renders what it sets up.
 * Built with the driver's own headers (snd7_rename.h: SND_* is Snd7_SND_*). */
#include "nitro/SND_bank_shared.h"
#include "nitro/SND_command_shared.h"
#include "nitro/SND_work_shared.h"
#include "registers.h"
#include "snd7_host.h"
#include "snd7_host_bios.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* libctru (its 3ds.h types clash with the driver's nitro/types.h). */
int archiveMountSdmc(void);
void svcSleepThread(long long ns);

/* Host services snd_driver7.c gives the driver in the game. */
static u64 s_ticks;
extern u16 Arm9_CalcChannelVolume(int db) __asm__("SND_CalcChannelVolume"); /* lib/nitro snd_util.c */
void SndDrvHost_Lock(void) {}
void SndDrvHost_Unlock(void) {}
uint64_t SndDrvHost_DsTicks(void) { return s_ticks; }
uint8_t SndDrvHost_VolumeTable(int index) { return (uint8_t)(Arm9_CalcChannelVolume(index - 723) & 0xFF); }
static unsigned s_notes;
void SndDrvHost_Note(const char *what) { (void)what; ++s_notes; }
/* Words the driver sends the ARM9 (its alarms). */
static u32 s_reply[64];
static unsigned s_replies;
void SndDrvHost_PxiToArm9(uint32_t data) {
    if (s_replies < 64) s_reply[s_replies] = data;
    ++s_replies;
}

/* One PCM8 square wave (looped) and a PSG instrument, in DS file layout. */
static u32 s_arcWords[64];
static u32 s_bankWords[64];
static struct SNDSharedWork s_shared;
static struct SNDCommand s_cmd[4];
static s16 s_out[171 * 2];
/* SSEQ track: program 0, note 60 vel 127 for 48 ticks, program 1 (PSG),
 * note 69 for 48 ticks, end. */
static const u8 kSeq[] = {0x81, 0x00, 60, 127, 48, 0x81, 0x01, 69, 127, 48, 0xFF};

static void build_data(void) {
    struct SNDWaveArc *arc = (struct SNDWaveArc *)s_arcWords;
    arc->waveCount = 1;
    arc->waveOffsets[0] = 0x40; /* relative to the archive, as in a SWAR */
    struct SNDWaveData *wave = (struct SNDWaveData *)((u8 *)arc + 0x40);
    wave->param.format = 0; /* PCM8 */
    wave->param.loopEnabled = 1;
    wave->param.samplerate = 16384;
    wave->param.timer = 1023; /* 16756991 / 16384 */
    wave->param.loopStart = 0;
    wave->param.loopLength = 8; /* words: 32 samples */
    for (int i = 0; i < 32; ++i) wave->sampleData[i] = (u8)(i < 16 ? 100 : -100);

    struct SNDBankData *bank = (struct SNDBankData *)s_bankWords;
    bank->waveArcLinks[0].waveArc = arc;
    bank->instCount = 2;
    struct SNDInstParam *pcm = (struct SNDInstParam *)((u8 *)bank + 0x60);
    struct SNDInstParam *psg = (struct SNDInstParam *)((u8 *)bank + 0x70);
    bank->instOffsets[0] = (0x60u << 8) | SND_INST_PCM;
    bank->instOffsets[1] = (0x70u << 8) | SND_INST_PSG;
    *pcm = (struct SNDInstParam){{0, 0}, 60, 127, 127, 127, 100, 64};
    *psg = (struct SNDInstParam){{3, 0}, 69, 127, 127, 127, 100, 64}; /* duty 3 */
}

static void send(struct SNDCommand *first) {
    SndDriver7_PxiFromArm9((u32)(uintptr_t)first);
}

static int busy_channel(void) {
    for (int ch = 0; ch < 16; ++ch)
        if (SND7_HostRegs[ch * 4] & 0x80000000u) return ch;
    return -1;
}

/* One driver tick and its 170 or 171 output frames. Returns the peak. */
static s32 step(void) {
    static unsigned n;
    s_ticks += 16756991 / 2 / 192 * 64 / 64; /* about one 5.2 ms interval in 33 MHz/64 ticks */
    SndDriver7_Tick();
    unsigned frames = 170 + (n++ & 1);
    memset(s_out, 0, sizeof s_out);
    SndDriver7_Render(s_out, frames, false);
    s32 peak = 0;
    for (unsigned i = 0; i < frames * 2; ++i) {
        s32 v = s_out[i] < 0 ? -s_out[i] : s_out[i];
        if (v > peak) peak = v;
    }
    return peak;
}

static const char *check_driver(void) {
    build_data();
    SndDriver7_Init();

    /* SND_Init on the ARM9 sends the shared work first. */
    memset(s_cmd, 0, sizeof s_cmd);
    s_cmd[0].id = SND_CMD_SET_SHARED_WORK;
    s_cmd[0].arg[0] = (u32)(uintptr_t)&s_shared;
    send(&s_cmd[0]);
    step();
    if (s_shared.finishedCommandTag != 1) return "command list at a 3DS .bss address is run (finished tag)";

    /* Start the sequence on player 0 with the bank. */
    s_cmd[1].id = SND_CMD_START_SEQ;
    s_cmd[1].arg[0] = 0;
    s_cmd[1].arg[1] = (u32)(uintptr_t)kSeq;
    s_cmd[1].arg[2] = 0;
    s_cmd[1].arg[3] = (u32)(uintptr_t)s_bankWords;
    send(&s_cmd[1]);
    s32 peak = 0;
    for (int i = 0; i < 4; ++i) {
        s32 p = step();
        if (p > peak) peak = p;
    }
    if (s_shared.finishedCommandTag != 2) return "start-sequence command is run";
    if (!(s_shared.playerStatus & 1)) return "player 0 reports playing";
    int ch = busy_channel();
    if (ch < 0) return "first note keys a channel";
    if (ch >= 8 && ch < 16 && ch != 4 && ((SND7_HostRegs[ch * 4] >> 29) & 3) == 3) return "PCM note on a PSG channel";
    if (((SND7_HostRegs[ch * 4] >> 29) & 3) != 0) return "PCM8 format in the channel register";
    u32 timer = 0x10000u - (SND7_HostRegs[ch * 4 + 2] & 0xFFFF);
    if (timer < 1020 || timer > 1026) return "root key plays at the wave's own timer";
    if (peak < 2000) return "PCM8 note is audible in the mix";

    /* Second half: the PSG note on a PSG channel (8-13), square output. */
    int psgCh = -1;
    for (int i = 0; i < 400 && psgCh < 0; ++i) {
        step();
        for (int c = 8; c < 14; ++c)
            if ((SND7_HostRegs[c * 4] & 0x80000000u) && ((SND7_HostRegs[c * 4] >> 29) & 3) == 3) psgCh = c;
    }
    if (psgCh < 0) return "PSG instrument keys a PSG channel";
    if (((SND7_HostRegs[psgCh * 4] >> 24) & 7) != 3) return "PSG duty from the instrument";
    peak = step();
    if (peak < 2000) return "PSG note is audible in the mix";

    /* Both notes end, release, and the sequence finishes. */
    for (int i = 0; i < 2000 && (s_shared.playerStatus & 1); ++i) step();
    int releaseTicks = 0;
    while (releaseTicks < 3000 && busy_channel() >= 0) step(), ++releaseTicks;
    if (s_shared.playerStatus & 1) return "sequence finishes at its end command";
    if (busy_channel() >= 0) {
        static char why[96];
        snprintf(why, sizeof why, "released channels stop (channel %d cnt %08lx)", busy_channel(),
                 (unsigned long)SND7_HostRegs[busy_channel() * 4]);
        return why;
    }
    if (step() != 0) return "silence after the sequence";
    return NULL;
}


/* ---- round 2 ---- */
static struct SNDCommand s_pool[64];
static unsigned s_poolNext;

/* One command packet through the PXI hook, run on the next driver tick. */
static void cmd(s32 id, u32 a0, u32 a1, u32 a2, u32 a3) {
    struct SNDCommand *c = &s_pool[s_poolNext++ % 64];
    memset(c, 0, sizeof *c);
    c->id = id;
    c->arg[0] = a0, c->arg[1] = a1, c->arg[2] = a2, c->arg[3] = a3;
    send(c);
}

static void render(unsigned frames) {
    memset(s_out, 0, sizeof s_out);
    SndDriver7_Render(s_out, frames, false);
}

/* (5) The BIOS tables: known entries (GBATEK range, DeSmuME's HLE BIOS). */
static const char *check_tables(void) {
    static const struct { int i; u16 v; } pitch[] = {
        {0, 0x0000}, {1, 0x003B}, {2, 0x0076}, {3, 0x00B2}, {100, 0x182E}, {384, 0x6A0A}, {767, 0xFF8A}};
    for (unsigned k = 0; k < sizeof pitch / sizeof pitch[0]; ++k)
        if (SND7_BiosPitchTable[pitch[k].i] != pitch[k].v) return "BIOS pitch table entry";
    for (int i = 1; i < 768; ++i)
        if (SND7_BiosPitchTable[i] <= SND7_BiosPitchTable[i - 1]) return "BIOS pitch table rises";
    static const struct { int i; u8 v; } vol[] = {{0, 0}, {100, 2}, {300, 16}, {500, 39}, {600, 124}, {700, 98}, {723, 127}};
    for (unsigned k = 0; k < sizeof vol / sizeof vol[0]; ++k)
        if (SndDrvHost_VolumeTable(vol[k].i) != vol[k].v) return "BIOS volume table entry";
    return NULL;
}

static s16 *s_pcm16;

/* A looped PCM16 wave of one value on channel ch, one step per output sample. */
static void play_const(int ch, s16 value, int pan, int volume) {
    for (int i = 0; i < 16; ++i) s_pcm16[i] = value;
    cmd(SND_CMD_SETUP_CHANNEL_PCM, (512u << 16) | (u32)ch, (u32)(uintptr_t)s_pcm16,
        ((u32)volume << 24) | 4u /* words after the loop start */, (1u << 26) | (1u << 24) | ((u32)pan << 16) | 4u);
    cmd(SND_CMD_START_TIMER, 1u << ch, 0, 0, 0);
}

/* (4) Output stage: GBATEK's bit widths, master volume, bias, 10-bit clip. */
static const char *check_output_stage(void) {
    s_pcm16 = malloc(64);
    if (!s_pcm16) return "test memory";
    cmd(SND_CMD_LOCK_CHANNEL, 0x30, 0, 0, 0); /* channels 4 and 5, as wave out would */
    step();
    play_const(4, 0x4000, 0, 127);
    step();
    render(16);
    if (s_out[15 * 2] != 16384 || s_out[15 * 2 + 1] != 0) return "full left PCM16 0x4000 is 16384 left, 0 right";
    for (int i = 0; i < 16; ++i) s_pcm16[i] = 0x403F; /* below one 10-bit step more */
    render(4);
    if (s_out[3 * 2] != 16384) return "output is 10-bit (steps of 64)";
    for (int i = 0; i < 16; ++i) s_pcm16[i] = 0x4040;
    render(4);
    if (s_out[3 * 2] != 16384 + 64) return "one 10-bit step up";
    cmd(SND_CMD_MASTER_VOLUME, 64, 0, 0, 0);
    step();
    render(4);
    if (s_out[3 * 2] != 8192) return "master volume N/128";
    cmd(SND_CMD_MASTER_VOLUME, 127, 0, 0, 0);
    play_const(5, 0x7FFF, 0, 127);
    for (int i = 0; i < 16; ++i) s_pcm16[i] = 0x7FFF;
    step();
    render(16);
    if (s_out[15 * 2] != 32704) return "sum past 1FFh clips to the 10-bit top (32704)";
    cmd(SND_CMD_STOP_TIMER, 0x30, 0, 0, 0);
    step();
    render(8);
    if (s_out[7 * 2] != 0 || s_out[7 * 2 + 1] != 0) return "silence at bias 200h is 0";
    SND7_REG(u16, 0x4000504) = 0x180;
    render(2);
    if (s_out[1 * 2] != -8192) return "SOUNDBIAS shifts the output";
    SND7_REG(u16, 0x4000504) = 0x200;
    return NULL;
}

/* (2) Capture: left mixer into memory; channel addition; one-shot. */
static const char *check_capture(void) {
    s16 *buf = malloc(64);
    if (!buf) return "test memory";
    memset(buf, 0, 64);
    play_const(4, 0x4000, 0, 127); /* left mixer = 4000h.00 */
    cmd(SND_CMD_CHANNEL_TIMER, 1u << 1, 512, 0, 0); /* channel 1's timer paces capture 0 */
    /* capture 0, PCM16, loop, source mixer, no addition; 16 words */
    cmd(SND_CMD_SETUP_CAPTURE, (u32)(uintptr_t)buf, 16, (0u << 31) | (0u << 30) | (1u << 29), 0);
    cmd(SND_CMD_START_TIMER, 0, 1, 0, 0);
    step();
    render(64);
    if (buf[5] != 0x4000 || buf[20] != 0x4000) return "capture 0 stores the left mixer (PCM16, looped)";
    if (!(SND7_REG(u8, 0x4000508) & 0x80)) return "looped capture keeps running";
    /* PCM8, one-shot */
    memset(buf, 0, 64);
    cmd(SND_CMD_SETUP_CAPTURE, (u32)(uintptr_t)buf, 1, (1u << 30), 0);
    cmd(SND_CMD_START_TIMER, 0, 1, 0, 0);
    step();
    render(16);
    if (((s8 *)buf)[0] != 0x40 || ((s8 *)buf)[3] != 0x40) return "PCM8 capture stores the high byte";
    if (SND7_REG(u8, 0x4000508) & 0x80) return "one-shot capture stops at its length";
    cmd(SND_CMD_STOP_TIMER, 1u << 4, 1, 0, 0);
    /* Addition: channel 1 into channel 0 (off), so channel 1 is muted. */
    play_const(1, 0x2000, 0, 127);
    step();
    render(8);
    if (s_out[7 * 2] != 0x2000) return "channel 1 alone reaches the mixer";
    cmd(SND_CMD_SETUP_CAPTURE, (u32)(uintptr_t)buf, 16, (1u << 29) | (1u << 27), 0); /* add ch1 to ch0 */
    cmd(SND_CMD_START_TIMER, 0, 1, 0, 0);
    step();
    render(8);
    if (s_out[7 * 2] != 0) return "added channel 1 is muted while channel 0 is off";
    cmd(SND_CMD_STOP_TIMER, 1u << 1, 1, 0, 0);
    step();
    free(buf);
    return NULL;
}

/* (2) Driver alarms: fire at their sample position, reply to the ARM9. */
static const char *check_alarms(void) {
    s_replies = 0;
    cmd(SND_CMD_SETUP_ALARM, 0, 1600, 0, 5); /* one-shot, 1600 OS ticks = 100 samples */
    cmd(SND_CMD_START_TIMER, 0, 0, 1, 0);
    SndDriver7_Tick();
    render(90);
    if (s_replies) return "alarm waits for its tick";
    render(20);
    if (s_replies != 1 || s_reply[0] != (0u | (5u << 8))) return "alarm fires once with its index and id";
    s_replies = 0;
    cmd(SND_CMD_SETUP_ALARM, 1, 0, 1600, 9); /* periodic, every 100 samples */
    cmd(SND_CMD_START_TIMER, 0, 0, 2, 0);
    SndDriver7_Tick();
    for (int i = 0; i < 10; ++i) render(100);
    if (s_replies < 9 || s_replies > 11 || s_reply[0] != (1u | (9u << 8))) return "periodic alarm repeats";
    cmd(SND_CMD_STOP_TIMER, 0, 0, 2, 0);
    SndDriver7_Tick();
    unsigned n = s_replies;
    render(170);
    render(170);
    if (s_replies != n) return "stopped alarm is silent";
    return NULL;
}

static int busy_mask(void) {
    int m = 0;
    for (int ch = 0; ch < 16; ++ch)
        if (SND7_HostRegs[ch * 4] & 0x80000000u) m |= 1 << ch;
    return m;
}

/* (3) Locked channels (wave out / cries) are never taken by sequences. */
static const char *check_lock(void) {
    cmd(SND_CMD_LOCK_CHANNEL, 0xFFFF & ~(1u << 7), 0, 0, 0);
    cmd(SND_CMD_START_SEQ, 1, (u32)(uintptr_t)kSeq, 0, (u32)(uintptr_t)s_bankWords);
    int seen = 0;
    for (int i = 0; i < 600; ++i) {
        step();
        seen |= busy_mask();
    }
    if (seen & ~(1 << 7)) return "sequence keeps off locked channels";
    if (!(seen & (1 << 7))) return "sequence plays on the one unlocked channel";
    cmd(SND_CMD_UNLOCK_CHANNEL, 0xFFFF, 0, 0, 0);
    step();
    return NULL;
}

/* (1) A wave archive loaded wave by wave: absolute wave addresses in its
 * table (NitroSystem's LoadSingleWave), unloaded waves 0. */
static u32 s_bank2Words[64];
static u32 s_arc2Words[32];
static const char *check_single_load(void) {
    struct SNDWaveData *wave = malloc(sizeof(struct SNDWaveData) + 32);
    if (!wave) return "test memory";
    if ((uintptr_t)wave < 0x02000000u) return "test heap is above the DS main-memory base";
    wave->param.format = 0;
    wave->param.loopEnabled = 1;
    wave->param.samplerate = 16384;
    wave->param.timer = 1023;
    wave->param.loopStart = 0;
    wave->param.loopLength = 8;
    for (int i = 0; i < 32; ++i) wave->sampleData[i] = (u8)(i < 16 ? 100 : -100);
    struct SNDWaveArc *arc = (struct SNDWaveArc *)s_arc2Words;
    arc->waveCount = 2;
    arc->waveOffsets[0] = (u32)(uintptr_t)wave; /* loaded */
    arc->waveOffsets[1] = 0;                    /* not loaded */
    struct SNDBankData *bank = (struct SNDBankData *)s_bank2Words;
    bank->waveArcLinks[0].waveArc = arc;
    bank->instCount = 2;
    struct SNDInstParam *i0 = (struct SNDInstParam *)((u8 *)bank + 0x60);
    struct SNDInstParam *i1 = (struct SNDInstParam *)((u8 *)bank + 0x70);
    bank->instOffsets[0] = (0x60u << 8) | SND_INST_PCM;
    bank->instOffsets[1] = (0x70u << 8) | SND_INST_PCM;
    *i0 = (struct SNDInstParam){{0, 0}, 60, 127, 127, 127, 100, 64};
    *i1 = (struct SNDInstParam){{1, 0}, 60, 127, 127, 127, 100, 64};
    static const u8 seq[] = {0x81, 0x01, 60, 127, 48, 0x81, 0x00, 60, 127, 48, 0xFF};
    cmd(SND_CMD_START_SEQ, 2, (u32)(uintptr_t)seq, 0, (u32)(uintptr_t)s_bank2Words);
    s32 firstPeak = 0, secondPeak = 0;
    for (int i = 0; i < 40; ++i) {
        s32 p = step();
        if (p > firstPeak) firstPeak = p;
    }
    if (firstPeak) return "a wave not loaded plays nothing (and nothing breaks)";
    for (int i = 0; i < 120; ++i) {
        s32 p = step();
        if (p > secondPeak) secondPeak = p;
    }
    if (secondPeak < 2000) return "a wave at its own address plays";
    for (int i = 0; i < 3000 && busy_mask(); ++i) step();
    free(wave);
    return NULL;
}

int main(void) {
    archiveMountSdmc();
    const char *failure = check_tables();
    if (!failure) failure = check_driver();
    if (!failure) failure = check_output_stage();
    if (!failure) failure = check_capture();
    if (!failure) failure = check_alarms();
    if (!failure) failure = check_lock();
    if (!failure) failure = check_single_load();
    FILE *out = fopen("sdmc:/snd7-driver-test.txt", "w");
    if (out) {
        fprintf(out, "%s\n", failure ? failure : "PASS");
        fclose(out);
    }
    for (;;) svcSleepThread(1000000000ll);
}
