/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

/* Followers Stage 1: port-layer render-only follower
 * (followers-design.md SS6.1). The draw entry point is declared in
 * include/pbw2_follower_feed.h, beside the feed it consumes. */

#include "pbw2_follower_feed.h"

/* Config `follower_slot`: 0 = published lead (unchanged), 1-6 = that
 * party slot. Empty, egg, or fainted slots fall back to the lead.
 * Never writes the feed or the save. */
unsigned PbW2_FollowerEffectiveSlot(const PbW2FollowerFeed *feed);

/* Game thread only. The temporary walking choice leaves party order alone. */
void PbW2_FollowerCheckSlot(unsigned slot, unsigned pid, int eligible);
unsigned PbW2_FollowerPinned(void);
void PbW2_FollowerChoose(unsigned slot, unsigned pid);
int PbW2_FollowerCall(Field *field, unsigned slot);

unsigned PbW2_LoadFieldSprite(unsigned slot, u16 species, u8 form, u8 sex, BOOL shiny);
void PbW2_DrawFieldSprite(unsigned slot, unsigned side, int frame, VecFx32 centre, fx32 half, fx32 yOffset);

/* Extras for visible wild Pokémon (field_wild.c). */
enum {
    PBW2_FSPR_SHADOW = 1,  /* soft ground shadow (land, not in tall grass) */
    PBW2_FSPR_BANG = 2,    /* "!" over its head: it noticed the player */
    PBW2_FSPR_ZZ = 4,      /* napping */
    PBW2_FSPR_SPARKLE = 8, /* shiny twinkle */
    PBW2_FSPR_GRASS = 16,  /* standing in tall grass: lower part hidden */
};
void PbW2_DrawFieldSpriteFx(unsigned slot, unsigned side, int frame, VecFx32 centre, fx32 half, fx32 yOffset,
                            unsigned flags, unsigned anim);

/* A visible wild Pokémon of the follower's own species came over, or a
 * shiny appeared: the follower hops with joy. Port RAM only. */
void PbW2_FollowerCheer(void);
