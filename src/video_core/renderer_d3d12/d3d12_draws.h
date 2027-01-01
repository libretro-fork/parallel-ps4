/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The game's draws, made: what the Direct3D 12 renderer does with one, from what the
 * emulated GPU's registers and the shader front say of it to the command list.
 *
 * A draw is described in plain C (d3d12_draw_t), so nothing here knows the registers' or the
 * front's own types, and a test can make one. For each: its targets are found by where the
 * game has them, or made; its pipeline is found, or asked for and the draw left out until it
 * is there; the memory its vertices, indices and constants are in is copied into the upload
 * buffer, only what the draw reads of it; its tables are written and it is recorded.
 *
 * A texture that has been drawn into is sampled where it was drawn; one that is only in the
 * game's memory is made from there (d3d12_textures.h). A colour target starts as what memory has
 * there, and takes what is written there later, by the game or by a shader. Memory that shaders
 * write has buffers of its own (d3d12_buffers.h), and an image they write is a target or a texture
 * that they can. Dispatches are made here too, of the same parts.
 *
 * The drawing thread's. It has a view of the device of its own (d3d12_device_share). Nothing
 * is allocated as draws are made but a target or a pipeline met for the first time. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_DRAWS_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_DRAWS_H

#include "common/target_frames.h"
#include "video_core/amdgpu/known_dispatch.h"
#include "video_core/amdgpu/viewports.h"
#include "video_core/renderer_d3d12/d3d12_buffers.h"
#include "video_core/renderer_d3d12/d3d12_commands.h"
#include "video_core/renderer_d3d12/d3d12_counting.h"
#include "video_core/renderer_d3d12/d3d12_descriptors.h"
#include "video_core/renderer_d3d12/d3d12_draw_state.h"
#include "video_core/renderer_d3d12/d3d12_image.h"
#include "video_core/renderer_d3d12/d3d12_landing.h"
#include "video_core/renderer_d3d12/d3d12_layers.h"
#include "video_core/renderer_d3d12/d3d12_lookup.h"
#include "video_core/renderer_d3d12/d3d12_motion.h"
#include "video_core/renderer_d3d12/d3d12_passes.h"
#include "video_core/renderer_d3d12/d3d12_pipeline_cache.h"
#include "video_core/renderer_d3d12/d3d12_pipeline_maker.h"
#include "video_core/renderer_d3d12/d3d12_planes.h"
#include "video_core/renderer_d3d12/d3d12_remake.h"
#include "video_core/renderer_d3d12/d3d12_results.h"
#include "video_core/renderer_d3d12/d3d12_shader.h"
#include "video_core/renderer_d3d12/d3d12_stage_tables.h"
#include "video_core/renderer_d3d12/d3d12_still.h"
#include "video_core/renderer_d3d12/d3d12_stream_buffer.h"
#include "video_core/renderer_d3d12/d3d12_textures.h"
#include "video_core/renderer_d3d12/d3d12_untile.h"

RETRO_BEGIN_DECLS

/* A buffer a stage reads: @bytes of it at @data, which this process can read. NULL or 0 for
 * one that is not there: it reads as zeros. */
typedef struct d3d12_draw_buffer {
    const void* data;
    uint32_t bytes;
    uint32_t is_host; /* it is the core's own, not the game's memory: read as it is */
    uint32_t is_gds;  /* it is the emulated GPU's data store, all of it (d3d12_draws_gds) */
    /* It is an indirect draw's first vertex and first instance, two words: @data is filled in
     * here */
    uint32_t is_draw_start;
    /* It says how much smaller the frame is drawn (dxil_ir_program_t's scale_buffer): filled in
     * here too */
    uint32_t is_scale;
    /* It is what a vertex shader stores its positions with, for the motion vectors
     * (dxil_ir_program_t's position_run), both of its registers: filled in here */
    uint32_t is_positions;
} d3d12_draw_buffer_t;

/* A texture a stage samples, as its descriptor has it. What was drawn into at its address is
 * what is sampled; where nothing was, what the game's memory holds (d3d12_textures.h). */
typedef struct d3d12_draw_image {
    uint64_t address; /* 0: none */
    uint32_t width;
    uint32_t height;
    uint16_t format;       /* DXGI_FORMAT */
    uint8_t number_format; /* the emulated GPU's */
    uint8_t first_mip;     /* the one that is written, for an image shaders write */
    uint8_t mip_count;
    uint8_t is_plain; /* it has one level and one layer, and no depth */
    uint8_t reserved[2];
    uint16_t first_layer;
    uint16_t layer_count;
    uint64_t words[4];         /* the descriptor itself */
    uint8_t swizzle[4];        /* what each of red, green, blue and alpha is read from */
} d3d12_draw_image_t;

/* A sampler, as its two words say it (liverpool_d3d12_sampler) */
typedef struct d3d12_draw_sampler {
    uint64_t words[2];
    float border[4]; /* a custom border's colour */
    float more_bias; /* added to the level the hardware picks */
} d3d12_draw_sampler_t;

typedef struct d3d12_draw_stage {
    const d3d12_shader_t* shader; /* NULL: no such stage */
    /* By the number the program has for each, which is its register */
    const d3d12_draw_buffer_t* buffers;
    uint32_t buffer_count;
    const d3d12_draw_image_t* images;
    uint32_t image_count;
    const d3d12_draw_sampler_t* samplers;
    uint32_t sampler_count;
} d3d12_draw_stage_t;

/* Where a target is in the game's memory, by which it is known, and its size. Its format is
 * the pipeline key's. */
typedef struct d3d12_draw_target {
    uint64_t address; /* 0: none in this place */
    /* Where the console keeps what it knows of the target's tiles (a colour's CMASK, a
     * depth's HTILE); 0 for none. A game clears a target by writing there alone
     * (d3d12_draws_written): it is then @clear_colour, or the draw's clear depth, at the next
     * draw into it. */
    uint64_t meta_address;
    uint64_t stencil_address; /* where a depth target has its stencil; 0 for none */
    uint32_t width;
    uint32_t height;
    /* How many layers can be drawn into from @address on, each @layer_bytes further than the one
     * before (by its address, of which a depth layer's number is a part). They are one target if
     * the shader says which layer it draws into, and else it is the first alone. 0 is 1. */
    uint32_t layers;
    uint32_t layer_bytes;
    uint32_t is_of_several; /* the memory has more layers than one, these or others: it is not made
                             * smaller with the frame */
    float clear_colour[4];
    /* What the host knows a colour target by, to say how the game's memory has it
     * (describe_target); 0: it does not. Or an image's descriptor, filled in here. */
    uint32_t memory_slot;
    const uint64_t* memory_words;
} d3d12_draw_target_t;

#define D3D12_DRAW_CLEAR_DEPTH 1u
#define D3D12_DRAW_CLEAR_STENCIL 2u

/* The console's own passes over its targets, which it is asked for as draws. Nothing of the
 * draw is looked at but what is named here, with the targets' formats in the key. */
#define D3D12_DRAW_PASS_NONE 0u
/* What targets[0] was cleared to by its metadata is written into it */
#define D3D12_DRAW_PASS_CLEAR 1u
/* targets[0]'s samples made one, in targets[1] */
#define D3D12_DRAW_PASS_RESOLVE 2u
/* Sample @pass_sample of @depth, or with @pass_stencil of its stencil, into targets[0] where
 * its write mask lets it */
#define D3D12_DRAW_PASS_DEPTH_TO_COLOUR 3u
/* @depth, with its stencil, copied to @depth_to */
#define D3D12_DRAW_PASS_DEPTH_COPY 4u

typedef struct d3d12_draw {
    /* All that is the registers' and the shaders' hashes, with the targets' formats. The
     * vertex inputs are filled in here, from the attributes. */
    d3d12_pipeline_key_t key;
    d3d12_draw_stage_t stages[D3D12_PIPELINE_STAGES];
    const d3d12_vertex_attribute_t* attributes;
    uint32_t attribute_count;
    uint32_t step_rate_0;
    uint32_t step_rate_1;
    d3d12_draw_target_t targets[D3D12_PIPELINE_TARGETS];
    d3d12_draw_target_t depth;
    uint32_t depth_clears; /* D3D12_DRAW_CLEAR_*: before the draw */
    /* Of @clear_area alone (amdgpu_clear_area), or else of the whole target */
    uint32_t clears_part;
    amdgpu_area_t clear_area;
    float depth_clear_value;
    uint32_t stencil_clear_value;
    amdgpu_viewport_t viewports[AMDGPU_VIEWPORTS_MAX];
    uint32_t viewport_count;
    /* The vertex shader turns y over (DXIL_IR_POSITION_TURN_Y): right for viewports that all
     * have y running down, and for no others */
    uint32_t turns_y;
    float blend_constants[4];
    uint32_t stencil_ref;
    float depth_bounds[2]; /* the key's depth_control says if they are looked at */
    /* The indices, this many of @index_size bytes (2 or 4); NULL for a draw without */
    const void* indices;
    uint32_t index_size;
    uint32_t vertex_count; /* of indices, or of vertices */
    uint32_t vertex_offset;
    uint32_t instance_count;
    uint32_t first_instance;
    /* An indirect draw, if this is not 0: how much is drawn, and from where, is there in memory,
     * for up to @arguments_count draws each @arguments_stride bytes on from the last. The
     * arguments are Direct3D's own (D3D12_DRAW_ARGUMENTS, or with an index_size
     * D3D12_DRAW_INDEXED_ARGUMENTS). @count_address, if not 0, is where the number of draws is.
     * The indices are then all there are, @vertex_count of them, and the three above and
     * @vertex_offset are not looked at: a shader that needs those has a buffer that
     * is_draw_start. */
    uint64_t arguments_address;
    uint32_t arguments_stride;
    uint32_t arguments_count;
    uint64_t count_address;
    /* Its vertex shader is one that stores its positions. Said by who describes it; such a draw
     * does not wait for its pipeline, and one D3D12_DRAW_PIPELINE_WAITED is returned for is to be
     * described again with @without_positions, which who asks for it sets. */
    uint32_t stores_positions;
    uint32_t without_positions;
    uint32_t pass; /* D3D12_DRAW_PASS_* */
    uint32_t pass_sample;
    uint32_t pass_stencil;
    d3d12_draw_target_t depth_to;
} d3d12_draw_t;

/* A dispatch */
typedef struct d3d12_dispatch {
    uint64_t shader_hash;
    d3d12_draw_stage_t stage;
    uint32_t groups[3];
    /* Where the three are, when they are not known until the GPU gets there; 0: in groups */
    uint64_t groups_address;
    /* What it is by what it is given: there also when the dispatch cannot be made. As a dispatch
     * whose groups are known. */
    amdgpu_known_dispatch_t known;
} d3d12_dispatch_t;

/* What became of a draw. Those from D3D12_DRAW_SPECIAL on are the caller's to find, from the
 * registers and the shader front, and say (d3d12_draws_left_out). */
#define D3D12_DRAWN 0
#define D3D12_DRAW_NOTHING 1         /* it draws nothing: no vertices, every face culled */
#define D3D12_DRAW_PIPELINE_WAITED 2 /* its pipeline is being made */
#define D3D12_DRAW_PIPELINE_FAILED 3
#define D3D12_DRAW_GPU_INDICES 4     /* more indices a shader made than are made anew */
#define D3D12_DRAW_TURNED 5          /* its viewports are not all the way up its shader draws */
#define D3D12_DRAW_NO_TARGET 6       /* the device makes none of its targets */
#define D3D12_DRAW_TOO_LARGE 7       /* it reads more than the upload buffer holds */
#define D3D12_DRAW_LOST 8            /* the device gives no list */
#define D3D12_DRAW_ARGUMENTS 9       /* a shader made its arguments, and it is too many draws */
#define D3D12_DRAW_SPECIAL 10        /* it is of no primitives */
#define D3D12_DRAW_SHADER_WAITED 11  /* a shader of its is being translated */
#define D3D12_DRAW_SHADER_REFUSED 12 /* the translator does not take one */
#define D3D12_DRAW_STAGES 13         /* it has stages the renderer has not */
#define D3D12_DRAW_RESULTS 14

#define D3D12_DRAWS_TARGETS 256u

/* A batch of draws as the GPU was given it */
#define D3D12_DRAWS_BATCH_NOTES 8u
typedef struct d3d12_draws_batch_note {
    uint64_t mark;             /* the fence is there when the GPU is done with it; 0: none */
    uint64_t first_shaders[2]; /* of its first draw or dispatch: vertex and pixel, or compute */
    uint64_t last_shaders[2];
    uint32_t frame;
    uint32_t work_count; /* draws and dispatches */
    uint32_t dispatch_count;
    uint32_t slices_direct;  /* slices of volumes copied as they are */
    uint32_t slices_through; /* and through the scratch buffer */
    uint32_t first_work;     /* the number of its first draw or dispatch (work_notes) */
} d3d12_draws_batch_note_t;

/* A draw or dispatch as the GPU was given it: the last of them are kept, each under its number
 * (they are counted from the start), for a lost device to say what the batches it was not done
 * with were of, and which of them a list stopped at */
#define D3D12_DRAWS_WORK_NOTES 2048u
#define D3D12_DRAWS_WORK_COMPUTE 1u
#define D3D12_DRAWS_WORK_INDEXED 2u
#define D3D12_DRAWS_WORK_ARGUMENTS 4u /* its numbers are in memory: amounts[2] draws at most */
#define D3D12_DRAWS_WORK_REMADE 8u    /* and a shader made them anew first */
typedef struct d3d12_draws_work_note {
    uint64_t shaders[2]; /* vertex and pixel, or compute */
    /* A draw's vertices or indices, its instances, and how many draws it is of; a dispatch's
     * groups each way (0: they are in memory) */
    uint32_t amounts[3];
    uint16_t target_width;
    uint16_t target_height;
    uint8_t target_count;
    uint8_t work_kind; /* D3D12_DRAWS_WORK_* */
} d3d12_draws_work_note_t;

#define D3D12_DRAWS_RESULT_NONE 0u
#define D3D12_DRAWS_RESULT_WANTED 1u /* with this batch */
#define D3D12_DRAWS_RESULT_TAKEN 2u  /* copied out, not written yet */

/* d3d12_draw_target_t's memory_slot of the depth target; a colour target's is its number and 1 */
#define D3D12_DRAW_SLOT_DEPTH (D3D12_PIPELINE_TARGETS + 1u)

typedef struct d3d12_drawn_target {
    uint64_t address;
    d3d12_image_t image;
    /* Its size as the game has it: the image is smaller where the frame is drawn so
     * (d3d12_draws_render_size) */
    uint32_t width;
    uint32_t height;
    /* Memory was newer than one that is smaller: it is as large as the game has it, to hold what
     * is there, until this frame; 0: never so */
    uint32_t full_until;
    uint32_t layers; /* it has, @layer_bytes apart: 1, or more for one drawn into all at once */
    uint32_t layer_bytes;
    uint32_t view; /* its descriptor in the pool of its kind */
    uint32_t used_frame;
    uint32_t drawn_frame;
    uint64_t last_mark; /* the batch it was last drawn into in; 0: the one being recorded */
    uint64_t meta_address;
    uint64_t stencil_address;
    uint32_t view_read_only; /* a depth target's, for a draw that samples it as well */
    uint32_t last_draw;      /* the last draw it was drawn into in: d3d12_draws_t's count */
    uint32_t written_draw;   /* the last that could write it */
    uint32_t filled_draw;    /* the last before which it was cleared, or given what memory has */
    uint8_t number_format;
    /* What a clear by its metadata makes of it, as the last draw into it had it */
    float clear_colour[4];
    float clear_depth;
    int cleared; /* by what was written there: to be made so at the next draw into it */
    /* A multisampled colour target as one sample a pixel, for what reads it so: made when it
     * is first asked for, and what the target was at the draw @single_draw */
    d3d12_image_t single;
    uint32_t single_draw;
    /* How the game's memory has the target's one picture (desc.bytes 0: not known), and
     * whether that is newer than what was drawn: written by the game, as a texture's is, or as a
     * buffer that begins there by a shader. It is then read before the target is used. (The
     * image in it is the target's own, and only there while that is done.) */
    d3d12_texture_t memory;
    uint64_t memory_address; /* depth's first layer, and from one to the next; 0: not known */
    uint32_t memory_apart;
    uint8_t memory_asked;  /* of the host: D3D12_DRAWS_ASKED_* */
    uint8_t memory_buffer; /* a shader wrote it as a buffer since */
    uint8_t is_carry_due;  /* memory was read into it, and @carry_content was before that */
    uint32_t carry_content;
    uint32_t resume_layer; /* the first that was not copied yet when the batch was full, at the */
    uint32_t resume_draw;  /* draw that is tried again */
    uint32_t buffer_layers[4]; /* a bit for each of several layers that was written so */
    uint8_t is_new;        /* it holds nothing yet, not even nought */
    uint8_t has_twin;      /* there is, or was, a target of another format in its memory */
    uint8_t is_result;     /* D3D12_DRAWS_RESULT_: the game is to find it in its memory */
    target_frames_t frames; /* of the game's, that it was drawn into */
} d3d12_drawn_target_t;

/* The texture an image of the draw being recorded is: looked for before anything of the draw is
 * set, and used when it is bound */
#define D3D12_DRAWS_FOUND 64u
typedef struct d3d12_draws_found {
    const d3d12_draw_image_t* image;
    d3d12_texture_t* texture; /* NULL: none */
    uint32_t serial;          /* the texture's: another once it is let go */
    uint32_t found_draw;
    uint32_t found_batch; /* one that is begun again in the next batch looks again */
    int is_ready;         /* it holds what it is to be read as */
} d3d12_draws_found_t;

typedef struct d3d12_draws {
    d3d12_device_t device;
    d3d12_commands_t commands;
    d3d12_stream_buffer_t stream;
    d3d12_descriptor_ring_t descriptors;
    d3d12_sampler_tables_t samplers;
    d3d12_stage_tables_t stage_tables;
    d3d12_descriptor_pool_t colour_views;
    d3d12_descriptor_pool_t depth_views;
    /* For textures untiled before the batch: what the game has, copied, and the rows made of it
     * (the scratch buffers of the two; nothing else of them is used) */
    d3d12_buffers_t raw_tiles;
    d3d12_buffers_t rows;
    uint32_t raw_serial; /* the texture that was copied last, which reading of it, and in which */
    uint32_t raw_upload; /* batch */
    uint32_t raw_batch;
    uint64_t raw_first;   /* and from which of its bytes on */
    uint32_t untile_most; /* bytes that are copied there at once */
    uint32_t heaps_batch; /* the last whose list before it has the descriptor heaps, plus one */
    d3d12_still_t still;  /* what draws read that the game does not write */
    d3d12_pipeline_cache_t pipelines;
    d3d12_pipeline_maker_t maker;
    d3d12_draw_state_t state;
    /* What is in the game's memory alone; with no host, none is read (d3d12_draws_textures) */
    d3d12_textures_t textures;
    d3d12_buffers_t buffers;
    d3d12_untile_t untile; /* textures of memory that shaders wrote */
    d3d12_draws_found_t found[D3D12_DRAWS_FOUND];
    d3d12_layers_table_t layers;
    d3d12_planes_t planes;
    d3d12_results_t brought;
    uint32_t results_wanted;   /* targets that are to be brought back with this batch */
    int results_are_all;       /* what memory has in rows or is no wider than a tile, each time */
    d3d12_counting_t counting; /* the game's occlusion queries */
    uint32_t parts_copied;    /* levels of layers, into the textures they are of, since the start */
    uint32_t whole_written;   /* the draw or dispatch that last wrote a picture of whole numbers */
    uint32_t renamed_copied; /* levels of textures that came from such a picture, since the start */
    uint32_t twins_copied;    /* pictures carried to a target of another format, since the start */
    uint32_t targets_layered; /* targets there are of more than one layer */
    uint32_t targets_version; /* another when a target comes, goes or is of another size */
    d3d12_remake_t remake; /* draws the GPU alone knows, of what Direct3D 12 does not draw */
    d3d12_landing_t landing;
    int is_busy;    /* a draw, a dispatch or a copy is being recorded */
    int gds_is_new; /* a shader wrote the data store since it was read back */
    int may_untile; /* nothing of the draw is set on the list yet */
    uint64_t gds;   /* what the data store is known by; 0: there is none */
    ID3D12CommandSignature* dispatch_signature;
    ID3D12CommandSignature* draw_signature;
    ID3D12CommandSignature* indexed_signature;
    ID3D12CommandSignature* remade_signature; /* draws without indices, made anew */
    /* The indirect draw's first vertex and instance, for its shader */
    d3d12_draw_buffer_t draw_start;
    /* The images the draw or dispatch writes */
    struct {
        d3d12_image_t* image;
        uint16_t first_layer;
        uint16_t layer_count;
        uint8_t mip;
        uint8_t is_apart; /* other levels of it are sampled at the same time */
    } written_images[DXIL_EMIT_IMAGES_MAX];
    uint32_t written_image_count;
    int writes; /* it writes a buffer or an image */
    /* The targets of the game's frame's size are made @render_width wide; 0: as large as it is */
    uint32_t render_width;
    uint32_t frame_width;
    uint32_t frame_height;
    uint32_t smaller_images; /* of the stage being bound, a bit each by their place */
    int is_pass_smaller;     /* a target of the draw's is */
    d3d12_motion_t motion;   /* for the frontend's temporal upscaler */
    d3d12_pipeline_cache_entry_t* depth_entry; /* d3d12_draws_depth_make's pipeline */
    d3d12_motion_draw_t* motion_draw; /* what the draw being made is noted as; NULL: it is not */
    /* The game's memory read: @size bytes from @address, those not there as nought. NULL (as
     * it is made): memcpy. */
    void (*copy)(void* to, uint64_t address, uint64_t size);
    /* Whether a draw waits for its pipeline instead of being left out until it is made */
    int waits_for_pipelines;
    int is_own_pending; /* a pipeline of the renderer's own that the draw needs is being made */
    /* Colour and depth targets both, those in use first */
    d3d12_drawn_target_t* targets;
    uint32_t target_count;
    d3d12_places_t places; /* where they are */
    int targets_pending; /* there may be one that its memory is newer than */
    uint32_t frame;
    uint32_t draw_count;
    /* What the list being recorded has set */
    ID3D12GraphicsCommandList* list;
    const d3d12_pipeline_t* pipeline;
    D3D12_CPU_DESCRIPTOR_HANDLE bound_views[D3D12_PIPELINE_TARGETS + 1u];
    uint32_t bound_target_count;
    int bound_depth;
    int bound_any;
    /* The game's picture shown: its own pipeline, for one format of target */
    d3d12_pipeline_t show_pipeline;
    uint16_t show_format;
    d3d12_passes_t passes;
    uint32_t spread_most;   /* bytes of rows that are made samples of at once */
    uint32_t sample_counts; /* those the device has, a bit for each power of two */
    /* A colour target that is none, for the gaps between a draw's */
    uint32_t no_target_view;
    /* The device refused a list: until frame @apart_until each draw has a batch of its own, so
     * that the one it is about is found, and is all that is lost */
    int is_apart;
    uint32_t apart_until;
    uint32_t refused_seen; /* of commands.refused_lists */
    int told_lost;
    uint32_t trouble_count;
    char trouble[192]; /* to be said (d3d12_draws_trouble); empty: nothing */
    /* Where a lost device's lists were (d3d12_device_lost_where), said after it; empty: nothing */
    char lost_where[448];
    /* What each of the last batches given to the GPU was, for when the device is lost: those the
     * GPU was not seen done with are said (d3d12_draws_lost_where). @batch_now: the one being
     * recorded. @lost_line: 0 nothing to say, 1 lost_where is next, from 2 on the batches. */
    d3d12_draws_batch_note_t batch_notes[D3D12_DRAWS_BATCH_NOTES];
    d3d12_draws_batch_note_t batch_now;
    uint32_t batch_note_count;
    uint32_t lost_line;
    /* (from 2 + 2 * D3D12_DRAWS_BATCH_NOTES on: the draws the lists stopped at, @lost_works) */
    d3d12_draws_work_note_t work_notes[D3D12_DRAWS_WORK_NOTES];
    uint32_t work_count;    /* since the start: the next one's number */
    uint32_t lost_works[3]; /* the numbers a lost device's record has of them */
    uint32_t lost_work_count;
    /* The adapter's memory in use and the program's budget of it when the device was lost,
     * said once; both 0: not known, or said */
    uint64_t lost_memory[2];
    /* Draws by what became of them, since the start */
    uint32_t results[D3D12_DRAW_RESULTS];
    uint32_t dispatch_results[D3D12_DRAW_RESULTS];
} d3d12_draws_t;

/* @device is the presenter's. @show_format: the DXGI format d3d12_draws_show draws into.
 * Returns 0 if the device gives too little. */
int d3d12_draws_create(d3d12_draws_t* draws, const d3d12_device_t* device, uint16_t show_format);
/* The pipelines made are kept by way of @host, and those of the runs before made now: it
 * returns once they are, with how many in @counts. Before the first draw. */
void d3d12_draws_keep(d3d12_draws_t* draws, const d3d12_kept_host_t* host,
                      d3d12_kept_counts_t* counts);
/* Textures are read from the game's memory, by way of @host, which is kept. Before the first
 * draw. Returns 0 if out of memory. */
int d3d12_draws_textures(d3d12_draws_t* draws, const d3d12_textures_host_t* host);
/* Waits for the GPU and lets everything go */
void d3d12_draws_destroy(d3d12_draws_t* draws);

/* The game's frame, @frame_width by @frame_height to it, is drawn @render_width wide from here on,
 * at its shape; 0, or no less than it is: at its own size. What was drawn at another size is let
 * go. Between frames. */
void d3d12_draws_render_size(d3d12_draws_t* draws, uint32_t render_width, uint32_t frame_width,
                             uint32_t frame_height);

/* Frames begin to be made for the frontend's temporal upscaler, or are no longer. Between frames.
 * Returns whether motion vectors are made for them. */
int d3d12_draws_motion(d3d12_draws_t* draws, int on);
/* The address of the depth target whose draws are to store their positions (stores_positions); 0
 * for none */
uint64_t d3d12_draws_motion_depth(const d3d12_draws_t* draws);
/* The frame is done, its picture @width by @height to the game: its depth target, NULL for none.
 * Before d3d12_draws_frame. */
d3d12_drawn_target_t* d3d12_draws_motion_pick(d3d12_draws_t* draws, uint32_t width,
                                              uint32_t height);
/* Records the frame's motion vectors into @image, of D3D12_MOTION_FORMAT and as large as
 * @depth's (which is that target) and with @view of it as a target: in its pixels, right and
 * down, the way back to where each was the frame before; nought where that is not known. The
 * image is left as a target. Returns whether any of it is known: not in the first frame, nor when
 * the frame's depth target is another than the one before's, nor while none of the pass's
 * pipelines is made or none of its draws was there the frame before. */
int d3d12_draws_motion_make(d3d12_draws_t* draws, d3d12_drawn_target_t* depth, d3d12_image_t* image,
                            D3D12_CPU_DESCRIPTOR_HANDLE view);

/* Records @depth's depth into @image, one float a pixel (DXGI_FORMAT_R32_FLOAT), as large and with
 * @view of it as a target. The image is left as a target. Returns 0 while its pipeline is made. */
int d3d12_draws_depth_make(d3d12_draws_t* draws, d3d12_drawn_target_t* depth, d3d12_image_t* image,
                           D3D12_CPU_DESCRIPTOR_HANDLE view);

/* A draw. @draw's key is completed in place. Returns what became of it (D3D12_DRAWN, or a
 * D3D12_DRAW_*). What it points at is read before this returns, but for the shaders, which
 * stay while a pipeline may be made of them. */
int d3d12_draws_draw(d3d12_draws_t* draws, d3d12_draw_t* draw);

/* What went wrong on the device since the last asked and is to be said, into @text: a draw it
 * refused, or that it is lost, and where. Returns 0 for nothing. */
int d3d12_draws_trouble(d3d12_draws_t* draws, char* text, size_t size);
/* Where the lists of a device that was lost were, once, for one that records it: 0 for nothing.
 * @size: 448 at least. */
/* (one line a call, until it returns 0: where the lists were, where the device records that, then
 * each batch the GPU was not seen done with and what the largest of its draws and dispatches
 * were, then each draw a list stopped at, where the device records that) */
int d3d12_draws_lost_where(d3d12_draws_t* draws, char* text, size_t size);
/* What the system's checks say of what the device was asked (d3d12_device_said), one message a
 * call: 0 for nothing more. @size: 448 at least. */
int d3d12_draws_said(d3d12_draws_t* draws, char* text, size_t size);

/* A dispatch, the same */
int d3d12_draws_dispatch(d3d12_draws_t* draws, const d3d12_dispatch_t* dispatch);
void d3d12_draws_dispatch_left_out(d3d12_draws_t* draws, int result);

/* The emulated GPU's data store, @bytes of it, nought: known by @memory, which is not read */
int d3d12_draws_gds(d3d12_draws_t* draws, const void* memory, uint32_t bytes);

/* What shaders write is brought back to the game's memory from here on, for the game to find
 * there; @host is kept. Before the first draw. Returns 0 if out of memory: it is not then. */
/* What was drawn is brought back to the game's memory through @write where the game reads it with
 * the CPU: a few texels it draws now and then, a result it computes; and with @are_all, all that
 * is in rows there or no wider than a tile. Returns 0 if the device gives no room for it. */
int d3d12_draws_results(d3d12_draws_t* draws,
                        void (*write)(uint64_t address, const void* from, uint64_t size),
                        int are_all);
/* Such as were drawn since are there when this returns: before the game is told that the GPU is
 * done. Gives the batch to the GPU and waits for it, if there are any. */
void d3d12_draws_bring_results(d3d12_draws_t* draws);

int d3d12_draws_readbacks(d3d12_draws_t* draws, const d3d12_landing_host_t* host);
/* The game touches its memory at @address, where d3d12_landing_is_wanted (any thread's to ask):
 * what the GPU has written there is there when this returns. Waits for the GPU if it is not
 * done with it. */
void d3d12_draws_land(d3d12_draws_t* draws, uint64_t address, uint64_t size);
/* The data store as shaders left it, into the memory it is known by; waits for the GPU if they
 * have written it since */
void d3d12_draws_read_gds(d3d12_draws_t* draws, void* memory, uint32_t bytes);

/* The emulated GPU's own fills and copies, of the game's memory or the data store (as it is
 * known), where shaders have a hand in either end; the caller does them in memory too, but for
 * a copy this returns 0 for: what is copied is not in memory. */
void d3d12_draws_fill(d3d12_draws_t* draws, uint64_t address, uint32_t bytes, uint32_t value);
int d3d12_draws_copy(d3d12_draws_t* draws, uint64_t to, uint64_t from, uint32_t bytes);

/* A draw the caller found it cannot describe is counted: @result, D3D12_DRAW_SPECIAL or on */
void d3d12_draws_left_out(d3d12_draws_t* draws, int result);

/* The GPU wrote the memory at @address by itself, or a shader did: where that is what the
 * console knows of a target's tiles, the target is cleared by it, or with @is_clear 0 no longer is.
 * Returns whether it is there. */
int d3d12_draws_written(d3d12_draws_t* draws, uint64_t address, int is_clear);
/* A shader is to fill memory from @address on with @word, @bytes of it. Where that is a depth
 * target's stencil, all of it, it is done to the target: returns whether it was, and the shader is
 * then not to be run. */
int d3d12_draws_fill_stencil(d3d12_draws_t* draws, uint64_t address, uint64_t bytes, uint32_t word);
/* Whether any target has its tiles described somewhere */
int d3d12_draws_has_meta(const d3d12_draws_t* draws);
/* Whether a target's tiles are described at @address */
int d3d12_draws_is_meta(const d3d12_draws_t* draws, uint64_t address);

/* What the draws have done since the start, as text: how many were drawn, and left out for
 * what */
void d3d12_draws_describe(const d3d12_draws_t* draws, char* text, size_t size);

/* What has been recorded, given to the GPU: the mark it reaches when it is done */
uint64_t d3d12_draws_submit(d3d12_draws_t* draws);

/* The colour target the game has at @address (the one drawn into last, if there are more);
 * NULL for none. For the frame it shows from there. */
d3d12_drawn_target_t* d3d12_draws_target_at(d3d12_draws_t* draws, uint64_t address);

/* The same for the frame the game shows from @address, with what memory has there if that is
 * newer. One nothing was drawn into is made of the memory, where the host says how that has it
 * (d3d12_textures_host_t's describe_shown, which gets @group). */
d3d12_drawn_target_t* d3d12_draws_picture_at(d3d12_draws_t* draws, uint64_t address,
                                             const void* group);

/* Records @from drawn over the whole of the target @view (of the show format, @width by
 * @height, already in the state to be drawn into), which is @game_height lines to the game: what
 * the target has below those is left out. @is_blue_first: the picture has blue where its
 * format has red, and the other way round. Returns 0 if it could not be. */
int d3d12_draws_show(d3d12_draws_t* draws, d3d12_drawn_target_t* from,
                     D3D12_CPU_DESCRIPTOR_HANDLE view, uint32_t width, uint32_t height,
                     uint32_t game_height, int is_blue_first);

/* The list being recorded, for what a caller adds to it; what the draws had set is then
 * taken as gone. NULL if there is none. */
ID3D12GraphicsCommandList* d3d12_draws_list(d3d12_draws_t* draws);

/* The game's frame is done: targets not drawn into for a while are let go. */
void d3d12_draws_frame(d3d12_draws_t* draws);

RETRO_END_DECLS

#endif
