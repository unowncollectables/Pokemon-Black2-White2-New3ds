/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Interface between the original ARM7 sound driver host (snd7_host.c,
 * built with the decomp's ARM7 headers) and the port (snd_driver7.c,
 * built with the ARM9 headers and libctru). Plain C types only. */
#ifndef PBW2_SND7_HOST_H
#define PBW2_SND7_HOST_H
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t ticks, voicesMax, clipped;
    int32_t peak;
} Snd7Stats;

/* snd7_host.c: run on the audio worker only (Init before the game starts). */
void SndDriver7_Init(void);
void SndDriver7_Tick(void);
/* Mix `frames` stereo PCM16 frames at 32728.5 Hz; add = mix on top of out. */
void SndDriver7_Render(int16_t *out, unsigned frames, bool add);
void SndDriver7_Stats(Snd7Stats *stats);
/* Any thread: a word the ARM9 sound library sent through the PXI FIFO. */
void SndDriver7_PxiFromArm9(uint32_t data);

/* snd_driver7.c */
void SndDrvHost_Lock(void);
void SndDrvHost_Unlock(void);
uint8_t SndDrvHost_VolumeTable(int index);
void SndDrvHost_Note(const char *what);
/* A word the driver sends the ARM9 through the PXI FIFO (driver alarms). */
void SndDrvHost_PxiToArm9(uint32_t data);
#endif
