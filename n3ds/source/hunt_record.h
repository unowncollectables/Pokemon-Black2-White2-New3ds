/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

enum { HUNT_SPECIES = 650 };

typedef struct {
    int enc, streak, resets, shinies, secs, start, lastShinyAt;
} HuntRec;

/* Current files contain eight integers. Older exports inserted the species
 * name after the ID. A scanf skip would also consume a numeric count. */
static inline int hunt_parse(const char *line, HuntRec *rec) {
    int values[8] = {0};
    const char *p = line;
    unsigned n = 0;
    while (n < 8) {
        if (*p < '0' || *p > '9') return 0;
        char *end;
        errno = 0;
        long v = strtol(p, &end, 10);
        if (errno == ERANGE || v < 0 || v > INT_MAX) return 0;
        values[n++] = (int)v;
        if (*end != ',') {
            if (end[strspn(end, "\r\n")]) return 0;
            break;
        }
        if (n == 8) return 0;
        p = end + 1;
        if (n == 1 && (*p < '0' || *p > '9')) {
            const char *comma = strchr(p, ',');
            if (!comma || comma == p || *p == '-' || *p == '+') return 0;
            p = comma + 1;
        }
    }
    if (n < 5 || values[0] < 1 || values[0] >= HUNT_SPECIES || values[5] > INT_MAX / 60) return 0;
    *rec = (HuntRec){values[1], values[2], values[3], values[4], values[5] * 60, values[6], values[7]};
    return values[0];
}

static inline int hunt_step(const HuntRec *records, int species, int direction) {
    if (species < 1 || species >= HUNT_SPECIES) species = 0;
    for (unsigned i = 1; i < HUNT_SPECIES; ++i) {
        species += direction < 0 ? -1 : 1;
        if (species < 1) species = HUNT_SPECIES - 1;
        if (species >= HUNT_SPECIES) species = 1;
        const HuntRec *r = &records[species];
        if (r->enc || r->resets || r->shinies) return species;
    }
    return 0;
}
