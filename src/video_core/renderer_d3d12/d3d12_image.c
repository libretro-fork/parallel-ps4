/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_d3d12/d3d12_image.h"

#include <string.h>

#include "video_core/renderer_d3d12/liverpool_to_d3d12.h"

int d3d12_image_create(d3d12_image_t* image, d3d12_device_t* device,
                       const d3d12_image_desc_t* desc) {
    D3D12_HEAP_PROPERTIES heap;
    D3D12_RESOURCE_DESC* const resource_desc = &image->resource_desc;
    uint32_t flags = 0;
    memset(image, 0, sizeof(*image));
    if (desc->width == 0 || desc->height == 0 || desc->depth_or_layers == 0 ||
        desc->mip_count == 0 || desc->dimensions < 1 || desc->dimensions > 3) {
        return 0;
    }
    image->desc = *desc;
    resource_desc->Dimension = desc->dimensions == 1   ? D3D12_RESOURCE_DIMENSION_TEXTURE1D
                               : desc->dimensions == 2 ? D3D12_RESOURCE_DIMENSION_TEXTURE2D
                                                       : D3D12_RESOURCE_DIMENSION_TEXTURE3D;
    resource_desc->Width = desc->width;
    resource_desc->Height = desc->height;
    resource_desc->DepthOrArraySize = desc->depth_or_layers;
    resource_desc->MipLevels = desc->mip_count;
    resource_desc->SampleDesc.Count = desc->sample_count ? desc->sample_count : 1u;
    if (desc->usage & D3D12_IMAGE_DEPTH) {
        /* Typeless, so that the depth can be sampled as well as tested against */
        resource_desc->Format = liverpool_d3d12_depth_resource_format((DXGI_FORMAT)desc->format);
        flags |= D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    } else {
        resource_desc->Format = (desc->usage & D3D12_IMAGE_MUTABLE)
                                    ? liverpool_d3d12_typeless_format((DXGI_FORMAT)desc->format)
                                    : (DXGI_FORMAT)desc->format;
        if (desc->usage & D3D12_IMAGE_TARGET) {
            flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        }
    }
    if (desc->usage & D3D12_IMAGE_WRITTEN) {
        flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    }
    resource_desc->Flags = (D3D12_RESOURCE_FLAGS)flags;
    if (resource_desc->Format == DXGI_FORMAT_UNKNOWN) {
        memset(image, 0, sizeof(*image));
        return 0;
    }
    memset(&heap, 0, sizeof(heap));
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    if (FAILED(ID3D12Device_CreateCommittedResource(
            device->device, &heap, D3D12_HEAP_FLAG_NONE, resource_desc, D3D12_RESOURCE_STATE_COMMON,
            NULL, &IID_ID3D12Resource, (void**)&image->resource))) {
        memset(image, 0, sizeof(*image));
        return 0;
    }
    image->state = D3D12_RESOURCE_STATE_COMMON;
    image->resource_number = ++device->resource_count;
    return 1;
}

void d3d12_image_destroy(d3d12_image_t* image) {
    if (image->resource) {
        ID3D12Resource_Release(image->resource);
    }
    memset(image, 0, sizeof(*image));
}

void d3d12_image_transition(d3d12_image_t* image, ID3D12GraphicsCommandList* list,
                            D3D12_RESOURCE_STATES state) {
    D3D12_RESOURCE_BARRIER barrier;
    if (image->state == state) {
        return;
    }
    memset(&barrier, 0, sizeof(barrier));
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = image->resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = image->state;
    barrier.Transition.StateAfter = state;
    ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &barrier);
    image->state = state;
}

uint32_t d3d12_image_subresource(const d3d12_image_t* image, uint32_t mip, uint32_t layer) {
    /* A volume has no layers: its slices are in the level */
    return image->desc.dimensions == 3 ? mip : mip + layer * image->desc.mip_count;
}

/* How the device wants a level laid out in a buffer, from @offset on */
static uint64_t d3d12_image_footprint(const d3d12_image_t* image, d3d12_device_t* device,
                                      uint32_t subresource, uint64_t offset,
                                      D3D12_PLACED_SUBRESOURCE_FOOTPRINT* placed, UINT* row_count,
                                      UINT64* row_bytes) {
    UINT64 total = 0;
    ID3D12Device_GetCopyableFootprints(device->device, &image->resource_desc, subresource, 1,
                                       offset, placed, row_count, row_bytes, &total);
    return total;
}

uint64_t d3d12_image_upload_layout(const d3d12_image_t* image, d3d12_device_t* device, uint32_t mip,
                                   uint32_t layer, d3d12_image_upload_t* upload) {
    UINT row_count = 0;
    UINT64 row_bytes = 0;
    uint64_t total;
    memset(upload, 0, sizeof(*upload));
    upload->subresource = d3d12_image_subresource(image, mip, layer);
    total = d3d12_image_footprint(image, device, upload->subresource, 0, &upload->placed,
                                  &row_count, &row_bytes);
    if (total == 0 || total == ~(uint64_t)0) {
        return 0;
    }
    upload->row_pitch = upload->placed.Footprint.RowPitch;
    upload->row_bytes = (uint32_t)row_bytes;
    upload->row_count = row_count;
    upload->slice_count = upload->placed.Footprint.Depth;
    return total;
}

int d3d12_image_upload_begin(const d3d12_image_t* image, d3d12_device_t* device,
                             d3d12_stream_buffer_t* stream, uint32_t mip, uint32_t layer,
                             d3d12_image_upload_t* upload, int* needs_submit) {
    const uint64_t total = d3d12_image_upload_layout(image, device, mip, layer, upload);
    uint64_t offset = 0;
    void* texels;
    *needs_submit = 0;
    if (total == 0) {
        return 0;
    }
    texels = d3d12_stream_buffer_take(stream, device, total, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT,
                                      &offset, needs_submit);
    if (!texels) {
        return 0;
    }
    upload->placed.Offset = offset;
    upload->texels = (uint8_t*)texels;
    return 1;
}

void d3d12_image_upload_end(d3d12_image_t* image, ID3D12GraphicsCommandList* list,
                            const d3d12_stream_buffer_t* stream,
                            const d3d12_image_upload_t* upload) {
    d3d12_image_upload_from(image, list, stream->resource, upload->placed.Offset, upload);
}

void d3d12_image_upload_from(d3d12_image_t* image, ID3D12GraphicsCommandList* list,
                             ID3D12Resource* buffer, uint64_t offset,
                             const d3d12_image_upload_t* upload) {
    D3D12_TEXTURE_COPY_LOCATION from;
    D3D12_TEXTURE_COPY_LOCATION to;
    memset(&from, 0, sizeof(from));
    memset(&to, 0, sizeof(to));
    from.pResource = buffer;
    from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    from.PlacedFootprint = upload->placed;
    from.PlacedFootprint.Offset = offset;
    to.pResource = image->resource;
    to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    to.SubresourceIndex = upload->subresource;
    d3d12_image_transition(image, list, D3D12_RESOURCE_STATE_COPY_DEST);
    ID3D12GraphicsCommandList_CopyTextureRegion(list, &to, 0, 0, 0, &from, NULL);
}

uint64_t d3d12_image_copy_out(d3d12_image_t* image, d3d12_device_t* device,
                              ID3D12GraphicsCommandList* list, uint32_t mip, uint32_t layer,
                              ID3D12Resource* buffer, uint64_t offset,
                              D3D12_PLACED_SUBRESOURCE_FOOTPRINT* placed) {
    D3D12_TEXTURE_COPY_LOCATION from;
    D3D12_TEXTURE_COPY_LOCATION to;
    UINT row_count = 0;
    UINT64 row_bytes = 0;
    const uint32_t subresource = d3d12_image_subresource(image, mip, layer);
    const uint64_t total =
        d3d12_image_footprint(image, device, subresource, offset, placed, &row_count, &row_bytes);
    if (total == 0 || total == ~(uint64_t)0) {
        return 0;
    }
    memset(&from, 0, sizeof(from));
    memset(&to, 0, sizeof(to));
    from.pResource = image->resource;
    from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    from.SubresourceIndex = subresource;
    to.pResource = buffer;
    to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    to.PlacedFootprint = *placed;
    d3d12_image_transition(image, list, D3D12_RESOURCE_STATE_COPY_SOURCE);
    ID3D12GraphicsCommandList_CopyTextureRegion(list, &to, 0, 0, 0, &from, NULL);
    return total;
}

static DXGI_FORMAT d3d12_image_view_format(const d3d12_image_t* image,
                                           const d3d12_image_view_desc_t* view) {
    return view->format != DXGI_FORMAT_UNKNOWN ? (DXGI_FORMAT)view->format
                                               : (DXGI_FORMAT)image->desc.format;
}

static int d3d12_image_multisampled(const d3d12_image_t* image) {
    return image->desc.sample_count > 1;
}

void d3d12_image_view_sampled(const d3d12_image_t* image, d3d12_device_t* device,
                              const d3d12_image_view_desc_t* view,
                              D3D12_CPU_DESCRIPTOR_HANDLE descriptor) {
    D3D12_SHADER_RESOURCE_VIEW_DESC desc;
    DXGI_FORMAT format = d3d12_image_view_format(image, view);
    memset(&desc, 0, sizeof(desc));
    if (image->desc.usage & D3D12_IMAGE_DEPTH) {
        /* Its depth, as the format that reads depth out of the typeless resource */
        const DXGI_FORMAT depth = view->stencil ? liverpool_d3d12_stencil_view_format(format)
                                                : liverpool_d3d12_depth_view_format(format);
        if (depth != DXGI_FORMAT_UNKNOWN) {
            format = depth;
        }
    }
    desc.Format = format;
    desc.Shader4ComponentMapping = view->component_mapping
                                       ? view->component_mapping
                                       : (UINT)D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    switch (view->view_kind) {
    case D3D12_IMAGE_VIEW_1D:
        desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE1D;
        desc.Texture1D.MostDetailedMip = view->first_mip;
        desc.Texture1D.MipLevels = view->mip_count;
        break;
    case D3D12_IMAGE_VIEW_1D_ARRAY:
        desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE1DARRAY;
        desc.Texture1DArray.MostDetailedMip = view->first_mip;
        desc.Texture1DArray.MipLevels = view->mip_count;
        desc.Texture1DArray.FirstArraySlice = view->first_layer;
        desc.Texture1DArray.ArraySize = view->layer_count;
        break;
    case D3D12_IMAGE_VIEW_2D_ARRAY:
        if (d3d12_image_multisampled(image)) {
            desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DMSARRAY;
            desc.Texture2DMSArray.FirstArraySlice = view->first_layer;
            desc.Texture2DMSArray.ArraySize = view->layer_count;
        } else {
            desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
            desc.Texture2DArray.MostDetailedMip = view->first_mip;
            desc.Texture2DArray.MipLevels = view->mip_count;
            desc.Texture2DArray.FirstArraySlice = view->first_layer;
            desc.Texture2DArray.ArraySize = view->layer_count;
            desc.Texture2DArray.PlaneSlice = view->stencil;
        }
        break;
    case D3D12_IMAGE_VIEW_CUBE:
        desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
        desc.TextureCube.MostDetailedMip = view->first_mip;
        desc.TextureCube.MipLevels = view->mip_count;
        break;
    case D3D12_IMAGE_VIEW_CUBE_ARRAY:
        desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBEARRAY;
        desc.TextureCubeArray.MostDetailedMip = view->first_mip;
        desc.TextureCubeArray.MipLevels = view->mip_count;
        desc.TextureCubeArray.First2DArrayFace = view->first_layer;
        desc.TextureCubeArray.NumCubes = view->layer_count / 6u;
        break;
    case D3D12_IMAGE_VIEW_3D:
        desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
        desc.Texture3D.MostDetailedMip = view->first_mip;
        desc.Texture3D.MipLevels = view->mip_count;
        break;
    default:
        if (d3d12_image_multisampled(image)) {
            desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DMS;
        } else if (view->first_layer != 0) {
            /* A layer past the first: an array of one */
            desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
            desc.Texture2DArray.MostDetailedMip = view->first_mip;
            desc.Texture2DArray.MipLevels = view->mip_count;
            desc.Texture2DArray.FirstArraySlice = view->first_layer;
            desc.Texture2DArray.ArraySize = 1;
            desc.Texture2DArray.PlaneSlice = view->stencil;
        } else {
            desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            desc.Texture2D.MostDetailedMip = view->first_mip;
            desc.Texture2D.MipLevels = view->mip_count;
            desc.Texture2D.PlaneSlice = view->stencil;
        }
        break;
    }
    ID3D12Device_CreateShaderResourceView(device->device, image->resource, &desc, descriptor);
}

void d3d12_image_view_target(const d3d12_image_t* image, d3d12_device_t* device,
                             const d3d12_image_view_desc_t* view,
                             D3D12_CPU_DESCRIPTOR_HANDLE descriptor) {
    D3D12_RENDER_TARGET_VIEW_DESC desc;
    memset(&desc, 0, sizeof(desc));
    desc.Format = d3d12_image_view_format(image, view);
    if (image->desc.dimensions == 3) {
        /* A volume's slices are a target's layers */
        desc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE3D;
        desc.Texture3D.MipSlice = view->first_mip;
        desc.Texture3D.FirstWSlice = view->first_layer;
        desc.Texture3D.WSize = view->layer_count;
    } else if (image->desc.dimensions == 1) {
        desc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE1DARRAY;
        desc.Texture1DArray.MipSlice = view->first_mip;
        desc.Texture1DArray.FirstArraySlice = view->first_layer;
        desc.Texture1DArray.ArraySize = view->layer_count;
    } else if (d3d12_image_multisampled(image)) {
        desc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DMSARRAY;
        desc.Texture2DMSArray.FirstArraySlice = view->first_layer;
        desc.Texture2DMSArray.ArraySize = view->layer_count;
    } else {
        desc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
        desc.Texture2DArray.MipSlice = view->first_mip;
        desc.Texture2DArray.FirstArraySlice = view->first_layer;
        desc.Texture2DArray.ArraySize = view->layer_count;
    }
    ID3D12Device_CreateRenderTargetView(device->device, image->resource, &desc, descriptor);
}

void d3d12_image_view_depth(const d3d12_image_t* image, d3d12_device_t* device,
                            const d3d12_image_view_desc_t* view, int read_only,
                            D3D12_CPU_DESCRIPTOR_HANDLE descriptor) {
    D3D12_DEPTH_STENCIL_VIEW_DESC desc;
    memset(&desc, 0, sizeof(desc));
    desc.Format = d3d12_image_view_format(image, view);
    if (read_only) {
        uint32_t flags = D3D12_DSV_FLAG_READ_ONLY_DEPTH;
        if (liverpool_d3d12_stencil_view_format(desc.Format) != DXGI_FORMAT_UNKNOWN) {
            flags |= D3D12_DSV_FLAG_READ_ONLY_STENCIL;
        }
        desc.Flags = (D3D12_DSV_FLAGS)flags;
    }
    if (d3d12_image_multisampled(image)) {
        desc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DMSARRAY;
        desc.Texture2DMSArray.FirstArraySlice = view->first_layer;
        desc.Texture2DMSArray.ArraySize = view->layer_count;
    } else {
        desc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY;
        desc.Texture2DArray.MipSlice = view->first_mip;
        desc.Texture2DArray.FirstArraySlice = view->first_layer;
        desc.Texture2DArray.ArraySize = view->layer_count;
    }
    ID3D12Device_CreateDepthStencilView(device->device, image->resource, &desc, descriptor);
}

void d3d12_image_view_written(const d3d12_image_t* image, d3d12_device_t* device,
                              const d3d12_image_view_desc_t* view,
                              D3D12_CPU_DESCRIPTOR_HANDLE descriptor) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC desc;
    memset(&desc, 0, sizeof(desc));
    desc.Format = d3d12_image_view_format(image, view);
    if (image->desc.dimensions == 3) {
        desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
        desc.Texture3D.MipSlice = view->first_mip;
        desc.Texture3D.FirstWSlice = view->first_layer;
        desc.Texture3D.WSize = view->layer_count;
    } else if (image->desc.dimensions == 1) {
        desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE1DARRAY;
        desc.Texture1DArray.MipSlice = view->first_mip;
        desc.Texture1DArray.FirstArraySlice = view->first_layer;
        desc.Texture1DArray.ArraySize = view->layer_count;
    } else if (view->view_kind == D3D12_IMAGE_VIEW_2D && view->first_layer == 0) {
        desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        desc.Texture2D.MipSlice = view->first_mip;
    } else {
        desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
        desc.Texture2DArray.MipSlice = view->first_mip;
        desc.Texture2DArray.FirstArraySlice = view->first_layer;
        desc.Texture2DArray.ArraySize = view->layer_count;
    }
    ID3D12Device_CreateUnorderedAccessView(device->device, image->resource, NULL, &desc,
                                           descriptor);
}
