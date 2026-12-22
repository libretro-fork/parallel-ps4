/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Which draw of the frame before a draw is (amdgpu/draw_match.c): by signature and
 * ordinal, on frames made here. */

#include <stdio.h>
#include <string.h>

#include "video_core/amdgpu/draw_match.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("draw_match_test: FAILED: %s\n", what);
        failures++;
    }
}

#define POSITIONS 1000u

int main(void) {
    draw_match_t match;
    draw_match_run_t now;
    draw_match_run_t before;
    draw_match_run_t first_a;
    draw_match_run_t second_a;
    draw_match_run_t first_b;
    const uint64_t a = draw_match_signature(0x1111, 0x2222, 0x10000, 36, 1);
    const uint64_t b = draw_match_signature(0x1111, 0x2222, 0x20000, 36, 1);
    const uint64_t c = draw_match_signature(0x3333, 0x2222, 0x10000, 36, 1);
    uint32_t i;
    check(a != b && a != c && b != c, "another buffer or shader is another signature");
    check(a == draw_match_signature(0x1111, 0x2222, 0x10000, 36, 1) &&
              a != draw_match_signature(0x1111, 0x2222, 0x10000, 36, 2) &&
              a != draw_match_signature(0x1111, 0x2222, 0x10000, 35, 1),
          "the same draw is the same signature; another count is not");
    check(!draw_match_create(&match, 0, 10) && !draw_match_create(&match, 10, 0),
          "no room is no matcher");
    check(draw_match_create(&match, 8, POSITIONS) != 0, "a matcher");

    /* The first frame: nothing to match with */
    check(draw_match_draw(&match, a, 36, &first_a, &before) && first_a.first == 0 &&
              first_a.count == 36 && before.count == 0,
          "the first draw, matched with nothing");
    check(draw_match_draw(&match, b, 24, &first_b, &before) && first_b.first == 36 &&
              before.count == 0,
          "the second, after it in the buffer");
    check(draw_match_draw(&match, a, 36, &second_a, &before) && second_a.first == 60 &&
              before.count == 0,
          "a second draw of the first's signature");

    /* The second frame: by signature and ordinal, whatever order the signatures come in */
    draw_match_frame(&match);
    check(draw_match_draw(&match, b, 24, &now, &before) && now.first == POSITIONS &&
              before.first == first_b.first && before.count == 24,
          "the other half of the buffer; matched with the frame before's");
    check(draw_match_draw(&match, a, 36, &now, &before) && before.first == first_a.first &&
              before.count == 36,
          "the first of a signature with the first");
    check(draw_match_draw(&match, a, 36, &now, &before) && before.first == second_a.first,
          "the second with the second");
    check(draw_match_draw(&match, a, 36, &now, &before) && before.count == 0,
          "a third with nothing: there were two");
    check(draw_match_draw(&match, c, 36, &now, &before) && before.count == 0,
          "a draw not made the frame before with nothing");
    check(match.matched == 3, "three matched");

    /* The third frame matches with the second, not the first */
    draw_match_frame(&match);
    check(draw_match_draw(&match, c, 36, &now, &before) && now.first < POSITIONS &&
              before.count == 36 && before.first >= POSITIONS,
          "the frame before is the other half now");
    /* A draw of the same signature storing another number of positions (an indirect
     * draw's count) is matched with nothing, and takes its turn */
    check(draw_match_draw(&match, a, 30, &now, &before) && before.count == 0,
          "another size is no match");
    check(draw_match_draw(&match, a, 36, &now, &before) && before.count == 36,
          "the next of the signature is the frame before's second");
    check(draw_match_draw(&match, b, 0, &now, &before) == 0 && now.count == 0,
          "a draw of nothing stores nothing");

    /* Frames that do not follow: nothing is matched until one whole frame is in */
    draw_match_frame(&match);
    draw_match_reset(&match);
    check(draw_match_draw(&match, c, 36, &now, &before) && now.count == 36 && before.count == 0,
          "after a cut a draw the frame before made is matched with nothing");
    draw_match_frame(&match);
    check(draw_match_draw(&match, c, 36, &now, &before) && before.count == 36,
          "and the frame after is matched with the cut's own");

    /* No room: more draws than the matcher holds, more positions than the buffer */
    draw_match_frame(&match);
    for (i = 0; i < 8; i++) {
        check(draw_match_draw(&match, b + i, 10, &now, &before) != 0, "a draw there is room for");
    }
    check(draw_match_draw(&match, a, 10, &now, &before) == 0 && now.count == 0 && before.count == 0,
          "a ninth draw of eight stands still");
    draw_match_frame(&match);
    check(draw_match_draw(&match, a, 990, &now, &before) != 0, "most of the buffer");
    check(draw_match_draw(&match, b, 11, &now, &before) == 0, "more than is left of it");
    check(draw_match_draw(&match, b, 10, &now, &before) != 0 &&
              now.first == 990 + (now.first / POSITIONS) * POSITIONS,
          "what is left of it");

    /* Many frames of many signatures: every draw finds its own */
    draw_match_destroy(&match);
    check(draw_match_create(&match, 4096, 1u << 20) != 0, "a large matcher");
    {
        uint32_t frame;
        uint32_t wrong = 0;
        static uint32_t where[2][4096];
        for (frame = 0; frame < 6; frame++) {
            draw_match_frame(&match);
            for (i = 0; i < 4096; i++) {
                /* 1024 signatures, four draws each, interleaved */
                const uint64_t signature = draw_match_signature(i % 1024u, 7, 0x1000, 3, 1);
                draw_match_draw(&match, signature, 3 + (i % 5u), &now, &before);
                where[frame & 1u][i] = now.first;
                if (frame > 0 &&
                    (before.count != 3 + (i % 5u) || before.first != where[(frame & 1u) ^ 1u][i])) {
                    wrong++;
                }
            }
        }
        check(wrong == 0, "4096 draws of 1024 signatures, each matched with its own");
        check(match.matched == 4096, "all of the last frame's matched");
    }
    draw_match_destroy(&match);

    if (failures) {
        return 1;
    }
    printf("draw_match_test: ok\n");
    return 0;
}
