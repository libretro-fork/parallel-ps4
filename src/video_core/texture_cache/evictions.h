/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project */
/* SPDX-License-Identifier: GPL-2.0-or-later */

/* Images being let go for want of video memory whose picture only the GPU has: it is read back
 * into the game's memory first. That takes the GPU a frame or two, and nothing waits for it. The
 * image stays in the cache as it was until its read back has landed, and goes then, unless it
 * has been used in the meantime: it is then left where it is.
 *
 * Plain C89: what is tracked and what to do next. The texture cache does it. One thread, the
 * one that emulates the GPU, uses this. Nothing is allocated. */

#ifndef TEXTURE_CACHE_EVICTIONS_H
#define TEXTURE_CACHE_EVICTIONS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Each takes two of the write backs that can be landing at once (64), and there are others */
#define EVICTIONS_MAX 16

typedef enum eviction_stage {
    EVICTION_FREE = 0,
    /* A buffer over the same memory has been written: that is being read back, to tell from the
     * memory whether the image or the buffer has what is newest */
    EVICTION_COMPARE,
    /* The image is being read back */
    EVICTION_READ_BACK
} eviction_stage_t;

typedef struct eviction {
    uint64_t eviction_uid; /* the image's, never used twice */
    uint64_t used_at;      /* when the image was last used, as this began */
    uint64_t memory_size;  /* what letting it go gives back */
    uint32_t image_index;
    int stage;     /* eviction_stage_t */
    int is_landed; /* the GPU is done, and the game's memory has it */
} eviction_t;

typedef struct evictions {
    eviction_t entries[EVICTIONS_MAX];
    uint64_t memory_size; /* of all of them */
    int num_live;
} evictions_t;

/* What the texture cache finds of an image whose read back has landed */
typedef struct eviction_look {
    uint64_t used_at;
    int is_there;         /* still in the cache, and still what is newest */
    int has_newer_buffer; /* the GPU wrote a buffer over its memory since */
} eviction_look_t;

typedef enum eviction_step {
    EVICTION_STEP_WAIT = 0, /* not landed yet */
    EVICTION_STEP_KEEP,     /* used, written or gone since: no longer to be let go */
    EVICTION_STEP_COMPARE,  /* compare the memory with what it was: then evictions_next */
    EVICTION_STEP_LET_GO    /* the memory has it: free the image */
} eviction_step_t;

/* Begins one. 0 when there are as many as there can be, or this one is there. */
int evictions_begin(evictions_t* evictions, uint32_t image_index, uint64_t uid, uint64_t used_at,
                    uint64_t memory_size, eviction_stage_t stage);

int evictions_has(const evictions_t* evictions, uint64_t uid);

/* The GPU is done with what @uid's stage asked of it. One that has ended is no matter. */
void evictions_landed(evictions_t* evictions, uint64_t uid);

/* What to do about @entry now. Changes nothing. */
eviction_step_t evictions_step(const eviction_t* entry, const eviction_look_t* look);

/* From EVICTION_COMPARE on to EVICTION_READ_BACK */
void evictions_next(eviction_t* entry);

void evictions_end(evictions_t* evictions, uint64_t uid);

/* What is in use of @total_size once those begun are gone */
uint64_t evictions_memory_after(const evictions_t* evictions, uint64_t total_size);

#ifdef __cplusplus
}
#endif

#endif /* TEXTURE_CACHE_EVICTIONS_H */
