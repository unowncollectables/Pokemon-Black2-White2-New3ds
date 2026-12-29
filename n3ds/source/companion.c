/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "companion.h"
#include "battle_notes.h"
#include "field_notes.h"
#include "note_labels.h"
#include "notes_panel.h"
#include <string.h>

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
static unsigned s_member, s_pocket, s_bagPage, s_trailPage;
static bool s_missing, s_detail, s_showPath;
static FieldNotes s_fieldCopy, s_fieldView;
static u64 s_fieldTick;
static bool s_fieldReady, s_boxDetail;
static unsigned s_boxSlot, s_pcChoice;
static bool s_pcMenu;
static FieldRequest s_request;

int PbW2_FieldNotesRequest(FieldRequest *request) {
    LightLock_Lock(&s_notesLock);
    int active = PbW2_FieldNotesState() == FIELD_NOTES_REQUEST &&
                 svcGetSystemTick() - s_fieldTick <= SYSCLOCK_ARM11 / 4;
    if (active) *request = s_request;
    LightLock_Unlock(&s_notesLock);
    return active;
}

/* Consume once, including on rejection. A close or touch cancels a
 * pending launch before the provider gets here. */
int PbW2_FieldNotesTakePC(unsigned generation, unsigned zone, unsigned *mode) {
    int ok = 0;
    LightLock_Lock(&s_notesLock);
    unsigned pending = FIELD_NOTES_REQUEST;
    if (s_request.action == NOTE_PC &&
        __atomic_compare_exchange_n(&s_fieldState, &pending, FIELD_NOTES_CLOSED, false,
                                    __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        if (svcGetSystemTick() - s_fieldTick <= SYSCLOCK_ARM11 / 4 && s_fieldCopy.boxReady &&
            FieldNotes_CanLaunchPC(s_request.index, s_fieldCopy.pcAccess, s_request.generation,
                                   s_fieldCopy.zone, generation, zone)) {
            *mode = s_request.index;
            ok = 1;
        }
    }
    LightLock_Unlock(&s_notesLock);
    return ok;
}

int PbW2_FieldNotesTakeFly(unsigned generation, unsigned zone, FieldRequest *request) {
    int ok = 0;
    LightLock_Lock(&s_notesLock);
    unsigned pending = FIELD_NOTES_REQUEST;
    if (s_request.action == NOTE_FLY &&
        __atomic_compare_exchange_n(&s_fieldState, &pending, FIELD_NOTES_CLOSED, false,
                                    __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        if (svcGetSystemTick() - s_fieldTick <= SYSCLOCK_ARM11 / 4 &&
            s_fieldCopy.zone == zone && s_fieldCopy.generation == generation &&
            s_fieldCopy.flyAccess == FLY_READY && s_fieldCopy.partyCount <= 6) {
            for (unsigned i = 0; i < s_fieldCopy.partyCount; ++i) {
                if ((s_fieldCopy.flyMask & (1u << i)) &&
                    FieldNotes_Matches(&s_request, &s_fieldCopy.party[i], generation)) {
                    *request = s_request;
                    ok = 1;
                    break;
                }
            }
        }
    }
    LightLock_Unlock(&s_notesLock);
    return ok;
}

/* Send only a slot identity and a map generation to the game thread.
 * A late reply must not replace the snapshot from a newer ZL press. */
static void field_request(unsigned action, unsigned index, const FieldNoteMon *mon) {
    LightLock_Lock(&s_notesLock);
    unsigned expected = action == NOTE_OPEN ? FIELD_NOTES_CLOSED : FIELD_NOTES_SHOW;
    if (__atomic_compare_exchange_n(&s_fieldState, &expected, FIELD_NOTES_REQUEST, false,
                                    __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
        s_request = (FieldRequest){s_request.ticket + 1, action, index, s_fieldView.generation,
                                   mon ? mon->pid : 0, mon ? mon->species : 0};
        s_fieldReady = false;
        s_fieldTick = svcGetSystemTick();
    }
    LightLock_Unlock(&s_notesLock);
}

unsigned PbW2_FieldNotesState(void) {
    return __atomic_load_n(&s_fieldState, __ATOMIC_ACQUIRE);
}

void PbW2_FieldNotesClose(void) {
    __atomic_store_n(&s_fieldState, FIELD_NOTES_CLOSED, __ATOMIC_RELEASE);
}

void PbW2_FieldNotesPublishSized(const FieldNotes *notes, unsigned bytes) {
    if (bytes != sizeof *notes) {
        PbW2_FieldNotesClose();
        return;
    }
    LightLock_Lock(&s_notesLock);
    unsigned state = PbW2_FieldNotesState();
    if (state == FIELD_NOTES_REQUEST && notes && notes->ticket == s_request.ticket) {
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

bool Companion_FieldPanelOpen(void) {
    return s_page == PAGE_FIELD && s_fieldReady && PbW2_FieldNotesState() == FIELD_NOTES_SHOW;
}

static void field_page(unsigned page) {
    s_pcMenu = false;
    s_fieldTab = page;
    if (page == NOTES_BOX && !s_fieldView.boxReady && s_fieldView.boxCount)
        field_request(NOTE_BOX, s_fieldView.boxIndex, NULL);
}

static int field_input(uint32_t down, uint32_t held) {
    if (s_page != PAGE_FIELD) {
        if (s_page != PAGE_NONE || !(down & KEY_ZL) || (held & KEY_TOUCH) ||
            PbW2_G3RasterInBattle() || PbW2_ConfigGetInt("zlzr_mode", 0) ||
            !PbW2_ConfigGetBool("field_notes", false)) return 0;
        s_fieldTab = NOTES_PARTY;
        s_member = s_pocket = s_bagPage = s_trailPage = 0;
        s_missing = s_detail = s_showPath = false;
        s_boxSlot = 0;
        s_pcMenu = s_boxDetail = false;
        s_pcChoice = PC_MOVE;
        s_page = PAGE_FIELD;
        field_request(NOTE_OPEN, 0, NULL);
        return 1;
    }

    /* A stopped field loop (native menu or cutscene) cannot keep
     * capturing buttons. Don't pass a tap meant for the panel through. */
    LightLock_Lock(&s_notesLock);
    unsigned state = PbW2_FieldNotesState();
    u64 age = svcGetSystemTick() - s_fieldTick;
    if (state == FIELD_NOTES_SHOW && !s_fieldReady) {
        s_fieldView = s_fieldCopy;
        if (s_request.action == NOTE_OPEN)
            s_habitat = FieldNotes_Step(&s_fieldView, FIELD_HABITATS - 1, 1);
        if (s_member >= s_fieldView.partyCount) s_member = 0;
        s_fieldReady = true;
    }
    LightLock_Unlock(&s_notesLock);
    bool dismiss = (down & KEY_ZL) || ((down & KEY_B) && (!s_pcMenu || !s_fieldReady));
    if (dismiss || state == FIELD_NOTES_CLOSED || PbW2_G3RasterInBattle() || age > SYSCLOCK_ARM11 / 4) {
        PbW2_FieldNotesClose();
        s_page = PAGE_NONE;
        return dismiss || (held & KEY_TOUCH);
    }
    if (held & KEY_TOUCH) {
        if (down & KEY_TOUCH) {
            if (!s_fieldReady || state != FIELD_NOTES_SHOW) {
                /* Preserve cancellation of a pending PC/Fly request. */
                PbW2_FieldNotesClose();
                s_page = PAGE_NONE;
            } else {
                touchPosition touch = {0};
                hidTouchRead(&touch);
                int page = NotesPanel_Hit(touch.px, touch.py);
                if (page == PANEL_CLOSE) {
                    PbW2_FieldNotesClose();
                    s_page = PAGE_NONE;
                } else if (page >= 0) {
                    field_page((unsigned)page);
                }
            }
        }
        return 1;
    }
    if (!s_fieldReady) return 1;
    int horizontal = (down & (KEY_DRIGHT | KEY_R)) ? 1 : (down & (KEY_DLEFT | KEY_L)) ? -1 : 0;
    int vertical = (down & KEY_DDOWN) ? 1 : (down & KEY_DUP) ? -1 : 0;
    if (s_pcMenu) {
        if (down & (KEY_B | KEY_START)) s_pcMenu = false;
        else if (s_fieldView.pcAccess == PC_READY) {
            if (vertical) s_pcChoice = FieldNotes_Cycle(s_pcChoice, vertical, PC_MODES);
            else if (down & KEY_A) field_request(NOTE_PC, s_pcChoice, NULL);
        }
    } else if (horizontal) {
        field_page(FieldNotes_Cycle(s_fieldTab, horizontal, NOTES_TABS));
    } else if (s_fieldTab == NOTES_BOX && s_fieldView.boxReady) {
        if ((down & KEY_START) && s_fieldView.pcAccess != PC_OFF) {
            s_pcMenu = true;
            s_pcChoice = PC_MOVE;
        } else if (down & (KEY_A | KEY_Y)) {
            int step = (down & KEY_A) ? 1 : -1;
            field_request(NOTE_BOX, FieldNotes_Cycle(s_fieldView.boxIndex, step, s_fieldView.boxCount), NULL);
        } else if (vertical) s_boxSlot = FieldNotes_Cycle(s_boxSlot, vertical, NOTE_BOX_SIZE);
        else if (down & KEY_X) s_boxDetail = !s_boxDetail;
    } else if (s_fieldTab == NOTES_PARTNER && s_fieldView.partyCount) {
        if (vertical) {
            s_member = FieldNotes_Cycle(s_member, vertical, s_fieldView.partyCount);
            s_fieldView.callMissed = 0;
        } else if (s_fieldView.canWalk) {
            const FieldNoteMon *m = &s_fieldView.party[s_member];
            if (m->hp && !m->egg) {
                if (down & KEY_A) field_request(NOTE_WALK, m->slot, m);
                else if ((down & KEY_X) && s_fieldView.walker == m->slot + 1u)
                    field_request(NOTE_CALL, m->slot, m);
            }
        }
    } else if (s_fieldTab <= NOTES_MOVES) {
        if (vertical) s_member = FieldNotes_Cycle(s_member, vertical, s_fieldView.partyCount);
        if (down & KEY_A) s_fieldTab = (s_fieldTab + 1) % (NOTES_MOVES + 1);
        else if (s_fieldTab == NOTES_PARTY && (down & KEY_X)) {
            const FieldNoteMon *flyer = FieldNotes_Flyer(&s_fieldView, s_member);
            if (flyer) field_request(NOTE_FLY, flyer->slot, flyer);
        }
    } else if (s_fieldTab == NOTES_BAG) {
        if (down & KEY_A) {
            s_pocket = (s_pocket + 1) % (NOTE_POCKETS + 1);
            s_bagPage = 0;
        } else if ((vertical || (down & KEY_Y)) && s_pocket) {
            unsigned n = s_fieldView.pocket[s_pocket] - s_fieldView.pocket[s_pocket - 1];
            unsigned pages = (n + NOTE_ROWS - 1) / NOTE_ROWS;
            if (vertical) s_bagPage = FieldNotes_Cycle(s_bagPage, vertical, pages);
            else s_bagPage = s_bagPage + 5 < pages ? s_bagPage + 5 : 0;
        }
    } else if (s_fieldTab == NOTES_WILD) {
        if (vertical) s_habitat = FieldNotes_Step(&s_fieldView, s_habitat, vertical);
        if ((down & KEY_A) && s_fieldView.hasDex) s_missing = !s_missing;
        if (down & KEY_Y) s_detail = !s_detail;
    } else if (s_fieldTab == NOTES_TRAIL) {
        if (down & KEY_A) s_showPath = !s_showPath;
        if (vertical && !s_showPath)
            s_trailPage = FieldNotes_Cycle(s_trailPage, vertical, (s_fieldView.trail.count + NOTE_ROWS - 1) / NOTE_ROWS);
    }
    return 1;
}

int PbW2_BattleNotesEnabled(void) {
    return PbW2_ConfigGetBool("battle_notes", false) && PbW2_ConfigGetBool("catch_overlay", true);
}

void PbW2_BattleNotesPublishSized(const BattleNotes *notes, unsigned bytes) {
    if (bytes != sizeof *notes) notes = NULL;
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

#include "notes_art.h"

void Companion_DrawFieldPanel(void) {
    u16 stride, width;
    u16 *fb = (u16 *)gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, &stride, &width);
    if (fb && stride == 240 && width == 320) field_panel(fb, s_fieldTab);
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
    bool history = PbW2_ConfigGetBool("hunt_history", false);
    int species = history && s_browse ? s_browse : active;
    int enc = 0, streak = 0, resets = 0, shinies = 0, mins = 0;
    if (history && !species) species = PbW2_HuntStep(0, 1);
    int found = PbW2_HuntGet(species, &enc, &streak, &resets, &shinies, &mins);
    const char *labels[] = {"ENCOUNTERS", "SINCE SHINY", "SHINIES", "SOFT RESETS"};
    int values[] = {enc, streak, shinies, resets};
    char line[48];
    for (int eye = 0; eye < 2; ++eye) {
        if (eye && !gfxIs3D()) break;
        u16 stride, width;
        u16 *fb = (u16 *)gfxGetFramebuffer(GFX_TOP, eye ? GFX_RIGHT : GFX_LEFT, &stride, &width);
        if (!fb || stride != 240 || width != 400) continue;
        plate(fb, 400, 38, 46, 324, 168, 0x6659, 0x0906);
        hunt_box(fb, 40, 49, 320, 25, 0x126d);
        tile_icon(fb, 400, 48, 55, NOTES_WILD, 1);
        caption(fb, 400, 64, 53, 137, species == active ? "CURRENT HUNT" : "HUNT HISTORY", 0xffff);
        if (found) {
            snprintf(line, sizeof line, "%-11.11s #%03d", note_species(species), species);
            draw_text(fb, 240, 213, 57, line, 0xffff);
            for (int i = 0; i < 4; ++i) {
                int x = 50 + (i & 1) * 153, y = 81 + (i / 2) * 41;
                plate(fb, 400, x, y, 147, 37, 0x32ac, 0x19a8);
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
        draw_text(fb, 240, 54, 195, history ? "< > Browse    A Current    B Close" : "ZR / B   Close", 0xbefb);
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
        notebook(fb, titles[s_tab], s_tab == 4 ? NOTES_PARTY : s_tab == 3 ? NOTES_TRAINING : NOTES_MOVES);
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
                plate(fb, 400, 18, y, 364, 16, i == s_foe ? 0xff4b : 0x21a8, i == s_foe ? 0x234b : 0x1169);
                const char *a = m->type[0] < 17 ? kTypes[m->type[0]] : "?";
                const char *b = m->type[1] < 17 ? kTypes[m->type[1]] : "?";
                bool dual = m->type[0] != m->type[1];
                snprintf(line, sizeof line, "#%03u %-10s Lv%3u", m->species, m->name, m->level);
                draw_text(fb, 240, 24, y + 4, line, 0xffff);
                type_badge(fb, 209, y + 1, m->type[0], a);
                if (dual) type_badge(fb, 295, y + 1, m->type[1], b);
            }
            draw_text(fb, 240, 23, 189, "Team at battle start", 0x9e37);
        } else if (s_tab == 2) {
            bool known = mon->type[0] < 17 && mon->type[1] < 17;
            for (unsigned i = 0; i < 17; ++i) {
                unsigned x = 22 + 122 * (i / 6), y = 80 + 18 * (i % 6);
                unsigned effect = mon->matchup[i];
                type_badge(fb, x, y - 3, i, kTypes[i]);
                draw_text(fb, 240, x + 85, y, known && effect < 6 ? mult[effect] : "?",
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
                    if (damage->hp) {
                        unsigned lo = row->low < damage->hp ? row->low : damage->hp;
                        unsigned hi = row->high < damage->hp ? row->high : damage->hp;
                        hunt_box(fb, 23, y + 11, 350, 4, 0x21aa);
                        hunt_box(fb, 23, y + 11, hi * 350 / damage->hp, 4, 0xd523);
                        hunt_box(fb, 23, y + 11, lo * 350 / damage->hp, 4, 0x47b6);
                    }
                } else {
                    draw_text(fb, 240, 161, y, row->kind == NOTE_STATUS ? "Status" : "Special rules", 0x9e37);
                }
            }
            draw_text(fb, 240, 23, 175, "Min / max per hit. No crits, items,", 0x9e37);
            draw_text(fb, 240, 23, 188, "screens or most abilities.", 0x9e37);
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
                u16 color = chance && chance == best ? 0x7ff5 : 0xffff;
                ball_icon(fb, x, y, i);
                snprintf(line, sizeof line, "%-6s %3u.%u%%", balls[i], chance / 10, chance % 10);
                draw_text(fb, 240, x + 17, y, line, color);
                hunt_box(fb, x + 17, y + 10, 149, 3, 0x21aa);
                hunt_box(fb, x + 17, y + 10, 149 * (chance > 1000 ? 1000 : chance) / 1000, 3, 0x4eb9);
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
    static const char *const titles[] = {
        "PARTY", "TRAINING", "MOVES", "BAG", "ENCOUNTERS", "DAY CARE", "TRAINER", "TODAY", "TRAVEL LOG", "PC BOXES", "PARTNER"
    };
    static const char *const seasons[] = {"Spring", "Summer", "Autumn", "Winter"};
    static const char *const habitats[] = {
        "Grass", "Dark grass", "Shaking grass", "Surf", "Rippling surf", "Fishing", "Rippling fishing"
    };
    static const char *const supplies[FIELD_SUPPLIES] = {
        "Poke Ball", "Great Ball", "Ultra Ball", "Quick Ball", "Dusk Ball", "Timer Ball",
        "Potion", "Super Pot.", "Hyper Pot.", "Max Potion", "Full Rest.", "Full Heal",
        "Revive", "Max Revive", "Repel", "Super Rep.", "Max Repel", "Escape Rope"
    };
    static const char *const pockets[] = {"Supplies", "Items", "Medicine", "TMs / HMs", "Berries", "Key items"};
    static const char *const stats[] = {"HP", "Attack", "Defense", "Speed", "Sp. Atk", "Sp. Def"};
    const FieldNotes *f = &s_fieldView;
    char line[64], flyHint[46];
    if (!s_fieldReady || PbW2_FieldNotesState() != FIELD_NOTES_SHOW) return;
    const u16 ink = 0xffff, muted = 0x9e37, accent = 0x7ff5, gold = 0xff4b;
    for (int eye = 0; eye < 2; ++eye) {
        if (eye && !gfxIs3D()) break;
        u16 stride, width;
        u16 *fb = (u16 *)gfxGetFramebuffer(GFX_TOP, eye ? GFX_RIGHT : GFX_LEFT, &stride, &width);
        if (!fb || stride != 240 || width != 400) continue;
        const char *hint = "< > Page                        ZL/B Close";
        notebook(fb, titles[s_fieldTab], s_fieldTab);
        snprintf(line, sizeof line, "%-22.22s %u/%u", note_zones(f->zone), s_fieldTab + 1, NOTES_TABS);
        draw_text(fb, 240, 151, 54, line, 0xbefb);
        for (unsigned i = 0; i < NOTES_TABS; ++i)
            hunt_box(fb, 12 + i * (376 / NOTES_TABS), 68, 376 / NOTES_TABS - 1, 2, i == s_fieldTab ? accent : 0x21a8);
        if ((s_fieldTab <= NOTES_MOVES || s_fieldTab == NOTES_PARTNER) && !f->partyCount) {
            draw_text(fb, 240, 23, 88, "No party members", muted);
        } else if (s_fieldTab == NOTES_PARTY) {
            hint = "< > Page   Up/Down Select   A Stats   B Exit";
            const FieldNoteMon *flyer = FieldNotes_Flyer(f, s_member);
            if (flyer) {
                snprintf(flyHint, sizeof flyHint, "< > Page  A Stats  X Fly %-10.10s B Exit", flyer->name);
                hint = flyHint;
            } else if (f->flyAccess == FLY_BLOCKED) hint = "< > Page  A Stats   Can't fly here   B Exit";
            else if (f->flyAccess == FLY_READY) hint = "< > Page  A Stats   Need a flyer    B Exit";
            for (unsigned i = f->partyCount; i < 6; ++i) {
                int x = 17 + 185 * (i % 2), y = 74 + 43 * (i / 2);
                plate(fb, 400, x, y, 181, 39, 0x19e9, 0x1127);
                hunt_box(fb, x + 83, y + 18, 15, 3, 0x226c);
            }
            for (unsigned i = 0; i < f->partyCount && i < 6; ++i) {
                const FieldNoteMon *m = &f->party[i];
                int x = 17 + 185 * (i % 2), y = 74 + 43 * (i / 2);
                bool on = i == s_member;
                u16 rim = on ? 0xff4b : 0x3391;
                plate(fb, 400, x, y, 181, 39, rim, on ? 0x1b0f : 0x1169);
                tile_icon(fb, 400, x + 6, y + 5, m->egg ? NOTES_CARE : NOTES_PARTY, 1);
                draw_text(fb, 240, x + 24, y + 7, m->egg ? "Egg" : m->name, m->shiny ? gold : ink);
                if (on) hunt_box(fb, x + 2, y + 4, 2, 31, gold);
                if (m->egg) {
                    snprintf(line, sizeof line, "Cycles %u", m->friendship);
                    draw_text(fb, 240, x + 24, y + 23, line, muted);
                    continue;
                }
                snprintf(line, sizeof line, "Lv%3u", m->level);
                draw_text(fb, 240, x + 133, y + 7, line, muted);
                unsigned hp = m->hp > m->maxHp ? m->maxHp : m->hp;
                u16 color = hp * 5 <= m->maxHp ? 0xfaca : hp * 2 <= m->maxHp ? gold : 0x4fb2;
                hunt_box(fb, x + 9, y + 21, 94, 10, 0x0884);
                unsigned bar = m->maxHp ? (hp * 90 + m->maxHp - 1) / m->maxHp : 0;
                hunt_box(fb, x + 11, y + 23, bar, 6, color);
                hunt_box(fb, x + 11, y + 23, bar, 1, 0xdfff);
                snprintf(line, sizeof line, "%3u/%3u", hp, m->maxHp);
                draw_text(fb, 240, x + 115, y + 22, line, hp ? ink : 0xfc72);
            }
        } else if (s_fieldTab == NOTES_TRAINING || s_fieldTab == NOTES_MOVES) {
            const FieldNoteMon *m = &f->party[s_member];
            hint = "< > Page    Up/Down Member   A Next   B Exit";
            if (m->egg) {
                snprintf(line, sizeof line, "Egg   %u cycles remaining", m->friendship);
                draw_text(fb, 240, 23, 90, line, accent);
            } else {
                snprintf(line, sizeof line, "%u/%u  %.10s   %.12s  Lv%u%s", s_member + 1, f->partyCount,
                         m->name, note_species(m->species), m->level, m->shiny ? " *" : "");
                draw_text(fb, 240, 23, 78, line, m->shiny ? gold : ink);
                if (s_fieldTab == NOTES_TRAINING) {
                    unsigned iv = 0, ev = 0;
                    for (unsigned i = 0; i < 6; ++i) { iv += m->iv[i]; ev += m->ev[i]; }
                    draw_text(fb, 240, 23, 96, "Stat      Now   IV   EV", muted);
                    hunt_box(fb, 23, 106, 184, 1, 0x2b70);
                    for (unsigned i = 0; i < 6; ++i) {
                        snprintf(line, sizeof line, "%-8s %4u   %2u  %3u", stats[i], m->stats[i], m->iv[i], m->ev[i]);
                        unsigned y = 111 + i * 15;
                        draw_text(fb, 240, 23, y, line, m->iv[i] == 31 ? accent : ink);
                        hunt_box(fb, 23, y + 10, 184, 2, 0x19ea);
                        hunt_box(fb, 23, y + 10, 184 * m->iv[i] / 31, 2, m->iv[i] == 31 ? gold : 0x259a);
                    }
                    hunt_box(fb, 218, 96, 1, 98, 0x32ac);
                    draw_text(fb, 240, 233, 98, note_natures(m->nature), accent);
                    snprintf(line, sizeof line, "IV total   %3u/186", iv);
                    draw_text(fb, 240, 233, 120, line, ink);
                    hunt_box(fb, 233, 130, 142, 4, 0x19ea);
                    hunt_box(fb, 233, 130, 142 * iv / 186, 4, 0xff0c);
                    snprintf(line, sizeof line, "EV total   %3u/510", ev);
                    draw_text(fb, 240, 233, 140, line, ink);
                    hunt_box(fb, 233, 150, 142, 4, 0x19ea);
                    hunt_box(fb, 233, 150, 142 * (ev > 510 ? 510 : ev) / 510, 4, accent);
                    snprintf(line, sizeof line, "EVs left   %3u", ev >= 510 ? 0 : 510 - ev);
                    draw_text(fb, 240, 233, 160, line, muted);
                    snprintf(line, sizeof line, "Friendship %3u", m->friendship);
                    draw_text(fb, 240, 233, 180, line, muted);
                } else {
                    snprintf(line, sizeof line, "Ability  %.29s", note_abilities(m->ability));
                    draw_text(fb, 240, 23, 97, line, accent);
                    snprintf(line, sizeof line, "Holding  %.29s", m->item ? note_items(m->item) : "Nothing");
                    draw_text(fb, 240, 23, 113, line, muted);
                    for (unsigned i = 0; i < 4; ++i) {
                        int x = 17 + 185 * (i % 2), y = 128 + 37 * (i / 2);
                        plate(fb, 400, x, y, 181, 34, 0x3311, 0x1169);
                        if (!m->moves[i]) {
                            hunt_box(fb, x + 82, y + 16, 17, 2, 0x3391);
                            continue;
                        }
                        tile_icon(fb, 400, x + 5, y + 4, NOTES_MOVES, 1);
                        snprintf(line, sizeof line, "%.19s", note_moves(m->moves[i]));
                        draw_text(fb, 240, x + 21, y + 6, line, ink);
                        snprintf(line, sizeof line, "PP %2u", m->pp[i]);
                        draw_text(fb, 240, x + 125, y + 20, line, m->pp[i] ? accent : 0xfb4b);
                        /* One tick per PP, grouped by five. No guessed PP maximum. */
                        for (unsigned j = 0; j < m->pp[i] && j < 64; ++j)
                            hunt_box(fb, x + 9 + 3 * (j % 32) + (j % 32) / 5 * 2,
                                     y + 20 + 5 * (j / 32), 2, 4, 0x56f5);
                    }
                }
            }
        } else if (s_fieldTab == NOTES_BAG) {
            hint = "< > Page  A Pocket  Up/Down List  Y Skip";
            if (!f->hasBag) draw_text(fb, 240, 23, 88, "Bag unavailable", muted);
            else if (!s_pocket) {
                draw_text(fb, 240, 23, 77, "Supplies   /   A opens the five pockets", accent);
                for (unsigned i = 0; i < FIELD_SUPPLIES; ++i) {
                    unsigned x = 19 + 121 * (i / 6), y = 93 + 18 * (i % 6);
                    plate(fb, 400, x, y, 119, 16, 0x21ea, f->items[i] ? 0x126d : 0x1148);
                    snprintf(line, sizeof line, "%-11s%3u", supplies[i], f->items[i]);
                    draw_text(fb, 240, x + 3, y + 4, line, f->items[i] ? ink : muted);
                }
            } else {
                unsigned start = f->pocket[s_pocket - 1], count = f->pocket[s_pocket] - start;
                unsigned pages = (count + NOTE_ROWS - 1) / NOTE_ROWS;
                snprintf(line, sizeof line, "%-12s  %u stacks   %u/%u", pockets[s_pocket], count,
                         count ? s_bagPage + 1 : 0, pages);
                draw_text(fb, 240, 23, 77, line, accent);
                if (!count) draw_text(fb, 240, 23, 107, "Empty pocket", muted);
                for (unsigned i = 0; i < NOTE_ROWS && s_bagPage * NOTE_ROWS + i < count; ++i) {
                    FieldItem entry = f->bag[start + s_bagPage * NOTE_ROWS + i];
                    snprintf(line, sizeof line, "%-29.29s   x%3u", note_items(entry.item), entry.quantity);
                    draw_text(fb, 240, 23, 96 + i * 17, line, ink);
                }
            }
        } else if (s_fieldTab == NOTES_WILD) {
            hint = f->hasDex ? "< > Page  Up/Down Area  A Filter  Y Odds" : "< > Page   Up/Down Habitat   Y Odds   B Exit";
            const FieldNoteHabitat *h = &f->habitats[s_habitat];
            unsigned order[FIELD_SLOTS], count = FieldNotes_List(h, s_missing, order);
            snprintf(line, sizeof line, "%-16s  %-8s %s", habitats[s_habitat], s_missing ? "Missing" : "All",
                     s_detail ? "Form / Base odds" : "C Caught  S Seen");
            draw_text(fb, 240, 23, 77, line, accent);
            if (!count) draw_text(fb, 240, 23, 106, h->count ? "All species caught here" : "No local encounter tables", muted);
            for (unsigned i = 0; i < count; ++i) {
                const FieldNoteSlot *m = &h->slots[order[i]];
                char marker = !f->hasDex ? ' ' : m->caught ? 'C' : m->seen ? 'S' : '-';
                if (s_detail) {
                    char form[6] = "-";
                    if (m->form == 31) snprintf(form, sizeof form, "Any");
                    else if (m->form) snprintf(form, sizeof form, "F%u", m->form);
                    snprintf(line, sizeof line, "#%03u %-3s %u-%u %3u%%", m->species, form, m->low, m->high, m->percent);
                } else snprintf(line, sizeof line, "%c %-11.11s %3u%%", marker, note_species(m->species), m->percent);
                unsigned x = 23 + 181 * (i / 6), y = 96 + 17 * (i % 6);
                draw_text(fb, 240, x, y, line, m->caught ? muted : ink);
                hunt_box(fb, x, y + 10, 168, 3, 0x19ea);
                hunt_box(fb, x, y + 10, 168 * m->percent / 100, 3, m->caught ? 0x2bb3 : gold);
            }
        } else if (s_fieldTab == NOTES_CARE) {
            if (f->hasDaycare) {
                snprintf(line, sizeof line, "Deposited  %u/2      %s", f->daycareCount, f->eggReady ? "Egg ready" : "No egg waiting");
                draw_text(fb, 240, 23, 77, line, f->eggReady ? accent : ink);
                for (unsigned i = 0; i < 2; ++i) {
                    if (!f->parents[i].species) continue;
                    snprintf(line, sizeof line, "%-14.14s %u steps", note_species(f->parents[i].species), f->parents[i].steps);
                    draw_text(fb, 240, 23, 94 + i * 14, line, ink);
                }
            } else draw_text(fb, 240, 23, 81, "Day care unavailable", muted);
            draw_text(fb, 240, 23, 129, "Party        Friendship / Egg cycles", muted);
            for (unsigned i = 0; i < f->partyCount; ++i) {
                const FieldNoteMon *m = &f->party[i];
                snprintf(line, sizeof line, "%-10s  %3u", m->egg ? "Egg" : m->name, m->friendship);
                unsigned x = 23 + 182 * (i / 3), y = 147 + 18 * (i % 3);
                draw_text(fb, 240, x, y, line, ink);
                if (!m->egg) {
                    hunt_box(fb, x + 126, y + 1, 46, 6, 0x21ea);
                    hunt_box(fb, x + 126, y + 1, 46 * m->friendship / 255, 6, 0xfc3a);
                }
            }
        } else if (s_fieldTab == NOTES_TRAINER) {
            snprintf(line, sizeof line, "%s    Zone %u    Tile %d, %d", f->season < 4 ? seasons[f->season] : "-", f->zone, f->x, f->z);
            draw_text(fb, 240, 23, 79, line, accent);
            if (f->hasTrainer) {
                for (unsigned i = 0; i < 8; ++i) {
                    unsigned x = 23 + 19 * i;
                    plate(fb, 400, x, 96, 16, 16, i < f->badges ? gold : 0x4310, i < f->badges ? 0xcb85 : 0x19a8);
                    hunt_box(fb, x + 5, 101, 6, 6, i < f->badges ? 0xffd8 : 0x226c);
                }
                snprintf(line, sizeof line, "%u/8   Cash %u", f->badges, f->cash);
                draw_text(fb, 240, 187, 101, line, ink);
            }
            if (f->hasTime) {
                snprintf(line, sizeof line, "Play time   %u h %02u min", f->hours, f->minutes);
                draw_text(fb, 240, 23, 122, line, ink);
            }
            if (f->hasRepel) {
                snprintf(line, sizeof line, "Repel       %u steps left", f->repel);
                draw_text(fb, 240, 23, 143, line, ink);
            }
            if (f->hasDex) {
                snprintf(line, sizeof line, "Pokedex     %u seen    %u caught", f->seen, f->caught);
                draw_text(fb, 240, 23, 164, line, ink);
                hunt_box(fb, 23, 184, 348, 6, 0x21a8);
                hunt_box(fb, 23, 184, 348 * f->seen / 649, 6, 0x32ac);
                hunt_box(fb, 23, 184, 348 * f->caught / 649, 6, accent);
            }
        } else if (s_fieldTab == NOTES_TODAY) {
            static const char *const days[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
            snprintf(line, sizeof line, "%s  %02u/%02u   %02u:%02u      %s",
                     f->weekday < 7 ? days[f->weekday] : "-", f->month, f->day, f->hour, f->minute,
                     f->season < 4 ? seasons[f->season] : "-");
            draw_text(fb, 240, 23, 80, line, ink);
            plate(fb, 400, 18, 96, 364, 59, 0x2b70, 0x1148);
            tile_icon(fb, 400, 335, 107, NOTES_TODAY, 3);
            draw_text(fb, 240, 23, 103, "DAILY SWARM", muted);
            if (f->swarmSpecies) {
                snprintf(line, sizeof line, "%.14s    Lv %u-%u", note_species(f->swarmSpecies), f->swarmMin, f->swarmMax);
                draw_text(fb, 240, 23, 121, line, accent);
                snprintf(line, sizeof line, "%.38s", note_zones(f->swarmZone));
                draw_text(fb, 240, 23, 138, line, ink);
            } else draw_text(fb, 240, 23, 124, "No swarm report available", muted);
            unsigned species[FIELD_HABITATS * FIELD_SLOTS], total = 0, caught = 0;
            for (unsigned i = 0; i < FIELD_HABITATS; ++i) {
                const FieldNoteHabitat *h = &f->habitats[i];
                for (unsigned j = 0; j < h->count; ++j) {
                    unsigned k = 0;
                    while (k < total && species[k] != h->slots[j].species) ++k;
                    if (k != total) continue;
                    species[total++] = h->slots[j].species;
                    caught += !!h->slots[j].caught;
                }
            }
            draw_text(fb, 240, 23, 163, "LOCAL BASE ENCOUNTERS", muted);
            if (f->hasDex && total) snprintf(line, sizeof line, "%u of %u caught     %u missing", caught, total, total - caught);
            else snprintf(line, sizeof line, "%u species listed", total);
            draw_text(fb, 240, 23, 182, line, ink);
            hunt_box(fb, 23, 194, 352, 4, 0x19ea);
            if (f->hasDex && total) hunt_box(fb, 23, 194, 352 * caught / total, 4, accent);
        } else if (s_fieldTab == NOTES_PARTNER) {
            const FieldNoteMon *m = &f->party[s_member];
            bool walks = m->slot + 1u == f->walker && f->canWalk;
            bool pinned = m->slot + 1u == f->pinned;
            snprintf(line, sizeof line, "%u/%u   %-10.10s    %s", s_member + 1, f->partyCount,
                     m->egg ? "Egg" : m->name, walks ? "WALKING WITH YOU" : "IN PARTY");
            draw_text(fb, 240, 23, 80, line, walks ? gold : ink);
            hint = "< > Page    Up/Down Select    B Exit";
            if (!m->egg) {
                snprintf(line, sizeof line, "%-12.12s  Lv %u    HP %u/%u", note_species(m->species),
                         m->level, m->hp, m->maxHp);
                draw_text(fb, 240, 23, 101, line, ink);
                snprintf(line, sizeof line, "%-12.12s  Friendship %u/255", note_natures(m->nature), m->friendship);
                draw_text(fb, 240, 23, 122, line, muted);
                for (unsigned j = 0; j < 10; ++j) {
                    unsigned x = 24 + 35 * j;
                    if ((j + 1) * 255 <= m->friendship * 10u) tile_icon(fb, 400, x, 137, NOTES_PARTNER, 1);
                    else hunt_box(fb, x, 142, 12, 3, 0x32ac);
                }
            }
            const char *msg = "Enable Following Pokemon. Walk solo.";
            if (m->egg) msg = "Eggs need to hatch before walking.";
            else if (!m->hp) msg = "Needs healing before walking.";
            else if (f->canWalk) {
                msg = f->callMissed && walks ? "Wait until your partner is still nearby." :
                      pinned ? "A   Return to your Settings choice" : "A   Walk together for this session";
                if (walks) draw_text(fb, 240, 23, 184, "X   Whistle for a reaction", accent);
            }
            draw_text(fb, 240, 23, 161, msg, ink);
        } else if (s_fieldTab == NOTES_BOX) {
            if (s_pcMenu) {
                static const char *const actions[PC_MODES] = {
                    "Move Pokemon", "Move items", "Deposit Pokemon", "Withdraw Pokemon"
                };
                draw_text(fb, 240, 23, 78, "MOBILE PC", accent);
                hint = "B Back to boxes                     ZL Exit";
                if (f->pcAccess == PC_READY) {
                    hint = "Up/Down Select    A Open PC    B Cancel";
                    for (unsigned i = 0; i < PC_MODES; ++i) {
                        unsigned x = 17 + (i % 2) * 185, y = 94 + (i / 2) * 43;
                        static const unsigned icons[] = {NOTES_PARTY, NOTES_BAG, NOTES_BOX, NOTES_TRAINER};
                        bool on = i == s_pcChoice;
                        plate(fb, 400, x, y, 181, 38, on ? gold : 0x3311, on ? 0x1b0f : 0x1169);
                        tile_icon(fb, 400, x + 6, y + 7, icons[i], 2);
                        caption(fb, 400, x + 32, y + 10, 145, actions[i], on ? gold : ink);
                    }
                    draw_text(fb, 240, 23, 187, "Uses your live party. Save normally.", muted);
                } else {
                    draw_text(fb, 240, 23, 104, "Storage is unavailable here.", ink);
                    draw_text(fb, 240, 23, 129, "Stand still on foot in an outdoor area", muted);
                    draw_text(fb, 240, 23, 146, "where Fly is allowed. Stay out of link", muted);
                    draw_text(fb, 240, 23, 163, "play, missions and partner events.", muted);
                }
            } else if (!f->boxReady) {
                draw_text(fb, 240, 23, 100, "PC boxes unavailable.", muted);
            } else {
                hint = f->pcAccess == PC_OFF ? "Y/A Box   Up/Down Slot   X View   B Exit" :
                       "Y/A Box  Up/Down Slot  X View  START PC";
                snprintf(line, sizeof line, "BOX %02u/%02u   %02u/30 used    VIEW",
                         f->boxIndex + 1, f->boxCount, f->occupied);
                draw_text(fb, 240, 23, 78, line, accent);
                for (unsigned i = 0; i < NOTE_BOX_SIZE; ++i) {
                    bool full = f->box[i].species || f->box[i].egg;
                    hunt_box(fb, 284 + 9 * (i % 10), 74 + 6 * (i / 10), 7, 4,
                             i == s_boxSlot ? gold : full ? 0x56f5 : 0x2a8c);
                }
                if (s_boxDetail) {
                    const FieldStored *m = &f->box[s_boxSlot];
                    snprintf(line, sizeof line, "%02u   %-12.12s  %s", s_boxSlot + 1,
                             m->egg ? "Egg" : m->species ? note_species(m->species) : "Empty", m->shiny ? "Shiny" : "");
                    draw_text(fb, 240, 23, 99, line, m->shiny ? gold : ink);
                    if (m->species && !m->egg) {
                        snprintf(line, sizeof line, "%-12.12s   %.24s", note_natures(m->nature), note_abilities(m->ability));
                        draw_text(fb, 240, 23, 119, line, ink);
                        snprintf(line, sizeof line, "Holding   %.27s", m->item ? note_items(m->item) : "Nothing");
                        draw_text(fb, 240, 23, 139, line, muted);
                        for (unsigned i = 0; i < 4; ++i) {
                            snprintf(line, sizeof line, "%.20s", m->moves[i] ? note_moves(m->moves[i]) : "-");
                            draw_text(fb, 240, 23 + 180 * (i % 2), 164 + 18 * (i / 2), line, ink);
                        }
                    }
                } else {
                    unsigned start = s_boxSlot / 10 * 10;
                    for (unsigned i = 0; i < 10; ++i) {
                        const FieldStored *m = &f->box[start + i];
                        unsigned x = 23 + 180 * (i / 5), y = 99 + 20 * (i % 5);
                        bool on = start + i == s_boxSlot;
                        plate(fb, 400, x - 4, y - 4, 174, 17, on ? gold : 0x222b, on ? 0x234b : 0x1127);
                        if (m->species || m->egg)
                            tile_icon(fb, 400, x + 151, y - 2, m->egg ? NOTES_CARE : NOTES_PARTY, 1);
                        snprintf(line, sizeof line, "%02u  %-12.12s %s", start + i + 1,
                                 m->egg ? "Egg" : m->species ? note_species(m->species) : "-", m->shiny ? "*" : "");
                        draw_text(fb, 240, x, y, line, m->shiny ? gold : m->species || m->egg ? ink : muted);
                    }
                }
            }
        } else if (s_showPath) {
            hint = "< > Page     A Travel log     B Exit";
            draw_text(fb, 240, 23, 77, "Recent path   /   gold marks your tile", muted);
            hunt_box(fb, 22, 92, 356, 102, 0x0924);
            for (int x = 40; x < 378; x += 20) hunt_box(fb, x, 92, 1, 102, 0x19a8);
            for (int y = 103; y < 194; y += 20) hunt_box(fb, 22, y, 356, 1, 0x19a8);
            for (unsigned i = 0; i < f->path.count; ++i) {
                unsigned k = (f->path.next + NOTE_POINTS - f->path.count + i) % NOTE_POINTS;
                int x = 200 + 5 * (f->path.tiles[k].x - f->x);
                int y = 143 + 5 * (f->path.tiles[k].z - f->z);
                if (x >= 25 && x <= 375 && y >= 95 && y <= 190)
                    hunt_box(fb, x - 2, y - 2, 5, 5, i + 24 < f->path.count ? 0x32ac : accent);
            }
            hunt_box(fb, 196, 139, 9, 9, gold);
        } else {
            hint = "< > Page  Up/Down History  A Path  B Exit";
            draw_text(fb, 240, 23, 77, "Recent areas                Entry tile", accent);
            for (unsigned j = 0; j < NOTE_ROWS; ++j) {
                unsigned i = s_trailPage * NOTE_ROWS + j;
                if (i >= f->trail.count) break;
                FieldVisit v = f->trail.visits[i];
                snprintf(line, sizeof line, "%2u %-23.23s %6d,%6d", i + 1, note_zones(v.zone), v.x, v.z);
                unsigned y = 96 + 17 * j;
                if (j + 1 < NOTE_ROWS && i + 1 < f->trail.count)
                    hunt_box(fb, 26, y + 3, 2, 17, 0x3391);
                hunt_box(fb, 24, y + 1, 6, 6, i ? 0x45b7 : gold);
                draw_text(fb, 240, 37, y, line, i ? ink : accent);
            }
        }
        hunt_box(fb, 20, 203, 360, 1, 0x32ac);
        draw_text(fb, 240, 23, 211, hint, 0xbefb);
    }
}

static void draw_wild(void) {
    u16 species = 0;
    u8 level = 0;
    int shiny = 0, enc = 0, streak = 0, resets = 0, shinies = 0, mins = 0;
    bool found = PbW2_HuntLastWild(&species, &shiny, &level);
    const BattleNoteMon *foe = s_book.foeCount ? &s_book.foe[s_foe] : NULL;
    if (foe) {
        if (foe->species != species) shiny = 0;
        species = foe->species;
        level = foe->level;
        found = true;
    }
    bool record = found && PbW2_HuntGet(species, &enc, &streak, &resets, &shinies, &mins);
    for (int eye = 0; eye < 2; ++eye) {
        if (eye && !gfxIs3D()) break;
        u16 stride, width;
        u16 *fb = (u16 *)gfxGetFramebuffer(GFX_TOP, eye ? GFX_RIGHT : GFX_LEFT, &stride, &width);
        if (!fb || stride != 240 || width != 400) continue;
        notebook(fb, "BATTLE", NOTES_PARTY);
        char line[48];
        if (found) {
            snprintf(line, sizeof line, "#%03u  %.11s   Lv%u%s", species, note_species(species),
                     level, shiny ? " *" : "");
            draw_text(fb, 240, 155, 54, line, shiny ? 0xff4b : 0xffff);
            plate(fb, 400, 18, 77, 175, 120, 0x2c74, 0x1169);
            tile_icon(fb, 400, 28, 84, NOTES_WILD, 2);
            caption(fb, 400, 56, 88, 130, "Wild encounter", 0xffff);
            if (foe) {
                for (unsigned i = 0; i < 2; ++i) {
                    unsigned type = foe->type[i];
                    if (type < 17 && (!i || type != foe->type[0]))
                        type_badge(fb, 24 + 84 * i, 115, type, kTypes[type]);
                }
            }
            if (foe && s_book.odds.turn && s_book.odds.maxHP) {
                const CatchNotes *o = &s_book.odds;
                unsigned hp = o->hp > o->maxHP ? o->maxHP : o->hp;
                snprintf(line, sizeof line, "HP  %u / %u", hp, o->maxHP);
                draw_text(fb, 240, 29, 144, line, 0xffff);
                hunt_box(fb, 29, 159, 152, 7, 0x0864);
                hunt_box(fb, 29, 159, hp * 152 / o->maxHP, 7,
                         hp * 5 <= o->maxHP ? 0xfc2b : hp * 2 <= o->maxHP ? 0xff4b : 0x57d4);
                snprintf(line, sizeof line, "Turn %u start", o->turn);
                draw_text(fb, 240, 29, 178, line, 0xbefb);
            } else {
                caption(fb, 400, 21, 151, 169, shiny ? "Shiny" : "Wild Pokemon", 0xff4b);
            }
            const char *labels[] = {"Encounters", "Since shiny", "Shinies", "Resets"};
            int values[] = {enc, streak, shinies, resets};
            for (unsigned i = 0; i < 4; ++i) {
                int y = 77 + i * 31;
                plate(fb, 400, 200, y, 182, 27, 0x2290, 0x19a8);
                if (record) snprintf(line, sizeof line, "%d", values[i]);
                else snprintf(line, sizeof line, "-");
                draw_text(fb, 240, 207, y + 9, labels[i], 0xbefb);
                draw_text(fb, 240, 374 - 8 * strlen(line), y + 9, line, i == 2 ? 0xff4b : 0xffff);
            }
        } else {
            caption(fb, 400, 14, 120, 372, "No wild encounter data for this battle", 0xbefb);
        }
        draw_text(fb, 240, 23, 211, foe ? "< >  Notebook    Up/Down  Foe    B  Close" :
                  "Enable Battle notebook before the next fight", 0xbefb);
    }
}

void Companion_Draw(void) {
    if (s_page == PAGE_FIELD) draw_field_notes();
    else if (s_page == PAGE_HUNT) draw_history();
    else if (s_page == PAGE_BATTLE) {
        if (s_tab && s_book.foeCount) draw_book();
        else draw_wild();
    }
}
