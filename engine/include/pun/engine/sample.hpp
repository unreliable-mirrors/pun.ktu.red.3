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

// CHANNELS (issue #294, ADR 0337): how a voice reads a stereo sample, a
// setting of the sound's shape (SoundShape::channels). STEREO plays it as
// is; L plays the left channel on both sides, R the right; MONO plays
// (L + R) / 2 on both. A mono sample ignores it. The sample is never
// changed: the voices choose what they read.
enum class SoundChannels : std::uint8_t {
    stereo,
    left,
    right,
    mono,
};

// What a read of `sample` with `channels` takes (audio thread, no
// allocation). stereo: c0 is the left side, c1 the right; otherwise one
// signal for both sides: c0, plus `sum` (MONO's second channel; nullptr:
// none) averaged with it.
struct ChannelReads {
    const float* c0 = nullptr;
    const float* c1 = nullptr;
    const float* sum = nullptr;
    bool stereo = false;
};

[[nodiscard]] inline ChannelReads channel_reads(const Sample& sample, SoundChannels channels) noexcept
{
    const float* l = sample.channel(0);
    if (sample.channel_count() < 2) {
        return {l, l, nullptr, false};
    }
    const float* r = sample.channel(1);
    switch (channels) {
    case SoundChannels::left:
        return {l, l, nullptr, false};
    case SoundChannels::right:
        return {r, r, nullptr, false};
    case SoundChannels::mono:
        return {l, r, r, false};
    case SoundChannels::stereo:
        break;
    }
    return {l, r, nullptr, true};
}

// True if a read of `sample` with `channels` is two sides (a stereo sample
// played STEREO); else it is one signal sent to both.
[[nodiscard]] inline bool reads_stereo(const Sample& sample, SoundChannels channels) noexcept
{
    return sample.channel_count() == 2 && channels == SoundChannels::stereo;
}

} // namespace pun::engine
