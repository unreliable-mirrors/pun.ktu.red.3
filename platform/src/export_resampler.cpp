// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/export_resampler.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <numeric>
#include <vector>

namespace pun::platform {

namespace {

// The modified Bessel function of the first kind, order 0 (series).
double bessel_i0(double x)
{
    double sum = 1.0;
    double term = 1.0;
    const double q = x * x / 4.0;
    for (int k = 1; k < 200; ++k) {
        term *= q / (static_cast<double>(k) * static_cast<double>(k));
        sum += term;
        if (term < sum * 1e-17) {
            break;
        }
    }
    return sum;
}

// Kaiser's beta for a stopband attenuation above 50 dB.
double kaiser_beta(double db) { return 0.1102 * (db - 8.7); }

std::int64_t whole_hz(double rate) { return std::max<std::int64_t>(1, std::llround(rate)); }

} // namespace

ExportResampler::ExportResampler(double from_rate, double to_rate, std::size_t channels)
    : from_(whole_hz(from_rate)), to_(whole_hz(to_rate))
{
    const std::int64_t g = std::gcd(from_, to_);
    m_ = from_ / g;
    l_ = to_ / g;
    const double down = static_cast<double>(from_) / static_cast<double>(std::min(from_, to_)); // >= 1
    half_ = static_cast<int>(std::ceil(half_taps * down));
    fc_ = 0.5 * (passband + stopband) / down; // the transition's middle, cycles per input frame
    beta_ = kaiser_beta(stop_db);

    if (l_ <= max_table_phases) {
        table_.resize(static_cast<std::size_t>(l_) * static_cast<std::size_t>(taps()));
        for (std::int64_t p = 0; p < l_; ++p) {
            compute_taps(p, table_.data() + static_cast<std::size_t>(p) * static_cast<std::size_t>(taps()));
        }
    } else {
        scratch_.resize(static_cast<std::size_t>(taps()));
    }

    buf_.assign(std::max<std::size_t>(1, channels), std::vector<float>(static_cast<std::size_t>(half_), 0.0f));
    base_ = -half_;
}

void ExportResampler::compute_taps(std::int64_t phase, float* taps) const
{
    const int n = 2 * half_;
    const double frac = static_cast<double>(phase) / static_cast<double>(l_);
    const double i0_beta = bessel_i0(beta_);
    double sum = 0.0;
    std::vector<double> h(static_cast<std::size_t>(n));
    for (int j = 0; j < n; ++j) {
        // Distance from the output position to input frame i - half + 1 + j.
        const double t = frac + static_cast<double>(half_ - 1 - j);
        const double x = t / static_cast<double>(half_);
        double w = 0.0;
        if (std::abs(x) < 1.0) {
            w = bessel_i0(beta_ * std::sqrt(1.0 - x * x)) / i0_beta;
        }
        const double a = 2.0 * fc_ * t;
        const double sinc = a == 0.0 ? 1.0 : std::sin(std::numbers::pi * a) / (std::numbers::pi * a);
        h[static_cast<std::size_t>(j)] = 2.0 * fc_ * sinc * w;
        sum += h[static_cast<std::size_t>(j)];
    }
    for (int j = 0; j < n; ++j) {
        taps[j] = static_cast<float>(h[static_cast<std::size_t>(j)] / sum);
    }
}

std::int64_t ExportResampler::output_frames(std::int64_t in_frames, double from_rate, double to_rate)
{
    if (in_frames <= 0) {
        return 0;
    }
    const std::int64_t from = whole_hz(from_rate);
    const std::int64_t to = whole_hz(to_rate);
    const std::int64_t g = std::gcd(from, to);
    const std::int64_t m = from / g;
    const std::int64_t l = to / g;
    // ceil(in * L / M), without overflow for any realistic length.
    const std::int64_t whole = in_frames / m;
    const std::int64_t rest = in_frames % m;
    return whole * l + (rest * l + m - 1) / m;
}

void ExportResampler::push(const float* const* in, std::size_t frames, std::vector<std::vector<float>>& out)
{
    if (finished_ || frames == 0) {
        return;
    }
    for (std::size_t c = 0; c < buf_.size(); ++c) {
        buf_[c].insert(buf_[c].end(), in[c], in[c] + frames);
    }
    in_count_ += static_cast<std::int64_t>(frames);
    produce(out);
    compact();
}

void ExportResampler::finish(std::vector<std::vector<float>>& out)
{
    if (finished_) {
        return;
    }
    finished_ = true;
    for (auto& b : buf_) {
        b.insert(b.end(), static_cast<std::size_t>(half_) + 1, 0.0f); // silence after the end
    }
    produce(out);
}

void ExportResampler::produce(std::vector<std::vector<float>>& out)
{
    if (out.size() < buf_.size()) {
        out.resize(buf_.size());
    }
    const std::int64_t total = finished_ ? output_frames(in_count_, static_cast<double>(from_), static_cast<double>(to_)) : 0;
    const int n = taps();
    const std::int64_t step_whole = m_ / l_;
    const std::int64_t step_rest = m_ % l_;
    for (;;) {
        if (finished_ ? out_count_ >= total : pos_ + half_ >= in_count_) {
            break;
        }
        const float* taps = nullptr;
        if (!table_.empty()) {
            taps = table_.data() + static_cast<std::size_t>(phase_) * static_cast<std::size_t>(n);
        } else {
            compute_taps(phase_, scratch_.data());
            taps = scratch_.data();
        }
        const std::size_t first = static_cast<std::size_t>(pos_ - half_ + 1 - base_);
        for (std::size_t c = 0; c < buf_.size(); ++c) {
            const float* x = buf_[c].data() + first;
            // Four running sums (taps() is even, a multiple of 2): float
            // precision is ~-140 dB over a few hundred taps, below the
            // kernel's own stopband.
            float a0 = 0.0f, a1 = 0.0f, a2 = 0.0f, a3 = 0.0f;
            int j = 0;
            for (; j + 4 <= n; j += 4) {
                a0 += x[j] * taps[j];
                a1 += x[j + 1] * taps[j + 1];
                a2 += x[j + 2] * taps[j + 2];
                a3 += x[j + 3] * taps[j + 3];
            }
            for (; j < n; ++j) {
                a0 += x[j] * taps[j];
            }
            out[c].push_back((a0 + a1) + (a2 + a3));
        }
        ++out_count_;
        pos_ += step_whole;
        phase_ += step_rest;
        if (phase_ >= l_) {
            phase_ -= l_;
            ++pos_;
        }
    }
}

void ExportResampler::compact()
{
    // Frames before the next output's first tap are no longer read.
    const std::int64_t keep_from = pos_ - half_ + 1;
    const std::int64_t drop = keep_from - base_;
    if (drop < (1 << 16)) {
        return;
    }
    for (auto& b : buf_) {
        b.erase(b.begin(), b.begin() + static_cast<std::ptrdiff_t>(drop));
    }
    base_ += drop;
}

} // namespace pun::platform
