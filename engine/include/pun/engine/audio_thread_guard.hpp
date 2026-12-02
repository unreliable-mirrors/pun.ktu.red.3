// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Audio-thread guard (ADR 0003, issue #2).
//
// The audio thread must never allocate, free or lock. In debug builds a
// render call marks its thread as the audio thread with an AudioThreadScope;
// while the mark is set, the global operator new / operator delete overloads
// (engine/src/alloc_hook.cpp, linked into debug executables through the
// pun::engine_alloc_hook target) and pun::engine::Mutex report a Violation to
// the AudioThreadGuard that owns the scope.
//
// No global state (ADR 0007): the "this thread is the audio thread" mark is a
// thread_local pointer to the active guard, and the failure handler lives in
// the guard object, so each engine instance owns its own guard and handler.
// Two engines rendering on two threads never see each other's violations.
//
// Release builds (NDEBUG, or PUN_RT_GUARD_ENABLED=0) compile all of this out:
// AudioThreadGuard and AudioThreadScope are empty classes with constexpr,
// trivial members, and the operator new hook translation unit is empty.

#ifndef PUN_RT_GUARD_ENABLED
#ifdef NDEBUG
#define PUN_RT_GUARD_ENABLED 0
#else
#define PUN_RT_GUARD_ENABLED 1
#endif
#endif

#include <cstdint>

namespace pun::engine {

// True when the audio-thread checks are compiled in (debug builds).
inline constexpr bool audio_thread_guard_enabled = PUN_RT_GUARD_ENABLED != 0;

// What the audio thread did that it must not do.
enum class Violation : std::uint8_t {
    allocation,   // operator new (any overload)
    deallocation, // operator delete (any overload) of a non-null pointer
    lock,         // pun::engine::Mutex::lock / try_lock
};

[[nodiscard]] constexpr const char* to_string(Violation v) noexcept
{
    switch (v) {
    case Violation::allocation: return "allocation on the audio thread";
    case Violation::deallocation: return "deallocation on the audio thread";
    case Violation::lock: return "lock on the audio thread";
    }
    return "audio-thread violation";
}

// Called on the offending thread, while it is marked. It may allocate or
// lock: the guard is suspended on this thread for the duration of the call,
// so the handler cannot re-enter itself. Must not throw.
using ViolationHandler = void (*)(void* context, Violation violation) noexcept;

#if PUN_RT_GUARD_ENABLED

class AudioThreadScope;

// One per engine instance. Holds the failure handler; without one (nullptr)
// a violation prints a line to stderr and calls std::abort().
class AudioThreadGuard {
public:
    constexpr AudioThreadGuard() noexcept = default;
    constexpr explicit AudioThreadGuard(ViolationHandler handler, void* context = nullptr) noexcept
        : handler_(handler), context_(context)
    {
    }

    AudioThreadGuard(const AudioThreadGuard&) = delete;
    AudioThreadGuard& operator=(const AudioThreadGuard&) = delete;

    // Not thread-safe against a scope that is active on another thread: set
    // the handler before rendering starts.
    void set_handler(ViolationHandler handler, void* context = nullptr) noexcept
    {
        handler_ = handler;
        context_ = context;
    }

    // Delivers a violation to this guard's handler (or aborts).
    void report(Violation violation) const noexcept;

private:
    ViolationHandler handler_ = nullptr;
    void* context_ = nullptr;
};

// Marks the current thread as the audio thread of `guard` for its lifetime.
// Scopes nest (the previous mark is restored on exit); they are not movable
// and must be destroyed on the thread that created them.
class AudioThreadScope {
public:
    explicit AudioThreadScope(const AudioThreadGuard& guard) noexcept;
    ~AudioThreadScope();

    AudioThreadScope(const AudioThreadScope&) = delete;
    AudioThreadScope& operator=(const AudioThreadScope&) = delete;

private:
    const AudioThreadGuard* previous_;
};

// True while the calling thread is inside an AudioThreadScope.
[[nodiscard]] bool is_audio_thread() noexcept;

namespace detail {
// Reports `violation` to the guard marking the calling thread, if any.
// Used by the operator new/delete hook and by Mutex.
void check_audio_thread(Violation violation) noexcept;
} // namespace detail

#else // !PUN_RT_GUARD_ENABLED: zero-size, zero-cost stand-ins.

class AudioThreadGuard {
public:
    constexpr AudioThreadGuard() noexcept = default;
    constexpr explicit AudioThreadGuard(ViolationHandler, void* = nullptr) noexcept {}
    AudioThreadGuard(const AudioThreadGuard&) = delete;
    AudioThreadGuard& operator=(const AudioThreadGuard&) = delete;
    constexpr void set_handler(ViolationHandler, void* = nullptr) noexcept {}
    constexpr void report(Violation) const noexcept {}
};

// [[maybe_unused]]: a scope is held for its lifetime, never read; empty here,
// Clang would call each one an unused variable (issue #268).
class [[maybe_unused]] AudioThreadScope {
public:
    constexpr explicit AudioThreadScope(const AudioThreadGuard&) noexcept {}
    AudioThreadScope(const AudioThreadScope&) = delete;
    AudioThreadScope& operator=(const AudioThreadScope&) = delete;
};

[[nodiscard]] constexpr bool is_audio_thread() noexcept
{
    return false;
}

namespace detail {
constexpr void check_audio_thread(Violation) noexcept {}
} // namespace detail

#endif // PUN_RT_GUARD_ENABLED

} // namespace pun::engine
