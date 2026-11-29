/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdint.h>
#include <string.h>

#include "common/emevd_patch.h"

/* The banks and instructions: 1, conditions (0 seconds passed, 1 frames
 * passed, 2 random seconds passed, 3 random frames passed; a condition group
 * first, then the values); 1001, waits (0 seconds, 1 frames, 2 random
 * seconds, 3 random frames; the values only). Each frame instruction's
 * seconds one is the id below it, its values in the same places. */
#define EMEVD_BANK_CONDITION 1
#define EMEVD_BANK_WAIT 1001

/* Version 0xCC (Bloodborne) and 0xCD (Dark Souls III and Sekiro, which add a block of
 * strings after the arguments, at 0x80): the same header up to there, the same
 * events, instructions and parameters, the same banks */
#define EMEVD_HEADER_SIZE 0x80
#define EMEVD_EVENT_SIZE 0x30
#define EMEVD_INSTRUCTION_SIZE 0x20
#define EMEVD_PARAMETER_SIZE 0x20

static uint32_t emevd_le32(const unsigned char* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t emevd_le64(const unsigned char* p) {
    return (uint64_t)emevd_le32(p) | ((uint64_t)emevd_le32(p + 4) << 32);
}

static void emevd_put_le32(unsigned char* p, uint32_t v) {
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16);
    p[3] = (unsigned char)(v >> 24);
}

/* The frame count at @p made seconds: a float of frames / 30 written there */
static void emevd_frames_at(unsigned char* p) {
    const int32_t frames = (int32_t)emevd_le32(p);
    const float seconds = (float)frames / 30.0f;
    uint32_t bits;
    memcpy(&bits, &seconds, sizeof(bits));
    emevd_put_le32(p, bits);
}

/* Whether [@off, @off + @size) is within @len */
static int emevd_fits(uint64_t off, uint64_t size, size_t len) {
    return off <= (uint64_t)len && size <= (uint64_t)len - off;
}

int emevd_frames_to_seconds(unsigned char* data, size_t len) {
    uint64_t event_count, events, instructions, parameters, arguments;
    uint64_t e;
    int changed = 0;
    if (!data || len < EMEVD_HEADER_SIZE || memcmp(data, "EVD\0", 4) != 0 || data[4] != 0 ||
        data[5] != 0xff || (emevd_le32(data + 8) != 0xcc && emevd_le32(data + 8) != 0xcd))
        return -1;
    event_count = emevd_le64(data + 0x10);
    events = emevd_le64(data + 0x18);
    instructions = emevd_le64(data + 0x28);
    parameters = emevd_le64(data + 0x58);
    arguments = emevd_le64(data + 0x78);
    if (event_count > len / EMEVD_EVENT_SIZE ||
        !emevd_fits(events, event_count * EMEVD_EVENT_SIZE, len) || instructions > len ||
        parameters > len || arguments > len)
        return -1;
    /* Checked whole first, so a malformed file is left as it is */
    for (e = 0; e < event_count; e++) {
        const unsigned char* ev = data + events + e * EMEVD_EVENT_SIZE;
        const uint64_t count = emevd_le64(ev + 8);
        const uint64_t first = emevd_le64(ev + 16);
        const uint64_t param_count = emevd_le64(ev + 24);
        const uint64_t param_first = emevd_le64(ev + 32);
        uint64_t i;
        if (count > len / EMEVD_INSTRUCTION_SIZE ||
            !emevd_fits(instructions + first, count * EMEVD_INSTRUCTION_SIZE, len))
            return -1;
        if (param_count != 0 &&
            (param_count > len / EMEVD_PARAMETER_SIZE ||
             !emevd_fits(parameters + param_first, param_count * EMEVD_PARAMETER_SIZE, len)))
            return -1;
        for (i = 0; i < count; i++) {
            const unsigned char* in = data + instructions + first + i * EMEVD_INSTRUCTION_SIZE;
            /* No values: no place for them either (all ones) */
            if (emevd_le64(in + 8) != 0 &&
                !emevd_fits(arguments + emevd_le64(in + 16), emevd_le64(in + 8), len))
                return -1;
        }
    }
    for (e = 0; e < event_count; e++) {
        const unsigned char* ev = data + events + e * EMEVD_EVENT_SIZE;
        const uint64_t count = emevd_le64(ev + 8);
        const uint64_t first = emevd_le64(ev + 16);
        const uint64_t param_count = emevd_le64(ev + 24);
        const uint64_t param_first = emevd_le64(ev + 32);
        uint64_t i;
        for (i = 0; i < count; i++) {
            unsigned char* in = data + instructions + first + i * EMEVD_INSTRUCTION_SIZE;
            const int32_t bank = (int32_t)emevd_le32(in);
            const int32_t id = (int32_t)emevd_le32(in + 4);
            const uint64_t arg_len = emevd_le64(in + 8);
            /* Where the values are (taken once they are known to be there: an
             * instruction without values has no place for them, all ones), and how many */
            unsigned char* args;
            unsigned at, values, v;
            uint64_t p;
            int filled = 0;
            if (bank == EMEVD_BANK_WAIT && (id == 1 || id == 3)) {
                at = 0;
                values = id == 1 ? 1u : 2u;
            } else if (bank == EMEVD_BANK_CONDITION && (id == 1 || id == 3)) {
                at = 4;
                values = id == 1 ? 1u : 2u;
            } else {
                continue;
            }
            if (arg_len < (uint64_t)(at + 4 * values))
                continue;
            for (p = 0; p < param_count; p++) {
                const unsigned char* pr =
                    data + parameters + param_first + p * EMEVD_PARAMETER_SIZE;
                if (emevd_le64(pr) == i) {
                    filled = 1;
                    break;
                }
            }
            if (filled)
                continue;
            args = data + arguments + emevd_le64(in + 16);
            for (v = 0; v < values; v++)
                emevd_frames_at(args + at + 4 * v);
            emevd_put_le32(in + 4, (uint32_t)(id - 1));
            changed++;
        }
    }
    return changed;
}

int emevd_frames_to_seconds_cb(unsigned char* data, size_t len, void* ctx) {
    (void)ctx;
    return emevd_frames_to_seconds(data, len);
}
