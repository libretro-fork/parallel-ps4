/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* An image of the Direct3D 12 renderer (d3d12_image.c), run for real through vkd3d: texels
 * written straight into the upload buffer, copied into levels and layers by the GPU, copied
 * out again and compared; a level cleared through a target view and read back; depth
 * cleared through a depth view and read back; views of every shape made. */

#include <stdio.h>
#include <string.h>

#include "video_core/renderer_d3d12/d3d12_commands.h"
#include "video_core/renderer_d3d12/d3d12_descriptors.h"
#include "video_core/renderer_d3d12/d3d12_image.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("d3d12_image_test: %s\n", what);
        failures++;
    }
}

static d3d12_device_t device;
static d3d12_commands_t commands;
static d3d12_stream_buffer_t stream;
static ID3D12Resource* readback;
#define READBACK_BYTES (256u * 1024u)

static ID3D12Resource* readback_create(void) {
    D3D12_HEAP_PROPERTIES heap;
    D3D12_RESOURCE_DESC desc;
    ID3D12Resource* buffer = NULL;
    memset(&heap, 0, sizeof(heap));
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    memset(&desc, 0, sizeof(desc));
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = READBACK_BYTES;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(ID3D12Device_CreateCommittedResource(
            device.device, &heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
            NULL, &IID_ID3D12Resource, (void**)&buffer))) {
        return NULL;
    }
    return buffer;
}

/* Gives the batch to the GPU and waits for it: the test reads what it wrote */
static void run_batch(void) {
    const uint64_t mark = d3d12_commands_submit(&commands, &device);
    d3d12_stream_buffer_commit(&stream, mark);
    d3d12_device_wait(&device, mark);
}

static const uint8_t* readback_map(void) {
    D3D12_RANGE range;
    void* mapped = NULL;
    range.Begin = 0;
    range.End = READBACK_BYTES;
    if (FAILED(ID3D12Resource_Map(readback, 0, &range, &mapped))) {
        return NULL;
    }
    return (const uint8_t*)mapped;
}

static void readback_unmap(void) {
    D3D12_RANGE range;
    range.Begin = 0;
    range.End = 0;
    ID3D12Resource_Unmap(readback, 0, &range);
}

static uint8_t texel_byte(uint32_t seed, uint32_t x, uint32_t y, uint32_t channel) {
    return (uint8_t)(seed + x * 5u + y * 11u + channel * 3u);
}

static int upload_pattern(d3d12_image_t* image, ID3D12GraphicsCommandList* list, uint32_t mip,
                          uint32_t layer, uint32_t seed) {
    d3d12_image_upload_t upload;
    int needs_submit = 0;
    uint32_t x;
    uint32_t y;
    if (!d3d12_image_upload_begin(image, &device, &stream, mip, layer, &upload, &needs_submit)) {
        return 0;
    }
    for (y = 0; y < upload.row_count; y++) {
        uint8_t* const row = upload.texels + (size_t)y * upload.row_pitch;
        for (x = 0; x < upload.row_bytes; x++) {
            row[x] = texel_byte(seed, x / 4u, y, x % 4u);
        }
    }
    d3d12_image_upload_end(image, list, &stream, &upload);
    return 1;
}

static uint32_t pattern_wrong(const uint8_t* bytes, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT* placed,
                              uint32_t width, uint32_t height, uint32_t seed) {
    uint32_t wrong = 0;
    uint32_t x;
    uint32_t y;
    for (y = 0; y < height; y++) {
        const uint8_t* const row =
            bytes + (size_t)placed->Offset + (size_t)y * placed->Footprint.RowPitch;
        for (x = 0; x < width * 4u; x++) {
            if (row[x] != texel_byte(seed, x / 4u, y, x % 4u)) {
                wrong++;
            }
        }
    }
    return wrong;
}

static void test_levels_and_layers(d3d12_descriptor_pool_t* targets,
                                   d3d12_descriptor_pool_t* views) {
    static const float colour[4] = {1.0f, 0.5f, 0.0f, 1.0f};
    d3d12_image_t image;
    d3d12_image_desc_t desc;
    d3d12_image_view_desc_t view;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT placed[3];
    ID3D12GraphicsCommandList* list;
    D3D12_CPU_DESCRIPTOR_HANDLE target;
    const uint8_t* bytes;
    uint32_t target_number;
    memset(&desc, 0, sizeof(desc));
    desc.format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.dimensions = 2;
    desc.sample_count = 1;
    desc.mip_count = 3;
    desc.depth_or_layers = 2;
    desc.width = 64;
    desc.height = 32;
    desc.usage = D3D12_IMAGE_TARGET;
    check(d3d12_image_create(&image, &device, &desc), "an image of three levels and two layers");
    if (!image.resource) {
        return;
    }
    check(image.state == D3D12_RESOURCE_STATE_COMMON &&
              d3d12_image_subresource(&image, 1, 1) == 4 &&
              d3d12_image_subresource(&image, 2, 0) == 2,
          "its state, and how its levels and layers are numbered");

    list = d3d12_commands_begin(&commands, &device);
    check(upload_pattern(&image, list, 0, 0, 10) && upload_pattern(&image, list, 1, 1, 90),
          "two levels written straight into the upload buffer");
    check(image.state == D3D12_RESOURCE_STATE_COPY_DEST, "the image is being copied into");
    /* The smallest level of the first layer is drawn into: cleared, through a target view */
    target_number = d3d12_descriptor_pool_take(targets);
    target = d3d12_descriptor_pool_handle(targets, target_number);
    memset(&view, 0, sizeof(view));
    view.view_kind = D3D12_IMAGE_VIEW_2D;
    view.first_mip = 2;
    view.mip_count = 1;
    view.layer_count = 1;
    d3d12_image_view_target(&image, &device, &view, target);
    d3d12_image_transition(&image, list, D3D12_RESOURCE_STATE_RENDER_TARGET);
    ID3D12GraphicsCommandList_ClearRenderTargetView(list, target, colour, 0, NULL);
    check(d3d12_image_copy_out(&image, &device, list, 0, 0, readback, 0, &placed[0]) != 0 &&
              d3d12_image_copy_out(&image, &device, list, 1, 1, readback, 64u * 1024u,
                                   &placed[1]) != 0 &&
              d3d12_image_copy_out(&image, &device, list, 2, 0, readback, 128u * 1024u,
                                   &placed[2]) != 0,
          "three levels copied out for reading");
    check(image.state == D3D12_RESOURCE_STATE_COPY_SOURCE, "the image is being copied from");
    run_batch();
    bytes = readback_map();
    if (bytes) {
        const uint8_t* const cleared = bytes + (size_t)placed[2].Offset;
        check(placed[0].Footprint.Width == 64 && placed[0].Footprint.Height == 32 &&
                  placed[1].Footprint.Width == 32 && placed[1].Footprint.Height == 16 &&
                  placed[2].Footprint.Width == 16 && placed[2].Footprint.Height == 8,
              "each level's size");
        check(pattern_wrong(bytes, &placed[0], 64, 32, 10) == 0,
              "the first level of the first layer is what was written");
        check(pattern_wrong(bytes, &placed[1], 32, 16, 90) == 0,
              "the second level of the second layer is what was written");
        check(cleared[0] == 255 && (cleared[1] == 127 || cleared[1] == 128) && cleared[2] == 0 &&
                  cleared[3] == 255 &&
                  memcmp(cleared, cleared + (size_t)7 * placed[2].Footprint.RowPitch + 60, 4) == 0,
              "the level drawn into is the colour it was cleared to, from end to end");
        readback_unmap();
    } else {
        check(0, "the buffer read back");
    }

    /* Views shaders sample: all of it, one layer's two levels, and moved components */
    memset(&view, 0, sizeof(view));
    view.view_kind = D3D12_IMAGE_VIEW_2D_ARRAY;
    view.mip_count = 3;
    view.layer_count = 2;
    d3d12_image_view_sampled(&image, &device, &view,
                             d3d12_descriptor_pool_handle(views, d3d12_descriptor_pool_take(views)));
    view.view_kind = D3D12_IMAGE_VIEW_2D;
    view.first_mip = 1;
    view.mip_count = 2;
    view.first_layer = 1;
    view.layer_count = 1;
    view.component_mapping = (uint32_t)D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(2, 1, 0, 5);
    d3d12_image_view_sampled(&image, &device, &view,
                             d3d12_descriptor_pool_handle(views, d3d12_descriptor_pool_take(views)));
    d3d12_descriptor_pool_give_back(targets, target_number);
    d3d12_image_destroy(&image);
    check(image.resource == NULL, "an image let go");
}

static void test_depth(d3d12_descriptor_pool_t* depths, d3d12_descriptor_pool_t* views) {
    d3d12_image_t image;
    d3d12_image_desc_t desc;
    d3d12_image_view_desc_t view;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT placed;
    D3D12_CPU_DESCRIPTOR_HANDLE depth;
    ID3D12GraphicsCommandList* list;
    const uint8_t* bytes;
    memset(&desc, 0, sizeof(desc));
    desc.format = DXGI_FORMAT_D32_FLOAT;
    desc.dimensions = 2;
    desc.sample_count = 1;
    desc.mip_count = 1;
    desc.depth_or_layers = 1;
    desc.width = 32;
    desc.height = 32;
    desc.usage = D3D12_IMAGE_DEPTH;
    check(d3d12_image_create(&image, &device, &desc) &&
              image.resource_desc.Format == DXGI_FORMAT_R32_TYPELESS,
          "a depth image, its resource typeless");
    if (!image.resource) {
        return;
    }
    memset(&view, 0, sizeof(view));
    view.view_kind = D3D12_IMAGE_VIEW_2D;
    view.mip_count = 1;
    view.layer_count = 1;
    depth = d3d12_descriptor_pool_handle(depths, d3d12_descriptor_pool_take(depths));
    d3d12_image_view_depth(&image, &device, &view, 0, depth);
    d3d12_image_view_depth(&image, &device, &view, 1,
                           d3d12_descriptor_pool_handle(depths, d3d12_descriptor_pool_take(depths)));
    /* And sampled, as the format that reads depth */
    d3d12_image_view_sampled(&image, &device, &view,
                             d3d12_descriptor_pool_handle(views, d3d12_descriptor_pool_take(views)));
    list = d3d12_commands_begin(&commands, &device);
    d3d12_image_transition(&image, list, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    ID3D12GraphicsCommandList_ClearDepthStencilView(list, depth, D3D12_CLEAR_FLAG_DEPTH, 0.25f,
                                                    0, 0, NULL);
    check(d3d12_image_copy_out(&image, &device, list, 0, 0, readback, 0, &placed) != 0,
          "depth copied out for reading");
    run_batch();
    bytes = readback_map();
    if (bytes) {
        float first;
        float last;
        memcpy(&first, bytes + (size_t)placed.Offset, sizeof(first));
        memcpy(&last, bytes + (size_t)placed.Offset + (size_t)31 * placed.Footprint.RowPitch + 124,
               sizeof(last));
        check(first == 0.25f && last == 0.25f, "the depth is what it was cleared to");
        readback_unmap();
    }
    d3d12_image_destroy(&image);
}

static void test_shapes(d3d12_descriptor_pool_t* views) {
    d3d12_image_t image;
    d3d12_image_desc_t desc;
    d3d12_image_view_desc_t view;
    d3d12_image_upload_t upload;
    int needs_submit = 0;
    /* Compressed: rows of blocks */
    memset(&desc, 0, sizeof(desc));
    desc.format = DXGI_FORMAT_BC1_UNORM;
    desc.dimensions = 2;
    desc.sample_count = 1;
    desc.mip_count = 1;
    desc.depth_or_layers = 1;
    desc.width = 16;
    desc.height = 16;
    check(d3d12_image_create(&image, &device, &desc), "a compressed image");
    if (image.resource) {
        d3d12_commands_begin(&commands, &device);
        check(d3d12_image_upload_begin(&image, &device, &stream, 0, 0, &upload, &needs_submit) &&
                  upload.row_count == 4 && upload.row_bytes == 32 && upload.row_pitch >= 32 &&
                  upload.slice_count == 1 && upload.placed.Offset % 512u == 0,
              "a compressed level: four rows of four blocks, where the device wants them");
        run_batch();
        d3d12_image_destroy(&image);
    }
    /* A volume: slices, and no layers */
    desc.format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.dimensions = 3;
    desc.width = 8;
    desc.height = 8;
    desc.depth_or_layers = 4;
    desc.mip_count = 2;
    check(d3d12_image_create(&image, &device, &desc), "a volume");
    if (image.resource) {
        d3d12_commands_begin(&commands, &device);
        check(d3d12_image_subresource(&image, 1, 3) == 1, "a volume's levels have no layers");
        check(d3d12_image_upload_begin(&image, &device, &stream, 0, 0, &upload, &needs_submit) &&
                  upload.slice_count == 4 && upload.row_count == 8 && upload.row_bytes == 32,
              "a volume's level: its slices one after another");
        check(d3d12_image_upload_begin(&image, &device, &stream, 1, 0, &upload, &needs_submit) &&
                  upload.slice_count == 2 && upload.row_count == 4,
              "and half as many at the next level");
        run_batch();
        memset(&view, 0, sizeof(view));
        view.view_kind = D3D12_IMAGE_VIEW_3D;
        view.mip_count = 2;
        d3d12_image_view_sampled(
            &image, &device, &view,
            d3d12_descriptor_pool_handle(views, d3d12_descriptor_pool_take(views)));
        d3d12_image_destroy(&image);
    }
    /* A cube, viewed under two number formats, and written by shaders */
    desc.format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.dimensions = 2;
    desc.width = 16;
    desc.height = 16;
    desc.depth_or_layers = 6;
    desc.mip_count = 1;
    desc.usage = D3D12_IMAGE_MUTABLE | D3D12_IMAGE_WRITTEN;
    check(d3d12_image_create(&image, &device, &desc) &&
              image.resource_desc.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS &&
              (image.resource_desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS),
          "an image for more than one number format: its resource in the format's family");
    if (image.resource) {
        memset(&view, 0, sizeof(view));
        view.view_kind = D3D12_IMAGE_VIEW_CUBE;
        view.mip_count = 1;
        view.layer_count = 6;
        d3d12_image_view_sampled(
            &image, &device, &view,
            d3d12_descriptor_pool_handle(views, d3d12_descriptor_pool_take(views)));
        view.format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        d3d12_image_view_sampled(
            &image, &device, &view,
            d3d12_descriptor_pool_handle(views, d3d12_descriptor_pool_take(views)));
        view.format = DXGI_FORMAT_R8G8B8A8_UNORM;
        view.view_kind = D3D12_IMAGE_VIEW_2D_ARRAY;
        d3d12_image_view_written(
            &image, &device, &view,
            d3d12_descriptor_pool_handle(views, d3d12_descriptor_pool_take(views)));
        d3d12_image_destroy(&image);
    }
    /* What is no image */
    desc.width = 0;
    check(!d3d12_image_create(&image, &device, &desc) && image.resource == NULL,
          "no image of no width");
    desc.width = 16;
    desc.usage = D3D12_IMAGE_DEPTH;
    check(!d3d12_image_create(&image, &device, &desc) && image.resource == NULL,
          "no depth image of a format that is not depth");
}

int main(void) {
    d3d12_descriptor_pool_t targets;
    d3d12_descriptor_pool_t depths;
    d3d12_descriptor_pool_t views;
    char why[96];
    why[0] = 0;
    if (!d3d12_device_create(&device, NULL, why, sizeof(why))) {
        printf("d3d12_image_test: skipped, %s\n", why);
        return 0;
    }
    readback = readback_create();
    if (!d3d12_commands_create(&commands, &device) ||
        !d3d12_stream_buffer_create(&stream, &device, 1024u * 1024u) || !readback ||
        !d3d12_descriptor_pool_create(&targets, &device, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 8) ||
        !d3d12_descriptor_pool_create(&depths, &device, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 8) ||
        !d3d12_descriptor_pool_create(&views, &device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                                      32)) {
        printf("d3d12_image_test: the device gives too little to test with\n");
        return 1;
    }
    test_levels_and_layers(&targets, &views);
    test_depth(&depths, &views);
    test_shapes(&views);
    d3d12_device_wait(&device, d3d12_device_mark(&device));
    d3d12_descriptor_pool_destroy(&views);
    d3d12_descriptor_pool_destroy(&depths);
    d3d12_descriptor_pool_destroy(&targets);
    ID3D12Resource_Release(readback);
    d3d12_stream_buffer_destroy(&stream);
    d3d12_commands_destroy(&commands);
    d3d12_device_destroy(&device);
    if (failures) {
        return 1;
    }
    printf("d3d12_image_test: ok\n");
    return 0;
}
