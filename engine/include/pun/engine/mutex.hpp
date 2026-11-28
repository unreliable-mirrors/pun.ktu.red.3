// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The engine's lock wrapper (ADR 0003, issue #2). Engine code locks through
// this type, never std::mutex directly, so that debug builds can report a
// lock taken on a thread marked as the audio thread (see
// audio_thread_guard.hpp). Satisfies Lockable, so std::lock_guard,
// std::unique_lock, std::scoped_lock and std::condition_variable_any work.
// In release builds it is a plain std::mutex with inline forwarding.

#include <pun/engine/audio_thread_guard.hpp>

#include <mutex>

namespace pun::engine {

class Mutex {
public:
    Mutex() = default;
    Mutex(const Mutex&) = delete;
    Mutex& operator=(const Mutex&) = delete;

    void lock()
    {
        detail::check_audio_thread(Violation::lock);
        mutex_.lock();
    }

    [[nodiscard]] bool try_lock()
    {
        detail::check_audio_thread(Violation::lock);
        return mutex_.try_lock();
    }

    void unlock() { mutex_.unlock(); }

private:
    std::mutex mutex_;
};

} // namespace pun::engine
