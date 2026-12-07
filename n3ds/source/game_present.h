/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

void pbw2_game_system_init_done(void);
void pbw2_game_notify_present(void);
#if defined(PBW2_LINK_GAME)
int PbW2_GameHasPresented(void);
/* Frame pacing (setting frame_pacing): see game_present.c. */
void Pbw2_FramePaceInit(void);
_Bool Pbw2_FramePaceShouldPresent(_Bool enabled, unsigned long long vblankTick);
#endif
/* Finished game frames so far (hang watchdog heartbeat). */
unsigned Pbw2_FramePaceDoneCount(void);
