// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Time-preserving pitch shifting (ADR 0024, 0027, issue #9): Signalsmith
// Stretch (with the upstream fixes for its issues #31-#33, see
// cmake/patches/) used for pitch only. Two uses:
// - render_pitch_shifted(): a whole sample at once, off the audio thread, at
//   full quality, for the pitch cache (pitch_cache.hpp);
// - PitchShifter: a real-time shifter for one voice, for the few live
//   shifters that play keys not cached yet (voice_pool.hpp).
//
// The library is an implementation detail (pitch_shifter.cpp); this header
// keeps it out of the engine's public includes.
//
// Live latency. A phase-vocoder shifter analyses a block of input centred on
// the sample it outputs, so it needs input ahead of the output ("input
// latency", half a block) and its overlap-add needs another half block
// before a full-level output ("output latency"). A voice plays a sample
// that is already in memory, so start() hands the shifter the first
// input_latency() frames at once: the input latency costs nothing. What
// remains is output_latency(): a live-shifted note sounds that many frames
// after its note on. Cached keys have no latency at all.
//
// Threads: configure() and render_pitch_shifted() off the audio thread
// (they allocate); start() and process() on the audio thread (real-time
// safe: no allocation, no locks).

#include <pun/engine/sample.hpp>

#include <cstdint>
#include <functional>
#include <memory>

namespace pun::engine {

struct PitchShifterSettings {
    // STFT block (window) and interval (hop) at 48 kHz, scaled with the
    // sample rate. Shorter blocks: less latency, coarser low notes.
    std::uint32_t block_frames_48k = 1024;
    std::uint32_t interval_frames_48k = 256;
    // Spread each spectrum's work over the following interval instead of
    // doing it in the frame it falls due: smaller worst-case blocks, one
    // interval more latency.
    bool split_computation = true;
    // Compute the overlap-add pre-roll in start(), so the shifted sound
    // begins at the note on (no latency at all) at the price of several
    // spectra computed in the note on's block.
    bool pre_roll = false;
};

// Settings for whole-sample renders (the pitch cache): no real-time limit,
// so the library's default preset (block 0.12 s, interval 0.03 s), at the
// sample's own rate.
struct PitchRenderSettings {
    double block_seconds = 0.12;
    double interval_seconds = 0.03;
    long seed = 1; // the library's phase randomisation, so renders repeat
    // Frames processed between checks of `cancelled`.
    std::uint32_t chunk_frames = 8192;
};

// Off the audio thread. Returns `source` shifted by `semitones`, with the
// same sample rate, channels and number of frames (the duration is kept;
// the shifted tail past the end is cut), aligned so frame 0 of the copy is
// frame 0 of the source (no latency). Returns nullptr if `cancelled`
// (checked between chunks) returns true.
[[nodiscard]] std::shared_ptr<const Sample> render_pitch_shifted(const Sample& source, double semitones,
                                                                 const PitchRenderSettings& settings = {},
                                                                 const std::function<bool()>& cancelled = {});

class PitchShifter {
public:
    PitchShifter();
    ~PitchShifter();
    PitchShifter(PitchShifter&&) noexcept;
    PitchShifter& operator=(PitchShifter&&) noexcept;
    PitchShifter(const PitchShifter&) = delete;
    PitchShifter& operator=(const PitchShifter&) = delete;

    // Control thread. Allocates for `channels` (1 or 2) at `sample_rate`.
    // `seed`: the library's phase randomisation, so renders repeat.
    void configure(std::uint32_t channels, double sample_rate, const PitchShifterSettings& settings,
                   long seed = 1);

    [[nodiscard]] bool configured() const noexcept;
    [[nodiscard]] std::uint32_t channels() const noexcept { return channels_; }

    // Frames of input start() takes; the voice feeds them from the start of
    // its sample (input_latency(), plus output_latency() with pre_roll).
    [[nodiscard]] std::uint32_t start_frames() const noexcept { return start_frames_; }
    [[nodiscard]] std::uint32_t input_latency() const noexcept { return input_latency_; }
    // Frames between a note on and the shifted sound (after start()); 0
    // with pre_roll. The shifter's own latency is input_latency() plus
    // the library's output latency.
    [[nodiscard]] std::uint32_t output_latency() const noexcept { return output_latency_; }
    [[nodiscard]] std::uint32_t library_output_latency() const noexcept { return library_output_latency_; }
    [[nodiscard]] std::uint32_t block_frames() const noexcept { return block_frames_; }
    [[nodiscard]] std::uint32_t interval_frames() const noexcept { return interval_frames_; }

    // Audio thread. Clears the shifter, sets the shift and takes the first
    // input_latency() frames of input (`input[c]`, one array per channel).
    // No spectra are computed here.
    void start(double semitones, const float* const* input) noexcept;

    // Audio thread. Takes `frames` more frames of input and writes `frames`
    // frames of output (one array per channel).
    void process(const float* const* input, float* const* output, std::uint32_t frames) noexcept;

    // GLIDE (ADR 0205). Audio thread: a new shift for the spectra computed
    // from here on.
    void set_shift(double semitones) noexcept;
    // Frames of input start_aligned() takes: input_latency() plus the
    // library's output latency.
    [[nodiscard]] std::uint32_t aligned_frames() const noexcept { return input_latency_ + library_output_latency_; }
    // Audio thread: clears the shifter, sets the shift and takes
    // aligned_frames() of input, so the next process() output is aligned
    // with input[0]: a voice already sounding goes on through the shifter
    // with no gap. `dry` (block_frames() frames per channel) is what the
    // voice plays from here on as it is: the output starts as `dry` and
    // crossfades into the shifted input over the next spectra (about
    // block_frames(); issue #213). No spectra are computed here: no more
    // work than start().
    void start_aligned(double semitones, const float* const* input, const float* const* dry) noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::uint32_t channels_ = 0;
    std::uint32_t start_frames_ = 0;
    std::uint32_t input_latency_ = 0;
    std::uint32_t library_output_latency_ = 0;
    std::uint32_t output_latency_ = 0;
    std::uint32_t block_frames_ = 0;
    std::uint32_t interval_frames_ = 0;
};

} // namespace pun::engine
