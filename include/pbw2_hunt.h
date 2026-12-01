/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PBW2_HUNT_H
#define PBW2_HUNT_H

#include "types.h"

#ifdef PBW2_N3DS
void PbW2_HuntNoteWildStart(u16 species, int shiny, u8 level);
void PbW2_HuntNoteWildEnd(int captured);
void PbW2_HuntSoftReset(void);
void PbW2_HuntFlush(void);
#else
static inline void PbW2_HuntNoteWildStart(u16 species, int shiny, u8 level) {
    (void)species;
    (void)shiny;
    (void)level;
}
static inline void PbW2_HuntNoteWildEnd(int captured) {
    (void)captured;
}
static inline void PbW2_HuntSoftReset(void) {}
static inline void PbW2_HuntFlush(void) {}
#endif

#endif
