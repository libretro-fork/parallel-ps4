/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The identifiers of Direct3D 12's interfaces, which every request for one names: defined
 * here, once, from the headers' own list, so that the renderer links against no library for
 * them. */

#define INITGUID

#include "video_core/renderer_d3d12/d3d12_platform.h"

/* A translation unit has to declare something */
extern const int d3d12_guids_defined;
const int d3d12_guids_defined = 1;
