/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The logs of earlier runs, kept as a new one is started: "<name>.prev<ext>" is the run before,
 * and "<name>.crash<ext>" the last one before that which had a critical line in it (a crash, a
 * lost device, a game that looked stuck). One log back was not enough: whoever starts the game
 * twice after a crash had lost what it said. */

#ifndef SHADPS4_COMMON_LOGGING_LOG_KEEP_H
#define SHADPS4_COMMON_LOGGING_LOG_KEEP_H

#ifdef __cplusplus
extern "C" {
#endif

/* Whether there is a critical line in the last mebibyte of the log at @path */
int log_keep_is_critical(const char* path);

/* Moves the log at @path out of the way of a new one. Nothing is done when there is none. */
void log_keep_rotate(const char* path);

#ifdef __cplusplus
}
#endif

#endif
