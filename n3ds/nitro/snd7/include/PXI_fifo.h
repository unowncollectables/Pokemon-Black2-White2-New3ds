/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PBW2_SND7_PXI_FIFO_H
#define PBW2_SND7_PXI_FIFO_H
#include "snd7_host_types.h"
s32 PXI_SendWordByFifo(s32 fifotag, u32 data, BOOL err);
void PXI_SetFifoRecvCallback(s32 fifotag, PXIFifoCallback callback);
#endif
