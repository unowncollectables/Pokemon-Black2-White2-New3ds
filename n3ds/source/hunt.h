/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include "pbw2_hunt.h"

void PbW2_HuntInit(void);
int PbW2_HuntTarget(void);
int PbW2_HuntStep(int species, int direction);
int PbW2_HuntGet(int sp, int *enc, int *streak, int *resets, int *shinies, int *mins);
int PbW2_HuntLastWild(u16 *species, int *shiny, u8 *level);
