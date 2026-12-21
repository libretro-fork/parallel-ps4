/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The bitstream writer and the container DXIL shaders are handed to Direct3D 12 in: bit
 * patterns read back by a reader of the test's own, block lengths, a stream that does not fit,
 * the container's layout and its digest.
 *
 * With a file name as its argument it also writes a smallest module (the magic and an empty
 * module block with its version), for llvm-bcanalyzer to be run on by hand. */

#include <stdio.h>
#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_bitstream.h"
#include "shader_recompiler/backend/dxil/dxil_container.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("dxil_container_test: %s\n", what);
        failures++;
    }
}

/* The test's own reader, written apart from the writer */
typedef struct reader {
    const unsigned char* in;
    size_t bit;
} reader_t;

static unsigned long read_fixed(reader_t* r, unsigned width) {
    unsigned long value = 0;
    unsigned i;
    for (i = 0; i < width; i++) {
        if (r->in[r->bit >> 3] & (1u << (r->bit & 7))) {
            value |= 1ul << i;
        }
        r->bit++;
    }
    return value;
}

static unsigned long read_vbr(reader_t* r, unsigned width) {
    unsigned long value = 0;
    unsigned shift = 0;
    for (;;) {
        unsigned long chunk = read_fixed(r, width);
        value |= (chunk & ((1ul << (width - 1)) - 1)) << shift;
        if (!(chunk & (1ul << (width - 1)))) {
            return value;
        }
        shift += width - 1;
    }
}

static unsigned long word_at(const unsigned char* in, size_t at) {
    return (unsigned long)in[at] | (unsigned long)in[at + 1] << 8 |
           (unsigned long)in[at + 2] << 16 | (unsigned long)in[at + 3] << 24;
}

static void test_bits(void) {
    unsigned char out[64];
    dxil_bits_t bits;
    reader_t r;
    uint64_t operands[3];

    /* Values packed from the low bit up, across bytes */
    memset(out, 0xaa, sizeof(out));
    dxil_bits_init(&bits, out, sizeof(out));
    dxil_bits_fixed(&bits, 0x5, 3);
    dxil_bits_fixed(&bits, 0x1ff, 9);
    dxil_bits_fixed(&bits, 0xdeadbeefu, 32);
    dxil_bits_fixed(&bits, 0xffffffffu, 1); /* only the low bit is taken */
    check(dxil_bits_ok(&bits), "fixed: ok");
    check(dxil_bits_size(&bits) == 6, "fixed: 45 bits are 6 bytes");
    check(out[0] == 0xfd && out[1] == 0xff, "fixed: the first two bytes");
    r.in = out;
    r.bit = 0;
    check(read_fixed(&r, 3) == 0x5, "fixed: 3 bits read back");
    check(read_fixed(&r, 9) == 0x1ff, "fixed: 9 bits read back");
    check(read_fixed(&r, 32) == 0xdeadbeeful, "fixed: 32 bits read back");
    check(read_fixed(&r, 1) == 1, "fixed: 1 bit read back");
    check(out[6] == 0xaa, "fixed: nothing written past the last byte");

    /* VBR: a value that fits one chunk, one on the edge, one of 64 bits */
    dxil_bits_init(&bits, out, sizeof(out));
    dxil_bits_vbr(&bits, 31, 6);
    dxil_bits_vbr(&bits, 32, 6);
    dxil_bits_vbr(&bits, 0, 6);
    dxil_bits_vbr(&bits, 0x123456789ul, 6);
    check(dxil_bits_ok(&bits), "vbr: ok");
    r.in = out;
    r.bit = 0;
    check(read_fixed(&r, 6) == 31, "vbr: 31 is one chunk with no more bit");
    check(read_fixed(&r, 6) == 32 && read_fixed(&r, 6) == 1, "vbr: 32 is two chunks");
    check(read_vbr(&r, 6) == 0, "vbr: zero");
    check(read_vbr(&r, 6) == 0x123456789ul, "vbr: a wide value read back");

    /* Blocks: the header, the length in words, the widths going in and coming back */
    memset(out, 0, sizeof(out));
    dxil_bits_init(&bits, out, sizeof(out));
    dxil_bits_fixed(&bits, 0xdec04342ul, 32);
    dxil_bits_enter(&bits, 8, 3);
    operands[0] = 1;
    dxil_bits_record(&bits, 1, operands, 1);
    dxil_bits_enter(&bits, 17, 4);
    operands[0] = 7;
    operands[1] = 100;
    operands[2] = 0;
    dxil_bits_record(&bits, 21, operands, 3);
    dxil_bits_record_text(&bits, 19, "abc", 3);
    dxil_bits_exit(&bits);
    dxil_bits_exit(&bits);
    check(dxil_bits_ok(&bits), "blocks: ok");
    check((dxil_bits_size(&bits) & 3) == 0, "blocks: a whole number of words");
    r.in = out;
    r.bit = 32;
    check(read_fixed(&r, 2) == 1, "blocks: ENTER_SUBBLOCK at the top level's width");
    check(read_vbr(&r, 8) == 8, "blocks: the block's id");
    check(read_vbr(&r, 4) == 3, "blocks: the block's width");
    check(r.bit <= 64, "blocks: the header fits the word");
    check(word_at(out, 8) == (dxil_bits_size(&bits) - 12) / 4, "blocks: the outer length");
    r.bit = 96;
    check(read_fixed(&r, 3) == 3, "blocks: UNABBREV_RECORD at the block's width");
    check(read_vbr(&r, 6) == 1 && read_vbr(&r, 6) == 1 && read_vbr(&r, 6) == 1,
          "blocks: the record's code, count and operand");
    check(read_fixed(&r, 3) == 1 && read_vbr(&r, 8) == 17 && read_vbr(&r, 4) == 4,
          "blocks: the inner block's header");
    r.bit = (r.bit + 31) & ~(size_t)31;
    {
        const size_t inner_at = r.bit >> 3;
        const unsigned long inner_words = word_at(out, inner_at);
        r.bit += 32;
        check(read_fixed(&r, 4) == 3 && read_vbr(&r, 6) == 21 && read_vbr(&r, 6) == 3 &&
                  read_vbr(&r, 6) == 7 && read_vbr(&r, 6) == 100 && read_vbr(&r, 6) == 0,
              "blocks: the inner record");
        check(read_fixed(&r, 4) == 3 && read_vbr(&r, 6) == 19 && read_vbr(&r, 6) == 3 &&
                  read_vbr(&r, 6) == 'a' && read_vbr(&r, 6) == 'b' && read_vbr(&r, 6) == 'c',
              "blocks: the text record");
        check(read_fixed(&r, 4) == 0, "blocks: END_BLOCK at the inner width");
        r.bit = (r.bit + 31) & ~(size_t)31;
        check((r.bit >> 3) == inner_at + 4 + inner_words * 4, "blocks: the inner length");
        check(read_fixed(&r, 3) == 0, "blocks: END_BLOCK at the outer width again");
    }

    /* Too small a buffer: marked, nothing past its end, later calls do nothing */
    memset(out, 0x55, sizeof(out));
    dxil_bits_init(&bits, out, 5);
    dxil_bits_fixed(&bits, 0xffffffffu, 32);
    dxil_bits_fixed(&bits, 0xff, 8);
    check(dxil_bits_ok(&bits), "small: five bytes fit");
    dxil_bits_fixed(&bits, 1, 1);
    check(!dxil_bits_ok(&bits), "small: the 41st bit does not");
    dxil_bits_vbr(&bits, 1000, 6);
    dxil_bits_enter(&bits, 8, 3);
    dxil_bits_exit(&bits);
    check(out[5] == 0x55 && out[6] == 0x55, "small: nothing written past the end");
    check(dxil_bits_size(&bits) == 5, "small: the size stays");

    /* A block left that was not entered, and nesting too deep */
    dxil_bits_init(&bits, out, sizeof(out));
    dxil_bits_exit(&bits);
    check(!dxil_bits_ok(&bits), "exit without enter fails");
    {
        static unsigned char big[512];
        unsigned i;
        dxil_bits_init(&bits, big, sizeof(big));
        for (i = 0; i < DXIL_BITS_DEPTH; i++) {
            dxil_bits_enter(&bits, 8, 3);
        }
        check(dxil_bits_ok(&bits), "nesting to the limit");
        dxil_bits_enter(&bits, 8, 3);
        check(!dxil_bits_ok(&bits), "nesting past the limit fails");
    }
    /* Widths out of range */
    dxil_bits_init(&bits, out, sizeof(out));
    dxil_bits_fixed(&bits, 0, 33);
    check(!dxil_bits_ok(&bits), "33 bits fails");
    dxil_bits_init(&bits, out, sizeof(out));
    dxil_bits_vbr(&bits, 0, 1);
    check(!dxil_bits_ok(&bits), "a VBR of 1 bit fails");
}

/* What dxil_container_digest gave for bytes (i * 131 + 7) of these lengths when it was
 * written, at each side of where its padding changes shape (56 bytes into a block). Its
 * rounds were checked against MD5 itself then; whether Direct3D 12 takes the digest is not
 * something this machine can tell. */
static const struct {
    unsigned size;
    unsigned char digest[16];
} digests[] = {
    {0, {0x14, 0x0d, 0x60, 0xf6, 0xb7, 0x75, 0xe2, 0xba, 0x4e, 0x4a, 0xbe, 0xd4, 0x01, 0xb2, 0xe9, 0xa1}},
    {1, {0x2c, 0x0f, 0xaf, 0x2f, 0x1e, 0x27, 0x2c, 0x82, 0x85, 0xc0, 0xdd, 0x53, 0x7f, 0x95, 0x09, 0x7a}},
    {55, {0xbe, 0x19, 0xb0, 0x7f, 0x22, 0x66, 0x66, 0x75, 0xa0, 0x83, 0x0e, 0xcf, 0x5e, 0x9d, 0x79, 0x76}},
    {56, {0xa0, 0x24, 0x67, 0x8e, 0xfb, 0x02, 0x31, 0x83, 0x0e, 0x45, 0x75, 0x8f, 0x3a, 0xa2, 0x53, 0xf7}},
    {63, {0x68, 0xe0, 0x42, 0x8c, 0x56, 0xf5, 0xcc, 0x77, 0x20, 0xa3, 0xd6, 0xdf, 0xfc, 0x06, 0x90, 0x25}},
    {64, {0xe9, 0xd1, 0xa7, 0xae, 0xf4, 0x66, 0x76, 0x02, 0x7d, 0xa4, 0x45, 0x52, 0xc4, 0x24, 0x63, 0x3f}},
    {119, {0xf9, 0xb4, 0x37, 0x65, 0x91, 0xe1, 0x58, 0xe4, 0x0a, 0x8c, 0x14, 0xd3, 0x1e, 0x73, 0xda, 0x3c}},
    {120, {0x1a, 0x6d, 0x88, 0x99, 0x6e, 0x90, 0xd0, 0x67, 0x55, 0x87, 0x37, 0x65, 0x41, 0x5d, 0xa0, 0x98}},
    {1000, {0x1b, 0x86, 0x04, 0x42, 0xfd, 0x81, 0xc6, 0x0f, 0x77, 0x97, 0xc1, 0xf2, 0xb2, 0x78, 0x0d, 0xb4}},
    {4096, {0x16, 0xbc, 0xb8, 0x80, 0x02, 0x17, 0x9f, 0xd5, 0x08, 0x13, 0xb1, 0x81, 0x1e, 0x65, 0x47, 0xf7}}};

static void test_container(void) {
    static unsigned char data[4096];
    static unsigned char out[512];
    unsigned char digest[16];
    unsigned char program[DXIL_PROGRAM_HEADER_SIZE];
    dxil_part_t parts[DXIL_CONTAINER_PARTS_MAX + 1];
    size_t size;
    unsigned i;

    for (i = 0; i < sizeof(data); i++) {
        data[i] = (unsigned char)(i * 131 + 7);
    }
    for (i = 0; i < sizeof(digests) / sizeof(digests[0]); i++) {
        memset(digest, 0, sizeof(digest));
        dxil_container_digest(data, digests[i].size, digest);
        if (memcmp(digest, digests[i].digest, sizeof(digest)) != 0) {
            printf("dxil_container_test: digest of %u bytes differs\n", digests[i].size);
            failures++;
        }
    }

    /* Two parts, the second one's size not a multiple of 4 */
    parts[0].fourcc = DXIL_PART_FEATURES;
    parts[0].data = data;
    parts[0].size = 8;
    parts[1].fourcc = DXIL_PART_DXIL;
    parts[1].data = data + 8;
    parts[1].size = 13;
    size = dxil_container_size(parts, 2);
    check(size == 32 + 8 + (8 + 8) + (8 + 16), "container: the size");
    memset(out, 0xee, sizeof(out));
    check(dxil_container_write(out, size - 1, parts, 2) == 0, "container: too small is refused");
    check(out[0] == 0xee, "container: and nothing is written");
    check(dxil_container_write(out, sizeof(out), parts, 2) == size, "container: written");
    check(memcmp(out, "DXBC", 4) == 0, "container: the magic");
    check(word_at(out, 20) == 1, "container: version 1.0");
    check(word_at(out, 24) == size && word_at(out, 28) == 2, "container: size and count");
    check(word_at(out, 32) == 40 && word_at(out, 36) == 56, "container: the offsets");
    check(word_at(out, 40) == DXIL_PART_FEATURES && word_at(out, 44) == 8 &&
              memcmp(out + 48, data, 8) == 0,
          "container: the first part");
    check(word_at(out, 56) == DXIL_PART_DXIL && word_at(out, 60) == 16 &&
              memcmp(out + 64, data + 8, 13) == 0,
          "container: the second part, its size padded");
    check(out[77] == 0 && out[78] == 0 && out[79] == 0, "container: the padding is zero");
    check(out[size] == 0xee, "container: nothing written past it");
    dxil_container_digest(out + 20, (uint32_t)size - 20, digest);
    check(memcmp(out + 4, digest, 16) == 0, "container: the digest covers what follows it");
    check(dxil_container_valid(out, size), "container: valid");
    out[70] ^= 1;
    check(!dxil_container_valid(out, size), "container: a changed byte is caught");
    out[70] ^= 1;
    check(!dxil_container_valid(out, size - 4), "container: a wrong size is caught");
    out[36] = 200; /* an offset past the end, the digest made to match */
    dxil_container_digest(out + 20, (uint32_t)size - 20, out + 4);
    check(!dxil_container_valid(out, size), "container: an offset past the end is caught");
    check(!dxil_container_valid(out, 0) && !dxil_container_valid(NULL, 64),
          "container: nothing is not one");

    /* Parts that cannot make a container */
    check(dxil_container_size(parts, 0) == 0, "container: no parts");
    for (i = 0; i <= DXIL_CONTAINER_PARTS_MAX; i++) {
        parts[i].fourcc = DXIL_PART_HASH;
        parts[i].data = data;
        parts[i].size = 4;
    }
    check(dxil_container_size(parts, DXIL_CONTAINER_PARTS_MAX) != 0, "container: the most parts");
    check(dxil_container_size(parts, DXIL_CONTAINER_PARTS_MAX + 1) == 0,
          "container: one part too many");
    parts[0].data = NULL;
    check(dxil_container_size(parts, 1) == 0, "container: a part with a size and no bytes");
    parts[0].size = 0;
    check(dxil_container_size(parts, 1) == 32 + 4 + 8, "container: an empty part");
    parts[0].data = data;
    parts[0].size = 0xfffffffdu;
    check(dxil_container_size(parts, 1) == 0, "container: a size that would wrap");

    /* The DXIL part's header: a vertex shader, model 6.2, 64 bytes of bitcode */
    memset(program, 0xee, sizeof(program));
    check(dxil_program_header_write(program, DXIL_SHADER_VERTEX, 6, 2, 2, 64),
          "program header: written");
    check(word_at(program, 0) == 0x00010062ul, "program header: kind and model");
    check(word_at(program, 4) == (24 + 64) / 4, "program header: size in words");
    check(memcmp(program + 8, "DXIL", 4) == 0 && word_at(program, 12) == 0x102,
          "program header: the bitcode's magic and version");
    check(word_at(program, 16) == 16 && word_at(program, 20) == 64,
          "program header: the bitcode's offset and size");
    check(!dxil_program_header_write(program, DXIL_SHADER_VERTEX, 6, 2, 2, 63),
          "program header: bitcode not in words is refused");
    check(!dxil_program_header_write(program, DXIL_SHADER_VERTEX, 16, 0, 0, 64),
          "program header: a model that does not fit is refused");
}

int main(int argc, char** argv) {
    test_bits();
    test_container();
    if (argc > 1) {
        static unsigned char module[64];
        dxil_bits_t bits;
        uint64_t version = 1;
        FILE* file;
        dxil_bits_init(&bits, module, sizeof(module));
        dxil_bits_fixed(&bits, 0xdec04342ul, 32);
        dxil_bits_enter(&bits, 8, 3);
        dxil_bits_record(&bits, 1, &version, 1);
        dxil_bits_exit(&bits);
        file = fopen(argv[1], "wb");
        if (!file || !dxil_bits_ok(&bits) ||
            fwrite(module, 1, dxil_bits_size(&bits), file) != dxil_bits_size(&bits)) {
            printf("dxil_container_test: could not write %s\n", argv[1]);
            failures++;
        }
        if (file) {
            fclose(file);
        }
    }
    if (failures) {
        return 1;
    }
    printf("dxil_container_test: ok\n");
    return 0;
}
