/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What reading a frame's PM4 packets costs the GPU thread, on this machine: the part of
 * AmdGpu::Liverpool::ProcessGraphics (src/video_core/amdgpu/liverpool.cpp) that is the parse,
 * not the draws it hands on. For docs/gnm_hle.md: would carrying a draw's intent past the
 * packets save anything worth having.
 *
 * The loop below does per packet what ProcessGraphics does before the rasterizer is called:
 * the pending-command check (ProcessCommands: one relaxed atomic load when there are none),
 * the header's type and opcode, the register writes into a register file of Regs::NumRegs
 * words (with the colour and depth target NOP hint checks of SET_CONTEXT_REG and the compute
 * range check of SET_SH_REG), a draw's fields, and the step to the next packet with its bounds
 * check. A draw calls a function that does nothing (through a pointer, so it is a real call):
 * the rasterizer's work (pipeline, bindings, Vulkan) is not the parse and is not counted.
 *
 * The streams are made of the packets the core's own writers make (gnmdriver.c:
 * sceGnmSetVsShader, sceGnmSetPsShader, sceGnmDrawIndex), the user data the game writes with
 * SET_SH_REG, and render target setups as the game writes them. No game's frame is read: the
 * core keeps none, so the numbers are per packet, per draw of each shape and per megabyte,
 * and a frame's cost is its own size times them. Also timed: copying the same words, as the
 * Copy GPU Buffers option does for each submission (cmd_copy_ring.c).
 *
 * A measuring tool, no part of the core. Each figure is the fastest of 15 rounds. It stops
 * with 1 if the parse did not step over exactly the packets written (the suite runs it).
 *
 *   L=libretro/libretro-common
 *   cc -O2 -I$L/include tools/pm4_parse_bench.c $L/features/features_cpu.c -o pm4_parse_bench
 *   ./pm4_parse_bench [draws per stream, default 20000]
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <features/features_cpu.h>
#include <retro_atomic.h>

#define ROUNDS 15

/* The register file (src/video_core/amdgpu/registers.h) */
#define NUM_REGS 0xD000u
#define UCONFIG_OFS 0xC000u
#define CONTEXT_OFS 0xA000u
#define CONFIG_OFS 0x2000u
#define SH_OFS 0x2C00u
/* Liverpool::ContextRegs */
#define DB_Z_INFO 0xA010u
#define CB_COLOR0_BASE 0xA318u
#define CB_COLOR1_BASE 0xA327u
#define CB_COLOR7_BASE (CB_COLOR0_BASE + 7u * (CB_COLOR1_BASE - CB_COLOR0_BASE))
#define CB_COLOR0_CMASK 0xA31Fu
#define CB_COLOR7_CMASK (CB_COLOR0_CMASK + 7u * (CB_COLOR1_BASE - CB_COLOR0_BASE))

/* PM4 (gnmdriver.c) */
#define HDR_N(op, count) ((unsigned)(3u << 30 | ((unsigned)(count)&0x3fffu) << 16 | (unsigned)(op) << 8))
#define HDR(op, size) HDR_N(op, (unsigned)(size)-1u)
#define IT_NOP 0x10u
#define IT_INDEX_TYPE 0x2Au
#define IT_DRAW_INDEX2 0x27u
#define IT_DRAW_INDEX_AUTO 0x2Du
#define IT_NUM_INSTANCES 0x2Fu
#define IT_SET_CONTEXT_REG 0x69u
#define IT_SET_SH_REG 0x76u
#define IT_SET_UCONFIG_REG 0x79u

typedef struct {
    unsigned reg_array[NUM_REGS];
    unsigned cs_state[64];
    unsigned index_type, num_instances, max_index_size, index_lo, index_hi, num_indices,
        draw_initiator;
    unsigned cb_extent[8], db_extent;
} regs_t;

static regs_t regs;
static retro_atomic_int_t num_commands;
static unsigned long draws_seen;
static volatile unsigned copy_seen;
static unsigned long packets_written;

static void draw_nothing(int indexed) {
    draws_seen += (unsigned long)indexed + regs.num_indices;
}
static void (*volatile draw_fn)(int) = draw_nothing;

static void pending_commands(void) {
    /* ProcessCommands with none waiting */
    while ((unsigned)retro_atomic_load_relaxed_int(&num_commands)) {
        retro_atomic_fetch_sub_int(&num_commands, 1);
    }
}

/* ProcessGraphics' parse, packet by packet */
static unsigned long parse(const unsigned* dcb, size_t size) {
    unsigned long packets = 0;
    while (size) {
        const unsigned header = dcb[0];
        const unsigned type = header >> 30;
        size_t step;
        pending_commands();
        packets++;
        if (type == 2u) {
            step = 1;
        } else if (type == 0u) {
            const unsigned base = header & 0xffffu;
            const unsigned n = ((header >> 16) & 0x3fffu) + 1u;
            unsigned i;
            for (i = 0; i < n && i + 1 < size && base + i < NUM_REGS; ++i) {
                regs.reg_array[base + i] = dcb[1 + i];
            }
            step = n + 1u;
        } else {
            const unsigned count = ((header >> 16) & 0x3fffu) + 1u; /* words after the header */
            const unsigned op = (header >> 8) & 0xffu;
            const unsigned* payload = dcb + 2;
            switch (op) {
            case IT_NOP:
                if (count > 1 || dcb[1] != 0) {
                    switch (dcb[1]) { /* the payload kinds ProcessGraphics looks at */
                    case 0x68750776u:
                    case 0x68750001u:
                    case 0x6875000eu:
                    case 0x68750002u:
                        draws_seen++;
                        break;
                    default:
                        break;
                    }
                }
                break;
            case IT_SET_CONTEXT_REG: {
                const unsigned reg = CONTEXT_OFS + dcb[1];
                const unsigned nop_offset = (header >> 16) & 0x3fffu;
                memcpy(&regs.reg_array[reg], payload, (count - 1) * sizeof(unsigned));
                if (reg >= CB_COLOR0_BASE && reg <= CB_COLOR7_BASE &&
                    (reg - CB_COLOR0_BASE) % (CB_COLOR1_BASE - CB_COLOR0_BASE) == 0) {
                    const unsigned id = (reg - CB_COLOR0_BASE) / (CB_COLOR1_BASE - CB_COLOR0_BASE);
                    if ((nop_offset == 0x0e || nop_offset == 0x0d || nop_offset == 0x0b) &&
                        payload[nop_offset] == 0xc0001000u) {
                        regs.cb_extent[id] = payload[nop_offset + 1];
                    } else {
                        regs.cb_extent[id] = 0;
                    }
                } else if (reg >= CB_COLOR0_CMASK && reg <= CB_COLOR7_CMASK &&
                           (reg - CB_COLOR0_CMASK) % (CB_COLOR1_BASE - CB_COLOR0_BASE) == 0) {
                    const unsigned id = (reg - CB_COLOR0_CMASK) / (CB_COLOR1_BASE - CB_COLOR0_BASE);
                    if (nop_offset == 0x04 && payload[nop_offset] == 0xc0001000u) {
                        regs.cb_extent[id] = payload[nop_offset + 1];
                    }
                } else if (reg == DB_Z_INFO) {
                    regs.db_extent = nop_offset == 8 ? payload[21] : 0;
                }
                break;
            }
            case IT_SET_SH_REG: {
                const unsigned ofs = dcb[1];
                const size_t bytes = (count - 1) * sizeof(unsigned);
                if (ofs >= 0x200 && ofs <= 0x200 + 64) {
                    memcpy(&regs.cs_state[ofs - 0x200], payload, bytes);
                } else {
                    memcpy(&regs.reg_array[SH_OFS + ofs], payload, bytes);
                }
                break;
            }
            case IT_SET_UCONFIG_REG:
                memcpy(&regs.reg_array[UCONFIG_OFS + dcb[1]], payload,
                       (count - 1) * sizeof(unsigned));
                break;
            case IT_INDEX_TYPE:
                regs.index_type = dcb[1];
                break;
            case IT_NUM_INSTANCES:
                regs.num_instances = dcb[1];
                break;
            case IT_DRAW_INDEX2:
                regs.max_index_size = dcb[1];
                regs.index_lo = dcb[2];
                regs.index_hi = dcb[3];
                regs.num_indices = dcb[4];
                regs.draw_initiator = dcb[5];
                draw_fn(1);
                break;
            case IT_DRAW_INDEX_AUTO:
                regs.num_indices = dcb[1];
                regs.draw_initiator = dcb[2];
                draw_fn(0);
                break;
            default:
                break;
            }
            step = count + 1u;
        }
        if (step > size) {
            break; /* NextPacket: past the end */
        }
        dcb += step;
        size -= step;
    }
    return packets;
}

/* Writers: the packets the core's gnmdriver.c and a game write */

static unsigned* w_nop(unsigned* p, unsigned words_after_header) {
    packets_written++;
    p[0] = HDR(IT_NOP, words_after_header);
    memset(p + 1, 0, words_after_header * sizeof(unsigned));
    return p + 1 + words_after_header;
}

static unsigned* w_set(unsigned* p, unsigned op, unsigned reg, unsigned nregs) {
    unsigned i;
    packets_written++;
    p[0] = HDR(op, nregs + 1u);
    p[1] = reg;
    for (i = 0; i < nregs; ++i) {
        p[2 + i] = 0x1000u + reg + i;
    }
    return p + 2 + nregs;
}

/* sceGnmSetVsShader */
static unsigned* w_vs(unsigned* p) {
    p = w_set(p, IT_SET_SH_REG, 0x48u, 2);
    p = w_set(p, IT_SET_SH_REG, 0x4au, 2);
    p = w_set(p, IT_SET_CONTEXT_REG, 0x207u, 1);
    p = w_set(p, IT_SET_CONTEXT_REG, 0x1b1u, 1);
    p = w_set(p, IT_SET_CONTEXT_REG, 0x1c3u, 1);
    return w_nop(p, 11);
}

/* sceGnmSetPsShader */
static unsigned* w_ps(unsigned* p) {
    p = w_set(p, IT_SET_SH_REG, 8u, 2);
    p = w_set(p, IT_SET_SH_REG, 10u, 2);
    p = w_set(p, IT_SET_CONTEXT_REG, 0x1c4u, 2);
    p = w_set(p, IT_SET_CONTEXT_REG, 0x1b3u, 2);
    p = w_set(p, IT_SET_CONTEXT_REG, 0x1b6u, 1);
    p = w_set(p, IT_SET_CONTEXT_REG, 0x1b8u, 1);
    p = w_set(p, IT_SET_CONTEXT_REG, 0x203u, 1);
    p = w_set(p, IT_SET_CONTEXT_REG, 0x8fu, 1);
    return w_nop(p, 11);
}

/* sceGnmDrawIndex: DRAW_INDEX_2 and its NOP */
static unsigned* w_draw_index(unsigned* p, unsigned n) {
    packets_written++;
    p[0] = HDR_N(IT_DRAW_INDEX2, 4);
    p[1] = n;
    p[2] = 0x10000u;
    p[3] = 0;
    p[4] = n;
    p[5] = 0;
    return w_nop(p + 6, 3);
}

/* A colour target as the game sets it: 14 registers from CB_COLOR0_BASE, then a NOP packet of
 * one word holding the extent (ProcessGraphics reads it ahead) */
static unsigned* w_color_target(unsigned* p) {
    unsigned* q = w_set(p, IT_SET_CONTEXT_REG, CB_COLOR0_BASE - CONTEXT_OFS, 14);
    packets_written++;
    q[0] = 0xc0001000u;
    q[1] = 0x00ff00ffu;
    return q + 2;
}

enum { SHAPE_DRAW_ONLY, SHAPE_USER_DATA, SHAPE_SHADERS, SHAPE_PASS, SHAPE_COUNT };
static const char* const shape_name[SHAPE_COUNT] = {
    "draw only (DRAW_INDEX_2 + NOP)",
    "+ VS and PS user data (2 x 16 SH regs), 4 context regs",
    "+ new VS and PS each draw (sceGnmSet*Shader)",
    "+ a render target setup each draw",
};

/* One draw of a shape; returns the word after it */
static unsigned* w_draw(unsigned* p, int shape) {
    if (shape >= SHAPE_PASS) {
        p = w_color_target(p);
    }
    if (shape >= SHAPE_SHADERS) {
        p = w_vs(p);
        p = w_ps(p);
    }
    if (shape >= SHAPE_USER_DATA) {
        p = w_set(p, IT_SET_SH_REG, 0x4cu, 16); /* SPI_SHADER_USER_DATA_VS_0.. */
        p = w_set(p, IT_SET_SH_REG, 0x0cu, 16); /* SPI_SHADER_USER_DATA_PS_0.. */
        p = w_set(p, IT_SET_CONTEXT_REG, 0x1e0u, 1); /* CB_BLEND0_CONTROL */
        p = w_set(p, IT_SET_CONTEXT_REG, 0x200u, 1); /* DB_DEPTH_CONTROL */
        p = w_set(p, IT_SET_CONTEXT_REG, 0x205u, 1); /* PA_SU_SC_MODE_CNTL */
        p = w_set(p, IT_SET_CONTEXT_REG, 0x08eu, 1); /* CB_TARGET_MASK */
        p[0] = HDR(IT_INDEX_TYPE, 1);
        p[1] = 1;
        p[2] = HDR(IT_NUM_INSTANCES, 1);
        p[3] = 1;
        p += 4;
        packets_written += 2;
    }
    return w_draw_index(p, 3u * 64u);
}

static retro_time_t fastest(const unsigned* dcb, size_t words, unsigned long* packets,
                            unsigned* copy_to) {
    retro_time_t best = 0;
    int r;
    for (r = 0; r < ROUNDS; ++r) {
        const retro_time_t t0 = cpu_features_get_time_usec();
        retro_time_t t;
        if (copy_to) {
            memcpy(copy_to, dcb, words * sizeof(unsigned));
            copy_seen = copy_to[words / 2] ^ copy_to[words - 1];
        } else {
            *packets = parse(dcb, words);
        }
        t = cpu_features_get_time_usec() - t0;
        if (r == 0 || t < best) {
            best = t;
        }
    }
    return best;
}

int main(int argc, char** argv) {
    const long draws = argc > 1 ? atol(argv[1]) : 20000;
    unsigned* dcb;
    unsigned* copy;
    size_t cap;
    int shape;
    if (draws <= 0) {
        fprintf(stderr, "usage: %s [draws per stream]\n", argv[0]);
        return 1;
    }
    cap = (size_t)draws * 160u;
    dcb = (unsigned*)malloc(cap * sizeof(unsigned));
    copy = (unsigned*)malloc(cap * sizeof(unsigned));
    if (!dcb || !copy) {
        return 1;
    }
    printf("%ld draws a stream, fastest of %d rounds\n\n", draws, ROUNDS);
    printf("%-56s %8s %8s %9s %9s %9s %9s\n", "draw shape", "words", "packets", "ns/packet",
           "ns/draw", "ms/MB", "copy ms/MB");
    for (shape = 0; shape < SHAPE_COUNT; ++shape) {
        unsigned* p = dcb;
        unsigned long packets = 0;
        size_t words;
        long i;
        retro_time_t us, cus;
        double mb;
        packets_written = 0;
        for (i = 0; i < draws; ++i) {
            p = w_draw(p, shape);
        }
        words = (size_t)(p - dcb);
        mb = (double)(words * sizeof(unsigned)) / (1024.0 * 1024.0);
        us = fastest(dcb, words, &packets, NULL);
        if (packets != packets_written ||
            (shape >= SHAPE_USER_DATA && regs.reg_array[SH_OFS + 0x0cu + 15u] != 0x1000u + 0x0cu + 15u)) {
            /* The parse must step over exactly the packets written and land their registers */
            fprintf(stderr, "%s: read %lu packets of %lu written\n", shape_name[shape], packets,
                    packets_written);
            return 1;
        }
        cus = fastest(dcb, words, &packets, copy);
        if (us <= 0) {
            us = 1;
        }
        printf("%-56s %8lu %8lu %9.2f %9.1f %9.3f %9.3f\n", shape_name[shape],
               (unsigned long)(words / (size_t)draws), packets / (unsigned long)draws,
               (double)us * 1000.0 / (double)packets, (double)us * 1000.0 / (double)draws,
               (double)us / 1000.0 / mb, (double)cus / 1000.0 / mb);
    }
    printf("\n(checksum %lu)\n", draws_seen);
    free(copy);
    free(dcb);
    return 0;
}
