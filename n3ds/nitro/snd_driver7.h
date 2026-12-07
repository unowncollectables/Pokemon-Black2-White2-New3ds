/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Setting audio_driver (see snd_driver7.c). */
#ifndef PBW2_SND_DRIVER7_H
#define PBW2_SND_DRIVER7_H
#include <stdbool.h>

/* True when the game's sound runs on the original NitroSDK driver. */
bool SndDriver_IsOriginal(void);
/* audio.c, before the audio worker and the game thread start. */
void SndDriver_EnableOriginal(void);
void SndDriver_DisableOriginal(void);
#endif
