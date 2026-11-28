// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Detects the key note of each new playable sound off the audio thread
// (issue #12, ADR 0024 step 4): one job slot, one analysis at a time,
// coalescing, like the SoundShaper (sound_shaper.hpp).
//
// request() replaces the job waiting to be analysed (counted as coalesced).
// The analysis in progress is not interrupted; when it finishes, the
// waiting job (the latest sound) is analysed next. A burst of trims or
// speed changes therefore ends with exactly the last sound analysed.
//
// The result goes to the `done` callback, on the thread that analysed it,
// outside the analyser's lock. The Engine applies it to the zone's root and
// republishes the snapshot from there (engine.hpp).
//
// Threads: control thread (and the shaper's done callback, which requests
// an analysis of each sound it publishes): request(), cancel(), stats. The
// analyser's own thread (background), or the caller of analyze_next() (not
// background: tests): analyses. Never the audio thread.

#include <pun/engine/mutex.hpp>
#include <pun/engine/pitch_detect.hpp>
#include <pun/engine/sample.hpp>
#include <pun/engine/worker_pool.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <stop_token>
#include <thread>

namespace pun::engine {

struct KeyAnalyzerSettings {
    // Analyse on the analyser's own thread. false: nothing is analysed
    // until the caller calls analyze_next() (deterministic tests).
    bool background = true;
    PitchDetectSettings detect;
};

class KeyAnalyzer {
public:
    struct Job {
        std::shared_ptr<const Sample> sound;  // the playable sound to analyse
        std::shared_ptr<const Sample> source; // what it was shaped from (the Engine's bookkeeping)
        double semitones = 0.0;               // its varispeed pitch change (ditto)
    };

    struct Stats {
        std::uint64_t requests = 0;
        std::uint64_t analyses = 0;  // finished and handed to done
        std::uint64_t coalesced = 0; // replaced or cancelled before analysis
        double last_seconds = 0.0;   // wall time of the last analysis
        double max_seconds = 0.0;
        bool pending = false;
        bool analyzing = false;
    };

    using Done = std::function<void(const Job& job, const PitchDetection& result)>;

    // `done` must not throw. With `workers` (issue #29) and
    // settings.background, it analyses on the pool's threads instead of its
    // own: the pool must be started after and stopped before the analyser goes.
    explicit KeyAnalyzer(Done done, const KeyAnalyzerSettings& settings = {}, WorkerPool* workers = nullptr);
    ~KeyAnalyzer(); // stops and joins; an analysis in progress finishes first (its result is dropped)

    KeyAnalyzer(const KeyAnalyzer&) = delete;
    KeyAnalyzer& operator=(const KeyAnalyzer&) = delete;

    void request(Job job);
    void cancel();

    // Only when not background: analyses the waiting job on this thread and
    // calls done; false if there was none.
    bool analyze_next() { return analyze_one(); }
    // Waits until nothing waits or is analysed (or `timeout`); true if idle.
    bool wait_until_idle(std::chrono::milliseconds timeout);

    [[nodiscard]] Stats stats() const;

private:
    bool analyze_one();
    void run(std::stop_token stop);

    Done done_;
    KeyAnalyzerSettings settings_;

    mutable Mutex mutex_; // guards everything below except the thread
    Job pending_;
    bool has_pending_ = false;
    bool analyzing_ = false;
    bool stopping_ = false;
    Stats stats_;
    std::condition_variable_any wake_cv_;
    std::condition_variable_any idle_cv_;
    WorkerPool* workers_ = nullptr;
    std::jthread thread_; // last: starts after everything above exists, stops first
};

} // namespace pun::engine
