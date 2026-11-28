// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/time_stretch.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <complex>
#include <cstddef>
#include <limits>
#include <numbers>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace pun::engine {

// ---------------------------------------------------------------------------
// TimeMap

namespace {

// Piecewise-linear interpolation through `points` (x strictly increasing),
// continuing at slope 1 outside them. `x_of` / `y_of` pick the axes.
template <typename X, typename Y>
double interpolate(const std::vector<TimeMapPoint>& points, double x, X x_of, Y y_of) noexcept
{
    if (x <= x_of(points.front())) {
        return y_of(points.front()) + (x - x_of(points.front()));
    }
    if (x >= x_of(points.back())) {
        return y_of(points.back()) + (x - x_of(points.back()));
    }
    const auto it = std::upper_bound(points.begin(), points.end(), x,
                                     [&](double v, const TimeMapPoint& p) { return v < x_of(p); });
    const TimeMapPoint& hi = *it;
    const TimeMapPoint& lo = *(it - 1);
    const double t = (x - x_of(lo)) / (x_of(hi) - x_of(lo));
    return y_of(lo) + t * (y_of(hi) - y_of(lo));
}

double source_of(const TimeMapPoint& p) noexcept
{
    return p.source;
}
double output_of(const TimeMapPoint& p) noexcept
{
    return p.output;
}

} // namespace

TimeMap::TimeMap(std::vector<TimeMapPoint> points) : points_(std::move(points))
{
    if (points_.size() < 2 || points_.front().source != 0.0 || points_.front().output != 0.0 ||
        !(points_.back().output >= 0.5)) {
        throw std::invalid_argument("TimeMap: needs at least two points, from (0, 0) to at least one output frame");
    }
    for (std::size_t i = 1; i < points_.size(); ++i) {
        const TimeMapPoint& a = points_[i - 1];
        const TimeMapPoint& b = points_[i];
        if (!std::isfinite(b.source) || !std::isfinite(b.output) || !(b.source > a.source) ||
            !(b.output > a.output)) {
            throw std::invalid_argument("TimeMap: points must be finite and strictly increasing");
        }
    }
}

TimeMap TimeMap::uniform(std::int64_t source_frames, double ratio)
{
    if (source_frames < 1 || !(ratio > 0.0) || !std::isfinite(ratio)) {
        throw std::invalid_argument("TimeMap::uniform: bad length or ratio");
    }
    const double out = std::max(1.0, std::round(static_cast<double>(source_frames) * ratio));
    return TimeMap({{0.0, 0.0}, {static_cast<double>(source_frames), out}});
}

TimeMap TimeMap::to_length(std::int64_t source_frames, std::int64_t output_frames)
{
    if (source_frames < 1 || output_frames < 1) {
        throw std::invalid_argument("TimeMap::to_length: bad length");
    }
    return TimeMap({{0.0, 0.0}, {static_cast<double>(source_frames), static_cast<double>(output_frames)}});
}

std::int64_t TimeMap::output_frames() const noexcept
{
    return std::max<std::int64_t>(1, std::llround(points_.back().output));
}

double TimeMap::output_at(double source) const noexcept
{
    return interpolate(points_, source, source_of, output_of);
}

double TimeMap::source_at(double output) const noexcept
{
    return interpolate(points_, output, output_of, source_of);
}

// ---------------------------------------------------------------------------
// The stretcher

namespace {

using Complex = std::complex<double>;

// Radix-2 complex FFT, in place, unscaled both ways.
class Fft {
public:
    explicit Fft(std::size_t n) : n_(n), twiddles_(n / 2), reversed_(n)
    {
        for (std::size_t k = 0; k < n / 2; ++k) {
            twiddles_[k] = std::polar(1.0, -2.0 * std::numbers::pi * static_cast<double>(k) / static_cast<double>(n));
        }
        const int bits = std::countr_zero(n);
        for (std::size_t i = 0; i < n; ++i) {
            std::size_t r = 0;
            for (int b = 0; b < bits; ++b) {
                r |= ((i >> b) & 1u) << (bits - 1 - b);
            }
            reversed_[i] = r;
        }
    }

    void forward(Complex* a) const noexcept { run(a, false); }
    void inverse(Complex* a) const noexcept { run(a, true); }

private:
    void run(Complex* a, bool inverse) const noexcept
    {
        for (std::size_t i = 0; i < n_; ++i) {
            if (i < reversed_[i]) {
                std::swap(a[i], a[reversed_[i]]);
            }
        }
        const double sign = inverse ? -1.0 : 1.0;
        for (std::size_t len = 2; len <= n_; len <<= 1) {
            const std::size_t half = len / 2;
            const std::size_t step = n_ / len;
            for (std::size_t k = 0; k < half; ++k) {
                const double wr = twiddles_[k * step].real();
                const double wi = sign * twiddles_[k * step].imag();
                for (std::size_t i = k; i < n_; i += len) {
                    // t * w by hand: std::complex's operator* checks for
                    // infinities.
                    const Complex t = a[i + half];
                    const Complex v(t.real() * wr - t.imag() * wi, t.real() * wi + t.imag() * wr);
                    const Complex u = a[i];
                    a[i] = u + v;
                    a[i + half] = u - v;
                }
            }
        }
    }

    std::size_t n_;
    std::vector<Complex> twiddles_;
    std::vector<std::size_t> reversed_;
};

std::vector<double> hann(std::size_t n)
{
    std::vector<double> w(n);
    for (std::size_t i = 0; i < n; ++i) {
        w[i] = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(n));
    }
    return w;
}

// `frames_48k` at `rate`, to the nearest power of two, at least `minimum`.
std::size_t scaled_power_of_two(std::uint32_t frames_48k, double rate, std::size_t minimum)
{
    const double want = std::max(1.0, static_cast<double>(frames_48k) * rate / 48000.0);
    const auto n = static_cast<std::size_t>(std::exp2(std::round(std::log2(want))));
    return std::max(minimum, n);
}

// Channel `c` of the source with silence outside it.
struct SourceView {
    const Sample& sample;
    std::int64_t frames;

    void read(std::uint32_t c, std::int64_t start, std::size_t n, float* out) const noexcept
    {
        const float* p = sample.channel(c);
        for (std::size_t i = 0; i < n; ++i) {
            const std::int64_t at = start + static_cast<std::int64_t>(i);
            out[i] = (at >= 0 && at < frames) ? p[at] : 0.0f;
        }
    }
};

std::vector<float> mono_mix(const Sample& source)
{
    const auto frames = static_cast<std::size_t>(source.frames());
    const std::uint32_t channels = source.channel_count();
    std::vector<float> mono(frames, 0.0f);
    for (std::uint32_t c = 0; c < channels; ++c) {
        const float* p = source.channel(c);
        for (std::size_t i = 0; i < frames; ++i) {
            mono[i] += p[i];
        }
    }
    if (channels > 1) {
        const float scale = 1.0f / static_cast<float>(channels);
        for (float& v : mono) {
            v *= scale;
        }
    }
    return mono;
}

struct Onset {
    std::int64_t frame = 0;
    double strength = 0.0; // 0..1 of the strongest
};

// Onsets: a log-magnitude spectral flux (1024-frame windows at 48 kHz, a
// quarter-window hop), peaks above an adaptive threshold, then placed in
// time on 1 ms energy blocks (the block where the energy jumps most).
std::vector<Onset> detect_onsets(const Sample& source, const StretchSettings& settings)
{
    const double rate = source.sample_rate();
    const std::vector<float> mono = mono_mix(source);
    const auto frames = static_cast<std::int64_t>(mono.size());
    float peak = 0.0f;
    for (float v : mono) {
        peak = std::max(peak, std::fabs(v));
    }
    if (!(peak > 0.0f)) {
        return {};
    }

    const std::size_t n = scaled_power_of_two(1024, rate, 256);
    const std::size_t half = n / 2;
    const auto hop = static_cast<std::int64_t>(n / 4);
    const Fft fft(n);
    const std::vector<double> window = hann(n);
    const double scale = 1000.0 / (static_cast<double>(peak) * static_cast<double>(n) * 0.25);
    const std::size_t count = static_cast<std::size_t>(frames / hop) + 2;

    std::vector<double> flux(count, 0.0);
    std::vector<double> weighted(count, 0.0); // energy, weighted by frequency
    // The last history compressed spectra (a ring): each frame's rise is
    // measured against the most each bin and its neighbours had in them,
    // so beating partials and vibrato (a level that comes and goes within
    // a few frames) don't count as onsets (as in SuperFlux).
    constexpr std::size_t history = 4;
    std::vector<std::vector<double>> past(history, std::vector<double>(half + 2, 0.0));
    std::vector<double> current(half + 2, 0.0);
    std::vector<double> most(half + 2, 0.0); // the past frames' most, per bin
    std::size_t frame_index = 0;
    std::vector<Complex> z(n);
    const auto value = [&](std::int64_t at) {
        return (at >= 0 && at < frames) ? static_cast<double>(mono[static_cast<std::size_t>(at)]) : 0.0;
    };
    // The placement works on the first difference: it stresses the highs,
    // so a low tone's own waveform doesn't look like a rise.
    const auto rise = [&](std::int64_t at) { return value(at) - value(at - 1); };
    // Two frames per transform: frame f in the real part, f + 1 in the
    // imaginary part.
    for (std::size_t f = 0; f < count; f += 2) {
        const std::int64_t start0 = static_cast<std::int64_t>(f) * hop - static_cast<std::int64_t>(half);
        const std::int64_t start1 = start0 + hop;
        for (std::size_t i = 0; i < n; ++i) {
            const auto ii = static_cast<std::int64_t>(i);
            z[i] = Complex(value(start0 + ii) * window[i], value(start1 + ii) * window[i]);
        }
        fft.forward(z.data());
        for (std::size_t pass = 0; pass < 2 && f + pass < count; ++pass) {
            double energy = 0.0;
            for (std::size_t k = 1; k <= half; ++k) {
                const Complex zk = z[k];
                const Complex zn = std::conj(z[(n - k) & (n - 1)]);
                const Complex x = pass == 0 ? 0.5 * (zk + zn) : Complex(0.0, -0.5) * (zk - zn);
                current[k] = std::log1p(scale * std::abs(x));
                energy += static_cast<double>(k) * std::norm(x);
            }
            std::fill(most.begin(), most.end(), 0.0);
            for (const auto& p : past) {
                for (std::size_t k = 0; k < half + 2; ++k) {
                    most[k] = std::max(most[k], p[k]);
                }
            }
            double sum = 0.0;
            for (std::size_t k = 1; k <= half; ++k) {
                const double reference = std::max(std::max(most[k - 1], most[k]), most[k + 1]);
                sum += std::max(0.0, current[k] - reference);
            }
            std::swap(past[frame_index % history], current);
            ++frame_index;
            flux[f + pass] = sum / static_cast<double>(half);
            weighted[f + pass] = energy;
        }
    }

    const double max_flux = *std::max_element(flux.begin(), flux.end());
    if (!(max_flux > 0.0)) {
        return {};
    }
    const auto around = static_cast<std::size_t>(std::max(1.0, std::round(0.1 * rate / static_cast<double>(hop))));
    const auto local = static_cast<std::size_t>(std::max(1.0, std::round(0.03 * rate / static_cast<double>(hop))));
    std::vector<double> prefix(count + 1, 0.0);
    for (std::size_t f = 0; f < count; ++f) {
        prefix[f + 1] = prefix[f] + flux[f];
    }
    const double sensitivity = settings.transient_sensitivity > 0.0 ? settings.transient_sensitivity : 1.0;

    std::vector<Onset> onsets;
    const auto block = static_cast<std::int64_t>(std::max(16.0, std::round(0.001 * rate)));
    for (std::size_t f = 1; f < count; ++f) {
        const std::size_t lo = f > around ? f - around : 0;
        const std::size_t hi = std::min(count, f + around + 1);
        const double mean = (prefix[hi] - prefix[lo]) / static_cast<double>(hi - lo);
        const double threshold = sensitivity * (1.5 * mean + 0.1 * max_flux);
        // An onset adds energy (within the next window): a fade or an
        // ending spreads the spectrum (a rise in the quiet bins) but loses
        // energy.
        if (flux[f] <= threshold) {
            continue;
        }
        double later = 0.0;
        for (std::size_t g = f; g < std::min(count, f + 4); ++g) {
            later = std::max(later, weighted[g]);
        }
        double earlier = 0.0;
        for (std::size_t g = (f > history ? f - history : 0); g < f; ++g) {
            earlier = std::max(earlier, weighted[g]);
        }
        if (later < 1.25 * earlier) {
            continue;
        }
        bool is_peak = true;
        for (std::size_t g = (f > local ? f - local : 0); g < std::min(count, f + local + 1) && is_peak; ++g) {
            if (g != f && (flux[g] > flux[f] || (flux[g] == flux[f] && g < f))) {
                is_peak = false;
            }
        }
        if (!is_peak) {
            continue;
        }
        // Place it: the 1 ms block within the new window's reach whose
        // energy jumps most over the 4 blocks before it.
        const std::int64_t centre = static_cast<std::int64_t>(f) * hop;
        const std::int64_t from = std::max<std::int64_t>(0, centre - static_cast<std::int64_t>(half) - hop);
        const std::int64_t to = std::min<std::int64_t>(frames, centre + static_cast<std::int64_t>(half));
        const std::int64_t blocks = (to - from) / block;
        if (blocks < 1) {
            continue;
        }
        // Four blocks before `from` as well (silence before frame 0), so
        // the first blocks compare against what really came before.
        constexpr std::int64_t lead = 4;
        std::vector<double> energy(static_cast<std::size_t>(blocks + lead), 0.0);
        double max_energy = 0.0;
        for (std::int64_t j = -lead; j < blocks; ++j) {
            double e = 0.0;
            for (std::int64_t i = 0; i < block; ++i) {
                const double v = rise(from + j * block + i);
                e += v * v;
            }
            energy[static_cast<std::size_t>(j + lead)] = e;
            if (j >= 0) {
                max_energy = std::max(max_energy, e);
            }
        }
        const double floor = 1e-6 * max_energy + 1e-30;
        std::int64_t best = 0;
        double best_ratio = -1.0;
        for (std::int64_t j = 0; j < blocks; ++j) {
            double before = 0.0;
            for (std::int64_t b = j; b < j + lead; ++b) {
                before += energy[static_cast<std::size_t>(b)];
            }
            before /= static_cast<double>(lead);
            const double e = energy[static_cast<std::size_t>(j + lead)];
            const double ratio = e / (before + floor);
            if (e >= 0.01 * max_energy && ratio > best_ratio) {
                best_ratio = ratio;
                best = j;
            }
        }
        if (best_ratio < 2.0) {
            continue; // no rise in the waveform (a fade, a sound ending)
        }
        // To the frame: the first in the block above a quarter of its peak
        // and above 1.5 times the block before's peak.
        std::int64_t at = from + best * block;
        {
            double block_peak = 0.0;
            double before_peak = 0.0;
            for (std::int64_t i = 0; i < block; ++i) {
                block_peak = std::max(block_peak, std::fabs(rise(at + i)));
                before_peak = std::max(before_peak, std::fabs(rise(at - block + i)));
            }
            const double level = std::max(0.25 * block_peak, 1.5 * before_peak);
            for (std::int64_t i = -block; i < block; ++i) {
                if (std::fabs(rise(at + i)) > level) {
                    at += i;
                    break;
                }
            }
        }
        if (at < static_cast<std::int64_t>(0.02 * rate)) {
            continue; // the attack: kept by the 1:1 start anyway
        }
        onsets.push_back({at, flux[f] / max_flux});
    }
    // One onset per 30 ms: the stronger.
    std::vector<Onset> kept;
    const auto spacing = static_cast<std::int64_t>(0.03 * rate);
    for (const Onset& o : onsets) {
        if (!kept.empty() && o.frame - kept.back().frame < spacing) {
            if (o.strength > kept.back().strength) {
                kept.back() = o;
            }
            continue;
        }
        kept.push_back(o);
    }
    return kept;
}

// The map the stretcher follows: `map` with a 1:1 stretch around frame 0
// and around each onset it has room for (strongest first), and the output
// frames where each of those regions starts (the phase resets). Each
// region takes the widest of `widths` (half-widths, widest first) that
// fits. A map point within `snap` of an onset becomes its centre (a warp
// marker on a hit); a region that would hide another point, or leave a
// segment between regions too short or too steep, is left out.
struct InternalMap {
    std::vector<TimeMapPoint> points;
    std::vector<double> resets; // output frames, ascending
};

InternalMap build_internal_map(const TimeMap& map, std::vector<Onset> onsets, std::span<const double> widths,
                               double snap, double gap)
{
    InternalMap result;
    std::vector<TimeMapPoint> points = map.points();
    const double source_end = map.source_end();
    const double output_end = map.output_end();
    const double widest = widths.front();

    // The segments either side of a region may stretch at most 4x more (or
    // less) than the map does there.
    const auto steep = [&](const TimeMapPoint& a, const TimeMapPoint& b) {
        const double slope = (b.output - a.output) / (b.source - a.source);
        const double wanted = (map.output_at(b.source) - map.output_at(a.source)) / (b.source - a.source);
        return slope > 4.0 * wanted || slope < 0.25 * wanted;
    };

    // The attack: 1:1 from frame 0.
    for (const double w : widths) {
        const TimeMapPoint& next = points[1];
        const TimeMapPoint end{w, w};
        if (next.source >= w + gap && next.output >= w + gap && !steep(end, next)) {
            points.insert(points.begin() + 1, end);
            break;
        }
    }

    // Places a region of half-width w at (t, u) if it fits.
    const auto place = [&](double t, double u, double w) {
        const TimeMapPoint lo{t - w, u - w};
        const TimeMapPoint hi{t + w, u + w};
        if (lo.source < gap || lo.output < gap || hi.source > source_end - gap || hi.output > output_end - gap) {
            return false;
        }
        // Nothing may be inside but the snapped point itself.
        const auto first_inside = std::lower_bound(points.begin(), points.end(), lo.source,
                                                   [](const TimeMapPoint& p, double v) { return p.source < v; });
        auto after = first_inside;
        while (after != points.end() && after->source <= hi.source) {
            if (after->source != t) {
                return false;
            }
            ++after;
        }
        if (first_inside == points.begin() || after == points.end()) {
            return false;
        }
        const TimeMapPoint& before = *(first_inside - 1);
        const TimeMapPoint& next = *after;
        if (lo.source - before.source < gap || lo.output - before.output < gap || next.source - hi.source < gap ||
            next.output - hi.output < gap || steep(before, lo) || steep(hi, next)) {
            return false;
        }
        const auto at = points.erase(first_inside, after);
        points.insert(at, {lo, hi});
        result.resets.push_back(lo.output);
        return true;
    };

    std::stable_sort(onsets.begin(), onsets.end(),
                     [](const Onset& a, const Onset& b) { return a.strength > b.strength; });
    for (const Onset& onset : onsets) {
        double t = static_cast<double>(onset.frame);
        double u = map.output_at(t);
        // Snap to a map point nearby (other than the ends); any other point
        // within reach rules the onset out.
        bool rejected = false;
        std::size_t snapped = 0;
        for (std::size_t i = 1; i + 1 < map.points().size(); ++i) {
            const TimeMapPoint& p = map.points()[i];
            if (std::fabs(p.source - t) < widest + gap) {
                if (std::fabs(p.source - t) <= snap && snapped == 0) {
                    snapped = i;
                } else {
                    rejected = true;
                }
            }
        }
        if (rejected) {
            continue;
        }
        if (snapped != 0) {
            t = map.points()[snapped].source;
            u = map.points()[snapped].output;
        }
        for (const double w : widths) {
            if (place(t, u, w)) {
                break;
            }
        }
    }
    std::sort(result.resets.begin(), result.resets.end());
    result.points = std::move(points);
    return result;
}

// Walks the internal map forward (output frames only grow).
class MapCursor {
public:
    explicit MapCursor(const std::vector<TimeMapPoint>& points) : points_(points) {}

    double source_at(double output) noexcept
    {
        if (output <= points_.front().output) {
            return points_.front().source + (output - points_.front().output);
        }
        if (output >= points_.back().output) {
            return points_.back().source + (output - points_.back().output);
        }
        while (points_[segment_ + 1].output < output) {
            ++segment_;
        }
        const TimeMapPoint& a = points_[segment_];
        const TimeMapPoint& b = points_[segment_ + 1];
        return a.source + (output - a.output) * (b.source - a.source) / (b.output - a.output);
    }

private:
    const std::vector<TimeMapPoint>& points_;
    std::size_t segment_ = 0;
};

struct Job {
    const Sample& source;
    const StretchSettings& settings;
    const std::function<bool()>& cancelled;
    const std::function<void(double)>& progress;
    std::int64_t out_frames = 0;
};

// Progress and cancel, every `chunk_hops` hops.
class Ticker {
public:
    Ticker(const Job& job, std::int64_t total) : job_(job), total_(std::max<std::int64_t>(1, total)) {}

    // False: cancelled.
    bool tick(std::int64_t done)
    {
        if (++count_ < std::max<std::uint32_t>(1, job_.settings.chunk_hops)) {
            return true;
        }
        count_ = 0;
        if (job_.cancelled && job_.cancelled()) {
            return false;
        }
        if (job_.progress) {
            job_.progress(0.05 + 0.95 * std::min(1.0, static_cast<double>(done) / static_cast<double>(total_)));
        }
        return true;
    }

private:
    const Job& job_;
    std::int64_t total_;
    std::uint32_t count_ = 0;
};

using Output = std::vector<std::vector<float>>;

// The phase vocoder (see the header). Returns false if cancelled.
bool run_phase_vocoder(const Job& job, const InternalMap& imap, std::size_t n, std::size_t hop, Output& out)
{
    const Sample& source = job.source;
    const std::uint32_t channels = source.channel_count();
    const SourceView view{source, source.frames()};
    const std::size_t half = n / 2;
    const std::size_t bins = half + 1;
    const Fft fft(n);
    const std::vector<double> window = hann(n);
    // The overlap-added squared window (constant for 4 or more windows per
    // hop: 3/8 of the overlap).
    double window_sum = 0.0;
    for (std::size_t i = 0; i < n; i += hop) {
        window_sum += window[i] * window[i];
    }
    const double gain = 1.0 / (static_cast<double>(n) * window_sum);

    const auto ihop = static_cast<std::int64_t>(hop);
    const auto ihalf = static_cast<std::int64_t>(half);
    const std::int64_t first = -(ihalf / ihop) + 1;
    const std::int64_t last = (job.out_frames + ihalf + ihop - 1) / ihop; // exclusive

    std::vector<float> frame_a(n);
    std::vector<float> frame_b(n);
    std::vector<Complex> z(n);
    std::vector<std::vector<Complex>> a_spec(channels, std::vector<Complex>(bins));
    std::vector<std::vector<Complex>> a_prev(channels, std::vector<Complex>(bins));
    std::vector<std::vector<Complex>> b_spec(channels, std::vector<Complex>(bins));
    // Each bin's rotation (a unit complex number) from the source's phase
    // to the output's; the same for every channel.
    std::vector<Complex> rotation(bins, Complex(1.0, 0.0));
    std::vector<Complex> advance(bins);
    std::vector<double> magnitude(bins, 0.0); // summed over the channels, squared
    std::vector<std::size_t> peaks;
    peaks.reserve(bins / 2);

    MapCursor cursor(imap.points);
    std::size_t next_reset = 0;
    Ticker ticker(job, last - first);
    bool have_previous = false;

    for (std::int64_t m = first; m < last; ++m) {
        const std::int64_t t = m * ihop; // the frame's centre in the output
        const std::int64_t a = std::llround(cursor.source_at(static_cast<double>(t)));
        const std::int64_t b = a - ihop;
        bool reset = !have_previous;
        while (next_reset < imap.resets.size() && imap.resets[next_reset] <= static_cast<double>(t)) {
            reset = true;
            ++next_reset;
        }

        for (std::uint32_t c = 0; c < channels; ++c) {
            view.read(c, a - ihalf, n, frame_a.data());
            view.read(c, b - ihalf, n, frame_b.data());
            for (std::size_t i = 0; i < n; ++i) {
                z[i] = Complex(frame_a[i] * window[i], frame_b[i] * window[i]);
            }
            fft.forward(z.data());
            for (std::size_t k = 0; k < bins; ++k) {
                const Complex zk = z[k];
                const Complex zn = std::conj(z[(n - k) & (n - 1)]);
                a_spec[c][k] = 0.5 * (zk + zn);
                b_spec[c][k] = Complex(0.0, -0.5) * (zk - zn);
            }
        }

        if (reset) {
            std::fill(rotation.begin(), rotation.end(), Complex(1.0, 0.0));
        } else {
            // Each bin's phase advance over one output hop, summed over the
            // channels (weighted by level), from the previous frame to this
            // frame's hop-earlier twin: the angle of advance[k].
            for (std::size_t k = 0; k < bins; ++k) {
                double re = 0.0;
                double im = 0.0;
                double mag = 0.0;
                for (std::uint32_t c = 0; c < channels; ++c) {
                    const Complex p = a_prev[c][k];
                    const Complex q = b_spec[c][k];
                    re += p.real() * q.real() + p.imag() * q.imag(); // p * conj(q)
                    im += p.imag() * q.real() - p.real() * q.imag();
                    mag += std::norm(a_spec[c][k]);
                }
                advance[k] = Complex(re, im);
                magnitude[k] = mag;
            }
            // The rotation turned on by an advance (unchanged without one).
            const auto turned = [&](std::size_t k) {
                const Complex r = rotation[k];
                const Complex d = advance[k];
                const Complex v(r.real() * d.real() - r.imag() * d.imag(), r.real() * d.imag() + r.imag() * d.real());
                const double length = std::sqrt(std::norm(v));
                return length > 1e-300 ? v / length : r;
            };
            // Identity phase locking: peaks advance on their own; the bins
            // around a peak (to the lowest bin between it and the next)
            // turn with it.
            peaks.clear();
            double max_mag = 0.0;
            for (double v : magnitude) {
                max_mag = std::max(max_mag, v);
            }
            const double floor = 1e-14 * max_mag;
            for (std::size_t k = 2; k + 2 < bins; ++k) {
                const double v = magnitude[k];
                if (v > floor && v > magnitude[k - 1] && v >= magnitude[k + 1] && v > magnitude[k - 2] &&
                    v >= magnitude[k + 2]) {
                    peaks.push_back(k);
                }
            }
            if (peaks.empty()) {
                for (std::size_t k = 0; k < bins; ++k) {
                    rotation[k] = turned(k);
                }
            } else {
                std::size_t from = 0;
                for (std::size_t i = 0; i < peaks.size(); ++i) {
                    const std::size_t p = peaks[i];
                    std::size_t to = bins; // exclusive
                    if (i + 1 < peaks.size()) {
                        const std::size_t q = peaks[i + 1];
                        to = p + 1;
                        for (std::size_t k = p + 1; k < q; ++k) {
                            if (magnitude[k] < magnitude[to]) {
                                to = k;
                            }
                        }
                    }
                    const Complex r = turned(p);
                    for (std::size_t k = from; k < to; ++k) {
                        rotation[k] = r;
                    }
                    from = to;
                }
            }
        }

        // Synthesis: every channel turned by the same rotation; two real
        // channels in one inverse transform (L real, R imaginary).
        const Complex* left = a_spec[0].data();
        const Complex* right = a_spec[channels > 1 ? 1 : 0].data();
        for (std::size_t k = 0; k < bins; ++k) {
            const double cr = rotation[k].real();
            const double ci = rotation[k].imag();
            const Complex l(left[k].real() * cr - left[k].imag() * ci, left[k].real() * ci + left[k].imag() * cr);
            const Complex r(right[k].real() * cr - right[k].imag() * ci, right[k].real() * ci + right[k].imag() * cr);
            if (k == 0 || k == half) {
                // Real bins stay as they are.
                z[k] = Complex(left[k].real(), right[k].real());
            } else {
                // z = L + iR; its mirror conj(L) + i conj(R).
                z[k] = Complex(l.real() - r.imag(), l.imag() + r.real());
                z[n - k] = Complex(l.real() + r.imag(), -l.imag() + r.real());
            }
        }
        fft.inverse(z.data());
        // The window starts at output frame t - half: out index t (the out
        // buffers start half a window early).
        const std::int64_t base = t;
        for (std::size_t i = 0; i < n; ++i) {
            const std::int64_t at = base + static_cast<std::int64_t>(i);
            if (at < 0 || at >= static_cast<std::int64_t>(out[0].size())) {
                continue;
            }
            const double g = window[i] * gain;
            out[0][static_cast<std::size_t>(at)] += static_cast<float>(z[i].real() * g);
            if (channels > 1) {
                out[1][static_cast<std::size_t>(at)] += static_cast<float>(z[i].imag() * g);
            }
        }

        std::swap(a_prev, a_spec);
        have_previous = true;
        if (!ticker.tick(m - first + 1)) {
            return false;
        }
    }
    return true;
}

// WSOLA: each output hop copies the source segment, near where the map
// puts it, that best continues the previous one (normalised correlation
// of the mono mix); every channel takes the same segment.
bool run_wsola(const Job& job, const InternalMap& imap, std::size_t n, std::int64_t search, Output& out)
{
    const Sample& source = job.source;
    const std::uint32_t channels = source.channel_count();
    const SourceView view{source, source.frames()};
    const std::vector<float> mono = mono_mix(source);
    const std::int64_t frames = source.frames();
    const std::vector<double> window = hann(n); // 50 % overlap: sums to 1
    const std::size_t hop = n / 2;
    const auto ihop = static_cast<std::int64_t>(hop);
    const auto ihalf = static_cast<std::int64_t>(n / 2);
    const std::int64_t last = (job.out_frames + ihalf + ihop - 1) / ihop;

    const auto mono_at = [&](std::int64_t at) {
        return (at >= 0 && at < frames) ? static_cast<double>(mono[static_cast<std::size_t>(at)]) : 0.0;
    };
    std::vector<double> target(n);
    std::vector<double> span(n + 2 * static_cast<std::size_t>(search));
    std::vector<float> segment(n);

    MapCursor cursor(imap.points);
    std::size_t next_reset = 0;
    Ticker ticker(job, last);
    std::int64_t previous = 0;
    bool have_previous = false;
    for (std::int64_t m = 0; m < last; ++m) {
        const std::int64_t t = m * ihop;
        const std::int64_t nominal = std::llround(cursor.source_at(static_cast<double>(t)));
        bool reset = !have_previous;
        while (next_reset < imap.resets.size() && imap.resets[next_reset] <= static_cast<double>(t)) {
            reset = true;
            ++next_reset;
        }
        std::int64_t chosen = nominal;
        if (!reset && nominal != previous + ihop) {
            const std::int64_t natural = previous + ihop;
            for (std::size_t i = 0; i < n; ++i) {
                target[i] = mono_at(natural - ihalf + static_cast<std::int64_t>(i));
            }
            const std::int64_t from = nominal - search - ihalf;
            for (std::size_t i = 0; i < span.size(); ++i) {
                span[i] = mono_at(from + static_cast<std::int64_t>(i));
            }
            double energy = 0.0;
            for (std::size_t i = 0; i < n; ++i) {
                energy += span[i] * span[i];
            }
            double best = -std::numeric_limits<double>::infinity();
            std::int64_t best_offset = 0;
            for (std::int64_t d = 0; d <= 2 * search; ++d) {
                const auto o = static_cast<std::size_t>(d);
                if (d > 0) {
                    energy += span[o + n - 1] * span[o + n - 1] - span[o - 1] * span[o - 1];
                }
                double dot = 0.0;
                for (std::size_t i = 0; i < n; ++i) {
                    dot += target[i] * span[o + i];
                }
                const double score = dot / std::sqrt(std::max(energy, 0.0) + 1e-12);
                const std::int64_t offset = d - search;
                if (score > best || (score == best && std::llabs(offset) < std::llabs(best_offset))) {
                    best = score;
                    best_offset = offset;
                }
            }
            chosen = nominal + best_offset;
        }
        for (std::uint32_t c = 0; c < channels; ++c) {
            view.read(c, chosen - ihalf, n, segment.data());
            auto& o = out[c];
            for (std::size_t i = 0; i < n; ++i) {
                const std::int64_t at = t + static_cast<std::int64_t>(i); // (t - half) + half
                if (at >= 0 && at < static_cast<std::int64_t>(o.size())) {
                    o[static_cast<std::size_t>(at)] += static_cast<float>(segment[i] * window[i]);
                }
            }
        }
        previous = chosen;
        have_previous = true;
        if (!ticker.tick(m + 1)) {
            return false;
        }
    }
    return true;
}

} // namespace

std::vector<std::int64_t> detect_stretch_transients(const Sample& source, const StretchSettings& settings)
{
    std::vector<std::int64_t> frames;
    for (const Onset& o : detect_onsets(source, settings)) {
        frames.push_back(o.frame);
    }
    return frames;
}

std::shared_ptr<const Sample> render_time_stretched(const Sample& source, const TimeMap& map,
                                                    const StretchSettings& settings,
                                                    const std::function<bool()>& cancelled,
                                                    const std::function<void(double)>& progress)
{
    if (cancelled && cancelled()) {
        return nullptr;
    }
    if (progress) {
        progress(0.0);
    }
    const double rate = source.sample_rate();
    const std::uint32_t channels = source.channel_count();
    Job job{source, settings, cancelled, progress, map.output_frames()};

    const bool vocoder = settings.method == StretchMethod::phase_vocoder;
    std::size_t n = 0;
    std::size_t hop = 0;
    std::int64_t search = 0;
    if (vocoder) {
        n = scaled_power_of_two(settings.window_frames_48k, rate, 64);
        const std::size_t overlap =
            std::clamp<std::size_t>(std::bit_floor(std::max<std::uint32_t>(settings.overlap, 4)), 4, n / 4);
        hop = n / overlap;
    } else {
        n = std::max<std::size_t>(32, 2 * static_cast<std::size_t>(std::lround(
                                         0.5 * settings.wsola_window_frames_48k * rate / 48000.0)));
        hop = n / 2;
        search = std::max<std::int64_t>(0, std::llround(settings.wsola_search_frames_48k * rate / 48000.0));
    }

    // The 1:1 regions: at best wide enough that every window that sees the
    // onset lies inside, plus a hop of slack for the onset's placement;
    // where hits come too close for that, narrower, down to the windows
    // that see the onset at more than half their peak (Hann: the middle
    // half).
    InternalMap imap;
    if (settings.keep_transients) {
        const auto h = static_cast<double>(hop);
        const double slack = std::min(h, std::round(256.0 * rate / 48000.0));
        const auto q = static_cast<double>(n) / 8.0;
        const double widths[] = {4.0 * q + slack, 3.0 * q + slack, 2.0 * q + slack, q + slack};
        imap = build_internal_map(map, detect_onsets(source, settings), widths, h / 2.0, slack);
    } else {
        imap.points = map.points();
    }
    if (cancelled && cancelled()) {
        return nullptr;
    }
    if (progress) {
        progress(0.05);
    }

    // Out buffers start half a window before frame 0.
    const std::size_t pad = n / 2;
    Output out(channels, std::vector<float>(static_cast<std::size_t>(job.out_frames) + n + pad, 0.0f));
    const bool done = vocoder ? run_phase_vocoder(job, imap, n, hop, out) : run_wsola(job, imap, n, search, out);
    if (!done) {
        return nullptr;
    }

    std::span<const float> spans[Sample::max_channels];
    for (std::uint32_t c = 0; c < channels; ++c) {
        spans[c] = std::span<const float>(out[c].data() + pad, static_cast<std::size_t>(job.out_frames));
    }
    auto result = std::make_shared<const Sample>(rate, std::span<const std::span<const float>>(spans, channels));
    if (progress) {
        progress(1.0);
    }
    return result;
}

StretchRender::StretchRender(std::shared_ptr<const Sample> source, TimeMap map, StretchSettings settings)
    : source_(std::move(source)), map_(std::move(map)), settings_(settings)
{
    if (!source_) {
        throw std::invalid_argument("StretchRender: no source");
    }
}

std::shared_ptr<const Sample> StretchRender::run()
{
    const auto report = [this](double p) {
        double now = progress_.load(std::memory_order_relaxed);
        while (p > now && !progress_.compare_exchange_weak(now, p, std::memory_order_relaxed)) {
        }
    };
    return render_time_stretched(
        *source_, map_, settings_, [this] { return cancelled(); }, report);
}

} // namespace pun::engine
