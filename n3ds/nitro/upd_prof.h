/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Game update split ([SPIKE] update split / [PERF2] update split),
 * diagnostics only.
 *
 * The PERF2 main-loop line and the SPIKE autopsy fold the whole game
 * update into update=. Field stutter frames (40 to 60 ms of update
 * with no card fills, no LZ, no 3D worker waits) needed the update
 * split by subsystem. Each zone below is the wall time of one call
 * group on the game thread, read from the system tick around the
 * call: nothing here touches game state, so logic and timing stay
 * identical. Zones nest (the field's zones sit inside procs); the log
 * line prints them as a tree. Storage and the per-frame roll-up live
 * in src/system/main.c beside LogFramePhases. Game thread only. */
#ifndef PBW2_UPD_PROF_H
#define PBW2_UPD_PROF_H

#ifdef PBW2_N3DS
#include <stdint.h>

enum {
    /* Main loop (src/system/main.c, src/system/gfl_use.c) */
    UPD_INPUT,   /* GCTX_HIDUpdate + NetDefine_Update */
    UPD_PROCS,   /* GCTX_ProcMgrUpdate: every running proc */
    UPD_RTC,     /* RTCCache_Update */
    UPD_GAME,    /* GameUpdate + GflUse_NoOpFrameHook */
    UPD_SOUND,   /*   in GAME: GFL_SndUpdate + PokeVoice_Update */
    /* Game system proc (src/system/game_system.c), inside PROCS */
    UPD_EVENTS,  /* event provider, comm boot, events, comm main */
    UPD_SUBPROC, /* the game system's own proc manager (the field) */
    UPD_GSTAIL,  /* FieldSnd_Update, ISS_Update, timer, festival */
    /* Field (src/field/map/fieldmap.c), inside SUBPROC */
    UPD_FIELD,   /* Field_CallRoutines, any routine */
    UPD_RUN,     /*   FieldRoutine_Run */
    UPD_R_ZONE,  /*     Field_CheckDoRealTimeLoad (zone swap, encounter data) */
    UPD_R_CTRL,  /*     controller update + EvTime_Update (player, step checks) */
    UPD_R_MISC,  /*     place name, mission, skill effects, union, subscreen */
    UPD_R_ACTOR, /*     FldActSys_Update */
    UPD_R_PORT,  /*     follower feed, zone prefetch adopt */
    UPD_R_EFF,   /*     gimmick, field effects, async procs, message BG */
    UPD_R_TASK,  /*     field TCBs + field task manager */
    UPD_R_G3D,   /*     FieldG3D_Update without the mapper: billboards, camera area, fog, weather, light */
    UPD_R_MAP,   /*     FieldG3DMapper_Update */
    UPD_R_DRAW,  /*     ClActSys_Draw + Field_RenderStart (camera, render phase 1) */
    UPD_ALT,     /*   FieldRoutine_RunAltFrame */
    UPD_A_LOAD,  /*     FieldG3DMapper_CallAllLoaderUpdate */
    UPD_A_MISC,  /*     subscreen, message BG, place name, mission */
    UPD_A_DRAW,  /*     render phase 2 */
    UPD_D_MAP,   /*       the map's models (FieldG3D_RenderFieldmap) */
    UPD_D_OBJ,   /*       skill effects, field effects, 3D objects */
    UPD_D_ACTOR, /*       billboard actors (people, effects), follower, union effects */
    UPD_D_REST,  /*       async procs, weather, exp objects, particles, cut-ins */
    UPD_COUNT
};

extern uint64_t PbW2_UpdProf[UPD_COUNT];
extern uint64_t svcGetSystemTick(void);

#define PBW2_UPD_BEGIN(zone) uint64_t pbw2UpdStart_##zone = svcGetSystemTick()
#define PBW2_UPD_END(zone) (PbW2_UpdProf[zone] += svcGetSystemTick() - pbw2UpdStart_##zone)

#endif
#endif
