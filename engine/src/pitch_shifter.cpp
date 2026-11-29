// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/pitch_shifter.hpp>

#include <signalsmith-stretch/signalsmith-stretch.h>

#include <algorithm>
#include <cmath>
#include <span>
#include <stdexcept>
#include <vector>

namespace pun::engine {

struct PitchShifter::Impl {
    explicit Impl(long seed) : stretch(seed) {}
    signalsmith::stretch::SignalsmithStretch<float> stretch;
    bool pre_roll = false;
};

std::shared_ptr<const Sample> render_pitch_shifted(const Sample& source, double semitones,
                                                   const PitchRenderSettings& settings,
                                                   const std::function<bool()>& cancelled)
{
    const double rate = source.sample_rate();
    const std::uint32_t channels = source.channel_count();
    const auto frames = static_cast<std::size_t>(source.frames());
    const int block = std::max(16, static_cast<int>(std::lround(settings.block_seconds * rate)));
    const int interval =
        std::clamp(static_cast<int>(std::lround(settings.interval_seconds * rate)), 1, block);

    signalsmith::stretch::SignalsmithStretch<float> stretch(settings.seed);
    stretch.configure(static_cast<int>(channels), block, interval, false);
    stretch.setTransposeFactor(static_cast<float>(std::exp2(semitones / 12.0)));

    // The library's exact(): outputSeek() takes the first inputLatency() +
    // outputLatency() frames and pre-computes the output so the next
    // process() output is aligned with frame 0; process() runs the rest at
    // 1:1 (in chunks, equal input and output); flush() returns the last
    // `seek` frames. Short sources are padded with silence to `seek`.
    const int seek = stretch.outputSeekLength(1.0f);
    const std::size_t length = std::max(frames, static_cast<std::size_t>(seek));
    std::vector<float> in[Sample::max_channels];
    std::vector<float> out[Sample::max_channels];
    for (std::uint32_t c = 0; c < channels; ++c) {
        in[c].assign(length, 0.0f);
        std::copy_n(source.channel(c), frames, in[c].begin());
        out[c].assign(length, 0.0f);
    }
    const auto in_at = [&](std::size_t offset, std::uint32_t c) { return in[c < channels ? c : 0].data() + offset; };
    const auto out_at = [&](std::size_t offset, std::uint32_t c) { return out[c < channels ? c : 0].data() + offset; };

    {
        const float* inputs[] = {in_at(0, 0), in_at(0, 1)};
        stretch.outputSeek(inputs, seek);
    }
    const std::size_t body = length - static_cast<std::size_t>(seek);
    const std::size_t chunk = std::max<std::uint32_t>(settings.chunk_frames, 1);
    for (std::size_t done = 0; done < body;) {
        if (cancelled && cancelled()) {
            return nullptr;
        }
        const std::size_t n = std::min(chunk, body - done);
        const std::size_t at = static_cast<std::size_t>(seek) + done;
        const float* inputs[] = {in_at(at, 0), in_at(at, 1)};
        float* outputs[] = {out_at(done, 0), out_at(done, 1)};
        stretch.process(inputs, static_cast<int>(n), outputs, static_cast<int>(n));
        done += n;
    }
    {
        float* outputs[] = {out_at(body, 0), out_at(body, 1)};
        stretch.flush(outputs, seek, 1.0f);
    }

    std::span<const float> spans[Sample::max_channels];
    for (std::uint32_t c = 0; c < channels; ++c) {
        spans[c] = std::span<const float>(out[c].data(), frames);
    }
    return std::make_shared<const Sample>(rate, std::span<const std::span<const float>>(spans, channels));
}

PitchShifter::PitchShifter() = default;
PitchShifter::~PitchShifter() = default;
PitchShifter::PitchShifter(PitchShifter&&) noexcept = default;
PitchShifter& PitchShifter::operator=(PitchShifter&&) noexcept = default;

void PitchShifter::configure(std::uint32_t channels, double sample_rate, const PitchShifterSettings& settings,
                             long seed)
{
    if (channels < 1 || channels > 2 || !(sample_rate > 0.0) || settings.block_frames_48k < 16 ||
        settings.interval_frames_48k < 1 || settings.interval_frames_48k > settings.block_frames_48k) {
        throw std::invalid_argument("PitchShifter::configure: bad channels, sample rate or settings");
    }
    const double scale = sample_rate / 48000.0;
    const auto block = std::max<int>(16, static_cast<int>(std::lround(settings.block_frames_48k * scale)));
    const auto interval = std::max<int>(1, static_cast<int>(std::lround(settings.interval_frames_48k * scale)));

    auto impl = std::make_unique<Impl>(seed);
    impl->stretch.configure(static_cast<int>(channels), block, interval, settings.split_computation);
    impl->pre_roll = settings.pre_roll;

    channels_ = channels;
    block_frames_ = static_cast<std::uint32_t>(impl->stretch.blockSamples());
    interval_frames_ = static_cast<std::uint32_t>(impl->stretch.intervalSamples());
    input_latency_ = static_cast<std::uint32_t>(impl->stretch.inputLatency());
    library_output_latency_ = static_cast<std::uint32_t>(impl->stretch.outputLatency());
    output_latency_ = settings.pre_roll ? 0u : library_output_latency_;
    start_frames_ = input_latency_ + (settings.pre_roll ? library_output_latency_ : 0u);
    impl_ = std::move(impl);
}

bool PitchShifter::configured() const noexcept
{
    return impl_ != nullptr;
}

void PitchShifter::start(double semitones, const float* const* input) noexcept
{
    auto& s = impl_->stretch;
    s.setTransposeFactor(static_cast<float>(std::exp2(semitones / 12.0)));
    if (impl_->pre_roll) {
        s.outputSeek(input, static_cast<int>(start_frames_)); // resets first
    } else {
        s.reset();
        s.seek(input, static_cast<int>(start_frames_), 1.0);
    }
}

void PitchShifter::process(const float* const* input, float* const* output, std::uint32_t frames) noexcept
{
    impl_->stretch.process(input, static_cast<int>(frames), output, static_cast<int>(frames));
}

void PitchShifter::set_shift(double semitones) noexcept
{
    impl_->stretch.setTransposeFactor(static_cast<float>(std::exp2(semitones / 12.0)));
}

void PitchShifter::start_aligned(double semitones, const float* const* input, const float* const* dry) noexcept
{
    auto& s = impl_->stretch;
    s.setTransposeFactor(static_cast<float>(std::exp2(semitones / 12.0)));
    // As outputSeek() would, with `dry` in place of its pre-roll (patch 0004): resets first.
    s.dryOutputSeek(input, static_cast<int>(aligned_frames()), dry);
}

} // namespace pun::engine
