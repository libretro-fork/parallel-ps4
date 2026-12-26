/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* When images that are not used are let go (image_budget.c): the rules by themselves, and a game
 * played with them. With memory to spare nothing it comes back to is made twice, and when it goes
 * through more than there is, what is in use stays within it and what is on the screen is kept. */

#include <stdio.h>
#include <string.h>

#include "video_core/texture_cache/image_budget.h"

#define MB ((uint64_t)1 << 20)

static int failures = 0;
static unsigned seed = 9;

static uint32_t pick(uint32_t n) {
    seed = seed * 1103515245u + 12345u;
    return (seed >> 12) % n;
}

static void check(int is_right, const char* what) {
    if (!is_right) {
        printf("FAIL %s\n", what);
        ++failures;
    }
}

static void rules(void) {
    image_budget_t budget;
    uint64_t total;
    uint32_t rule, age, gone, content;
    for (total = 128 * MB; total <= 65536 * MB; total += total / 7) {
        image_budget_of_memory(&budget, total);
        check(budget.begins[0] > total / 5 && budget.begins[0] < budget.begins[1] &&
                  budget.begins[1] < budget.begins[2] && budget.begins[2] <= total / 100 * 85 &&
                  (total < 800 * MB || total - budget.begins[2] >= 384 * MB),
              "each later than the one before, with room left at the end");
        check(image_budget_rule(&budget, 0) == 0 &&
                  image_budget_rule(&budget, budget.begins[0] - 1) == 0 &&
                  image_budget_rule(&budget, budget.begins[0]) == 1 &&
                  image_budget_rule(&budget, budget.begins[1]) == 2 &&
                  image_budget_rule(&budget, budget.begins[2]) == 3 &&
                  image_budget_rule(&budget, UINT64_MAX) == 3,
              "the rule by what is in use");
    }
    image_budget_of_count(&budget, 65535);
    check(image_budget_rule(&budget, 49000) == 0 && image_budget_rule(&budget, 65000) == 3,
          "the rule by how many there are");
    /* The less there is left the more goes, never the less */
    for (age = 0; age < 4000; age += 7) {
        for (gone = 0; gone < 70; gone++) {
            for (content = 0; content < 3; content++) {
                int went = 0, stopped = 1;
                for (rule = 0; rule < 4; rule++) {
                    const image_budget_step_t step =
                        image_budget_next(rule, age, gone, (image_budget_content_t)content);
                    const int goes = step == IMAGE_BUDGET_LET_GO || step == IMAGE_BUDGET_READ_BACK;
                    if ((went && !goes) || (!stopped && step == IMAGE_BUDGET_STOP) ||
                        (content == IMAGE_BUDGET_READABLE && step == IMAGE_BUDGET_LET_GO) ||
                        (content != IMAGE_BUDGET_READABLE && step == IMAGE_BUDGET_READ_BACK)) {
                        check(0, "more goes with less left, and as what it is");
                        return;
                    }
                    went = goes;
                    stopped = step == IMAGE_BUDGET_STOP;
                }
            }
        }
    }
    check(image_budget_next(3, 7, 0, IMAGE_BUDGET_NOTHING) == IMAGE_BUDGET_STOP,
          "what the last frames used stays, whatever there is left");
    check(image_budget_next(1, 1000, 9, IMAGE_BUDGET_NOTHING) == IMAGE_BUDGET_LET_GO &&
              image_budget_next(1, 1000, 10, IMAGE_BUDGET_NOTHING) == IMAGE_BUDGET_STOP &&
              image_budget_next(3, 1000, 64, IMAGE_BUDGET_NOTHING) == IMAGE_BUDGET_STOP,
          "no more in a pass than a frame can bear");
    check(image_budget_next(3, 100, 0, IMAGE_BUDGET_LOST) == IMAGE_BUDGET_KEEP &&
              image_budget_next(2, 3000, 0, IMAGE_BUDGET_LOST) == IMAGE_BUDGET_KEEP &&
              image_budget_next(3, 1000, 0, IMAGE_BUDGET_LOST) == IMAGE_BUDGET_LET_GO,
          "what can not be read back goes last");
    check(image_budget_used(100, 30, 20) == 50 && image_budget_used(100, 90, 20) == 0,
          "what is in use of what is taken");
}

/* --- A game --- */

#define IMAGES 4000u
static uint32_t used_at[IMAGES];
static uint8_t is_made[IMAGES];
static uint32_t times_made;
static uint64_t in_use;

static void use(uint32_t image, uint32_t frame, uint64_t size) {
    if (!is_made[image]) {
        is_made[image] = 1;
        in_use += size;
        ++times_made;
    }
    used_at[image] = frame;
}

/* The pass, over the unused longest first; frames from the last pass are one */
static void collect(const image_budget_t* budget, uint32_t frame, uint64_t size) {
    static uint32_t order[IMAGES];
    static uint32_t heads[8192];
    uint32_t i, n = 0, gone = 0, age;
    memset(heads, 0xFF, sizeof(heads));
    for (i = 0; i < IMAGES; i++) {
        if (is_made[i]) {
            age = frame - used_at[i];
            age = age < 8191 ? age : 8191;
            order[i] = heads[age];
            heads[age] = i;
        }
    }
    for (n = 8192; n-- > 0;) {
        for (i = heads[n]; i != UINT32_MAX; i = order[i]) {
            const image_budget_step_t step = image_budget_next(
                image_budget_rule(budget, in_use), frame - used_at[i], gone, IMAGE_BUDGET_NOTHING);
            if (step == IMAGE_BUDGET_STOP) {
                return;
            }
            is_made[i] = 0;
            in_use -= size;
            ++gone;
        }
    }
}

static void start(void) {
    memset(is_made, 0, sizeof(is_made));
    times_made = 0;
    in_use = 0;
}

static void a_game(void) {
    image_budget_t budget;
    uint32_t frame, i;
    uint64_t most = 0;
    int was_kept = 1;
    image_budget_of_memory(&budget, 8192 * MB);
    /* 3 GB in all, a room of which is looked into every three seconds */
    start();
    for (frame = 1; frame < 6000; frame++) {
        for (i = 0; i < 300; i++) {
            use(i, frame, 4 * MB);
        }
        for (i = 0; i < 450; i++) {
            if (frame % 180 == 0) {
                use(300 + i, frame, 4 * MB);
            }
        }
        collect(&budget, frame, 4 * MB);
    }
    printf("image_budget: with memory to spare, %u images made %u times\n", 750, times_made);
    check(times_made == 750, "nothing made twice with memory to spare");
    /* 16 GB in all, of which 40 MB are new each frame */
    start();
    for (frame = 1; frame < 6000; frame++) {
        for (i = 0; i < 300; i++) {
            was_kept &= frame == 1 || is_made[i];
            use(i, frame, 4 * MB);
        }
        for (i = 0; i < 10; i++) {
            use(300 + (frame * 10 + pick(10)) % (IMAGES - 300), frame, 4 * MB);
        }
        most = in_use > most ? in_use : most;
        collect(&budget, frame, 4 * MB);
    }
    printf("image_budget: with too little, %u MB in use at most of %u\n", (unsigned)(most / MB),
           8192u);
    check(most < 8192 * MB - 384 * MB && was_kept, "within what there is, and the scene kept");
}

int main(void) {
    rules();
    a_game();
    if (!failures) {
        printf("image_budget: all passed\n");
    }
    return failures != 0;
}
