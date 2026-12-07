/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PBW2_SND7_OS_ALARM_H
#define PBW2_SND7_OS_ALARM_H
#include "snd7_host_types.h"
void OS_CreateAlarm(OSAlarm *alarm);
void OS_CancelAlarm(OSAlarm *alarm);
void OS_SetAlarm(OSAlarm *alarm, OSTick tick, OSAlarmHandler handler, void *arg);
void OS_SetPeriodicAlarm(OSAlarm *alarm, OSTick start, OSTick period, OSAlarmHandler handler, void *arg);
#endif
