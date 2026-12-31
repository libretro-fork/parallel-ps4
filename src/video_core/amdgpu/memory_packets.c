/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/amdgpu/memory_packets.h"

#include <stddef.h>

/* IT_DMA_DATA's selectors */
#define MEMORY_PACKETS_DMA_MEMORY 0u
#define MEMORY_PACKETS_DMA_GDS 1u
#define MEMORY_PACKETS_DMA_DATA 2u /* a source only */
#define MEMORY_PACKETS_DMA_MEMORY_L2 3u

static uint64_t memory_packets_address(uint32_t low, uint32_t high) {
    return (uint64_t)low | ((uint64_t)high << 32);
}

int amdgpu_packet_dma(const uint32_t* body, amdgpu_dma_t* dma) {
    const uint32_t dst_select = (body[0] >> 20) & 3u;
    const uint32_t src_select = (body[0] >> 29) & 3u;
    const int dst_is_memory =
        dst_select == MEMORY_PACKETS_DMA_MEMORY || dst_select == MEMORY_PACKETS_DMA_MEMORY_L2;
    const int src_is_memory =
        src_select == MEMORY_PACKETS_DMA_MEMORY || src_select == MEMORY_PACKETS_DMA_MEMORY_L2;
    dma->dst = 0;
    dma->src = 0;
    dma->value = body[1];
    dma->bytes = body[5] & 0x1FFFFFu;
    dma->dst_low = body[3];
    dma->dst_is_gds = (uint8_t)(dst_select == MEMORY_PACKETS_DMA_GDS);
    dma->src_is_gds = (uint8_t)(src_select == MEMORY_PACKETS_DMA_GDS);
    dma->dst_is_register = (uint8_t)((body[5] >> 27) & 1u);
    dma->src_select = (uint8_t)src_select;
    dma->dst_select = (uint8_t)dst_select;
    if (dst_is_memory) {
        dma->dst = memory_packets_address(body[3], body[4]);
    } else if (dma->dst_is_gds) {
        dma->dst = body[3];
    } else {
        return AMDGPU_DMA_UNKNOWN;
    }
    if (src_select == MEMORY_PACKETS_DMA_DATA) {
        return AMDGPU_DMA_FILL;
    }
    if (src_is_memory) {
        dma->src = memory_packets_address(body[1], body[2]);
        return AMDGPU_DMA_COPY;
    }
    /* From the GDS: into memory only */
    if (dma->dst_is_gds) {
        return AMDGPU_DMA_UNKNOWN;
    }
    dma->src = body[1];
    return AMDGPU_DMA_COPY;
}

void amdgpu_packet_wait(const uint32_t* body, amdgpu_wait_t* wait) {
    wait->function = body[0] & 7u;
    wait->is_memory = (uint8_t)((body[0] >> 4) & 1u);
    wait->is_of_pfp = (uint8_t)((body[0] >> 8) & 1u);
    /* Memory: the low two bits of the address are how its bytes are swapped */
    wait->place = wait->is_memory ? memory_packets_address(body[1] & ~3u, body[2])
                                  : (uint64_t)(body[1] & 0xFFFFu);
    wait->reference = body[3];
    wait->mask = body[4];
}

int amdgpu_wait_meets(const amdgpu_wait_t* wait, uint32_t value) {
    const uint32_t masked = value & wait->mask;
    switch (wait->function) {
    case 1:
        return masked < wait->reference;
    case 2:
        return masked <= wait->reference;
    case 3:
        return masked == wait->reference;
    case 4:
        return masked != wait->reference;
    case 5:
        return masked >= wait->reference;
    case 6:
        return masked > wait->reference;
    default:
        return 1;
    }
}

uint32_t amdgpu_wait_value(const amdgpu_wait_t* wait, const uint32_t* regs, uint32_t regs_count) {
    if (wait->is_memory) {
        return *(const volatile uint32_t*)(size_t)wait->place;
    }
    return wait->place < regs_count ? regs[wait->place] : 0u;
}

uint64_t amdgpu_packet_semaphore_address(const uint32_t* body) {
    return memory_packets_address(body[0] & ~7u, body[1] & 0xFFu);
}

int amdgpu_packet_semaphore_is_signal(const uint32_t* body) {
    return (body[1] >> 29) == 6u;
}

void amdgpu_packet_semaphore_signal(const uint32_t* body) {
    uint64_t* const count = (uint64_t*)(size_t)amdgpu_packet_semaphore_address(body);
    if ((body[1] >> 20) & 1u) {
        *count = 1;
    } else {
        *count += 1;
    }
}

int amdgpu_packet_semaphore_is_signaled(const uint32_t* body) {
    return *(const volatile uint64_t*)(size_t)amdgpu_packet_semaphore_address(body) > 0;
}

void amdgpu_packet_semaphore_take(const uint32_t* body) {
    *(uint64_t*)(size_t)amdgpu_packet_semaphore_address(body) -= 1;
}

int amdgpu_packet_rewind_is_valid(const uint32_t* body) {
    return (int)(*(const volatile uint32_t*)body >> 31);
}

void amdgpu_packet_cond_exec(const uint32_t* body, amdgpu_cond_exec_t* cond) {
    cond->address = memory_packets_address(body[0] & ~3u, body[1] & 0xFFFFu);
    cond->is_reserved = (body[1] >> 28) != 0;
    cond->skip_words = body[2] & 0x3FFFu;
}
