// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// A sample in memory (ADR 0006, issue #4): immutable audio the sampler
// voices read on the audio thread.
//
// Built off the audio thread (a loader thread, or a test from memory), then
// shared through the ProjectSnapshot as std::shared_ptr<const Sample>. The
// audio thread only ever reads it through a raw pointer; it never copies or
// drops a shared_ptr, so it never frees sample memory (see engine.hpp for
// how a playing voice keeps its sample alive across snapshot swaps).
//
// Storage: one array per channel, with `guard_frames` zero frames before
// frame 0 and after the last frame, so a resampler can read a few frames on
// either side of any playable position without bounds checks (resampler.hpp).

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace pun::engine {

class Sample {
public:
    // Zero frames kept on each side of the audio. Resamplers may read at
    // most this far outside [0, frames()).
    static constexpr std::int64_t guard_frames = 64;
    static constexpr std::uint32_t max_channels = 2;

    // `channels`: 1 (mono) or 2 (stereo) arrays of equal length, at least
    // one frame. Throws std::invalid_argument otherwise, or unless
    // sample_rate > 0.
    Sample(double sample_rate, std::span<const std::span<const float>> channels);

    // Convenience for a mono sample.
    [[nodiscard]] static std::shared_ptr<const Sample> make_mono(double sample_rate, std::span<const float> audio);
    [[nodiscard]] static std::shared_ptr<const Sample> make_stereo(double sample_rate, std::span<const float> left,
                                                                   std::span<const float> right);

    [[nodiscard]] double sample_rate() const noexcept { return sample_rate_; }
    [[nodiscard]] std::int64_t frames() const noexcept { return frames_; }
    [[nodiscard]] std::uint32_t channel_count() const noexcept { return channel_count_; }

    // Pointer to frame 0 of channel `c`; valid for indices
    // [-guard_frames, frames() + guard_frames). A mono sample returns its
    // only channel for c = 1 as well.
    [[nodiscard]] const float* channel(std::uint32_t c) const noexcept
    {
        return data_[c < channel_count_ ? c : 0].data() + guard_frames;
    }

private:
    double sample_rate_;
    std::int64_t frames_;
    std::uint32_t channel_count_;
    std::vector<float> data_[max_channels];
};

} // namespace pun::engine
