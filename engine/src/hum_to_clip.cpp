// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/hum_to_clip.hpp>

#include "fft.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <complex>
#include <cstddef>
#include <iterator>
#include <limits>
#include <numbers>
#include <utility>
#include <vector>

namespace pun::engine {

namespace {

using Complex = std::complex<double>;

// --- The signal and the frames
constexpr double analysis_rate = 14000.0;      // brought down to this or a little more (16 kHz from 48, 14.7 from 44.1)
constexpr double rumble_hz = 50.0;             // the high-pass
constexpr double hop_seconds = 0.005;          // a frame every 5 ms
constexpr double window_seconds = 0.032;       // YIN's integration window (about two periods of the lowest note)
constexpr double level_window_seconds = 0.025; // the level: RMS under a Hann window this long
// --- The pitch candidates and the path through them
constexpr double min_hz = 57.0; // a little outside 60-1100 Hz
constexpr double max_hz = 1150.0;
constexpr double silence_db = -55.0;      // frames below this (dBFS RMS) are silent
constexpr double worst_dip = 0.45;        // a dip of the normalised difference above this is no candidate
constexpr std::size_t max_candidates = 8; // a frame's deepest dips
constexpr double unvoiced_cost = 0.25;    // a frame whose dip is deeper than this is (normally) voiced
constexpr double voicing_cost = 0.10;     // turning voiced or unvoiced
constexpr double period_cost = 0.04;      // a candidate's cost for each octave its period is longer
constexpr double jump_cost = 0.20;        // a pitch move's cost per octave, and its most
// --- The notes
constexpr double bridge_seconds = 0.040;   // a shorter unvoiced gap with no level dip doesn't end a note
constexpr double fast_slide_seconds = 0.200; // ... nor does one this long, loud throughout, to another pitch
constexpr double dip_db = 6.0;             // a level dip this deep on both sides ends one ...
constexpr double dip_rise_seconds = 0.100; // ... if the level comes back this fast (a new attack, not a swell)
constexpr double start_below_db = 10.0;    // a note starts where it comes this near its first peak ...
constexpr double end_below_db = 15.0;      // ... and ends where it falls this far below its last one
constexpr double near_peak_seconds = 0.150;
constexpr double edge_seconds = 0.025;       // how far a note may go on past its voiced frames while it is loud
constexpr double new_pitch_cost = 0.025;     // semitones^2 x s a new constant pitch must save
constexpr double longest_fit_seconds = 10.0; // the longest single constant pitch tried (longer ones are joined after)
constexpr double same_note_semitones = 0.5;  // steady pitches closer than this are one note
constexpr double slide_semitones = 0.7;      // a short stretch that moves this far, the way its neighbours lie, is a slide
constexpr double longest_slide_piece_seconds = 0.250;
constexpr double shortest_note_seconds = 0.060;
constexpr double shortest_voiced_seconds = 0.030; // of it, at least this long with a pitch heard
constexpr double quiet_note_db = 30.0; // a note this far below the loudest is dropped

double semitones_of_hz(double hz)
{
    return 69.0 + 12.0 * std::log2(hz / 440.0);
}

double to_db(double power)
{
    return 10.0 * std::log10(std::max(power, 1e-20));
}

double median_of(std::vector<double> v)
{
    const auto mid = v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2);
    std::nth_element(v.begin(), mid, v.end());
    return *mid;
}

// The recording as the tracker reads it: mono, about 16 kHz, no rumble.
struct Signal {
    double rate = 0.0;
    std::vector<double> x;

    [[nodiscard]] double at(std::ptrdiff_t i) const noexcept
    {
        return i >= 0 && i < std::ssize(x) ? x[static_cast<std::size_t>(i)] : 0.0;
    }
};

Signal prepare(std::span<const std::span<const float>> channels, double rate)
{
    std::size_t frames = channels.empty() ? 0 : channels[0].size();
    for (const auto& c : channels) {
        frames = std::min(frames, c.size());
    }
    Signal s;
    const auto factor = std::max<std::size_t>(1, static_cast<std::size_t>(rate / analysis_rate));
    s.rate = rate / static_cast<double>(factor);
    if (frames == 0) {
        return s;
    }
    std::vector<double> mono(frames, 0.0);
    for (const auto& c : channels) {
        for (std::size_t i = 0; i < frames; ++i) {
            const auto v = static_cast<double>(c[i]);
            mono[i] += std::isfinite(v) ? v / static_cast<double>(channels.size()) : 0.0;
        }
    }
    if (factor == 1) {
        s.x = std::move(mono);
    } else {
        // A Hann-windowed sinc, cutoff 0.36 of the new rate, centred: no delay.
        const auto half = static_cast<std::ptrdiff_t>(10 * factor);
        const double cutoff = 0.36 / static_cast<double>(factor);
        std::vector<double> taps(static_cast<std::size_t>(2 * half + 1));
        double sum = 0.0;
        for (std::ptrdiff_t i = -half; i <= half; ++i) {
            const double t = std::numbers::pi * static_cast<double>(i);
            const double sinc = i == 0 ? 2.0 * cutoff : std::sin(2.0 * cutoff * t) / t;
            const double tap = sinc * (0.5 + 0.5 * std::cos(t / static_cast<double>(half + 1)));
            taps[static_cast<std::size_t>(i + half)] = tap;
            sum += tap;
        }
        s.x.resize((frames + factor - 1) / factor);
        for (std::size_t k = 0; k < s.x.size(); ++k) {
            const auto centre = static_cast<std::ptrdiff_t>(k * factor);
            const std::ptrdiff_t lo = std::max<std::ptrdiff_t>(0, centre - half);
            const std::ptrdiff_t hi = std::min<std::ptrdiff_t>(std::ssize(mono) - 1, centre + half);
            double v = 0.0;
            for (std::ptrdiff_t i = lo; i <= hi; ++i) {
                v += mono[static_cast<std::size_t>(i)] * taps[static_cast<std::size_t>(i - centre + half)];
            }
            s.x[k] = v / sum;
        }
    }
    // Butterworth high-pass, second order.
    const double w0 = 2.0 * std::numbers::pi * rumble_hz / s.rate;
    const double alpha = std::sin(w0) / std::numbers::sqrt2;
    const double cosine = std::cos(w0);
    const double a0 = 1.0 + alpha;
    const double b0 = (1.0 + cosine) / 2.0 / a0;
    const double a1 = -2.0 * cosine / a0;
    const double a2 = (1.0 - alpha) / a0;
    double z1 = 0.0;
    double z2 = 0.0;
    for (double& v : s.x) {
        const double y = b0 * v + z1;
        z1 = -2.0 * b0 * v - a1 * y + z2;
        z2 = b0 * v - a2 * y;
        v = y;
    }
    return s;
}

// One value a frame; frame i is centred i hops into the signal.
struct Track {
    double frame_seconds = hop_seconds;
    std::vector<double> level; // dBFS RMS
    std::vector<double> pitch; // fractional MIDI note; 0: unvoiced

    [[nodiscard]] std::size_t frames_in(double seconds) const
    {
        return std::max<std::size_t>(1, static_cast<std::size_t>(std::llround(seconds / frame_seconds)));
    }
};

struct Candidate {
    double pitch = 0.0; // 0: the unvoiced state
    double cost = 0.0;
};

// The YIN difference function of single frames, through the FFT.
class Yin {
public:
    explicit Yin(double rate)
        : rate_(rate), window_(static_cast<std::size_t>(std::llround(window_seconds * rate))),
          min_lag_(std::max<std::size_t>(2, static_cast<std::size_t>(std::floor(rate / max_hz)))),
          max_lag_(static_cast<std::size_t>(std::ceil(rate / min_hz))), z_(std::bit_ceil(window_ + max_lag_ + 1)),
          w_(z_.size()), twiddles_(detail::fft_twiddles(z_.size())), d_(max_lag_ + 2), norm_(max_lag_ + 2)
    {
    }

    // The candidates of the frame centred at sample `centre`, the unvoiced
    // state first.
    void candidates(const Signal& s, std::ptrdiff_t centre, std::vector<Candidate>& out)
    {
        out.assign(1, {0.0, unvoiced_cost});
        difference(s, centre);
        for (std::size_t tau = min_lag_; tau <= max_lag_; ++tau) {
            if (norm_[tau] >= worst_dip || norm_[tau] > norm_[tau - 1] || norm_[tau] >= norm_[tau + 1]) {
                continue;
            }
            const double curve = d_[tau - 1] - 2.0 * d_[tau] + d_[tau + 1];
            const double shift =
                curve > 0.0 ? std::clamp(0.5 * (d_[tau - 1] - d_[tau + 1]) / curve, -0.5, 0.5) : 0.0;
            const double hz = rate_ / (static_cast<double>(tau) + shift);
            out.push_back({semitones_of_hz(hz), norm_[tau] + period_cost * std::log2(max_hz / std::min(hz, max_hz))});
        }
        if (out.size() > max_candidates + 1) {
            std::sort(out.begin() + 1, out.end(),
                      [](const Candidate& a, const Candidate& b) { return a.cost < b.cost; });
            out.resize(max_candidates + 1);
        }
    }

private:
    // d_: the sum over the window of (x[j] - x[j + tau])^2; norm_: it over
    // its mean at all shorter lags (1 = no period there, 0 = perfect).
    void difference(const Signal& s, std::ptrdiff_t centre)
    {
        const std::size_t span = window_ + max_lag_ + 1;
        // The window and its copy half a period later (2.5 ms: of 200 Hz)
        // are centred on the frame together.
        const std::ptrdiff_t first =
            centre - static_cast<std::ptrdiff_t>(window_ / 2) - static_cast<std::ptrdiff_t>(0.0025 * rate_);
        std::fill(z_.begin(), z_.end(), Complex{});
        double energy = 0.0;
        for (std::size_t i = 0; i < span; ++i) {
            const double v = s.at(first + static_cast<std::ptrdiff_t>(i));
            z_[i] = Complex(i < window_ ? v : 0.0, v);
            energy += i < window_ ? v * v : 0.0;
        }
        detail::fft(z_, twiddles_, false);
        // The window's spectrum and the whole span's, out of one transform;
        // conj(window) x span is their cross-correlation's.
        const std::size_t n = z_.size();
        for (std::size_t k = 0; k < n; ++k) {
            const Complex a = z_[k];
            const Complex b = std::conj(z_[(n - k) & (n - 1)]);
            w_[k] = std::conj(0.5 * (a + b)) * (Complex(0.0, -0.5) * (a - b));
        }
        detail::fft(w_, twiddles_, true);
        double shifted = energy;
        double sum = 0.0;
        d_[0] = 0.0;
        norm_[0] = 1.0;
        for (std::size_t tau = 1; tau < d_.size(); ++tau) {
            const double out = s.at(first + static_cast<std::ptrdiff_t>(tau) - 1);
            const double in = s.at(first + static_cast<std::ptrdiff_t>(tau + window_) - 1);
            shifted += in * in - out * out;
            d_[tau] = std::max(0.0, energy + shifted - 2.0 * w_[tau].real() / static_cast<double>(n));
            sum += d_[tau];
            norm_[tau] = sum > 1e-12 ? d_[tau] * static_cast<double>(tau) / sum : 1.0;
        }
    }

    double rate_;
    std::size_t window_;
    std::size_t min_lag_;
    std::size_t max_lag_;
    std::vector<Complex> z_;
    std::vector<Complex> w_;
    std::vector<Complex> twiddles_;
    std::vector<double> d_;
    std::vector<double> norm_;
};

double move_cost(const Candidate& from, const Candidate& to)
{
    const bool was = from.pitch > 0.0;
    const bool is = to.pitch > 0.0;
    if (was != is) {
        return voicing_cost;
    }
    return is ? jump_cost * std::min(std::abs(to.pitch - from.pitch) / 12.0, 1.0) : 0.0;
}

Track track_pitch(const Signal& s)
{
    Track t;
    const auto hop = std::max<std::ptrdiff_t>(1, static_cast<std::ptrdiff_t>(std::llround(hop_seconds * s.rate)));
    t.frame_seconds = static_cast<double>(hop) / s.rate;
    const std::size_t frames = s.x.size() / static_cast<std::size_t>(hop) + 1;
    t.level.resize(frames);
    t.pitch.assign(frames, 0.0);

    const auto half = static_cast<std::ptrdiff_t>(0.5 * level_window_seconds * s.rate);
    std::vector<double> window(static_cast<std::size_t>(2 * half + 1));
    double window_sum = 0.0;
    for (std::ptrdiff_t i = -half; i <= half; ++i) {
        const double w =
            0.5 + 0.5 * std::cos(std::numbers::pi * static_cast<double>(i) / static_cast<double>(half + 1));
        window[static_cast<std::size_t>(i + half)] = w;
        window_sum += w;
    }

    // Each frame's candidates, the cheapest way to reach each, and where it
    // came from.
    struct Step {
        Candidate candidate;
        double total = 0.0;
        std::size_t from = 0;
    };
    Yin yin(s.rate);
    std::vector<Candidate> found;
    std::vector<std::vector<Step>> path(frames);
    for (std::size_t f = 0; f < frames; ++f) {
        const auto centre = static_cast<std::ptrdiff_t>(f) * hop;
        double power = 0.0;
        for (std::ptrdiff_t i = -half; i <= half; ++i) {
            const double v = s.at(centre + i);
            power += v * v * window[static_cast<std::size_t>(i + half)];
        }
        t.level[f] = to_db(power / window_sum);
        if (t.level[f] >= silence_db) {
            yin.candidates(s, centre, found);
        } else {
            found.assign(1, Candidate{});
        }
        path[f].reserve(found.size());
        for (const Candidate& c : found) {
            Step step{c, 0.0, 0};
            if (f > 0) {
                step.total = std::numeric_limits<double>::max();
                for (std::size_t k = 0; k < path[f - 1].size(); ++k) {
                    const double total = path[f - 1][k].total + move_cost(path[f - 1][k].candidate, c);
                    if (total < step.total) {
                        step.total = total;
                        step.from = k;
                    }
                }
            }
            step.total += c.cost;
            path[f].push_back(step);
        }
    }
    const auto cheapest = std::min_element(path.back().begin(), path.back().end(),
                                           [](const Step& a, const Step& b) { return a.total < b.total; });
    auto k = static_cast<std::size_t>(cheapest - path.back().begin());
    for (std::size_t f = frames; f-- > 0;) {
        t.pitch[f] = path[f][k].candidate.pitch;
        k = path[f][k].from;
    }
    return t;
}

struct Span {
    std::size_t begin = 0;
    std::size_t end = 0; // one past the last frame
    [[nodiscard]] std::size_t size() const noexcept { return end - begin; }
};

// The voiced stretches of t.pitch, which comes back cleaned: short gaps
// bridged (a straight line across), single wrong frames out (a median of
// five).
std::vector<Span> voiced_spans(Track& t)
{
    const std::size_t bridge = t.frames_in(bridge_seconds);
    const auto fast_slide = [&](std::size_t from, std::size_t to) {
        const double level = std::min(t.level[from - 1], t.level[to]) - dip_db;
        return to - from <= t.frames_in(fast_slide_seconds) &&
               std::abs(t.pitch[to] - t.pitch[from - 1]) >= same_note_semitones &&
               std::all_of(t.level.begin() + static_cast<std::ptrdiff_t>(from),
                           t.level.begin() + static_cast<std::ptrdiff_t>(to), [&](double v) { return v > level; });
    };
    std::vector<Span> spans;
    for (std::size_t f = 0; f < t.pitch.size(); ++f) {
        if (!(t.pitch[f] > 0.0)) {
            continue;
        }
        if (!spans.empty() && (f - spans.back().end <= bridge || fast_slide(spans.back().end, f))) {
            const std::size_t last = spans.back().end - 1;
            const double slope = (t.pitch[f] - t.pitch[last]) / static_cast<double>(f - last);
            for (std::size_t k = last + 1; k < f; ++k) {
                t.pitch[k] = t.pitch[last] + slope * static_cast<double>(k - last);
            }
            spans.back().end = f + 1;
        } else {
            spans.push_back({f, f + 1});
        }
    }
    const std::vector<double> raw = t.pitch;
    for (const Span span : spans) {
        for (std::size_t f = span.begin + 2; f + 2 < span.end; ++f) {
            std::array<double, 5> v{raw[f - 2], raw[f - 1], raw[f], raw[f + 1], raw[f + 2]};
            std::nth_element(v.begin(), v.begin() + 2, v.end());
            t.pitch[f] = v[2];
        }
    }
    return spans;
}

// A voiced stretch, cut at the bottom of each level dip.
std::vector<Span> split_at_dips(const Track& t, Span span)
{
    const std::size_t rise = t.frames_in(dip_rise_seconds);
    std::vector<Span> pieces;
    std::size_t begin = span.begin;
    double top = t.level[span.begin];
    double low = top;
    std::size_t low_at = span.begin;
    for (std::size_t f = span.begin + 1; f < span.end; ++f) {
        const double level = t.level[f];
        const bool back = level >= low + dip_db;
        if (back && top >= low + dip_db && f - low_at <= rise) {
            pieces.push_back({begin, low_at});
            begin = low_at;
        }
        if (back || level > top) {
            top = low = level;
            low_at = f;
        } else if (level <= low + 1.0) { // the bottom's last frame
            low = std::min(low, level);
            low_at = f;
        }
    }
    pieces.push_back({begin, span.end});
    return pieces;
}

// A piece without its fade-in and its tail. Where it is loud right to the
// edge of the voiced stretch it goes on a little: a low note's first and
// last 25 ms are too short for the tracker to hear its period in.
Span trim_to_level(Track& t, Span p)
{
    if (p.size() < t.frames_in(shortest_voiced_seconds)) {
        return {p.begin, p.begin};
    }
    const std::size_t near_peak = std::min(t.frames_in(near_peak_seconds), p.size());
    const auto at = [&](std::size_t f) { return t.level.begin() + static_cast<std::ptrdiff_t>(f); };
    const double first_peak = *std::max_element(at(p.begin), at(p.begin + near_peak));
    const double last_peak = *std::max_element(at(p.end - near_peak), at(p.end));
    while (p.begin < p.end && t.level[p.begin] < first_peak - start_below_db) {
        ++p.begin;
    }
    while (p.end > p.begin && t.level[p.end - 1] < last_peak - end_below_db) {
        --p.end;
    }
    if (p.size() == 0) {
        return p;
    }
    for (std::size_t n = t.frames_in(edge_seconds); n > 0 && p.begin > 0 && !(t.pitch[p.begin - 1] > 0.0) &&
                                                    t.level[p.begin - 1] >= first_peak - start_below_db;
         --n) {
        --p.begin;
        t.pitch[p.begin] = t.pitch[p.begin + 1];
    }
    for (std::size_t n = t.frames_in(edge_seconds); n > 0 && p.end < t.pitch.size() && !(t.pitch[p.end] > 0.0) &&
                                                    t.level[p.end] >= last_peak - end_below_db;
         --n) {
        t.pitch[p.end] = t.pitch[p.end - 1];
        ++p.end;
    }
    return p;
}

// A stretch at one pitch. `core` is where the pitch is read, `whole` the
// time the note takes (with its share of the slides next to it).
struct Steady {
    Span core;
    Span whole;
    double pitch = 0.0;
};

double mean_pitch(const Track& t, Span s)
{
    double sum = 0.0;
    for (std::size_t f = s.begin; f < s.end; ++f) {
        sum += t.pitch[f];
    }
    return sum / static_cast<double>(s.size());
}

// The least-squares fit of constant pitches to p, each new one at a cost.
std::vector<Steady> constant_pitches(const Track& t, Span p)
{
    const std::size_t n = p.size();
    const std::size_t longest = t.frames_in(longest_fit_seconds);
    const double cost = new_pitch_cost / t.frame_seconds;
    // Running sums, of pitches relative to the first (better conditioned).
    std::vector<double> sum(n + 1, 0.0);
    std::vector<double> squares(n + 1, 0.0);
    for (std::size_t i = 0; i < n; ++i) {
        const double v = t.pitch[p.begin + i] - t.pitch[p.begin];
        sum[i + 1] = sum[i] + v;
        squares[i + 1] = squares[i] + v * v;
    }
    std::vector<double> best(n + 1, std::numeric_limits<double>::max());
    std::vector<std::size_t> from(n + 1, 0);
    best[0] = 0.0;
    for (std::size_t e = 1; e <= n; ++e) {
        for (std::size_t b = e > longest ? e - longest : 0; b < e; ++b) {
            const double s = sum[e] - sum[b];
            const double total = best[b] + cost + squares[e] - squares[b] - s * s / static_cast<double>(e - b);
            if (total < best[e]) {
                best[e] = total;
                from[e] = b;
            }
        }
    }
    std::vector<Steady> segments;
    for (std::size_t e = n; e > 0; e = from[e]) {
        const Span s{p.begin + from[e], p.begin + e};
        segments.push_back({s, s, mean_pitch(t, s)});
    }
    std::reverse(segments.begin(), segments.end());
    return segments;
}

// How far the pitch moves over s, from a straight line through its middle
// 60 % (its edges belong to its neighbours' moves).
double movement(const Track& t, Span s)
{
    const std::size_t edge = s.size() / 5;
    const std::size_t n = s.size() - 2 * edge;
    if (n < 3) {
        return 0.0;
    }
    const double middle = 0.5 * static_cast<double>(n - 1);
    double xy = 0.0;
    double xx = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const double x = static_cast<double>(i) - middle;
        xy += x * t.pitch[s.begin + edge + i];
        xx += x * x;
    }
    return xy / xx * static_cast<double>(s.size());
}

// Joins neighbours closer than same_note_semitones, the closest first.
void join_close(const Track& t, std::vector<Steady>& notes)
{
    while (notes.size() > 1) {
        std::size_t closest = 0;
        double distance = same_note_semitones;
        for (std::size_t i = 1; i < notes.size(); ++i) {
            const double d = std::abs(notes[i].pitch - notes[i - 1].pitch);
            if (d < distance) {
                distance = d;
                closest = i;
            }
        }
        if (closest == 0) {
            return;
        }
        Steady& a = notes[closest - 1];
        a.core.end = notes[closest].core.end;
        a.whole.end = notes[closest].whole.end;
        a.pitch = mean_pitch(t, a.core);
        notes.erase(notes.begin() + static_cast<std::ptrdiff_t>(closest));
    }
}

// One piece (no level dips inside) into its notes.
std::vector<Steady> notes_of_piece(const Track& t, Span p)
{
    const std::vector<Steady> segments = constant_pitches(t, p);
    const std::size_t shortest = t.frames_in(shortest_note_seconds);
    const std::size_t longest_slide = t.frames_in(longest_slide_piece_seconds);
    std::vector<Steady> notes;
    for (std::size_t i = 0; i < segments.size(); ++i) {
        const Steady& s = segments[i];
        bool slide = false;
        if (segments.size() > 1 && s.core.size() <= longest_slide) {
            // On the way: it moves as its neighbours lie, from the one before
            // and to the one after it.
            const double move = movement(t, s.core);
            const double way = move > 0.0 ? 1.0 : -1.0;
            slide = std::abs(move) >= slide_semitones &&
                    (i == 0 || way * (s.pitch - segments[i - 1].pitch) > same_note_semitones) &&
                    (i + 1 == segments.size() || way * (segments[i + 1].pitch - s.pitch) > same_note_semitones);
        }
        if (s.core.size() >= shortest && !slide) {
            notes.push_back(s);
        }
    }
    if (notes.empty()) { // nothing steady: one note
        return {{p, p, mean_pitch(t, p)}};
    }
    notes.front().whole.begin = p.begin;
    notes.back().whole.end = p.end;
    for (std::size_t i = 1; i < notes.size(); ++i) {
        // The slide between two notes: up to halfway the first's, then the second's.
        Steady& a = notes[i - 1];
        Steady& b = notes[i];
        std::size_t f = a.core.end;
        while (f < b.core.begin && std::abs(t.pitch[f] - a.pitch) <= std::abs(t.pitch[f] - b.pitch)) {
            ++f;
        }
        a.whole.end = f;
        b.whole.begin = f;
    }
    join_close(t, notes);
    return notes;
}

// The pitch of a note: the mean of its steady middle (not the scoop at its
// start or the fall at its end), frames a semitone off the median left out.
double note_pitch(const Track& t, Span s)
{
    const std::size_t head = std::min(s.size() / 4, t.frames_in(0.060));
    const std::size_t tail = std::min(s.size() / 5, t.frames_in(0.050));
    const std::vector<double> middle(t.pitch.begin() + static_cast<std::ptrdiff_t>(s.begin + head),
                                     t.pitch.begin() + static_cast<std::ptrdiff_t>(s.end - tail));
    const double median = median_of(middle);
    double sum = 0.0;
    double count = 0.0;
    for (const double v : middle) {
        if (std::abs(v - median) <= 1.0) {
            sum += v;
            count += 1.0;
        }
    }
    return sum / count;
}

double note_level(const Track& t, Span s)
{
    double power = 0.0;
    for (std::size_t f = s.begin; f < s.end; ++f) {
        power += std::pow(10.0, t.level[f] / 10.0);
    }
    return to_db(power / static_cast<double>(s.size()));
}

// The offset the notes share: the circular mean of their distances from the
// semitones. 0 with fewer than 4 notes, or if the distances are spread so
// much that chance could do it (Rayleigh's test, n r^2 >= 3: about 1 in 20).
double shared_tuning(const std::vector<HumNote>& notes)
{
    if (notes.size() < 4) {
        return 0.0;
    }
    Complex sum;
    for (const HumNote& note : notes) {
        sum += std::polar(1.0, 2.0 * std::numbers::pi * note.pitch);
    }
    const auto n = static_cast<double>(notes.size());
    const double r = std::abs(sum) / n;
    return n * r * r >= 3.0 ? std::arg(sum) / (2.0 * std::numbers::pi) * 100.0 : 0.0;
}

constexpr std::array<std::uint32_t, hum_scale_count> scale_notes = {
    // bit n: the root + n semitones
    0b111111111111, // off
    0b101010110101, // major            0 2 4 5 7 9 11
    0b010110101101, // minor            0 2 3 5 7 8 10
    0b001010010101, // pentatonic major 0 2 4 7 9
    0b010010101001, // pentatonic minor 0 3 5 7 10
    0b011010101101, // dorian           0 2 3 5 7 9 10
    0b011010110101, // mixolydian       0 2 4 5 7 9 10
};

// The scale's note nearest to `pitch` (of two, the one its fraction leans to).
int nearest_note(HumScale scale, std::uint32_t root, double pitch)
{
    const int semitone = static_cast<int>(std::lround(pitch));
    int best = semitone;
    double distance = std::numeric_limits<double>::max();
    for (int note = semitone - 3; note <= semitone + 3; ++note) {
        const double d = std::abs(static_cast<double>(note) - pitch);
        if (in_hum_scale(scale, root, note) && d < distance) {
            best = note;
            distance = d;
        }
    }
    return best;
}

} // namespace

HumTake find_hum_notes(std::span<const std::span<const float>> channels, double sample_rate)
{
    HumTake take;
    if (!(sample_rate > 8000.0) || !std::isfinite(sample_rate)) {
        return take;
    }
    const Signal signal = prepare(channels, sample_rate);
    if (signal.x.empty()) {
        return take;
    }
    Track t = track_pitch(signal);
    const std::size_t shortest = t.frames_in(shortest_note_seconds);
    const double length = static_cast<double>(signal.x.size()) / signal.rate;
    for (const Span span : voiced_spans(t)) {
        for (const Span piece : split_at_dips(t, span)) {
            const Span p = trim_to_level(t, piece);
            if (p.size() < shortest) {
                continue;
            }
            bool legato = false;
            for (const Steady& s : notes_of_piece(t, p)) {
                HumNote note;
                note.start = static_cast<double>(s.whole.begin) * t.frame_seconds;
                note.end = std::min(length, static_cast<double>(s.whole.end) * t.frame_seconds);
                note.pitch = note_pitch(t, s.core);
                note.level_db = note_level(t, s.whole);
                note.legato = legato;
                legato = true;
                if (note.end > note.start) {
                    take.notes.push_back(note);
                }
            }
        }
    }
    double loudest = silence_db;
    for (const HumNote& note : take.notes) {
        loudest = std::max(loudest, note.level_db);
    }
    std::erase_if(take.notes, [&](const HumNote& note) { return note.level_db < loudest - quiet_note_db; });
    take.tuning_cents = shared_tuning(take.notes);
    return take;
}

HumTake find_hum_notes(const Sample& sound, std::int64_t start, std::int64_t end)
{
    start = std::clamp<std::int64_t>(start, 0, sound.frames());
    end = std::clamp<std::int64_t>(end, start, sound.frames());
    std::array<std::span<const float>, Sample::max_channels> channels;
    const std::uint32_t count = sound.channel_count();
    for (std::uint32_t c = 0; c < count; ++c) {
        channels[c] = {sound.channel(c) + start, static_cast<std::size_t>(end - start)};
    }
    return find_hum_notes(std::span(channels).first(count), sound.sample_rate());
}

const char* hum_scale_name(HumScale scale) noexcept
{
    switch (scale) {
    case HumScale::off: return "OFF";
    case HumScale::major: return "MAJOR";
    case HumScale::minor: return "MINOR";
    case HumScale::pentatonic_major: return "PENTA MAJOR";
    case HumScale::pentatonic_minor: return "PENTA MINOR";
    case HumScale::dorian: return "DORIAN";
    case HumScale::mixolydian: return "MIXOLYDIAN";
    }
    return "OFF";
}

bool in_hum_scale(HumScale scale, std::uint32_t root, int note) noexcept
{
    const auto index = static_cast<std::size_t>(scale);
    const int degree = ((note - static_cast<int>(root % 12)) % 12 + 12) % 12;
    return index >= scale_notes.size() || ((scale_notes[index] >> degree) & 1u) != 0;
}

ClipContents hum_clip(const HumTake& take, const HumClipSettings& settings)
{
    const std::uint32_t per_bar = settings.beats_per_bar == 0 ? clip_beats_per_bar : settings.beats_per_bar;
    ClipContents clip;
    clip.step = settings.step;
    clip.beats = clip_beats_for_bars(settings.bars, per_bar);
    if (!(settings.tempo_bpm > 0.0) || !std::isfinite(settings.tempo_bpm) ||
        !std::isfinite(settings.bar_one_seconds)) {
        return clip;
    }
    const double strength = std::isfinite(settings.strength) ? std::clamp(settings.strength, 0.0, 1.0) : 1.0;
    // From here on time is in steps from bar 1.
    const double step_ticks = static_cast<double>(settings.step == StepLength::bar ? per_bar * ticks_per_beat
                                                                                   : ticks_per_step(settings.step));
    const double steps_per_second = settings.tempo_bpm / 60.0 * static_cast<double>(ticks_per_beat) / step_ticks;

    struct Placed {
        double start = 0.0; // as sung, later as placed
        double end = 0.0;
        int note = 60;
        double sung = 0.0;
        double level_db = 0.0;
        double line = 0.0; // the step line the start goes to
    };
    std::vector<Placed> placed;
    const double tuning = settings.correct_tuning ? take.tuning_cents / 100.0 : 0.0;
    double loudest = -std::numeric_limits<double>::max();
    for (const HumNote& n : take.notes) {
        loudest = std::max(loudest, n.level_db);
        Placed p;
        p.start = (n.start - settings.bar_one_seconds) * steps_per_second;
        p.end = (n.end - settings.bar_one_seconds) * steps_per_second;
        p.sung = n.pitch - tuning;
        p.note = nearest_note(settings.scale, settings.root, p.sung);
        p.level_db = n.level_db;
        if (n.legato && !placed.empty() && placed.back().note == p.note &&
            std::abs(placed.back().sung - p.sung) < 0.75) {
            placed.back().end = p.end;
            placed.back().level_db = std::max(placed.back().level_db, p.level_db);
        } else {
            placed.push_back(p);
        }
    }

    // The clip's length, and its edges: a note across one is cut there, or
    // left out if less than half a step is inside.
    if (settings.bars == 0) {
        double last = 0.0;
        for (const Placed& p : placed) {
            last = std::max(last, std::round(p.end));
        }
        const double beats = std::ceil(last * step_ticks / static_cast<double>(ticks_per_beat));
        const auto most = static_cast<double>(ClipContents::max_beats);
        clip.beats = clip_beats_for_bars(
            bars_holding(static_cast<std::uint32_t>(std::min(beats, most)), per_bar), per_bar);
    }
    const double length = static_cast<double>(clip.length_ticks()) / step_ticks;
    std::erase_if(placed, [&](Placed& p) {
        const bool cut = p.start < 0.0 || p.end > length;
        p.start = std::max(p.start, 0.0);
        p.end = std::min(p.end, length);
        return p.end <= p.start || (cut && p.end - p.start < 0.5);
    });

    // Each start's step line. Two starts on one: the second goes to the next
    // if it lasts beyond that. The last line is the last step's.
    const double last_line = std::max(0.0, std::ceil(length) - 1.0);
    double before = -1.0;
    for (Placed& p : placed) {
        p.line = std::clamp(std::round(p.start), std::max(before, 0.0), last_line);
        if (p.line <= before && before < last_line && std::round(p.end) > before + 1.0) {
            p.line = before + 1.0;
        }
        before = p.line;
    }
    for (Placed& p : placed) {
        const double end_line = std::max(std::round(p.end), p.line + 1.0);
        p.start += strength * (p.line - p.start);
        p.end += strength * (end_line - p.end);
    }
    // Starts pushed onto each other: the longer note stays.
    for (std::size_t i = 1; i < placed.size();) {
        const Placed& a = placed[i - 1];
        const Placed& b = placed[i];
        if (b.start - a.start >= 0.5 * strength) {
            ++i;
            continue;
        }
        const bool first_stays = a.end - a.start >= b.end - b.start;
        placed.erase(placed.begin() + static_cast<std::ptrdiff_t>(first_stays ? i : i - 1));
        i = std::max<std::size_t>(i - 1, 1);
    }

    for (std::size_t i = 0; i < placed.size(); ++i) {
        const Placed& p = placed[i];
        const double next = i + 1 < placed.size() ? placed[i + 1].start : length;
        const auto start = std::llround(p.start * step_ticks);
        const auto end = std::llround(std::min(p.end, next) * step_ticks);
        if (end <= start) {
            continue;
        }
        int note = p.note + 12 * std::clamp(settings.octaves, -10, 10);
        while (note > 127) {
            note -= 12;
        }
        while (note < 0) {
            note += 12;
        }
        ClipNote out;
        out.pitch = static_cast<std::uint8_t>(note);
        out.start = static_cast<ClipTick>(start);
        out.length = static_cast<ClipTick>(end - start);
        out.velocity = static_cast<std::uint8_t>(
            std::lround(std::clamp(112.0 + 3.0 * (p.level_db - loudest), 40.0, 112.0)));
        clip.notes.push_back(out);
    }
    return normalize(std::move(clip));
}

} // namespace pun::engine
