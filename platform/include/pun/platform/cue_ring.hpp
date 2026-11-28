// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// CUE on a second output device (issue #103, ADR 0128): the hand-over from
// the main device's callback (producer) to the cue device's callback
// (consumer). JUCE-free; both sides follow the real-time rules (ADR 0003):
// no allocation, locks or waiting. The ring is allocated by its constructor,
// on the message thread, when the cue device opens.
//
// - CueRing: a single-producer / single-consumer ring of stereo frames. The
//   producer writes whole blocks; a block that does not fit is dropped
//   (counted), which happens only while the consumer is not running.
// - CueReader: the consumer. No clock sync: it waits until the ring holds
//   `target` frames (about two cue-device buffers), then plays; when the
//   ring holds more than `high` (about four), it skips ahead to `target`
//   (a drop); when it runs empty, the last frame fades to silence over 64
//   frames and it waits for `target` again (an underrun), fading back in
//   over 64 frames. Between two device rates it converts linearly (`ratio`
//   = main rate / cue rate, source frames per output frame); at ratio 1 the
//   frames pass bit for bit.

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>

namespace pun::platform {

class CueRing {
public:
    // Capacity: the smallest power of two >= max(min_frames, 2).
    explicit CueRing(std::uint32_t min_frames)
    {
        std::uint32_t capacity = 2;
        while (capacity < min_frames) {
            capacity *= 2;
        }
        mask_ = capacity - 1;
        data_ = std::make_unique<float[]>(2 * static_cast<std::size_t>(capacity));
    }

    CueRing(const CueRing&) = delete;
    CueRing& operator=(const CueRing&) = delete;

    [[nodiscard]] std::uint32_t capacity() const noexcept { return mask_ + 1; }

    // Producer. False (and nothing written) when the block does not fit.
    bool write(const float* left, const float* right, std::uint32_t frames) noexcept
    {
        const std::uint64_t w = write_.load(std::memory_order_relaxed);
        const std::uint64_t r = read_.load(std::memory_order_acquire);
        if (w - r + frames > capacity()) {
            overflows_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        for (std::uint32_t i = 0; i < frames; ++i) {
            const std::size_t at = 2 * static_cast<std::size_t>((w + i) & mask_);
            data_[at] = left[i];
            data_[at + 1] = right[i];
        }
        write_.store(w + frames, std::memory_order_release);
        return true;
    }

    // Consumer: frames ready to read.
    [[nodiscard]] std::uint32_t available() const noexcept
    {
        return static_cast<std::uint32_t>(write_.load(std::memory_order_acquire)
                                          - read_.load(std::memory_order_relaxed));
    }
    // Consumer: channel `c` (0 / 1) of the k-th frame from the read position
    // (k < available()).
    [[nodiscard]] float at(std::uint32_t k, int c) const noexcept
    {
        const std::uint64_t r = read_.load(std::memory_order_relaxed);
        return data_[2 * static_cast<std::size_t>((r + k) & mask_) + static_cast<std::size_t>(c)];
    }
    // Consumer: frees `frames` (<= available()).
    void skip(std::uint32_t frames) noexcept
    {
        read_.store(read_.load(std::memory_order_relaxed) + frames, std::memory_order_release);
    }

    // Blocks the producer dropped because the ring was full. Any thread.
    [[nodiscard]] std::uint64_t overflows() const noexcept { return overflows_.load(std::memory_order_relaxed); }

private:
    std::unique_ptr<float[]> data_; // interleaved L R
    std::uint32_t mask_ = 1;
    std::atomic<std::uint64_t> write_{0};
    std::atomic<std::uint64_t> read_{0};
    std::atomic<std::uint64_t> overflows_{0};
};

// The fill levels for a cue device of `cue_block` frames at `ratio` (main
// rate / cue rate) fed in blocks of `main_block`: B = the larger of one cue
// buffer (in main-rate frames) and one main block; aim at 2 B, drop over 4 B;
// the ring holds 16 B (at least 4096 frames).
struct CueFill {
    std::uint32_t target = 0;
    std::uint32_t high = 0;
    std::uint32_t ring_frames = 0;

    [[nodiscard]] static CueFill for_blocks(std::uint32_t cue_block, double ratio, std::uint32_t main_block) noexcept
    {
        const auto cue_in_main = static_cast<std::uint32_t>(std::ceil(static_cast<double>(cue_block) * ratio - 1e-6));
        const std::uint32_t b = std::max({cue_in_main, main_block, 1u});
        return {2 * b, 4 * b, std::max(16 * b, 4096u)};
    }
};

class CueReader {
public:
    static constexpr std::uint32_t fade_frames = 64;

    // Message thread, while the consumer is not running.
    void reset(CueRing* ring, double ratio, CueFill fill) noexcept
    {
        ring_ = ring;
        ratio_ = ratio > 0.0 && std::isfinite(ratio) ? ratio : 1.0;
        fill_ = fill;
        frac_ = 0.0;
        priming_ = true;
        fade_in_ = fade_frames;
        last_l_ = last_r_ = 0.0f;
        underruns_.store(0, std::memory_order_relaxed);
        drops_.store(0, std::memory_order_relaxed);
    }

    // Consumer (the cue device's callback). `right` nullptr: one output,
    // which gets (L + R) / 2.
    void read(float* left, float* right, std::uint32_t frames) noexcept
    {
        if (ring_ == nullptr) {
            silence(left, right, frames, 0);
            return;
        }
        std::uint32_t avail = ring_->available();
        if (priming_) {
            if (avail < fill_.target) {
                silence(left, right, frames, 0);
                return;
            }
            priming_ = false;
            fade_in_ = fade_frames;
        }
        if (avail > fill_.high) { // the main device runs ahead: drop to the target
            ring_->skip(avail - fill_.target);
            avail = fill_.target;
            drops_.fetch_add(1, std::memory_order_relaxed);
        }
        const double end = frac_ + static_cast<double>(frames) * ratio_;
        const auto consumed = static_cast<std::uint32_t>(end);
        if (avail < consumed + 1) { // the cue device runs ahead: fade out, wait for the target
            fade_out(left, right, frames);
            underruns_.fetch_add(1, std::memory_order_relaxed);
            priming_ = true;
            frac_ = 0.0;
            return;
        }
        float l = 0.0f;
        float r = 0.0f;
        for (std::uint32_t i = 0; i < frames; ++i) {
            const double pos = frac_ + static_cast<double>(i) * ratio_;
            const auto k = static_cast<std::uint32_t>(pos);
            const auto t = static_cast<float>(pos - static_cast<double>(k));
            const float l0 = ring_->at(k, 0);
            const float r0 = ring_->at(k, 1);
            l = l0 + t * (ring_->at(k + 1, 0) - l0);
            r = r0 + t * (ring_->at(k + 1, 1) - r0);
            if (fade_in_ > 0) {
                const float g = static_cast<float>(fade_frames - fade_in_) / static_cast<float>(fade_frames);
                l *= g;
                r *= g;
                --fade_in_;
            }
            put(left, right, i, l, r);
        }
        last_l_ = l;
        last_r_ = r;
        ring_->skip(consumed);
        frac_ = end - static_cast<double>(consumed);
    }

    // Any thread.
    [[nodiscard]] std::uint64_t underruns() const noexcept { return underruns_.load(std::memory_order_relaxed); }
    [[nodiscard]] std::uint64_t drops() const noexcept { return drops_.load(std::memory_order_relaxed); }
    [[nodiscard]] const CueFill& fill() const noexcept { return fill_; }
    [[nodiscard]] double ratio() const noexcept { return ratio_; }

private:
    static void put(float* left, float* right, std::uint32_t i, float l, float r) noexcept
    {
        if (right != nullptr) {
            left[i] = l;
            right[i] = r;
        } else {
            left[i] = 0.5f * (l + r);
        }
    }
    static void silence(float* left, float* right, std::uint32_t frames, std::uint32_t from) noexcept
    {
        std::fill(left + from, left + frames, 0.0f);
        if (right != nullptr) {
            std::fill(right + from, right + frames, 0.0f);
        }
    }
    void fade_out(float* left, float* right, std::uint32_t frames) noexcept
    {
        const std::uint32_t n = std::min(frames, fade_frames);
        for (std::uint32_t i = 0; i < n; ++i) {
            const float g = static_cast<float>(n - 1 - i) / static_cast<float>(n);
            put(left, right, i, last_l_ * g, last_r_ * g);
        }
        silence(left, right, frames, n);
        last_l_ = last_r_ = 0.0f;
    }

    CueRing* ring_ = nullptr;
    double ratio_ = 1.0;
    CueFill fill_{};
    double frac_ = 0.0;
    bool priming_ = true;
    std::uint32_t fade_in_ = fade_frames;
    float last_l_ = 0.0f;
    float last_r_ = 0.0f;
    std::atomic<std::uint64_t> underruns_{0};
    std::atomic<std::uint64_t> drops_{0};
};

} // namespace pun::platform
