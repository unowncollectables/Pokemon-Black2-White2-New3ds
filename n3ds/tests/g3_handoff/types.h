/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host stand-in for include/types.h (tests/g3_handoff.c): the game's
 * u32 is a 32-bit unsigned long on the ARM11; here it is uint32_t. */
#ifndef POKEBW2_TYPES_H
#define POKEBW2_TYPES_H
#include "3ds.h"
typedef float f32;
typedef double f64;
typedef u32 uptr;
typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define NELEMS(array) (sizeof(array) / sizeof((array)[0]))
#define ATTRIBUTE_ALIGN(num) __attribute__((aligned(num)))
extern u8 pbw2_io[];
#define PBW2_IO(addr) (pbw2_io + ((u32)(addr) - 0x04000000u))
#define PBW2_VU8(addr) (*(vu8 *)PBW2_IO(addr))
#define PBW2_VU16(addr) (*(vu16 *)PBW2_IO(addr))
#define PBW2_VU32(addr) (*(vu32 *)PBW2_IO(addr))
#endif
