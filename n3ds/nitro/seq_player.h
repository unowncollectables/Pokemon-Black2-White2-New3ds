/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PBW2_SEQ_PLAYER_H
#define PBW2_SEQ_PLAYER_H

#include <stdbool.h>
#include <stdint.h>

struct NNSSndHandle;
struct SNDTrackInfo;
uint16_t SeqPlayer_ReadTracks(struct NNSSndHandle *handle, struct SNDTrackInfo *tracks, unsigned count);

/* Host NNS sequence player (see seq_player.c). NNS_SndMain drives it
 * from the game thread; when the audio thread owns the tick (see
 * SeqPlayer_SetAudioThreadTick), NNS_SndMain is a no-op and the audio
 * thread calls SeqPlayer_Tick when it services buffers, so a game-thread
 * stall cannot starve the music. */
void SeqPlayer_Init(void);
/* Preserve active sequences when the game reclaims an archive file. */
void SeqPlayer_ReleaseArchiveFile(uint32_t fileId, const void *mem, uint32_t size);
void SeqPlayer_Tick(void);
/* One driver tick (~5.21 ms) regardless of wall time: the CPU mixer's
 * clock (audio.c), so the sequence moves with the mixed output. */
void SeqPlayer_TickDriver(void);
/* True once the core-2 audio thread has started: the game-thread
 * NNS_SndMain stops ticking and the audio thread owns SeqPlayer_Tick.
 * False (the default) keeps the game-thread tick, so sequences still
 * advance when NDSP / the audio worker never came up. */
void SeqPlayer_SetAudioThreadTick(bool on);
/* Setting audio_ds_voices: the DS's 16-channel voice rules instead of
 * the polyphony lift (see seq_player.c). Blocked effects can borrow
 * an idle channel or replace a compatible release tail. */
void SeqPlayer_SetDsVoices(bool on);

#endif
