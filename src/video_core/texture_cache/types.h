// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/slot_vector.h"
#include "common/types.h"
#include "video_core/texture_cache/image_shape.h"
#include "video_core/texture_cache/view_shape.h"

inline bool operator==(const image_shape_extent_t& a, const image_shape_extent_t& b) {
    return a.width == b.width && a.height == b.height && a.depth == b.depth;
}
inline bool operator==(const image_shape_parts_t& a, const image_shape_parts_t& b) {
    return a.levels == b.levels && a.layers == b.layers;
}
/// Ordered by levels, then layers
inline bool operator<(const image_shape_parts_t& a, const image_shape_parts_t& b) {
    return a.levels != b.levels ? a.levels < b.levels : a.layers < b.layers;
}
inline bool operator==(const view_shape_base_t& a, const view_shape_base_t& b) {
    return a.level == b.level && a.layer == b.layer;
}

namespace VideoCore {

using ImageId = Common::SlotId;
using ImageViewId = Common::SlotId;
using SamplerId = Common::SlotId;

struct Offset2D {
    s32 x;
    s32 y;
};

struct Offset3D {
    s32 x;
    s32 y;
    s32 z;
};

struct Region2D {
    Offset2D start;
    Offset2D end;
};

struct Extent2D {
    u32 width;
    u32 height;

    bool operator==(const Extent2D& other) const {
        return width == other.width && height == other.height;
    }
};

using Extent3D = image_shape_extent_t;

struct SubresourceLayers {
    s32 base_level = 0;
    s32 base_layer = 0;
    s32 num_layers = 1;
};

using SubresourceBase = view_shape_base_t;

using SubresourceExtent = image_shape_parts_t;

/// view_shape_range_t, which is what is asked for of the ranges below, of one level and layer
struct SubresourceRange : view_shape_range_t {
    SubresourceRange() : view_shape_range_t{{0, 0}, {1, 1}} {}
    SubresourceRange(SubresourceBase base, SubresourceExtent extent)
        : view_shape_range_t{base, extent} {}
};

struct ImageCopy {
    SubresourceLayers src_subresource;
    SubresourceLayers dst_subresource;
    Offset3D src_offset;
    Offset3D dst_offset;
    Extent3D extent;
};

struct BufferImageCopy {
    size_t buffer_offset;
    size_t buffer_size;
    u32 buffer_row_length;
    u32 buffer_image_height;
    SubresourceLayers image_subresource;
    Offset3D image_offset;
    Extent3D image_extent;
};

struct BufferCopy {
    u64 src_offset;
    u64 dst_offset;
    size_t size;
};

} // namespace VideoCore
