// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/housekeeping_thread.hpp>

#include <mutex>
#include <utility>

namespace pun::engine {

HousekeepingThread::HousekeepingThread(Task task, std::chrono::milliseconds period)
    : task_(std::move(task)), period_(period), thread_([this](std::stop_token stop) { run(stop); })
{
}

HousekeepingThread::~HousekeepingThread()
{
    thread_.request_stop(); // wakes the wait below through its stop_callback
    thread_.join();
}

void HousekeepingThread::wake()
{
    {
        std::lock_guard lock(mutex_);
        wake_requested_ = true;
    }
    wake_cv_.notify_one();
}

void HousekeepingThread::run(std::stop_token stop)
{
    while (!stop.stop_requested()) {
        task_();
        std::unique_lock lock(mutex_);
        wake_cv_.wait_for(lock, stop, period_, [this] { return wake_requested_; });
        wake_requested_ = false;
    }
    task_(); // final pass: free whatever was released before the stop
}

} // namespace pun::engine
