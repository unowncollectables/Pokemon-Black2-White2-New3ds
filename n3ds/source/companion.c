/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "companion.h"

#include "config.h"
#include "g3_raster.h"
#include "hunt.h"
#include "log.h"
#include "settings.h"

#include <3ds.h>
#include <stdio.h>

enum { PAGE_NONE = 0, PAGE_HUNT = 1, PAGE_BATTLE = 2 };

static int s_page;
static int s_browse;
static int s_huntOpenLogged;

void Companion_Init(void) {
    PbW2_HuntInit();
    s_page = PAGE_NONE;
}

static void draw_text(u16 *fb, unsigned stride, unsigned x, unsigned y, const char *text, u16 color) {
    const ConsoleFont *font = &consoleGetDefault()->font;
    for (; *text && x + 8 <= 400 && y + 8 <= stride; ++text, x += 8) {
        const u8 *glyph = font->gfx + 8 * ((unsigned char)*text - font->asciiOffset);
        for (unsigned dx = 0; dx < 8; ++dx) {
            for (unsigned dy = 0; dy < 8; ++dy) {
                if (glyph[dy] & (0x80u >> dx)) fb[(x + dx) * stride + stride - 1 - y - dy] = color;
            }
        }
    }
}

/* The FPS block (fps_overlay.c) owns the top-left 3 lines; the page
 * starts below it when the counter is on so the two never overlap. In
 * 3D the page is drawn into both eyes (it was left-eye only). */
static void draw_lines(const char *const *lines, int n) {
    const unsigned top = Settings_FpsCounterOn() ? 44u : 8u;
    for (int eye = 0; eye < 2; eye++) {
        if (eye == 1 && !gfxIs3D()) break;
        u16 stride, width;
        u16 *fb = (u16 *)gfxGetFramebuffer(GFX_TOP, eye ? GFX_RIGHT : GFX_LEFT, &stride, &width);
        if (!fb || stride != 240 || width != 400) continue;
        for (int i = 0; i < n; i++) {
            if (!lines[i]) continue;
            draw_text(fb, stride, 9, top + 1 + (unsigned)i * 12, lines[i], 0x0000);
            draw_text(fb, stride, 8, top + (unsigned)i * 12, lines[i], 0xffff);
        }
    }
}

int Companion_Handle(uint32_t down, uint32_t held) {
    (void)held;
    if (Settings_Open()) {
        s_page = PAGE_NONE;
        return 0;
    }
    /* Run 37: the battle page used to stay open after the battle ended,
     * covering the field and swallowing every button until B. It now
     * closes by itself as soon as the battle is over. */
    if (s_page == PAGE_BATTLE && !PbW2_G3RasterInBattle()) s_page = PAGE_NONE;
    /* ZR hunt page: only when ZR is not remapped as L/R or B/Y. */
    if (PbW2_ConfigGetBool("hunt_stats", true) && PbW2_ConfigGetInt("zlzr_mode", 0) == 0) {
        if (down & KEY_ZR) {
            if (s_page == PAGE_HUNT)
                s_page = PAGE_NONE;
            else {
                s_page = PAGE_HUNT;
                s_browse = 0;
                if (!s_huntOpenLogged) {
                    s_huntOpenLogged = 1;
                    Log_Line("HUNT", "hunt page opened");
                }
            }
            return 1;
        }
    }
    if (s_page == PAGE_HUNT && PbW2_ConfigGetBool("hunt_history", false)) {
        if (down & KEY_A) s_browse = 0;
        else if (down & (KEY_DLEFT | KEY_DRIGHT)) {
            int current = s_browse ? s_browse : PbW2_HuntTarget();
            s_browse = PbW2_HuntStep(current, (down & KEY_DLEFT) ? -1 : 1);
        }
    }
    /* Y in battle: wild info. Field Y (registered item) is untouched. */
    if (PbW2_ConfigGetBool("catch_overlay", true) && PbW2_G3RasterInBattle()) {
        if (down & KEY_Y) {
            if (s_page == PAGE_BATTLE)
                s_page = PAGE_NONE;
            else
                s_page = PAGE_BATTLE;
            return 1;
        }
    }
    if (s_page != PAGE_NONE && (down & KEY_B)) {
        s_page = PAGE_NONE;
        return 1;
    }
    return s_page != PAGE_NONE ? 1 : 0;
}

static void hunt_box(u16 *fb, int x, int y, int width, int height, u16 color) {
    for (int col = x; col < x + width; ++col)
        for (int row = y; row < y + height; ++row)
            fb[col * 240 + 239 - row] = color;
}

/* Read-only history. The page cursor is never written to hunt.txt. */
static void draw_history(void) {
    int active = PbW2_HuntTarget();
    int species = s_browse ? s_browse : active;
    int enc, streak, resets, shinies, mins;
    if (!species) species = PbW2_HuntStep(0, 1);
    int found = PbW2_HuntGet(species, &enc, &streak, &resets, &shinies, &mins);
    const char *labels[] = {"ENCOUNTERS", "SINCE SHINY", "SHINIES", "SOFT RESETS"};
    int values[] = {enc, streak, shinies, resets};
    char line[48];
    for (int eye = 0; eye < 2; ++eye) {
        if (eye && !gfxIs3D()) break;
        u16 stride, width;
        u16 *fb = (u16 *)gfxGetFramebuffer(GFX_TOP, eye ? GFX_RIGHT : GFX_LEFT, &stride, &width);
        if (!fb || stride != 240 || width != 400) continue;
        hunt_box(fb, 40, 48, 320, 164, 0x10e5);
        hunt_box(fb, 40, 48, 320, 26, 0x1b4d);
        draw_text(fb, 240, 52, 57, species == active ? "HUNT  /  CURRENT" : "HUNT  /  HISTORY", 0xffff);
        if (found) {
            snprintf(line, sizeof line, "DEX #%03d", species);
            draw_text(fb, 240, 280, 57, line, 0xffff);
            for (int i = 0; i < 4; ++i) {
                int x = 50 + (i & 1) * 153, y = 81 + (i / 2) * 41;
                hunt_box(fb, x, y, 147, 37, 0x19a8);
                draw_text(fb, 240, x + 8, y + 6, labels[i], 0x9e37);
                snprintf(line, sizeof line, "%d", values[i]);
                draw_text(fb, 240, x + 8, y + 21, line, i == 2 ? 0xff4b : 0xffff);
            }
            snprintf(line, sizeof line, "Time tracked   %d h %02d min", mins / 60, mins % 60);
            draw_text(fb, 240, 54, 169, line, 0xffff);
        } else {
            draw_text(fb, 240, 54, 105, "No hunts recorded yet", 0xffff);
            draw_text(fb, 240, 54, 126, "Enable Hunt counter and meet a wild", 0x9e37);
            draw_text(fb, 240, 54, 140, "Pokemon to start a record.", 0x9e37);
        }
        hunt_box(fb, 50, 186, 300, 1, 0x32ac);
        draw_text(fb, 240, 54, 195, "< > Browse    A Current    B Close", 0xbefb);
    }
}

void Companion_Draw(void) {
    if (s_page == PAGE_NONE) return;
    if (s_page == PAGE_HUNT && PbW2_ConfigGetBool("hunt_history", false)) {
        draw_history();
        return;
    }
    char l0[40], l1[40], l2[40], l3[40], l4[40];
    const char *lines[6];
    int n = 0;
    if (s_page == PAGE_HUNT) {
        int enc = 0, streak = 0, resets = 0, shinies = 0, mins = 0;
        int sp = PbW2_HuntTarget();
        PbW2_HuntGet(sp, &enc, &streak, &resets, &shinies, &mins);
        snprintf(l0, sizeof l0, "HUNT  (ZR or B to close)");
        snprintf(l1, sizeof l1, "target species %d", sp);
        snprintf(l2, sizeof l2, "met %d  since shiny %d", enc, streak);
        snprintf(l3, sizeof l3, "resets %d  shinies %d", resets, shinies);
        snprintf(l4, sizeof l4, "minutes %d", mins);
        lines[n++] = l0;
        lines[n++] = l1;
        lines[n++] = l2;
        lines[n++] = l3;
        lines[n++] = l4;
    } else if (s_page == PAGE_BATTLE) {
        snprintf(l0, sizeof l0, "BATTLE  (Y or B to close)");
        u16 sp = 0;
        u8 lv = 0;
        int shiny = 0;
        if (PbW2_HuntLastWild(&sp, &shiny, &lv)) {
            snprintf(l1, sizeof l1, "wild species %d  Lv %u%s", (int)sp, (unsigned)lv, shiny ? "  SHINY" : "");
            int enc = 0, streak = 0, resets = 0, shinies = 0, mins = 0;
            PbW2_HuntGet((int)sp, &enc, &streak, &resets, &shinies, &mins);
            snprintf(l2, sizeof l2, "hunt met %d  resets %d  shinies %d", enc, resets, shinies);
        } else {
            snprintf(l1, sizeof l1, "no wild info this battle");
            l2[0] = 0;
        }
        lines[n++] = l0;
        lines[n++] = l1;
        if (l2[0]) lines[n++] = l2;
        if (sp && PbW2_ConfigGetBool("hunt_stats", true) && PbW2_ConfigGetInt("zlzr_mode", 0) == 0)
            lines[n++] = "ZR  Hunt page";
    }
    draw_lines(lines, n);
}
