/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PBW2_SND7_SYSCALL_H
#define PBW2_SND7_SYSCALL_H
#include "nitro/types.h"
/* The ARM7 BIOS sound tables; host versions in snd_driver7.c. */
u8 SVC_GetVolumeTable(int idx);
u16 SVC_GetPitchTable(int idx);
void SVC_SoundBiasSet(int step);
void SVC_SoundBiasReset(int step);
#endif
