// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The housekeeping thread (ADR 0003, issue #2): frees what the audio thread
// has released. Owned per engine instance (ADR 0007: no process-wide worker).
//
// Runs `task` every `period`, or sooner after wake(). On destruction it stops,
// runs `task` one final time on its own thread, and joins. The task runs only
// on this thread, never concurrently with itself, and must not throw.

#include <pun/engine/mutex.hpp>

#include <chrono>
#include <condition_variable>
#include <functional>
#include <stop_token>
#include <thread>

namespace pun::engine {

class HousekeepingThread {
public:
    using Task = std::function<void()>;

    explicit HousekeepingThread(Task task, std::chrono::milliseconds period = std::chrono::milliseconds{5});
    ~HousekeepingThread();

    HousekeepingThread(const HousekeepingThread&) = delete;
    HousekeepingThread& operator=(const HousekeepingThread&) = delete;

    // Runs the task soon. Takes a lock: call from the control thread, never
    // from the audio thread (which relies on the period instead).
    void wake();

    [[nodiscard]] std::thread::id id() const noexcept { return thread_.get_id(); }

private:
    void run(std::stop_token stop);

    Task task_;
    std::chrono::milliseconds period_;
    Mutex mutex_;
    std::condition_variable_any wake_cv_;
    bool wake_requested_ = false;
    std::jthread thread_; // last: starts after everything above exists, stops first
};

} // namespace pun::engine
