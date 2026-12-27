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

#include "hunt_record.h"
#include <unistd.h>

static LightLock s_lock;

void PbW2_HuntInit(void) {
    LightLock_Init(&s_lock);
}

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
    return PbW2_ConfigGetBool("hunt_counter", true) ? 1 : 0;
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
    if (!f && errno == ENOENT) {
        char backup[264];
        snprintf(backup, sizeof backup, "%s.prev", path);
        f = fopen(backup, "r");
    }
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        int t = 0;
        if (sscanf(line, "target=%d", &t) == 1) {
            if (t > 0 && t < HUNT_SPECIES) s_target = t;
            continue;
        }
        /* skip header / names */
        if (line[0] < '0' || line[0] > '9') continue;
        HuntRec parsed;
        int id = hunt_parse(line, &parsed);
        if (id) s_rec[id] = parsed;
    }
    fclose(f);
}

/* Some SD filesystems refuse rename over an existing file. Keep
 * the previous complete sidecar available until the new one lands. */
static int replace_hunt(const char *tmp, const char *path) {
    if (rename(tmp, path) == 0) return 1;
    if (errno != EEXIST && errno != EACCES) return 0;
    char backup[264];
    snprintf(backup, sizeof backup, "%s.prev", path);
    if (access(path, F_OK) || (remove(backup) && errno != ENOENT)) return 0;
    if (rename(path, backup)) return 0;
    if (rename(tmp, path)) {
        rename(backup, path);
        return 0;
    }
    remove(backup);
    return 1;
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
    int failed = ferror(f);
    if (fclose(f) || failed || !replace_hunt(tmp, path)) {
        Log_Line("HUNT", "hunt.txt write failed, retaining pending counts");
        return;
    }
    s_dirty = 0;
}

static HuntRec *rec(int sp) {
    load();
    if (sp <= 0 || sp >= HUNT_SPECIES) return NULL;
    return &s_rec[sp];
}

static int elapsed(int secs, time_t now) {
    if (!s_activeSince || now <= s_activeSince) return secs;
    if (now - s_activeSince >= INT_MAX - secs) return INT_MAX;
    return secs + (int)(now - s_activeSince);
}

static void flush_locked(void) {
    if (!s_loaded) return;
    if (s_target && s_activeSince) {
        time_t now = time(NULL);
        s_rec[s_target].secs = elapsed(s_rec[s_target].secs, now);
        s_activeSince = now;
        s_dirty = 1;
    }
    save();
}

static int last_locked(u16 *species, int *shiny, u8 *level) {
    if (!s_inWild) return 0;
    if (species) *species = s_lastSp;
    if (shiny) *shiny = s_lastShiny;
    if (level) *level = s_lastLv;
    return 1;
}

static void start_locked(u16 species, int shiny, u8 level) {
    s_inWild = 1;
    s_lastSp = species;
    s_lastLv = level;
    s_lastShiny = shiny ? 1 : 0;
    if (!counting()) return;
    HuntRec *r = rec((int)species);
    if (!r) return;
    if (s_target && s_activeSince) {
        time_t now = time(NULL);
        s_rec[s_target].secs = elapsed(s_rec[s_target].secs, now);
    }
    s_target = (int)species;
    s_activeSince = time(NULL);
    if (r->enc < INT_MAX) r->enc++;
    if (r->streak < INT_MAX) r->streak++;
    if (!r->start) r->start = (int)s_activeSince;
    if (shiny) {
        if (r->shinies < INT_MAX) r->shinies++;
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

static void end_locked(int captured) {
    if (!s_inWild) return;
    if (counting()) {
        if (captured && s_target)
            Log_Line("HUNT", "caught species %d", s_target);
        flush_locked();
    }
    s_inWild = 0;
}

static void reset_locked(void) {
    if (!counting()) return;
    load();
    if (!s_target) return;
    if (s_rec[s_target].resets < INT_MAX) s_rec[s_target].resets++;
    s_dirty = 1;
    Log_Line("HUNT", "soft reset %d for species %d", s_rec[s_target].resets, s_target);
    flush_locked();
}

/* Game thread updates and LCD reads share the sidecar. Never hold
 * this lock across the draw itself or a game-thread rendezvous. */
void PbW2_HuntFlush(void) {
    LightLock_Lock(&s_lock);
    flush_locked();
    LightLock_Unlock(&s_lock);
}

void PbW2_HuntNoteWildStart(u16 species, int shiny, u8 level) {
    LightLock_Lock(&s_lock);
    start_locked(species, shiny, level);
    LightLock_Unlock(&s_lock);
}

void PbW2_HuntNoteWildEnd(int captured) {
    LightLock_Lock(&s_lock);
    end_locked(captured);
    LightLock_Unlock(&s_lock);
}

void PbW2_HuntSoftReset(void) {
    LightLock_Lock(&s_lock);
    reset_locked();
    LightLock_Unlock(&s_lock);
}

int PbW2_HuntLastWild(u16 *species, int *shiny, u8 *level) {
    LightLock_Lock(&s_lock);
    int found = last_locked(species, shiny, level);
    LightLock_Unlock(&s_lock);
    return found;
}

int PbW2_HuntTarget(void) {
    LightLock_Lock(&s_lock);
    load();
    int target = s_target;
    LightLock_Unlock(&s_lock);
    return target;
}

int PbW2_HuntStep(int species, int direction) {
    LightLock_Lock(&s_lock);
    load();
    int found = hunt_step(s_rec, species, direction);
    LightLock_Unlock(&s_lock);
    return found;
}

int PbW2_HuntGet(int sp, int *enc, int *streak, int *resets, int *shinies, int *mins) {
    LightLock_Lock(&s_lock);
    HuntRec *record = rec(sp);
    HuntRec snapshot = record ? *record : (HuntRec){0};
    if (record && sp == s_target && s_activeSince) snapshot.secs = elapsed(snapshot.secs, time(NULL));
    LightLock_Unlock(&s_lock);
    HuntRec *r = &snapshot;
    if (enc) *enc = r->enc;
    if (streak) *streak = r->streak;
    if (resets) *resets = r->resets;
    if (shinies) *shinies = r->shinies;
    if (mins) *mins = r->secs / 60;
    return r->enc || r->resets || r->shinies;
}
