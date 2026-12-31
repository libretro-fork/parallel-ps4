/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What the packets that copy memory, wait on it and count in it say (memory_packets.h) */

#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

#include "video_core/amdgpu/memory_packets.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("memory_packets_test: FAILED: %s\n", what);
        failures++;
    }
}

/* IT_DMA_DATA's first word of a source and a destination selector */
static uint32_t dma_control(uint32_t src, uint32_t dst) {
    return (src << 29) | (dst << 20) | 0x8000F001u; /* (the bits about neither are set) */
}

static void test_dma(void) {
    amdgpu_dma_t dma;
    uint32_t body[6];
    uint32_t src, dst;
    body[1] = 0x11223344u;
    body[2] = 0x00000055u;
    body[3] = 0x66778899u;
    body[4] = 0x000000AAu;
    body[5] = 0xF4000000u | 0x12345u; /* bytes in 21 bits; bit 27 (a register) clear */

    body[0] = dma_control(2, 1);
    check(amdgpu_packet_dma(body, &dma) == AMDGPU_DMA_FILL && dma.dst_is_gds &&
              dma.dst == 0x66778899u && dma.value == 0x11223344u && dma.bytes == 0x12345u &&
              dma.dst_low == 0x66778899u && !dma.dst_is_register,
          "a word into the GDS");
    body[0] = dma_control(2, 0);
    check(amdgpu_packet_dma(body, &dma) == AMDGPU_DMA_FILL && !dma.dst_is_gds &&
              dma.dst == (((uint64_t)0xAAu << 32) | 0x66778899u),
          "a word into memory");
    body[0] = dma_control(2, 3);
    check(amdgpu_packet_dma(body, &dma) == AMDGPU_DMA_FILL && !dma.dst_is_gds &&
              dma.dst == (((uint64_t)0xAAu << 32) | 0x66778899u),
          "and into memory by the other selector");
    for (src = 0; src < 4; src += 3) {
        body[0] = dma_control(src, 1);
        check(amdgpu_packet_dma(body, &dma) == AMDGPU_DMA_COPY && dma.dst_is_gds &&
                  !dma.src_is_gds && dma.dst == 0x66778899u &&
                  dma.src == (((uint64_t)0x55u << 32) | 0x11223344u),
              "memory into the GDS");
        for (dst = 0; dst < 4; dst += 3) {
            body[0] = dma_control(src, dst);
            check(amdgpu_packet_dma(body, &dma) == AMDGPU_DMA_COPY && !dma.dst_is_gds &&
                      !dma.src_is_gds && dma.dst == (((uint64_t)0xAAu << 32) | 0x66778899u) &&
                      dma.src == (((uint64_t)0x55u << 32) | 0x11223344u) && dma.src_select == src &&
                      dma.dst_select == dst,
                  "memory to memory");
        }
    }
    body[0] = dma_control(1, 3);
    check(amdgpu_packet_dma(body, &dma) == AMDGPU_DMA_COPY && dma.src_is_gds && !dma.dst_is_gds &&
              dma.src == 0x11223344u,
          "the GDS into memory");
    body[0] = dma_control(1, 1);
    check(amdgpu_packet_dma(body, &dma) == AMDGPU_DMA_UNKNOWN, "the GDS into the GDS is not done");
    for (src = 0; src < 4; src++) {
        body[0] = dma_control(src, 2);
        check(amdgpu_packet_dma(body, &dma) == AMDGPU_DMA_UNKNOWN && dma.dst_select == 2 &&
                  dma.src_select == src,
              "a destination that is not one");
    }
    body[0] = dma_control(2, 0);
    body[5] = 0x08000000u | 0x1FFFFFu;
    check(amdgpu_packet_dma(body, &dma) == AMDGPU_DMA_FILL && dma.dst_is_register &&
              dma.bytes == 0x1FFFFFu,
          "a register for a destination is told of");
}

static void test_wait(void) {
    static uint32_t regs[64];
    amdgpu_wait_t wait;
    uint32_t body[6];
    uint32_t word = 0xFF00FF42u;
    uint32_t function;
    /* How a masked 0x42 compares with a reference of 0x40, 0x42, 0x50: bit n is function n */
    static const unsigned char met[3] = {0x71, 0x2D, 0x17};
    static const uint32_t references[3] = {0x40u, 0x42u, 0x50u};
    unsigned r;

    /* Memory: the address less its two low bits, which say how its bytes are swapped */
    body[1] = (uint32_t)(size_t)&word | 3u;
    body[2] = (uint32_t)((uint64_t)(size_t)&word >> 32);
    body[4] = 0xFFu;
    body[5] = 10;
    for (r = 0; r < 3; r++) {
        body[3] = references[r];
        for (function = 0; function < 7; function++) {
            body[0] = function | 0x10u | 0xFFFFFE08u; /* memory; the bits about nothing set */
            amdgpu_packet_wait(body, &wait);
            check(wait.is_memory && wait.place == (uint64_t)(size_t)&word &&
                      wait.function == function && wait.reference == references[r] &&
                      wait.mask == 0xFFu,
                  "a wait on memory read");
            check(amdgpu_wait_value(&wait, regs, 64) == 0xFF00FF42u, "the word there");
            check(amdgpu_wait_meets(&wait, amdgpu_wait_value(&wait, regs, 64)) ==
                      ((met[r] >> function) & 1),
                  "each comparison, under the mask");
        }
    }
    body[0] = 7u | 0x10u;
    amdgpu_packet_wait(body, &wait);
    check(amdgpu_wait_meets(&wait, 0) == 1, "a function there is none of is not waited on");

    /* A register */
    body[0] = 3u;
    body[1] = 0xABCD0000u | 17u;
    body[3] = 0x1234u;
    body[4] = 0xFFFFu;
    regs[17] = 0x99991234u;
    amdgpu_packet_wait(body, &wait);
    check(!wait.is_memory && wait.place == 17 && !wait.is_of_pfp &&
              amdgpu_wait_value(&wait, regs, 64) == 0x99991234u &&
              amdgpu_wait_meets(&wait, amdgpu_wait_value(&wait, regs, 64)),
          "a wait on a register");
    regs[17] = 0x99991235u;
    check(!amdgpu_wait_meets(&wait, amdgpu_wait_value(&wait, regs, 64)), "that is not yet met");
    body[1] = 64u;
    amdgpu_packet_wait(body, &wait);
    check(amdgpu_wait_value(&wait, regs, 64) == 0, "a register past the file reads as 0");
    body[0] = 3u | 0x100u;
    amdgpu_packet_wait(body, &wait);
    check(wait.is_of_pfp, "the engine that waits");
}

static void test_semaphore(void) {
    /* A page where the packet's 40 bits of address reach, as the console's memory is */
    void* const page = mmap((void*)(size_t)0x10000000u, 4096, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    uint64_t* const count_at = (uint64_t*)page;
    uint32_t body[2];
    const uint64_t address = (uint64_t)(size_t)page;
    if (page == MAP_FAILED || (address >> 40) != 0) {
        check(0, "(no page for the test's count where 40 bits reach)");
        return;
    }
#define count (*count_at)
    body[0] = (uint32_t)address | 5u; /* the low three bits are not the address's */
    body[1] = (uint32_t)(address >> 32) | (7u << 29) | (1u << 16);
    check(amdgpu_packet_semaphore_address(body) == address, "a semaphore's address");
    check(!amdgpu_packet_semaphore_is_signal(body), "a wait");
    check(!amdgpu_packet_semaphore_is_signaled(body), "on a count of none");
    body[1] = (uint32_t)(address >> 32) | (6u << 29);
    check(amdgpu_packet_semaphore_is_signal(body), "a signal");
    amdgpu_packet_semaphore_signal(body);
    amdgpu_packet_semaphore_signal(body);
    check(count == 2 && amdgpu_packet_semaphore_is_signaled(body), "raises it by one");
    amdgpu_packet_semaphore_take(body);
    check(count == 1, "and a wait that is over lowers it");
    count = 9;
    body[1] |= 1u << 20;
    amdgpu_packet_semaphore_signal(body);
    check(count == 1, "a signal that writes sets it to one");
#undef count
    munmap(page, 4096);
}

static void test_others(void) {
    amdgpu_cond_exec_t cond;
    uint32_t body[4];
    body[0] = 0;
    check(!amdgpu_packet_rewind_is_valid(body), "a rewind whose packets are not valid yet");
    body[0] = 0x01000000u;
    check(!amdgpu_packet_rewind_is_valid(body), "(its other bit is not that one)");
    body[0] = 0x80000000u;
    check(amdgpu_packet_rewind_is_valid(body), "and one whose are");

    body[0] = 0x12345673u;
    body[1] = 0x0FFF00ABu;
    body[2] = 0xFFFFC000u | 0x123u;
    amdgpu_packet_cond_exec(body, &cond);
    check(cond.address == (((uint64_t)0xABu << 32) | 0x12345670u) && cond.skip_words == 0x123u &&
              !cond.is_reserved,
          "a condition's byte and how much it skips");
    body[1] = 0x10000000u;
    amdgpu_packet_cond_exec(body, &cond);
    check(cond.is_reserved, "a command that is not known");
}

static void test_written(void) {
    amdgpu_write_data_t write;
    amdgpu_copy_data_t copy;
    amdgpu_stream_out_update_t update;
    uint32_t body[8];
    uint32_t words = 9, queue = 9, reg = 9;
    static uint8_t heap[64];
    static uint32_t out[8];
    unsigned i;

    body[0] = 0x40100500u; /* destination 5, confirm, the engine; not one address */
    body[1] = 0x11223340u;
    body[2] = 0x0000BEEFu;
    body[3] = 0xAAAA0001u;
    body[4] = 0xAAAA0002u;
    amdgpu_packet_write_data(body, 5, &write);
    check(write.address == (((uint64_t)0xBEEFu << 32) | 0x11223340u) && write.words == 2 &&
              write.data == body + 3 && write.dst_select == 5 && !write.is_one_address,
          "words written at an address");
    body[0] = 0x00010200u;
    amdgpu_packet_write_data(body, 3, &write);
    check(write.words == 0 && write.dst_select == 2 && write.is_one_address,
          "a packet of none, to one address");
    amdgpu_packet_write_data(body, 1, &write);
    check(write.words == 0, "a packet too short to have any has none");

    body[0] = 0x80110305u;
    amdgpu_packet_copy_data(body, &copy);
    check(copy.src_select == 5 && copy.dst_select == 3 && copy.count_select == 1 &&
              copy.wr_confirm == 1 && copy.engine == 2,
          "what a copy of data is of");
    body[0] = 0xFFFFF2FDu;
    amdgpu_packet_stream_out_update(body, &update);
    check(update.updates_memory == 1 && update.source_select == 2 && update.buffer == 2,
          "what a stream-out update is of");

    body[0] = 0x12345678u;
    body[1] = 0xFFF0ABCDu;
    body[2] = 0x0FF12345u;
    check(amdgpu_packet_indirect_buffer(body, &words) ==
                  (((uint64_t)0xABCDu << 32) | 0x12345678u) &&
              words == 0x12345u,
          "where more packets are and how many words");
    body[0] = 0x02A58037u;
    amdgpu_packet_set_queue_reg(body, &queue, &reg);
    check(queue == 0x2A5u && reg == 0x37u, "a queue's register");

    /* The constant engine's memory: written at a place, dumped from one, never past its end */
    memset(heap, 0, sizeof(heap));
    body[0] = 0xFFFF0000u | 8u;
    body[1] = 0x04030201u;
    body[2] = 0x08070605u;
    amdgpu_packet_const_ram_write(heap, sizeof(heap), body, 3);
    for (i = 0; i < 64; i++) {
        check(heap[i] == (i >= 8 && i < 16 ? i - 7 : 0), "two words into it at a place");
    }
    body[0] = 60u;
    amdgpu_packet_const_ram_write(heap, sizeof(heap), body, 3);
    check(heap[60] == 1 && heap[63] == 4, "one that runs past its end writes what fits");
    body[0] = 64u;
    amdgpu_packet_const_ram_write(heap, sizeof(heap), body, 3);
    body[0] = 0xFFFFu;
    amdgpu_packet_const_ram_write(heap, sizeof(heap), body, 3);
    check(heap[63] == 4, "and one past it writes nothing");

    memset(out, 0xEE, sizeof(out));
    body[0] = 0xABCD0000u | 8u;
    body[1] = 0xFFFF8000u | 2u;
    body[2] = (uint32_t)(size_t)out;
    body[3] = (uint32_t)((uint64_t)(size_t)out >> 32);
    amdgpu_packet_const_ram_dump(heap, sizeof(heap), body);
    check(out[0] == 0x04030201u && out[1] == 0x08070605u && out[2] == 0xEEEEEEEEu,
          "two words of it out to an address");
    body[0] = 60u;
    body[1] = 4u;
    amdgpu_packet_const_ram_dump(heap, sizeof(heap), body);
    check(out[0] == 0x04030201u && out[1] == 0x08070605u, "no more out than it has");
    body[0] = 100u;
    out[0] = 7;
    amdgpu_packet_const_ram_dump(heap, sizeof(heap), body);
    check(out[0] == 7, "and nothing from past its end");
}

int main(void) {
    test_written();
    test_dma();
    test_wait();
    test_semaphore();
    test_others();
    if (failures) {
        printf("memory_packets_test: %d did not pass\n", failures);
        return 1;
    }
    printf("memory_packets_test: ok\n");
    return 0;
}
