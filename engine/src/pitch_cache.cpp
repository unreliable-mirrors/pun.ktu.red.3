#include <pun/engine/pitch_cache.hpp>

#include <bit>
#include <chrono>
#include <cstdlib>
#include <mutex>
#include <utility>

namespace pun::engine {

namespace {

std::size_t bytes_of(const Sample& s) noexcept
{
    return static_cast<std::size_t>(s.frames()) * s.channel_count() * sizeof(float);
}

} // namespace

PitchCache::PitchCache(const PitchCacheSettings& settings, WorkerPool* workers)
    : settings_(settings), exchange_(settings.retire_capacity), workers_(settings.background ? workers : nullptr)
{
    if (workers_ != nullptr) {
        workers_->add([this] {
            if (stopping_.load(std::memory_order_relaxed)) {
                return false;
            }
            try {
                return render_next_impl();
            } catch (...) {
                return false; // e.g. out of memory: try again after a pause
            }
        });
    } else if (settings_.background) {
        thread_ = std::jthread([this](std::stop_token stop) { run(stop); });
    }
}

PitchCache::~PitchCache()
{
    stopping_.store(true, std::memory_order_relaxed); // cancels a render in progress within a chunk
    if (thread_.joinable()) {
        thread_.request_stop(); // wakes the wait in run() through its stop_callback
        thread_.join();
    }
}

void PitchCache::set_sound(std::shared_ptr<const Sample> sample, std::uint8_t root_key, double fine_tune_cents)
{
    {
        std::lock_guard lock(mutex_);
        if (current_.generation != 0 && current_.source == sample && current_.root_key == root_key &&
            current_.fine_tune_cents == fine_tune_cents) {
            return;
        }
        current_.source = std::move(sample);
        current_.root_key = root_key & 127;
        current_.fine_tune_cents = fine_tune_cents;
        current_.generation = next_generation_++;
        live_generation_.store(current_.generation, std::memory_order_relaxed);
        order_.clear();
        publish_locked();
        wake_ = true;
    }
    notify();
}

void PitchCache::notify()
{
    if (workers_ != nullptr) {
        workers_->wake();
    } else {
        wake_cv_.notify_one();
    }
}

void PitchCache::request_keys(std::span<const std::uint8_t> notes)
{
    {
        std::lock_guard lock(mutex_);
        requested_.assign(notes.begin(), notes.end());
        wake_ = true;
    }
    notify();
}

bool PitchCache::needs(int note) const noexcept
{
    if (note < 0 || note > 127 || current_.source == nullptr) {
        return false;
    }
    if (note == current_.root_key && current_.fine_tune_cents == 0.0) {
        return false; // the root plays the sound as is
    }
    const PitchSet::Entry& e = current_.keys[static_cast<std::size_t>(note)];
    return e.sample == nullptr || e.generation != current_.generation;
}

bool PitchCache::next_job(Job& job)
{
    for (std::size_t w = 0; w < 2; ++w) {
        std::uint64_t bits = played_[w].exchange(0, std::memory_order_relaxed);
        while (bits != 0) {
            const int bit = std::countr_zero(bits);
            bits &= bits - 1;
            played_pending_[w * 64 + static_cast<std::size_t>(bit)] = true;
        }
    }
    if (current_.source == nullptr) {
        return false;
    }
    const int root = current_.root_key;
    int chosen = -1;
    // 1. Keys being played, nearest the root first.
    for (int n = 0; n < 128; ++n) {
        if (!played_pending_[static_cast<std::size_t>(n)]) {
            continue;
        }
        if (!needs(n)) {
            played_pending_[static_cast<std::size_t>(n)] = false;
            continue;
        }
        if (chosen < 0 || std::abs(n - root) < std::abs(chosen - root)) {
            chosen = n;
        }
    }
    // 2. Requested keys, in order.
    for (std::size_t i = 0; chosen < 0 && i < requested_.size(); ++i) {
        if (needs(requested_[i])) {
            chosen = requested_[i];
        }
    }
    // 3. Outward from the root.
    for (int d = 0; chosen < 0 && d <= settings_.range_semitones; ++d) {
        if (needs(root + d)) {
            chosen = root + d;
        } else if (d > 0 && needs(root - d)) {
            chosen = root - d;
        }
    }
    if (chosen < 0) {
        return false;
    }
    job.note = static_cast<std::uint8_t>(chosen);
    job.generation = current_.generation;
    job.source = current_.source;
    job.semitones = static_cast<double>(chosen - root) + current_.fine_tune_cents / 100.0;
    return true;
}

bool PitchCache::has_stale_locked() const noexcept
{
    for (const PitchSet::Entry& e : current_.keys) {
        if (e.sample != nullptr && e.generation != current_.generation) {
            return true;
        }
    }
    return false;
}

bool PitchCache::drop_stale_locked()
{
    if (!has_stale_locked()) {
        return false;
    }
    for (PitchSet::Entry& e : current_.keys) {
        if (e.generation != current_.generation) {
            e = {};
        }
    }
    publish_locked();
    return true;
}

void PitchCache::publish_locked()
{
    stats_.cached_keys = 0;
    stats_.stale_keys = 0;
    stats_.cached_bytes = 0;
    for (const PitchSet::Entry& e : current_.keys) {
        if (e.sample == nullptr) {
            continue;
        }
        ++(e.generation == current_.generation ? stats_.cached_keys : stats_.stale_keys);
        stats_.cached_bytes += bytes_of(*e.sample);
    }
    exchange_.publish(std::make_unique<const PitchSet>(current_));
}

bool PitchCache::render_next()
{
    return render_next_impl();
}

bool PitchCache::render_next_impl()
{
    std::lock_guard render_lock(render_mutex_);
    Job job;
    {
        std::lock_guard lock(mutex_);
        if (!next_job(job)) {
            return drop_stale_locked();
        }
        rendering_ = true;
    }

    const auto t0 = std::chrono::steady_clock::now();
    std::shared_ptr<const Sample> copy;
    try {
        copy = render_pitch_shifted(*job.source, job.semitones, settings_.render, [this, &job] {
            return stopping_.load(std::memory_order_relaxed) ||
                   live_generation_.load(std::memory_order_relaxed) != job.generation;
        });
    } catch (...) {
        std::lock_guard lock(mutex_);
        rendering_ = false;
        throw;
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

    std::lock_guard lock(mutex_);
    rendering_ = false;
    if (copy == nullptr || job.generation != current_.generation) {
        ++stats_.renders_cancelled;
        return true; // the sound changed: the next call renders for the new one
    }
    current_.keys[job.note] = PitchSet::Entry{std::move(copy), job.generation};
    played_pending_[job.note] = false;
    order_.push_back(job.note);
    ++stats_.keys_rendered;
    stats_.last_render_seconds = seconds;
    stats_.total_render_seconds += seconds;
    publish_locked();
    return true;
}

std::size_t PitchCache::pending_keys() const
{
    std::lock_guard lock(mutex_);
    if (current_.source == nullptr) {
        return 0;
    }
    std::array<bool, 128> want{};
    for (std::size_t w = 0; w < 2; ++w) {
        const std::uint64_t bits = played_[w].load(std::memory_order_relaxed);
        for (std::size_t b = 0; b < 64; ++b) {
            if (((bits >> b) & 1u) != 0 || played_pending_[w * 64 + b]) {
                want[w * 64 + b] = true;
            }
        }
    }
    for (const std::uint8_t n : requested_) {
        want[n & 127] = true;
    }
    const int root = current_.root_key;
    for (int d = -settings_.range_semitones; d <= settings_.range_semitones; ++d) {
        if (root + d >= 0 && root + d <= 127) {
            want[static_cast<std::size_t>(root + d)] = true;
        }
    }
    std::size_t n = 0;
    for (int k = 0; k < 128; ++k) {
        n += want[static_cast<std::size_t>(k)] && needs(k) ? 1 : 0;
    }
    return n;
}

std::size_t PitchCache::render_all()
{
    const std::uint64_t before = stats().keys_rendered;
    while (render_next()) {
    }
    return static_cast<std::size_t>(stats().keys_rendered - before);
}

bool PitchCache::wait_until_idle(std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (true) {
        {
            std::lock_guard lock(mutex_);
            Job job;
            if (!rendering_ && !next_job(job) && !has_stale_locked()) {
                return true;
            }
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

void PitchCache::run(std::stop_token stop)
{
    while (!stop.stop_requested()) {
        bool worked = false;
        try {
            worked = render_next_impl();
        } catch (...) {
            worked = false; // e.g. out of memory: try again after a pause
        }
        if (!worked) {
            std::unique_lock lock(mutex_);
            wake_cv_.wait_for(lock, stop, settings_.idle_poll, [this] { return wake_; });
            wake_ = false;
        }
    }
}

PitchCache::Stats PitchCache::stats() const
{
    std::lock_guard lock(mutex_);
    return stats_;
}

std::shared_ptr<const Sample> PitchCache::copy(std::uint8_t note) const
{
    std::lock_guard lock(mutex_);
    const PitchSet::Entry& e = current_.keys[note & 127];
    return e.generation == current_.generation ? e.sample : nullptr;
}

std::vector<std::uint8_t> PitchCache::render_order() const
{
    std::lock_guard lock(mutex_);
    return order_;
}

} // namespace pun::engine
