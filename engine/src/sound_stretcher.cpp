// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/sound_stretcher.hpp>

#include <algorithm>
#include <mutex>
#include <span>
#include <utility>
#include <vector>

namespace pun::engine {

TimeMap stretch_map(const ShapeReadout& shape, std::int64_t trim_frames)
{
    const std::int64_t frames = std::max<std::int64_t>(1, shape.frames);
    trim_frames = std::max<std::int64_t>(1, trim_frames);
    if (!shape.warped() || !(shape.beats > 0.0) || trim_frames != shape.end - shape.start) {
        return TimeMap::to_length(trim_frames, frames);
    }
    // Warp (issue #190): S -> 0, each marker -> its beat, E -> the bars' end.
    std::vector<TimeMapPoint> points;
    points.reserve(shape.warp.count + 2);
    points.push_back({0.0, 0.0});
    for (const WarpMarker& m : shape.warp.markers()) {
        points.push_back({static_cast<double>(m.source - shape.start), shaped_frame(shape, static_cast<double>(m.source))});
    }
    points.push_back({static_cast<double>(trim_frames), static_cast<double>(frames)});
    return TimeMap(std::move(points));
}

std::shared_ptr<const Sample> render_stretched_shape(const Sample& source, const ShapeReadout& shape,
                                                     const StretchSettings& settings,
                                                     const std::function<bool()>& cancelled,
                                                     const std::function<void(double)>& progress)
{
    const std::int64_t frames = source.frames();
    const std::int64_t start = std::clamp<std::int64_t>(shape.start, 0, frames - 1);
    const std::int64_t end = std::clamp<std::int64_t>(shape.end, start + 1, frames);
    const TimeMap map = stretch_map(shape, end - start);
    if (start == 0 && end == frames) {
        return render_time_stretched(source, map, settings, cancelled, progress);
    }
    // The trim S..E as a sample of its own: the stretcher reads a whole source.
    std::span<const float> channels[Sample::max_channels];
    for (std::uint32_t c = 0; c < source.channel_count(); ++c) {
        channels[c] = std::span<const float>(source.channel(c) + start, static_cast<std::size_t>(end - start));
    }
    const Sample trim(source.sample_rate(), std::span<const std::span<const float>>(channels, source.channel_count()));
    return render_time_stretched(trim, map, settings, cancelled, progress);
}

SoundStretcher::SoundStretcher(Done done, const SoundShaperSettings& settings, WorkerPool* workers,
                               const StretchSettings& stretch)
    : done_(std::move(done)), settings_(settings), stretch_(stretch),
      workers_(settings.background ? workers : nullptr)
{
    if (workers_ != nullptr) {
        workers_->add([this] { return render_one(); });
    } else if (settings_.background) {
        thread_ = std::jthread([this](std::stop_token stop) { run(stop); });
    }
}

SoundStretcher::~SoundStretcher()
{
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    cancel_.store(true, std::memory_order_relaxed); // a render in progress stops within a chunk
    if (thread_.joinable()) {
        thread_.request_stop(); // wakes the wait in run() through its stop_callback
        thread_.join();
    }
}

void SoundStretcher::request(Job job)
{
    {
        std::lock_guard lock(mutex_);
        ++stats_.requests;
        if (has_pending_) {
            ++stats_.coalesced;
            has_pending_ = false;
        }
        const bool cancelling = cancel_.load(std::memory_order_relaxed);
        if (rendering_ && !cancelling && rendering_job_.same(job)) {
            return; // already on its way
        }
        if (rendering_) {
            cancel_.store(true, std::memory_order_relaxed); // a newer change: the older render stops
        }
        pending_ = std::move(job);
        has_pending_ = true;
    }
    if (workers_ != nullptr) {
        workers_->wake();
    } else {
        wake_cv_.notify_one();
    }
}

void SoundStretcher::cancel()
{
    Job dropped; // freed outside the lock
    {
        std::lock_guard lock(mutex_);
        if (has_pending_) {
            ++stats_.coalesced;
            has_pending_ = false;
            dropped = std::exchange(pending_, Job{});
        }
        if (rendering_) {
            cancel_.store(true, std::memory_order_relaxed);
        }
    }
    idle_cv_.notify_all();
}

bool SoundStretcher::render_next()
{
    return render_one();
}

bool SoundStretcher::render_one()
{
    Job job;
    {
        std::lock_guard lock(mutex_);
        if (!has_pending_ || stopping_) {
            return false;
        }
        job = std::exchange(pending_, Job{});
        has_pending_ = false;
        rendering_job_ = job;
        rendering_ = true;
        cancel_.store(false, std::memory_order_relaxed);
        progress_.store(0.0, std::memory_order_relaxed);
    }

    const auto t0 = std::chrono::steady_clock::now();
    std::shared_ptr<const Sample> rendered;
    try {
        rendered = render_stretched_shape(
            *job.source, job.shape, stretch_, [this] { return cancel_.load(std::memory_order_relaxed); },
            [this](double p) { progress_.store(p, std::memory_order_relaxed); });
    } catch (...) {
        rendered = nullptr; // e.g. out of memory: the sound stays tape-style
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

    bool deliver = false;
    {
        std::lock_guard lock(mutex_);
        const bool cancelled = cancel_.load(std::memory_order_relaxed);
        if (rendered != nullptr && !cancelled && !stopping_) {
            ++stats_.renders;
            stats_.last_render_seconds = seconds;
            stats_.max_render_seconds = std::max(stats_.max_render_seconds, seconds);
            deliver = true;
        } else if (cancelled) {
            ++stats_.cancelled;
        }
    }
    if (deliver) {
        done_(job, std::move(rendered));
    }
    rendered = nullptr; // a cancelled render's copy, freed outside the lock
    {
        std::lock_guard lock(mutex_);
        rendering_ = false;
        rendering_job_ = Job{};
        progress_.store(0.0, std::memory_order_relaxed);
    }
    idle_cv_.notify_all();
    return true;
}

bool SoundStretcher::wait_until_idle(std::chrono::milliseconds timeout)
{
    std::unique_lock lock(mutex_);
    if (!settings_.background) {
        return !has_pending_ && !rendering_;
    }
    return idle_cv_.wait_for(lock, timeout, [this] { return !has_pending_ && !rendering_; });
}

SoundStretcher::Stats SoundStretcher::stats() const
{
    std::lock_guard lock(mutex_);
    Stats s = stats_;
    s.pending = has_pending_;
    s.rendering = rendering_;
    s.progress = rendering_ ? progress_.load(std::memory_order_relaxed) : 0.0;
    return s;
}

void SoundStretcher::run(std::stop_token stop)
{
    while (!stop.stop_requested()) {
        if (render_one()) {
            continue;
        }
        std::unique_lock lock(mutex_);
        wake_cv_.wait(lock, stop, [this] { return has_pending_; });
    }
}

} // namespace pun::engine
