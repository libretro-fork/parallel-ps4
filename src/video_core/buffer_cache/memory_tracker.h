// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <stdlib.h>

#include <new>

#include <retro_atomic.h>
#include "common/assert.h"
#include "common/concepts.h"
#include "common/types.h"
#include "video_core/buffer_cache/region_manager.h"
#include "video_core/buffer_cache/write_snapshots.h"

namespace VideoCore {

class MemoryTracker {
public:
    static constexpr u64 MAX_CPU_PAGE_BITS = 40;
    static constexpr u64 NUM_HIGH_PAGES = 1ULL << (MAX_CPU_PAGE_BITS - HIGHER_PAGE_BITS);
    static constexpr u64 MANAGER_POOL_SIZE = 32;

public:
    explicit MemoryTracker(PageManager& tracker_, write_snapshots_t* snapshots_)
        : tracker{&tracker_}, snapshots{snapshots_},
          readbacks_mode{emu_settings_get_readbacks_mode()} {}
    ~MemoryTracker() {
        for (u32 pool = 0; pool < num_pools; ++pool) {
            for (u64 i = 0; i < MANAGER_POOL_SIZE; ++i) {
                pools[pool][i].~RegionManager();
            }
            ::operator delete(pools[pool], std::align_val_t{alignof(RegionManager)});
        }
        free(pools);
    }
    MemoryTracker(const MemoryTracker&) = delete;
    MemoryTracker& operator=(const MemoryTracker&) = delete;

    /// Returns true if a region has been modified from the GPU
    bool IsRegionGpuModified(VAddr cpu_addr, u64 size) noexcept {
        return IteratePages(cpu_addr, size, [](RegionManager* manager, u64 offset, u64 size) {
            return manager->template IsRegionModified<Type::GPU>(offset, size);
        });
    }

    /// Returns true if a region has been modified from the CPU
    bool IsRegionCpuModified(VAddr cpu_addr, u64 size) noexcept {
        return IteratePages(cpu_addr, size, [](RegionManager* manager, u64 offset, u64 size) {
            return manager->template IsRegionModified<Type::CPU>(offset, size);
        });
    }

    /// Mark region as modified from the host GPU without uploading it again
    void MarkRegionAsGpuModified(VAddr cpu_addr, u64 size) noexcept {
        IteratePages<true>(cpu_addr, size, [](RegionManager* manager, u64 offset, u64 size) {
            manager->template ChangeRegionState<StateOp::None, StateOp::Set>(offset, size);
        });
    }

    /// Unmark region as modified from the host GPU
    void UnmarkRegionAsGpuModified(VAddr cpu_addr, u64 size, bool is_write) noexcept {
        IteratePages(cpu_addr, size, [is_write](RegionManager* manager, u64 offset, u64 size) {
            if (is_write) {
                manager->template ChangeRegionState<StateOp::Set, StateOp::Clear>(offset, size);
            } else {
                manager->template ChangeRegionState<StateOp::None, StateOp::Clear>(offset, size);
            }
        });
    }

    /// Mark region as modified from the CPU
    void MarkRegionAsCpuModified(VAddr cpu_addr, u64 size) noexcept {
        IteratePages(cpu_addr, size, [](RegionManager* manager, u64 offset, u64 size) {
            manager->template ChangeRegionState<StateOp::Set, StateOp::None>(offset, size);
        });
    }

    /// After a write fault of the game: the pages of [cpu_addr, cpu_addr + size) watched for
    /// its writes that hold nothing the GPU wrote, taken as written (RegionManager's
    /// MarkCleanPagesCpuModified). Regions not tracked are left alone.
    void ExtendWriteFault(VAddr cpu_addr, u64 size) noexcept {
        IteratePages(cpu_addr, size, [](RegionManager* manager, u64 offset, u64 size) {
            manager->MarkCleanPagesCpuModified(offset, size);
        });
    }

    /// Removes all protection from a page and ensures GPU data has been flushed if requested
    template <typename OnFlush>
    void InvalidateRegion(VAddr cpu_addr, u64 size, OnFlush&& on_flush) noexcept {
        if (readbacks_mode == EMU_READBACKS_DISABLED) {
            // A write the guest is about to make (a fault: a page or two), where the GPU has
            // written too: the pages are kept as they are now, so that their upload can tell
            // what the guest changed from the GPU's bytes it left alone. In the region's
            // Exclusive, which is what orders a snapshot against the page's upload.
            if (snapshots && size <= BYTES_PER_PAGE && IsRegionGpuModified(cpu_addr, size)) {
                IteratePages(cpu_addr, size, [this](RegionManager* manager, u64 offset, u64 size) {
                    manager->Exclusive([&] {
                        manager->ForEachGpuKeptRange(offset, size, [this](VAddr addr, u64 bytes) {
                            for (VAddr page = addr; page < addr + bytes; page += BYTES_PER_PAGE) {
                                write_snapshots_take(snapshots, page,
                                                     reinterpret_cast<const void*>(page));
                            }
                        });
                        manager->template ChangeRegionState<StateOp::Set, StateOp::None, false>(
                            offset, size);
                    });
                });
                return;
            }
            return MarkRegionAsCpuModified(cpu_addr, size);
        }
        bool should_flush = false;
        IteratePages(cpu_addr, size, [&should_flush](RegionManager* manager, u64 offset, u64 size) {
            manager->Exclusive([&] {
                const bool modified = manager->template IsRegionModified<Type::GPU>(offset, size);
                if (!modified) {
                    manager->template ChangeRegionState<StateOp::Set, StateOp::None, false>(offset,
                                                                                            size);
                }
                should_flush |= modified;
            });
        });
        if (should_flush) {
            on_flush();
        }
    }

    /// Call 'func' for each CPU modified range and unmark those pages as CPU modified
    template <typename Func>
    void ForEachUploadRange(VAddr cpu_addr, u64 size, bool is_written, Func&& func) {
        IteratePages<true>(
            cpu_addr, size, [&func, is_written](RegionManager* manager, u64 offset, u64 size) {
                if (is_written) {
                    manager->template ForEachModifiedRange<Type::CPU, StateOp::Clear, StateOp::Set>(
                        offset, size, func);
                } else {
                    manager
                        ->template ForEachModifiedRange<Type::CPU, StateOp::Clear, StateOp::None>(
                            offset, size, func);
                }
            });
    }

    /// Call 'func' for each GPU modified range and unmark those pages as GPU modified
    template <bool clear, typename Func>
    void ForEachDownloadRange(VAddr cpu_addr, u64 size, Func&& func) {
        constexpr StateOp gpu_op = clear ? StateOp::Clear : StateOp::None;
        IteratePages(cpu_addr, size, [&func](RegionManager* manager, u64 offset, u64 size) {
            manager->template ForEachModifiedRange<Type::GPU, StateOp::None, gpu_op>(offset, size,
                                                                                     func);
        });
    }

private:
    template <bool create_region_on_fail = false, typename Func>
    bool IteratePages(VAddr cpu_address, u64 size, Func&& func) {
        using FuncReturn = decltype(func(static_cast<RegionManager*>(nullptr), u64{}, size_t{}));
        static constexpr bool BOOL_BREAK = Common::IsSame<FuncReturn, bool>;
        u64 remaining_size = size;
        u64 page_index = cpu_address >> HIGHER_PAGE_BITS;
        u64 page_offset = cpu_address & HIGHER_PAGE_MASK;
        while (remaining_size > 0) {
            const u64 copy_amount = HIGHER_PAGE_SIZE - page_offset < remaining_size
                                        ? HIGHER_PAGE_SIZE - page_offset
                                        : remaining_size;
            if (RegionManager* region = static_cast<RegionManager*>(
                    retro_atomic_load_acquire_ptr(&top_tier[page_index]));
                region) {
                if constexpr (BOOL_BREAK) {
                    if (func(region, page_offset, copy_amount)) {
                        return true;
                    }
                } else {
                    func(region, page_offset, copy_amount);
                }
            } else if constexpr (create_region_on_fail) {
                region = CreateRegion(page_index);
                if constexpr (BOOL_BREAK) {
                    if (func(region, page_offset, copy_amount)) {
                        return true;
                    }
                } else {
                    func(region, page_offset, copy_amount);
                }
            }
            page_index++;
            page_offset = 0;
            remaining_size -= copy_amount;
        }
        return false;
    }

    RegionManager* CreateRegion(u64 page_index) {
        const VAddr base_cpu_addr = page_index << HIGHER_PAGE_BITS;
        if (num_free == 0) {
            // A pool of MANAGER_POOL_SIZE more, handed out from the last one down
            if (num_pools == pools_room) {
                const u32 room = pools_room ? pools_room * 2 : 8;
                RegionManager** const grown =
                    static_cast<RegionManager**>(realloc(pools, room * sizeof(RegionManager*)));
                ASSERT_MSG(grown, "Out of memory for the memory tracker's regions");
                pools = grown;
                pools_room = room;
            }
            RegionManager* const pool = static_cast<RegionManager*>(
                ::operator new(MANAGER_POOL_SIZE * sizeof(RegionManager),
                               std::align_val_t{alignof(RegionManager)}));
            for (u64 i = 0; i < MANAGER_POOL_SIZE; i++) {
                new (&pool[i]) RegionManager(tracker, 0);
            }
            pools[num_pools++] = pool;
            num_free = MANAGER_POOL_SIZE;
        }
        RegionManager* new_manager = &pools[num_pools - 1][--num_free];
        new_manager->SetCpuAddress(base_cpu_addr);
        // Published once made: the fault handler's thread reads the table meanwhile
        retro_atomic_store_release_ptr(&top_tier[page_index], new_manager);
        return new_manager;
    }

    PageManager* tracker;
    write_snapshots_t* snapshots;
    const u32 readbacks_mode;
    /// The regions, made MANAGER_POOL_SIZE at a time; those of the last pool from num_free down
    /// are not handed out yet
    RegionManager** pools{};
    u32 num_pools{};
    u32 pools_room{};
    u64 num_free{};
    /// Made by the GPU thread (the regions are made only where it marks or uploads), read by
    /// any.
    retro_atomic_ptr_t top_tier[NUM_HIGH_PAGES]{};
};

} // namespace VideoCore
