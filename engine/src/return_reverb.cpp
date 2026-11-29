// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/return_reverb.hpp>

#include <pun/engine/mod_params.hpp>

#include <algorithm>
#include <cmath>

namespace pun::engine {

namespace {

constexpr std::array<ReverbParamInfo, reverb_param_count> infos{{
    {0.0f, 1.0f, 0.5f, "Size", ""},
    {0.2f, 20.0f, 2.0f, "Decay", "s"},
    {0.0f, static_cast<float>(ReturnReverb::max_pre_ms), 10.0f, "Pre", "ms"},
    {0.0f, 1.0f, 0.4f, "Damp", ""},
    {0.0f, 1.0f, 1.0f, "Width", ""},
    {0.0f, 1.0f, 0.0f, "Freeze", ""},
    {0.0f, 1.0f, 1.0f, "Tail on Stop", ""},
}};

constexpr std::size_t lines = ReturnReverb::line_count;
constexpr float flush = 1e-20f;
constexpr double buffer_margin = 64.0; // frames above the longest line / Pre (reads at +2, primes above)

// The smallest power of two holding `frames` frames.
std::uint32_t ring_size(double frames) noexcept
{
    std::uint32_t n = 1;
    while (static_cast<double>(n) < frames) {
        n <<= 1;
    }
    return n;
}

// Copies frames [from, to) of a ring of mask + 1 frames (absolute frame
// numbers, masked), from `src` to `dst`.
void copy_ring(float* dst, const float* src, std::uint64_t mask, std::int64_t from, std::int64_t to) noexcept
{
    while (from < to) {
        const std::uint64_t at = static_cast<std::uint64_t>(from) & mask;
        const std::int64_t n = std::min<std::int64_t>(to - from, static_cast<std::int64_t>(mask + 1 - at));
        std::copy_n(src + at, n, dst + at);
        from += n;
    }
}
constexpr float side_gain = 0.35355339059327373f; // 1 / sqrt(8): 8 lines per side, in and out
constexpr float matrix_gain = 0.25f;              // 1 / sqrt(16), exact
// Fixed sign patterns: the input into each line, each line into the output.
constexpr std::array<float, lines> in_sign{1, 1, -1, 1, 1, -1, -1, -1, 1, -1, 1, 1, -1, 1, -1, -1};
constexpr std::array<float, lines> out_sign{1, -1, 1, 1, -1, -1, 1, 1, -1, 1, -1, 1, 1, -1, -1, 1};

std::size_t index(ReverbParam p) noexcept
{
    return static_cast<std::size_t>(p);
}

bool is_switch(ReverbParam p) noexcept
{
    return p == ReverbParam::freeze || p == ReverbParam::tail_on_stop;
}

bool is_prime(std::uint32_t n) noexcept
{
    if (n < 2) {
        return false;
    }
    if (n % 2 == 0) {
        return n == 2;
    }
    for (std::uint32_t d = 3; d * d <= n; d += 2) {
        if (n % d == 0) {
            return false;
        }
    }
    return true;
}

std::uint32_t nearest_prime(std::uint32_t n) noexcept
{
    for (std::uint32_t d = 0; d < n; ++d) {
        if (is_prime(n - d)) {
            return n - d;
        }
        if (is_prime(n + d)) {
            return n + d;
        }
    }
    return 2;
}

std::uint32_t next_prime(std::uint32_t n) noexcept // the first prime above n
{
    std::uint32_t p = n + 1;
    while (!is_prime(p)) {
        ++p;
    }
    return p;
}

// In place, unnormalised: 4 stages of 8 butterflies.
void hadamard(std::array<float, lines>& x) noexcept
{
    for (std::size_t h = 1; h < lines; h *= 2) {
        for (std::size_t i = 0; i < lines; i += 2 * h) {
            for (std::size_t j = i; j < i + h; ++j) {
                const float a = x[j];
                const float b = x[j + h];
                x[j] = a + b;
                x[j + h] = a - b;
            }
        }
    }
}

float flushed(float x) noexcept
{
    return std::abs(x) < flush ? 0.0f : x;
}

// One frame of a tape glide: a one-pole (coefficient a), its speed limited
// to max_speed and at least min_glide_speed frames per frame, so it lands
// on the target exactly. True while it still moves.
bool glide(double& x, double target, double a, double max_speed) noexcept
{
    const double diff = target - x;
    if (std::abs(diff) <= ReturnReverb::min_glide_speed) {
        x = target;
        return false;
    }
    double step = std::clamp(diff * a, -max_speed, max_speed);
    if (std::abs(step) < ReturnReverb::min_glide_speed) {
        step = diff < 0.0 ? -ReturnReverb::min_glide_speed : ReturnReverb::min_glide_speed;
    }
    x += step;
    return true;
}

} // namespace

const ReverbParamInfo& reverb_param_info(ReverbParam p) noexcept
{
    return infos[std::min(index(p), reverb_param_count - 1)];
}

ReturnReverb::ReturnReverb() noexcept
{
    for (std::size_t i = 0; i < reverb_param_count; ++i) {
        params_[i].store(infos[i].def, std::memory_order_relaxed);
    }
}

bool ReturnReverb::set_param(ReverbParam p, float value) noexcept
{
    if (index(p) >= reverb_param_count || !(value == value)) {
        return false;
    }
    const ReverbParamInfo& info = infos[index(p)];
    float v = std::clamp(value, info.min, info.max);
    if (is_switch(p)) {
        v = std::round(v);
    }
    params_[index(p)].store(v, std::memory_order_relaxed);
    return true;
}

ReturnReverbStatus ReturnReverb::status() const noexcept
{
    ReturnReverbStatus s;
    s.on = on();
    for (std::size_t i = 0; i < reverb_param_count; ++i) {
        s.params[i] = params_[i].load(std::memory_order_relaxed);
    }
    return s;
}

void ReturnReverb::line_lengths(double size, double sample_rate, std::array<std::uint32_t, line_count>& out) noexcept
{
    const double rate = sample_rate > 0.0 ? sample_rate : 48000.0;
    const double scale = std::pow(min_scale, 1.0 - std::clamp(size, 0.0, 1.0));
    std::uint32_t previous = 0;
    for (std::size_t i = 0; i < line_count; ++i) {
        const double ms = min_line_ms * std::pow(max_line_ms / min_line_ms, static_cast<double>(i) / (line_count - 1));
        const double frames = std::clamp(ms * scale * 0.001 * rate, 8.0, static_cast<double>(line_frames - 8));
        std::uint32_t n = nearest_prime(static_cast<std::uint32_t>(std::lround(frames)));
        if (n <= previous) {
            n = next_prime(previous); // distinct (at very low rates)
        }
        n = std::min(n, line_frames - 8);
        out[i] = n;
        previous = n;
    }
}

void ReturnReverb::prepare(double sample_rate, double size_rate)
{
    rate_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    // Issue #218: the buffers for the rate asked (192 kHz: 2^15 and 2^16).
    const double sized = std::clamp(std::max(size_rate, rate_), 1000.0, max_rate);
    line_frames_ = std::min(ring_size(max_line_ms * 0.001 * sized + buffer_margin), line_frames);
    line_stride_ = line_frames_ + line_pad;
    pre_frames_ = std::min(ring_size(max_pre_ms * 0.001 * sized + buffer_margin), pre_frames);
    if (lines_.size() != line_count * static_cast<std::size_t>(line_stride_)) {
        lines_.assign(line_count * static_cast<std::size_t>(line_stride_), 0.0f);
    }
    if (pre_buffer_.size() != 2 * static_cast<std::size_t>(pre_frames_)) {
        pre_buffer_.assign(2 * static_cast<std::size_t>(pre_frames_), 0.0f);
    }
    ramp_frames_ = std::max<std::uint32_t>(static_cast<std::uint32_t>(std::lround(ramp_seconds * rate_)), 1);
    fade_frames_ = std::max<std::uint32_t>(static_cast<std::uint32_t>(std::lround(stop_fade_seconds * rate_)), 1);
    size_a_ = 1.0 - std::exp(-1.0 / (size_glide_seconds * rate_));
    pre_a_ = 1.0 - std::exp(-1.0 / (pre_glide_seconds * rate_));
    head_ = 0;
    last_size_ = -1.0f;
    was_playing_ = false;
    running_ = false;
    forget();
    idle_ = true;
    wet_.jump(on() ? 1.0f : 0.0f);
    pick_up();
    update_gains(0);
}

void ReturnReverb::forget() noexcept
{
    valid_from_ = head_;
    lp_.fill(0.0f);
    stopping_ = false;
    kill_.jump(1.0f);
    quiet_frames_ = 0;
    primed_ = false;
}

void ReturnReverb::pick_up(const float* mod) noexcept
{
    // Issue #116: the effective values under modulation (the base where a sum is 0).
    const auto get = [this, mod](ReverbParam p) {
        const float v = params_[index(p)].load(std::memory_order_relaxed);
        const ModParamSpec* spec = mod != nullptr ? reverb_mod_spec(index(p)) : nullptr;
        return spec != nullptr ? mod_effective(*spec, v, mod[index(p)]) : v;
    };
    const float size = get(ReverbParam::size);
    if (size != last_size_) {
        std::array<std::uint32_t, line_count> n{};
        line_lengths(size, rate_, n);
        for (std::size_t i = 0; i < line_count; ++i) {
            target_[i] = static_cast<double>(std::min(n[i], line_frames_ - 8));
        }
        last_size_ = size;
    }
    pre_target_ = std::min(std::round(static_cast<double>(get(ReverbParam::pre_delay)) * 0.001 * rate_),
                           static_cast<double>(pre_frames_ - 8));
    const float width = get(ReverbParam::width);
    const bool frozen = get(ReverbParam::freeze) >= 0.5f;
    const float input = frozen ? 0.0f : 1.0f;
    if (!primed_) {
        // From silence: everything at its setting, nothing to glide from.
        primed_ = true;
        length_ = target_;
        pre_ = pre_target_;
        width_.jump(width);
        input_.jump(input);
        gains_stale_ = true;
    } else {
        width_.go(width, ramp_frames_);
        input_.go(input, ramp_frames_);
    }
    const float decay = get(ReverbParam::decay);
    const float damp = get(ReverbParam::damp);
    if (decay != gains_decay_ || damp != gains_damp_ || frozen != gains_frozen_) {
        gains_decay_ = decay;
        gains_damp_ = damp;
        gains_frozen_ = frozen;
        gains_stale_ = true;
    }
}

void ReturnReverb::update_gains(std::uint32_t ramp) noexcept
{
    gains_stale_ = false;
    if (gains_frozen_) {
        gain_end_.fill(1.0f);
        pole_end_.fill(0.0f);
    } else {
        const double t0 = static_cast<double>(gains_decay_) * rate_; // RT60 in frames
        const double t_pi = t0 * (1.0 - max_damp_ratio * static_cast<double>(gains_damp_));
        for (std::size_t i = 0; i < line_count; ++i) {
            const double c0 = std::pow(10.0, -3.0 * length_[i] / t0);
            const double cpi = std::pow(10.0, -3.0 * length_[i] / t_pi);
            const double b = (c0 - cpi) / (c0 + cpi);
            gain_end_[i] = static_cast<float>(c0 * (1.0 - b));
            pole_end_[i] = static_cast<float>(b);
        }
    }
    if (ramp == 0) {
        gain_ = gain_end_;
        pole_ = pole_end_;
        gains_ramping_ = false;
        return;
    }
    // A linear ramp: a step in the loop gains would step every line's writes.
    const float per = 1.0f / static_cast<float>(ramp);
    for (std::size_t i = 0; i < line_count; ++i) {
        gain_step_[i] = (gain_end_[i] - gain_[i]) * per;
        pole_step_[i] = (pole_end_[i] - pole_[i]) * per;
    }
    gains_ramping_ = true;
}

bool ReturnReverb::process(float* left, float* right, std::uint32_t frames, bool has_input, bool playing,
                           const float* mod) noexcept
{
    const bool stopped_now = (was_playing_ && !playing) || stop_asked_;
    was_playing_ = playing;
    stop_asked_ = false;
    wet_.go(on() ? 1.0f : 0.0f, ramp_frames_);
    pick_up(mod);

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
        // Nothing to glide: silence in, silence out.
        clear_ = false; // idle: nothing held
        length_ = target_;
        pre_ = pre_target_;
        if (gains_stale_) {
            update_gains(0);
        }
        wet_.advance(frames);
        width_.advance(frames);
        input_.advance(frames);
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
    if (stopped_now && params_[index(ReverbParam::tail_on_stop)].load(std::memory_order_relaxed) < 0.5f &&
        !stopping_) {
        // Tail on Stop off: fade out, then forget what came before here.
        stopping_ = true;
        stop_from_ = head_;
        kill_.go(0.0f, fade_frames_);
    }

    bool gliding = false;
    double longest = 0.0;
    for (std::size_t i = 0; i < line_count; ++i) {
        gliding = gliding || length_[i] != target_[i];
        longest = std::max({longest, length_[i], target_[i]});
    }
    if (gliding || gains_stale_) {
        update_gains(frames); // from where the heads are at the block's start, ramped over it
    }

    const std::uint64_t lmask = line_frames_ - 1;
    const std::uint64_t pmask = pre_frames_ - 1;
    const std::size_t stride = line_stride_;
    float* const pre_l = pre_buffer_.data();
    float* const pre_r = pre_buffer_.data() + pre_frames_;
    float* const buf = lines_.data();
    // The pre-delay reads nothing from before the stop while fading (Tail on Stop off).
    const std::int64_t pre_floor = stopping_ ? std::max(valid_from_, stop_from_) : valid_from_;
    const auto pre_tap = [&](const float* b, std::int64_t at) {
        return at >= pre_floor ? b[static_cast<std::uint64_t>(at) & pmask] : 0.0f;
    };
    const auto line_tap = [&](std::size_t i, std::int64_t at) {
        return at >= valid_from_ ? buf[i * stride + (static_cast<std::uint64_t>(at) & lmask)] : 0.0f;
    };

    // Settled: the lengths in whole frames, and the furthest read back.
    std::array<std::int64_t, line_count> whole{};
    for (std::size_t i = 0; i < line_count; ++i) {
        whole[i] = static_cast<std::int64_t>(length_[i]);
    }
    const auto reach = static_cast<std::int64_t>(longest) + 2;

    // The loop's state in locals for the block (the writes into the lines
    // can't alias them, so they stay in registers).
    std::array<float, line_count> gain = gain_;
    std::array<float, line_count> pole = pole_;
    std::array<float, line_count> lp = lp_;
    const bool ramping = gains_ramping_;
    std::array<float, line_count> o{};
    std::array<float, line_count> z{};
    float peak = 0.0f;
    for (std::uint32_t k = 0; k < frames; ++k) {
        // Pre-delay: write the input (muted by Freeze), read it back Pre later.
        const float in_l = left[k];
        const float in_r = right[k];
        const float ig = input_.at(k);
        const std::size_t pslot = static_cast<std::uint64_t>(head_) & pmask;
        pre_l[pslot] = flushed(ig * in_l);
        pre_r[pslot] = flushed(ig * in_r);
        if (pre_ != pre_target_) {
            (void)glide(pre_, pre_target_, pre_a_, max_pre_speed);
        }
        float p_l;
        float p_r;
        {
            const double at = static_cast<double>(head_) - pre_;
            const double base = std::floor(at);
            const auto i = static_cast<std::int64_t>(base);
            const float f = static_cast<float>(at - base);
            p_l = pre_tap(pre_l, i);
            p_r = pre_tap(pre_r, i);
            if (f != 0.0f) {
                p_l += f * (pre_tap(pre_l, i + 1) - p_l);
                p_r += f * (pre_tap(pre_r, i + 1) - p_r);
            }
        }

        // The lines' reads: whole frames when settled, linear while gliding.
        if (!gliding) {
            if (head_ - reach >= valid_from_) { // every read is in the valid part: no checks
                for (std::size_t i = 0; i < line_count; ++i) {
                    o[i] = buf[i * stride + (static_cast<std::uint64_t>(head_ - whole[i]) & lmask)];
                }
            } else {
                for (std::size_t i = 0; i < line_count; ++i) {
                    o[i] = line_tap(i, head_ - whole[i]);
                }
            }
        } else {
            bool still = false;
            for (std::size_t i = 0; i < line_count; ++i) {
                double& len = length_[i];
                if (len != target_[i] && glide(len, target_[i], size_a_, max_size_speed)) {
                    still = true;
                }
                const double at = static_cast<double>(head_) - len;
                const double base = std::floor(at);
                const auto j = static_cast<std::int64_t>(base);
                const float f = static_cast<float>(at - base);
                const float x0 = line_tap(i, j);
                o[i] = f != 0.0f ? x0 + f * (line_tap(i, j + 1) - x0) : x0;
            }
            gliding = still;
        }

        // The output: even lines left, odd right, then Width (mid / side).
        float w_l = 0.0f;
        float w_r = 0.0f;
        for (std::size_t i = 0; i < line_count; i += 2) {
            w_l += out_sign[i] * o[i];
            w_r += out_sign[i + 1] * o[i + 1];
        }
        w_l *= side_gain;
        w_r *= side_gain;
        const float mid = 0.5f * (w_l + w_r);
        const float side = 0.5f * (w_l - w_r) * width_.at(k);
        const float kg = kill_.at(k);
        const float r_l = kg * (mid + side);
        const float r_r = kg * (mid - side);

        // The loop: damping, the Hadamard matrix, the input, written at the head.
        if (stopping_) {
            z.fill(0.0f);
        } else {
            for (std::size_t i = 0; i < line_count; ++i) {
                z[i] = gain[i] * o[i] + pole[i] * lp[i];
                lp[i] = z[i];
            }
            if (ramping) {
                for (std::size_t i = 0; i < line_count; ++i) {
                    gain[i] += gain_step_[i];
                    pole[i] += pole_step_[i];
                }
            }
            hadamard(z);
        }
        const float s_l = side_gain * p_l;
        const float s_r = side_gain * p_r;
        const std::size_t slot = static_cast<std::uint64_t>(head_) & lmask;
        float m = std::max(std::abs(r_l), std::abs(r_r));
        for (std::size_t i = 0; i < line_count; ++i) {
            const float w = flushed(matrix_gain * z[i] + in_sign[i] * ((i & 1u) != 0 ? s_r : s_l));
            buf[i * stride + slot] = w;
            m = std::max(m, std::abs(w));
        }
        ++head_;

        const float wg = wet_.at(k);
        // ON: exactly the reverb (wg 1); OFF: exactly the input.
        left[k] = wg * r_l + (1.0f - wg) * in_l;
        right[k] = wg * r_r + (1.0f - wg) * in_r;
        peak = std::max(peak, m);

        if ((k & (chunk - 1)) == chunk - 1) {
            for (float& s : lp) { // no denormals in long tails
                s = flushed(s);
            }
        }
    }
    wet_.advance(frames);
    width_.advance(frames);
    lp_ = lp;
    gain_ = gain;
    pole_ = pole;
    input_.advance(frames);
    kill_.advance(frames);
    if (gains_ramping_) { // landed exactly
        gain_ = gain_end_;
        pole_ = pole_end_;
        gains_ramping_ = false;
    }

    if (stopping_ && kill_.settled() && kill_.value == 0.0f) {
        // Faded out: what came before the stop reads as silence from here
        // (PANIC HOLD: everything, up to now).
        if (clearing_) {
            forget();
            kill_.jump(0.0f);
            clearing_ = false;
        } else {
            valid_from_ = stop_from_;
        }
        lp_.fill(0.0f);
        stopping_ = false;
        kill_.go(1.0f, fade_frames_);
    }

    if (has_input || peak >= silence) {
        quiet_frames_ = 0;
    } else {
        quiet_frames_ += frames;
        if (static_cast<double>(quiet_frames_) > longest + std::max(pre_, pre_target_) + chunk && !stopping_) {
            forget(); // idle: nothing left to sound
            idle_ = true;
        }
    }
    return true;
}

void ReturnReverb::reset() noexcept
{
    forget();
    idle_ = true;
    clear_ = false;
    clearing_ = false;
    stop_asked_ = false;
}

void ReturnReverb::copy_state_from(const ReturnReverb& other) noexcept
{
    for (std::size_t i = 0; i < reverb_param_count; ++i) {
        params_[i].store(other.params_[i].load(std::memory_order_relaxed), std::memory_order_relaxed);
    }
    on_.store(other.on(), std::memory_order_relaxed);
    if (lines_.size() != other.lines_.size() || pre_buffer_.size() != other.pre_buffer_.size() ||
        line_frames_ != other.line_frames_ || pre_frames_ != other.pre_frames_) {
        reset(); // not prepared the same way: start from silence
        return;
    }
    rate_ = other.rate_;
    ramp_frames_ = other.ramp_frames_;
    fade_frames_ = other.fade_frames_;
    size_a_ = other.size_a_;
    pre_a_ = other.pre_a_;
    head_ = other.head_;
    length_ = other.length_;
    target_ = other.target_;
    pre_ = other.pre_;
    pre_target_ = other.pre_target_;
    last_size_ = other.last_size_;
    gain_ = other.gain_;
    pole_ = other.pole_;
    lp_ = other.lp_;
    gain_step_ = other.gain_step_;
    pole_step_ = other.pole_step_;
    gain_end_ = other.gain_end_;
    pole_end_ = other.pole_end_;
    gains_ramping_ = other.gains_ramping_;
    gains_decay_ = other.gains_decay_;
    gains_damp_ = other.gains_damp_;
    gains_frozen_ = other.gains_frozen_;
    gains_stale_ = other.gains_stale_;
    primed_ = other.primed_;
    running_ = other.running_;
    idle_ = other.idle_;
    was_playing_ = other.was_playing_;
    stopping_ = other.stopping_;
    clear_ = other.clear_;
    clearing_ = other.clearing_;
    stop_asked_ = other.stop_asked_;
    stop_from_ = other.stop_from_;
    quiet_frames_ = other.quiet_frames_;
    wet_ = other.wet_;
    width_ = other.width_;
    input_ = other.input_;
    kill_ = other.kill_;
    if (idle_) {
        valid_from_ = head_; // nothing held
        return;
    }
    // What a read can still reach: a head reads at most its length (or the
    // target it glides to) plus one frame back; reads only move forward in
    // time (the heads run at 0.75x or faster), so nothing older is needed.
    double longest = 0.0;
    for (std::size_t i = 0; i < line_count; ++i) {
        longest = std::max({longest, length_[i], target_[i]});
    }
    const std::int64_t line_from =
        std::max(other.valid_from_, head_ - std::min<std::int64_t>(static_cast<std::int64_t>(longest) + 2, line_frames_));
    const std::int64_t pre_from = std::max(
        other.valid_from_, head_ - std::min<std::int64_t>(static_cast<std::int64_t>(std::max(pre_, pre_target_)) + 2,
                                                          pre_frames_));
    // Before the older of the two copied parts reads are silence; in between
    // (one buffer's part longer than the other's) they can't happen, as above.
    valid_from_ = std::min(line_from, pre_from);
    const std::uint64_t lmask = line_frames_ - 1;
    const std::uint64_t pmask = pre_frames_ - 1;
    for (std::size_t i = 0; i < line_count; ++i) {
        copy_ring(lines_.data() + i * line_stride_, other.lines_.data() + i * line_stride_, lmask, line_from, head_);
    }
    copy_ring(pre_buffer_.data(), other.pre_buffer_.data(), pmask, pre_from, head_);
    copy_ring(pre_buffer_.data() + pre_frames_, other.pre_buffer_.data() + pre_frames_, pmask, pre_from, head_);
}

} // namespace pun::engine
