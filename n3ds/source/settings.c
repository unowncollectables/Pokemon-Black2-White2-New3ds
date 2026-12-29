/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "settings.h"

#include "../build_number.h"
#include "audio.h"
#include "config.h"
#include "input.h"
#include "log.h"
#include "net_check.h"
#include "pbw2_port.h"
#if defined(PBW2_LINK_GAME)
#include "system/gf_font.h"
#include "field_notes.h"
#include "ds2d_compose.h"
#include "gpu_compose.h"
#include "wave_out.h"
#include "seq_player.h"
#include "g3_intercept.h"
#include "g3_replay.h"
#include "g3_raster.h"
#endif
#include "save_backup.h"
#ifdef PBW2_GPU_GEOMETRY
#include "fps60.h"
#include "g3_pica.h"
#include "g3_raster.h"
#endif

#include <3ds.h>
#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Menu shell: SoulSilver's L+R+Y settings app layout, ported zone by  */
/* zone (menu-parity.md P1-P3). The menu is drawn on a 256x192         */
/* DS-space canvas and presented scaled 5/4 onto the 320x240 bottom    */
/* framebuffer, exactly like SS presents its canvas. Every zone        */
/* constant below is SS's (kSa* in ss3ds_settings_ui.h); only the      */
/* colours are B2W2's own greys/teals. Game glyphs are stamped at      */
/* native scale after the canvas is fitted to the LCD.                */
/*                                                                     */
/* Session semantics are SS's too: values are edited in a staged copy  */
/* and applied + written to config.txt only when the menu closes       */
/* (B, START, or the L+R+Y chord), with a release-wait so the closing  */
/* chord cannot leak into the game. Stage-on-close writes EVERY staged */
/* change through the config store before re-deriving the applied     */
/* state from it, so stored == applied after close (the REQ-4          */
/* caution in menu-parity.md SS5/P2).                                  */
/* ------------------------------------------------------------------ */

enum {
    /* SS layout constants, DS pixels. */
    TAB_H = 19,        /* kSaTabH: tab boxes y 2..19 */
    BAND_Y = 21,       /* kSaBandY */
    BAND_H = 13,       /* kSaBandH */
    LIST_Y = 37,       /* kSaListY */
    ROW_H = 17,        /* kSaRowH */
    ROW_PITCH = 19,    /* kSaRowPitch */
    ROWS_VISIBLE = 7,  /* kSaRows */
    FOOT_Y = 174,      /* kSaFootY */
    CANVAS_W = 256,
    CANVAS_H = 192,
};

/* B2W2 colours (RGB565), SS zone roles: mint backdrop -> B2W2's dark
 * teal field, green accents -> B2W2's bright teal selection tone. */
enum {
    COL_BG_TOP = 0x18c6,
    COL_BG_BOT = 0x0842,
    COL_TAB_OFF = 0x1063,
    COL_TAB_ON = 0x32ac,
    COL_TAB_ON_EDGE = 0x18c6,
    COL_TAB_TEXT = 0xffff,
    COL_BAND_A = 0x2108,
    COL_BAND_B = 0x1063,
    COL_BAND_TEXT = 0xffff,
    COL_CARD = 0x2108,
    COL_CARD_EDGE = 0x5aeb,
    COL_SEL_FILL = 0x2d6b,
    COL_SEL_EDGE = 0x7fff,
    COL_NAME = 0xffff,
    COL_PILL_ON = 0x32ac,
    COL_PILL_OFF = 0x7bef,
    COL_PILL_OTHER = 0x0842,
    COL_PILL_TEXT = 0xffff,
    COL_PILL_OFF_TEXT = 0x18c6,
    COL_ARROW = 0x7fff,
    COL_CHANGED = 0xf800,
    COL_SCROLL_RAIL = 0x1063,
    COL_SCROLL_THUMB = 0x32ac,
    COL_CHIP = 0xffff,
    COL_CHIP_TEXT = 0x0842,
    COL_FOOT_TEXT = 0xffff,
};

static bool s_open;
static unsigned s_row;
static bool s_dragRail;
static uint32_t s_repeatKey;
static unsigned s_repeatDelay;

static void reset_navigation(void) {
    s_dragRail = false;
    s_repeatKey = 0;
}

/* Repeat only a deliberate vertical press inside this tab. Leave all
 * edits, actions, page jumps and hotkeys edge triggered. */
static uint32_t row_press(uint32_t down, uint32_t held) {
    uint32_t vertical = held & (KEY_DUP | KEY_DDOWN);
    if (!vertical || vertical == (KEY_DUP | KEY_DDOWN) || (held & KEY_TOUCH) ||
        (down & ~(KEY_DUP | KEY_DDOWN))) {
        s_repeatKey = 0;
        return 0;
    }
    if (down & vertical) {
        s_repeatKey = vertical;
        s_repeatDelay = 18;
        return vertical;
    }
    if (vertical != s_repeatKey || --s_repeatDelay) return 0;
    s_repeatDelay = 4;
    return vertical;
}
static unsigned s_top;
static unsigned s_tab;
static uint32_t s_display;
/* FPS-counter hotkey override: -1 = follow the config key, 0/1 =
 * forced by L+R+START. RAM-only on purpose - a diagnostic peek must
 * not rewrite the saved preference. Changing the DEBUG row clears
 * the override (the row wins from then on). */
static int s_fpsOverride = -1;
static char s_oldPath[160];
static char s_cfgPath[160];
static char s_loggerPath[160];
static const char s_configHeader[] = "PBW2-DISPLAY 1\n";
static const char s_hex[] = "0123456789abcdef";

/* Hidden DEBUG tab (P3): session-only, exactly like SS - SELECT inside
 * the menu shows/hides it and the flag is never persisted. */
static bool s_debugShown;
/* Release-wait after close: swallow input until every button that was
 * held at close has been released, so the closing chord (or B/START)
 * cannot leak into the game. */
static bool s_waitRelease;
static uint32_t s_releaseMask;
/* Corner-hold open (SS's second open path): touch held in the
 * top-left corner for ~0.3 s (18 frames at the input scan rate). */
static unsigned s_cornerFrames;

static const struct {
    const char *label;
    const char *key;
    uint32_t flag;
    const char *description;
} s_options[] = {
    {"LCD fit (4:3)", "lcd_fit", DISPLAY_LCD_FIT, "Fit both game screens to the LCD height at 4:3."},
    {"Top screen fit (4:3)", "top_fit", DISPLAY_TOP_FIT, "Fit the upper game screen to LCD height."},
    {"Sharp scaling", "sharp_pixels", DISPLAY_SHARP_PIXELS, "Keep pixel edges crisp when scaling the game image."},
    {"Sharp game text", "sharp_text", DISPLAY_SHARP_TEXT, "Draw supported game text at native LCD resolution."},
#ifdef PBW2_GPU_GEOMETRY
    {"GPU geometry (exp.)", "gpu_geometry", DISPLAY_PICA_GEOMETRY, "Use the New 3DS GPU for supported Nintendo DS scenes."},
    {"GPU 3D without outlines", "gpu_no_edges", DISPLAY_PICA_NO_EDGES, "Skip polygon outlines to keep more scenes on the GPU."},
    {"GPU async readback", "gpu_async", DISPLAY_PICA_ASYNC, "Let the GPU draw ahead: frame rate up, the 3D layer shows one frame late."},
    {"Widescreen 3D", "wide_field", DISPLAY_WIDE_FIELD, "Extend supported 3D scenes to the sides of the top LCD."},
    {"Stereo parallax 3D (exp.)", "stereo_parallax", DISPLAY_STEREO_PARALLAX, "True per-vertex depth when the 3D slider is up (SoulSilver's model). Off keeps the current stereo."},
#endif
};

enum {
    ROWS = sizeof s_options / sizeof s_options[0],
    DISPLAY_MASK = DISPLAY_SHARP_TEXT | DISPLAY_WIDE_FIELD | DISPLAY_LCD_FIT | DISPLAY_TOP_FIT | DISPLAY_SHARP_PIXELS | DISPLAY_PICA_GEOMETRY | DISPLAY_PICA_NO_EDGES | DISPLAY_PICA_ASYNC | DISPLAY_STEREO_PARALLAX,
};

/* ------------------------- row model ------------------------- */
/* SS's row shape: a label plus a labelled multi-state cycle. Rows
 * are staged: s_stage holds the value being edited, s_openVal the
 * value at open time; a row whose stage differs from its open value
 * gets the changed dot and is written on close. */

enum RowKind {
    ROW_VALUE,    /* config-backed labelled cycle, staged */
    ROW_ACTION,   /* staged arm/disarm; runs on close when armed */
    ROW_READONLY, /* diagnostic text, never steps, never writes */
    ROW_NOTE,     /* empty-state note (BATTLE / PLAY), no pill */
};

enum { ROW_SPECIAL_NONE = 0, ROW_SPECIAL_SCALE = 1, ROW_SPECIAL_LOGMODE = 2,
       ROW_SPECIAL_MIX_TARGET, ROW_SPECIAL_UNDERRUNS };

typedef struct {
    const char *label;
    const char *key; /* ROW_VALUE only; NULL for the scale row */
    const char *const *labels;
    int nLabels;
    int kind;
    int special;
    const char *description;
} RowDef;

static const char *const kBoolLabels[] = { "OFF", "ON" };
static const char *const kGpuComposeLabels[] = { "OFF", "CENSUS", "DRAW" };
static const char *const kG3ThreadLabels[] = { "OFF", "CHECK", "ON" };
static const char *const kCoreLayoutLabels[] = { "CLASSIC", "GAME CORE 2", "GAME+SOUND 2" };
static const char *const kLoudnessLabels[] = { "ORIGINAL", "CLEAN", "LOUD", "MAX" };
static const char *const kSoundDriverLabels[] = { "PORT", "ORIGINAL" };
static const char *const kWildLabels[] = { "OFF", "WILD", "WILD + TOWNS" };
static const char *const kWildCountLabels[] = { "AUTO", "1", "2", "3", "4", "5" };
static const char *const kScaleLabels[] = { "1:1", "FIT", "TOP FIT" };
static const char *const kStereo2dLabels[] = { "OFF", "GENTLE", "FOE DEEPER" };
static const char *const kNativeWide[] = { "OFF", "FIELD", "ALL" };
static const char *const kBottomSize[] = { "1:1", "FULL" };
static const char *const kFieldLooks[] = { "CLASSIC", "DEEP", "POP" };
static const char *const kStereoStrengthLabels[] = { "1X", "1.5X", "2X" };
static const char *const kFollowerSlotLabels[] = { "LEAD", "1", "2", "3", "4", "5", "6" };
static const char *const kFastTextLabels[] = { "OFF", "FAST", "INSTANT" };
static const char *const kExportLabels[] = { "A: EXPORT", "EXPORT ON CLOSE" };
static const char *const kLogModeLabels[] = { "QUIET", "VERBOSE" };
static const char *const kZlzrLabels[] = { "OFF", "L / R", "B / Y" };
static const char *const kCstickLabels[] = { "OFF", "D-PAD" };

enum {
    TAB_LOOK, TAB_BATTLE, TAB_PLAY, TAB_SYSTEM, TAB_AUDIO, TAB_PERF, TAB_DEBUG,
    TAB_COUNT, MAX_ROWS = 32,
};
static unsigned s_tabRow[TAB_COUNT], s_tabTop[TAB_COUNT];
#if defined(PBW2_LINK_GAME)
static const char *const s_tabNames[TAB_COUNT] = {
    "LOOK", "BATTLE", "PLAY", "SYSTEM", "AUDIO", "PERF", "DEBUG"
};
static const char *const s_tabShort[TAB_COUNT] = {
    "LOOK", "BTL", "PLAY", "SYS", "SND", "PERF", "DBG"
};
static int text_w(const char *text);
#endif

static RowDef s_lookRows[ROWS + 8];
static const RowDef s_battleRows[] = {
    { "Battle Y info", "catch_overlay", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Press Y in a wild battle for a read-only info overlay (species, level, hunt counts). Enable Battle notebook for extra pages." },
    { "Battle notebook", "battle_notes", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE,
      "With Battle Y info on, use Left and Right for teams, types, IVs, EVs and single wild catch odds. Next offline battle." },
    { "Damage estimates", "damage_notes", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE,
      "Adds per-hit damage ranges to Battle notebook in singles. Uses the active pair at turn start. Ignores items, screens and most abilities." },
    { "Hunt counter", "hunt_counter", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Count wild encounters, shinies and soft resets in hunt.txt in the game SD directory. Never writes the save. Off = no file I/O." },
    { "Hunt history", "hunt_history", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE,
      "On the ZR hunt page use Left and Right to review other recorded species. A returns to the current hunt." },
    { "Hunt page (ZR)", "hunt_stats", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Press ZR in the field for the current hunt's counts. Ignored when ZL/ZR is remapped as L/R or B/Y. Off = ZR does nothing extra." },
};
static const RowDef s_playRows[] = {
    /* Followers Stage 1: PLAY row #1 per the rehousing map
     * (menu-parity.md SS4.1). The follower defaults on and lives
     * in n3ds/source/follower.c and reads the key through the
     * config store, so stored == applied with no extra wiring. */
    { "Following Pokémon", "follower", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Walk with the lead Pokémon following behind you." },
    /* Button modes (grok/mega-perf-3): renames of buttons the player
     * presses, never presses of their own; both default OFF. */
    { "Field notes (ZL)", "field_notes", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE,
      "Press ZL in the field. Tap a page on the touch screen or use Left and Right. B or Close returns to the C-Gear. Leave ZL / ZR buttons off." },
    { "Tap to Fly", "tap_fly", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE,
      "With Field notes on, press ZL then X to pick a destination on the Town Map. Stand still outdoors with a healthy Pokemon that knows Fly." },
    { "Mobile PC", "mobile_pc", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE,
      "In Field notes, open PC Boxes and press START. Stand still outdoors on foot. Changes stay in your game until you save normally." },
    { "ZL / ZR buttons", "zlzr_mode", kZlzrLabels, 3, ROW_VALUE, ROW_SPECIAL_NONE, "Let ZL and ZR work as L and R, or as B (hold to run) and Y (registered item)." },
    { "C-Stick", "cstick_mode", kCstickLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Let the C-Stick move like the D-Pad." },
    { "Follower slot", "follower_slot", kFollowerSlotLabels, 7, ROW_VALUE, ROW_SPECIAL_NONE, "Which party member follows you. LEAD is unchanged. Empty, egg, or fainted slots fall back to the lead." },
    { "Special date effects", "celebrations", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Holiday and birthday particles on the overworld. Off = no draw. Birthday dates go in config.txt as birthdays=MM-DD,... and are never written to the log." },
    { "Auto-run", "auto_run", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Run by default when you have the running shoes. B walks. Off = B still runs, unchanged." },
    { "Fast text", "fast_text", kFastTextLabels, 3, ROW_VALUE, ROW_SPECIAL_NONE, "Print more letters each frame than the in-game text-speed option. Off uses the game's own speed." },
    { "Hold B to skip text", "text_hold_b", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Holding B prints the current text box instantly and advances finished boxes. It does not pick yes/no or menu choices." },
    { "Auto-advance text", "text_auto", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Finished text boxes continue after a short pause, without a button. Off = unchanged." },
    { "Overworld Pokémon", "wild_vis", kWildLabels, 3, ROW_VALUE, ROW_SPECIAL_NONE,
      "Wild Pokémon appear on the map; walk into one to battle. WILD + TOWNS also adds local residents. Off = unchanged." },
    { "Overworld count", "wild_vis_count", kWildCountLabels, 6, ROW_VALUE, ROW_SPECIAL_NONE,
      "How many wild Pokémon can be out on the map at once. AUTO goes by how much grass and water is around you, up to 5." },
};
static const RowDef s_systemRows[] = {
    { "Export save", NULL, kExportLabels, 2, ROW_ACTION, ROW_SPECIAL_NONE, "Copy the current save to the export folder when closing." },
    { "Soft reset", "soft_reset", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "L+R+START+SELECT relaunches the game, as on the DS. Off keeps the old hang. This does not add SELECT=reset or skip the intro." },
    { "C-Gear wireless", "cgear_radio", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "ON: the game sees wireless as allowed and the DS radio as there with nobody in range, so the C-Gear turns on and searches quietly instead of showing a wireless error. Playing with other 3DS consoles comes later. Never touches the save." },
    { "Online check (test)", "net_check", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "At launch, check the console's Wi-Fi and the Nintendo WFC host names, and write the result to log.txt. Only a test: no online play yet, never touches the save. Takes effect at next launch." },
    { "WFC socket test", "wfc_socket_test", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Needs Online check. Test sockets next launch. No login or upload." },
    { "Low battery warning", "battery_warn", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Show LOW BATTERY on the top screen when the battery is nearly empty and not charging." },
};
static const RowDef s_audioRows[] = {
    { "DS pitch clock", "audio_ds_clock", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Play music and sound effects at the DS's true sample clock. Off plays everything about 2 cents sharp, as before. Takes effect at next launch." },
    { "Low notes in tune", "audio_low_notes", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Play very low sampled notes (Kyurem's roars, some sweeps) at their true pitch instead of clamping them up to 4 kHz." },
    { "CPU sound mixer (exp.)", "audio_mixer", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Mix all sound on the CPU with the DS sound chip's own math: notes start on time and high notes keep their bite. Takes effect at next launch." },
    { "Sound driver (exp.)", "audio_driver", kSoundDriverLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "ORIGINAL plays music and sound effects with the DS's own sound driver code, mixed like the DS sound chip. PORT is the port's own player, as before. Takes effect at next launch." },
    { "Loudness", "audio_loudness", kLoudnessLabels, 4, ROW_VALUE, ROW_SPECIAL_NONE, "Needs CPU sound mixer on. ORIGINAL is the DS exactly. CLEAN keeps the DS level but turns loud peaks down instead of clipping. LOUD (+6 dB) and MAX (+9.5 dB) are louder and never clip." },
    { "DS voice limit", "audio_ds_voices", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Uses 16 channels and the DS music priority rules. Effects can use idle channels or replace compatible fading notes if their usual channels are busy. Off allows up to 22 voices." },
    { "3DS sound limiter", "audio_dsp_limiter", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Off clamps loud peaks like the DS. On uses the 3DS's own limiter, which turns the music down while a loud sound plays (old behaviour, for comparison)." },
    { "Adaptive audio (exp.)", "audio_adaptive", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE,
      "Queue more sound when the mixer nearly runs dry. Adds up to 31 ms of sound delay, then eases back. CPU mixer or ORIGINAL driver required." },
    { "Mixer target", NULL, NULL, 0, ROW_READONLY, ROW_SPECIAL_MIX_TARGET,
      "Target number of queued sound blocks. Each block holds about 5.2 ms of audio." },
    { "Audio underruns", NULL, NULL, 0, ROW_READONLY, ROW_SPECIAL_UNDERRUNS,
      "Times the driver output queue ran empty since startup. Compare the increase over the same walk with Adaptive audio off and on." },
};
static const RowDef s_perfRows[] = {
    { "Frame pacing", "frame_pacing", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Show each finished game frame exactly once, never a half-updated one. Smoother movement. Off presents on every LCD refresh, as before." },
    { "60 fps battles (exp.)", "battle60", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Battles run at the DS's full speed: the battle draws its 3D every second frame, like the field, so the rest keeps 60 a second. With the GPU compositor on DRAW a 3D picture halfway between fills the frames in between. Never touches the save." },
#ifdef PBW2_GPU_GEOMETRY
    { "GPU halfway frames (exp.)", "fps60_gpu", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE,
      "Reuse 3D vertices for supported 60 fps field and battle frames. Falls back to CPU setup when needed." },
    { "60 fps field (exp.)", "fps60", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Show a 3D picture halfway between each pair of field frames: smoother walking and camera. Needs the GPU compositor on DRAW. Rests by itself when the field runs slow." },
    { "GPU present (exp.)", "gpu_present", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Upscale the widescreen top picture on the GPU inside the game's own frame. Faster; the top screen shows a few frames late." },
#endif
    { "Zone prefetch (exp.)", "zone_prefetch", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Learn each area's file reads and pre-stage the next area's blocks while the card is idle. Takes effect at next launch." },
    { "Boot prefetch (exp.)", "boot_prefetch", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "With zone prefetch on, pre-stage the area you last played in while the title screen is up. Takes effect at next launch." },
    { "GPU compositor", "gpu_compose", kGpuComposeLabels, 3, ROW_VALUE, ROW_SPECIAL_NONE, "CENSUS logs which frames the GPU could compose. DRAW composes eligible flat widescreen field frames on the GPU; others stay on the CPU." },
    { "GPU compose windows", "gpu_compose_windows", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "With the GPU compositor on DRAW, also compose frames that use windows (spotlights, menus, OBJ windows) on the GPU." },
    { "Bottom menu blends (exp.)", "gpu_b_alpha", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE,
      "Draw supported blended menus with GPU compose bottom. Uses extra memory only when needed." },
    { "GPU compose bottom (exp.)", "gpu_compose_bottom", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "With the GPU compositor on DRAW, also draw the bottom screen (C-Gear) on the GPU when Bottom fill and Sharp scaling are on. Same picture." },
    { "GPU compose 3D (exp.)", "gpu_compose_stereo", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "With the GPU compositor on DRAW, also draw the top screen on the GPU while the 3D slider is up (needs Sharp scaling). Same picture." },
    { "GPU compose 3D blends (exp.)", "gpu_compose_stereo_blend", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Needs GPU compose 3D. Also keep 3D-slider frames with haze, fades or see-through 3D on the GPU (most of the field). Colours can be one shade apart. Off sends them to the CPU (slow)." },
    { "GPU compose effects (exp.)", "gpu_compose_bright", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "With the GPU compositor on DRAW, also compose brightness effects (the battle's dimming during move animations, field fades) on the GPU, and keep the sharp widescreen picture while they run." },
    { "Readback split", "readback_split", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Convert the 3D picture on two CPU cores at once. Same picture, less time on the game's thread." },
    { "Fog on the GPU", "gpu_fog", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Draw rain and haze fog with the 3DS GPU's own fog unit. Off draws fog frames in software, as before (very slow in the rain)." },
    { "Texture convert split", "upload_split", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Convert new 3D textures on three CPU cores at once when entering an area. Same picture, shorter pause at doors." },
    { "Bigger texture cache (exp.)", "tex_cache_plus", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Keep up to 4096 3D textures instead of 1024, found faster, and reuse one whose picture is already loaded. Fewer texture uploads while walking. Same picture." },
    { "Sharp text reuse (exp.)", "text_reuse", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "While a text box or menu shows over the field, reuse the last sharp-text drawing when nothing on the 2D layers changed, instead of drawing them all again for every screen refresh. Same picture, less CPU time in Pokémon Centers, marts and menus." },
    { "Faster triangle setup (exp.)", "gpu_walk_fast", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "When the GPU draws a 3D frame, prepare each triangle with multiplications instead of slow divisions. Helps busy places with many triangles, like Pokémon Centers. The picture is the same to the GPU's precision." },
    { "2D draw split", "compose_split", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Draw the screen's 2D layers on two CPU cores at once, top half and bottom half. Same picture, faster menus and 2D screens." },
    { "3D queue fast path (exp.)", "g3_queue_fast", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "With the 3D worker thread ON, hand 3D commands to the worker with less back and forth between the two CPU cores. Same picture, cheaper map drawing. Off works as before." },
    { "GX fast paths", "gx_fast", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Faster 3D command decoding with exactly the same picture. Off runs the reference code, for comparison." },
    { "3D worker thread (exp.)", "g3_thread", kG3ThreadLabels, 3, ROW_VALUE, ROW_SPECIAL_NONE, "ON moves the 3D transform to a second CPU core, like SoulSilver. Same picture, faster field. CHECK takes the same path on one core, for comparison." },
    { "Core layout (exp.)", "core_layout", kCoreLayoutLabels, 3, ROW_VALUE, ROW_SPECIAL_NONE, "GAME CORE 2 gives the game its own CPU core, away from the one the 3DS system shares, for less field stutter. The 3D worker and sound move to core 0, other helpers to core 3. GAME+SOUND 2 keeps sound on core 2 with the game instead, so the 3D worker has core 0 with less sharing. Takes effect at next launch." },
    { "Fewer 3D waits (exp.)", "g3_vram_skip", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "With the 3D worker thread on, let 2D graphics loads go ahead while the 3D is still drawing, instead of waiting for it. Loads into 3D textures still wait. Same picture, less waiting each frame." },
    { "3D hand-off (exp.)", "g3_handoff", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Needs 3D worker thread ON. The game hands the field's 3D drawing commands to the worker core whole instead of sorting them first, so the game core has more time each frame. Same picture. With the slider up it needs Faster 3D slider." },
    { "Faster 3D slider (exp.)", "stereo_fast", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "With the 3D slider up, keep the 3D worker's fast paths for frames the GPU draws, so the field stutters less. The 3D picture is the same, except one frame may use the flat-depth 3D when the game switches drawing method." },
#ifdef PBW2_GPU_GEOMETRY
    { "Slider-up 3D in one pass (exp.)", "stereo_one_pass", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "With the 3D slider up and the GPU compositor on DRAW, draw both eyes' 3D in one go instead of drawing the left eye and waiting for it before the right. Same picture, less waiting each frame." },
#endif
};
static const RowDef s_debugRows[] = {
    { "FPS counter", "fps_counter", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Show the measured presentation rate on the top screen." },
    { "Save backups", "save_backup", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Keep backup copies when the game updates the save." },
    /* This staged row writes logger.cfg on close for the next launch. */
    { "Log mode", NULL, kLogModeLabels, 2, ROW_VALUE, ROW_SPECIAL_LOGMODE, "Choose quiet or verbose logging for the next launch." },
    { "Takes effect at next launch", NULL, NULL, 0, ROW_NOTE, ROW_SPECIAL_NONE, "Relaunch the game to use the selected log mode." },
    { "Config store", NULL, NULL, 0, ROW_READONLY, ROW_SPECIAL_NONE, "The file that stores the game port preferences." },
    { "Config file reads", NULL, NULL, 0, ROW_READONLY, ROW_SPECIAL_NONE, "Count the times the config store has read its file." },
    { "Display flags", NULL, NULL, 0, ROW_READONLY, ROW_SPECIAL_NONE, "Show the display bit mask currently in use." },
    /* grok/present-tiled-scaler: appended last so readonly_value's
     * row indices (4, 5) are untouched. */
    { "Tiled sharp scaler", "present_tiled", kBoolLabels, 2, ROW_VALUE, ROW_SPECIAL_NONE, "Faster sharp-pixel upscale, same picture. Off uses the old per-column loop." },
};

_Static_assert(ROWS + 8 <= MAX_ROWS, "LOOK rows exceed MAX_ROWS");
_Static_assert(sizeof s_perfRows / sizeof s_perfRows[0] <= MAX_ROWS, "PERF rows exceed MAX_ROWS");
_Static_assert(sizeof s_audioRows / sizeof s_audioRows[0] <= MAX_ROWS, "AUDIO rows exceed MAX_ROWS");
_Static_assert(sizeof s_battleRows / sizeof s_battleRows[0] <= MAX_ROWS, "BATTLE rows exceed MAX_ROWS");
_Static_assert(sizeof s_systemRows / sizeof s_systemRows[0] <= MAX_ROWS, "SYSTEM rows exceed MAX_ROWS");
_Static_assert(sizeof s_playRows / sizeof s_playRows[0] <= MAX_ROWS, "PLAY rows exceed MAX_ROWS");
_Static_assert(sizeof s_debugRows / sizeof s_debugRows[0] <= MAX_ROWS, "DEBUG rows exceed MAX_ROWS");

static const RowDef *tab_def(unsigned tab, unsigned *count) {
    switch (tab) {
    case TAB_LOOK: *count = ROWS + 8; return s_lookRows;
    case TAB_BATTLE: *count = sizeof s_battleRows / sizeof s_battleRows[0]; return s_battleRows;
    case TAB_PLAY: *count = sizeof s_playRows / sizeof s_playRows[0]; return s_playRows;
    case TAB_AUDIO: *count = sizeof s_audioRows / sizeof s_audioRows[0]; return s_audioRows;
    case TAB_PERF: *count = sizeof s_perfRows / sizeof s_perfRows[0]; return s_perfRows;
    case TAB_SYSTEM: *count = sizeof s_systemRows / sizeof s_systemRows[0]; return s_systemRows;
    default: *count = sizeof s_debugRows / sizeof s_debugRows[0]; return s_debugRows;
    }
}

static unsigned visible_tabs(void) {
    return s_debugShown ? TAB_COUNT : TAB_COUNT - 1;
}

/* Staged and open-time values, per tab/row. */
static int s_stage[TAB_COUNT][MAX_ROWS];
static int s_openVal[TAB_COUNT][MAX_ROWS];

static int scale_value(void) {
    if (PbW2_ConfigGetBool("lcd_fit", true)) return 1;
    if (PbW2_ConfigGetBool("top_fit", false)) return 2;
    return 0;
}

/* ---------------- Log mode file contract (P4) ---------------- */
/* The logger owns logger.cfg in the game's SD directory:
 * one line, mode=quiet or mode=verbose, read once at boot. That code
 * is not in this branch, so the DEBUG Log mode row integrates through
 * the file only: it parses the file at menu open, stages QUIET/
 * VERBOSE like any other multi-state row, and writes the file on
 * close (staged .tmp + rename, the config store's own pattern) when
 * the staged value differs from the open-time value. config.txt is
 * never touched by this row - there is deliberately no log_mode key
 * in the config store. */

/* The logger's platform default when logger.cfg is absent or holds
 * no usable mode line: verbose on emulator test builds
 * (PBW2_NO_SPEEDUP - the flag that already marks a build as
 * emulator-only), quiet on hardware builds. Determinable at compile
 * time, so the row honestly shows the effective mode, never a
 * placeholder. Must match the logger branch's own default when it
 * lands; REQ-15 verifies that side. */
static int logger_default_mode(void) {
#ifdef PBW2_NO_SPEEDUP
    return 1; /* VERBOSE */
#else
    return 0; /* QUIET */
#endif
}

/* 0 = QUIET, 1 = VERBOSE, -1 = file absent / no usable mode line. */
static int logger_file_mode(void) {
    FILE *file = fopen(s_loggerPath, "rb");
    if (!file) return -1;
    int mode = -1;
    char line[128];
    while (fgets(line, sizeof line, file)) {
        const char *p = line;
        while (*p == ' ' || *p == '\t') ++p;
        if (strncmp(p, "mode=", 5) != 0) continue;
        p += 5;
        while (*p == ' ' || *p == '\t') ++p;
        size_t len = strlen(p);
        while (len > 0 && (p[len - 1] == '\n' || p[len - 1] == '\r' || p[len - 1] == ' ' || p[len - 1] == '\t')) --len;
        if (len == 5 && strncmp(p, "quiet", 5) == 0) mode = 0;
        if (len == 7 && strncmp(p, "verbose", 7) == 0) mode = 1;
    }
    fclose(file);
    return mode;
}

static void write_logger_mode(int mode) {
    char tempPath[168];
    snprintf(tempPath, sizeof tempPath, "%s.tmp", s_loggerPath);
    FILE *file = fopen(tempPath, "wb");
    if (!file) {
        Log_Line("CFG", "logger.cfg staged write failed");
        return;
    }
    fprintf(file, "mode=%s\n", mode ? "verbose" : "quiet");
    if (fclose(file) != 0) {
        Log_Line("CFG", "logger.cfg staged close failed");
        return;
    }
    remove(s_loggerPath);
    if (rename(tempPath, s_loggerPath) != 0) {
        Log_Line("CFG", "logger.cfg commit rename failed");
        return;
    }
    Log_Line("CFG", "logger.cfg mode=%s written; applies at next launch", mode ? "verbose" : "quiet");
}

static int row_value(const RowDef *row) {
    if (row->kind == ROW_ACTION) return 0; /* actions always open disarmed */
    if (row->special == ROW_SPECIAL_SCALE) return scale_value();
    if (row->special == ROW_SPECIAL_LOGMODE) {
        int fileMode = logger_file_mode();
        return fileMode >= 0 ? fileMode : logger_default_mode();
    }
    if (row->key) {
        int value = PbW2_ConfigGetInt(row->key, row->labels == kBottomSize ? 1 : 0);
        if (row->labels == kBoolLabels) return value != 0;
        return value >= 0 && value < row->nLabels ? value : 0;
    }
    return 0;
}

static void snapshot_stage(void) {
    for (unsigned t = 0; t < TAB_COUNT; ++t) {
        unsigned n;
        const RowDef *rows = tab_def(t, &n);
        for (unsigned i = 0; i < n; ++i) s_stage[t][i] = s_openVal[t][i] = row_value(&rows[i]);
    }
}

/* The display bitmask is DERIVED from the config store, never stored
 * separately: the store is the single source of truth, so the menu,
 * the file and the applied state cannot disagree. */
static void derive_display(void) {
    s_display = 0;
    for (unsigned i = 0; i < ROWS; ++i)
        if (PbW2_ConfigGetBool(s_options[i].key, false)) s_display |= s_options[i].flag;
}

static void apply_display(void) {
    Input_SetModes(PbW2_ConfigGetInt("zlzr_mode", 0), PbW2_ConfigGetInt("cstick_mode", 1));
#ifdef PBW2_GPU_GEOMETRY
    PbW2_G3SetWide((s_display & DISPLAY_WIDE_FIELD) != 0);
    PbW2_G3SetNativeWide(PbW2_ConfigGetInt("native_wide", 0));
    PbW2_PicaSetOptions((s_display & DISPLAY_PICA_GEOMETRY) != 0,
                        (s_display & DISPLAY_PICA_NO_EDGES) != 0);
    PbW2_PicaSetAsync((s_display & DISPLAY_PICA_ASYNC) != 0);
#endif
#if defined(PBW2_LINK_GAME)
    /* Stereo parallax pushes: the rasterizer samples the toggle and
     * the 2D mode once per frame; the compositor reads the mode for
     * its right-eye register offsets. Guarded to the game link —
     * the input-capture test build compiles this file without the
     * rasterizer/compositor. */
    PbW2_G3RasterSetParallaxEnabled((s_display & DISPLAY_STEREO_PARALLAX) != 0);
    /* Texture-state caching is disabled due to its low hit rate. */
    PbW2_G3RasterSetTexStateCache(false);
    PbW2_G3RasterSetGpuFog(PbW2_ConfigGetBool("gpu_fog", true));
    PbW2_G3RasterSetWalkFast(PbW2_ConfigGetBool("gpu_walk_fast", false));
    PbW2_G3SetFastPaths(PbW2_ConfigGetBool("gx_fast", true));
    PbW2_G3SetQueueFast(PbW2_ConfigGetBool("g3_queue_fast", false));
    PbW2_G3SetDeferMode(PbW2_ConfigGetInt("g3_thread", 2));
    PbW2_G3SetVramWriteSkip(PbW2_ConfigGetBool("g3_vram_skip", false));
    PbW2_G3SetHandoff(PbW2_ConfigGetBool("g3_handoff", false));
    PbW2_G3ReplaySetSkipGpu(PbW2_ConfigGetBool("stereo_fast", false));
    PbW2_GpuComposeSetLevel(PbW2_ConfigGetInt("gpu_compose", 2));
    PbW2_GpuComposeSetWindows(PbW2_ConfigGetBool("gpu_compose_windows", true));
    PbW2_GpuComposeSetBottomAlpha(PbW2_ConfigGetBool("gpu_b_alpha", false));
    PbW2_GpuComposeSetBright(PbW2_ConfigGetBool("gpu_compose_bright", true));
    PbW2_WaveOutSetLowNotes(PbW2_ConfigGetBool("audio_low_notes", true));
    Audio_SetDspLimiter(PbW2_ConfigGetBool("audio_dsp_limiter", false));
    Audio_SetAdaptiveLead(PbW2_ConfigGetBool("audio_adaptive", false));
    WaveOut_SetLoudness(PbW2_ConfigGetInt("audio_loudness", 1));
    SeqPlayer_SetDsVoices(PbW2_ConfigGetBool("audio_ds_voices", true));
#ifdef PBW2_GPU_GEOMETRY
    PbW2_PicaSetReadbackSplit(PbW2_ConfigGetBool("readback_split", true));
    PbW2_PicaSetUploadSplit(PbW2_ConfigGetBool("upload_split", true));
    PbW2_PicaSetTextureCachePlus(PbW2_ConfigGetBool("tex_cache_plus", false));
    PbW2_PicaSetStereoOnePass(PbW2_ConfigGetBool("stereo_one_pass", false));
    PbW2_PicaSetMidShader(PbW2_ConfigGetBool("fps60_gpu", false));
    PbW2_Fps60SetMode(PbW2_ConfigGetBool("fps60", true));
    PbW2_Fps60SetBattle(PbW2_ConfigGetBool("battle60", false));
#endif
    int stereo2d = PbW2_ConfigGetInt("stereo_2d", 2);
    PbW2_G3RasterSetStereo2dMode(stereo2d);
    PbW2_G3RasterSetFieldLook(PbW2_ConfigGetInt("stereo_look", 0));
    PbW2_ComposeSetStereo2dMode(stereo2d);
    PbW2_ComposeSetInkReuse(PbW2_ConfigGetBool("text_reuse", false));
    PbW2_ComposeSetMenuEdges(PbW2_ConfigGetBool("wide_menu_edges", false));
#endif
}

void Settings_ApplyDisplay(void) {
    apply_display();
}

static bool load_display(const char *path, uint32_t *flags) {
    FILE *file = fopen(path, "rb");
    if (!file) return false;
    char entry[sizeof s_configHeader + 2];
    bool complete = fread(entry, 1, sizeof entry, file) == sizeof entry && fgetc(file) == EOF && !ferror(file);
    fclose(file);
    const unsigned start = sizeof s_configHeader - 1;
    if (!complete || memcmp(entry, s_configHeader, start) || entry[start + 2] != '\n') return false;
    const char *high = entry[start] ? strchr(s_hex, entry[start]) : NULL;
    const char *low = entry[start + 1] ? strchr(s_hex, entry[start + 1]) : NULL;
    if (!high || !low) return false;
    *flags = ((high - s_hex) * 16 + (low - s_hex)) & DISPLAY_MASK;
    return true;
}

void Settings_Init(const char *dir) {
    /* Reuse bottom_fill so existing cards retain the stored option. */
    s_lookRows[0] = (RowDef){"Native wide", "native_wide", kNativeWide, 3, ROW_VALUE, ROW_SPECIAL_NONE,
        "Needs Widescreen 3D. FIELD shows more scenery. ALL also keeps menus at 1:1. Both fill the top screen during 3D battles."};
    s_lookRows[1] = (RowDef){"Bottom size", "bottom_fill", kBottomSize, 2, ROW_VALUE, ROW_SPECIAL_NONE,
        "FULL fills the touch LCD. 1:1 centres the game at 256x192 and ignores taps outside. Settings keep full-size controls."};
    /* The remaining LOOK rows follow the two size controls,
     * then the scale row - the L+R+SELECT hotkey cycle finally gets
     * its menu home as a labelled row (menu-parity.md SS4.1). */
    for (unsigned i = 0; i < ROWS; ++i) {
        s_lookRows[i + 2].label = s_options[i].label;
        s_lookRows[i + 2].key = s_options[i].key;
        s_lookRows[i + 2].labels = kBoolLabels;
        s_lookRows[i + 2].nLabels = 2;
        s_lookRows[i + 2].kind = ROW_VALUE;
        s_lookRows[i + 2].special = ROW_SPECIAL_NONE;
        s_lookRows[i + 2].description = s_options[i].description;
    }
    s_lookRows[ROWS + 2].label = "Scale";
    s_lookRows[ROWS + 2].key = NULL;
    s_lookRows[ROWS + 2].labels = kScaleLabels;
    s_lookRows[ROWS + 2].nLabels = 3;
    s_lookRows[ROWS + 2].kind = ROW_VALUE;
    s_lookRows[ROWS + 2].special = ROW_SPECIAL_SCALE;
    s_lookRows[ROWS + 2].description = "Choose original size, fit both screens, or fit the top only.";
    /* Stereo 2D depth: SoulSilver's stereo_2d for the flat layers —
     * a plain config-backed cycle (key stereo_2d: 0 OFF, 1 GENTLE,
     * 2 FOE DEEPER), staged and committed by the generic row path.
     * It only takes effect alongside the parallax toggle: the
     * compositor's per-eye register offsets need the published
     * scene class the transform path provides. */
    s_lookRows[ROWS + 3].label = "Stereo 2D depth";
    s_lookRows[ROWS + 3].key = "stereo_2d";
    s_lookRows[ROWS + 3].labels = kStereo2dLabels;
    s_lookRows[ROWS + 3].nLabels = 3;
    s_lookRows[ROWS + 3].kind = ROW_VALUE;
    s_lookRows[ROWS + 3].special = ROW_SPECIAL_NONE;
    s_lookRows[ROWS + 3].description = "Depth for 2D layers in stereo: off, gentle, or foe-deeper (SoulSilver's shipped mode).";
    s_lookRows[ROWS + 4].label = "3D strength";
    s_lookRows[ROWS + 4].key = "stereo_strength";
    s_lookRows[ROWS + 4].labels = kStereoStrengthLabels;
    s_lookRows[ROWS + 4].nLabels = 3;
    s_lookRows[ROWS + 4].kind = ROW_VALUE;
    s_lookRows[ROWS + 4].special = ROW_SPECIAL_NONE;
    s_lookRows[ROWS + 4].description = "How far the 3D slider shifts the two eyes: 1X is unchanged, 1.5X or 2X is stronger. The slider still has to be up.";
    s_lookRows[ROWS + 5].label = "Sharp menu text";
    s_lookRows[ROWS + 5].key = "sharp_menu_text";
    s_lookRows[ROWS + 5].labels = kBoolLabels;
    s_lookRows[ROWS + 5].nLabels = 2;
    s_lookRows[ROWS + 5].kind = ROW_VALUE;
    s_lookRows[ROWS + 5].special = ROW_SPECIAL_NONE;
    s_lookRows[ROWS + 5].description = "Draw Settings labels with native game glyphs when the font is ready. Off falls back to stretched 8x8 text.";
    s_lookRows[ROWS + 7] = (RowDef){"Wide menu edges", "wide_menu_edges", kBoolLabels, 2,
                                     ROW_VALUE, ROW_SPECIAL_NONE,
                                     "With Widescreen 3D, extend plain backgrounds on more top-screen menus. Detailed edges stay black."};
    s_lookRows[ROWS + 6] = (RowDef){"3D look (exp.)", "stereo_look", kFieldLooks, 3,
                                     ROW_VALUE, ROW_SPECIAL_NONE,
                                     "Field parallax. DEEP puts scenery behind the screen. POP brings nearby objects forward."};


    snprintf(s_cfgPath, sizeof s_cfgPath, "%s/config.txt", dir);
    snprintf(s_loggerPath, sizeof s_loggerPath, "%s/logger.cfg", dir);
    snprintf(s_oldPath, sizeof s_oldPath, "%s/display.cfg", dir);
    PbW2_ConfigInit(s_cfgPath);
    PbW2_ConfigBegin();
    /* stereo_2d seed: SoulSilver ships its mode 4 (FOE DEEPER) in
     * kCfgDefaults even though its menu labels 3 as the gentle
     * default; B2W2 seeds the same effective value (2 here) the
     * first time the key is absent. FLAGGED taste call — see the
     * stereo branch report. */
    if (!PbW2_ConfigHas("stereo_2d")) PbW2_ConfigSetInt("stereo_2d", 2);
    /* One-way migration: if the config store has none of the display
     * keys, carry the old display.cfg value across once. Afterwards
     * the keys exist and this never runs again; display.cfg itself is
     * left on the card, retired. */
    bool anyKey = false;
    for (unsigned i = 0; i < ROWS; ++i) anyKey = anyKey || PbW2_ConfigHas(s_options[i].key);
    if (!anyKey) {
        uint32_t old = 0;
        char tempPath[168];
        snprintf(tempPath, sizeof tempPath, "%s.tmp", s_oldPath);
        bool loaded = load_display(tempPath, &old) || load_display(s_oldPath, &old);
        if (!loaded) {
            /* A present but unparsable display.cfg silently loading
             * as all-off looks exactly like the settings resetting
             * themselves, so say it out loud. */
            FILE *probe = fopen(s_oldPath, "rb");
            if (probe) {
                fclose(probe);
                Log_Line("CFG", "display.cfg present but unreadable; using defaults");
            }
        }
        if (loaded) {
            for (unsigned i = 0; i < ROWS; ++i)
                PbW2_ConfigSetBool(s_options[i].key, (old & s_options[i].flag) != 0);
            Log_Line("CFG", "staged display.cfg migration (%02lx)", (unsigned long)old);
        }
    }
    PbW2_ConfigCommit();
    derive_display();
    Log_Line("CFG", "display flags loaded: %02lx", (unsigned long)s_display);
    apply_display();
#ifdef PBW2_GPU_GEOMETRY
    /* Boot self-report: PbW2_PicaSetAsync logs only when the value
     * changes, so a run that never toggles gpu_async says nothing
     * about the state its frame-time numbers were produced under
     * for the current configuration. State
     * it once, here, either way. Diagnostics only. */
    Log_Line("GPU", "async readback: %s (setting gpu_async, LOOK tab)",
             (s_display & DISPLAY_PICA_ASYNC) ? "on" : "off");
#endif
    /* Same self-report pattern for zone prefetch (prefetch-audit.md
     * SS2.3): the toggle takes effect at launch, so the boot line is
     * what tells a run log which world it is in. */
    Log_Line("FS", "zone prefetch: %s (setting zone_prefetch, PERF tab)",
             PbW2_ConfigGetBool("zone_prefetch", true) ? "on" : "off");
    Log_Line("FS", "boot prefetch: %s at boot (setting boot_prefetch, PERF tab; needs zone_prefetch)",
             PbW2_ConfigGetBool("boot_prefetch", true) ? "on" : "off");
#ifdef PBW2_GPU_GEOMETRY
    Log_Line("PRES", "gpu present: %s at boot (setting gpu_present, PERF tab)",
             PbW2_ConfigGetBool("gpu_present", false) ? "on" : "off");
#endif
}

bool Settings_FpsCounterOn(void) {
    if (s_fpsOverride >= 0) return s_fpsOverride != 0;
    return PbW2_ConfigGetBool("fps_counter", false);
}

/* Cycle the fit flags 1:1 -> Fit -> Top fit. A display preference,
 * so unlike the FPS hotkey it persists through the store. Used by
 * the L+R+SELECT hotkey; the LOOK scale row stages the same cycle
 * and commits it on close, so the two always agree afterwards. */
static void cycle_scale(void) {
    static const char *const names[3] = { "1:1", "fit", "top fit" };
    unsigned state = (s_display & DISPLAY_LCD_FIT) ? 1 : (s_display & DISPLAY_TOP_FIT) ? 2 : 0;
    state = (state + 1) % 3;
    PbW2_ConfigBegin();
    PbW2_ConfigSetBool("lcd_fit", state == 1);
    PbW2_ConfigSetBool("top_fit", state == 2);
    if (!PbW2_ConfigCommit()) return;
    derive_display();
    apply_display();
    Log_Line("CFG", "scale cycle -> %s", names[state]);
}

bool Settings_Open(void) {
    return s_open;
}

static void open_menu(void) {
#if defined(PBW2_LINK_GAME)
    PbW2_FieldNotesClose();
#endif
    reset_navigation();
    snapshot_stage();
    s_open = true;
    memset(s_tabRow, 0, sizeof s_tabRow);
    memset(s_tabTop, 0, sizeof s_tabTop);
    s_row = 0;
    s_top = 0;
    Log_Line("CFG", "settings open");
}

/* Commit every staged change through the config store, then derive
 * the applied state back out of the store: stored == applied by
 * construction, checked and logged (REQ-4 caution). */
static void commit_stage(void) {
    bool exportArmed = false, changeFps = false;
    PbW2_ConfigBegin();
    for (unsigned t = 0; t < TAB_COUNT; ++t) {
        unsigned n;
        const RowDef *rows = tab_def(t, &n);
        for (unsigned i = 0; i < n; ++i) {
            const RowDef *row = &rows[i];
            if (row->kind == ROW_ACTION) {
                if (s_stage[t][i] != 0) exportArmed = true;
                continue;
            }
            if (row->kind != ROW_VALUE || s_stage[t][i] == s_openVal[t][i]) continue;
            if (row->special == ROW_SPECIAL_SCALE) {
                PbW2_ConfigSetBool("lcd_fit", s_stage[t][i] == 1);
                PbW2_ConfigSetBool("top_fit", s_stage[t][i] == 2);
            } else if (row->special == ROW_SPECIAL_LOGMODE) {
                /* File contract only: logger.cfg on close, never
                 * the config store (see the P4 block above). */
                write_logger_mode(s_stage[t][i]);
            } else if (row->key) {
                PbW2_ConfigSetInt(row->key, s_stage[t][i]);
            }
            Log_Line("CFG", "%s -> %s", row->label, row->labels[s_stage[t][i]]);
            if (row->key && strcmp(row->key, "fps_counter") == 0) changeFps = true;
        }
    }
    if (PbW2_ConfigCommit()) {
        if (changeFps) s_fpsOverride = -1;
        derive_display();
        apply_display();
        Log_Line("CFG", "settings applied on close: display flags %02lx", (unsigned long)s_display);
    }
    if (exportArmed) {
        /* Export save: hand the request to the IO worker; the
         * settings screen does no file IO itself. */
        SaveBackup_RequestExport();
        Log_Line("CFG", "export save requested");
    }
}

static void close_menu(uint32_t held) {
    commit_stage();
    s_open = false;
    s_waitRelease = true;
    s_releaseMask = held;
    Log_Line("CFG", "settings close");
}

static void step_row(int dir) {
    unsigned n;
    const RowDef *rows = tab_def(s_tab, &n);
    if (s_row >= n) return;
    const RowDef *row = &rows[s_row];
    if (row->kind != ROW_VALUE && row->kind != ROW_ACTION) return;
    int v = s_stage[s_tab][s_row] + dir;
    v %= row->nLabels;
    if (v < 0) v += row->nLabels;
    s_stage[s_tab][s_row] = v;
}

static void clamp_scroll(void) {
    if (s_row < s_top) s_top = s_row;
    if (s_row >= s_top + ROWS_VISIBLE) s_top = s_row - ROWS_VISIBLE + 1;
}

static void switch_tab(unsigned tab) {
    if (tab >= visible_tabs()) return;
    reset_navigation();
    s_tabRow[s_tab] = s_row;
    s_tabTop[s_tab] = s_top;
    s_tab = tab;
    s_row = s_tabRow[tab];
    s_top = s_tabTop[tab];
}


#if defined(PBW2_LINK_GAME)
/* L+R+X+Y screenshot: dump the current LCD framebuffers as 24-bit
 * BMPs in the game SD directory (shot_top.bmp, shot_top_right.bmp
 * when stereo is on, shot_bottom.bmp). Fixed names, overwrite, no
 * dates in the filename or the log. Swallowed so the chord cannot
 * also open Settings. */
static void put_le16(unsigned char *p, unsigned v) {
    p[0] = (unsigned char)(v & 255);
    p[1] = (unsigned char)((v >> 8) & 255);
}
static void put_le32(unsigned char *p, unsigned v) {
    p[0] = (unsigned char)(v & 255);
    p[1] = (unsigned char)((v >> 8) & 255);
    p[2] = (unsigned char)((v >> 16) & 255);
    p[3] = (unsigned char)((v >> 24) & 255);
}

static int write_lcd_bmp(const char *path, gfxScreen_t screen, gfx3dSide_t side) {
    u16 stride = 0, land_h = 0;
    const u16 *fb = (const u16 *)gfxGetFramebuffer(screen, side, &stride, &land_h);
    if (!fb || stride == 0 || land_h == 0) return 0;
    unsigned w = land_h, h = stride;
    unsigned rowBytes = (w * 3 + 3u) & ~3u;
    unsigned dataSize = rowBytes * h;
    unsigned fileSize = 54 + dataSize;
    unsigned char hdr[54];
    memset(hdr, 0, sizeof hdr);
    hdr[0] = 'B';
    hdr[1] = 'M';
    put_le32(hdr + 2, fileSize);
    put_le32(hdr + 10, 54);
    put_le32(hdr + 14, 40);
    put_le32(hdr + 18, w);
    put_le32(hdr + 22, h);
    put_le16(hdr + 26, 1);
    put_le16(hdr + 28, 24);
    put_le32(hdr + 34, dataSize);
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    if (fwrite(hdr, 1, 54, f) != 54) {
        fclose(f);
        return 0;
    }
    unsigned char row[400 * 3 + 4];
    if (rowBytes > sizeof row) {
        fclose(f);
        return 0;
    }
    memset(row, 0, rowBytes);
    /* Column-major LCD: landscape (sx, sy) is fb[sx*stride+(stride-1-sy)].
     * BMP is bottom-up, so file row 0 is sy = h-1. */
    for (int y = (int)h - 1; y >= 0; --y) {
        for (unsigned x = 0; x < w; ++x) {
            u16 p = fb[x * stride + (stride - 1u - (unsigned)y)];
            unsigned r = ((p >> 11) & 31) * 255 / 31;
            unsigned g = ((p >> 5) & 63) * 255 / 63;
            unsigned b = (p & 31) * 255 / 31;
            unsigned o = x * 3;
            row[o] = (unsigned char)b;
            row[o + 1] = (unsigned char)g;
            row[o + 2] = (unsigned char)r;
        }
        if (fwrite(row, 1, rowBytes, f) != rowBytes) {
            fclose(f);
            return 0;
        }
    }
    fclose(f);
    return 1;
}

static void dump_screenshots(void) {
    char path[256];
    int n = 0;
    snprintf(path, sizeof path, "%s/shot_top.bmp", PBW2_SD_DIR);
    n += write_lcd_bmp(path, GFX_TOP, GFX_LEFT);
    snprintf(path, sizeof path, "%s/shot_top_right.bmp", PBW2_SD_DIR);
    n += write_lcd_bmp(path, GFX_TOP, GFX_RIGHT);
    snprintf(path, sizeof path, "%s/shot_bottom.bmp", PBW2_SD_DIR);
    n += write_lcd_bmp(path, GFX_BOTTOM, GFX_LEFT);
    Log_Line("SHOT", "dumped %d BMP%s to the game SD directory", n, n == 1 ? "" : "s");
}
#endif

bool Settings_Handle(uint32_t down, uint32_t held) {
    /* Release-wait: after a close, swallow everything until the
     * buttons held at close have all been released. */
    if (s_waitRelease) {
        if (held & s_releaseMask) return true;
        s_waitRelease = false;
    }
    /* The game's own soft-reset combo must reach OS_ResetSystem.
     * Do not treat it as the FPS or scale hotkey, and do not
     * swallow the buttons. Off, the combo is still swallowed by
     * those hotkeys and the hang remains if the game does see it. */
    if (!s_open && PbW2_ConfigGetBool("soft_reset", true) &&
        (held & (KEY_L | KEY_R | KEY_START | KEY_SELECT)) ==
            (KEY_L | KEY_R | KEY_START | KEY_SELECT)) {
        return false;
    }
    /* L+R+X+Y dumps the LCDs and is swallowed so it cannot also
     * open or close Settings (that chord is L+R+Y). */
    if ((held & KEY_L) && (held & KEY_R) && (held & KEY_X) && (held & KEY_Y) &&
        (down & (KEY_X | KEY_Y))) {
#if defined(PBW2_LINK_GAME)
        if (!s_open) dump_screenshots();
#endif
        return true;
    }
    if ((held & KEY_L) && (held & KEY_R) && (down & KEY_Y)) {
        if (s_open)
            close_menu(held);
        else
            open_menu();
        return true;
    }
    /* Hotkeys: L+R held + an edge press, only while Settings is
     * closed. Returning true swallows the whole held set, so the
     * game never sees START/SELECT leak through (input.c's blocked
     * mask is sticky while held). The four-button soft-reset combo
     * is handled above and never reaches these. SELECT=reset is
     * not added. */
    if (!s_open && (held & KEY_L) && (held & KEY_R)) {
        if (down & KEY_START) {
            s_fpsOverride = Settings_FpsCounterOn() ? 0 : 1;
            Log_Line("CFG", "fps counter %s (hotkey)", s_fpsOverride ? "on" : "off");
            return true;
        }
        if (down & KEY_SELECT) {
            cycle_scale();
            return true;
        }
    }
    if (!s_open) {
        /* Corner-hold open: touch held in the top-left corner of the
         * bottom screen (DS coords x<32, y<24) for ~0.3 s. */
        if (held & KEY_TOUCH) {
            touchPosition touch;
            hidTouchRead(&touch);
            if (touch.px * 4 / 5 < 32 && touch.py * 4 / 5 < 24) {
                if (++s_cornerFrames >= 18) {
                    s_cornerFrames = 0;
                    open_menu();
                    return true;
                }
            } else {
                s_cornerFrames = 0;
            }
        } else {
            s_cornerFrames = 0;
        }
        return false;
    }

    /* ---- menu open ---- */
    if (!(held & KEY_TOUCH)) s_dragRail = false;
    uint32_t move = row_press(down, held);
    if ((down & KEY_B) || (down & KEY_START)) {
        close_menu(held);
        return true;
    }
    if (down & KEY_SELECT) {
        s_debugShown = !s_debugShown;
        if (!s_debugShown && s_tab == TAB_DEBUG) switch_tab(TAB_SYSTEM);
        Log_Line("APP", "debug tab %s", s_debugShown ? "shown" : "hidden");
        return true;
    }
    if (down & KEY_L) {
        switch_tab((s_tab + visible_tabs() - 1) % visible_tabs());
        return true;
    }
    if (down & KEY_R) {
        switch_tab((s_tab + 1) % visible_tabs());
        return true;
    }
    unsigned n;
    tab_def(s_tab, &n);
    if (n > 0) {
        if (down & KEY_ZL) s_row = s_row >= ROWS_VISIBLE ? s_row - ROWS_VISIBLE : 0;
        if (down & KEY_ZR) s_row = s_row + ROWS_VISIBLE < n ? s_row + ROWS_VISIBLE : n - 1;
        if (down & KEY_Y) {
            s_stage[s_tab][s_row] = s_openVal[s_tab][s_row];
            clamp_scroll();
            return true;
        }
        if (move & KEY_DUP) s_row = (s_row + n - 1) % n;
        if (move & KEY_DDOWN) s_row = (s_row + 1) % n;
    }
    if ((down & KEY_A) || (down & KEY_DRIGHT)) step_row(1);
    if ((down & KEY_X) || (down & KEY_DLEFT)) step_row(-1);
    if ((down & KEY_TOUCH) || s_dragRail) {
        touchPosition touch;
        hidTouchRead(&touch);
        /* Touch arrives in 320x240 screen px; the menu lives in
         * 256x192 DS px. */
        unsigned tx = touch.px * 4 / 5, ty = touch.py * 4 / 5;
        unsigned height = ROWS_VISIBLE * ROW_PITCH - 3;
        bool inList = ty >= LIST_Y && ty <= LIST_Y + height;
        if (n > ROWS_VISIBLE && (s_dragRail || (tx >= 246 && inList))) {
            /* A drag stays on the rail even if the stylus leaves it.
             * Clamp at the endpoints without activating a row or tab. */
            s_dragRail = true;
            unsigned pos = ty < LIST_Y ? 0 : ty > LIST_Y + height ? height : ty - LIST_Y;
            s_top = (pos * (n - ROWS_VISIBLE) + height / 2) / height;
            s_row = s_top + ROWS_VISIBLE / 2;
            return true;
        }
        if (ty < TAB_H) {
            switch_tab(tx * visible_tabs() / CANVAS_W);
        } else if (inList && n > 0) {
            unsigned rel = ty - LIST_Y;
            unsigned k = rel / ROW_PITCH;
            if (rel % ROW_PITCH < ROW_H && s_top + k < n) {
                unsigned row = s_top + k;
                unsigned n2;
                const RowDef *rows = tab_def(s_tab, &n2);
                const RowDef *def = &rows[row];
                /* SS touch semantics: tap the value pill's left/right
                 * half to step back/forward; tap the name to select,
                 * tap it again to step forward. */
                bool onPill = false;
                if (def->kind == ROW_VALUE || def->kind == ROW_ACTION) {
                    const char *val = def->labels[s_stage[s_tab][row]];
#if defined(PBW2_LINK_GAME)
                    unsigned pw = (unsigned)text_w(val) + 10;
#else
                    unsigned pw = strlen(val) * 8 + 10;
#endif
                    if (pw < 30) pw = 30;
                    unsigned x1 = (n > ROWS_VISIBLE) ? 246 : 253;
                    unsigned xr = x1 - (row == s_row ? 11 : 4);
                    if (tx >= xr - pw && tx < xr) {
                        onPill = true;
                        s_row = row;
                        step_row(tx < xr - pw / 2 ? -1 : 1);
                    }
                }
                if (!onPill) {
                    if (row == s_row)
                        step_row(1);
                    else
                        s_row = row;
                }
            }
        }
    }
    clamp_scroll();
    return true;
}

uint32_t Settings_DisplayFlags(void) {
    return s_display;
}

/* ------------------------- drawing ------------------------- */
#if defined(PBW2_LINK_GAME)
static u16 s_canvas[CANVAS_W * CANVAS_H];
/* Game fonts are Unicode (res/fonts/font/<id>/font.json): 'A' is U+0041
 * and é is U+00E9. Labels are UTF-8 C strings, so "Pokémon" is the
 * bytes 50 6F 6B C3 A9 6D 6F 6E. The cache used to hold only ASCII
 * 32-126 and glyph_index() mapped every other byte to '?', so é
 * (and the em dash '—' in a few descriptions) drew as "??". Cache
 * every charcode the menu can ask for, and walk strings as UTF-8. */
enum { CELL_SIZE = 16, MENU_LABELS = 32, GLYPH_CACHE = 256 };
static struct {
    u16 code;
    GlyphInfo info;
    u8 pixels[CELL_SIZE * CELL_SIZE / 2];
} s_glyphs[GLYPH_CACHE];
static unsigned s_glyphCount;
static bool s_fontReady, s_nativeText;
static u8 s_letterIndex, s_shadowIndex;

typedef struct {
    char text[96];
    int x, y;
    u16 color;
} MenuLabel;
static MenuLabel s_labels[MENU_LABELS];
static unsigned s_labelCount;

static void cache_glyph(Font *font, u16 c) {
    if (s_glyphCount >= GLYPH_CACHE) return;
    for (unsigned i = 0; i < s_glyphCount; ++i)
        if (s_glyphs[i].code == c) return;
    unsigned i = s_glyphCount++;
    s_glyphs[i].code = c;
    GFL_FontGetGlyph(font, c, s_glyphs[i].pixels, &s_glyphs[i].info);
}

void Settings_CacheGameFont(Font *font) {
    if (!font || __atomic_load_n(&s_fontReady, __ATOMIC_ACQUIRE)) return;

    u8 background;
    GFL_TextRndGetGlobalColors(&s_letterIndex, &s_shadowIndex, &background);
    if (s_letterIndex == background) return;
    s_glyphCount = 0;
    for (unsigned c = 32; c <= 126; ++c) cache_glyph(font, (u16)c);
    /* Latin-1 supplement: é, ñ, and the other Western European letters
     * the font already has. Cached here (game thread) so the present
     * thread never calls GFL_FontGetGlyph. */
    for (unsigned c = 0xA0; c <= 0xFF; ++c) cache_glyph(font, (u16)c);
    static const u16 extras[] = {
        0x2013, /* – en dash */
        0x2014, /* — em dash (a few descriptions use it) */
        0x2026, /* … */
        0x2640, /* ♀ */
        0x2642, /* ♂ */
    };
    for (unsigned i = 0; i < sizeof extras / sizeof extras[0]; ++i) cache_glyph(font, extras[i]);
    __atomic_store_n(&s_fontReady, true, __ATOMIC_RELEASE);
    Log_Line("CFG", "settings use native game glyphs");
}

/* Next Unicode scalar in a UTF-8 string; returns the byte advance.
 * Overlong or invalid sequences become '?' and consume one byte. */
static unsigned next_code(const char *s, unsigned *code) {
    unsigned char b = (unsigned char)*s;
    if (b == 0) {
        *code = 0;
        return 0;
    }
    if (b < 0x80) {
        *code = b;
        return 1;
    }
    if ((b & 0xE0) == 0xC0 && (s[1] & 0xC0) == 0x80) {
        unsigned c = ((unsigned)(b & 0x1F) << 6) | (unsigned)(s[1] & 0x3F);
        if (c >= 0x80) {
            *code = c;
            return 2;
        }
    } else if ((b & 0xF0) == 0xE0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) {
        unsigned c = ((unsigned)(b & 0x0F) << 12) | ((unsigned)(s[1] & 0x3F) << 6) | (unsigned)(s[2] & 0x3F);
        if (c >= 0x800) {
            *code = c;
            return 3;
        }
    } else if ((b & 0xF8) == 0xF0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80 && (s[3] & 0xC0) == 0x80) {
        /* 4-byte: outside the font's 16-bit charcodes. */
        *code = '?';
        return 4;
    }
    *code = '?';
    return 1;
}

static unsigned glyph_index(unsigned c) {
    if (c > 0xFFFF) c = '?';
    for (unsigned i = 0; i < s_glyphCount; ++i)
        if (s_glyphs[i].code == (u16)c) return i;
    for (unsigned i = 0; i < s_glyphCount; ++i)
        if (s_glyphs[i].code == '?') return i;
    return 0;
}

bool Settings_DrawCaption(u16 *fb, unsigned width, unsigned x, unsigned y,
                          unsigned span, const char *text, u16 color) {
    if (!__atomic_load_n(&s_fontReady, __ATOMIC_ACQUIRE) || x + span > width || y + CELL_SIZE > 240)
        return false;
    unsigned size = 0;
    for (const char *c = text; *c; ++c) {
        if (*c < 32 || *c > 126) return false;
        size += s_glyphs[*c - 32].info.advance;
    }
    if (!size || size > span) return false;
    unsigned end = x + span;
    x += (span - size) / 2;
    for (const char *c = text; *c; ++c) {
        unsigned index = *c - 32; /* ASCII is the first contiguous cached range. */
        const GlyphInfo *info = &s_glyphs[index].info;
        const u8 *glyph = s_glyphs[index].pixels;
        for (unsigned gy = 0; gy < info->height && gy < CELL_SIZE; ++gy) {
            for (unsigned gx = 0; gx < info->width && gx < CELL_SIZE; ++gx) {
                unsigned tile = (gy / 8) * 2 + gx / 8;
                unsigned data = glyph[tile * 32 + (gy & 7) * 4 + (gx & 7) / 2];
                unsigned ink = (data >> ((gx & 1) * 4)) & 15;
                unsigned px = x + info->x + gx;
                if (px < end && ink == s_letterIndex) fb[px * 240 + 239 - y - gy] = color;
            }
        }
        x += info->advance;
    }
    return true;
}

static void draw_labels(u16 *fb, unsigned stride, unsigned width, int offset) {
    for (unsigned i = 0; i < s_labelCount; ++i) {
        const MenuLabel *label = &s_labels[i];
        int x = offset + 5 * label->x / 4;
        int y = 5 * label->y / 4;
        for (const char *c = label->text; *c; ) {
            unsigned code, step = next_code(c, &code);
            c += step ? step : 1;
            unsigned index = glyph_index(code);
            const GlyphInfo *info = &s_glyphs[index].info;
            const u8 *glyph = s_glyphs[index].pixels;
            for (unsigned gy = 0; gy < info->height && gy < CELL_SIZE; ++gy) {
                for (unsigned gx = 0; gx < info->width && gx < CELL_SIZE; ++gx) {
                    unsigned tile = (gy / 8) * 2 + gx / 8;
                    unsigned data = glyph[tile * 32 + (gy & 7) * 4 + (gx & 7) / 2];
                    unsigned ink = (data >> ((gx & 1) * 4)) & 15;
                    unsigned px = x + info->x + gx, py = y + gy;
                    if (px >= width || py >= stride) continue;
                    if (ink == s_letterIndex) fb[px * stride + stride - 1 - py] = label->color;
                    else if (ink && ink == s_shadowIndex) fb[px * stride + stride - 1 - py] = COL_BG_BOT;
                }
            }
            x += info->advance;
        }
    }
}


static u16 mix565(u16 a, u16 c, int t, int n) {
    int ar = (a >> 11) & 31, ag = (a >> 5) & 63, ab = a & 31;
    int cr = (c >> 11) & 31, cg = (c >> 5) & 63, cb = c & 31;
    int r = ar + (cr - ar) * t / n, g = ag + (cg - ag) * t / n, b = ab + (cb - ab) * t / n;
    return (u16)((r << 11) | (g << 5) | b);
}

static void cv_px(int x, int y, u16 color) {
    if ((unsigned)x < CANVAS_W && (unsigned)y < CANVAS_H) s_canvas[y * CANVAS_W + x] = color;
}

static void cv_fill(int x0, int y0, int x1, int y1, u16 color) {
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > CANVAS_W) x1 = CANVAS_W;
    if (y1 > CANVAS_H) y1 = CANVAS_H;
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) s_canvas[y * CANVAS_W + x] = color;
}

static void cv_grad(int x0, int y0, int x1, int y1, u16 a, u16 c) {
    for (int y = y0; y < y1; ++y) cv_fill(x0, y, x1, y + 1, mix565(a, c, y - y0, y1 - y0 > 1 ? y1 - y0 - 1 : 1));
}

/* Cut-corner box, SS's saBox shape: `rim` px edge, rest fill. */
static void cv_box(int x0, int y0, int x1, int y1, u16 fill, u16 edge, int rim) {
    for (int y = y0; y < y1; ++y) {
        int dy = y - y0 < y1 - 1 - y ? y - y0 : y1 - 1 - y;
        int cut = 2 - dy > 0 ? 2 - dy : 0;
        for (int x = x0 + cut; x < x1 - cut; ++x) {
            int dx = x - x0 < x1 - 1 - x ? x - x0 : x1 - 1 - x;
            cv_px(x, y, (dy < rim || dx < rim || dx + dy < 2 + rim) ? edge : fill);
        }
    }
}

static void cv_text(int x, int y, const char *text, u16 color) {
    if (s_nativeText) {
        if (s_labelCount < MENU_LABELS) {
            MenuLabel *label = &s_labels[s_labelCount++];
            *label = (MenuLabel){.x = x, .y = y, .color = color};
            snprintf(label->text, sizeof label->text, "%s", text);
        }
        return;
    }
    const ConsoleFont *font = &consoleGetDefault()->font;
    for (; *text; ++text, x += 8) {
        const u8 *glyph = font->gfx + 8 * ((unsigned char)*text - font->asciiOffset);
        for (unsigned dx = 0; dx < 8; ++dx)
            for (unsigned dy = 0; dy < 8; ++dy)
                if (glyph[dy] & (0x80u >> dx)) cv_px(x + (int)dx, y + (int)dy, color);
    }
}

static int text_w(const char *text) {
    if (!s_nativeText) return (int)strlen(text) * 8;
    int width = 0;
    for (; *text; ) {
        unsigned code, step = next_code(text, &code);
        text += step ? step : 1;
        width += s_glyphs[glyph_index(code)].info.advance;
    }
    return (width * 4 + 4) / 5;
}

static void cv_arrow(int x, int y, int dir, u16 color) {
    for (int k = 0; k < 4; k++)
        for (int yy = k; yy < 7 - k; yy++) cv_px(dir > 0 ? x + k : x + 3 - k, y + yy, color);
}

/* A right-aligned value pill; returns its left x. */
static int cv_pill(int xr, int y0, const char *text, u16 fill, u16 ink) {
    int w = text_w(text) + 10;
    if (w < 30) w = 30;
    int x0 = xr - w;
    cv_box(x0, y0, xr, y0 + 12, fill, fill, 1);
    cv_text(x0 + (w - text_w(text)) / 2, y0 + 2, text, ink);
    return x0;
}

static const char *readonly_value(unsigned tab, unsigned row, char *buf, size_t size) {
    if (tab == TAB_AUDIO) {
        unsigned target = Audio_MixTarget();
        if (!target) return "OFF";
        if (s_audioRows[row].special == ROW_SPECIAL_MIX_TARGET)
            snprintf(buf, size, "%u blocks", target);
        else
            snprintf(buf, size, "%u", Audio_MixUnderruns());
        return buf;
    }
    /* DEBUG read-only rows, in s_debugRows order after the two
     * config-backed rows, the Log mode row and its note row. */
    if (row == 4) return "config.txt";
    if (row == 5) {
        snprintf(buf, size, "%u", PbW2_ConfigFileReads());
        return buf;
    }
    snprintf(buf, size, "%02lx", (unsigned long)s_display);
    return buf;
}

/* A long label must leave room for the value and both arrows. */
static void row_name(int x, int y, int right, const char *label) {
    if (x + text_w(label) <= right) {
        cv_text(x, y, label, COL_NAME);
        return;
    }
    char shortName[96];
    unsigned kept = 0;
    while (label[kept]) {
        unsigned code, step = next_code(label + kept, &code);
        if (!step || kept + step + 4 > sizeof shortName) break;
        memcpy(shortName + kept, label + kept, step);
        memcpy(shortName + kept + step, "...", 4);
        if (x + text_w(shortName) > right) break;
        kept += step;
    }
    memcpy(shortName + kept, "...", 4);
    cv_text(x, y, shortName, COL_NAME);
}

static void draw_canvas(void) {
    /* Backdrop: vertical gradient in B2W2's teals. */
    cv_grad(0, 0, CANVAS_W, CANVAS_H, COL_BG_TOP, COL_BG_BOT);

    /* Tab strip: equal-width boxes across the full width; the
     * selected tab is filled with a darker underline strip. */
    unsigned nt = visible_tabs();
    for (unsigned t = 0; t < nt; ++t) {
        int x0 = (int)(t * CANVAS_W / nt) + 2, x1 = (int)((t + 1) * CANVAS_W / nt) - 2;
        bool on = t == s_tab;
        cv_box(x0, 2, x1, TAB_H, on ? COL_TAB_ON : COL_TAB_OFF, COL_BG_BOT, 1);
        if (on) cv_fill(x0 + 2, TAB_H - 3, x1 - 2, TAB_H - 1, COL_TAB_ON_EDGE);
        const char *label = s_tabNames[t];
        if (text_w(label) > x1 - x0 - 2) label = s_tabShort[t];
        cv_text((x0 + x1) / 2 - text_w(label) / 2, 6, label, COL_TAB_TEXT);
    }

    /* Always spell out the selected tab here, even on the narrow strip. */
    unsigned n;
    const RowDef *rows = tab_def(s_tab, &n);
    unsigned nSettings = 0;
    for (unsigned i = 0; i < n; ++i)
        if (rows[i].kind != ROW_NOTE) ++nSettings;
    cv_grad(2, BAND_Y, 254, BAND_Y + BAND_H, COL_BAND_A, COL_BAND_B);
    cv_text(7, BAND_Y + 2, s_tabNames[s_tab], COL_BAND_TEXT);
    char count[24];
    if (n > ROWS_VISIBLE)
        snprintf(count, sizeof count, "%u-%u / %u", s_top + 1, s_top + ROWS_VISIBLE, n);
    else
        snprintf(count, sizeof count, nSettings == 1 ? "1 setting" : "%u settings", nSettings);
    cv_text(249 - text_w(count), BAND_Y + 2, count, COL_BAND_TEXT);

    /* List: full-width row cards, value as a right-aligned pill,
     * selected row gets a thicker bright rim and < > arrows flanking
     * the pill, a changed row a red dot at its top-left corner. */
    bool scroll = n > ROWS_VISIBLE;
    for (unsigned k = 0; k < ROWS_VISIBLE && s_top + k < n; ++k) {
        unsigned i = s_top + k;
        const RowDef *row = &rows[i];
        int x0 = 3, x1 = scroll ? 246 : 253;
        int y0 = LIST_Y + (int)k * ROW_PITCH, y1 = y0 + ROW_H;
        bool sel = i == s_row;
        cv_box(x0, y0, x1, y1, sel ? COL_SEL_FILL : COL_CARD, sel ? COL_SEL_EDGE : COL_CARD_EDGE, sel ? 2 : 1);
        int labelRight = x1 - 4;
        if (row->kind == ROW_VALUE || row->kind == ROW_ACTION) {
            const char *val = row->labels[s_stage[s_tab][i]];
            bool isOn = strcmp(val, "ON") == 0, isOff = strcmp(val, "OFF") == 0;
            int xr = x1 - (sel ? 11 : 4);
            int px0 = cv_pill(xr, y0 + 3, val, isOn ? COL_PILL_ON : isOff ? COL_PILL_OFF : COL_PILL_OTHER,
                              isOff ? COL_PILL_OFF_TEXT : COL_PILL_TEXT);
            labelRight = px0 - (sel ? 10 : 4);
            if (sel) {
                cv_arrow(px0 - 6, y0 + 5, -1, COL_ARROW);
                cv_arrow(xr + 3, y0 + 5, 1, COL_ARROW);
            }
            if (s_stage[s_tab][i] != s_openVal[s_tab][i])
                cv_fill(x0 + 2, y0 + 2, x0 + 5, y0 + 5, COL_CHANGED);
        } else if (row->kind == ROW_READONLY) {
            char buf[24];
            const char *val = readonly_value(s_tab, i, buf, sizeof buf);
            int xr = x1 - 4;
            labelRight = cv_pill(xr, y0 + 3, val, COL_PILL_OTHER, COL_PILL_TEXT) - 4;
        }
        row_name(x0 + 6, y0 + 4, labelRight, row->label);
    }
    if (scroll) {
        int h = ROWS_VISIBLE * ROW_PITCH - 2;
        int th = h * ROWS_VISIBLE / (int)n;
        if (th < 10) th = 10;
        int ty = LIST_Y + (h - th) * (int)s_top / ((int)n - ROWS_VISIBLE);
        cv_box(248, LIST_Y, 254, LIST_Y + h, COL_SCROLL_RAIL, COL_SCROLL_RAIL, 1);
        cv_box(248, ty, 254, ty + th, COL_SCROLL_THUMB, COL_SCROLL_THUMB, 1);
    }

    /* Footer: gradient band with key chips [L R] tab [A] change
     * [B] close. */
    cv_grad(0, FOOT_Y, CANVAS_W, CANVAS_H, COL_BAND_B, COL_BG_BOT);
    static const char *const keys[3][2] = { { "L R", "tab" }, { "A", "change" }, { "B", "close" } };
    int x = 5;
    for (int i = 0; i < 3; ++i) {
        int w = text_w(keys[i][0]) + 10;
        cv_box(x, FOOT_Y + 3, x + w, 189, COL_CHIP, COL_CHIP, 1);
        cv_text(x + 5, FOOT_Y + 5, keys[i][0], COL_CHIP_TEXT);
        x += w + 3;
        cv_text(x, FOOT_Y + 5, keys[i][1], COL_FOOT_TEXT);
        x += text_w(keys[i][1]) + 9;
    }
}
#endif

#if defined(PBW2_LINK_GAME)
static void describe_row(int x, int y, const char *description) {
    char line[96];
    unsigned length = 0;
    for (unsigned lines = 0; lines < 3 && *description; ++lines) {
        unsigned split = 0;
        length = 0;
        while (description[length] && length < sizeof line - 1) {
            unsigned code, step = next_code(description + length, &code);
            if (!step || length + step >= sizeof line) break;
            if (description[length] == ' ') split = length;
            memcpy(line + length, description + length, step);
            length += step;
            line[length] = 0;
            if (text_w(line) > 206) {
                length -= step;
                line[length] = 0;
                break;
            }
        }
        if (description[length] && split) length = split;
        line[length] = 0;
        cv_text(x, y + 13 * lines, line, COL_TAB_TEXT);
        description += length;
        while (*description == ' ') ++description;
    }
}
#endif

void Settings_DrawTop(void) {
#if defined(PBW2_LINK_GAME)
    u16 stride, width;
    u16 *fb = (u16 *)gfxGetFramebuffer(GFX_TOP, GFX_LEFT, &stride, &width);
    if (!fb || stride != 240 || width != 400) return;
    s_nativeText = __atomic_load_n(&s_fontReady, __ATOMIC_ACQUIRE) && PbW2_ConfigGetBool("sharp_menu_text", true);
    s_labelCount = 0;

    enum { LEFT = 12, RIGHT = 244, TOP = 19, BOTTOM = 173 };
    cv_box(LEFT, TOP, RIGHT, BOTTOM, COL_BG_TOP, COL_TAB_ON_EDGE, 1);
    cv_fill(LEFT + 2, TOP + 2, RIGHT - 2, TOP + 23, COL_TAB_ON);
    cv_text(20, TOP + 5, "SETTINGS", COL_TAB_TEXT);
    cv_pill(RIGHT - 8, TOP + 5, "INPUT PAUSED", COL_BG_BOT, COL_TAB_TEXT);
    cv_text(20, 46, "Pokemon " PBW2_GAME_NAME " for New 3DS", COL_TAB_TEXT);
    cv_text(20, 61, "Build " PBW2_BUILD_NUMBER_TEXT(PBW2_BUILD_NUMBER) " (" PBW2_BUILD_COMMIT ") | " __DATE__, COL_TAB_TEXT);

    unsigned count;
    const RowDef *rows = tab_def(s_tab, &count);
    const RowDef *row = &rows[s_row < count ? s_row : 0];
    char breadcrumb[96];
    snprintf(breadcrumb, sizeof breadcrumb, "%s   %u / %u", s_tabNames[s_tab], s_row + 1, count);
    cv_text(20, 81, breadcrumb, COL_TAB_ON_EDGE);
    cv_text(20, 98, row->label, COL_TAB_TEXT);
    const char *status = row->key && !strcmp(row->key, "wfc_socket_test") ? NetCheck_TestStatus() : NULL;
    describe_row(20, 114, status ? status : row->description);

    cv_fill(LEFT + 2, 153, RIGHT - 2, BOTTOM - 2, COL_BG_BOT);
    cv_text(20, 157, s_stage[s_tab][s_row] != s_openVal[s_tab][s_row]
                    ? "Y Undo row    B Apply"
                    : "ZL ZR Page    B Apply", COL_TAB_TEXT);

    for (unsigned x = 0; x < width; ++x) {
        for (unsigned y = 0; y < stride; ++y) {
            u16 *pixel = &fb[x * stride + stride - 1 - y];
            int sx = ((int)x - 40) * 4 / 5, sy = y * 4 / 5;
            int dy = sy - TOP < BOTTOM - 1 - sy ? sy - TOP : BOTTOM - 1 - sy;
            int cut = dy < 2 ? 2 - dy : 0;
            if (dy >= 0 && sx >= LEFT + cut && sx < RIGHT - cut)
                *pixel = s_canvas[sy * CANVAS_W + sx];
            else
                *pixel = (*pixel >> 1) & 0x7bef;
        }
    }
    draw_labels(fb, stride, width, 40);
#endif
}

void Settings_Draw(void) {
#if defined(PBW2_LINK_GAME)
    u16 stride, width;
    u16 *fb = (u16 *)gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, &stride, &width);
    if (!fb || stride != 240 || width != 320) return;
    s_nativeText = __atomic_load_n(&s_fontReady, __ATOMIC_ACQUIRE) && PbW2_ConfigGetBool("sharp_menu_text", true);
    s_labelCount = 0;
    draw_canvas();
    /* Present the 256x192 canvas at 320x240 (uniform 5/4), in the
     * framebuffer's column-major addressing. */
    for (unsigned x = 0; x < width; ++x) {
        unsigned sx = x * 4 / 5;
        for (unsigned y = 0; y < stride; ++y) {
            fb[x * stride + stride - 1 - y] = s_canvas[(y * 4 / 5) * CANVAS_W + sx];
        }
    }
    draw_labels(fb, stride, width, 0);
#else
    printf("\x1b[1;0HSETTINGS");
    printf("\x1b[3;0HDisplay settings in linked builds.");
    printf("\x1b[5;0HB closes.");
#endif
}
