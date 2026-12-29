/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "field_notes.h"

/* Raw touch pixels on the lower LCD, independent of the DS viewport.
 * The last cell returns to the C-Gear. Gaps eat the press, never select. */
enum { PANEL_X = 6, PANEL_Y = 32, PANEL_DX = 78, PANEL_DY = 62,
       PANEL_W = 74, PANEL_H = 58, PANEL_COLS = 4, PANEL_CLOSE = NOTES_TABS };
_Static_assert(NOTES_TABS == 11, "Update the Field Notes touch grid");

static inline int NotesPanel_Hit(unsigned x, unsigned y) {
    if (x < PANEL_X || y < PANEL_Y || x >= 320 || y >= 240) return -1;
    x -= PANEL_X;
    y -= PANEL_Y;
    if (x >= PANEL_COLS * PANEL_DX || y >= 3 * PANEL_DY ||
        x % PANEL_DX >= PANEL_W || y % PANEL_DY >= PANEL_H) return -1;
    return (int)(y / PANEL_DY * PANEL_COLS + x / PANEL_DX);
}
