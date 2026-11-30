/* SPDX-License-Identifier: GPL-3.0-or-later */
/* GPU 2D compositor, stage 0: eligibility census only (grok/mega-perf).
 * Port target: SoulSilver/Platinum 3DS platform/gpucomp.c (GPL-3.0,
 * unowncollectables/soulsilver3ds and 3ds-platinum). Setting gpu_compose
 * (SYSTEM tab, default off). Nothing here draws or changes a pixel. */
#pragma once

#include "types.h"
#include <stdbool.h>

#if defined(PBW2_LINK_GAME)
void PbW2_GpuComposeSetEnabled(bool enabled);
bool PbW2_GpuComposeEnabled(void);
/* Classifies one engine compose against the subset the GPU compositor
 * will handle first. regs = the engine's 0x70-byte register block,
 * oam = its 128-entry OAM copy (NULL when OBJs are off). Counts only. */
void PbW2_GpuComposeCensus(const u8 *regs, int is_sub, const u16 *oam);
#endif
