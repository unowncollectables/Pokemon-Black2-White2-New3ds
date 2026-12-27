/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <stdbool.h>

/* One key=value config store (config.txt in the game's SD directory),
 * modelled on the SoulSilver port's config system:
 *
 * - The file is loaded once at boot into a RAM cache of lines. Unknown
 *   keys, comments and line order are preserved verbatim on rewrite.
 * - Reads resolve file value -> built-in defaults table -> the
 *   caller's fallback, and are cached per key; a read never touches
 *   the SD card after boot (PbW2_ConfigFileReads proves it).
 * - Ordinary setters commit immediately. The settings thread can group
 *   changes in one Begin/Commit pair for a single file replacement.
 *   Reads during staging see the committed values. Failed batches retain
 *   the previous values. Only the settings thread may write.
 *
 * This store is the root dependency for the ported QOL features: new
 * settings register a key here instead of growing display.cfg's
 * fixed two-hex-digit format, which cannot grow past eight flags.
 */

void PbW2_ConfigInit(const char *path);
int PbW2_ConfigGetInt(const char *key, int fallback);
bool PbW2_ConfigGetBool(const char *key, bool fallback);
void PbW2_ConfigBegin(void);
bool PbW2_ConfigCommit(void);
void PbW2_ConfigSetInt(const char *key, int value);
void PbW2_ConfigSetBool(const char *key, bool value);
bool PbW2_ConfigHas(const char *key);
unsigned PbW2_ConfigFileReads(void);
/* Copy the raw string value of a key (e.g. birthdays=10-27,03-14).
 * Returns true if the key is in the file. Does not log the value. */
bool PbW2_ConfigGetStr(const char *key, char *out, int outN);
