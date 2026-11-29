/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "common/kraken_decode.h"

/* A block is up to 256 KB of output, a chunk of a block up to 128 KB */
#define KR_BLOCK 0x40000u
#define KR_CHUNK 0x20000u
/* Long lengths a chunk can have: one per 256 bytes of it */
#define KR_LONG_MAX 512u

/* Huffman codes are up to 11 bits: a table of every 11-bit pattern, by the
 * bits as they come (the first in the lowest place) */
typedef struct kr_huff {
    unsigned char len[2048];
    unsigned char sym[2048];
} kr_huff_t;

/* The memory a call works in: a chunk's streams once decoded, its distances
 * and lengths, a Huffman table */
typedef struct kr_work {
    unsigned char lit[KR_CHUNK];
    unsigned char cmd[KR_CHUNK];
    unsigned char offs[KR_CHUNK];
    unsigned char lens[KR_CHUNK / 4];
    int32_t dist[KR_CHUNK];
    uint32_t len_value[KR_CHUNK / 4];
    uint32_t long_len[KR_LONG_MAX];
    unsigned char syms[1280];
    kr_huff_t huff;
} kr_work_t;

/* Bits of a byte range, read from its first byte on or (back) from its last
 * byte down; past its end, zeros (a read past it is found by the caller
 * checking how much was used) */
typedef struct kr_bits {
    const unsigned char* d;
    size_t n;
    size_t pos;
    int back;
} kr_bits_t;

static void kr_bits_init(kr_bits_t* b, const unsigned char* d, size_t n, int back) {
    b->d = d;
    b->n = n;
    b->pos = 0;
    b->back = back;
}

static unsigned kr_byte(const kr_bits_t* b, size_t i) {
    if (i >= b->n)
        return 0;
    return b->back ? b->d[b->n - 1 - i] : b->d[i];
}

/* The bit at @q, the highest of each byte first */
static unsigned kr_bit(const kr_bits_t* b, size_t q) {
    return (kr_byte(b, q >> 3) >> (7 - (unsigned)(q & 7))) & 1u;
}

static uint32_t kr_read(kr_bits_t* b, unsigned n) {
    uint32_t v = 0;
    unsigned k;
    for (k = 0; k < n; k++)
        v = (v << 1) | kr_bit(b, b->pos + k);
    b->pos += n;
    return v;
}

/* The zero bits before the next one bit, counted up to @lim + 1 */
static unsigned kr_zeros(const kr_bits_t* b, unsigned lim) {
    unsigned n = 0;
    while (n <= lim && !kr_bit(b, b->pos + n))
        n++;
    return n;
}

static size_t kr_used(const kr_bits_t* b) {
    return (b->pos + 7) >> 3;
}

/* The next 11 bits, the lowest of each byte first, the first in the lowest place */
static unsigned kr_peek11_low(const kr_bits_t* b) {
    unsigned v = 0, k;
    for (k = 0; k < 11; k++) {
        const size_t q = b->pos + k;
        v |= ((kr_byte(b, q >> 3) >> (unsigned)(q & 7)) & 1u) << k;
    }
    return v;
}

static int kr_zigzag(uint32_t v) {
    return (v & 1u) ? -(int)(v >> 1) - 1 : (int)(v >> 1);
}

/* Where each code length's symbols start in syms */
static const unsigned kr_prefix[12] = {0,     0,     2,     6,     0xE,   0x1E,
                                       0x3E,  0x7E,  0xFE,  0x1FE, 0x2FE, 0x3FE};

/* The code lengths in their older form: a list of the symbols used and their
 * lengths, or runs of unused and used symbols with each length coded against
 * a running average. The symbols put in syms by length (cp: where each
 * length's next goes); the number of symbols, -1 when malformed. */
static int kr_lengths(kr_bits_t* b, unsigned char* syms, unsigned* cp) {
    if (kr_read(b, 1)) {
        const unsigned forced = kr_read(b, 2);
        const unsigned gamma_max = 20u >> forced;
        int sym = 0, num = 0, avg = 32, first = 1;
        const int skip = (int)kr_read(b, 1);
        for (;;) {
            unsigned lz;
            int n;
            if (!(skip && first)) {
                lz = kr_zeros(b, 7);
                if (lz > 7)
                    return -1;
                sym += (int)kr_read(b, 2 * (lz + 1)) - 1;
                if (sym >= 256)
                    break;
            }
            first = 0;
            lz = kr_zeros(b, 7);
            if (lz > 7)
                return -1;
            n = (int)kr_read(b, 2 * (lz + 1)) - 1;
            if (n < 1 || sym + n > 256)
                return -1;
            num += n;
            while (n-- > 0) {
                uint32_t v;
                int cl;
                lz = kr_zeros(b, gamma_max);
                if (lz > gamma_max)
                    return -1;
                v = kr_read(b, lz + forced + 1) + lz * (1u << forced) - (1u << forced);
                cl = kr_zigzag(v) + ((avg + 2) >> 2);
                if (cl < 1 || cl > 11)
                    return -1;
                avg = cl + ((3 * avg + 2) >> 2);
                syms[cp[cl]++] = (unsigned char)sym++;
            }
            if (sym == 256)
                break;
        }
        return (sym == 256 && num >= 2) ? num : -1;
    } else {
        const int num = (int)kr_read(b, 8);
        unsigned bits;
        int i;
        if (num == 0)
            return -1;
        if (num == 1) {
            syms[0] = (unsigned char)kr_read(b, 8);
            return 1;
        }
        bits = kr_read(b, 3);
        if (bits > 4)
            return -1;
        for (i = 0; i < num; i++) {
            const unsigned s = kr_read(b, 8);
            const unsigned cl = kr_read(b, bits) + 1;
            if (cl > 11)
                return -1;
            syms[cp[cl]++] = (unsigned char)s;
        }
        return num;
    }
}

static unsigned kr_reverse11(unsigned x) {
    unsigned r = 0, i;
    for (i = 0; i < 11; i++)
        r = (r << 1) | ((x >> i) & 1u);
    return r;
}

/* The table of the canonical codes the lengths give; -1 when they do not
 * fill the 11-bit space exactly */
static int kr_make_table(const unsigned* cp, const unsigned char* syms, kr_huff_t* h) {
    unsigned slot = 0, l;
    for (l = 1; l <= 11; l++) {
        const unsigned count = cp[l] - kr_prefix[l];
        const unsigned step = 1u << (11 - l);
        unsigned j, k;
        if (count > 2048 || slot + count * step > 2048)
            return -1;
        for (j = 0; j < count; j++) {
            for (k = 0; k < step; k++, slot++) {
                const unsigned at = kr_reverse11(slot);
                h->len[at] = (unsigned char)l;
                h->sym[at] = syms[kr_prefix[l] + j];
            }
        }
    }
    return slot == 2048 ? 0 : -1;
}

/* @n symbols from three bit streams taken in turn: from [@a, @mid) onwards,
 * from @e down, from @mid onwards (those two meeting) */
static int kr_huff3(const unsigned char* d, size_t a, size_t mid, size_t e, unsigned char* out,
                    size_t n, const kr_huff_t* h) {
    kr_bits_t s[3];
    size_t i;
    if (a > mid || mid > e)
        return -1;
    kr_bits_init(&s[0], d + a, mid - a, 0);
    kr_bits_init(&s[1], d + mid, e - mid, 1);
    kr_bits_init(&s[2], d + mid, e - mid, 0);
    for (i = 0; i < n; i++) {
        kr_bits_t* const r = &s[i % 3];
        const unsigned k = kr_peek11_low(r);
        out[i] = h->sym[k];
        r->pos += h->len[k];
    }
    if (kr_used(&s[0]) != mid - a || kr_used(&s[1]) + kr_used(&s[2]) != e - mid)
        return -1;
    return 0;
}

static unsigned kr_le16(const unsigned char* p) {
    return (unsigned)p[0] | ((unsigned)p[1] << 8);
}

/* A Huffman-coded stream of @len bytes at @p into @n bytes of @out: in one part
 * of three streams, or (@halves) two of them, each half the output */
static int kr_huff_stream(const unsigned char* p, size_t len, unsigned char* out, size_t n,
                          int halves, kr_work_t* w) {
    kr_bits_t b;
    unsigned cp[12];
    size_t q;
    int num;
    memcpy(cp, kr_prefix, sizeof(cp));
    kr_bits_init(&b, p, len, 0);
    /* The newer form of the code lengths: not done */
    if (kr_read(&b, 1))
        return -1;
    num = kr_lengths(&b, w->syms, cp);
    if (num < 1)
        return -1;
    q = kr_used(&b);
    if (q > len)
        return -1;
    if (num == 1) {
        if (q != len)
            return -1;
        memset(out, w->syms[0], n);
        return 0;
    }
    if (kr_make_table(cp, w->syms, &w->huff))
        return -1;
    if (!halves) {
        size_t split;
        if (len - q < 2)
            return -1;
        split = kr_le16(p + q);
        q += 2;
        if (split > len - q)
            return -1;
        return kr_huff3(p, q, q + split, len, out, n, &w->huff);
    } else {
        const size_t half = (n + 1) >> 1;
        size_t mid, left, right;
        if (len - q < 6)
            return -1;
        mid = (size_t)p[q] | ((size_t)p[q + 1] << 8) | ((size_t)p[q + 2] << 16);
        q += 3;
        if (mid > len - q)
            return -1;
        mid += q;
        left = kr_le16(p + q);
        q += 2;
        if (mid < q || mid - q < left || len - mid < 2)
            return -1;
        right = kr_le16(p + mid);
        if (right > len - mid - 2)
            return -1;
        if (kr_huff3(p, q, q + left, mid, out, half, &w->huff))
            return -1;
        return kr_huff3(p, mid + 2, mid + 2 + right, len, out + half, n - half, &w->huff);
    }
}

/* One of a chunk's streams, at @p (@avail bytes left), into @out (room for
 * @cap): its size in *@out_len, the bytes it took in *@used */
static int kr_stream(const unsigned char* p, size_t avail, unsigned char* out, size_t cap,
                     size_t* out_len, size_t* used, kr_work_t* w) {
    unsigned type;
    size_t packed, size, head;
    if (avail < 1)
        return -1;
    type = (p[0] >> 4) & 7u;
    if (type == 0) {
        if (p[0] >= 0x80) {
            if (avail < 2)
                return -1;
            packed = (((size_t)p[0] << 8) | p[1]) & 0xfff;
            head = 2;
        } else {
            if (avail < 3)
                return -1;
            packed = ((size_t)p[0] << 16) | ((size_t)p[1] << 8) | p[2];
            if (packed & ~(size_t)0x3ffff)
                return -1;
            head = 3;
        }
        if (packed > avail - head || packed > cap)
            return -1;
        memcpy(out, p + head, packed);
        *out_len = packed;
        *used = head + packed;
        return 0;
    }
    if (p[0] >= 0x80) {
        uint32_t bits;
        if (avail < 3)
            return -1;
        bits = ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
        packed = bits & 0x3ff;
        size = packed + ((bits >> 10) & 0x3ff) + 1;
        head = 3;
    } else {
        uint32_t bits;
        if (avail < 5)
            return -1;
        bits = ((uint32_t)p[1] << 24) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 8) | p[4];
        packed = bits & 0x3ffff;
        size = (((bits >> 18) | ((uint32_t)p[0] << 14)) & 0x3ffff) + 1;
        head = 5;
    }
    if (packed > avail - head || size > cap)
        return -1;
    /* Huffman, in one part or in halves; tANS, RLE and nested streams: not done */
    if (type != 2 && type != 4)
        return -1;
    if (kr_huff_stream(p + head, packed, out, size, type == 4, w))
        return -1;
    *out_len = size;
    *used = head + packed;
    return 0;
}

/* @n literals at @pos of @dst: added to the bytes @last before them (@delta) or as they are */
static int kr_literals(unsigned char* dst, size_t base, size_t pos, const unsigned char* lit,
                       size_t n, int32_t last, int delta) {
    size_t j;
    if (!delta) {
        memcpy(dst + pos, lit, n);
        return 0;
    }
    if (n != 0 && (size_t)(-(int64_t)last) > pos - base)
        return -1;
    for (j = 0; j < n; j++)
        dst[pos + j] = (unsigned char)(lit[j] + dst[pos + j + last]);
    return 0;
}

/* An LZ chunk of @len bytes at @p: @count bytes of output at @off of @dst, whose
 * block (the furthest back a match goes) starts at @base */
static int kr_lz_chunk(const unsigned char* p, size_t len, unsigned char* dst, size_t base,
                       size_t off, size_t count, unsigned mode, kr_work_t* w) {
    size_t at = 0, pos = off, lit_n, cmd_n, offs_n, lens_n, used, i, li = 0, oi = 0, lni = 0;
    const size_t end = off + count;
    uint32_t long_n, k;
    int32_t recent[7], last = -8;
    kr_bits_t fa, fb;
    unsigned lz;
    if (off == base) {
        /* A block's first 8 bytes are as they are */
        if (len < 8 || count < 8)
            return -1;
        memcpy(dst + off, p, 8);
        at = 8;
        pos += 8;
    }
    /* The excess bytes flag, the scaled distances: not done */
    if (at >= len || (p[at] & 0x80))
        return -1;
    if (kr_stream(p + at, len - at, w->lit, count, &lit_n, &used, w))
        return -1;
    at += used;
    if (kr_stream(p + at, len - at, w->cmd, count, &cmd_n, &used, w))
        return -1;
    at += used;
    if (at >= len || (p[at] & 0x80))
        return -1;
    if (kr_stream(p + at, len - at, w->offs, cmd_n, &offs_n, &used, w))
        return -1;
    at += used;
    if (kr_stream(p + at, len - at, w->lens, count >> 2, &lens_n, &used, w))
        return -1;
    at += used;
    /* The distances' and the long lengths' bits, from the start onwards and from the end down */
    kr_bits_init(&fa, p + at, len - at, 0);
    kr_bits_init(&fb, p + at, len - at, 1);
    lz = kr_zeros(&fb, 18);
    if (lz > 18)
        return -1;
    fb.pos += lz;
    long_n = kr_read(&fb, lz + 1) - 1;
    if (long_n > KR_LONG_MAX)
        return -1;
    for (i = 0; i < offs_n; i++) {
        kr_bits_t* const r = (i & 1) ? &fb : &fa;
        const unsigned v = w->offs[i];
        unsigned n;
        uint32_t x;
        /* Far distances (8 MB and more): not done */
        if (v >= 0xf0)
            return -1;
        n = (v >> 4) + 4;
        x = kr_read(r, n);
        w->dist[i] = -(int32_t)(((((uint32_t)1 << n) | x) << 4) + (v & 0xf) - 248);
    }
    for (k = 0; k < long_n; k++) {
        kr_bits_t* const r = (k & 1) ? &fb : &fa;
        lz = kr_zeros(r, 12);
        if (lz > 12)
            return -1;
        r->pos += lz;
        w->long_len[k] = kr_read(r, lz + 7) - 64;
    }
    if (kr_used(&fa) + kr_used(&fb) != len - at)
        return -1;
    for (i = 0, k = 0; i < lens_n; i++) {
        uint32_t v = w->lens[i];
        if (v == 255) {
            if (k >= long_n)
                return -1;
            v = w->long_len[k++] + 255;
        }
        w->len_value[i] = v + 3;
    }
    if (k != long_n)
        return -1;
    for (i = 0; i < 7; i++)
        recent[i] = -8;
    for (i = 0; i < cmd_n; i++) {
        const unsigned f = w->cmd[i];
        const unsigned which = f >> 6;
        size_t litlen = f & 3, ml = (f >> 2) & 15, j;
        int32_t o;
        if (litlen == 3) {
            if (lni >= lens_n)
                return -1;
            litlen = w->len_value[lni++];
        }
        if (litlen > lit_n - li || litlen > end - pos)
            return -1;
        if (kr_literals(dst, base, pos, w->lit + li, litlen, last, mode == 0))
            return -1;
        pos += litlen;
        li += litlen;
        if (which == 3) {
            if (oi >= offs_n)
                return -1;
            recent[6] = w->dist[oi++];
        }
        o = recent[which + 3];
        recent[which + 3] = recent[which + 2];
        recent[which + 2] = recent[which + 1];
        recent[which + 1] = recent[which];
        recent[3] = o;
        last = o;
        if (ml != 15) {
            ml += 2;
        } else {
            if (lni >= lens_n)
                return -1;
            ml = 14 + w->len_value[lni++];
        }
        if (o >= 0 || (size_t)(-(int64_t)o) > pos - base || ml > end - pos)
            return -1;
        for (j = 0; j < ml; j++)
            dst[pos + j] = dst[pos + j + o];
        pos += ml;
    }
    if (oi != offs_n || lni != lens_n || end - pos != lit_n - li)
        return -1;
    return kr_literals(dst, base, pos, w->lit + li, end - pos, last, mode == 0);
}

int kraken_decode(const unsigned char* src, size_t src_len, unsigned char* dst, size_t dst_len) {
    kr_work_t* w;
    size_t p = 0, off = 0, base = 0;
    int result = -1;
    if (!src || !dst || dst_len == 0)
        return -1;
    w = (kr_work_t*)malloc(sizeof(*w));
    if (!w)
        return -1;
    while (off < dst_len) {
        const size_t left = dst_len - off < KR_BLOCK ? dst_len - off : KR_BLOCK;
        unsigned b0, b1;
        size_t packed, block_end;
        uint32_t v;
        if (src_len - p < 2)
            goto done;
        b0 = src[p];
        b1 = src[p + 1];
        p += 2;
        /* Kraken (decoder 6), no checksums */
        if ((b0 & 0xf) != 0xc || ((b0 >> 4) & 3) != 0 || b1 != 6)
            goto done;
        if (b0 & 0x80)
            base = off;
        if (b0 & 0x40) {
            /* A stored block */
            if (src_len - p < left)
                goto done;
            memcpy(dst + off, src + p, left);
            p += left;
            off += left;
            continue;
        }
        if (src_len - p < 3)
            goto done;
        v = ((uint32_t)src[p] << 16) | ((uint32_t)src[p + 1] << 8) | src[p + 2];
        p += 3;
        /* A block of one byte repeated, or copied from before: not done */
        if ((v & 0x3ffff) == 0x3ffff)
            goto done;
        packed = (size_t)(v & 0x3ffff) + 1;
        if (packed > src_len - p || packed > left)
            goto done;
        block_end = p + packed;
        if (packed == left) {
            memcpy(dst + off, src + p, left);
        } else {
            size_t c = p, o = off, rem = left;
            while (rem > 0) {
                const size_t count = rem < KR_CHUNK ? rem : KR_CHUNK;
                size_t used;
                unsigned mode;
                uint32_t h;
                if (block_end - c < 3)
                    goto done;
                h = ((uint32_t)src[c] << 16) | ((uint32_t)src[c + 1] << 8) | src[c + 2];
                c += 3;
                /* A chunk of literals only: not done */
                if (!(h & 0x800000))
                    goto done;
                used = h & 0x7ffff;
                mode = (h >> 19) & 0xf;
                if (used > block_end - c)
                    goto done;
                if (used < count) {
                    if (mode > 1 || kr_lz_chunk(src + c, used, dst, base, o, count, mode, w))
                        goto done;
                } else if (used == count && mode == 0) {
                    memcpy(dst + o, src + c, count);
                } else {
                    goto done;
                }
                c += used;
                o += count;
                rem -= count;
            }
            if (c != block_end)
                goto done;
        }
        p = block_end;
        off += left;
    }
    if (p == src_len)
        result = 0;
done:
    free(w);
    return result;
}
