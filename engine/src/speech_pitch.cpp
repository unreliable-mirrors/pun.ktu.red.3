// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Finding the pitch of a speech (issue #351, ADR 0374): SpeechPitch, off the
// audio thread. In three steps:
//   1. The pitch every 5 ms: how alike the audio before and after a moment is,
//      a period apart (normalised cross-correlation), on the audio below
//      ~1 kHz at a low rate; the path through the candidates with the fewest
//      jumps (dynamic programming), so a single odd frame can't leap an octave.
//   2. A mark per period in each voiced part, at the audio's own rate: from
//      its loudest period both ways, each where the audio is most like it was
//      at the mark before.
//   3. The middle of the pitch, per syllable and of the whole.

#include <pun/engine/oscillator.hpp>
#include <pun/engine/resampler.hpp>
#include <pun/engine/speech_sound.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace pun::engine {

namespace {

constexpr double lowest_hz = 60.0;
constexpr double highest_hz = 600.0;
constexpr double hop_seconds = 0.005;

// Below ~1 kHz, at about 6-8 kHz.
std::vector<float> low_band(const float* x, std::int64_t frames, double rate, int every)
{
    const auto half = static_cast<std::int64_t>(std::ceil(rate * 0.0015));
    std::vector<double> h(static_cast<std::size_t>(2 * half + 1));
    double sum = 0.0;
    for (std::int64_t i = -half; i <= half; ++i) {
        const double t = 2.0 * 900.0 * static_cast<double>(i) / rate;
        const double sinc = i == 0 ? 1.0 : std::sin(std::numbers::pi * t) / (std::numbers::pi * t);
        const double w = 0.5 + 0.5 * std::cos(std::numbers::pi * static_cast<double>(i) / static_cast<double>(half + 1));
        h[static_cast<std::size_t>(i + half)] = sinc * w;
        sum += sinc * w;
    }
    std::vector<float> out(static_cast<std::size_t>((frames + every - 1) / every));
    for (std::size_t n = 0; n < out.size(); ++n) {
        const std::int64_t c = static_cast<std::int64_t>(n) * every;
        double s = 0.0;
        for (std::int64_t i = std::max(-half, -c); i <= std::min(half, frames - 1 - c); ++i) {
            s += h[static_cast<std::size_t>(i + half)] * static_cast<double>(x[c + i]);
        }
        out[n] = static_cast<float>(s / sum);
    }
    return out;
}

double median(std::vector<double>& v)
{
    const auto middle = v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2);
    std::nth_element(v.begin(), middle, v.end());
    return *middle;
}

struct Candidate {
    double lag = 0.0; // 0: unvoiced
    double cost = 0.0;
    double total = 0.0; // of the best path up to here
    int from = 0;
    double alike = 0.0; // how alike the audio is a lag apart
};

// The period in frames of `x` (0: no pitch) every `hop` frames.
// `vowel`: per moment, whether a vowel is said: a voice's, so its pitch is
// taken even if it is unsteady.
std::vector<double> track(const std::vector<float>& x, double rate, double hop, const std::vector<bool>& vowel)
{
    const auto frames = static_cast<std::int64_t>(x.size());
    const auto shortest = std::max<std::int64_t>(static_cast<std::int64_t>(rate / highest_hz), 2);
    const auto longest = static_cast<std::int64_t>(std::ceil(rate / lowest_hz));
    const auto window = static_cast<std::int64_t>(rate * 0.0125);
    const std::size_t moments = vowel.size();

    const auto at = [&](std::int64_t i) { return i >= 0 && i < frames ? static_cast<double>(x[static_cast<std::size_t>(i)]) : 0.0; };
    double loudest = 0.0;
    for (std::int64_t i = 0; i + window <= frames; i += window) {
        double e = 0.0;
        for (std::int64_t k = 0; k < window; ++k) {
            e += at(i + k) * at(i + k);
        }
        loudest = std::max(loudest, e);
    }
    const double floor = loudest * 1.0e-4 + 1.0e-9; // 40 dB down: silence
    constexpr double unvoiced_cost = 0.40;          // voiced from a likeness of about 0.6
    constexpr double unvoiced_vowel_cost = 0.70;
    constexpr double switch_cost = 0.12;
    constexpr double octave_cost = 0.60;

    std::vector<std::vector<Candidate>> path(moments);
    std::vector<double> like(static_cast<std::size_t>(longest + 2));
    for (std::size_t m = 0; m < moments; ++m) {
        std::vector<Candidate>& here = path[m];
        here.push_back({0.0, vowel[m] ? unvoiced_vowel_cost : unvoiced_cost, 0.0, 0, 0.0});
        const auto centre = static_cast<std::int64_t>(static_cast<double>(m) * hop);
        double here_energy = 0.0;
        for (std::int64_t k = -window / 2; k < window / 2; ++k) {
            here_energy += at(centre + k) * at(centre + k);
        }
        if (here_energy > floor) {
            for (std::int64_t lag = shortest - 1; lag <= longest + 1; ++lag) {
                const std::int64_t a = centre - (window + lag) / 2;
                double ab = 0.0;
                double aa = 0.0;
                double bb = 0.0;
                for (std::int64_t k = 0; k < window; ++k) {
                    const double p = at(a + k);
                    const double q = at(a + k + lag);
                    ab += p * q;
                    aa += p * p;
                    bb += q * q;
                }
                like[static_cast<std::size_t>(lag)] = ab / std::sqrt((aa + floor) * (bb + floor));
            }
            for (std::int64_t lag = shortest; lag <= longest; ++lag) {
                const double l = like[static_cast<std::size_t>(lag - 1)];
                const double c = like[static_cast<std::size_t>(lag)];
                const double r = like[static_cast<std::size_t>(lag + 1)];
                if (c < 0.3 || c < l || c <= r) {
                    continue;
                }
                const double bend = l - 2.0 * c + r;
                const double off = bend < 0.0 ? std::clamp(0.5 * (l - r) / bend, -0.5, 0.5) : 0.0;
                const double exact = static_cast<double>(lag) + off;
                const double top = std::min(c - 0.25 * (l - r) * off, 1.0);
                // Two periods are as alike as one: the shorter is the pitch.
                double multiple = 0.0;
                for (const Candidate& k : here) {
                    const double times = k.lag > 0.0 ? exact / k.lag : 0.0;
                    if (times > 1.5 && std::abs(times - std::round(times)) < 0.06 * times && k.alike > top - 0.06) {
                        multiple = 0.15;
                    }
                }
                const double octaves = std::log2(exact / static_cast<double>(shortest - 1));
                here.push_back({exact, 1.0 - top + 0.035 * octaves + multiple, 0.0, 0, top});
            }
        }
    }
    // The voice's range is about two octaves round its middle in the vowels: a
    // hum far from it (a "z", a burst) isn't its pitch.
    std::vector<double> best_lags;
    for (std::size_t m = 0; m < moments; ++m) {
        const auto best = std::min_element(path[m].begin(), path[m].end(),
                                           [](const Candidate& a, const Candidate& b) { return a.cost < b.cost; });
        if (vowel[m] && best->lag > 0.0) {
            best_lags.push_back(best->lag);
        }
    }
    if (!best_lags.empty()) {
        const double middle = median(best_lags);
        for (std::vector<Candidate>& here : path) {
            std::erase_if(here, [&](const Candidate& c) { return c.lag > 0.0 && (c.lag < middle / 2.2 || c.lag > middle * 2.2); });
        }
    }
    for (std::size_t m = 0; m < moments; ++m) {
        for (Candidate& c : path[m]) {
            c.total = c.cost;
            if (m == 0) {
                continue;
            }
            double best = 1.0e30;
            for (std::size_t k = 0; k < path[m - 1].size(); ++k) {
                const Candidate& b = path[m - 1][k];
                double move = 0.0;
                if ((b.lag > 0.0) != (c.lag > 0.0)) {
                    move = switch_cost;
                } else if (c.lag > 0.0) {
                    move = octave_cost * std::abs(std::log2(c.lag / b.lag));
                }
                if (b.total + move < best) {
                    best = b.total + move;
                    c.from = static_cast<int>(k);
                }
            }
            c.total += best;
        }
    }
    std::vector<double> out(moments, 0.0);
    const auto cheaper = [](const Candidate& a, const Candidate& b) { return a.total < b.total; };
    auto k = static_cast<std::size_t>(std::min_element(path.back().begin(), path.back().end(), cheaper) - path.back().begin());
    for (std::size_t m = moments; m-- > 0;) {
        out[m] = path[m][k].lag;
        k = static_cast<std::size_t>(path[m][k].from);
    }
    return out;
}

} // namespace

SpeechPitch::SpeechPitch(const Sample& audio, std::span<const SpeechSyllable> syllables)
    : middles_(syllables.size(), 60.0)
{
    const double rate = audio.sample_rate();
    const std::int64_t frames = audio.frames();
    const float* x = audio.channel(0);
    if (rate < 4000.0 || static_cast<double>(frames) < rate * 0.03) {
        return;
    }
    const int every = std::max(1, static_cast<int>(rate / 6000.0));
    const double low_rate = rate / every;
    const double hop = rate * hop_seconds;
    std::vector<bool> vowel(static_cast<std::size_t>(static_cast<double>(frames) / hop) + 1);
    for (const SpeechSyllable& s : syllables) {
        for (auto m = static_cast<std::size_t>(std::ceil(static_cast<double>(s.vowel_start) / hop));
             m < vowel.size() && static_cast<double>(m) * hop < static_cast<double>(s.vowel_end); ++m) {
            vowel[m] = true;
        }
    }
    std::vector<double> period = track(low_band(x, frames, rate, every), low_rate, low_rate * hop_seconds, vowel);
    for (double& p : period) {
        p *= every; // frames of the audio from here
    }
    {
        // A single frame off its neighbours: theirs.
        const std::vector<double> raw = period;
        for (std::size_t m = 1; m + 1 < raw.size(); ++m) {
            if (raw[m - 1] > 0.0 && raw[m] > 0.0 && raw[m + 1] > 0.0) {
                period[m] = std::max(std::min(raw[m - 1], raw[m]), std::min(std::max(raw[m - 1], raw[m]), raw[m + 1]));
            }
        }
    }
    const auto period_at = [&](std::size_t lo, std::size_t hi, double position) {
        const double m = std::clamp(position / hop, static_cast<double>(lo), static_cast<double>(hi));
        const auto i = std::min(static_cast<std::size_t>(m), hi);
        const double f = m - static_cast<double>(i);
        return period[i] * (1.0 - f) + period[std::min(i + 1, hi)] * f;
    };
    const auto at = [&](std::int64_t i) { return i >= 0 && i < frames ? static_cast<double>(x[i]) : 0.0; };

    scale_ = std::max(1, static_cast<int>(std::ceil(40000.0 / rate)));
    for (std::size_t lo = 0; lo < period.size(); ++lo) {
        if (period[lo] <= 0.0) {
            continue;
        }
        std::size_t hi = lo;
        while (hi + 1 < period.size() && period[hi + 1] > 0.0) {
            ++hi;
        }
        const double from = std::max((static_cast<double>(lo) - 0.5) * hop, 0.0);
        const double to = std::min((static_cast<double>(hi) + 0.5) * hop, static_cast<double>(frames));
        // The loudest place, where a period's energy is closest together: a pulse of the voice.
        const auto energy = [&](std::int64_t c, std::int64_t half) {
            double e = 0.0;
            for (std::int64_t k = -half; k <= half; ++k) {
                e += at(c + k) * at(c + k);
            }
            return e;
        };
        std::int64_t start = static_cast<std::int64_t>(0.5 * (from + to));
        double best = -1.0;
        for (auto c = static_cast<std::int64_t>(from); c < static_cast<std::int64_t>(to); ++c) {
            const auto half = static_cast<std::int64_t>(std::max(period_at(lo, hi, static_cast<double>(c)) * 0.08, 1.0));
            if (const double e = energy(c, half) / static_cast<double>(2 * half + 1); e > best) {
                best = e;
                start = c;
            }
        }
        struct Found {
            double at = 0.0;
            double alike = 1.0; // to the period next to it, towards the loudest
        };
        std::vector<Found> found{{static_cast<double>(start), 1.0}};
        for (const int way : {1, -1}) {
            double mark = static_cast<double>(start);
            while (true) {
                const double p = period_at(lo, hi, mark + way * 0.5 * period_at(lo, hi, mark));
                const double expected = mark + way * p;
                if (expected < from || expected > to) {
                    break;
                }
                // Most like the period round the last mark, near where the next should be.
                const auto half = static_cast<std::int64_t>(std::ceil(p * 0.5));
                const auto reach = static_cast<std::int64_t>(std::ceil(p * 0.10));
                const auto last = static_cast<std::int64_t>(std::llround(mark));
                const auto near = static_cast<std::int64_t>(std::llround(expected));
                std::vector<double> like(static_cast<std::size_t>(2 * reach + 1));
                for (std::int64_t d = -reach; d <= reach; ++d) {
                    double ab = 0.0;
                    double aa = 1.0e-12;
                    double bb = 1.0e-12;
                    for (std::int64_t k = -half; k <= half; ++k) {
                        const double a = at(last + k);
                        const double b = at(near + d + k);
                        ab += a * b;
                        aa += a * a;
                        bb += b * b;
                    }
                    const double off = static_cast<double>(d) / static_cast<double>(reach);
                    like[static_cast<std::size_t>(d + reach)] = ab / std::sqrt(aa * bb) - 0.05 * off * off;
                }
                const auto peak = static_cast<std::int64_t>(std::max_element(like.begin(), like.end()) - like.begin());
                double exact = static_cast<double>(near + peak - reach);
                if (peak > 0 && peak < 2 * reach) {
                    const double l = like[static_cast<std::size_t>(peak - 1)];
                    const double c = like[static_cast<std::size_t>(peak)];
                    const double r = like[static_cast<std::size_t>(peak + 1)];
                    if (const double bend = l - 2.0 * c + r; bend < 0.0) {
                        exact += std::clamp(0.5 * (l - r) / bend, -0.5, 0.5);
                    }
                }
                const double off = static_cast<double>(peak - reach) / static_cast<double>(reach);
                mark = exact;
                found.push_back({mark, like[static_cast<std::size_t>(peak)] + 0.05 * off * off});
            }
        }
        std::sort(found.begin(), found.end(), [](const Found& a, const Found& b) { return a.at < b.at; });
        // A hiss can have a pitch of its own below 1 kHz, but its whole sound
        // hasn't: such a part is no voice, nor is its end ("z", "s" after a vowel).
        // In a vowel even an unsteady one is.
        constexpr double voice = 0.6;
        const auto enough = [&](const Found& f) {
            return vowel[std::min(static_cast<std::size_t>(std::max(f.at, 0.0) / hop), vowel.size() - 1)] ? 0.35 : voice;
        };
        Voiced v;
        v.from = from;
        v.to = to;
        while (found.size() > 1 && found.back().alike < enough(found.back())) {
            found.pop_back();
            v.to = std::min(to, found.back().at + 0.5 * period_at(lo, hi, found.back().at));
        }
        while (found.size() > 1 && found.front().alike < enough(found.front())) {
            found.erase(found.begin());
            v.from = std::max(from, found.front().at - 0.5 * period_at(lo, hi, found.front().at));
        }
        double alike = 0.0;
        double wanted = 0.0;
        for (const Found& f : found) {
            alike += f.alike;
            wanted += enough(f);
        }
        constexpr double shortest_part = 0.020; // seconds
        if (found.size() >= 3 && v.to - v.from >= shortest_part * rate && alike >= wanted) {
            v.first = static_cast<std::uint32_t>(marks_.size());
            v.count = static_cast<std::uint32_t>(found.size());
            for (std::size_t i = 0; i < found.size(); ++i) {
                const double f = found[i].at;
                // The period: the marks', two either side, finer than the track's.
                const std::size_t a = i >= 2 ? i - 2 : 0;
                const std::size_t b = std::min(i + 2, found.size() - 1);
                const double tracked = period_at(lo, hi, f);
                double p = (found[b].at - found[a].at) / static_cast<double>(b - a);
                if (std::abs(p - tracked) > 0.06 * tracked) {
                    p = tracked;
                }
                const auto half = static_cast<std::int64_t>(std::llround(p * 0.5));
                marks_.push_back({std::llround(f * scale_), static_cast<float>(p),
                                  static_cast<float>(osc_reference_note + 12.0 * std::log2(rate / p / osc_reference_hz)),
                                  static_cast<float>(std::sqrt(energy(std::llround(f), half) / static_cast<double>(2 * half + 1)))});
            }
            voiced_.push_back(v);
        }
        lo = hi;
    }
    if (voiced_.empty()) {
        return;
    }

    std::vector<double> all;
    for (const Mark& m : marks_) {
        all.push_back(m.semitones);
    }
    middle_ = median(all);
    for (std::size_t s = 0; s < syllables.size(); ++s) {
        const auto within = [&](std::int64_t lo, std::int64_t hi) {
            std::vector<double> v;
            auto m = std::lower_bound(marks_.begin(), marks_.end(), lo * scale_,
                                      [](const Mark& a, std::int64_t position) { return a.at < position; });
            for (; m != marks_.end() && m->at < hi * scale_; ++m) {
                v.push_back(m->semitones);
            }
            return v;
        };
        std::vector<double> v = within(syllables[s].vowel_start, syllables[s].vowel_end);
        if (v.empty()) {
            v = within(syllables[s].start, syllables[s].end);
        }
        middles_[s] = v.empty() ? middle_ : median(v);
    }

    std::vector<float> fine;
    const std::span<const float> whole(x, static_cast<std::size_t>(frames));
    if (scale_ == 1) {
        fine.assign(whole.begin(), whole.end());
    } else {
        static const SincTable table;
        fine = resample(whole, 1.0 / scale_, table);
    }
    fine_frames_ = static_cast<std::int64_t>(fine.size());
    fine_.assign(fine.size() + static_cast<std::size_t>(2 * fine_guard), 0.0f);
    std::copy(fine.begin(), fine.end(), fine_.begin() + fine_guard);
}

} // namespace pun::engine
