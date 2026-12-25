/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What is settled when a game is loaded: the renderer (libretro/renderer_choice.c), against
 * frontends made here, and the core's folder in the system directory (libretro/user_folder.c),
 * in a real directory given on the command line, which has to be empty. */

#include <stdio.h>
#include <string.h>

#include <file/file_path.h>
#include <streams/file_stream.h>

#include "renderer_choice.h"
#include "user_folder.h"

static int failures = 0;
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL line %d: %s\n", __LINE__, #cond);                                         \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

static unsigned frontend_driver;
static bool frontend_answer;
static bool frontend_knows;

static bool frontend_environment(unsigned command, void* data) {
    if (command != RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER || !frontend_knows) {
        return false;
    }
    *(unsigned*)data = frontend_driver;
    return frontend_answer;
}

static void test_renderer(void) {
    static const unsigned others[] = {RETRO_HW_CONTEXT_NONE, RETRO_HW_CONTEXT_OPENGL,
                                      RETRO_HW_CONTEXT_OPENGL_CORE, RETRO_HW_CONTEXT_VULKAN,
                                      RETRO_HW_CONTEXT_D3D11};
    size_t i;
    int switching;
    frontend_knows = true;
    /* RetroArch answers false with driver switching off, having said what its driver is */
    for (switching = 0; switching < 2; ++switching) {
        frontend_answer = switching != 0;
        frontend_driver = RETRO_HW_CONTEXT_D3D12;
        CHECK(renderer_choice(frontend_environment, "auto") == RENDERER_CHOICE_D3D12);
        CHECK(renderer_choice(frontend_environment, "vulkan") == RENDERER_CHOICE_VULKAN);
        for (i = 0; i < sizeof(others) / sizeof(others[0]); ++i) {
            frontend_driver = others[i];
            CHECK(renderer_choice(frontend_environment, "auto") == RENDERER_CHOICE_VULKAN);
            CHECK(renderer_choice(frontend_environment, "d3d12") == RENDERER_CHOICE_D3D12);
        }
    }
    frontend_knows = false;
    CHECK(renderer_choice(frontend_environment, "auto") == RENDERER_CHOICE_VULKAN);
}

static const char* join(const char* dir, const char* name) {
    static char paths[4][1024];
    static int at = 0;
    at = (at + 1) & 3;
    sprintf(paths[at], "%.500s/%.500s", dir, name);
    return paths[at];
}

static void test_folder(const char* root) {
    static char folder[1024];
    static char path[1024];
    static char slashed[1024];
    char small_folder[8];
    const char* one = join(root, "one");
    char system_dir[1024];

    CHECK(user_folder_find(folder, sizeof(folder), NULL) == USER_FOLDER_NONE && !folder[0]);
    CHECK(user_folder_find(folder, sizeof(folder), "") == USER_FOLDER_NONE && !folder[0]);
    CHECK(user_folder_find(small_folder, sizeof(small_folder), root) == USER_FOLDER_NONE &&
          !small_folder[0]);

    /* Nothing there: the new name, and no folder made */
    strcpy(system_dir, one);
    CHECK(path_mkdir(system_dir));
    CHECK(user_folder_find(folder, sizeof(folder), system_dir) == USER_FOLDER_FOUND);
    CHECK(strcmp(folder, join(system_dir, "parallel-ps4")) == 0);
    CHECK(!path_is_valid(folder));

    /* The old one, with a save in it */
    CHECK(path_mkdir(join(system_dir, "shadPS4/home/1000")));
    CHECK(filestream_write_file(join(system_dir, "shadPS4/home/1000/save.bin"), "save", 4));
    CHECK(filestream_write_file(join(system_dir, "shadPS4/eboot.bin"), "game", 4));
    CHECK(path_mkdir(join(system_dir, "shadPS4x")));
    CHECK(filestream_write_file(join(system_dir, "shadPS4x/eboot.bin"), "game", 4));
    sprintf(slashed, "%s/", system_dir);
    CHECK(user_folder_find(folder, sizeof(folder), slashed) == USER_FOLDER_RENAMED);
    CHECK(strcmp(folder, join(system_dir, "parallel-ps4")) == 0);
    CHECK(path_get_size(join(folder, "home/1000/save.bin")) == 4);
    CHECK(!path_is_valid(join(system_dir, "shadPS4")));
    CHECK(user_folder_find(folder, sizeof(folder), system_dir) == USER_FOLDER_FOUND);

    /* A game in it, by its old path */
    CHECK(user_folder_moved_path(path, sizeof(path), join(system_dir, "shadPS4/eboot.bin"),
                                 folder) == 1);
    CHECK(strcmp(path, join(folder, "eboot.bin")) == 0);
    CHECK(
        !user_folder_moved_path(path, sizeof(path), join(system_dir, "shadPS4/none.bin"), folder));
    CHECK(!user_folder_moved_path(path, sizeof(path), join(folder, "eboot.bin"), folder));
    CHECK(!user_folder_moved_path(path, sizeof(path), join(system_dir, "shadPS4x/eboot.bin"),
                                  folder));
    CHECK(!user_folder_moved_path(path, sizeof(path), join(system_dir, "shadPS4"), folder));
    CHECK(!user_folder_moved_path(path, sizeof(path), "e", folder));
    CHECK(!user_folder_moved_path(path, 8, join(system_dir, "shadPS4/eboot.bin"), folder));
#ifdef _WIN32
    /* The frontend's paths have the other slash, and names in any case */
    CHECK(user_folder_moved_path(path, sizeof(path), join(system_dir, "SHADps4\\eboot.bin"),
                                 folder) == 1);
#endif

    /* An old one again beside the new one: both stay, the new one is used */
    CHECK(path_mkdir(join(system_dir, "shadPS4")));
    CHECK(user_folder_find(folder, sizeof(folder), system_dir) == USER_FOLDER_BOTH);
    CHECK(strcmp(folder, join(system_dir, "parallel-ps4")) == 0);
    CHECK(path_is_directory(join(system_dir, "shadPS4")));

    /* One that cannot be renamed, a file being in the way: it is used by its old name */
    strcpy(system_dir, join(root, "two"));
    CHECK(path_mkdir(join(system_dir, "shadPS4")));
#ifndef _WIN32
    CHECK(filestream_write_file(join(system_dir, "parallel-ps4"), "file", 4));
#else
    CHECK(filestream_write_file(join(system_dir, "shadPS4/open.log"), "file", 4));
    {
        RFILE* held = filestream_open(join(system_dir, "shadPS4/open.log"),
                                      RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
        int found = user_folder_find(folder, sizeof(folder), system_dir);
        CHECK(held != NULL);
        /* Windows refuses it; wine renames it all the same */
        CHECK(found == USER_FOLDER_KEPT || found == USER_FOLDER_RENAMED);
        CHECK(path_is_directory(folder));
        filestream_close(held);
    }
    return;
#endif
    CHECK(user_folder_find(folder, sizeof(folder), system_dir) == USER_FOLDER_KEPT);
    CHECK(strcmp(folder, join(system_dir, "shadPS4")) == 0);
}

int main(int argc, char** argv) {
    if (argc != 2) {
        printf("usage: start_choices_test <empty directory>\n");
        return 2;
    }
    test_renderer();
    test_folder(argv[1]);
    if (failures) {
        printf("start_choices_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("start_choices_test: OK\n");
    return 0;
}
