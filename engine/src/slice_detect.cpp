// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/slice_detect.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdlib>
#include <numbers>
#include <utility>
#include <vector>

namespace pun::engine {

namespace {

using Complex = std::complex<double>;

// The detector's constants (slice_detect.hpp, TRANSIENTS).
constexpr double frame_seconds = 0.0213;        // detection frame, rounded up to a power of two (1024 at 48 kHz)
constexpr std::size_t hops_per_frame = 8;       // its hop: frame / 8 (128 at 48 kHz, 2.7 ms)
constexpr std::size_t fine_frame_ratio = 4;     // the placement frame: frame / 4 (256 at 48 kHz) ...
constexpr std::size_t fine_hops_per_frame = 16; // ... every 1/16 of it (16 at 48 kHz, 0.33 ms)
constexpr double lowest_band_hz = 30.0;         // the flux's bands: from here ...
constexpr double highest_band_hz = 16000.0;     // ... to here (or half the rate) ...
constexpr double bands_per_octave = 6.0;        // ... this many to the octave (fewer where a bin is wider)
constexpr double rise_dead_zone = 0.3;          // a band's rise counts above this (nepers, 2.6 dB): not noise's flicker
constexpr double log_knee = 1000.0;             // log(1 + knee x |X|): below -60 dB re full scale counts little
constexpr double peak_radius_seconds = 0.020;   // a peak is the highest flux within +-20 ms
constexpr double median_before_seconds = 0.100; // the local median's window around a peak
constexpr double median_after_seconds = 0.050;
constexpr double strength_floor = 0.02;         // added to the local median (mean nepers per band)
constexpr double threshold_at_sens_0 = 10.0;    // strength needed at SENS 0 ...
constexpr double threshold_at_sens_1 = 0.625;   // ... and at SENS 100 % (geometric in between: 2.5 at 50 %)
constexpr double search_before_seconds = 0.008; // the placement search around a detection frame's centre
constexpr double search_after_seconds = 0.012;
constexpr double pre_roll_seconds = 0.001;      // a hit's slice starts this far before the fine peak

// In-place iterative radix-2 FFT; `twiddles` holds exp(-2 pi i k / n) for
// k < n / 2.
void fft(std::vector<Complex>& a, const std::vector<Complex>& twiddles)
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
        const std::size_t step = n / len;
        const std::size_t half = len / 2;
        for (std::size_t i = 0; i < n; i += len) {
            for (std::size_t k = 0; k < half; ++k) {
                const Complex t = a[i + k + half] * twiddles[k * step];
                a[i + k + half] = a[i + k] - t;
                a[i + k] += t;
            }
        }
    }
}

std::int64_t gap_frames(double sample_rate)
{
    return std::max<std::int64_t>(1, std::llround(min_slice_gap_seconds * sample_rate));
}

// The channels' mean over [lo, hi), read as zero outside it.
class Mono {
public:
    Mono(std::span<const std::span<const float>> channels, std::int64_t frames, std::int64_t lo, std::int64_t hi)
        : lo_(lo), data_(static_cast<std::size_t>(hi - lo), 0.0f)
    {
        const auto scale = 1.0f / static_cast<float>(channels.size());
        for (const auto& channel : channels) {
            for (std::int64_t f = std::max<std::int64_t>(lo, 0); f < std::min(hi, frames); ++f) {
                data_[static_cast<std::size_t>(f - lo)] += channel[static_cast<std::size_t>(f)] * scale;
            }
        }
    }

    [[nodiscard]] double at(std::int64_t f) const noexcept
    {
        const auto i = f - lo_;
        return i >= 0 && i < static_cast<std::int64_t>(data_.size()) ? data_[static_cast<std::size_t>(i)] : 0.0;
    }

private:
    std::int64_t lo_;
    std::vector<float> data_;
};

// The onset function: a banded log-magnitude spectral flux. Hann frames of
// n, every hop; each band's log(1 + knee x mean magnitude); a frame's flux
// is the mean over the bands of the rise over the max of the same band in
// the frames from n / 4 back to n + n / 4 earlier (a full frame of history:
// noise and decays rarely rise over their own recent max, a hit does).
class Flux {
public:
    Flux(std::size_t n, std::size_t hops, double rate)
        : n_(n), hop_(n / hops), lag_(hops / 4), reference_(hops), window_(n), twiddles_(n / 2)
    {
        double sum = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            window_[i] = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(n));
            sum += window_[i];
        }
        scale_ = 2.0 / sum; // a full-scale sine's bin = 1
        for (std::size_t k = 0; k < n / 2; ++k) {
            const double angle = -2.0 * std::numbers::pi * static_cast<double>(k) / static_cast<double>(n);
            twiddles_[k] = {std::cos(angle), std::sin(angle)};
        }
        // Bins grouped bands_per_octave to the octave, each band at least
        // one bin, so a kick's few low bins weigh like a hat's many high ones.
        const std::size_t bins = n / 2;
        const double top_hz = std::min(highest_band_hz, 0.5 * rate);
        for (double hz = lowest_band_hz;; hz *= std::exp2(1.0 / bands_per_octave)) {
            auto bin = static_cast<std::size_t>(std::ceil(std::min(hz, top_hz) * static_cast<double>(n) / rate));
            bin = std::clamp<std::size_t>(bin, 1, bins);
            if (edges_.empty() || bin > edges_.back()) {
                edges_.push_back(bin);
            }
            if (hz >= top_hz) {
                break;
            }
        }
    }

    [[nodiscard]] std::size_t hop() const noexcept { return hop_; }
    [[nodiscard]] std::size_t size() const noexcept { return n_; }
    [[nodiscard]] bool usable() const noexcept { return edges_.size() >= 2 && hop_ > 0 && lag_ > 0; }

    // The flux of the `count` frames centred on first_centre + t x hop.
    [[nodiscard]] std::vector<double> operator()(const Mono& mono, std::int64_t first_centre, std::size_t count) const
    {
        const std::size_t history = lag_ + reference_ - 1;
        const std::size_t frames = count + history;
        const std::size_t bands = edges_.size() - 1;
        const auto s_hop = static_cast<std::int64_t>(hop_);
        const auto start = first_centre - static_cast<std::int64_t>(history) * s_hop - static_cast<std::int64_t>(n_ / 2);
        std::vector<double> level(frames * bands);
        std::vector<Complex> z(n_);
        std::vector<double> mag_x(n_ / 2 + 1);
        std::vector<double> mag_y(n_ / 2 + 1);
        for (std::size_t t = 0; t < frames; t += 2) { // two real frames per complex transform
            const bool pair = t + 1 < frames;
            const std::int64_t a0 = start + static_cast<std::int64_t>(t) * s_hop;
            for (std::size_t i = 0; i < n_; ++i) {
                const auto f = a0 + static_cast<std::int64_t>(i);
                z[i] = {mono.at(f) * window_[i], pair ? mono.at(f + s_hop) * window_[i] : 0.0};
            }
            fft(z, twiddles_);
            for (std::size_t k = 0; k <= n_ / 2; ++k) {
                const Complex zk = z[k];
                const Complex zn = std::conj(z[(n_ - k) & (n_ - 1)]);
                mag_x[k] = std::abs(0.5 * (zk + zn)) * scale_;
                mag_y[k] = std::abs(Complex{0.0, -0.5} * (zk - zn)) * scale_;
            }
            for (std::size_t b = 0; b < bands; ++b) {
                double sx = 0.0;
                double sy = 0.0;
                for (std::size_t k = edges_[b]; k < edges_[b + 1]; ++k) {
                    sx += mag_x[k];
                    sy += mag_y[k];
                }
                const auto width = static_cast<double>(edges_[b + 1] - edges_[b]);
                level[t * bands + b] = std::log1p(log_knee * sx / width);
                if (pair) {
                    level[(t + 1) * bands + b] = std::log1p(log_knee * sy / width);
                }
            }
        }
        std::vector<double> flux(count, 0.0);
        for (std::size_t c = 0; c < count; ++c) {
            const std::size_t t = c + history;
            double sum = 0.0;
            for (std::size_t b = 0; b < bands; ++b) {
                double ref = 0.0;
                for (std::size_t r = 0; r < reference_; ++r) {
                    ref = std::max(ref, level[(t - lag_ - r) * bands + b]);
                }
                sum += std::max(0.0, level[t * bands + b] - ref - rise_dead_zone);
            }
            flux[c] = sum / static_cast<double>(bands);
        }
        return flux;
    }

private:
    std::size_t n_;
    std::size_t hop_;
    std::size_t lag_;
    std::size_t reference_;
    std::vector<double> window_;
    std::vector<Complex> twiddles_;
    std::vector<std::size_t> edges_; // band b is bins [edges_[b], edges_[b + 1])
    double scale_ = 1.0;
};

struct Hit {
    std::int64_t frame = 0;
    double strength = 0.0;
};

std::vector<std::int64_t> transient_slices(std::span<const std::span<const float>> channels, std::int64_t frames,
                                           double rate, std::int64_t start, std::int64_t end, double sensitivity)
{
    const auto n = std::bit_ceil(static_cast<std::size_t>(std::max(64.0, std::round(frame_seconds * rate))));
    const Flux coarse(n, hops_per_frame, rate);
    const Flux fine(n / fine_frame_ratio, fine_hops_per_frame, rate);
    if (!coarse.usable() || !fine.usable()) {
        return {start};
    }
    const auto s_hop = static_cast<std::int64_t>(coarse.hop());
    const auto s_n = static_cast<std::int64_t>(n);
    const double hop_seconds = static_cast<double>(coarse.hop()) / rate;

    // Detection frames from half a frame before S to half a frame past E;
    // the audio read around them (the flux's history reaches further back).
    const std::int64_t first_centre = start - s_n / 2;
    const auto frame_count = static_cast<std::size_t>((end + s_n / 2 - first_centre) / s_hop + 1);
    const Mono mono(channels, frames, first_centre - 3 * s_n,
                    first_centre + static_cast<std::int64_t>(frame_count) * s_hop + 2 * s_n);
    const std::vector<double> flux = coarse(mono, first_centre, frame_count);

    const auto radius = static_cast<std::size_t>(std::max(1.0, std::round(peak_radius_seconds / hop_seconds)));
    const auto median_before = static_cast<std::size_t>(std::round(median_before_seconds / hop_seconds));
    const auto median_after = static_cast<std::size_t>(std::round(median_after_seconds / hop_seconds));
    const double s = std::isfinite(sensitivity) ? std::clamp(sensitivity, 0.0, 1.0) : default_slice_sensitivity;
    const double threshold =
        std::exp(std::log(threshold_at_sens_0) * (1.0 - s) + std::log(threshold_at_sens_1) * s);

    const auto fine_hop = static_cast<std::int64_t>(fine.hop());
    const auto search_before = std::llround(search_before_seconds * rate);
    const auto fine_count =
        static_cast<std::size_t>((search_before + std::llround(search_after_seconds * rate)) / fine_hop + 1);
    const auto pre_roll = std::llround(pre_roll_seconds * rate);

    std::vector<Hit> hits;
    std::vector<double> scratch;
    for (std::size_t t = 0; t < frame_count; ++t) {
        // A peak: the highest within +-radius (the first of equal ones).
        const double v = flux[t];
        if (!(v > 0.0)) {
            continue;
        }
        bool peak = true;
        for (std::size_t j = t > radius ? t - radius : 0; j < t && peak; ++j) {
            peak = v > flux[j];
        }
        for (std::size_t j = t + 1; j <= std::min(frame_count - 1, t + radius) && peak; ++j) {
            peak = v >= flux[j];
        }
        if (!peak) {
            continue;
        }
        // Its strength over the local median.
        const std::size_t m0 = t > median_before ? t - median_before : 0;
        const std::size_t m1 = std::min(frame_count, t + median_after + 1);
        scratch.assign(flux.begin() + static_cast<std::ptrdiff_t>(m0), flux.begin() + static_cast<std::ptrdiff_t>(m1));
        const auto mid = scratch.begin() + static_cast<std::ptrdiff_t>(scratch.size() / 2);
        std::nth_element(scratch.begin(), mid, scratch.end());
        const double strength = v / (*mid + strength_floor);
        if (strength < threshold) {
            continue;
        }
        // Its place: the highest fine flux near the detection frame (the
        // frame's centre if the fine flux sees no rise).
        const std::int64_t centre = first_centre + static_cast<std::int64_t>(t) * s_hop;
        const std::int64_t fine_first = centre - search_before;
        const std::vector<double> near = fine(mono, fine_first, fine_count);
        const auto best = std::max_element(near.begin(), near.end());
        const std::int64_t attack =
            *best > 0.0 ? fine_first + static_cast<std::int64_t>(best - near.begin()) * fine_hop : centre;
        const std::int64_t marker = attack - pre_roll;
        if (marker > start && marker < end) {
            hits.push_back({marker, strength});
        }
    }

    // The strongest first, each kept if it is far enough from S, E and the
    // ones kept, up to the cap.
    std::stable_sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return a.strength > b.strength; });
    const std::int64_t gap = gap_frames(rate);
    std::vector<std::int64_t> kept{start};
    for (const Hit& hit : hits) {
        if (kept.size() >= max_slices) {
            break;
        }
        if (end - hit.frame < gap) {
            continue;
        }
        const bool clear = std::none_of(kept.begin(), kept.end(), [&](std::int64_t k) {
            return std::abs(k - hit.frame) < gap;
        });
        if (clear) {
            kept.push_back(hit.frame);
        }
    }
    std::sort(kept.begin(), kept.end());
    return kept;
}

std::vector<std::int64_t> equal_slices(std::int64_t start, std::int64_t end, std::uint32_t parts)
{
    const auto count = static_cast<std::int64_t>(std::clamp<std::uint32_t>(parts, 1, max_slices));
    const std::int64_t length = end - start;
    std::vector<std::int64_t> markers;
    markers.reserve(static_cast<std::size_t>(count));
    for (std::int64_t i = 0; i < count; ++i) {
        markers.push_back(start + (2 * i * length + count) / (2 * count)); // rounded to the nearest frame
    }
    return markers;
}

std::vector<std::int64_t> grid_slices(double rate, std::int64_t start, std::int64_t end, SliceGrid grid,
                                      double tempo_bpm, double speed)
{
    const double per_beat = grid == SliceGrid::quarter ? 1.0 : grid == SliceGrid::eighth ? 2.0 : 4.0;
    const double step = 60.0 * rate * speed / (tempo_bpm * per_beat);
    if (!std::isfinite(step) || !(step > 0.0)) {
        return {start};
    }
    std::vector<std::int64_t> markers;
    for (std::size_t i = 0; i < max_slices; ++i) {
        const std::int64_t m = start + std::llround(static_cast<double>(i) * step);
        if (m >= end) {
            break;
        }
        markers.push_back(m);
    }
    return markers;
}

} // namespace

const char* slice_mode_name(SliceMode mode) noexcept
{
    switch (mode) {
    case SliceMode::transients: return "TRANSIENTS";
    case SliceMode::equal: return "EQUAL";
    case SliceMode::grid: return "GRID";
    }
    return "?";
}

const char* slice_grid_name(SliceGrid grid) noexcept
{
    switch (grid) {
    case SliceGrid::quarter: return "1/4";
    case SliceGrid::eighth: return "1/8";
    case SliceGrid::sixteenth: return "1/16";
    }
    return "?";
}

std::vector<std::int64_t> tidy_slices(std::vector<std::int64_t> markers, double sample_rate, std::int64_t start,
                                      std::int64_t end)
{
    if (!(sample_rate > 0.0) || start >= end) {
        return {};
    }
    std::sort(markers.begin(), markers.end());
    const std::int64_t gap = gap_frames(sample_rate);
    std::vector<std::int64_t> out{start};
    for (const std::int64_t m : markers) {
        if (out.size() >= max_slices) {
            break;
        }
        if (m <= start || m >= end || m - out.back() < gap || end - m < gap) {
            continue;
        }
        out.push_back(m);
    }
    return out;
}

std::vector<std::int64_t> detect_slices(std::span<const std::span<const float>> channels, double sample_rate,
                                        std::int64_t start, std::int64_t end, const SliceSettings& settings)
{
    if (channels.empty() || !(sample_rate > 0.0) || !std::isfinite(sample_rate)) {
        return {};
    }
    auto frames = static_cast<std::int64_t>(channels.front().size());
    for (const auto& channel : channels) {
        frames = std::min(frames, static_cast<std::int64_t>(channel.size()));
    }
    start = std::clamp<std::int64_t>(start, 0, frames);
    end = std::clamp<std::int64_t>(end, 0, frames);
    if (start >= end) {
        return {};
    }
    std::vector<std::int64_t> markers;
    switch (settings.mode) {
    case SliceMode::transients:
        markers = transient_slices(channels, frames, sample_rate, start, end, settings.sensitivity);
        break;
    case SliceMode::equal: markers = equal_slices(start, end, settings.equal_parts); break;
    case SliceMode::grid:
        markers = grid_slices(sample_rate, start, end, settings.grid, settings.tempo_bpm, settings.speed);
        break;
    }
    return tidy_slices(std::move(markers), sample_rate, start, end);
}

std::vector<std::int64_t> detect_slices(const Sample& sound, std::int64_t start, std::int64_t end,
                                        const SliceSettings& settings)
{
    const auto frames = static_cast<std::size_t>(sound.frames());
    std::span<const float> channels[Sample::max_channels];
    for (std::uint32_t c = 0; c < sound.channel_count(); ++c) {
        channels[c] = {sound.channel(c), frames};
    }
    return detect_slices(std::span<const std::span<const float>>(channels, sound.channel_count()),
                         sound.sample_rate(), start, end, settings);
}

} // namespace pun::engine
