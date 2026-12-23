// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

namespace Common {

/// General purpose function wrapper similar to std::function.
/// Unlike std::function, the captured values don't have to be copyable.
/// This class can be moved but not copied.
template <typename ResultType, typename... Args>
class UniqueFunction {
    class CallableBase {
    public:
        virtual ~CallableBase() = default;
        virtual ResultType operator()(Args&&...) = 0;
    };

    template <typename Functor>
    class Callable final : public CallableBase {
    public:
        Callable(Functor&& functor_) : functor{static_cast<Functor&&>(functor_)} {}
        ~Callable() override = default;

        ResultType operator()(Args&&... args) override {
            return functor(static_cast<Args&&>(args)...);
        }

    private:
        Functor functor;
    };

public:
    UniqueFunction() = default;

    template <typename Functor>
    UniqueFunction(Functor&& functor)
        : callable{new Callable<Functor>(static_cast<Functor&&>(functor))} {}

    UniqueFunction& operator=(UniqueFunction&& rhs) noexcept {
        if (this != &rhs) {
            delete callable;
            callable = rhs.callable;
            rhs.callable = nullptr;
        }
        return *this;
    }
    UniqueFunction(UniqueFunction&& rhs) noexcept : callable{rhs.callable} {
        rhs.callable = nullptr;
    }
    ~UniqueFunction() {
        delete callable;
    }

    UniqueFunction& operator=(const UniqueFunction&) = delete;
    UniqueFunction(const UniqueFunction&) = delete;

    ResultType operator()(Args&&... args) const {
        return (*callable)(static_cast<Args&&>(args)...);
    }

    explicit operator bool() const noexcept {
        return callable != nullptr;
    }

private:
    CallableBase* callable = nullptr;
};

/// A function kept where this is, with nothing allocated: what it captured is plain values
/// (pointers, integers), copied with it.
template <typename... Args>
class InlineFunction {
public:
    InlineFunction() = default;

    template <typename Functor>
    InlineFunction(const Functor& functor) {
        static_assert(sizeof(Functor) <= sizeof(storage) && alignof(Functor) <= alignof(void*),
                      "It captures more than is kept in place");
        static_assert(__is_trivially_copyable(Functor), "It captures more than plain values");
        __builtin_memcpy(storage, &functor, sizeof(Functor));
        call = [](void* self, Args... args) { (*static_cast<Functor*>(self))(args...); };
    }

    void operator()(Args... args) {
        call(storage, args...);
    }

private:
    void (*call)(void* self, Args... args) = nullptr;
    alignas(void*) unsigned char storage[5 * sizeof(void*)];
};

} // namespace Common
