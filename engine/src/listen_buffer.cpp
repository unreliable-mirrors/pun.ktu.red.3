// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/listen_buffer.hpp>

#include <algorithm>
#include <atomic>
#include <stdexcept>

namespace pun::engine {

ListenBuffer::ListenBuffer(std::uint32_t channels, std::size_t held_frames, std::uint32_t max_write,
                           double sample_rate)
    : channels_(channels),
      held_(held_frames),
      max_write_(max_write),
      capacity_(held_frames + max_write),
      sample_rate_(sample_rate)
{
    if (channels < 1 || channels > 2 || held_frames == 0) {
        throw std::invalid_argument("ListenBuffer: 1 or 2 channels and a positive length");
    }
    // Value-initialised: zeroed, so every page is touched here and not on
    // the audio thread's first pass.
    data_ = std::make_unique<float[]>(capacity_ * channels_);
}

void ListenBuffer::write(const float* const* data, std::uint32_t frames, std::int64_t sample_time) noexcept
{
    frames = std::min(frames, max_write_);
    if (frames == 0) {
        return;
    }
    const std::int64_t w = written_.load(std::memory_order_relaxed); // only this thread stores it
    if (w == 0) {
        start_time_.store(sample_time, std::memory_order_relaxed); // published by the release below
    }
    const std::size_t pos = static_cast<std::size_t>(w % static_cast<std::int64_t>(capacity_));
    const std::size_t first = std::min<std::size_t>(frames, capacity_ - pos);
    const std::size_t second = frames - first;
    for (std::uint32_t c = 0; c < channels_; ++c) {
        float* ring = data_.get() + c * capacity_;
        const float* in = data != nullptr ? data[c] : nullptr;
        if (in != nullptr) {
            std::copy_n(in, first, ring + pos);
            std::copy_n(in + first, second, ring);
        } else {
            std::fill_n(ring + pos, first, 0.0f);
            std::fill_n(ring, second, 0.0f);
        }
    }
    written_.store(w + frames, std::memory_order_release);
}

std::int64_t ListenBuffer::available() const noexcept
{
    return std::min<std::int64_t>(written(), static_cast<std::int64_t>(held_));
}

bool ListenBuffer::read(std::int64_t from, std::size_t frames, float* const* out) const noexcept
{
    const auto n = static_cast<std::int64_t>(frames);
    const auto held = static_cast<std::int64_t>(held_);
    const auto inside = [&](std::int64_t w) { return from >= 0 && from >= w - held && from + n <= w; };
    if (!inside(written_.load(std::memory_order_acquire))) {
        return false;
    }
    if (frames == 0) {
        return true;
    }
    const std::size_t pos = static_cast<std::size_t>(from % static_cast<std::int64_t>(capacity_));
    const std::size_t first = std::min(frames, capacity_ - pos);
    const std::size_t second = frames - first;
    for (std::uint32_t c = 0; c < channels_; ++c) {
        if (out[c] == nullptr) {
            continue;
        }
        const float* ring = data_.get() + c * capacity_;
        std::copy_n(ring + pos, first, out[c]);
        std::copy_n(ring, second, out[c] + first);
    }
    // The copy happens before the second load: a write that overwrote any
    // of the frames copied has moved written() past them.
    std::atomic_thread_fence(std::memory_order_acquire);
    return inside(written_.load(std::memory_order_relaxed));
}

} // namespace pun::engine
