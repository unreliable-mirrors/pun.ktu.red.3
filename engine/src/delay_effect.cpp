// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// DELAY as a TRACK FX (issue #217, ADR 0245). The DSP is the return delay's
// (ReturnDelay, ADR 0090; removed by #221), in a slot: the ON / OFF and Mix ramps are
// the chain's, the transport comes with the grid's time (EffectTime), and
// the lines are sized for the rate in use.

#include <pun/engine/delay_effect.hpp>

#include <algorithm>
#include <cmath>

namespace pun::engine {

namespace {

constexpr double pi = 3.14159265358979323846;
constexpr float flush = 1e-20f;
constexpr float svf_k = 1.41421356237309505f; // Q 0.707

int choice(float v, int count, int fallback) noexcept
{
    if (!(v == v)) {
        return fallback;
    }
    const long r = std::lround(std::clamp(v, 0.0f, static_cast<float>(count - 1)));
    return static_cast<int>(r);
}

float clamped(float v, float lo, float hi, float fallback) noexcept
{
    return v == v ? std::clamp(v, lo, hi) : fallback;
}

// Linear up to full scale, then 1 + tanh(|x| - 1): ceiling 2.
float saturate(float x) noexcept
{
    const float a = x < 0.0f ? -x : x;
    if (a <= 1.0f) {
        return x;
    }
    const float s = 1.0f + std::tanh(a - 1.0f);
    return x < 0.0f ? -s : s;
}

struct SvfCoefs {
    float a1;
    float a2;
    float a3;
};

SvfCoefs svf_coefs(double hz, double rate) noexcept
{
    const double g = std::tan(pi * std::min(hz, 0.49 * rate) / rate);
    constexpr double k = 1.41421356237309505;
    const double a1 = 1.0 / (1.0 + g * (g + k));
    const double a2 = g * a1;
    return {static_cast<float>(a1), static_cast<float>(a2), static_cast<float>(g * a2)};
}

} // namespace

double DelayEffect::rate_beats(int rate_index) noexcept
{
    const int r = std::clamp(rate_index, 0, rate_count - 1);
    return TremoloEffect::cycle_beats(r / TremoloEffect::feel_count, r % TremoloEffect::feel_count);
}

const char* DelayEffect::rate_name(int rate_index) noexcept
{
    if (rate_index < 0 || rate_index >= rate_count) {
        return "?";
    }
    return TremoloEffect::division_name(rate_index / TremoloEffect::feel_count,
                                        rate_index % TremoloEffect::feel_count);
}

double DelayEffect::time_ms(const EffectParams& params, double tempo_bpm) noexcept
{
    const auto& v = params.values;
    double ms = 0.0;
    if (choice(v[time_mode], 2, 0) == 1) {
        ms = clamped(v[free_ms], min_ms, max_ms, default_ms);
    } else {
        const double bpm = tempo_bpm > 0.0 ? tempo_bpm : 120.0;
        ms = rate_beats(choice(v[rate], rate_count, default_rate)) * 60000.0 / bpm;
    }
    return std::clamp(ms, static_cast<double>(min_ms), static_cast<double>(max_ms));
}

std::uint32_t DelayEffect::line_frames(double sample_rate) noexcept
{
    const double sr = sample_rate > 0.0 ? sample_rate : 48000.0;
    const auto need = static_cast<std::uint64_t>(std::ceil(static_cast<double>(max_ms) * 0.001 * sr)) + 8;
    std::uint64_t n = 1;
    while (n < need) {
        n <<= 1;
    }
    return static_cast<std::uint32_t>(n);
}

void DelayEffect::prepare(double sample_rate, std::uint32_t /*max_block*/)
{
    rate_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    const std::uint32_t n = line_frames(rate_);
    if (line_frames_ != n || line_[0].size() != n) {
        for (auto& line : line_) {
            std::vector<float>(n, 0.0f).swap(line); // the old size is freed
        }
    }
    line_frames_ = n;
    mask_ = n - 1;
    max_frames_ = std::min(static_cast<double>(max_ms) * 0.001 * rate_, static_cast<double>(n - 8));
    min_frames_ = std::max(static_cast<double>(min_ms) * 0.001 * rate_, 4.0);
    ramp_frames_ = std::max<std::uint32_t>(static_cast<std::uint32_t>(std::lround(ramp_seconds * rate_)), 1);
    fade_frames_ = std::max<std::uint32_t>(static_cast<std::uint32_t>(std::lround(stop_fade_seconds * rate_)), 1);
    glide_a_ = 1.0 - std::exp(-1.0 / (glide_seconds * rate_));
    cutoff_a_ = 1.0 - std::exp(-static_cast<double>(chunk) / (cutoff_glide_seconds * rate_));
    s_.head = 0;
    s_.last_beats_per_frame = 0.0;
    s_.was_playing = false;
    s_.stop_pending = false;
    forget();
    s_.idle = true;
}

void DelayEffect::forget() noexcept
{
    s_.valid_from = s_.head;
    for (int s = 0; s < 2; ++s) {
        s_.hp[s] = Svf{};
        s_.lp[s] = Svf{};
    }
    s_.stopping = false;
    s_.kill.jump(1.0f);
    s_.quiet_frames = 0;
    s_.primed = false;
}

void DelayEffect::reset() noexcept
{
    forget();
    s_.idle = true;
    s_.stop_pending = false;
    s_.delay = s_.target;
}

void DelayEffect::set_params(const EffectParams& params) noexcept
{
    const auto& v = params.values;
    s_.free = choice(v[time_mode], 2, 0) == 1;
    s_.rate_index = choice(v[rate], rate_count, default_rate);
    s_.ms = clamped(v[free_ms], min_ms, max_ms, default_ms);
    s_.feedback = clamped(v[feedback], 0.0f, max_feedback, default_feedback);
    s_.hp_hz = clamped(v[hp_hz], min_hz, max_hz, default_hp_hz);
    s_.lp_hz = clamped(v[lp_hz], min_hz, max_hz, default_lp_hz);
    s_.ping = choice(v[ping_pong], 2, 0) == 1;
    s_.tail_on_stop = choice(v[tail_on_stop], 2, 1) == 1;
}

void DelayEffect::set_time(const EffectTime& time) noexcept
{
    s_.time = time;
    if (s_.was_playing && !time.playing) {
        s_.stop_pending = true;
    }
    s_.was_playing = time.playing;
}

void DelayEffect::pick_up() noexcept
{
    double frames = 0.0;
    if (s_.free) {
        frames = static_cast<double>(s_.ms) * 0.001 * rate_;
    } else {
        if (s_.time.beats_per_frame > 0.0) {
            s_.last_beats_per_frame = s_.time.beats_per_frame;
        }
        const double bpf = s_.last_beats_per_frame > 0.0 ? s_.last_beats_per_frame : 2.0 / rate_; // 120 bpm
        frames = rate_beats(s_.rate_index) / bpf;
    }
    s_.target = std::clamp(frames, min_frames_, max_frames_);

    const float hp_on = s_.hp_hz > min_hz ? 1.0f : 0.0f;
    const float lp_on = s_.lp_hz < max_hz ? 1.0f : 0.0f;
    const float ping = s_.ping ? 1.0f : 0.0f;
    if (!s_.primed) {
        // From silence: everything at its setting, nothing to glide from.
        s_.primed = true;
        s_.delay = s_.target;
        s_.feedback_ramp.jump(s_.feedback);
        s_.ping_ramp.jump(ping);
        s_.hp_on.jump(hp_on);
        s_.lp_on.jump(lp_on);
        s_.hp_oct = std::log2(static_cast<double>(s_.hp_hz));
        s_.lp_oct = std::log2(static_cast<double>(s_.lp_hz));
    } else {
        s_.feedback_ramp.go(s_.feedback, ramp_frames_);
        s_.ping_ramp.go(ping, ramp_frames_);
        s_.hp_on.go(hp_on, ramp_frames_);
        s_.lp_on.go(lp_on, ramp_frames_);
    }
}

float DelayEffect::tap(std::int64_t at, int side) const noexcept
{
    return at >= s_.valid_from ? line_[side][static_cast<std::uint64_t>(at) & mask_] : 0.0f;
}

float DelayEffect::read(double position, int side) const noexcept
{
    // 4-point Hermite (Catmull-Rom) at a fractional position.
    const double base = std::floor(position);
    const auto i = static_cast<std::int64_t>(base);
    const float f = static_cast<float>(position - base);
    float xm1;
    float x0;
    float x1;
    float x2;
    if (i - 1 >= s_.valid_from) {
        const float* b = line_[side].data();
        xm1 = b[static_cast<std::uint64_t>(i - 1) & mask_];
        x0 = b[static_cast<std::uint64_t>(i) & mask_];
        x1 = b[static_cast<std::uint64_t>(i + 1) & mask_];
        x2 = b[static_cast<std::uint64_t>(i + 2) & mask_];
    } else {
        xm1 = tap(i - 1, side);
        x0 = tap(i, side);
        x1 = tap(i + 1, side);
        x2 = tap(i + 2, side);
    }
    const float c1 = 0.5f * (x1 - xm1);
    const float c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
    const float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
    return ((c3 * f + c2) * f + c1) * f + x0;
}

void DelayEffect::process(float* left, float* right, std::uint32_t frames) noexcept
{
    if (line_frames_ == 0) { // not prepared: no lines, no sound
        std::fill_n(left, frames, 0.0f);
        std::fill_n(right, frames, 0.0f);
        return;
    }
    pick_up();
    const bool stopped_now = s_.stop_pending;
    s_.stop_pending = false;
    if (s_.idle) {
        float in = 0.0f;
        for (std::uint32_t i = 0; i < frames; ++i) {
            in = std::max({in, std::abs(left[i]), std::abs(right[i])});
        }
        if (in < silence) {
            // Nothing held, nothing coming: silence out, the time at its setting.
            s_.delay = s_.target;
            std::fill_n(left, frames, 0.0f);
            std::fill_n(right, frames, 0.0f);
            return;
        }
        s_.idle = false;
    }
    if (stopped_now && !s_.tail_on_stop && !s_.stopping) {
        // Tail on Stop off: fade out, then forget what came before here.
        s_.stopping = true;
        s_.stop_from = s_.head;
        s_.kill.go(0.0f, fade_frames_);
    }

    float* buf_l = line_[0].data();
    float* buf_r = line_[1].data();
    float peak = 0.0f;
    std::uint32_t pos = 0;
    while (pos < frames) {
        const std::uint32_t n = std::min(chunk, frames - pos);
        s_.hp_oct += (std::log2(static_cast<double>(s_.hp_hz)) - s_.hp_oct) * cutoff_a_;
        s_.lp_oct += (std::log2(static_cast<double>(s_.lp_hz)) - s_.lp_oct) * cutoff_a_;
        const SvfCoefs hc = svf_coefs(std::exp2(s_.hp_oct), rate_);
        const SvfCoefs lc = svf_coefs(std::exp2(s_.lp_oct), rate_);
        for (std::uint32_t j = 0; j < n; ++j) {
            const std::uint32_t k = pos + j;
            // The read head glides (tape): a one-pole, at most 1 frame per frame.
            const double diff = s_.target - s_.delay;
            if (diff != 0.0) {
                const double step = std::clamp(diff * glide_a_, -max_glide_speed, max_glide_speed);
                s_.delay += step;
                if (std::abs(s_.target - s_.delay) < 1e-6) {
                    s_.delay = s_.target;
                }
            }
            const double at = static_cast<double>(s_.head) - s_.delay;
            float y[2] = {read(at, 0), read(at, 1)};
            const float hp_w = s_.hp_on.at(k);
            const float lp_w = s_.lp_on.at(k);
            for (int s = 0; s < 2; ++s) {
                // HP, then LP (TPT SVF), each blended with its input (OFF).
                const float x = y[s];
                Svf& h = s_.hp[s];
                float v3 = x - h.ic2;
                float v1 = hc.a1 * h.ic1 + hc.a2 * v3;
                float v2 = h.ic2 + hc.a2 * h.ic1 + hc.a3 * v3;
                h.ic1 = 2.0f * v1 - h.ic1;
                h.ic2 = 2.0f * v2 - h.ic2;
                const float hp = x - svf_k * v1 - v2;
                const float xh = x + hp_w * (hp - x);
                Svf& l = s_.lp[s];
                v3 = xh - l.ic2;
                v1 = lc.a1 * l.ic1 + lc.a2 * v3;
                v2 = l.ic2 + lc.a2 * l.ic1 + lc.a3 * v3;
                l.ic1 = 2.0f * v1 - l.ic1;
                l.ic2 = 2.0f * v2 - l.ic2;
                y[s] = xh + lp_w * (v2 - xh);
            }
            const float fb = s_.stopping ? 0.0f : s_.feedback_ramp.at(k);
            const float f_l = saturate(fb * y[0]);
            const float f_r = saturate(fb * y[1]);
            const float in_l = left[k];
            const float in_r = right[k];
            const float in_m = 0.5f * (in_l + in_r);
            const float p = s_.ping_ramp.at(k);
            const float st_l = in_l + f_l;
            const float st_r = in_r + f_r;
            float w_l = st_l + p * ((in_m + f_r) - st_l);
            float w_r = st_r + p * (f_l - st_r);
            w_l = std::abs(w_l) < flush ? 0.0f : w_l;
            w_r = std::abs(w_r) < flush ? 0.0f : w_r;
            const std::size_t slot = static_cast<std::uint64_t>(s_.head) & mask_;
            buf_l[slot] = w_l;
            buf_r[slot] = w_r;
            ++s_.head;
            const float kg = s_.kill.at(k);
            left[k] = kg * y[0];
            right[k] = kg * y[1];
            peak = std::max({peak, std::abs(in_l), std::abs(in_r), std::abs(w_l), std::abs(w_r), std::abs(y[0]),
                             std::abs(y[1])});
        }
        for (int s = 0; s < 2; ++s) { // no denormals in long tails
            for (Svf* f : {&s_.hp[s], &s_.lp[s]}) {
                f->ic1 = std::abs(f->ic1) < flush ? 0.0f : f->ic1;
                f->ic2 = std::abs(f->ic2) < flush ? 0.0f : f->ic2;
            }
        }
        pos += n;
    }
    s_.feedback_ramp.advance(frames);
    s_.ping_ramp.advance(frames);
    s_.hp_on.advance(frames);
    s_.lp_on.advance(frames);
    s_.kill.advance(frames);

    if (s_.stopping && s_.kill.settled() && s_.kill.value == 0.0f) {
        // Faded out: what came before the stop reads as silence from here.
        s_.valid_from = s_.stop_from;
        for (int s = 0; s < 2; ++s) {
            s_.hp[s] = Svf{};
            s_.lp[s] = Svf{};
        }
        s_.stopping = false;
        s_.kill.go(1.0f, fade_frames_);
    }

    if (peak >= silence) {
        s_.quiet_frames = 0;
    } else {
        s_.quiet_frames += frames;
        if (static_cast<double>(s_.quiet_frames) > std::max(s_.delay, s_.target) + chunk && !s_.stopping) {
            forget(); // idle: nothing left to sound
            s_.idle = true;
        }
    }
}

void DelayEffect::copy_state_from(const Effect& other) noexcept
{
    const auto& o = static_cast<const DelayEffect&>(other);
    s_ = o.s_;
    if (line_frames_ == 0 || line_frames_ != o.line_frames_) { // not prepared alike: start from silence
        forget();
        s_.idle = true;
        return;
    }
    if (s_.idle) {
        return; // nothing held
    }
    // What a read can reach: the longest time, plus the Hermite's taps.
    const std::int64_t reach = static_cast<std::int64_t>(max_frames_) + 8;
    const std::int64_t from = std::max(o.s_.valid_from, o.s_.head - reach);
    s_.valid_from = from;
    const auto count = static_cast<std::size_t>(std::max<std::int64_t>(o.s_.head - from, 0));
    const std::size_t start = static_cast<std::uint64_t>(from) & mask_;
    const std::size_t first = std::min(count, static_cast<std::size_t>(line_frames_) - start);
    for (int s = 0; s < 2; ++s) {
        std::copy_n(o.line_[s].data() + start, first, line_[s].data() + start);
        std::copy_n(o.line_[s].data(), count - first, line_[s].data());
    }
}

} // namespace pun::engine
