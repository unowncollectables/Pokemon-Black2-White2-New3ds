/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host-side stand-ins for the ARM7 OS/PXI types the vendored sound driver
 * (pret/pokediamond arm7/lib, see THIRD_PARTY.md) needs. Not decomp code:
 * the driver only uses these as opaque handles, and n3ds/nitro/snd_driver7.c
 * implements the functions behind them. */
#ifndef PBW2_SND7_HOST_TYPES_H
#define PBW2_SND7_HOST_TYPES_H
#include "nitro/types.h"

/* 4-byte aligned like the DS compiler laid it out, so SNDWork keeps its DS size (0x1180). */
typedef u64 OSTick __attribute__((aligned(4)));
typedef u32 OSIntrMode;
typedef void *OSMessage;
typedef struct OSMessageQueue {
    OSMessage *msgArray;
    s32 msgCount, firstIndex, usedCount;
} OSMessageQueue;
typedef void (*OSAlarmHandler)(void *);
typedef struct OSiAlarm {
    OSAlarmHandler handler;
    void *arg;
    u32 tag;
    OSTick fire;
    struct OSiAlarm *prev, *next;
    OSTick period, start;
} OSAlarm;
typedef s32 PXIFifoTag;
typedef void (*PXIFifoCallback)(PXIFifoTag tag, u32 data, BOOL err);
#define PXI_FIFO_TAG_SOUND 7
/* The driver uses HW_MAIN_MEM twice: SND_command.c takes a PXI word at or
 * above it as a command-list pointer, and SND_bank.c takes a wave offset
 * below it as relative to its wave archive. On the 3DS the ARM9 command
 * lists are in the .bss (from 0x00100000) while wave archives are on the
 * heap (0x08000000 and up) and the largest one is 2.5 MB, so the command
 * unit is built with SND7_HW_MAIN_MEM=0x00100000 (Makefile) and every other
 * unit keeps the DS value. */
#ifdef SND7_HW_MAIN_MEM
#define HW_MAIN_MEM SND7_HW_MAIN_MEM
#else
#define HW_MAIN_MEM 0x02000000
#endif
/* SND_command.c masks a PCM channel's address to the DS's 27 address bits;
 * 3DS heap addresses need all 32 (local change in that file). */
#define SND7_ADDR_MASK 0xFFFFFFFFu
#define OS_SYSTEM_CLOCK 33513982
#define OS_MilliSecondsToTicks(msec) ((OSTick)(((OS_SYSTEM_CLOCK / 1000) * (u64)(msec)) / 64))
#endif
