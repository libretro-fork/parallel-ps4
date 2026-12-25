/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The core's folder in the frontend's system directory: parallel-ps4. It was called shadPS4
 * before, and one from then is renamed with all that is in it. */

#ifndef SHADPS4_LIBRETRO_USER_FOLDER_H
#define SHADPS4_LIBRETRO_USER_FOLDER_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define USER_FOLDER_NAME "parallel-ps4"
#define USER_FOLDER_OLD_NAME "shadPS4"

#define USER_FOLDER_NONE 0    /* no system directory, or too long a path: @folder is empty */
#define USER_FOLDER_FOUND 1   /* as it was, or not there yet */
#define USER_FOLDER_RENAMED 2 /* the old one has the new name now */
#define USER_FOLDER_KEPT 3    /* the old one could not be renamed: @folder is that one */
#define USER_FOLDER_BOTH 4    /* there are two: @folder is the new one, the old is let be */

/* Writes the folder's path to @folder, without a slash at its end. Not to be called while the
 * emulator runs, whose files are in it. */
int user_folder_find(char* folder, size_t size, const char* system_dir);

/* A game's path that leads into the old folder (a PKG installed there, in a playlist from
 * then), into the new one: written to @path, and 1 returned. 0 for any other path, for one
 * that is still there, and when the new path has no file either. */
int user_folder_moved_path(char* path, size_t size, const char* old_path, const char* folder);

#ifdef __cplusplus
}
#endif

#endif
