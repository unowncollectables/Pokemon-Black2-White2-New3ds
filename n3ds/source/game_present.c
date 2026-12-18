/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "game_present.h"

#include "log.h"

#include <3ds.h>
#include <stdbool.h>

static volatile int s_game_has_presented;

void pbw2_game_system_init_done(void) {
    /* The compositor publishes the first frame when display data is ready. */
}

#if defined(PBW2_LINK_GAME)
int PbW2_GameHasPresented(void) {
    return s_game_has_presented != 0;
}
#endif

void pbw2_game_notify_present(void) {
    if (!s_game_has_presented) {
        s_game_has_presented = 1;
        Log_Line("GX", "first game present (display on + VRAM loaded)");
    }
}

/* Frame pacing (grok/bugfix-run37, setting frame_pacing, SYSTEM tab,
 * default on). The host loop presented on every LCD vblank, composing
 * whatever DS state the game thread had at that moment. The game runs
 * its own frame loop on another core and, on hardware, takes one or
 * two vblanks per frame (Run 37 field: PERF2 main-loop 183 frames in 4
 * s = ~46/s, yet "LCD 60 fps" distinct pictures). At vblanks the game
 * missed, the host showed a frame the game was still in the middle of
 * updating, and a new game frame could show up a vblank early or late:
 * motion stepped unevenly although the counter read 60.
 *
 * Now the game thread marks its frame boundaries (zero cost to it: two
 * atomic stores and an event signal, no wait) and the host presents
 * each finished game frame exactly once: right after the vblank that
 * released it, once its vblank transfers and 3D render are done. A
 * vblank with no new game frame keeps the picture on screen. Off =
 * the old present-every-vblank loop. Game logic and timing are
 * untouched: the game thread never waits on the host. */
static LightEvent s_paceEvent;
static bool s_paceReady;
static volatile u32 s_paceDone;    /* finished game frames */
static volatile int s_pacePending; /* a frame is between its vblank wait and done */
static volatile int s_paceDefer;   /* the main loop signals done after its render */

void Pbw2_FramePaceInit(void) {
    LightEvent_Init(&s_paceEvent, RESET_ONESHOT);
    __atomic_store_n(&s_paceReady, true, __ATOMIC_RELEASE);
}

static void pace_publish(void) {
    __atomic_fetch_add(&s_paceDone, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&s_pacePending, 0, __ATOMIC_RELEASE);
    if (__atomic_load_n(&s_paceReady, __ATOMIC_ACQUIRE)) LightEvent_Signal(&s_paceEvent);
}

unsigned Pbw2_FramePaceDoneCount(void) {
    return __atomic_load_n(&s_paceDone, __ATOMIC_ACQUIRE);
}

void Pbw2_FramePaceWaitBegin(void) {
    __atomic_store_n(&s_pacePending, 1, __ATOMIC_RELEASE);
}

void Pbw2_FramePaceVblankDone(void) {
    if (!__atomic_load_n(&s_paceDefer, __ATOMIC_ACQUIRE)) pace_publish();
}

void Pbw2_FramePaceDeferDone(void) {
    __atomic_store_n(&s_paceDefer, 1, __ATOMIC_RELEASE);
}

void Pbw2_FramePaceFrameDone(void) {
    __atomic_store_n(&s_paceDefer, 0, __ATOMIC_RELEASE);
    pace_publish();
}

static struct {
    u32 last;
    unsigned heldRun;
    unsigned held, presented, waited, forced, timeouts;
    u64 waitTicks, windowStart;
} s_pace;

bool Pbw2_FramePaceShouldPresent(bool enabled, u64 vblankTick) {
    if (!enabled || !__atomic_load_n(&s_paceReady, __ATOMIC_ACQUIRE)) {
        s_pace.heldRun = 0;
        s_pace.last = __atomic_load_n(&s_paceDone, __ATOMIC_ACQUIRE);
        return true;
    }
    u64 now = svcGetSystemTick();
    if (!s_pace.windowStart) s_pace.windowStart = now;
    u32 done = __atomic_load_n(&s_paceDone, __ATOMIC_ACQUIRE);
    if (done == s_pace.last && __atomic_load_n(&s_pacePending, __ATOMIC_ACQUIRE)) {
        /* The game thread was released by this vblank (or is about to
         * be): wait for its transfers and render, at most 12 ms after
         * the vblank so the present still lands before the next one. */
        const u64 limit = vblankTick + SYSCLOCK_ARM11 / 1000 * 12;
        u64 start = now;
        ++s_pace.waited;
        while (done == s_pace.last && now < limit) {
            LightEvent_WaitTimeout(&s_paceEvent, (s64)((limit - now) * 1000000000ull / SYSCLOCK_ARM11));
            done = __atomic_load_n(&s_paceDone, __ATOMIC_ACQUIRE);
            now = svcGetSystemTick();
        }
        s_pace.waitTicks += now - start;
        if (done == s_pace.last) ++s_pace.timeouts;
    }
    /* A completion can land between the first counter read and the
     * pending check, or immediately after a timed wait. Re-read after
     * acquiring pending so clearing it cannot hide a finished frame. */
    bool pending = __atomic_load_n(&s_pacePending, __ATOMIC_ACQUIRE);
    if (done == s_pace.last) done = __atomic_load_n(&s_paceDone, __ATOMIC_ACQUIRE);
    bool present = done != s_pace.last;
    if (!present && !pending && ++s_pace.heldRun >= 4) {
        /* Keep idle scenes live, but never force a partially drawn frame. */
        present = true;
        ++s_pace.forced;
    }
    if (present) {
        s_pace.heldRun = 0;
        s_pace.last = done;
        ++s_pace.presented;
    } else {
        ++s_pace.held;
    }
    if (now - s_pace.windowStart >= (u64)SYSCLOCK_ARM11 * 8) {
        Log_Line("PACE", "frame pacing: %u presents (%u forced), %u vblanks held (no new game frame), %u waits avg %u us, %u timed out (setting frame_pacing, SYSTEM tab)",
                 s_pace.presented, s_pace.forced, s_pace.held, s_pace.waited,
                 s_pace.waited ? (unsigned)(s_pace.waitTicks * 1000000ull / SYSCLOCK_ARM11 / s_pace.waited) : 0,
                 s_pace.timeouts);
        s_pace.presented = s_pace.forced = s_pace.held = s_pace.waited = s_pace.timeouts = 0;
        s_pace.waitTicks = 0;
        s_pace.windowStart = now;
    }
    return present;
}
