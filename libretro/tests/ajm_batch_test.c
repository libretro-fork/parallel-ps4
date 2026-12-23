/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* AJM's batches, a job's input as its decoder is given it:
 *   - in one buffer, it is read where the game has it;
 *   - in several, they are one after another in the instance's memory, which is kept from job
 *     to job and grown only when a job has more than any before it. */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/c_bridge.h"
#include "core/libraries/ajm/ajm_context.h"
#include "core/libraries/ajm/ajm_instance.h"

static int failures = 0;

#define CHECK(cond, what)                                                                          \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL %s (line %d)\n", what, __LINE__);                                         \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

static ajm_instance_t instance;
static const u8* expected;
static const u8* expected_at; /* where it has to be, or NULL for the instance's memory */
static size_t expected_size;
static int jobs;

void c_log(enum c_log_class c, enum c_log_level level, const char* func, const char* fmt, ...) {
    (void)c;
    (void)level;
    (void)func;
    (void)fmt;
}

void c_assert_fail(const char* file, int line, const char* func, const char* cond) {
    printf("%s:%d: %s: %s\n", file, line, func, cond);
    exit(1);
}

/* The context's: as ajm_context.c calls it, with one instance and no decoder */
void ajm_context_run_job(ajm_context_t* c, u32 batch_id, struct ajm_job* job) {
    (void)c;
    (void)batch_id;
    ajm_batch_join_input(&instance, job);
    ++jobs;
    CHECK(job->input_size == expected_size, "the input's size");
    CHECK(memcmp(job->input, expected, expected_size) == 0, "the input's bytes, in order");
    CHECK(job->input == (expected_at ? expected_at : instance.joined), "where the input is");
    CHECK(job->output.count == 1, "its output");
}

int main(void) {
    static u8 stream[9000];
    static u8 pcm[64];
    static u64 batch[128];
    static AjmSidebandResult result;
    AjmBuffer in[3];
    AjmBuffer out[1];
    const u8* kept;
    u8* end;
    size_t i;
    for (i = 0; i < sizeof(stream); ++i) {
        stream[i] = (u8)(i * 7 + (i >> 8));
    }
    out[0].p_address = pcm;
    out[0].size = sizeof(pcm);
    expected = stream;

    /* One buffer */
    expected_size = 1000;
    expected_at = stream;
    end = (u8*)ajm_batch_job_run_buffer_ra(batch, 1, 0, stream, 1000, pcm, sizeof(pcm), &result,
                                           sizeof(result), NULL);
    ajm_batch_run(NULL, 1, (u8*)batch, (size_t)(end - (u8*)batch));
    CHECK(jobs == 1 && instance.joined == NULL, "nothing kept for a job in one buffer");

    /* Three, an empty one between them, twice */
    in[0].p_address = stream;
    in[0].size = 1500;
    in[1].p_address = stream + 5000;
    in[1].size = 0;
    in[2].p_address = stream + 1500;
    in[2].size = 700;
    expected_size = 2200;
    expected_at = NULL;
    end = (u8*)ajm_batch_job_run_split_buffer_ra(batch, 1, 0, in, 3, out, 1, &result,
                                                 sizeof(result), NULL);
    ajm_batch_run(NULL, 1, (u8*)batch, (size_t)(end - (u8*)batch));
    kept = instance.joined;
    CHECK(jobs == 2 && kept != NULL, "joined in the instance's memory");
    in[2].size = 2000;
    expected_size = 3500;
    end = (u8*)ajm_batch_job_run_split_buffer_ra(batch, 1, 0, in, 3, out, 1, &result,
                                                 sizeof(result), NULL);
    ajm_batch_run(NULL, 1, (u8*)batch, (size_t)(end - (u8*)batch));
    CHECK(jobs == 3 && instance.joined == kept, "the same memory for the next");

    /* More than any before */
    in[2].size = 7400;
    expected_size = 8900;
    end = (u8*)ajm_batch_job_run_split_buffer_ra(batch, 1, 0, in, 3, out, 1, &result,
                                                 sizeof(result), NULL);
    ajm_batch_run(NULL, 1, (u8*)batch, (size_t)(end - (u8*)batch));
    CHECK(jobs == 4 && instance.joined_cap >= 8900, "grown for a larger one");
    free(instance.joined);
    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }
    puts("ajm_batch: ok");
    return 0;
}
