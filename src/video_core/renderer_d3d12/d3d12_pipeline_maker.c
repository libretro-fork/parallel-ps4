/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_d3d12/d3d12_pipeline_maker.h"

#include <stdlib.h>
#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_rect.h"
#include "video_core/renderer_d3d12/liverpool_to_d3d12.h"

typedef struct d3d12_pipeline_job {
    mpsc_stack_node_t node; /* first: a node is its job */
    d3d12_pipeline_cache_entry_t* entry;
    int is_compute; /* of the first shader alone */
    d3d12_pipeline_key_t key;
    const d3d12_shader_t* shaders[D3D12_PIPELINE_STAGES];
    d3d12_pipeline_driver_blob_t driver_blob;
    d3d12_pipeline_t pipeline;
    int result;
} d3d12_pipeline_job_t;

/* The parameters (TEXCOORD<n>) among @elements, a bit each */
static uint32_t d3d12_pipeline_maker_parameters(const dxil_signature_element_t* elements,
                                                uint32_t count) {
    uint32_t bits = 0;
    uint32_t i;
    for (i = 0; i < count; i++) {
        if (elements[i].semantic == DXIL_SEMANTIC_ARBITRARY && elements[i].index < 32) {
            bits |= 1u << elements[i].index;
        }
    }
    return bits;
}

/* What the two have in common and what they have not */
static void d3d12_pipeline_maker_rect(const d3d12_shader_t* vertex, const d3d12_shader_t* pixel,
                                      dxil_rect_t* rect) {
    uint32_t i;
    memset(rect, 0, sizeof(*rect));
    rect->written = d3d12_pipeline_maker_parameters(vertex->outputs, vertex->output_count);
    rect->read = pixel ? d3d12_pipeline_maker_parameters(pixel->inputs, pixel->input_count) : 0;
    for (i = 0; i < vertex->output_count; i++) {
        const dxil_signature_element_t* const element = &vertex->outputs[i];
        rect->clip_count += element->semantic == DXIL_SEMANTIC_CLIP_DISTANCE ? element->columns : 0;
        rect->cull_count += element->semantic == DXIL_SEMANTIC_CULL_DISTANCE ? element->columns : 0;
        rect->has_layer |= element->semantic == DXIL_SEMANTIC_RENDER_TARGET_ARRAY_INDEX;
        rect->has_viewport |= element->semantic == DXIL_SEMANTIC_VIEWPORT_ARRAY_INDEX;
    }
}

/* What a shader between the two is given of such primitives (enum dxil_rect_kind), 0 for those
 * with their neighbours */
static unsigned d3d12_pipeline_maker_kind(uint32_t primitive_type) {
    switch (primitive_type) {
    case LIVERPOOL_PRIMITIVE_RECT_LIST:
        return DXIL_RECT_RECTANGLE;
    case LIVERPOOL_PRIMITIVE_ADJ_LINE_LIST:
    case LIVERPOOL_PRIMITIVE_ADJ_LINE_STRIP:
    case LIVERPOOL_PRIMITIVE_ADJ_TRIANGLE_LIST:
    case LIVERPOOL_PRIMITIVE_ADJ_TRIANGLE_STRIP:
        return 0;
    default:
        break;
    }
    switch (liverpool_d3d12_topology_type(primitive_type)) {
    case D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT:
        return DXIL_RECT_POINT;
    case D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE:
        return DXIL_RECT_LINE;
    case D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE:
        return DXIL_RECT_TRIANGLE;
    default:
        return 0;
    }
}

static void d3d12_pipeline_maker_make(d3d12_pipeline_maker_t* maker, d3d12_pipeline_job_t* job) {
    d3d12_pipeline_shader_t shaders[D3D12_PIPELINE_STAGES];
    const d3d12_shader_t* const vertex = job->shaders[D3D12_PIPELINE_STAGE_VERTEX];
    const d3d12_shader_t* const pixel = job->shaders[D3D12_PIPELINE_STAGE_PIXEL];
    void* between = NULL;
    unsigned i;
    for (i = 0; i < D3D12_PIPELINE_STAGES; i++) {
        d3d12_shader_stage(job->shaders[i], &shaders[i]);
    }
    if (job->is_compute) {
        job->result = d3d12_pipeline_create_compute(&job->pipeline, maker->device, &shaders[0],
                                                    &job->driver_blob, &maker->scratch);
        return;
    }
    if (vertex && !job->shaders[D3D12_PIPELINE_STAGE_GEOMETRY] &&
        !job->shaders[D3D12_PIPELINE_STAGE_HULL]) {
        /* What Direct3D has not between the two is made here (dxil_rect.h) */
        const unsigned kind = d3d12_pipeline_maker_kind(job->key.primitive_type);
        dxil_rect_t rect;
        d3d12_pipeline_maker_rect(vertex, pixel, &rect);
        if (kind == DXIL_RECT_RECTANGLE || (kind != 0 && (rect.read & ~rect.written) != 0)) {
            size_t size = 0;
            rect.kind = (enum dxil_rect_kind)kind;
            between = malloc(DXIL_RECT_ROOM);
            if (between) {
                size = dxil_rect_geometry(between, DXIL_RECT_ROOM, &rect);
            }
            if (size == 0) {
                free(between);
                job->result = D3D12_PIPELINE_REFUSED;
                return;
            }
            shaders[D3D12_PIPELINE_STAGE_GEOMETRY].bytecode = between;
            shaders[D3D12_PIPELINE_STAGE_GEOMETRY].bytecode_size = size;
        }
    }
    job->result = d3d12_pipeline_create(&job->pipeline, maker->device, &job->key, shaders, 0,
                                        &job->driver_blob, &maker->scratch);
    free(between);
}

static void d3d12_pipeline_maker_run(void* arg) {
    d3d12_pipeline_maker_t* const maker = (d3d12_pipeline_maker_t*)arg;
    while (!stop_thread_stopping(&maker->thread)) {
        const int key = retro_eventcount_prepare_wait(&maker->asked_event);
        mpsc_stack_node_t* node = mpsc_stack_drain(&maker->asked);
        if (!node) {
            if (stop_thread_stopping(&maker->thread)) {
                retro_eventcount_cancel_wait(&maker->asked_event);
                break;
            }
            retro_eventcount_commit_wait(&maker->asked_event, key);
            continue;
        }
        retro_eventcount_cancel_wait(&maker->asked_event);
        for (node = mpsc_stack_reverse(node); node;) {
            d3d12_pipeline_job_t* const job = (d3d12_pipeline_job_t*)(void*)node;
            node = node->next;
            if (stop_thread_stopping(&maker->thread)) {
                free(job);
                continue;
            }
            d3d12_pipeline_maker_make(maker, job);
            if (maker->kept && job->result == D3D12_PIPELINE_OK &&
                !job->pipeline.from_driver_blob) {
                d3d12_kept_save(maker->kept, maker->device->adapter_identity, &job->key,
                                job->is_compute, &job->pipeline);
            }
            mpsc_stack_push(&maker->made, &job->node);
            retro_eventcount_notify(&maker->made_event);
        }
    }
    retro_eventcount_thread_cleanup();
}

int d3d12_pipeline_maker_start(d3d12_pipeline_maker_t* maker, d3d12_device_t* device) {
    memset(maker, 0, sizeof(*maker));
    maker->device = device;
    mpsc_stack_init(&maker->asked);
    mpsc_stack_init(&maker->made);
    if (!retro_eventcount_init(&maker->asked_event)) {
        return 0;
    }
    if (!retro_eventcount_init(&maker->made_event)) {
        retro_eventcount_free(&maker->asked_event);
        return 0;
    }
    maker->events_ready = 1;
    if (!stop_thread_start(&maker->thread, d3d12_pipeline_maker_run, maker)) {
        d3d12_pipeline_maker_stop(maker);
        return 0;
    }
    return 1;
}

void d3d12_pipeline_maker_keep(d3d12_pipeline_maker_t* maker, const d3d12_kept_host_t* kept) {
    /* Read by the thread after the first job it is given, whose handing over orders this */
    maker->kept = kept;
}

void d3d12_pipeline_maker_stop(d3d12_pipeline_maker_t* maker) {
    mpsc_stack_node_t* node;
    if (!maker->events_ready) {
        return;
    }
    stop_thread_request(&maker->thread);
    retro_eventcount_notify(&maker->asked_event);
    stop_thread_join(&maker->thread);
    for (node = mpsc_stack_drain(&maker->made); node;) {
        d3d12_pipeline_job_t* const job = (d3d12_pipeline_job_t*)(void*)node;
        node = node->next;
        d3d12_pipeline_destroy(&job->pipeline);
        free(job);
    }
    for (node = mpsc_stack_drain(&maker->asked); node;) {
        d3d12_pipeline_job_t* const job = (d3d12_pipeline_job_t*)(void*)node;
        node = node->next;
        free(job);
    }
    retro_eventcount_free(&maker->asked_event);
    retro_eventcount_free(&maker->made_event);
    memset(maker, 0, sizeof(*maker));
}

int d3d12_pipeline_maker_ask(d3d12_pipeline_maker_t* maker, d3d12_pipeline_cache_entry_t* entry,
                             const d3d12_shader_t* const* shaders,
                             const d3d12_pipeline_driver_blob_t* driver_blob) {
    d3d12_pipeline_job_t* const job = (d3d12_pipeline_job_t*)calloc(1, sizeof(*job));
    unsigned i;
    if (!job) {
        d3d12_pipeline_cache_failed(entry, D3D12_PIPELINE_REFUSED);
        return 0;
    }
    job->entry = entry;
    job->key = entry->key;
    job->is_compute = entry->is_compute;
    if (driver_blob) {
        job->driver_blob = *driver_blob;
    }
    for (i = 0; i < D3D12_PIPELINE_STAGES; i++) {
        job->shaders[i] = shaders[i];
    }
    maker->outstanding++;
    mpsc_stack_push(&maker->asked, &job->node);
    retro_eventcount_notify(&maker->asked_event);
    return 1;
}

unsigned d3d12_pipeline_maker_file(d3d12_pipeline_maker_t* maker) {
    mpsc_stack_node_t* node;
    unsigned filed = 0;
    if (maker->outstanding == 0) {
        return 0;
    }
    for (node = mpsc_stack_drain(&maker->made); node;) {
        d3d12_pipeline_job_t* const job = (d3d12_pipeline_job_t*)(void*)node;
        node = node->next;
        if (job->result == D3D12_PIPELINE_OK) {
            d3d12_pipeline_cache_ready(job->entry, &job->pipeline);
        } else {
            d3d12_pipeline_cache_failed(job->entry, job->result);
        }
        free(job);
        maker->outstanding--;
        filed++;
    }
    return filed;
}

void d3d12_pipeline_maker_finish(d3d12_pipeline_maker_t* maker) {
    while (maker->outstanding != 0) {
        const int key = retro_eventcount_prepare_wait(&maker->made_event);
        if (d3d12_pipeline_maker_file(maker) != 0) {
            retro_eventcount_cancel_wait(&maker->made_event);
            continue;
        }
        retro_eventcount_commit_wait(&maker->made_event, key);
    }
}
