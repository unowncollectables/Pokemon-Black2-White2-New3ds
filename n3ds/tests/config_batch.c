/* SPDX-License-Identifier: GPL-3.0-or-later */
/* cc -O2 n3ds/tests/config_batch.c -o config_batch */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdarg.h>

/* Simulate FAT's refusal to rename over a file and two SD failures.
 * No paths are opened on the machine running the test. */
typedef struct {
    int present;
    unsigned offset;
    char data[1024];
} File;
static File live, prev, next, legacy;
static int writes, errors, failRename, failWrite;

static File *file_for(const char *name) {
    if (!strcmp(name, "settings")) return &live;
    if (!strcmp(name, "settings.prev")) return &prev;
    if (!strcmp(name, "settings.next")) return &next;
    assert(!strcmp(name, "settings.tmp"));
    return &legacy;
}
static FILE *test_open(const char *name, const char *mode) {
    File *f = file_for(name);
    if (mode[0] == 'w') {
        ++writes;
        f->present = 1;
        f->data[0] = 0;
    }
    f->offset = 0;
    return f->present ? (FILE *)f : NULL;
}
static int test_close(FILE *f) { (void)f; return 0; }
static int test_remove(const char *name) { file_for(name)->present = 0; return 0; }
static int test_rename(const char *src, const char *dst) {
    File *a = file_for(src), *b = file_for(dst);
    if ((a == &next && failRename) || b->present || !a->present) return -1;
    *b = *a;
    a->present = 0;
    return 0;
}
static char *test_read(char *out, int n, FILE *stream) {
    File *f = (File *)stream;
    unsigned i = 0;
    while (f->data[f->offset] && i + 1 < (unsigned)n) {
        out[i++] = f->data[f->offset++];
        if (out[i - 1] == '\n') break;
    }
    out[i] = 0;
    return i ? out : NULL;
}
static int test_write(FILE *stream, const char *fmt, const char *line) {
    File *f = (File *)stream;
    if (failWrite && f->offset) return -1;
    int n = snprintf(f->data + f->offset, sizeof f->data - f->offset, fmt, line);
    assert(n > 0 && n + f->offset < sizeof f->data);
    f->offset += n;
    return n;
}
#define fopen test_open
#define fclose test_close
#define remove test_remove
#define rename test_rename
#define fgets test_read
#define fprintf test_write
#include "../source/config.c"

void Log_Line(const char *tag, const char *fmt, ...) { (void)tag; (void)fmt; }
void Log_Error(const char *tag, const char *fmt, ...) { (void)tag; (void)fmt; ++errors; }

int main(void) {
    prev.present = next.present = 1;
    strcpy(prev.data, "# keep\nhunt_stats=1\nwild_vis=2\nother=hello\n");
    strcpy(next.data, "hunt_stats=0\n");
    PbW2_ConfigInit("settings");
    assert(live.present && !prev.present && !writes);
    assert(PbW2_ConfigGetInt("missing", 5) == 5 && PbW2_ConfigGetInt("missing", 9) == 9);
    assert(PbW2_ConfigGetInt("other", 8) == 8 && PbW2_ConfigGetInt("other", 3) == 3);
    for (unsigned i = 0; i < sizeof kCfgDefaults / sizeof kCfgDefaults[0]; ++i) {
        const char *key = kCfgDefaults[i].key;
        assert(lookup(key)->key && !strcmp(lookup(key)->key, key));
    }
    PbW2_ConfigBegin();
    PbW2_ConfigSetInt("hunt_stats", 0);
    PbW2_ConfigSetInt("wild_vis", 1);
    PbW2_ConfigSetInt("damage_notes", 1);
    PbW2_ConfigSetInt("wild_vis", 0);
    assert(PbW2_ConfigGetInt("hunt_stats", 0) == 1 && !PbW2_ConfigHas("damage_notes"));
    assert(PbW2_ConfigCommit() && writes == 1);
    assert(!strcmp(live.data, "# keep\nhunt_stats=0\nwild_vis=0\nother=hello\ndamage_notes=1\n"));
    for (unsigned i = 0; i < 10000; ++i) {
        assert(PbW2_ConfigGetInt("hunt_stats", 1) == 0);
        assert(PbW2_ConfigGetInt("wild_vis", 2) == 0);
    }
    assert(PbW2_ConfigFileReads() == 1);
    PbW2_ConfigSetBool("damage_notes", true);
    assert(writes == 1);
    failWrite = 1;
    PbW2_ConfigSetInt("wild_vis", 1);
    assert(errors == 1 && PbW2_ConfigGetInt("wild_vis", 2) == 0 && live.present);
    failWrite = 0;
    failRename = 1;
    PbW2_ConfigBegin();
    PbW2_ConfigSetInt("hunt_stats", 1);
    PbW2_ConfigSetInt("wild_vis", 2);
    assert(!PbW2_ConfigCommit() && errors == 2 && live.present);
    assert(PbW2_ConfigGetInt("hunt_stats", 1) == 0);
    failRename = 0;
    PbW2_ConfigInit("settings");
    assert(PbW2_ConfigGetInt("wild_vis", 2) == 0 && PbW2_ConfigGetInt("hunt_stats", 1) == 0);
    PbW2_ConfigSetInt("wild_vis", 2);
    assert(PbW2_ConfigGetInt("wild_vis", 0) == 2 && writes == 4);
    live.present = prev.present = 0;
    PbW2_ConfigInit("settings");
    assert(!PbW2_ConfigHas("damage_notes"));
    PbW2_ConfigBegin();
    assert(PbW2_ConfigCommit() && writes == 4);
    PbW2_ConfigSetInt("unknown", 7);
    assert(writes == 5 && !strcmp(live.data, "unknown=7\n"));
    assert(PbW2_ConfigGetInt("unknown", 8) == 7);
    return 0;
}
