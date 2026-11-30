// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/analysis_tap.hpp>

#include <algorithm>
#include <stdexcept>

namespace pun::engine {

AnalysisRing::AnalysisRing(std::uint32_t frames)
{
    if (frames < 2 || (frames & (frames - 1)) != 0) {
        throw std::invalid_argument("AnalysisRing: frames must be a power of two, at least 2");
    }
    mask_ = frames - 1;
    data_ = std::make_unique<std::atomic<float>[]>(frames);
    for (std::uint32_t i = 0; i < frames; ++i) {
        data_[i].store(0.0f, std::memory_order_relaxed);
    }
}

void AnalysisRing::start(std::uint32_t id, double sample_rate) noexcept
{
    const std::uint64_t w = written_.load(std::memory_order_relaxed);
    start_.store(w, std::memory_order_relaxed);
    from_.store(w, std::memory_order_relaxed);
    rate_.store(sample_rate, std::memory_order_relaxed);
    id_.store(id, std::memory_order_release); // a reader seeing the id sees the rest
}

void AnalysisRing::restart(double sample_rate) noexcept
{
    from_.store(written_.load(std::memory_order_relaxed), std::memory_order_relaxed);
    rate_.store(sample_rate, std::memory_order_relaxed);
    id_.store(id_.load(std::memory_order_relaxed), std::memory_order_release);
}

void AnalysisRing::stop() noexcept
{
    id_.store(0, std::memory_order_release);
}

void AnalysisRing::write(const float* left, const float* right, std::uint32_t frames) noexcept
{
    // A write longer than the ring goes in pieces (each a whole seqlock
    // round), its newest last.
    const std::uint32_t capacity = mask_ + 1;
    while (frames > capacity) {
        write(left, right, capacity);
        left += capacity;
        right = right != nullptr ? right + capacity : nullptr;
        frames -= capacity;
    }
    if (frames == 0) {
        return;
    }
    const std::uint64_t w = written_.load(std::memory_order_relaxed);
    // The seqlock's begin: a reader that sees any of the stores below sees
    // writing_ at least this (fence to fence).
    writing_.store(w + frames, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    std::atomic<float>* data = data_.get();
    std::uint32_t at = static_cast<std::uint32_t>(w) & mask_;
    if (right != nullptr) {
        for (std::uint32_t i = 0; i < frames; ++i) {
            data[at].store((left[i] + right[i]) * 0.5f, std::memory_order_relaxed);
            at = (at + 1) & mask_;
        }
    } else {
        for (std::uint32_t i = 0; i < frames; ++i) {
            data[at].store(left[i], std::memory_order_relaxed);
            at = (at + 1) & mask_;
        }
    }
    written_.store(w + frames, std::memory_order_release);
}

AnalysisRead AnalysisRing::read_latest(std::uint32_t id, std::span<float> out) const noexcept
{
    if (id == 0 || id_.load(std::memory_order_acquire) != id) {
        return {};
    }
    const std::uint64_t w = written_.load(std::memory_order_acquire);
    const std::uint64_t start = start_.load(std::memory_order_relaxed);
    const std::uint64_t from = std::max(from_.load(std::memory_order_relaxed), start);
    const double rate = rate_.load(std::memory_order_relaxed);
    const std::uint64_t available = w > from ? w - from : 0;
    const std::uint64_t capacity = mask_ + 1;
    auto n = static_cast<std::uint32_t>(std::min<std::uint64_t>({out.size(), available, capacity}));
    const std::uint64_t first = w - n;
    const std::atomic<float>* data = data_.get();
    for (std::uint32_t i = 0; i < n; ++i) {
        out[i] = data[static_cast<std::uint32_t>(first + i) & mask_].load(std::memory_order_relaxed);
    }
    // The seqlock's end: what the writer may have overwritten while we
    // copied (frames below writing_ - capacity), and whether the tap is
    // still this one.
    std::atomic_thread_fence(std::memory_order_acquire);
    const std::uint64_t writing = writing_.load(std::memory_order_relaxed);
    if (id_.load(std::memory_order_relaxed) != id) {
        return {};
    }
    const std::uint64_t lowest = writing > capacity ? writing - capacity : 0;
    if (first < lowest) { // the oldest went: keep the rest, at the front
        const auto lost = static_cast<std::uint32_t>(std::min<std::uint64_t>(lowest - first, n));
        std::copy(out.begin() + lost, out.begin() + n, out.begin());
        n -= lost;
    }
    return {n, w - start, rate};
}

} // namespace pun::engine
