// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/return_delay.hpp>

#include <pun/engine/mod_params.hpp>

#include <algorithm>
#include <cmath>

namespace pun::engine {

namespace {

constexpr std::array<DelayParamInfo, delay_param_count> infos{{
    {0.0f, 1.0f, 0.0f, "Sync/Free", ""},
    {0.0f, 4.0f, 2.0f, "Division", ""},
    {0.0f, 2.0f, 2.0f, "Feel", ""},
    {1.0f, 2000.0f, 375.0f, "Time", "ms"},
    {0.0f, ReturnDelay::max_feedback, 0.35f, "Fdbk", ""},
    {ReturnDelay::min_hz, ReturnDelay::max_hz, 80.0f, "HP", "Hz"},
    {ReturnDelay::min_hz, ReturnDelay::max_hz, 8000.0f, "LP", "Hz"},
    {0.0f, 1.0f, 1.0f, "Mix", ""},
    {0.0f, 1.0f, 0.0f, "PING/ST", ""},
    {0.0f, 1.0f, 1.0f, "Tail on Stop", ""},
}};

constexpr double pi = 3.14159265358979323846;
constexpr std::uint32_t mask = ReturnDelay::buffer_frames - 1;
constexpr float flush = 1e-20f;

std::size_t index(DelayParam p) noexcept
{
    return static_cast<std::size_t>(p);
}

bool is_switch(DelayParam p) noexcept
{
    return p == DelayParam::time_mode || p == DelayParam::division || p == DelayParam::feel ||
           p == DelayParam::ping_pong || p == DelayParam::tail_on_stop;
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
    constexpr double k = 1.41421356237309505; // Q 0.707
    const double a1 = 1.0 / (1.0 + g * (g + k));
    const double a2 = g * a1;
    return {static_cast<float>(a1), static_cast<float>(a2), static_cast<float>(g * a2)};
}

constexpr float svf_k = 1.41421356237309505f;

} // namespace

const DelayParamInfo& delay_param_info(DelayParam p) noexcept
{
    return infos[std::min(index(p), delay_param_count - 1)];
}

ReturnDelay::ReturnDelay() noexcept
{
    for (std::size_t i = 0; i < delay_param_count; ++i) {
        params_[i].store(infos[i].def, std::memory_order_relaxed);
    }
}

bool ReturnDelay::set_param(DelayParam p, float value) noexcept
{
    if (index(p) >= delay_param_count || !(value == value)) {
        return false;
    }
    const DelayParamInfo& info = infos[index(p)];
    float v = std::clamp(value, info.min, info.max);
    if (is_switch(p)) {
        v = std::round(v);
    }
    params_[index(p)].store(v, std::memory_order_relaxed);
    return true;
}

double ReturnDelay::synced_ms(int division, int feel, double tempo_bpm) noexcept
{
    const double bpm = tempo_bpm > 0.0 ? tempo_bpm : 120.0;
    return TremoloEffect::cycle_beats(division, feel) * 60000.0 / bpm;
}

ReturnDelayStatus ReturnDelay::status(double tempo_bpm) const noexcept
{
    ReturnDelayStatus s;
    s.on = on();
    for (std::size_t i = 0; i < delay_param_count; ++i) {
        s.params[i] = params_[i].load(std::memory_order_relaxed);
    }
    const int division = static_cast<int>(s.params[index(DelayParam::division)]);
    const int feel = static_cast<int>(s.params[index(DelayParam::feel)]);
    s.division_name = TremoloEffect::division_name(division, feel);
    const double ms = s.params[index(DelayParam::time_mode)] >= 0.5f ? s.params[index(DelayParam::free_ms)]
                                                                     : synced_ms(division, feel, tempo_bpm);
    s.time_ms = static_cast<float>(std::clamp(ms, min_ms, max_ms));
    return s;
}

void ReturnDelay::prepare(double sample_rate)
{
    if (buffer_.size() != 2 * static_cast<std::size_t>(buffer_frames)) {
        buffer_.assign(2 * static_cast<std::size_t>(buffer_frames), 0.0f);
    }
    rate_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    // The longest time, within the buffer (above 192 kHz it is shorter).
    max_frames_ = std::min(max_ms * 0.001 * rate_, static_cast<double>(buffer_frames - 8));
    min_frames_ = std::max(min_ms * 0.001 * rate_, 4.0);
    ramp_frames_ = std::max<std::uint32_t>(static_cast<std::uint32_t>(std::lround(ramp_seconds * rate_)), 1);
    fade_frames_ = std::max<std::uint32_t>(static_cast<std::uint32_t>(std::lround(stop_fade_seconds * rate_)), 1);
    glide_a_ = 1.0 - std::exp(-1.0 / (glide_seconds * rate_));
    cutoff_a_ = 1.0 - std::exp(-static_cast<double>(chunk) / (cutoff_glide_seconds * rate_));
    head_ = 0;
    last_beats_per_frame_ = 0.0;
    was_playing_ = false;
    running_ = false;
    forget();
    idle_ = true;
    wet_.jump(on() ? 1.0f : 0.0f);
}

void ReturnDelay::forget() noexcept
{
    valid_from_ = head_;
    for (int s = 0; s < 2; ++s) {
        hp_[s] = Svf{};
        lp_[s] = Svf{};
    }
    stopping_ = false;
    kill_.jump(1.0f);
    quiet_frames_ = 0;
    primed_ = false;
}

void ReturnDelay::pick_up(const EffectTime& time, const float* mod) noexcept
{
    // Issue #116: the effective values under modulation (the base where a sum is 0).
    const auto get = [this, mod](DelayParam p) {
        const float v = params_[index(p)].load(std::memory_order_relaxed);
        const ModParamSpec* spec = mod != nullptr ? delay_mod_spec(index(p)) : nullptr;
        return spec != nullptr ? mod_effective(*spec, v, mod[index(p)]) : v;
    };
    double frames = 0.0;
    if (get(DelayParam::time_mode) >= 0.5f) {
        frames = static_cast<double>(get(DelayParam::free_ms)) * 0.001 * rate_;
    } else {
        if (time.beats_per_frame > 0.0) {
            last_beats_per_frame_ = time.beats_per_frame;
        }
        const double bpf = last_beats_per_frame_ > 0.0 ? last_beats_per_frame_ : 2.0 / rate_; // 120 bpm
        frames = TremoloEffect::cycle_beats(static_cast<int>(get(DelayParam::division)),
                                            static_cast<int>(get(DelayParam::feel))) /
                 bpf;
    }
    target_ = std::clamp(frames, min_frames_, max_frames_);

    hp_target_ = get(DelayParam::hp_hz);
    lp_target_ = get(DelayParam::lp_hz);
    const float hp_on = hp_target_ > min_hz ? 1.0f : 0.0f;
    const float lp_on = lp_target_ < max_hz ? 1.0f : 0.0f;
    const float ping = get(DelayParam::ping_pong) >= 0.5f ? 1.0f : 0.0f;
    if (!primed_) {
        // From silence: everything at its setting, nothing to glide from.
        primed_ = true;
        delay_ = target_;
        feedback_.jump(get(DelayParam::feedback));
        mix_.jump(get(DelayParam::mix));
        ping_.jump(ping);
        hp_on_.jump(hp_on);
        lp_on_.jump(lp_on);
        hp_oct_ = std::log2(static_cast<double>(hp_target_));
        lp_oct_ = std::log2(static_cast<double>(lp_target_));
    } else {
        feedback_.go(get(DelayParam::feedback), ramp_frames_);
        mix_.go(get(DelayParam::mix), ramp_frames_);
        ping_.go(ping, ramp_frames_);
        hp_on_.go(hp_on, ramp_frames_);
        lp_on_.go(lp_on, ramp_frames_);
    }
}

float ReturnDelay::tap(std::int64_t at, int side) const noexcept
{
    return at >= valid_from_
               ? buffer_[static_cast<std::size_t>(side) * buffer_frames + (static_cast<std::uint64_t>(at) & mask)]
               : 0.0f;
}

float ReturnDelay::read(double position, int side) const noexcept
{
    // 4-point Hermite (Catmull-Rom) at a fractional position.
    const double base = std::floor(position);
    const auto i = static_cast<std::int64_t>(base);
    const float f = static_cast<float>(position - base);
    float xm1;
    float x0;
    float x1;
    float x2;
    if (i - 1 >= valid_from_) {
        const float* b = buffer_.data() + static_cast<std::size_t>(side) * buffer_frames;
        xm1 = b[static_cast<std::uint64_t>(i - 1) & mask];
        x0 = b[static_cast<std::uint64_t>(i) & mask];
        x1 = b[static_cast<std::uint64_t>(i + 1) & mask];
        x2 = b[static_cast<std::uint64_t>(i + 2) & mask];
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

bool ReturnDelay::process(float* left, float* right, std::uint32_t frames, bool has_input, const EffectTime& time,
                          bool playing, const float* mod) noexcept
{
    const bool stopped_now = was_playing_ && !playing;
    was_playing_ = playing;
    wet_.go(on() ? 1.0f : 0.0f, ramp_frames_);
    pick_up(time, mod);

    if (wet_.settled() && wet_.value == 0.0f) {
        // OFF: not run; the return passes as it is. Back on, it starts clean.
        running_ = false;
        clear_ = false; // OFF: forgotten anyway
        if (!idle_) {
            forget();
            idle_ = true;
        }
        return has_input;
    }
    running_ = true;
    if (idle_ && !has_input) {
        delay_ = target_; // nothing to glide: silence in, silence out
        clear_ = false;   // idle: nothing held
        wet_.advance(frames);
        return false;
    }
    idle_ = false;

    if (clear_) { // PANIC HOLD (issue #53)
        clear_ = false;
        clearing_ = true;
        if (!stopping_) {
            stopping_ = true;
            stop_from_ = head_;
            kill_.go(0.0f, fade_frames_);
        }
    }
    if (stopped_now && params_[index(DelayParam::tail_on_stop)].load(std::memory_order_relaxed) < 0.5f &&
        !stopping_) {
        // Tail on Stop off: fade out, then forget what came before here.
        stopping_ = true;
        stop_from_ = head_;
        kill_.go(0.0f, fade_frames_);
    }

    float* buf_l = buffer_.data();
    float* buf_r = buffer_.data() + buffer_frames;
    float peak = 0.0f;
    std::uint32_t pos = 0;
    while (pos < frames) {
        const std::uint32_t n = std::min(chunk, frames - pos);
        hp_oct_ += (std::log2(static_cast<double>(hp_target_)) - hp_oct_) * cutoff_a_;
        lp_oct_ += (std::log2(static_cast<double>(lp_target_)) - lp_oct_) * cutoff_a_;
        const SvfCoefs hc = svf_coefs(std::exp2(hp_oct_), rate_);
        const SvfCoefs lc = svf_coefs(std::exp2(lp_oct_), rate_);
        for (std::uint32_t j = 0; j < n; ++j) {
            const std::uint32_t k = pos + j;
            // The read head glides (tape): a one-pole, at most 1 frame per frame.
            const double diff = target_ - delay_;
            if (diff != 0.0) {
                const double step = std::clamp(diff * glide_a_, -max_glide_speed, max_glide_speed);
                delay_ += step;
                if (std::abs(target_ - delay_) < 1e-6) {
                    delay_ = target_;
                }
            }
            const double at = static_cast<double>(head_) - delay_;
            float y[2] = {read(at, 0), read(at, 1)};
            const float hp_w = hp_on_.at(k);
            const float lp_w = lp_on_.at(k);
            for (int s = 0; s < 2; ++s) {
                // HP, then LP (TPT SVF), each blended with its input (OFF).
                const float x = y[s];
                Svf& h = hp_[s];
                float v3 = x - h.ic2;
                float v1 = hc.a1 * h.ic1 + hc.a2 * v3;
                float v2 = h.ic2 + hc.a2 * h.ic1 + hc.a3 * v3;
                h.ic1 = 2.0f * v1 - h.ic1;
                h.ic2 = 2.0f * v2 - h.ic2;
                const float hp = x - svf_k * v1 - v2;
                const float xh = x + hp_w * (hp - x);
                Svf& l = lp_[s];
                v3 = xh - l.ic2;
                v1 = lc.a1 * l.ic1 + lc.a2 * v3;
                v2 = l.ic2 + lc.a2 * l.ic1 + lc.a3 * v3;
                l.ic1 = 2.0f * v1 - l.ic1;
                l.ic2 = 2.0f * v2 - l.ic2;
                y[s] = xh + lp_w * (v2 - xh);
            }
            const float fb = stopping_ ? 0.0f : feedback_.at(k);
            const float f_l = saturate(fb * y[0]);
            const float f_r = saturate(fb * y[1]);
            const float in_l = left[k];
            const float in_r = right[k];
            const float in_m = 0.5f * (in_l + in_r);
            const float p = ping_.at(k);
            const float st_l = in_l + f_l;
            const float st_r = in_r + f_r;
            float w_l = st_l + p * ((in_m + f_r) - st_l);
            float w_r = st_r + p * (f_l - st_r);
            w_l = std::abs(w_l) < flush ? 0.0f : w_l;
            w_r = std::abs(w_r) < flush ? 0.0f : w_r;
            const std::size_t slot = static_cast<std::uint64_t>(head_) & mask;
            buf_l[slot] = w_l;
            buf_r[slot] = w_r;
            ++head_;
            const float kg = kill_.at(k);
            const float m = wet_.at(k) * mix_.at(k);
            const float out_l = in_l + m * (kg * y[0] - in_l);
            const float out_r = in_r + m * (kg * y[1] - in_r);
            left[k] = out_l;
            right[k] = out_r;
            peak = std::max({peak, std::abs(w_l), std::abs(w_r), std::abs(y[0]), std::abs(y[1])});
        }
        for (int s = 0; s < 2; ++s) { // no denormals in long tails
            for (Svf* f : {&hp_[s], &lp_[s]}) {
                f->ic1 = std::abs(f->ic1) < flush ? 0.0f : f->ic1;
                f->ic2 = std::abs(f->ic2) < flush ? 0.0f : f->ic2;
            }
        }
        pos += n;
    }
    wet_.advance(frames);
    mix_.advance(frames);
    feedback_.advance(frames);
    ping_.advance(frames);
    hp_on_.advance(frames);
    lp_on_.advance(frames);
    kill_.advance(frames);

    if (stopping_ && kill_.settled()) {
        if (kill_.value == 0.0f) {
            // Faded out: what came before the stop reads as silence from
            // here (PANIC HOLD: everything, up to now).
            if (clearing_) {
                forget();
                kill_.jump(0.0f);
                clearing_ = false;
            } else {
                valid_from_ = stop_from_;
            }
            for (int s = 0; s < 2; ++s) {
                hp_[s] = Svf{};
                lp_[s] = Svf{};
            }
            stopping_ = false;
            kill_.go(1.0f, fade_frames_);
        }
    }

    if (has_input || peak >= silence) {
        quiet_frames_ = 0;
    } else {
        quiet_frames_ += frames;
        if (static_cast<double>(quiet_frames_) > std::max(delay_, target_) + chunk && !stopping_) {
            forget(); // idle: nothing left to sound
            idle_ = true;
        }
    }
    return true;
}

} // namespace pun::engine
