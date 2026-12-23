// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "common/assert.h"
#include "common/combiner.h"
#include "common/div_ceil.h"
#include "common/error.h"
#include "common/multi_level_page_table.h"
#include "common/signal_context.h"
#include "common/stop_thread.h"
#include "common/thread_name.h"
#include "core/emulator_settings.h"
#include "core/memory.h"
#include "core/signals.h"
#include "video_core/gpu_backend.h"
#include "video_core/page_manager.h"

#ifndef _WIN64
#include <sys/mman.h>
#else
#include <windows.h>
#endif

#ifdef __linux__
#include <fcntl.h>
#include <linux/userfaultfd.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>
#else
#endif

namespace VideoCore {

struct PageManager::Impl {
    struct PageState {
        u8 num_write_watchers;
        u8 num_read_watchers;

        Core::MemoryPermission WritePerm() const noexcept {
            // No page can be written and not read
            return num_write_watchers == 0 && num_read_watchers == 0 ? Core::MemoryPermission::Write
                                                                     : Core::MemoryPermission::None;
        }

        Core::MemoryPermission ReadPerm() const noexcept {
            return num_read_watchers == 0 ? Core::MemoryPermission::Read
                                          : Core::MemoryPermission::None;
        }

        Core::MemoryPermission Perms() const noexcept {
            return ReadPerm() | WritePerm();
        }

        template <bool is_read>
        u8 GetPage() const {
            if constexpr (is_read) {
                return num_read_watchers;
            } else {
                return num_write_watchers;
            }
        }

        constexpr Core::MemoryPermission Update(PageOp write_op, bool update_write = true,
                                                PageOp read_op = PageOp::None,
                                                bool update_read = false) {
            if (update_read && (read_op == PageOp::Watch || read_op == PageOp::Unwatch)) {
                num_read_watchers = read_op == PageOp::Watch;
            } else if (update_read) {
                if (read_op == PageOp::Track) {
                    ASSERT_MSG(num_read_watchers == 0, "Too many watchers");
                } else if (read_op == PageOp::Untrack) {
                    ASSERT_MSG(num_read_watchers > 0, "Not enough watchers");
                }
                num_read_watchers += static_cast<s8>(read_op);
            }
            if (update_write && (write_op == PageOp::Watch || write_op == PageOp::Unwatch)) {
                num_write_watchers = write_op == PageOp::Watch;
            } else if (update_write) {
                if (write_op == PageOp::Track) {
                    ASSERT_MSG(num_write_watchers < 255, "Too many watchers");
                } else if (write_op == PageOp::Untrack) {
                    ASSERT_MSG(num_write_watchers > 0, "Not enough watchers");
                }
                num_write_watchers += static_cast<s8>(write_op);
            }
            return Perms();
        }
    };

    static constexpr size_t ADDRESS_BITS = 40;
    static constexpr size_t NUM_ADDRESS_PAGES = 1ULL << (40 - PM_PAGE_BITS);
    static constexpr size_t NUM_ADDRESS_LOCKS = NUM_ADDRESS_PAGES / NUM_REGION_PAGES;
    inline static gpu_rasterizer* rasterizer;

    Impl() = default;
    virtual ~Impl() = default;

    virtual void OnMap(VAddr address, size_t size) {
        // No-op
        EnsurePages(address, address + size);
    }

    virtual void OnUnmap(VAddr address, size_t size) {
        // No-op
    }

    virtual void Protect(VAddr address, size_t size, Core::MemoryPermission perms) = 0;

    void EnsurePages(VAddr begin, VAddr end) {
        end = Common::Min(end, VAddr{1} << ADDRESS_BITS) - 1;
        const size_t start_page = begin >> PM_PAGE_BITS;
        const size_t end_page = end >> PM_PAGE_BITS;
        cached_pages.reserve(start_page, end_page);
    }

    /// The page states, and the protection that follows them, change one call at a time here:
    /// a state change and its (un)protect are one step to any other.
    void UpdatePageWatchers(VAddr addr, u64 size, PageOp write_op, PageOp read_op) {
        combiner.Run([&] { UpdatePageWatchersOwned(addr, size, write_op, read_op); });
    }

    void UpdatePageWatchersForRegion(VAddr base_addr, const Bounds& bounds,
                                     const RegionBits& write_mask, const RegionBits& read_mask,
                                     PageOp write_op, PageOp read_op) {
        combiner.Run([&] {
            UpdatePageWatchersForRegionOwned(base_addr, bounds, write_mask, read_mask, write_op,
                                             read_op);
        });
    }

    /// Applies the pending (un)protection of @range_pages pages from @range_begin, if any
    void ReleasePending(u64 range_begin, u64& range_pages, u64& potential_pages,
                        Core::MemoryPermission perms) {
        if (range_pages > 0) {
            Protect(range_begin << PM_PAGE_BITS, range_pages << PM_PAGE_BITS, perms);
            range_pages = 0;
            potential_pages = 0;
        }
    }

    void UpdatePageWatchersOwned(VAddr addr, u64 size, PageOp write_op, PageOp read_op) {
        const u64 page_start = addr >> PM_PAGE_BITS;
        const u64 page_end = Common::DivCeil(addr + size, PM_PAGE_SIZE);

        Core::MemoryPermission perms{};
        u64 range_begin = page_start;
        u64 range_pages = 0;
        u64 potential_pages = 0;

        // Iterate requested pages
        const u64 aligned_addr = page_start << PM_PAGE_BITS;
        const u64 aligned_end = page_end << PM_PAGE_BITS;
        if (!gpu_rasterizer_is_mapped(rasterizer, aligned_addr, aligned_end - aligned_addr)) {
            LOG_WARNING(Render,
                        "Tracking memory region 0x%" PRIx64 " - 0x%" PRIx64
                        " which is not fully GPU mapped.",
                        aligned_addr, aligned_end);
            EnsurePages(aligned_addr, aligned_end);
        }

        for (u64 page = page_start; page != page_end; ++page) {
            PageState* state = cached_pages.find(page);
            if (!state) {
                continue;
            }

            const Core::MemoryPermission old_perms = state->Perms();
            if (page == page_start) {
                perms = old_perms;
            }

            // Apply the change to the page state
            const Core::MemoryPermission new_perms =
                state->Update(write_op, write_op != PageOp::None, read_op, read_op != PageOp::None);
            if (new_perms != perms) [[unlikely]] {
                // If the protection changed add pending (un)protect action
                ReleasePending(range_begin, range_pages, potential_pages, perms);
                perms = new_perms;
            } else if (range_pages != 0) {
                ++potential_pages;
            }

            // If the page must be (un)protected
            if (new_perms != old_perms) {
                if (range_pages == 0) {
                    // Start a new potential range
                    range_begin = page;
                    potential_pages = 1;
                }
                // Extend current range up to potential range
                range_pages = potential_pages;
            }
        }

        // Add pending (un)protect action
        ReleasePending(range_begin, range_pages, potential_pages, perms);
    }

    void UpdatePageWatchersForRegionOwned(VAddr base_addr, const Bounds& bounds,
                                          const RegionBits& write_mask, const RegionBits& read_mask,
                                          PageOp write_op, PageOp read_op) {
        const u64 base_page = base_addr >> PM_PAGE_BITS;
        const u64 page_start = bounds.start_word * PAGES_PER_WORD + bounds.start_page;
        const u64 page_end = bounds.end_word * PAGES_PER_WORD + bounds.end_page + 1;

        Core::MemoryPermission perms{};
        u64 range_begin = base_page + page_start;
        u64 range_pages = 0;
        u64 potential_pages = 0;

        for (u64 page = page_start; page != page_end; ++page) {
            PageState* state = cached_pages.find(base_page + page);
            if (!state) {
                continue;
            }

            const Core::MemoryPermission old_perms = state->Perms();
            if (page == page_start) {
                perms = old_perms;
            }

            // Apply the change to the page state
            const bool update_write = write_op != PageOp::None && write_mask.GetPage(page);
            const bool update_read = read_op != PageOp::None && read_mask.GetPage(page);
            const Core::MemoryPermission new_perms =
                state->Update(write_op, update_write, read_op, update_read);

            if (new_perms != perms) [[unlikely]] {
                // If the protection changed add pending (un)protect action
                ReleasePending(range_begin, range_pages, potential_pages, perms);
                perms = new_perms;
            } else if (range_pages != 0) {
                // If the protection did not change, extend the potential range
                ++potential_pages;
            }

            // If the page must be (un)protected
            if (new_perms != old_perms) {
                if (range_pages == 0) {
                    // Start a new potential range
                    range_begin = base_page + page;
                    potential_pages = 1;
                }
                // Extend current rango up to potential range
                range_pages = potential_pages;
            }
        }

        // Add pending (un)protect action
        ReleasePending(range_begin, range_pages, potential_pages, perms);
    }

    struct PageTraits {
        using Entry = PageState;
        static constexpr size_t ADDRESS_SPACE_BITS = ADDRESS_BITS;
        static constexpr size_t L1_BITS = 16;
        static constexpr size_t PAGE_BITS = PM_PAGE_BITS;
        static constexpr bool NULL_CHECK = false;
    };
    Common::MultiLevelPageTable<PageTraits> cached_pages;
    Common::Combiner combiner;
};

#ifdef __linux__
struct UffdImpl : public PageManager::Impl {
private:
    stop_thread_t ufd_thread = STOP_THREAD_INIT;
    int uffd;
    /// Whether userfaultfd could be set up (and the handler thread runs)
    bool started = false;

public:
    UffdImpl(gpu_rasterizer* rasterizer_) : Impl() {
        rasterizer = rasterizer_;
        uffd = syscall(SYS_userfaultfd, O_CLOEXEC | O_NONBLOCK | UFFD_USER_MODE_ONLY);
        if (uffd == -1) {
            LOG_ERROR(Common_Memory,
                      "userfaultfd syscall failed: %s, falling back to signal implementation",
                      Common::GetLastErrorMsg());
            return;
        }

        // Request uffdio features from kernel.
        uffdio_api api;
        api.api = UFFD_API;
        api.features = UFFD_FEATURE_THREAD_ID;
        const int ret = ioctl(uffd, UFFDIO_API, &api);
        if (ret != 0) {
            LOG_ERROR(Common_Memory,
                      "uffdio_api call failed: %s, falling back to signal implementation",
                      Common::GetLastErrorMsg());
            close(uffd);
            uffd = -1;
            return;
        }

        // Create uffd handler thread
        started = true;
        stop_thread_start(
            &ufd_thread, [](void* self) { static_cast<UffdImpl*>(self)->UffdHandler(); }, this);
    }

    // As the jthread it was: asked to stop and waited for. The thread sits in poll, so this
    // returns once a fault has come; the object lives as long as the emulator's process.
    ~UffdImpl() {
        if (started) {
            stop_thread_request(&ufd_thread);
            stop_thread_join(&ufd_thread);
        }
    }

    bool Started() const {
        return started;
    }

    void OnMap(VAddr address, size_t size) override {
        PageManager::Impl::OnMap(address, size);
        uffdio_register reg;
        reg.range.start = address;
        reg.range.len = size;
        reg.mode = UFFDIO_REGISTER_MODE_WP;
        const int ret = ioctl(uffd, UFFDIO_REGISTER, &reg);
        ASSERT_MSG(ret != -1, "Uffdio register failed with error: %s", Common::GetLastErrorMsg());
    }

    void OnUnmap(VAddr address, size_t size) override {
        uffdio_range range;
        range.start = address;
        range.len = size;
        const int ret = ioctl(uffd, UFFDIO_UNREGISTER, &range);
        ASSERT_MSG(ret != -1, "Uffdio unregister failed with error: %s", Common::GetLastErrorMsg());
    }

    void Protect(VAddr address, size_t size, Core::MemoryPermission perms) override {
        bool allow_write = True(perms & Core::MemoryPermission::Write);
        uffdio_writeprotect wp;
        wp.range.start = address;
        wp.range.len = size;
        wp.mode = allow_write ? UFFDIO_WRITEPROTECT_MODE_DONTWAKE : UFFDIO_WRITEPROTECT_MODE_WP;
        const int ret = ioctl(uffd, UFFDIO_WRITEPROTECT, &wp);
        ASSERT_MSG(ret != -1, "Uffdio writeprotect failed with error: %s",
                   Common::GetLastErrorMsg());
    }

    void UffdHandler() {
        thread_name_set("shadPS4:Uffd");

        IntervalList<> regions = Core::Memory::Instance()->GetAddressSpace().GetUsableRegions();
        for (const Interval& region : regions) {
            OnMap(region.start, region.end);
        }
        LOG_INFO(Common_Memory, "registered reserved memory with userfaultfd");

        while (!stop_thread_stopping(&ufd_thread)) {
            pollfd pollfd;
            pollfd.fd = uffd;
            pollfd.events = POLLIN;

            // Block until the descriptor is ready for data reads.
            const int pollres = poll(&pollfd, 1, -1);
            switch (pollres) {
            case -1:
                perror("Poll userfaultfd");
                continue;
                break;
            case 0:
                continue;
            case 1:
                break;
            default:
                UNREACHABLE_MSG("Unexpected number of descriptors %d out of poll", pollres);
            }

            // We don't want an error condition to have occured.
            ASSERT_MSG(!(pollfd.revents & POLLERR), "POLLERR on userfaultfd");

            // We waited until there is data to read, we don't care about anything else.
            if (!(pollfd.revents & POLLIN)) {
                continue;
            }

            // Read message from kernel.
            uffd_msg msg;
            const int readret = read(uffd, &msg, sizeof(msg));
            if (readret == -1) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    continue;
                }
                LOG_ERROR(Common_Memory, "Unexpected result of uffd read: %s",
                          Common::GetLastErrorMsg());
                break;
            }
            ASSERT_MSG(readret == sizeof(msg), "Unexpected short read, exiting");
            ASSERT(msg.arg.pagefault.flags & UFFD_PAGEFAULT_FLAG_WP);

            // Notify rasterizer about the fault.
            const VAddr addr = msg.arg.pagefault.address;
            const unsigned int ptid = msg.arg.pagefault.feat.ptid;
            gpu_rasterizer_on_write_fault(rasterizer, addr, 1,
                                          ptid == gpu_rasterizer_gpu_thread_id(rasterizer));

            // Some calls to InvalidateMemory never reach the UFFDIO_WRITEPROTECT ioctl in
            // ::Protect, therefore we use MODE_DONTWAKE and wake the thread with UFFDIO_WAKE here
            uffdio_range wake;
            wake.start = msg.arg.pagefault.address;
            wake.len = PageManager::PM_PAGE_SIZE;
            const int ret = ioctl(uffd, UFFDIO_WAKE, &wake);
            ASSERT_MSG(ret != -1, "Waking thread %u failed with: %s", ptid,
                       Common::GetLastErrorMsg());
        }
    }
};
#endif // __linux__

struct SignalImpl : public PageManager::Impl {
    SignalImpl(gpu_rasterizer* rasterizer_) : Impl() {
        rasterizer = rasterizer_;

        // Should be called first.
        constexpr const unsigned int priority = 0;
        Core::Signals::Instance()->RegisterAccessViolationHandler(GuestFaultSignalHandler,
                                                                  priority);
    }

    void Protect(VAddr address, size_t size, Core::MemoryPermission perms) override {
        Core::MemoryManager* memory = Core::Memory::Instance();
        Core::AddressSpace& impl = memory->GetAddressSpace();
        ASSERT_MSG(perms != Core::MemoryPermission::Write,
                   "Attempted to protect region as write-only which is not a valid permission");
        impl.Protect(address, size, perms);
    }

    static bool GuestFaultSignalHandler(void* context, void* fault_address) {
        const VAddr addr = reinterpret_cast<VAddr>(fault_address);
        const u64 size = Common::Min<u64>(8, PageManager::GetNextPageAddr(addr) - addr);
        const bool is_gpu_thread =
            sthread_get_current_thread_id() == gpu_rasterizer_gpu_thread(rasterizer);
        if (Common::IsWriteError(context)) {
            return gpu_rasterizer_on_write_fault(rasterizer, addr, size, is_gpu_thread);
        } else {
            return gpu_rasterizer_read_memory(rasterizer, addr, size, is_gpu_thread);
        }
        return false;
    }
};

PageManager::PageManager(gpu_rasterizer* rasterizer_) {
#ifdef __linux__
    if (emu_settings_get_userfaultfd()) {
        UffdImpl* const uffd_impl = new UffdImpl(rasterizer_);
        if (uffd_impl->Started()) {
            impl = uffd_impl;
            LOG_INFO(Config, "Memory tracking method: userfaultfd");
            return;
        }
        // userfaultfd is not supported: signals instead
        delete uffd_impl;
    }
    LOG_INFO(Config, "Memory tracking method: signals");
#endif
    impl = new SignalImpl(rasterizer_);
}

PageManager::~PageManager() {
    delete impl;
}

void PageManager::OnGpuMap(VAddr address, size_t size) {
    impl->OnMap(address, size);
}

void PageManager::OnGpuUnmap(VAddr address, size_t size) {
    impl->OnUnmap(address, size);
}

void PageManager::UpdatePageWatchers(VAddr addr, u64 size, PageOp write_op, PageOp read_op) const {
    impl->UpdatePageWatchers(addr, size, write_op, read_op);
}

void PageManager::UpdatePageWatchersForRegion(VAddr base_addr, const Bounds& bounds,
                                              const RegionBits& write_mask,
                                              const RegionBits& read_mask, PageOp write_op,
                                              PageOp read_op) const {
    impl->UpdatePageWatchersForRegion(base_addr, bounds, write_mask, read_mask, write_op, read_op);
}

} // namespace VideoCore
