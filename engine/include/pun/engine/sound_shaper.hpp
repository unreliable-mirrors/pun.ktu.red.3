// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Renders shaped sounds off the audio thread (issue #11): one job slot,
// one render at a time, coalescing.
//
// A setting changes many times while it is dragged, so a job is not
// queued: request() replaces the job waiting to be rendered (the replaced
// one is counted as coalesced and never rendered). The render in progress
// is not interrupted; when it finishes, the waiting job (the latest setting)
// is rendered next. So a burst of requests ends with exactly the last one
// rendered, and the renderer is never more than one render behind.
//
// The finished sound is handed to the `done` callback, on the thread that
// rendered it, outside the shaper's lock. The Engine publishes it by
// snapshot swap from there (engine.hpp).
//
// Threads:
//   - control thread (and the done callback): request(), cancel(), stats;
//   - the shaper's own thread (background), or the caller of render_next()
//     (not background: tests, offline renders): renders.
// It never runs on the audio thread. A render of a 30 s stereo sound takes
// tens of milliseconds (ADR 0033), so it has a thread of its own rather than
// the housekeeping thread, which must keep freeing every few milliseconds
// (as for the pitch cache, ADR 0030).

#include <pun/engine/mutex.hpp>
#include <pun/engine/resampler.hpp>
#include <pun/engine/sample.hpp>
#include <pun/engine/sound_shape.hpp>
#include <pun/engine/worker_pool.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <stop_token>
#include <thread>

namespace pun::engine {

struct SoundShaperSettings {
    // Render on the shaper's own thread. false: nothing is rendered until
    // the caller calls render_next() (deterministic tests).
    bool background = true;
};

class SoundShaper {
public:
    struct Job {
        std::shared_ptr<const Sample> source;
        ShapeReadout shape;

        [[nodiscard]] bool same(const Job& other) const noexcept
        {
            return source == other.source && shape.same_render(other.shape);
        }
    };

    struct Stats {
        std::uint64_t requests = 0;        // jobs given to request()
        std::uint64_t renders = 0;         // rendered and handed to done
        std::uint64_t coalesced = 0;       // replaced or cancelled before rendering
        double last_render_seconds = 0.0;  // wall time of the last render
        double max_render_seconds = 0.0;
        bool pending = false;              // a job waits
        bool rendering = false;            // a render is in progress
    };

    using Done = std::function<void(const Job& job, std::shared_ptr<const Sample> rendered)>;

    // `table` must outlive the shaper. `done` must not throw.
    // With `workers` (issue #29) and settings.background, it renders on the
    // pool's threads instead of its own: the pool must be started after and
    // stopped before the shaper goes.
    SoundShaper(const SincTable& table, Done done, const SoundShaperSettings& settings = {},
                WorkerPool* workers = nullptr);
    ~SoundShaper(); // stops and joins; a render in progress finishes first (its result is dropped)

    SoundShaper(const SoundShaper&) = delete;
    SoundShaper& operator=(const SoundShaper&) = delete;

    // Control thread. Render `job` next, replacing a waiting one. If it is
    // the job being rendered right now, nothing more is needed: the waiting
    // job (if any) is cancelled instead.
    void request(Job job);
    // Control thread. Drops the waiting job, if any.
    void cancel();

    // Only when not background: renders the waiting job on this thread and
    // calls done; false if there was none.
    bool render_next();
    // Control thread: waits until nothing waits or renders (or `timeout`);
    // true if idle.
    bool wait_until_idle(std::chrono::milliseconds timeout);

    [[nodiscard]] Stats stats() const;

private:
    bool render_one();
    void run(std::stop_token stop);

    const SincTable& table_;
    Done done_;
    SoundShaperSettings settings_;

    mutable Mutex mutex_; // guards everything below except the thread
    Job pending_;
    bool has_pending_ = false;
    Job rendering_job_;
    bool rendering_ = false;
    bool stopping_ = false;
    Stats stats_;
    std::condition_variable_any wake_cv_;
    std::condition_variable_any idle_cv_;
    WorkerPool* workers_ = nullptr;
    std::jthread thread_; // last: starts after everything above exists, stops first
};

} // namespace pun::engine
