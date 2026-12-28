// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// The libretro core, the part in the frontend's process. It does not run the emulator: it
// starts this same module again in a process of its own (host.cpp) and passes the frontend's
// side of things through the shared memory of shared_state.h.
//
// The emulator runs the game's code directly on the host CPU, at the addresses the game was
// built for, and has no way to stop a running game short of ending its process - upstream's
// own exit is std::quick_exit. In a process of its own it can have its address range to itself,
// closing content is ending that process, the next game is a new one, and a game that crashes
// does not take the frontend with it.
//
//   Windows   rundll32.exe "<this dll>",retro_host_main <name of the file mapping>
//   elsewhere a small launcher, built into the core and run from memory (host_main.c), which
//             loads the core and calls retro_host_main with the shared memory's descriptor
//
// Picture: the emulator's renderer reads each finished frame back and puts it in the shared
// memory; retro_run hands the newest one over as a software frame, from where it is.
// Sound: the game's audio ports write into inputs in the shared memory; retro_run mixes exactly
// a frame of them. It never waits on the emulator.
// Pads: the buttons, sticks and triggers of as many ports as the Controllers option says go
// in, the motors come back.
// Core options: read when a game is loaded and passed along; the emulator puts them on top of
// its own configuration. The texts are in libretro_core_options.h, translated through Crowdin.
//
// Not there: save states (the emulator has none), and the emulator's picture without the copy
// through system memory.

#include <algorithm>
#include <retro_atomic.h>
#include <cctype>
#include <cerrno>
#include <climits>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include <rthreads/rthreads.h>
#include <streams/file_stream.h>

#include "audio_mix.h"
#include "common/io_file.h"
#include "common/memory_patcher.h"
#include "common/patch_catalog.h"
#include "common/path_util.h"
#include "common/run_once.h"
#include "common/scm_rev.h"
#include "core/file_format/psf.h"
#include "core/libraries/pad/pad.h"
#include "frame_slots.h"
#include "gpu_frames.h"
#include "gpu_upscaler.h"
#include "libretro.h"
#include "libretro_core_options.h"
#include "pad_scale.h"
#include "pkg_reader.h"
#include "renderer_choice.h"
#include "shared_state.h"
#include "touch_track.h"
#include "user_folder.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <csignal>
#include <dlfcn.h>
#include <fcntl.h>
#include <spawn.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

// The launcher (host_main.c), embedded by libretro/embed.sh.
extern "C" const unsigned char g_libretro_host[];
extern "C" const unsigned long g_libretro_host_size;
#endif

namespace {

using Libretro::SharedState;

retro_environment_t environ_cb = nullptr;
retro_video_refresh_t video_cb = nullptr;
retro_audio_sample_batch_t audio_batch_cb = nullptr;
// The frontend's float batch, when it takes float sound (asked in retro_load_game): the mix
// then reaches it unrounded, in place of the 16-bit batch
retro_audio_sample_batch_float_t audio_batch_float_cb = nullptr;
// Surround (core option Surround Sound, and a frontend that takes more channels): every block
// of sound goes through these instead, stereo or 7.1 as it was mixed. The float one is set
// when the frontend takes float too.
retro_audio_sample_batch_multi_int16_t audio_multi_int16_cb = nullptr;
retro_audio_sample_batch_multi_float_t audio_multi_float_cb = nullptr;
retro_input_poll_t input_poll_cb = nullptr;
retro_input_state_t input_state_cb = nullptr;
retro_log_printf_t log_cb = nullptr;

// Resolution: Default, the PS4's own
constexpr unsigned kWidth = 1920;
constexpr unsigned kHeight = 1080;
constexpr double kFps = 60.0;
// The frontend's frames a second for the game running: kFps, or the rate a
// frame rate patch switched on sets (SharedOptions::frame_rate), from the
// game's start
unsigned frame_rate = 60;
constexpr int kSampleRate = 48000;

SharedState* shared = nullptr;
// This process's handles on the wakes in the shared memory
Libretro::SharedWakes wakes;
bool emulator_running = false;
bool shutdown_requested = false;

#ifdef _WIN32
HANDLE shared_mapping = nullptr;
HANDLE emulator_process = nullptr;
HANDLE emulator_job = nullptr;
#else
int shared_fd = -1;
pid_t emulator_pid = -1;
#endif

// The frame handed to the frontend: a slot of the shared memory, held for as long as it is
// shown (shared_state.h, frame_held), or blank_frame until the emulator has drawn one.
const void* shown_frame = nullptr;
std::vector<uint32_t> blank_frame;
unsigned shown_width = 0;
unsigned shown_height = 0;
uint32_t shown_latest = 0;

// The picture handed over on the GPU (gpu_frames.h): the frontend gave a Vulkan context, and
// the frame shown is one of the emulator's images in place of a slot of the shared memory.
bool gpu_frames = false;
bool gpu_failure_told = false;
// HDR output (core option HDR Output): settled in retro_load_game, by what the
// frontend takes, and fixed until the content is closed. The frontend's paper
// white is where SDR white goes.
bool hdr_output = false;
unsigned hdr_paper_white = 203;
// The brightest and darkest it shows, which an HDR game tone maps to
float hdr_max_nits = 1000.0f;
float hdr_min_nits = 0.01f;
uint32_t shown_image = 0;
// The set of the emulator's images that one is of (SharedState::frame_size)
uint32_t shown_set = 0;
// And what was written of its depth image and its image of motion vectors
uint32_t shown_inputs = 0;
float shown_motion_scale[2] = {1.f, 1.f};
// The core's end of the socket the images' descriptors come over, and the emulator's until it
// is started.
int gpu_socket = -1;
int gpu_socket_emulator = -1;

// The Resolution the game was loaded with: the size frames come at, and so the largest
// the frontend is told to expect. No larger - a frontend sizes its shader passes by it.
unsigned output_width = kWidth;
unsigned output_height = kHeight;
// The largest picture the frontend was told to expect (retro_get_system_av_info, or
// SET_SYSTEM_AV_INFO since). A larger one needs SET_SYSTEM_AV_INFO: SET_GEOMETRY cannot raise
// it, and the frontend's buffers (a software video filter's among them) are sized by it.
unsigned declared_max_width = kWidth;
unsigned declared_max_height = kHeight;
// The size the frontend was last told a picture has
unsigned announced_width = kWidth;
unsigned announced_height = kHeight;

// The frontend told of a picture of another size, from retro_run, before it is handed over.
// Larger than it was told to expect (Resolution changed before a Reset, or Default taking the
// game's size): it sizes its buffers again with SET_SYSTEM_AV_INFO - SET_GEOMETRY cannot raise
// the max, and a software video filter (scanline2x) wrote past its buffer and crashed it.
void AnnounceSize(unsigned width, unsigned height) {
    if (width == announced_width && height == announced_height) {
        return;
    }
    announced_width = width;
    announced_height = height;
    if (width > declared_max_width || height > declared_max_height) {
        declared_max_width = std::max(declared_max_width, width);
        declared_max_height = std::max(declared_max_height, height);
        struct retro_system_av_info av_info {};
        av_info.geometry.base_width = width;
        av_info.geometry.base_height = height;
        av_info.geometry.max_width = declared_max_width;
        av_info.geometry.max_height = declared_max_height;
        av_info.geometry.aspect_ratio = static_cast<float>(width) / static_cast<float>(height);
        av_info.timing.fps = static_cast<double>(frame_rate);
        av_info.timing.sample_rate = kSampleRate;
        environ_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &av_info);
        return;
    }
    struct retro_game_geometry geometry {};
    geometry.base_width = width;
    geometry.base_height = height;
    geometry.max_width = declared_max_width;
    geometry.max_height = declared_max_height;
    geometry.aspect_ratio = static_cast<float>(width) / static_cast<float>(height);
    environ_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &geometry);
}

struct retro_rumble_interface rumble {};
// The frontend reads controllers' touchpads (RETRO_DEVICE_TOUCHPAD), asked at load
bool touchpads = false;

void Log(enum retro_log_level level, const char* fmt, ...) {
    char text[2048];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);
    if (log_cb) {
        log_cb(level, "[shadPS4] %s\n", text);
    } else {
        std::fprintf(stderr, "[shadPS4] %s\n", text);
    }
}

// The core's folder in the frontend's system directory, found when a game is loaded
std::string user_folder;

// One called shadPS4, from before, is renamed: only here, with no emulator running.
void FindUserFolder() {
    const char* dir = nullptr;
    char folder[Libretro::PATH_BYTES / 2];
    if (!environ_cb || !environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &dir)) {
        dir = nullptr;
    }
    switch (user_folder_find(folder, sizeof(folder), dir)) {
    case USER_FOLDER_RENAMED:
        Log(RETRO_LOG_INFO, "The folder " USER_FOLDER_OLD_NAME " is called %s now", folder);
        break;
    case USER_FOLDER_KEPT:
        Log(RETRO_LOG_WARN,
            "%s could not be renamed to " USER_FOLDER_NAME " (is a file in it open?): it is used "
            "as it is",
            folder);
        break;
    case USER_FOLDER_BOTH:
        Log(RETRO_LOG_WARN,
            "There is a folder " USER_FOLDER_OLD_NAME " from before beside %s: what is in it is "
            "not used",
            folder);
        break;
    default:
        break;
    }
    user_folder = folder;
}

std::string OptionValue(const char* key, const char* fallback) {
    struct retro_variable variable = {key, nullptr};
    if (environ_cb && environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &variable) && variable.value) {
        return variable.value;
    }
    return fallback;
}

std::filesystem::path Utf8Path(const std::string& text);

// ---- The Patch Manager: the game's patches as core options ----
//
// Once the game is known, the patches the core carries for its serial (src/resources/patches,
// common/patch_catalog.h) become core options of their own, an Enabled/Disabled switch each,
// in a last category, Patch Manager, which a game without any patches does not have. Those
// switched on go to the emulator when the game starts (SharedOptions::patches_on), which
// applies them as the executable is loaded: a change applies at the next start of the game.

// Large: kept off the stack. Its strings are what the options point at, kept until the next
// game's.
patch_catalog_t patch_catalog;
std::string patch_serial;
bool patch_catalog_built = false;
std::vector<retro_core_option_v2_definition> option_definitions;
std::vector<retro_core_option_v2_category> option_categories;
std::vector<std::string> patch_infos;
// A change of patches during play was told about
bool patch_change_told = false;

// The game's serial, as the emulator works it out: the title of the content ID in its
// param.sfo, or the title ID.
std::string EbootSerial(const std::string& eboot) {
  psf_t psf;
  psf_init(&psf);
  const auto path = Utf8Path(eboot).parent_path() / "sce_sys" / "param.sfo";
  std::string serial;
  if (psf_open_path(&psf, Common::FS::PathToUTF8String(path).c_str())) {
    const char *value;
    size_t length;
    if (psf_get_string(&psf, "CONTENT_ID", &value, &length) && length >= 16) {
      serial.assign(value + 7, 9);
    } else if (psf_get_string(&psf, "TITLE_ID", &value, &length)) {
      serial.assign(value, length);
    }
  }
  psf_free(&psf);
  return serial;
}

// The patch's description: its note's first paragraph, who made it and where it is from, the
// versions it is for
std::string PatchInfo(const patch_catalog_entry_t& entry) {
    std::string info;
    if (entry.note) {
        const std::string_view note = entry.note;
        info = std::string(note.substr(0, note.find("\n\n")));
        for (char& c : info) {
            if (c == '\n' || c == '\r' || c == '\t') {
                c = ' ';
            }
        }
        while (!info.empty() && info.back() == ' ') {
            info.pop_back();
        }
        if (!info.empty() && info.back() != '.' && info.back() != '!' && info.back() != ')') {
            info += '.';
        }
        if (!info.empty()) {
            info += ' ';
        }
    }
    info += '(';
    if (entry.author && *entry.author) {
        info += entry.author;
        info += ", ";
    }
    info += entry.repository;
    info += ") ";
    if (entry.versions[0]) {
        info += std::strchr(entry.versions, ',') ? "For versions " : "For version ";
        info += entry.versions;
        info += " of the game. ";
    }
    info += "Applies at the next start of the game.";
    return info;
}

// A group of patches (common/patch_catalog.h): one option, a value for each
// patch in it, or for each of its rates
struct PatchChoice {
  unsigned entry;
  // The rate, 0 for the display's own; kNoRate for a patch without rates
  unsigned rate;
  std::string value;
  std::string label;
};
constexpr unsigned kNoRate = ~0u;
struct PatchGroup {
  std::string name;
  char key[32];
  std::string info;
  bool has_note = false;
  // The group whose choice can pick this one's (MatchGroup), "" when none, and
  // the label of that choice: "Match " and its name
  std::string match_group;
  std::string match_label;
  std::vector<PatchChoice> choices;
};
std::vector<PatchGroup> patch_groups;

// A choice's label: the patch's Choice, %u its rate ("Match display" for the
// display's), or its name
std::string ChoiceLabel(const patch_catalog_entry_t &entry, unsigned rate) {
  const std::string choice =
      entry.choice && *entry.choice ? entry.choice : entry.name;
  const size_t at = choice.find("%u");
  if (rate == kNoRate || at == std::string::npos) {
    return choice;
  }
  if (rate == 0) {
    return "Match display";
  }
  return choice.substr(0, at) + std::to_string(rate) + choice.substr(at + 2);
}

// The groups of the catalog, in the order of their first patch, the core's own
// patches (ParaLLEl) first
void BuildPatchGroups() {
  patch_groups.clear();
  for (unsigned pass = 0; pass < 2; pass++)
    for (unsigned i = 0; i < patch_catalog.count; i++) {
      const patch_catalog_entry_t &entry = patch_catalog.entries[i];
      if (!entry.group || !*entry.group ||
          (std::strcmp(entry.repository, "ParaLLEl") == 0) != (pass == 0)) {
        continue;
      }
      PatchGroup *group = nullptr;
      for (PatchGroup &g : patch_groups) {
        if (g.name == entry.group) {
          group = &g;
        }
      }
      if (!group) {
        group = &patch_groups.emplace_back();
        group->name = entry.group;
        const std::string id = std::string("group:") + entry.group;
        patch_catalog_key(group->key, sizeof(group->key), patch_serial.c_str(),
                          id.c_str());
        group->info = "Choose one. ";
      }
      // A group's own description, from the first patch of it that gives one; else what
      // each patch says
      if (entry.group_note && *entry.group_note && !group->has_note) {
        group->info = entry.group_note;
        group->has_note = true;
      }
      if (entry.match_group && *entry.match_group && group->match_group.empty()) {
        group->match_group = entry.match_group;
        group->match_label = std::string("Match ") + entry.match_group;
      }
      const auto add = [&](unsigned rate) {
        // Room for "disabled", "match" and the terminator in the frontend's list
        if (group->choices.size() + 3 >= RETRO_NUM_CORE_OPTION_VALUES_MAX) {
          return;
        }
        PatchChoice &c = group->choices.emplace_back();
        c.entry = i;
        c.rate = rate;
        c.value = entry.name;
        if (rate != kNoRate) {
          c.value += '@';
          c.value += rate == 0 ? std::string("display") : std::to_string(rate);
        }
        c.label = ChoiceLabel(entry, rate);
      };
      if (entry.rates && *entry.rates) {
        std::vector<unsigned> rates;
        patch_catalog_each_rate(
            entry.rates,
            [](void *ctx, unsigned rate) {
              static_cast<std::vector<unsigned> *>(ctx)->push_back(rate);
            },
            &rates);
        for (const unsigned rate : rates) {
          add(rate);
        }
      } else {
        add(kNoRate);
      }
      if (!group->has_note) {
        group->info += PatchInfo(entry);
        group->info += ' ';
      }
    }
  for (PatchGroup &g : patch_groups) {
    while (!g.info.empty() && g.info.back() == ' ') {
      g.info.pop_back();
    }
    if (!g.match_group.empty()) {
      g.info += " " + g.match_label + ": the one made for the size " + g.match_group +
                " is set to (Game default: the game's own), none where none is.";
    }
  }
}

// The options of libretro_core_options.h, then the game's patches: one switch
// each, and one option for each group of them
void PublishCoreOptions() {
    option_definitions.clear();
    option_categories.clear();
    patch_infos.clear();
    for (const auto* def = option_defs_us; def->key; def++) {
        option_definitions.push_back(*def);
    }
    for (const auto* cat = option_cats_us; cat->key; cat++) {
        option_categories.push_back(*cat);
    }
    BuildPatchGroups();
    if (patch_catalog.count) {
        patch_infos.reserve(patch_catalog.count);
        for (const PatchGroup &group : patch_groups) {
          retro_core_option_v2_definition &def =
              option_definitions.emplace_back();
          def.key = group.key;
          def.desc = group.name.c_str();
          def.info = group.info.c_str();
          def.category_key = "patches";
          def.values[0] = {"disabled", "Game default"};
          size_t v = 1;
          if (!group.match_group.empty()) {
            def.values[v++] = {"match", group.match_label.c_str()};
          }
          for (size_t c = 0; c < group.choices.size(); c++) {
            def.values[v++] = {group.choices[c].value.c_str(),
                               group.choices[c].label.c_str()};
          }
          def.default_value = "disabled";
        }
        for (unsigned i = 0; i < patch_catalog.count; i++) {
            const patch_catalog_entry_t& entry = patch_catalog.entries[i];
            if (entry.group && *entry.group) {
              continue;
            }
            patch_infos.push_back(PatchInfo(entry));
            retro_core_option_v2_definition& def = option_definitions.emplace_back();
            def.key = entry.key;
            def.desc = entry.name;
            def.info = patch_infos.back().c_str();
            def.category_key = "patches";
            def.values[0] = {"disabled", nullptr};
            def.values[1] = {"enabled", nullptr};
            def.default_value = "disabled";
        }
        option_categories.push_back({"patches", "Patch Manager",
                                     "The game's patches, from the shadPS4 and "
                                     "GoldHEN patch repositories the core "
                                     "carries and the core's own. A change "
                                     "applies at the next start of the game "
                                     "(Restart)."});
    }
    option_definitions.emplace_back();
    option_categories.emplace_back();
    options_us.definitions = option_definitions.data();
    options_us.categories = option_categories.data();
    bool categories_supported = false;
    libretro_set_core_options(environ_cb, &categories_supported);
}

// The game's patches listed for @serial; the options again when they change
void SetUpPatchManager(const std::string& serial) {
    if (patch_catalog_built && serial == patch_serial) {
        return;
    }
    patch_catalog_free(&patch_catalog);
    patch_serial = serial.size() < sizeof(Libretro::SharedOptions::patch_serial) ? serial : "";
    if (!MemoryPatcher::BuildCatalog(patch_catalog, patch_serial.c_str())) {
        Log(RETRO_LOG_WARN, "Patch Manager: out of memory reading the patches");
    }
    patch_catalog_built = true;
    patch_change_told = false;
    if (!patch_serial.empty()) {
        Log(RETRO_LOG_INFO, "Patch Manager: %u patches for %s", patch_catalog.count,
            patch_serial.c_str());
    }
    PublishCoreOptions();
}

// The display's refresh rate, as the frontend gives it, in whole frames a
// second (1 to 1000); 60 when it does not say
unsigned DisplayRate() {
  float hz = 0.0f;
  if (!environ_cb ||
      !environ_cb(RETRO_ENVIRONMENT_GET_TARGET_REFRESH_RATE, &hz) ||
      !(hz >= 1.0f && hz <= 1000.0f)) {
    return 60;
  }
  return static_cast<unsigned>(hz + 0.5f);
}

// The patches switched on, as SharedOptions has them, and the frame rate one of
// them sets
void ReadPatchOptions(Libretro::SharedOptions& options) {
  options.frame_rate = 60;
  std::memset(options.patch_serial, 0, sizeof(options.patch_serial));
  std::memset(options.patches_on, 0, sizeof(options.patches_on));
  std::memcpy(options.patch_serial, patch_serial.data(), patch_serial.size());
  std::memset(options.patch_rates, 0, sizeof(options.patch_rates));
  for (unsigned i = 0; i < patch_catalog.count; i++) {
    const patch_catalog_entry_t &entry = patch_catalog.entries[i];
    if ((!entry.group || !*entry.group) &&
        OptionValue(entry.key, "disabled") == "enabled") {
      options.patches_on[i / 32] |= 1u << (i % 32);
    }
    }
    // A group: the patch of the choice, at its rate; Match: the patch whose
    // size is that of the other group's choice (patch_catalog_match)
    const auto chosen = [](const PatchGroup &group) -> int {
      const std::string value = OptionValue(group.key, "disabled");
      for (const PatchChoice &c : group.choices) {
        if (c.value == value) {
          return static_cast<int>(c.entry);
        }
      }
      return -1;
    };
    for (const PatchGroup &group : patch_groups) {
      const std::string value = OptionValue(group.key, "disabled");
      if (value == "match" && !group.match_group.empty()) {
        int size_of = -1;
        for (const PatchGroup &other : patch_groups) {
          if (other.name == group.match_group) {
            size_of = chosen(other);
          }
        }
        const int entry = patch_catalog_match(&patch_catalog, group.name.c_str(), size_of,
                                              group.match_group.c_str());
        if (entry >= 0) {
          options.patches_on[entry / 32] |= 1u << (entry % 32);
        }
        continue;
      }
      for (const PatchChoice &c : group.choices) {
        if (c.value != value) {
          continue;
        }
        options.patches_on[c.entry / 32] |= 1u << (c.entry % 32);
        if (c.rate != kNoRate) {
          const unsigned rate = c.rate == 0 ? DisplayRate() : c.rate;
          options.patch_rates[c.entry] = static_cast<std::uint16_t>(rate);
          // The frontend at the game's rate, from 47 frames a second (the most
          // sound the mix takes a frame) to 1000
          if (patch_catalog.entries[c.entry].frame_rate) {
            options.frame_rate = std::clamp(rate, 47u, 1000u);
          }
        }
        break;
      }
    }
    // A patch that needs more memory than a console's gets it (ExtraMemory): the Extra
    // Memory option is raised to the most any patch switched on asks for
    for (unsigned i = 0; i < patch_catalog.count; i++) {
      if (options.patches_on[i / 32] & (1u << (i % 32))) {
        options.extra_dmem_mbytes = std::max<std::int32_t>(
            options.extra_dmem_mbytes,
            static_cast<std::int32_t>(patch_catalog.entries[i].extra_memory));
      }
    }
}

// The sticks' dead zone, in libretro's units (0..0x7fff); read where the sticks are, here
long stick_dead_zone = 0;

void ReadCoreOptions(Libretro::SharedOptions& options) {
    const auto enabled = [](const char* key, const char* fallback) -> uint32_t {
        return OptionValue(key, fallback) == "enabled" ? 1 : 0;
    };
    stick_dead_zone =
        std::clamp(std::atoi(OptionValue("shadps4_stick_dead_zone", "15").c_str()), 0, 30) *
        0x7fffL / 100;
    options.neo_mode = enabled("shadps4_neo_mode", "disabled");
    options.circle_enter = OptionValue("shadps4_confirm_button", "cross") == "circle" ? 1 : 0;
    options.network = enabled("shadps4_network", "disabled");
    options.show_splash = enabled("shadps4_show_splash", "disabled");

    // Resolution: the picture handed over at that size and, where it is below the game's
    // own, the game rendered at it too (the emulator works out how much smaller)
    options.width = kWidth;
    options.height = kHeight;
    options.render_width = 0;
    options.follow_game_size = 1;
    unsigned width = 0;
    unsigned height = 0;
    const std::string resolution = OptionValue("shadps4_game_resolution", "default");
    if (std::sscanf(resolution.c_str(), "%ux%u", &width, &height) == 2 && width >= 320 &&
        width <= Libretro::MAX_WIDTH && height >= 180 && height <= Libretro::MAX_HEIGHT) {
        options.width = width;
        options.height = height;
        options.render_width = width;
        options.follow_game_size = 0;
    }

    options.vblank_frequency =
        static_cast<uint32_t>(std::atoi(OptionValue("shadps4_vblank_frequency", "60").c_str()));
    const std::string readbacks = OptionValue("shadps4_readbacks", "disabled");
    options.readbacks = readbacks == "precise" ? 2 : readbacks == "relaxed" ? 1 : 0;
    const std::string readback_import =
        OptionValue("shadps4_readback_import", "on_use");
    options.readback_import = readback_import == "at_map"     ? 2
                              : readback_import == "disabled" ? 0
                                                              : 1;
    options.direct_memory_access = enabled("shadps4_direct_memory_access", "disabled");
    options.red_zone = enabled("shadps4_red_zone", "disabled");
    options.show_fps = enabled("shadps4_show_fps", "disabled");
    options.vertex_capture = enabled("shadps4_vertex_capture", "disabled");
    options.frame_notes = enabled("shadps4_frame_notes", "disabled");
    options.occlusion_visible = OptionValue("shadps4_occlusion_queries", "gpu") == "visible" ? 1 : 0;
    options.gpu_wait_spin = OptionValue("shadps4_gpu_waits", "wait") == "spin" ? 1 : 0;
    options.volume = std::clamp(std::atoi(OptionValue("shadps4_volume", "100").c_str()), 0, 500);
    options.pads = static_cast<uint32_t>(std::clamp(
        std::atoi(OptionValue("shadps4_controllers", "1").c_str()), 1,
        static_cast<int>(Libretro::MAX_PADS)));

    options.console_language =
        std::clamp(std::atoi(OptionValue("shadps4_console_language", "1").c_str()), 0, 30);
    options.dev_kit = enabled("shadps4_dev_kit", "disabled");
    options.extra_dmem_mbytes =
        std::clamp(std::atoi(OptionValue("shadps4_extra_memory", "0").c_str()), 0, 20000);
    options.readback_linear_images = enabled("shadps4_readback_linear_images", "disabled");
    options.shader_cache = enabled("shadps4_shader_cache", "disabled");
    options.dump_shaders = enabled("shadps4_dump_shaders", "disabled");
    options.sample_positions = enabled("shadps4_game_sample_positions", "disabled");
    options.copy_gpu_buffers = enabled("shadps4_copy_gpu_buffers", "enabled");
    options.draw_pipe = enabled("shadps4_draw_pipe", "disabled");
    options.async_shaders = OptionValue("shadps4_shader_compilation", "async") != "wait" ? 1 : 0;
    options.audio_float = (audio_multi_int16_cb ? audio_multi_float_cb != nullptr
                                                : audio_batch_float_cb != nullptr)
                              ? 1
                              : 0;
    options.audio_channels = audio_multi_int16_cb ? 8 : 2;
    options.hdr_output = hdr_output ? 1 : 0;
    options.hdr_paper_white = hdr_paper_white;
    options.hdr_max_nits = hdr_max_nits;
    options.hdr_min_nits = hdr_min_nits;
    // The picture is handed over on the GPU wherever the frontend gives a Vulkan context
    options.gpu_frames = 1;
    options.gpu_socket = -1;
    options.trophy_popup = enabled("shadps4_trophy_notifications", "enabled");
    const std::string side = OptionValue("shadps4_trophy_position", "right");
    options.trophy_side = side == "left" ? 0 : side == "top" ? 2 : side == "bottom" ? 3 : 1;
    options.trophy_seconds = static_cast<uint32_t>(
        std::clamp(std::atoi(OptionValue("shadps4_trophy_duration", "6").c_str()), 1, 10));
    options.log_enable = enabled("shadps4_log", "enabled");
    options.log_separate = enabled("shadps4_log_separate", "disabled");
    options.log_sync = enabled("shadps4_log_sync", "enabled");
    ReadPatchOptions(options);
    // A frame rate patch's rate is the console's vblanks too: one each frame,
    // whatever the VBlank Frequency option says
    if (options.frame_rate != 60) {
      options.vblank_frequency = options.frame_rate;
    }
}

void Notify(const char* text) {
    struct retro_message_ext message {};
    message.msg = text;
    message.duration = 6000;
    message.priority = 3;
    message.level = RETRO_LOG_ERROR;
    message.target = RETRO_MESSAGE_TARGET_ALL;
    message.type = RETRO_MESSAGE_TYPE_NOTIFICATION;
    message.progress = -1;
    unsigned version = 0;
    if (environ_cb(RETRO_ENVIRONMENT_GET_MESSAGE_INTERFACE_VERSION, &version) && version >= 1) {
        environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE_EXT, &message);
    } else {
        struct retro_message old = {text, 360};
        environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &old);
    }
    Log(RETRO_LOG_ERROR, "%s", text);
}

// A message with a progress bar, where the frontend draws one.
void NotifyProgress(const char* text, int percent) {
    struct retro_message_ext message {};
    message.msg = text;
    message.duration = 3000;
    message.priority = 2;
    message.level = RETRO_LOG_INFO;
    message.target = RETRO_MESSAGE_TARGET_ALL;
    message.type = RETRO_MESSAGE_TYPE_PROGRESS;
    message.progress = static_cast<int8_t>(percent);
    unsigned version = 0;
    if (environ_cb(RETRO_ENVIRONMENT_GET_MESSAGE_INTERFACE_VERSION, &version) && version >= 1) {
        environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE_EXT, &message);
    } else {
        struct retro_message old = {text, 180};
        environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &old);
    }
}

// The frontend's paths are UTF-8.
std::filesystem::path Utf8Path(const std::string& text) {
    return std::filesystem::path(
        std::u8string_view(reinterpret_cast<const char8_t*>(text.data()), text.size()));
}

std::string Utf8String(const std::filesystem::path& path) {
    const std::u8string text = path.u8string();
    return std::string(reinterpret_cast<const char*>(text.data()), text.size());
}

bool IsPkgPath(const std::string& path) {
    const auto dot = path.find_last_of('.');
    if (dot == std::string::npos) {
        return false;
    }
    std::string extension = path.substr(dot);
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return extension == ".pkg";
}

// PKG Content's Install, on a thread of its own: extracting a game takes minutes, and the
// frontend's thread must not wait on it. retro_run starts the game once it is done. The two
// threads share nothing but this, through the atomics: what the worker writes before it sets
// done, the frontend's thread reads after it sees it set.
struct PkgInstallJob {
    sthread_t* thread = nullptr;
    std::string game;
    std::string user_dir;
    std::string title_id;
    std::string update;
    std::string addcont;
    // Written by the worker
    std::string boot;
    std::string error;
    retro_atomic_int_t percent{0};
    retro_atomic_int_t cancel{0};
    retro_atomic_int_t succeeded{0};
    retro_atomic_int_t done{0};
    // Read by the frontend's thread only
    int told_percent = -1;
};
PkgInstallJob* pkg_install = nullptr;

// The core option PKG Content's Install: a PKG's files extracted into dir. A dir that holds
// the same PKG already (by its marker file) is kept as it is; one that holds another is
// replaced.
bool InstallPkg(PkgInstallJob& job, const std::filesystem::path& pkg,
                const std::filesystem::path& dir, const std::string& user_dir) {
    std::error_code ec;
    const auto marker = dir / ".libretro_pkg";
    const std::string stamp = Utf8String(pkg.filename()) + "\n" +
                              std::to_string(Common::FS::FileSize(pkg)) + "\n";
    if (filestream_matches_buf(Utf8String(marker).c_str(), stamp.data(), stamp.size())) {
        Log(RETRO_LOG_INFO, "%s is installed in %s", Utf8String(pkg).c_str(),
            Utf8String(dir).c_str());
        return true;
    }

    Libretro::PkgReader reader;
    std::string error;
    if (!reader.Open(pkg, Libretro::PkgKeysFile(Utf8Path(user_dir)), error)) {
        job.error = "ParaLLEl PS4: the PKG cannot be read: " + error;
        return false;
    }
    const auto files = reader.Files();
    u64 total = 0;
    for (const auto& rel : files) {
        total += reader.Find(rel)->size;
    }
    Common::FS::CreateDirectories(dir.parent_path());
    const s64 space = Common::FS::FreeSpace(dir.parent_path());
    if (space >= 0 && static_cast<u64>(space) < total) {
        job.error = "ParaLLEl PS4: installing " + Utf8String(pkg.filename()) + " needs " +
                    std::to_string(total >> 20) + " MiB, and there are " +
                    std::to_string(space >> 20) + " MiB free";
        return false;
    }

    Log(RETRO_LOG_INFO, "Installing %s into %s: %zu files, %llu MiB", Utf8String(pkg).c_str(),
        Utf8String(dir).c_str(), files.size(), static_cast<unsigned long long>(total >> 20));
    Common::FS::RemoveAll(dir);
    std::vector<u8> buffer(4 << 20);
    u64 done = 0;
    int told = 0;
    for (const auto& rel : files) {
        const auto* node = reader.Find(rel);
        const auto target = dir / Utf8Path(rel);
        Common::FS::CreateDirectories(target.parent_path());
        // Written front to back once, with no stdio buffer between
        const Common::FS::IOFile out(target, Common::FS::FileAccessMode::Create,
                                     Common::FS::FileHint::Sequential);
        bool written = out.IsOpen();
        for (u64 at = 0; written && at < node->size;) {
            if (retro_atomic_load_relaxed_int(&job.cancel) != 0) {
                job.error = "ParaLLEl PS4: the install was stopped";
                return false;
            }
            const u64 read = reader.Read(*node, at, buffer.size(), buffer.data());
            if (read == 0) {
                written = false;
                break;
            }
            written = out.WriteRaw<u8>(buffer.data(), read) == read;
            at += read;
            done += read;
        }
        if (!written) {
            job.error = "ParaLLEl PS4: " + Utf8String(target) + " could not be written";
            return false;
        }
        if (total) {
            retro_atomic_store_relaxed_int(&job.percent, static_cast<int>(done * 100 / total));
        }
        if (total && done * 10 / total > static_cast<u64>(told)) {
            told = static_cast<int>(done * 10 / total);
            Log(RETRO_LOG_INFO, "Installing: %d %%", told * 10);
        }
    }
    filestream_write_file(Utf8String(marker).c_str(), stamp.data(), static_cast<s64>(stamp.size()));
    return true;
}

// Install mode: the game into games/<title ID>, its update into games/<title ID>-UPDATE and
// each additional content into addcont/<title ID>/<entitlement label>, the folders the
// emulator looks in; boot is then the installed eboot.bin.
bool InstallPkgContent(PkgInstallJob& job) {
    const std::string& game = job.game;
    const std::string& user_dir = job.user_dir;
    const std::string& title_id = job.title_id;
    const std::string& update = job.update;
    const std::string& addcont = job.addcont;
    std::string& boot = job.boot;
    const auto user = Utf8Path(user_dir);
    const auto game_dir = user / "games" / Utf8Path(title_id);
    const auto update_dir = user / "games" / Utf8Path(title_id + "-UPDATE");
    if (!InstallPkg(job, Utf8Path(game), game_dir, user_dir)) {
        return false;
    }
    std::error_code ec;
    if (!update.empty()) {
        if (!InstallPkg(job, Utf8Path(update), update_dir, user_dir)) {
            return false;
        }
    } else if (Common::FS::Exists(update_dir / ".libretro_pkg")) {
        // An update this core installed whose PKG is gone.
        Log(RETRO_LOG_INFO, "The update's PKG is gone: %s removed", Utf8String(update_dir).c_str());
        Common::FS::RemoveAll(update_dir);
    }
    for (std::string_view paths{addcont}; !paths.empty();) {
        const auto end = paths.find('\n');
        const std::string path{paths.substr(0, end)};
        paths = end == std::string_view::npos ? std::string_view{} : paths.substr(end + 1);
        Libretro::PkgSummary summary;
        std::string error;
        if (path.empty() || !Libretro::ReadPkgSummary(Utf8Path(path), summary, error)) {
            continue;
        }
        // The content ID is UPxxxx-CUSAxxxxx_xx-<entitlement label>.
        const auto dash = summary.content_id.find_last_of('-');
        if (dash == std::string::npos || dash + 1 >= summary.content_id.size()) {
            continue;
        }
        const auto label = summary.content_id.substr(dash + 1);
        if (!InstallPkg(job, Utf8Path(path),
                        user / "addcont" / Utf8Path(title_id) / Utf8Path(label), user_dir)) {
            return false;
        }
    }
    boot = Utf8String(game_dir / "eboot.bin");
    if (boot.size() >= Libretro::PATH_BYTES) {
        job.error = "ParaLLEl PS4: the installed game's path is too long";
        return false;
    }
    return true;
}

void PkgInstallThread(void* data) {
    auto& job = *static_cast<PkgInstallJob*>(data);
    retro_atomic_store_relaxed_int(&job.succeeded, InstallPkgContent(job));
    retro_atomic_store_release_int(&job.done, 1);
}

// Stops an install, waiting at most for the block being written.
void StopPkgInstall() {
    if (!pkg_install) {
        return;
    }
    retro_atomic_store_relaxed_int(&pkg_install->cancel, 1);
    sthread_join(pkg_install->thread);
    delete pkg_install;
    pkg_install = nullptr;
}

// A game run from its PKG: the keys are there, the PKG is a game's, and its update (the
// highest version) and additional content are the PKGs of the same title beside it.
bool FindPkgContent(const std::string& game, const std::string& user_dir, std::string& title_id,
                    std::string& update, std::string& addcont) {
    Libretro::PkgKeys keys;
    std::string error;
    if (!Libretro::LoadPkgKeys(Libretro::PkgKeysFile(Utf8Path(user_dir)), keys,
                               error)) {
        Notify(("ParaLLEl PS4: " + error).c_str());
        return false;
    }
    const std::filesystem::path game_path = Utf8Path(game);
    Libretro::PkgSummary summary;
    if (!Libretro::ReadPkgSummary(game_path, summary, error)) {
        Notify(("ParaLLEl PS4: the PKG cannot be read: " + error).c_str());
        return false;
    }
    if (summary.category == "gp" || summary.category == "ac") {
        Notify("ParaLLEl PS4: this PKG is an update or additional content; load the game's PKG, the "
               "others are taken from beside it");
        return false;
    }
    Log(RETRO_LOG_INFO, "PKG %s: %s, version %s", game.c_str(), summary.title_id.c_str(),
        summary.app_ver.c_str());
    title_id = summary.title_id;

    std::string update_version;
    const auto game_dir = game_path.parent_path();
    Common::FS::ForEachEntry(game_dir, [&](std::string_view name, bool is_dir) {
        const auto entry = game_dir / Utf8Path(std::string{name});
        const std::string path = Utf8String(entry);
        if (is_dir || !IsPkgPath(path) || entry == game_path) {
            return;
        }
        Libretro::PkgSummary other;
        if (!Libretro::ReadPkgSummary(entry, other, error) ||
            other.title_id != summary.title_id) {
            return;
        }
        if (other.category == "gp" && (update.empty() || other.app_ver > update_version)) {
            update = path;
            update_version = other.app_ver;
        } else if (other.category == "ac") {
            if (addcont.size() + path.size() + 1 < Libretro::ADDCONT_BYTES) {
                addcont += path + "\n";
                Log(RETRO_LOG_INFO, "Additional content %s", path.c_str());
            } else {
                Log(RETRO_LOG_WARN, "Too many additional contents: %s left out", path.c_str());
            }
        }
    });
    if (!update.empty()) {
        if (update.size() >= Libretro::PATH_BYTES) {
            Log(RETRO_LOG_WARN, "The update's path is too long: %s left out", update.c_str());
            update.clear();
        } else {
            Log(RETRO_LOG_INFO, "Update %s, version %s", update.c_str(), update_version.c_str());
        }
    }
    return true;
}

// ---- The shared memory and the emulator's process, per platform ----

#ifdef _WIN32

std::wstring ModulePath() {
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&retro_api_version), &module)) {
        return {};
    }
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    path.resize(length);
    return path;
}

bool CreateShared(std::string& argument) {
    static unsigned counter = 0;
    char name[96];
    std::snprintf(name, sizeof(name), "Local\\parallel_ps4_libretro_%lu_%u",
                  static_cast<unsigned long>(GetCurrentProcessId()), ++counter);
    const ULONGLONG size = Libretro::SHARED_BYTES;
    shared_mapping =
        CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                           static_cast<DWORD>(size >> 32), static_cast<DWORD>(size), name);
    if (!shared_mapping) {
        return false;
    }
    shared = static_cast<SharedState*>(
        MapViewOfFile(shared_mapping, FILE_MAP_ALL_ACCESS, 0, 0, Libretro::SHARED_BYTES));
    argument = name;
    return shared != nullptr;
}

void DestroyShared() {
    wakes.Detach();
    if (shared) {
        UnmapViewOfFile(shared);
        shared = nullptr;
    }
    if (shared_mapping) {
        CloseHandle(shared_mapping);
        shared_mapping = nullptr;
    }
}

bool StartEmulator(const std::string& argument) {
    const std::wstring module = ModulePath();
    if (module.empty()) {
        Log(RETRO_LOG_ERROR, "The core's own path could not be found");
        return false;
    }
    std::wstring rundll(MAX_PATH, L'\0');
    rundll.resize(GetSystemDirectoryW(rundll.data(), MAX_PATH));
    rundll += L"\\rundll32.exe";

    std::wstring command = L"\"" + rundll + L"\" \"" + module + L"\",retro_host_main ";
    command.append(argument.begin(), argument.end());

    // Ended with the frontend, however the frontend ends.
    emulator_job = CreateJobObjectW(nullptr, nullptr);
    if (emulator_job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(emulator_job, JobObjectExtendedLimitInformation, &limits,
                                sizeof(limits));
    }

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(rundll.c_str(), command.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &startup,
                        &process)) {
        Log(RETRO_LOG_ERROR, "rundll32 could not be started (error %lu)",
            static_cast<unsigned long>(GetLastError()));
        return false;
    }
    if (emulator_job) {
        AssignProcessToJobObject(emulator_job, process.hProcess);
    }
    ResumeThread(process.hThread);
    CloseHandle(process.hThread);
    emulator_process = process.hProcess;
    return true;
}

// Whether the emulator's process has ended, with what, and whether it was killed rather than
// ended by itself. An unhandled exception leaves the status of the exception behind, which has
// one of the two top severity bits set; a status a program exits with is a small number.
bool EmulatorEnded(int& code, bool& crashed) {
    if (!emulator_process || WaitForSingleObject(emulator_process, 0) != WAIT_OBJECT_0) {
        return false;
    }
    DWORD exit_code = 0;
    GetExitCodeProcess(emulator_process, &exit_code);
    crashed = (exit_code >> 30) >= 2;
    code = static_cast<int>(exit_code);
    return true;
}

void StopEmulator() {
    if (emulator_process) {
        // It ends itself on the quit flag; what has not within three seconds is ended.
        if (WaitForSingleObject(emulator_process, 3000) != WAIT_OBJECT_0) {
            TerminateProcess(emulator_process, 1);
            WaitForSingleObject(emulator_process, 2000);
        }
        CloseHandle(emulator_process);
        emulator_process = nullptr;
    }
    if (emulator_job) {
        CloseHandle(emulator_job);
        emulator_job = nullptr;
    }
}

#else

std::string ModulePath() {
    Dl_info info{};
    if (!dladdr(reinterpret_cast<void*>(&retro_api_version), &info) || !info.dli_fname) {
        return {};
    }
    char resolved[PATH_MAX];
    if (realpath(info.dli_fname, resolved)) {
        return resolved;
    }
    return info.dli_fname;
}

bool CreateShared(std::string& argument) {
    // Without MFD_CLOEXEC: the emulator's process inherits the descriptor.
    shared_fd = memfd_create("parallel_ps4_libretro_shared", 0);
    if (shared_fd < 0 || ftruncate(shared_fd, static_cast<off_t>(Libretro::SHARED_BYTES)) != 0) {
        return false;
    }
    void* view = mmap(nullptr, Libretro::SHARED_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED,
                      shared_fd, 0);
    if (view == MAP_FAILED) {
        return false;
    }
    shared = static_cast<SharedState*>(view);
    argument = std::to_string(shared_fd);
    return true;
}

void DestroyShared() {
    wakes.Detach();
    if (shared) {
        munmap(shared, Libretro::SHARED_BYTES);
        shared = nullptr;
    }
    if (shared_fd >= 0) {
        close(shared_fd);
        shared_fd = -1;
    }
}

// The launcher as a file in memory, opened only for reading - a file open for writing cannot
// be run.
int LauncherDescriptor() {
    const int fd = memfd_create("parallel_ps4_libretro_host", 0);
    if (fd < 0) {
        return -1;
    }
    unsigned long done = 0;
    while (done < g_libretro_host_size) {
        const ssize_t wrote = write(fd, g_libretro_host + done, g_libretro_host_size - done);
        if (wrote <= 0) {
            close(fd);
            return -1;
        }
        done += static_cast<unsigned long>(wrote);
    }
    fchmod(fd, 0700);
    char path[64];
    std::snprintf(path, sizeof(path), "/proc/self/fd/%d", fd);
    const int read_only = open(path, O_RDONLY);
    close(fd);
    return read_only;
}

// With the FEXCore backend the aarch64 emulator runs the game's code itself, in a process of
// this core's own kind as on x86-64
#if defined(__aarch64__) && !defined(SHADPS4_ENABLE_FEX_GUEST_CPU)
#ifdef LIBRETRO_X86_64_PARTS
// box64 and the x86-64 build of the core, carried in this one (Makefile.common)
extern "C" const unsigned char g_part_box64[], g_part_box64_end[];
extern "C" const unsigned char g_part_parallel_ps4_libretro_host[], g_part_parallel_ps4_libretro_host_end[];
extern "C" const unsigned char g_part_parallel_ps4_libretro_so[], g_part_parallel_ps4_libretro_so_end[];
#endif

// Writes what the core carries into dir, unless the files there are from this very build,
// as the "build" file there says. Each is written beside its place and moved into it.
bool WriteParts(const std::string& dir) {
#ifdef LIBRETRO_X86_64_PARTS
    const std::string stamp = dir + "build";
    if (filestream_matches_buf(stamp.c_str(), Common::g_scm_rev, std::strlen(Common::g_scm_rev))) {
        return true;
    }
    mkdir(dir.c_str(), 0755);
    static const struct {
        const char* name;
        const unsigned char* begin;
        const unsigned char* end;
    } parts[] = {
        {"box64", g_part_box64, g_part_box64_end},
        {"parallel_ps4_libretro_host", g_part_parallel_ps4_libretro_host, g_part_parallel_ps4_libretro_host_end},
        {"parallel_ps4_libretro.so", g_part_parallel_ps4_libretro_so, g_part_parallel_ps4_libretro_so_end},
    };
    for (const auto& part : parts) {
        const std::string path = dir + part.name;
        const std::string temporary = path + ".new";
        // Straight from where the core carries it
        // A staging file: one that fails part way is removed, not left for the rename
        const bool written = filestream_write_file_staged(
            temporary.c_str(), part.begin, static_cast<s64>(part.end - part.begin));
        if (!written || chmod(temporary.c_str(), 0755) != 0 ||
            filestream_rename(temporary.c_str(), path.c_str()) != 0) {
            Log(RETRO_LOG_ERROR, "%s could not be written: %s", path.c_str(), std::strerror(errno));
            filestream_delete(temporary.c_str());
            return false;
        }
    }
    if (!filestream_write_file(stamp.c_str(), Common::g_scm_rev,
                               static_cast<s64>(std::strlen(Common::g_scm_rev)))) {
        Log(RETRO_LOG_ERROR, "%s could not be written", stamp.c_str());
        return false;
    }
    Log(RETRO_LOG_INFO, "box64 and the x86-64 emulator written to %s", dir.c_str());
    return true;
#else
    Log(RETRO_LOG_ERROR, "This aarch64 build carries no x86-64 emulator: it was built "
                         "without LIBRETRO_X86_64_PARTS");
    return false;
#endif
}

// On an ARM machine the emulator cannot run in a process of this core's own kind: it runs the
// game's x86-64 code on the CPU. Its process is the x86-64 build of the core instead, started
// through box64, which translates it; the two halves trade through the same shared memory.
// The core carries both and writes them into the frontend's system directory, in
// parallel-ps4/x86_64/, as an executable has to be a file there to be started.
bool StartEmulator(const std::string& argument) {
    const std::string dir = user_folder + "/x86_64/";
    if (!WriteParts(dir)) {
        return false;
    }
    std::string box64 = dir + "box64";
    std::string launcher = dir + "parallel_ps4_libretro_host";
    std::string module = dir + "parallel_ps4_libretro.so";

    // The frontend's environment. With Exact CPU Flags box64 computes the flags exactly
    // (SAFEFLAGS=2): with its faster default Sonic Mania's music, which the game decodes
    // itself, stayed silent while its sound effects played. Costs some speed.
    std::vector<std::string> variables;
    for (char** variable = environ; variable && *variable; ++variable) {
        if (std::strncmp(*variable, "BOX64_DYNAREC_SAFEFLAGS=", 24) != 0) {
            variables.emplace_back(*variable);
        }
    }
    if (OptionValue("shadps4_exact_flags", "enabled") == "enabled") {
        variables.emplace_back("BOX64_DYNAREC_SAFEFLAGS=2");
    }
    std::vector<char*> environment;
    for (std::string& variable : variables) {
        environment.push_back(variable.data());
    }
    environment.push_back(nullptr);

    std::string shared_argument = argument;
    char* const arguments[] = {box64.data(), launcher.data(), module.data(),
                               shared_argument.data(), nullptr};
    pid_t pid = -1;
    const int result =
        posix_spawn(&pid, box64.c_str(), nullptr, nullptr, arguments, environment.data());
    if (result != 0) {
        Log(RETRO_LOG_ERROR, "box64 could not be started: %s", std::strerror(result));
        return false;
    }
    Log(RETRO_LOG_INFO, "The emulator runs as an x86-64 process through %s", box64.c_str());
    emulator_pid = pid;
    return true;
}
#else
bool StartEmulator(const std::string& argument) {
    const std::string module = ModulePath();
    if (module.empty()) {
        Log(RETRO_LOG_ERROR, "The core's own path could not be found");
        return false;
    }
    const int launcher = LauncherDescriptor();
    if (launcher < 0) {
        Log(RETRO_LOG_ERROR, "The launcher could not be put in memory: %s", std::strerror(errno));
        return false;
    }
    char launcher_path[64];
    std::snprintf(launcher_path, sizeof(launcher_path), "/proc/self/fd/%d", launcher);

    std::string name = "parallel_ps4_libretro_host";
    std::string module_argument = module;
    std::string shared_argument = argument;
    char* const arguments[] = {name.data(), module_argument.data(), shared_argument.data(),
                               nullptr};
    pid_t pid = -1;
    const int result = posix_spawn(&pid, launcher_path, nullptr, nullptr, arguments, environ);
    close(launcher);
    if (result != 0) {
        Log(RETRO_LOG_ERROR, "The launcher could not be started: %s", std::strerror(result));
        return false;
    }
    emulator_pid = pid;
    return true;
}
#endif

// Whether the emulator's process has ended, with what, and whether it was killed rather than
// ended by itself: a process that ends by itself leaves the status it exited with, one that is
// killed leaves the signal that killed it.
bool EmulatorEnded(int& code, bool& crashed) {
    if (emulator_pid <= 0) {
        return false;
    }
    int status = 0;
    if (waitpid(emulator_pid, &status, WNOHANG) != emulator_pid) {
        return false;
    }
    crashed = !WIFEXITED(status);
    code = crashed ? WTERMSIG(status) : WEXITSTATUS(status);
    emulator_pid = -1;
    return true;
}

void StopEmulator() {
    if (emulator_pid <= 0) {
        return;
    }
    // It ends itself on the quit flag; what has not within three seconds is ended. Waited
    // on through a descriptor for the process (Linux 5.3), which is readable once it has
    // ended, so unloading returns the moment it does; without one, looked at every 10 ms.
    int status = 0;
#ifdef SYS_pidfd_open
    const int process = static_cast<int>(syscall(SYS_pidfd_open, emulator_pid, 0));
#else
    const int process = -1;
#endif
    if (process >= 0) {
        pollfd ended{process, POLLIN, 0};
        int ready;
        while ((ready = poll(&ended, 1, 3000)) < 0 && errno == EINTR) {
        }
        close(process);
        if (ready > 0 && waitpid(emulator_pid, &status, 0) == emulator_pid) {
            emulator_pid = -1;
            return;
        }
    } else {
        for (int i = 0; i < 300; ++i) {
            if (waitpid(emulator_pid, &status, WNOHANG) == emulator_pid) {
                emulator_pid = -1;
                return;
            }
            usleep(10 * 1000);
        }
    }
    kill(emulator_pid, SIGKILL);
    waitpid(emulator_pid, &status, 0);
    emulator_pid = -1;
}

#endif

// ---- The frontend's side of the shared memory ----

// What the frontend's temporal upscaler wants of the frames to come, asked each
// frame and passed to the emulator when it is other than the emulator was last
// told. The emulator reads it without waiting (SharedState::upscaler_serial).
bool GpuUploads();
void PollUpscaler() {
    static SharedState* told = nullptr;
    static gpu_upscaler_request_t passed;
    gpu_upscaler_request_t request;
    // Read every frame, as the interface asks, whatever becomes of the answer
    (void)gpu_upscaler_poll(&request);
    if (!shared) {
        return;
    }
    // Passed on only to an emulator whose renderer feeds an upscaler (upscaler_ready), and
    // while its images reach the frontend: an uploaded frame has nothing beside its picture
    if (retro_atomic_load_seq_cst_int(&shared->upscaler_ready) == 0 || GpuUploads()) {
        std::memset(&request, 0, sizeof(request));
    }
    const bool first = told != shared;
    if (!first && std::memcmp(&request, &passed, sizeof(request)) == 0) {
        return;
    }
    const bool changed = !first || request.active != 0;
    told = shared;
    passed = request;
    (void)retro_atomic_fetch_add_seq_cst_int(&shared->upscaler_serial, 1);
    shared->upscaler.active = request.active;
    shared->upscaler.output_width = request.output_width;
    shared->upscaler.output_height = request.output_height;
    shared->upscaler.render_width = request.render_width;
    shared->upscaler.render_height = request.render_height;
    shared->upscaler.min_render_width = request.min_render_width;
    shared->upscaler.min_render_height = request.min_render_height;
    shared->upscaler.max_render_width = request.max_render_width;
    shared->upscaler.max_render_height = request.max_render_height;
    shared->upscaler.mip_bias = request.mip_bias;
    (void)retro_atomic_fetch_add_seq_cst_int(&shared->upscaler_serial, 1);
    if (!changed) {
        return;
    }
    if (request.active) {
        Log(RETRO_LOG_INFO,
            "The frontend's upscaler asks for frames of %ux%u and makes %ux%u of them (it "
            "takes %ux%u to %ux%u)",
            request.render_width, request.render_height, request.output_width,
            request.output_height, request.min_render_width, request.min_render_height,
            request.max_render_width, request.max_render_height);
    } else {
        Log(RETRO_LOG_INFO, "The frontend's upscaler asks for nothing");
    }
}

void SendInput() {
    using Libraries::Pad::OrbisPadButtonDataOffset;

    if (!input_state_cb) {
        return;
    }
    static const struct {
        unsigned id;
        OrbisPadButtonDataOffset button;
    } buttons[] = {
        {RETRO_DEVICE_ID_JOYPAD_B, OrbisPadButtonDataOffset::Cross},
        {RETRO_DEVICE_ID_JOYPAD_A, OrbisPadButtonDataOffset::Circle},
        {RETRO_DEVICE_ID_JOYPAD_Y, OrbisPadButtonDataOffset::Square},
        {RETRO_DEVICE_ID_JOYPAD_X, OrbisPadButtonDataOffset::Triangle},
        {RETRO_DEVICE_ID_JOYPAD_UP, OrbisPadButtonDataOffset::Up},
        {RETRO_DEVICE_ID_JOYPAD_DOWN, OrbisPadButtonDataOffset::Down},
        {RETRO_DEVICE_ID_JOYPAD_LEFT, OrbisPadButtonDataOffset::Left},
        {RETRO_DEVICE_ID_JOYPAD_RIGHT, OrbisPadButtonDataOffset::Right},
        {RETRO_DEVICE_ID_JOYPAD_L, OrbisPadButtonDataOffset::L1},
        {RETRO_DEVICE_ID_JOYPAD_R, OrbisPadButtonDataOffset::R1},
        {RETRO_DEVICE_ID_JOYPAD_L2, OrbisPadButtonDataOffset::L2},
        {RETRO_DEVICE_ID_JOYPAD_R2, OrbisPadButtonDataOffset::R2},
        {RETRO_DEVICE_ID_JOYPAD_L3, OrbisPadButtonDataOffset::L3},
        {RETRO_DEVICE_ID_JOYPAD_R3, OrbisPadButtonDataOffset::R3},
        {RETRO_DEVICE_ID_JOYPAD_START, OrbisPadButtonDataOffset::Options},
        {RETRO_DEVICE_ID_JOYPAD_SELECT, OrbisPadButtonDataOffset::TouchPad},
    };
    // The emulator is woken only when something changed
    bool changed = false;
    const auto put = [&changed](retro_atomic_int_t& at, uint32_t value) {
        if (static_cast<uint32_t>(retro_atomic_load_relaxed_int(&at)) != value) {
            retro_atomic_store_release_int(&at, value);
            changed = true;
        }
    };
    for (unsigned pad = 0; pad < shared->options.pads && pad < Libretro::MAX_PADS; ++pad) {
        uint32_t held = 0;
        for (const auto& entry : buttons) {
            if (input_state_cb(pad, RETRO_DEVICE_JOYPAD, 0, entry.id)) {
                held |= static_cast<uint32_t>(entry.button);
            }
        }
        put(shared->buttons[pad], held);

        // The touchpad: up to two fingers, each kept in the pad's slot it went down in
        // (touch_track.h)
        if (touchpads) {
            static unsigned slots[Libretro::MAX_PADS][2];
            unsigned fingers[2];
            unsigned count = 0;
            for (unsigned i = 0; i < 2; ++i) {
                if (input_state_cb(pad, RETRO_DEVICE_TOUCHPAD, i,
                                   RETRO_DEVICE_ID_POINTER_PRESSED)) {
                    fingers[count++] = touch_word(
                        touch_unit(input_state_cb(pad, RETRO_DEVICE_TOUCHPAD, i,
                                                  RETRO_DEVICE_ID_POINTER_X)),
                        touch_unit(input_state_cb(pad, RETRO_DEVICE_TOUCHPAD, i,
                                                  RETRO_DEVICE_ID_POINTER_Y)));
                }
            }
            touch_track(slots[pad], fingers, count);
            put(shared->touch[pad][0], slots[pad][0]);
            put(shared->touch[pad][1], slots[pad][1]);
        }

        // libretro's -0x8000..0x7fff to the pad's 0..255, rest at its centre, past the dead
        // zone (pad_scale.h)
        const auto stick = [pad](unsigned index, unsigned id) -> uint32_t {
            return pad_scale_stick_dead_zone(input_state_cb(pad, RETRO_DEVICE_ANALOG, index, id),
                                             stick_dead_zone);
        };
        auto& axes = shared->axes[pad];
        put(axes[Libretro::SHARED_AXIS_LEFT_X],
            stick(RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X));
        put(axes[Libretro::SHARED_AXIS_LEFT_Y],
            stick(RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y));
        put(axes[Libretro::SHARED_AXIS_RIGHT_X],
            stick(RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X));
        put(axes[Libretro::SHARED_AXIS_RIGHT_Y],
            stick(RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y));

        // Triggers: analog where the frontend has it, else the digital button.
        const auto trigger = [pad](unsigned id) -> uint32_t {
            int raw =
                input_state_cb(pad, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_BUTTON, id);
            if (raw == 0 && input_state_cb(pad, RETRO_DEVICE_JOYPAD, 0, id)) {
                raw = 0x7fff;
            }
            return pad_scale_trigger(raw);
        };
        put(axes[Libretro::SHARED_AXIS_TRIGGER_LEFT], trigger(RETRO_DEVICE_ID_JOYPAD_L2));
        put(axes[Libretro::SHARED_AXIS_TRIGGER_RIGHT], trigger(RETRO_DEVICE_ID_JOYPAD_R2));
    }
    if (changed) {
        wakes.input.Notify();
    }
}

void ApplyRumble() {
    static uint32_t applied[Libretro::MAX_PADS] = {};
    if (!rumble.set_rumble_state) {
        return;
    }
    for (unsigned pad = 0; pad < Libretro::MAX_PADS; ++pad) {
        const uint32_t wanted = static_cast<std::uint32_t>(retro_atomic_load_acquire_int(&shared->rumble[pad]));
        if (wanted == applied[pad]) {
            continue;
        }
        applied[pad] = wanted;
        const uint32_t small_motor = wanted & 0xff;
        const uint32_t large_motor = (wanted >> 8) & 0xff;
        rumble.set_rumble_state(pad, RETRO_RUMBLE_WEAK,
                                static_cast<uint16_t>(small_motor * 0x101));
        rumble.set_rumble_state(pad, RETRO_RUMBLE_STRONG,
                                static_cast<uint16_t>(large_motor * 0x101));
    }
}

// With a Vulkan context: the emulator's images could not be shared, and its frames come
// through the shared memory to be uploaded.
bool GpuUploads() {
    return shared &&
           static_cast<std::uint32_t>(retro_atomic_load_acquire_int(&shared->gpu_frames_state)) == Libretro::GPU_FRAMES_FAILED;
}

// The images the frontend may still be drawing from. A frame the frontend draws from an image
// is waited for by it only when its sync index comes round again, as many frames later as it
// has sync indices: until then the image stays busy for the emulator (frames_busy), whether or
// not the core still holds it.
uint32_t frames_shown = 0;
uint32_t image_shown_at[Libretro::FRAME_IMAGES] = {};

void MarkImagesBusy(uint32_t image) {
    if (image >= Libretro::FRAME_IMAGES) {
        return;
    }
    image_shown_at[image] = ++frames_shown;
    const uint32_t in_flight = std::max(Libretro::GpuFrames::FramesInFlight(), 1u);
    uint32_t busy = 0;
    for (uint32_t i = 0; i < Libretro::FRAME_IMAGES; ++i) {
        if (image_shown_at[i] != 0 && frames_shown - image_shown_at[i] < in_flight) {
            busy |= 1u << i;
        }
    }
    const uint32_t was =
        static_cast<uint32_t>(retro_atomic_exchange_int(&shared->frames_busy, static_cast<int>(busy)));
    if ((was & ~busy) != 0) {
        // An image is free again for a frame that waits for one
        wakes.frame.Notify();
    }
}

// The newest frame, if there is one newer than the one shown. A frame stays whole until the
// emulator begins the second one after it, so the copy is taken only if nothing was published
// while it was made; else the newer one is tried.
void TakeFrame() {
    for (int attempt = 0; attempt < 3; ++attempt) {
      // Held first, then looked at again (frame_slots.h): once the slot is held
      // and still the newest, the emulator does not write into it, and it is
      // shown from where it is.
      const bool images = gpu_frames && !GpuUploads();
      unsigned slot = 0;
      unsigned latest = 0;
      int released = 0;
      const int held = frame_slots_hold(
          &shared->frame_latest, &shared->frame_held,
          images ? Libretro::FRAME_IMAGES : Libretro::FRAME_SLOTS, shown_latest,
          &slot, &latest, &released);
      if (released) {
        // The image it held is free for the emulator to draw into
        wakes.frame.Notify();
      }
      if (held == 0) {
        return;
      }
      if (held < 0) {
        continue;
      }
        const uint32_t width = shared->frame_size[slot].width;
        const uint32_t height = shared->frame_size[slot].height;
        if (width == 0 || height == 0 || width > Libretro::MAX_WIDTH ||
            height > Libretro::MAX_HEIGHT) {
            return;
        }
        if (images) {
            // A frame in an image of a set not opened yet (the emulator has just made its
            // images again) is left for the next retro_run, which opens the set first
            const uint32_t set = shared->frame_size[slot].set;
            if (!Libretro::GpuFrames::HasSet(set)) {
                return;
            }
            shown_image = slot;
            shown_set = set;
            shown_inputs = shared->frame_size[slot].inputs;
            shown_motion_scale[0] = shared->frame_size[slot].motion_scale_x;
            shown_motion_scale[1] = shared->frame_size[slot].motion_scale_y;
        } else {
            shown_frame = Libretro::SharedFrame(shared, slot);
        }
        shown_latest = latest;
        if (width != shown_width || height != shown_height) {
            shown_width = width;
            shown_height = height;
            AnnounceSize(width, height);
        }
        return;
    }
}

// One frame of sound to the frontend, a frame's worth at the frame rate, mixed
// here from the emulator's sources' inputs in the shared memory
// (libretro/audio_mix.h): what each has of it, summed, silence for what one has
// not yet written. No ring between, nothing held back: the frame the game made
// its sound for is the frame that plays it. Mixed into a buffer of this
// frame's, at the frontend's scale and width, and handed over from there.
void SendAudio() {
  // The most a frame has: at 47 frames a second, the slowest the mix takes (its
  // 1024)
  static float out_f32[1024 * 8];
  static int16_t out_s16[1024 * 8];
  static unsigned sound_carry = 0;
  unsigned channels = 2;
  // Exactly a frame of sound, every run: the game's time steps through the
  // frame as its threads react, so its sound is in well before this run
  // (common/game_clock.h). At 60 frames a second 800; at another frame rate
  // 48000 over it, its fraction carried to the next, as the emulator's frame
  // thread feeds it (libretro/host.cpp)
  sound_carry += kSampleRate;
  const unsigned frames = sound_carry / frame_rate;
  sound_carry -= frames * frame_rate;
  // Before the first frame the game's time has not started: no sound of it yet
  const bool mixed =
      shared && retro_atomic_load_relaxed_int(&shared->vblank_ticks) != 0;
  if (mixed) {
    audio_mix_mix(frames, &channels);
    } else {
        std::memset(out_f32, 0, sizeof(out_f32));
        std::memset(out_s16, 0, sizeof(out_s16));
    }
    if (audio_multi_int16_cb) {
        // Surround: the frame at the width the mix came to, 7.1 or stereo
        const unsigned layout = channels == 8 ? RETRO_AUDIO_LAYOUT_7_1 : RETRO_AUDIO_LAYOUT_STEREO;
        if (audio_multi_float_cb) {
            if (mixed) {
                audio_mix_take_f32(out_f32, 0, frames, channels);
            }
            audio_multi_float_cb(out_f32, frames, channels, layout);
        } else {
            if (mixed) {
                audio_mix_take_s16(out_s16, 0, frames, channels);
            }
            audio_multi_int16_cb(out_s16, frames, channels, layout);
        }
        return;
    }
    if (audio_batch_float_cb) {
        if (mixed) {
            audio_mix_take_f32(out_f32, 0, frames, 2);
        }
        audio_batch_float_cb(out_f32, frames);
    } else {
        if (mixed) {
            audio_mix_take_s16(out_s16, 0, frames, 2);
        }
        audio_batch_cb(out_s16, frames);
    }
}

// The names of the pad's buttons and sticks, for the ports that are controllers: what the
// frontend shows on its remapping screen. They follow SendInput.
void DescribeInput(std::uint32_t pads) {
    static constexpr struct {
        unsigned device;
        unsigned index;
        unsigned id;
        const char* name;
    } controls[] = {
        {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "Cross"},
        {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "Circle"},
        {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y, "Square"},
        {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X, "Triangle"},
        {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "D-Pad Up"},
        {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "D-Pad Down"},
        {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "D-Pad Left"},
        {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "D-Pad Right"},
        {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L, "L1"},
        {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R, "R1"},
        {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2, "L2"},
        {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2, "R2"},
        {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3, "L3"},
        {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R3, "R3"},
        {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "Options"},
        {RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "Touchpad Button"},
        {RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X,
         "Left Stick X"},
        {RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y,
         "Left Stick Y"},
        {RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X,
         "Right Stick X"},
        {RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y,
         "Right Stick Y"},
    };
    // Kept: the frontend may hold on to the pointer.
    static std::vector<retro_input_descriptor> descriptors;
    descriptors.clear();
    for (unsigned pad = 0; pad < pads && pad < Libretro::MAX_PADS; ++pad) {
        for (const auto& control : controls) {
            descriptors.push_back({pad, control.device, control.index, control.id, control.name});
        }
    }
    descriptors.push_back({});
    environ_cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, descriptors.data());
}

} // namespace

extern "C" {

RETRO_API unsigned retro_api_version(void) {
    return RETRO_API_VERSION;
}

RETRO_API void retro_set_environment(retro_environment_t cb) {
    environ_cb = cb;

    struct retro_log_callback logging {};
    if (cb(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &logging)) {
        log_cb = logging.log;
    }

    bool categories_supported = false;
    libretro_set_core_options(cb, &categories_supported);
}

RETRO_API void retro_set_video_refresh(retro_video_refresh_t cb) {
    video_cb = cb;
}

RETRO_API void retro_set_audio_sample(retro_audio_sample_t) {}

RETRO_API void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) {
    audio_batch_cb = cb;
}

RETRO_API void retro_set_input_poll(retro_input_poll_t cb) {
    input_poll_cb = cb;
}

RETRO_API void retro_set_input_state(retro_input_state_t cb) {
    input_state_cb = cb;
}

RETRO_API void retro_init(void) {
  // Before anything that is done once in the frontend's process
  // (common/run_once.h)
  run_once_setup();
}

RETRO_API void retro_deinit(void) {}

RETRO_API void retro_get_system_info(struct retro_system_info* info) {
    std::memset(info, 0, sizeof(*info));
    info->library_name = "ParaLLEl PS4";
    info->library_version = Common::g_version;
    info->valid_extensions = "bin|pkg";
    info->need_fullpath = true;
    info->block_extract = true;
}

RETRO_API void retro_get_system_av_info(struct retro_system_av_info* info) {
    std::memset(info, 0, sizeof(*info));
    info->geometry.base_width = output_width;
    info->geometry.base_height = output_height;
    info->geometry.max_width = output_width;
    info->geometry.max_height = output_height;
    declared_max_width = output_width;
    declared_max_height = output_height;
    announced_width = output_width;
    announced_height = output_height;
    info->geometry.aspect_ratio = 16.0f / 9.0f;
    info->timing.fps = static_cast<double>(frame_rate);
    info->timing.sample_rate = kSampleRate;
}

RETRO_API void retro_set_controller_port_device(unsigned, unsigned) {}

// A reset is an unload and a load: the emulator stops only with its process, so the game
// starts again in a new one. The game's path is taken from the shared memory before the
// unload frees it.
RETRO_API void retro_reset(void) {
    if (!shared) {
        return;
    }
    const std::string path = shared->eboot_path;
    retro_unload_game();
    retro_game_info game{};
    game.path = path.c_str();
    if (!retro_load_game(&game)) {
        Notify("ParaLLEl PS4: the game could not be started again; see the log");
    }
}

// The game started in the emulator's process, over the memory shared with it.
static bool StartGame(const std::string& boot_path, const std::string& user_dir,
               const std::string& update_path, const std::string& addcont_paths) {
    std::string argument;
    if (!CreateShared(argument)) {
        Log(RETRO_LOG_ERROR, "The memory shared with the emulator could not be made");
        DestroyShared();
        return false;
    }
    // New memory is zeroed: the counters and flags start there.
    shared->magic = Libretro::SHARED_MAGIC;
    shared->version = Libretro::SHARED_VERSION;
    retro_shared_eventcount_init(&shared->wake_control);
    retro_shared_eventcount_init(&shared->wake_input);
    retro_shared_eventcount_init(&shared->wake_frame);
    retro_shared_eventcount_init(&shared->wake_audio);
    retro_shared_eventcount_init(&shared->wake_vblank);
    wakes.Attach(shared, argument);
    std::strcpy(shared->eboot_path, boot_path.c_str());
    std::strcpy(shared->user_dir, user_dir.c_str());
    std::strcpy(shared->update_path, update_path.c_str());
    std::strcpy(shared->addcont_paths, addcont_paths.c_str());
    ReadCoreOptions(shared->options);
#ifdef _WIN32
    // Only the Windows core has the option, and the second renderer
    const std::string renderer_option = OptionValue("shadps4_video_renderer", "auto");
    shared->options.renderer = renderer_choice(environ_cb, renderer_option.c_str());
#endif
    // The frontend's frame rate for this game, until it starts again
    frame_rate = shared->options.frame_rate ? shared->options.frame_rate : 60;
    // The mix's inputs: made here, empty, at the width the frontend takes, before the
    // emulator attaches to them
    audio_mix_attach(&shared->mix, shared->options.audio_channels == 8 ? 8 : 2, 1);
    DescribeInput(shared->options.pads);
    // The picture on the GPU, when the option asks for it and the frontend gives a Vulkan
    // context: the emulator is told, and given its end of the socket its images come over.
    gpu_frames = false;
    gpu_failure_told = false;
    shown_image = 0;
    shown_set = 0;
    shown_inputs = 0;
#ifdef _WIN32
    // The images come through the shared memory.
    // The context asked for is the emulator's renderer's: its images are opened
    // in no other.
    if (shared->options.gpu_frames != 0) {
      gpu_frames = Libretro::GpuFrames::Request(
          environ_cb, log_cb, shared->options.renderer == RENDERER_CHOICE_D3D12);
      if (!gpu_frames && shared->options.renderer == RENDERER_CHOICE_D3D12 &&
          Libretro::GpuFrames::Request(environ_cb, log_cb, false)) {
        // A frontend that stays on its Vulkan driver
        gpu_frames = true;
        shared->options.renderer = RENDERER_CHOICE_VULKAN;
        Log(RETRO_LOG_WARN, "The frontend's video driver does not take the Direct3D 12 "
                            "renderer's frames: the Vulkan one is used");
      }
      if (gpu_frames) {
        Libretro::GpuFrames::SetShared(shared, &wakes.control);
      }
    }
    Log(RETRO_LOG_INFO, "Renderer: %s (option: %s)",
        shared->options.renderer == RENDERER_CHOICE_D3D12 ? "Direct3D 12" : "Vulkan",
        renderer_option.c_str());
    shared->options.gpu_frames = gpu_frames ? 1 : 0;
    shared->options.gpu_frames_api = Libretro::GpuFrames::Direct3D12()
                                         ? Libretro::GPU_FRAMES_API_D3D12
                                         : Libretro::GPU_FRAMES_API_VULKAN;
#else
    if (shared->options.gpu_frames != 0 &&
        Libretro::GpuFrames::Request(environ_cb, log_cb, false)) {
      gpu_frames = true;
      Libretro::GpuFrames::SetShared(shared, &wakes.control);
      int pair[2];
      if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, pair) == 0) {
        gpu_socket = pair[0];
        gpu_socket_emulator = pair[1];
        fcntl(gpu_socket, F_SETFD, FD_CLOEXEC);
        shared->options.gpu_socket = gpu_socket_emulator;
      } else {
        Log(RETRO_LOG_ERROR, "No socket for the emulator's images: %s",
            std::strerror(errno));
      }
    }
    shared->options.gpu_frames = gpu_frames && shared->options.gpu_socket >= 0;
#endif
    output_width = shared->options.width;
    output_height = shared->options.height;
    for (auto& axes : shared->axes) {
        for (auto& axis : axes) {
            (void)retro_atomic_exchange_int(&axis, 128);
        }
        (void)retro_atomic_exchange_int(&axes[Libretro::SHARED_AXIS_TRIGGER_LEFT], 0);
        (void)retro_atomic_exchange_int(&axes[Libretro::SHARED_AXIS_TRIGGER_RIGHT], 0);
    }

    (void)retro_atomic_exchange_int(&shared->frame_held, Libretro::FRAME_SLOT_NONE);
    (void)retro_atomic_exchange_int(&shared->frames_busy, 0);
    frames_shown = 0;
    std::fill(std::begin(image_shown_at), std::end(image_shown_at), 0u);
    shown_frame = nullptr;
    shown_width = 0;
    shown_height = 0;
    shown_latest = 0;
    shutdown_requested = false;

    Log(RETRO_LOG_INFO, "shadPS4 %s (%s), user directory %s", Common::g_version,
        Common::g_scm_rev, user_dir.c_str());
    Log(RETRO_LOG_INFO, "Starting %s", boot_path.c_str());
    const bool started = StartEmulator(argument);
#ifndef _WIN32
    // The emulator has its end now, or was not started.
    if (gpu_socket_emulator >= 0) {
        close(gpu_socket_emulator);
        gpu_socket_emulator = -1;
    }
#endif
    if (!started) {
        DestroyShared();
        return false;
    }
    emulator_running = true;
    return true;
}

// With HDR Output on, and a frontend that presents HDR (PQ or scRGB) and takes
// HDR10 frames, the picture goes out as HDR10: PQ Rec.2020. Otherwise, and
// whenever the frontend refuses it, XRGB8888 as always. Only asked here: a
// pixel format is set once, at load.
static void NegotiateHdr() {
    hdr_output = false;
    hdr_paper_white = 203;
    hdr_max_nits = 1000.0f;
    hdr_min_nits = 0.01f;
    if (OptionValue("shadps4_hdr", "disabled") == "enabled") {
        struct retro_hdr_metadata metadata {};
        metadata.version = 1;
        metadata.size = sizeof(metadata);
        if (!environ_cb(RETRO_ENVIRONMENT_GET_HDR_METADATA, &metadata)) {
            Log(RETRO_LOG_WARN, "HDR Output: the frontend does not say whether it shows HDR");
        } else if (metadata.output_mode == 0) {
            Log(RETRO_LOG_WARN, "HDR Output: the frontend's output is SDR (its HDR is off)");
        } else if ((metadata.source_formats & RETRO_HDR_SOURCE_FORMAT_HDR10_2101010) == 0) {
            Log(RETRO_LOG_WARN, "HDR Output: the frontend does not take HDR10 frames");
        } else {
            enum retro_pixel_format hdr10 = RETRO_PIXEL_FORMAT_HDR10_2101010;
            if (environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &hdr10)) {
                hdr_output = true;
                if (metadata.paper_white_nits >= 80.0f && metadata.paper_white_nits <= 1000.0f) {
                    hdr_paper_white = static_cast<unsigned>(metadata.paper_white_nits + 0.5f);
                }
                // The frontend's target peak (its display-peak setting included); zero or
                // nonsense leaves the PS4's own default
                if (metadata.max_nits >= static_cast<float>(hdr_paper_white) &&
                    metadata.max_nits <= 10000.0f) {
                    hdr_max_nits = metadata.max_nits;
                }
                if (metadata.min_nits >= 0.0f && metadata.min_nits < 1.0f) {
                    hdr_min_nits = metadata.min_nits;
                }
                Log(RETRO_LOG_INFO,
                    "HDR Output: HDR10, SDR white at %u nits, peak %.0f nits, black %.4f nits",
                    hdr_paper_white, static_cast<double>(hdr_max_nits),
                    static_cast<double>(hdr_min_nits));
            } else {
                Log(RETRO_LOG_WARN, "HDR Output: the frontend refused HDR10 frames");
            }
        }
    }
    if (!hdr_output) {
        enum retro_pixel_format format = RETRO_PIXEL_FORMAT_XRGB8888;
        environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &format);
    }
    Libretro::GpuFrames::SetTenBitPixels(hdr_output);
}

RETRO_API bool retro_load_game(const struct retro_game_info* game) {
    if (!game || !game->path || !*game->path) {
        Log(RETRO_LOG_ERROR, "No content: load a game's eboot.bin or PKG");
        return false;
    }
    FindUserFolder();
    const std::string user_dir = user_folder;
    if (user_dir.empty()) {
        Log(RETRO_LOG_ERROR, "The frontend gave no system directory, or one with too long a path");
        return false;
    }
    // A game installed in the folder, in a playlist from when that had its old name
    std::string game_path = game->path;
    {
        char moved[Libretro::PATH_BYTES / 2];
        if (user_folder_moved_path(moved, sizeof(moved), game->path, user_dir.c_str())) {
            game_path = moved;
        }
    }
    if (game_path.size() >= Libretro::PATH_BYTES || user_dir.size() >= Libretro::PATH_BYTES) {
        Log(RETRO_LOG_ERROR, "The game's path or the system directory is too long");
        return false;
    }

    NegotiateHdr();
    // Float sound where the frontend takes it: the mix is then handed over as it is summed,
    // with no rounding to 16 bits on the way
    {
        struct retro_audio_sample_float_callback float_audio {};
        audio_batch_float_cb =
            environ_cb(RETRO_ENVIRONMENT_GET_AUDIO_SAMPLE_BATCH_FLOAT, &float_audio)
                ? float_audio.batch
                : nullptr;
        // Surround, where the option allows and the frontend takes it: asked after float,
        // so that its float entry is given when float was
        audio_multi_int16_cb = nullptr;
        audio_multi_float_cb = nullptr;
        struct retro_audio_sample_multi_callback multi {};
        if (OptionValue("shadps4_surround", "enabled") == "enabled" &&
            environ_cb(RETRO_ENVIRONMENT_GET_AUDIO_SAMPLE_BATCH_MULTI, &multi) &&
            multi.batch_int16) {
            audio_multi_int16_cb = multi.batch_int16;
            audio_multi_float_cb = multi.batch_float;
        }
        Log(RETRO_LOG_INFO, "Sound goes to the frontend as %s, %s",
            (audio_multi_int16_cb ? audio_multi_float_cb != nullptr : audio_batch_float_cb != nullptr)
                ? "float"
                : "16-bit",
            audio_multi_int16_cb ? "stereo or 7.1 as the game plays it" : "stereo");
    }
    {
        uint64_t caps = 0;
        touchpads = environ_cb(RETRO_ENVIRONMENT_GET_INPUT_DEVICE_CAPABILITIES, &caps) &&
                    (caps & (1ull << RETRO_DEVICE_TOUCHPAD)) != 0;
    }
    if (!environ_cb(RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE, &rumble)) {
        rumble = {};
    }

    // A PKG is run from as it is, or installed first and its eboot.bin run (PKG Content).
    std::string update_path;
    std::string addcont_paths;
    if (!IsPkgPath(game_path)) {
        SetUpPatchManager(EbootSerial(game_path));
    } else {
        std::string title_id;
        if (!FindPkgContent(game_path, user_dir, title_id, update_path, addcont_paths)) {
            return false;
        }
        SetUpPatchManager(title_id);
        if (OptionValue("shadps4_pkg_content", "run") == "install") {
            // Installed on a thread of its own; retro_run starts the game when it is done,
            // and shows black until then, at the size the game will have.
            Libretro::SharedOptions options{};
            ReadCoreOptions(options);
            output_width = options.width;
            output_height = options.height;
            auto* job = new PkgInstallJob;
            job->game = game_path;
            job->user_dir = user_dir;
            job->title_id = title_id;
            job->update = update_path;
            job->addcont = addcont_paths;
            job->thread = sthread_create(PkgInstallThread, job);
            if (!job->thread) {
                delete job;
                Log(RETRO_LOG_ERROR, "No thread for the PKG install");
                return false;
            }
            pkg_install = job;
            NotifyProgress("ParaLLEl PS4: installing the PKG", 0);
            return true;
        }
    }
    return StartGame(game_path, user_dir, update_path, addcont_paths);
}

RETRO_API bool retro_load_game_special(unsigned, const struct retro_game_info*, size_t) {
    return false;
}

RETRO_API void retro_unload_game(void) {
    // The frontend's float and multichannel batches are good until here
    audio_batch_float_cb = nullptr;
    audio_multi_int16_cb = nullptr;
    audio_multi_float_cb = nullptr;
    StopPkgInstall();
    if (shared) {
        retro_atomic_store_release_int(&shared->quit, 1);
        wakes.control.Notify();
        wakes.vblank.Notify();
    }
    StopEmulator();
    // The frame shown was in the shared memory, or one of the emulator's images.
    shown_frame = nullptr;
    Libretro::GpuFrames::Close();
    Libretro::GpuFrames::SetShared(nullptr, nullptr);
#ifndef _WIN32
    if (gpu_socket >= 0) {
        close(gpu_socket);
        gpu_socket = -1;
    }
#endif
    gpu_frames = false;
    DestroyShared();
    emulator_running = false;
}

// While a PKG is installed: its progress, then the game started, or the frontend asked to close
// the content when the install failed.
static void PollPkgInstall() {
    PkgInstallJob& job = *pkg_install;
    if (retro_atomic_load_acquire_int(&job.done) == 0) {
        const int percent = retro_atomic_load_relaxed_int(&job.percent);
        if (percent / 5 != job.told_percent / 5) {
            job.told_percent = percent;
            char text[96];
            std::snprintf(text, sizeof(text), "ParaLLEl PS4: installing the PKG, %d %%", percent);
            NotifyProgress(text, percent);
        }
        return;
    }
    // Done: the thread has ended, so joining it does not wait
    sthread_join(job.thread);
    const bool succeeded = (retro_atomic_load_relaxed_int(&job.succeeded) != 0);
    const std::string boot = job.boot;
    const std::string user_dir = job.user_dir;
    const std::string error = job.error;
    delete pkg_install;
    pkg_install = nullptr;
    if (!succeeded || !StartGame(boot, user_dir, {}, {})) {
        if (!error.empty()) {
            Notify(error.c_str());
        }
        shutdown_requested = true;
        environ_cb(RETRO_ENVIRONMENT_SHUTDOWN, nullptr);
    }
}

RETRO_API void retro_run(void) {
    if (input_poll_cb) {
        input_poll_cb();
    }

    if (pkg_install) {
        PollPkgInstall();
    }

    // An option changed: those that take effect while the game runs go to the emulator
    bool options_updated = false;
    if (shared && environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &options_updated) &&
        options_updated) {
        Libretro::SharedOptions options{};
        ReadCoreOptions(options);
        auto& live = shared->live;
        (void)retro_atomic_exchange_int(&live.show_fps, options.show_fps);
        (void)retro_atomic_exchange_int(&live.vertex_capture, options.vertex_capture);
        (void)retro_atomic_exchange_int(&live.frame_notes, options.frame_notes);
        (void)retro_atomic_exchange_int(&live.occlusion_visible, options.occlusion_visible);
        (void)retro_atomic_exchange_int(&live.gpu_wait_spin, options.gpu_wait_spin);
        (void)retro_atomic_exchange_int(&live.volume, options.volume);
        (void)retro_atomic_exchange_int(&live.trophy_popup, options.trophy_popup);
        (void)retro_atomic_exchange_int(&live.trophy_side, options.trophy_side);
        (void)retro_atomic_exchange_int(&live.trophy_seconds, options.trophy_seconds);
        retro_atomic_fetch_add_int(&shared->options_serial, 1);
        wakes.control.Notify();
        // Patches are applied as the game's executable is loaded: a change waits for a start
        const bool patches_changed = std::memcmp(options.patches_on, shared->options.patches_on,
                                                 sizeof(options.patches_on)) != 0;
        if (patches_changed && !patch_change_told) {
            Notify("ParaLLEl PS4: the patches apply at the next start of the game (Restart)");
        }
        patch_change_told = patches_changed;
    }

    if (shared) {
        // The emulator ended on its own: the game quit, or it crashed. Either way there is
        // nothing left to show, and the frontend is asked to close the content.
        int code = 0;
        bool crashed = false;
        if (emulator_running && EmulatorEnded(code, crashed)) {
            emulator_running = false;
            char text[160];
            if (crashed) {
                std::snprintf(text, sizeof(text),
                              "ParaLLEl PS4: the emulator stopped unexpectedly (%d); see shad_log.txt in the log directory",
                              code);
                Notify(text);
            } else if (code != 0) {
                // The game ended itself, with an error of its own: not the emulator's crash.
                std::snprintf(text, sizeof(text),
                              "ParaLLEl PS4: the game ended with an error (%d); see shad_log.txt in the log directory", code);
                Notify(text);
            } else {
                Log(RETRO_LOG_INFO, "The emulator ended");
            }
        }
        if (!emulator_running && !shutdown_requested) {
            shutdown_requested = true;
            environ_cb(RETRO_ENVIRONMENT_SHUTDOWN, nullptr);
        }
        // The emulator's graphics device is lost: it draws nothing more. Said, and the content
        // closed, in place of the last picture standing still for good.
        if (!shutdown_requested && retro_atomic_load_acquire_int(&shared->gpu_device_lost) != 0) {
            Notify("ParaLLEl PS4: the GPU stopped answering and the graphics device was lost; "
                   "see shad_log.txt in the log directory");
            shutdown_requested = true;
            environ_cb(RETRO_ENVIRONMENT_SHUTDOWN, nullptr);
        }

        SendInput();
        ApplyRumble();
        if (gpu_frames) {
            PollUpscaler();
#ifdef _WIN32
            Libretro::GpuFrames::Receive(-1, emulator_process);
#else
            Libretro::GpuFrames::Receive(gpu_socket, nullptr);
#endif
            // Either side can find the images cannot be shared: the picture is uploaded from
            // the shared memory then, and the log says why
            if (!gpu_failure_told && GpuUploads()) {
                gpu_failure_told = true;
                const char* failure = Libretro::GpuFrames::Failure();
                Log(RETRO_LOG_WARN,
                    "The emulator's images cannot be shared with the frontend (%s): each frame "
                    "is uploaded from system memory",
                    failure ? failure : "see the emulator's log");
            }
        }
        TakeFrame();
    }

    if (video_cb && gpu_frames && GpuUploads()) {
        // The images could not be shared: the frame in the shared memory, uploaded
        if (shown_frame) {
            AnnounceSize(shown_width, shown_height);
            Libretro::GpuFrames::ShowPixels(video_cb, shown_frame, shown_width, shown_height);
        } else {
            video_cb(nullptr, output_width, output_height, 0);
        }
    } else if (video_cb && gpu_frames) {
        if (shown_width == 0 || shown_height == 0) {
            shown_width = output_width;
            shown_height = output_height;
        }
        AnnounceSize(shown_width, shown_height);
        Libretro::GpuFrames::Show(video_cb, shown_image, shown_set, shown_inputs, shown_motion_scale,
                                  shown_latest >> Libretro::FRAME_SLOT_BITS, shown_latest != 0,
                                  shown_width, shown_height);
        if (shown_latest != 0 && Libretro::GpuFrames::Shared()) {
            MarkImagesBusy(shown_image);
        }
    } else if (video_cb) {
        if (!shown_frame) {
            // Nothing drawn yet: black, at the size declared.
            blank_frame.assign(static_cast<std::size_t>(output_width) * output_height, 0);
            shown_frame = blank_frame.data();
            shown_width = output_width;
            shown_height = output_height;
        }
        AnnounceSize(shown_width, shown_height);
        video_cb(shown_frame, shown_width, shown_height, shown_width * sizeof(uint32_t));
    }
    if (audio_batch_cb) {
        SendAudio();
    }
    if (shared) {
        // The frame is done: its picture and its sound are the frontend's. The next frame of
        // the game's time starts now (the emulator's frame thread, and its vblanks): after
        // this frame's input, and after its sound was taken, so the game's sources refill for
        // the next one.
        retro_atomic_fetch_add_int(&shared->vblank_ticks, 1);
        wakes.vblank.Notify();
    }
}

RETRO_API unsigned retro_get_region(void) {
    return RETRO_REGION_NTSC;
}

RETRO_API size_t retro_serialize_size(void) {
    return 0;
}

RETRO_API bool retro_serialize(void*, size_t) {
    return false;
}

RETRO_API bool retro_unserialize(const void*, size_t) {
    return false;
}

RETRO_API void retro_cheat_reset(void) {}

RETRO_API void retro_cheat_set(unsigned, bool, const char*) {}

RETRO_API void* retro_get_memory_data(unsigned) {
    return nullptr;
}

RETRO_API size_t retro_get_memory_size(unsigned) {
    return 0;
}

} // extern "C"
