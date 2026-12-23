// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstdint>

#include "libretro.h"

namespace Libretro {
struct SharedState;
class SharedWake;
}

// The picture handed to the frontend on the GPU, in the frontend's process
// (gpu_frames.cpp): the emulator's finished images are imported into the
// frontend's Vulkan device and shown from there, in place of being read back
// into system memory and uploaded again. Linux and Windows, and a frontend
// whose video driver is Vulkan. With the emulator's Direct3D 12 renderer, or a
// frontend that stays on its Direct3D 12 driver (Windows), it is the frontend's
// Direct3D 12 device they are opened in instead (gpu_frames_d3d12.h), and every
// function here does that side's part.
namespace Libretro::GpuFrames {

/// Asks the frontend for a Vulkan context, in retro_load_game, whatever its
/// video driver: a frontend that can switches to its Vulkan driver; and for a
/// Direct3D 12 one if it does not (Windows). False when it gives neither: the picture then goes through system memory as software
/// frames. @direct3d12_renderer: the emulator draws with Direct3D 12, and it is
/// a Direct3D 12 context that is asked for.
bool Request(retro_environment_t environment, retro_log_printf_t log,
             bool direct3d12_renderer);

/// The context the frontend gave is Direct3D 12's.
bool Direct3D12();

/// The memory shared with the emulator, in which it is told which GPU the frontend is on, and
/// the wake that tells it. nullptr once that memory is gone.
void SetShared(SharedState* shared, SharedWake* wake);

/// Takes what the emulator has handed over about its images: on Linux over the socket, on
/// Windows in the shared memory, with handles to duplicate from the emulator's process.
void Receive(int socket, void* emulator_process);

/// Shows the image in a slot, or the last one again when there is none to show yet.
/// @inputs and the motion vectors' scale are the frame's (SharedState::frame_size), and
/// @number which frame it is, counted by one: the same again for one shown again.
void Show(retro_video_refresh_t video, std::uint32_t slot, std::uint32_t set, std::uint32_t inputs,
          const float motion_scale[2], std::uint32_t number, bool have_frame, unsigned width,
          unsigned height);
/// Whether a frame in an image of @set (SharedState::frame_size) can be shown: the set is the
/// one opened in the frontend's device, or the one before it, still kept. A frame of a set
/// the emulator has only just sent is taken at a later retro_run.
bool HasSet(std::uint32_t set);

/// Where the images cannot be shared: a frame read back into the shared memory
/// (XRGB8888, or XRGB2101010 after SetTenBitPixels; width * 4 bytes a row),
/// uploaded into an image of the frontend's device and shown from there.
void ShowPixels(retro_video_refresh_t video, const void* pixels, unsigned width, unsigned height);

/// The frames in the shared memory are XRGB2101010 (HDR10) instead of XRGB8888:
/// set in retro_load_game, before any is shown.
void SetTenBitPixels(bool ten_bit);

/// The emulator's images are imported, and frames are shown from them.
bool Shared();

/// The frames the frontend has in flight on the GPU at most (its sync indices); 0 without a
/// Vulkan context
std::uint32_t FramesInFlight();

/// Why the picture cannot be handed over on the GPU, once that is known; nullptr otherwise.
const char* Failure();

/// Content closed: everything imported is let go.
void Close();

} // namespace Libretro::GpuFrames
