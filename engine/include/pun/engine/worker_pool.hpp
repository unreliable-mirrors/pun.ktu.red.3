// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// A few background threads shared by many jobs (issue #29, ADR 0058).
//
// Every track has its own sound shapers, key analysers and pitch caches (two
// of each: A and B), but not threads of their own: 16 tracks would mean 96
// threads. Instead each of them is a client of a WorkerPool: a `step`
// function that does one unit of work (one render, one analysis, one key)
// and returns whether it did anything. The pool's threads go round the
// clients, each starting where it left off, so every client gets a turn
// between two units of another's; a client is run by at most one thread at a
// time. When a round finds nothing to do the threads sleep until wake() or
// `idle_poll` (the pitch caches poll for keys played on the audio thread,
// which may not notify).
//
// Lifetime: add() every client before start(); stop() (or the destructor)
// joins the threads, after which no step runs, so clients may then be
// destroyed. A step must not throw and must not call add(), start() or
// stop(). Never used on the audio thread.

#include <pun/engine/mutex.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <memory>
#include <stop_token>
#include <thread>
#include <vector>

namespace pun::engine {

class WorkerPool {
public:
    using Step = std::function<bool()>;

    WorkerPool(std::size_t threads, std::chrono::milliseconds idle_poll);
    ~WorkerPool(); // stop()

    WorkerPool(const WorkerPool&) = delete;
    WorkerPool& operator=(const WorkerPool&) = delete;

    // Before start() only.
    void add(Step step);
    void start();
    // Joins the threads (a step in progress finishes first). Idempotent.
    void stop();
    // Any thread but the audio thread: work may be waiting.
    void wake();

    [[nodiscard]] std::size_t thread_count() const noexcept { return thread_count_; }
    [[nodiscard]] std::size_t client_count() const noexcept { return clients_.size(); }

private:
    struct Client {
        Step step;
        std::atomic<bool> busy{false};
    };
    void run(std::stop_token stop, std::size_t index);

    std::size_t thread_count_;
    std::chrono::milliseconds idle_poll_;
    std::vector<std::unique_ptr<Client>> clients_; // fixed once started
    Mutex mutex_;
    bool wake_ = false; // guarded by mutex_
    std::condition_variable_any wake_cv_;
    std::vector<std::jthread> threads_;
};

} // namespace pun::engine
