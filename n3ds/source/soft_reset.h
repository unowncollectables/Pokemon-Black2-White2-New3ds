/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <stdint.h>

/* The game's OS_ResetSystem (L+R+START+SELECT, or its own error-reset
 * paths) asks the host thread to tear down and relaunch, the same way
 * SoulSilver does. Off = the historical hang. No SELECT=reset, no
 * skip-intro, no automatic reset. */

int PbW2_SoftResetEnabled(void);
void PbW2_RequestSoftReset(uint32_t param);
int PbW2_SoftResetRequested(void);
void PbW2_PrepareSoftResetRelaunch(void);
