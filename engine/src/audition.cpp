// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/audition.hpp>

#include <algorithm>
#include <cmath>

namespace pun::engine {

void AuditionVoice::prepare(double engine_rate) noexcept
{
    engine_rate_ = engine_rate > 0.0 ? engine_rate : 48000.0;
    fade_frames_ = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::llround(fade_ms * 0.001 * engine_rate_)));
    stop_now();
}

void AuditionVoice::start(const Sample& sound, const AuditionRegion& region, SoundChannels channels) noexcept
{
    const LoopPoints loop = loop_points(static_cast<double>(region.start), static_cast<double>(region.end),
                                        region.crossfade, sound.frames());
    if (!loop.on) {
        stop_now();
        return;
    }
    sound_ = &sound;
    channels_ = channels;
    loop_ = loop;
    seam_ = seam_of(loop_);
    crossfade_ = region.crossfade;
    position_ = loop_.start;
    rate_ = sound.sample_rate() / engine_rate_;
    fade_left_ = 0;
}

void AuditionVoice::move(std::int64_t start, std::int64_t end) noexcept
{
    if (sound_ == nullptr || fade_left_ > 0) {
        return;
    }
    const LoopPoints loop =
        loop_points(static_cast<double>(start), static_cast<double>(end), crossfade_, sound_->frames());
    if (!loop.on) {
        return;
    }
    if (loop.start != loop_.start) {
        position_ = loop.start; // S moved: hear the new attack
    } else if (position_ >= loop.end) {
        position_ = loop.start; // already past the new E: wrap at once
    }
    loop_ = loop;
    seam_ = seam_of(loop_);
}

void AuditionVoice::fade_out() noexcept
{
    if (sound_ != nullptr && fade_left_ == 0) {
        fade_left_ = fade_frames_;
    }
}

void AuditionVoice::stop_now() noexcept
{
    sound_ = nullptr;
    fade_left_ = 0;
}

void AuditionVoice::render_add(const SincResampler& resampler, float* left, float* right,
                               std::uint32_t frames) noexcept
{
    if (sound_ == nullptr) {
        return;
    }
    const ChannelReads reads = channel_reads(*sound_, channels_); // issue #294: CHANNELS
    const float* c0 = reads.c0;
    const float* c1 = reads.c1;
    const float* sum = reads.sum;
    const bool stereo = reads.stereo;
    const auto read = [&](double p) {
        const float a = resampler.read(c0, p, rate_);
        return sum == nullptr ? a : 0.5f * (a + resampler.read(sum, p, rate_));
    };
    const double rate = rate_;
    const double length = seam_.length;
    const float inv_fade = 1.0f / static_cast<float>(fade_frames_);
    double position = position_;
    for (std::uint32_t i = 0; i < frames; ++i) {
        float gain = 1.0f;
        if (fade_left_ > 0) {
            gain = static_cast<float>(fade_left_) * inv_fade;
            if (--fade_left_ == 0) {
                sound_ = nullptr; // this frame is the fade's last
            }
        }
        const float w = seam_.weight(position);
        float l = read(position);
        float r = stereo ? resampler.read(c1, position, rate) : l;
        if (w != 1.0f) {
            l = l * w + read(position - length) * (1.0f - w);
            r = stereo ? r * w + resampler.read(c1, position - length, rate) * (1.0f - w) : l;
        }
        left[i] += l * gain;
        right[i] += r * gain;
        position = loop_wrap(position, rate, loop_);
        if (sound_ == nullptr) {
            break;
        }
    }
    position_ = position;
}

} // namespace pun::engine
