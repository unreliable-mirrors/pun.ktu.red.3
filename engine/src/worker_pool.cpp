// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/worker_pool.hpp>

#include <algorithm>
#include <cassert>
#include <mutex>
#include <utility>

namespace pun::engine {

WorkerPool::WorkerPool(std::size_t threads, std::chrono::milliseconds idle_poll)
    : thread_count_(std::max<std::size_t>(threads, 1)), idle_poll_(std::max(idle_poll, std::chrono::milliseconds{1}))
{
}

WorkerPool::~WorkerPool()
{
    stop();
}

void WorkerPool::add(Step step)
{
    assert(threads_.empty() && "WorkerPool::add after start()");
    auto client = std::make_unique<Client>();
    client->step = std::move(step);
    clients_.push_back(std::move(client));
}

void WorkerPool::start()
{
    if (!threads_.empty()) {
        return;
    }
    threads_.reserve(thread_count_);
    for (std::size_t i = 0; i < thread_count_; ++i) {
        threads_.emplace_back([this, i](std::stop_token stop) { run(stop, i); });
    }
}

void WorkerPool::stop()
{
    for (std::jthread& t : threads_) {
        t.request_stop(); // wakes the wait in run() through its stop_callback
    }
    for (std::jthread& t : threads_) {
        if (t.joinable()) {
            t.join();
        }
    }
}

void WorkerPool::wake()
{
    {
        std::lock_guard lock(mutex_);
        wake_ = true;
    }
    wake_cv_.notify_all();
}

void WorkerPool::run(std::stop_token stop, std::size_t index)
{
    const std::size_t n = clients_.size();
    // Threads start spread over the clients.
    std::size_t next = n == 0 ? 0 : (index * n) / thread_count_;
    while (!stop.stop_requested()) {
        bool worked = false;
        for (std::size_t k = 0; k < n && !stop.stop_requested(); ++k) {
            Client& c = *clients_[next];
            next = (next + 1) % n;
            if (c.busy.exchange(true, std::memory_order_acquire)) {
                continue; // another thread runs it
            }
            bool did = false;
            try {
                did = c.step();
            } catch (...) {
                did = false; // e.g. out of memory: try again later
            }
            c.busy.store(false, std::memory_order_release);
            worked = worked || did;
        }
        if (!worked) {
            std::unique_lock lock(mutex_);
            wake_cv_.wait_for(lock, stop, idle_poll_, [this] { return wake_; });
            wake_ = false;
        }
    }
}

} // namespace pun::engine
