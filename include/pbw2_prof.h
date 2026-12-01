/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PBW2_PROF_H
#define PBW2_PROF_H

/* The New 3DS port's battle frame timing (n3ds/nitro/btl_prof.h). The DS
 * build cannot see that header, so the hooks are no-ops there and both
 * ROMs build from the same source. */

#ifdef PBW2_N3DS

#include "btl_prof.h"

#else

#define BTLPROF_BEGIN() ((void)0)
#define BTLPROF_MARK(p) ((void)0)
#define BTLPROF_SKIP() ((void)0)
#define BTLPROF_END() ((void)0)

#endif

#endif
