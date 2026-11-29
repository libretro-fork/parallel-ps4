/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Event scripts' frame waits made waits in seconds (common/emevd_patch.h): an
 * EMEVD file of version 0xCC (Bloodborne) or 0xCD (Dark Souls III, Sekiro) made here. */

#include <stdio.h>
#include <string.h>

#include "common/emevd_patch.h"

static int failures;

#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                    \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

static void put32(unsigned char* p, unsigned long v) {
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16);
    p[3] = (unsigned char)(v >> 24);
}

static void put64(unsigned char* p, unsigned long v) {
    put32(p, v);
    put32(p + 4, 0);
}

static unsigned long get32(const unsigned char* p) {
    return (unsigned long)p[0] | ((unsigned long)p[1] << 8) | ((unsigned long)p[2] << 16) |
           ((unsigned long)p[3] << 24);
}

static float getf(const unsigned char* p) {
    unsigned long v = get32(p);
    unsigned int bits = (unsigned int)v;
    float f;
    memcpy(&f, &bits, sizeof(f));
    return f;
}

static void putf(unsigned char* p, float f) {
    unsigned int bits;
    memcpy(&bits, &f, sizeof(bits));
    put32(p, bits);
}

/* The layout: header 0x80, events at 0x80 (2 of 0x30), instructions at 0xe0 (9 of 0x20),
 * parameters at 0x200 (1 of 0x20), values at 0x220 */
#define EVENTS 0x80
#define INSTRUCTIONS 0xe0
#define PARAMETERS 0x200
#define ARGUMENTS 0x220
#define FILE_SIZE 0x280

static unsigned arg_used;

static void instruction(unsigned char* f, unsigned index, long bank, long id, unsigned len) {
    unsigned char* in = f + INSTRUCTIONS + index * 0x20;
    put32(in, (unsigned long)bank);
    put32(in + 4, (unsigned long)id);
    put64(in + 8, len);
    if (len) {
        put64(in + 16, arg_used);
        arg_used += len;
    } else {
        /* The games' own: no place, all ones (a pointer to it would be out of bounds) */
        put32(in + 16, 0xffffffffUL);
        put32(in + 20, 0xffffffffUL);
    }
    put32(in + 24, 0xffffffffUL);
}

static unsigned char* args_of(unsigned char* f, unsigned index) {
    return f + ARGUMENTS + get32(f + INSTRUCTIONS + index * 0x20 + 16);
}

static void make_version(unsigned char* f, unsigned long version) {
    unsigned char* ev;
    memset(f, 0, FILE_SIZE);
    arg_used = 0;
    memcpy(f, "EVD\0", 4);
    f[5] = 0xff;
    put32(f + 8, version);
    put32(f + 0xc, FILE_SIZE);
    put64(f + 0x10, 2);
    put64(f + 0x18, EVENTS);
    put64(f + 0x20, 9);
    put64(f + 0x28, INSTRUCTIONS);
    put64(f + 0x50, 1);
    put64(f + 0x58, PARAMETERS);
    put64(f + 0x70, 0x60);
    put64(f + 0x78, ARGUMENTS);
    /* Event 0: seven instructions, no parameters */
    ev = f + EVENTS;
    put64(ev + 8, 7);
    put64(ev + 16, 0);
    put32(ev + 32, 0xffffffffUL);
    put32(ev + 36, 0xffffffffUL);
    instruction(f, 0, 1001, 1, 4); /* wait 60 frames */
    put32(args_of(f, 0), 60);
    instruction(f, 1, 1001, 3, 8); /* wait 30 to 90 frames */
    put32(args_of(f, 1), 30);
    put32(args_of(f, 1) + 4, 90);
    instruction(f, 2, 1, 1, 8); /* group 5 true after 15 frames */
    put32(args_of(f, 2), 5);
    put32(args_of(f, 2) + 4, 15);
    instruction(f, 3, 1, 3, 12); /* group 3 true after 3 to 6 frames */
    put32(args_of(f, 3), 3);
    put32(args_of(f, 3) + 4, 3);
    put32(args_of(f, 3) + 8, 6);
    instruction(f, 4, 1001, 0, 4); /* wait 1.5 seconds: left */
    putf(args_of(f, 4), 1.5f);
    instruction(f, 5, 2003, 2, 8); /* set an event flag: left */
    put32(args_of(f, 5), 1001);
    put32(args_of(f, 5) + 4, 1);
    instruction(f, 6, 1014, 0, 0); /* a label, no values */
    /* Event 1: two instructions; its parameter fills the first one's frames */
    ev = f + EVENTS + 0x30;
    put64(ev, 50);
    put64(ev + 8, 2);
    put64(ev + 16, 7 * 0x20);
    put64(ev + 24, 1);
    put64(ev + 32, 0);
    instruction(f, 7, 1001, 1, 4);
    put32(args_of(f, 7), 0);
    instruction(f, 8, 1001, 1, 4);
    put32(args_of(f, 8), 3);
    put64(f + PARAMETERS, 0);     /* the event's instruction 0 */
    put64(f + PARAMETERS + 8, 0); /* its first byte */
    put64(f + PARAMETERS + 16, 0);
    put32(f + PARAMETERS + 24, 4);
}

static void make(unsigned char* f) {
    make_version(f, 0xcc);
}

static void test_frames_version(unsigned long version) {
    unsigned char f[FILE_SIZE];
    make_version(f, version);
    CHECK(emevd_frames_to_seconds(f, sizeof(f)) == 5);
    CHECK(get32(f + INSTRUCTIONS + 4) == 0 && getf(args_of(f, 0)) == 2.0f);
    CHECK(get32(f + INSTRUCTIONS + 0x20 + 4) == 2 && getf(args_of(f, 1)) == 1.0f &&
          getf(args_of(f, 1) + 4) == 3.0f);
    CHECK(get32(f + INSTRUCTIONS + 0x40 + 4) == 0 && get32(args_of(f, 2)) == 5 &&
          getf(args_of(f, 2) + 4) == 0.5f);
    CHECK(get32(f + INSTRUCTIONS + 0x60 + 4) == 2 && get32(args_of(f, 3)) == 3 &&
          getf(args_of(f, 3) + 4) == 0.1f && getf(args_of(f, 3) + 8) == 0.2f);
    CHECK(get32(f + INSTRUCTIONS + 0x80 + 4) == 0 && getf(args_of(f, 4)) == 1.5f);
    CHECK(get32(f + INSTRUCTIONS + 0xa0) == 2003 && get32(args_of(f, 5)) == 1001);
    /* Filled in by the parameter: left; the one after it changed */
    CHECK(get32(f + INSTRUCTIONS + 0xe0 + 4) == 1 && get32(args_of(f, 7)) == 0);
    CHECK(get32(f + INSTRUCTIONS + 0x100 + 4) == 0 && getf(args_of(f, 8)) == 0.1f);
    /* Done again: nothing more to change */
    CHECK(emevd_frames_to_seconds(f, sizeof(f)) == 0);
}

/* Bloodborne's (0xCC) and Dark Souls III's and Sekiro's (0xCD) */
static void test_frames(void) {
    test_frames_version(0xcc);
    test_frames_version(0xcd);
}

static void test_malformed(void) {
    unsigned char f[FILE_SIZE], copy[FILE_SIZE];
    make(f);
    /* Cut short: the values are past the end; nothing is changed */
    memcpy(copy, f, sizeof(f));
    CHECK(emevd_frames_to_seconds(f, ARGUMENTS + 8) == -1);
    CHECK(memcmp(f, copy, sizeof(f)) == 0);
    /* An instruction count past the file */
    put64(f + EVENTS + 8, 0x100000);
    CHECK(emevd_frames_to_seconds(f, sizeof(f)) == -1);
    /* Not version 0xCC or 0xCD, not an EMEVD */
    make(f);
    put32(f + 8, 0xce);
    CHECK(emevd_frames_to_seconds(f, sizeof(f)) == -1);
    make(f);
    f[0] = 'X';
    CHECK(emevd_frames_to_seconds(f, sizeof(f)) == -1);
    CHECK(emevd_frames_to_seconds(NULL, 0) == -1);
}

int main(void) {
    test_frames();
    test_malformed();
    if (failures) {
        printf("emevd_patch_test: %d failures\n", failures);
        return 1;
    }
    printf("emevd_patch_test: ok\n");
    return 0;
}
