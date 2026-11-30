// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "instrument_dsp.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <complex>
#include <limits>
#include <numbers>
#include <stdexcept>

namespace pun::instruments {

namespace {

std::int64_t frames_of_ms(double ms, double rate) noexcept
{
    return static_cast<std::int64_t>(std::llround(ms * 0.001 * rate));
}

std::size_t idx(std::int64_t i) noexcept { return static_cast<std::size_t>(i); }

// In-place radix-2 FFT (size a power of two); inverse without the 1/n.
void fft(std::vector<std::complex<double>>& a, bool inverse)
{
    const std::size_t n = a.size();
    for (std::size_t i = 1, j = 0; i < n; ++i) {
        std::size_t bit = n >> 1;
        for (; (j & bit) != 0; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            std::swap(a[i], a[j]);
        }
    }
    for (std::size_t len = 2; len <= n; len <<= 1) {
        const double angle = (inverse ? 2.0 : -2.0) * std::numbers::pi / static_cast<double>(len);
        const std::complex<double> w(std::cos(angle), std::sin(angle));
        for (std::size_t i = 0; i < n; i += len) {
            std::complex<double> wk(1.0, 0.0);
            for (std::size_t k = 0; k < len / 2; ++k) {
                const auto u = a[i + k];
                const auto v = a[i + k + len / 2] * wk;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                wk *= w;
            }
        }
    }
}

std::size_t next_pow2(std::size_t n)
{
    std::size_t p = 1;
    while (p < n) {
        p <<= 1;
    }
    return p;
}

// A biquad, direct form 1, run over a whole array.
struct Biquad {
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
    void run(std::vector<float>& x) const
    {
        double x1 = 0.0, x2 = 0.0, y1 = 0.0, y2 = 0.0;
        for (float& v : x) {
            const double in = v;
            const double out = b0 * in + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
            x2 = x1;
            x1 = in;
            y2 = y1;
            y1 = out;
            v = static_cast<float>(out);
        }
    }
};

// The short-term level (RMS of the channels' mean square, dB) in windows of
// `window` frames every `hop` frames; entry i covers [i hop, i hop + window).
std::vector<double> short_term_db(const Audio& a, std::int64_t window, std::int64_t hop)
{
    std::vector<double> out;
    const std::int64_t n = a.frames();
    if (n <= 0 || window <= 0 || hop <= 0) {
        return out;
    }
    for (std::int64_t at = 0; at + window <= std::max(n, window); at += hop) {
        double sum = 0.0;
        std::int64_t count = 0;
        for (const auto& c : a.channels) {
            for (std::int64_t i = at; i < std::min(at + window, n); ++i) {
                sum += static_cast<double>(c[idx(i)]) * c[idx(i)];
                ++count;
            }
        }
        out.push_back(count > 0 && sum > 0.0 ? 10.0 * std::log10(sum / static_cast<double>(count)) : -300.0);
        if (at + window >= n) {
            break;
        }
    }
    return out;
}

double median_of(std::vector<double> v)
{
    if (v.empty()) {
        return 0.0;
    }
    const auto mid = v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2);
    std::nth_element(v.begin(), mid, v.end());
    return *mid;
}

} // namespace

double db_of_gain(double gain) noexcept { return gain > 0.0 ? 20.0 * std::log10(gain) : -300.0; }
double gain_of_db(double db) noexcept { return std::pow(10.0, db / 20.0); }

float peak(const Audio& a) noexcept { return peak(a, 0, a.frames()); }

float peak(const Audio& a, std::int64_t from, std::int64_t to) noexcept
{
    from = std::clamp<std::int64_t>(from, 0, a.frames());
    to = std::clamp<std::int64_t>(to, from, a.frames());
    float p = 0.0f;
    for (const auto& c : a.channels) {
        for (std::int64_t i = from; i < to; ++i) {
            p = std::max(p, std::abs(c[idx(i)]));
        }
    }
    return p;
}

void apply_gain(Audio& a, double gain) noexcept
{
    const auto g = static_cast<float>(gain);
    for (auto& c : a.channels) {
        for (float& v : c) {
            v *= g;
        }
    }
}

Audio to_mono(const Audio& a)
{
    Audio out;
    out.rate = a.rate;
    if (a.channel_count() < 2) {
        out.channels = a.channels;
        return out;
    }
    out.channels.resize(1);
    out.channels[0].resize(idx(a.frames()));
    for (std::int64_t i = 0; i < a.frames(); ++i) {
        out.channels[0][idx(i)] = 0.5f * (a.channels[0][idx(i)] + a.channels[1][idx(i)]);
    }
    return out;
}

Audio to_mono_aligned(const Audio& a, double max_lag_ms, MonoAlignment* alignment)
{
    if (a.channel_count() < 2) {
        return to_mono(a);
    }
    const auto& l = a.channels[0];
    const auto& r = a.channels[1];
    const std::int64_t n = a.frames();
    const std::int64_t max_lag = std::max<std::int64_t>(0, frames_of_ms(max_lag_ms, a.rate));
    // The loudest second (by the peak's place), within the sound.
    std::int64_t at = 0;
    float top = 0.0f;
    for (std::int64_t i = 0; i < n; ++i) {
        const float v = std::max(std::abs(l[idx(i)]), std::abs(r[idx(i)]));
        if (v > top) {
            top = v;
            at = i;
        }
    }
    const std::int64_t len = std::min<std::int64_t>(frames_of_ms(1000.0, a.rate), n - 2 * max_lag);
    const std::int64_t from = std::clamp<std::int64_t>(at - len / 8, max_lag, std::max(max_lag, n - max_lag - len));
    const auto corr_at = [&](std::int64_t lag) {
        double xy = 0.0, xx = 0.0, yy = 0.0;
        for (std::int64_t i = from; i < from + len; ++i) {
            const double x = l[idx(i)];
            const double y = r[idx(i + lag)];
            xy += x * y;
            xx += x * x;
            yy += y * y;
        }
        return xx > 0.0 && yy > 0.0 ? xy / std::sqrt(xx * yy) : 0.0;
    };
    MonoAlignment m;
    if (len > 0) {
        m.plain_correlation = corr_at(0);
        m.correlation = m.plain_correlation;
        for (std::int64_t lag = -max_lag; lag <= max_lag; ++lag) {
            const double c = corr_at(lag);
            if (c > m.correlation) {
                m.correlation = c;
                m.lag = lag;
            }
        }
    }
    if (alignment != nullptr) {
        *alignment = m;
    }
    Audio out;
    out.rate = a.rate;
    out.channels.assign(1, std::vector<float>(idx(n), 0.0f));
    for (std::int64_t i = 0; i < n; ++i) {
        const std::int64_t j = i + m.lag;
        const float y = j >= 0 && j < n ? r[idx(j)] : 0.0f;
        out.channels[0][idx(i)] = 0.5f * (l[idx(i)] + y);
    }
    return out;
}

double side_to_mid_db(const Audio& a) noexcept
{
    if (a.channel_count() < 2) {
        return -300.0;
    }
    double mid = 0.0;
    double side = 0.0;
    for (std::int64_t i = 0; i < a.frames(); ++i) {
        const double l = a.channels[0][idx(i)];
        const double r = a.channels[1][idx(i)];
        mid += (l + r) * (l + r);
        side += (l - r) * (l - r);
    }
    if (mid <= 0.0) {
        return side > 0.0 ? 300.0 : -300.0;
    }
    return side > 0.0 ? 10.0 * std::log10(side / mid) : -300.0;
}

Audio cut(const Audio& a, std::int64_t from, std::int64_t to)
{
    from = std::clamp<std::int64_t>(from, 0, a.frames());
    to = std::clamp<std::int64_t>(to, from, a.frames());
    Audio out;
    out.rate = a.rate;
    for (const auto& c : a.channels) {
        out.channels.emplace_back(c.begin() + from, c.begin() + to);
    }
    return out;
}

void fade_in(Audio& a, std::int64_t frames) noexcept
{
    frames = std::min(frames, a.frames());
    for (auto& c : a.channels) {
        for (std::int64_t i = 0; i < frames; ++i) {
            const double t = (static_cast<double>(i) + 0.5) / static_cast<double>(frames);
            c[idx(i)] *= static_cast<float>(0.5 - 0.5 * std::cos(std::numbers::pi * t));
        }
    }
}

void fade_out(Audio& a, std::int64_t frames) noexcept
{
    frames = std::min(frames, a.frames());
    const std::int64_t n = a.frames();
    for (auto& c : a.channels) {
        for (std::int64_t i = 0; i < frames; ++i) {
            const double t = (static_cast<double>(i) + 0.5) / static_cast<double>(frames);
            c[idx(n - 1 - i)] *= static_cast<float>(0.5 - 0.5 * std::cos(std::numbers::pi * t));
        }
    }
}

// ---- trimming ----------------------------------------------------------------

TrimResult find_trim(const Audio& a, const TrimSettings& s)
{
    TrimResult r;
    const std::int64_t n = a.frames();
    r.end = n;
    const float top = peak(a);
    if (n == 0 || top <= 0.0f) {
        return r;
    }
    // The onset: the first frame above head_db under the peak.
    const auto head = static_cast<float>(top * gain_of_db(s.head_db));
    std::int64_t onset = 0;
    for (; onset < n; ++onset) {
        bool above = false;
        for (const auto& c : a.channels) {
            above = above || std::abs(c[idx(onset)]) >= head;
        }
        if (above) {
            break;
        }
    }
    r.start = std::max<std::int64_t>(0, onset - frames_of_ms(s.pre_ms, a.rate));
    // The tail: the last window whose peak is above tail_db under the peak.
    const std::int64_t window = std::max<std::int64_t>(1, frames_of_ms(s.window_ms, a.rate));
    const auto tail = static_cast<float>(top * gain_of_db(s.tail_db));
    std::int64_t last = r.start;
    for (std::int64_t at = r.start; at < n; at += window) {
        if (peak(a, at, at + window) >= tail) {
            last = std::min(n, at + window);
        }
    }
    r.end = std::max(last, std::min(n, r.start + window));
    r.tail_cut = r.end < n;
    if (s.max_seconds > 0.0) {
        const std::int64_t cap = r.start + static_cast<std::int64_t>(std::llround(s.max_seconds * a.rate));
        if (cap < r.end) {
            r.end = cap;
            r.capped = true;
        }
    }
    return r;
}

Audio trim(const Audio& a, const TrimSettings& s, TrimResult* result)
{
    const TrimResult r = find_trim(a, s);
    if (result != nullptr) {
        *result = r;
    }
    Audio out = cut(a, r.start, r.end);
    if (r.start > 0) {
        fade_in(out, std::min<std::int64_t>(frames_of_ms(1.0, a.rate), out.frames() / 4));
    }
    if (r.tail_cut || r.capped) {
        // At the cap the fade is longer (the sound is still well above the floor).
        const double ms = r.capped ? std::max(s.fade_ms, 250.0) : s.fade_ms;
        fade_out(out, std::min<std::int64_t>(frames_of_ms(ms, a.rate), out.frames() / 2));
    }
    return out;
}

// ---- levels ------------------------------------------------------------------

Audio k_weighted(const Audio& a)
{
    const double fs = a.rate;
    Biquad shelf;
    {
        const double f0 = 1681.974450955533;
        const double g = 3.999843853973347;
        const double q = 0.7071752369554196;
        const double k = std::tan(std::numbers::pi * f0 / fs);
        const double vh = std::pow(10.0, g / 20.0);
        const double vb = std::pow(vh, 0.4996667741545416);
        const double a0 = 1.0 + k / q + k * k;
        shelf.b0 = (vh + vb * k / q + k * k) / a0;
        shelf.b1 = 2.0 * (k * k - vh) / a0;
        shelf.b2 = (vh - vb * k / q + k * k) / a0;
        shelf.a1 = 2.0 * (k * k - 1.0) / a0;
        shelf.a2 = (1.0 - k / q + k * k) / a0;
    }
    Biquad high_pass;
    {
        const double f0 = 38.13547087602444;
        const double q = 0.5003270373238773;
        const double k = std::tan(std::numbers::pi * f0 / fs);
        const double a0 = 1.0 + k / q + k * k;
        high_pass.b0 = 1.0;
        high_pass.b1 = -2.0;
        high_pass.b2 = 1.0;
        high_pass.a1 = 2.0 * (k * k - 1.0) / a0;
        high_pass.a2 = (1.0 - k / q + k * k) / a0;
    }
    Audio out = a;
    for (auto& c : out.channels) {
        shelf.run(c);
        high_pass.run(c);
    }
    return out;
}

double loudest_momentary_lufs(const Audio& a, std::int64_t from, std::int64_t to)
{
    const Audio k = k_weighted(a);
    const std::int64_t n = k.frames();
    from = std::clamp<std::int64_t>(from, 0, n);
    to = to < 0 ? n : std::clamp<std::int64_t>(to, from, n);
    const std::int64_t window = std::max<std::int64_t>(1, frames_of_ms(400.0, k.rate));
    const std::int64_t hop = std::max<std::int64_t>(1, frames_of_ms(100.0, k.rate));
    // Prefix sums of the channels' summed squares.
    std::vector<double> sum(idx(n) + 1, 0.0);
    for (std::int64_t i = 0; i < n; ++i) {
        double s = 0.0;
        for (const auto& c : k.channels) {
            s += static_cast<double>(c[idx(i)]) * c[idx(i)];
        }
        sum[idx(i) + 1] = sum[idx(i)] + s;
    }
    double best = 0.0;
    for (std::int64_t at = from;; at += hop) {
        const std::int64_t end = std::min(at + window, to);
        const double ms = (sum[idx(end)] - sum[idx(at)]) / static_cast<double>(window);
        best = std::max(best, ms);
        if (at + window >= to) {
            break;
        }
    }
    return best > 0.0 ? -0.691 + 10.0 * std::log10(best) : -300.0;
}

// ---- loops -------------------------------------------------------------------

Region steady_region(const Audio& a, double tolerance_db)
{
    Region r;
    const std::int64_t hop = std::max<std::int64_t>(1, frames_of_ms(10.0, a.rate));
    const std::int64_t window = std::max<std::int64_t>(1, frames_of_ms(50.0, a.rate));
    const auto levels = short_term_db(a, window, hop);
    if (levels.empty()) {
        return r;
    }
    const double top = *std::max_element(levels.begin(), levels.end());
    std::vector<double> loud;
    for (double l : levels) {
        if (l > top - 20.0) {
            loud.push_back(l);
        }
    }
    const double median = median_of(loud);
    const auto steady = [&](std::size_t i) { return std::abs(levels[i] - median) <= tolerance_db; };
    // The first window that starts 200 ms in a row of steady windows.
    const std::size_t run = std::max<std::size_t>(1, static_cast<std::size_t>(200.0 / 10.0));
    std::size_t first = levels.size();
    for (std::size_t i = 0; i + run <= levels.size(); ++i) {
        bool all = true;
        for (std::size_t j = i; j < i + run && all; ++j) {
            all = steady(j);
        }
        if (all) {
            first = i;
            break;
        }
    }
    if (first == levels.size()) {
        return r;
    }
    std::size_t last = first;
    for (std::size_t i = levels.size(); i-- > first;) {
        if (levels[i] >= median - tolerance_db) {
            last = i;
            break;
        }
    }
    r.start = static_cast<std::int64_t>(first) * hop;
    r.end = std::min(a.frames(), static_cast<std::int64_t>(last) * hop + window);
    return r;
}

double loop_phase_error(double length, double period, const std::vector<double>& ratios) noexcept
{
    if (!(period > 0.0)) {
        return 0.0;
    }
    double worst = 0.0;
    for (const double ratio : ratios) {
        const double k = length / period * ratio;
        worst = std::max(worst, std::abs(k - std::round(k)));
    }
    return worst;
}

LoopFound find_loop(const Audio& a, const LoopSearch& s)
{
    LoopFound best;
    const std::int64_t w = std::max<std::int64_t>(64, s.crossfade);
    const std::int64_t latest = s.latest_end < 0 ? s.region.end : std::min(s.latest_end, s.region.end);
    const std::int64_t earliest_end = s.region.start + w + s.min_length;
    if (latest <= earliest_end || s.min_length <= 0 || s.max_length < s.min_length || a.channels.empty()) {
        return best;
    }
    // Prefix sums of squares, per channel, for the windows' energies.
    std::vector<std::vector<double>> sq;
    for (const auto& c : a.channels) {
        std::vector<double> p(c.size() + 1, 0.0);
        for (std::size_t i = 0; i < c.size(); ++i) {
            p[i + 1] = p[i] + static_cast<double>(c[i]) * c[i];
        }
        sq.push_back(std::move(p));
    }
    const auto energy = [&](std::int64_t from, std::int64_t to) {
        double e = 0.0;
        for (const auto& p : sq) {
            e += p[idx(to)] - p[idx(from)];
        }
        return e;
    };
    double best_score = -std::numeric_limits<double>::infinity();
    const int candidates = std::max(1, s.end_candidates);
    // Ends spread over the last 40 % of the possible range, the latest first.
    const auto span = static_cast<double>(latest - earliest_end) * 0.4;
    for (int k = 0; k < candidates; ++k) {
        const std::int64_t e =
            latest - (candidates == 1 ? 0 : static_cast<std::int64_t>(std::llround(span * k / (candidates - 1))));
        const std::int64_t s_lo = std::max(s.region.start + w, e - s.max_length);
        const std::int64_t s_hi = e - s.min_length;
        if (s_hi < s_lo) {
            continue;
        }
        // Correlate the window before e with every window before s in [s_lo, s_hi].
        const std::int64_t seg_from = s_lo - w;
        const std::int64_t seg_len = s_hi - s_lo + w;
        const std::size_t n = next_pow2(idx(seg_len + w));
        std::vector<double> num(idx(s_hi - s_lo + 1), 0.0);
        for (const auto& c : a.channels) {
            std::vector<std::complex<double>> seg(n);
            std::vector<std::complex<double>> ref(n);
            for (std::int64_t i = 0; i < seg_len; ++i) {
                seg[idx(i)] = c[idx(seg_from + i)];
            }
            for (std::int64_t i = 0; i < w; ++i) {
                ref[idx(i)] = c[idx(e - w + i)];
            }
            fft(seg, false);
            fft(ref, false);
            for (std::size_t i = 0; i < n; ++i) {
                seg[i] *= std::conj(ref[i]);
            }
            fft(seg, true);
            for (std::size_t d = 0; d < num.size(); ++d) {
                num[d] += seg[d].real() / static_cast<double>(n);
            }
        }
        const double e_ref = energy(e - w, e);
        if (e_ref <= 0.0) {
            continue;
        }
        for (std::size_t d = 0; d < num.size(); ++d) {
            const std::int64_t start = s_lo + static_cast<std::int64_t>(d);
            const double e_s = energy(start - w, start);
            if (e_s <= 0.0) {
                continue;
            }
            const double corr = num[d] / std::sqrt(e_ref * e_s);
            const double level = 10.0 * std::log10(e_ref / e_s);
            const double length = static_cast<double>(e - start);
            const double phase = loop_phase_error(length, s.period, s.ratios);
            const double score =
                corr - 0.02 * std::abs(level) + 0.002 * length / static_cast<double>(s.max_length) - 2.0 * phase;
            if (score > best_score) {
                best_score = score;
                best.ok = true;
                best.start = start;
                best.end = e;
                best.correlation = corr;
                best.level_diff_db = level;
                best.phase_error = phase;
            }
        }
    }
    return best;
}

// ---- checks on a render --------------------------------------------------------

double click_score_db(std::span<const float> x, double rate, std::int64_t from, std::int64_t to, double window_ms)
{
    const auto n = static_cast<std::int64_t>(x.size());
    from = std::clamp<std::int64_t>(from, 2, n);
    to = std::clamp<std::int64_t>(to, from, n);
    const std::int64_t window = std::max<std::int64_t>(4, frames_of_ms(window_ms, rate));
    std::vector<double> energies;
    for (std::int64_t at = from; at + window <= to; at += window) {
        double e = 0.0;
        for (std::int64_t i = at; i < at + window; ++i) {
            const double d = static_cast<double>(x[idx(i)]) - 2.0 * x[idx(i - 1)] + x[idx(i - 2)];
            e += d * d;
        }
        energies.push_back(e);
    }
    if (energies.size() < 3) {
        return 0.0;
    }
    const double top = *std::max_element(energies.begin(), energies.end());
    const double median = median_of(energies);
    if (median <= 0.0) {
        return top > 0.0 ? 300.0 : 0.0;
    }
    return 10.0 * std::log10(top / median);
}

double ripple_db(std::span<const float> x, double rate, std::int64_t from, std::int64_t to, double window_ms)
{
    const auto n = static_cast<std::int64_t>(x.size());
    from = std::clamp<std::int64_t>(from, 0, n);
    to = std::clamp<std::int64_t>(to, from, n);
    const std::int64_t window = std::max<std::int64_t>(1, frames_of_ms(window_ms, rate));
    double lo = std::numeric_limits<double>::infinity();
    double hi = 0.0;
    for (std::int64_t at = from; at + window <= to; at += window) {
        double e = 0.0;
        for (std::int64_t i = at; i < at + window; ++i) {
            e += static_cast<double>(x[idx(i)]) * x[idx(i)];
        }
        lo = std::min(lo, e);
        hi = std::max(hi, e);
    }
    if (hi <= 0.0 || !(lo > 0.0) || !std::isfinite(lo)) {
        return hi > 0.0 ? 300.0 : 0.0;
    }
    return 10.0 * std::log10(hi / lo);
}

std::optional<double> pitch_cents_near(std::span<const float> x, double rate, double expected_hz, double search_cents)
{
    if (!(expected_hz > 0.0) || x.empty()) {
        return std::nullopt;
    }
    const double period = rate / expected_hz;
    // A multiple of the period near 200 frames: finer in cents for short
    // periods, while the neighbouring multiples stay outside the search.
    const double ratio = std::exp2(search_cents / 1200.0);
    // The neighbouring multiples ((k +- 1) periods) at least half a period
    // (and a frame) outside the search.
    const double k_max = std::floor((0.5 - 1.5 / period) / (ratio - 1.0));
    const double k = std::clamp(std::round(200.0 / period), 1.0, std::max(1.0, k_max));
    const double centre = k * period;
    const auto lo = static_cast<std::int64_t>(std::floor(centre / ratio)) - 1;
    const auto hi = static_cast<std::int64_t>(std::ceil(centre * ratio)) + 1;
    const auto n = static_cast<std::int64_t>(x.size());
    const std::int64_t len = n - hi;
    if (lo < 2 || len < hi) {
        return std::nullopt;
    }
    std::vector<double> r;
    r.reserve(idx(hi - lo + 1));
    for (std::int64_t lag = lo; lag <= hi; ++lag) {
        double xy = 0.0, xx = 0.0, yy = 0.0;
        for (std::int64_t i = 0; i < len; ++i) {
            const double a = x[idx(i)];
            const double b = x[idx(i + lag)];
            xy += a * b;
            xx += a * a;
            yy += b * b;
        }
        r.push_back(xx > 0.0 && yy > 0.0 ? xy / std::sqrt(xx * yy) : 0.0);
    }
    std::size_t at = 1;
    for (std::size_t i = 1; i + 1 < r.size(); ++i) {
        if (r[i] > r[at]) {
            at = i;
        }
    }
    if (r[at] < 0.5) {
        return std::nullopt;
    }
    const double y0 = r[at - 1], y1 = r[at], y2 = r[at + 1];
    const double denom = y0 - 2.0 * y1 + y2;
    const double shift = denom < 0.0 ? std::clamp(0.5 * (y0 - y2) / denom, -0.5, 0.5) : 0.0;
    const double lag = static_cast<double>(lo + static_cast<std::int64_t>(at)) + shift;
    const double hz = rate * k / lag;
    return 1200.0 * std::log2(hz / expected_hz);
}

double note_hz(double note) noexcept { return 440.0 * std::exp2((note - 69.0) / 12.0); }

int note_from_name(std::string_view name) noexcept
{
    if (name.size() < 2) {
        return -1;
    }
    static constexpr int pitch_class[7] = {9, 11, 0, 2, 4, 5, 7}; // A..G
    const char letter = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
    if (letter < 'A' || letter > 'G') {
        return -1;
    }
    int pc = pitch_class[letter - 'A'];
    std::size_t i = 1;
    if (name[i] == '#') {
        ++pc;
        ++i;
    } else if (name[i] == 'b' && i + 1 < name.size()) {
        --pc;
        ++i;
    }
    bool negative = false;
    if (i < name.size() && name[i] == '-') {
        negative = true;
        ++i;
    }
    if (i >= name.size()) {
        return -1;
    }
    int octave = 0;
    for (; i < name.size(); ++i) {
        if (name[i] < '0' || name[i] > '9') {
            return -1;
        }
        octave = octave * 10 + (name[i] - '0');
        if (octave > 10) {
            return -1;
        }
    }
    const int note = ((negative ? -octave : octave) + 1) * 12 + pc;
    return note >= 0 && note <= 127 ? note : -1;
}

} // namespace pun::instruments
