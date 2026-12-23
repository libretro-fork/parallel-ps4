// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/assert.h"
#include "common/logging/log.h"
#include "common/singleton.h"
#include "common/types.h"

#include "common/enum_names.h"
#include "common/unique_function.h"

#include "common/combiner.h"

#include <array>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

namespace Platform {

enum class InterruptId : u32 {
    Compute0RelMem = 0x00,
    Compute1RelMem = 0x01,
    Compute2RelMem = 0x02,
    Compute3RelMem = 0x03,
    Compute4RelMem = 0x04,
    Compute5RelMem = 0x05,
    Compute6RelMem = 0x06,
    GfxEop = 0x40,
    GfxFlip = 0x08,
    GpuIdle = 0x09,

    InterruptIdMax = 0x40, ///< Max possible value (GfxEop)
};

using IrqHandler = Common::InlineFunction<InterruptId>;

/// The handlers of each interrupt, registered, unregistered and run one at a time in its own
/// Common::Combiner: no lock, and a signal on one interrupt never waits on another's.
struct IrqController {
    void RegisterOnce(InterruptId irq, IrqHandler handler) {
        auto& ctx = Context(irq);
        ctx.combiner.Run([&] { ctx.one_time_subscribers.Push(handler); });
    }

    void Register(InterruptId irq, IrqHandler handler, void* uid) {
        auto& ctx = Context(irq);
        ctx.combiner.Run([&] {
            ASSERT_MSG(ctx.persistent_handlers.find(uid) == ctx.persistent_handlers.cend(),
                       "The handler is already registered!");
            ctx.persistent_handlers.emplace(uid, handler);
        });
    }

    void Unregister(InterruptId irq, void* uid) {
        auto& ctx = Context(irq);
        ctx.combiner.Run([&] { ctx.persistent_handlers.erase(uid); });
    }

    void Signal(InterruptId irq) {
        auto& ctx = Context(irq);
        ctx.combiner.Run([&] {
            LOG_TRACE(Core, "IRQ signaled: %s",
                      enum_name(&enum_names_Platform_InterruptId, static_cast<s64>(irq)));

            for (auto& [uid, h] : ctx.persistent_handlers) {
                h(irq);
            }

            if (!ctx.one_time_subscribers.Empty()) {
                // Taken once it has run, as it can register another
                IrqHandler h = ctx.one_time_subscribers.Front();
                h(irq);

                ctx.one_time_subscribers.Pop();
            }
        });
    }

private:
    /// The handlers that run once, first come first: a ring, which grows only if a game has
    /// more flips on their way than any does
    class OneTimeRing {
    public:
        OneTimeRing() = default;
        OneTimeRing(const OneTimeRing&) = delete;
        OneTimeRing& operator=(const OneTimeRing&) = delete;
        ~OneTimeRing() {
            free(grown);
        }
        bool Empty() const {
            return count == 0;
        }
        const IrqHandler& Front() const {
            return Slots()[head];
        }
        void Pop() {
            head = (head + 1) % room;
            --count;
        }
        void Push(const IrqHandler& handler) {
            if (count == room) {
                auto* const more =
                    static_cast<IrqHandler*>(malloc(size_t{room} * 2 * sizeof(IrqHandler)));
                ASSERT_MSG(more, "Out of memory");
                for (u32 i = 0; i < count; ++i) {
                    memcpy(static_cast<void*>(&more[i]), &Slots()[(head + i) % room],
                           sizeof(IrqHandler));
                }
                free(grown);
                grown = more;
                head = 0;
                room *= 2;
            }
            memcpy(static_cast<void*>(&Slots()[(head + count) % room]), &handler,
                   sizeof(IrqHandler));
            ++count;
        }

    private:
        IrqHandler* Slots() {
            return grown ? grown : fixed;
        }
        const IrqHandler* Slots() const {
            return grown ? grown : fixed;
        }

        static constexpr u32 FixedRoom = 8;
        IrqHandler fixed[FixedRoom];
        IrqHandler* grown = nullptr;
        u32 room = FixedRoom;
        u32 head = 0;
        u32 count = 0;
    };

    struct IrqContext {
        std::unordered_map<void*, IrqHandler> persistent_handlers{};
        OneTimeRing one_time_subscribers;
        Common::Combiner combiner;
    };

    IrqContext& Context(InterruptId irq) {
        ASSERT_MSG(static_cast<u32>(irq) <= static_cast<u32>(InterruptId::InterruptIdMax),
                   "Invalid IRQ number");
        return irq_contexts[static_cast<u32>(irq)];
    }

    // One per interrupt number, made up front: none is added while another is signalled
    std::array<IrqContext, static_cast<u32>(InterruptId::InterruptIdMax) + 1> irq_contexts{};
};

using IrqC = Common::Singleton<IrqController>;

} // namespace Platform
