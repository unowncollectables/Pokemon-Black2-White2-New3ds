/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "companion.h"
#include "battle_notes.h"
#include "field_notes.h"

#include "config.h"
#include "g3_raster.h"
#include "hunt.h"
#include "log.h"
#include "settings.h"

#include <3ds.h>
#include <stdio.h>

enum { PAGE_NONE = 0, PAGE_HUNT = 1, PAGE_BATTLE = 2, PAGE_FIELD = 3 };

static int s_page;
static int s_browse;
static int s_huntOpenLogged;
static LightLock s_notesLock;
static BattleNotes s_published, s_book;
static unsigned s_tab, s_foe, s_player;

static unsigned s_fieldState, s_fieldTab, s_habitat;
static FieldNotes s_fieldCopy, s_fieldView;
static u64 s_fieldTick;
static bool s_fieldReady;

unsigned PbW2_FieldNotesState(void) {
    return __atomic_load_n(&s_fieldState, __ATOMIC_ACQUIRE);
}

void PbW2_FieldNotesClose(void) {
    __atomic_store_n(&s_fieldState, FIELD_NOTES_CLOSED, __ATOMIC_RELEASE);
}

void PbW2_FieldNotesPublish(const FieldNotes *notes) {
    LightLock_Lock(&s_notesLock);
    unsigned state = PbW2_FieldNotesState();
    if (state == FIELD_NOTES_REQUEST && notes) {
        s_fieldCopy = *notes;
        s_fieldTick = svcGetSystemTick();
        unsigned pending = FIELD_NOTES_REQUEST;
        __atomic_compare_exchange_n(&s_fieldState, &pending, FIELD_NOTES_SHOW, false,
                                    __ATOMIC_RELEASE, __ATOMIC_RELAXED);
    } else if (state == FIELD_NOTES_SHOW && !notes) {
        s_fieldTick = svcGetSystemTick();
    }
    LightLock_Unlock(&s_notesLock);
}

static int field_input(uint32_t down, uint32_t held) {
    if (s_page != PAGE_FIELD) {
        if (s_page != PAGE_NONE || !(down & KEY_ZL) || (held & KEY_TOUCH) ||
            PbW2_G3RasterInBattle() || PbW2_ConfigGetInt("zlzr_mode", 0) ||
            !PbW2_ConfigGetBool("field_notes", false)) return 0;
        s_fieldTab = 0;
        s_fieldReady = false;
        s_page = PAGE_FIELD;
        LightLock_Lock(&s_notesLock);
        s_fieldTick = svcGetSystemTick();
        __atomic_store_n(&s_fieldState, FIELD_NOTES_REQUEST, __ATOMIC_RELEASE);
        LightLock_Unlock(&s_notesLock);
        return 1;
    }

    /* A stopped field loop (native menu or cutscene) cannot keep
     * capturing buttons. Pass the very first touch to the game. */
    LightLock_Lock(&s_notesLock);
    unsigned state = PbW2_FieldNotesState();
    u64 age = svcGetSystemTick() - s_fieldTick;
    if (state == FIELD_NOTES_SHOW && !s_fieldReady) {
        s_fieldView = s_fieldCopy;
        s_habitat = FieldNotes_Step(&s_fieldView, FIELD_HABITATS - 1, 1);
        s_fieldReady = true;
    }
    LightLock_Unlock(&s_notesLock);
    bool dismiss = (down & (KEY_ZL | KEY_B)) != 0;
    if (dismiss || state == FIELD_NOTES_CLOSED || (held & KEY_TOUCH) ||
        PbW2_G3RasterInBattle() || age > SYSCLOCK_ARM11 / 4) {
        PbW2_FieldNotesClose();
        s_page = PAGE_NONE;
        return dismiss && !(held & KEY_TOUCH);
    }
    if (!s_fieldReady) return 1;
    if (down & (KEY_DRIGHT | KEY_R)) s_fieldTab = (s_fieldTab + 1) % 4;
    if (down & (KEY_DLEFT | KEY_L)) s_fieldTab = (s_fieldTab + 3) % 4;
    if (s_fieldTab == 2 && (down & (KEY_DUP | KEY_DDOWN)))
        s_habitat = FieldNotes_Step(&s_fieldView, s_habitat, down & KEY_DUP ? -1 : 1);
    return 1;
}

int PbW2_BattleNotesEnabled(void) {
    return PbW2_ConfigGetBool("battle_notes", false) && PbW2_ConfigGetBool("catch_overlay", true);
}

void PbW2_BattleNotesPublish(const BattleNotes *notes) {
    LightLock_Lock(&s_notesLock);
    if (notes) s_published = *notes;
    else s_published.foeCount = s_published.playerCount = 0;
    LightLock_Unlock(&s_notesLock);
}

int PbW2_DamageNotesEnabled(void) {
    if (!PbW2_ConfigGetBool("damage_notes", false) || !PbW2_BattleNotesEnabled()) return 0;
    LightLock_Lock(&s_notesLock);
    int enabled = s_published.foeCount && s_published.playerCount;
    LightLock_Unlock(&s_notesLock);
    return enabled;
}

void PbW2_DamageNotesPublish(const DamageNotes *damage) {
    LightLock_Lock(&s_notesLock);
    s_published.damage = *damage;
    LightLock_Unlock(&s_notesLock);
}

int PbW2_CatchNotesEnabled(void) {
    if (!PbW2_BattleNotesEnabled()) return 0;
    LightLock_Lock(&s_notesLock);
    int enabled = s_published.wild && s_published.foeCount == 1 && s_published.playerCount;
    LightLock_Unlock(&s_notesLock);
    return enabled;
}

void PbW2_CatchNotesPublish(const CatchNotes *odds) {
    LightLock_Lock(&s_notesLock);
    s_published.odds = *odds;
    LightLock_Unlock(&s_notesLock);
}

static void open_book(void) {
    s_tab = s_foe = s_player = 0;
    s_book.playerCount = s_book.foeCount = 0;
    if (!PbW2_BattleNotesEnabled()) return;
    LightLock_Lock(&s_notesLock);
    s_book = s_published;
    LightLock_Unlock(&s_notesLock);
    if (!PbW2_ConfigGetBool("damage_notes", false)) s_book.damage.turn = 0;
    if (!s_book.wild && s_book.foeCount) s_tab = 1;
}

void Companion_Init(void) {
    LightLock_Init(&s_notesLock);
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
        PbW2_FieldNotesClose();
        s_page = PAGE_NONE;
        return 0;
    }
    if (s_page == PAGE_FIELD || (down & KEY_ZL)) {
        int captured = field_input(down, held);
        if (captured || (held & KEY_TOUCH)) return captured;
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
            else {
                open_book();
                s_page = PAGE_BATTLE;
            }
            return 1;
        }
    }
    if (s_page == PAGE_BATTLE && s_book.foeCount) {
        LightLock_Lock(&s_notesLock);
        if (s_published.foeCount) {
            s_book.odds = s_published.odds;
            s_book.damage = s_published.damage;
        }
        LightLock_Unlock(&s_notesLock);
        if (!PbW2_ConfigGetBool("damage_notes", false)) s_book.damage.turn = 0;
        unsigned first = s_book.wild ? 0 : 1;
        unsigned last = s_book.damage.turn ? 5 : s_book.odds.turn ? 4 : s_book.playerCount ? 3 : 2;
        if (s_tab > last) s_tab = first;
        if (down & (KEY_DRIGHT | KEY_R)) {
            s_tab = s_tab == last ? first : s_tab + 1;
            if (s_tab == 4 && !s_book.odds.turn) ++s_tab;
        } else if (down & (KEY_DLEFT | KEY_L)) {
            s_tab = s_tab == first ? last : s_tab - 1;
            if (s_tab == 4 && !s_book.odds.turn) --s_tab;
        }
        if (s_tab >= 4) {
            if (down & KEY_B) s_page = PAGE_NONE;
            return 1;
        }
        unsigned *slot = s_tab == 3 ? &s_player : &s_foe;
        unsigned count = s_tab == 3 ? s_book.playerCount : s_book.foeCount;
        if (down & KEY_DUP) *slot = (*slot + count - 1) % count;
        if (down & KEY_DDOWN) *slot = (*slot + 1) % count;
    }
    if (s_page != PAGE_NONE && (down & KEY_B)) {
        s_page = PAGE_NONE;
        return 1;
    }
    return s_page != PAGE_NONE ? 1 : 0;
}

static void hunt_box(u16 *fb, int x, int y, int width, int height, u16 color) {
    if (x < 0 || y < 0 || width < 0 || height < 0 || x + width > 400 || y + height > 240) return;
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

static const char *const kTypes[] = {
    "Normal", "Fighting", "Flying", "Poison", "Ground", "Rock", "Bug", "Ghost", "Steel",
    "Fire", "Water", "Grass", "Electric", "Psychic", "Ice", "Dragon", "Dark"
};

static void draw_book(void) {
    static const char *const titles[] = {"HUNT", "OPPONENTS", "TYPE CHART", "YOUR PARTY", "CATCH ODDS", "DAMAGE EST."};
    static const char *const balls[NOTE_BALL_COUNT] = {
        "Poke", "Great", "Ultra", "Quick", "Timer", "Dusk", "Repeat", "Net", "Dive", "Nest"
    };
    static const char *const mult[] = {"0", "1/4", "1/2", "1x", "2x", "4x"};
    static const char *const stats[] = {"HP", "Attack", "Defense", "Speed", "Sp. Atk", "Sp. Def"};
    const BattleNoteMon *foe = &s_book.foe[s_foe];
    bool own = s_tab == 3;
    const BattleNoteMon *mon = own ? &s_book.player[s_player] : foe;
    char line[48];
    for (int eye = 0; eye < 2; ++eye) {
        if (eye && !gfxIs3D()) break;
        u16 stride, width;
        u16 *fb = (u16 *)gfxGetFramebuffer(GFX_TOP, eye ? GFX_RIGHT : GFX_LEFT, &stride, &width);
        if (!fb || stride != 240 || width != 400) continue;
        hunt_box(fb, 12, 46, 376, 180, 0x10e5);
        hunt_box(fb, 12, 46, 376, 23, 0x1b4d);
        draw_text(fb, 240, 22, 54, titles[s_tab], 0xffff);
        if (s_tab == 5)
            snprintf(line, sizeof line, "#%03u vs #%03u   Turn %u", s_book.damage.attacker,
                     s_book.damage.target, s_book.damage.turn);
        else
            snprintf(line, sizeof line, "%s  Lv %u   %u/%u", mon->name, mon->level,
                     (own ? s_player : s_foe) + 1, own ? s_book.playerCount : s_book.foeCount);
        draw_text(fb, 240, 165, 54, line, 0xffff);
        if (s_tab == 1) {
            unsigned start = (s_foe / 6) * 6;
            for (unsigned i = start; i < s_book.foeCount && i < start + 6; ++i) {
                const BattleNoteMon *m = &s_book.foe[i];
                unsigned y = 75 + (i - start) * 18;
                if (i == s_foe) hunt_box(fb, 18, y, 364, 16, 0x234b);
                const char *a = m->type[0] < 17 ? kTypes[m->type[0]] : "?";
                const char *b = m->type[1] < 17 ? kTypes[m->type[1]] : "?";
                bool dual = m->type[0] != m->type[1];
                snprintf(line, sizeof line, "#%03u %-10s Lv%3u  %s%s%s", m->species, m->name, m->level,
                         a, dual ? "/" : "", dual ? b : "");
                draw_text(fb, 240, 24, y + 4, line, 0xffff);
            }
            draw_text(fb, 240, 23, 189, "Team at battle start", 0x9e37);
        } else if (s_tab == 2) {
            bool known = mon->type[0] < 17 && mon->type[1] < 17;
            for (unsigned i = 0; i < 17; ++i) {
                unsigned x = 22 + 122 * (i / 6), y = 80 + 18 * (i % 6);
                unsigned effect = mon->matchup[i];
                draw_text(fb, 240, x, y, kTypes[i], 0xffff);
                draw_text(fb, 240, x + 77, y, known && effect < 6 ? mult[effect] : "?",
                          effect > 3 ? 0x7ff5 : effect < 3 ? 0xff4b : 0xbefb);
            }
            draw_text(fb, 240, 23, 189, "Base types only. No abilities or effects.", 0x9e37);
        } else if (s_tab == 5) {
            const DamageNotes *damage = &s_book.damage;
            snprintf(line, sizeof line, "Move slot   PP   Power    Foe HP %u", damage->hp);
            draw_text(fb, 240, 23, 76, line, 0x9e37);
            for (unsigned i = 0; i < 4; ++i) {
                const DamageMove *row = &damage->moves[i];
                unsigned y = 94 + i * 20;
                if (row->kind == NOTE_EMPTY) continue;
                const char *type = row->type < 17 ? kTypes[row->type] : "?";
                snprintf(line, sizeof line, "%u %-8s  %2u", i + 1, type, row->pp);
                draw_text(fb, 240, 23, y, line, row->pp ? 0xffff : 0x9e37);
                if (row->kind == NOTE_DAMAGE) {
                    snprintf(line, sizeof line, "%3u      %u-%u HP", row->power, row->low, row->high);
                    draw_text(fb, 240, 161, y, line, row->pp ? 0x7ff5 : 0x9e37);
                } else {
                    draw_text(fb, 240, 161, y, row->kind == NOTE_STATUS ? "Status" : "Special rules", 0x9e37);
                }
            }
            draw_text(fb, 240, 23, 175, "Per hit, no crit. Items, screens and", 0x9e37);
            draw_text(fb, 240, 23, 188, "most abilities excluded.", 0x9e37);
        } else if (s_tab == 4) {
            const CatchNotes *odds = &s_book.odds;
            snprintf(line, sizeof line, "Turn %u    HP %u/%u    Per throw", odds->turn, odds->hp, odds->maxHP);
            draw_text(fb, 240, 23, 76, line, 0x9e37);
            unsigned best = 0;
            for (unsigned i = 0; i < NOTE_BALL_COUNT; ++i)
                if (odds->tenths[i] > best) best = odds->tenths[i];
            for (unsigned i = 0; i < NOTE_BALL_COUNT; ++i) {
                unsigned x = 23 + 184 * (i / 5), y = 94 + 18 * (i % 5);
                unsigned chance = odds->tenths[i];
                snprintf(line, sizeof line, "%-6s Ball  %3u.%u%%", balls[i], chance / 10, chance % 10);
                draw_text(fb, 240, x, y, line, chance == best ? 0x7ff5 : 0xffff);
            }
            draw_text(fb, 240, 23, 189, "At turn start. Includes critical catches.", 0x9e37);
        } else {
            unsigned sum = 0;
            for (int i = 0; i < 6; ++i) {
                unsigned x = 23 + 184 * (i / 3), y = 79 + 35 * (i % 3);
                sum += mon->ev[i];
                snprintf(line, sizeof line, "%-7s IV%3u EV%4u", stats[i], mon->iv[i], mon->ev[i]);
                draw_text(fb, 240, x, y, line, 0xffff);
                hunt_box(fb, x, y + 14, 155, 4, 0x21a8);
                hunt_box(fb, x, y + 14, mon->iv[i] * 5, 4, 0x56f5);
            }
            snprintf(line, sizeof line, "IV bars    Total EVs %u    At entry", sum);
            draw_text(fb, 240, 23, 189, line, 0x9e37);
        }
        hunt_box(fb, 20, 203, 360, 1, 0x32ac);
        draw_text(fb, 240, 23, 211, s_tab >= 4 ? "< > Page                      B Close" :
                  "< > Page    Up/Down Select    B Close", 0xbefb);
    }
}

static void draw_field_notes(void) {
    static const char *const titles[] = {"PARTY", "BAG", "ENCOUNTERS", "DAY CARE"};
    static const char *const seasons[] = {"Spring", "Summer", "Autumn", "Winter"};
    static const char *const habitats[] = {
        "Grass", "Dark grass", "Shaking grass", "Surf", "Rippling surf", "Fishing", "Rippling fishing"
    };
    static const char *const supplies[FIELD_SUPPLIES] = {
        "Poke Ball", "Great Ball", "Ultra Ball", "Quick Ball", "Dusk Ball", "Timer Ball",
        "Potion", "Super Pot.", "Hyper Pot.", "Max Potion", "Full Rest.", "Full Heal",
        "Revive", "Max Revive", "Repel", "Super Rep.", "Max Repel", "Escape Rope"
    };
    const FieldNotes *f = &s_fieldView;
    char line[48];
    if (!s_fieldReady || PbW2_FieldNotesState() != FIELD_NOTES_SHOW) return;
    for (int eye = 0; eye < 2; ++eye) {
        if (eye && !gfxIs3D()) break;
        u16 stride, width;
        u16 *fb = (u16 *)gfxGetFramebuffer(GFX_TOP, eye ? GFX_RIGHT : GFX_LEFT, &stride, &width);
        if (!fb || stride != 240 || width != 400) continue;
        hunt_box(fb, 12, 46, 376, 180, 0x10e5);
        hunt_box(fb, 12, 46, 376, 23, 0x1b4d);
        draw_text(fb, 240, 22, 54, titles[s_fieldTab], 0xffff);
        snprintf(line, sizeof line, "%s   Zone %u   %u/4", f->season < 4 ? seasons[f->season] : "-",
                 f->zone, s_fieldTab + 1);
        draw_text(fb, 240, 176, 54, line, 0xbefb);
        if (s_fieldTab == 0) {
            if (!f->partyCount) draw_text(fb, 240, 24, 88, "No party members", 0x9e37);
            for (unsigned i = 0; i < f->partyCount; ++i) {
                const FieldNoteMon *m = &f->party[i];
                unsigned y = 78 + i * 20;
                if (m->egg) snprintf(line, sizeof line, "%u  Egg          Cycles %u", i + 1, m->friendship);
                else snprintf(line, sizeof line, "%u  %-10s Lv%3u  %3u/%3u", i + 1, m->name, m->level, m->hp, m->maxHp);
                draw_text(fb, 240, 23, y, line, 0xffff);
                if (m->egg || !m->maxHp) continue;
                unsigned hp = m->hp > m->maxHp ? m->maxHp : m->hp;
                hunt_box(fb, 266, y + 1, 108, 6, 0x21a8);
                hunt_box(fb, 266, y + 1, hp * 108 / m->maxHp, 6,
                         hp * 5 <= m->maxHp ? 0xff4b : hp * 2 <= m->maxHp ? 0xff15 : 0x56f5);
            }
        } else if (s_fieldTab == 1) {
            if (!f->hasBag) draw_text(fb, 240, 23, 88, "Bag unavailable", 0x9e37);
            else for (unsigned i = 0; i < FIELD_SUPPLIES; ++i) {
                snprintf(line, sizeof line, "%-11s%3u", supplies[i], f->items[i]);
                draw_text(fb, 240, 21 + 121 * (i / 6), 78 + 20 * (i % 6), line,
                          f->items[i] ? 0xffff : 0x9e37);
            }
        } else if (s_fieldTab == 2) {
            const FieldNoteHabitat *h = &f->habitats[s_habitat];
            if (!h->count) draw_text(fb, 240, 23, 85, "No local encounter tables", 0x9e37);
            else {
                snprintf(line, sizeof line, "%-17s Level range / Base odds", habitats[s_habitat]);
                draw_text(fb, 240, 23, 76, line, 0x9e37);
                for (unsigned i = 0; i < h->count; ++i) {
                    const FieldNoteSlot *m = &h->slots[i];
                    char form[6] = "";
                    if (m->form == 31) snprintf(form, sizeof form, "Any");
                    else if (m->form) snprintf(form, sizeof form, "F%u", m->form);
                    snprintf(line, sizeof line, "#%03u %-3s %u-%u %3u%%", m->species, form, m->low, m->high, m->percent);
                    draw_text(fb, 240, 23 + 181 * (i / 6), 94 + 17 * (i % 6), line, 0xffff);
                }
            }
        } else {
            if (f->hasDaycare) {
                snprintf(line, sizeof line, "Deposited   %u / 2", f->daycareCount);
                draw_text(fb, 240, 23, 81, line, 0xffff);
                draw_text(fb, 240, 208, 81, f->eggReady ? "Egg ready" : "No egg waiting",
                          f->eggReady ? 0x7ff5 : 0x9e37);
            } else draw_text(fb, 240, 23, 81, "Day care unavailable", 0x9e37);
            draw_text(fb, 240, 23, 106, "Party        Friendship / Egg cycles", 0x9e37);
            for (unsigned i = 0; i < f->partyCount; ++i) {
                const FieldNoteMon *m = &f->party[i];
                snprintf(line, sizeof line, "%-10s  %3u", m->egg ? "Egg" : m->name, m->friendship);
                draw_text(fb, 240, 23 + 182 * (i / 3), 126 + 22 * (i % 3), line, 0xffff);
            }
        }
        hunt_box(fb, 20, 203, 360, 1, 0x32ac);
        draw_text(fb, 240, 23, 211, s_fieldTab == 2 ? "< > Page   Up/Down Habitat   B Close" :
                  "< > Page                    ZL/B Close", 0xbefb);
    }
}

void Companion_Draw(void) {
    if (s_page == PAGE_NONE) return;
    if (s_page == PAGE_FIELD) {
        draw_field_notes();
        return;
    }
    if (s_page == PAGE_HUNT && PbW2_ConfigGetBool("hunt_history", false)) {
        draw_history();
        return;
    }
    if (s_page == PAGE_BATTLE && s_tab && s_book.foeCount) {
        draw_book();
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
        if (s_book.foeCount)
            lines[n++] = s_book.odds.turn ? "< > Teams, types, IVs and catch odds" : "< > Teams, types and IVs";
        if (sp && PbW2_ConfigGetBool("hunt_stats", true) && PbW2_ConfigGetInt("zlzr_mode", 0) == 0)
            lines[n++] = "ZR  Hunt page";
    }
    draw_lines(lines, n);
}
