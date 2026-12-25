/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include <compat/strl.h>
#include <file/file_path.h>
#include <streams/file_stream.h>

#include "user_folder.h"

static int user_folder_is_slash(char c) {
#ifdef _WIN32
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}

/* One character of a path against another, as the platform's file system takes them */
static int user_folder_same(char a, char b) {
    if (user_folder_is_slash(a) && user_folder_is_slash(b)) {
        return 1;
    }
#ifdef _WIN32
    if (a >= 'A' && a <= 'Z') {
        a = (char)(a - 'A' + 'a');
    }
    if (b >= 'A' && b <= 'Z') {
        b = (char)(b - 'A' + 'a');
    }
#endif
    return a == b;
}

static int user_folder_join(char* path, size_t size, const char* dir, size_t dir_length,
                            const char* name) {
    size_t length = strlen(name);
    if (dir_length + length >= size) {
        path[0] = '\0';
        return 0;
    }
    memcpy(path, dir, dir_length);
    memcpy(path + dir_length, name, length + 1);
    return 1;
}

int user_folder_find(char* folder, size_t size, const char* system_dir) {
    char dir[1024];
    char old_folder[1024];
    size_t length = system_dir ? strlen(system_dir) : 0;
    folder[0] = '\0';
    if (length == 0 || length + 2 > sizeof(dir)) {
        return USER_FOLDER_NONE;
    }
    memcpy(dir, system_dir, length + 1);
    if (!user_folder_is_slash(dir[length - 1])) {
        dir[length++] = '/';
        dir[length] = '\0';
    }
    if (!user_folder_join(folder, size, dir, length, USER_FOLDER_NAME)) {
        return USER_FOLDER_NONE;
    }
    if (!user_folder_join(old_folder, sizeof(old_folder), dir, length, USER_FOLDER_OLD_NAME) ||
        !path_is_directory(old_folder)) {
        return USER_FOLDER_FOUND;
    }
    if (path_is_directory(folder)) {
        return USER_FOLDER_BOTH;
    }
    if (filestream_rename(old_folder, folder) == 0) {
        return USER_FOLDER_RENAMED;
    }
    if (!user_folder_join(folder, size, dir, length, USER_FOLDER_OLD_NAME)) {
        return USER_FOLDER_NONE;
    }
    return USER_FOLDER_KEPT;
}

int user_folder_moved_path(char* path, size_t size, const char* old_path, const char* folder) {
    static const char old_name[] = USER_FOLDER_OLD_NAME;
    size_t dir_length = strlen(folder);
    const char* rest = old_path;
    size_t at;
    path[0] = '\0';
    while (dir_length > 0 && !user_folder_is_slash(folder[dir_length - 1])) {
        --dir_length;
    }
    for (at = 0; at < dir_length; ++at) {
        if (!rest[at] || !user_folder_same(rest[at], folder[at])) {
            return 0;
        }
    }
    rest += dir_length;
    for (at = 0; at < sizeof(old_name) - 1; ++at) {
        if (!rest[at] || !user_folder_same(rest[at], old_name[at])) {
            return 0;
        }
    }
    rest += at;
    if (!user_folder_is_slash(*rest) || path_is_valid(old_path)) {
        return 0;
    }
    if (!user_folder_join(path, size, folder, strlen(folder), rest) || !path_is_valid(path)) {
        path[0] = '\0';
        return 0;
    }
    return 1;
}
