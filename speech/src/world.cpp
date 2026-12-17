// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/speech/world.hpp>

#include "world/cheaptrick.h"
#include "world/common.h"
#include "world/constantnumbers.h"
#include "world/d4c.h"
#include "world/dio.h"
#include "world/harvest.h"
#include "world/stonemask.h"
#include "world/synthesis.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace pun::speech::world {

namespace {

// Rows of a frames * bins table as the double** WORLD takes.
struct Rows {
    std::vector<double> data;
    std::vector<double*> rows;

    Rows(std::size_t frames, int bins)
        : data(frames * static_cast<std::size_t>(bins), 0.0)
        , rows(frames)
    {
        for (std::size_t f = 0; f < frames; ++f) {
            rows[f] = data.data() + f * static_cast<std::size_t>(bins);
        }
    }
};

// The pitch tracker's F0 per frame, and each frame's time.
std::vector<double> track(const std::vector<double>& x, int fs, const AnalysisOptions& options,
                          std::vector<double>& time_axis)
{
    const int n = static_cast<int>(x.size());
    std::vector<double> f0;
    if (options.pitch == PitchMethod::harvest) {
        HarvestOption o;
        InitializeHarvestOption(&o);
        o.frame_period = options.frame_period_ms;
        o.f0_floor = options.f0_floor;
        o.f0_ceil = options.f0_ceil;
        const int f0_length = GetSamplesForHarvest(fs, n, o.frame_period);
        time_axis.resize(static_cast<std::size_t>(f0_length));
        f0.resize(static_cast<std::size_t>(f0_length));
        Harvest(x.data(), n, fs, &o, time_axis.data(), f0.data());
    } else {
        DioOption o;
        InitializeDioOption(&o);
        o.frame_period = options.frame_period_ms;
        o.f0_floor = options.f0_floor;
        o.f0_ceil = options.f0_ceil;
        const int f0_length = GetSamplesForDIO(fs, n, o.frame_period);
        time_axis.resize(static_cast<std::size_t>(f0_length));
        std::vector<double> raw(static_cast<std::size_t>(f0_length));
        Dio(x.data(), n, fs, &o, time_axis.data(), raw.data());
        f0.resize(static_cast<std::size_t>(f0_length));
        StoneMask(x.data(), n, fs, time_axis.data(), raw.data(), f0_length, f0.data());
    }
    return f0;
}

} // namespace

std::vector<double> track_pitch(const float* audio, std::size_t frames, double sample_rate,
                                const AnalysisOptions& options)
{
    const int fs = static_cast<int>(std::lround(sample_rate));
    if (frames == 0 || fs <= 0) {
        return {};
    }
    std::vector<double> time_axis;
    return track(std::vector<double>(audio, audio + frames), fs, options, time_axis);
}

Analysis analyse(const float* audio, std::size_t frames, double sample_rate, const AnalysisOptions& options)
{
    Analysis a;
    a.sample_rate = sample_rate;
    a.frame_period_ms = options.frame_period_ms;
    const int fs = static_cast<int>(std::lround(sample_rate));
    const int n = static_cast<int>(frames);
    if (n <= 0 || fs <= 0) {
        return a;
    }
    const std::vector<double> x(audio, audio + frames);

    std::vector<double> time_axis;
    std::vector<double> f0 = track(x, fs, options, time_axis);
    const int f0_length = static_cast<int>(f0.size());

    // The vowels voiced: gaps filled between the voiced frames on each side
    // inside the span, held at its edges; the whole's median where the span
    // has none.
    std::vector<std::pair<std::int64_t, std::int64_t>> spans; // frames
    const double frames_per_sample = 1000.0 / (options.frame_period_ms * sample_rate);
    for (const auto& [first, second] : options.voiced_spans) {
        spans.emplace_back(
            std::clamp<std::int64_t>(std::llround(static_cast<double>(first) * frames_per_sample), 0, f0_length),
            std::clamp<std::int64_t>(std::llround(static_cast<double>(second) * frames_per_sample), 0, f0_length));
    }
    if (!spans.empty()) {
        std::vector<double> voiced_f0;
        for (const double f : f0) {
            if (f > 0.0) {
                voiced_f0.push_back(f);
            }
        }
        std::ranges::sort(voiced_f0);
        const double median = voiced_f0.empty() ? 150.0 : voiced_f0[voiced_f0.size() / 2];
        for (const auto& [lo, hi] : spans) {
            std::int64_t before = -1;
            for (std::int64_t f = lo; f < hi; ++f) {
                if (f0[static_cast<std::size_t>(f)] > 0.0) {
                    before = f;
                    continue;
                }
                std::int64_t after = f + 1;
                while (after < hi && f0[static_cast<std::size_t>(after)] <= 0.0) {
                    ++after;
                }
                const bool has_after = after < hi;
                for (std::int64_t g = f; g < after; ++g) {
                    double v = median;
                    if (before >= 0 && has_after) {
                        const double u = static_cast<double>(g - before) / static_cast<double>(after - before);
                        v = f0[static_cast<std::size_t>(before)] * (1.0 - u) + f0[static_cast<std::size_t>(after)] * u;
                    } else if (before >= 0) {
                        v = f0[static_cast<std::size_t>(before)];
                    } else if (has_after) {
                        v = f0[static_cast<std::size_t>(after)];
                    }
                    f0[static_cast<std::size_t>(g)] = v;
                }
                f = after - 1;
            }
        }
    }

    CheapTrickOption ct;
    InitializeCheapTrickOption(fs, &ct);
    ct.f0_floor = options.f0_floor;
    ct.fft_size = GetFFTSizeForCheapTrick(fs, &ct);
    a.fft_size = ct.fft_size;
    const int bins = a.bins();
    const auto count = static_cast<std::size_t>(f0_length);
    Rows sp(count, bins);
    CheapTrick(x.data(), n, fs, time_axis.data(), f0.data(), f0_length, &ct, sp.rows.data());

    D4COption d4c;
    InitializeD4COption(&d4c);
    Rows ap(count, bins);
    D4C(x.data(), n, fs, time_axis.data(), f0.data(), f0_length, a.fft_size, &d4c, ap.rows.data());

    // D4C makes its own voicing call (all aperiodic, often where a vowel
    // fades): inside the vowels, such a frame takes the aperiodicity of the
    // nearest frame it called voiced.
    const auto aperiodic = [&](std::int64_t f) { return ap.rows[static_cast<std::size_t>(f)][0] > 0.999; };
    for (const auto& [lo, hi] : spans) {
        for (std::int64_t f = lo; f < hi; ++f) {
            if (!aperiodic(f)) {
                continue;
            }
            std::int64_t from = -1;
            for (std::int64_t d = 1; d < hi - lo && from < 0; ++d) {
                if (f - d >= lo && !aperiodic(f - d)) {
                    from = f - d;
                } else if (f + d < hi && !aperiodic(f + d)) {
                    from = f + d;
                }
            }
            if (from >= 0) {
                std::copy_n(ap.rows[static_cast<std::size_t>(from)], bins, ap.rows[static_cast<std::size_t>(f)]);
            }
        }
    }

    a.f0 = std::move(f0);
    const auto to_float = [](double v) { return static_cast<float>(v); };
    a.envelope.resize(sp.data.size());
    std::transform(sp.data.begin(), sp.data.end(), a.envelope.begin(), to_float);
    a.aperiodicity.resize(ap.data.size());
    std::transform(ap.data.begin(), ap.data.end(), a.aperiodicity.begin(), to_float);
    return a;
}

std::vector<float> synthesise(const Analysis& analysis, const std::vector<double>& f0, std::size_t out_frames)
{
    std::vector<float> out(out_frames, 0.0f);
    const std::size_t frames = std::min(analysis.frames(), f0.size());
    if (frames < 2 || out_frames == 0) {
        return out;
    }
    const int bins = analysis.bins();
    Rows sp(frames, bins);
    Rows ap(frames, bins);
    for (std::size_t i = 0; i < frames * static_cast<std::size_t>(bins); ++i) {
        sp.data[i] = analysis.envelope[i];
        ap.data[i] = analysis.aperiodicity[i];
    }
    std::vector<double> y(out_frames);
    Synthesis(f0.data(), static_cast<int>(frames), sp.rows.data(), ap.rows.data(), analysis.fft_size,
              analysis.frame_period_ms, static_cast<int>(std::lround(analysis.sample_rate)), static_cast<int>(out_frames),
              y.data());
    std::transform(y.begin(), y.end(), out.begin(), [](double v) { return static_cast<float>(v); });
    return out;
}

std::shared_ptr<const VoiceData> prepare(const Analysis& analysis)
{
    auto d = std::make_shared<VoiceData>();
    d->sample_rate = analysis.sample_rate;
    d->frame_period_ms = analysis.frame_period_ms;
    d->fft_size = analysis.fft_size;
    const std::size_t frames = analysis.frames();
    const int bins = analysis.bins();
    const auto nb = static_cast<std::size_t>(bins);
    if (frames == 0 || analysis.fft_size <= 0) {
        return d;
    }
    d->voiced.resize(frames);
    d->periodic.assign(frames * nb, {});
    d->aperiodic.assign(frames * nb, {});

    MinimumPhaseAnalysis mp{};
    InitializeMinimumPhaseAnalysis(analysis.fft_size, &mp);
    const auto take = [&](std::complex<float>* to) {
        GetMinimumPhaseSpectrum(&mp);
        for (int k = 0; k < bins; ++k) {
            to[k] = {static_cast<float>(mp.minimum_phase_spectrum[k][0]),
                     static_cast<float>(mp.minimum_phase_spectrum[k][1])};
        }
    };
    for (std::size_t f = 0; f < frames; ++f) {
        const float* sp = analysis.envelope.data() + f * nb;
        const float* ap = analysis.aperiodicity.data() + f * nb;
        // As WORLD's synthesis: F0 under fs / fft_size + 1 is unvoiced.
        const bool voiced = analysis.f0[f] >= analysis.sample_rate / analysis.fft_size + 1.0;
        d->voiced[f] = voiced ? 1 : 0;
        const auto ratio = [&](int k) {
            const double safe = GetSafeAperiodicity(ap[k]);
            return safe * safe;
        };
        if (voiced && GetSafeAperiodicity(ap[0]) * GetSafeAperiodicity(ap[0]) <= 0.999) {
            for (int k = 0; k < bins; ++k) {
                mp.log_spectrum[k] = std::log(sp[k] * (1.0 - ratio(k)) + ::world::kMySafeGuardMinimum) / 2.0;
            }
            take(d->periodic.data() + f * nb);
        }
        for (int k = 0; k < bins; ++k) {
            const double power = voiced ? sp[k] * ratio(k) : sp[k];
            mp.log_spectrum[k] = std::log(std::max(power, ::world::kMySafeGuardMinimum)) / 2.0;
        }
        take(d->aperiodic.data() + f * nb);
    }
    DestroyMinimumPhaseAnalysis(&mp);
    return d;
}

// ---------------------------------------------------------------------------

struct Voice::State {
    int fft_size = 0;
    ForwardRealFFT noise{};
    InverseRealFFT response{};
    std::vector<double> ring;
    std::uint64_t mask = 0;

    const VoiceData* data = nullptr;
    std::int64_t t = 0;
    double phase = 0.0;
    double dc_in = 0.0;
    double dc_out = 0.0;
    std::uint64_t rng = 1;
    bool spare_ready = false;
    double spare = 0.0;
    std::uint64_t pulses = 0;

    explicit State(int n)
        : fft_size(n)
    {
        InitializeForwardRealFFT(n, &noise);
        InitializeInverseRealFFT(n, &response);
        std::size_t size = 1;
        while (size < static_cast<std::size_t>(2 * n)) {
            size *= 2;
        }
        ring.assign(size, 0.0);
        mask = size - 1;
    }
    ~State()
    {
        DestroyForwardRealFFT(&noise);
        DestroyInverseRealFFT(&response);
    }
    State(const State&) = delete;
    State& operator=(const State&) = delete;

    double uniform() noexcept // (0, 1)
    {
        rng ^= rng << 13;
        rng ^= rng >> 7;
        rng ^= rng << 17;
        return (static_cast<double>(rng >> 11) + 0.5) * (1.0 / 9007199254740992.0);
    }
    double gauss() noexcept
    {
        if (spare_ready) {
            spare_ready = false;
            return spare;
        }
        const double r = std::sqrt(-2.0 * std::log(uniform()));
        const double a = 2.0 * std::numbers::pi * uniform();
        spare = r * std::sin(a);
        spare_ready = true;
        return r * std::cos(a);
    }

    // One pulse at sample `at` (plus `shift` of a sample), of `period`
    // samples, read at analysis frame `position`.
    void pulse(std::int64_t at, double shift, int period, double position, bool voiced) noexcept
    {
        const VoiceData& d = *data;
        const int n = fft_size;
        const int bins = n / 2 + 1;
        const auto frames = static_cast<std::int64_t>(d.frames());
        const auto lo = std::clamp<std::int64_t>(static_cast<std::int64_t>(std::floor(position)), 0, frames - 1);
        const std::int64_t hi = std::min(lo + 1, frames - 1);
        const double w = std::clamp(position - static_cast<double>(lo), 0.0, 1.0);
        const auto nb = static_cast<std::size_t>(bins);
        const std::complex<float>* p0 = d.periodic.data() + static_cast<std::size_t>(lo) * nb;
        const std::complex<float>* p1 = d.periodic.data() + static_cast<std::size_t>(hi) * nb;
        const std::complex<float>* a0 = d.aperiodic.data() + static_cast<std::size_t>(lo) * nb;
        const std::complex<float>* a1 = d.aperiodic.data() + static_cast<std::size_t>(hi) * nb;

        // The noise: one period of white noise, its mean taken out.
        double mean = 0.0;
        for (int j = 0; j < period; ++j) {
            noise.waveform[j] = gauss();
            mean += noise.waveform[j];
        }
        mean /= period;
        for (int j = 0; j < period; ++j) {
            noise.waveform[j] -= mean;
        }
        for (int j = period; j < n; ++j) {
            noise.waveform[j] = 0.0;
        }
        fft_execute(noise.forward_fft);

        const double gain = std::sqrt(static_cast<double>(period));
        const double theta = 2.0 * std::numbers::pi * shift / n;
        const std::complex<double> step(std::cos(theta), -std::sin(theta));
        std::complex<double> turn(gain, 0.0);
        const auto wf = static_cast<float>(w);
        for (int k = 0; k < bins; ++k) {
            const std::complex<float> ap = a0[k] + wf * (a1[k] - a0[k]);
            const std::complex<double> nz(noise.spectrum[k][0], noise.spectrum[k][1]);
            std::complex<double> s = std::complex<double>(ap) * nz;
            if (voiced) {
                const std::complex<float> pp = p0[k] + wf * (p1[k] - p0[k]);
                s += std::complex<double>(pp) * turn;
                turn *= step;
            }
            response.spectrum[k][0] = s.real();
            response.spectrum[k][1] = s.imag();
        }
        fft_execute(response.inverse_fft);

        // WORLD's fftshift: response[j] = waveform[(j + n / 2) % n], placed
        // at at - n / 2 + 1 + j; from `lead` samples before the pulse on.
        const double scale = 1.0 / n;
        const int half = n / 2;
        for (int j = half - 1 - lead; j < n; ++j) {
            const int src = j < half ? j + half : j - half;
            const auto to = static_cast<std::uint64_t>(at - half + 1 + j) & mask;
            ring[to] += response.waveform[src] * scale;
        }
        ++pulses;
    }
};

Voice::Voice(int max_fft_size)
    : state_(std::make_unique<State>(max_fft_size))
{
}

Voice::~Voice() = default;

void Voice::start(const VoiceData* data, std::uint64_t seed) noexcept
{
    State& s = *state_;
    s.data = data != nullptr && data->fft_size == s.fft_size && data->frames() > 0 ? data : nullptr;
    std::fill(s.ring.begin(), s.ring.end(), 0.0);
    s.t = 0;
    s.phase = 0.0;
    s.dc_in = 0.0;
    s.dc_out = 0.0;
    s.rng = seed * 0x9E3779B97F4A7C15ull + 0x2545F4914F6CDD1Dull;
    if (s.rng == 0) {
        s.rng = 1;
    }
    s.spare_ready = false;
    s.pulses = 0;
}

void Voice::render(float* out, int frames, double position_from, double position_to, double f0_from,
                   double f0_to) noexcept
{
    State& s = *state_;
    if (s.data == nullptr || frames <= 0) {
        return;
    }
    const VoiceData& d = *s.data;
    const double fs = d.sample_rate;
    const double lowest = fs / s.fft_size + 1.0;
    const auto last = static_cast<std::int64_t>(d.frames()) - 1;
    const double dc_pole = 1.0 - 2.0 * std::numbers::pi * 30.0 / fs;
    const double inv = 1.0 / frames;
    for (int i = 0; i < frames; ++i) {
        const double u = i * inv;
        const double f0 = f0_from + (f0_to - f0_from) * u;
        const double position = position_from + (position_to - position_from) * u;
        const auto nearest = std::clamp<std::int64_t>(std::llround(position), 0, last);
        const bool voiced = d.voiced[static_cast<std::size_t>(nearest)] != 0 && f0 >= lowest;
        const double hz = voiced ? f0 : ::world::kDefaultF0;
        const double inc = hz / fs;
        if (s.phase + inc >= 1.0) {
            const double shift = (1.0 - s.phase) / inc;
            const int period = std::clamp(static_cast<int>(std::lround(fs / hz)), 1, s.fft_size);
            s.pulse(s.t, shift, period, position, voiced);
            s.phase += inc - 1.0;
        } else {
            s.phase += inc;
        }
        const auto at = static_cast<std::uint64_t>(s.t - lead) & s.mask;
        const double y = s.ring[at];
        s.ring[at] = 0.0;
        s.dc_out = y - s.dc_in + dc_pole * s.dc_out;
        s.dc_in = y;
        out[i] += static_cast<float>(s.dc_out);
        ++s.t;
    }
}

std::uint64_t Voice::pulses() const noexcept
{
    return state_->pulses;
}

} // namespace pun::speech::world
