/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Oodle Kraken streams decoded (common/kraken_decode.h), each made here by hand:
 *   - a stored block; a block stored whole inside its header;
 *   - LZ chunks of stored streams: a match at the last distance, a long one, a new
 *     distance, literals as they are and added to the bytes before them;
 *   - a Huffman-coded stream (a list of three symbols' code lengths, the three
 *     bit streams taken in turn, one of them backwards);
 *   - refused: a stream not all used or cut short, checksums, a kind of stream
 *     not done (tANS), a match before the start, a wrong output size. */

#include <stdio.h>
#include <string.h>

#include "common/kraken_decode.h"

static int failures;

#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                    \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

static unsigned char out[256];

/* A block: its header (Kraken, a new start), a block header for @packed bytes, a
 * chunk header (@chunk: LZ, @mode, @len bytes) */
static size_t lz_block(unsigned char* s, unsigned mode, const unsigned char* chunk, size_t len) {
    const unsigned long q = (unsigned long)(3 + len - 1);
    const unsigned long h = 0x800000ul | ((unsigned long)mode << 19) | (unsigned long)len;
    s[0] = 0x8c;
    s[1] = 0x06;
    s[2] = (unsigned char)(q >> 16);
    s[3] = (unsigned char)(q >> 8);
    s[4] = (unsigned char)q;
    s[5] = (unsigned char)(h >> 16);
    s[6] = (unsigned char)(h >> 8);
    s[7] = (unsigned char)h;
    memcpy(s + 8, chunk, len);
    return 8 + len;
}

static void test_stored(void) {
    static const unsigned char s[] = {0x4c, 0x06, 'h', 'e', 'l', 'l', 'o'};
    static const unsigned char w[] = {0x8c, 0x06, 0x00, 0x00, 0x04, 'w', 'h', 'o', 'l', 'e'};
    static unsigned char longer[sizeof(s) + 1];
    CHECK(kraken_decode(s, sizeof(s), out, 5) == 0 && memcmp(out, "hello", 5) == 0);
    /* Cut short, one byte over, the wrong size asked for */
    CHECK(kraken_decode(s, sizeof(s) - 1, out, 5) == -1);
    memcpy(longer, s, sizeof(s));
    CHECK(kraken_decode(longer, sizeof(longer), out, 5) == -1);
    CHECK(kraken_decode(s, sizeof(s), out, 6) == -1);
    /* Not Kraken; with checksums */
    {
        unsigned char t[sizeof(s)];
        memcpy(t, s, sizeof(s));
        t[1] = 0x0a;
        CHECK(kraken_decode(t, sizeof(t), out, 5) == -1);
        t[1] = 0x86;
        CHECK(kraken_decode(t, sizeof(t), out, 5) == -1);
    }
    /* The block's compressed size is its output's: stored */
    CHECK(kraken_decode(w, sizeof(w), out, 5) == 0 && memcmp(out, "whole", 5) == 0);
}

static void test_lz(void) {
    /* 8 bytes as they are; no literals before two matches of 16 at the last distance
     * (8, the first); 4 literals after: WXYZ as they are (mode 1) */
    static const unsigned char c1[] = {'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H',
                                       0x00, 0x00, 0x04, 'W', 'X', 'Y', 'Z', /* literals */
                                       0x00, 0x00, 0x02, 0x38, 0x38, /* two commands */
                                       0x00, 0x00, 0x00,       /* no distances */
                                       0x00, 0x00, 0x00,       /* no lengths */
                                       0x80};                  /* no long lengths */
    /* 2 literals, then a match of 5 at a new distance (10: its code 0x02, 4 bits of 0),
     * then one of 16 at it again */
    static const unsigned char c2[] = {'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H',
                                       0x00, 0x00, 0x02, 'I', 'J',
                                       0x00, 0x00, 0x02, 0xce, 0x38,
                                       0x00, 0x00, 0x01, 0x02,
                                       0x00, 0x00, 0x00,
                                       0x00, 0x80};
    /* A match of 14 + 3 + 5 (its length in the lengths, 5) at the last distance */
    static const unsigned char c3[] = {'0', '1', '2', '3', '4', '5', '6', '7',
                                       0x00, 0x00, 0x00,
                                       0x00, 0x00, 0x01, 0x3c,
                                       0x00, 0x00, 0x00,
                                       0x00, 0x00, 0x01, 0x05,
                                       0x80};
    static unsigned char s[64];
    size_t n;
    unsigned i;
    n = lz_block(s, 1, c1, sizeof(c1));
    CHECK(kraken_decode(s, n, out, 44) == 0);
    for (i = 0; i < 40; i++)
        CHECK(out[i] == (unsigned char)('A' + i % 8));
    CHECK(memcmp(out + 40, "WXYZ", 4) == 0);
    /* The same with literals added to the bytes 8 before them (mode 0) */
    n = lz_block(s, 0, c1, sizeof(c1));
    CHECK(kraken_decode(s, n, out, 44) == 0 && out[39] == 'H' &&
          out[40] == (unsigned char)('A' + 'W') && out[43] == (unsigned char)('D' + 'Z'));
    /* Fewer or more bytes than the chunk makes */
    n = lz_block(s, 1, c1, sizeof(c1));
    CHECK(kraken_decode(s, n, out, 43) == -1);
    CHECK(kraken_decode(s, n, out, 45) == -1);
    n = lz_block(s, 1, c2, sizeof(c2));
    CHECK(kraken_decode(s, n, out, 31) == 0);
    for (i = 0; i < 31; i++)
        CHECK(out[i] == (unsigned char)('A' + i % 10));
    {
        /* The distance's code 0x12 (4 + 1 bits: 26): before the start */
        unsigned char t[sizeof(c2)];
        memcpy(t, c2, sizeof(c2));
        t[21] = 0x12;
        n = lz_block(s, 1, t, sizeof(t));
        CHECK(kraken_decode(s, n, out, 31) == -1);
    }
    n = lz_block(s, 1, c3, sizeof(c3));
    CHECK(kraken_decode(s, n, out, 30) == 0);
    for (i = 0; i < 30; i++)
        CHECK(out[i] == (unsigned char)('0' + i % 8));
}

/* Bits written the lowest of each byte first */
typedef struct bitw {
    unsigned char b[32];
    unsigned n;
} bitw_t;

static void put_bit(bitw_t* w, unsigned bit) {
    if (bit)
        w->b[w->n >> 3] |= (unsigned char)(1u << (w->n & 7));
    w->n++;
}

/* A symbol's code, its first bit first */
static void put_code(bitw_t* w, unsigned code, unsigned len) {
    while (len--)
        put_bit(w, (code >> len) & 1u);
}

static void test_huffman(void) {
    /* a 0, b 10, c 11; the message in three streams, taken in turn */
    static const char msg[] = "abcabcaabcbaccaaaaaaaabababacacacaaaabbbbccccaaaaaaaaaaaaaabc";
    static bitw_t st[3];
    static unsigned char chunk[96], s[128];
    size_t at = 0, n, hs, i, total;
    unsigned k;
    memset(st, 0, sizeof(st));
    for (i = 0; i < sizeof(msg) - 1; i++) {
        const char c = msg[i];
        put_code(&st[i % 3], c == 'a' ? 0u : c == 'b' ? 2u : 3u, c == 'a' ? 1u : 2u);
    }
    memcpy(chunk, "ABCDEFGH", 8);
    at = 8;
    /* The literals: Huffman in one part, 14 bytes; its size filled in below */
    hs = at;
    at += 5;
    /* Old form, a list: 3 symbols, 1 bit of length each: a 1, b 2, c 2 (40 bits) */
    chunk[at++] = 0x00;
    chunk[at++] = 0xcb;
    chunk[at++] = 0x09;
    chunk[at++] = 0x8a;
    chunk[at++] = 0xc7;
    {
        const unsigned na = (st[0].n + 7) >> 3, nb = (st[1].n + 7) >> 3, nc = (st[2].n + 7) >> 3;
        chunk[at++] = (unsigned char)na;
        chunk[at++] = 0;
        memcpy(chunk + at, st[0].b, na);
        at += na;
        memcpy(chunk + at, st[2].b, nc);
        at += nc;
        for (k = 0; k < nb; k++)
            chunk[at++] = st[1].b[nb - 1 - k];
    }
    {
        const unsigned long packed = (unsigned long)(at - hs - 5);
        const unsigned long bits = ((unsigned long)(sizeof(msg) - 2) << 18) | packed;
        chunk[hs] = 0x20;
        chunk[hs + 1] = (unsigned char)(bits >> 24);
        chunk[hs + 2] = (unsigned char)(bits >> 16);
        chunk[hs + 3] = (unsigned char)(bits >> 8);
        chunk[hs + 4] = (unsigned char)bits;
    }
    /* No commands: all literals */
    memset(chunk + at, 0, 9);
    at += 9;
    chunk[at++] = 0x80;
    total = 8 + sizeof(msg) - 1;
    n = lz_block(s, 1, chunk, at);
    CHECK(kraken_decode(s, n, out, total) == 0 && memcmp(out, "ABCDEFGH", 8) == 0 &&
          memcmp(out + 8, msg, sizeof(msg) - 1) == 0);
    /* The stream marked tANS: not done */
    s[8 + hs] = 0x10;
    CHECK(kraken_decode(s, n, out, total) == -1);
    s[8 + hs] = 0x20;
    /* A code length list that does not fill the codes (c 3 bits long) */
    s[8 + hs + 5 + 4] ^= 0x01;
    CHECK(kraken_decode(s, n, out, total) == -1);
}

int main(void) {
    test_stored();
    test_lz();
    test_huffman();
    if (failures) {
        printf("kraken_decode_test: %d failures\n", failures);
        return 1;
    }
    printf("kraken_decode_test: ok\n");
    return 0;
}
