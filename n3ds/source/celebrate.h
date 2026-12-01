/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <stdint.h>

/* Special date effects (SoulSilver celebrate.c, adapted): birthday and
 * holiday particles drawn over the overworld picture. Port-layer only,
 * visual, never writes the save. Dates in config.txt (`birthdays=`)
 * are never written to the log (a count only). Off = no draw. */

void Celeb_DrawRgb565(uint16_t *img, int width, int height, int eye);
