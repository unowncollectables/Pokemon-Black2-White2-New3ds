/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host stand-in for libctru's <3ds.h> (tests/g3_handoff.c): the types
 * and the few calls the 3D intercept makes, run on pthreads. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t s8;
typedef int16_t s16;
typedef int32_t s32;
typedef int64_t s64;
typedef volatile u8 vu8;
typedef volatile u16 vu16;
typedef volatile u32 vu32;
typedef volatile s8 vs8;
typedef volatile s16 vs16;
typedef volatile s32 vs32;
typedef s32 Result;
typedef u32 Handle;
#define R_FAILED(r) ((r) < 0)
#define R_SUCCEEDED(r) ((r) >= 0)
typedef enum { RESET_ONESHOT, RESET_STICKY, RESET_PULSE } ResetType;
typedef void (*ThreadFunc)(void *);
Result svcCreateEvent(Handle *out, ResetType type);
Result svcSignalEvent(Handle handle);
Result svcWaitSynchronization(Handle handle, s64 ns);
void svcSleepThread(s64 ns);
u64 svcGetSystemTick(void);
#define SYSCLOCK_ARM11 268111856
