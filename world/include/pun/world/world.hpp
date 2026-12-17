// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// WORLD (M. Morise's vocoder, Modified BSD) for MODE WORLD (issue #419, ADR
// 0433): a speech render analysed into its pitch, spectral envelope and
// aperiodicity, and a voice that makes it again at any pitch line and any
// speed through it.
//
//   analyse()   off the audio thread: DIO + StoneMask or Harvest (pitch),
//               CheapTrick (envelope), D4C (aperiodicity).
//   prepare()   off the audio thread: each frame's minimum-phase spectra, so
//               that a pulse costs two FFTs instead of seven.
//   Voice       one sounding note. Its constructor allocates; start() and
//               render() don't, take no lock and do no I/O (ADR 0003).
//
// The voice follows WORLD's own synthesis (synthesis.cpp): one pulse per
// period of the wanted pitch (500 Hz noise pulses where the speech is
// unvoiced), each the frame's periodic response plus its filtered noise,
// overlap-added. Where it departs: the frames' minimum-phase spectra are
// computed once and interpolated (WORLD interpolates the envelope and
// computes them per pulse); a pulse's noise is one period of the pitch asked
// for, not the distance to the next pulse; the DC is taken out by a high-pass
// on the output instead of per pulse; and a pulse sounds from `lead` samples
// before its time, so the voice is `lead` samples late.

#include <complex>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace pun::world {

enum class PitchMethod : std::uint8_t {
    dio,     // DIO + StoneMask: fast
    harvest, // Harvest: slower, fewer voicing errors
};

struct AnalysisOptions {
    double frame_period_ms = 5.0;
    PitchMethod pitch = PitchMethod::dio;
    double f0_floor = 71.0; // Hz; also sets CheapTrick's FFT size
    double f0_ceil = 800.0; // Hz
    // Sample ranges [first, second) to be sung voiced (the vowels): where the
    // pitch tracker found none inside one (a creaky or breathy vowel), the F0
    // is filled in from the voiced frames around it, or the median of the
    // whole, before the envelope and aperiodicity are analysed; and where D4C
    // calls a frame inside one unvoiced (all aperiodic), it takes the
    // aperiodicity of the nearest frame there that it called voiced. A frame
    // there mostly aperiodic (a vowel said without voice, issue #432) takes a
    // voiced frame's aperiodicity, and its envelope too where its own is thin:
    // the nearest of the vowel's own voiced frames, or of the vowels beside
    // it (world.cpp, voice_devoiced()).
    std::vector<std::pair<std::size_t, std::size_t>> voiced_spans;
};

// A mono signal analysed. Per frame: F0 in Hz (0 where unvoiced), and over
// fft_size / 2 + 1 bins the spectral envelope (power) and the aperiodicity
// (0..1).
struct Analysis {
    double sample_rate = 0.0;
    double frame_period_ms = 5.0;
    int fft_size = 0;
    std::vector<double> f0;
    std::vector<float> envelope;     // frames * bins
    std::vector<float> aperiodicity; // frames * bins

    [[nodiscard]] int bins() const noexcept { return fft_size / 2 + 1; }
    [[nodiscard]] std::size_t frames() const noexcept { return f0.size(); }
    [[nodiscard]] std::size_t bytes() const noexcept
    {
        return f0.size() * sizeof(double) + (envelope.size() + aperiodicity.size()) * sizeof(float);
    }
};

// Analyses `frames` samples at `sample_rate`. Not for the audio thread.
Analysis analyse(const float* audio, std::size_t frames, double sample_rate, const AnalysisOptions& options = {});

// The pitch alone, as analyse() tracks it before filling the voiced spans
// (which it ignores): F0 in Hz per frame, 0 where unvoiced. A voice's
// speaking pitch (issue #407) is measured with it. Not for the audio thread.
std::vector<double> track_pitch(const float* audio, std::size_t frames, double sample_rate,
                                const AnalysisOptions& options = {});

// WORLD's own offline synthesis of `analysis` with its F0 replaced by `f0`
// (one value per analysis frame, 0 = unvoiced): `out_frames` samples. The
// reference the Voice is measured against. Not for the audio thread.
std::vector<float> synthesise(const Analysis& analysis, const std::vector<double>& f0, std::size_t out_frames);

// The analysis made ready for a Voice: per frame, whether it is voiced and
// the minimum-phase spectra of its periodic and aperiodic parts.
struct VoiceData {
    double sample_rate = 0.0;
    double frame_period_ms = 5.0;
    int fft_size = 0;
    std::vector<std::uint8_t> voiced;                // frames
    std::vector<std::complex<float>> periodic;  // frames * bins (zero where unvoiced)
    std::vector<std::complex<float>> aperiodic; // frames * bins

    [[nodiscard]] int bins() const noexcept { return fft_size / 2 + 1; }
    [[nodiscard]] std::size_t frames() const noexcept { return voiced.size(); }
    [[nodiscard]] std::size_t bytes() const noexcept
    {
        return voiced.size() + (periodic.size() + aperiodic.size()) * sizeof(std::complex<float>);
    }
};

// Not for the audio thread.
std::shared_ptr<const VoiceData> prepare(const Analysis& analysis);

class Voice {
public:
    // Allocates for VoiceData of up to `max_fft_size`.
    explicit Voice(int max_fft_size);
    ~Voice();
    Voice(const Voice&) = delete;
    Voice& operator=(const Voice&) = delete;

    // How many samples late the voice sounds.
    static constexpr int lead = 32;

    // Starts again, silent, on `data` (kept by the caller while it plays;
    // nullptr renders silence). `seed` seeds the noise.
    void start(const VoiceData* data, std::uint64_t seed) noexcept;

    // Adds `frames` samples at the data's sample rate to `out`. Across the
    // block, the read position (in analysis frames, fractional) goes linearly
    // from `position_from` to `position_to` and the pitch from `f0_from` to
    // `f0_to` (Hz).
    void render(float* out, int frames, double position_from, double position_to, double f0_from,
                double f0_to) noexcept;

    // Pulses made since start() (for the measures).
    [[nodiscard]] std::uint64_t pulses() const noexcept;

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace pun::world
