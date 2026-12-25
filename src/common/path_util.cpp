// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <string.h>

#include <compat/strl.h>
#include <file/file_path.h>
#include <retro_miscellaneous.h>
#include <streams/file_stream.h>

#include "common/io_file.h"
#include "common/logging/log.h"
#include "common/path_util.h"
#include "common/scope_exit.h"
#include "common/types.h"

namespace Common::FS {

namespace fs = std::filesystem;

namespace {

constexpr size_t PathTypeCount = static_cast<size_t>(PathType::LicensesDir) + 1;

// The libretro core keeps everything under the frontend's system directory (system/parallel-ps4),
// set before the first path is asked for (libretro/host.cpp)
char libretro_user_dir[PATH_MAX_LENGTH];

struct UserPathTable {
    char utf8[PathTypeCount][PATH_MAX_LENGTH];
    fs::path paths[PathTypeCount];
};

constexpr const char* SubDirs[PathTypeCount] = {
    "",           LOG_DIR,    SHADER_DIR,  TEMPDATA_DIR, GAMEDATA_DIR,       SYSMODULES_DIR,
    DOWNLOAD_DIR, CHEATS_DIR, PATCHES_DIR, METADATA_DIR, CUSTOM_TROPHY,      CUSTOM_CONFIGS,
    CACHE_DIR,    FONTS_DIR,  TROPHY_DIR,  HOME_DIR,     CUSTOM_MODULES_DIR, LICENSES_DIR,
};

void SetTableEntry(UserPathTable& table, size_t type, const char* utf8) {
    strlcpy(table.utf8[type], utf8, sizeof(table.utf8[type]));
    table.paths[type] = PathFromUTF8String(table.utf8[type]);
}

UserPathTable* MakeUserPaths() {
    UserPathTable* const table = new UserPathTable;
    const char* const user_dir = libretro_user_dir;
    for (size_t type = 0; type < PathTypeCount; ++type) {
        char dir[PATH_MAX_LENGTH];
        if (SubDirs[type][0]) {
            fill_pathname_join_special(dir, user_dir, SubDirs[type], sizeof(dir));
        } else {
            strlcpy(dir, user_dir, sizeof(dir));
        }
        path_mkdir(dir);
        SetTableEntry(*table, type, dir);
    }

    // Written once, and again only when the text has changed
    static constexpr char notice[] =
        "++++++++++++++++++++++++++++++++\n+ Custom Trophy Images / Sound "
        "+\n++++++++++++++++++++++++++++++++\n\nYou can add custom images to the "
        "trophies.\n*We recommend a square resolution image, for example 200x200, 500x500, "
        "the same size as the height and width.\nIn this folder ('user\\custom_trophy'), "
        "add the files with the following "
        "names:\n\nbronze.png\nsilver.png\ngold.png\nplatinum.png\n\nYou can add a custom "
        "sound for trophy notifications.\n*By default, no audio is played unless it is in "
        "this folder and you are using the QT version.\nIn this folder "
        "('user\\custom_trophy'), add the files with the following names:\n\ntrophy.mp3";
    char notice_path[PATH_MAX_LENGTH];
    fill_pathname_join_special(notice_path,
                               table->utf8[static_cast<size_t>(PathType::CustomTrophy)],
                               "Notice.txt", sizeof(notice_path));
    if (!filestream_matches_buf(notice_path, notice, sizeof(notice) - 1)) {
        filestream_write_file(notice_path, notice, static_cast<s64>(sizeof(notice) - 1));
    }
    return table;
}

// Made when first asked for, not when the library is loaded: the frontend's system directory
// is only known once the core is running. Kept for the process's life.
UserPathTable& UserPaths() {
    static UserPathTable* const table = MakeUserPaths();
    return *table;
}

} // Anonymous namespace

void SetLibretroUserDir(const std::filesystem::path& dir) {
    strlcpy(libretro_user_dir, PathToUTF8String(dir).c_str(), sizeof(libretro_user_dir));
}

// The longest path the host takes: UTF-16 code units on Windows, UTF-8 ones elsewhere
std::string PathToUTF8String(const std::filesystem::path& path) {
    const auto u8_string = path.u8string();
    return std::string{u8_string.begin(), u8_string.end()};
}

std::filesystem::path PathFromUTF8String(std::string_view utf8) {
    return std::filesystem::path(
        std::u8string_view(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

std::filesystem::path PathFromCString(size_t (*get)(char* s, size_t len)) {
    char buf[4096];
    const size_t len = get(buf, sizeof(buf));
    if (len >= sizeof(buf)) {
        return {};
    }
    return PathFromUTF8String(std::string_view(buf, len));
}

const fs::path& GetUserPath(PathType shad_path) {
    return UserPaths().paths[static_cast<size_t>(shad_path)];
}

const char* GetUserPathUTF8(PathType shad_path) {
    return UserPaths().utf8[static_cast<size_t>(shad_path)];
}

} // namespace Common::FS
