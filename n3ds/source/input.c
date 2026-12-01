/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "input.h"

#include "log.h"
#include "settings.h"
#if defined(PBW2_LINK_GAME)
#include "companion.h"
#endif

#include <3ds.h>
#include <stdio.h>
#include <stdlib.h>

static bool s_irrst;
static bool s_cstickWasLive;
static uint32_t s_down;
static uint32_t s_held;
static uint32_t s_blocked;
static uint32_t s_circleDirections;
static bool s_circleBlocked;
static uint32_t s_cstickDirections;
static bool s_cstickBlocked;
static int s_zlzrMode, s_cstickMode;

void Input_SetModes(int zlzr, int cstick) {
    if (zlzr < INPUT_ZLZR_OFF || zlzr > INPUT_ZLZR_BY) zlzr = INPUT_ZLZR_OFF;
    if (cstick < INPUT_CSTICK_OFF || cstick > INPUT_CSTICK_DPAD) cstick = INPUT_CSTICK_OFF;
    if (zlzr != s_zlzrMode || cstick != s_cstickMode)
        Log_Line("BTN", "modes: ZL/ZR %s, C-stick %s",
                 zlzr == INPUT_ZLZR_LR ? "as L/R" : zlzr == INPUT_ZLZR_BY ? "as B/Y" : "off",
                 cstick == INPUT_CSTICK_DPAD ? "as D-pad" : "off");
    s_zlzrMode = zlzr;
    s_cstickMode = cstick;
}

/* ZL/ZR carry no DS meaning (Pad_FromHid drops them), so a mode only
 * adds the mapped DS button while the 3DS button is held; blocking
 * after the settings menu applies to the physical buttons first. */
uint32_t Input_GameHeld(void) {
    uint32_t held = s_held & ~s_blocked;
    if (s_zlzrMode == INPUT_ZLZR_LR) {
        if (held & KEY_ZL) held |= KEY_L;
        if (held & KEY_ZR) held |= KEY_R;
    } else if (s_zlzrMode == INPUT_ZLZR_BY) {
        if (held & KEY_ZL) held |= KEY_B;
        if (held & KEY_ZR) held |= KEY_Y;
    }
    if (s_cstickMode == INPUT_CSTICK_DPAD && !s_cstickBlocked) held |= s_cstickDirections;
    return held | (s_circleBlocked ? 0 : s_circleDirections);
}

bool Input_Init(void) {
    Result rc = irrstInit();
    s_irrst = R_SUCCEEDED(rc);
    if (!s_irrst) {
        Log_Error("BTN", "irrstInit failed %08lX, C-stick reads as 0", (unsigned long)rc);
    } else {
        Log_Line("BTN", "C-stick via IRRST, ZL/ZR via HID");
    }
    return s_irrst;
}

void Input_Exit(void) {
    if (!s_irrst) {
        return;
    }
    irrstExit();
    s_irrst = false;
}

static void Log_Edge(uint32_t mask, const char *name) {
    if (s_down & mask) {
        Log_Line("BTN", "%s down", name);
    }
}

static uint32_t CirclePadDirections(void) {
    circlePosition circle;
    uint32_t directions = 0;
    hidCircleRead(&circle);
    if (circle.dx > 80) directions |= KEY_DRIGHT;
    if (circle.dx < -80) directions |= KEY_DLEFT;
    if (circle.dy > 80) directions |= KEY_DUP;
    if (circle.dy < -80) directions |= KEY_DDOWN;
    return directions;
}

void Input_Scan(void) {
    hidScanInput();
    if (s_irrst) {
        irrstScanInput();
    }
    s_down = hidKeysDown();
    s_held = hidKeysHeld();
    s_circleDirections = CirclePadDirections();
    if (!s_circleDirections) s_circleBlocked = false;
    Log_Edge(KEY_ZL, "ZL");
    Log_Edge(KEY_ZR, "ZR");
    /* TEMP DIAGNOSTIC (Nov 24, 2026): prove the guest's hidKeysDown sees
     * Lotus-injected presses, and map the emulator's button-bit layout.
     * Remove before shipping. */
    Log_Edge(KEY_START, "START");
    Log_Edge(KEY_A, "A");
    Log_Edge(KEY_B, "B");
    Log_Edge(KEY_SELECT, "SELECT");
    Log_Edge(KEY_X, "X");
    Log_Edge(KEY_Y, "Y");
    Log_Edge(KEY_L, "L");
    Log_Edge(KEY_R, "R");
    Log_Edge(KEY_DUP, "DUP");
    Log_Edge(KEY_DDOWN, "DDOWN");
    Log_Edge(KEY_DLEFT, "DLEFT");
    Log_Edge(KEY_DRIGHT, "DRIGHT");
    if ((s_down & KEY_ZL) == 0 && (hidKeysUp() & KEY_ZL)) {
        Log_Line("BTN", "ZL up");
    }
    if ((s_down & KEY_ZR) == 0 && (hidKeysUp() & KEY_ZR)) {
        Log_Line("BTN", "ZR up");
    }
    s_blocked &= s_held;
    circlePosition stick = {0, 0};
    if (s_irrst) irrstCstickRead(&stick);
    /* Same thresholds as the Circle Pad (CirclePadDirections). */
    s_cstickDirections = 0;
    if (stick.dx > 80) s_cstickDirections |= KEY_DRIGHT;
    if (stick.dx < -80) s_cstickDirections |= KEY_DLEFT;
    if (stick.dy > 80) s_cstickDirections |= KEY_DUP;
    if (stick.dy < -80) s_cstickDirections |= KEY_DDOWN;
    if (!s_cstickDirections) s_cstickBlocked = false;
    if (Settings_Handle(s_down, s_held)) {
        s_blocked |= s_held;
        s_circleBlocked |= s_circleDirections != 0;
        s_cstickBlocked |= s_cstickDirections != 0;
    }
#if defined(PBW2_LINK_GAME)
    else if (Companion_Handle(s_down, s_held)) {
        s_blocked |= s_held;
        s_circleBlocked |= s_circleDirections != 0;
        s_cstickBlocked |= s_cstickDirections != 0;
    }
#endif

    if (!s_irrst) {
        return;
    }
    bool live = abs(stick.dx) > 40 || abs(stick.dy) > 40;
    if (live && !s_cstickWasLive) {
        Log_Line("BTN", "c-stick %d %d", stick.dx, stick.dy);
    }
    s_cstickWasLive = live;
}

void Input_Draw(void) {
    circlePosition stick = {0, 0};
    if (s_irrst) {
        irrstCstickRead(&stick);
    }
    printf("\x1b[1;0HINPUT");
    printf("\x1b[3;0HZL %s   ZR %s", (s_held & KEY_ZL) ? "held" : "    ", (s_held & KEY_ZR) ? "held" : "    ");
    printf("\x1b[4;0HC-stick %4d %4d", stick.dx, stick.dy);
    printf("\x1b[6;0HL+R+Y settings");
#if !defined(PBW2_LINK_GAME)
    printf("\x1b[7;0HSTART exits the shell");
#endif
}

bool Input_Quit(void) {
    return (s_down & KEY_START) != 0;
}
