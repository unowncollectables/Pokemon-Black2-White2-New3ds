/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

void GameThread_Start(void);
int GameThread_Started(void);
/* The core the game thread was created on (-1 before it starts). */
int GameThread_Core(void);