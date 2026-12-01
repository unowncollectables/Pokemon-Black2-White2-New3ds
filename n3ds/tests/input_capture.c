/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "input.h"
#include "settings.h"

#include <3ds.h>
#include <stdio.h>
#include <sys/stat.h>

static u32 s_held, s_down;
static circlePosition s_circle;

void __wrap_hidScanInput(void) {}
u32 __wrap_hidKeysDown(void) { return s_down; }
u32 __wrap_hidKeysHeld(void) { return s_held; }
u32 __wrap_hidKeysUp(void) { return 0; }
void __wrap_hidCircleRead(circlePosition *position) { *position = s_circle; }

void Log_Line(const char *tag, const char *format, ...) {
    (void)tag;
    (void)format;
}
void Log_Error(const char *tag, const char *format, ...) {
    (void)tag;
    (void)format;
}
/* The export action is the save module's; this test never arms it. */
void SaveBackup_RequestExport(void) {}

static u32 scan(u32 held, s16 x, s16 y) {
    s_down = held & ~s_held;
    s_held = held;
    s_circle = (circlePosition){ .dx = x, .dy = y };
    Input_Scan();
    return Input_GameHeld();
}

static const char *check(void) {
    if (scan(0, 100, 0) != KEY_DRIGHT)
        return "normal analog movement";
    if (scan(KEY_L | KEY_R | KEY_Y, 100, 0) || !Settings_Open())
        return "opening settings";
    if (scan(KEY_A, 0, 100))
        return "input while the menu is open";
    if (scan(KEY_B, 0, 100) || Settings_Open())
        return "closing settings";
    if (scan(0, 0, 100))
        return "stick held after close";
    if (scan(0, -100, 0))
        return "direction change without neutral";
    if (scan(KEY_DRIGHT, 0, 0) != KEY_DRIGHT)
        return "independent digital movement";
    if (scan(0, -100, 0) != KEY_DLEFT)
        return "analog movement after neutral";
    if (scan(0, 80, -80))
        return "dead zone";
    return NULL;
}

static void toggle_lcd_fit(void) {
    Settings_Handle(KEY_Y, KEY_L | KEY_R | KEY_Y);
    Settings_Handle(KEY_A, KEY_A);
    Settings_Handle(KEY_B, KEY_B);
}

/* Settings persistence (config.txt store, Settings_Init takes the SD
 * directory): a toggle is committed when
 * the menu closes, a second toggle restores the old value, and the
 * retired display.cfg (or its staged .tmp, which wins) migrates once
 * into an empty store; a truncated display.cfg is ignored. */
static void write_text(const char *path, const char *text) {
    FILE *file = fopen(path, "wb");
    if (file) {
        fputs(text, file);
        fclose(file);
    }
}

static const char *check_preferences(void) {
    const char *dir = "sdmc:/prefs-test";
    const char *cfg = "sdmc:/prefs-test/config.txt";
    const char *old = "sdmc:/prefs-test/display.cfg";
    const char *staged = "sdmc:/prefs-test/display.cfg.tmp";
    mkdir(dir, 0777);
    remove(cfg);
    remove(old);
    remove(staged);
    Settings_Init(dir);
    const uint32_t defaults = Settings_DisplayFlags();
    /* (Launch may write config.txt once: Settings_Init seeds the
     * stereo_2d default into an empty store.) */

    toggle_lcd_fit();
    if (Settings_Open()) return "B closes the menu";
    Settings_Init(dir);
    if (Settings_DisplayFlags() != (defaults ^ DISPLAY_LCD_FIT)) return "selection is saved when the menu closes";
    toggle_lcd_fit();
    Settings_Init(dir);
    if (Settings_DisplayFlags() != defaults) return "a new selection replaces old settings";

    remove(cfg);
    write_text(old, "PBW2-DISPLAY 1\n00\n");
    write_text(staged, "PBW2-DISPLAY 1\n84\n");
    Settings_Init(dir);
    uint32_t flags = Settings_DisplayFlags();
    if (!(flags & DISPLAY_SHARP_PIXELS) || (flags & (DISPLAY_LCD_FIT | DISPLAY_TOP_FIT)))
        return "staged display.cfg migrates into the store";
    remove(staged);

    remove(cfg);
    write_text(old, "PBW2-DISPLAY 1\n0");
    Settings_Init(dir);
    if (Settings_DisplayFlags() != defaults) return "truncated display.cfg uses defaults";
    remove(old);
    remove(cfg);
    return NULL;
}

/* Button modes (grok/mega-perf-3): ZL/ZR add their mapped DS button
 * only while held, never on their own, off changes nothing, and a
 * button held through the settings menu stays blocked after close. */
static const char *check_button_modes(void) {
    Input_SetModes(INPUT_ZLZR_OFF, INPUT_CSTICK_OFF);
    if (scan(KEY_ZL | KEY_ZR, 0, 0) != (KEY_ZL | KEY_ZR))
        return "modes off pass ZL/ZR through untouched";
    Input_SetModes(INPUT_ZLZR_LR, INPUT_CSTICK_OFF);
    if (scan(0, 0, 0))
        return "L/R mode presses nothing by itself";
    if (scan(KEY_ZL, 0, 0) != (KEY_ZL | KEY_L) || scan(KEY_ZR, 0, 0) != (KEY_ZR | KEY_R))
        return "ZL/ZR as L/R";
    Input_SetModes(INPUT_ZLZR_BY, INPUT_CSTICK_OFF);
    if (scan(KEY_ZL | KEY_DRIGHT, 0, 0) != (KEY_ZL | KEY_B | KEY_DRIGHT) || scan(KEY_ZR, 0, 0) != (KEY_ZR | KEY_Y))
        return "ZL/ZR as B/Y";
    if (scan(0, 0, 0))
        return "B/Y mode releases";
    /* ZL held while the menu opens and closes stays blocked. */
    if (scan(KEY_L | KEY_R | KEY_Y, 0, 0) || !Settings_Open())
        return "opening settings";
    if (scan(KEY_B | KEY_ZL, 0, 0) || Settings_Open())
        return "closing settings with ZL held";
    if (scan(KEY_ZL, 0, 0))
        return "ZL held through close is blocked";
    if (scan(0, 0, 0))
        return "release after close";
    /* Closing re-applies the stored modes (none stored here). */
    if (scan(KEY_ZL, 0, 0) != KEY_ZL)
        return "close applies the stored modes";
    scan(0, 0, 0);
    Input_SetModes(INPUT_ZLZR_BY, INPUT_CSTICK_OFF);
    static char why[64];
    u32 got = scan(KEY_ZL, 0, 0);
    if (got != (KEY_ZL | KEY_B)) {
        snprintf(why, sizeof why, "ZL after release (got %08lx)", (unsigned long)got);
        return why;
    }
    Input_SetModes(7, -1);
    if (scan(KEY_ZL, 0, 0) != KEY_ZL)
        return "out-of-range modes fall back to off";
    Input_SetModes(INPUT_ZLZR_OFF, INPUT_CSTICK_OFF);
    scan(0, 0, 0);
    return NULL;
}

int main(void) {
    archiveMountSdmc();
    FILE *out = fopen("sdmc:/input-capture-test.txt", "w");
    if (out) {
        const char *failure = check();
        fprintf(out, "Circle Pad settings input %s%s\n", failure ? "FAIL " : "PASS", failure ? failure : "");
        failure = check_button_modes();
        fprintf(out, "Button modes %s%s\n", failure ? "FAIL " : "PASS", failure ? failure : "");
        failure = check_preferences();
        fprintf(out, "Display preferences %s%s\n", failure ? "FAIL " : "PASS", failure ? failure : "");
        fclose(out);
    }
    for (;;) svcSleepThread(1000000000);
}
