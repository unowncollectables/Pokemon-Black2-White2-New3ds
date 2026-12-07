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

#include <stdio.h>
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

int main(void) {
    archiveMountSdmc();
    const char *failure = check_driver();
    FILE *out = fopen("sdmc:/snd7-driver-test.txt", "w");
    if (out) {
        fprintf(out, "%s\n", failure ? failure : "PASS");
        fclose(out);
    }
    for (;;) svcSleepThread(1000000000ll);
}
