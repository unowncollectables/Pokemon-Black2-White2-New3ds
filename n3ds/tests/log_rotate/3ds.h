/* Host stand-in for <3ds.h>, just what source/log.c uses. */
#ifndef LOG_ROTATE_3DS_H
#define LOG_ROTATE_3DS_H
#include <stdint.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int LightLock;
static inline void LightLock_Init(LightLock *l) { *l = 0; }
static inline void LightLock_Lock(LightLock *l) { (void)l; }
static inline void LightLock_Unlock(LightLock *l) { (void)l; }
#define SYSCLOCK_ARM11 268111856ull
static inline u64 svcGetSystemTick(void) { return 0; }
#endif
