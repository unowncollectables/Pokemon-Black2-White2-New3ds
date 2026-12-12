/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "io_thread.h"

#include "hang_watch.h"
#include "log.h"
#include "save_backup.h"
#include "workers.h"

#include <3ds.h>

/* Background housekeeping on core 2: the save-backup poll and the
 * logger's drip flush. The backup poll opens the save read-only, and only to copy it after the
 * game has finished writing (see save_backup.c). */
static void Io_Thread(void *arg) {
    Worker *worker = arg;
    HangWatch_InstallCrashHandler("io");
    while (Worker_Run(worker)) {
        SaveBackup_Poll();
        /* Hang / crash watchdog (hang_watch.c): logging only. */
        HangWatch_Poll();
        /* The log's SD writes live here, off the present loop and
         * off every logging thread (grok/log-flush-offthread). */
        Log_WorkerDrip();
        svcSleepThread(20000000LL);
    }
    /* Stopping: hand the drip back to the main loop / exit ladder. */
    Log_WorkerDripEnd();
}

void Io_Start(void) {
    if (Workers_Start("io", Io_Thread, 0x28, Workers_HelperCore(), NULL)) {
        Log_Line("3DS", "IO worker running (save backup poll)");
    }
}
