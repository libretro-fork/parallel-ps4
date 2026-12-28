// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// The emulator's side of the libretro core. The core (libretro_core.cpp) lives
// in the frontend's process and starts this module again in a process of its
// own - through rundll32 on Windows, through the small launcher built into the
// core elsewhere (host_main.c) - which enters here, in retro_host_main. The
// emulator then runs as it does standalone, in a process whose address space is
// its own and which can be ended when content is closed, and trades with the
// core through the shared memory of shared_state.h:
//
//   picture  each finished frame, read back by the renderer (PushFrame)
//   sound    the sources' inputs of the mix, in the shared memory, which the core mixes a frame
//            a retro_run (audio_mix.c, FrameThread)
//   pads     the frontend's ports, put on the controllers
//   (PumpInput), and their motors options  the core options, put on top of the
//   emulator's configuration (ApplyCoreOptions)

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <retro_atomic.h>
#include <rthreads/rthreads.h>
#include <string>
#include <string_view>
#include <vector>

#include "audio_mix.h"
#include "common/key_manager.h"
#include "common/logging/log.h"
#include "common/memory_patcher.h"
#include "common/path_util.h"
#include "common/quick_exit.h"
#include "common/run_once.h"
#include "common/singleton.h"
#include "common/thread_name.h"
#include "core/emulator_settings.h"
#include "core/file_sys/fs.h"
#include "core/libraries/gnmdriver/gnm_gpu_c.h"
#include "core/libraries/kernel/kernel_c.h"
#include "core/libraries/kernel/time.h"
#include "core/libraries/pad/pad.h"
#include "core/libraries/system/userservice.h"
#include "core/signals.h"
#include "core/user_manager.h"
#include "emulator.h"
#include "frame_slots.h"
#include "gpu_upscaler.h"
#include "input/controller.h"
#include "libretro.h"
#include "libretro_bridge.h"
#include "pixel_order.h"
#include "shared_state.h"
#include "touch_track.h"
#include "vblank_c.h"
#include "video_core/amdgpu/occlusion_book.h"
#include "video_core/renderer_vulkan/frame_notes.h"
#include "video_core/renderer_vulkan/vk_vertex_capture.h"
#include "video_core/texture_cache/texture_cache.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {

Libretro::SharedState* shared = nullptr;
// This process's handles on the wakes in the shared memory
Libretro::SharedWakes wakes;

// The renderer has drawn: the emulator is up, its controllers made.
retro_atomic_int_t frame_seen{0};

// The picture handed over on the GPU: whether the images were sent to the core, and which of
// them have a frame being drawn that is not published yet.
retro_atomic_int_t gpu_frames_active{0};
// The sets of images shared so far, and the set each image's frame in the making is of
// (written where the image is acquired, read where its frame is published)
retro_atomic_int_t gpu_images_sets{0};
retro_atomic_int_t gpu_image_frame_set[Libretro::FRAME_IMAGES];
// The picture's size was changed for the frontend's upscaler: the shared images may be made
// again for it (GpuFramesRestart)
retro_atomic_int_t gpu_restart_wanted{0};
// The picture's size while frames are made for the frontend's upscaler, packed as the game's
// size is; 0 while they are not (UpscalerRefresh)
retro_atomic_int_t upscaler_picture{0};
// And what to add to the textures' mip level then, in 256ths (UpscalerRefresh)
retro_atomic_int_t upscaler_lod_bias{0};
// What ShareImageInputs said of the set ShareImages is about to send
bool share_inputs = false;
std::uint32_t share_depth_format = 0;
std::uint32_t share_motion_format = 0;
std::uint32_t share_inputs_usage = 0;

// Resolution: Default (SetGameSize): the game's size, packed as width << 16 | height, and
// whether the presenter has taken it
retro_atomic_int_t game_size{0};
retro_atomic_int_t game_size_new{0};
// The size the game last said, packed the same way, whatever the Resolution option is: what
// the frontend's temporal upscaler is asked to scale (UpscalerRefresh)
retro_atomic_int_t game_size_said{0};
frame_images_t emulator_frame_images;
// The picture read back into the shared memory: the slots a frame is being
// written into
frame_slots_t emulator_frame_slots;

Libretro::SharedState* OpenShared(const char* argument) {
#ifdef _WIN32
    // The name of the core's file mapping.
    const HANDLE mapping = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, argument);
    if (!mapping) {
        return nullptr;
    }
    void* view = MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, Libretro::SHARED_BYTES);
#else
    // The number of the descriptor inherited from the core.
    const int fd = std::atoi(argument);
    void* view =
        mmap(nullptr, Libretro::SHARED_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (view == MAP_FAILED) {
        view = nullptr;
    }
#endif
    auto* state = static_cast<Libretro::SharedState*>(view);
    if (!state || state->magic != Libretro::SHARED_MAGIC ||
        state->version != Libretro::SHARED_VERSION) {
        return nullptr;
    }
    return state;
}

// Content closed in the frontend: the emulator ends the way it does when its window is closed,
// which runs its at_quick_exit work (play time, logs, save data backups).
constexpr const char* trophy_sides[] = {"left", "right", "top", "bottom"};

// The options changed while the game runs, where the emulator reads them as it goes: the
// volume and the trophy notifications from its settings, the FPS counter from the overlay's,
// which upstream's IPC changes the same way.
void ApplyLiveOptions() {
    const auto& live = shared->live;
    // Switched on (not: still on): one capture
    static bool capturing = false;
    const bool capture = retro_atomic_load_seq_cst_int(&live.vertex_capture) != 0;
    if (capture && !capturing) {
        Vulkan::VertexCapture::Request();
    }
    capturing = capture;
    // The same for a frame's notes: switched on, three frames of them are written now
    static bool noting = false;
    const bool notes = retro_atomic_load_seq_cst_int(&live.frame_notes) != 0;
    if (notes && !noting) {
        frame_notes_again();
    }
    noting = notes;
    occ_book_set_all_visible(retro_atomic_load_seq_cst_int(&live.occlusion_visible));
    kernel_spin_park_set(retro_atomic_load_seq_cst_int(&live.gpu_wait_spin) == 0);
    emu_settings_set_volume_slider(static_cast<std::int32_t>(retro_atomic_load_seq_cst_int(&live.volume)), false);
    emu_settings_set_show_fps_counter(
        static_cast<std::uint32_t>(
            retro_atomic_load_seq_cst_int(&live.show_fps)) != 0,
        false);
    emu_settings_set_trophy_popup_disabled(static_cast<std::uint32_t>(retro_atomic_load_seq_cst_int(&live.trophy_popup)) == 0,
                                           false);
    emu_settings_set_trophy_notification_side(
        trophy_sides[std::min(static_cast<std::uint32_t>(retro_atomic_load_seq_cst_int(&live.trophy_side)), 3u)], false);
    emu_settings_set_trophy_notification_duration(
        static_cast<double>(static_cast<std::uint32_t>(retro_atomic_load_seq_cst_int(&live.trophy_seconds))), false);
}

// Ends the process on the core's word, and applies the options changed meanwhile. Parked
// until the core writes either.
void WatchQuit() {
    std::uint32_t serial = 0;
    for (;;) {
        const int key = wakes.control.Prepare();
        if (static_cast<std::uint32_t>(retro_atomic_load_acquire_int(&shared->quit))) {
            wakes.control.Cancel();
            break;
        }
        const std::uint32_t now = static_cast<std::uint32_t>(retro_atomic_load_acquire_int(&shared->options_serial));
        if (now != serial) {
            wakes.control.Cancel();
            serial = now;
            ApplyLiveOptions();
            continue;
        }
        wakes.control.Wait(key);
    }
    Common::QuickExit(0);
}

// Each of the frontend's frames as soon as the core counts it (at the end of its retro_run, once
// it has mixed and handed over that frame's sound, straight from the sources' inputs in the
// shared memory): the sources waiting for room look again (audio_mix_notify_room), a clip
// playing gets its next frame (audio_mix_feed_clip), and the next frame of the game's time
// starts (game_clock_frame). On a thread of its own, which does nothing else, so that none of
// it waits on what the present thread is busy with (a flip, an image to draw into).
//
// No frame is started while the GPU work submitted FrameGpuSlack frames before it is not done
// (the GPU then waits on nothing of the game's): the game is never given more time than its GPU
// work could have taken. Fast-forwarding, the frontend's frames come far faster than the GPU
// can draw them, and a GPU hitch of a second became half a minute of the game's time (Code
// Vein: "GameThread timed out waiting for RenderThread after 30 secs"). The frames that come
// meanwhile are dropped, not handed out at once after: the game runs as fast as its GPU, as a
// console with a slow GPU would. The vblanks and the game's sound follow the frames started
// (admitted_ticks), not the frontend's.
static constexpr std::uint32_t FrameGpuSlack = 4;
static retro_atomic_int_t admitted_ticks;
/// The frontend's frame count when FrameThread began holding the game's time for the GPU, plus
/// one; 0 while it holds nothing (StallWatch)
static retro_atomic_int_t held_since;

static void FrameThread(void*) {
    thread_name_set("shadPS4:Frames");
    std::uint32_t ticks =
        static_cast<std::uint32_t>(retro_atomic_load_acquire_int(&shared->vblank_ticks));
    // The frontend's frames a second (SharedOptions::frame_rate), fixed for the
    // game's run
    const unsigned frame_rate =
        shared->options.frame_rate ? shared->options.frame_rate : 60u;
    unsigned sound_carry = 0;
    // The GPU's submissions as each of the last FrameGpuSlack frames started
    std::uint32_t issued[FrameGpuSlack] = {};
    std::uint32_t started = 0;
    for (;;) {
        const int key = wakes.vblank.Prepare();
        if (retro_atomic_load_acquire_int(&shared->quit) != 0) {
            wakes.vblank.Cancel();
            return;
        }
        std::uint32_t now =
            static_cast<std::uint32_t>(retro_atomic_load_acquire_int(&shared->vblank_ticks));
        if (now == ticks) {
            wakes.vblank.Wait(key);
            continue;
        }
        wakes.vblank.Cancel();
        for (; ticks != now; ++ticks) {
          if (started >= FrameGpuSlack) {
            const std::uint32_t owed = issued[started % FrameGpuSlack];
            if (!gnm_gpu_caught_up(owed)) {
              retro_atomic_store_release_int(&held_since, static_cast<int>(now + 1));
              const bool caught_up = gnm_gpu_wait_caught_up(owed, &shared->quit);
              retro_atomic_store_release_int(&held_since, 0);
              if (!caught_up) {
                return;
              }
              // The frontend's frames that came meanwhile are dropped: this one starts,
              // and the loop ends with it
              now = static_cast<std::uint32_t>(
                  retro_atomic_load_acquire_int(&shared->vblank_ticks));
              ticks = now - 1;
            }
          }
          // A frame's worth of the clip: 48000 / the frame rate, its fraction
          // carried
          sound_carry += 48000u;
          const unsigned sound = sound_carry / frame_rate;
          sound_carry -= sound * frame_rate;
          audio_mix_feed_clip(sound);
          game_clock_frame(Libraries::Kernel::GameClock());
          issued[started % FrameGpuSlack] = gnm_gpu_submitted();
          ++started;
          retro_atomic_fetch_add_int(&admitted_ticks, 1);
        }
        // The vblanks of the frames started (WaitVblankTicks)
        wakes.vblank.Notify();
        audio_mix_notify_room();
    }
}

// A stall report (Core::StallReport) once the game's time has been held for the GPU for 600 of
// the frontend's frames (10 seconds at 60): the GPU never caught up, and with the game's time
// stopped no wait of the game's ever times out to say so. Woken by the frontend's frames,
// as FrameThread is; does nothing else. Three more reports follow the first, 10 seconds on.
static void StallWatch(void*) {
    thread_name_set("shadPS4:StallWatch");
    int more = 0;
    std::uint32_t next = 0;
    for (;;) {
        const int key = wakes.vblank.Prepare();
        if (retro_atomic_load_acquire_int(&shared->quit) != 0) {
            wakes.vblank.Cancel();
            return;
        }
        const std::uint32_t now =
            static_cast<std::uint32_t>(retro_atomic_load_acquire_int(&shared->vblank_ticks));
        if (more != 0) {
            // The reports after the first: three, 13 of the frontend's frames apart, 600
            // frames (10 seconds at 60) after it. By then a game that went on is in whatever
            // state it stays in, and one whose own frames take longer than 13 of the
            // frontend's (Code Vein's 30 to 50 after a scripted scene) is caught at another
            // point of its frame each time, where one report shows its threads at one
            // instant only.
            if (static_cast<std::int32_t>(now - next) >= 0) {
                wakes.vblank.Cancel();
                Core::StallReport("after the report before this one, for where the game's "
                                  "threads are at another moment");
                if (--more == 0) {
                    return;
                }
                next = static_cast<std::uint32_t>(
                           retro_atomic_load_acquire_int(&shared->vblank_ticks)) +
                       13;
                continue;
            }
        } else if (const int since = retro_atomic_load_acquire_int(&held_since); since != 0) {
            if (now - static_cast<std::uint32_t>(since - 1) >= 600) {
                wakes.vblank.Cancel();
                Core::StallReport("the game's time held 600 frames for its GPU to catch up");
                more = 3;
                next = static_cast<std::uint32_t>(
                           retro_atomic_load_acquire_int(&shared->vblank_ticks)) +
                       600;
                continue;
            }
        }
        wakes.vblank.Wait(key);
    }
}

// The frontend's ports onto the controllers. Only what changed: every call
// queues a state for the game to read.
//
// The first controller is connected by the emulator itself when the game loads
// the pad library (input_connect_first_controller). The others, as
// many as the Controllers option says, are connected here the same way: the
// user of that player number is logged in and the controller marked connected.
//
// Each connected controller also reports its state every 4 ms whether or not it
// changed, as a pad does: a game reading several states at once gets the
// history it expects. Between reports the thread is parked until the core
// writes a change, which it hands on at once.
void PumpInput() {
    using Libraries::Pad::OrbisPadButtonDataOffset;
    static constexpr OrbisPadButtonDataOffset buttons[] = {
        OrbisPadButtonDataOffset::L3,       OrbisPadButtonDataOffset::R3,
        OrbisPadButtonDataOffset::Options,  OrbisPadButtonDataOffset::Up,
        OrbisPadButtonDataOffset::Right,    OrbisPadButtonDataOffset::Down,
        OrbisPadButtonDataOffset::Left,     OrbisPadButtonDataOffset::L2,
        OrbisPadButtonDataOffset::R2,       OrbisPadButtonDataOffset::L1,
        OrbisPadButtonDataOffset::R1,       OrbisPadButtonDataOffset::Triangle,
        OrbisPadButtonDataOffset::Circle,   OrbisPadButtonDataOffset::Cross,
        OrbisPadButtonDataOffset::Square,   OrbisPadButtonDataOffset::TouchPad,
    };
    static constexpr input_axis axes[Libretro::SHARED_AXIS_COUNT] = {
        INPUT_AXIS_LEFT_X,  INPUT_AXIS_LEFT_Y,       INPUT_AXIS_RIGHT_X,
        INPUT_AXIS_RIGHT_Y, INPUT_AXIS_TRIGGER_LEFT, INPUT_AXIS_TRIGGER_RIGHT,
    };

    std::uint32_t held[Libretro::MAX_PADS] = {};
    std::uint32_t touch_value[Libretro::MAX_PADS][2] = {};
    std::uint32_t axis_value[Libretro::MAX_PADS][Libretro::SHARED_AXIS_COUNT];
    for (auto& pad : axis_value) {
        std::fill(std::begin(pad), std::end(pad), ~0u);
    }
    const std::uint32_t pads = std::clamp<std::uint32_t>(shared->options.pads, 1, Libretro::MAX_PADS);
    bool others_connected = false;
    // The reports keep to real time: each due a period after the one before, not after the
    // wait that led to it
    constexpr auto report_period = std::chrono::milliseconds(4);
    auto next_report = std::chrono::steady_clock::now() + report_period;

    for (;;) {
        // Until the next report, or the core's next change. The window opens before the
        // state is read, so a change written from here on cuts the wait short.
        const auto wait = [&](int key) {
            const auto left = std::chrono::duration_cast<std::chrono::microseconds>(
                next_report - std::chrono::steady_clock::now());
            if (left.count() > 0) {
                wakes.input.Wait(key, left.count());
            } else {
                wakes.input.Cancel();
            }
        };
        const int key = wakes.input.Prepare();
        bool report = false;
        if (const auto now = std::chrono::steady_clock::now(); now >= next_report) {
            report = true;
            next_report += report_period;
            // Fallen behind by more than a period (the thread was not run): from now
            if (next_report <= now) {
                next_report = now + report_period;
            }
        }
        if (retro_atomic_load_seq_cst_int(&frame_seen) == 0) {
            wait(key);
            continue;
        }
        // Not before the emulator has logged the first controller in.
        if (input_controller_get(0)->user_id < 0) {
          wait(key);
          continue;
        }
        if (!others_connected) {
            others_connected = true;
            for (std::uint32_t pad = 1; pad < pads; ++pad) {
              auto *user =
                  user_manager_get_by_player_index(static_cast<s32>(pad) + 1);
              if (!user) {
                LOG_WARNING(
                    Input,
                    "No user for player %u: controller %u stays disconnected",
                    pad + 1, pad + 1);
                continue;
                }
                input_controller_get(pad)->user_id = user->user_id;
                if (user_manager_login(user, static_cast<s32>(pad) + 1)) {
                  userservice_add_event(ORBIS_USER_SERVICE_EVENT_TYPE_LOGIN,
                                        user->user_id);
                }
                input_controller_connect(input_controller_get(pad));
                LOG_INFO(Input, "Controller %u connected from the frontend's port %u", pad + 1, pad + 1);
            }
        }

        for (std::uint32_t pad = 0; pad < pads; ++pad) {
          input_controller_t *controller = input_controller_get(pad);
          if (controller->user_id < 0) {
            continue;
          }
            const std::uint32_t now = static_cast<std::uint32_t>(retro_atomic_load_acquire_int(&shared->buttons[pad]));
            for (const auto button : buttons) {
                const auto bit = static_cast<std::uint32_t>(button);
                if ((now ^ held[pad]) & bit) {
                  input_controller_button(controller, bit, (now & bit) != 0);
                }
            }
            held[pad] = now;

            for (std::uint32_t i = 0; i < Libretro::SHARED_AXIS_COUNT; ++i) {
                const std::uint32_t value =
                    static_cast<std::uint32_t>(retro_atomic_load_acquire_int(&shared->axes[pad][i]));
                if (value != axis_value[pad][i]) {
                    axis_value[pad][i] = value;
                    input_controller_axis(controller, axes[i],
                                          static_cast<int>(value), false);
                }
            }
            // The touchpad's slots: a change handed on, which queues a state of its own
            for (int slot = 0; slot < 2; ++slot) {
                const std::uint32_t word = static_cast<std::uint32_t>(
                    retro_atomic_load_acquire_int(&shared->touch[pad][slot]));
                if (word != touch_value[pad][slot]) {
                    touch_value[pad][slot] = word;
                    input_controller_set_touchpad(
                        controller, slot, (word & TOUCH_DOWN) != 0,
                        TOUCH_X(word) / 32768.0f, TOUCH_Y(word) / 32768.0f);
                }
            }
            if (report) {
              input_controller_poll(controller);
            }
        }
        wait(key);
    }
}

// What main() does between its command line and Emulator::Run. Run does not return: it ends
// in the window's event loop and std::quick_exit.
int RunEmulator(const char* argument) {
  // Before anything that is done once (common/run_once.h)
  run_once_setup();
  shared = OpenShared(argument);
  if (!shared) {
    return 2;
    }
    wakes.Attach(shared, argument);
    frame_slots_init(&emulator_frame_slots, &shared->frame_latest,
                     &shared->frame_held, Libretro::FRAME_SLOTS);

    const std::filesystem::path eboot{
        std::u8string_view(reinterpret_cast<const char8_t*>(shared->eboot_path))};
    const std::filesystem::path user_dir{
        std::u8string_view(reinterpret_cast<const char8_t*>(shared->user_dir))};
    Common::FS::SetLibretroUserDir(user_dir);
    // The update and additional content of a game run from its PKG (libretro_core.cpp).
    Core::FileSys::MntPoints::libretro_update =
        std::u8string_view(reinterpret_cast<const char8_t*>(shared->update_path));
    for (std::string_view paths{shared->addcont_paths}; !paths.empty();) {
        const auto end = paths.find('\n');
        const auto line = paths.substr(0, end);
        if (!line.empty()) {
            Core::FileSys::MntPoints::libretro_addcont.emplace_back(
                std::u8string_view(reinterpret_cast<const char8_t*>(line.data()), line.size()));
        }
        paths = end == std::string_view::npos ? std::string_view{} : paths.substr(end + 1);
    }

    sthread_detach(sthread_create([](void *) { WatchQuit(); }, nullptr));
    // The mix's inputs, in the shared memory the core made them in
    audio_mix_attach(&shared->mix, shared->options.audio_channels == 8 ? 8 : 2, 0);

    sthread_detach(sthread_create([](void *) { PumpInput(); }, nullptr));
    sthread_detach(sthread_create(FrameThread, nullptr));
    sthread_detach(sthread_create(StallWatch, nullptr));

    Common::Log::Setup("shadps4.log");
    Core::InstallCrashReport();
    key_manager_load();
    emu_settings_load();
    user_manager_load();

    auto* emulator = Common::Singleton<Core::Emulator>::Instance();
    emulator->executableName = "parallel_ps4_libretro";
    emulator->Run(eboot);
    return 0;
}

} // namespace

namespace Libretro {

void SetGameSize(std::uint32_t width, std::uint32_t height) {
    if (!shared || width == 0 || height == 0) {
        return;
    }
    width = std::min(width, MAX_WIDTH);
    height = std::min(height, MAX_HEIGHT);
    const std::uint32_t packed = width << 16 | height;
    (void)retro_atomic_exchange_int(&game_size_said, packed);
    if (shared->options.follow_game_size == 0) {
        return;
    }
    if (static_cast<std::uint32_t>(retro_atomic_exchange_int(&game_size, packed)) != packed) {
        (void)retro_atomic_exchange_int(&game_size_new, 1);
    }
}

// The frontend's temporal upscaler (libretro/gpu_upscaler.h), on the presenter's thread once
// a frame: when what it asks for, or the game's size, is other than it was, the size the
// picture and the game's targets are made at is worked out again. While frames are made for
// the upscaler the picture is the size it is fed, and the game's targets are scaled to it as
// the Resolution option scales them; when it stops, both go back to what the options say.
static void UpscalerRefresh() {
    static gpu_upscaler_request_t request{};
    static std::uint32_t serial_seen = 0;
    static std::uint32_t said_seen = 0;
    static std::uint32_t wanted = 0; // the picture's size while upscaled, packed; else 0
    const std::uint32_t serial =
        static_cast<std::uint32_t>(retro_atomic_load_seq_cst_int(&shared->upscaler_serial));
    const std::uint32_t said =
        static_cast<std::uint32_t>(retro_atomic_load_seq_cst_int(&game_size_said));
    if (serial != serial_seen && (serial & 1u) == 0) {
        // Written by the core under the serial: taken only if the serial stood still
        gpu_upscaler_request_t read{};
        read.active = shared->upscaler.active;
        read.output_width = shared->upscaler.output_width;
        read.output_height = shared->upscaler.output_height;
        read.render_width = shared->upscaler.render_width;
        read.render_height = shared->upscaler.render_height;
        read.min_render_width = shared->upscaler.min_render_width;
        read.min_render_height = shared->upscaler.min_render_height;
        read.max_render_width = shared->upscaler.max_render_width;
        read.max_render_height = shared->upscaler.max_render_height;
        read.mip_bias = shared->upscaler.mip_bias;
        if (static_cast<std::uint32_t>(retro_atomic_load_seq_cst_int(&shared->upscaler_serial)) ==
            serial) {
            request = read;
            serial_seen = serial;
            said_seen = ~said; // worked out again below
        }
    }
    if (said != said_seen) {
        said_seen = said;
        gpu_upscaler_size_t size;
        gpu_upscaler_size(&request, said >> 16, said & 0xFFFF, &size);
        const std::uint32_t now = size.upscaled ? size.width << 16 | size.height : 0;
        const float bias = gpu_upscaler_lod_bias(&request, &size);
        (void)retro_atomic_exchange_int(&upscaler_lod_bias, static_cast<int>(bias * 256.0f));
        if (now != wanted) {
            const bool was = wanted != 0;
            wanted = now;
            (void)retro_atomic_exchange_int(&upscaler_picture, static_cast<int>(now));
            (void)retro_atomic_exchange_int(&gpu_restart_wanted, 1);
            // Handed to the presenter again even where it is the size there is: the images
            // of that one have no depth or motion beside them
            (void)retro_atomic_exchange_int(&game_size_new, 1);
            if (now != 0) {
                LOG_INFO(Render, "The picture is made %ux%u for the frontend's upscaler",
                         size.width, size.height);
                (void)retro_atomic_exchange_int(&VideoCore::render_width,
                                                static_cast<int>(size.width));
            } else if (was) {
                // As the options have it again
                LOG_INFO(Render, "The picture is no longer made for the frontend's upscaler");
                (void)retro_atomic_exchange_int(&VideoCore::render_width,
                                                static_cast<int>(shared->options.render_width));
                const std::uint32_t back =
                    shared->options.follow_game_size != 0
                        ? said
                        : shared->options.width << 16 | shared->options.height;
                if (back != 0 && static_cast<std::uint32_t>(
                                     retro_atomic_exchange_int(&game_size, back)) != back) {
                    (void)retro_atomic_exchange_int(&game_size_new, 1);
                }
            }
        }
    }
    // The game's thread writes the game's own size when it says one (SetGameSize): the
    // upscaler's is put back over it
    if (wanted != 0 &&
        static_cast<std::uint32_t>(retro_atomic_load_seq_cst_int(&game_size)) != wanted) {
        (void)retro_atomic_exchange_int(&game_size, wanted);
        (void)retro_atomic_exchange_int(&game_size_new, 1);
    }
}

bool TakeGameSize(std::uint32_t& width, std::uint32_t& height) {
    if (shared) {
        UpscalerRefresh();
    }
    if (retro_atomic_exchange_int(&game_size_new, 0) == 0) {
        return false;
    }
    const std::uint32_t packed = static_cast<std::uint32_t>(retro_atomic_load_seq_cst_int(&game_size));
    width = packed >> 16;
    height = packed & 0xFFFF;
    return true;
}

bool GameSizePending() {
    return shared && shared->options.follow_game_size != 0 && static_cast<std::uint32_t>(retro_atomic_load_seq_cst_int(&game_size)) == 0;
}

std::uint8_t *AcquireFrameSlot(std::uint32_t &slot) {
  if (!shared || (GpuFramesWanted() && GameSizePending())) {
    return nullptr;
  }
  slot = frame_slots_claim(&emulator_frame_slots);
  return slot == FRAME_SLOTS_NONE ? nullptr : SharedFrame(shared, slot);
}

void ReleaseFrameSlot(std::uint32_t slot) {
  frame_slots_release(&emulator_frame_slots, slot);
}

void PublishFrameSlot(std::uint32_t slot, std::uint32_t width,
                      std::uint32_t height) {
  if (!shared || slot >= FRAME_SLOTS) {
    return;
  }
  shared->frame_size[slot].width = width;
  shared->frame_size[slot].height = height;
  frame_slots_publish(&emulator_frame_slots, slot);
  (void)retro_atomic_exchange_int(&frame_seen, 1);
}

void PushFrame(const void *pixels, std::uint32_t width, std::uint32_t height,
               bool in_order) {
  if (!shared || !pixels || width == 0 || height == 0 || width > MAX_WIDTH ||
      height > MAX_HEIGHT) {
    return;
  }
  // Until the game's size is known the images for the frontend are not made
  // yet, and it expects those, not frames in the shared memory
  if (GpuFramesWanted() && GameSizePending()) {
    return;
  }
  // Every slot taken by frames the GPU is still writing: this one is not shown
  const std::uint32_t slot = frame_slots_claim(&emulator_frame_slots);
  if (slot == FRAME_SLOTS_NONE) {
    return;
  }
  const std::size_t count = static_cast<std::size_t>(width) * height;
  if (shared->options.hdr_output != 0 && !in_order) {
    // The frames are A2B10G10R10; libretro's HDR10 has R and B the other way
    // round
    pixel_order_xrgb2101010(
        reinterpret_cast<std::uint32_t *>(SharedFrame(shared, slot)),
        static_cast<const std::uint32_t *>(pixels), count);
  } else {
    std::memcpy(SharedFrame(shared, slot), pixels, count * 4);
  }
  PublishFrameSlot(slot, width, height);
}

static bool FrontendGpuWritten(std::uint8_t *device_uuid);

bool GpuFramesWanted() {
#if defined(__linux__)
    return shared && shared->options.gpu_frames != 0 && shared->options.gpu_socket >= 0;
#elif defined(_WIN32)
    return shared && shared->options.gpu_frames != 0;
#else
    return false;
#endif
}

bool GpuFramesWantedDirect3D12() {
  return GpuFramesWanted() &&
         shared->options.gpu_frames_api == GPU_FRAMES_API_D3D12;
}

bool FrontendAdapter(std::uint8_t *adapter_luid) {
  // The same wait and the same place: a Direct3D 12 frontend writes its adapter
  // there
  std::uint8_t written[16];
  if (!GpuFramesWantedDirect3D12() || !FrontendGpuWritten(written)) {
    return false;
  }
  std::memcpy(adapter_luid, written, 8);
  return true;
}

bool FrontendGpu(std::uint8_t* device_uuid) {
  // A Direct3D 12 frontend's device is not one Vulkan's images are shared with
  return GpuFramesWanted() &&
         shared->options.gpu_frames_api == GPU_FRAMES_API_VULKAN &&
         FrontendGpuWritten(device_uuid);
}

static bool FrontendGpuWritten(std::uint8_t *device_uuid) {
  if (!GpuFramesWanted()) {
    return false;
  }
  // The frontend makes its device right after the game is loaded, and the
  // emulator gets here about as soon: five seconds is far more than the
  // frontend takes. Parked until the core writes it.
  const auto give_up =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  for (;;) {
    const int key = wakes.control.Prepare();
    const auto left = std::chrono::duration_cast<std::chrono::microseconds>(
        give_up - std::chrono::steady_clock::now());
    if (static_cast<std::uint32_t>(
            retro_atomic_load_seq_cst_int(&shared->frontend_gpu)) != 0 ||
        left.count() <= 0) {
      wakes.control.Cancel();
      break;
    }
    wakes.control.Wait(key, left.count());
  }
  if (static_cast<std::uint32_t>(
          retro_atomic_load_seq_cst_int(&shared->frontend_gpu)) != 1) {
    LOG_WARNING(Render_Vulkan, "The frontend's GPU is not known");
    return false;
  }
  std::memcpy(device_uuid, shared->frontend_gpu_uuid,
              sizeof(shared->frontend_gpu_uuid));
  return true;
}

std::uint32_t GpuFrameImages() {
    return FRAME_IMAGES;
}

bool ShareImages(const std::uint64_t* memory_handles, std::uint32_t count, std::uint32_t width,
                 std::uint32_t height, std::uint32_t format, std::uint32_t usage,
                 std::uint32_t memory_type, const std::uint64_t* allocation_sizes,
                 const std::uint8_t* device_uuid, const std::uint8_t* driver_uuid) {
#if defined(__linux__) || defined(_WIN32)
    if (!GpuFramesWanted() || count == 0 || count > FRAME_IMAGES || (retro_atomic_load_seq_cst_int(&gpu_frames_active) != 0)) {
        return false;
    }
    if (shared->options.gpu_frames_api != GPU_FRAMES_API_VULKAN) {
      // The frontend gave a Direct3D 12 device (the Direct3D 12 renderer was
      // asked for and could not be made): it opens none of Vulkan's
      return false;
    }
    GpuImagesMessage message{};
    message.magic = GPU_IMAGES_MAGIC;
    message.count = count;
    message.width = width;
    message.height = height;
    message.format = format;
    message.usage = usage;
    message.memory_type = memory_type;
    std::memcpy(message.allocation_size, allocation_sizes, count * sizeof(std::uint64_t));
    std::memcpy(message.device_uuid, device_uuid, sizeof(message.device_uuid));
    std::memcpy(message.driver_uuid, driver_uuid, sizeof(message.driver_uuid));
    // With a depth image and an image of motion vectors each (ShareImageInputs): their
    // handles and sizes follow the pictures'
    const bool inputs = share_inputs;
    share_inputs = false;
    const std::uint32_t handle_count = inputs ? count * 3 : count;
    if (inputs) {
        message.inputs = 1;
        message.depth_format = share_depth_format;
        message.motion_format = share_motion_format;
        message.inputs_usage = share_inputs_usage;
        std::memcpy(message.inputs_allocation_size, allocation_sizes + count,
                    2 * count * sizeof(std::uint64_t));
    }
    const int set = retro_atomic_load_seq_cst_int(&gpu_images_sets) + 1;
    message.set = static_cast<std::uint32_t>(set);

#if defined(_WIN32)
    // In the shared memory; the core duplicates the handles into its own process.
    shared->gpu_images = message;
    std::memcpy(shared->gpu_image_handles, memory_handles, handle_count * sizeof(std::uint64_t));
    (void)retro_atomic_exchange_int(&shared->gpu_images_ready, 1);
#else
    int descriptors[FRAME_IMAGE_HANDLES];
    for (std::uint32_t i = 0; i < handle_count; ++i) {
        descriptors[i] = static_cast<int>(memory_handles[i]);
    }
    iovec data{&message, sizeof(message)};
    alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int) * FRAME_IMAGE_HANDLES)]{};
    msghdr header{};
    header.msg_iov = &data;
    header.msg_iovlen = 1;
    header.msg_control = control;
    header.msg_controllen = CMSG_SPACE(sizeof(int) * handle_count);
    cmsghdr* part = CMSG_FIRSTHDR(&header);
    part->cmsg_level = SOL_SOCKET;
    part->cmsg_type = SCM_RIGHTS;
    part->cmsg_len = CMSG_LEN(sizeof(int) * handle_count);
    std::memcpy(CMSG_DATA(part), descriptors, sizeof(int) * handle_count);
    if (sendmsg(shared->options.gpu_socket, &header, MSG_NOSIGNAL) !=
        static_cast<ssize_t>(sizeof(message))) {
        LOG_ERROR(Render_Vulkan, "The images could not be sent to the frontend: %s",
                  std::strerror(errno));
        return false;
    }
#endif
    if (set == 1) {
        frame_images_init(&emulator_frame_images, &shared->frame_latest, &shared->frame_held,
                          &shared->frames_busy, FRAME_IMAGES);
    }
    // A later set goes on with the slots as they are: the frames of the set before that the
    // GPU is still drawing are published as its own, or not at all if their image has been
    // taken for a frame of this one, and the count of frames goes on from where it was
    (void)retro_atomic_exchange_int(&gpu_images_sets, set);
    (void)retro_atomic_exchange_int(&shared->gpu_images_set, set);
    (void)retro_atomic_exchange_int(&gpu_frames_active, 1);
    LOG_INFO(Render_Vulkan,
             "The picture is handed to the frontend on the GPU: %u images of %ux%u (set %d)", count,
             width, height, set);
    return true;
#else
    return false;
#endif
}

bool ShareImagesDirect3D12(const std::uint64_t *handles, std::uint32_t count,
                           std::uint32_t width, std::uint32_t height,
                           std::uint32_t format,
                           const std::uint8_t *adapter_luid,
                           std::uint32_t depth_format,
                           std::uint32_t motion_format) {
#if defined(_WIN32)
  if (!GpuFramesWantedDirect3D12() || count == 0 || count > FRAME_IMAGES ||
      (retro_atomic_load_seq_cst_int(&gpu_frames_active) != 0)) {
    return false;
  }
  GpuImagesMessage message{};
  message.magic = GPU_IMAGES_MAGIC;
  message.count = count;
  message.width = width;
  message.height = height;
  message.format = format;
  message.api = GPU_FRAMES_API_D3D12;
  message.inputs = depth_format != 0 && motion_format != 0 ? 1 : 0;
  message.depth_format = depth_format;
  message.motion_format = motion_format;
  const int set = retro_atomic_load_seq_cst_int(&gpu_images_sets) + 1;
  message.set = static_cast<std::uint32_t>(set);
  std::memcpy(message.device_uuid, adapter_luid, 8);
  // In the shared memory; the core duplicates the handles into its own process.
  shared->gpu_images = message;
  std::memcpy(shared->gpu_image_handles, handles,
              (message.inputs != 0 ? 3 : 1) * count * sizeof(std::uint64_t));
  (void)retro_atomic_exchange_int(&shared->gpu_images_ready, 1);
  if (set == 1) {
    frame_images_init(&emulator_frame_images, &shared->frame_latest,
                      &shared->frame_held, &shared->frames_busy, FRAME_IMAGES);
  }
  (void)retro_atomic_exchange_int(&gpu_images_sets, set);
  (void)retro_atomic_exchange_int(&shared->gpu_images_set, set);
  (void)retro_atomic_exchange_int(&gpu_frames_active, 1);
  LOG_INFO(Render,
           "The picture is handed to the frontend on the GPU (Direct3D 12): %u "
           "images of %ux%u (set %d)",
           count, width, height, set);
  return true;
#else
  (void)handles;
  (void)count;
  (void)width;
  (void)height;
  (void)format;
  (void)adapter_luid;
  (void)depth_format;
  (void)motion_format;
  return false;
#endif
}

bool GpuFramesActive() {
    // Until either side finds the images cannot be shared
    return (retro_atomic_load_seq_cst_int(&gpu_frames_active) != 0) &&
           static_cast<std::uint32_t>(retro_atomic_load_acquire_int(&shared->gpu_frames_state)) != GPU_FRAMES_FAILED;
}

void GpuFramesFailed(const char* why) {
    if (!GpuFramesWanted() ||
        static_cast<std::uint32_t>(retro_atomic_exchange_int(&shared->gpu_frames_state, GPU_FRAMES_FAILED)) == GPU_FRAMES_FAILED) {
        return;
    }
    LOG_WARNING(Render_Vulkan, "The picture goes through system memory: %s", why);
}

void GpuDeviceLost() {
    retro_atomic_store_release_int(&shared->gpu_device_lost, 1);
}

std::uint32_t AcquireImage(int &generation) {
  // Never waits (frame_slots.h): an image free, else one whose frame the GPU is
  // still drawing, taken over for this one
  const std::uint32_t image = frame_images_acquire(&emulator_frame_images, &generation);
  if (image < FRAME_IMAGES) {
      (void)retro_atomic_exchange_int(&gpu_image_frame_set[image],
                                      retro_atomic_load_seq_cst_int(&gpu_images_sets));
  }
  return image;
}

int GpuFramesRestart() {
    // Only for a size the frontend's upscaler brought about (UpscalerRefresh): a
    // game that changes its own size goes on being scaled into the images it has
    if (!shared || retro_atomic_load_seq_cst_int(&gpu_frames_active) == 0 ||
        retro_atomic_load_seq_cst_int(&gpu_restart_wanted) == 0 ||
        static_cast<std::uint32_t>(retro_atomic_load_seq_cst_int(&shared->gpu_frames_state)) ==
            GPU_FRAMES_FAILED) {
        return 0;
    }
    // And only once the core has the images of the set before and shows them:
    // its message is not written over
    if (static_cast<std::uint32_t>(retro_atomic_load_seq_cst_int(&shared->gpu_frames_state)) !=
            GPU_FRAMES_SHOWN ||
        retro_atomic_load_seq_cst_int(&shared->gpu_images_taken) !=
            retro_atomic_load_seq_cst_int(&gpu_images_sets)) {
        return -1;
    }
#if defined(_WIN32)
    // The handles of the set before stayed open for the core to duplicate, which it has
    // done: closed now, or the memory of that set would never be freed. The Direct3D 12
    // renderer's are its own to close (d3d12_output_images.c).
    const bool own = shared->options.gpu_frames_api == GPU_FRAMES_API_D3D12;
    for (std::uint32_t i = 0; i < FRAME_IMAGE_HANDLES; ++i) {
        if (shared->gpu_image_handles[i] != 0) {
            if (!own) {
                CloseImageMemory(shared->gpu_image_handles[i]);
            }
            shared->gpu_image_handles[i] = 0;
        }
    }
#endif
    (void)retro_atomic_exchange_int(&gpu_restart_wanted, 0);
    (void)retro_atomic_exchange_int(&gpu_frames_active, 0);
    return 1;
}

void RetryGameSize() {
    (void)retro_atomic_exchange_int(&game_size_new, 1);
}

bool UpscalerPicture() {
    return retro_atomic_load_seq_cst_int(&upscaler_picture) != 0;
}

float UpscalerLodBias() {
    return static_cast<float>(retro_atomic_load_seq_cst_int(&upscaler_lod_bias)) / 256.0f;
}

void UpscalerReady(bool ready, bool direct3d12) {
    if (shared) {
        // The Vulkan renderer's images of Direct3D 12's have no depth or motion beside them
        const std::uint32_t api = direct3d12 ? GPU_FRAMES_API_D3D12 : GPU_FRAMES_API_VULKAN;
        (void)retro_atomic_exchange_int(&shared->upscaler_ready,
                                        ready && shared->options.gpu_frames_api == api ? 1 : 0);
    }
}

void ShareImageInputs(std::uint32_t depth_format, std::uint32_t motion_format,
                      std::uint32_t usage) {
    share_inputs = true;
    share_depth_format = depth_format;
    share_motion_format = motion_format;
    share_inputs_usage = usage;
}

void PushImage(std::uint32_t image, int generation, std::uint32_t width, std::uint32_t height,
               const FrameInputs& inputs) {
    if (!shared || image >= FRAME_IMAGES ||
        !frame_images_publish(&emulator_frame_images, image, generation)) {
        // A newer frame took its image over: that one is published once it is done
        return;
    }
    shared->frame_size[image].width = width;
    shared->frame_size[image].height = height;
    // The frame that is this image's now is the one acquired last for it
    shared->frame_size[image].set =
        static_cast<std::uint32_t>(retro_atomic_load_seq_cst_int(&gpu_image_frame_set[image]));
    shared->frame_size[image].inputs = inputs.written;
    shared->frame_size[image].motion_scale_x = inputs.motion_scale_x;
    shared->frame_size[image].motion_scale_y = inputs.motion_scale_y;
    frame_images_published(&emulator_frame_images, image);
    (void)retro_atomic_exchange_int(&frame_seen, 1);
}

void ApplyCoreOptions() {
    if (!shared) {
        return;
    }
    const SharedOptions& options = shared->options;
    emu_settings_set_neo_mode(options.neo_mode != 0, false);
    emu_settings_set_is_circle_enter(options.circle_enter != 0, false);
    emu_settings_set_connected_to_network(options.network != 0, false);
    emu_settings_set_show_splash(options.show_splash != 0, false);
    emu_settings_set_window_width(options.width, false);
    emu_settings_set_window_height(options.height, false);
    (void)retro_atomic_exchange_int(&VideoCore::render_width, options.render_width);
    emu_settings_set_vblank_frequency(options.vblank_frequency, false);
    emu_settings_set_frontend_frame_rate(
        options.frame_rate ? options.frame_rate : 60, false);
    emu_settings_set_readbacks_mode(options.readbacks, false);
    emu_settings_set_readback_import(options.readback_import, false);
    emu_settings_set_direct_memory_access_enabled(
        options.direct_memory_access != 0, false);
    emu_settings_set_redzone_patches(options.red_zone != 0, false);
    emu_settings_set_show_fps_counter(options.show_fps != 0, false);
    emu_settings_set_volume_slider(options.volume, false);
    emu_settings_set_console_language(options.console_language, false);
    emu_settings_set_dev_kit_mode(options.dev_kit != 0, false);
    emu_settings_set_extra_dmem_in_mbytes(options.extra_dmem_mbytes, false);
    emu_settings_set_readback_linear_images_enabled(
        options.readback_linear_images != 0, false);
    emu_settings_set_pipeline_cache_enabled(options.shader_cache != 0, false);
    emu_settings_set_dump_shaders(options.dump_shaders != 0, false);
    emu_settings_set_sample_positions(options.sample_positions != 0, false);
    emu_settings_set_copy_gpu_buffers(options.copy_gpu_buffers != 0, false);
    emu_settings_set_draw_pipe(options.draw_pipe != 0, false);
    emu_settings_set_renderer(options.renderer, false);
    occ_book_set_all_visible(options.occlusion_visible != 0);
    kernel_spin_park_set(options.gpu_wait_spin == 0);
    emu_settings_set_async_shaders(options.async_shaders != 0, false);
    emu_settings_set_hdr_allowed(options.hdr_output != 0, false);
    emu_settings_set_hdr_paper_white(options.hdr_paper_white, false);
    emu_settings_set_hdr_max_nits(options.hdr_max_nits, false);
    emu_settings_set_hdr_min_nits(options.hdr_min_nits, false);
    emu_settings_set_trophy_popup_disabled(options.trophy_popup == 0, false);
    emu_settings_set_trophy_notification_side(
        trophy_sides[std::min(options.trophy_side, 3u)], false);
    emu_settings_set_trophy_notification_duration(
        static_cast<double>(options.trophy_seconds), false);
    emu_settings_set_log_enable(options.log_enable != 0, false);
    emu_settings_set_log_separate(options.log_separate != 0, false);
    emu_settings_set_log_sync(options.log_sync != 0, false);
    char serial[sizeof(options.patch_serial)];
    std::memcpy(serial, options.patch_serial, sizeof(serial));
    serial[sizeof(serial) - 1] = '\0';
    MemoryPatcher::SetCatalogPatches(serial, options.patches_on,
                                     options.patch_rates);
}

void SetRumble(std::uint32_t pad, std::uint8_t small_motor, std::uint8_t large_motor) {
    if (shared && pad < MAX_PADS) {
        retro_atomic_store_release_int(&shared->rumble[pad],
                                       small_motor | (static_cast<std::uint32_t>(large_motor) << 8));
    }
}


// The frames of the game's time started (FrameThread), which its vblanks follow
std::uint32_t VblankTicks() {
    return shared ? static_cast<std::uint32_t>(retro_atomic_load_acquire_int(&admitted_ticks))
                  : 0;
}

void WakeVblankWaits() {
  if (shared) {
    wakes.vblank.Notify();
  }
}

bool WaitVblankTicks(std::uint32_t seen, retro_atomic_int_t *stop) {
  if (!shared) {
    return false;
  }
  for (;;) {
    const int key = wakes.vblank.Prepare();
    if (retro_atomic_load_acquire_int(stop) != 0 ||
        retro_atomic_load_acquire_int(&shared->quit) != 0) {
      wakes.vblank.Cancel();
      return false;
    }
    if (static_cast<std::uint32_t>(retro_atomic_load_acquire_int(&admitted_ticks)) != seen) {
      wakes.vblank.Cancel();
      return true;
    }
    wakes.vblank.Wait(key);
  }
}

} // namespace Libretro

extern "C" uint32_t libretro_vblank_ticks(void) {
  return Libretro::VblankTicks();
}

extern "C" bool libretro_wait_vblank_ticks(uint32_t seen, retro_atomic_int_t* stop) {
  return Libretro::WaitVblankTicks(seen, stop);
}

extern "C" void libretro_wake_vblank_waits(void) {
  Libretro::WakeVblankWaits();
}

// The controllers' (input/controller.c) way to the frontend's rumble
extern "C" void libretro_set_rumble(uint32_t pad, uint8_t small_motor,
                                    uint8_t large_motor) {
  Libretro::SetRumble(pad, small_motor, large_motor);
}

#ifdef _WIN32

namespace {

DWORD WINAPI EmulatorThread(LPVOID argument) {
    return static_cast<DWORD>(RunEmulator(static_cast<const char*>(argument)));
}

} // namespace

// rundll32's entry: rundll32.exe "<core>",retro_host_main <name of the file mapping>. The
// emulator gets a thread with the stack upstream gives its executable's main thread - 2 MB,
// committed, where rundll32's own is the default - and this one waits for it.
extern "C" __declspec(dllexport) void CALLBACK retro_host_main(HWND, HINSTANCE, LPSTR command_line,
                                                               int) {
    static std::string argument;
    argument = command_line ? command_line : "";
    const auto first = argument.find_first_not_of(" \t\"");
    const auto last = argument.find_last_not_of(" \t\"\r\n");
    argument = first == std::string::npos ? "" : argument.substr(first, last - first + 1);

    const HANDLE thread =
        CreateThread(nullptr, 0x200000, EmulatorThread, argument.data(), 0, nullptr);
    if (!thread) {
        ExitProcess(2);
    }
    WaitForSingleObject(thread, INFINITE);
    DWORD code = 0;
    GetExitCodeThread(thread, &code);
    ExitProcess(code);
}

#else

// The launcher's entry (host_main.c): the number of the shared memory's descriptor.
extern "C" RETRO_API int retro_host_main(const char* argument) {
    return RunEmulator(argument ? argument : "");
}

#endif
