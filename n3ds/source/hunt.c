/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Hunt counters. Adapted from the SoulSilver New 3DS port
 * (soulsilver3ds/platform/hunt.c, GPL-3.0-or-later). Numbers live in
 * hunt.txt in the game SD directory, never in the .sav. Off does not
 * create or write the file. Odds are displayed only; they are never
 * changed (still the game's 1/8192, charm included or not).
 */
#include "hunt.h"

#include "config.h"
#include "log.h"
#include "pbw2_port.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

enum { HUNT_SPECIES = 650 };

typedef struct {
    int enc, streak, resets, shinies, secs, start, lastShinyAt;
} HuntRec;

static HuntRec s_rec[HUNT_SPECIES];
static int s_target;
static int s_loaded;
static int s_dirty;
static time_t s_activeSince;
static int s_inWild;
static u16 s_lastSp;
static u8 s_lastLv;
static int s_lastShiny;

static int counting(void) {
    return PbW2_ConfigGetBool("hunt_counter", false) ? 1 : 0;
}

static void path_of(char *out, int n) {
    snprintf(out, (size_t)n, "%s/hunt.txt", PBW2_SD_DIR);
}

static void load(void) {
    if (s_loaded) return;
    s_loaded = 1;
    memset(s_rec, 0, sizeof s_rec);
    s_target = 0;
    char path[256], line[192];
    path_of(path, sizeof path);
    FILE *f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        int t = 0, id = 0, enc = 0, streak = 0, resets = 0, shinies = 0, mins = 0, start = 0, last = 0;
        if (sscanf(line, "target=%d", &t) == 1) {
            if (t > 0 && t < HUNT_SPECIES) s_target = t;
            continue;
        }
        /* skip header / names */
        if (line[0] < '0' || line[0] > '9') continue;
        if (sscanf(line, "%d,%*[^,],%d,%d,%d,%d,%d,%d,%d", &id, &enc, &streak, &resets, &shinies, &mins, &start,
                   &last) >= 5 ||
            sscanf(line, "%d,%d,%d,%d,%d,%d,%d,%d", &id, &enc, &streak, &resets, &shinies, &mins, &start, &last) >= 5) {
            if (id > 0 && id < HUNT_SPECIES) {
                s_rec[id].enc = enc;
                s_rec[id].streak = streak;
                s_rec[id].resets = resets;
                s_rec[id].shinies = shinies;
                s_rec[id].secs = mins * 60;
                s_rec[id].start = start;
                s_rec[id].lastShinyAt = last;
            }
        }
    }
    fclose(f);
}

static void save(void) {
    if (!s_dirty) return;
    char path[256], tmp[260];
    path_of(path, sizeof path);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) {
        Log_Line("HUNT", "could not write hunt.txt");
        return;
    }
    fprintf(f, "# hunt counters — sidecar only, never the save\n");
    if (s_target) fprintf(f, "target=%d\n", s_target);
    fprintf(f, "species_id,encounters,since_last_shiny,soft_resets,shinies,minutes,started,last_shiny_after\n");
    for (int i = 1; i < HUNT_SPECIES; i++) {
        HuntRec *r = &s_rec[i];
        if (!r->enc && !r->resets && !r->shinies) continue;
        fprintf(f, "%d,%d,%d,%d,%d,%d,%d,%d\n", i, r->enc, r->streak, r->resets, r->shinies, r->secs / 60, r->start,
                r->lastShinyAt);
    }
    fclose(f);
    rename(tmp, path);
    s_dirty = 0;
}

static HuntRec *rec(int sp) {
    load();
    if (sp <= 0 || sp >= HUNT_SPECIES) return NULL;
    return &s_rec[sp];
}

void PbW2_HuntFlush(void) {
    if (!s_loaded) return;
    if (s_target && s_activeSince) {
        time_t now = time(NULL);
        if (now > s_activeSince) s_rec[s_target].secs += (int)(now - s_activeSince);
        s_activeSince = now;
        s_dirty = 1;
    }
    save();
}

int PbW2_HuntLastWild(u16 *species, int *shiny, u8 *level) {
    if (!s_inWild) return 0;
    if (species) *species = s_lastSp;
    if (shiny) *shiny = s_lastShiny;
    if (level) *level = s_lastLv;
    return 1;
}

void PbW2_HuntNoteWildStart(u16 species, int shiny, u8 level) {
    s_inWild = 1;
    s_lastSp = species;
    s_lastLv = level;
    s_lastShiny = shiny ? 1 : 0;
    if (!counting()) return;
    HuntRec *r = rec((int)species);
    if (!r) return;
    if (s_target && s_target != (int)species && s_activeSince) {
        time_t now = time(NULL);
        if (now > s_activeSince) s_rec[s_target].secs += (int)(now - s_activeSince);
    }
    s_target = (int)species;
    s_activeSince = time(NULL);
    r->enc++;
    r->streak++;
    if (!r->start) r->start = (int)s_activeSince;
    if (shiny) {
        r->shinies++;
        r->lastShinyAt = r->streak;
        r->streak = 0;
        Log_Line("HUNT", "SHINY species %d after %d encounters (%d soft resets, total met %d)", (int)species,
                 r->lastShinyAt, r->resets, r->enc);
    } else {
        Log_Line("HUNT", "species %d encounters %d (resets %d)", (int)species, r->enc, r->resets);
    }
    s_dirty = 1;
    save();
}

void PbW2_HuntNoteWildEnd(int captured) {
    if (counting()) {
        if (captured && s_target)
            Log_Line("HUNT", "caught species %d", s_target);
        PbW2_HuntFlush();
    }
    s_inWild = 0;
}

void PbW2_HuntSoftReset(void) {
    if (!counting()) return;
    load();
    if (!s_target) return;
    s_rec[s_target].resets++;
    s_dirty = 1;
    Log_Line("HUNT", "soft reset %d for species %d", s_rec[s_target].resets, s_target);
    PbW2_HuntFlush();
}

int PbW2_HuntTarget(void) {
    load();
    return s_target;
}

int PbW2_HuntGet(int sp, int *enc, int *streak, int *resets, int *shinies, int *mins) {
    HuntRec *r = rec(sp);
    if (!r) return 0;
    if (enc) *enc = r->enc;
    if (streak) *streak = r->streak;
    if (resets) *resets = r->resets;
    if (shinies) *shinies = r->shinies;
    if (mins) *mins = r->secs / 60;
    return r->enc || r->resets || r->shinies;
}
