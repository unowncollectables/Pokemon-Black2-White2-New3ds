/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Use the production allocator with fake NDSP voice handles. */
#include "../nitro/seq_player.c"

#include <stdio.h>

struct NNSSndWaveOut {
    bool allocated;
    bool playing;
    int pan, speed, volume;
};
static struct NNSSndWaveOut s_dspVoices[SEQ_VOICE_SLOTS];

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
    if (seq_final_volume(slot, track, 127) != 127 || (seq_final_volume(slot, track, 0) & 127))
        return "full and silent mix levels";
    track->volume = 32;
    /* The driver sums decibel-square attenuations and clamps at -72.3 dB
     * (SND_CalcChannelVolume), like Nitro: velocity 2 (-72.1 dB) under a
     * track volume of 32 is silence on the DS too, while velocity 64
     * (-11.9 dB) + 32 (-23.9 dB) is an audible, shifted level. */
    if (seq_final_volume(slot, track, 2) != SND_CalcChannelVolume(-723)) return "sub-floor mix is DS silence";
    int quiet = seq_final_volume(slot, track, 64);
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
    if (!track->tie || s_dspVoices[0].allocated) return "tie command releases existing notes";

    NNSSndWaveOutHandle wave = note_on(0, 20);
    if (!wave) return "start held sample";
    SeqNote *note = &track->notes[0];
    note->key = 60;
    note->held = note->sampled = true;
    note->endTick = 1;
    slot->tick = 50;
    u64 allocations = s_channelOrder;
    if (!seq_continue_tied_note(slot, 0, 72, 96, 0) || note->wave != wave || s_channelOrder != allocations ||
        note->velocity != 96 || wave->speed != 65536 || wave->volume != seq_final_volume(slot, track, 96))
        return "tied note changes pitch and velocity without restarting";

    seq_set_tie(slot, 0, false);
    if (note->active || wave->allocated || track->tie) return "turning tie off releases the held sample";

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
        /* PCM fills the remaining named channels: 1..7, 9..13. */
        for (int i = 3; i < 15 && !failure; ++i)
            if (!note_on(i, 50)) failure = "PCM fills the named DS channels";
    }
    if (!failure) {
        for (int ch = SEQ_DS_CHANNELS; ch < SEQ_VOICE_SLOTS; ++ch)
            if (s_dspVoices[ch].allocated) failure = "no overflow voice";
        if (s_dspVoices[0].allocated || s_dspVoices[14].allocated) failure = "no channel outside the mask";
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
    FILE *out = fopen("sdmc:/seq-voices-test.txt", "w");
    if (out) {
        fprintf(out, "%s\n", failure ? failure : "PASS");
        fclose(out);
    }
    for (;;) svcSleepThread(1000000000ll);
}
