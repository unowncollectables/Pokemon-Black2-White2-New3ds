/* SPDX-License-Identifier: GPL-3.0-or-later */
/* 60 fps battles (setting battle60, SYSTEM tab, default off).
 *
 * Unlike the field, a battle is a 60-tick mode on the DS: the field
 * turns on the game's 30 fps mode (fieldmap.c GameData_Set30FPSMode)
 * and turns it off when it unloads, and the battle proc then runs its
 * whole update, server, clients, effect script, sprites and 3D draw,
 * once per VBlank. On the 3DS one battle tick (logic plus the 3D draw
 * of the two grounds, the field and the Pokémon) costs more than a
 * 16.7 ms refresh, so the battle misses every other VBlank and plays
 * at about 25-30 ticks a second: slower than on a DS, animations,
 * HP bars and sound effects included. It reaches 60 only when the
 * 3D gets cheap for a moment, such as a move effect that hides the
 * grounds or turns the camera away from them.
 *
 * With this on, the battle draws its 3D on every second tick, like
 * the field does, and runs everything else on every tick: the logic,
 * the effect script, the sprites' animations, the 2D layers and the
 * particles (updated every tick, drawn with the 3D). A tick without
 * the 3D draw costs a few milliseconds, so the battle can keep the
 * DS's 60 ticks a second. On the ticks between, the 60 fps
 * in-between picture (fps60.c, battle scene) fills the 3D where the
 * GPU compositor carries the frame; elsewhere the 3D holds the last
 * picture for one refresh, as the field's 3D does.
 *
 * Only drawing is skipped: no game state, random number, save data
 * or sound call depends on the draw calls (btlv_effect.c), so battle
 * logic, link battles and recordings are unchanged. The [BTL60] line
 * every 8 s gives the battle's tick rate and 3D draws. */
#include "battle60.h"

#include "config.h"
#include "log.h"

#include <3ds.h>
#include <stdbool.h>

#define TICKS_PER_MS 268111.856

static struct {
    u64 windowStart, lastTick;
    unsigned ticks, draws, late;
    bool odd, on, stalled;
} s_b60;

static void battle60_log(u64 now) {
    double secs = (double)(now - s_b60.windowStart) / (TICKS_PER_MS * 1000.0);
    if (secs < 8.0) return;
    if (s_b60.ticks) {
        Log_Line("BTL60",
                 "8 s: battle %.1f ticks/s (DS 60), 3D drawn %.1f/s, %u ticks over 20 ms; %s (setting battle60, "
                 "SYSTEM tab)",
                 s_b60.ticks / secs, s_b60.draws / secs, s_b60.late, s_b60.on ? "3D every 2nd tick" : "off");
    }
    s_b60.windowStart = now;
    s_b60.ticks = s_b60.draws = s_b60.late = 0;
}

int PbW2_Battle60SkipDraw(void) {
    u64 now = svcGetSystemTick();
    bool on = PbW2_ConfigGetBool("battle60", false);
    if (on != s_b60.on) {
        Log_Line("BTL60", "60 fps battles %s", on ? "on: battle 3D on every 2nd tick, logic every tick" : "off");
        s_b60.on = on;
        s_b60.odd = false;
    }
    /* Refresh immediately on resuming from a long stall. Only do this
     * on entry, so a sustained slow scene still gets its skipped draws. */
    bool stalled = s_b60.lastTick && now - s_b60.lastTick >= (u64)(TICKS_PER_MS * 100.0);
    if (stalled && !s_b60.stalled) s_b60.odd = false;
    s_b60.stalled = stalled;
    /* A gap of over a second is a new battle or a pause, not a tick. */
    if (s_b60.lastTick && now - s_b60.lastTick < (u64)(TICKS_PER_MS * 1000.0)) {
        if (now - s_b60.lastTick > (u64)(TICKS_PER_MS * 20.0)) ++s_b60.late;
    } else {
        s_b60.odd = false;
        s_b60.windowStart = now;
        s_b60.ticks = s_b60.draws = s_b60.late = 0;
    }
    s_b60.lastTick = now;
    if (!s_b60.windowStart) s_b60.windowStart = now;
    ++s_b60.ticks;
    bool skip = on && s_b60.odd;
    s_b60.odd = on && !s_b60.odd;
    if (!skip) ++s_b60.draws;
    battle60_log(now);
    return skip;
}
