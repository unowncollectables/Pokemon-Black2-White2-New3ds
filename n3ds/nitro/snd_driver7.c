/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Setting audio_driver: PORT (default) or ORIGINAL.
 *
 * PORT is the port's own sequence player (seq_player.c), unchanged: every
 * function below hands straight to it (__real_*).
 *
 * ORIGINAL runs the game's sound the way the DS does:
 *   game -> NitroSystem NNS_Snd player (the decomp's own snd_player.c and
 *   snd_arc_player.c, linked as OrigNNS_* copies: see orignns.syms) ->
 *   NitroSDK ARM9 SND commands (the decomp's snd_command.c/snd_interface.c)
 *   -> PXI FIFO -> the NitroSDK ARM7 sound driver (pret/pokediamond's
 *   decompilation, nitro/snd7/, run on the audio worker every 5.21 ms) ->
 *   DS channel registers -> software DS mixer -> NDSP.
 *
 * The game links these NNS entry points through ld --wrap (Makefile,
 * SND_DRIVER_WRAP), so seq_player.c itself is not touched. The setting is
 * read once at audio start (takes effect at next launch). Streams, cries
 * and the mic (NNS_SndWaveOut*, strm_pcm.c) keep the port's own paths in
 * both modes. */
#include "types.h"
#include "nnsys/snd.h"
#include "nitro/snd.h"
#include "snd_arc.h"
#include "snd_driver7.h"
#include "log.h"
#include "snd7/snd7_host.h"

#include <3ds.h>
#include <string.h>

static bool s_original;
static LightLock s_lock;

bool SndDriver_IsOriginal(void) { return s_original; }

/* Called by audio.c before the audio worker and the game thread start. */
void SndDriver_EnableOriginal(void) {
    LightLock_Init(&s_lock);
    SndDriver7_Init();
    s_original = true;
}

void SndDriver_DisableOriginal(void) { s_original = false; }

/* ---- services for snd7_host.c ---- */
void SndDrvHost_Lock(void) { LightLock_Lock(&s_lock); }
void SndDrvHost_Unlock(void) { LightLock_Unlock(&s_lock); }

void PbW2_PxiDeliverFromArm7(int fifoTag, u32 data);
void SndDrvHost_PxiToArm9(uint32_t data) { PbW2_PxiDeliverFromArm7(PXI_FIFO_TAG_SOUND, data); }

/* The ARM7 BIOS volume table is the same table the ARM9 library carries
 * (snd_util.c VolumeTable, 724 entries, read through SND_CalcChannelVolume). */
uint8_t SndDrvHost_VolumeTable(int index) { return (uint8_t)(SND_CalcChannelVolume(index - 723) & 0xFF); }

void SndDrvHost_Note(const char *what) {
    static const char *seen[8];
    for (unsigned i = 0; i < 8; ++i) {
        if (seen[i] == what) return;
        if (!seen[i]) {
            seen[i] = what;
            Log_Line("AUDIO", "original driver: %s", what);
            return;
        }
    }
}

/* ---- the decomp's NNS player, renamed (orignns.syms) ---- */
typedef enum {
    LOAD_OK = 0,
    LOAD_INVALID_SEQ = 2,
    LOAD_INVALID_BANK = 4,
    LOAD_FAILED_SEQ = 6,
    LOAD_FAILED_BANK = 8,
} OrigLoadResult;

void OrigNNSi_SndPlayerInit(void);
void OrigNNSi_SndPlayerMain(void);
BOOL OrigNNS_SndArcPlayerSetup(NNSSndHeapHandle heap);
BOOL OrigNNS_SndArcPlayerStartSeq(NNSSndHandle *handle, int seqNo);
BOOL OrigNNS_SndArcPlayerStartSeqEx(NNSSndHandle *handle, int playerNo, int bankNo, int playerPrio, int seqNo);
void OrigNNS_SndHandleInit(NNSSndHandle *handle);
void OrigNNS_SndHandleReleaseSeq(NNSSndHandle *handle);
int OrigNNS_SndPlayerCountPlayingSeqByPlayerNo(int playerNo);
int OrigNNS_SndPlayerCountPlayingSeqBySeqNo(int seqNo);
u32 OrigNNS_SndPlayerGetTick(NNSSndHandle *handle);
void OrigNNS_SndPlayerMoveVolume(NNSSndHandle *handle, int targetVolume, int frames);
void OrigNNS_SndPlayerPause(NNSSndHandle *handle, BOOL flag);
BOOL OrigNNS_SndPlayerReadDriverTrackInfo(NNSSndHandle *handle, int trackNo, SNDTrackInfo *trackInfo);
void OrigNNS_SndPlayerSetAllocatableChannel(int playerNo, u32 chBitFlag);
void OrigNNS_SndPlayerSetChannelPriority(NNSSndHandle *handle, int prio);
void OrigNNS_SndPlayerSetInitialVolume(NNSSndHandle *handle, int volume);
void OrigNNS_SndPlayerSetPlayableSeqCount(int playerNo, int seqCount);
void OrigNNS_SndPlayerSetPlayerVolume(int playerNo, int volume);
void OrigNNS_SndPlayerSetTempoRatio(NNSSndHandle *handle, int ratio);
void OrigNNS_SndPlayerSetTrackModDepth(NNSSndHandle *handle, u16 trackBitMask, int value);
void OrigNNS_SndPlayerSetTrackModSpeed(NNSSndHandle *handle, u16 trackBitMask, int value);
void OrigNNS_SndPlayerSetTrackMute(NNSSndHandle *handle, u16 trackBitMask, BOOL flag);
void OrigNNS_SndPlayerSetTrackMuteEx(NNSSndHandle *handle, u16 trackBitMask, NNSSndSeqMute muteType);
void OrigNNS_SndPlayerSetTrackPan(NNSSndHandle *handle, u16 trackBitMask, int pan);
void OrigNNS_SndPlayerSetTrackPitch(NNSSndHandle *handle, u16 trackBitMask, int pitch);
void OrigNNS_SndPlayerSetTrackVolume(NNSSndHandle *handle, u16 trackBitMask, int volume);
void OrigNNS_SndPlayerSetVolume(NNSSndHandle *handle, int volume);
void OrigNNS_SndPlayerStopSeq(NNSSndHandle *handle, int fadeFrame);

/* What the decomp's NitroSystem player and loader (snd_arc_loader.c, all
 * renamed OrigNNS_*) need from the archive: the port's own SDAT reader
 * (snd_arc.c) answers, with the records as stored (NULL when missing, the
 * wave-archive flags kept), and quietly (snd_silent.c's versions log every
 * call and clear the flags for the port's cry path). The file address
 * table is the port's (NNS_SndArcGet/SetFileAddress), so both players see
 * the same loaded files; the loader's dispose callbacks clear it. */
static NNSSndArc s_currentArc; /* stands for "the current archive" (never read) */
NNSSndArc *OrigNNS_SndArcGetCurrent(void) { return &s_currentArc; }
NNSSndArc *OrigNNS_SndArcSetCurrent(NNSSndArc *arc) {
    (void)arc;
    return &s_currentArc;
}
const NNSSndArcSeqInfo *OrigNNS_SndArcGetSeqInfo(int seqNo) { return SndArc_GetSeqInfo(seqNo); }
const NNSSndArcPlayerInfo *OrigNNS_SndArcGetPlayerInfo(int playerNo) { return SndArc_GetPlayerInfo(playerNo); }
const NNSSndArcBankInfo *OrigNNS_SndArcGetBankInfo(int bankNo) { return SndArc_GetBankInfo(bankNo); }
const NNSSndArcWaveArcInfo *OrigNNS_SndArcGetWaveArcInfo(int waveArcNo) { return SndArc_GetWaveArcInfo(waveArcNo); }
const NNSSndArcSeqArcInfo *OrigNNS_SndArcGetSeqArcInfo(int seqArcNo) { return SndArc_GetSeqArcInfo(seqArcNo); }
u32 OrigNNS_SndArcGetFileSize(u32 fileId) { return SndArc_GetFileSize(fileId); }
s32 OrigNNS_SndArcReadFile(u32 fileId, void *buffer, s32 size, s32 offset) {
    return SndArc_ReadFile(fileId, buffer, size, offset);
}

BOOL OrigNNS_SndArcLoadGroup(int groupNo, NNSSndHeapHandle heap);
BOOL OrigNNS_SndArcLoadSeq(int seqNo, NNSSndHeapHandle heap);
BOOL OrigNNS_SndArcLoadWaveArc(int waveArcNo, NNSSndHeapHandle heap);
BOOL OrigNNS_SndArcLoadSeqEx(int seqNo, u32 loadFlag, NNSSndHeapHandle heap);
void OrigNNSi_SndInitResourceMgr(void);
NNSSndWaveOutHandle OrigNNS_SndWaveOutAllocChannel(int channel);
void OrigNNS_SndWaveOutFreeChannel(NNSSndWaveOutHandle handle);
BOOL OrigNNS_SndWaveOutStart(NNSSndWaveOutHandle handle, NNSSndWaveFormat format, const void *data, BOOL loop,
                             int loopStartSample, int samples, int sampleRate, int volume, int speed, int pan);
void OrigNNS_SndWaveOutStop(NNSSndWaveOutHandle handle);
BOOL OrigNNS_SndWaveOutIsPlaying(NNSSndWaveOutHandle handle);
void OrigNNS_SndWaveOutSetVolume(NNSSndWaveOutHandle handle, int volume);
void OrigNNS_SndWaveOutSetSpeed(NNSSndWaveOutHandle handle, int speed);
void OrigNNS_SndWaveOutWaitForChannelStop(NNSSndWaveOutHandle handle);

/* After a load with waves: every wave archive the bank names must be
 * linked into it, and every wave its instruments use must resolve (a wave
 * archive loaded wave by wave holds only the waves its banks use). A miss
 * means silent notes, so it is logged (bank and wave archive). */
static void check_bank_waves(int bankNo) {
    const NNSSndArcBankInfo *info = SndArc_GetBankInfo(bankNo);
    if (!info) return;
    const SNDBankData *bank = NNS_SndArcGetFileAddress(info->fileId);
    if (!bank) return;
    for (int i = 0; i < NNS_SND_ARC_BANK_TO_WAVEARC_NUM; ++i) {
        if (info->waveArcNo[i] == NNS_SND_ARC_INVALID_WAVEARC_NO) continue;
        if (!bank->waveArcLink[i].waveArc) {
            static int logged;
            if (logged++ < 16)
                Log_Line("AUDIO", "original driver: bank %d wave archive %u not linked (its notes are silent)", bankNo,
                         (unsigned)info->waveArcNo[i]);
        }
    }
    SNDInstPos pos = SND_GetFirstInstDataPos(bank);
    SNDInstData inst;
    while (SND_GetNextInstData(bank, &inst, &pos)) {
        if (inst.type != SND_INST_PCM) continue;
        int arcIndex = inst.param.wave[1], wave = inst.param.wave[0];
        if (arcIndex >= NNS_SND_ARC_BANK_TO_WAVEARC_NUM) continue;
        const SNDWaveArc *arc = bank->waveArcLink[arcIndex].waveArc;
        if (arc && wave < (int)SND_GetWaveDataCount(arc) && !SND_GetWaveDataAddress(arc, wave)) {
            static int logged;
            if (logged++ < 16)
                Log_Line("AUDIO", "original driver: bank %d wave %d of wave archive %u not loaded (silent instrument)",
                         bankNo, wave, (unsigned)info->waveArcNo[arcIndex]);
        }
    }
}

static void check_seq_waves(int seqNo, u32 loadFlag) {
    const NNSSndArcSeqInfo *seq = SndArc_GetSeqInfo(seqNo);
    if (seq && (loadFlag & NNS_SND_ARC_LOAD_WAVE)) check_bank_waves(seq->param.bankNo);
}

/* NNS_SndInit / NNS_SndMain / NNS_SndUpdateDriverInfo /
 * NNSi_SndReadDriverTrackInfo: the decomp's snd_main.c, without the
 * capture, stream and sleep parts this port has no use for. */
static SNDDriverInfo s_driverInfo[2] ATTRIBUTE_ALIGN(32);
static s8 s_curDriverInfo = -1;
static BOOL s_driverInfoFirst = TRUE;
static u32 s_driverInfoTag;

static void orig_init(void) {
    static BOOL initialized;
    if (initialized) return;
    initialized = TRUE;
    SND_Init();
    OrigNNSi_SndInitResourceMgr();
    OrigNNSi_SndPlayerInit();
    s_curDriverInfo = -1;
    s_driverInfoFirst = TRUE;
    Log_Line("AUDIO", "sound driver ORIGINAL: NitroSDK ARM7 driver on the audio worker (setting audio_driver)");
}

static void orig_main(void) {
    while (SND_RecvCommandReply(SND_COMMAND_NOBLOCK)) {
    }
    OrigNNSi_SndPlayerMain();
    SND_FlushCommand(SND_COMMAND_NOBLOCK);
}

static BOOL orig_update_driver_info(void) {
    if (!s_driverInfoFirst) {
        while (SND_RecvCommandReply(SND_COMMAND_NOBLOCK)) {
        }
        if (!SND_IsFinishedCommandTag(s_driverInfoTag)) return FALSE;
        if (s_curDriverInfo < 0) s_curDriverInfo = 1;
        SND_ReadDriverInfo(&s_driverInfo[s_curDriverInfo]);
        s_driverInfoTag = SND_GetCurrentCommandTag();
        s_curDriverInfo = s_curDriverInfo == 0 ? 1 : 0;
        SND_FlushCommand(SND_COMMAND_NOBLOCK);
        return TRUE;
    }
    SND_ReadDriverInfo(&s_driverInfo[0]);
    s_driverInfoTag = SND_GetCurrentCommandTag();
    s_driverInfoFirst = FALSE;
    return FALSE;
}

BOOL OrigNNSi_SndReadDriverTrackInfo(int playerNo, int trackNo, SNDTrackInfo *trackInfo) {
    if (s_curDriverInfo < 0) return FALSE;
    return SND_ReadTrackInfo(&s_driverInfo[s_curDriverInfo], playerNo, trackNo, trackInfo);
}

/* ---- the game's entry points (ld --wrap) ---- */
#define REAL(name) __real_##name
#define WRAP(name) __wrap_##name

void REAL(NNS_SndInit)(void);
void WRAP(NNS_SndInit)(void) {
    if (s_original) orig_init();
    else REAL(NNS_SndInit)();
}

void REAL(NNS_SndMain)(void);
void WRAP(NNS_SndMain)(void) {
    if (s_original) orig_main();
    else REAL(NNS_SndMain)();
}

/* link_stubs.c defines the port's version as a void no-op. */
void REAL(NNS_SndUpdateDriverInfo)(void);
BOOL WRAP(NNS_SndUpdateDriverInfo)(void) {
    if (s_original) return orig_update_driver_info();
    REAL(NNS_SndUpdateDriverInfo)();
    return FALSE;
}

uint16_t REAL(SeqPlayer_ReadTracks)(NNSSndHandle *handle, SNDTrackInfo *tracks, unsigned count);
uint16_t WRAP(SeqPlayer_ReadTracks)(NNSSndHandle *handle, SNDTrackInfo *tracks, unsigned count) {
    if (!s_original) return REAL(SeqPlayer_ReadTracks)(handle, tracks, count);
    uint16_t mask = 0;
    for (unsigned i = 0; i < count && i < 16; ++i)
        if (OrigNNS_SndPlayerReadDriverTrackInfo(handle, (int)i, &tracks[i]) == TRUE) mask |= (uint16_t)(1u << i);
    return mask;
}

/* A sound heap freed a file (snd_arc.c's release callback). ORIGINAL does
 * what the NitroSystem loader's dispose callbacks do: forget the address,
 * stop the driver using the range, unlink banks and wave archives. The
 * heap flushes and waits for the driver after its callbacks. */
void REAL(SeqPlayer_ReleaseArchiveFile)(uint32_t fileId, const void *mem, uint32_t size);
void WRAP(SeqPlayer_ReleaseArchiveFile)(uint32_t fileId, const void *mem, uint32_t size) {
    if (!s_original) {
        REAL(SeqPlayer_ReleaseArchiveFile)(fileId, mem, size);
        return;
    }
    if (NNS_SndArcGetFileAddress(fileId) == mem) NNS_SndArcSetFileAddress(fileId, NULL);
    if (!mem || size < 4) return;
    const u8 *end = (const u8 *)mem + size;
    if (!memcmp(mem, "SBNK", 4)) {
        SND_InvalidateBankData(mem, end);
        SND_DestroyBank((SNDBankData *)mem);
    } else if (!memcmp(mem, "SWAR", 4)) {
        SND_InvalidateWaveData(mem, end);
        SND_DestroyWaveArc((SNDWaveArc *)mem);
    } else {
        SND_InvalidateSeqData(mem, end);
    }
}

#define FORWARD_VOID(name, params, args)            \
    void REAL(name) params;                         \
    void WRAP(name) params {                        \
        if (s_original) Orig##name args;            \
        else REAL(name) args;                       \
    }
#define FORWARD_RET(type, name, params, args)       \
    type REAL(name) params;                         \
    type WRAP(name) params {                        \
        return s_original ? Orig##name args : REAL(name) args; \
    }

FORWARD_RET(BOOL, NNS_SndArcPlayerSetup, (NNSSndHeapHandle heap), (heap))
FORWARD_RET(BOOL, NNS_SndArcPlayerStartSeq, (NNSSndHandle * handle, int seqNo), (handle, seqNo))
FORWARD_RET(BOOL, NNS_SndArcPlayerStartSeqEx, (NNSSndHandle * handle, int playerNo, int bankNo, int playerPrio, int seqNo),
            (handle, playerNo, bankNo, playerPrio, seqNo))
FORWARD_VOID(NNS_SndHandleInit, (NNSSndHandle * handle), (handle))
FORWARD_VOID(NNS_SndHandleReleaseSeq, (NNSSndHandle * handle), (handle))
FORWARD_RET(int, NNS_SndPlayerCountPlayingSeqByPlayerNo, (int playerNo), (playerNo))
FORWARD_RET(int, NNS_SndPlayerCountPlayingSeqBySeqNo, (int seqNo), (seqNo))
FORWARD_RET(u32, NNS_SndPlayerGetTick, (NNSSndHandle * handle), (handle))
FORWARD_VOID(NNS_SndPlayerMoveVolume, (NNSSndHandle * handle, int targetVolume, int frames), (handle, targetVolume, frames))
FORWARD_VOID(NNS_SndPlayerPause, (NNSSndHandle * handle, BOOL flag), (handle, flag))
FORWARD_RET(BOOL, NNS_SndPlayerReadDriverTrackInfo, (NNSSndHandle * handle, int trackNo, SNDTrackInfo *trackInfo),
            (handle, trackNo, trackInfo))
FORWARD_VOID(NNS_SndPlayerSetAllocatableChannel, (int playerNo, u32 chBitFlag), (playerNo, chBitFlag))
FORWARD_VOID(NNS_SndPlayerSetChannelPriority, (NNSSndHandle * handle, int prio), (handle, prio))
FORWARD_VOID(NNS_SndPlayerSetInitialVolume, (NNSSndHandle * handle, int volume), (handle, volume))
FORWARD_VOID(NNS_SndPlayerSetPlayableSeqCount, (int playerNo, int seqCount), (playerNo, seqCount))
FORWARD_VOID(NNS_SndPlayerSetPlayerVolume, (int playerNo, int volume), (playerNo, volume))
FORWARD_VOID(NNS_SndPlayerSetTempoRatio, (NNSSndHandle * handle, int ratio), (handle, ratio))
FORWARD_VOID(NNS_SndPlayerSetTrackModDepth, (NNSSndHandle * handle, u16 trackBitMask, int value), (handle, trackBitMask, value))
FORWARD_VOID(NNS_SndPlayerSetTrackModSpeed, (NNSSndHandle * handle, u16 trackBitMask, int value), (handle, trackBitMask, value))
FORWARD_VOID(NNS_SndPlayerSetTrackMute, (NNSSndHandle * handle, u16 trackBitMask, BOOL flag), (handle, trackBitMask, flag))
FORWARD_VOID(NNS_SndPlayerSetTrackMuteEx, (NNSSndHandle * handle, u16 trackBitMask, NNSSndSeqMute muteType),
             (handle, trackBitMask, muteType))
FORWARD_VOID(NNS_SndPlayerSetTrackPan, (NNSSndHandle * handle, u16 trackBitMask, int pan), (handle, trackBitMask, pan))
FORWARD_VOID(NNS_SndPlayerSetTrackPitch, (NNSSndHandle * handle, u16 trackBitMask, int pitch), (handle, trackBitMask, pitch))
FORWARD_VOID(NNS_SndPlayerSetTrackVolume, (NNSSndHandle * handle, u16 trackBitMask, int volume), (handle, trackBitMask, volume))
FORWARD_VOID(NNS_SndPlayerSetVolume, (NNSSndHandle * handle, int volume), (handle, volume))
FORWARD_VOID(NNS_SndPlayerStopSeq, (NNSSndHandle * handle, int fadeFrame), (handle, fadeFrame))

/* Archive loading (ORIGINAL: NitroSystem's loader, so wave archives loaded
 * wave by wave and the dispose callbacks work as on the DS). */
FORWARD_RET(BOOL, NNS_SndArcLoadGroup, (int groupNo, NNSSndHeapHandle heap), (groupNo, heap))
FORWARD_RET(BOOL, NNS_SndArcLoadWaveArc, (int waveArcNo, NNSSndHeapHandle heap), (waveArcNo, heap))
BOOL REAL(NNS_SndArcLoadSeq)(int seqNo, NNSSndHeapHandle heap);
BOOL WRAP(NNS_SndArcLoadSeq)(int seqNo, NNSSndHeapHandle heap) {
    if (!s_original) return REAL(NNS_SndArcLoadSeq)(seqNo, heap);
    BOOL ok = OrigNNS_SndArcLoadSeq(seqNo, heap);
    if (ok) check_seq_waves(seqNo, 0xFF);
    return ok;
}
BOOL REAL(NNS_SndArcLoadSeqEx)(int seqNo, u32 loadFlag, NNSSndHeapHandle heap);
BOOL WRAP(NNS_SndArcLoadSeqEx)(int seqNo, u32 loadFlag, NNSSndHeapHandle heap) {
    if (!s_original) return REAL(NNS_SndArcLoadSeqEx)(seqNo, loadFlag, heap);
    BOOL ok = OrigNNS_SndArcLoadSeqEx(seqNo, loadFlag, heap);
    if (ok) check_seq_waves(seqNo, loadFlag);
    return ok;
}

/* Wave out (cries, the Xtransceiver mic): ORIGINAL plays them as the DS
 * does, through NitroSystem's snd_waveout.c: the channel is locked in the
 * driver (NNS_SndLockChannel -> SND_LockChannel), so sequences cannot take
 * it, and the driver's PCM channel plays the wave. */
FORWARD_RET(NNSSndWaveOutHandle, NNS_SndWaveOutAllocChannel, (int channel), (channel))
FORWARD_VOID(NNS_SndWaveOutFreeChannel, (NNSSndWaveOutHandle handle), (handle))
FORWARD_RET(BOOL, NNS_SndWaveOutStart,
            (NNSSndWaveOutHandle handle, NNSSndWaveFormat format, const void *data, BOOL loop, int loopStartSample,
             int samples, int sampleRate, int volume, int speed, int pan),
            (handle, format, data, loop, loopStartSample, samples, sampleRate, volume, speed, pan))
FORWARD_VOID(NNS_SndWaveOutStop, (NNSSndWaveOutHandle handle), (handle))
FORWARD_RET(BOOL, NNS_SndWaveOutIsPlaying, (NNSSndWaveOutHandle handle), (handle))
FORWARD_VOID(NNS_SndWaveOutSetVolume, (NNSSndWaveOutHandle handle, int volume), (handle, volume))
FORWARD_VOID(NNS_SndWaveOutSetSpeed, (NNSSndWaveOutHandle handle, int speed), (handle, speed))
FORWARD_VOID(NNS_SndWaveOutWaitForChannelStop, (NNSSndWaveOutHandle handle), (handle))
