/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

/* All rectangles use LCD pixels, not DS coordinates. Framebuffer columns
 * are contiguous and bottom-to-top on both physical screens. */
static void fill(u16 *fb, int width, int x, int y, int w, int h, u16 color) {
    if (x < 0 || y < 0 || w <= 0 || h <= 0 || w > width - x || h > 240 - y) return;
    for (int col = x; col < x + w; ++col) {
        u16 *p = fb + col * 240 + 240 - y - h;
        for (int row = 0; row < h; ++row) *p++ = color;
    }
}

static void plate(u16 *fb, int width, int x, int y, int w, int h, u16 rim, u16 face) {
    fill(fb, width, x + 3, y, w - 6, h, rim);
    fill(fb, width, x + 1, y + 1, w - 2, h - 2, rim);
    fill(fb, width, x, y + 3, w, h - 6, rim);
    fill(fb, width, x + 3, y + 1, w - 6, h - 2, face);
    fill(fb, width, x + 1, y + 3, w - 2, h - 6, face);
}

/* The cached font is populated by the game thread. Boot and font
 * failures still get a centred label with the built-in fallback. */
static void caption(u16 *fb, unsigned width, unsigned x, unsigned y, unsigned span,
                    const char *text, u16 color) {
    if (Settings_DrawCaption(fb, width, x, y, span, text, color)) return;
    unsigned len = strlen(text);
    if (len * 8 > span) len = span / 8;
    char label[51];
    if (len > 50) len = 50;
    memcpy(label, text, len);
    label[len] = 0;
    draw_text(fb, 240, x + (span - len * 8) / 2, y + 4, label, color);
}

static const struct {
    const char *name;
    u16 accent;
    char pixels[12][13];
} s_tiles[PANEL_CLOSE + 1] = {
    {"Party", 0xef25, {
        "....oooo....", "..ooaaaaoo..", ".oawwaaaaao.", ".oawaaaaaao.",
        "oaaaaooaaaao", "ooooowwooooo", "ooooowwooooo", "owwwwoowwwwo",
        ".owwwwwwwwo.", ".owwwwwwwwo.", "..oowwwwoo..", "....oooo...."
    }},
    {"Training", 0x26f1, {
        ".........aaa", "......aa.aaa", "......aa.aaa", "...aa.aa.aaa",
        "...aa.aa.aaa", "...aa.aa.aaa", "aa.aa.aa.aaa", "aa.aa.aa.aaa",
        "ww.ww.ww.www", "ww.ww.ww.www", "............", "wwwwwwwwwwww"
    }},
    {"Moves", 0xff07, {
        "......wwww..", ".....awww...", "....awww....", "...awww.....",
        "..awwwwwwww.", ".aaaaaaaaa..", ".....aaaa...", "....aaaa....",
        "...aaaa.....", "..aaa.......", ".aa.........", ".a.........."
    }},
    {"Bag", 0xfd04, {
        "....oooo....", "...owwwwo...", "..oooooooo..", ".oaaaaaaaao.",
        ".oawwwwwwao.", "ooaaaaaaaaoo", "oaowwwwwwoao", "oaooowwoooao",
        "oaoaawwaaoao", "oaoaaaaaaoao", ".oooooooooo.", "............"
    }},
    {"Wild", 0x9670, {
        "..........ww", ".......aaaww", ".....aaaawaw", "...aaaaawaaa",
        "..aaaaawaaaa", ".aaaaawaaaa.", ".aaaawaaaaa.", ".aaawaaaaa..",
        ".aawaaaaa...", "..waaaa.....", ".ww.........", "ww.........."
    }},
    {"Day Care", 0x679e, {
        "....oooo....", "...owwwwo...", "..owwwaawo..", "..owwwaawo..",
        ".owaawwwwwo.", ".owaawwwwwo.", "owwwwwwaaawo", "owwwwwwaaawo",
        "owwaawwwwwwo", ".owaawwwwwo.", ".oowwwwwwoo.", "...oooooo..."
    }},
    {"Trainer", 0x5dff, {
        "............", "oooooooooooo", "owwwwwwwwwwo", "oaaaaaaaaaao",
        "oaawwaawwwao", "oawwwwaaaaao", "oaawwaawwwao", "oawwwwaaaaao",
        "owwwwwwwwwwo", "oooooooooooo", "............", "............"
    }},
    {"Today", 0xff05, {
        ".....ww.....", ".w...ww...w.", "..w......w..", "....aaaa....",
        "...aaaaaa...", "ww.aaaaaa.ww", "ww.aaaaaa.ww", "...aaaaaa...",
        "....aaaa....", "..w......w..", ".w...ww...w.", ".....ww....."
    }},
    {"Travel", 0x2eef, {
        "...w....w...", "..wwww..www.", "wwaaawwwaaww", "waaaawaawaaw",
        "waawawaawaww", "wawwwaawwaaw", "waawawwwaaaw", "waaaawaaaaww",
        "wwaaawawwwa.", "..wwwaww....", "....ww......", "............"
    }},
    {"PC Boxes", 0x7dff, {
        "oooooooooooo", "owwwwwwwwwwo", "oaaaaaaaaaao", "oaawwaawwaao",
        "oaawwaawwaao", "oaaaaaaaaaao", "owwwwwwwwwwo", "oooooooooooo",
        "....owwo....", "..oowwwwoo..", ".oooooooooo.", "............"
    }},
    {"Partner", 0xfc3a, {
        "............", ".ooo....ooo.", "owaao..oaaao", "owaaaooaaaao",
        "oaaaaaaaaaao", "oaaaaaaaaaao", ".oaaaaaaaao.", "..oaaaaaao..",
        "...oaaaao...", "....oaao....", ".....oo.....", "............"
    }},
    {"Close", 0xfbae, {
        "............", ".ww......ww.", ".www....www.", "..www..www..",
        "...wwwwww...", "....wwww....", "....aaaa....", "...aaaaaa...",
        "..aaa..aaa..", ".aaa....aaa.", ".aa......aa.", "............"
    }}
};

static void tile_icon(u16 *fb, int width, int x, int y, unsigned tile, int scale) {
    if (tile > PANEL_CLOSE) return;
    for (int j = 0; j < 12; ++j)
        for (int i = 0; i < 12; ++i) {
            char pixel = s_tiles[tile].pixels[j][i];
            if (pixel == '.') continue;
            u16 color = pixel == 'o' ? 0x0862 : pixel == 'w' ? 0xffff : s_tiles[tile].accent;
            fill(fb, width, x + scale * i, y + scale * j, scale, scale, color);
        }
}

static void field_panel(u16 *fb, unsigned active) {
    fill(fb, 320, 0, 0, 320, 240, 0x08e6);
    fill(fb, 320, 0, 0, 320, 24, 0x116a);
    fill(fb, 320, 0, 24, 320, 2, 0x2e97);
    caption(fb, 320, 4, 4, 108, "FIELD NOTES", 0xffff);
    caption(fb, 320, 120, 4, 196, "Tap a page or use L / R", 0xbf7e);
    for (unsigned i = 0; i <= PANEL_CLOSE; ++i) {
        int x = PANEL_X + (i % PANEL_COLS) * PANEL_DX;
        int y = PANEL_Y + (i / PANEL_COLS) * PANEL_DY;
        bool on = i == active;
        u16 accent = s_tiles[i].accent;
        plate(fb, 320, x, y, PANEL_W, PANEL_H, on ? 0xffff : 0x3b30, on ? 0x0c73 : 0x19ca);
        fill(fb, 320, x + 4, y + 2, PANEL_W - 8, 2, on ? 0x8fff : 0x22ac);
        fill(fb, 320, x + 2, y + 36, PANEL_W - 4, 18, on ? 0xdfdf : 0x1107);
        fill(fb, 320, x + 7, y + 55, PANEL_W - 14, 2, accent);
        tile_icon(fb, 320, x + 25, y + 8, i, 2);
        caption(fb, 320, x + 3, y + 37, PANEL_W - 6, s_tiles[i].name, on ? 0x08e6 : 0xffff);
    }
    caption(fb, 320, 0, 219, 320, "B  Back      ZL  Close", 0x9e59);
}

static void notebook(u16 *fb, const char *title, unsigned tile) {
    plate(fb, 400, 9, 44, 382, 186, 0x6659, 0x0906);
    fill(fb, 400, 12, 47, 376, 21, 0x126d);
    fill(fb, 400, 12, 68, 376, 2, 0x376f);
    fill(fb, 400, 12, 205, 376, 21, 0x116a);
    tile_icon(fb, 400, 21, 51, tile, 1);
    caption(fb, 400, 37, 49, 105, title, 0xffff);
}

/* Each type has a fixed colour and a text label, including immunities. */
static void type_badge(u16 *fb, int x, int y, unsigned type, const char *label) {
    static const u16 colors[] = {
        0x8c51, 0xdc6a, 0xa55f, 0xc3d9, 0xdce8, 0xb50a, 0x9703, 0x8b9a, 0xb5d9,
        0xfba6, 0x555f, 0x5ea7, 0xff03, 0xfad3, 0x677f, 0x747f, 0x9bcd
    };
    u16 tint = type < 17 ? colors[type] : 0x9e37;
    plate(fb, 400, x, y, 79, 14, tint, 0x10e7);
    fill(fb, 400, x + 2, y + 3, 4, 8, tint);
    int len = (int)strlen(label);
    draw_text(fb, 240, x + 42 - 4 * len, y + 3, label, 0xffff);
}

static void ball_icon(u16 *fb, int x, int y, unsigned index) {
    static const u16 lids[NOTE_BALL_COUNT] = {
        0xf9a8, 0x3cbe, 0x6b70, 0x065e, 0xf799, 0x26ab, 0xfb20, 0x0db3, 0x66de, 0x7ee8
    };
    tile_icon(fb, 400, x, y - 2, NOTES_PARTY, 1);
    for (int j = 1; j <= 4; ++j)
        for (int i = 1; i < 11; ++i)
            if (s_tiles[NOTES_PARTY].pixels[j][i] == 'a')
                fill(fb, 400, x + i, y - 2 + j, 1, 1, lids[index]);
    if (index == 2 || index == 3) fill(fb, 400, x + 5, y - 1, 2, 3, 0xff05);
}
