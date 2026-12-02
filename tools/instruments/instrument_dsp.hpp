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
// - Synthesis voices and the lo-fi chain (issue #254, ADR 0297;
//   instrument_synth.cpp): FM, a plucked string, drum voices, noise beds
//   (made loopable), and an old sampler / tape chain, all seeded.
// - One-pitch zones (issue #260): a zone of keys laid out as one zone per
//   key, each at its own root, sharing the sample.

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
    // k x ratio periods at a key `ratio` higher. With the sound's period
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

// What a loop's seam adds to a held note's clicks (issue #263, ADR 0307):
// the click score over `held` (several passes over the seam) against the
// same audio's own over `own`, a window with no seam in it (the steady part
// before the loop's first X-Fade). A tone with sharp knees of its own (a
// saturated near-sine) scores high in both; only a seam's click scores
// higher in the held window. With fewer than 3 windows in `own`, its score
// is 0 (the excess is then the held score itself).
struct ClickExcess {
    double held_db = 0.0; // the held note's click score, as measured
    double own_db = 0.0;  // the seam-free window's
    [[nodiscard]] double excess_db() const noexcept { return held_db - own_db; }
};
[[nodiscard]] ClickExcess click_excess(std::span<const float> x, double rate, Region held, Region own,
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
    std::uint32_t seed = 0x2545f491u; // the click's noise (issue #254: a round robin's own)
};
[[nodiscard]] Audio synth_kick(const KickSettings& s, double rate);

// ---- synthesis voices (issue #254, ADR 0297) ------------------------------
//
// Rendered offline into samples, then keymapped like recordings. All of
// them deterministic: the same settings and seed give the same samples on
// every build (our own random numbers, not the standard library's
// distributions).

// A seeded random source (splitmix64 into xorshift64*).
class Rng {
public:
    explicit Rng(std::uint64_t seed) noexcept;
    [[nodiscard]] double uniform() noexcept; // [0, 1)
    [[nodiscard]] double bipolar() noexcept; // [-1, 1)
    [[nodiscard]] double normal() noexcept;  // mean 0, deviation 1 (Box-Muller)

private:
    std::uint64_t state_;
};

// A seed mixed with a value (a key, a layer, a round robin's index): another
// seed, as deterministic.
[[nodiscard]] std::uint64_t mix_seed(std::uint64_t seed, std::uint64_t value) noexcept;

// An envelope over a note of `seconds`, ended at `off` seconds: a linear
// attack, then an exponential fall (time constant decay_ms, to 1/e of the
// way) toward the sustain level, then from wherever it is at `off` an
// exponential release (time constant release_ms).
struct Envelope {
    double attack_ms = 2.0;
    double decay_ms = 400.0;
    double sustain = 0.0;     // 0..1
    double release_ms = 150.0;

    [[nodiscard]] double at(double t, double off) const noexcept;
};

// FM: 2-4 sine operators. An operator either is heard (a carrier, `to` -1)
// or modulates the phase of a lower-numbered operator (`to`), its level then
// its modulation index (radians). Each has its envelope; velocity scales an
// operator's level by `velocity` of the way (0: not at all, 1: level x
// velocity: a modulator brighter, a carrier louder, the harder the note);
// key_scale lowers a level the higher the note (x (hz / 261.63)^-key_scale);
// feedback feeds an operator's output back into its own phase. The heard
// sum is divided by the carriers' levels at full velocity, so a note peaks
// near 1 at most. Mono. Throws std::invalid_argument for fewer than 2 or more
// than 4 operators, or a `to` that isn't a lower operator.
struct FmOperator {
    double ratio = 1.0;        // of the note's frequency
    double fixed_hz = 0.0;     // > 0: this frequency whatever the note
    double detune_cents = 0.0;
    double level = 1.0;
    double velocity = 0.0;     // 0..1
    double key_scale = 0.0;
    double feedback = 0.0;     // 0..1
    int to = -1;               // the operator it modulates; -1: a carrier
    Envelope env;
};
struct FmSettings {
    std::vector<FmOperator> operators;
    double seconds = 2.0;      // rendered
    double hold_seconds = 1.5; // the note's end: the envelopes release
    double velocity = 1.0;     // 0..1 (the builder sets it per layer)
};
[[nodiscard]] Audio synth_fm(const FmSettings& s, double hz, double rate);

// A plucked string (Karplus-Strong family): a burst of seeded noise, low-
// passed by brightness (more with a softer note) and combed at the pluck
// position, circulates in a delay line tuned to the note (a first-order
// all-pass for the fraction of a sample) through a loss filter (damping:
// the highs die faster than the fundamental) at a gain that brings the
// fundamental down 60 dB in decay_seconds; then a body (resonances at
// body_hz, 2.3 and 4.1 times it) mixed in by `body`. Muted: a palm mute,
// decay_seconds at most mute_seconds, damped and duller. The peak is 0.9 x
// velocity. Mono.
struct PluckSettings {
    double position = 0.2;      // 0.02..0.5 of the string from its end
    double damping = 0.4;       // 0..1
    double decay_seconds = 3.0; // the fundamental to -60 dB
    double brightness = 0.7;    // 0..1
    double body = 0.25;         // 0..1
    double body_hz = 120.0;
    bool muted = false;
    double mute_seconds = 0.3;
    double seconds = 3.0;
    double velocity = 1.0;      // 0..1
    std::uint64_t seed = 1;
};
[[nodiscard]] Audio synth_pluck(const PluckSettings& s, double hz, double rate);

// Drum voices: noise, tones and envelopes per kind. tune (semitones) moves
// the kind's pitches, decay scales its decays, tone sets the tonal part
// against the noise (a snare's drum against its wires, a hat's metal against
// its hiss, a tom's skin against its attack), color the noise's brightness,
// click the attack; drive a tanh (1: clean). velocity (0..1) brightens the
// noise and the click. `variation` (0..1) is how far the seed moves each hit
// (pitch +-3 %, decays +-15 %, tone and color +-0.1, level down to -1.5 dB
// at 1): round robins are the same settings with other seeds. The peak is 1
// less the variation's level. Mono. An open hat is a hat with a long decay
// (x 6 or more).
enum class DrumKind { kick, snare, hat, tom, rim, clap, shaker };
[[nodiscard]] std::optional<DrumKind> drum_kind_of(std::string_view name) noexcept;
struct DrumSettings {
    DrumKind kind = DrumKind::snare;
    double tune = 0.0;
    double decay = 1.0;
    double tone = 0.5;
    double color = 0.5;
    double click = 0.5;
    double drive = 1.0;
    double seconds = 0.0;   // 0: the kind's own length
    double velocity = 1.0;
    double variation = 0.0;
    std::uint64_t seed = 1;
};
[[nodiscard]] Audio synth_drum(const DrumSettings& s, double rate);

// Noise beds, long and stereo (width 0: both channels the same, 1:
// independent): vinyl crackle (ticks and pops on a quiet surface), tape
// hiss, rain (a wash and drops) and radio static (band-limited noise in
// bursts, a faint whistle). density scales the events (ticks, drops,
// bursts), color the brightness. `seconds` long, the peak at 0.9; made
// loopable by make_loopable.
enum class BedKind { crackle, hiss, rain, radio_static };
[[nodiscard]] std::optional<BedKind> bed_kind_of(std::string_view name) noexcept; // "static" for radio_static
struct BedSettings {
    BedKind kind = BedKind::hiss;
    double seconds = 8.0;
    double density = 1.0;
    double color = 0.5;
    double width = 1.0;
    std::uint64_t seed = 1;
};
[[nodiscard]] Audio synth_bed(const BedSettings& s, double rate);

// A sound made into a seamless loop of `length` frames: its frames past
// `length` (at least `blend` of them) are blended into its first `blend`
// (equal power, for noise), so the cycle wraps without a seam; then the
// cycle's last `pre` frames go before it, so the engine's X-Fade (which
// crossfades [end - X, end) into [start - X, start), X <= pre) blends two
// identical stretches. The loop is [pre, pre + length).
struct LoopedAudio {
    Audio audio;
    std::int64_t loop_start = 0;
    std::int64_t loop_end = 0;
};
[[nodiscard]] LoopedAudio make_loopable(const Audio& a, std::int64_t length, std::int64_t blend, std::int64_t pre);

// ---- the lo-fi chain (issue #254, ADR 0297) -------------------------------
//
// Per sound, after rendering or reading, in this order:
// - resampled down to rate_hz through an old sampler's filter (a
//   Butterworth of filter_order at filter_hz: a gentle one lets some
//   aliasing through), quantized to `bits`, and back up (band-limited, or
//   `hold`: each sample held, its images left), through the same filter;
// - `bits` alone when not resampled;
// - tape saturation (drive dB into a slightly asymmetric tanh, its DC taken
//   out, the peak no higher than the input's);
// - wow and flutter (the same on every channel: one tape), in cents, the
//   flutter with a little random drift;
// - a low-pass (2nd order, Q 0.707);
// - added noise, RMS at noise_db dBFS, from white (noise_color 0) to pink
//   (1), each channel its own.
// Seeded: the same seed gives the same result. A part at its default is off.
struct LofiChain {
    double rate_hz = 0.0;     // > 0: resampled
    double filter_hz = 0.0;   // 0: 0.45 x rate_hz
    int filter_order = 4;     // 2, 4, 6 or 8
    bool hold = false;
    int bits = 0;             // 1..24; 0: off
    double drive_db = 0.0;
    double wow_cents = 0.0;
    double wow_hz = 0.7;
    double flutter_cents = 0.0;
    double flutter_hz = 9.0;
    double lowpass_hz = 0.0;  // 0: off
    double noise_db = -300.0; // <= -200: none
    double noise_color = 0.5;
    std::uint64_t seed = 1;

    [[nodiscard]] bool active() const noexcept;
};
void apply_lofi(Audio& a, const LofiChain& c);

// Resampling for the chain (and its tests): `x` at from_rate to to_rate,
// band-limited to cutoff_hz (a Blackman-windowed sinc; 0: 0.48 of the lower
// rate). The length scales with the rates.
[[nodiscard]] std::vector<float> resample(const std::vector<float>& x, double from_rate, double to_rate,
                                          double cutoff_hz = 0.0);

// MIDI note -> Hz (A4 = 69 = 440 Hz).
[[nodiscard]] double note_hz(double note) noexcept;

// A note name with an octave (C4 = 60, A#0 / Bb0 = 22, C-1 = 0; the letter
// in either case, a flat a lower-case b):
// its MIDI number, or -1.
[[nodiscard]] int note_from_name(std::string_view name) noexcept;

// One-pitch zones (issue #260): a zone of keys key_lo..key_hi, root inside
// them, made into one zone per key, each with its root at that key, so every
// key plays the sample at its own speed (a bed: no re-pitching, no pitch-cache
// copies). The zones stay in place, each narrowed to its root, then every
// one-pitch zone's other keys are appended (zone by zone, low key to high),
// `of` the index of the zone whose sample a copy plays. Round robins: the
// zones of a group stay in it at their root; each other key gets a group of
// its own (from next_group, which moves on), shared by that group's copies at
// that key. A zone not marked one_pitch is kept as it is (`of` its index).
struct LaidZone {
    int key_lo = 0;
    int key_hi = 127;
    int root = 60;
    std::uint32_t group = 0; // 0: none
    bool one_pitch = false;
    std::size_t of = 0;      // out: the zone whose sample this one plays
};
[[nodiscard]] std::vector<LaidZone> lay_out_one_pitch(std::vector<LaidZone> zones, std::uint32_t& next_group);

} // namespace pun::instruments
