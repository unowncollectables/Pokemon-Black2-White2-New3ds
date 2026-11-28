/* Startup check: is the New 3DS 804 MHz / L2 speed-up really on, and how
 * fast is each core?
 *
 * Ported from the Platinum port's platinum3ds/platform/speedcheck.c, whose
 * header credits the idea and job design to GabeSud0/pokeplatinum-3ds
 * (GPL-3.0), 3ds_port/game/app/main_3ds.c: EnableSpeedup / LogSpeedup /
 * TimeCore / CheckCoreSpeed. The three timing jobs (SpeedJobMain) follow
 * theirs closely (same loops and constants, so the ms figures are
 * comparable across the ports); the surrounding code is adapted to this
 * port's log (Log_Line) and config (PbW2_ConfigGetBool). Credited in
 * n3ds/THIRD_PARTY.md.
 *
 * Why: osSetSpeedupEnable() does nothing, silently, if the program can't
 * use the ptm:sysm service, and the exheader flags (CpuSpeed 804MHz /
 * EnableL2Cache) only apply to an installed CIA. main.c logs "speedup
 * requested" but nothing ever measured it — Platinum's log claimed the
 * speedup was on for weeks before anyone timed a core. This logs each
 * step's result and times three small jobs on every core the program can
 * use, so the log says whether the clock is really 804 MHz.
 *
 * Config: speedcheck=1 (default, Platinum's default too) runs it once at
 * boot (~0.3 s at 804 MHz, ~1 s at 268 MHz); 0 = skip. It only observes:
 * the PTMSYSM request is the same one libctru's osSetSpeedupEnable makes.
 * Old 3DS: does nothing. */
#ifndef PBW2_SPEEDCHECK_H
#define PBW2_SPEEDCHECK_H

void PbW2_SpeedCheck(void);

#endif
