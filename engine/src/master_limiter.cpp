// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/master_limiter.hpp>

#include <pun/engine/mod_params.hpp>

#include <algorithm>
#include <cmath>

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define PUN_LIMITER_SSE2 1
#endif

namespace pun::engine {

namespace {

constexpr std::array<LimitParamInfo, limit_param_count> infos{{
    {-12.0f, 0.0f, -0.3f, "Ceiling", "dB"},
    {1.0f, 1000.0f, 50.0f, "Release", "ms"},
    {0.0f, 5.0f, 1.0f, "Lookahead", "ms"},
}};

constexpr std::uint32_t taps = 2 * tp_half_frames; // per phase
constexpr double tp_cutoff = 1.0; // x Nyquist
constexpr double env_flush = 1e-5;                 // 1 - e below this (-0.0001 dB) is no reduction

// One interpolated point: the sum of c[j] x[j] over the interpolator's taps
// (SSE2 where there is one, else four running sums).
float dot_taps(const float* c, const float* x) noexcept
{
    static_assert(taps % 8 == 0);
#ifdef PUN_LIMITER_SSE2
    __m128 a0 = _mm_setzero_ps();
    __m128 a1 = _mm_setzero_ps();
    for (std::uint32_t j = 0; j < taps; j += 8) {
        a0 = _mm_add_ps(a0, _mm_mul_ps(_mm_loadu_ps(c + j), _mm_loadu_ps(x + j)));
        a1 = _mm_add_ps(a1, _mm_mul_ps(_mm_loadu_ps(c + j + 4), _mm_loadu_ps(x + j + 4)));
    }
    __m128 v = _mm_add_ps(a0, a1);
    v = _mm_add_ps(v, _mm_movehl_ps(v, v));
    v = _mm_add_ss(v, _mm_shuffle_ps(v, v, 1));
    return _mm_cvtss_f32(v);
#else
    float s[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    for (std::uint32_t j = 0; j < taps; j += 4) {
        s[0] += c[j] * x[j];
        s[1] += c[j + 1] * x[j + 1];
        s[2] += c[j + 2] * x[j + 2];
        s[3] += c[j + 3] * x[j + 3];
    }
    return (s[0] + s[1]) + (s[2] + s[3]);
#endif
}

std::size_t index(LimitParam p) noexcept
{
    return static_cast<std::size_t>(p);
}

double bessel_i0(double x) noexcept
{
    double sum = 1.0;
    double term = 1.0;
    for (int k = 1; k < 40; ++k) {
        const double h = x / (2.0 * k);
        term *= h * h;
        sum += term;
    }
    return sum;
}

float db_to_gain(float db) noexcept
{
    return std::pow(10.0f, db / 20.0f);
}

float gain_to_db(float g) noexcept
{
    return g > 0.0f ? -20.0f * std::log10(g) : 0.0f;
}

// The peak of one side between frames n and n + 1, from its points p[0]
// (x[n]) .. p[8] (x[n+1]) and `before` (the point just before x[n]): the
// largest |point|, refined by a parabola through the largest and its two
// neighbours where they make an extremum (the grid alone misses up to 1/16
// frame; the parabola takes most of that back). x[n+1] itself is the next
// frame's p[0].
float interval_peak(const std::array<float, tp_oversample + 1>& p, float before) noexcept
{
    std::size_t k = 0;
    float best = std::fabs(p[0]);
    for (std::size_t i = 1; i < tp_oversample; ++i) {
        const float a = std::fabs(p[i]);
        if (a > best) {
            best = a;
            k = i;
        }
    }
    const float ym = k == 0 ? before : p[k - 1];
    const float y0 = p[k];
    const float yp = p[k + 1];
    // An extremum: both neighbours on the same side as y0, and no further out.
    const bool extremum = y0 > 0.0f ? (ym > 0.0f && yp > 0.0f && ym <= y0 && yp <= y0)
                                    : (ym < 0.0f && yp < 0.0f && ym >= y0 && yp >= y0);
    if (extremum) {
        const float curve = ym - 2.0f * y0 + yp;
        if (curve != 0.0f) {
            const float d = 0.5f * (ym - yp) / curve; // -0.5 .. 0.5 point steps
            best = std::max(best, std::fabs(y0 - 0.25f * (ym - yp) * d));
        }
    }
    return best;
}

} // namespace

const LimitParamInfo& limit_param_info(LimitParam p) noexcept
{
    return infos[std::min(index(p), limit_param_count - 1)];
}

std::uint32_t limit_lookahead_frames(float lookahead_ms, double sample_rate) noexcept
{
    const double ms = std::clamp(static_cast<double>(lookahead_ms), 0.0, static_cast<double>(infos[2].max));
    return static_cast<std::uint32_t>(std::llround(ms * 0.001 * sample_rate));
}

std::uint32_t limit_latency_frames(float lookahead_ms, bool true_peak, double sample_rate) noexcept
{
    return limit_lookahead_frames(lookahead_ms, sample_rate) + (true_peak ? tp_half_frames : 0u);
}

MasterLimiter::MasterLimiter() noexcept
{
    for (std::size_t i = 0; i < limit_param_count; ++i) {
        params_[i].store(infos[i].def, std::memory_order_relaxed);
    }
    // The interpolator: tap j (x[n - 7 + j]) of phase k (the point n + k/4)
    // is sinc(t) x Kaiser(t / 8), t = k/4 - (j - 7); each phase sums to 1.
    constexpr double pi = 3.14159265358979323846;
    constexpr double beta = 7.0;
    const double i0_beta = bessel_i0(beta);
    float l1 = 0.0f;
    for (std::size_t k = 0; k < tp_phases; ++k) {
        double sum = 0.0;
        std::array<double, taps> c{};
        for (std::size_t j = 0; j < taps; ++j) {
            const double t = static_cast<double>(k + 1) / tp_oversample - (static_cast<double>(j) - (tp_half_frames - 1.0));
            const double sinc = std::sin(pi * tp_cutoff * t) / (pi * t);
            const double u = t / static_cast<double>(tp_half_frames);
            const double win = bessel_i0(beta * std::sqrt(std::max(0.0, 1.0 - u * u))) / i0_beta;
            c[j] = sinc * win;
            sum += c[j];
        }
        float phase_l1 = 0.0f;
        for (std::size_t j = 0; j < taps; ++j) {
            taps_[k][j] = static_cast<float>(c[j] / sum);
            phase_l1 += std::fabs(taps_[k][j]);
        }
        l1 = std::max(l1, phase_l1);
    }
    taps_l1_ = l1 * 1.0001f; // a hair over, for rounding in the sums
}

bool MasterLimiter::set_param(LimitParam p, float value) noexcept
{
    if (index(p) >= limit_param_count || !(value == value)) {
        return false;
    }
    const LimitParamInfo& info = infos[index(p)];
    params_[index(p)].store(std::clamp(value, info.min, info.max), std::memory_order_relaxed);
    return true;
}

MasterLimiterStatus MasterLimiter::status() const noexcept
{
    MasterLimiterStatus s;
    s.on = on();
    s.true_peak = true_peak();
    for (std::size_t i = 0; i < limit_param_count; ++i) {
        s.params[i] = params_[i].load(std::memory_order_relaxed);
    }
    s.latency_frames = latency();
    return s;
}

MasterLimiter::Config MasterLimiter::wanted() const noexcept
{
    Config c;
    c.on = on_.load(std::memory_order_relaxed);
    c.tp = tp_.load(std::memory_order_relaxed);
    c.look = c.on ? limit_lookahead_frames(params_[index(LimitParam::lookahead)].load(std::memory_order_relaxed), rate_)
                  : 0u;
    if (!c.on) {
        c.tp = false; // OFF is OFF, whatever the other settings
    }
    return c;
}

void MasterLimiter::prepare(double sample_rate)
{
    rate_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    max_look_ = limit_lookahead_frames(infos[index(LimitParam::lookahead)].max, rate_);
    ring_ = max_look_ + taps + 1;
    line_.assign(static_cast<std::size_t>(ring_) * 4, 0.0f);
    mins_.assign(max_look_ + 1, 1.0);
    min_at_.assign(max_look_ + 1, 0);
    box_.assign(max_look_ + 1, 1.0);
    fade_frames_ = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::llround(limit_switch_fade_ms * 0.001 * rate_)));
    seen_ceiling_db_ = params_[index(LimitParam::ceiling)].load(std::memory_order_relaxed);
    ceiling_ = db_to_gain(seen_ceiling_db_);
    clamp_ = ceiling_;
    clamp_hold_ = 0;
    seen_release_ms_ = params_[index(LimitParam::release)].load(std::memory_order_relaxed);
    release_coef_ = std::exp(-1.0 / (static_cast<double>(seen_release_ms_) * 0.001 * rate_));
    phase_ = Phase::steady;
    sw_.jump(1.0f);
    hold_ = 0;
    switch_to(wanted());
    gain_min_ = 1.0f;
    posted_gr_ = false;
}

void MasterLimiter::switch_to(const Config& c) noexcept
{
    cfg_ = c;
    std::fill(line_.begin(), line_.end(), 0.0f);
    w_ = 0;
    t_ = 0;
    env_ = 1.0;
    min_head_ = 0;
    min_count_ = 0;
    std::fill(box_.begin(), box_.end(), 1.0);
    box_pos_ = 0;
    box_sum_ = static_cast<double>(c.look + 1);
    box_below_ = 0;
    isp_prev_ = 0.0f;
    tp_last_l_ = 0.0f;
    tp_last_r_ = 0.0f;
    gain_ = 1.0f;
    clamp_ = ceiling_;
    clamp_hold_ = 0;
    latency_.store(c.on ? c.look + (c.tp ? tp_half_frames : 0u) : 0u, std::memory_order_relaxed);
}

void MasterLimiter::pick_up(const float* mod) noexcept
{
    // Issue #116: Ceiling and Release under modulation (the base where a sum is 0).
    float ceiling_db = params_[index(LimitParam::ceiling)].load(std::memory_order_relaxed);
    float release_ms = params_[index(LimitParam::release)].load(std::memory_order_relaxed);
    if (mod != nullptr) {
        const std::size_t ci = index(LimitParam::ceiling);
        const std::size_t ri = index(LimitParam::release);
        ceiling_db = mod_effective(*limit_mod_spec(ci), ceiling_db, mod[ci]);
        release_ms = mod_effective(*limit_mod_spec(ri), release_ms, mod[ri]);
    }
    if (ceiling_db != seen_ceiling_db_) {
        seen_ceiling_db_ = ceiling_db;
        const float c = db_to_gain(ceiling_db);
        if (c < clamp_) {
            // Frames already gained for the higher ceiling are still in the line.
            clamp_hold_ = cfg_.look + (cfg_.tp ? tp_half_frames : 0u) + 1;
        } else {
            clamp_ = c;
            clamp_hold_ = 0;
        }
        ceiling_ = c;
    }
    if (release_ms != seen_release_ms_) {
        seen_release_ms_ = release_ms;
        release_coef_ = std::exp(-1.0 / (static_cast<double>(release_ms) * 0.001 * rate_));
    }
    if (phase_ != Phase::fading_out && !(wanted() == cfg_)) {
        phase_ = Phase::fading_out;
        sw_.go(0.0f, fade_frames_);
    }
}

void MasterLimiter::reset() noexcept
{
    if (cfg_.on && phase_ == Phase::steady) {
        phase_ = Phase::fading_out;
        sw_.go(0.0f, fade_frames_);
    }
}

void MasterLimiter::process(float* left, float* right, std::uint32_t frames, const float* mod) noexcept
{
    pick_up(mod);
    std::uint32_t done = 0;
    while (done < frames) {
        std::uint32_t n = frames - done;
        const bool holding = sw_.settled() && hold_ > 0;
        if (!sw_.settled()) {
            n = std::min(n, sw_.left);
        } else if (holding) {
            n = std::min(n, hold_);
        }
        float* l = left + done;
        float* r = right + done;
        if (cfg_.on) {
            run(l, r, n);
        }
        if (holding) {
            std::fill_n(l, n, 0.0f);
            std::fill_n(r, n, 0.0f);
        } else if (!sw_.settled() || sw_.value != 1.0f) {
            for (std::uint32_t i = 0; i < n; ++i) {
                const float g = sw_.at(i);
                l[i] *= g;
                r[i] *= g;
            }
        }
        sw_.advance(n);
        done += n;
        if (holding) {
            hold_ -= n;
            if (hold_ == 0) {
                sw_.go(1.0f, fade_frames_);
            }
        } else if (sw_.settled()) {
            if (phase_ == Phase::fading_out) {
                // Faded out: the new setting, an empty line; silent until
                // the first delayed frame arrives, then fade in.
                switch_to(wanted());
                phase_ = Phase::fading_in;
                hold_ = latency_.load(std::memory_order_relaxed);
                if (hold_ == 0) {
                    sw_.go(1.0f, fade_frames_);
                }
            } else if (phase_ == Phase::fading_in) {
                phase_ = Phase::steady;
            }
        }
    }
}

void MasterLimiter::run(float* left, float* right, std::uint32_t frames) noexcept
{
    const std::uint32_t n_ring = ring_;
    const std::uint32_t look = cfg_.look;
    const std::uint32_t window = look + 1;
    const std::uint32_t delay = look + (cfg_.tp ? tp_half_frames : 0u);
    float* line_l = line_.data();
    float* line_r = line_.data() + 2 * static_cast<std::size_t>(n_ring);
    const float ceiling = ceiling_;

    // Nothing to reduce in this block: the delay line alone (bit for bit).
    if (env_ == 1.0 && box_below_ == 0 && clamp_hold_ == 0) {
        float peak = 0.0f;
        for (std::uint32_t i = 0; i < frames; ++i) {
            const float a = std::fabs(left[i]);
            const float b = std::fabs(right[i]);
            peak = std::max(peak, std::max(a, b));
        }
        if (cfg_.tp) {
            // The interpolator also reads the last 15 frames before the block.
            const std::size_t base = static_cast<std::size_t>(w_) + n_ring;
            for (std::uint32_t j = 1; j < taps; ++j) {
                peak = std::max(peak, std::max(std::fabs(line_l[base - j]), std::fabs(line_r[base - j])));
            }
            peak *= taps_l1_;
        }
        if (peak <= ceiling) {
            for (std::uint32_t i = 0; i < frames; ++i) {
                const float xl = left[i];
                const float xr = right[i];
                line_l[w_] = xl;
                line_l[w_ + n_ring] = xl;
                line_r[w_] = xr;
                line_r[w_ + n_ring] = xr;
                const std::size_t out = static_cast<std::size_t>(w_) + n_ring - delay;
                left[i] = line_l[out];
                right[i] = line_r[out];
                w_ = w_ + 1 == n_ring ? 0 : w_ + 1;
            }
            t_ += frames;
            // The minimum is 1 (the window held only ones); the box is all ones.
            mins_[0] = 1.0;
            min_at_[0] = t_ - 1;
            min_head_ = 0;
            min_count_ = 1;
            box_pos_ = static_cast<std::uint32_t>((box_pos_ + frames) % window);
            isp_prev_ = 0.0f; // <= the ceiling, which is all it is compared with
            tp_last_l_ = 0.0f; // (no refinement next to it: safe)
            tp_last_r_ = 0.0f;
            gain_ = 1.0f;
            return;
        }
    }

    const double rel = release_coef_;
    const std::uint32_t cap = max_look_ + 1; // the minimum's ring
    double* mins = mins_.data();
    std::uint64_t* min_at = min_at_.data();
    double* box = box_.data();
    const double inv_window = 1.0 / static_cast<double>(window);
    float gain_min = gain_min_;
    float g_out = gain_;
    for (std::uint32_t i = 0; i < frames; ++i) {
        const float xl = left[i];
        const float xr = right[i];
        line_l[w_] = xl;
        line_l[w_ + n_ring] = xl;
        line_r[w_] = xr;
        line_r[w_ + n_ring] = xr;
        const std::size_t newest = static_cast<std::size_t>(w_) + n_ring;

        // 1. Detection.
        float peak;
        if (cfg_.tp) {
            const float* hl = line_l + newest - (taps - 1); // x[n-7] .. x[n+8]
            const float* hr = line_r + newest - (taps - 1);
            // The points n, n + 1/8 .. n + 7/8, n + 1 on each side.
            std::array<float, tp_oversample + 1> pl;
            std::array<float, tp_oversample + 1> pr;
            pl[0] = hl[tp_half_frames - 1];
            pr[0] = hr[tp_half_frames - 1];
            pl[tp_oversample] = hl[tp_half_frames];
            pr[tp_oversample] = hr[tp_half_frames];
            for (std::size_t k = 0; k < tp_phases; ++k) {
                const float* c = taps_[k].data();
                pl[k + 1] = dot_taps(c, hl);
                pr[k + 1] = dot_taps(c, hr);
            }
            const float isp = std::max(interval_peak(pl, tp_last_l_), interval_peak(pr, tp_last_r_));
            tp_last_l_ = pl[tp_phases];
            tp_last_r_ = pr[tp_phases];
            const float centre = std::max(std::fabs(pl[0]), std::fabs(pr[0]));
            peak = std::max(std::max(centre, isp), isp_prev_);
            isp_prev_ = isp;
        } else {
            peak = std::max(std::fabs(xl), std::fabs(xr));
        }

        // 2, 3. The gain it needs; the release.
        const double need = peak > ceiling ? static_cast<double>(ceiling) / static_cast<double>(peak) : 1.0;
        double e = 1.0 - (1.0 - env_) * rel;
        if (1.0 - e < env_flush) {
            e = 1.0;
        }
        e = std::min(e, need);
        env_ = e;

        // 4. The running minimum over the window, then its average.
        while (min_count_ > 0) {
            const std::uint32_t back = (min_head_ + min_count_ - 1) % cap;
            if (mins[back] < e) {
                break;
            }
            --min_count_;
        }
        {
            const std::uint32_t slot = (min_head_ + min_count_) % cap;
            mins[slot] = e;
            min_at[slot] = t_;
            ++min_count_;
        }
        if (t_ - min_at[min_head_] >= window) {
            min_head_ = min_head_ + 1 == cap ? 0 : min_head_ + 1;
            --min_count_;
        }
        const double h = mins[min_head_];
        const double old = box[box_pos_];
        box[box_pos_] = h;
        box_pos_ = box_pos_ + 1 == window ? 0 : box_pos_ + 1;
        box_below_ += (h < 1.0 ? 1u : 0u);
        box_below_ -= (old < 1.0 ? 1u : 0u);
        box_sum_ += h - old;
        float g;
        if (box_below_ == 0) {
            box_sum_ = static_cast<double>(window); // exact again
            g = 1.0f;
        } else {
            g = static_cast<float>(box_sum_ * inv_window);
        }

        // 5. The delayed frame, x the gain, clamped.
        const std::size_t out = newest - delay;
        const float lim = clamp_;
        left[i] = std::clamp(line_l[out] * g, -lim, lim);
        right[i] = std::clamp(line_r[out] * g, -lim, lim);
        if (clamp_hold_ > 0 && --clamp_hold_ == 0) {
            clamp_ = ceiling_;
        }
        gain_min = std::min(gain_min, g);
        g_out = g;
        w_ = w_ + 1 == n_ring ? 0 : w_ + 1;
        ++t_;
    }
    gain_min_ = gain_min;
    gain_ = g_out;
}

float MasterLimiter::gain_reduction_db() const noexcept
{
    return gain_to_db(gain_);
}

bool MasterLimiter::take_meter(float& max_db, float& now_db) noexcept
{
    const float max_gr = gain_to_db(gain_min_);
    const bool reduced = max_gr > limit_gr_meter_floor_db;
    const float now_gr = gain_to_db(gain_);
    max_db = reduced ? max_gr : 0.0f;
    now_db = reduced && now_gr > limit_gr_meter_floor_db ? now_gr : 0.0f;
    const bool post = reduced || posted_gr_;
    posted_gr_ = reduced;
    gain_min_ = gain_; // the next window starts from the gain now
    return post;
}

} // namespace pun::engine
