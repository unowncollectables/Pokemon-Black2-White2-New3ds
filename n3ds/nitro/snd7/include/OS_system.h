/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PBW2_SND7_OS_SYSTEM_H
#define PBW2_SND7_OS_SYSTEM_H
#include "snd7_host_types.h"
OSIntrMode OS_DisableInterrupts(void);
OSIntrMode OS_RestoreInterrupts(OSIntrMode state);
void OS_SpinWait(u32 cycle);
#endif
