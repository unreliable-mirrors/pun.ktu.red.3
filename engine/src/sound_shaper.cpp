// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/sound_shaper.hpp>

#include <algorithm>
#include <mutex>
#include <utility>

namespace pun::engine {

SoundShaper::SoundShaper(const SincTable& table, Done done, const SoundShaperSettings& settings, WorkerPool* workers)
    : table_(table), done_(std::move(done)), settings_(settings), workers_(settings.background ? workers : nullptr)
{
    if (workers_ != nullptr) {
        workers_->add([this] { return render_one(); });
    } else if (settings_.background) {
        thread_ = std::jthread([this](std::stop_token stop) { run(stop); });
    }
}

SoundShaper::~SoundShaper()
{
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    if (thread_.joinable()) {
        thread_.request_stop(); // wakes the wait in run() through its stop_callback
        thread_.join();
    }
}

void SoundShaper::request(Job job)
{
    {
        std::lock_guard lock(mutex_);
        ++stats_.requests;
        if (has_pending_) {
            ++stats_.coalesced;
            has_pending_ = false;
        }
        if (rendering_ && rendering_job_.same(job)) {
            return; // already on its way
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

void SoundShaper::cancel()
{
    Job dropped; // freed outside the lock
    {
        std::lock_guard lock(mutex_);
        if (!has_pending_) {
            return;
        }
        ++stats_.coalesced;
        has_pending_ = false;
        dropped = std::exchange(pending_, Job{});
    }
    idle_cv_.notify_all();
}

bool SoundShaper::render_next()
{
    return render_one();
}

bool SoundShaper::render_one()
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
    }

    const auto t0 = std::chrono::steady_clock::now();
    std::shared_ptr<const Sample> rendered;
    try {
        rendered = render_shape(*job.source, job.shape, table_);
    } catch (...) {
        rendered = nullptr; // e.g. out of memory: the setting stays unrendered
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

    bool stopping = false;
    {
        std::lock_guard lock(mutex_);
        stopping = stopping_;
        if (rendered != nullptr) {
            ++stats_.renders;
            stats_.last_render_seconds = seconds;
            stats_.max_render_seconds = std::max(stats_.max_render_seconds, seconds);
        }
    }
    if (rendered != nullptr && !stopping) {
        done_(job, std::move(rendered));
    }
    {
        std::lock_guard lock(mutex_);
        rendering_ = false;
        rendering_job_ = Job{};
    }
    idle_cv_.notify_all();
    return true;
}

bool SoundShaper::wait_until_idle(std::chrono::milliseconds timeout)
{
    std::unique_lock lock(mutex_);
    if (!settings_.background) {
        return !has_pending_ && !rendering_;
    }
    return idle_cv_.wait_for(lock, timeout, [this] { return !has_pending_ && !rendering_; });
}

SoundShaper::Stats SoundShaper::stats() const
{
    std::lock_guard lock(mutex_);
    Stats s = stats_;
    s.pending = has_pending_;
    s.rendering = rendering_;
    return s;
}

void SoundShaper::run(std::stop_token stop)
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
