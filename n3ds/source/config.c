/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "config.h"

#include "log.h"

#ifdef __3DS__
#include <3ds.h>
static LightLock s_linesLock;
#define LOCK_LINES() LightLock_Lock(&s_linesLock)
#define UNLOCK_LINES() LightLock_Unlock(&s_linesLock)
#else
#define LOCK_LINES() ((void)0)
#define UNLOCK_LINES() ((void)0)
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Built-in defaults for known keys. A key absent from the file and
 * from this table resolves to the caller's fallback. GPU geometry,
 * widescreen 3D and sharp game text default on: they are the owner's
 * everyday hardware setup (Run 38), as SoulSilver ships its proven
 * display path on. The DS pitch clock and low notes in tune default
 * on too: the owner runs both on hardware (build 47 logs). So do the
 * GPU compositor on DRAW with windows, the split readback and async
 * readback: the owner's build-47 config.txt, played on hardware every
 * day since. Since 2026-12-09 the table also ships the rest of the
 * owner's everyday config.txt, for the public release: fit to the
 * LCD with sharp scaling, stereo parallax, the GPU compositor's 3D
 * and effects paths, the 3D worker thread, 60 fps field, the CPU
 * mixer with the original sound driver, following and overworld
 * Pokemon, the hunt counter, zone and boot prefetch, and the online
 * check. 60 fps battles stay off. A key already in config.txt keeps
 * its value; a key never written takes the new default. */
static const struct {
    const char *key;
    int value;
} kCfgDefaults[] = {
    { "lcd_fit", 1 },      { "top_fit", 0 },   { "sharp_pixels", 1 },
    { "gpu_geometry", 1 }, { "gpu_no_edges", 1 }, { "wide_field", 1 },
    { "native_wide", 0 }, { "wide_menu_edges", 0 }, { "audio_adaptive", 0 },
    { "gpu_async", 1 },
    { "sharp_text", 1 },
    { "present_tiled", 1 },
    { "gpu_present", 0 },
    { "gpu_compose", 2 },
    { "gpu_compose_windows", 1 },
    { "gpu_compose_bottom", 1 },
    { "gpu_b_alpha", 0 },
    { "gpu_compose_stereo", 1 },
    { "gpu_compose_stereo_blend", 1 },
    { "gpu_compose_bright", 1 },
    { "bottom_fill", 1 },
    { "frame_pacing", 1 },
    { "audio_low_notes", 1 },
    { "audio_ds_clock", 1 },
    { "audio_dsp_limiter", 0 },
    { "audio_mixer", 1 },
    { "audio_driver", 1 },
    { "audio_loudness", 1 },
    { "audio_ds_voices", 1 },
    { "readback_split", 1 },
    { "upload_split", 1 },
    { "tex_cache_plus", 0 },
    { "compose_split", 1 },
    { "text_reuse", 0 },
    { "gpu_fog", 1 },
    { "gpu_walk_fast", 0 },
    { "fps60", 1 },
    { "fps60_gpu", 0 },
    { "battle60", 0 },
    { "battery_warn", 1 },
    { "gx_fast", 1 },
    { "g3_queue_fast", 0 },
    { "g3_thread", 2 },
    { "g3_vram_skip", 0 },
    { "g3_handoff", 0 },
    { "stereo_fast", 0 },
    { "stereo_one_pass", 0 },
    { "zlzr_mode", 0 },
    { "cstick_mode", 1 },
    { "stereo_strength", 0 },
    { "stereo_look", 0 },
    { "sharp_menu_text", 1 },
    { "follower_slot", 0 },
    { "celebrations", 0 },
    { "soft_reset", 1 },
    { "fast_text", 0 },
    { "text_hold_b", 0 },
    { "text_auto", 0 },
    { "auto_run", 0 },
    { "hunt_counter", 1 },
    { "hunt_stats", 1 },
    { "hunt_history", 0 },
    { "catch_overlay", 1 },
    { "field_notes", 0 },
    { "mobile_pc", 0 },
    { "tap_fly", 0 },
    { "battle_notes", 0 },
    { "damage_notes", 0 },
    { "net_check", 1 },
    { "wfc_socket_test", 0 },
    { "cgear_radio", 1 },
    { "stereo_parallax", 1 },
    { "stereo_2d", 2 },
    { "follower", 1 },
    { "wild_vis", 2 },
    { "zone_prefetch", 1 },
    { "boot_prefetch", 1 },
    { "core_layout", 0 },
    { "fps_counter", 0 },
    { "wild_vis_count", 0 },
};

enum { MAX_LINES = 1024, CACHE_ENTRIES = 256 };

static char *s_lines[MAX_LINES];
static unsigned s_lineCount;
static char s_path[256];
static char s_tempPath[264], s_prevPath[264];
/* Only the settings thread writes. It owns the staged pointer array
 * until commit. Readers keep using the previous values during SD I/O. */
static char *s_pending[MAX_LINES];
static unsigned s_pendingCount;
static bool s_batch, s_failed, s_dirty;
static unsigned s_fileReads;
static bool s_ready, s_onDisk;

struct CacheEntry {
    const char *key;
    int value;
};
static struct CacheEntry s_cache[CACHE_ENTRIES];

static unsigned hash_key(const char *key) {
    /* FNV-1a */
    unsigned hash = 2166136261u;
    while (*key) hash = (hash ^ (unsigned char)*key++) * 16777619u;
    return hash;
}

/* Built before the worker threads start. Keys and locations never
 * change after init. Readers never install or evict another key. */
_Static_assert(sizeof kCfgDefaults / sizeof kCfgDefaults[0] < CACHE_ENTRIES, "config index full");
static struct CacheEntry *lookup(const char *key) {
    unsigned i = hash_key(key) % CACHE_ENTRIES;
    while (s_cache[i].key && strcmp(s_cache[i].key, key) != 0)
        i = (i + 1) % CACHE_ENTRIES;
    return &s_cache[i];
}

/* Find "key=" at the start of a line; returns the value text or NULL. */
static const char *line_value(const char *line, const char *key) {
    size_t length = strlen(key);
    if (strncmp(line, key, length) != 0 || line[length] != '=') return NULL;
    return line + length + 1;
}

static const char *find_value(const char *key) {
    for (unsigned i = 0; i < s_lineCount; ++i) {
        const char *value = line_value(s_lines[i], key);
        if (value) return value;
    }
    return NULL;
}

static int parse_int(const char *text, int fallback) {
    char *end;
    long value = strtol(text, &end, 10);
    return end == text ? fallback : (int)value;
}

static int default_for(const char *key, int fallback) {
    for (unsigned i = 0; i < sizeof kCfgDefaults / sizeof kCfgDefaults[0]; ++i)
        if (strcmp(kCfgDefaults[i].key, key) == 0) return kCfgDefaults[i].value;
    return fallback;
}

static void load_file(void) {
    FILE *file = fopen(s_path, "rb");
    if (!file) return; /* Missing file is a normal first boot. */
    s_onDisk = true;
    ++s_fileReads;
    char buffer[512];
    while (fgets(buffer, sizeof buffer, file)) {
        if (s_lineCount >= MAX_LINES) {
            Log_Line("CFG", "config.txt exceeds %d lines; tail ignored", MAX_LINES);
            break;
        }
        buffer[strcspn(buffer, "\r\n")] = '\0';
        s_lines[s_lineCount] = strdup(buffer);
        if (s_lines[s_lineCount]) ++s_lineCount;
    }
    fclose(file);
}

static bool save_file(void) {
    FILE *file = fopen(s_tempPath, "wb");
    if (!file) return false;
    bool ok = true;
    for (unsigned i = 0; i < s_pendingCount; ++i) {
        if (fprintf(file, "%s\n", s_pending[i]) < 0) {
            ok = false;
            break;
        }
    }
    if (fclose(file) != 0) ok = false;
    if (!ok) {
        remove(s_tempPath);
        return false;
    }
    /* FAT may refuse to rename over an existing file. Keep the last
     * complete copy until promotion succeeds, even across power loss. */
    bool hadFile = s_onDisk;
    if (hadFile) {
        remove(s_prevPath);
        if (rename(s_path, s_prevPath) != 0) return false;
    }
    if (rename(s_tempPath, s_path) != 0) {
        if (hadFile) rename(s_prevPath, s_path);
        return false;
    }
    if (hadFile) remove(s_prevPath);
    s_onDisk = true;
    return true;
}

void PbW2_ConfigInit(const char *path) {
    snprintf(s_path, sizeof s_path, "%s", path);
    snprintf(s_tempPath, sizeof s_tempPath, "%s.next", path);
    snprintf(s_prevPath, sizeof s_prevPath, "%s.prev", path);
#ifdef __3DS__
    LightLock_Init(&s_linesLock);
#endif
    s_onDisk = s_ready = s_batch = false;
    /* A re-init (tests; a future reload) must not leak the old lines. */
    for (unsigned i = 0; i < s_lineCount; ++i) free(s_lines[i]);
    s_lineCount = 0;
    memset(s_cache, 0, sizeof s_cache);
    /* An uncommitted .next may be partial. Prefer the last complete
     * file. Recover the older writer's .tmp only if no copy remains. */
    FILE *current = fopen(s_path, "rb");
    if (current) fclose(current);
    else if (rename(s_prevPath, s_path) != 0) {
        char legacy[264];
        snprintf(legacy, sizeof legacy, "%s.tmp", path);
        rename(legacy, s_path);
    }
    load_file();
    for (unsigned i = 0; i < sizeof kCfgDefaults / sizeof kCfgDefaults[0]; ++i) {
        const char *key = kCfgDefaults[i].key;
        const char *text = find_value(key);
        struct CacheEntry *entry = lookup(key);
        entry->key = key;
        entry->value = text ? parse_int(text, kCfgDefaults[i].value) : kCfgDefaults[i].value;
    }
    s_ready = true;
    for (unsigned i = 0; i < sizeof kCfgDefaults / sizeof kCfgDefaults[0]; ++i) {
        const char *key = kCfgDefaults[i].key;
        Log_Line("CFG", "%s = %d", key, PbW2_ConfigGetInt(key, kCfgDefaults[i].value));
    }
    Log_Line("CFG", "config store ready: %u lines, %u file reads", s_lineCount, s_fileReads);
}

int PbW2_ConfigGetInt(const char *key, int fallback) {
    if (!s_ready) return default_for(key, fallback);
    struct CacheEntry *entry = lookup(key);
    if (entry->key) return __atomic_load_n(&entry->value, __ATOMIC_RELAXED);
    /* Unknown keys must respect each caller's fallback. */
    LOCK_LINES();
    const char *text = find_value(key);
    int value = text ? parse_int(text, fallback) : fallback;
    UNLOCK_LINES();
    return value;
}

bool PbW2_ConfigGetBool(const char *key, bool fallback) {
    return PbW2_ConfigGetInt(key, fallback ? 1 : 0) != 0;
}

bool PbW2_ConfigHas(const char *key) {
    if (!s_ready) return false;
    LOCK_LINES();
    bool found = find_value(key) != NULL;
    UNLOCK_LINES();
    return found;
}

void PbW2_ConfigBegin(void) {
    if (!s_ready || s_batch) return;
    s_pendingCount = s_lineCount;
    memcpy(s_pending, s_lines, s_lineCount * sizeof *s_lines);
    s_dirty = s_failed = false;
    s_batch = true;
}

static void stage_int(const char *key, int value) {
    unsigned i = 0;
    for (; i < s_pendingCount; ++i) {
        const char *old = line_value(s_pending[i], key);
        if (!old) continue;
        if (parse_int(old, ~value) == value) return;
        break;
    }
    char line[96];
    int n = snprintf(line, sizeof line, "%s=%d", key, value);
    if (i >= MAX_LINES || n < 0 || (size_t)n >= sizeof line) {
        s_failed = true;
        return;
    }
    char *copy = strdup(line);
    if (!copy) {
        s_failed = true;
        return;
    }
    if (i == s_pendingCount) ++s_pendingCount;
    else if (i >= s_lineCount || s_pending[i] != s_lines[i]) free(s_pending[i]);
    s_pending[i] = copy;
    s_dirty = true;
}

bool PbW2_ConfigCommit(void) {
    if (!s_batch) return false;
    s_batch = false;
    if (!s_failed && !s_dirty) return true;
    if (s_failed || !save_file()) {
        for (unsigned i = 0; i < s_pendingCount; ++i)
            if (i >= s_lineCount || s_pending[i] != s_lines[i]) free(s_pending[i]);
        Log_Error("CFG", "config update failed, retaining previous settings");
        return false;
    }
    LOCK_LINES();
    for (unsigned i = 0; i < s_pendingCount; ++i) {
        if (i < s_lineCount && s_pending[i] == s_lines[i]) continue;
        if (i < s_lineCount) free(s_lines[i]);
        s_lines[i] = s_pending[i];
        char *eq = strchr(s_lines[i], '=');
        if (eq) {
            *eq = 0;
            struct CacheEntry *entry = lookup(s_lines[i]);
            *eq = '=';
            if (entry->key) __atomic_store_n(&entry->value, parse_int(eq + 1, 0), __ATOMIC_RELAXED);
        }
    }
    s_lineCount = s_pendingCount;
    UNLOCK_LINES();
    return true;
}

void PbW2_ConfigSetInt(const char *key, int value) {
    if (!s_ready) return;
    bool single = !s_batch;
    if (single) PbW2_ConfigBegin();
    stage_int(key, value);
    if (single) PbW2_ConfigCommit();
}

void PbW2_ConfigSetBool(const char *key, bool value) {
    PbW2_ConfigSetInt(key, value ? 1 : 0);
}

unsigned PbW2_ConfigFileReads(void) {
    return s_fileReads;
}

bool PbW2_ConfigGetStr(const char *key, char *out, int outN) {
    if (outN > 0) out[0] = 0;
    if (!s_ready) return false;
    LOCK_LINES();
    const char *text = find_value(key);
    bool found = text != NULL;
    if (found && outN > 0) snprintf(out, (size_t)outN, "%s", text);
    UNLOCK_LINES();
    return found;
}
