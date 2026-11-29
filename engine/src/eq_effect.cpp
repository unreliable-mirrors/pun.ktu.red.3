// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// EQ (issue #227, ADR 0250): a channel-strip EQ (low cut, low shelf, mid
// bell, high shelf) of TPT state-variable filters. See EqEffect in
// effect.hpp.

#include <pun/engine/effect.hpp>

#include <algorithm>
#include <cmath>
#include <complex>

namespace pun::engine {

namespace {

constexpr double pi = 3.14159265358979323846264338327950288;
constexpr double sqrt2 = 1.4142135623730950488016887242097;
// A 4-pole Butterworth as two 2-pole stages: k = 2 cos(pi/8) (Q 0.541) and
// 2 cos(3 pi/8) (Q 1.307), as FILTER's 24 dB.
constexpr double butter4_k1 = 1.8477590650225735122563663787936;
constexpr double butter4_k2 = 0.76536686473017954345691996806;

// The settings' indices (EqEffect::Settings).
constexpr int s_cut_hz = 0;
constexpr int s_cut_w = 1;
constexpr int s_low_db = 2;
constexpr int s_low_hz = 3;
constexpr int s_mid_db = 4;
constexpr int s_mid_hz = 5;
constexpr int s_mid_q = 6;
constexpr int s_high_db = 7;
constexpr int s_high_hz = 8;

float clamp_param(float v, float lo, float hi, float fallback) noexcept
{
    if (std::isnan(v)) {
        return fallback;
    }
    return v < lo ? lo : v > hi ? hi : v;
}

double glide_to(double now, double target, double a, double snap) noexcept
{
    const double d = target - now;
    return std::fabs(d) < snap ? target : now + a * d;
}

// A = 10^(dB / 40): exactly 1 at 0 dB.
double shelf_a(double db) noexcept
{
    return std::pow(10.0, db / 40.0);
}

// One frame of a TPT state-variable filter: out = m0 x + m1 band + m2 low.
inline double tick(double x, double& ic1, double& ic2, double c1, double c2, double c3, double m0, double m1,
                   double m2) noexcept
{
    const double v3 = x - ic2;
    const double v1 = c1 * ic1 + c2 * v3;
    const double v2 = ic2 + c2 * ic1 + c3 * v3;
    ic1 = 2.0 * v1 - ic1;
    ic2 = 2.0 * v2 - ic2;
    return m0 * x + m1 * v1 + m2 * v2;
}

void flush_tiny(double (&v)[2][2]) noexcept
{
    for (auto& ch : v) {
        for (double& s : ch) {
            if (std::fabs(s) < 1e-20) {
                s = 0.0;
            }
        }
    }
}

} // namespace

EqEffect::EqEffect() noexcept
{
    target_ = settings_of(default_effect_params(EffectType::eq));
}

EqEffect::Settings EqEffect::settings_of(const EffectParams& params) noexcept
{
    const auto& v = params.values;
    Settings s{};
    const float cut = clamp_param(v[low_cut], cut_off_hz, max_cut_hz, cut_off_hz);
    s[s_cut_hz] = std::log2(static_cast<double>(cut));
    s[s_cut_w] = cut_on(cut) ? 1.0 : 0.0;
    s[s_low_db] = clamp_param(v[low_gain], -max_gain_db, max_gain_db, 0.0f);
    s[s_low_hz] = std::log2(static_cast<double>(clamp_param(v[low_freq], min_low_hz, max_low_hz, default_low_hz)));
    s[s_mid_db] = clamp_param(v[mid_gain], -max_gain_db, max_gain_db, 0.0f);
    s[s_mid_hz] = std::log2(static_cast<double>(clamp_param(v[mid_freq], min_mid_hz, max_mid_hz, default_mid_hz)));
    s[s_mid_q] = std::log(static_cast<double>(clamp_param(v[mid_q], min_q, max_q, default_q)));
    s[s_high_db] = clamp_param(v[high_gain], -max_gain_db, max_gain_db, 0.0f);
    s[s_high_hz] =
        std::log2(static_cast<double>(clamp_param(v[high_freq], min_high_hz, max_high_hz, default_high_hz)));
    return s;
}

bool EqEffect::stage_on(int stage, const Settings& s) noexcept
{
    switch (stage) {
    case 0:
    case 1: return s[s_cut_w] != 0.0;
    case 2: return s[s_low_db] != 0.0;
    case 3: return s[s_mid_db] != 0.0;
    default: return s[s_high_db] != 0.0;
    }
}

EqEffect::Coefs EqEffect::stage_coefs(int stage, const Settings& s, double rate) noexcept
{
    const auto warp = [rate](double log2_hz) {
        const double hz = std::min(std::exp2(log2_hz), 0.49 * rate);
        return std::tan(pi * hz / rate);
    };
    Coefs c;
    switch (stage) {
    case 0:
    case 1: { // the low cut: a Butterworth high-pass stage, crossfaded in by w
        const double w = s[s_cut_w];
        c.g = warp(s[s_cut_hz]);
        c.k = stage == 0 ? butter4_k1 : butter4_k2;
        c.m0 = 1.0;
        c.m1 = -w * c.k;
        c.m2 = -w;
        break;
    }
    case 2: { // the low shelf
        const double a = shelf_a(s[s_low_db]);
        c.g = warp(s[s_low_hz]) / std::sqrt(a);
        c.k = sqrt2;
        c.m0 = 1.0;
        c.m1 = c.k * (a - 1.0);
        c.m2 = a * a - 1.0;
        break;
    }
    case 3: { // the bell
        const double a = shelf_a(s[s_mid_db]);
        c.g = warp(s[s_mid_hz]);
        c.k = 1.0 / (std::exp(s[s_mid_q]) * a);
        c.m0 = 1.0;
        c.m1 = c.k * (a * a - 1.0);
        c.m2 = 0.0;
        break;
    }
    default: { // the high shelf
        const double a = shelf_a(s[s_high_db]);
        c.g = warp(s[s_high_hz]) * std::sqrt(a);
        c.k = sqrt2;
        c.m0 = a * a;
        c.m1 = c.k * (1.0 - a) * a;
        c.m2 = 1.0 - a * a;
        break;
    }
    }
    return c;
}

double EqEffect::response_db(const EffectParams& params, double hz, double sample_rate, float mix) noexcept
{
    const double rate = sample_rate > 0.0 ? sample_rate : 48000.0;
    const Settings s = settings_of(params);
    const double f = std::clamp(std::isfinite(hz) ? hz : 0.0, 0.0, 0.4999 * rate);
    const double t = std::tan(pi * f / rate);
    std::complex<double> h{1.0, 0.0};
    for (int st = 0; st < stage_count; ++st) {
        if (!stage_on(st, s)) {
            continue;
        }
        const Coefs c = stage_coefs(st, s, rate);
        // The analog prototype at the bilinear transform's frequency,
        // normalised to the stage's prewarped g: band = s / d, low = 1 / d.
        const std::complex<double> sn{0.0, t / c.g};
        const std::complex<double> d = sn * sn + c.k * sn + 1.0;
        h *= c.m0 + (c.m1 * sn + c.m2) / d;
    }
    const double m = std::isnan(mix) ? 1.0 : std::clamp(static_cast<double>(mix), 0.0, 1.0);
    h = (1.0 - m) + m * h;
    return 20.0 * std::log10(std::max(std::abs(h), 1e-15));
}

void EqEffect::prepare(double sample_rate, std::uint32_t /*max_block*/)
{
    rate_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    glide_a_ = 1.0 - std::exp(-static_cast<double>(chunk) / (0.5 * glide_seconds * rate_));
    reset();
}

void EqEffect::reset() noexcept
{
    state_ = State{};
}

void EqEffect::set_params(const EffectParams& params) noexcept
{
    target_ = settings_of(params);
}

bool EqEffect::band_running(int band) const noexcept
{
    const int stage = band <= cut_band ? 0 : band >= high_band ? 4 : band + 1;
    return state_.stages[static_cast<std::size_t>(stage)].active;
}

bool EqEffect::idle() const noexcept
{
    return state_.idle && state_.glide == target_ && state_.glide1 == target_;
}

void EqEffect::begin_chunk() noexcept
{
    State& s = state_;
    Settings prev;
    bool fresh = false;
    if (!s.primed) {
        s.glide1 = target_; // after reset: at the settings, no glide
        s.glide = target_;
        prev = target_;
        s.primed = true;
        fresh = true;
    } else {
        prev = s.glide;
        for (int i = 0; i < n_settings; ++i) {
            const double snap = i == s_cut_w ? 1e-6 : (i == s_low_db || i == s_mid_db || i == s_high_db) ? 1e-5 : 1e-6;
            s.glide1[i] = glide_to(s.glide1[i], target_[i], glide_a_, snap);
            s.glide[i] = glide_to(s.glide[i], s.glide1[i], glide_a_, snap);
        }
    }
    // Settled (the settings did not move): the running stages keep their
    // coefficients, no maths.
    const bool still = !fresh && s.glide == prev;
    bool any = false;
    bool changed = false;
    constexpr double inv = 1.0 / static_cast<double>(chunk);
    for (int i = 0; i < stage_count; ++i) {
        Stage& st = s.stages[static_cast<std::size_t>(i)];
        const bool on = stage_on(i, prev) || stage_on(i, s.glide);
        if (!on) {
            if (st.active) { // it glided to the identity: off, from silence when it returns
                st.ic[0][0] = st.ic[0][1] = st.ic[1][0] = st.ic[1][1] = 0.0;
                st.active = false;
                st.moving = false;
                changed = true;
            }
            continue;
        }
        any = true;
        flush_tiny(st.ic); // no denormals in long silences
        if (still && st.active) {
            if (st.moving) { // it landed on its end last chunk
                st.moving = false;
                st.now = st.end;
                st.c1 = 1.0 / (1.0 + st.now.g * (st.now.g + st.now.k));
                st.c2 = st.now.g * st.c1;
                st.c3 = st.now.g * st.c2;
            }
            continue;
        }
        changed = true;
        if (!st.active) {
            st.now = stage_coefs(i, prev, rate_); // a returning band: the identity (0 dB, or w 0)
        }
        st.end = stage_coefs(i, s.glide, rate_);
        const Coefs& a = st.now;
        const Coefs& b = st.end;
        st.moving = a.g != b.g || a.k != b.k || a.m0 != b.m0 || a.m1 != b.m1 || a.m2 != b.m2;
        if (st.moving) {
            st.step = {(b.g - a.g) * inv, (b.k - a.k) * inv, (b.m0 - a.m0) * inv, (b.m1 - a.m1) * inv,
                       (b.m2 - a.m2) * inv};
        } else {
            st.c1 = 1.0 / (1.0 + a.g * (a.g + a.k));
            st.c2 = a.g * st.c1;
            st.c3 = a.g * st.c2;
        }
        st.active = true;
    }
    if (changed) {
        // The tail: the slowest running stage's ring to -120 dB. Its poles
        // decay at w r per frame, w the pole's frequency in radians per frame
        // (2 atan(g), here at least 2 g / (1 + g)) and r its damping (k / 2,
        // or the slower of two real poles, 2 / (k + sqrt(k^2 - 4))); with a
        // margin for the glide still on its way.
        double longest = 0.0;
        for (const Stage& st : s.stages) {
            if (!st.active) {
                continue;
            }
            const double g = st.end.g;
            const double k = st.end.k;
            const double r = k < 2.0 ? 0.5 * k : 2.0 / (k + std::sqrt(k * k - 4.0));
            const double sigma = 2.0 * g / (1.0 + g) * r;
            longest = std::max(longest, std::log(1e6) / std::max(sigma, 1e-9));
        }
        const double cap = 10.0 * rate_;
        s.tail_frames =
            any ? static_cast<std::uint32_t>(std::ceil(std::min(1.5 * longest, cap))) + chunk : 0u;
    }
    s.idle = !any && s.glide == target_ && s.glide1 == target_;
    s.left = chunk;
}

void EqEffect::run_stage(Stage& st, float* left, float* right, std::uint32_t frames) noexcept
{
    double l1 = st.ic[0][0];
    double l2 = st.ic[0][1];
    double r1 = st.ic[1][0];
    double r2 = st.ic[1][1];
    if (!st.moving) {
        const double c1 = st.c1;
        const double c2 = st.c2;
        const double c3 = st.c3;
        const double m0 = st.now.m0;
        const double m1 = st.now.m1;
        const double m2 = st.now.m2;
        for (std::uint32_t i = 0; i < frames; ++i) {
            left[i] = static_cast<float>(tick(left[i], l1, l2, c1, c2, c3, m0, m1, m2));
            right[i] = static_cast<float>(tick(right[i], r1, r2, c1, c2, c3, m0, m1, m2));
        }
    } else {
        Coefs c = st.now;
        const Coefs d = st.step;
        for (std::uint32_t i = 0; i < frames; ++i) {
            c.g += d.g;
            c.k += d.k;
            c.m0 += d.m0;
            c.m1 += d.m1;
            c.m2 += d.m2;
            const double c1 = 1.0 / (1.0 + c.g * (c.g + c.k));
            const double c2 = c.g * c1;
            const double c3 = c.g * c2;
            left[i] = static_cast<float>(tick(left[i], l1, l2, c1, c2, c3, c.m0, c.m1, c.m2));
            right[i] = static_cast<float>(tick(right[i], r1, r2, c1, c2, c3, c.m0, c.m1, c.m2));
        }
        st.now = c;
    }
    st.ic[0][0] = l1;
    st.ic[0][1] = l2;
    st.ic[1][0] = r1;
    st.ic[1][1] = r2;
}

void EqEffect::process(float* left, float* right, std::uint32_t frames) noexcept
{
    State& s = state_;
    if (idle()) {
        return; // neutral and settled: the buffer as it is (bit-exact)
    }
    std::uint32_t done = 0;
    while (done < frames) {
        if (s.left == 0) {
            begin_chunk();
        }
        const std::uint32_t n = std::min(s.left, frames - done);
        for (Stage& st : s.stages) {
            if (st.active) {
                run_stage(st, left + done, right + done, n);
            }
        }
        done += n;
        s.left -= n;
        if (s.left == 0) {
            for (Stage& st : s.stages) {
                if (st.moving) {
                    st.now = st.end; // land exactly on the chunk's coefficients
                }
            }
        }
    }
}

void EqEffect::copy_state_from(const Effect& other) noexcept
{
    state_ = static_cast<const EqEffect&>(other).state_;
}

} // namespace pun::engine
