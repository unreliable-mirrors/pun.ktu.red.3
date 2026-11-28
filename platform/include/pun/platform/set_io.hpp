// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The set file's thread (issue #140, ADR 0166): saving and opening sets
// runs here, never on the message thread or the audio thread.
//
// - write(): a captured SetState (the control thread captured it; its
//   samples are shared, so the copy is cheap) is written with
//   SetFile::write (atomic: `.tmp`, then a rename).
// - read(): SetFile::read reads, checks and decodes a set; the current set
//   is untouched meanwhile.
// - Jobs run one at a time in the order asked. take_done() hands back the
//   finished ones (the message thread polls it, or `wake` tells it).
// - The destructor finishes the jobs already asked for (a save in flight
//   completes before the app quits), then joins.
//
// SAVE AS and OPEN RECENT (#141) and autosave (#142) reuse it; run() takes
// any other file job (the recovery files, #142), in the same order.

#include <pun/platform/set_file.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace pun::platform {

class SetIo {
public:
    enum class Kind : std::uint8_t { write, read, task };

    struct Done {
        std::uint64_t ticket = 0;
        Kind kind = Kind::write;
        std::filesystem::path path;
        SetWriteResult written; // a write's or a task's result
        SetReadResult read;     // a read's result
        double ms = 0.0;        // how long the job took on the thread
    };

    // `wake` (may be empty) is called on the set thread after each job.
    explicit SetIo(std::function<void()> wake = {});
    ~SetIo();

    SetIo(const SetIo&) = delete;
    SetIo& operator=(const SetIo&) = delete;

    // Any thread but the audio thread. The job's ticket (from 1).
    std::uint64_t write(std::filesystem::path path, engine::SetState state);
    std::uint64_t read(std::filesystem::path path);
    // Another job, in order with the others; its result goes in `written`.
    // The function (and what it holds) is destroyed on the set thread.
    std::uint64_t run(std::function<SetWriteResult()> task);

    // The jobs finished since the last call, in order.
    [[nodiscard]] std::vector<Done> take_done();
    // Jobs asked for and not yet taken back with take_done().
    [[nodiscard]] std::size_t outstanding() const;
    // Tests: waits until every job asked for has finished (not taken) and
    // its `wake` has returned (issue #156: a test that counted the wakes
    // right after it could miss the last one).
    bool wait_idle(std::chrono::milliseconds timeout) const;

private:
    struct Job {
        std::uint64_t ticket = 0;
        Kind kind = Kind::write;
        std::filesystem::path path;
        engine::SetState state;
        std::function<SetWriteResult()> task;
    };
    void run();

    std::function<void()> wake_;
    mutable std::mutex mutex_;
    mutable std::condition_variable changed_;
    std::deque<Job> jobs_;
    std::vector<Done> done_;
    std::uint64_t next_ticket_ = 1;
    std::size_t running_ = 0;
    std::size_t waking_ = 0; // finished jobs whose wake hasn't returned yet
    bool stopping_ = false;
    std::thread thread_;
};

} // namespace pun::platform
