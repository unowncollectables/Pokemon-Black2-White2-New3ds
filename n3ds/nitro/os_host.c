/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host OS, IRQ, and arenas. Tick and VBlank come from the 3DS, not a DS timer.
 * Frigate's port/hal/os is the reference for which calls a host replaces.
 * This file is new; it does not copy that code. */
#include "nitro/os.h"
#include "nitro/hw.h"
#include "host.h"
#include "soft_reset.h"
#include "config.h"
#if defined(PBW2_GPU_GEOMETRY) && defined(PBW2_LINK_GAME)
#include "g3_pica.h"
#endif

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* 0x04000000 through the card data port at 0x04100010. */
#define PBW2_IO_SIZE 0x110000u

u8 pbw2_io[PBW2_IO_SIZE] ATTRIBUTE_ALIGN(32);

static OSSystemWork s_work;
/* The VBlank counter. Backs HW_VBLANK_COUNT_BUF (see nitro/hw.h): the DSProt
 * check macro reads that address raw, so it must be a mapped word the host
 * increments every VBlank, not the unmapped DSi mirror address. */
u32 PbW2_VBlankCountBuf = 0;
static u32 s_irq_check;
static u32 s_irq_mask;
static OSIrqFunction s_irq[32];
static int s_irq_on = 1;
static int s_tick_ready;

typedef struct {
    u8 *base;
    u8 *lo;
    u8 *hi;
} Arena;

static Arena s_arena[OS_ARENA_MAX];
static u8 *s_main_block;

OSSystemWork *pbw2_system_work(void) {
    return &s_work;
}

u32 pbw2_vblank_count(void) {
    return __atomic_load_n(&PbW2_VBlankCountBuf, __ATOMIC_ACQUIRE);
}

void pbw2_irq_check_or(u32 mask) {
    __atomic_fetch_or(&s_irq_check, mask, __ATOMIC_RELAXED);
}

void pbw2_vblank(void) {
    /* MCSS palette transfers require the first VBlank scanlines. */
    reg_GX_VCOUNT = 192;
    pbw2_irq_check_or(OS_IE_V_BLANK);
    OSIrqFunction handler = __atomic_load_n(&s_irq[0], __ATOMIC_ACQUIRE);
    if (handler) {
        handler();
    }
    __atomic_fetch_add(&PbW2_VBlankCountBuf, 1, __ATOMIC_RELEASE);
}

u64 OS_GetTick(void) {
    /* svcGetSystemTick is the 3DS system tick, about 268.1 MHz. The DS tick
     * counts every 64 cycles of a 33.514 MHz clock. */
    extern u64 svcGetSystemTick(void);
    return svcGetSystemTick() * (OS_SYSTEM_CLOCK / 64) / 268111856ull;
}

u16 OS_GetTickLo(void) {
    return (u16)OS_GetTick();
}

BOOL OS_IsTickAvailable(void) {
    return s_tick_ready ? TRUE : FALSE;
}

void OS_InitTick(void) {
    s_tick_ready = 1;
}

void OSi_SetTimerReserved(int timerNo) {
    (void)timerNo;
}

void OSi_ReferSymbol(void *symbol) {
    (void)symbol;
}

void OS_InitArena(void) {
    if (!s_main_block) {
        s_main_block = malloc(16 * 1024 * 1024);
        if (!s_main_block) {
            return;
        }
        memset(s_main_block, 0, 16 * 1024 * 1024);
    }
    s_arena[OS_ARENA_MAIN].base = s_main_block;
    s_arena[OS_ARENA_MAIN].lo = s_main_block;
    s_arena[OS_ARENA_MAIN].hi = s_main_block + 16 * 1024 * 1024;
}

void OS_InitArenaEx(void) {
}

void *OS_GetArenaLo(OSArenaId arena) {
    if (arena >= OS_ARENA_MAX) {
        return NULL;
    }
    return s_arena[arena].lo;
}

void *OS_GetArenaHi(OSArenaId arena) {
    if (arena >= OS_ARENA_MAX) {
        return NULL;
    }
    return s_arena[arena].hi;
}

void OS_SetArenaLo(OSArenaId arena, void *start) {
    if (arena < OS_ARENA_MAX) {
        s_arena[arena].lo = start;
    }
}

void OS_SetArenaHi(OSArenaId arena, void *end) {
    if (arena < OS_ARENA_MAX) {
        s_arena[arena].hi = end;
    }
}

void *OS_AllocFromArenaLo(OSArenaId arena, u32 size, u32 alignment) {
    Arena *a;
    uintptr_t lo;
    u8 *next;
    if (arena >= OS_ARENA_MAX || !s_arena[arena].lo) {
        return NULL;
    }
    if (alignment < 4) {
        alignment = 4;
    }
    a = &s_arena[arena];
    lo = ((uintptr_t)a->lo + alignment - 1u) & ~(uintptr_t)(alignment - 1u);
    next = (u8 *)lo + size;
    if (next > a->hi) {
        return NULL;
    }
    a->lo = next;
    return (void *)lo;
}

u32 OS_GetConsoleType(void) {
    return 0;
}

BOOL OS_IsRunOnEmulator(void) {
    return FALSE;
}

BOOL OSi_IsRunOnTwl(void) {
    return FALSE;
}

BOOL OS_IsRunOnTwl(void) {
    return FALSE;
}

BOOL OSi_IsCodecTwlMode(void) {
    return FALSE;
}

/* Whether the system settings allow wireless. A DS always answers TRUE
 * (lib/nitro/include/nitro/os.h); the game asks before the C-Gear, Union
 * Room, Mystery Gift, Download Play and Wi-Fi start, and FALSE gives the
 * "Wireless communications are turned OFF" message (error 50699). With
 * setting cgear_radio on (default), TRUE: the game goes on to its radio
 * calls, which wm_stub.c answers as a radio with nobody in range, and
 * Wi-Fi and Download Play fail through their own error paths. Off keeps
 * the old FALSE. */
BOOL OS_IsAvailableWireless(void) {
    return PbW2_ConfigGetBool("cgear_radio", true) ? TRUE : FALSE;
}

BOOL OS_IsAgreeEULA(void) {
    return FALSE;
}

/* OS_GetOwnerInfoEx: the DS system owner's info. The 3DS system birthday
 * is not wired to the port, so the struct is zeroed: the trainer-card
 * birthday script command reads month/day 0/0 (no birthday shown) instead
 * of crashing on an unimplemented call. */
void OS_GetOwnerInfoEx(OSOwnerInfoEx *info) {
    if (info != NULL) {
        memset(info, 0, sizeof(*info));
    }
}

u32 OS_GetBootType(void) {
    return OS_BOOTTYPE_ROM;
}

OSIntrMode OS_EnableInterrupts(void) {
    OSIntrMode prev = s_irq_on ? 0 : 0x80;
    s_irq_on = 1;
    return prev;
}

OSIntrMode OS_DisableInterrupts(void) {
    OSIntrMode prev = s_irq_on ? 0 : 0x80;
    s_irq_on = 0;
    return prev;
}

OSIntrMode OS_RestoreInterrupts(OSIntrMode mask) {
    OSIntrMode prev = s_irq_on ? 0 : 0x80;
    s_irq_on = (mask & 0x80) ? 0 : 1;
    return prev;
}

OSIrqMask OS_EnableIrqMask(OSIrqMask mask) {
    OSIrqMask prev = s_irq_mask;
    s_irq_mask |= mask;
    return prev;
}

void OS_SetIrqFunction(OSIrqMask interrupts, OSIrqFunction function) {
    u32 bit;
    for (bit = 0; bit < 32; bit++) {
        if (interrupts & (1u << bit)) {
            __atomic_store_n(&s_irq[bit], function, __ATOMIC_RELEASE);
        }
    }
}

extern void Pbw2_GspVblank(void);

/* Host-requested game quiesce for shutdown. The game thread is a raw
 * thread the shell never owned: it runs the game's main loop, which
 * waits here once per frame, and nothing in the exit path used to
 * stop it — it kept submitting GX work, ticking the sound system and
 * reading the card through the whole teardown (Pica exit, ndsp exit,
 * gfx exit) and into process exit, racing every free. Shutdown sets
 * the request flag; park points at the frame's chokepoints then park
 * the thread permanently (round 1 parked only at OS_WaitIrq entry;
 * Run 25 showed the thread lives inside that call's GSP vblank wait,
 * past the check — round 2's points and phase breadcrumb are in
 * host.h). Parked threads never return; process exit reclaims them. */
static volatile int s_exit_park_requested;
static volatile int s_exit_park_count;
/* Last frame phase the game side stamped (enum Pbw2GamePhase).
 * Written by the game thread at each phase boundary, read by
 * Shutdown when the park times out: a breadcrumb, last writer wins,
 * whose whole job is to name the wait a failed park died in. */
static volatile int s_game_phase;

void Pbw2_HostRequestGamePark(void) {
    __atomic_store_n(&s_exit_park_requested, 1, __ATOMIC_RELEASE);
}

int Pbw2_HostGameParkCount(void) {
    return __atomic_load_n(&s_exit_park_count, __ATOMIC_ACQUIRE);
}

/* Whether a shutdown park has been requested at all (round 3).
 * Teardown steps that wait on GSP event delivery are only safe to
 * skip when a shutdown is actually in progress AND the game side
 * failed to park; PbW2_PicaExit also runs outside shutdown (the
 * PicaInit failure path), where the full teardown must run as
 * always. One atomic load, like the park points. */
int Pbw2_HostGameParkRequested(void) {
    return __atomic_load_n(&s_exit_park_requested, __ATOMIC_ACQUIRE);
}

void Pbw2_HostGamePhaseSet(int phase) {
    __atomic_store_n(&s_game_phase, phase, __ATOMIC_RELAXED);
}

int Pbw2_HostGamePhase(void) {
    return __atomic_load_n(&s_game_phase, __ATOMIC_ACQUIRE);
}

const char *Pbw2_HostGamePhaseName(int phase) {
    switch (phase) {
    case PBW2_PHASE_UPDATE: return "update";
    case PBW2_PHASE_SUBMIT: return "submit (GX swap)";
    case PBW2_PHASE_VBLANK: return "vblank wait (gspWaitForVBlank)";
    case PBW2_PHASE_RENDER: return "render (C3D frame fence)";
    case PBW2_PHASE_FS_READ: return "fs read (card)";
    case PBW2_PHASE_PARKED: return "parked";
    case PBW2_PHASE_STOPPED: return "stopped in place (OS_Terminate/OS_ResetSystem)";
    default: return "none";
    }
}

/* Parks the calling game-side thread forever. Only ever entered
 * after Shutdown set the request flag; process exit reclaims the
 * thread. The phase stamp lands before the count increment, so a
 * Shutdown that observes the count also observes the phase. */
static void game_park_here(void) {
    extern void svcSleepThread(s64 ns);
    Pbw2_HostGamePhaseSet(PBW2_PHASE_PARKED);
    __atomic_fetch_add(&s_exit_park_count, 1, __ATOMIC_RELEASE);
    for (;;) {
        svcSleepThread(100000000LL);
    }
}

/* A park point: during play this is exactly one atomic load of the
 * request flag. Placed at the chokepoints the game thread passes
 * every frame between its unbounded waits — frame publish, GPU
 * finish, card read head — so a shutdown that lands while the
 * thread is anywhere except inside a GSP wait parks it within the
 * frame, and one that lands inside a wait parks it at the first
 * chokepoint after the wait returns (see OS_WaitIrq below). */
void Pbw2_HostParkPoint(void) {
    if (__atomic_load_n(&s_exit_park_requested, __ATOMIC_ACQUIRE)) {
        game_park_here();
    }
}

void OS_WaitIrq(BOOL clear, OSIrqMask interrupts) {
    Pbw2_HostParkPoint();
    if (clear) __atomic_fetch_and(&s_irq_check, ~interrupts, __ATOMIC_RELAXED);
    if (!(interrupts & OS_IE_V_BLANK) || (__atomic_load_n(&s_irq_check, __ATOMIC_RELAXED) & interrupts)) return;

    /* Only the game thread dispatches its DS interrupt handler. The LCD
     * thread waits for scanout independently to present its frame.
     * Round 2: the wait below is where the game thread actually lives
     * — over half its frame on hardware (PERF2 wait+irq) — and it is
     * an unbounded wait on a GSP event. Round 1's park check sat only
     * at this function's entry, so a shutdown requested while the
     * thread was in the wait depended on the wait returning; in the
     * HOME exit sequence GSP stops delivering vblank events to the
     * process and it never did (Run 25: park count 0 after 2 s).
     * Stamp the phase so that failure names this wait, and re-check
     * the park the moment the wait does return, before the vblank
     * dispatch can lead the thread into another frame's submits. A
     * thread still inside the wait when teardown runs is quiesced in
     * the only sense teardown needs: it holds no host lock (the sound
     * thread is asleep, put there by the game loop before this wait)
     * and submits nothing. */
#if defined(PBW2_GPU_GEOMETRY) && defined(PBW2_LINK_GAME)
    /* GPU present lane (setting gpu_present): its non-blocking C3D
     * frame, on the thread that owns citro3d, at the one point every
     * game frame passes with no frame of its own open. A no-op unless
     * the present has staged a picture. */
    PbW2_PicaPresentIdle();
#endif
    Pbw2_FramePaceWaitBegin();
    Pbw2_HostGamePhaseSet(PBW2_PHASE_VBLANK);
    Pbw2_GspVblank();
    Pbw2_HostParkPoint();
    pbw2_vblank();
#if defined(PBW2_LINK_GAME)
    /* DS wireless (WM) results, where the WM FIFO interrupt ran them
     * on the DS: the C-Gear's radio stand-in (wm_stub.c). One check
     * of an empty queue when no wireless session is open. */
    extern void PbW2_WmPump(void);
    PbW2_WmPump();
    extern void PbW2_ComposeLatchCapture(void);
    /* A capture the V-blank handler armed: latch its LCDC bank before
     * the next update can remap it (ds2d_compose.c capture_main). */
    PbW2_ComposeLatchCapture();
#endif
    Pbw2_FramePaceVblankDone();
}

void OS_WaitInterrupt(BOOL clear, OSIrqMask interrupts) {
    OS_WaitIrq(clear, interrupts);
    __atomic_fetch_and(&s_irq_check, ~interrupts, __ATOMIC_RELAXED);
}

void OS_WaitVBlankIntr(void) {
    OS_WaitIrq(TRUE, OS_IE_V_BLANK);
}

void OS_Halt(void) {
}

void OS_Sleep(u32 msec) {
    extern void svcSleepThread(s64 ns);
    svcSleepThread((s64)msec * 1000000);
}

void OS_InitAlarm(void) {
}

#if defined(PBW2_LINK_GAME)
void PbW2_DtcmHostInit(void);
void PbW2_NvramHostInit(void);
void PbW2_RomHeaderHostInit(void);
void PbW2_OsThreadHostInit(void);
void PbW2_CpDivHostInit(void);
void PXI_Init(void);
void CARD_Init(void);
#endif

void OS_Init(void) {
    memset(&s_work, 0, sizeof s_work);
    memset(s_irq, 0, sizeof s_irq);
    OS_InitArena();
#if defined(PBW2_LINK_GAME)
    PbW2_OsThreadHostInit();
    PXI_Init();
    PbW2_RomHeaderHostInit();
    PbW2_DtcmHostInit();
    PbW2_NvramHostInit();
    PbW2_CpDivHostInit();
    CARD_Init();
#endif
    s_irq_on = 1;
}

/* A DS stop in place. It used to busy-spin, which kept one core at
 * 100% with nothing logged; now it says why and sleeps, so the log and
 * the other threads (audio, present, HOME) keep running. */
static void os_stop_here(const char *why, const void *caller) {
    extern void svcSleepThread(s64 ns);
#if defined(PBW2_LINK_GAME)
    /* Log_Error, not Log_Line (build 100 cave freeze): the OS tag is
     * dropped in quiet mode, so a stop here left a log that looked like
     * a hang in "update". Error lines are kept and flushed at once. */
    extern void Log_Error(const char *tag, const char *fmt, ...);
    Log_Error("OS", "%s called from %08lx (.elf address): game stopped in place (DS behaviour)", why,
              (unsigned long)(uintptr_t)caller);
#else
    (void)why;
    (void)caller;
#endif
    Pbw2_HostGamePhaseSet(PBW2_PHASE_STOPPED);
    /* Park-aware: an exit while stopped parks within 100 ms instead of
     * timing out the 2 s shutdown wait. */
    for (;;) {
        Pbw2_HostParkPoint();
        svcSleepThread(100000000LL);
    }
}

/* Soft reset: when the Settings toggle is on, the game's
 * OS_ResetSystem (L+R+START+SELECT, or its own error-reset paths)
 * asks the host thread to tear down and relaunch. Off, and
 * OS_Terminate, still stop in place — the historical behaviour. */
void OS_ResetSystem(u32 parameter) {
#if defined(PBW2_LINK_GAME)
    if (PbW2_SoftResetEnabled()) {
        extern void svcSleepThread(s64 ns);
        PbW2_RequestSoftReset(parameter);
        for (;;)
            svcSleepThread(100000000LL);
    }
#endif
    (void)parameter;
    os_stop_here("OS_ResetSystem", __builtin_return_address(0));
}

__attribute__((noinline)) void OS_Terminate(void) {
    os_stop_here("OS_Terminate", __builtin_return_address(0));
}

void DC_FlushRange(const void *addr, u32 size) {
    (void)addr;
    (void)size;
}

void DC_InvalidateRange(void *addr, u32 size) {
    (void)addr;
    (void)size;
}

void DC_StoreRange(const void *addr, u32 size) {
    (void)addr;
    (void)size;
}
