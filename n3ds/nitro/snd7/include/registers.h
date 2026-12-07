/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host replacement for the decomp's ARM7 registers.h: the DS sound
 * registers (0x04000400-0x0400051F) are a plain array that the port's
 * software mixer (snd_driver7.c) reads, the way the DS mixer reads them. */
#ifndef PBW2_SND7_REGISTERS_H
#define PBW2_SND7_REGISTERS_H
#include "nitro/types.h"
extern volatile u32 SND7_HostRegs[0x120 / 4];
extern volatile u32 SND7_HostPowCnt2;
#define SND7_REG(type, addr) (*(volatile type *)((volatile u8 *)SND7_HostRegs + ((addr) - 0x4000400)))
#define reg_POWCNT2 SND7_HostPowCnt2
#define reg_SOUNDCNT_VOL SND7_REG(u8, 0x4000500)
#define reg_SOUNDCNT_MIX SND7_REG(u8, 0x4000501)
#define reg_SOUNDxCNT_VOL(x) SND7_REG(u8, 0x4000400 + ((int)(x) * 0x10))
#define reg_SOUNDxCNT_VOLS(x) SND7_REG(u16, 0x4000400 + ((int)(x) * 0x10))
#define reg_SOUNDxCNT_PAN(x) SND7_REG(u8, 0x4000402 + ((int)(x) * 0x10))
#define reg_SOUNDxCNT_STAT(x) SND7_REG(u8, 0x4000403 + ((int)(x) * 0x10))
#define reg_SOUNDxCNT(x) SND7_REG(u32, 0x4000400 + ((int)(x)) * 0x10)
/* Only SND_SetupChannel* write CNT through the offset form: each write is a
 * new note setup, which the mixer must restart from the sample start even
 * when the start bit was already set (a note retriggered within one tick). */
volatile u32 *SND7_HostSetupReg(int off);
#define reg_SOUNDoffCNT(off) (*SND7_HostSetupReg((int)(off)))
#define reg_SOUNDxSAD(x) SND7_REG(u32, 0x4000404 + ((int)(x)) * 0x10)
#define reg_SOUNDoffSAD(off) SND7_REG(u32, 0x4000404 + (int)(off))
#define reg_SOUNDxTMR(x) SND7_REG(u16, 0x4000408 + ((int)(x)) * 0x10)
#define reg_SOUNDoffTMR(off) SND7_REG(u16, 0x4000408 + (int)(off))
#define reg_SOUNDxPNT(x) SND7_REG(u16, 0x400040A + ((int)(x)) * 0x10)
#define reg_SOUNDoffPNT(off) SND7_REG(u16, 0x400040A + (int)(off))
#define reg_SOUNDxLEN(x) SND7_REG(u32, 0x400040C + ((int)(x)) * 0x10)
#define reg_SOUNDoffLEN(off) SND7_REG(u32, 0x400040C + (int)(off))
/* SND_SetupCapture's address write: a new capture setup, which restarts the
 * capture unit at its address even if it was already running. */
volatile u32 *SND7_HostCaptureSetupReg(int off);
#define reg_SNDCAPoffDAD_SETUP(off) (*SND7_HostCaptureSetupReg((int)(off)))
#define reg_SNDCAPxCNT(x) SND7_REG(u8, 0x4000508 + ((int)(x)))
#define reg_SNDCAP0DAD SND7_REG(u32, 0x4000510)
#define reg_SNDCAP0LEN SND7_REG(u16, 0x4000514)
#define reg_SNDCAP1DAD SND7_REG(u32, 0x4000518)
#define reg_SNDCAP1LEN SND7_REG(u16, 0x400051C)
#endif
