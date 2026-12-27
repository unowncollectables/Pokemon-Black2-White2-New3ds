/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PBW2_PRESENT_H
#define PBW2_PRESENT_H

#include <3ds/gfx.h>
#include <stdbool.h>
#include <stdint.h>

/* Commit the screen flags once per frame. */
void Present_Commit(bool top, bool bottom);
uint32_t Present_Flags(void);
void GxShim_Present(uint32_t flags);
#if defined(PBW2_LINK_GAME)
void Present_Clear(uint32_t flags);
void Present_DrawBottomCached(const u16 *src, uint32_t options, const u32 *ink);
void Present_Flush(void);
/* Setting bottom_fill (LOOK, default on): bottom scaled to fill the LCD. */
bool Present_BottomFill(void);
bool Present_TouchToGame(uint16_t px, uint16_t py, uint16_t *x, uint16_t *y);
void Present_DrawGame(gfxScreen_t screen, const uint16_t *src, uint32_t options);
void Present_DrawGameWithText(gfxScreen_t screen, const uint16_t *src, uint32_t options, const u32 *ink);
void Present_NoteFrame(uint64_t start, uint64_t flushStart, uint64_t finish);
#endif

/* One closed present window (~500 ms) of FPS-overlay statistics.
 * fps counts distinct presented frames - presents whose composed top
 * picture differed from the previous present's (see present.c) - per
 * second. avgFrameMs10 / worstFrameMs10 price ALL host presents in
 * the window (update + compose + flush + swap, the Present_NoteFrame
 * span) in tenths of a millisecond: the average per present and the
 * single most expensive present. Declared (and defined) outside the
 * PBW2_LINK_GAME guard, like the window itself: the shell build
 * compiles the overlay too. */
typedef struct {
    unsigned fps;
    unsigned avgFrameMs10;
    unsigned worstFrameMs10;
    unsigned worstGapMs10; /* Includes VBlank and waits between host presents. */
    unsigned slow;         /* Host intervals over 50 ms in this window. */
} PresentStats;
bool Present_ReadStats(PresentStats *out);

/* Center pic_w x pic_h RGB565 on the chosen screen. Uses the GSP framebuffer
 * size (400x240 top, 320x240 bottom) from gfxGetFramebuffer. */
void Present_BlitRGB565(gfxScreen_t screen, const uint16_t *pic, int pic_w, int pic_h);
void Present_DrawTitle(uint32_t flags, const uint16_t *top, const uint16_t *bottom);

#endif
