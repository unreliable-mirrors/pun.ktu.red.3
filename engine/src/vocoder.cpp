// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/vocoder.hpp>

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define PUN_VOCODER_SSE2 1
#endif

namespace pun::engine {

namespace {

constexpr float quietest = 1.0e-4f;   // a carrier this far under its loudest isn't made up for
constexpr float silence = 1.0e-12f;   // a carrier that hasn't begun (its power)
constexpr float least_makeup = 0.25f; // of the power: -6 dB
constexpr float most_makeup = 16.0f;  // +12 dB

// Four bands at once (SSE2 where there is one, else four floats).
struct Four {
#ifdef PUN_VOCODER_SSE2
    __m128 v;
    static Four load(const float* p) noexcept { return {_mm_loadu_ps(p)}; }
    static Four all(float x) noexcept { return {_mm_set1_ps(x)}; }
    void store(float* p) const noexcept { _mm_storeu_ps(p, v); }
    friend Four operator+(Four a, Four b) noexcept { return {_mm_add_ps(a.v, b.v)}; }
    friend Four operator-(Four a, Four b) noexcept { return {_mm_sub_ps(a.v, b.v)}; }
    friend Four operator*(Four a, Four b) noexcept { return {_mm_mul_ps(a.v, b.v)}; }
#else
    float v[4];
    static Four load(const float* p) noexcept { return {{p[0], p[1], p[2], p[3]}}; }
    static Four all(float x) noexcept { return {{x, x, x, x}}; }
    void store(float* p) const noexcept { std::copy(v, v + 4, p); }
    friend Four operator+(Four a, Four b) noexcept
    {
        return {{a.v[0] + b.v[0], a.v[1] + b.v[1], a.v[2] + b.v[2], a.v[3] + b.v[3]}};
    }
    friend Four operator-(Four a, Four b) noexcept
    {
        return {{a.v[0] - b.v[0], a.v[1] - b.v[1], a.v[2] - b.v[2], a.v[3] - b.v[3]}};
    }
    friend Four operator*(Four a, Four b) noexcept
    {
        return {{a.v[0] * b.v[0], a.v[1] * b.v[1], a.v[2] * b.v[2], a.v[3] * b.v[3]}};
    }
#endif
};

} // namespace

VocoderBank VocoderBank::make(double rate) noexcept
{
    VocoderBank b;
    const double top = std::min(highest_hz, 0.42 * rate);
    b.low = SpeechBands::scale_of(lowest_hz);
    b.high = SpeechBands::scale_of(top);
    for (std::size_t i = 0; i <= count; ++i) {
        b.hz[i] = SpeechBands::hz_of(b.low + (b.high - b.low) * static_cast<double>(i) / static_cast<double>(count));
    }
    for (std::size_t i = 0; i < count; ++i) {
        const double width = b.hz[i + 1] - b.hz[i];
        const double middle = std::sqrt(b.hz[i + 1] * b.hz[i]);
        // Two alike in series: each 1.5 dB down at the edges.
        const double g = std::tan(std::numbers::pi * middle / rate);
        const double k = width / (middle * std::sqrt(std::numbers::sqrt2 - 1.0));
        b.back[i] = static_cast<float>(g + k);
        b.in[i] = static_cast<float>(g / (1.0 + g * (g + k)));
        b.up[i] = static_cast<float>(2.0 * g);
        b.k2[i] = static_cast<float>(k * k);
        // Most carriers fall with the frequency: evened out round f^-2.
        b.tilt[i] = static_cast<float>(middle * middle / width);
    }
    float sum[count] = {};
    for (std::size_t i = 0; i < count; ++i) {
        for (std::size_t j = 0; j < count; ++j) {
            sum[i] += std::pow(spread, std::abs(static_cast<float>(i) - static_cast<float>(j)));
        }
        b.norm[i] = 1.0f / sum[i];
    }
    const auto per_control = [rate](double seconds) {
        return static_cast<float>(1.0 - std::exp(-static_cast<double>(Vocoder::control_frames) / (seconds * rate)));
    };
    b.glide = per_control(0.010);
    b.slower = per_control(0.030);
    b.faster = per_control(0.010);
    return b;
}

void Vocoder::process(const VocoderBank& bank, const float* carrier, const float* fade, const float* plain, float* out,
                      std::uint32_t frames) noexcept
{
    // Band by band through the frames (two fours at a time): the states stay
    // in registers. `still`: a carrier that stops leaves no denormal numbers.
    const Four still = Four::all(1.0e-18f);
    alignas(32) float sums[control_frames * 4] = {};
    struct Lane {
        Four back, in, up, s, t, s2, t2, gain, gain_step, heard;
        Lane(const VocoderBank& f, const Vocoder& v, std::size_t b) noexcept
            : back(Four::load(f.back + b)), in(Four::load(f.in + b)), up(Four::load(f.up + b)),
              s(Four::load(v.s1_ + b)), t(Four::load(v.t1_ + b)), s2(Four::load(v.s2_ + b)), t2(Four::load(v.t2_ + b)),
              gain(Four::load(v.gain_ + b)), gain_step(Four::load(v.gain_step_ + b)), heard(Four::load(v.heard_ + b))
        {
        }
        void store(Vocoder& v, std::size_t b) const noexcept
        {
            s.store(v.s1_ + b);
            t.store(v.t1_ + b);
            s2.store(v.s2_ + b);
            t2.store(v.t2_ + b);
            gain.store(v.gain_ + b);
            heard.store(v.heard_ + b);
        }
        Four next(Four x, Four quiet) noexcept
        {
            const Four d = (x - t - back * s) * in;
            const Four y = s + d;
            s = y + d;
            t = t + up * y;
            const Four e = (y + quiet - t2 - back * s2) * in;
            const Four z = s2 + e;
            s2 = z + e;
            t2 = t2 + up * z;
            heard = heard + z * z;
            gain = gain + gain_step;
            return z * gain;
        }
    };
    for (std::size_t b = 0; b < n_; b += 8) {
        Lane p(bank, *this, b);
        Lane q(bank, *this, b + 4);
        for (std::uint32_t i = 0; i < frames; ++i) {
            const Four x = Four::all(carrier[i]) + still;
            (Four::load(sums + i * 4) + (p.next(x, still) + q.next(x, still))).store(sums + i * 4);
        }
        p.store(*this, b);
        q.store(*this, b + 4);
    }
    for (std::uint32_t i = 0; i < frames; ++i) {
        const float* s = sums + i * 4;
        tone_ += tone_step_;
        plain_ += plain_step_;
        out[i] = ((s[0] + s[1]) + (s[2] + s[3])) * fade[i] * tone_ + plain[i] * plain_;
    }
}

// Each edge of a band, between which edges of the channels it lies; and where
// those are in the speech, SHIFT taken off.
void Vocoder::map(const VocoderBank& bank) noexcept
{
    const double width = (bank.high - bank.low) / bands_;
    const auto channels = static_cast<std::size_t>(std::ceil(bands_ - 1.0e-6));
    const double up = std::exp2(shift_ / 12.0);
    double hz[n_ + 1] = {};
    for (std::size_t c = 0; c <= channels; ++c) {
        hz[c] = c == channels ? bank.hz[n_] : SpeechBands::hz_of(bank.low + width * static_cast<double>(c));
        edge_at_[c] = static_cast<float>(
            std::clamp((SpeechBands::scale_of(hz[c] / up) - SpeechBands::lowest) / SpeechBands::width, 0.0,
                       static_cast<double>(SpeechBands::count)));
    }
    std::size_t c = 0;
    for (std::size_t b = 0; b <= n_; ++b) {
        while (c + 1 < channels && bank.hz[b] >= hz[c + 1]) {
            ++c;
        }
        channel_[b] = static_cast<std::uint8_t>(c);
        way_[b] = static_cast<float>(std::clamp((bank.hz[b] - hz[c]) / std::max(hz[c + 1] - hz[c], 1.0e-9), 0.0, 1.0));
    }
    mapped_bands_ = bands_;
    mapped_shift_ = shift_;
}

void Vocoder::control(const VocoderBank& bank, const SpeechReader& speech, double step, const SpeechControls& c) noexcept
{
    // The settings, gliding.
    const double to_bands = static_cast<double>(std::clamp(c.bands, SpeechControls::min_bands, SpeechControls::max_bands));
    const auto glide = [&](double& now, double to, double there) {
        now = !started_ || std::abs(to - now) < there ? to : now + (to - now) * static_cast<double>(bank.glide);
    };
    glide(bands_, to_bands, 0.005);
    glide(shift_, c.shift, 0.001);
    glide(blend_, c.blend, 0.0005);
    if (bands_ != mapped_bands_ || shift_ != mapped_shift_) {
        map(bank);
    }

    // The carrier's level in each band since the last time.
    if (started_) {
        float most = 0.0f;
        for (std::size_t b = 0; b < n_; ++b) {
            heard_[b] *= bank.k2[b] * bank.k2[b] / static_cast<float>(control_frames);
            most = std::max(most, heard_[b]);
        }
        if (measured_ > 0 || most > silence) {
            ++measured_;
            const float first = 1.0f / static_cast<float>(measured_); // at first the mean so far
            const float up = std::max(first, bank.faster);
            const float down = std::max(first, bank.slower);
            for (std::size_t b = 0; b < n_; ++b) {
                const float d = heard_[b] - level_[b];
                level_[b] = std::max(level_[b] + d * (d > 0.0f ? up : down), heard_[b] * 0.25f);
            }
        }
    }
    std::fill(std::begin(heard_), std::end(heard_), 0.0f);

    // What the speech wants of each band at the next control.
    SpeechReader::Place places[SpeechReader::max_places];
    const std::uint32_t count = speech.places(control_frames, step, places);
    float power[SpeechBands::count] = {};
    float hiss = 0.0f;
    for (std::uint32_t i = 0; i < count; ++i) {
        speech.bands().add(places[i].at, places[i].gain, power, hiss);
    }
    float sum[SpeechBands::count + 2];
    sum[0] = 0.0f;
    for (std::size_t b = 0; b < SpeechBands::count; ++b) {
        sum[b + 1] = sum[b] + power[b];
    }
    sum[SpeechBands::count + 1] = sum[SpeechBands::count];
    float edge[n_ + 1]; // up to each channel's edge
    for (std::size_t i = 0; i <= n_; ++i) {
        const auto at = static_cast<std::size_t>(edge_at_[i]);
        edge[i] = sum[at] + (edge_at_[i] - static_cast<float>(at)) * (sum[at + 1] - sum[at]);
    }
    float wanted[n_];
    const auto up_to = [&](std::size_t b) {
        const std::size_t at = channel_[b];
        return edge[at] + way_[b] * (edge[at + 1 <= n_ ? at + 1 : n_] - edge[at]);
    };
    float from = up_to(0);
    for (std::size_t b = 0; b < n_; ++b) {
        const float to = up_to(b + 1);
        wanted[b] = std::max(to - from, 0.0f);
        from = to;
    }

    // The carrier evened out, and the level made up for.
    float density[n_];
    float even[n_];
    for (std::size_t b = 0; b < n_; ++b) {
        density[b] = level_[b] * bank.tilt[b];
    }
    float run = 0.0f;
    for (std::size_t b = 0; b < n_; ++b) {
        run = run * VocoderBank::spread + density[b];
        even[b] = run;
    }
    run = 0.0f;
    for (std::size_t b = n_; b-- > 0;) {
        even[b] = (even[b] + run) * bank.norm[b];
        run = (run + density[b]) * VocoderBank::spread;
        loudest_ = std::max(loudest_, even[b]);
    }
    const bool carries = measured_ > 0 && loudest_ > 0.0f;
    const float floor = loudest_ * quietest;
    float all = 0.0f;
    float got = 0.0f;
    for (std::size_t b = 0; b < n_; ++b) {
        even[b] = std::max(even[b], floor);
        all += wanted[b];
        got += carries ? wanted[b] * density[b] / even[b] : 0.0f;
    }
    const float makeup = got * most_makeup > all ? std::max(all / got, least_makeup) : most_makeup;
    constexpr float over = 1.0f / static_cast<float>(control_frames);
    for (std::size_t b = 0; b < n_; ++b) {
        const float g = carries ? bank.k2[b] * std::sqrt(wanted[b] * makeup * bank.tilt[b] / even[b]) : 0.0f;
        gain_step_[b] = ((b % 2 == 0 ? g : -g) - gain_[b]) * over;
    }

    // BLEND, and the hisses.
    const double angle = blend_ * std::numbers::pi * 0.5;
    const float vocoded = blend_ >= 1.0 ? 0.0f : static_cast<float>(std::cos(angle));
    const float voice = blend_ >= 1.0 ? 1.0f : static_cast<float>(std::sin(angle));
    hiss = std::clamp(hiss, 0.0f, 1.0f);
    const float tone = vocoded * (1.0f - hiss);
    const float plain = voice + (1.0f - voice) * hiss;
    if (!started_) {
        started_ = true;
        tone_ = tone;
        plain_ = plain;
    }
    tone_step_ = (tone - tone_) * over;
    plain_step_ = (plain - plain_) * over;
    if (plain == 0.0f && std::abs(plain_) < 1.0e-6f) { // there: no plain speech to read
        plain_ = plain_step_ = 0.0f;
    }
}

} // namespace pun::engine
