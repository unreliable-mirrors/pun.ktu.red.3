// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/note_name.hpp>
#include <pun/ui/spectrum.hpp>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <limits>
#include <numbers>
#include <utility>

namespace pun::ui {

namespace {

constexpr double two_pi = 2.0 * std::numbers::pi;

// The smoothing kernel's integral from 0 to x (odd in x): 1 over its flat
// top (half-width `top`), then falling linearly to 0 over `skirt`.
double kernel_area(double x, double top, double skirt) noexcept
{
    const double a = std::fabs(x);
    double r = 0.0;
    if (a <= top) {
        r = a;
    } else if (skirt > 0.0 && a < top + skirt) {
        const double d = a - top;
        r = top + d - d * d / (2.0 * skirt);
    } else {
        r = top + skirt / 2.0;
    }
    return x < 0.0 ? -r : r;
}

} // namespace

double spectrum_hz(double x) noexcept
{
    return spectrum_low_hz * std::pow(spectrum_high_hz / spectrum_low_hz, x);
}

double spectrum_x(double hz) noexcept
{
    return std::log(hz / spectrum_low_hz) / std::log(spectrum_high_hz / spectrum_low_hz);
}

// --- RealFft ---------------------------------------------------------------

RealFft::RealFft(std::size_t size) : n_(size)
{
    assert(size >= 4 && (size & (size - 1)) == 0);
    const std::size_t m = n_ / 2;
    buf_.resize(m);
    twiddle_.resize(m / 2);
    for (std::size_t k = 0; k < twiddle_.size(); ++k) {
        const double a = -two_pi * static_cast<double>(k) / static_cast<double>(m);
        twiddle_[k] = {static_cast<float>(std::cos(a)), static_cast<float>(std::sin(a))};
    }
    split_.resize(m);
    for (std::size_t k = 0; k < m; ++k) {
        const double a = -two_pi * static_cast<double>(k) / static_cast<double>(n_);
        split_[k] = {static_cast<float>(std::cos(a)), static_cast<float>(std::sin(a))};
    }
    bitrev_.resize(m);
    unsigned bits = 0;
    while ((std::size_t{1} << bits) < m) {
        ++bits;
    }
    for (std::size_t i = 0; i < m; ++i) {
        std::uint32_t r = 0;
        for (unsigned b = 0; b < bits; ++b) {
            if ((i >> b) & 1u) {
                r |= 1u << (bits - 1 - b);
            }
        }
        bitrev_[i] = r;
    }
}

void RealFft::complex_fft() noexcept
{
    const std::size_t m = buf_.size();
    for (std::size_t i = 0; i < m; ++i) {
        const std::size_t j = bitrev_[i];
        if (i < j) {
            std::swap(buf_[i], buf_[j]);
        }
    }
    std::complex<float>* const a = buf_.data();
    for (std::size_t len = 2; len <= m; len <<= 1) {
        const std::size_t half = len / 2;
        const std::size_t step = m / len;
        for (std::size_t i = 0; i < m; i += len) {
            for (std::size_t j = 0; j < half; ++j) {
                const std::complex<float> w = twiddle_[j * step];
                const std::complex<float> b = a[i + j + half];
                // Written out: std::complex's operator* checks for NaN.
                const std::complex<float> t{w.real() * b.real() - w.imag() * b.imag(),
                                            w.real() * b.imag() + w.imag() * b.real()};
                const std::complex<float> u = a[i + j];
                a[i + j] = u + t;
                a[i + j + half] = u - t;
            }
        }
    }
}

namespace {

// The split of a half-size complex FFT of the even (real) and odd
// (imaginary) samples into the real input's X_k, k = 1..m-1.
inline std::complex<float> split_bin(std::complex<float> zk, std::complex<float> zm, std::complex<float> w) noexcept
{
    const std::complex<float> zc = std::conj(zm);
    const std::complex<float> e = (zk + zc) * 0.5f;
    const std::complex<float> d = zk - zc; // 2i O_k
    const std::complex<float> o{d.imag() * 0.5f, -d.real() * 0.5f};
    return {e.real() + w.real() * o.real() - w.imag() * o.imag(), e.imag() + w.real() * o.imag() + w.imag() * o.real()};
}

} // namespace

void RealFft::transform(std::span<const float> in, std::span<std::complex<float>> out) noexcept
{
    const std::size_t m = n_ / 2;
    assert(in.size() >= n_ && out.size() >= m + 1);
    for (std::size_t k = 0; k < m; ++k) {
        buf_[k] = {in[2 * k], in[2 * k + 1]};
    }
    complex_fft();
    out[0] = {buf_[0].real() + buf_[0].imag(), 0.0f};
    out[m] = {buf_[0].real() - buf_[0].imag(), 0.0f};
    for (std::size_t k = 1; k < m; ++k) {
        out[k] = split_bin(buf_[k], buf_[m - k], split_[k]);
    }
}

void RealFft::power(std::span<const float> in, std::span<float> out) noexcept
{
    const std::size_t m = n_ / 2;
    assert(in.size() >= n_ && out.size() >= m + 1);
    for (std::size_t k = 0; k < m; ++k) {
        buf_[k] = {in[2 * k], in[2 * k + 1]};
    }
    complex_fft();
    const float dc = buf_[0].real() + buf_[0].imag();
    const float nyquist = buf_[0].real() - buf_[0].imag();
    out[0] = dc * dc;
    out[m] = nyquist * nyquist;
    for (std::size_t k = 1; k < m; ++k) {
        const std::complex<float> x = split_bin(buf_[k], buf_[m - k], split_[k]);
        out[k] = x.real() * x.real() + x.imag() * x.imag();
    }
}

// --- SpectrumAnalyzer ------------------------------------------------------

SpectrumAnalyzer::SpectrumAnalyzer(std::size_t points) : fft_(spectrum_fft_size)
{
    points = std::max<std::size_t>(points, 2);
    window_.resize(spectrum_fft_size);
    window_power_ = 0.0;
    for (std::size_t i = 0; i < spectrum_fft_size; ++i) {
        const double w = 0.5 - 0.5 * std::cos(two_pi * static_cast<double>(i) / static_cast<double>(spectrum_fft_size));
        window_[i] = static_cast<float>(w);
        window_power_ += static_cast<double>(window_[i]) * static_cast<double>(window_[i]);
    }
    history_.assign(spectrum_fft_size, 0.0f);
    frame_.assign(spectrum_fft_size, 0.0f);
    power_.assign(spectrum_fft_size / 2 + 1, 0.0f);
    kernel_first_.assign(points, 0);
    kernel_offset_.assign(points + 1, 0);
    latest_.assign(points, spectrum_floor_db);
    level_.assign(points, spectrum_floor_db);
    peak_.assign(points, spectrum_floor_db);
    hold_until_.assign(points, -std::numeric_limits<double>::infinity());
}

double SpectrumAnalyzer::point_x(std::size_t i) const noexcept
{
    return static_cast<double>(i) / static_cast<double>(points() - 1);
}

void SpectrumAnalyzer::set_rate(double rate)
{
    rate_ = rate;
    const double bin_hz = rate / static_cast<double>(spectrum_fft_size);
    const double band = std::pow(2.0, spectrum_smoothing_octaves / 2.0) - std::pow(2.0, -spectrum_smoothing_octaves / 2.0);
    const long last_bin = static_cast<long>(spectrum_fft_size / 2);
    weights_.clear();
    for (std::size_t i = 0; i < points(); ++i) {
        const double hz = point_hz(i);
        const double c = hz / bin_hz;
        // A trapezoid of equivalent width (and width at half height) 1/12
        // octave: flat over its middle half, but over 4 bins at least.
        const double width = hz * band / bin_hz;
        const double flat = std::max(spectrum_min_band_bins, width / 2.0);
        const double top = flat / 2.0;
        const double skirt = std::max(0.0, width - flat);
        // Bin k covers k +- 0.5; DC (bin 0) is left out, so an offset does
        // not show at 20 Hz.
        const double reach = top + skirt;
        const long lo = std::max(1L, static_cast<long>(std::ceil(c - reach - 0.5)));
        const long hi = std::min(last_bin, static_cast<long>(std::floor(c + reach + 0.5)));
        kernel_first_[i] = static_cast<std::uint32_t>(lo);
        kernel_offset_[i] = static_cast<std::uint32_t>(weights_.size());
        for (long k = lo; k <= hi; ++k) {
            const double d = static_cast<double>(k) - c;
            weights_.push_back(static_cast<float>(kernel_area(d + 0.5, top, skirt) - kernel_area(d - 0.5, top, skirt)));
        }
    }
    kernel_offset_[points()] = static_cast<std::uint32_t>(weights_.size());
}

void SpectrumAnalyzer::restart() noexcept
{
    due_ = spectrum_fft_size;
    write_ = 0;
    ++restarts_;
}

void SpectrumAnalyzer::clear() noexcept
{
    std::fill(latest_.begin(), latest_.end(), spectrum_floor_db);
    std::fill(level_.begin(), level_.end(), spectrum_floor_db);
    std::fill(peak_.begin(), peak_.end(), spectrum_floor_db);
    std::fill(hold_until_.begin(), hold_until_.end(), -std::numeric_limits<double>::infinity());
    rate_ = 0.0;
    started_ = false;
    fed_end_ = 0;
    last_advance_ = -1.0;
    moved_ = true;
    due_ = spectrum_fft_size;
    write_ = 0;
}

std::size_t SpectrumAnalyzer::feed(std::span<const float> frames, std::uint64_t end, double sample_rate, double now_ms)
{
    if (frames.empty() || !(sample_rate > 0.0)) {
        return 0;
    }
    const std::uint64_t n = frames.size();
    const std::uint64_t first = end >= n ? end - n : 0;
    if (!started_ || sample_rate != rate_ || end < fed_end_) {
        if (sample_rate != rate_) {
            set_rate(sample_rate);
        }
        started_ = true;
        restart();
        fed_end_ = first;
    } else if (first > fed_end_) {
        ++gaps_; // the frames between were not read
        restart();
        fed_end_ = first;
    }
    if (end <= fed_end_) {
        return 0;
    }
    std::span<const float> src = frames.subspan(static_cast<std::size_t>(n - (end - fed_end_)));
    fed_end_ = end;
    constexpr std::size_t mask = spectrum_fft_size - 1;
    std::size_t ran = 0;
    while (!src.empty()) {
        const std::size_t take = std::min(src.size(), due_);
        for (std::size_t i = 0; i < take; ++i) {
            history_[write_] = src[i];
            write_ = (write_ + 1) & mask;
        }
        src = src.subspan(take);
        due_ -= take;
        if (due_ == 0) {
            analyze(now_ms);
            ++ran;
            due_ = spectrum_hop;
        }
    }
    return ran;
}

void SpectrumAnalyzer::analyze(double now_ms) noexcept
{
    constexpr std::size_t mask = spectrum_fft_size - 1;
    // write_ is the oldest of the 4096 frames (the ring is full here).
    for (std::size_t j = 0; j < spectrum_fft_size; ++j) {
        frame_[j] = history_[(write_ + j) & mask] * window_[j];
    }
    fft_.power(frame_, power_);
    // A sine of amplitude A centred on a bin: its power over the main lobe
    // sums to (A/2)^2 N sum(w^2); times 4 / (N sum(w^2)) it reads A^2, 0 dB
    // at full scale.
    const double scale = 4.0 / (static_cast<double>(spectrum_fft_size) * window_power_);
    const float* const power = power_.data();
    const float* const weights = weights_.data();
    for (std::size_t i = 0; i < points(); ++i) {
        const std::uint32_t first = kernel_first_[i];
        const std::uint32_t from = kernel_offset_[i];
        const std::uint32_t to = kernel_offset_[i + 1];
        double sum = 0.0;
        for (std::uint32_t w = from; w < to; ++w) {
            sum += static_cast<double>(weights[w]) * static_cast<double>(power[first + (w - from)]);
        }
        const double p = sum * scale;
        float db = spectrum_floor_db;
        if (p > 0.0) {
            db = std::max(spectrum_floor_db, static_cast<float>(10.0 * std::log10(p)));
        }
        latest_[i] = db;
        if (db > level_[i]) {
            level_[i] = db; // rises at once
            moved_ = true;
        }
        if (level_[i] >= peak_[i]) {
            moved_ |= level_[i] != peak_[i];
            peak_[i] = level_[i];
            hold_until_[i] = now_ms + spectrum_peak_hold_ms;
        }
    }
    ++analyses_;
}

bool SpectrumAnalyzer::advance(double now_ms) noexcept
{
    bool moved = std::exchange(moved_, false); // risen in an analysis since the last call
    if (last_advance_ < 0.0) {
        last_advance_ = now_ms;
        return moved;
    }
    if (now_ms <= last_advance_) {
        return moved;
    }
    const double dt_ms = now_ms - last_advance_;
    const float fall = static_cast<float>(static_cast<double>(spectrum_fall_db_per_second) * dt_ms / 1000.0);
    for (std::size_t i = 0; i < points(); ++i) {
        const float level = std::max(latest_[i], level_[i] - fall);
        float peak = peak_[i];
        if (level >= peak) {
            peak = level;
            hold_until_[i] = now_ms + spectrum_peak_hold_ms;
        } else if (now_ms > hold_until_[i]) {
            const double from = std::max(last_advance_, hold_until_[i]);
            const float drop =
                static_cast<float>(static_cast<double>(spectrum_peak_fall_db_per_second) * (now_ms - from) / 1000.0);
            peak = std::max(level, peak - drop);
        }
        if (level != level_[i] || peak != peak_[i]) {
            moved = true;
        }
        level_[i] = level;
        peak_[i] = peak;
    }
    last_advance_ = now_ms;
    return moved;
}

namespace {

float curve_at(std::span<const float> v, double x) noexcept
{
    x = std::clamp(x, 0.0, 1.0);
    const double t = x * static_cast<double>(v.size() - 1);
    const std::size_t i = std::min(static_cast<std::size_t>(t), v.size() - 2);
    const double f = t - static_cast<double>(i);
    return static_cast<float>(static_cast<double>(v[i]) * (1.0 - f) + static_cast<double>(v[i + 1]) * f);
}

} // namespace

float SpectrumAnalyzer::level_at(double x) const noexcept
{
    return curve_at(level_, x);
}

float SpectrumAnalyzer::peak_at(double x) const noexcept
{
    return curve_at(peak_, x);
}

// --- The readout -----------------------------------------------------------

std::string spectrum_hz_text(double hz)
{
    char b[32];
    if (hz < 999.5) {
        std::snprintf(b, sizeof b, "%ld HZ", std::lround(hz));
    } else {
        std::snprintf(b, sizeof b, "%.1fK HZ", hz / 1000.0);
    }
    return b;
}

std::string spectrum_db_text(float db)
{
    const long d = std::lround(db);
    char b[32];
    std::snprintf(b, sizeof b, d > 0 ? "+%ld DB" : "%ld DB", d);
    return b;
}

std::string spectrum_note_text(int note, int cents)
{
    char b[32];
    std::snprintf(b, sizeof b, " %c%d CT", cents < 0 ? '-' : '+', std::abs(cents));
    return note_name_unclamped(note) + b;
}

SpectrumReadout spectrum_readout(double x, float db)
{
    SpectrumReadout r;
    r.hz = spectrum_hz(std::clamp(x, 0.0, 1.0));
    r.db = db;
    const double midi = 69.0 + 12.0 * std::log2(r.hz / 440.0);
    r.note = static_cast<int>(std::lround(midi));
    r.cents = static_cast<int>(std::lround((midi - static_cast<double>(r.note)) * 100.0));
    constexpr const char* dot = " \xc2\xb7 "; // " · "
    r.text = spectrum_hz_text(r.hz) + dot + spectrum_db_text(db) + dot + spectrum_note_text(r.note, r.cents);
    return r;
}

SpectrumReadout spectrum_readout(const SpectrumAnalyzer& analyzer, double x)
{
    return spectrum_readout(x, analyzer.level_at(x));
}

} // namespace pun::ui
