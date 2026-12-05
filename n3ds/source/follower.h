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

unsigned PbW2_LoadFieldSprite(unsigned slot, u16 species, u8 form, u8 sex, BOOL shiny);
void PbW2_DrawFieldSprite(unsigned slot, unsigned side, int frame, VecFx32 centre, fx32 half, fx32 yOffset);
