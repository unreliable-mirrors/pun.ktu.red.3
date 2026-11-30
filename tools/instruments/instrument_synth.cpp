// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The pack builder's synthesis voices and lo-fi chain (issue #254, ADR
// 0297): FM, the plucked string, the drum voices, the noise beds, loops for
// the beds, and the lo-fi chain. See instrument_dsp.hpp.

#include "instrument_dsp.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <numbers>
#include <stdexcept>

namespace pun::instruments {

namespace {

constexpr double pi = std::numbers::pi;
constexpr double two_pi = 2.0 * std::numbers::pi;

std::size_t idx(std::int64_t i) noexcept { return static_cast<std::size_t>(i); }

std::int64_t frames_of(double seconds, double rate) noexcept
{
    return std::max<std::int64_t>(1, static_cast<std::int64_t>(std::llround(seconds * rate)));
}

std::uint64_t splitmix(std::uint64_t& s) noexcept
{
    s += 0x9E3779B97F4A7C15ull;
    std::uint64_t z = s;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

// A biquad (transposed direct form 2), a sample at a time.
struct Biquad {
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
    double z1 = 0.0, z2 = 0.0;

    double tick(double x) noexcept
    {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

// The RBJ cookbook's designs.
struct Rbj {
    double c = 1.0;
    double alpha = 0.0;
    Rbj(double hz, double q, double rate) noexcept
    {
        const double w = two_pi * std::clamp(hz, 1.0, 0.49 * rate) / rate;
        c = std::cos(w);
        alpha = std::sin(w) / (2.0 * std::max(0.05, q));
    }
};

Biquad lowpass(double hz, double q, double rate) noexcept
{
    const Rbj d(hz, q, rate);
    const double a0 = 1.0 + d.alpha;
    Biquad f;
    f.b0 = (1.0 - d.c) / 2.0 / a0;
    f.b1 = (1.0 - d.c) / a0;
    f.b2 = f.b0;
    f.a1 = -2.0 * d.c / a0;
    f.a2 = (1.0 - d.alpha) / a0;
    return f;
}

Biquad highpass(double hz, double q, double rate) noexcept
{
    const Rbj d(hz, q, rate);
    const double a0 = 1.0 + d.alpha;
    Biquad f;
    f.b0 = (1.0 + d.c) / 2.0 / a0;
    f.b1 = -(1.0 + d.c) / a0;
    f.b2 = f.b0;
    f.a1 = -2.0 * d.c / a0;
    f.a2 = (1.0 - d.alpha) / a0;
    return f;
}

// A band-pass with 0 dB at its centre.
Biquad bandpass(double hz, double q, double rate) noexcept
{
    const Rbj d(hz, q, rate);
    const double a0 = 1.0 + d.alpha;
    Biquad f;
    f.b0 = d.alpha / a0;
    f.b1 = 0.0;
    f.b2 = -d.alpha / a0;
    f.a1 = -2.0 * d.c / a0;
    f.a2 = (1.0 - d.alpha) / a0;
    return f;
}

// A Butterworth low-pass of an even order (2-8), as biquads.
struct Cascade {
    std::vector<Biquad> stages;
    double tick(double x) noexcept
    {
        for (auto& s : stages) {
            x = s.tick(x);
        }
        return x;
    }
};

Cascade butterworth_lowpass(int order, double hz, double rate)
{
    order = std::clamp(order + (order % 2), 2, 8);
    Cascade c;
    for (int k = 0; k < order / 2; ++k) {
        const double q = 1.0 / (2.0 * std::cos((2.0 * k + 1.0) * pi / (2.0 * order)));
        c.stages.push_back(lowpass(hz, q, rate));
    }
    return c;
}

// A one-pole low-pass.
struct OnePole {
    double a = 1.0;
    double y = 0.0;
    OnePole(double hz, double rate) noexcept : a(1.0 - std::exp(-two_pi * hz / rate)) {}
    double tick(double x) noexcept { return y += a * (x - y); }
};

// A DC blocker (a one-pole high-pass at about 20 Hz).
struct DcBlock {
    double r = 0.997;
    double x1 = 0.0;
    double y1 = 0.0;
    explicit DcBlock(double rate) noexcept : r(std::exp(-two_pi * 20.0 / rate)) {}
    double tick(double x) noexcept
    {
        y1 = x - x1 + r * y1;
        x1 = x;
        return y1;
    }
};

// Pink noise (Paul Kellet's economy filter) from white.
struct Pink {
    double b0 = 0.0, b1 = 0.0, b2 = 0.0;
    double tick(double white) noexcept
    {
        b0 = 0.99765 * b0 + white * 0.0990460;
        b1 = 0.96300 * b1 + white * 0.2965164;
        b2 = 0.57000 * b2 + white * 1.0526913;
        return (b0 + b1 + b2 + white * 0.1848) * 0.25;
    }
};

double rms(const std::vector<float>& x) noexcept
{
    double s = 0.0;
    for (const float v : x) {
        s += static_cast<double>(v) * v;
    }
    return x.empty() ? 0.0 : std::sqrt(s / static_cast<double>(x.size()));
}

void scale(std::vector<float>& x, double gain) noexcept
{
    for (float& v : x) {
        v = static_cast<float>(v * gain);
    }
}

// The peak brought to `to` (silence left as it is).
void normalize(Audio& a, double to) noexcept
{
    const float top = peak(a);
    if (top > 0.0f) {
        apply_gain(a, to / top);
    }
}

Audio mono_of(std::vector<float> x, double rate)
{
    Audio a;
    a.rate = rate;
    a.channels.push_back(std::move(x));
    return a;
}

// 4-point Hermite at fractional position p (the ends held).
double hermite(const std::vector<float>& x, double p) noexcept
{
    const auto n = static_cast<std::int64_t>(x.size());
    const auto i = static_cast<std::int64_t>(std::floor(p));
    const double f = p - static_cast<double>(i);
    const auto at = [&](std::int64_t k) { return static_cast<double>(x[idx(std::clamp<std::int64_t>(k, 0, n - 1))]); };
    const double xm1 = at(i - 1);
    const double x0 = at(i);
    const double x1 = at(i + 1);
    const double x2 = at(i + 2);
    const double c1 = 0.5 * (x1 - xm1);
    const double c2 = xm1 - 2.5 * x0 + 2.0 * x1 - 0.5 * x2;
    const double c3 = 0.5 * (x2 - xm1) + 1.5 * (x0 - x1);
    return ((c3 * f + c2) * f + c1) * f + x0;
}

double tanh_drive(double x, double drive) noexcept
{
    return drive > 1.0 ? std::tanh(drive * x) / std::tanh(drive) : x;
}

} // namespace

// ---- random numbers -----------------------------------------------------------

Rng::Rng(std::uint64_t seed) noexcept : state_(0)
{
    std::uint64_t s = seed;
    state_ = splitmix(s);
    if (state_ == 0) {
        state_ = 0x9E3779B97F4A7C15ull;
    }
}

double Rng::uniform() noexcept
{
    state_ ^= state_ >> 12;
    state_ ^= state_ << 25;
    state_ ^= state_ >> 27;
    const std::uint64_t r = state_ * 0x2545F4914F6CDD1Dull;
    return static_cast<double>(r >> 11) * (1.0 / 9007199254740992.0);
}

double Rng::bipolar() noexcept { return 2.0 * uniform() - 1.0; }

double Rng::normal() noexcept
{
    const double u1 = std::max(uniform(), 1e-300);
    const double u2 = uniform();
    return std::sqrt(-2.0 * std::log(u1)) * std::cos(two_pi * u2);
}

std::uint64_t mix_seed(std::uint64_t seed, std::uint64_t value) noexcept
{
    std::uint64_t s = seed ^ (value * 0x9E3779B97F4A7C15ull + 0x632BE59BD9B4E019ull);
    return splitmix(s);
}

// ---- envelopes ----------------------------------------------------------------------

double Envelope::at(double t, double off) const noexcept
{
    const auto held = [&](double u) {
        const double a = std::max(0.0, attack_ms) * 0.001;
        if (u < a) {
            return u / a;
        }
        const double s = std::clamp(sustain, 0.0, 1.0);
        return s + (1.0 - s) * std::exp(-(u - a) / std::max(1e-4, decay_ms * 0.001));
    };
    if (t < off) {
        return held(t);
    }
    return held(off) * std::exp(-(t - off) / std::max(1e-4, release_ms * 0.001));
}

// ---- FM ------------------------------------------------------------------------------------

Audio synth_fm(const FmSettings& s, double hz, double rate)
{
    const auto& ops = s.operators;
    if (ops.size() < 2 || ops.size() > 4) {
        throw std::invalid_argument("FM: 2 to 4 operators");
    }
    for (std::size_t i = 0; i < ops.size(); ++i) {
        if (ops[i].to < -1 || ops[i].to >= static_cast<int>(i)) {
            throw std::invalid_argument("FM: an operator modulates only a lower-numbered one");
        }
    }
    const double v = std::clamp(s.velocity, 0.0, 1.0);
    struct Op {
        double inc = 0.0;
        double level = 0.0;
        double feedback = 0.0;
        double phase = 0.0;
        double out = 0.0;
        double prev = 0.0;
    };
    std::vector<Op> st(ops.size());
    double carriers = 0.0; // the carriers' levels at full velocity
    for (std::size_t i = 0; i < ops.size(); ++i) {
        const FmOperator& o = ops[i];
        const double f = (o.fixed_hz > 0.0 ? o.fixed_hz : hz * o.ratio) * std::exp2(o.detune_cents / 1200.0);
        const double key = o.key_scale != 0.0 ? std::pow(hz / 261.63, -o.key_scale) : 1.0;
        const double vel = 1.0 - std::clamp(o.velocity, 0.0, 1.0) * (1.0 - v);
        st[i].inc = two_pi * f / rate;
        st[i].level = o.level * key * vel;
        st[i].feedback = std::clamp(o.feedback, 0.0, 1.0) * pi;
        if (o.to < 0) {
            carriers += std::abs(o.level * key);
        }
    }
    const double norm = carriers > 0.0 ? 1.0 / carriers : 1.0;
    const std::int64_t n = frames_of(s.seconds, rate);
    std::vector<float> y(idx(n));
    std::array<double, 4> mod{};
    for (std::int64_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(i) / rate;
        mod.fill(0.0);
        double out = 0.0;
        for (std::size_t k = ops.size(); k-- > 0;) {
            Op& o = st[k];
            const double raw = std::sin(o.phase + mod[k] + o.feedback * 0.5 * (o.out + o.prev));
            o.prev = o.out;
            o.out = raw;
            const double value = o.level * ops[k].env.at(t, s.hold_seconds) * raw;
            if (ops[k].to >= 0) {
                mod[idx(ops[k].to)] += value;
            } else {
                out += value;
            }
            o.phase = std::fmod(o.phase + o.inc, two_pi);
        }
        y[idx(i)] = static_cast<float>(out * norm);
    }
    Audio a = mono_of(std::move(y), rate);
    fade_out(a, std::min<std::int64_t>(static_cast<std::int64_t>(0.02 * rate), n / 2));
    return a;
}

// ---- the plucked string ----------------------------------------------------------------

Audio synth_pluck(const PluckSettings& settings, double hz, double rate)
{
    PluckSettings s = settings;
    if (s.muted) {
        s.decay_seconds = std::min(s.decay_seconds, s.mute_seconds);
        s.damping = std::max(s.damping, 0.85);
        s.brightness *= 0.5;
    }
    hz = std::clamp(hz, 20.0, rate / 8.0);
    const double v = std::clamp(s.velocity, 0.01, 1.0);
    const double period = rate / hz;
    // The loss filter (1 - S) + S z^-1: its delay and gain at the fundamental.
    const double S = 0.05 + 0.45 * std::clamp(s.damping, 0.0, 1.0);
    const double w0 = two_pi * hz / rate;
    const std::complex<double> h = (1.0 - S) + S * std::polar(1.0, -w0);
    const double loss_delay = -std::arg(h) / w0;
    const double rho = std::min(0.99999, std::pow(10.0, -3.0 / (hz * std::max(0.01, s.decay_seconds))) / std::abs(h));
    // The rest of the period: a delay line of m frames and an all-pass for
    // the fraction, its coefficient found so its delay at the fundamental is
    // exact (the delay falls as the coefficient rises).
    const double rest = period - loss_delay;
    const auto m = std::max<std::int64_t>(2, static_cast<std::int64_t>(std::floor(rest - 0.1)));
    const double frac = rest - static_cast<double>(m);
    const auto ap_delay = [&](double c) {
        const std::complex<double> z = std::polar(1.0, -w0);
        const std::complex<double> hap = (c + z) / (1.0 + c * z);
        double ph = -std::arg(hap);
        if (ph < 0.0) {
            ph += two_pi;
        }
        return ph / w0;
    };
    double lo = -0.999;
    double hi = 0.999;
    for (int it = 0; it < 60; ++it) {
        const double mid = 0.5 * (lo + hi);
        (ap_delay(mid) > frac ? lo : hi) = mid;
    }
    const double c = 0.5 * (lo + hi);

    // The excitation: seeded noise, low-passed (brightness, less for a soft
    // note), combed at the pluck position, without DC, its peak at velocity.
    Rng rng(s.seed);
    const auto burst = std::max<std::int64_t>(2, static_cast<std::int64_t>(std::llround(period)));
    std::vector<double> e(idx(burst));
    {
        const double b = std::clamp(s.brightness, 0.0, 1.0) * (0.4 + 0.6 * v);
        OnePole lp1(std::min(0.45 * rate, hz * (1.5 + 40.0 * b * b)), rate);
        OnePole lp2(std::min(0.45 * rate, hz * (1.5 + 40.0 * b * b)), rate);
        for (auto& x : e) {
            x = lp2.tick(lp1.tick(rng.bipolar()));
        }
        const auto pick = std::clamp<std::int64_t>(
            static_cast<std::int64_t>(std::llround(std::clamp(s.position, 0.02, 0.5) * static_cast<double>(burst))), 1,
            burst - 1);
        std::vector<double> combed(e.size());
        for (std::int64_t i = 0; i < burst; ++i) {
            combed[idx(i)] = e[idx(i)] - (i >= pick ? e[idx(i - pick)] : 0.0);
        }
        double mean = 0.0;
        for (const double x : combed) {
            mean += x;
        }
        mean /= static_cast<double>(combed.size());
        double top = 0.0;
        for (auto& x : combed) {
            x -= mean;
            top = std::max(top, std::abs(x));
        }
        for (std::size_t i = 0; i < e.size(); ++i) {
            e[i] = top > 0.0 ? combed[i] / top : 0.0;
        }
    }

    const std::int64_t n = frames_of(s.seconds, rate);
    std::vector<float> y(idx(n));
    std::vector<double> line(idx(m), 0.0);
    std::size_t pos = 0;
    double loss_x1 = 0.0;
    double ap_x1 = 0.0;
    double ap_y1 = 0.0;
    std::array<Biquad, 3> body{bandpass(s.body_hz, 6.0, rate), bandpass(s.body_hz * 2.3, 8.0, rate),
                               bandpass(s.body_hz * 4.1, 10.0, rate)};
    constexpr std::array<double, 3> body_gain{1.0, 0.6, 0.4};
    const double body_mix = std::clamp(s.body, 0.0, 1.0);
    DcBlock dc(rate);
    for (std::int64_t i = 0; i < n; ++i) {
        const double d = line[pos];
        const double l = (1.0 - S) * d + S * loss_x1;
        loss_x1 = d;
        const double ap = c * l + ap_x1 - c * ap_y1;
        ap_x1 = l;
        ap_y1 = ap;
        const double string = (i < burst ? e[idx(i)] : 0.0) + rho * ap;
        line[pos] = string;
        pos = pos + 1 == line.size() ? 0 : pos + 1;
        double resonance = 0.0;
        for (std::size_t k = 0; k < body.size(); ++k) {
            resonance += body_gain[k] * body[k].tick(string);
        }
        y[idx(i)] = static_cast<float>(dc.tick((1.0 - 0.5 * body_mix) * string + 2.0 * body_mix * resonance));
    }
    Audio a = mono_of(std::move(y), rate);
    fade_out(a, std::min<std::int64_t>(static_cast<std::int64_t>(0.02 * rate), n / 2));
    normalize(a, 0.9 * v);
    return a;
}

// ---- drums ------------------------------------------------------------------------------

std::optional<DrumKind> drum_kind_of(std::string_view name) noexcept
{
    static constexpr std::array<std::pair<std::string_view, DrumKind>, 7> kinds{{
        {"kick", DrumKind::kick},
        {"snare", DrumKind::snare},
        {"hat", DrumKind::hat},
        {"tom", DrumKind::tom},
        {"rim", DrumKind::rim},
        {"clap", DrumKind::clap},
        {"shaker", DrumKind::shaker},
    }};
    for (const auto& [n, k] : kinds) {
        if (n == name) {
            return k;
        }
    }
    return std::nullopt;
}

Audio synth_drum(const DrumSettings& s, double rate)
{
    // The variation first, always the same number of draws; the noise from
    // a seed of its own.
    Rng var(s.seed);
    const double amount = std::clamp(s.variation, 0.0, 1.0);
    const double vel = std::clamp(s.velocity, 0.0, 1.0);
    const double pf = std::exp2(s.tune / 12.0) * (1.0 + 0.03 * amount * var.bipolar());
    const double df = std::max(0.05, s.decay) * (1.0 + 0.15 * amount * var.bipolar());
    const double tone = std::clamp(s.tone + 0.1 * amount * var.bipolar(), 0.0, 1.0);
    const double color = std::clamp(s.color + 0.1 * amount * var.bipolar() - 0.25 * (1.0 - vel), 0.0, 1.0);
    const double click = std::clamp(s.click, 0.0, 1.0) * (0.4 + 0.6 * vel);
    const double level_db = -1.5 * amount * var.uniform();
    Rng noise(mix_seed(s.seed, 1));

    if (s.kind == DrumKind::kick) {
        KickSettings k;
        k.start_hz = 170.0 * pf;
        k.end_hz = 50.0 * pf;
        k.sweep_ms = 30.0;
        k.hold_ms = 15.0;
        k.decay_ms = 130.0 * df;
        k.click = 0.05 + 0.4 * click;
        k.click_ms = 3.0;
        k.drive = std::max(1.0, s.drive);
        k.seconds = s.seconds > 0.0 ? s.seconds : 1.0;
        k.seed = static_cast<std::uint32_t>(mix_seed(s.seed, 2));
        Audio a = synth_kick(k, rate);
        apply_gain(a, gain_of_db(level_db));
        return a;
    }

    double seconds = 0.7;
    switch (s.kind) {
    case DrumKind::snare: seconds = 0.7; break;
    case DrumKind::hat: seconds = std::clamp(0.045 * df * 9.0, 0.25, 4.0); break;
    case DrumKind::tom: seconds = 1.2 * std::min(2.0, df); break;
    case DrumKind::rim: seconds = 0.35; break;
    case DrumKind::clap: seconds = 0.8 * std::min(2.0, df); break;
    case DrumKind::shaker: seconds = 0.45 * std::min(2.0, df); break;
    case DrumKind::kick: break;
    }
    if (s.seconds > 0.0) {
        seconds = s.seconds;
    }
    const std::int64_t n = frames_of(seconds, rate);
    std::vector<float> y(idx(n));
    const auto decay = [](double t, double tau) { return t < 0.0 ? 0.0 : std::exp(-t / std::max(1e-4, tau)); };

    switch (s.kind) {
    case DrumKind::snare: {
        Biquad hp = highpass(1200.0 * (0.6 + 0.8 * color), 0.7, rate);
        Biquad lp = lowpass(5000.0 + 9000.0 * color, 0.7, rate);
        Biquad click_hp = highpass(3000.0, 0.7, rate);
        double p1 = 0.0;
        double p2 = 0.0;
        for (std::int64_t i = 0; i < n; ++i) {
            const double t = static_cast<double>(i) / rate;
            const double drop = 1.0 + 0.25 * decay(t, 0.008);
            p1 += two_pi * 185.0 * pf * drop / rate;
            p2 += two_pi * 330.0 * pf * drop / rate;
            const double drum = (0.6 * std::sin(p1) + 0.4 * std::sin(p2)) * decay(t, 0.07 * df);
            const double w = noise.bipolar();
            const double wires = lp.tick(hp.tick(w)) * std::min(1.0, t / 0.0005) * decay(t, 0.16 * df);
            const double attack = click_hp.tick(w) * decay(t, 0.0015);
            y[idx(i)] = static_cast<float>(0.8 * tone * drum + 1.6 * (1.0 - tone) * wires + click * attack);
        }
        break;
    }
    case DrumKind::hat: {
        static constexpr std::array<double, 6> metal{205.3, 304.4, 369.6, 522.7, 540.0, 800.0};
        std::array<double, 6> phase{};
        for (auto& p : phase) {
            p = noise.uniform();
        }
        Biquad hp1 = highpass(6500.0 * (0.8 + 0.4 * color), 0.7, rate);
        Biquad hp2 = highpass(6500.0 * (0.8 + 0.4 * color), 0.7, rate);
        Biquad peak_band = bandpass(9000.0 * (0.85 + 0.3 * color), 1.2, rate);
        for (std::int64_t i = 0; i < n; ++i) {
            const double t = static_cast<double>(i) / rate;
            double sq = 0.0;
            for (std::size_t k = 0; k < metal.size(); ++k) {
                phase[k] = std::fmod(phase[k] + metal[k] * 1.7 * pf / rate, 1.0);
                sq += phase[k] < 0.5 ? 1.0 : -1.0;
            }
            const double src = tone * sq / 6.0 + (1.0 - tone) * noise.bipolar();
            const double band = hp2.tick(hp1.tick(src));
            const double shaped = 0.7 * band + 0.6 * peak_band.tick(band);
            const double env = std::min(1.0, t / 0.0003) * decay(t, 0.045 * df) * (1.0 + 2.0 * click * decay(t, 0.002));
            y[idx(i)] = static_cast<float>(shaped * env);
        }
        break;
    }
    case DrumKind::tom: {
        const double f0 = 110.0 * pf;
        Biquad band = bandpass(1500.0 * (0.5 + color), 1.0, rate);
        double p1 = 0.0;
        double p2 = 0.0;
        for (std::int64_t i = 0; i < n; ++i) {
            const double t = static_cast<double>(i) / rate;
            const double f = f0 * (1.0 + 0.6 * decay(t, 0.04));
            p1 += two_pi * f / rate;
            p2 += two_pi * 1.6 * f / rate;
            const double skin = std::sin(p1) * decay(t, 0.28 * df) + 0.25 * std::sin(p2) * decay(t, 0.1 * df);
            const double w = noise.bipolar();
            const double hit = band.tick(w) * decay(t, 0.03);
            y[idx(i)] = static_cast<float>(std::min(1.0, t / 0.0005) * (tone * 1.2 * skin + (1.0 - tone) * 1.5 * hit) +
                                           click * w * decay(t, 0.001));
        }
        break;
    }
    case DrumKind::rim: {
        Biquad band = bandpass(3500.0 * (0.6 + 0.8 * color), 1.5, rate);
        double p1 = 0.0;
        double p2 = 0.0;
        double p3 = 0.0;
        for (std::int64_t i = 0; i < n; ++i) {
            const double t = static_cast<double>(i) / rate;
            p1 += two_pi * 480.0 * pf / rate;
            p2 += two_pi * 1650.0 * pf / rate;
            p3 += two_pi * 2700.0 * pf / rate;
            const double wood = (0.6 * std::sin(p1) + 0.4 * std::sin(p2)) * decay(t, 0.018 * df) +
                                0.2 * std::sin(p3) * decay(t, 0.008 * df);
            const double w = noise.bipolar();
            const double crack = band.tick(w) * decay(t, 0.004);
            y[idx(i)] = static_cast<float>(std::min(1.0, t / 0.0002) * (tone * wood + (1.0 - tone) * 2.0 * crack) +
                                           click * 0.5 * w * decay(t, 0.0007));
        }
        break;
    }
    case DrumKind::clap: {
        Biquad wide = bandpass(1100.0 * (0.6 + 0.8 * color) * pf, 1.6, rate);
        Biquad narrow = bandpass(1100.0 * (0.6 + 0.8 * color) * pf, 6.0, rate);
        std::array<double, 4> at{0.0, 0.011, 0.022, 0.034};
        for (std::size_t k = 1; k < at.size(); ++k) {
            at[k] += 0.002 * (0.3 + amount) * noise.bipolar();
        }
        for (std::int64_t i = 0; i < n; ++i) {
            const double t = static_cast<double>(i) / rate;
            double env = 0.0;
            for (const double o : at) {
                env = std::max(env, decay(t - o, 0.004));
            }
            env = std::max(env, 0.6 * decay(t - at.back(), 0.13 * df));
            const double w = noise.bipolar();
            const double src = (1.0 - 0.5 * tone) * wide.tick(w) + tone * 2.0 * narrow.tick(w);
            y[idx(i)] = static_cast<float>(src * env * (1.0 + click * decay(t, 0.001)));
        }
        break;
    }
    case DrumKind::shaker: {
        Biquad hp = highpass(4000.0 * (0.6 + 0.8 * color) * pf, 0.7, rate);
        Biquad lp = lowpass(12000.0, 0.7, rate);
        double beads = 0.0;
        const double bead_decay = std::exp(-1.0 / (0.0005 * rate));
        const double a = 0.018 * df;
        for (std::int64_t i = 0; i < n; ++i) {
            const double t = static_cast<double>(i) / rate;
            beads *= bead_decay;
            if (noise.uniform() < 1500.0 / rate) {
                beads += noise.bipolar();
            }
            const double src = (1.0 - tone) * noise.bipolar() + tone * 3.0 * beads;
            const double env = t < a ? (t / a) * (t / a) : decay(t - a, 0.06 * df);
            y[idx(i)] = static_cast<float>(lp.tick(hp.tick(src)) * env * (1.0 + click * decay(t, 0.002)));
        }
        break;
    }
    case DrumKind::kick: break;
    }
    for (float& x : y) {
        x = static_cast<float>(tanh_drive(x, s.drive));
    }
    Audio a = mono_of(std::move(y), rate);
    fade_out(a, std::min<std::int64_t>(static_cast<std::int64_t>(0.015 * rate), n / 2));
    normalize(a, gain_of_db(level_db));
    return a;
}

// ---- noise beds ---------------------------------------------------------------------------

std::optional<BedKind> bed_kind_of(std::string_view name) noexcept
{
    if (name == "crackle") {
        return BedKind::crackle;
    }
    if (name == "hiss") {
        return BedKind::hiss;
    }
    if (name == "rain") {
        return BedKind::rain;
    }
    if (name == "static") {
        return BedKind::radio_static;
    }
    return std::nullopt;
}

namespace {

std::vector<float> bed_channel(const BedSettings& s, double rate, std::uint64_t seed)
{
    Rng rng(seed);
    const std::int64_t n = frames_of(s.seconds, rate);
    const double color = std::clamp(s.color, 0.0, 1.0);
    const double density = std::max(0.0, s.density);
    std::vector<float> y(idx(n));
    switch (s.kind) {
    case BedKind::hiss: {
        std::vector<float> white(idx(n));
        std::vector<float> pink(idx(n));
        Pink p;
        for (std::int64_t i = 0; i < n; ++i) {
            const double w = rng.bipolar() * std::sqrt(3.0);
            white[idx(i)] = static_cast<float>(w);
            pink[idx(i)] = static_cast<float>(p.tick(w));
        }
        scale(pink, 1.0 / std::max(1e-9, rms(pink)));
        Biquad hp = highpass(250.0, 0.7, rate);
        Biquad lp = lowpass(4000.0 + 12000.0 * color, 0.7, rate);
        for (std::int64_t i = 0; i < n; ++i) {
            y[idx(i)] = static_cast<float>(
                lp.tick(hp.tick(color * white[idx(i)] + (1.0 - color) * pink[idx(i)])));
        }
        break;
    }
    case BedKind::crackle: {
        Pink p;
        Biquad surface_lp = lowpass(3000.0, 0.7, rate);
        const double tick_decay = std::exp(-1.0 / (0.00015 * rate));
        const double pop_decay = std::exp(-1.0 / (0.0015 * rate));
        OnePole tick_lp(1500.0 * (0.5 + color), rate); // the tick's high-pass: itself less this
        OnePole pop_lp(2000.0, rate);
        Biquad hp = highpass(120.0, 0.7, rate);
        Biquad lp = lowpass(5000.0 + 10000.0 * color, 0.7, rate);
        double tick = 0.0;
        double pop = 0.0;
        for (std::int64_t i = 0; i < n; ++i) {
            tick *= tick_decay;
            pop *= pop_decay;
            if (rng.uniform() < 30.0 * density / rate) {
                const double u = rng.uniform();
                tick += (rng.uniform() < 0.5 ? -1.0 : 1.0) * (0.08 + 0.9 * u * u * u * u * u);
            }
            if (rng.uniform() < 0.6 * density / rate) {
                pop += (rng.uniform() < 0.5 ? -1.0 : 1.0) * (0.3 + 0.6 * rng.uniform());
            }
            const double surface = 0.02 * surface_lp.tick(p.tick(rng.bipolar() * std::sqrt(3.0)));
            const double t = tick - tick_lp.tick(tick);
            y[idx(i)] = static_cast<float>(lp.tick(hp.tick(surface + t + 0.6 * pop_lp.tick(pop))));
        }
        break;
    }
    case BedKind::rain: {
        Pink p;
        Biquad hp = highpass(800.0 * (0.6 + 0.8 * color), 0.7, rate);
        Biquad lp = lowpass(6000.0 + 8000.0 * color, 0.7, rate);
        const double f1 = 0.08 + 0.1 * rng.uniform();
        const double f2 = 0.17 + 0.15 * rng.uniform();
        const double ph1 = two_pi * rng.uniform();
        const double ph2 = two_pi * rng.uniform();
        struct Drop {
            double phase = 0.0;
            double hz = 2000.0;
            double tau = 0.003;
            double amp = 0.1;
            double age = 0.0;
        };
        std::vector<Drop> drops;
        drops.reserve(64);
        for (std::int64_t i = 0; i < n; ++i) {
            const double t = static_cast<double>(i) / rate;
            const double swell = 1.0 + 0.12 * std::sin(two_pi * f1 * t + ph1) + 0.08 * std::sin(two_pi * f2 * t + ph2);
            const double wash = 0.5 * lp.tick(hp.tick(p.tick(rng.bipolar() * std::sqrt(3.0)))) * swell;
            if (rng.uniform() < 120.0 * density / rate) {
                const double u = rng.uniform();
                Drop d;
                d.hz = (1500.0 + 4500.0 * rng.uniform()) * (0.7 + 0.6 * color);
                d.tau = 0.001 + 0.005 * rng.uniform();
                d.amp = 0.05 + 0.5 * u * u * u;
                drops.push_back(d);
            }
            double drip = 0.0;
            for (auto& d : drops) {
                // A bubble's pitch rises as it rings.
                d.phase += two_pi * d.hz * (1.0 + 0.3 * d.age / d.tau) / rate;
                drip += d.amp * std::sin(d.phase) * std::exp(-d.age / d.tau);
                d.age += 1.0 / rate;
            }
            std::erase_if(drops, [](const Drop& d) { return d.age > 8.0 * d.tau; });
            y[idx(i)] = static_cast<float>(wash + drip);
        }
        break;
    }
    case BedKind::radio_static: {
        Biquad hp = highpass(300.0, 0.7, rate);
        Biquad lp = lowpass(3500.0 * (0.6 + 0.8 * color), 0.7, rate);
        OnePole gate_lp(1.0 / (two_pi * 0.003), rate);
        Biquad crackle_hp = highpass(2000.0, 0.7, rate);
        const double crackle_decay = std::exp(-1.0 / (0.0002 * rate));
        const double whistle_hz = 900.0 + 2000.0 * rng.uniform();
        const double drift_phase = two_pi * rng.uniform();
        double gate = 0.3 + 0.7 * rng.uniform();
        double crackle = 0.0;
        double whistle = 0.0;
        for (std::int64_t i = 0; i < n; ++i) {
            const double t = static_cast<double>(i) / rate;
            if (rng.uniform() < 6.0 * density / rate) {
                gate = rng.uniform() < 0.5 ? 0.15 + 0.25 * rng.uniform() : 0.6 + 0.4 * rng.uniform();
            }
            crackle *= crackle_decay;
            if (rng.uniform() < 40.0 * density / rate) {
                crackle += (rng.uniform() < 0.5 ? -1.0 : 1.0) * (0.2 + 0.8 * rng.uniform());
            }
            whistle += two_pi * (whistle_hz + 30.0 * std::sin(two_pi * 0.07 * t + drift_phase)) / rate;
            const double band = lp.tick(hp.tick(rng.bipolar()));
            y[idx(i)] = static_cast<float>(band * gate_lp.tick(gate) + 0.5 * crackle_hp.tick(crackle) +
                                           0.03 * std::sin(whistle));
        }
        break;
    }
    }
    return y;
}

} // namespace

Audio synth_bed(const BedSettings& s, double rate)
{
    std::vector<float> a = bed_channel(s, rate, mix_seed(s.seed, 1));
    std::vector<float> b = bed_channel(s, rate, mix_seed(s.seed, 2));
    const double w = std::clamp(s.width, 0.0, 1.0);
    const double keep = std::sqrt(1.0 - w * w);
    for (std::size_t i = 0; i < b.size(); ++i) {
        b[i] = static_cast<float>(keep * a[i] + w * b[i]);
    }
    Audio out;
    out.rate = rate;
    out.channels.push_back(std::move(a));
    out.channels.push_back(std::move(b));
    normalize(out, 0.9);
    return out;
}

LoopedAudio make_loopable(const Audio& a, std::int64_t length, std::int64_t blend, std::int64_t pre)
{
    if (length <= 0 || blend < 0 || pre < 0 || pre > length || blend > length || a.frames() < length + blend) {
        throw std::invalid_argument("make_loopable: needs length + blend frames, blend and pre within the length");
    }
    LoopedAudio out;
    out.audio.rate = a.rate;
    for (const auto& x : a.channels) {
        std::vector<float> cycle(x.begin(), x.begin() + length);
        for (std::int64_t i = 0; i < blend; ++i) {
            const double t = (static_cast<double>(i) + 0.5) / static_cast<double>(blend);
            cycle[idx(i)] = static_cast<float>(x[idx(i)] * std::sin(0.5 * pi * t) +
                                               x[idx(length + i)] * std::cos(0.5 * pi * t));
        }
        std::vector<float> y(cycle.end() - pre, cycle.end());
        y.insert(y.end(), cycle.begin(), cycle.end());
        out.audio.channels.push_back(std::move(y));
    }
    out.loop_start = pre;
    out.loop_end = pre + length;
    return out;
}

// ---- the lo-fi chain --------------------------------------------------------------------

bool LofiChain::active() const noexcept
{
    return rate_hz > 0.0 || bits > 0 || drive_db > 0.0 || wow_cents > 0.0 || flutter_cents > 0.0 || lowpass_hz > 0.0 ||
           noise_db > -200.0;
}

std::vector<float> resample(const std::vector<float>& x, double from_rate, double to_rate, double cutoff_hz)
{
    if (x.empty() || from_rate <= 0.0 || to_rate <= 0.0) {
        return {};
    }
    if (cutoff_hz <= 0.0) {
        cutoff_hz = 0.48 * std::min(from_rate, to_rate);
    }
    const double fc = std::min(0.5, cutoff_hz / from_rate); // cycles per input frame
    constexpr double zeros = 16.0;
    const double half = zeros / (2.0 * fc); // input frames each side
    const auto n = static_cast<std::int64_t>(x.size());
    const auto m = static_cast<std::int64_t>(std::floor(static_cast<double>(n - 1) * to_rate / from_rate)) + 1;
    std::vector<float> y(idx(m));
    for (std::int64_t j = 0; j < m; ++j) {
        const double t = static_cast<double>(j) * from_rate / to_rate;
        const auto lo = std::max<std::int64_t>(0, static_cast<std::int64_t>(std::ceil(t - half)));
        const auto hi = std::min<std::int64_t>(n - 1, static_cast<std::int64_t>(std::floor(t + half)));
        double sum = 0.0;
        for (std::int64_t k = lo; k <= hi; ++k) {
            const double d = t - static_cast<double>(k);
            const double u = 2.0 * fc * d;
            const double sinc = std::abs(u) < 1e-12 ? 1.0 : std::sin(pi * u) / (pi * u);
            const double r = d / half;
            const double window = 0.42 + 0.5 * std::cos(pi * r) + 0.08 * std::cos(2.0 * pi * r);
            sum += x[idx(k)] * 2.0 * fc * sinc * window;
        }
        y[idx(j)] = static_cast<float>(sum);
    }
    return y;
}

void apply_lofi(Audio& a, const LofiChain& c)
{
    const double rate = a.rate;
    const std::int64_t n = a.frames();
    if (n == 0 || !c.active()) {
        return;
    }
    const auto quantize = [&](std::vector<float>& x) {
        const int bits = std::clamp(c.bits, 1, 24);
        const double q = std::exp2(1 - bits);
        for (float& v : x) {
            v = static_cast<float>(std::clamp(std::round(v / q) * q, -1.0, 1.0 - q));
        }
    };
    // An old sampler: its filter, its rate and bits, back up, its filter.
    if (c.rate_hz > 0.0 && c.rate_hz < rate) {
        const double filter_hz = c.filter_hz > 0.0 ? c.filter_hz : 0.45 * c.rate_hz;
        for (auto& x : a.channels) {
            Cascade in_filter = butterworth_lowpass(c.filter_order, filter_hz, rate);
            for (float& v : x) {
                v = static_cast<float>(in_filter.tick(v));
            }
            // Picked at the low rate: what the filter let through above its
            // Nyquist aliases, as it did.
            const auto m = static_cast<std::int64_t>(std::floor(static_cast<double>(n - 1) * c.rate_hz / rate)) + 1;
            std::vector<float> low(idx(m));
            for (std::int64_t j = 0; j < m; ++j) {
                low[idx(j)] = static_cast<float>(hermite(x, static_cast<double>(j) * rate / c.rate_hz));
            }
            if (c.bits > 0) {
                quantize(low);
            }
            std::vector<float> up;
            if (c.hold) {
                up.resize(idx(n));
                for (std::int64_t i = 0; i < n; ++i) {
                    up[idx(i)] = low[idx(std::min<std::int64_t>(
                        m - 1, static_cast<std::int64_t>(std::floor(static_cast<double>(i) * c.rate_hz / rate))))];
                }
            } else {
                up = resample(low, c.rate_hz, rate);
                const float last = up.empty() ? 0.0f : up.back();
                up.resize(idx(n), last);
            }
            Cascade out_filter = butterworth_lowpass(c.filter_order, filter_hz, rate);
            for (float& v : up) {
                v = static_cast<float>(out_filter.tick(v));
            }
            x = std::move(up);
        }
    } else if (c.bits > 0) {
        for (auto& x : a.channels) {
            quantize(x);
        }
    }
    // Tape: saturation (a full-scale input stays at full scale; the curve's
    // asymmetry's DC taken out).
    if (c.drive_db > 0.0) {
        const double g = gain_of_db(c.drive_db);
        constexpr double bias = 0.15;
        const double tb = std::tanh(bias);
        const double norm = std::max(std::tanh(g + bias) - tb, tb - std::tanh(-g + bias));
        const float before = peak(a);
        for (auto& x : a.channels) {
            DcBlock dc(rate);
            for (float& v : x) {
                v = static_cast<float>(dc.tick((std::tanh(g * v + bias) - tb) / norm));
            }
        }
        // Without its DC the curve's output can peak past its input: never
        // louder than it was.
        if (const float after = peak(a); after > before && after > 0.0f) {
            apply_gain(a, static_cast<double>(before) / after);
        }
    }
    // Wow and flutter: one modulated delay for every channel, centred (no
    // latency), starting at 0 (the onset where it was).
    if (c.wow_cents > 0.0 || c.flutter_cents > 0.0) {
        Rng rng(mix_seed(c.seed, 3));
        const double wow_hz = std::max(0.01, c.wow_hz);
        const double flutter_hz = std::max(0.01, c.flutter_hz);
        const double wow_frames = (std::exp2(c.wow_cents / 1200.0) - 1.0) / (two_pi * wow_hz) * rate;
        const double flutter_frames = (std::exp2(c.flutter_cents / 1200.0) - 1.0) / (two_pi * flutter_hz) * rate;
        const double wow_phase = two_pi * rng.uniform();
        const double flutter_phase = two_pi * rng.uniform();
        OnePole drift(2.0, rate);
        const double drift_norm = 1.0 / std::sqrt(drift.a / (2.0 - drift.a));
        std::vector<double> m(idx(n));
        for (std::int64_t i = 0; i < n; ++i) {
            const double t = static_cast<double>(i) / rate;
            const double d = std::clamp(drift.tick(rng.normal()) * drift_norm, -2.0, 2.0);
            m[idx(i)] = wow_frames * (std::sin(two_pi * wow_hz * t + wow_phase) - std::sin(wow_phase)) +
                        flutter_frames * (1.0 + 0.3 * d) *
                            (std::sin(two_pi * flutter_hz * t + flutter_phase) - std::sin(flutter_phase));
        }
        for (auto& x : a.channels) {
            std::vector<float> out(idx(n));
            for (std::int64_t i = 0; i < n; ++i) {
                out[idx(i)] = static_cast<float>(
                    hermite(x, std::clamp(static_cast<double>(i) - m[idx(i)], 0.0, static_cast<double>(n - 1))));
            }
            x = std::move(out);
        }
    }
    if (c.lowpass_hz > 0.0) {
        for (auto& x : a.channels) {
            Biquad lp = lowpass(c.lowpass_hz, std::sqrt(0.5), rate);
            for (float& v : x) {
                v = static_cast<float>(lp.tick(v));
            }
        }
    }
    if (c.noise_db > -200.0) {
        const double color = std::clamp(c.noise_color, 0.0, 1.0);
        for (std::size_t ch = 0; ch < a.channels.size(); ++ch) {
            Rng rng(mix_seed(c.seed, 10 + ch));
            Pink p;
            std::vector<float> white(idx(n));
            std::vector<float> pink(idx(n));
            for (std::int64_t i = 0; i < n; ++i) {
                const double w = rng.bipolar() * std::sqrt(3.0);
                white[idx(i)] = static_cast<float>(w);
                pink[idx(i)] = static_cast<float>(p.tick(w));
            }
            scale(pink, 1.0 / std::max(1e-9, rms(pink)));
            std::vector<float> noise(idx(n));
            for (std::int64_t i = 0; i < n; ++i) {
                noise[idx(i)] = static_cast<float>((1.0 - color) * white[idx(i)] + color * pink[idx(i)]);
            }
            scale(noise, gain_of_db(c.noise_db) / std::max(1e-9, rms(noise)));
            auto& x = a.channels[ch];
            for (std::int64_t i = 0; i < n; ++i) {
                x[idx(i)] += noise[idx(i)];
            }
        }
    }
}

} // namespace pun::instruments
