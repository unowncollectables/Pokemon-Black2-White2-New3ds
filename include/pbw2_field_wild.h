/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PBW2_FIELD_WILD_H
#define PBW2_FIELD_WILD_H

#include "types.h"
#include "struct_decls.h"

BOOL PbW2_WildPlaceEncounter(EncountSystem *system, BtlSetup *setup, int encType, u8 nIndex);
GameEvent *PbW2_WildCheckContact(Field *field, BOOL stepped, BOOL interact);
void PbW2_WildUpdate(Field *field);
void PbW2_WildDraw(void);
void PbW2_WildClear(void);
BOOL PbW2_WildPartnerNotices(void);

#endif
