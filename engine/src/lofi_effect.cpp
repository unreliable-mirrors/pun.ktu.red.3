// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// LO-FI (issue #192, ADR 0222): drive, wow and flutter, hiss and crackle,
// and a narrowed band. See LofiEffect in effect.hpp.

#include <pun/engine/effect.hpp>

#include <algorithm>
#include <array>
#include <cmath>

namespace pun::engine {

namespace {

constexpr double pi = 3.14159265358979323846264338327950;
constexpr float sqrt2 = 1.41421356237309504880f;
constexpr float stereo_shared = 0.88f; // L and R: 0.88 of one drift, +-0.12 of another
constexpr float stereo_own = 0.12f;

float clamp01(float v) noexcept
{
    if (std::isnan(v)) {
        return 0.0f;
    }
    return v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v;
}

std::uint64_t splitmix(std::uint64_t& s) noexcept
{
    s += 0x9E3779B97F4A7C15ull;
    std::uint64_t z = s;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

// xorshift64*: 0..1 (24 bits).
float next_uniform(std::uint64_t& x) noexcept
{
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    const std::uint64_t r = x * 0x2545F4914F6CDD1Dull;
    return static_cast<float>(r >> 40) * (1.0f / 16777216.0f);
}

// The tape curve: DistortionEffect's SOFT (a tanh-like Pade curve).
inline float soft(float x) noexcept
{
    if (x >= 3.0f) {
        return 1.0f;
    }
    if (x <= -3.0f) {
        return -1.0f;
    }
    const float x2 = x * x;
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}

float smoothstep01(float x) noexcept
{
    const float t = x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x;
    return t * t * (3.0f - 2.0f * t);
}

float slew(float v, float target, float step) noexcept
{
    const float d = target - v;
    return d > step ? v + step : d < -step ? v - step : target;
}

// A one-pole step that lands on the target once it is close.
float glide(float v, float target, float a) noexcept
{
    const float n = v + a * (target - v);
    return std::fabs(target - n) < 1e-6f ? target : n;
}

double bessel_i0(double x) noexcept
{
    double sum = 1.0;
    double term = 1.0;
    const double q = 0.25 * x * x;
    for (int k = 1; k < 40; ++k) {
        term *= q / (static_cast<double>(k) * static_cast<double>(k));
        sum += term;
        if (term < 1e-17 * sum) {
            break;
        }
    }
    return sum;
}

// The delay line's interpolation kernel: 8-tap Kaiser-windowed sinc, rows
// for frac 0, 1/phases, ... 1 (row `phases` is the next whole frame). Each
// row sums to 1; whole frames are exact.
struct Kernel {
    static constexpr int taps = LofiEffect::taps;
    static constexpr int phases = LofiEffect::phases;
    std::array<float, static_cast<std::size_t>((phases + 1) * taps)> h{};

    Kernel()
    {
        constexpr double beta = 5.0;
        const double norm = 1.0 / bessel_i0(beta);
        const double half = taps / 2;
        for (int p = 0; p <= phases; ++p) {
            float* row = h.data() + static_cast<std::ptrdiff_t>(p) * taps;
            if (p == 0 || p == phases) { // whole frames: exact
                for (int j = 0; j < taps; ++j) {
                    row[j] = j == (p == 0 ? 3 : 4) ? 1.0f : 0.0f;
                }
                continue;
            }
            const double frac = static_cast<double>(p) / phases;
            double v[taps];
            double sum = 0.0;
            for (int j = 0; j < taps; ++j) {
                const double t = static_cast<double>(j - 3) - frac;
                const double x = t / half;
                const double w = std::fabs(x) >= 1.0 ? 0.0 : bessel_i0(beta * std::sqrt(1.0 - x * x)) * norm;
                const double sinc = std::sin(pi * t) / (pi * t);
                v[j] = sinc * w;
                sum += v[j];
            }
            for (int j = 0; j < taps; ++j) {
                row[j] = static_cast<float>(v[j] / sum);
            }
        }
    }
};

const Kernel& kernel()
{
    static const Kernel k; // built once, off the audio thread (prepare)
    return k;
}

} // namespace

float LofiEffect::age_amount(std::size_t index, float age_value) noexcept
{
    const float a = clamp01(age_value);
    switch (index) {
    case wow: return 0.55f * a;
    case flutter: return 0.45f * a;
    case drive: return 0.5f * a;
    case hiss: return 0.6f * a;
    case crackle: return 0.5f * a * a;            // comes in late
    case low_pass: return 0.55f * a * std::sqrt(a); // stays bright at a little AGE (3.8 kHz at AGE 1)
    case high_pass: return 0.3f * a;              // 64 Hz at AGE 1
    default: return 0.0f;
    }
}

float LofiEffect::effective(std::size_t index, float part, float age_value) noexcept
{
    return clamp01(clamp01(part) + age_amount(index, age_value));
}

float LofiEffect::low_pass_hz(float value) noexcept
{
    return static_cast<float>(low_pass_top_hz
                              * std::pow(static_cast<double>(low_pass_bottom_hz / low_pass_top_hz),
                                         static_cast<double>(clamp01(value))));
}

float LofiEffect::high_pass_hz(float value) noexcept
{
    return static_cast<float>(high_pass_bottom_hz
                              * std::pow(static_cast<double>(high_pass_top_hz / high_pass_bottom_hz),
                                         static_cast<double>(clamp01(value))));
}

float LofiEffect::band_open(float value) noexcept
{
    const float v = clamp01(value);
    if (v <= 0.0f) {
        return 1.0f;
    }
    if (v >= band_open_until) {
        return 0.0f;
    }
    return 1.0f - smoothstep01(v / band_open_until);
}

std::uint32_t LofiEffect::latency_frames(double sample_rate) noexcept
{
    const double r = sample_rate > 0.0 ? sample_rate : 48000.0;
    return static_cast<std::uint32_t>(std::ceil(latency_seconds * r - 1e-9));
}

void LofiEffect::prepare(double sample_rate, std::uint32_t /*max_block*/)
{
    rate_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    kernel_ = kernel().h.data();
    latency_ = latency_frames(rate_);
    // The steepest glide (a swing of 2 over half a cycle at the top rate)
    // slopes 2 pi f_max per second: that slope is the maximum deviation.
    const auto depth = [&](float cents, float max_hz) {
        const double ratio = std::pow(2.0, static_cast<double>(cents) / 1200.0) - 1.0;
        return static_cast<float>(ratio / (2.0 * pi * static_cast<double>(max_hz)) * rate_);
    };
    wow_depth_ = depth(wow_max_cents, wow_max_hz);
    flutter_depth_ = depth(flutter_max_cents, flutter_max_hz);
    const double part = static_cast<double>(chunk) / rate_;
    wow_slew_ = static_cast<float>(4.0 * part);
    flutter_slew_ = static_cast<float>(20.0 * part);
    smooth_a_ = static_cast<float>(1.0 - std::exp(-part / 0.010));
    follow_a_ = static_cast<float>(1.0 - std::exp(-1.0 / (0.050 * rate_)));
    hiss_hp_a_ = static_cast<float>(std::exp(-2.0 * pi * 400.0 / rate_));
    hiss_lp_a_ = static_cast<float>(1.0 - std::exp(-2.0 * pi * std::min(9000.0, 0.45 * rate_) / rate_));
    {
        // Unit RMS: the filters' power gain for white noise of variance 1/3
        // (uniform -1..1), from their impulse response.
        double power = 0.0;
        float hp = 0.0f;
        float x_prev = 0.0f;
        float lp = 0.0f;
        const auto n = static_cast<std::uint32_t>(rate_);
        for (std::uint32_t i = 0; i < n; ++i) {
            const float x = i == 0 ? 1.0f : 0.0f;
            hp = hiss_hp_a_ * (hp + x - x_prev);
            x_prev = x;
            lp += hiss_lp_a_ * (hp - lp);
            power += static_cast<double>(lp) * lp;
        }
        hiss_norm_ = static_cast<float>(1.0 / std::sqrt(power / 3.0));
    }
    click_decay_ = static_cast<float>(std::exp(-1.0 / (0.00008 * rate_)));
    pop_decay_ = static_cast<float>(std::exp(-1.0 / (0.0006 * rate_)));
    pop_lp_a_ = static_cast<float>(1.0 - std::exp(-2.0 * pi * 1200.0 / rate_));
    max_delay_ = static_cast<float>(latency_) + wow_depth_ + flutter_depth_ + 1.0f;
    std::uint32_t ring = 16;
    while (ring < static_cast<std::uint32_t>(max_delay_) + taps + 4) {
        ring *= 2;
    }
    ring_ = ring;
    for (int c = 0; c < 2; ++c) {
        line_[c].assign(static_cast<std::size_t>(ring_) * 2, 0.0f);
        dry_line_[c].assign(ring_, 0.0f);
    }
    tail_frames_ = static_cast<std::uint32_t>(std::ceil(max_delay_)) + taps
                   + static_cast<std::uint32_t>(std::lround(0.05 * rate_));
    reset();
}

void LofiEffect::reseed() noexcept
{
    std::uint64_t s = seed_;
    for (auto& r : state_.rng) {
        r = splitmix(s) | 1u; // xorshift needs a non-zero state
    }
}

void LofiEffect::seed(std::uint64_t value) noexcept
{
    seed_ = value;
    reseed();
}

void LofiEffect::reset() noexcept
{
    state_ = State{};
    for (int c = 0; c < 2; ++c) {
        std::fill(line_[c].begin(), line_[c].end(), 0.0f);
        std::fill(dry_line_[c].begin(), dry_line_[c].end(), 0.0f);
    }
    reseed();
}

void LofiEffect::set_params(const EffectParams& params) noexcept
{
    const auto& v = params.values;
    const float a = clamp01(v[age]);
    target_.wow = effective(wow, v[wow], a);
    target_.flutter = effective(flutter, v[flutter], a);
    target_.drive = effective(drive, v[drive], a);
    const float h = effective(hiss, v[hiss], a);
    target_.hiss = h * h * std::pow(10.0f, hiss_db / 20.0f);
    crackle_ = effective(crackle, v[crackle], a);
    target_.lp = effective(low_pass, v[low_pass], a);
    target_.hp = effective(high_pass, v[high_pass], a);
}

std::uint32_t LofiEffect::tail_frames() const noexcept
{
    if (target_.hiss > 0.0f || state_.now.hiss > 0.0f || crackle_ > 0.0f) {
        return endless_tail;
    }
    return tail_frames_;
}

void LofiEffect::copy_state_from(const Effect& other) noexcept
{
    const auto& o = static_cast<const LofiEffect&>(other);
    state_ = o.state_;
    for (int c = 0; c < 2; ++c) {
        std::copy_n(o.line_[c].begin(), std::min(o.line_[c].size(), line_[c].size()), line_[c].begin());
        std::copy_n(o.dry_line_[c].begin(), std::min(o.dry_line_[c].size(), dry_line_[c].size()),
                    dry_line_[c].begin());
    }
}

float LofiEffect::uniform(int stream) noexcept
{
    return next_uniform(state_.rng[stream]);
}

// The next glide: to a random target, mostly of the other sign, over half a
// cycle at a random rate in min_hz..max_hz.
void LofiEffect::next_drift(Drift& d, float min_hz, float max_hz) noexcept
{
    d.from = d.to;
    const float size = 0.35f + 0.65f * uniform(drift_stream);
    float sign = d.from > 0.0f ? -1.0f : d.from < 0.0f ? 1.0f : (uniform(drift_stream) < 0.5f ? -1.0f : 1.0f);
    if (uniform(drift_stream) < 0.2f) {
        sign = -sign; // now and then it wanders on the same side
    }
    d.to = sign * size;
    const float hz = min_hz + (max_hz - min_hz) * uniform(drift_stream);
    d.dt = static_cast<float>(2.0 * static_cast<double>(hz) * chunk / rate_);
    d.t = 0.0f;
}

void LofiEffect::process(float* left, float* right, std::uint32_t frames) noexcept
{
    run<false>(left, right, nullptr, nullptr, frames);
    state_.dry_warm = false;
}

void LofiEffect::process_with_dry(float* left, float* right, float* dry_left, float* dry_right,
                                  std::uint32_t frames) noexcept
{
    if (!state_.dry_warm) {
        for (auto& line : dry_line_) {
            std::fill(line.begin(), line.end(), 0.0f); // not run last block: from silence
        }
    }
    run<true>(left, right, dry_left, dry_right, frames);
    state_.dry_warm = true;
}

template <bool Dry>
void LofiEffect::run(float* left, float* right, [[maybe_unused]] float* dry_left, [[maybe_unused]] float* dry_right,
                     std::uint32_t frames) noexcept
{
    State& s = state_;
    const std::uint32_t mask = ring_ - 1;
    const auto lat = static_cast<float>(latency_);
    float* const line[2] = {line_[0].data(), line_[1].data()};
    [[maybe_unused]] float* const dline[2] = {dry_line_[0].data(), dry_line_[1].data()};
    [[maybe_unused]] float* const dry_io[2] = {dry_left, dry_right};
    const float rate = static_cast<float>(rate_);

    for (std::uint32_t at = 0; at < frames;) {
        const std::uint32_t n = std::min(chunk, frames - at);
        const float part = static_cast<float>(n) / static_cast<float>(chunk);

        // The settings, smoothed once per chunk.
        const bool first = !s.primed;
        if (first) {
            s.now = target_;
            s.primed = true;
        } else {
            s.now.wow = slew(s.now.wow, target_.wow, wow_slew_ * part);
            s.now.flutter = slew(s.now.flutter, target_.flutter, flutter_slew_ * part);
            const float a = smooth_a_ * part;
            s.now.drive = glide(s.now.drive, target_.drive, a);
            s.now.hiss = glide(s.now.hiss, target_.hiss, a);
            s.now.lp = glide(s.now.lp, target_.lp, a);
            s.now.hp = glide(s.now.hp, target_.hp, a);
        }

        // The drifts, at the chunk's end.
        float drift_value[4];
        for (int k = 0; k < 4; ++k) {
            Drift& d = k < 2 ? s.wow[k] : s.flutter[k - 2];
            d.t += d.dt * part;
            if (d.t >= 1.0f) {
                d.t = 1.0f;
                next_drift(d, k < 2 ? wow_min_hz : flutter_min_hz, k < 2 ? wow_max_hz : flutter_max_hz);
            }
            const float shape = 0.5f - 0.5f * std::cos(static_cast<float>(pi) * d.t);
            drift_value[k] = d.from + (d.to - d.from) * shape;
        }
        float delay_end[2];
        for (int c = 0; c < 2; ++c) {
            const float sign = c == 0 ? 1.0f : -1.0f;
            const float vw = stereo_shared * drift_value[0] + sign * stereo_own * drift_value[1];
            const float vf = stereo_shared * drift_value[2] + sign * stereo_own * drift_value[3];
            const float d = lat + wow_depth_ * s.now.wow * vw + flutter_depth_ * s.now.flutter * vf;
            delay_end[c] = std::clamp(d, 5.0f, max_delay_);
        }

        // Where each ramp ends this chunk.
        const float amt_end = smoothstep01(s.now.drive * 10.0f);
        const float gain_end = std::pow(10.0f, max_drive_db * s.now.drive / 20.0f);
        float ag_end = s.auto_gain;
        if (s.p_in > 1e-12f && s.p_out > 1e-20f) {
            ag_end = std::clamp(std::sqrt(s.p_in / s.p_out), 0.015848932f, 3.9810717f); // -36..+12 dB
        }
        const float hiss_end = s.now.hiss;
        const float nyquist_cap = 0.45f * rate;
        const auto g_of = [&](float hz) {
            return static_cast<float>(std::tan(pi * static_cast<double>(std::min(hz, nyquist_cap)) / rate_));
        };
        const float lp_g_end = g_of(low_pass_hz(s.now.lp));
        const float hp_g_end = g_of(high_pass_hz(s.now.hp));
        const float lp_open_end = band_open(s.now.lp);
        const float hp_open_end = band_open(s.now.hp);
        if (first) {
            s.delay[0] = delay_end[0];
            s.delay[1] = delay_end[1];
            s.drive_amount = amt_end;
            s.drive_gain = gain_end;
            s.auto_gain = ag_end;
            s.hiss = hiss_end;
            s.lp_g = lp_g_end;
            s.hp_g = hp_g_end;
            s.lp_open = lp_open_end;
            s.hp_open = hp_open_end;
        }
        const float inv = 1.0f / static_cast<float>(n);
        const float d0[2] = {s.delay[0], s.delay[1]};
        const float dstep[2] = {(delay_end[0] - d0[0]) * inv, (delay_end[1] - d0[1]) * inv};
        const float amt0 = s.drive_amount;
        const float amt_step = (amt_end - amt0) * inv;
        const float gain0 = s.drive_gain;
        const float gain_step = (gain_end - gain0) * inv;
        const float ag0 = s.auto_gain;
        const float ag_step = (ag_end - ag0) * inv;
        const float hiss0 = s.hiss;
        const float hiss_step = (hiss_end - hiss0) * inv;
        const float lpg0 = s.lp_g;
        const float lpg_step = (lp_g_end - lpg0) * inv;
        const float hpg0 = s.hp_g;
        const float hpg_step = (hp_g_end - hpg0) * inv;
        const float lpo0 = s.lp_open;
        const float lpo_step = (lp_open_end - lpo0) * inv;
        const float hpo0 = s.hp_open;
        const float hpo_step = (hp_open_end - hpo0) * inv;

        const bool modulated = !(d0[0] == lat && d0[1] == lat && delay_end[0] == lat && delay_end[1] == lat);
        const bool driving = !(amt0 == 0.0f && amt_end == 0.0f);
        const bool hissing = hiss0 > 0.0f || hiss_end > 0.0f;
        const bool crackling = crackle_ > 0.0f || s.crackle_live;
        const bool lp_on = !(lpo0 == 1.0f && lp_open_end == 1.0f);
        const bool hp_on = !(hpo0 == 1.0f && hp_open_end == 1.0f);
        if (!lp_on && s.band_lp) {
            for (auto& ch : s.lp_s) {
                ch[0] = ch[1] = 0.0f;
            }
        }
        if (!hp_on && s.band_hp) {
            for (auto& ch : s.hp_s) {
                ch[0] = ch[1] = 0.0f;
            }
        }
        s.band_lp = lp_on;
        s.band_hp = hp_on;

        // Crackle's rates and sizes (events only: no smoothing needed).
        const float c = crackle_;
        const float click_rate = c > 0.0f ? (4.0f + 196.0f * c * c) / rate : 0.0f; // per frame
        const float pop_rate = c > 0.0f ? (0.3f + 2.0f * c) / rate : 0.0f;
        const float click_level = 0.02f + 0.2f * c;
        const float pop_level = 2.0f * (0.06f + 0.24f * c); // before its low-pass (about half the peak)
        if (c <= 0.0f) {
            s.next_click = -1.0f;
            s.next_pop = -1.0f;
        }

        float* const io[2] = {left + at, right + at};
        for (std::uint32_t i = 0; i < n; ++i) {
            const bool last = i + 1 == n;
            const float k = static_cast<float>(i + 1);
            float x[2] = {io[0][i], io[1][i]};

            // 1. Drive.
            if (driving) {
                const float amt = last ? amt_end : amt0 + amt_step * k;
                const float g = last ? gain_end : gain0 + gain_step * k;
                const float ag = last ? ag_end : ag0 + ag_step * k;
                const float y0 = soft(g * x[0]);
                const float y1 = soft(g * x[1]);
                s.p_in += follow_a_ * (0.5f * (x[0] * x[0] + x[1] * x[1]) - s.p_in);
                s.p_out += follow_a_ * (0.5f * (y0 * y0 + y1 * y1) - s.p_out);
                x[0] += amt * (ag * y0 - x[0]);
                x[1] += amt * (ag * y1 - x[1]);
            }

            // 2. Wow and flutter: the delay line.
            const std::uint32_t w = s.write;
            float y[2];
            for (int ch = 0; ch < 2; ++ch) {
                line[ch][w] = x[ch];
                line[ch][w + ring_] = x[ch];
            }
            if (!modulated) {
                const std::uint32_t r = (w + ring_ - latency_) & mask;
                y[0] = line[0][r];
                y[1] = line[1][r];
            } else {
                for (int ch = 0; ch < 2; ++ch) {
                    const float d = last ? delay_end[ch] : d0[ch] + dstep[ch] * k;
                    const float fl = std::floor(d);
                    const auto di = static_cast<std::uint32_t>(fl);
                    const float fd = d - fl;
                    // The read position is w - d: frame w - di - 1 plus 1 - fd
                    // (or frame w - di exactly).
                    const std::uint32_t back = fd > 0.0f ? di + 1u : di;
                    const float frac = fd > 0.0f ? 1.0f - fd : 0.0f;
                    const std::uint32_t base = (w + ring_ - back - 3u) & mask;
                    const float fp = frac * static_cast<float>(phases);
                    int p = static_cast<int>(fp);
                    p = p >= phases ? phases - 1 : p;
                    const float f = fp - static_cast<float>(p);
                    const float* r0 = kernel_ + static_cast<std::ptrdiff_t>(p) * taps;
                    const float* r1 = r0 + taps;
                    const float* src = line[ch] + base;
                    float acc = 0.0f;
                    for (int j = 0; j < taps; ++j) {
                        acc += (r0[j] + f * (r1[j] - r0[j])) * src[j];
                    }
                    y[ch] = acc;
                }
            }
            if constexpr (Dry) {
                const std::uint32_t r = (w + ring_ - latency_) & mask;
                for (int ch = 0; ch < 2; ++ch) {
                    dline[ch][w] = dry_io[ch][at + i];
                    dry_io[ch][at + i] = dline[ch][r];
                }
            }
            s.write = (w + 1u) & mask;

            // 3. Hiss and crackle.
            if (hissing) {
                const float hg = (last ? hiss_end : hiss0 + hiss_step * k) * hiss_norm_;
                for (int ch = 0; ch < 2; ++ch) {
                    const float white = 2.0f * uniform(noise_stream) - 1.0f;
                    s.hiss_hp[ch] = hiss_hp_a_ * (s.hiss_hp[ch] + white - s.hiss_x[ch]);
                    s.hiss_x[ch] = white;
                    s.hiss_lp[ch] += hiss_lp_a_ * (s.hiss_hp[ch] - s.hiss_lp[ch]);
                    y[ch] += hg * s.hiss_lp[ch];
                }
            }
            if (crackling) {
                if (c > 0.0f) {
                    if (s.next_click < 0.0f) {
                        s.next_click = -std::log(1.0f - uniform(crackle_stream)) / click_rate;
                    }
                    if (s.next_pop < 0.0f) {
                        s.next_pop = -std::log(1.0f - uniform(crackle_stream)) / pop_rate;
                    }
                    s.next_click -= 1.0f;
                    if (s.next_click < 0.0f) {
                        const float u = uniform(crackle_stream);
                        const float size = click_level * (0.2f + 0.8f * u * u);
                        const float sign = uniform(crackle_stream) < 0.5f ? -1.0f : 1.0f;
                        const float bal = 0.3f * (2.0f * uniform(crackle_stream) - 1.0f);
                        s.click[0] += sign * size * (1.0f - bal);
                        s.click[1] += sign * size * (1.0f + bal);
                        s.next_click = -std::log(1.0f - uniform(crackle_stream)) / click_rate;
                    }
                    s.next_pop -= 1.0f;
                    if (s.next_pop < 0.0f) {
                        const float u = uniform(crackle_stream);
                        const float size = pop_level * (0.4f + 0.6f * u);
                        const float sign = uniform(crackle_stream) < 0.5f ? -1.0f : 1.0f;
                        const float bal = 0.2f * (2.0f * uniform(crackle_stream) - 1.0f);
                        s.pop[0] += sign * size * (1.0f - bal);
                        s.pop[1] += sign * size * (1.0f + bal);
                        s.next_pop = -std::log(1.0f - uniform(crackle_stream)) / pop_rate;
                    }
                }
                for (int ch = 0; ch < 2; ++ch) {
                    s.pop_lp[ch] += pop_lp_a_ * (s.pop[ch] - s.pop_lp[ch]);
                    y[ch] += s.click[ch] + s.pop_lp[ch];
                    s.click[ch] *= click_decay_;
                    s.pop[ch] *= pop_decay_;
                }
            }

            // 4. The band: high-pass, then low-pass (12 dB / octave SVFs).
            if (hp_on) {
                const float g = last ? hp_g_end : hpg0 + hpg_step * k;
                const float open = last ? hp_open_end : hpo0 + hpo_step * k;
                const float a1 = 1.0f / (1.0f + g * (g + sqrt2));
                const float a2 = g * a1;
                const float a3 = g * a2;
                for (int ch = 0; ch < 2; ++ch) {
                    float* ic = s.hp_s[ch];
                    const float v3 = y[ch] - ic[1];
                    const float v1 = a1 * ic[0] + a2 * v3;
                    const float v2 = ic[1] + a2 * ic[0] + a3 * v3;
                    ic[0] = 2.0f * v1 - ic[0];
                    ic[1] = 2.0f * v2 - ic[1];
                    const float hp = y[ch] - sqrt2 * v1 - v2;
                    y[ch] = hp + open * (y[ch] - hp);
                }
            }
            if (lp_on) {
                const float g = last ? lp_g_end : lpg0 + lpg_step * k;
                const float open = last ? lp_open_end : lpo0 + lpo_step * k;
                const float a1 = 1.0f / (1.0f + g * (g + sqrt2));
                const float a2 = g * a1;
                const float a3 = g * a2;
                for (int ch = 0; ch < 2; ++ch) {
                    float* ic = s.lp_s[ch];
                    const float v3 = y[ch] - ic[1];
                    const float v1 = a1 * ic[0] + a2 * v3;
                    const float v2 = ic[1] + a2 * ic[0] + a3 * v3;
                    ic[0] = 2.0f * v1 - ic[0];
                    ic[1] = 2.0f * v2 - ic[1];
                    y[ch] = v2 + open * (y[ch] - v2);
                }
            }

            io[0][i] = y[0];
            io[1][i] = y[1];
        }

        // The chunk's end is the next one's start.
        s.delay[0] = delay_end[0];
        s.delay[1] = delay_end[1];
        s.drive_amount = amt_end;
        s.drive_gain = gain_end;
        s.auto_gain = ag_end;
        s.hiss = hiss_end;
        s.lp_g = lp_g_end;
        s.hp_g = hp_g_end;
        s.lp_open = lp_open_end;
        s.hp_open = hp_open_end;
        if (!driving) {
            s.p_in = 0.0f; // the followers start afresh (both at once: their ratio is right at once)
            s.p_out = 0.0f;
            s.auto_gain = 1.0f;
        }
        if (crackling) {
            bool live = c > 0.0f;
            for (int ch = 0; ch < 2; ++ch) {
                for (float* v : {&s.click[ch], &s.pop[ch], &s.pop_lp[ch]}) {
                    if (std::fabs(*v) < 1e-9f) {
                        *v = 0.0f;
                    } else {
                        live = true;
                    }
                }
            }
            s.crackle_live = live;
        }
        at += n;
    }
}

} // namespace pun::engine
