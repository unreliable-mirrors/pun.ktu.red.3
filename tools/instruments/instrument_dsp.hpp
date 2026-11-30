// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The instruments pack builder's sample processing (issue #247, ADR 0285,
// 0289): plain C++, no JUCE and no engine, so the fast tests check it on
// synthetic audio without the CC0 sources.
//
// - Trimming: the onset (the first frame above a level under the peak, less
//   a little pre-roll) and the tail (where the sound has decayed below
//   -60 dB of its peak), then an optional longest length with a fade-out.
// - Loops for sustained sounds: the loop whose seam matches best, found by
//   cross-correlating the X-Fade window before the loop's end with every
//   window before a candidate start (the engine's seam crossfades
//   [end - X, end) into [start - X, start), loop.hpp), in a steady region
//   found from the sound's short-term level.
// - Levels: BS.1770 K-weighted momentary loudness (400 ms windows), the
//   loudest window's, and the peak; how much the stereo side holds against
//   the mid (for choosing mono).
// - Checks on a render: a click score (the second difference's energy in
//   short windows, the worst over the median), a level ripple, and a fine
//   pitch near an expected frequency.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace pun::instruments {

// Audio as the builder handles it: one array per channel (1 or 2), equal
// lengths, at `rate`.
struct Audio {
    double rate = 44100.0;
    std::vector<std::vector<float>> channels;

    [[nodiscard]] std::int64_t frames() const noexcept
    {
        return channels.empty() ? 0 : static_cast<std::int64_t>(channels.front().size());
    }
    [[nodiscard]] std::size_t channel_count() const noexcept { return channels.size(); }
    [[nodiscard]] std::uint64_t float_bytes() const noexcept
    {
        return static_cast<std::uint64_t>(frames()) * channel_count() * sizeof(float);
    }
};

[[nodiscard]] double db_of_gain(double gain) noexcept;   // 20 log10, -300 for 0
[[nodiscard]] double gain_of_db(double db) noexcept;

// The largest |sample| of any channel.
[[nodiscard]] float peak(const Audio& a) noexcept;
// The same over [from, to) frames.
[[nodiscard]] float peak(const Audio& a, std::int64_t from, std::int64_t to) noexcept;

// Every sample times `gain`.
void apply_gain(Audio& a, double gain) noexcept;

// (L + R) / 2; a mono sound as it is.
[[nodiscard]] Audio to_mono(const Audio& a);

// A spaced pair to mono without its comb filter: R read lag frames later
// (or earlier) so it lines up with L, the lag (within +-max_lag_ms) where the
// two correlate best over the loudest second, then (L + R) / 2. A note whose
// fundamental reaches the mics half a period apart would otherwise cancel in
// a plain sum. lag and the correlation there are given back.
struct MonoAlignment {
    std::int64_t lag = 0;      // R's frame i + lag goes with L's frame i
    double correlation = 1.0;  // L against R at that lag
    double plain_correlation = 1.0; // at lag 0
};
[[nodiscard]] Audio to_mono_aligned(const Audio& a, double max_lag_ms, MonoAlignment* alignment = nullptr);

// The side's energy against the mid's, dB ((L-R)/2 against (L+R)/2): very
// negative for a sound that is nearly mono. -300 for a mono sound.
[[nodiscard]] double side_to_mid_db(const Audio& a) noexcept;

// Frames [from, to) of `a` (clamped).
[[nodiscard]] Audio cut(const Audio& a, std::int64_t from, std::int64_t to);

// A raised-cosine fade over the first / last `frames` frames.
void fade_in(Audio& a, std::int64_t frames) noexcept;
void fade_out(Audio& a, std::int64_t frames) noexcept;

// ---- trimming ------------------------------------------------------------

struct TrimSettings {
    double head_db = -40.0;   // the onset: the first frame this far under the peak
    double pre_ms = 3.0;      // kept before the onset
    double tail_db = -60.0;   // the tail: cut where the sound stays under this (below the peak)
    double window_ms = 10.0;  // the tail's level is the peak over windows this long
    double fade_ms = 20.0;    // the fade-out at the cut (and at max_seconds)
    double max_seconds = 0.0; // > 0: no longer than this from the onset, faded out
};

struct TrimResult {
    std::int64_t start = 0; // the onset less the pre-roll
    std::int64_t end = 0;   // one past the last frame kept
    bool tail_cut = false;  // the -60 dB point came before the file's end
    bool capped = false;    // max_seconds cut it shorter than the tail did
};

// Where to cut; the sound itself isn't changed. A silent sound keeps its
// whole length.
[[nodiscard]] TrimResult find_trim(const Audio& a, const TrimSettings& s);

// find_trim's cut applied: the frames kept, a fade-in of 1 ms when the
// head was cut, and the fade-out.
[[nodiscard]] Audio trim(const Audio& a, const TrimSettings& s, TrimResult* result = nullptr);

// ---- levels --------------------------------------------------------------

// BS.1770's K-weighting (a high shelf of +4 dB above ~1.7 kHz and a
// high-pass at ~38 Hz) applied to each channel.
[[nodiscard]] Audio k_weighted(const Audio& a);

// The loudest momentary loudness (BS.1770: K-weighted, 400 ms windows
// summed over the channels, -0.691 dB), in LUFS, over [from, to) frames
// (to < 0: the end), hopping 100 ms. A sound shorter than a window is one
// window. -300 for silence.
[[nodiscard]] double loudest_momentary_lufs(const Audio& a, std::int64_t from = 0, std::int64_t to = -1);

// ---- loops ---------------------------------------------------------------

// The steady part of a sustained sound: after the attack, before the
// release, where the short-term level (50 ms) is within `tolerance_db` of
// the median of the loud part. Empty (start == end) when there is none.
struct Region {
    std::int64_t start = 0;
    std::int64_t end = 0;
    [[nodiscard]] std::int64_t length() const noexcept { return end - start; }
};
[[nodiscard]] Region steady_region(const Audio& a, double tolerance_db = 3.0);

struct LoopSearch {
    Region region;               // the loop lies inside it
    std::int64_t min_length = 0; // frames
    std::int64_t max_length = 0;
    std::int64_t crossfade = 0;  // the X-Fade (frames): the windows compared
    std::int64_t latest_end = -1; // the loop ends no later than this (< 0: the region's end)
    int end_candidates = 12;     // ends tried, spread over the last part of the range
    // The engine plays a zone's other keys from pitch-shifted copies that keep
    // the sample's length (pitch_cache.hpp), so a loop of k periods holds
    // k x ratio periods at a key atio higher. With the sound's period
    // (frames) and those ratios, loops whose period counts at every ratio are
    // near whole numbers win (a seam half a period out cancels in its X-Fade).
    double period = 0.0;         // 0: no such preference
    std::vector<double> ratios;  // 2^(semitones / 12) of the zone's other keys
};

struct LoopFound {
    bool ok = false;
    std::int64_t start = 0;
    std::int64_t end = 0;      // one past the last looped frame
    double correlation = 0.0;  // the seam windows' normalised correlation (1: identical)
    double level_diff_db = 0.0; // the windows' RMS against each other
    double phase_error = 0.0;  // the worst distance of a ratio's period count from a whole number (0..0.5)
};

// The best loop: the highest seam correlation (both channels' mean), a
// longer loop winning a near tie, less the phase error at the other keys'
// ratios (x 2). Uses an FFT per end candidate.

// The worst distance of length / period x ratio from a whole number.
[[nodiscard]] double loop_phase_error(double length, double period, const std::vector<double>& ratios) noexcept;
[[nodiscard]] LoopFound find_loop(const Audio& a, const LoopSearch& s);

// ---- checks on a render ---------------------------------------------------

// Clicks: the energy of the second difference in windows of `window_ms`,
// the loudest window against the median, dB, over [from, to). 0 when the
// range holds fewer than 3 windows.
[[nodiscard]] double click_score_db(std::span<const float> x, double rate, std::int64_t from, std::int64_t to,
                                    double window_ms = 2.0);

// The level's ripple: the RMS in windows of `window_ms`, loudest against
// quietest, dB, over [from, to).
[[nodiscard]] double ripple_db(std::span<const float> x, double rate, std::int64_t from, std::int64_t to,
                               double window_ms = 50.0);

// The pitch near `expected_hz` (within +-`search_cents`), in cents from it:
// the normalised autocorrelation's best lag around the expected period,
// refined by a parabola. None when the signal is silent or nothing
// correlates (below 0.5).
[[nodiscard]] std::optional<double> pitch_cents_near(std::span<const float> x, double rate, double expected_hz,
                                                     double search_cents = 80.0);

// The strongest spectral peaks of `x` between lo_hz and hi_hz (a Hann
// window, the FFT zero-padded 4 times; a peak's frequency refined by a
// parabola on the log magnitudes): at most `count`, the loudest first, each
// in Hz and dB against the loudest. For finding an unnamed sample's pitch
// (a timpani's) and for the builder's --info. Empty for silence.
struct Partial {
    double hz = 0.0;
    double db = 0.0;
};
[[nodiscard]] std::vector<Partial> strongest_partials(std::span<const float> x, double rate, std::size_t count,
                                                      double lo_hz = 30.0, double hi_hz = 8000.0);

// The pitch by the spectrum, for a struck sound whose overtones aren't
// harmonic (a timpani, a glockenspiel, a bell: autocorrelation locks onto a
// mix of them): the loudest partial within +-search_cents of expected_hz, in
// cents from it. None when that partial is more than floor_db under the
// loudest partial of the whole spectrum (30 Hz - 8 kHz), or there is none.
[[nodiscard]] std::optional<double> partial_cents_near(std::span<const float> x, double rate, double expected_hz,
                                                       double search_cents = 80.0, double floor_db = -30.0);

// ---- synthesis -----------------------------------------------------------

// A kit kick drum, synthesized (issue #249: the sources' bass drums are
// concert drums): a sine whose pitch falls from start_hz toward end_hz
// (time constant sweep_ms), its level decaying (time constant decay_ms,
// after hold_ms), an attack click (a noise burst, high-passed, decaying in
// click_ms, at `click` against the body), through a tanh drive (1: clean),
// `seconds` long with a 20 ms fade-out, the peak at 1. Mono, deterministic
// (a fixed noise seed).
struct KickSettings {
    double start_hz = 180.0;
    double end_hz = 48.0;
    double sweep_ms = 35.0;
    double hold_ms = 20.0;
    double decay_ms = 110.0;
    double click = 0.25;
    double click_ms = 3.0;
    double drive = 1.6;
    double seconds = 1.0;
};
[[nodiscard]] Audio synth_kick(const KickSettings& s, double rate);

// MIDI note -> Hz (A4 = 69 = 440 Hz).
[[nodiscard]] double note_hz(double note) noexcept;

// A note name with an octave (C4 = 60, A#0 / Bb0 = 22, C-1 = 0; the letter
// in either case, a flat a lower-case b):
// its MIDI number, or -1.
[[nodiscard]] int note_from_name(std::string_view name) noexcept;

} // namespace pun::instruments
