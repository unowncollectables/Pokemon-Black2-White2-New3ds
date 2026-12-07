/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PBW2_SND7_OS_MESSAGE_H
#define PBW2_SND7_OS_MESSAGE_H
#include "snd7_host_types.h"
void OS_InitMessageQueue(OSMessageQueue *mq, OSMessage *msgArray, s32 msgCount);
BOOL OS_SendMessage(OSMessageQueue *mq, OSMessage msg, s32 flags);
BOOL OS_ReceiveMessage(OSMessageQueue *mq, OSMessage *msg, s32 flags);
#endif
