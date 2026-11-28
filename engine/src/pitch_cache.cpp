// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/pitch_cache.hpp>

#include <algorithm>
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
        if (keymap_ == nullptr && current_.generation != 0 && current_.source == sample &&
            current_.root_key == root_key && current_.fine_tune_cents == fine_tune_cents) {
            return;
        }
        leave_keymap_locked();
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

void PitchCache::leave_keymap_locked()
{
    keymap_ = nullptr;
    keymap_budget_ = 0;
    keymap_bytes_ = 0;
    zone_work_.clear();
    keymap_order_.clear();
    current_.keymap = nullptr;
    current_.zones.clear();
}

std::size_t PitchCache::set_keymap(std::shared_ptr<const Keymap> km, std::size_t budget_bytes)
{
    if (km == nullptr) {
        set_sound(nullptr, 60, 0.0);
        return 0;
    }
    std::size_t planned_bytes = 0;
    {
        std::lock_guard lock(mutex_);
        if (keymap_ == km && keymap_budget_ == budget_bytes) {
            return keymap_bytes_;
        }
        std::vector<ZoneWork> old = std::move(zone_work_);
        zone_work_.clear();
        keymap_order_.clear();
        const std::uint64_t generation = next_generation_++;
        // The plan: every covered key but a root without fine tune, nearest
        // its zone's root first, while the copies fit the budget.
        struct Candidate {
            int distance;
            std::uint16_t zone;
            std::uint8_t key;
        };
        std::vector<Candidate> candidates;
        const std::span<const KeymapZone> zones = km->zones();
        zone_work_.resize(zones.size());
        for (std::size_t k = 0; k < zones.size(); ++k) {
            const KeymapZone& z = zones[k];
            ZoneWork& w = zone_work_[k];
            w.set.source = km->playable_ptr(k);
            w.set.root_key = z.root_key;
            w.set.fine_tune_cents = z.fine_tune_cents;
            w.set.generation = generation;
            w.original = z.sample;
            w.start = z.start;
            w.end = z.end;
            for (int key = z.key_lo; key <= z.key_hi; ++key) {
                if (key == z.root_key && z.fine_tune_cents == 0.0) {
                    continue; // the root plays the sound as is
                }
                candidates.push_back({std::abs(key - static_cast<int>(z.root_key)), static_cast<std::uint16_t>(k),
                                      static_cast<std::uint8_t>(key)});
            }
        }
        std::sort(candidates.begin(), candidates.end(), [](const Candidate& x, const Candidate& y) {
            return x.distance != y.distance ? x.distance < y.distance : x.zone != y.zone ? x.zone < y.zone : x.key < y.key;
        });
        for (const Candidate& c : candidates) {
            const std::size_t bytes = bytes_of(*km->playable(c.zone));
            if (planned_bytes + bytes > budget_bytes) {
                break; // the rest are further from their roots: not cached
            }
            planned_bytes += bytes;
            zone_work_[c.zone].planned[c.key] = true;
            keymap_order_.emplace_back(c.zone, c.key);
        }
        // Copies of zones that play the same as an old one carry over.
        for (ZoneWork& w : zone_work_) {
            for (const ZoneWork& o : old) {
                if (o.original == w.original && o.start == w.start && o.end == w.end &&
                    o.set.root_key == w.set.root_key && o.set.fine_tune_cents == w.set.fine_tune_cents) {
                    for (std::size_t key = 0; key < 128; ++key) {
                        if (w.planned[key] && o.set.keys[key].sample != nullptr &&
                            o.set.keys[key].generation == o.set.generation) {
                            w.set.keys[key] = PitchSet::Entry{o.set.keys[key].sample, generation};
                        }
                    }
                    break;
                }
            }
        }
        keymap_ = km;
        keymap_budget_ = budget_bytes;
        keymap_bytes_ = planned_bytes;
        current_ = PitchSet{};
        current_.generation = generation;
        current_.keymap = km;
        current_.zones.reserve(zone_work_.size());
        for (const ZoneWork& w : zone_work_) {
            current_.zones.push_back(std::make_shared<const PitchSet>(w.set));
        }
        live_generation_.store(generation, std::memory_order_relaxed);
        order_.clear();
        publish_locked();
        wake_ = true;
    }
    notify();
    return planned_bytes;
}

bool PitchCache::keymap_planned(std::size_t zone, std::uint8_t note) const
{
    std::lock_guard lock(mutex_);
    return zone < zone_work_.size() && zone_work_[zone].planned[note & 127];
}

std::shared_ptr<const Sample> PitchCache::zone_copy(std::size_t zone, std::uint8_t note) const
{
    std::lock_guard lock(mutex_);
    if (zone >= zone_work_.size()) {
        return nullptr;
    }
    const PitchSet& s = zone_work_[zone].set;
    const PitchSet::Entry& e = s.keys[note & 127];
    return e.generation == s.generation ? e.sample : nullptr;
}

bool PitchCache::zone_needs(std::size_t zone, int note) const noexcept
{
    if (zone >= zone_work_.size() || note < 0 || note > 127) {
        return false;
    }
    const ZoneWork& w = zone_work_[zone];
    if (!w.planned[static_cast<std::size_t>(note)]) {
        return false;
    }
    const PitchSet::Entry& e = w.set.keys[static_cast<std::size_t>(note)];
    return e.sample == nullptr || e.generation != w.set.generation;
}

bool PitchCache::next_keymap_job(Job& job)
{
    int zone = -1;
    int chosen = -1;
    // 1. Keys being played: every zone covering one, nearest its root first.
    int best = 1 << 30;
    for (int n = 0; n < 128; ++n) {
        if (!played_pending_[static_cast<std::size_t>(n)]) {
            continue;
        }
        bool any = false;
        for (const std::uint16_t k : keymap_->on_key(static_cast<std::uint8_t>(n))) {
            if (!zone_needs(k, n)) {
                continue;
            }
            any = true;
            const int d = std::abs(n - static_cast<int>(zone_work_[k].set.root_key));
            if (d < best) {
                best = d;
                zone = k;
                chosen = n;
            }
        }
        if (!any) {
            played_pending_[static_cast<std::size_t>(n)] = false;
        }
    }
    // 2. Requested keys, in order: every zone covering each.
    for (std::size_t i = 0; chosen < 0 && i < requested_.size(); ++i) {
        const std::uint8_t n = requested_[i] & 127;
        for (const std::uint16_t k : keymap_->on_key(n)) {
            if (zone_needs(k, n)) {
                zone = k;
                chosen = n;
                break;
            }
        }
    }
    // 3. Every planned key, nearest its root first.
    for (std::size_t i = 0; chosen < 0 && i < keymap_order_.size(); ++i) {
        if (zone_needs(keymap_order_[i].first, keymap_order_[i].second)) {
            zone = keymap_order_[i].first;
            chosen = keymap_order_[i].second;
        }
    }
    if (chosen < 0) {
        return false;
    }
    const ZoneWork& w = zone_work_[static_cast<std::size_t>(zone)];
    job.note = static_cast<std::uint8_t>(chosen);
    job.generation = current_.generation;
    job.source = w.set.source;
    job.semitones = static_cast<double>(chosen - static_cast<int>(w.set.root_key)) + w.set.fine_tune_cents / 100.0;
    job.zone = zone;
    return true;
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
    if (keymap_ != nullptr) {
        return next_keymap_job(job); // issue #196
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
    for (const ZoneWork& w : zone_work_) { // keymap mode (issue #196): every zone's copies
        for (const PitchSet::Entry& e : w.set.keys) {
            if (e.sample != nullptr) {
                ++stats_.cached_keys;
                stats_.cached_bytes += bytes_of(*e.sample);
            }
        }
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
    if (job.zone >= 0) { // keymap mode (issue #196): the zone's set, republished
        const auto z = static_cast<std::size_t>(job.zone);
        zone_work_[z].set.keys[job.note] = PitchSet::Entry{std::move(copy), job.generation};
        current_.zones[z] = std::make_shared<const PitchSet>(zone_work_[z].set);
        order_.push_back(job.note);
        ++stats_.keys_rendered;
        stats_.last_render_seconds = seconds;
        stats_.total_render_seconds += seconds;
        publish_locked();
        return true;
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
    if (keymap_ != nullptr) { // issue #196: every planned key without its copy
        std::size_t n = 0;
        for (const auto& [zone, key] : keymap_order_) {
            n += zone_needs(zone, key) ? 1 : 0;
        }
        return n;
    }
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
