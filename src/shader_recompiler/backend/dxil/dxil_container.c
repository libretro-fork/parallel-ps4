/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_container.h"

static void put32(uint8_t* out, uint32_t value) {
    out[0] = (uint8_t)value;
    out[1] = (uint8_t)(value >> 8);
    out[2] = (uint8_t)(value >> 16);
    out[3] = (uint8_t)(value >> 24);
}

static uint32_t get32(const uint8_t* in) {
    return (uint32_t)in[0] | (uint32_t)in[1] << 8 | (uint32_t)in[2] << 16 | (uint32_t)in[3] << 24;
}

/* MD5's four rounds over one 64-byte block (RFC 1321): the digest differs from MD5 in the
 * padding only */
#define ROL(x, s) (((x) << (s)) | ((x) >> (32 - (s))))
#define F1(b, c, d) (((b) & (c)) | (~(b) & (d)))
#define F2(b, c, d) (((b) & (d)) | ((c) & ~(d)))
#define F3(b, c, d) ((b) ^ (c) ^ (d))
#define F4(b, c, d) ((c) ^ ((b) | ~(d)))

static const uint32_t md5_k[64] = {
    0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu, 0xf57c0fafu, 0x4787c62au, 0xa8304613u,
    0xfd469501u, 0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu, 0x6b901122u, 0xfd987193u,
    0xa679438eu, 0x49b40821u, 0xf61e2562u, 0xc040b340u, 0x265e5a51u, 0xe9b6c7aau, 0xd62f105du,
    0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u, 0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu,
    0xa9e3e905u, 0xfcefa3f8u, 0x676f02d9u, 0x8d2a4c8au, 0xfffa3942u, 0x8771f681u, 0x6d9d6122u,
    0xfde5380cu, 0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u, 0x289b7ec6u, 0xeaa127fau,
    0xd4ef3085u, 0x04881d05u, 0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u, 0xf4292244u,
    0x432aff97u, 0xab9423a7u, 0xfc93a039u, 0x655b59c3u, 0x8f0ccc92u, 0xffeff47du, 0x85845dd1u,
    0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u, 0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu,
    0xeb86d391u};
static const uint8_t md5_s[16] = {7, 12, 17, 22, 5, 9, 14, 20, 4, 11, 16, 23, 6, 10, 15, 21};

static void md5_block(uint32_t* state, const uint8_t* block) {
    uint32_t x[16];
    uint32_t a = state[0];
    uint32_t b = state[1];
    uint32_t c = state[2];
    uint32_t d = state[3];
    uint32_t f;
    uint32_t t;
    unsigned i;
    unsigned index;
    for (i = 0; i < 16; i++) {
        x[i] = get32(block + i * 4);
    }
    for (i = 0; i < 64; i++) {
        switch (i >> 4) {
        case 0:
            f = F1(b, c, d);
            index = i;
            break;
        case 1:
            f = F2(b, c, d);
            index = (5 * i + 1) & 15;
            break;
        case 2:
            f = F3(b, c, d);
            index = (3 * i + 5) & 15;
            break;
        default:
            f = F4(b, c, d);
            index = (7 * i) & 15;
            break;
        }
        f += a + x[index] + md5_k[i];
        /* The four take turns being the one changed */
        t = d;
        d = c;
        c = b;
        b += ROL(f, md5_s[(i >> 4) * 4 + (i & 3)]);
        a = t;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
}

void dxil_container_digest(const uint8_t* data, uint32_t size, uint8_t* digest) {
    uint32_t state[4];
    uint8_t block[64];
    const uint32_t whole = size & ~(uint32_t)63;
    const uint32_t left = size & 63;
    uint32_t at;
    unsigned i;
    state[0] = 0x67452301u;
    state[1] = 0xefcdab89u;
    state[2] = 0x98badcfeu;
    state[3] = 0x10325476u;
    for (at = 0; at < whole; at += 64) {
        md5_block(state, data + at);
    }
    /* MD5 ends on the length in bits, as 64 bits. This has the length in bits as the last
     * block's first word and (length * 2) | 1 as its last, with the data's tail and the 0x80
     * padding between them. A tail of 56 bytes or more does not fit beside those two words:
     * it gets a block to itself with the padding begun, and the last block holds the two
     * words and zeroes. */
    memset(block, 0, sizeof(block));
    if (left >= 56) {
        memcpy(block, data + whole, left);
        block[left] = 0x80;
        md5_block(state, block);
        memset(block, 0, sizeof(block));
    } else {
        if (left != 0) {
            memcpy(block + 4, data + whole, left);
        }
        block[4 + left] = 0x80;
    }
    put32(block, size << 3);
    put32(block + 60, (size << 1) | 1);
    md5_block(state, block);
    for (i = 0; i < 4; i++) {
        put32(digest + i * 4, state[i]);
    }
}

static uint32_t padded(uint32_t size) {
    return (size + 3u) & ~3u;
}

size_t dxil_container_size(const dxil_part_t* parts, unsigned count) {
    uint64_t size = DXIL_CONTAINER_HEADER_SIZE + (uint64_t)count * 4;
    unsigned i;
    if (count == 0 || count > DXIL_CONTAINER_PARTS_MAX) {
        return 0;
    }
    for (i = 0; i < count; i++) {
        if (parts[i].size > 0xfffffffcu || (parts[i].size != 0 && !parts[i].data)) {
            return 0;
        }
        size += 8 + (uint64_t)padded(parts[i].size);
    }
    /* The digest takes the length times eight in 32 bits */
    if (size > 0x1fffffffu) {
        return 0;
    }
    return (size_t)size;
}

size_t dxil_container_write(void* out, size_t capacity, const dxil_part_t* parts,
                            unsigned count) {
    uint8_t* const base = (uint8_t*)out;
    const size_t size = dxil_container_size(parts, count);
    uint32_t at;
    unsigned i;
    if (size == 0 || size > capacity) {
        return 0;
    }
    put32(base, DXIL_FOURCC('D', 'X', 'B', 'C'));
    /* The digest at 4..20 is written last */
    put32(base + 20, 1); /* version 1.0 */
    put32(base + 24, (uint32_t)size);
    put32(base + 28, count);
    at = DXIL_CONTAINER_HEADER_SIZE + count * 4;
    for (i = 0; i < count; i++) {
        const uint32_t part = padded(parts[i].size);
        put32(base + DXIL_CONTAINER_HEADER_SIZE + i * 4, at);
        put32(base + at, parts[i].fourcc);
        put32(base + at + 4, part);
        /* A part written where it goes already is left as it is */
        if (parts[i].size != 0 && (const uint8_t*)parts[i].data != base + at + 8) {
            memcpy(base + at + 8, parts[i].data, parts[i].size);
        }
        if (part != parts[i].size) {
            memset(base + at + 8 + parts[i].size, 0, part - parts[i].size);
        }
        at += 8 + part;
    }
    dxil_container_digest(base + 20, (uint32_t)size - 20, base + DXIL_CONTAINER_DIGEST_AT);
    return size;
}

int dxil_container_valid(const void* data, size_t size) {
    const uint8_t* const base = (const uint8_t*)data;
    uint8_t digest[DXIL_CONTAINER_DIGEST_SIZE];
    uint32_t count;
    uint32_t first;
    uint32_t i;
    if (!base || size < DXIL_CONTAINER_HEADER_SIZE + 4 + 8 || size > 0x1fffffffu ||
        get32(base) != DXIL_FOURCC('D', 'X', 'B', 'C') || get32(base + 24) != size) {
        return 0;
    }
    count = get32(base + 28);
    if (count == 0 || count > DXIL_CONTAINER_PARTS_MAX) {
        return 0;
    }
    first = DXIL_CONTAINER_HEADER_SIZE + count * 4;
    if (size < (size_t)first + 8) {
        return 0;
    }
    for (i = 0; i < count; i++) {
        const uint32_t at = get32(base + DXIL_CONTAINER_HEADER_SIZE + i * 4);
        if (at < first || at > size - 8 || get32(base + at + 4) > size - 8 - at) {
            return 0;
        }
    }
    dxil_container_digest(base + 20, (uint32_t)size - 20, digest);
    return memcmp(digest, base + DXIL_CONTAINER_DIGEST_AT, sizeof(digest)) == 0;
}

int dxil_program_header_write(void* out, enum dxil_shader_kind kind, unsigned model_major,
                              unsigned model_minor, unsigned dxil_minor, uint32_t bitcode_size) {
    uint8_t* const base = (uint8_t*)out;
    if ((unsigned)kind > 0xffffu || model_major > 15 || model_minor > 15 || dxil_minor > 0xff ||
        (bitcode_size & 3) != 0 || bitcode_size > 0x1ffffff0u) {
        return 0;
    }
    /* The program: kind, model, and its size in 32-bit words, this header counted */
    put32(base, (uint32_t)kind << 16 | model_major << 4 | model_minor);
    put32(base + 4, (DXIL_PROGRAM_HEADER_SIZE + bitcode_size) / 4);
    /* The bitcode: "DXIL", the DXIL version, its offset from this second header, its size */
    put32(base + 8, DXIL_FOURCC('D', 'X', 'I', 'L'));
    put32(base + 12, 1u << 8 | dxil_minor);
    put32(base + 16, 16);
    put32(base + 20, bitcode_size);
    return 1;
}
