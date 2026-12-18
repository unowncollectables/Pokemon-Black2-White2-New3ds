/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "fps_overlay.h"

#include "config.h"
#include "log.h"
#include "present.h"

#include <3ds.h>
#include <stdio.h>

/* Same glyph painter and column-major addressing as Settings_Draw,
 * aimed at the top screen. */
static void draw_text(u16 *fb, unsigned stride, unsigned x, unsigned y, const char *text, u16 color) {
    const ConsoleFont *font = &consoleGetDefault()->font;
    for (; *text; ++text, x += 8) {
        const u8 *glyph = font->gfx + 8 * ((unsigned char)*text - font->asciiOffset);
        for (unsigned dx = 0; dx < 8; ++dx) {
            for (unsigned dy = 0; dy < 8; ++dy) {
                if (glyph[dy] & (0x80u >> dx)) fb[(x + dx) * stride + stride - 1 - y - dy] = color;
            }
        }
    }
}

void FpsOverlay_Draw(void) {
    PresentStats stats;
    if (!Present_ReadStats(&stats)) return;
    /* Fixed-width fields so the block does not jitter as values move:
     * FPS is the distinct-presented-frame rate; AVG / MAX are the
     * window's average and worst host frame work (see present.h). */
    char lines[3][36];
    snprintf(lines[0], sizeof lines[0], "FPS %3u       >50 MS %u", stats.fps, stats.slow);
    snprintf(lines[1], sizeof lines[1], "AVG %3u.%u MS  GAP %u.%u MS", stats.avgFrameMs10 / 10, stats.avgFrameMs10 % 10,
             stats.worstGapMs10 / 10, stats.worstGapMs10 % 10);
    snprintf(lines[2], sizeof lines[2], "MAX %3u.%u MS", stats.worstFrameMs10 / 10, stats.worstFrameMs10 % 10);
    for (int eye = 0; eye < 2; ++eye) {
        if (eye && !gfxIs3D()) break;
        u16 stride, width;
        u16 *fb = (u16 *)gfxGetFramebuffer(GFX_TOP, eye ? GFX_RIGHT : GFX_LEFT, &stride, &width);
        if (!fb || stride != 240 || width != 400) continue;
        for (unsigned i = 0; i < 3; i++) {
            draw_text(fb, stride, 9, 9 + i * 10, lines[i], 0x0000);
            draw_text(fb, stride, 8, 8 + i * 10, lines[i], 0xffff);
        }
    }
}

/* Low-battery warning (SoulSilver/Platinum battery_warn; setting
 * battery_warn, SYSTEM tab, default on). The battery is read through
 * ptm:u once every ~10 s of presents (never per frame); while it is at
 * level 1 or below (of 5) and not charging, "LOW BATTERY" is painted
 * at the top-right of the top LCD after compose, like the FPS block,
 * so it is never part of the game picture. */
void BatteryWarn_Draw(void) {
    static int s_init = -1;
    static unsigned s_poll;
    static bool s_low, s_on;
    /* The setting is re-read at each poll, so a change from the
     * Settings menu takes effect within ~10 s; no per-frame lookups. */
    if (s_poll++ % 600 == 0) {
        s_on = PbW2_ConfigGetBool("battery_warn", true);
        if (s_on && s_init < 0) s_init = R_SUCCEEDED(ptmuInit()) ? 1 : 0;
        if (!s_on || s_init != 1) {
            s_low = false;
            return;
        }
        u8 level = 5, charging = 0;
        bool ok = R_SUCCEEDED(PTMU_GetBatteryLevel(&level)) && R_SUCCEEDED(PTMU_GetBatteryChargeState(&charging));
        bool low = ok && level <= 1 && !charging;
        if (low != s_low) Log_Line("3DS", "battery %s (level %u/5, charging %u)", low ? "low" : "ok", level, charging);
        s_low = low;
    }
    if (!s_on || !s_low) return;
    u16 stride, width;
    u16 *fb = (u16 *)gfxGetFramebuffer(GFX_TOP, GFX_LEFT, &stride, &width);
    if (!fb || stride != 240 || width != 400) return;
    static const char text[] = "LOW BATTERY";
    unsigned x = 400 - 8 - 8 * (sizeof text - 1);
    draw_text(fb, stride, x + 1, 9, text, 0x0000);
    draw_text(fb, stride, x, 8, text, 0xf800);
}
