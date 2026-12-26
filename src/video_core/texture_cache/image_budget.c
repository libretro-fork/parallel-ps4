/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/texture_cache/image_budget.h"

typedef struct budget_rule {
    uint32_t oldest; /* frames unused, from which it goes */
    uint32_t most;   /* in a pass */
    uint32_t reads_back;
} budget_rule_t;

static const budget_rule_t budget_rules[4] = {
    {3600, 2, 0}, /* plenty: what a minute has not used, so that there is an end to them */
    {300, 10, 0},
    {60, 20, 1},
    {8, 64, 1}, /* next to nothing left */
};
/* Frames unused from which, with next to nothing left, one goes with what only the GPU has. The
 * other way out is a device that has no memory for the next one. */
#define BUDGET_LOST_AGE 600u

void image_budget_of_memory(image_budget_t* budget, uint64_t total) {
    const uint64_t reserve = (uint64_t)384 << 20;
    uint64_t last = total / 100u * 85u;
    if (total < last + reserve) {
        /* Room for what a frame makes, before the next pass */
        last = total > reserve * 2u ? total - reserve : total / 2u;
    }
    budget->begins[2] = last;
    budget->begins[1] = last / 100u * 82u;
    budget->begins[0] = last / 100u * 60u;
}

void image_budget_of_count(image_budget_t* budget, uint32_t total) {
    budget->begins[0] = (uint64_t)total * 3u / 4u;
    budget->begins[1] = (uint64_t)total * 7u / 8u;
    budget->begins[2] = (uint64_t)total * 15u / 16u;
}

uint32_t image_budget_rule(const image_budget_t* budget, uint64_t used) {
    return used >= budget->begins[2]   ? 3u
           : used >= budget->begins[1] ? 2u
                                       : (uint32_t)(used >= budget->begins[0]);
}

image_budget_step_t image_budget_next(uint32_t number, uint64_t age, uint32_t gone,
                                      image_budget_content_t content) {
    const budget_rule_t* const rule = &budget_rules[number];
    if (gone >= rule->most || age < rule->oldest) {
        return IMAGE_BUDGET_STOP;
    }
    switch (content) {
    case IMAGE_BUDGET_NOTHING:
        return IMAGE_BUDGET_LET_GO;
    case IMAGE_BUDGET_READABLE:
        return rule->reads_back ? IMAGE_BUDGET_READ_BACK : IMAGE_BUDGET_KEEP;
    default:
        return number == 3u && age >= BUDGET_LOST_AGE ? IMAGE_BUDGET_LET_GO : IMAGE_BUDGET_KEEP;
    }
}

uint64_t image_budget_used(uint64_t reported, uint64_t slack, uint64_t leaving) {
    const uint64_t not_used = slack + leaving;
    return reported > not_used ? reported - not_used : 0u;
}
