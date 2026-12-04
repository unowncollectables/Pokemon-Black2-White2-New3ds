/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Use the production allocator with fake NDSP voice handles. */
#include "../nitro/seq_player.c"

#include <stdio.h>

struct NNSSndWaveOut {
    bool allocated;
    bool playing;
    int pan, speed, volume, startVolume;
};
static struct NNSSndWaveOut s_dspVoices[SEQ_VOICE_SLOTS];

bool PbW2_ConfigGetBool(const char *key, bool fallback) {
    (void)key;
    return fallback;
}

void Log_Line(const char *tag, const char *fmt, ...) {
    (void)tag;
    (void)fmt;
}

NNSSndWaveOutHandle WaveOut_AllocSequenceChannel(int channel) {
    struct NNSSndWaveOut *voice = &s_dspVoices[channel];
    if (voice->allocated) return NULL;
    voice->allocated = voice->playing = true;
    return voice;
}

NNSSndWaveOutHandle WaveOut_AllocSequenceOverflowChannel(int overflow) {
    if (overflow < 0 || overflow >= SEQ_OVERFLOW_CHANNELS) return NULL;
    struct NNSSndWaveOut *voice = &s_dspVoices[SEQ_DS_CHANNELS + overflow];
    if (voice->allocated) return NULL;
    voice->allocated = voice->playing = true;
    return voice;
}

bool Audio_IsNdspReady(void) {
    return true;
}

BOOL NNS_SndWaveOutStart(NNSSndWaveOutHandle voice, NNSSndWaveFormat format, const void *data,
                         BOOL loop, int loopStart, int samples, int rate, int volume, int speed, int pan) {
    (void)format;
    (void)loop;
    (void)loopStart;
    if (!data || samples <= 0 || rate <= 0) return FALSE;
    voice->playing = true;
    voice->startVolume = voice->volume = volume;
    voice->speed = speed;
    voice->pan = pan;
    return TRUE;
}

BOOL NNS_SndWaveOutIsPlaying(NNSSndWaveOutHandle voice) {
    return voice && voice->playing;
}

void NNS_SndWaveOutFreeChannel(NNSSndWaveOutHandle voice) {
    if (voice) voice->allocated = voice->playing = false;
}

void WaveOut_SetPan(NNSSndWaveOutHandle voice, int pan) {
    voice->pan = pan;
}

void NNS_SndWaveOutSetSpeed(NNSSndWaveOutHandle voice, int speed) {
    voice->speed = speed;
}

void NNS_SndWaveOutSetVolume(NNSSndWaveOutHandle voice, int volume) {
    voice->volume = volume;
}

static NNSSndWaveOutHandle note_on_kind(unsigned slot, int priority, int kind) {
    SeqNote *note = &s_slots[slot].tracks[0].notes[0];
    note->wave = seq_alloc_channel(&s_slots[slot], 0, 0, priority, kind);
    note->active = note->wave != NULL;
    return note->wave;
}

static NNSSndWaveOutHandle note_on(unsigned slot, int priority) {
    SeqNote *note = &s_slots[slot].tracks[0].notes[0];
    note->wave = seq_alloc_channel(&s_slots[slot], 0, 0, priority, 0);
    note->active = note->wave != NULL;
    return note->wave;
}

static const char *check_voices(void) {
    s_allocChBitFlag[0] = (1u << 0) | (1u << 1) | (1u << SEQ_CRY_CHANNEL);
    s_dspVoices[0].allocated = true; /* Direct wave outside the sequencer. */
    s_slots[0].tick = 900;
    s_slots[1].tick = 3;
    if (note_on(0, 90) != &s_dspVoices[1]) return "skip a direct wave allocation";
    /* With the DS voices busy, a lower-priority note no longer
     * drops or steals: it sounds on the first overflow voice, the
     * high-priority note keeps its DS voice, and the cry channel
     * stays reserved. */
    if (note_on(1, 20) != &s_dspVoices[SEQ_DS_CHANNELS] ||
        !s_slots[0].tracks[0].notes[0].active || s_dspVoices[SEQ_CRY_CHANNEL].allocated)
        return "overflow voice instead of a drop, cry channel protected";
    seq_note_off(&s_slots[1], 0, 0);
    if (s_dspVoices[SEQ_DS_CHANNELS].allocated) return "overflow voice frees";

    s_dspVoices[1].playing = false;
    if (note_on(1, 20) != &s_dspVoices[1] || s_slots[0].tracks[0].notes[0].active)
        return "reuse a completed sample before its note deadline";
    s_dspVoices[0].allocated = false;
    if (note_on(0, 20) != &s_dspVoices[0]) return "claim the released direct channel";

    /* Force the steal case after the allocator's free-voice passes. */
    for (int ch = 2; ch < SEQ_VOICE_SLOTS; ++ch) {
        if (ch != SEQ_CRY_CHANNEL) s_dspVoices[ch].allocated = true;
    }
    if (note_on(2, 20) != &s_dspVoices[1] || s_slots[1].tracks[0].notes[0].active ||
        !s_slots[0].tracks[0].notes[0].active)
        return "steal the oldest equal-priority note across sequences";
    for (int ch = 2; ch < SEQ_VOICE_SLOTS; ++ch) s_dspVoices[ch].allocated = false;

    s_slots[3].playerNo = 1;
    s_allocChBitFlag[1] = 0;
    if (note_on(3, 20) != &s_dspVoices[2]) return "zero archive mask keeps default channel access";
    seq_note_off(&s_slots[3], 0, 0);
    return NULL;
}

static const char *check_mix(void) {
    SeqSlot *slot = &s_slots[0];
    SeqTrack *track = &slot->tracks[0];
    slot->volume = slot->fadeVol = s_playerVolume[0] = 127;
    track->volume = track->expression = 127;
    SeqNote full = {.velocity = 127};
    SeqNote silent = {.velocity = 0};
    if (seq_note_volume(slot, track, &full) != 127 || (seq_note_volume(slot, track, &silent) & 127))
        return "full and silent mix levels";
    track->volume = 32;
    /* The driver sums decibel-square attenuations and clamps at -72.3 dB
     * (SND_CalcChannelVolume), like Nitro: velocity 2 (-72.1 dB) under a
     * track volume of 32 is silence on the DS too, while velocity 64
     * (-11.9 dB) + 32 (-23.9 dB) is an audible, shifted level. */
    SeqNote belowFloor = {.velocity = 2};
    SeqNote quietNote = {.velocity = 64};
    if (seq_note_volume(slot, track, &belowFloor) != SND_CalcChannelVolume(-723)) return "sub-floor mix is DS silence";
    int quiet = seq_note_volume(slot, track, &quietNote);
    if (quiet != SND_CalcChannelVolume(-119 - 239) || !(quiet >> 8) || !(quiet & 127))
        return "quiet mix keeps its level and shift";

    track->pan = 44;
    track->panOffset = 12;
    track->notes[0].instrumentPan = 80;
    seq_update_track_pan(track);
    if (s_dspVoices[0].pan != 72) return "live pan combines sequence, instrument and game adjustment";
    return NULL;
}

static const char *check_tied_sample(void) {
    SeqSlot *slot = &s_slots[0];
    SeqTrack *track = &slot->tracks[0];
    seq_set_tie(slot, 0, true);
    if (!track->tie || !track->notes[0].detached || !s_dspVoices[0].playing)
        return "tie command detaches existing notes without cutting their release";
    seq_note_off(slot, 0, 0);

    NNSSndWaveOutHandle wave = note_on(0, 20);
    if (!wave) return "start held sample";
    SeqNote *note = &track->notes[0];
    note->key = 60;
    note->held = true;
    note->endTick = 1;
    slot->tick = 50;
    u64 allocations = s_channelOrder;
    if (!seq_continue_tied_note(slot, 0, 72, 96, 0) || note->wave != wave || s_channelOrder != allocations ||
        note->velocity != 96 || wave->speed != 65536 || wave->volume != seq_note_volume(slot, track, note))
        return "tied note changes pitch and velocity without restarting";

    seq_set_tie(slot, 0, false);
    if (!note->releasing || !note->detached || !wave->playing || track->tie)
        return "turning tie off starts the held sample's release";
    seq_note_off(slot, 0, 0);

    wave = note_on(0, 20);
    if (!wave) return "start a one-shot sample";
    note->held = true;
    wave->playing = false;
    if (seq_continue_tied_note(slot, 0, 72, 96, 0) || wave->allocated)
        return "ended one-shot sample allows the next note to start again";
    return NULL;
}

/* The old envelope helpers (seq_note_envelope / seq_synth_envelope) are
 * gone with the baked-synth rework; only the ADSR override rule is still
 * a pure function to check here. */
static const char *check_synth_release(void) {
    SeqWave wave = {.attack = 32, .decay = 48, .sustain = 64, .release = 80};
    SeqTrack track = {.attack = 0xff, .decay = 0, .sustain = 0xff, .release = 24};
    seq_synth_apply_overrides(&wave, &track);
    if (wave.attack != 32 || wave.sustain != 64 || wave.decay || wave.release != 24)
        return "synth ADSR overrides preserve unspecified instrument fields";
    return NULL;
}

static const char *check_overflow_pool(void) {
    /* Fresh allocator state; the default (zero) archive mask gives
     * every DS channel except the cry reserve. */
    memset(s_slots, 0, sizeof s_slots);
    memset(s_channels, 0, sizeof s_channels);
    memset(s_dspVoices, 0, sizeof s_dspVoices);
    s_channelOrder = 0;
    s_allocChBitFlag[0] = 0;

    /* 22 usable voices: 15 DS-mapped + 7 overflow. */
    for (int i = 0; i < SEQ_VOICE_SLOTS - 1; ++i) {
        if (!note_on(i, 50)) return "pool fills to 22 usable voices";
    }
    if (s_dspVoices[SEQ_CRY_CHANNEL].allocated) return "cry channel stays reserved at full pool";
    for (int i = SEQ_DS_CHANNELS; i < SEQ_VOICE_SLOTS; ++i) {
        if (!s_dspVoices[i].allocated) return "every overflow voice is used before stealing";
    }
    /* Above the cap, stealing is the only valve — and it still
     * respects priority: a quieter note cannot take a voice. */
    if (note_on(SEQ_VOICE_SLOTS - 1, 10)) return "low priority note cannot steal above the cap";
    if (note_on(SEQ_VOICE_SLOTS - 1, 90) != &s_dspVoices[0] ||
        s_slots[0].tracks[0].notes[0].active || s_dspVoices[SEQ_CRY_CHANNEL].allocated)
        return "high priority note steals the oldest voice above the cap";
    return NULL;
}

static const char *check_residual_pool(void) {
    /* REQ-21 residual: player 0's real SDAT mask is 0xbffe — DS
     * channels 1..13 plus the cry reserve. The lift's first count
     * assumed all 15 non-cry DS voices, so seq 1104 actually got
     * 13 + 7 overflow = 20 voices and kept ~6 channel-drops/pass.
     * The mask-excluded DS voices (0 and 14) are spare: physically
     * idle NDSP channels the host pool may claim free/finished. */
    memset(s_slots, 0, sizeof s_slots);
    memset(s_channels, 0, sizeof s_channels);
    memset(s_dspVoices, 0, sizeof s_dspVoices);
    s_channelOrder = 0;
    s_allocChBitFlag[0] = 0xbffe;

    /* 13 mask-named DS voices first (slots 1..13), cry untouched. */
    for (int i = 0; i < 13; ++i) {
        if (note_on(i, 50) != &s_dspVoices[1 + i]) return "mask-named DS voices fill first";
    }
    /* Then the 7 overflow voices. */
    for (int i = 0; i < SEQ_OVERFLOW_CHANNELS; ++i) {
        if (note_on(13 + i, 50) != &s_dspVoices[SEQ_DS_CHANNELS + i]) return "overflow voices fill second";
    }
    /* Then the 2 spare DS voices, in channel order: 0, then 14. */
    if (note_on(20, 50) != &s_dspVoices[0]) return "spare DS voice 0 claimed";
    if (note_on(21, 50) != &s_dspVoices[14]) return "spare DS voice 14 claimed";
    if (s_dspVoices[SEQ_CRY_CHANNEL].allocated) return "cry channel stays reserved at full pool";
    /* Pool is now genuinely full at 22: a quiet note can neither
     * steal (all voices outrank it) nor find a releasing tail. */
    if (note_on(22, 10)) return "low priority note cannot steal above the real cap";
    /* Release valve: with two tails releasing, the quiet note takes
     * the FAINTEST tail's voice instead of dropping, and the louder
     * tail keeps sounding. */
    s_slots[0].tracks[0].notes[0].releasing = true;
    s_slots[0].tracks[0].notes[0].envLevel = 0.05f;
    s_slots[1].tracks[0].notes[0].releasing = true;
    s_slots[1].tracks[0].notes[0].envLevel = 0.5f;
    if (note_on(23, 10) != &s_dspVoices[1] || s_slots[0].tracks[0].notes[0].active ||
        !s_slots[1].tracks[0].notes[0].active)
        return "release valve truncates the faintest tail instead of dropping";
    return NULL;
}

static const char *check_ds_voices(void) {
    /* audio_ds_voices: the DS's 16 channels and its rules. Player 0's
     * real mask 0xbffe names DS 1..13 and 15. */
    memset(s_slots, 0, sizeof s_slots);
    memset(s_channels, 0, sizeof s_channels);
    memset(s_dspVoices, 0, sizeof s_dspVoices);
    s_channelOrder = 0;
    s_allocChBitFlag[0] = 0xbffe;
    SeqPlayer_SetDsVoices(true);
    const char *failure = NULL;
    /* PSG takes 8..13 only, noise 14..15 within the mask (15 here). */
    if (note_on_kind(0, 50, 1) != &s_dspVoices[8]) failure = "PSG note on channel 8";
    else if (note_on_kind(1, 50, 2) != &s_dspVoices[15]) failure = "noise note on channel 15";
    else if (note_on_kind(2, 40, 2)) failure = "a lower priority second noise note has no DS channel";
    if (!failure) {
        static const int expected[] = {4, 5, 6, 7, 2, 3, 1, 9, 10, 11, 12, 13};
        for (unsigned i = 0; i < sizeof expected / sizeof expected[0] && !failure; ++i)
            if (note_on(3 + i, 50) != &s_dspVoices[expected[i]])
                failure = "PCM fills channels in Nitro allocation order";
    }
    if (!failure) {
        for (int ch = SEQ_DS_CHANNELS; ch < SEQ_VOICE_SLOTS; ++ch)
            if (s_dspVoices[ch].allocated) failure = "no overflow voice";
        if (s_dspVoices[0].allocated || s_dspVoices[14].allocated) failure = "no channel outside the mask";
    }
    if (!failure) {
        for (int i = 0; i < 15; ++i) s_slots[i].tracks[0].notes[0].channelVolume = 96;
        s_slots[7].tracks[0].notes[0].channelVolume = 127 | (3 << 8);
        if (note_on(17, 50) != &s_dspVoices[2] || s_slots[7].tracks[0].notes[0].active)
            failure = "equal-priority note steals the quietest shifted channel";
    }
    /* Full: a lower priority note drops; a released tail (priority 1)
     * is the first victim for an equal-priority note. */
    if (!failure && note_on(15, 40)) failure = "lower priority note drops when all 14 sound";
    if (!failure) {
        s_channels[5].priority = 1;
        if (note_on(16, 50) != &s_dspVoices[5]) failure = "released tail is stolen first";
    }
    SeqPlayer_SetDsVoices(false);
    return failure;
}

static const char *check_track_snapshot(void) {
    SNDTrackInfo tracks[16];
    NNSSndHandle handle = {.player = (struct NNSSndSeqPlayer *)&s_slots[0]};
    memset(&s_slots[0], 0, sizeof s_slots[0]);
    memset(tracks, 0x55, sizeof tracks);
    s_slots[0].inUse = TRUE;
    s_slots[0].tracks[15].active = TRUE;
    s_slots[0].tracks[15].volume = 99;
    if (SeqPlayer_ReadTracks(&handle, tracks, 15) != 0 ||
        SeqPlayer_ReadTracks(&handle, tracks, 16) != 0x8000 ||
        tracks[15].volume != 99 || tracks[0].volume != 0x55)
        return "batched track status respects active mask and array length";
    return NULL;
}

static const char *check_envelope_db(void) {
    SeqSlot *slot = &s_slots[0];
    SeqTrack *track = &slot->tracks[0];
    SeqNote *note = &track->notes[0];
    struct NNSSndWaveOut voice = {0};
    /* Borrow note 0 and hand it back: later checks still own its voice. */
    NNSSndWaveOutHandle savedWave = note->wave;
    bool savedEnveloped = note->enveloped;
    slot->volume = slot->fadeVol = s_playerVolume[0] = 127;
    track->volume = track->expression = 127;
    note->wave = &voice;
    note->velocity = 127;
    note->enveloped = true;
    note->modVolDb = 0;
    /* The driver adds the envelope (1/1280 dB >> 7) to the decibel sum
     * before the volume conversion, so a -40 dB release keeps a data
     * shift and a fine 7-bit volume instead of rounding to 1 step. */
    note->env.amp = -400.0f * 128.0f;
    seq_apply_note_volume(slot, track, note);
    if (voice.volume != SND_CalcChannelVolume(-400) || !(voice.volume >> 8) || (voice.volume & 127) < 16)
        return "envelope level joins the decibel sum";
    note->modVolDb = -60;
    seq_apply_note_volume(slot, track, note);
    if (voice.volume != SND_CalcChannelVolume(-460)) return "volume LFO joins the decibel sum";
    note->modVolDb = 0;
    note->env.amp = -SEQ_ENV_AMP_RANGE;
    seq_apply_note_volume(slot, track, note);
    if (voice.volume & 127) return "envelope floor is silence";
    note->env.amp = 0.0f;
    seq_apply_note_volume(slot, track, note);
    if (voice.volume != 127) return "full envelope is full volume";
    note->wave = savedWave;
    note->enveloped = savedEnveloped;
    return NULL;
}

static const char *check_synth_tail_and_modulation(void) {
    memset(s_channels, 0, sizeof s_channels);
    memset(s_dspVoices, 0, sizeof s_dspVoices);
    SeqSlot *slot = &s_slots[0];
    memset(slot, 0, sizeof *slot);
    SeqTrack *track = &slot->tracks[0];
    SeqNote *note = &track->notes[0];
    SeqPlayer_SetDsVoices(true);
    s_allocChBitFlag[0] = 1u << 8;
    NNSSndWaveOutHandle wave = note_on_kind(0, 90, 1);
    if (!wave) return "start a PSG voice on its masked channel";
    if (!seq_track_has_playing_notes(track)) return "track waits while its sample is playing";
    note->releaseSeconds = 0.1f;
    note->releaseEndTick = 14;
    seq_finish_note_gate(slot, 0, 0);
    if (!note->releasing || note->endTick != 14 || !wave->playing || s_channels[8].priority != 1)
        return "PSG gate lowers priority and keeps the release tail";

    slot->volume = slot->fadeVol = s_playerVolume[0] = 127;
    track->volume = track->expression = 127;
    track->pan = note->instrumentPan = 64;
    note->velocity = 127;
    note->modType = 2;
    note->modDepth = 64;
    note->modRange = 1;
    note->modCounter = 32 << 8;
    seq_envelope_step(slot, SEQ_ENV_TICK_SECONDS);
    if (wave->pan <= 64) return "PSG pan modulation reaches the playing voice";
    note->modType = 1;
    note->modCounter = 96 << 8;
    seq_envelope_step(slot, SEQ_ENV_TICK_SECONDS);
    if (wave->pan != 64 || wave->volume != SND_CalcChannelVolume(note->modVolDb) || note->modVolDb >= 0)
        return "PSG volume modulation applies and former pan modulation clears";
    wave->playing = false;
    if (seq_track_has_playing_notes(track)) return "finished samples unblock note waits";
    seq_note_off(slot, 0, 0);

    track->transpose = 12;
    if (seq_note_key(track, 36) != 48 || seq_note_key(track, 120) != 127)
        return "instrument lookup uses the transposed and clamped note key";
    return NULL;
}

static const char *check_long_synth_waveforms(void) {
    SeqWave wave = {.kind = 1, .duty = 3, .attack = 127, .sustain = 127, .release = 127};
    int rate, start;
    float release;
    if (seq_synth_note(&wave, 69, 0, 10.0f, 0, 0, FALSE, 0.0f, &release) != 0)
        return "a long synth note uses a loop instead of truncating its buffer";
    int samples = seq_synth_loop(&wave, 69, &rate, &start);
    if (samples != 64 || start != 0 || rate < 28000 || rate > 28200 ||
        s_synthBuf[31] != -32767 || s_synthBuf[32] != 32767)
        return "PSG loop contains a complete 50 percent duty cycle at the note rate";

    wave.kind = 2;
    samples = seq_synth_loop(&wave, 69, &rate, &start);
    if (samples != 32768 || start != 1 || s_synthBuf[0] != 0 || s_synthBuf[1] != -32767)
        return "noise loop contains the full generator period after the initial sample";
    return NULL;
}

static const char *check_archive_retirement(void) {
    SeqSlot *first = &s_slots[0];
    SeqSlot *second = &s_slots[1];
    memset(first, 0, sizeof *first);
    memset(second, 0, sizeof *second);
    u8 original[] = {0x17, 0xff, 0x86};
    first->inUse = second->inUse = TRUE;
    first->assets[1].data = original;
    second->assets[2].data = original;

    seq_preserve_archive_file(original, sizeof original);
    if (first->assets[1].data == original || !first->assets[1].data ||
        first->assets[1].data != second->assets[2].data)
        return "active sequences share a single retained archive";
    memset(original, 0, sizeof original);
    seq_release_assets(first);
    if (second->assets[2].data[0] != 0x17 || second->assets[2].retired->refs != 1)
        return "remaining sequence plays from the archive after heap reuse";
    seq_release_assets(second);
    first->inUse = second->inUse = FALSE;
    return NULL;
}

static const char *check_pause_and_track_mute(void) {
    SeqSlot *slot = &s_slots[0];
    memset(slot, 0, sizeof *slot);
    memset(s_channels, 0, sizeof s_channels);
    memset(s_dspVoices, 0, sizeof s_dspVoices);
    slot->inUse = TRUE;
    NNSSndHandle handle = {.player = (struct NNSSndSeqPlayer *)slot};
    SeqTrack *track = &slot->tracks[0];
    SeqNote *note = &track->notes[0];
    NNSSndWaveOutHandle wave = note_on_kind(0, 80, 1);
    if (!wave) return "allocate a PSG voice before changing track state";

    NNS_SndPlayerSetTrackMuteEx(&handle, 1, NNS_SND_SEQ_MUTE_NO_STOP);
    if (!track->muted || !wave->playing || note->releasing)
        return "mute without stopping lets a sounding note continue";
    NNS_SndPlayerSetTrackMuteEx(&handle, 1, NNS_SND_SEQ_MUTE_OFF);
    if (track->muted) return "muted track can be unmuted";

    slot->tick = 55;
    track->wait = 8;
    note->held = true;
    NNS_SndPlayerPause(&handle, TRUE);
    if (!slot->paused || !note->releasing || !note->detached || note->held ||
        s_channels[note->dsCh].priority != 1 || seq_track_has_playing_notes(track))
        return "pause releases its voices and removes them from the track's waits";
    seq_envelope_step(slot, 3 * SEQ_ENV_TICK_SECONDS);
    if (wave->playing || note->active || slot->tick != 55 || track->wait != 8)
        return "pause release finishes while sequence time stays frozen";

    NNS_SndPlayerPause(&handle, FALSE);
    if (slot->paused || slot->tick != 55 || track->wait != 8)
        return "resume continues at the same sequence position";
    return NULL;
}

static const char *check_fixed_point_envelope(void) {
    SeqEnv env;
    seq_env_init(&env, 126, 50, 64, 127);
    seq_env_step(&env);
    if (env.amp != -361 || env.phase != SEQ_ENV_ATTACK)
        return "attack truncates each fixed-point multiplication";
    seq_env_step(&env);
    if (env.amp != -1 || env.phase != SEQ_ENV_ATTACK)
        return "attack keeps running below one decibel unit";
    seq_env_step(&env);
    if (env.amp != 0 || env.phase != SEQ_ENV_DECAY)
        return "attack completes at the first zero";
    seq_env_step(&env);
    if (env.amp != -101 || env.phase != SEQ_ENV_DECAY)
        return "decay uses the driver's integer step rate";

    env.amp = 0;
    env.phase = SEQ_ENV_RELEASE;
    seq_env_step(&env);
    if (env.amp != -65535) return "fastest release is partly audible after one tick";
    seq_env_step(&env);
    if (env.amp != -SEQ_ENV_AMP_RANGE) return "fastest release reaches silence on the second tick";
    return NULL;
}

static const char *check_ds_effect_spare(void) {
    memset(s_slots, 0, sizeof s_slots);
    memset(s_channels, 0, sizeof s_channels);
    memset(s_dspVoices, 0, sizeof s_dspVoices);
    SeqPlayer_SetDsVoices(true);
    s_allocChBitFlag[0] = 0x3f00;
    s_allocChBitFlag[4] = 0x0800;
    for (int i = 0; i < 6; ++i) {
        if (!note_on_kind(i, 90, 1)) return "occupy all six square-wave channels";
    }
    SeqSlot *slot = &s_slots[6];
    slot->playerNo = 4;
    for (int i = 7; i < 17; ++i) {
        s_allocChBitFlag[0] = 0xc0ff;
        if (!note_on_kind(i, 90, 0)) return "occupy the remaining DS channels";
    }
    if (note_on_kind(6, 75, 1)) return "an effect does not steal an active note outside its mask";
    SeqNote *tail = seq_channel_note(&s_channels[9]);
    tail->releasing = true;
    s_channels[9].priority = 1;
    if (note_on_kind(6, 75, 1) != &s_dspVoices[9] || tail->active)
        return "a blocked effect can use a compatible release tail";

    seq_free_channel(4);
    s_slots[17].playerNo = 4;
    s_allocChBitFlag[4] = 0xc000;
    if (note_on_kind(17, 75, 2) != &s_dspVoices[4] || !s_dspVoices[14].playing || !s_dspVoices[15].playing)
        return "a noise effect can use an idle PCM lane while both noise lanes are busy";
    return NULL;
}

static const char *check_unmapped_instrument(void) {
    u8 bank[0x40] = {0};
    bank[0x38] = 1;
    SeqSlot *slot = &s_slots[0];
    memset(slot, 0, sizeof *slot);
    slot->assets[0].data = bank;
    SeqWave wave;
    const char *reason;
    if (seq_resolve_wave(slot, 81, 60, &wave, &reason) || reason)
        return "a program absent from the source bank is an unmapped note";
    slot->assets[0].data = NULL;
    if (seq_resolve_wave(slot, 81, 60, &wave, &reason) || !reason)
        return "an unavailable bank is a missing wave";
    return NULL;
}

static const char *check_sample_start_volume(void) {
    u8 bank[0x4a] = {
        [0x38] = 1, [0x3c] = 1, [0x3d] = 0x40,
        [0x44] = 60, [0x45] = 100, [0x46] = 127,
        [0x47] = 127, [0x48] = 100, [0x49] = 64,
    };
    static const u8 samples[0x50] = {
        [0x38] = 1, [0x3c] = 0x40,
        [0x42] = 0x80, [0x43] = 0x3e, [0x48] = 1,
        [0x4c] = 32, [0x4d] = 64, [0x4e] = 64, [0x4f] = 32,
    };
    memset(s_slots, 0, sizeof s_slots);
    memset(s_channels, 0, sizeof s_channels);
    memset(s_dspVoices, 0, sizeof s_dspVoices);
    s_allocChBitFlag[0] = 0;
    s_playerVolume[0] = 127;
    SeqSlot *slot = &s_slots[0];
    SeqTrack *track = &slot->tracks[0];
    slot->volume = slot->fadeVol = 127;
    slot->assets[0].data = bank;
    slot->assets[1].data = samples;
    track->volume = track->expression = 127;
    track->pan = 64;
    track->attack = track->decay = track->sustain = track->release = 0xff;
    seq_note_on(slot, 0, 60, 127, 24);
    SeqNote *note = &track->notes[0];
    int firstAmp = -((SEQ_ENV_AMP_RANGE * (255 - 100)) >> 8);
    int firstVolume = SND_CalcChannelVolume(firstAmp >> 7);
    if (!note->wave || note->wave->startVolume != firstVolume || note->wave->volume != firstVolume)
        return "sample starts at the first attack level";
    seq_envelope_step(slot, SEQ_ENV_TICK_SECONDS);
    int secondAmp = -((-firstAmp * (255 - 100)) >> 8);
    if (!note->wave || note->wave->volume != SND_CalcChannelVolume(secondAmp >> 7))
        return "sample advances to the second attack level on the next tick";
    seq_note_off(slot, 0, 0);

    bank[0x45] = 127;
    seq_note_on(slot, 0, 60, 127, 24);
    if (!note->wave || note->wave->startVolume != 127 || note->wave->volume != 127)
        return "instant attack starts at full level";
    seq_note_off(slot, 0, 0);
    return NULL;
}

static const char *check_sample_pitch_range(void) {
    /* The opening movie samples its high notes from a C5 instrument. */
    int cs8 = seq_sample_speed(37 * 64);
    int ds8 = seq_sample_speed(39 * 64);
    int fs8 = seq_sample_speed(42 * 64);
    int gs8 = seq_sample_speed(44 * 64);
    if (!(cs8 > 262144 && cs8 < ds8 && ds8 < fs8 && fs8 < gs8))
        return "high sampled notes retain their different pitches";
    if (seq_sample_speed(-48 * 64) != 2048)
        return "low sampled notes retain their pitch before timer limits";
    if (seq_sample_speed(-200 * 64) != 1 || seq_sample_speed(200 * 64) != INT32_MAX)
        return "extreme pitches stay in the positive speed range";

    const SeqNote note = {.sampleTimer = 512};
    const struct {
        int semitones;
        int period;
    } tuning[] = {{32, 80}, {37, 60}, {39, 53}, {42, 45}, {44, 40}};
    for (unsigned i = 0; i < sizeof(tuning) / sizeof(tuning[0]); ++i) {
        int speed = seq_note_speed(&note, tuning[i].semitones * 64);
        /* Reconstruct the integer period as the CPU mixer does. */
        int period = ((note.sampleTimer << 15) + speed / 2) / speed;
        if (period != tuning[i].period)
            return "sample tuning truncates the DS timer before playback";
    }
    return NULL;
}

static const char *check_sweep_independent_of_portamento(void) {
    static u8 events[] = {
        0xe3, 0x00, 0x00, 0x80, 1,
        0xe3, 0x80, 0x00, 0x80, 1,
        0xc9, 60, 0xe3, 0x00, 0x00, 0x80, 1,
    };
    SeqSlot *slot = &s_slots[0];
    memset(slot, 0, sizeof *slot);
    slot->seqData = events;
    slot->seqLen = sizeof events;
    SeqTrack *track = &slot->tracks[0];
    track->pos = events;
    track->active = TRUE;
    track->portaKey = 60;
    SeqNote voice = {.key = 62};

    seq_process_events(slot, 0);
    seq_note_start_mod(track, &voice, 71);
    if (track->portamento || voice.sweepOffset != 0 || voice.sweepLen != 0)
        return "zero sweep preserves a new note's pitch";

    seq_process_events(slot, 0);
    seq_note_start_mod(track, &voice, 71);
    if (track->portamento || voice.sweepOffset != 128 || voice.sweepLen != 71 || !voice.manualSweep)
        return "an explicit sweep plays with portamento disabled";

    seq_process_events(slot, 0);
    seq_note_start_mod(track, &voice, 71);
    if (!track->portamento || voice.sweepOffset != -128 || voice.sweepLen != 71)
        return "portamento still glides from the previous key";
    return NULL;
}

int main(void) {
    archiveMountSdmc();
    const char *failure = check_voices();
    if (!failure) failure = check_mix();
    if (!failure) failure = check_envelope_db();
    if (!failure) failure = check_tied_sample();
    if (!failure) failure = check_synth_release();
    if (!failure) failure = check_overflow_pool();
    if (!failure) failure = check_residual_pool();
    if (!failure) failure = check_ds_voices();
    if (!failure) failure = check_track_snapshot();
    if (!failure) failure = check_synth_tail_and_modulation();
    if (!failure) failure = check_long_synth_waveforms();
    if (!failure) failure = check_archive_retirement();
    if (!failure) failure = check_pause_and_track_mute();
    if (!failure) failure = check_fixed_point_envelope();
    if (!failure) failure = check_ds_effect_spare();
    if (!failure) failure = check_unmapped_instrument();
    if (!failure) failure = check_sample_start_volume();
    if (!failure) failure = check_sweep_independent_of_portamento();
    if (!failure) failure = check_sample_pitch_range();
    FILE *out = fopen("sdmc:/seq-voices-test.txt", "w");
    if (out) {
        fprintf(out, "%s\n", failure ? failure : "PASS");
        fclose(out);
    }
    for (;;) svcSleepThread(1000000000ll);
}
