/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Special date effects. Adapted from the SoulSilver New 3DS port
 * (soulsilver3ds/platform/celebrate.c, GPL-3.0-or-later). Particles
 * are a pure function of a frame counter and the console calendar.
 * Nothing here writes the party, the event work, or the .sav.
 *
 * Birthdays live only in the player's config.txt as birthdays=MM-DD,...
 * (up to 32). The log records a count, never the dates.
 * Holidays (public): Jan 1 fireworks, Feb 14 hearts, Mar 17 green rain,
 * Jul 1 red/white sparkles, Oct 31 wisps, Dec 25 snow. Effects play on
 * every overworld map (Unova has no Johto map table). celeb_test=N in
 * config.txt forces effect N for hardware checks (1..7).
 */
#include "celebrate.h"

#include "config.h"
#include "log.h"
#include "pbw2_follower_feed.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

enum { E_NONE, E_BDAY, E_FIREWORKS, E_HEARTS, E_GREEN, E_CANADA, E_WISPS, E_SNOW };
static const char *const kEffName[] = {
    "none", "birthday sparkle", "fireworks", "hearts", "green sparkle rain",
    "red/white sparkles", "ghost wisps", "snow",
};

static unsigned s_frame;
static int s_on = -1;
static int s_bdayN = -1;
static short s_bdayMD[32];

static unsigned hsh(unsigned a, unsigned b) {
    unsigned x = a * 2654435761u ^ (b + 0x9E3779B9u) * 2246822519u;
    x ^= x >> 15;
    x *= 2246822519u;
    x ^= x >> 13;
    x *= 3266489917u;
    x ^= x >> 16;
    return x;
}

static float frand(unsigned a, unsigned b) {
    return (hsh(a, b) & 0xFFFFu) / 65536.0f;
}

static void px(uint16_t *img, int width, int height, int x, int y, unsigned col, int a) {
    if (x < 0 || x >= width || y < 0 || y >= height || a <= 0) return;
    if (a > 16) a = 16;
    uint16_t d = img[y * width + x];
    int dr = (d >> 11) & 31, dg = (d >> 5) & 63, db = d & 31;
    int cr = (col & 255) * 31 / 255, cg = ((col >> 8) & 255) * 63 / 255, cb = ((col >> 16) & 255) * 31 / 255;
    int r = (dr * (16 - a) + cr * a) >> 4;
    int g = (dg * (16 - a) + cg * a) >> 4;
    int b = (db * (16 - a) + cb * a) >> 4;
    img[y * width + x] = (uint16_t)((r << 11) | (g << 5) | b);
}

static void star(uint16_t *img, int width, int height, int cx, int cy, int s, unsigned col, int a) {
    px(img, width, height, cx, cy, 0x00FFFFFFu, a);
    for (int k = 1; k <= s; k++) {
        int al = a - (k * a) / (s + 1);
        px(img, width, height, cx + k, cy, col, al);
        px(img, width, height, cx - k, cy, col, al);
        px(img, width, height, cx, cy + k, col, al);
        px(img, width, height, cx, cy - k, col, al);
    }
    if (s >= 2) {
        px(img, width, height, cx + 1, cy + 1, col, a / 2);
        px(img, width, height, cx - 1, cy + 1, col, a / 2);
        px(img, width, height, cx + 1, cy - 1, col, a / 2);
        px(img, width, height, cx - 1, cy - 1, col, a / 2);
    }
}

static void bday_load(void) {
    char buf[512];
    s_bdayN = 0;
    if (!PbW2_ConfigGetStr("birthdays", buf, (int)sizeof buf)) {
        Log_Line("CELEB", "0 birthday entries loaded from config.txt");
        return;
    }
    for (const char *p = buf; *p && s_bdayN < 32;) {
        int m = 0, d = 0, used = 0;
        if (sscanf(p, "%d%*[-/]%d%n", &m, &d, &used) >= 2 && used > 0 && m >= 1 && m <= 12 &&
            d >= 1 && d <= 31) {
            s_bdayMD[s_bdayN++] = (short)(m * 100 + d);
            p += used;
        } else {
            while (*p && *p != ',' && *p != ' ') p++;
        }
        while (*p == ',' || *p == ' ') p++;
    }
    Log_Line("CELEB", "%d birthday entr%s loaded from config.txt", s_bdayN,
             s_bdayN == 1 ? "y" : "ies");
}

static int effect_now(void) {
    static int cached = E_NONE, cachedDay = -1, lastLogged = -1;
    int test = PbW2_ConfigGetInt("celeb_test", 0);
    if (test >= 1 && test <= 7) {
        if (lastLogged != test) {
            lastLogged = test;
            Log_Line("CELEB", "celeb_test=%d forces '%s' on every map", test, kEffName[test]);
        }
        return test;
    }
    if (s_bdayN < 0) bday_load();
    time_t t = time(NULL);
    struct tm *lt = localtime(&t);
    if (!lt) return E_NONE;
    const int md = (lt->tm_mon + 1) * 100 + lt->tm_mday;
    if (md == cachedDay) return cached;
    cachedDay = md;
    int e = E_NONE;
    for (int i = 0; i < s_bdayN; i++) {
        if (s_bdayMD[i] == md) {
            e = E_BDAY;
            break;
        }
    }
    if (e == E_NONE) {
        switch (md) {
        case 101: e = E_FIREWORKS; break;
        case 214: e = E_HEARTS; break;
        case 317: e = E_GREEN; break;
        case 701: e = E_CANADA; break;
        case 1031: e = E_WISPS; break;
        case 1225: e = E_SNOW; break;
        default: break;
        }
    }
    cached = e;
    if (e != lastLogged) {
        lastLogged = e;
        if (e != E_NONE) Log_Line("CELEB", "effect '%s' active (field-wide)", kEffName[e]);
    }
    return e;
}

static void draw_birthday(uint16_t *img, int width, int height, int par) {
    static const unsigned pal[4] = {0x0070E0FF, 0x00FFFFFF, 0x0090E8FF, 0x00E8F8FF};
    for (int i = 0; i < 40; i++) {
        const int L = i % 3, len = 80 + (int)(hsh(i, 1) % 70);
        const unsigned age = (s_frame + hsh(i, 2) % (unsigned)len) % (unsigned)len;
        const unsigned k = (s_frame + hsh(i, 2) % (unsigned)len) / (unsigned)len;
        const float x = frand(i, k * 7 + 3) * (float)width;
        const float y = frand(i, k * 7 + 4) * (float)(height - 22) + age * 0.18f;
        const int tri = age < (unsigned)len / 2 ? (int)age : len - (int)age;
        const int s = tri * 4 / (len / 2 + 1);
        star(img, width, height, (int)x + par * (L - 1), (int)y, s, pal[hsh(i, k) & 3], 14);
    }
}

static void draw_fireworks(uint16_t *img, int width, int height, int par) {
    static const unsigned pal[5] = {0x0040D0FF, 0x0060E0FF, 0x0030C0F0, 0x0080E8FF, 0x0050D8FF};
    (void)height;
    for (int b = 0; b < 3; b++) {
        const unsigned per = 150, t0 = s_frame + (unsigned)b * 50, k = t0 / per, age = t0 % per;
        if (age > 80) continue;
        const float cx = 48 + frand(b, k) * (float)(width - 96), cy = 28 + frand(b, k + 99) * 70;
        const unsigned col = pal[hsh(b, k) % 5];
        const int a = 16 - (int)age * 16 / 80;
        for (int j = 0; j < 22; j++) {
            const float ang = j * (6.2831853f / 22) + frand(b + 7, k) * 0.3f;
            const float v = 1.2f + frand(j, k + b) * 0.9f;
            const float x = cx + cosf(ang) * v * age * 0.55f;
            const float y = cy + sinf(ang) * v * age * 0.55f + 0.0045f * age * age;
            px(img, width, height, (int)x + par, (int)y, col, a);
            px(img, width, height, (int)x + 1 + par, (int)y, col, a);
            px(img, width, height, (int)x + par, (int)y + 1, col, a);
        }
    }
}

static const unsigned char kHeart[6] = {0x36, 0x7F, 0x7F, 0x3E, 0x1C, 0x08};
static void draw_hearts(uint16_t *img, int width, int height, int par) {
    for (int i = 0; i < 16; i++) {
        const int L = i % 3;
        const float sp = 0.35f + 0.25f * (float)L, ph = frand(i, 5) * 230.0f;
        const float y = (float)height + 8.0f - fmodf(ph + s_frame * sp, (float)height + 38.0f);
        const float x = frand(i, 6) * (float)(width - 16) + 8.0f * sinf(s_frame * 0.025f + i * 1.3f);
        const unsigned col = (i & 1) ? 0x00A070FF : 0x00C0A0FF;
        for (int r = 0; r < 6; r++)
            for (int c = 0; c < 7; c++)
                if (kHeart[r] & (0x40 >> c))
                    px(img, width, height, (int)x + c + par * (L - 1), (int)y + r, col, 11);
    }
}

static void draw_rain(uint16_t *img, int width, int height, int par, int kind) {
    for (int i = 0; i < 40; i++) {
        const int L = i % 3;
        const float sp = 0.5f + 0.35f * (float)L, ph = frand(i, 11) * 215.0f;
        const float y = fmodf(ph + s_frame * sp, (float)height + 23.0f) - 12.0f;
        const float x = frand(i, 12) * (float)width + 5.0f * sinf(s_frame * 0.03f + i);
        unsigned col;
        if (kind == E_GREEN)
            col = (i % 6 == 0) ? 0x0060E0FF : (i & 1) ? 0x0050E040 : 0x0090FF90;
        else
            col = (i & 1) ? 0x002020E0 : 0x00FFFFFF;
        star(img, width, height, (int)x + par * (L - 1), (int)y, 1 + (i & 1), col, 12);
    }
}

static void draw_wisps(uint16_t *img, int width, int height, int par) {
    for (int i = 0; i < 14; i++) {
        const float sp = 0.25f + 0.1f * (float)(i % 3), ph = frand(i, 21) * 240.0f;
        const float y = (float)height + 10.0f - fmodf(ph + s_frame * sp, (float)height + 40.0f);
        const float x = frand(i, 22) * (float)(width - 20) + 10.0f * sinf(s_frame * 0.02f + i);
        const unsigned col = (i & 1) ? 0x00C040C0 : 0x00E070E0;
        int s = 2 + (i % 3);
        for (int k = s; k >= 0; k--)
            px(img, width, height, (int)x + par, (int)y, col, 12 - k * 2);
        star(img, width, height, (int)x + par, (int)y, s, col, 10);
    }
}

static void draw_snow(uint16_t *img, int width, int height, int par) {
    for (int i = 0; i < 36; i++) {
        const int L = i % 3;
        const float sp = 0.3f + 0.2f * (float)L, ph = frand(i, 31) * 220.0f;
        const float y = fmodf(ph + s_frame * sp, (float)height + 16.0f) - 8.0f;
        const float x = frand(i, 32) * (float)width + 6.0f * sinf(s_frame * 0.02f + i * 0.7f);
        px(img, width, height, (int)x + par * (L - 1), (int)y, 0x00FFFFFF, 14);
        px(img, width, height, (int)x + 1 + par * (L - 1), (int)y, 0x00FFFFFF, 8);
        px(img, width, height, (int)x + par * (L - 1), (int)y + 1, 0x00FFFFFF, 8);
    }
}

void Celeb_DrawRgb565(uint16_t *img, int width, int height, int eye) {
    if (!img || width < 16 || height < 16) return;
    int on = PbW2_ConfigGetBool("celebrations", false) ? 1 : 0;
    if (on != s_on) {
        s_on = on;
        Log_Line("CELEB", "celebrations=%d", s_on);
    }
    if (!s_on) return;
    /* Overworld only: a field frame was published and no script owns the
     * field. Settings / battles / menus leave the picture alone. */
    if (!g_PbW2FollowerFeed.valid || g_PbW2FollowerFeed.scriptOwnsField) return;
    const int e = effect_now();
    if (e == E_NONE) return;
    if (eye <= 0) s_frame++;
    const int par = eye > 0 ? 2 : eye < 0 ? -2 : 0;
    switch (e) {
    case E_BDAY: draw_birthday(img, width, height, par); break;
    case E_FIREWORKS: draw_fireworks(img, width, height, par); break;
    case E_HEARTS: draw_hearts(img, width, height, par); break;
    case E_GREEN: draw_rain(img, width, height, par, E_GREEN); break;
    case E_CANADA: draw_rain(img, width, height, par, E_CANADA); break;
    case E_WISPS: draw_wisps(img, width, height, par); break;
    case E_SNOW: draw_snow(img, width, height, par); break;
    default: break;
    }
}
