/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "struct_decls.h"

/* Called only on the game thread. Recheck at the point of launch. */
unsigned PbW2_FieldFlyAccess(GameSystem *gsys, Field *field);
unsigned PbW2_MobilePCAccess(GameSystem *gsys, Field *field);
