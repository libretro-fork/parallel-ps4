/* Images let go once the game's memory has them (evictions.c), against a plain model of a GPU
 * that is some frames behind: no picture is ever lost, an image in use is never let go, those
 * left alone all go, and the count of memory comes out. */

#include <stdio.h>
#include <string.h>

#include "video_core/texture_cache/evictions.h"

#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #c);                                  \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

static unsigned long long rs = 0x9E3779B97F4A7C15ULL;
static unsigned rnd(unsigned n) {
    rs ^= rs << 13;
    rs ^= rs >> 7;
    rs ^= rs << 17;
    return (unsigned)(rs >> 11) % n;
}

#define NUM_IMAGES 40
#define GPU_BEHIND 3

/* What the image, the buffer over it and the game's memory hold: the higher, the newer */
typedef struct model_image {
    uint64_t uid;
    uint64_t used_at;
    unsigned picture;
    unsigned buffer;
    unsigned memory;
    int is_there;
} model_image_t;

typedef struct model_landing {
    unsigned value;
    uint64_t uid;
    uint64_t frame;
    int image;
    int is_live;
} model_landing_t;

static model_image_t images[NUM_IMAGES];
static model_landing_t landings[EVICTIONS_MAX];
static evictions_t evictions;

static void read_back(int image, uint64_t frame, int is_compare) {
    int i;
    for (i = 0; i < EVICTIONS_MAX; i++) {
        if (!landings[i].is_live) {
            landings[i].is_live = 1;
            landings[i].image = image;
            landings[i].uid = images[image].uid;
            landings[i].frame = frame + GPU_BEHIND;
            landings[i].value = is_compare ? images[image].buffer : images[image].picture;
            return;
        }
    }
}

static void land(uint64_t frame) {
    int i;
    for (i = 0; i < EVICTIONS_MAX; i++) {
        if (landings[i].is_live && landings[i].frame <= frame) {
            if (landings[i].value > images[landings[i].image].memory) {
                images[landings[i].image].memory = landings[i].value;
            }
            evictions_landed(&evictions, landings[i].uid);
            landings[i].is_live = 0;
        }
    }
}

static int run_model(void) {
    uint64_t frame, next_uid = 1;
    unsigned newest = 1, num_let_go = 0, num_kept = 0, num_compared = 0;
    int i, num_there = 0;
    for (i = 0; i < NUM_IMAGES; i++) {
        images[i].uid = next_uid++;
        images[i].picture = newest++;
        images[i].is_there = 1;
    }
    /* The last frames use nothing: all of them go */
    for (frame = 1; frame < 20200; frame++) {
        land(frame);
        for (i = 0; i < EVICTIONS_MAX; i++) {
            eviction_t* const entry = &evictions.entries[i];
            model_image_t* image;
            eviction_look_t look;
            unsigned buffer_was;
            if (entry->stage == EVICTION_FREE) {
                continue;
            }
            image = &images[entry->image_index];
            buffer_was = image->buffer;
            look.used_at = image->used_at;
            look.is_there = image->is_there;
            look.has_newer_buffer = image->buffer > image->picture && image->buffer > image->memory;
            switch (evictions_step(entry, &look)) {
            case EVICTION_STEP_WAIT:
                break;
            case EVICTION_STEP_KEEP:
                num_kept++;
                evictions_end(&evictions, entry->eviction_uid);
                break;
            case EVICTION_STEP_COMPARE:
                num_compared++;
                if (buffer_was < image->picture) {
                    evictions_next(entry);
                    read_back((int)entry->image_index, frame, 0);
                    break;
                }
                /* fall through */
            case EVICTION_STEP_LET_GO: {
                const unsigned most =
                    image->picture > image->buffer ? image->picture : image->buffer;
                CHECK(image->memory == most);
                CHECK(image->used_at + GPU_BEHIND <= frame);
                evictions_end(&evictions, entry->eviction_uid);
                image->is_there = 0;
                num_let_go++;
                break;
            }
            }
        }
        if (frame < 20000) {
            for (i = 0; i < 3; i++) {
                model_image_t* const image = &images[rnd(NUM_IMAGES)];
                if (!image->is_there) {
                    /* Made again under a new number, of what the memory has */
                    image->uid = next_uid++;
                    image->is_there = 1;
                    image->picture = image->memory;
                }
                image->used_at = frame;
                if (rnd(2)) {
                    image->picture = newest++;
                }
            }
            if (rnd(4) == 0) {
                images[rnd(NUM_IMAGES)].buffer = newest++;
            }
        }
        for (i = 0; i < NUM_IMAGES; i++) {
            model_image_t* const image = &images[i];
            const int is_compare = image->buffer > image->memory;
            if (image->is_there && image->used_at + 5 < frame &&
                evictions_begin(&evictions, (uint32_t)i, image->uid, image->used_at, 100 + i,
                                is_compare ? EVICTION_COMPARE : EVICTION_READ_BACK)) {
                CHECK(evictions_has(&evictions, image->uid));
                CHECK(!evictions_begin(&evictions, (uint32_t)i, image->uid, image->used_at, 1,
                                       EVICTION_READ_BACK));
                read_back(i, frame, is_compare);
            }
        }
        CHECK(evictions.num_live <= EVICTIONS_MAX);
    }
    for (i = 0; i < NUM_IMAGES; i++) {
        num_there += images[i].is_there;
    }
    CHECK(num_there == 0);
    CHECK(num_let_go > 1000 && num_kept > 1000 && num_compared > 100);
    CHECK(evictions.num_live == 0 && evictions.memory_size == 0);
    return 0;
}

int main(void) {
    int i;
    /* As many as there can be, and what is in use once they are gone */
    for (i = 0; i < EVICTIONS_MAX; i++) {
        CHECK(evictions_begin(&evictions, (uint32_t)i, (uint64_t)i + 1, 0, 10, EVICTION_COMPARE));
    }
    CHECK(!evictions_begin(&evictions, 99, 99, 0, 10, EVICTION_COMPARE));
    CHECK(evictions_memory_after(&evictions, 1000) == 1000 - 10 * EVICTIONS_MAX);
    CHECK(evictions_memory_after(&evictions, 5) == 0);
    evictions_landed(&evictions, 12345); /* ended long ago */
    evictions_end(&evictions, 12345);
    for (i = 0; i < EVICTIONS_MAX; i++) {
        evictions_end(&evictions, (uint64_t)i + 1);
    }
    CHECK(evictions.num_live == 0 && evictions.memory_size == 0);
    memset(&evictions, 0, sizeof(evictions));
    if (run_model()) {
        return 1;
    }
    printf("evictions_test: ok\n");
    return 0;
}
