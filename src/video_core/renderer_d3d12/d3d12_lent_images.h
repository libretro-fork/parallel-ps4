/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The output images of the Vulkan renderer when the frontend draws with Direct3D 12
 * (Windows): a Direct3D 12 device cannot open an image of Vulkan's, but a Vulkan device can
 * open one of Direct3D 12's. So they are made here, on the frontend's adapter, and both open
 * them by their handles: the frame goes over on the GPU, not through system memory.
 *
 * Nothing of Direct3D 12's in this header: C++ that knows Vulkan alone includes it. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_LENT_IMAGES_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_LENT_IMAGES_H

#include <stddef.h>
#include <stdint.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* DXGI's numbers of the two formats the output images are made in */
#define D3D12_LENT_FORMAT_R10G10B10A2 24u
#define D3D12_LENT_FORMAT_B8G8R8A8 87u

/* Makes @count images @width by @height of @format (DXGI's number) on the adapter numbered
 * @adapter_luid (8 bytes), and writes a handle to each into @handles, which are the caller's
 * to close: an image lives for as long as a handle to it, or a device that opened it, does.
 * They allow simultaneous access, so they are never compressed and need no transition to be
 * read by another device. Returns 0, with no handle left open and the reason in @why, when
 * they cannot be made. */
int d3d12_lent_images_create(const uint8_t* adapter_luid, uint32_t width, uint32_t height,
                             uint32_t count, uint32_t format, uint64_t* handles, char* why,
                             size_t why_size);

RETRO_END_DECLS

#endif
