// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// CHOP, a rhythmic gate in TRACK FX (issue #337, ADR 0369). See chop_effect.hpp.

#include <pun/engine/chop_effect.hpp>

#include <algorithm>
#include <cmath>
#include <string_view>

namespace pun::engine {

namespace {

// A step begins on the first frame at or after its beat, less this much
// (well under a frame): a beat worked out from another block start may
// differ in its last bits.
constexpr double beat_slack = 1e-7;

constexpr std::uint16_t pattern_bits(std::string_view text) noexcept
{
    unsigned bits = 0;
    for (std::size_t i = 0; i < text.size() && i < 16; ++i) {
        if (text[i] == 'x') {
            bits |= 1u << i;
        }
    }
    return static_cast<std::uint16_t>(bits);
}

struct Preset {
    const char* name;
    std::uint16_t steps;
};

constexpr std::array<Preset, ChopEffect::preset_count> presets{{
    {"PULSE", pattern_bits("x-x-x-x-x-x-x-x-")},
    {"HALVES", pattern_bits("xx--xx--xx--xx--")},
    {"OFFBEAT", pattern_bits("--xx--xx--xx--xx")},
    {"GALLOP", pattern_bits("x-xxx-xxx-xxx-xx")},
    {"TRESILLO", pattern_bits("x--x--x-x--x--x-")},
    {"TRANCE", pattern_bits("x-xx-xx-x-xx-x-x")},
    {"BREAK", pattern_bits("xxx-x-xxx-x-xx-x")},
    {"STUTTER", pattern_bits("xxxx----xxxxx-x-")},
}};

int index_param(float v, int count, int fallback) noexcept
{
    if (std::isnan(v)) {
        return fallback;
    }
    return static_cast<int>(std::lround(std::clamp(v, 0.0f, static_cast<float>(count - 1))));
}

float clamp_param(float v, float lo, float hi, float fallback) noexcept
{
    return std::isnan(v) ? fallback : std::clamp(v, lo, hi);
}

} // namespace

double ChopEffect::rate_beats(int rate_index) noexcept
{
    const int r = std::clamp(rate_index, 0, rate_count - 1);
    const double straight = 0.5 / static_cast<double>(1 << (r / 2)); // 1/8, 1/16, 1/32
    return r % 2 == 0 ? straight : straight * 2.0 / 3.0;
}

const char* ChopEffect::rate_name(int rate_index) noexcept
{
    static constexpr std::array<const char*, rate_count> names{"1/8", "1/8T", "1/16", "1/16T", "1/32", "1/32T"};
    return rate_index >= 0 && rate_index < rate_count ? names[static_cast<std::size_t>(rate_index)] : "?";
}

const char* ChopEffect::pattern_name(int pattern_index) noexcept
{
    if (pattern_index == pattern_user) {
        return "USER";
    }
    return pattern_index > 0 && pattern_index < pattern_count ? presets[static_cast<std::size_t>(pattern_index - 1)].name
                                                              : "?";
}

std::uint16_t ChopEffect::preset_steps(int pattern_index) noexcept
{
    return pattern_index > 0 && pattern_index < pattern_count
               ? presets[static_cast<std::size_t>(pattern_index - 1)].steps
               : std::uint16_t{0};
}

int ChopEffect::rate_of(const EffectParams& params) noexcept
{
    return index_param(params.values[rate], rate_count, default_rate);
}

int ChopEffect::pattern_of(const EffectParams& params) noexcept
{
    return index_param(params.values[pattern], pattern_count, default_pattern);
}

std::uint16_t ChopEffect::user_steps_of(const EffectParams& params) noexcept
{
    const float v = params.values[steps];
    return std::isnan(v) ? preset_steps(default_pattern)
                         : static_cast<std::uint16_t>(std::lround(std::clamp(v, 0.0f, max_steps)));
}

std::uint16_t ChopEffect::steps_of(const EffectParams& params) noexcept
{
    const int p = pattern_of(params);
    return p == pattern_user ? user_steps_of(params) : preset_steps(p);
}

int ChopEffect::loop_steps(int rate_index, std::uint32_t beats_per_bar) noexcept
{
    const double bar = static_cast<double>(beats_per_bar > 0 ? beats_per_bar : 4u);
    const double step = rate_beats(rate_index);
    const double bars = std::max(1.0, std::floor(step_count * step / bar + 1e-9));
    return static_cast<int>(std::lround(bars * bar / step));
}

ChopEffect::Place ChopEffect::place(double beat, int rate_index, std::uint32_t beats_per_bar,
                                    double swing_amount) noexcept
{
    const double step = rate_beats(rate_index);
    const int count = loop_steps(rate_index, beats_per_bar);
    const double loop = static_cast<double>(count) * step;
    const double start = std::floor(beat / loop) * loop;
    const double at = beat - start; // into the loop
    // The pair of steps it is in: the second one starts late. A loop of an
    // odd count ends with a step of its own.
    const int first = std::clamp(static_cast<int>(std::floor(at / (2.0 * step))) * 2, 0, (count - 1) / 2 * 2);
    const double begin = static_cast<double>(first) * step;
    if (first + 1 >= count) {
        return {first % step_count, start + begin, start + loop};
    }
    const double middle = begin + step * (1.0 + swing_amount);
    if (at < middle) {
        return {first % step_count, start + begin, start + middle};
    }
    return {(first + 1) % step_count, start + middle, start + begin + 2.0 * step};
}

void ChopEffect::prepare(double sample_rate, std::uint32_t /*max_block*/)
{
    rate_hz_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    ramp_frames_ = static_cast<std::uint32_t>(std::lround(ramp_seconds * rate_hz_));
    reset();
}

void ChopEffect::reset() noexcept
{
    primed_ = false;
    open_ = 1.0f;
    playing_ = {};
}

void ChopEffect::set_params(const EffectParams& params) noexcept
{
    const auto& v = params.values;
    rate_ = rate_of(params);
    steps_ = steps_of(params);
    smooth_frames_ =
        static_cast<double>(clamp_param(v[smooth], min_smooth_ms, max_smooth_ms, default_smooth_ms)) * 0.001 * rate_hz_;
    swing_ = static_cast<double>(clamp_param(v[swing], 0.0f, max_swing, 0.0f));
    const float d = clamp_param(v[depth], 0.0f, 1.0f, default_depth);
    if (primed_) {
        depth_.go(d, ramp_frames_);
    } else {
        depth_.jump(d);
    }
}

// Frames [from, to) of the call: one step, the gain moving to `target` by at
// most `move` a frame.
void ChopEffect::run(float* left, float* right, std::uint32_t from, std::uint32_t to, float target, float move) noexcept
{
    std::uint32_t i = from;
    for (; i < to && (open_ != target || i < depth_.left); ++i) {
        open_ = target > open_ ? std::min(open_ + move, target) : std::max(open_ - move, target);
        const float gain = 1.0f - depth_.at(i) * (1.0f - open_ * open_ * (3.0f - 2.0f * open_));
        left[i] *= gain;
        right[i] *= gain;
    }
    const float gain = 1.0f - depth_.target * (1.0f - target);
    if (gain == 1.0f) {
        return; // open, or DEPTH 0: as it is
    }
    for (; i < to; ++i) {
        left[i] *= gain;
        right[i] *= gain;
    }
}

void ChopEffect::process(float* left, float* right, std::uint32_t frames) noexcept
{
    // Without segments (no engine): one line over the call.
    const BeatSegment line{time_.offset, time_.beat_position, time_.beats_per_frame, time_.beats_per_bar,
                           std::max(time_.meter_beat, time_.play_beat)};
    const BeatSegment* const segments = time_.segment_count > 0 ? time_.segments : &line;
    const std::uint32_t count = time_.segment_count > 0 ? time_.segment_count : 1u;

    std::uint32_t s = 0;
    std::uint32_t i = 0;
    while (i < frames) {
        const std::uint32_t at = time_.offset + i; // in the engine's block
        while (s + 1 < count && segments[s + 1].frame <= at) {
            ++s;
        }
        const BeatSegment& g = segments[s];
        std::uint32_t end = s + 1 < count ? std::min(frames, segments[s + 1].frame - time_.offset) : frames;
        const double into = static_cast<double>(at) - static_cast<double>(g.frame);
        const double beat = g.beat - g.origin + into * g.beats_per_frame + beat_slack;
        const Place p = place(beat, rate_, g.beats_per_bar, swing_);
        double edge = smooth_frames_;
        if (g.beats_per_frame > 0.0) {
            edge = std::min(edge, (p.end - p.begin) / g.beats_per_frame);
            const double left_in_step = std::max(1.0, std::ceil((p.end - beat) / g.beats_per_frame));
            if (left_in_step < static_cast<double>(end - i)) {
                end = i + static_cast<std::uint32_t>(left_in_step);
            }
        }
        const float target = ((steps_ >> p.step) & 1) != 0 ? 1.0f : 0.0f;
        if (!primed_) {
            primed_ = true;
            open_ = target;
        }
        run(left, right, i, end, target, static_cast<float>(1.0 / std::max(1.0, edge)));
        playing_ = {static_cast<std::int8_t>(p.step), steps_};
        i = end;
    }
    depth_.advance(frames);
}

void ChopEffect::copy_state_from(const Effect& other) noexcept
{
    const auto& o = static_cast<const ChopEffect&>(other);
    primed_ = o.primed_;
    open_ = o.open_;
    depth_ = o.depth_;
    playing_ = o.playing_;
    time_ = o.time_;
}

} // namespace pun::engine
