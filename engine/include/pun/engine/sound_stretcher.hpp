// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Renders a sound's kept-pitch copy off the audio thread (issue #188, ADR
// 0209, 0213): BARS with KEEP PITCH plays the trim S..E time-stretched to
// the bars' length at the song's tempo, its pitch unchanged.
//
// One job slot, like the SoundShaper (sound_shaper.hpp), but a stretch takes
// far longer than a varispeed render (40-50x real time, ADR 0213), so a
// newer job does not wait for the one in progress: request() cancels the
// render in progress (the stretcher stops within about 10 ms) unless it
// is the same job, and replaces the waiting one. A burst of changes (a
// tempo dragged, S moved) ends with exactly the last one rendered.
//
// The job's sound is the source's frames [shape.start, shape.end) stretched
// along TimeMap::to_length(end - start, shape.frames): exactly as many
// frames as the varispeed render of the same setting (resample()'s count),
// so a source frame lands at the same output frame in both (loops, slices
// and playheads map the same way). The finished copy goes to `done`, on the
// thread that rendered it, outside the stretcher's lock.
//
// Threads:
//   - control thread (and the shaper's and engine's callbacks): request(),
//     cancel(), stats(), progress();
//   - a WorkerPool's thread, the stretcher's own thread (background), or the
//     caller of render_next() (not background: tests, offline renders):
//     renders.
// Never the audio thread.

#include <pun/engine/mutex.hpp>
#include <pun/engine/sample.hpp>
#include <pun/engine/sound_shape.hpp>
#include <pun/engine/sound_shaper.hpp>
#include <pun/engine/time_stretch.hpp>
#include <pun/engine/worker_pool.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <stop_token>
#include <thread>

namespace pun::engine {

// Off the audio thread (allocates). The time map of `shape`'s stretched
// copy, over a trim of `trim_frames` (shape.end - shape.start): uniform,
// TimeMap::to_length(trim_frames, shape.frames); or, warped (issue #190,
// ShapeReadout::warp), a point per marker in use, at shaped_frame() (S ->
// 0, the markers at their beats, E -> shape.frames).
[[nodiscard]] TimeMap stretch_map(const ShapeReadout& shape, std::int64_t trim_frames);

// Off the audio thread (allocates). The stretched copy of `shape` (a
// readout with stretch set, or any trim and speed): the source's frames
// [shape.start, shape.end) stretched to shape.frames frames along
// stretch_map() (warped by its markers, if any). nullptr if `cancelled`
// returns true (checked every chunk).
[[nodiscard]] std::shared_ptr<const Sample> render_stretched_shape(
    const Sample& source, const ShapeReadout& shape, const StretchSettings& settings = {},
    const std::function<bool()>& cancelled = {}, const std::function<void(double)>& progress = {});

class SoundStretcher {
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
        std::uint64_t renders = 0;         // finished and handed to done
        std::uint64_t coalesced = 0;       // replaced or cancelled before rendering
        std::uint64_t cancelled = 0;       // stopped while rendering (a newer job, cancel())
        double last_render_seconds = 0.0;  // wall time of the last finished render
        double max_render_seconds = 0.0;
        bool pending = false;              // a job waits
        bool rendering = false;            // a render is in progress
        double progress = 0.0;             // of the render in progress, 0 to 1
    };

    using Done = std::function<void(const Job& job, std::shared_ptr<const Sample> rendered)>;

    // `done` must not throw. With `workers` and settings.background, it
    // renders on the pool's threads: the pool must be started after and
    // stopped before the stretcher goes.
    explicit SoundStretcher(Done done, const SoundShaperSettings& settings = {}, WorkerPool* workers = nullptr,
                            const StretchSettings& stretch = {});
    ~SoundStretcher(); // stops; a render in progress is cancelled and joined (its result dropped)

    SoundStretcher(const SoundStretcher&) = delete;
    SoundStretcher& operator=(const SoundStretcher&) = delete;

    // Control thread. Render `job` next, replacing a waiting one and
    // cancelling the render in progress, unless that is the same job (then
    // nothing more is needed: the waiting one, if any, is dropped).
    void request(Job job);
    // Control thread. Drops the waiting job and cancels the render in
    // progress, if any.
    void cancel();

    // Only when not background: renders the waiting job on this thread and
    // calls done (unless cancelled meanwhile); false if there was none.
    bool render_next();
    // Control thread: waits until nothing waits or renders (or `timeout`);
    // true if idle.
    bool wait_until_idle(std::chrono::milliseconds timeout);

    [[nodiscard]] Stats stats() const;

private:
    bool render_one();
    void run(std::stop_token stop);

    Done done_;
    SoundShaperSettings settings_;
    StretchSettings stretch_;

    mutable Mutex mutex_; // guards everything below except the thread
    Job pending_;
    bool has_pending_ = false;
    Job rendering_job_;
    bool rendering_ = false;
    bool stopping_ = false;
    // The render in progress: stop it (read by the stretcher every chunk),
    // and how far it is.
    std::atomic<bool> cancel_{false};
    std::atomic<double> progress_{0.0};
    Stats stats_;
    std::condition_variable_any wake_cv_;
    std::condition_variable_any idle_cv_;
    WorkerPool* workers_ = nullptr;
    std::jthread thread_; // last: starts after everything above exists, stops first
};

} // namespace pun::engine
