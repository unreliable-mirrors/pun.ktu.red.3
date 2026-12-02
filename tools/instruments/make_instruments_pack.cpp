// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The instruments pack builder (issue #247, ADR 0285, 0289; the BASIC
// INSTRUMENTS pack, CC0-1.0, ADR 0294): reads the pack's
// description (instruments-pack.json) and one recipe per instrument, picks
// each instrument's samples from the CC0 sources, trims them (or finds a
// loop for a sustained sound), sets the levels, encodes Ogg Vorbis, writes
// each `.punk3sound` and the `.punk3pack`, and checks every instrument by
// rendering it through the engine. Nobody listens while building: the
// numbers are the report (stdout, and build-report.txt in the output
// folder).
//
//   make_instruments_pack --pack <instruments-pack.json> --sources <folder>
//                         --out <folder> [--only <file stem>,...] [--demo]
//   make_instruments_pack --recipes <folder> --out <folder> ...
//                         the pack's definition is <folder>/pack.json (any
//                         folder, in the repo or not: issue #254, ADR 0297)
//   make_instruments_pack --info <wav>...   each file's length, level, decay
//                         and strongest partials (for writing a recipe)
//
// The sources are read only. Exit code 0 when everything was built and
// every check passed; 1 when a check failed (the files are still written,
// for a look); 2 when something couldn't be built.
//
// The pack's definition (instruments-pack.json, or a folder's pack.json):
//   { "name": "BASIC INSTRUMENTS", "version": "1.0.0", "credits": "...",
//     "readme": [ lines ], "budget_mb": 150, "instrument_budget_mb": 96,
//     "recipes": [ "recipes/grand-piano.json", ... ] (relative to the
//                definition), or "recipes/": every .json in that folder, by name;
//     and since issue #254 (all optional):
//     "licence": [ lines ] or "LICENCE.txt" (a file beside the definition):
//                the pack's LICENCE.txt;
//     "sources": "recordings", the sources' folder (relative to the
//                definition) when --sources isn't given; a pack of
//                synthesized sounds alone needs none;
//     "sounds_heading": "Sounds:", the README's list of sounds (default
//                "Instruments:");
//     "family": "instruments", each sound's family (a recipe's own "family" wins) }
//   The file is pun-<name: lower case, spaces as hyphens>-<version>.punk3pack.
//   The builder never sets "licensed_to" (ADR 0297: the stamping service does).
//
// A recipe (tools/instruments/recipes/*.json):
//   { "name": "GRAND PIANO", "file": "grand-piano.punk3sound", "group": "piano",
//     "credit": "...",                    a line of the pack's README
//     "samples": [ { "folder": "VCSL/...", relative to --sources
//                    "pattern": "Name_{note}_vl{layer}_rr1.wav",
//                    "layer": "loud",      a fixed layer (no {layer} in the pattern);
//                                          "*": every layer plays these (one sample, shared)
//                    "transpose": 0,       semitones added to the file's note
//                    "numbers": { "first": 21, "step": 2, "map": { "44": 108 } },
//                    "keys": [55, 127] } ],  only the roots in this range (after the
//                                          transpose): several sources split across the keys
//                    {note}: a note name (C4 = 60); {num}: a number, mapped by
//                    "numbers" (map first, else first + num x step); {layer}:
//                    the layer's name; {any}: anything. A key and layer found
//                    in two sets: the first set's.
//                    "layer_map": { "v5": "1", ... }  {layer}'s text -> a layer
//                                          (a text not in it: the file is skipped)
//                    "key": 38,            a fixed key (no {note} / {num}): one
//                                          piece of a drum kit, one drum
//                    "zone_keys": [33, 39], with "key": the zone's keys (else as
//                                          "spread" says)
//                    "one_pitch": true,    with "key" and "zone_keys" (the key
//                                          within them, no "shift"): every key of
//                                          the zone plays the sample at its own
//                                          speed, a zone per key at its own root,
//                                          all sharing the one sample (issue #260:
//                                          a bed; no re-pitching, no pitch-cache
//                                          copies); not with "full_keyboard"
//                    "shift": -2,          with "key": the zone plays the sample
//                                          this many semitones up (a tom tuned)
//                    "gain_db": 0,         after the evening (a kit's balance)
//                    "pan": -0.3,          the zones' pan (else the recipe's)
//                    "synth": "kick", "kick": { "start_hz", "end_hz", "sweep_ms",
//                      "hold_ms", "decay_ms", "click", "click_ms", "drive",
//                      "seconds" }  synthesized instead of a file (ours;
//                      instrument_dsp.hpp's KickSettings), with a key and a layer
//                    Since issue #254 (ADR 0297), the synthesized voices of
//                    instrument_dsp.hpp, rendered at 44.1 kHz and keymapped
//                    like recordings ("layer": a layer's name, "*" one
//                    rendering for every layer, or "each": rendered per layer
//                    at the top of its velocities):
//                    "synth": "fm", "fm": { "seconds", "hold_seconds",
//                      "velocity", "operators": [ { "ratio", "fixed_hz",
//                      "detune_cents", "level", "velocity", "key_scale",
//                      "feedback", "to" (-1: heard), "env": { "attack_ms",
//                      "decay_ms", "sustain", "release_ms" } }, ... 2-4 ] }
//                    "synth": "pluck", "pluck": { "position", "damping",
//                      "decay_seconds", "brightness", "body", "body_hz",
//                      "muted", "mute_seconds", "seconds", "velocity", "seed" }
//                      fm and pluck are pitched: without a "key", rendered at
//                      each root the recipe's keys and spacing pick (within
//                      the set's "keys"); with one, at its root
//                    "synth": "drum", "drum": { "kind": "kick" | "snare" |
//                      "hat" | "tom" | "rim" | "clap" | "shaker", "tune",
//                      "decay", "tone", "color", "click", "drive", "seconds",
//                      "velocity", "variation", "seed" }, with a key
//                    "synth": "bed", "bed": { "kind": "crackle" | "hiss" |
//                      "rain" | "static", "seconds" (the loop), "blend_seconds"
//                      (1: how much of its end is blended into its start),
//                      "density", "color", "width", "seed" }, with a key: in a
//                      "sustain" recipe it loops as made (seamless, no loop
//                      search), its X-Fade the recipe's loop crossfade_ms
//                    "round_robins": 3, the set gives 3 variations of each
//                      sample in a keymap round-robin group (ADR 0228; one
//                      group per key and layer): a synthesized one by its
//                      seed, a file by the lo-fi chain's seed (so it needs one)
//                    "lofi": { ... } the set's own lo-fi chain (else the recipe's)
//                    "repitch": "varispeed" | "cache", the set's own (else the
//                      recipe's; see below)
//     "repitch": "varispeed" | "cache" (issue #263, ADR 0307): how a key
//       between roots plays its zone's sample. "varispeed": the zones are
//       VARISPEED, the sample played at the pitch ratio like tape (its loop
//       whole at every key, no pitch-cache copies; its attack and release
//       faster above the root); "cache": the pitch cache's re-pitched copies,
//       the sample's length kept. Default: varispeed for a pitched
//       synthesized set (fm, pluck) in a "sustain" recipe, cache otherwise
//     "lofi": { "rate_hz", "filter_hz", "filter_order", "hold", "bits",
//       "drive_db", "wow_cents", "wow_hz", "flutter_cents", "flutter_hz",
//       "lowpass_hz", "noise_db", "noise_color", "seed" }  the lo-fi chain
//       (instrument_dsp.hpp's LofiChain), on every sample after it is read or
//       rendered, before trimming and looping; seeded per sample (its seed
//       mixed with the sample's name), so every build is the same
//     "family": "instruments", the sound's family (else the pack's)
//     "layers":[ { "name": "2", "vels": [1, 50], "gain_db": -6 }, ... ]  soft to
//       loud; gain_db on top of the source's own level (the layers keep their
//       relation otherwise)
//     "keys": [21, 108], the recorded range (the zones' keys, checked as
//     before); "full_keyboard": true, the lowest zone stretched down to key 0
//     and the highest up to 127, re-pitched from their roots, in every layer
//     (ADR 0292, 0293; default: on for a pitched recipe whose roots spread,
//     off for a kit or a map of zone_keys); an octave band of stretched keys
//     whose copies would peak past peak_db becomes a zone of its own, its
//     gain trimmed; "spacing": 2, the fewest
//     semitones between roots (picked from the lowest); "pan": [-0.2, 0.2],
//     the zones' pan from the lowest key to the highest (a mono piano's spread);
//     "mono": false, the samples summed to mono, the channels lined up within
//     "mono_align_ms": 3 first (0: a plain sum);
//     "sustain": false, true: a loop per sample (else played out, trimmed);
//     "tune": false, true: each zone's fine tune cancels its sample's measured
//     pitch; "tune_limit_cents": 30, only what is past 30 cents cancelled (a
//     piano's stretched tuning kept);
//     "pitch_by": "partial", a played-out sample's pitch (measured and
//     checked) is its spectrum's partial near the key, not autocorrelation
//     (struck bars, drums, bells: overtones that aren't harmonic);
//     "pitch_octave": 1, that partial so many octaves above the key (a bell);
//     "pitched": true, false: no pitch measured, tuned or checked (a kit);
//     "fill_layers": false, true: a key without some layer plays its nearest
//     layer's sample (the louder on a tie), shared, at that layer's gain;
//     "spread": true, false: each key plays its own sample alone (a kit's
//     pieces), unless its set gives "zone_keys";
//     "demo": { "bpm": 100, "steps_per_beat": 4, "repeat": 2, "lanes": [ {
//       "key": 36, "vel": 110, "hits": "x...x..." } ] }  --demo plays this beat
//       ("x" the lane's velocity, "X" 127, "o" half, else a rest) instead of
//       the scale;
//     "trim": { "head_db": -40, "pre_ms": 3, "tail_db": -60, "fade_ms": 30,
//               "max_seconds": [[21, 12], [108, 3]] }  (by key, interpolated)
//     "loop": { "min_seconds": 1, "max_seconds": 3, "crossfade_ms": 150,
//               "end_seconds": 4,    the loop ends by then (a sample whose steady
//                                    part starts later: as early as a loop fits)
//               "steady_db": 3 }     the steady part (where the loop lies): 50 ms
//                                    levels within this of the loud part's median
//     "level": { "peak_db": -1.5, "target_lufs": -16, "even_keys_db": 0,
//                "even_layers": false }:
//       one gain for the instrument, its loudest layer's median at the target
//       unless its loudest peak would pass peak_db; with even_layers, each
//       key's softer samples first brought to its loudest layer's level (the
//       layer gains alone then set the layers' relation); each sample moved
//       by up to even_keys_db toward its layer's median (levels in LUFS:
//       BS.1770 momentary loudness, the loudest 400 ms); then the sets' gains;
//     "check": { "hold_seconds": 1.5, "max_spread_db": 6, "max_click_db": 6,
//                "max_ripple_db": 3, "max_cents": 50, "max_no_pitch": 0.1,
//                "max_click_far_db": 6, "max_ripple_far_db": 9 }:
//       what fails a check, each mapped key of each layer rendered dry at
//       48 kHz at the top of the layer's velocities (a looped one held over
//       several passes of its seam; a VARISPEED key at its rate, as the
//       engine plays it). A held note's click score counts over the same
//       note's own in its steady part before the first X-Fade, where no
//       seam is (issue #263, ADR 0307: a saturated tone's knees score high
//       in both; the excess is what the seam adds); the absolute score is
//       reported. The stretched keys (full_keyboard, past the recorded
//       range) must sound and not clip, and their loops are checked; more
//       than an octave from the zone's root, the _far limits apply, and the
//       ripple counts over the key's own first pass (the loop's content
//       once, before any seam: a copy shifted that far has level swings of
//       its own). Their pitch and level are reported, not failed (far keys
//       sound slowed and dull, or thin);
//     "track": <track>, "channel": <channel>, "modulators": {...}
//       the sound's settings in the set's format (set_file.hpp), as a
//       factory sound's: the AMP envelope, filter, TRACK FX; "a" is the
//       keymap the builder makes. }

#include "instrument_dsp.hpp"

#include <pun/engine/command.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/event.hpp>
#include <pun/engine/keymap.hpp>
#include <pun/engine/pitch_cache.hpp>
#include <pun/engine/pitch_shifter.hpp>
#include <pun/engine/sample.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/platform/pack_file.hpp>
#include <pun/platform/set_file.hpp>

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
namespace e = pun::engine;
namespace p = pun::platform;
namespace in = pun::instruments;

namespace {

// ---- the report ---------------------------------------------------------------

std::string report_text;
int failures = 0;
std::size_t cache_bytes_total = 0; // every instrument's pitch cache, in all
int debug_key = -1; // --debug-key: that key's held level, printed

void say(const char* format, ...)
{
    char buffer[4096];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof buffer, format, args);
    va_end(args);
    std::fputs(buffer, stdout);
    std::fflush(stdout);
    report_text += buffer;
}

// A line in build-report.txt only (the per-sample and per-note tables).
void detail(const char* format, ...)
{
    char buffer[4096];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof buffer, format, args);
    va_end(args);
    report_text += buffer;
}

void fail(const char* format, ...)
{
    char buffer[4096];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof buffer, format, args);
    va_end(args);
    say("  FAIL: %s\n", buffer);
    ++failures;
}

struct BuildError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

juce::File to_juce(const fs::path& path) { return juce::File(juce::String(path.wstring().c_str())); }

// ---- JSON helpers ---------------------------------------------------------------

double num(const juce::var& o, const char* key, double fallback)
{
    const juce::var& v = o[key];
    return v.isDouble() || v.isInt() || v.isInt64() ? static_cast<double>(v) : fallback;
}

bool flag(const juce::var& o, const char* key, bool fallback)
{
    const juce::var& v = o[key];
    return v.isBool() ? static_cast<bool>(v) : fallback;
}

std::string text(const juce::var& o, const char* key, const std::string& fallback = {})
{
    const juce::var& v = o[key];
    return v.isString() ? v.toString().toStdString() : fallback;
}

std::pair<int, int> range(const juce::var& o, const char* key, std::pair<int, int> fallback)
{
    const juce::var& v = o[key];
    if (v.isArray() && v.size() == 2) {
        return {static_cast<int>(v[0]), static_cast<int>(v[1])};
    }
    return fallback;
}

juce::var read_json(const fs::path& path)
{
    const juce::File file = to_juce(path);
    if (!file.existsAsFile()) {
        throw BuildError("not found: " + path.string());
    }
    juce::var v;
    const auto result = juce::JSON::parse(file.loadFileAsString(), v);
    if (result.failed() || !v.isObject()) {
        throw BuildError("not JSON: " + path.string() + " (" + result.getErrorMessage().toStdString() + ")");
    }
    return v;
}

// ---- recipes ---------------------------------------------------------------------

struct SampleSet {
    std::string folder;
    std::string pattern;
    std::string layer; // fixed layer, or empty: {layer} in the pattern
    std::map<std::string, std::string> layer_map; // {layer}'s text -> a layer's name (empty: the name itself)
    int transpose = 0;
    int key_lo = 0;   // the roots this set gives (after the transpose): a split
    int key_hi = 127; // across the keys from several sources
    int num_first = 0;
    int num_step = 1;
    std::map<int, int> num_map;
    int key = -1;                 // a fixed key (no {note} / {num} in the pattern)
    int zone_lo = -1;             // with "key": the zone's keys (default the key alone)
    int zone_hi = -1;
    int shift = 0;                // with "key": the zone plays the sample this many semitones up
    bool one_pitch = false;       // with "key" and "zone_keys": a zone per key at its own root, sharing the sample (#260)
    double gain_db = 0.0;         // on top of the layer's
    std::optional<double> pan;    // the zones' pan (else the recipe's by key)
    std::string synth;            // "kick", "fm", "pluck", "drum", "bed": synthesized (ours), no folder or pattern
    in::KickSettings kick;
    in::FmSettings fm;
    in::PluckSettings pluck;
    in::DrumSettings drum;
    in::BedSettings bed;
    double bed_blend_s = 1.0;     // a bed's end blended into its start (make_loopable)
    int round_robins = 1;         // variations of each sample, in a round-robin group
    std::optional<in::LofiChain> lofi; // the set's own chain (else the recipe's)
    std::optional<bool> varispeed;     // "repitch": "varispeed" / "cache" (else the recipe's; issue #263)

    [[nodiscard]] bool fixed() const noexcept { return key >= 0; }
    [[nodiscard]] bool pitched_synth() const noexcept { return synth == "fm" || synth == "pluck"; }
};

// A demo beat (-Demo) instead of the scale and chord: lanes of steps, each
// a key at a velocity; "x" a hit at the lane's velocity, "X" at 127, "o"
// at half, anything else a rest.
struct DemoLane {
    int key = 36;
    int vel = 100;
    std::string hits;
};
struct DemoBeat {
    double bpm = 100.0;
    int steps_per_beat = 4;
    int repeat = 2;
    std::vector<DemoLane> lanes;
};

struct Layer {
    std::string name;
    int vel_lo = 1;
    int vel_hi = 127;
    double gain_db = 0.0;
};

struct Recipe {
    fs::path path;
    std::string name;
    std::string file;
    std::string group;
    std::string credit;
    std::string family;          // empty: the pack's
    std::optional<in::LofiChain> lofi; // every sample's lo-fi chain (a set's own wins)
    std::vector<SampleSet> sets;
    std::vector<Layer> layers;
    int key_lo = 21;
    int key_hi = 108;
    int spacing = 1;
    bool mono = false;
    double mono_align_ms = 3.0; // a mono sum lines the channels up within this (0: a plain sum)
    bool sustain = false;
    in::TrimSettings trim;
    std::vector<std::pair<double, double>> max_seconds; // by key
    double loop_min_s = 1.0;
    double loop_max_s = 3.0;
    double loop_crossfade_ms = 150.0;
    double loop_end_s = 4.0;
    double steady_db = 3.0; // the steady part: 50 ms levels within this of the loud part's median
    double peak_db = -1.5;
    double target_lufs = -16.0;
    double even_keys_db = 0.0;
    double pan_lo = 0.0; // the zones' pan, from the lowest key to the highest
    double pan_hi = 0.0;
    double hold_s = 1.5;
    double max_spread_db = 6.0;
    double max_click_db = 6.0; // a held note's click score over its own without a seam (ADR 0307)
    double max_cents = 50.0;
    double max_ripple_db = 3.0; // a held note's level ripple over its source's own
    // More than an octave from the zone's root (ADR 0292, 0293): a held note's
    // click score and ripple over its own first pass's.
    double max_click_far_db = 6.0;
    double max_ripple_far_db = 9.0;
    bool full_keyboard = false; // the edge zones stretched to keys 0 and 127 (ADR 0292)
    bool tune = false;         // each zone's fine tune from its sample's measured pitch
    double tune_limit_cents = 0.0; // > 0: only what is past this corrected (a piano's stretch kept)
    bool pitched = true;        // false: no pitch measured, tuned or checked (a drum kit)
    bool pitch_by_partial = false; // the pitch by the spectrum's partial near the note (struck bars, drums, bells), not autocorrelation
    int pitch_octave = 0;       // that partial is this many octaves above the key (a bell's)
    double max_no_pitch = 0.1;  // the share of notes without a clear pitch that fails the check
    bool fill_layers = false;   // a key without a layer plays its nearest layer's sample
    bool spread = true;         // false: a root plays its own key alone (a drum kit), unless its set gives "zone_keys"
    bool even_layers = false;   // each key's layers set to its loudest one's level (the layer gains then)
    std::optional<DemoBeat> demo_beat;
    std::optional<bool> varispeed; // "repitch" for every set (a set's own wins; issue #263)

    // A set's zones play VARISPEED (ADR 0307): its own "repitch", else the
    // recipe's, else on for a pitched synthesized set (fm, pluck) in a
    // sustained recipe (a steady tone, whose loop the pitch cache's copies
    // would break between its roots), off otherwise.
    [[nodiscard]] bool varispeed_of(const SampleSet& s) const noexcept
    {
        return s.varispeed.value_or(varispeed.value_or(sustain && s.pitched_synth()));
    }

    // The fine tune that corrects a measured pitch (cents above the root).
    [[nodiscard]] double correction(double measured) const noexcept
    {
        if (tune) {
            return measured;
        }
        if (tune_limit_cents > 0.0 && std::abs(measured) > tune_limit_cents) {
            return measured > 0.0 ? measured - tune_limit_cents : measured + tune_limit_cents;
        }
        return 0.0;
    }
    juce::var track;
    juce::var channel;
    juce::var modulators;

    [[nodiscard]] std::string stem() const { return fs::path(file).stem().string(); }

    [[nodiscard]] double max_seconds_at(int key) const
    {
        if (max_seconds.empty()) {
            return 0.0;
        }
        if (key <= max_seconds.front().first) {
            return max_seconds.front().second;
        }
        for (std::size_t i = 1; i < max_seconds.size(); ++i) {
            const auto [k0, s0] = max_seconds[i - 1];
            const auto [k1, s1] = max_seconds[i];
            if (key <= k1) {
                return s0 + (s1 - s0) * (key - k0) / std::max(1.0, k1 - k0);
            }
        }
        return max_seconds.back().second;
    }
};

// ---- the synthesized voices' and the lo-fi chain's settings (issue #254) ----------

std::uint64_t seed_of(const juce::var& o, std::uint64_t fallback)
{
    return static_cast<std::uint64_t>(std::max(0.0, num(o, "seed", static_cast<double>(fallback))));
}

in::Envelope read_envelope(const juce::var& o, in::Envelope e)
{
    if (o.isObject()) {
        e.attack_ms = num(o, "attack_ms", e.attack_ms);
        e.decay_ms = num(o, "decay_ms", e.decay_ms);
        e.sustain = num(o, "sustain", e.sustain);
        e.release_ms = num(o, "release_ms", e.release_ms);
    }
    return e;
}

in::FmSettings read_fm(const juce::var& o, const std::string& where)
{
    in::FmSettings s;
    s.seconds = num(o, "seconds", s.seconds);
    s.hold_seconds = num(o, "hold_seconds", s.hold_seconds);
    s.velocity = num(o, "velocity", s.velocity);
    if (const juce::var& ops = o["operators"]; ops.isArray()) {
        for (const auto& op : *ops.getArray()) {
            in::FmOperator f;
            f.ratio = num(op, "ratio", f.ratio);
            f.fixed_hz = num(op, "fixed_hz", f.fixed_hz);
            f.detune_cents = num(op, "detune_cents", f.detune_cents);
            f.level = num(op, "level", f.level);
            f.velocity = num(op, "velocity", f.velocity);
            f.key_scale = num(op, "key_scale", f.key_scale);
            f.feedback = num(op, "feedback", f.feedback);
            f.to = static_cast<int>(num(op, "to", -1.0));
            f.env = read_envelope(op["env"], f.env);
            s.operators.push_back(f);
        }
    }
    if (s.operators.size() < 2 || s.operators.size() > 4) {
        throw BuildError(where + ": an FM voice has 2 to 4 operators");
    }
    for (std::size_t i = 0; i < s.operators.size(); ++i) {
        if (s.operators[i].to < -1 || s.operators[i].to >= static_cast<int>(i)) {
            throw BuildError(where + ": an FM operator modulates only a lower-numbered one (\"to\")");
        }
    }
    return s;
}

in::PluckSettings read_pluck(const juce::var& o)
{
    in::PluckSettings s;
    s.position = num(o, "position", s.position);
    s.damping = num(o, "damping", s.damping);
    s.decay_seconds = num(o, "decay_seconds", s.decay_seconds);
    s.brightness = num(o, "brightness", s.brightness);
    s.body = num(o, "body", s.body);
    s.body_hz = num(o, "body_hz", s.body_hz);
    s.muted = flag(o, "muted", s.muted);
    s.mute_seconds = num(o, "mute_seconds", s.mute_seconds);
    s.seconds = num(o, "seconds", s.seconds);
    s.velocity = num(o, "velocity", s.velocity);
    s.seed = seed_of(o, s.seed);
    return s;
}

in::DrumSettings read_drum(const juce::var& o, const std::string& where)
{
    in::DrumSettings s;
    const auto kind = in::drum_kind_of(text(o, "kind"));
    if (!kind) {
        throw BuildError(where + ": a drum's kind is kick, snare, hat, tom, rim, clap or shaker");
    }
    s.kind = *kind;
    s.tune = num(o, "tune", s.tune);
    s.decay = num(o, "decay", s.decay);
    s.tone = num(o, "tone", s.tone);
    s.color = num(o, "color", s.color);
    s.click = num(o, "click", s.click);
    s.drive = num(o, "drive", s.drive);
    s.seconds = num(o, "seconds", s.seconds);
    s.velocity = num(o, "velocity", s.velocity);
    s.variation = num(o, "variation", s.variation);
    s.seed = seed_of(o, s.seed);
    return s;
}

in::BedSettings read_bed(const juce::var& o, const std::string& where)
{
    in::BedSettings s;
    const auto kind = in::bed_kind_of(text(o, "kind"));
    if (!kind) {
        throw BuildError(where + ": a bed's kind is crackle, hiss, rain or static");
    }
    s.kind = *kind;
    s.seconds = num(o, "seconds", s.seconds);
    s.density = num(o, "density", s.density);
    s.color = num(o, "color", s.color);
    s.width = num(o, "width", s.width);
    s.seed = seed_of(o, s.seed);
    return s;
}

// "repitch" (issue #263, ADR 0307): "varispeed" (true) or "cache" (false);
// absent: none (the default applies).
std::optional<bool> read_repitch(const juce::var& o, const std::string& where)
{
    const juce::var& v = o["repitch"];
    if (v.isVoid() || v.isUndefined()) {
        return std::nullopt;
    }
    const std::string s = v.toString().toStdString();
    if (s != "varispeed" && s != "cache") {
        throw BuildError(where + ": \"repitch\" is \"varispeed\" or \"cache\"");
    }
    return s == "varispeed";
}

std::optional<in::LofiChain> read_lofi(const juce::var& o)
{
    if (!o.isObject()) {
        return std::nullopt;
    }
    in::LofiChain c;
    c.rate_hz = num(o, "rate_hz", c.rate_hz);
    c.filter_hz = num(o, "filter_hz", c.filter_hz);
    c.filter_order = static_cast<int>(num(o, "filter_order", c.filter_order));
    c.hold = flag(o, "hold", c.hold);
    c.bits = static_cast<int>(num(o, "bits", c.bits));
    c.drive_db = num(o, "drive_db", c.drive_db);
    c.wow_cents = num(o, "wow_cents", c.wow_cents);
    c.wow_hz = num(o, "wow_hz", c.wow_hz);
    c.flutter_cents = num(o, "flutter_cents", c.flutter_cents);
    c.flutter_hz = num(o, "flutter_hz", c.flutter_hz);
    c.lowpass_hz = num(o, "lowpass_hz", c.lowpass_hz);
    c.noise_db = num(o, "noise_db", c.noise_db);
    c.noise_color = num(o, "noise_color", c.noise_color);
    c.seed = seed_of(o, c.seed);
    return c;
}

Recipe read_recipe(const fs::path& path)
{
    const juce::var j = read_json(path);
    Recipe r;
    r.path = path;
    r.name = text(j, "name");
    r.file = text(j, "file");
    r.group = text(j, "group");
    r.credit = text(j, "credit");
    r.family = text(j, "family");
    r.lofi = read_lofi(j["lofi"]);
    r.varispeed = read_repitch(j, path.string());
    if (r.name.empty() || r.file.empty() || r.group.empty()) {
        throw BuildError(path.string() + ": name, file and group are needed");
    }
    if (const juce::var& sets = j["samples"]; sets.isArray()) {
        for (const auto& s : *sets.getArray()) {
            SampleSet set;
            set.folder = text(s, "folder");
            set.pattern = text(s, "pattern");
            set.layer = text(s, "layer");
            set.transpose = static_cast<int>(num(s, "transpose", 0.0));
            const auto [klo, khi] = range(s, "keys", {0, 127});
            set.key_lo = klo;
            set.key_hi = khi;
            if (const juce::var& n = s["numbers"]; n.isObject()) {
                set.num_first = static_cast<int>(num(n, "first", 0.0));
                set.num_step = static_cast<int>(num(n, "step", 1.0));
                if (const juce::var& m = n["map"]; m.isObject()) {
                    for (const auto& prop : m.getDynamicObject()->getProperties()) {
                        set.num_map[prop.name.toString().getIntValue()] = static_cast<int>(prop.value);
                    }
                }
            }
            if (const juce::var& m = s["layer_map"]; m.isObject()) {
                for (const auto& prop : m.getDynamicObject()->getProperties()) {
                    set.layer_map[prop.name.toString().toStdString()] = prop.value.toString().toStdString();
                }
            }
            set.key = static_cast<int>(num(s, "key", -1.0));
            if (s["zone_keys"].isArray()) {
                const auto [zlo, zhi] = range(s, "zone_keys", {-1, -1});
                set.zone_lo = std::min(zlo, zhi);
                set.zone_hi = std::max(zlo, zhi);
                if (set.zone_lo < 0 || set.zone_hi > 127 || !set.fixed()) {
                    throw BuildError(path.string() + ": a set's zone_keys need its key, within 0-127");
                }
            }
            set.shift = static_cast<int>(num(s, "shift", 0.0));
            set.one_pitch = flag(s, "one_pitch", false);
            if (set.one_pitch &&
                (set.zone_lo < 0 || set.shift != 0 || set.key < set.zone_lo || set.key > set.zone_hi)) {
                throw BuildError(path.string() + ": a one_pitch set needs its key and zone_keys (the key within them), "
                                 "no shift");
            }
            set.gain_db = num(s, "gain_db", 0.0);
            if (s["pan"].isDouble() || s["pan"].isInt()) {
                set.pan = std::clamp(static_cast<double>(s["pan"]), -1.0, 1.0);
            }
            set.synth = text(s, "synth");
            set.lofi = read_lofi(s["lofi"]);
            set.varispeed = read_repitch(s, path.string());
            set.round_robins = static_cast<int>(num(s, "round_robins", 1.0));
            if (set.round_robins < 1 || set.round_robins > 16) {
                throw BuildError(path.string() + ": a set's round_robins is 1 to 16");
            }
            if (!set.synth.empty()) {
                static constexpr const char* synths[] = {"kick", "fm", "pluck", "drum", "bed"};
                if (std::find(std::begin(synths), std::end(synths), set.synth) == std::end(synths) ||
                    set.layer.empty() || (!set.fixed() && !set.pitched_synth())) {
                    throw BuildError(path.string() + ": a synthesized set is a kick, fm, pluck, drum or bed, with a "
                                     "layer, and a key unless it is pitched (fm, pluck)");
                }
                if (set.synth == "fm") {
                    set.fm = read_fm(s["fm"], path.string());
                } else if (set.synth == "pluck") {
                    set.pluck = read_pluck(s["pluck"]);
                } else if (set.synth == "drum") {
                    set.drum = read_drum(s["drum"], path.string());
                } else if (set.synth == "bed") {
                    set.bed = read_bed(s["bed"], path.string());
                    set.bed_blend_s = num(s["bed"], "blend_seconds", set.bed_blend_s);
                    if (set.bed_blend_s < 0.0 || set.bed_blend_s > set.bed.seconds) {
                        throw BuildError(path.string() + ": a bed's blend_seconds is 0 to its seconds");
                    }
                }
                if (const juce::var& k = s["kick"]; set.synth == "kick" && k.isObject()) {
                    in::KickSettings& ks = set.kick;
                    ks.start_hz = num(k, "start_hz", ks.start_hz);
                    ks.end_hz = num(k, "end_hz", ks.end_hz);
                    ks.sweep_ms = num(k, "sweep_ms", ks.sweep_ms);
                    ks.hold_ms = num(k, "hold_ms", ks.hold_ms);
                    ks.decay_ms = num(k, "decay_ms", ks.decay_ms);
                    ks.click = num(k, "click", ks.click);
                    ks.click_ms = num(k, "click_ms", ks.click_ms);
                    ks.drive = num(k, "drive", ks.drive);
                    ks.seconds = num(k, "seconds", ks.seconds);
                    ks.seed = static_cast<std::uint32_t>(seed_of(k, ks.seed));
                }
            } else if (set.folder.empty() || set.pattern.empty()) {
                throw BuildError(path.string() + ": a sample set needs a folder and a pattern");
            } else if (set.layer == "each") {
                throw BuildError(path.string() + ": \"layer\": \"each\" is for a synthesized set");
            } else if (set.round_robins > 1 && !(set.lofi ? *set.lofi : r.lofi.value_or(in::LofiChain{})).active()) {
                throw BuildError(path.string() + ": a file's round robins vary by the lo-fi chain's seed: it needs one");
            }
            if (set.fixed() && (set.key > 127 || set.key - set.shift < 0 || set.key - set.shift > 127)) {
                throw BuildError(path.string() + ": a set's key, keys or shift is out of range");
            }
            r.sets.push_back(std::move(set));
        }
    }
    if (const juce::var& layers = j["layers"]; layers.isArray()) {
        for (const auto& l : *layers.getArray()) {
            Layer layer;
            layer.name = text(l, "name");
            const auto [lo, hi] = range(l, "vels", {1, 127});
            layer.vel_lo = lo;
            layer.vel_hi = hi;
            layer.gain_db = num(l, "gain_db", 0.0);
            r.layers.push_back(std::move(layer));
        }
    }
    if (r.sets.empty() || r.layers.empty()) {
        throw BuildError(path.string() + ": no samples or no layers");
    }
    const auto [klo, khi] = range(j, "keys", {21, 108});
    r.key_lo = klo;
    r.key_hi = khi;
    r.spacing = std::max(1, static_cast<int>(num(j, "spacing", 1.0)));
    r.mono = flag(j, "mono", false);
    r.mono_align_ms = num(j, "mono_align_ms", r.mono_align_ms);
    if (const juce::var& pan = j["pan"]; pan.isArray() && pan.size() == 2) {
        r.pan_lo = static_cast<double>(pan[0]);
        r.pan_hi = static_cast<double>(pan[1]);
    }
    r.sustain = flag(j, "sustain", false);
    r.tune = flag(j, "tune", false);
    r.tune_limit_cents = num(j, "tune_limit_cents", 0.0);
    r.pitched = flag(j, "pitched", true);
    r.pitch_by_partial = text(j, "pitch_by") == "partial";
    r.pitch_octave = static_cast<int>(num(j, "pitch_octave", 0.0));
    r.fill_layers = flag(j, "fill_layers", false);
    r.spread = flag(j, "spread", true);
    r.full_keyboard = flag(j, "full_keyboard", r.pitched && r.spread);
    if (r.full_keyboard &&
        std::any_of(r.sets.begin(), r.sets.end(), [](const SampleSet& s) { return s.one_pitch; })) {
        throw BuildError(path.string() + ": a one_pitch set and full_keyboard don't go together");
    }
    if (const juce::var& d = j["demo"]; d.isObject()) {
        DemoBeat beat;
        beat.bpm = num(d, "bpm", beat.bpm);
        beat.steps_per_beat = std::max(1, static_cast<int>(num(d, "steps_per_beat", beat.steps_per_beat)));
        beat.repeat = std::max(1, static_cast<int>(num(d, "repeat", beat.repeat)));
        if (const juce::var& lanes = d["lanes"]; lanes.isArray()) {
            for (const auto& l : *lanes.getArray()) {
                beat.lanes.push_back({static_cast<int>(num(l, "key", 36.0)), static_cast<int>(num(l, "vel", 100.0)),
                                      text(l, "hits")});
            }
        }
        r.demo_beat = std::move(beat);
    }
    if (const juce::var& t = j["trim"]; t.isObject()) {
        r.trim.head_db = num(t, "head_db", r.trim.head_db);
        r.trim.pre_ms = num(t, "pre_ms", r.trim.pre_ms);
        r.trim.tail_db = num(t, "tail_db", r.trim.tail_db);
        r.trim.fade_ms = num(t, "fade_ms", r.trim.fade_ms);
        if (const juce::var& m = t["max_seconds"]; m.isArray()) {
            for (const auto& point : *m.getArray()) {
                r.max_seconds.emplace_back(static_cast<double>(point[0]), static_cast<double>(point[1]));
            }
        }
    }
    if (const juce::var& l = j["loop"]; l.isObject()) {
        r.loop_min_s = num(l, "min_seconds", r.loop_min_s);
        r.loop_max_s = num(l, "max_seconds", r.loop_max_s);
        r.loop_crossfade_ms = num(l, "crossfade_ms", r.loop_crossfade_ms);
        r.loop_end_s = num(l, "end_seconds", r.loop_end_s);
        r.steady_db = num(l, "steady_db", r.steady_db);
    }
    if (const juce::var& l = j["level"]; l.isObject()) {
        r.peak_db = num(l, "peak_db", r.peak_db);
        r.target_lufs = num(l, "target_lufs", r.target_lufs);
        r.even_keys_db = num(l, "even_keys_db", r.even_keys_db);
        r.even_layers = flag(l, "even_layers", r.even_layers);
    }
    if (const juce::var& c = j["check"]; c.isObject()) {
        r.hold_s = num(c, "hold_seconds", r.hold_s);
        r.max_spread_db = num(c, "max_spread_db", r.max_spread_db);
        r.max_click_db = num(c, "max_click_db", r.max_click_db);
        r.max_ripple_db = num(c, "max_ripple_db", r.max_ripple_db);
        r.max_cents = num(c, "max_cents", r.max_cents);
        r.max_no_pitch = num(c, "max_no_pitch", r.max_no_pitch);
        r.max_click_far_db = num(c, "max_click_far_db", r.max_click_far_db);
        r.max_ripple_far_db = num(c, "max_ripple_far_db", r.max_ripple_far_db);
    }
    r.track = j["track"];
    r.channel = j["channel"];
    r.modulators = j["modulators"];
    return r;
}

// A played-out sample's pitch against `key` (cents): autocorrelation, or the
// partial near the key (pitch_by "partial", pitch_octave above it).
std::optional<double> measure_cents(const Recipe& r, std::span<const float> x, double rate, int key)
{
    const double hz = in::note_hz(key + 12 * r.pitch_octave);
    return r.pitch_by_partial ? in::partial_cents_near(x, rate, hz) : in::pitch_cents_near(x, rate, hz);
}

// ---- picking the samples ------------------------------------------------------------

struct Found {
    fs::path file;       // a synthesized set's: a name for it
    std::size_t set = 0; // the recipe's sample set
    double velocity = -1.0; // a synthesized set's "each" layer: rendered at this (0..1); < 0: its own
};

// The pattern as a regex: {note}, {num}, {layer}, {any}; the rest literal.
struct Matcher {
    std::regex regex;
    std::vector<std::string> roles;
};

Matcher matcher_of(const std::string& pattern)
{
    Matcher m;
    std::string rx;
    for (std::size_t i = 0; i < pattern.size(); ++i) {
        if (pattern[i] == '{') {
            const auto close = pattern.find('}', i);
            if (close == std::string::npos) {
                throw BuildError("pattern: an unclosed { in " + pattern);
            }
            const std::string role = pattern.substr(i + 1, close - i - 1);
            if (role == "note") {
                rx += "([A-Ga-g][#b]?-?[0-9]+)";
            } else if (role == "num") {
                rx += "([0-9]+)";
            } else if (role == "layer" || role == "any") {
                rx += "(.+?)";
            } else {
                throw BuildError("pattern: unknown {" + role + "} in " + pattern);
            }
            m.roles.push_back(role);
            i = close;
            continue;
        }
        if (std::string("\\^$.|?*+()[]{}").find(pattern[i]) != std::string::npos) {
            rx += '\\';
        }
        rx += pattern[i];
    }
    m.regex = std::regex(rx, std::regex::icase);
    return m;
}

// (key, layer index) -> file, from every set (the first set wins).
std::map<std::pair<int, std::size_t>, Found> gather(const Recipe& r, const fs::path& sources)
{
    std::map<std::pair<int, std::size_t>, Found> out;
    const auto layer_index = [&](const std::string& name) -> std::optional<std::size_t> {
        const auto layer = std::find_if(r.layers.begin(), r.layers.end(), [&](const Layer& l) { return l.name == name; });
        if (layer == r.layers.end()) {
            return std::nullopt;
        }
        return static_cast<std::size_t>(layer - r.layers.begin());
    };
    for (std::size_t si = 0; si < r.sets.size(); ++si) {
        const SampleSet& set = r.sets[si];
        if (!set.synth.empty()) {
            // A fixed key, or (a pitched voice) every key of the recipe's
            // within the set's keys: rendered only at the roots picked.
            std::vector<int> keys;
            if (set.fixed()) {
                keys.push_back(set.key);
            } else {
                for (int key = std::max({0, set.key_lo, r.key_lo}); key <= std::min({127, set.key_hi, r.key_hi}); ++key) {
                    keys.push_back(key);
                }
            }
            for (const int key : keys) {
                const std::string name =
                    set.synth + "#" + std::to_string(si) + (set.fixed() ? "" : " key " + std::to_string(key));
                if (set.layer == "each") {
                    for (std::size_t l = 0; l < r.layers.size(); ++l) {
                        out.try_emplace({key, l}, Found{fs::path(name + " layer " + r.layers[l].name + " (synthesized)"),
                                                        si, r.layers[l].vel_hi / 127.0});
                    }
                    continue;
                }
                const Found f{fs::path(name + " (synthesized)"), si};
                if (set.layer == "*") {
                    for (std::size_t l = 0; l < r.layers.size(); ++l) {
                        out.try_emplace({key, l}, f);
                    }
                } else if (const auto l = layer_index(set.layer)) {
                    out.try_emplace({key, *l}, f);
                } else {
                    throw BuildError(r.name + ": a synthesized set's layer " + set.layer + " isn't a layer");
                }
            }
            continue;
        }
        if (sources.empty()) {
            throw BuildError(r.name + ": a sample set reads files from the sources: give --sources (or the pack's "
                             "\"sources\")");
        }
        const fs::path folder = sources / fs::path(set.folder);
        if (!fs::is_directory(folder)) {
            throw BuildError(r.name + ": no folder " + folder.string());
        }
        const Matcher m = matcher_of(set.pattern);
        std::size_t matched = 0;
        std::vector<fs::path> files;
        for (const auto& entry : fs::directory_iterator(folder)) {
            if (entry.is_regular_file()) {
                files.push_back(entry.path());
            }
        }
        std::sort(files.begin(), files.end());
        for (const auto& file : files) {
            const std::string name = file.filename().string();
            std::smatch sm;
            if (!std::regex_match(name, sm, m.regex)) {
                continue;
            }
            int key = set.key;
            std::string layer_name = set.layer;
            bool unmapped = false; // {layer}'s text isn't in the set's layer_map
            for (std::size_t g = 0; g < m.roles.size(); ++g) {
                const std::string value = sm[g + 1].str();
                if (m.roles[g] == "note") {
                    key = in::note_from_name(value);
                } else if (m.roles[g] == "num") {
                    const int n = std::stoi(value);
                    const auto it = set.num_map.find(n);
                    key = it != set.num_map.end() ? it->second : set.num_first + n * set.num_step;
                } else if (m.roles[g] == "layer") {
                    layer_name = value;
                    if (!set.layer_map.empty()) {
                        const auto it = set.layer_map.find(value);
                        unmapped = it == set.layer_map.end();
                        layer_name = unmapped ? std::string() : it->second;
                    }
                }
            }
            if (key < 0 || unmapped) {
                continue;
            }
            if (!set.fixed()) {
                key += set.transpose;
            }
            if (key < 0 || key > 127 || key < set.key_lo || key > set.key_hi) {
                continue;
            }
            if (layer_name == "*") { // every layer plays it
                for (std::size_t l = 0; l < r.layers.size(); ++l) {
                    out.try_emplace({key, l}, Found{file, si});
                }
                ++matched;
                continue;
            }
            const auto layer = layer_index(layer_name);
            if (!layer) {
                continue;
            }
            ++matched;
            out.try_emplace({key, *layer}, Found{file, si});
        }
        if (matched == 0) {
            throw BuildError(r.name + ": nothing in " + folder.string() + " matches " + set.pattern);
        }
    }
    if (r.fill_layers) {
        // A key without some layer plays its nearest layer's sample (the
        // louder one on a tie): shared, at that layer's gain.
        std::set<int> keys;
        for (const auto& [kl, f] : out) {
            keys.insert(kl.first);
        }
        for (int key : keys) {
            for (std::size_t l = 0; l < r.layers.size(); ++l) {
                if (out.count({key, l}) != 0) {
                    continue;
                }
                for (std::size_t d = 1; d < r.layers.size(); ++d) {
                    if (l + d < r.layers.size() && out.count({key, l + d}) != 0) {
                        out.emplace(std::pair{key, l}, out.at({key, l + d}));
                        break;
                    }
                    if (d <= l && out.count({key, l - d}) != 0) {
                        out.emplace(std::pair{key, l}, out.at({key, l - d}));
                        break;
                    }
                }
            }
        }
    }
    return out;
}

// ---- audio files ---------------------------------------------------------------------

in::Audio read_wav(const fs::path& path)
{
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(to_juce(path)));
    if (reader == nullptr || reader->lengthInSamples <= 0 || reader->numChannels < 1) {
        throw BuildError("can't read " + path.string());
    }
    const int channels = static_cast<int>(std::min(2u, reader->numChannels));
    const auto frames = static_cast<int>(reader->lengthInSamples);
    juce::AudioBuffer<float> buffer(static_cast<int>(reader->numChannels), frames);
    if (!reader->read(&buffer, 0, frames, 0, true, true)) {
        throw BuildError("can't decode " + path.string());
    }
    in::Audio a;
    a.rate = reader->sampleRate;
    for (int c = 0; c < channels; ++c) {
        a.channels.emplace_back(buffer.getReadPointer(c), buffer.getReadPointer(c) + frames);
    }
    return a;
}

juce::MemoryBlock encode_ogg(const in::Audio& a, int quality)
{
    juce::MemoryBlock block;
    juce::AudioBuffer<float> buffer(static_cast<int>(a.channel_count()), static_cast<int>(a.frames()));
    for (std::size_t c = 0; c < a.channel_count(); ++c) {
        buffer.copyFrom(static_cast<int>(c), 0, a.channels[c].data(), static_cast<int>(a.frames()));
    }
    {
        std::unique_ptr<juce::OutputStream> stream = std::make_unique<juce::MemoryOutputStream>(block, false);
        const auto options = juce::AudioFormatWriterOptions{}
                                 .withSampleRate(a.rate)
                                 .withNumChannels(static_cast<int>(a.channel_count()))
                                 .withBitsPerSample(32)
                                 .withQualityOptionIndex(quality);
        juce::OggVorbisAudioFormat ogg;
        auto writer = ogg.createWriterFor(stream, options);
        if (writer == nullptr || !writer->writeFromAudioSampleBuffer(buffer, 0, buffer.getNumSamples())) {
            throw BuildError("Ogg Vorbis encoding failed");
        }
    }
    return block;
}

in::Audio decode_ogg(const juce::MemoryBlock& block)
{
    juce::OggVorbisAudioFormat ogg;
    std::unique_ptr<juce::AudioFormatReader> reader(
        ogg.createReaderFor(new juce::MemoryInputStream(block, false), true));
    if (reader == nullptr || reader->lengthInSamples <= 0) {
        throw BuildError("Ogg Vorbis decoding failed");
    }
    const auto frames = static_cast<int>(reader->lengthInSamples);
    juce::AudioBuffer<float> buffer(static_cast<int>(reader->numChannels), frames);
    if (!reader->read(&buffer, 0, frames, 0, true, true)) {
        throw BuildError("Ogg Vorbis decoding failed");
    }
    in::Audio a;
    a.rate = reader->sampleRate;
    for (int c = 0; c < buffer.getNumChannels(); ++c) {
        a.channels.emplace_back(buffer.getReadPointer(c), buffer.getReadPointer(c) + frames);
    }
    return a;
}

std::shared_ptr<const e::Sample> to_sample(const in::Audio& a)
{
    if (a.channel_count() == 1) {
        return e::Sample::make_mono(a.rate, a.channels[0]);
    }
    return e::Sample::make_stereo(a.rate, a.channels[0], a.channels[1]);
}

void write_wav(const fs::path& path, const std::vector<float>& left, const std::vector<float>& right, double rate)
{
    juce::AudioBuffer<float> buffer(2, static_cast<int>(left.size()));
    buffer.copyFrom(0, 0, left.data(), static_cast<int>(left.size()));
    buffer.copyFrom(1, 0, right.data(), static_cast<int>(right.size()));
    to_juce(path).deleteFile();
    std::unique_ptr<juce::OutputStream> stream = std::make_unique<juce::FileOutputStream>(to_juce(path));
    const auto options =
        juce::AudioFormatWriterOptions{}.withSampleRate(rate).withNumChannels(2).withBitsPerSample(24);
    juce::WavAudioFormat wav;
    auto writer = wav.createWriterFor(stream, options);
    if (writer != nullptr) {
        (void)writer->writeFromAudioSampleBuffer(buffer, 0, buffer.getNumSamples());
    }
}

// ---- building one instrument ---------------------------------------------------------

struct Zone {
    int root = 60;
    std::size_t layer = 0;
    std::size_t set = 0;     // the recipe's sample set
    std::size_t slot = 0;    // its root's index (the roots picked)
    int variant = 0;         // its round robin (0: the first, or the only one)
    std::uint32_t group = 0; // its round-robin group (0: none)
    int key_lo = 0;
    int key_hi = 127;
    fs::path source;         // a round robin's: the file's (or synthesized sound's) name and " rr<n>"
    in::Audio audio; // processed, then let go once encoded
    in::LoopFound loop;
    double lufs = 0.0;       // the processed sample's loudest momentary loudness (as played on two channels)
    double peak_db = 0.0;
    double side_db = 0.0;    // the source's side against mid
    in::MonoAlignment mono;  // how a mono recipe lined its channels up
    double source_click_db = 0.0; // a sustained source's own click score over its steady part
    double source_ripple_db = 0.0; // and its own level ripple there
    in::Region steady;       // a sustained sample's steady part (frames, after the head trim)
    bool late = false;       // its loop ends past end_seconds (the steady part starts late)
    double cents = 0.0;      // the fine tune's correction (the recipe's tune of the measured pitch)
    std::optional<double> measured_cents; // the sample's pitch against its root
    double seconds = 0.0;
    double gain_db = 0.0;    // baked into the audio: the instrument's, the layer's and the key's
    double layer_db = 0.0;   // the layer's (the recipe's)
    double set_db = 0.0;     // the sample set's (after the evening)
    double zone_db = 0.0;    // the zone's gain: 0, or a shared sample's difference
    double pan = 0.0;        // the zone's (the recipe's pan by key)
    std::optional<std::size_t> shared; // the zone whose sample (the same file) this one plays
    std::optional<double> band_trim_db; // a band of an edge zone's stretched keys, trimmed by this (ADR 0293)
    bool one_pitch_copy = false; // a one_pitch set's other key (issue #260): its zone's sample, at this key as root
    bool varispeed = false;  // its keys play the sample at the pitch ratio, no cached copies (issue #263, ADR 0307)
    bool tail_cut = false;
    bool capped = false;
    juce::MemoryBlock ogg;
    std::shared_ptr<const e::Sample> sample; // decoded from the Ogg
};

struct Built {
    fs::path sound_file;
    std::uint64_t decoded_bytes = 0;
    std::uint64_t ogg_bytes = 0;
    std::uint64_t file_bytes = 0;
    e::SetState state; // as read back from the .punk3sound
    std::vector<Zone> zones;
    int recorded_lo = 0;   // the keys the zones cover without full_keyboard: checked
    int recorded_hi = 127; // as before; the keys past them are stretched (ADR 0292)
};

// How far full_keyboard stretches the edge zones (ADR 0292, 0293): every MIDI
// key. The engine caps no shift: a keymap zone takes keys 0-127 (keymap.cpp),
// a voice plays a cached copy at its sample's own rate whatever the shift and
// a live shifter at any transpose factor (voice_pool.cpp, pitch_shifter.cpp),
// and the pitch cache renders every covered key of a keymap (no
// range_semitones limit), within the keymap budget alone (checked below).
constexpr int stretch_lo = 0;
constexpr int stretch_hi = 127;

std::vector<int> pick_roots(const Recipe& r, const std::map<std::pair<int, std::size_t>, Found>& found)
{
    std::set<int> complete;
    std::set<int> keys;
    for (const auto& [key, f] : found) {
        keys.insert(key.first);
    }
    for (int key : keys) {
        bool all = true;
        for (std::size_t l = 0; l < r.layers.size(); ++l) {
            all = all && found.count({key, l}) != 0;
        }
        if (all && key >= r.key_lo - r.spacing && key <= r.key_hi + r.spacing) {
            complete.insert(key);
        }
    }
    std::vector<int> roots;
    for (int key : complete) {
        if (roots.empty() || key - roots.back() >= r.spacing) {
            roots.push_back(key);
        }
    }
    return roots;
}

e::SetState sound_state(const Recipe& r)
{
    // The recipe's settings as a factory sound (set_file.hpp's library).
    auto sound = std::make_unique<juce::DynamicObject>();
    sound->setProperty("name", juce::String(r.name));
    sound->setProperty("family", juce::String(r.family.empty() ? "instruments" : r.family));
    juce::Array<juce::var> tracks;
    tracks.add(r.track.isObject() ? r.track : juce::var(new juce::DynamicObject()));
    sound->setProperty("tracks", tracks);
    juce::Array<juce::var> channels;
    channels.add(r.channel.isObject() ? r.channel : juce::var(new juce::DynamicObject()));
    sound->setProperty("channels", channels);
    if (r.modulators.isObject()) {
        sound->setProperty("modulators", r.modulators);
    }
    auto lib = std::make_unique<juce::DynamicObject>();
    lib->setProperty("format", 1);
    juce::Array<juce::var> sounds;
    sounds.add(juce::var(sound.release()));
    lib->setProperty("sounds", sounds);
    const auto json = juce::JSON::toString(juce::var(lib.release())).toStdString();
    auto read = p::SetFile::library_from_json(json);
    if (!read || read.sounds.empty()) {
        throw BuildError(r.name + ": the recipe's track / channel don't read (" + read.reason + ")");
    }
    e::SetState state = read.sounds.front().state;
    if (state.tracks.empty()) {
        state.tracks.emplace_back();
    }
    if (state.channels.empty()) {
        state.channels.emplace_back();
    }
    state.tracks.resize(1);
    state.channels.resize(1);
    return state;
}

// Writes `state` (its keymap's samples `zones[k].ogg`) as a .punk3sound whose
// samples are Ogg Vorbis: sound.json as the saved sound's, the names .ogg.
void write_sound(const fs::path& path, const e::SetState& state, const std::vector<Zone>& zones)
{
    std::string json = p::SetFile::sound_to_json(state);
    juce::var root;
    if (juce::JSON::parse(juce::String(json), root).failed()) {
        throw BuildError("sound.json doesn't parse");
    }
    const juce::var& keymap = root["tracks"][0]["a"]["keymap"];
    if (!keymap.isArray() || static_cast<std::size_t>(keymap.size()) != zones.size()) {
        throw BuildError("sound.json's keymap isn't the zones");
    }
    juce::ZipFile::Builder zip;
    std::set<std::string> written;
    for (std::size_t k = 0; k < zones.size(); ++k) {
        const std::string wav = keymap[static_cast<int>(k)]["audio"].toString().toStdString();
        if (wav.size() < 5 || wav.substr(wav.size() - 4) != ".wav") {
            throw BuildError("sound.json names a sample " + wav);
        }
        const std::string ogg = wav.substr(0, wav.size() - 4) + ".ogg";
        if (!written.insert(ogg).second) {
            continue; // one sample once
        }
        zip.addEntry(std::make_unique<juce::MemoryInputStream>(zones[k].ogg, false), 0,
                     juce::String("samples/") + juce::String(ogg), juce::Time::getCurrentTime());
    }
    // Every name: "0001.wav" -> "0001.ogg" (the samples list and the zones).
    for (std::size_t at = json.find(".wav\""); at != std::string::npos; at = json.find(".wav\"", at)) {
        json.replace(at, 5, ".ogg\"");
    }
    zip.addEntry(std::make_unique<juce::MemoryInputStream>(json.data(), json.size(), true), 6, "sound.json",
                 juce::Time::getCurrentTime());
    to_juce(path).deleteFile();
    juce::FileOutputStream out(to_juce(path));
    if (!out.openedOk() || !zip.writeToStream(out, nullptr)) {
        throw BuildError("can't write " + path.string());
    }
}

// A 64-bit FNV-1a of a name: a sample's lo-fi seed, the same on every build.
std::uint64_t name_hash(const std::string& s) noexcept
{
    std::uint64_t h = 0xcbf29ce484222325ull;
    for (const char c : s) {
        h = (h ^ static_cast<unsigned char>(c)) * 0x100000001b3ull;
    }
    return h;
}

// A zone's audio before trimming (issue #254, ADR 0297): read, or
// synthesized at 44.1 kHz (at the zone's root, the layer's velocity for an
// "each" set, a round robin's own seed), then the lo-fi chain (seeded by the
// sample's name). A bed comes back made loopable, with its loop.
struct SourceAudio {
    in::Audio audio;
    std::optional<in::Region> loop;
};

SourceAudio source_audio(const Recipe& r, const SampleSet& set, const Found& f, const Zone& z)
{
    constexpr double synth_rate = 44100.0;
    const auto v = static_cast<std::uint64_t>(z.variant);
    const auto vary = [&](std::uint64_t seed) { return v == 0 ? seed : in::mix_seed(seed, v); };
    std::optional<in::LofiChain> lofi = set.lofi ? set.lofi : r.lofi;
    if (lofi) {
        lofi->seed = in::mix_seed(lofi->seed, name_hash(z.source.string()));
    }
    SourceAudio out;
    if (set.synth == "bed") {
        in::BedSettings b = set.bed;
        b.seed = vary(b.seed);
        const auto length = static_cast<std::int64_t>(std::llround(b.seconds * synth_rate));
        const auto blend = static_cast<std::int64_t>(std::llround(set.bed_blend_s * synth_rate));
        const auto pre = std::min(length, static_cast<std::int64_t>(std::ceil(r.loop_crossfade_ms * 0.001 * synth_rate)) + 1);
        b.seconds = static_cast<double>(length + blend) / synth_rate;
        in::Audio raw = in::synth_bed(b, synth_rate);
        if (lofi && lofi->active()) {
            in::apply_lofi(raw, *lofi);
        }
        in::LoopedAudio looped = in::make_loopable(raw, length, blend, pre);
        out.audio = std::move(looped.audio);
        out.loop = in::Region{looped.loop_start, looped.loop_end};
        return out;
    }
    if (set.synth.empty()) {
        out.audio = read_wav(f.file);
    } else if (set.synth == "kick") {
        in::KickSettings k = set.kick;
        if (v != 0) {
            k.seed = static_cast<std::uint32_t>(in::mix_seed(k.seed, v));
        }
        out.audio = in::synth_kick(k, synth_rate);
    } else if (set.synth == "fm") {
        in::FmSettings s = set.fm;
        if (f.velocity >= 0.0) {
            s.velocity = f.velocity;
        }
        out.audio = in::synth_fm(s, in::note_hz(z.root), synth_rate);
    } else if (set.synth == "pluck") {
        in::PluckSettings s = set.pluck;
        if (f.velocity >= 0.0) {
            s.velocity = f.velocity;
        }
        s.seed = in::mix_seed(s.seed, static_cast<std::uint64_t>(z.root) * 64 + v);
        out.audio = in::synth_pluck(s, in::note_hz(z.root), synth_rate);
    } else if (set.synth == "drum") {
        in::DrumSettings s = set.drum;
        if (f.velocity >= 0.0) {
            s.velocity = f.velocity;
        }
        s.seed = vary(s.seed);
        out.audio = in::synth_drum(s, synth_rate);
    }
    if (lofi && lofi->active()) {
        in::apply_lofi(out.audio, *lofi);
    }
    return out;
}

Built build(const Recipe& r, const fs::path& sources, const fs::path& out_dir, std::uint64_t budget_bytes)
{
    const auto started = std::chrono::steady_clock::now();
    say("\n== %s (%s) ==\n", r.name.c_str(), r.file.c_str());
    const auto found = gather(r, sources);
    const std::vector<int> roots = pick_roots(r, found);
    if (roots.empty()) {
        throw BuildError(r.name + ": no key has every layer");
    }
    Built b;
    // The zones: each root's keys, from halfway to its neighbours (the odd key
    // goes to the lower root, played up).
    std::vector<std::pair<int, int>> spans(roots.size());
    for (std::size_t i = 0; i < roots.size(); ++i) {
        spans[i].first = i == 0 ? std::min(r.key_lo, roots[i]) : spans[i - 1].second + 1;
        spans[i].second = i + 1 == roots.size() ? std::max(r.key_hi, roots[i]) : roots[i] + (roots[i + 1] - roots[i]) / 2;
    }
    // The recorded spans (a loop is fitted to these keys, ADR 0289); with
    // full_keyboard the edge zones then stretch to keys 0 and 127 (ADR 0292).
    const std::vector<std::pair<int, int>> recorded = spans;
    b.recorded_lo = spans.front().first;
    b.recorded_hi = spans.back().second;
    if (r.full_keyboard) {
        spans.front().first = std::min(spans.front().first, stretch_lo);
        spans.back().second = std::max(spans.back().second, stretch_hi);
    }
    {
        std::string list;
        for (int root : roots) {
            list += " " + std::to_string(root);
        }
        say("  roots (%zu):%s\n", roots.size(), list.c_str());
        say("  keys %d-%d, %zu layers, %s, %s\n", spans.front().first, spans.back().second, r.layers.size(),
            r.mono ? "mono" : "stereo", r.sustain ? "looped" : "played out");
        if (r.full_keyboard) {
            say("  full keyboard: recorded keys %d-%d; the lowest zone (root %d) stretched down %d keys, the highest "
                "(root %d) up %d (at most %d semitones below a root, %d above)\n",
                b.recorded_lo, b.recorded_hi, roots.front(), b.recorded_lo - spans.front().first, roots.back(),
                spans.back().second - b.recorded_hi, roots.front() - spans.front().first,
                spans.back().second - roots.back());
        }
    }
    // Each sample processed (a file in several layers once: they share it).
    // A set's round robins (issue #254): its variations of each sample, the
    // zones of one key and layer in a round-robin group of their own.
    std::map<fs::path, std::size_t> processed;
    std::uint32_t next_group = 1;
    for (std::size_t i = 0; i < roots.size(); ++i) {
        for (std::size_t l = 0; l < r.layers.size(); ++l) {
            const Found& f = found.at({roots[i], l});
            const SampleSet& set = r.sets[f.set];
            const std::uint32_t group = set.round_robins > 1 ? next_group++ : 0;
            for (int variant = 0; variant < set.round_robins; ++variant) {
                Zone z;
                z.slot = i;
                z.variant = variant;
                z.group = group;
                z.set = f.set;
                z.root = set.fixed() ? roots[i] - set.shift : roots[i];
                z.layer = l;
                z.varispeed = r.varispeed_of(set);
                if (set.zone_lo >= 0) {
                    z.key_lo = set.zone_lo;
                    z.key_hi = set.zone_hi;
                } else if (!r.spread) {
                    z.key_lo = z.key_hi = roots[i];
                } else {
                    z.key_lo = spans[i].first;
                    z.key_hi = spans[i].second;
                }
                // The keys a loop is fitted to: the zone's recorded keys (a
                // stretched edge zone's far keys would only blur the fit).
                const int fit_lo = set.zone_lo < 0 && r.spread ? recorded[i].first : z.key_lo;
                const int fit_hi = set.zone_lo < 0 && r.spread ? recorded[i].second : z.key_hi;
                z.source = set.round_robins > 1 ? fs::path(f.file.string() + " rr" + std::to_string(variant + 1)) : f.file;
                z.layer_db = r.layers[l].gain_db;
                z.set_db = set.gain_db;
                if (set.pan) {
                    z.pan = *set.pan;
                } else if (r.pan_lo != 0.0 || r.pan_hi != 0.0) {
                    const double t = static_cast<double>(z.root - r.key_lo) / std::max(1, r.key_hi - r.key_lo);
                    z.pan = std::clamp(r.pan_lo + (r.pan_hi - r.pan_lo) * t, -1.0, 1.0);
                }
                if (const auto seen = processed.find(z.source); seen != processed.end()) {
                    const Zone& first = b.zones[seen->second];
                    z.shared = seen->second;
                    z.loop = first.loop;
                    z.lufs = first.lufs - first.layer_db + z.layer_db;
                    z.peak_db = first.peak_db - first.layer_db + z.layer_db;
                    z.side_db = first.side_db;
                    z.mono = first.mono;
                    z.source_click_db = first.source_click_db;
                    z.source_ripple_db = first.source_ripple_db;
                    z.steady = first.steady;
                    z.late = first.late;
                    z.cents = first.cents;
                    z.measured_cents = first.measured_cents;
                    z.seconds = first.seconds;
                    b.zones.push_back(std::move(z));
                    continue;
                }
                processed[z.source] = b.zones.size();
                SourceAudio src = source_audio(r, set, f, z);
                in::Audio a = std::move(src.audio);
                z.side_db = in::side_to_mid_db(a);
                if (r.mono) {
                    in::MonoAlignment m;
                    a = r.mono_align_ms > 0.0 ? in::to_mono_aligned(a, r.mono_align_ms, &m) : in::to_mono(a);
                    z.mono = m;
                }
                if (r.sustain && src.loop) {
                    // A bed, looped as made: seamless, no search (issue #254).
                    const in::Audio mono = in::to_mono(a);
                    z.steady = *src.loop;
                    z.loop.ok = true;
                    z.loop.start = src.loop->start;
                    z.loop.end = src.loop->end;
                    z.loop.correlation = 1.0;
                    z.source_click_db = in::click_score_db(mono.channels[0], a.rate, src.loop->start, src.loop->end);
                    z.source_ripple_db = in::ripple_db(mono.channels[0], a.rate, src.loop->start, src.loop->end);
                } else if (r.sustain) {
                    in::TrimSettings head = r.trim;
                    head.tail_db = -300.0;
                    head.max_seconds = 0.0;
                    const in::TrimResult t = in::find_trim(a, head);
                    a = in::cut(a, t.start, a.frames());
                    if (t.start > 0) {
                        in::fade_in(a, static_cast<std::int64_t>(a.rate * 0.001));
                    }
                    const in::Region steady = in::steady_region(a, r.steady_db);
                    z.steady = steady;
                    in::LoopSearch search;
                    search.region = steady;
                    search.min_length = static_cast<std::int64_t>(r.loop_min_s * a.rate);
                    search.max_length = static_cast<std::int64_t>(r.loop_max_s * a.rate);
                    search.crossfade = static_cast<std::int64_t>(r.loop_crossfade_ms * 0.001 * a.rate);
                    search.latest_end = static_cast<std::int64_t>(r.loop_end_s * a.rate);
                    // The sample's pitch (measured: its own tuning), for the loop's
                    // period counts at the zone's other keys, and its fine tune.
                    const in::Audio mono = in::to_mono(a);
                    double cents = 0.0;
                    {
                        const auto from = static_cast<std::size_t>(steady.start);
                        const auto n = std::min<std::size_t>(static_cast<std::size_t>(steady.length()),
                                                             static_cast<std::size_t>(a.rate));
                        if (const auto c = in::pitch_cents_near(std::span<const float>(mono.channels[0].data() + from, n), a.rate,
                                                                in::note_hz(z.root))) {
                            cents = *c;
                        }
                    }
                    z.measured_cents = cents;
                    z.cents = r.correction(cents);
                    search.period = a.rate / (in::note_hz(z.root) * std::exp2(cents / 1200.0));
                    // A VARISPEED zone's loop scales with the rate: whole
                    // periods at the root are whole at every key (ADR 0307).
                    for (int key = fit_lo; key <= fit_hi && !z.varispeed; ++key) {
                        if (key != z.root) {
                            search.ratios.push_back(std::exp2((key - z.root) / 12.0));
                        }
                    }
                    z.loop = in::find_loop(a, search);
                    if (!z.loop.ok) {
                        // No loop ends by end_seconds (the steady part starts late:
                        // a slow swell): the loop ends as early as one of the longest
                        // length fits after the steady part's start.
                        search.latest_end = steady.start + std::max<std::int64_t>(64, search.crossfade) + search.max_length;
                        z.loop = in::find_loop(a, search);
                        z.late = true;
                    }
                    if (!z.loop.ok) {
                        throw BuildError(r.name + ": no loop in " + z.source.filename().string() + " (steady " +
                                         std::to_string(static_cast<double>(steady.start) / a.rate) + "-" + std::to_string(static_cast<double>(steady.end) / a.rate) +
                                         " s)");
                    }
                    z.source_click_db = in::click_score_db(mono.channels[0], a.rate, steady.start, steady.end);
                    z.source_ripple_db = in::ripple_db(mono.channels[0], a.rate, steady.start, steady.end);
                    a = in::cut(a, 0, z.loop.end);
                } else {
                    in::TrimSettings t = r.trim;
                    t.max_seconds = r.max_seconds_at(z.root);
                    in::TrimResult result;
                    a = in::trim(a, t, &result);
                    z.tail_cut = result.tail_cut;
                    // The pitch, measured past the strike (100-500 ms).
                    const in::Audio mono = in::to_mono(a);
                    const auto from = std::min<std::size_t>(mono.channels[0].size(), static_cast<std::size_t>(0.1 * a.rate));
                    const auto n = std::min<std::size_t>(mono.channels[0].size() - from, static_cast<std::size_t>(0.4 * a.rate));
                    if (!r.pitched) {
                        // a drum: no pitch to measure
                    } else if (const auto m = measure_cents(r, std::span<const float>(mono.channels[0].data() + from, n),
                                                            a.rate, z.root)) {
                        z.measured_cents = *m;
                        z.cents = r.correction(*m);
                    }
                    z.capped = result.capped;
                }
                // As played: the zone's gain (the layer's) on top, a mono sample on
                // both channels.
                z.lufs = in::loudest_momentary_lufs(a) + (a.channel_count() == 1 ? 10.0 * std::log10(2.0) : 0.0) +
                         z.layer_db;
                z.peak_db = in::db_of_gain(in::peak(a)) + z.layer_db;
                z.seconds = static_cast<double>(a.frames()) / a.rate;
                z.audio = std::move(a);
                b.zones.push_back(std::move(z));
            }
        }
    }
    // Levels: one gain for the whole instrument, so the layers keep their
    // relation (the recipe's layer gains on top); with even_layers, each
    // key's softer layers first set to its loudest layer's level, so the
    // layer gains alone set their relation (a drum's recorded layers can span
    // 30 dB); with even_keys_db, each sample by up to that much toward its
    // layer's median level, so the keys match and each layer's median stays
    // where it was. A set's gain_db comes after the evening (a drum kit's
    // balance between its pieces).
    const std::size_t top = r.layers.size() - 1;
    std::vector<double> even(b.zones.size(), 0.0);
    // The same root's loudest layer (the same round robin, else its first).
    const auto loudest_layer = [&](std::size_t k) -> const Zone& {
        const Zone& z = b.zones[k];
        const Zone* first = nullptr;
        for (const Zone& o : b.zones) {
            if (o.slot == z.slot && o.layer == top) {
                if (o.variant == z.variant) {
                    return o;
                }
                first = first != nullptr ? first : &o;
            }
        }
        return first != nullptr ? *first : z;
    };
    if (r.even_layers) {
        double most = 0.0;
        for (std::size_t k = 0; k < b.zones.size(); ++k) {
            const Zone& loud = loudest_layer(k);
            even[k] = (loud.lufs - loud.layer_db) - (b.zones[k].lufs - b.zones[k].layer_db);
            most = std::max(most, std::abs(even[k]));
        }
        say("  layers evened to each key's loudest: at most %.1f dB\n", most);
    }
    if (r.even_keys_db > 0.0) {
        double most = 0.0;
        for (std::size_t l = 0; l < r.layers.size(); ++l) {
            std::vector<double> levels;
            for (std::size_t k = 0; k < b.zones.size(); ++k) {
                if (b.zones[k].layer == l) {
                    levels.push_back(b.zones[k].lufs + even[k]);
                }
            }
            std::sort(levels.begin(), levels.end());
            const double median = levels[levels.size() / 2];
            for (std::size_t k = 0; k < b.zones.size(); ++k) {
                if (b.zones[k].layer == l) {
                    const double move =
                        std::clamp(median - (b.zones[k].lufs + even[k]), -r.even_keys_db, r.even_keys_db);
                    even[k] += move;
                    most = std::max(most, std::abs(move));
                }
            }
        }
        say("  keys evened toward each layer's median: at most %.1f dB\n", most);
    }
    // A round-robin group moves as one (issue #254): its variations keep
    // their levels against each other, the group moved by its mean.
    {
        std::map<std::uint32_t, std::pair<double, int>> moves;
        for (std::size_t k = 0; k < b.zones.size(); ++k) {
            if (b.zones[k].group != 0) {
                auto& [sum, count] = moves[b.zones[k].group];
                sum += even[k];
                ++count;
            }
        }
        for (std::size_t k = 0; k < b.zones.size(); ++k) {
            if (b.zones[k].group != 0) {
                const auto& [sum, count] = moves[b.zones[k].group];
                even[k] = sum / count;
            }
        }
    }
    for (std::size_t k = 0; k < b.zones.size(); ++k) {
        even[k] += b.zones[k].set_db;
    }
    double peak_max = -300.0;
    std::vector<double> top_levels;
    for (std::size_t k = 0; k < b.zones.size(); ++k) {
        peak_max = std::max(peak_max, b.zones[k].peak_db + even[k]);
        if (b.zones[k].layer == top) {
            top_levels.push_back(b.zones[k].lufs + even[k]);
        }
    }
    std::sort(top_levels.begin(), top_levels.end());
    const double top_median = top_levels[top_levels.size() / 2];
    const double by_level = r.target_lufs - top_median;
    const double by_peak = r.peak_db - peak_max;
    const double instrument_db = std::min(by_level, by_peak);
    say("  instrument gain %+.1f dB (%s: the loudest layer's median %.1f LUFS -> %.1f, the peak %.1f dBFS -> %.1f)\n",
        instrument_db, by_level <= by_peak ? "by level" : "held by the peak", top_median, top_median + instrument_db,
        peak_max, peak_max + instrument_db);
    // Each sample's whole gain (the instrument's, its layer's, its key's) baked
    // into its audio, so it is stored at the level it plays at (never over the
    // peak); a zone sharing another's sample gets the difference as its gain.
    // Ogg encoded, decoded back: the decoded audio is the zone's.
    for (std::size_t k = 0; k < b.zones.size(); ++k) {
        Zone& z = b.zones[k];
        z.gain_db = instrument_db + even[k] + z.layer_db;
        z.lufs += instrument_db + even[k];
        z.peak_db += instrument_db + even[k];
        if (z.shared) {
            const Zone& first = b.zones[*z.shared];
            z.sample = first.sample;
            z.zone_db = z.gain_db - first.gain_db;
            continue;
        }
        in::apply_gain(z.audio, in::gain_of_db(z.gain_db));
        z.ogg = encode_ogg(z.audio, 6);
        const in::Audio decoded = decode_ogg(z.ogg);
        if (decoded.frames() != z.audio.frames() || decoded.channel_count() != z.audio.channel_count()) {
            throw BuildError(r.name + ": " + z.source.filename().string() + " decodes to " +
                             std::to_string(decoded.frames()) + " frames, not " + std::to_string(z.audio.frames()));
        }
        z.sample = to_sample(decoded);
        b.ogg_bytes += z.ogg.getSize();
        b.decoded_bytes += decoded.float_bytes();
        z.audio = {}; // let go
    }
    // One-pitch sets (issue #260): each zone a zone per key, every key at its
    // own root, sharing the zone's sample (its gain, pan and loop).
    if (std::any_of(r.sets.begin(), r.sets.end(), [](const SampleSet& s) { return s.one_pitch; })) {
        std::vector<in::LaidZone> laid;
        for (const Zone& z : b.zones) {
            laid.push_back({z.key_lo, z.key_hi, z.root, z.group, r.sets[z.set].one_pitch, 0});
        }
        laid = in::lay_out_one_pitch(std::move(laid), next_group);
        const std::size_t count = b.zones.size();
        for (std::size_t k = 0; k < laid.size(); ++k) {
            if (k >= count) {
                const Zone& from = b.zones[laid[k].of];
                Zone c = from;
                c.ogg = {};
                c.shared = from.shared ? *from.shared : laid[k].of;
                c.one_pitch_copy = true;
                b.zones.push_back(std::move(c));
            }
            Zone& z = b.zones[k];
            z.key_lo = laid[k].key_lo;
            z.key_hi = laid[k].key_hi;
            z.root = laid[k].root;
            z.group = laid[k].group;
        }
        say("  one pitch: %zu zones, a key each at its own root (%zu of them sharing another key's sample)\n",
            b.zones.size(), b.zones.size() - count);
    }
    // Round robins (issue #254): how far apart each group's variations are.
    {
        std::map<std::uint32_t, std::pair<double, double>> levels; // group -> its quietest, loudest LUFS
        std::map<std::uint32_t, int> sizes;
        for (const Zone& z : b.zones) {
            if (z.group == 0) {
                continue;
            }
            const auto it = levels.try_emplace(z.group, z.lufs, z.lufs).first;
            it->second.first = std::min(it->second.first, z.lufs);
            it->second.second = std::max(it->second.second, z.lufs);
            ++sizes[z.group];
        }
        if (!levels.empty()) {
            double widest = 0.0;
            int fewest = 1000;
            int most = 0;
            for (const auto& [g, lv] : levels) {
                widest = std::max(widest, lv.second - lv.first);
                fewest = std::min(fewest, sizes[g]);
                most = std::max(most, sizes[g]);
            }
            say("  round robins: %zu groups of %d-%d variations; a group's levels at most %.1f dB apart\n",
                levels.size(), fewest, most, widest);
        }
    }
    // The stretched keys (full_keyboard, ADR 0292, 0293): a copy shifted far
    // peaks higher than its sample (a timpani 5 octaves up: +8 dBFS). Each
    // stretched key's copy is rendered as the pitch cache renders it (the
    // same shifter, settings and seed) and its peak measured; the stretched
    // keys go in bands of an octave outward from the recorded range, and a
    // band whose loudest copy would pass the recipe's peak_db becomes a zone
    // of its own (the same sample, root and loop) with its gain trimmed by
    // the difference. The bands that need no trim stay in the edge zone.
    if (r.full_keyboard) {
        const auto measured_at = std::chrono::steady_clock::now();
        std::vector<Zone> bands;
        std::size_t copies = 0;
        double loudest = -300.0;
        double most_trim = 0.0;
        for (std::size_t k = 0; k < b.zones.size(); ++k) {
            Zone& z = b.zones[k];
            if (z.varispeed) {
                continue; // no copies: its stretched keys play the sample itself at the rate (ADR 0307)
            }
            for (const bool below : {true, false}) {
                const int from = below ? z.key_lo : std::max(z.key_lo, b.recorded_hi + 1);
                const int to = below ? std::min(z.key_hi, b.recorded_lo - 1) : z.key_hi;
                if (from > to) {
                    continue;
                }
                // Each band's trim, from the recorded range outward.
                const int count = (to - from) / 12 + 1;
                std::vector<double> trims(static_cast<std::size_t>(count), 0.0);
                for (int key = from; key <= to; ++key) {
                    const int band = below ? (b.recorded_lo - 1 - key) / 12 : (key - b.recorded_hi - 1) / 12;
                    const auto copy = e::render_pitch_shifted(
                        *z.sample, static_cast<double>(key - z.root) - z.cents / 100.0, e::PitchCacheSettings{}.render);
                    float peak = 0.0f;
                    for (std::uint32_t c = 0; c < copy->channel_count(); ++c) {
                        const float* x = copy->channel(c);
                        for (std::int64_t i = 0; i < copy->frames(); ++i) {
                            peak = std::max(peak, std::abs(x[i]));
                        }
                    }
                    const double peak_db = in::db_of_gain(peak) + z.zone_db;
                    loudest = std::max(loudest, peak_db);
                    ++copies;
                    trims[static_cast<std::size_t>(band)] =
                        std::min(trims[static_cast<std::size_t>(band)], std::floor((r.peak_db - peak_db) * 10.0) / 10.0);
                }
                // The edge zone keeps its untrimmed bands next to the
                // recorded range; from the first trimmed band outward, each
                // band (or a run of bands with the same trim) is a zone.
                int keep = 0;
                while (keep < count && trims[static_cast<std::size_t>(keep)] == 0.0) {
                    ++keep;
                }
                for (int band = keep; band < count;) {
                    int last = band;
                    while (last + 1 < count && trims[static_cast<std::size_t>(last + 1)] == trims[static_cast<std::size_t>(band)]) {
                        ++last;
                    }
                    Zone extra = z;
                    extra.audio = {};
                    extra.ogg = {};
                    extra.shared = z.shared ? *z.shared : k;
                    extra.band_trim_db = trims[static_cast<std::size_t>(band)];
                    extra.zone_db = z.zone_db + trims[static_cast<std::size_t>(band)];
                    if (below) {
                        extra.key_hi = b.recorded_lo - 1 - 12 * band;
                        extra.key_lo = std::max(from, b.recorded_lo - 12 * (last + 1));
                    } else {
                        extra.key_lo = b.recorded_hi + 1 + 12 * band;
                        extra.key_hi = std::min(to, b.recorded_hi + 12 * (last + 1));
                    }
                    most_trim = std::min(most_trim, trims[static_cast<std::size_t>(band)]);
                    bands.push_back(std::move(extra));
                    band = last + 1;
                }
                if (keep < count) {
                    if (below) {
                        z.key_lo = b.recorded_lo - 12 * keep;
                    } else {
                        z.key_hi = b.recorded_hi + 12 * keep;
                    }
                }
            }
        }
        for (Zone& extra : bands) {
            b.zones.push_back(std::move(extra));
        }
        say("  stretched keys: %zu copies measured, the loudest %.1f dBFS; %zu bands trimmed (at most %.1f dB) to "
            "keep them under %.1f dBFS (%.1f s)\n",
            copies, loudest, bands.size(), most_trim, r.peak_db,
            std::chrono::duration<double>(std::chrono::steady_clock::now() - measured_at).count());
    }
    // The sound: the recipe's settings, A the keymap.
    e::SetState state = sound_state(r);
    std::vector<e::KeymapZone> keymap;
    for (const auto& z : b.zones) {
        e::KeymapZone k;
        k.sample = z.sample;
        k.key_lo = static_cast<std::uint8_t>(z.key_lo);
        k.key_hi = static_cast<std::uint8_t>(z.key_hi);
        k.vel_lo = static_cast<std::uint8_t>(r.layers[z.layer].vel_lo);
        k.vel_hi = static_cast<std::uint8_t>(r.layers[z.layer].vel_hi);
        k.root_key = static_cast<std::uint8_t>(z.root);
        k.fine_tune_cents = -z.cents; // + raises the pitch
        k.gain_db = z.zone_db;
        k.pan = z.pan;
        k.group = z.group;
        k.varispeed = z.varispeed;
        if (r.sustain) {
            k.loop.on = true;
            k.loop.start = z.loop.start;
            k.loop.end = z.loop.end;
            k.loop.crossfade_ms = r.loop_crossfade_ms;
        }
        keymap.push_back(std::move(k));
    }
    if (keymap.size() > e::Keymap::max_zones) {
        throw BuildError(r.name + ": " + std::to_string(keymap.size()) + " zones, more than a keymap holds");
    }
    state.tracks[0].a = e::SetSound{};
    state.tracks[0].a.keymap = std::move(keymap);
    b.sound_file = out_dir / "sounds" / r.file;
    fs::create_directories(b.sound_file.parent_path());
    write_sound(b.sound_file, state, b.zones);
    b.file_bytes = fs::file_size(b.sound_file);
    // Read back as the app reads it.
    auto read = p::SetFile::read_sound(b.sound_file);
    if (!read) {
        throw BuildError(r.name + ": the written sound doesn't read back: " + read.reason);
    }
    b.state = *read.state;
    if (b.state.tracks.empty() || b.state.tracks[0].a.keymap.size() != b.zones.size()) {
        throw BuildError(r.name + ": the sound read back hasn't every zone");
    }
    // The report: sizes and the samples.
    detail("  samples (root, layer, file, seconds, baked gain, zone gain, LUFS as played at vel 127, peak, side; loop: start, length, seam correlation, level difference):\n");
    for (const auto& z : b.zones) {
        detail("    %3d %-6s %-40s %5.2f s %+6.1f dB %+5.1f dB %6.1f LUFS %6.1f dBFS side %6.1f mono lag %+3lld corr %.2f (plain %.2f)", z.root,
               r.layers[z.layer].name.c_str(), z.source.filename().string().c_str(), z.seconds, z.gain_db, z.zone_db, z.lufs,
               z.peak_db, z.side_db, static_cast<long long>(z.mono.lag), z.mono.correlation, z.mono.plain_correlation);
        if (r.sustain) {
            const double sr = z.sample->sample_rate();
            detail("  steady %.2f-%.2f s loop %.3f +%.3f s corr %.4f level %+.2f dB phase %.3f%s",
                   static_cast<double>(z.steady.start) / sr, static_cast<double>(z.steady.end) / sr,
                   static_cast<double>(z.loop.start) / sr, static_cast<double>(z.loop.end - z.loop.start) / sr,
                   z.loop.correlation, z.loop.level_diff_db, z.loop.phase_error, z.late ? " (late)" : "");
        }
        if (z.band_trim_db) {
            detail(" (keys %d-%d, stretched, trimmed %.1f dB)\n", z.key_lo, z.key_hi, *z.band_trim_db);
        } else {
            detail("%s\n", z.shared ? " (shared)" : "");
        }
    }
    double seconds = 0.0;
    double longest = 0.0;
    std::vector<double> sides;
    std::size_t tails = 0;
    std::size_t capped = 0;
    std::size_t bands = 0;
    std::size_t copies = 0;
    for (const auto& z : b.zones) {
        if (z.band_trim_db) {
            ++bands; // its edge zone's sample, counted there
            continue;
        }
        if (z.one_pitch_copy) {
            ++copies; // its zone's sample, counted there
            continue;
        }
        seconds += z.shared ? 0.0 : z.seconds;
        longest = std::max(longest, z.seconds);
        sides.push_back(z.side_db);
        tails += z.tail_cut ? 1 : 0;
        capped += z.capped ? 1 : 0;
    }
    std::sort(sides.begin(), sides.end());
    say("  %zu zones (%zu of them trimmed bands of stretched keys, %zu one-pitch keys), %.0f s of audio (longest %.1f s); the sources' stereo side against their mid "
        "%+.1f dB (median; %+.1f at the widest)\n",
        b.zones.size(), bands, copies, seconds, longest, sides[sides.size() / 2], sides.back());
    {
        const auto vs = static_cast<std::size_t>(
            std::count_if(b.zones.begin(), b.zones.end(), [](const Zone& z) { return z.varispeed; }));
        say("  repitch: %s\n", vs == 0                ? "the pitch cache's copies (every zone)"
                               : vs == b.zones.size() ? "VARISPEED (every zone: the sample at the pitch ratio, no copies)"
                                                      : (std::to_string(vs) + " of " + std::to_string(b.zones.size()) +
                                                         " zones VARISPEED, the others the pitch cache's copies")
                                                            .c_str());
    }
    if (r.mono) {
        std::vector<double> plain;
        std::vector<double> aligned;
        double lag_ms = 0.0;
        for (const auto& z : b.zones) {
            plain.push_back(z.mono.plain_correlation);
            aligned.push_back(z.mono.correlation);
            lag_ms = std::max(lag_ms, std::abs(static_cast<double>(z.mono.lag)) * 1000.0 / z.sample->sample_rate());
        }
        std::sort(plain.begin(), plain.end());
        std::sort(aligned.begin(), aligned.end());
        say("  to mono, the channels lined up (at most %.2f ms apart): L/R correlation %.2f median, %.2f worst (a plain "
            "sum's: %.2f, %.2f)\n",
            lag_ms, aligned[aligned.size() / 2], aligned.front(), plain[plain.size() / 2], plain.front());
    }
    if (!r.sustain) {
        say("  tails cut at %.0f dB: %zu, capped by max_seconds (faded): %zu\n", r.trim.tail_db, tails, capped);
    }
    say("  sizes: decoded %.1f MB, Ogg %.1f MB, %s %.1f MB\n", static_cast<double>(b.decoded_bytes) / 1e6,
        static_cast<double>(b.ogg_bytes) / 1e6, r.file.c_str(), static_cast<double>(b.file_bytes) / 1e6);
    if (b.decoded_bytes > budget_bytes) {
        fail("%s: %.1f MB decoded, over the %.0f MB budget", r.name.c_str(), static_cast<double>(b.decoded_bytes) / 1e6,
             static_cast<double>(budget_bytes) / 1e6);
    }
    {
        double lo_c = 0.0;
        double hi_c = 0.0;
        double most = 0.0;
        std::size_t measured = 0;
        std::size_t corrected = 0;
        for (const auto& z : b.zones) {
            if (z.band_trim_db || z.one_pitch_copy) {
                continue;
            }
            if (z.measured_cents) {
                lo_c = std::min(lo_c, *z.measured_cents);
                hi_c = std::max(hi_c, *z.measured_cents);
                ++measured;
            }
            most = std::max(most, std::abs(z.cents));
            corrected += z.cents != 0.0 ? 1 : 0;
        }
        say("  the samples' pitch: %+.0f..%+.0f cents (%zu of %zu measured); fine tune %s: %zu zones, at most %.0f cents\n",
            lo_c, hi_c, measured, b.zones.size() - bands - copies,
            r.tune ? "to the pitch" : r.tune_limit_cents > 0.0 ? ("past +-" + std::to_string(static_cast<int>(r.tune_limit_cents)) + " cents").c_str() : "none",
            corrected, most);
    }
    if (r.sustain) {
        std::vector<double> corr;
        double level_worst = 0.0;
        double source_click = 0.0;
        double length_min = 1e9;
        double length_max = 0.0;
        double steady_latest = 0.0;
        std::size_t late = 0;
        for (const auto& z : b.zones) {
            steady_latest = std::max(steady_latest, static_cast<double>(z.steady.start) / z.sample->sample_rate());
            late += !z.shared && z.late ? 1 : 0;
            corr.push_back(z.loop.correlation);
            level_worst = std::max(level_worst, std::abs(z.loop.level_diff_db));
            source_click = std::max(source_click, z.source_click_db);
            const double len = static_cast<double>(z.loop.end - z.loop.start) / z.sample->sample_rate();
            length_min = std::min(length_min, len);
            length_max = std::max(length_max, len);
        }
        std::sort(corr.begin(), corr.end());
        say("  loops: %.2f-%.2f s long, X-Fade %.0f ms; seam correlation worst %.4f, median %.4f; seam level "
            "difference at most %.2f dB; the sources' own click score at most %.1f dB\n",
            length_min, length_max, r.loop_crossfade_ms, corr.front(), corr[corr.size() / 2], level_worst,
            source_click);
        say("  steady parts start by %.2f s; loops ending past %.1f s (a late steady part): %zu\n", steady_latest,
            r.loop_end_s, late);
    }
    say("  built in %.1f s\n",
        std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
    return b;
}

// ---- the checks by rendering -----------------------------------------------------------

struct Renderer {
    std::unique_ptr<e::Engine> engine;
    double rate = 44100.0;
    static constexpr std::uint32_t block = 512;
    std::vector<float> l = std::vector<float>(block);
    std::vector<float> r = std::vector<float>(block);

    Renderer(const e::SetState& sound, double sample_rate, bool fx)
    {
        rate = sample_rate;
        e::EngineConfig config;
        config.pitch_cache.background = false;
        config.sound_shaper.background = false;
        config.key_analyzer.background = false;
        config.take_copier_background = false;
        engine = std::make_unique<e::Engine>(config);
        engine->set_master_limit_on(false); // a clip must show
        engine->prepare(rate, block);
        e::SetChannel channel = sound.channels.empty() ? e::SetChannel{} : sound.channels[0];
        channel.fx.bypass = !fx;
        if (!engine->restore_track(0, sound.tracks[0]) || !engine->restore_track_channel(0, channel) ||
            !engine->restore_modulator_bank(sound.modulators)) {
            throw BuildError("the engine refused the sound");
        }
        run(block * 4, nullptr, nullptr);
        // Every key (a keymap caches only played and requested keys, ADR
        // 0294): the checks play copies, and every copy must fit the budget.
        std::vector<std::uint8_t> every_key(128);
        for (std::size_t k = 0; k < every_key.size(); ++k) {
            every_key[k] = static_cast<std::uint8_t>(k);
        }
        engine->request_pitch_keys(0, every_key);
        (void)engine->pitch_cache(0, e::SoundSlot::a).render_all();
    }

    // The sound's TRACK FX on or bypassed, then a second of silence: one
    // engine (and one render of the pitch cache) for the dry checks, the wet
    // ones and the demo.
    void set_fx(const e::SetState& sound, bool fx)
    {
        e::SetChannel channel = sound.channels.empty() ? e::SetChannel{} : sound.channels[0];
        channel.fx.bypass = !fx;
        if (!engine->restore_track_channel(0, channel)) {
            throw BuildError("the engine refused the sound's channel");
        }
        run(static_cast<std::int64_t>(rate), nullptr, nullptr);
    }

    void run(std::int64_t frames, std::vector<float>* left, std::vector<float>* right)
    {
        float* outputs[] = {l.data(), r.data()};
        for (std::int64_t done = 0; done < frames; done += block) {
            engine->render(outputs, 2, block);
            if (left != nullptr) {
                left->insert(left->end(), l.begin(), l.end());
                right->insert(right->end(), r.begin(), r.end());
            }
            e::Event ev{};
            while (engine->pop_event(ev)) {
            }
        }
    }

    // A note held `hold` seconds, then `tail` seconds after its note off.
    void note(int key, int velocity, double hold, double tail, std::vector<float>& left, std::vector<float>& right)
    {
        left.clear();
        right.clear();
        if (!engine->push_command(e::Command::make_note_on(static_cast<std::uint8_t>(key),
                                                           static_cast<float>(velocity) / 127.0f, 0, 0))) {
            throw BuildError("command queue full");
        }
        run(static_cast<std::int64_t>(hold * rate), &left, &right);
        if (!engine->push_command(e::Command::make_note_off(static_cast<std::uint8_t>(key), 0, 0))) {
            throw BuildError("command queue full");
        }
        run(static_cast<std::int64_t>(tail * rate), &left, &right);
    }
};

in::Audio stereo(const std::vector<float>& left, const std::vector<float>& right, double rate)
{
    in::Audio a;
    a.rate = rate;
    a.channels = {left, right};
    return a;
}

void check(const Recipe& r, const Built& b, const fs::path& out_dir, bool demo)
{
    const auto started = std::chrono::steady_clock::now();
    const auto& zones = b.state.tracks[0].a.keymap;
    // The engine at 48 kHz, the usual device rate: the samples (44.1 kHz)
    // play at their own rate through it, as in the app.
    const double rate = 48000.0;
    const double sr = zones.front().sample->sample_rate();
    Renderer dry(b.state, rate, false);
    // After the note off: the release, or the longest sample when that ends
    // first (a drum's long release lets it ring out).
    double longest = 0.0;
    for (const auto& z : zones) {
        longest = std::max(longest, static_cast<double>(z.sample->frames()) / z.sample->sample_rate());
    }
    const double release =
        std::clamp(static_cast<double>(b.state.tracks[0].amp.release_seconds), 0.05, std::max(0.05, longest));
    const double tail = release + 0.25;
    const double amp_attack = std::max(0.0, static_cast<double>(b.state.tracks[0].amp.attack_seconds));
    const int lo = std::min_element(zones.begin(), zones.end(), [](const auto& x, const auto& y) {
                       return x.key_lo < y.key_lo;
                   })->key_lo;
    const int hi = std::max_element(zones.begin(), zones.end(), [](const auto& x, const auto& y) {
                       return x.key_hi < y.key_hi;
                   })->key_hi;
    // The recorded keys are checked as in ADR 0289; the stretched ones
    // (full_keyboard, ADR 0292) must sound, not clip and loop cleanly.
    const int rec_lo = r.full_keyboard ? b.recorded_lo : lo;
    const int rec_hi = r.full_keyboard ? b.recorded_hi : hi;
    const auto recorded = [&](int key) { return key >= rec_lo && key <= rec_hi; };
    struct Row {
        bool mapped = false; // a zone plays it (a kit's gaps don't)
        int shift = 0;       // semitones from the zone's root (the zone that plays it)
        double lufs = -300.0;
        double peak_db = -300.0;
        std::optional<double> cents;
        double click_db = 0.0;
        double ripple_db = 0.0;
        double source_ripple_db = 0.0; // the zone's source's own, over its steady part
        // A looped note's own click score in a window with no seam (its
        // steady part up to the first X-Fade, as played at this key): what
        // the held note's is measured against (ADR 0293, 0307).
        double own_click_db = 0.0;
        // Its own ripple over its first pass (the loop's start to its first
        // X-Fade): the far keys' ripple is measured against it (ADR 0293).
        double own_ripple_db = 0.0;
    };
    std::vector<std::vector<Row>> rows(r.layers.size(), std::vector<Row>(static_cast<std::size_t>(hi - lo + 1)));
    std::vector<float> left;
    std::vector<float> right;
    const auto mapped = [&](int key, int vel) {
        return std::any_of(zones.begin(), zones.end(), [&](const auto& z) {
            return key >= z.key_lo && key <= z.key_hi && vel >= z.vel_lo && vel <= z.vel_hi;
        });
    };
    std::size_t silent = 0;
    std::size_t quiet = 0;      // stretched keys under -50 LUFS that do play (peak over -60 dBFS)
    int quiet_top_key = -1;
    double quiet_peak_db = 0.0; // their lowest peak
    std::size_t notes = 0;
    for (std::size_t l = 0; l < r.layers.size(); ++l) {
        const int vel = r.layers[l].vel_hi;
        for (int key = lo; key <= hi; ++key) {
            if (!mapped(key, vel)) {
                continue;
            }
            ++notes;
            rows[l][static_cast<std::size_t>(key - lo)].mapped = true;
            // The zone that plays it, for a looped sound's hold. A key of a
            // cached zone plays a copy of the sample's own length and timing
            // (the pitch cache keeps the duration), so the loop lies at the
            // same seconds at every key; a VARISPEED zone's key plays the
            // sample at the pitch ratio (ADR 0307, 0308), its loop and X-Fade
            // (sample frames) at the sample's seconds over that ratio.
            double hold = r.hold_s;
            double loop_from = 0.0;
            double first_seam = 0.0; // the first X-Fade's start
            double steady_from = 0.0; // the sample's steady part's start
            double speed = 1.0;       // the sample's seconds per second played
            double source_ripple = 0.0;
            Row& row = rows[l][static_cast<std::size_t>(key - lo)];
            for (std::size_t k = 0; k < zones.size(); ++k) {
                const auto& z = zones[k];
                if (key >= z.key_lo && key <= z.key_hi && vel >= z.vel_lo && vel <= z.vel_hi) {
                    row.shift = key - static_cast<int>(z.root_key);
                    speed = z.varispeed ? std::exp2((row.shift + z.fine_tune_cents / 100.0) / 12.0) : 1.0;
                    if (z.loop.on) {
                        const double loop_len = static_cast<double>(z.loop.end - z.loop.start) / sr / speed;
                        const double xfade = z.loop.crossfade_ms * 0.001 / speed;
                        hold = std::max(hold, static_cast<double>(z.loop.end) / sr / speed + 2.2 * loop_len + 0.3);
                        // From the steady part (the X-Fade before the loop's start lies in it).
                        loop_from = static_cast<double>(z.loop.start) / sr / speed - xfade;
                        first_seam = static_cast<double>(z.loop.end) / sr / speed - xfade;
                        steady_from = static_cast<double>(b.zones[k].steady.start) / sr / speed;
                        source_ripple = b.zones[k].source_ripple_db;
                    }
                }
            }
            dry.note(key, vel, hold, tail, left, right);
            const in::Audio a = stereo(left, right, rate);
            row.lufs = in::loudest_momentary_lufs(a);
            row.peak_db = in::db_of_gain(in::peak(a));
            std::vector<float> mono(left.size());
            for (std::size_t i = 0; i < left.size(); ++i) {
                mono[i] = 0.5f * (left[i] + right[i]);
            }
            if (r.pitched) {
                const auto at = static_cast<std::size_t>(0.12 * rate);
                const auto n = std::min<std::size_t>(mono.size() - at, static_cast<std::size_t>(0.35 * rate));
                row.cents = measure_cents(r, std::span<const float>(mono.data() + at, n), rate, key);
            }
            if (r.sustain) {
                // Past the note's start: 0.4 s, the sample's own attack
                // scaled with a VARISPEED key's rate (not under the AMP's).
                const double settle = std::max(0.4 / speed, std::min(0.4, amp_attack + 0.05));
                const auto from = static_cast<std::int64_t>(std::max(settle, loop_from) * rate);
                const auto to = static_cast<std::int64_t>((hold - 0.05) * rate);
                const auto seam = std::min(to, static_cast<std::int64_t>(first_seam * rate));
                // The click score over several passes against the same
                // note's own in its steady part before the first X-Fade (no
                // seam in it): what the seam adds (ADR 0307).
                const auto own_from = std::min(seam, static_cast<std::int64_t>(std::max(settle, steady_from) * rate));
                const in::ClickExcess c = in::click_excess(mono, rate, {from, to}, {own_from, seam});
                row.click_db = c.held_db;
                row.own_click_db = c.own_db;
                row.ripple_db = in::ripple_db(mono, rate, from, to);
                row.source_ripple_db = source_ripple;
                row.own_ripple_db = in::ripple_db(mono, rate, from, seam);
                if (debug_key == key) {
                    std::printf("key %d layer %s: from %.2f s to %.2f s, 50 ms RMS (dB):", key, r.layers[l].name.c_str(),
                                static_cast<double>(from) / rate, static_cast<double>(to) / rate);
                    const auto w = static_cast<std::int64_t>(0.05 * rate);
                    for (std::int64_t t0 = from; t0 + w <= to; t0 += w) {
                        double s = 0.0;
                        for (std::int64_t i = t0; i < t0 + w; ++i) {
                            s += static_cast<double>(mono[static_cast<std::size_t>(i)]) * mono[static_cast<std::size_t>(i)];
                        }
                        std::printf(" %.1f", 10.0 * std::log10(s / static_cast<double>(w) + 1e-30));
                    }
                    std::printf("\n");
                    // The loudest 2 ms second-difference windows (where a click is).
                    const auto cw = static_cast<std::int64_t>(0.002 * rate);
                    std::vector<std::pair<double, double>> wins;
                    for (std::int64_t t0 = std::max<std::int64_t>(from, 2); t0 + cw <= to; t0 += cw) {
                        double s = 0.0;
                        for (std::int64_t i = t0; i < t0 + cw; ++i) {
                            const double d2 = static_cast<double>(mono[static_cast<std::size_t>(i)]) -
                                              2.0 * mono[static_cast<std::size_t>(i - 1)] + mono[static_cast<std::size_t>(i - 2)];
                            s += d2 * d2;
                        }
                        wins.emplace_back(s, static_cast<double>(t0) / rate);
                    }
                    std::sort(wins.rbegin(), wins.rend());
                    std::printf("  loudest click windows (s, dB over the median):");
                    const double med = wins[wins.size() / 2].first;
                    for (std::size_t i = 0; i < std::min<std::size_t>(12, wins.size()); ++i) {
                        std::printf(" %.3f (%.1f)", wins[i].second, 10.0 * std::log10(wins[i].first / med));
                    }
                    std::printf("\n");
                }
            }
            char stretched_note[96] = "";
            if (!recorded(key)) {
                std::snprintf(stretched_note, sizeof stretched_note, " stretched %+d st", row.shift);
                if (r.sustain) {
                    std::snprintf(stretched_note, sizeof stretched_note,
                                  " stretched %+d st (first pass: ripple %.1f dB)", row.shift, row.own_ripple_db);
                }
            }
            char click_note[64] = "";
            if (r.sustain) {
                std::snprintf(click_note, sizeof click_note, " (own %4.1f, %+5.1f)", row.own_click_db,
                              row.click_db - row.own_click_db);
            }
            detail("    key %3d layer %-6s vel %3d: %6.1f LUFS peak %6.1f dBFS pitch %s click %5.1f dB%s ripple %5.1f dB (source %4.1f)%s\n", key,
                   r.layers[l].name.c_str(), vel, row.lufs, row.peak_db,
                   row.cents ? (std::to_string(static_cast<int>(std::lround(*row.cents))) + " c").c_str() : "-",
                   row.click_db, click_note, row.ripple_db, row.source_ripple_db, stretched_note);
            // Silent: under -50 LUFS. A stretched key far down can sit there
            // with its partials under 30 Hz, where the loudness weighting
            // counts almost nothing: it is counted as quiet if its peak shows
            // it plays (over -60 dBFS), silent only if it doesn't.
            if (row.lufs < -50.0) {
                if (recorded(key) || row.peak_db < -60.0) {
                    ++silent;
                } else {
                    ++quiet;
                    quiet_top_key = std::max(quiet_top_key, key);
                    quiet_peak_db = std::min(quiet_peak_db, row.peak_db);
                }
            }
        }
    }
    // Every key sounds, in tune, unclipped.
    say("  render (dry, 48 kHz, keys %d-%d, each layer at the top of its velocities): ", lo, hi);
    double peak_worst = -300.0;
    double cents_worst = 0.0;
    int cents_key = -1;
    std::size_t no_pitch = 0;
    std::size_t recorded_notes = 0;
    // The stretched keys: reported (their pitch and level aren't failed).
    std::size_t stretched_notes = 0;
    std::size_t stretched_no_pitch = 0;
    double stretched_cents = 0.0;
    int stretched_cents_key = -1;
    double stretched_peak = -300.0;
    int stretched_peak_key = -1;
    double quietest = 300.0;
    int quietest_key = -1;
    for (std::size_t l = 0; l < r.layers.size(); ++l) {
        for (int key = lo; key <= hi; ++key) {
            const Row& row = rows[l][static_cast<std::size_t>(key - lo)];
            if (!row.mapped) {
                continue;
            }
            peak_worst = std::max(peak_worst, row.peak_db);
            if (row.lufs < quietest) {
                quietest = row.lufs;
                quietest_key = key;
            }
            if (!recorded(key)) {
                ++stretched_notes;
                if (row.peak_db > stretched_peak) {
                    stretched_peak = row.peak_db;
                    stretched_peak_key = key;
                }
                if (!r.pitched) {
                    // a drum
                } else if (row.cents) {
                    if (std::abs(*row.cents) > std::abs(stretched_cents)) {
                        stretched_cents = *row.cents;
                        stretched_cents_key = key;
                    }
                } else {
                    ++stretched_no_pitch;
                }
                continue;
            }
            ++recorded_notes;
            if (!r.pitched) {
                // a drum
            } else if (row.cents) {
                if (std::abs(*row.cents) > std::abs(cents_worst)) {
                    cents_worst = *row.cents;
                    cents_key = key;
                }
            } else {
                ++no_pitch;
            }
        }
    }
    if (r.pitched) {
        say("%zu notes, %zu silent (the quietest %.1f LUFS, key %d); peak at most %.1f dBFS; pitch at most %+.0f "
            "cents off (key %d), %zu without a clear pitch%s\n",
            notes, silent, quietest, quietest_key, peak_worst, cents_worst, cents_key, no_pitch,
            stretched_notes > 0 ? " (the recorded keys)" : "");
    } else {
        say("%zu notes (the keys mapped), %zu silent; peak at most %.1f dBFS; unpitched\n", notes, silent, peak_worst);
    }
    if (stretched_notes > 0) {
        say("  stretched keys (%d-%d and %d-%d): %zu notes, peak at most %.1f dBFS (key %d); pitch at most %+.0f "
            "cents off (key %d), %zu without a clear pitch (reported, not failed)\n",
            lo, rec_lo - 1, rec_hi + 1, hi, stretched_notes, stretched_peak, stretched_peak_key,
            stretched_cents, stretched_cents_key, stretched_no_pitch);
        if (quiet > 0) {
            say("  stretched keys under -50 LUFS that play (peak over -60 dBFS: their partials too low for the "
                "loudness weighting): %zu notes, up to key %d (%.1f Hz), peaks %.1f dBFS and up\n",
                quiet, quiet_top_key, in::note_hz(quiet_top_key + 12 * r.pitch_octave), quiet_peak_db);
        }
    }
    if (silent > 0) {
        fail("%s: %zu notes silent", r.name.c_str(), silent);
    }
    if (peak_worst >= 0.0) {
        fail("%s: a note clips (%.2f dBFS)", r.name.c_str(), peak_worst);
    }
    if (std::abs(cents_worst) > r.max_cents) {
        fail("%s: key %d is %+.0f cents off", r.name.c_str(), cents_key, cents_worst);
    }
    if (static_cast<double>(no_pitch) > r.max_no_pitch * static_cast<double>(recorded_notes)) {
        fail("%s: %zu notes without a clear pitch", r.name.c_str(), no_pitch);
    }
    // Levels across keys and layers (the recorded keys; the stretched ones'
    // range reported).
    std::vector<double> medians;
    for (std::size_t l = 0; l < r.layers.size(); ++l) {
        std::vector<double> levels;
        std::vector<int> level_keys;
        double adjacent = 0.0;
        double low_lo = 300.0;  // the stretched keys below, above: their levels' range
        double low_hi = -300.0;
        double high_lo = 300.0;
        double high_hi = -300.0;
        for (int key = lo; key <= hi; ++key) {
            if (!rows[l][static_cast<std::size_t>(key - lo)].mapped) {
                continue;
            }
            if (!recorded(key)) {
                const double v = rows[l][static_cast<std::size_t>(key - lo)].lufs;
                double& least = key < rec_lo ? low_lo : high_lo;
                double& most = key < rec_lo ? low_hi : high_hi;
                least = std::min(least, v);
                most = std::max(most, v);
                continue;
            }
            levels.push_back(rows[l][static_cast<std::size_t>(key - lo)].lufs);
            level_keys.push_back(key);
            if (levels.size() > 1) {
                adjacent = std::max(adjacent, std::abs(levels.back() - levels[levels.size() - 2]));
            }
        }
        if (levels.empty()) {
            throw BuildError(r.name + ": layer " + r.layers[l].name + " plays no key");
        }
        std::vector<double> sorted = levels;
        std::sort(sorted.begin(), sorted.end());
        const double median = sorted[sorted.size() / 2];
        medians.push_back(median);
        int worst_key = lo;
        double worst = 0.0;
        for (std::size_t i = 0; i < levels.size(); ++i) {
            const double d = levels[i] - median;
            if (std::abs(d) > std::abs(worst)) {
                worst = d;
                worst_key = level_keys[i];
            }
        }
        say("  layer %s (vel %d-%d) at vel %d: median %.1f LUFS, %.1f..%.1f across keys (worst key %d %+.1f dB), "
            "neighbours at most %.1f dB apart\n",
            r.layers[l].name.c_str(), r.layers[l].vel_lo, r.layers[l].vel_hi, r.layers[l].vel_hi, median, sorted.front(),
            sorted.back(), worst_key, worst, adjacent);
        if (low_hi > -300.0 || high_hi > -300.0) {
            say("    stretched keys: %.1f..%.1f LUFS below the recorded range, %.1f..%.1f above (reported)\n",
                low_hi > -300.0 ? low_lo : 0.0, low_hi > -300.0 ? low_hi : 0.0, high_hi > -300.0 ? high_lo : 0.0,
                high_hi > -300.0 ? high_hi : 0.0);
        }
        if (std::abs(worst) > r.max_spread_db) {
            fail("%s: layer %s's key %d is %+.1f dB from the layer's median", r.name.c_str(), r.layers[l].name.c_str(),
                 worst_key, worst);
        }
    }
    for (std::size_t l = 1; l < r.layers.size(); ++l) {
        // The step at the layer boundary: the upper layer at its lowest velocity
        // (the engine's gain is linear in velocity) against the lower at its top.
        std::vector<double> steps;
        for (int key = lo; key <= hi; ++key) {
            if (!recorded(key) || !rows[l][static_cast<std::size_t>(key - lo)].mapped ||
                !rows[l - 1][static_cast<std::size_t>(key - lo)].mapped) {
                continue;
            }
            const double upper = rows[l][static_cast<std::size_t>(key - lo)].lufs +
                                 20.0 * std::log10(static_cast<double>(r.layers[l].vel_lo) / r.layers[l].vel_hi);
            steps.push_back(upper - rows[l - 1][static_cast<std::size_t>(key - lo)].lufs);
        }
        std::sort(steps.begin(), steps.end());
        if (steps.empty()) {
            steps.push_back(0.0);
        }
        say("  layers %s -> %s at vel %d/%d: a step of %+.1f dB (median; %+.1f..%+.1f across keys)\n",
            r.layers[l - 1].name.c_str(), r.layers[l].name.c_str(), r.layers[l - 1].vel_hi, r.layers[l].vel_lo,
            steps[steps.size() / 2], steps.front(), steps.back());
        if (medians[l] <= medians[l - 1]) {
            fail("%s: layer %s isn't louder than %s", r.name.c_str(), r.layers[l].name.c_str(),
                 r.layers[l - 1].name.c_str());
        }
    }
    if (r.sustain) {
        // Three groups of keys: the recorded ones, the stretched ones within
        // an octave of their zone's root, and those further (ADR 0292, 0293),
        // each with its limits. Every held note's click score is counted over
        // the same note's own in a window with no seam (its steady part up to
        // the first X-Fade, ADR 0307): a saturated tone's knees or a copy's
        // own texture far from its root score high there too, and the excess
        // is what the seam adds. The far keys' ripple is counted over their
        // own first pass (the loop's whole content once, before any seam: a
        // copy shifted far has level swings of its own); the others' over
        // their source's own.
        struct Loops {
            const char* name;
            bool ripple_own;
            double max_click;
            double max_ripple;
            double click = 0.0;   // the worst click score's excess over the note's own
            double ripple = 0.0;  // ripple over the source's own (or over the first pass)
            int click_key = -1;
            int ripple_key = -1;
            double click_abs = 0.0; // the worst held click score, as measured
            double own_abs = 0.0;   // the worst seam-free click score
            double ripple_abs = 0.0;
            std::vector<double> clicks;
        };
        Loops groups[3] = {{"recorded keys", false, r.max_click_db, r.max_ripple_db},
                           {"stretched keys within an octave of the root", false, r.max_click_db, r.max_ripple_db},
                           {"stretched keys past an octave (ripple against each key's own first pass)", true,
                            r.max_click_far_db, r.max_ripple_far_db}};
        for (std::size_t l = 0; l < r.layers.size(); ++l) {
            for (int key = lo; key <= hi; ++key) {
                const Row& row = rows[l][static_cast<std::size_t>(key - lo)];
                if (!row.mapped) {
                    continue;
                }
                Loops& g = groups[recorded(key) ? 0 : std::abs(row.shift) <= 12 ? 1 : 2];
                const double click = row.click_db - row.own_click_db;
                const double ripple = row.ripple_db - (g.ripple_own ? row.own_ripple_db : row.source_ripple_db);
                g.clicks.push_back(click);
                g.click_abs = std::max(g.click_abs, row.click_db);
                g.own_abs = std::max(g.own_abs, row.own_click_db);
                g.ripple_abs = std::max(g.ripple_abs, row.ripple_db);
                if (g.click_key < 0 || click > g.click) {
                    g.click = click;
                    g.click_key = key;
                }
                if (g.ripple_key < 0 || ripple > g.ripple) {
                    g.ripple = ripple;
                    g.ripple_key = key;
                }
            }
        }
        for (Loops& g : groups) {
            if (g.clicks.empty()) {
                continue;
            }
            std::sort(g.clicks.begin(), g.clicks.end());
            say("  loops held (several passes over each seam), %s (%zu notes; limits %.0f / %.0f dB): click score "
                "over the note's own without a seam median %+.1f dB, worst %+.1f dB (key %d); level ripple (50 ms) at "
                "most %+.1f dB over %s (key %d); as measured: click score at most %.1f dB (without a seam %.1f dB)",
                g.name, g.clicks.size(), g.max_click, g.max_ripple, g.clicks[g.clicks.size() / 2], g.click,
                g.click_key, g.ripple, g.ripple_own ? "the first pass's" : "its source's own", g.ripple_key,
                g.click_abs, g.own_abs);
            if (g.ripple_own) {
                say(", ripple at most %.1f dB", g.ripple_abs);
            }
            say("\n");
            if (g.ripple > g.max_ripple) {
                fail("%s: key %d's held note ripples %.1f dB more than %s", r.name.c_str(), g.ripple_key, g.ripple,
                     g.ripple_own ? "its first pass" : "its source");
            }
            if (g.click > g.max_click) {
                fail("%s: key %d's held note has a click score of %.1f dB over its own without a seam", r.name.c_str(),
                     g.click_key, g.click);
            }
        }
    }
    if (dry.engine->keys_not_cached() != 0) {
        say("  note: %llu notes played uncached\n", static_cast<unsigned long long>(dry.engine->keys_not_cached()));
    }
    // The pitch cache: every covered key's copy (each the size of its zone's
    // sample) inside the engine's keymap budget (ADR 0228), so every key plays
    // a copy (none live, none silent) when this sound is the only keymap. A
    // VARISPEED zone has none: its keys play its sample (ADR 0307, 0308).
    {
        std::size_t planned = 0;
        std::size_t copies = 0;
        std::size_t varispeed = 0;
        for (const auto& z : zones) {
            if (z.varispeed) {
                ++varispeed;
                continue;
            }
            const std::size_t bytes =
                static_cast<std::size_t>(z.sample->frames()) * z.sample->channel_count() * sizeof(float);
            for (int key = z.key_lo; key <= z.key_hi; ++key) {
                if (key != z.root_key || z.fine_tune_cents != 0.0) {
                    planned += bytes;
                    ++copies;
                }
            }
        }
        const e::PitchCache::Stats stats = dry.engine->pitch_cache(0, e::SoundSlot::a).stats();
        const std::size_t budget = e::EngineConfig{}.keymap_cache_bytes;
        say("  pitch cache: %zu copies, %.1f MB (%zu cached, %.1f MB), of the keymap budget's %.0f MB (%.0f %%); "
            "%zu VARISPEED zones, no copies\n",
            copies, static_cast<double>(planned) / 1e6, stats.cached_keys, static_cast<double>(stats.cached_bytes) / 1e6,
            static_cast<double>(budget) / 1e6, 100.0 * static_cast<double>(planned) / static_cast<double>(budget),
            varispeed);
        cache_bytes_total += planned;
        if (planned > budget || stats.cached_keys < copies) {
            fail("%s: the pitch cache's copies (%.1f MB) don't fit the keymap budget (%.0f MB)", r.name.c_str(),
                 static_cast<double>(planned) / 1e6, static_cast<double>(budget) / 1e6);
        }
    }
    // With the sound's TRACK FX: a single note and a full chord at full velocity.
    Renderer& wet = dry;
    wet.set_fx(b.state, true);
    std::vector<int> keys; // the recorded keys mapped at full velocity
    for (int key = lo; key <= hi; ++key) {
        if (recorded(key) && mapped(key, 127)) {
            keys.push_back(key);
        }
    }
    if (keys.empty()) {
        throw BuildError(r.name + ": no key plays at velocity 127");
    }
    const int mid = *std::min_element(keys.begin(), keys.end(),
                                      [](int x, int y) { return std::abs(x - 60) < std::abs(y - 60); });
    wet.note(mid, 127, std::max(1.5, r.hold_s), tail + 1.5, left, right);
    const double wet_lufs = in::loudest_momentary_lufs(stereo(left, right, rate));
    const double wet_peak = in::db_of_gain(in::peak(stereo(left, right, rate)));
    // A 6-note chord: a major chord over two octaves; a drum kit's 6 keys
    // spread over its mapped keys.
    std::vector<int> chord;
    if (r.pitched) {
        for (int k : {mid - 12, mid - 5, mid, mid + 4, mid + 7, mid + 12}) {
            if (std::find(keys.begin(), keys.end(), k) != keys.end()) {
                chord.push_back(k);
            }
        }
    } else {
        for (std::size_t i = 0; i < std::min<std::size_t>(6, keys.size()); ++i) {
            chord.push_back(keys[i * (keys.size() - 1) / std::max<std::size_t>(1, std::min<std::size_t>(6, keys.size()) - 1)]);
        }
    }
    for (int k : chord) {
        (void)wet.engine->push_command(e::Command::make_note_on(static_cast<std::uint8_t>(k), 1.0f, 0, 0));
    }
    std::vector<float> cl;
    std::vector<float> cr;
    wet.run(static_cast<std::int64_t>(2.0 * rate), &cl, &cr);
    for (int k : chord) {
        (void)wet.engine->push_command(e::Command::make_note_off(static_cast<std::uint8_t>(k), 0, 0));
    }
    wet.run(static_cast<std::int64_t>((tail + 1.5) * rate), &cl, &cr);
    const double chord_lufs = in::loudest_momentary_lufs(stereo(cl, cr, rate));
    const double chord_peak = in::db_of_gain(in::peak(stereo(cl, cr, rate)));
    say("  with its TRACK FX: key %d at vel 127 %.1f LUFS, peak %.1f dBFS; a %zu-note chord at vel 127 %.1f LUFS, "
        "peak %.1f dBFS (the master LIMIT off)\n",
        mid, wet_lufs, wet_peak, chord.size(), chord_lufs, chord_peak);
    if (wet_peak >= 0.0) {
        fail("%s: a single note with its TRACK FX clips (%.2f dBFS)", r.name.c_str(), wet_peak);
    }
    if (demo) {
        // A scale up two octaves (or the recipe's beat), a note at each end
        // of the keyboard (full_keyboard: the stretched keys), and the chord,
        // to listen to. The same engine, after its tails have died away.
        std::vector<float> dl;
        std::vector<float> dr;
        Renderer& d = dry;
        d.run(static_cast<std::int64_t>(3.0 * rate), nullptr, nullptr);
        if (r.demo_beat) {
            const DemoBeat& beat = *r.demo_beat;
            const auto step = static_cast<std::int64_t>(60.0 / beat.bpm / beat.steps_per_beat * rate);
            std::size_t steps = 0;
            for (const auto& lane : beat.lanes) {
                steps = std::max(steps, lane.hits.size());
            }
            double peak_beat = 0.0;
            for (int rep = 0; rep < beat.repeat; ++rep) {
                for (std::size_t s = 0; s < steps; ++s) {
                    for (const auto& lane : beat.lanes) {
                        const char c = s < lane.hits.size() ? lane.hits[s] : '.';
                        const int vel = c == 'X' ? 127 : c == 'x' ? lane.vel : c == 'o' ? std::max(1, lane.vel / 2) : 0;
                        if (vel > 0) {
                            (void)d.engine->push_command(e::Command::make_note_off(static_cast<std::uint8_t>(lane.key), 0, 0));
                            (void)d.engine->push_command(e::Command::make_note_on(static_cast<std::uint8_t>(lane.key),
                                                                                  static_cast<float>(vel) / 127.0f, 0, 0));
                        }
                    }
                    d.run(step, &dl, &dr);
                }
            }
            for (const auto& lane : beat.lanes) {
                (void)d.engine->push_command(e::Command::make_note_off(static_cast<std::uint8_t>(lane.key), 0, 0));
            }
            d.run(static_cast<std::int64_t>(1.5 * rate), &dl, &dr);
            for (std::size_t i = 0; i < dl.size(); ++i) {
                peak_beat = std::max(peak_beat, static_cast<double>(std::max(std::abs(dl[i]), std::abs(dr[i]))));
            }
            say("  demo beat: %zu steps x %d at %.0f BPM, %.1f LUFS, peak %.1f dBFS\n", steps, beat.repeat, beat.bpm,
                in::loudest_momentary_lufs(stereo(dl, dr, rate)), in::db_of_gain(peak_beat));
        } else {
            const int first = std::clamp(48, rec_lo, std::max(rec_lo, rec_hi - 24));
            for (int k = first; k <= std::min(rec_hi, first + 24); ++k) {
                static constexpr int major[12] = {1, 0, 1, 0, 1, 1, 0, 1, 0, 1, 0, 1};
                if (major[k % 12] == 0 || !mapped(k, 100)) {
                    continue;
                }
                (void)d.engine->push_command(e::Command::make_note_on(static_cast<std::uint8_t>(k), 100.0f / 127.0f, 0, 0));
                d.run(static_cast<std::int64_t>(0.35 * rate), &dl, &dr);
                (void)d.engine->push_command(e::Command::make_note_off(static_cast<std::uint8_t>(k), 0, 0));
            }
            d.run(static_cast<std::int64_t>(1.0 * rate), &dl, &dr);
            if (lo < rec_lo || hi > rec_hi) {
                // The extremes: the lowest and the highest key, held 1.5 s each.
                for (int k : {lo, hi}) {
                    (void)d.engine->push_command(e::Command::make_note_on(static_cast<std::uint8_t>(k), 100.0f / 127.0f, 0, 0));
                    d.run(static_cast<std::int64_t>(1.5 * rate), &dl, &dr);
                    (void)d.engine->push_command(e::Command::make_note_off(static_cast<std::uint8_t>(k), 0, 0));
                    d.run(static_cast<std::int64_t>((release + 0.5) * rate), &dl, &dr);
                }
                say("  demo: a scale from key %d, then keys %d and %d (the keyboard's ends), then the chord\n", first, lo,
                    hi);
            }
        }
        dl.insert(dl.end(), cl.begin(), cl.end());
        dr.insert(dr.end(), cr.begin(), cr.end());
        // The master LIMIT is off here: a demo that would clip (a full
        // chord, a kit's hits together) is turned down to -1 dBFS instead.
        in::Audio demo_audio = stereo(dl, dr, rate);
        if (const double over = in::db_of_gain(in::peak(demo_audio)) + 1.0; over > 0.0) {
            in::apply_gain(demo_audio, in::gain_of_db(-over));
            say("  demo turned down %.1f dB (its peak over -1 dBFS)\n", over);
        }
        fs::create_directories(out_dir / "demo");
        write_wav(out_dir / "demo" / (r.stem() + ".wav"), demo_audio.channels[0], demo_audio.channels[1], rate);
    }
    say("  checked in %.1f s\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
}

// ---- the pack ------------------------------------------------------------------------------

struct Options {
    fs::path pack;
    fs::path sources;
    fs::path out;
    std::vector<std::string> only;
    bool demo = false;
};

std::vector<std::string> split(const std::string& s, char by)
{
    std::vector<std::string> out;
    std::stringstream ss(s);
    std::string part;
    while (std::getline(ss, part, by)) {
        if (!part.empty()) {
            out.push_back(part);
        }
    }
    return out;
}

int run(const Options& o)
{
    const juce::var pack = read_json(o.pack);
    const fs::path home = o.pack.parent_path(); // the definition's folder
    const std::string definition = o.pack.filename().string();
    p::PackInfo info;
    info.name = text(pack, "name", "BASIC INSTRUMENTS");
    info.version = text(pack, "version");
    info.credits = text(pack, "credits");
    if (!p::PackFile::valid_version(info.version)) {
        throw BuildError(definition + ": no valid version");
    }
    const double pack_budget = num(pack, "budget_mb", 150.0) * 1e6;
    const auto instrument_budget = static_cast<std::uint64_t>(num(pack, "instrument_budget_mb", 96.0) * 1e6);
    const std::string family = text(pack, "family", "instruments");
    std::vector<Recipe> recipes;
    if (const juce::var& list = pack["recipes"]; list.isArray()) {
        for (const auto& item : *list.getArray()) {
            recipes.push_back(read_recipe(home / fs::path(item.toString().toStdString())));
        }
    } else if (list.isString()) {
        // A folder: every recipe in it, by name.
        const fs::path folder = home / fs::path(list.toString().toStdString());
        if (!fs::is_directory(folder)) {
            throw BuildError(definition + ": no recipe folder " + folder.string());
        }
        std::vector<fs::path> files;
        for (const auto& entry : fs::directory_iterator(folder)) {
            if (entry.is_regular_file() && entry.path().extension() == ".json") {
                files.push_back(entry.path());
            }
        }
        std::sort(files.begin(), files.end());
        for (const auto& file : files) {
            recipes.push_back(read_recipe(file));
        }
    }
    if (recipes.empty()) {
        throw BuildError(definition + " lists no recipes");
    }
    for (Recipe& r : recipes) {
        if (r.family.empty()) {
            r.family = family;
        }
    }
    // The sources: --sources, else the definition's "sources" (beside it), else none.
    fs::path source_dir = o.sources;
    if (source_dir.empty() && pack["sources"].isString()) {
        source_dir = home / fs::path(pack["sources"].toString().toStdString());
    }
    say("instruments pack %s %s: %zu recipes; sources %s; out %s\n", info.name.c_str(), info.version.c_str(),
        recipes.size(), source_dir.empty() ? "(none)" : source_dir.string().c_str(), o.out.string().c_str());
    fs::create_directories(o.out);
    std::vector<fs::path> sources;
    std::uint64_t decoded_total = 0;
    for (const auto& r : recipes) {
        if (!o.only.empty() && std::find(o.only.begin(), o.only.end(), r.stem()) == o.only.end()) {
            continue;
        }
        Built b = build(r, source_dir, o.out, instrument_budget);
        check(r, b, o.out, o.demo);
        info.sounds.push_back({r.name, r.group, r.file});
        sources.push_back(b.sound_file);
        decoded_total += b.decoded_bytes;
    }
    // The README: the pack, the credits, each instrument's source.
    std::string readme;
    if (const juce::var& lines = pack["readme"]; lines.isArray()) {
        for (const auto& line : *lines.getArray()) {
            readme += line.toString().toStdString() + "\r\n";
        }
    }
    readme += "\r\n" + text(pack, "sounds_heading", "Instruments:") + "\r\n";
    for (std::size_t i = 0; i < info.sounds.size(); ++i) {
        const auto& r = *std::find_if(recipes.begin(), recipes.end(),
                                      [&](const Recipe& x) { return x.file == info.sounds[i].file; });
        readme += "- " + r.name + " (" + r.group + "): " + r.credit + "\r\n";
    }
    // ADR 0294: pun-<name>-<version>.punk3pack, the name in lower case with
    // hyphens for spaces ("BASIC INSTRUMENTS" -> pun-basic-instruments-1.0.0).
    std::string stem;
    for (const char c : info.name) {
        stem += c == ' ' ? '-' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    std::string file_name = "pun-" + stem + "-" + info.version + std::string(p::PackFile::extension);
    const fs::path pack_path = o.out / file_name;
    if (!o.only.empty()) {
        say("\n(--only: the pack is written with these sounds alone)\n");
    }
    // The licence (issue #254): the definition's lines, or a file beside it.
    std::vector<p::PackTextEntry> texts{{"README.txt", readme}};
    if (const juce::var& licence = pack["licence"]; licence.isArray()) {
        std::string lines;
        for (const auto& line : *licence.getArray()) {
            lines += line.toString().toStdString() + "\r\n";
        }
        texts.push_back({"LICENCE.txt", lines});
    } else if (licence.isString()) {
        const juce::File file = to_juce(home / fs::path(licence.toString().toStdString()));
        if (!file.existsAsFile()) {
            throw BuildError(definition + ": no licence file " + file.getFullPathName().toStdString());
        }
        texts.push_back({"LICENCE.txt", file.loadFileAsString().toStdString()});
    }
    const auto written = p::PackFile::write(pack_path, info, sources, texts);
    if (!written) {
        throw BuildError("the pack wasn't written: " + written.reason);
    }
    const auto checked = p::PackFile::check(pack_path);
    const auto pack_bytes = fs::file_size(pack_path);
    say("\n== the pack ==\n  %s\n  %zu sounds, %.1f MB to download, %.1f MB decoded in all; checked: %s\n",
        pack_path.string().c_str(), info.sounds.size(), static_cast<double>(pack_bytes) / 1e6,
        static_cast<double>(decoded_total) / 1e6, checked ? "every sound reads" : (checked.reason + " " + checked.detail).c_str());
    say("  the pitch caches of every instrument together: %.1f MB (the engine's keymap budget %.0f MB, shared by "
        "every keymap sound in a set: past it the keys furthest from their roots play live or not at all)\n",
        static_cast<double>(cache_bytes_total) / 1e6, static_cast<double>(e::EngineConfig{}.keymap_cache_bytes) / 1e6);
    if (!checked) {
        fail("the pack doesn't check: %s %s", checked.reason.c_str(), checked.detail.c_str());
    }
    if (static_cast<double>(pack_bytes) > pack_budget) {
        fail("the pack is %.1f MB, over the %.0f MB budget", static_cast<double>(pack_bytes) / 1e6, pack_budget / 1e6);
    }
    say("\n%s\n", failures == 0 ? "ALL CHECKS PASSED" : (std::to_string(failures) + " CHECK(S) FAILED").c_str());
    std::ofstream(o.out / "build-report.txt", std::ios::binary) << report_text;
    return failures == 0 ? 0 : 1;
}

} // namespace

// --probe <wav> <note>: which octave of the note the file sounds (the
// highest octave whose period correlates; for a recipe's "transpose").
int probe(const fs::path& file, int note)
{
    in::Audio a = in::to_mono(read_wav(file));
    const in::Region steady = in::steady_region(a, 3.0);
    const auto from = static_cast<std::size_t>(steady.length() > 0 ? steady.start : a.frames() / 4);
    const auto n = std::min<std::size_t>(a.channels[0].size() - from, static_cast<std::size_t>(0.5 * a.rate));
    const std::span<const float> x(a.channels[0].data() + from, n);
    // The energy at each octave of the note (the best within +-40 cents,
    // Hann-windowed DFT): below the fundamental there is none.
    std::printf("%s (note %d), dB at octaves:", file.filename().string().c_str(), note);
    std::vector<double> levels;
    for (int octave = -2; octave <= 2; ++octave) {
        double best = 0.0;
        for (int cents = -40; cents <= 40; cents += 5) {
            const double hz = in::note_hz(note + 12 * octave) * std::exp2(cents / 1200.0);
            double re = 0.0;
            double im = 0.0;
            for (std::size_t i = 0; i < n; ++i) {
                const double w = 0.5 - 0.5 * std::cos(2.0 * 3.141592653589793 * static_cast<double>(i) / static_cast<double>(n));
                const double ph = 2.0 * 3.141592653589793 * hz * static_cast<double>(i) / a.rate;
                re += w * x[i] * std::cos(ph);
                im += w * x[i] * std::sin(ph);
            }
            best = std::max(best, std::sqrt(re * re + im * im));
        }
        levels.push_back(best);
    }
    const double top = *std::max_element(levels.begin(), levels.end());
    for (std::size_t i = 0; i < levels.size(); ++i) {
        std::printf("  %+d: %.0f", static_cast<int>(i) - 2, in::db_of_gain(levels[i] / top));
    }
    std::printf("\n");
    return 0;
}

// --info <wav>...: each file's length, level, decay and strongest partials
// (with the nearest note), for writing a recipe (an unnamed sample's pitch,
// a kick's decay).
int info(int count, char** files)
{
    static constexpr const char* names[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    for (int f = 0; f < count; ++f) {
        const fs::path file(files[f]);
        const in::Audio a = read_wav(file);
        const in::Audio m = in::to_mono(a);
        in::TrimSettings t;
        t.tail_db = -20.0;
        const in::TrimResult t20 = in::find_trim(a, t);
        t.tail_db = -40.0;
        const in::TrimResult t40 = in::find_trim(a, t);
        t.tail_db = -60.0;
        const in::TrimResult t60 = in::find_trim(a, t);
        const double sr = a.rate;
        std::printf("%s: %zu ch %.0f Hz %.2f s, peak %.1f dBFS, %.1f LUFS, side %.1f dB; from the onset (%.3f s) "
                    "-20 dB at %.2f s, -40 at %.2f, -60 at %.2f\n",
                    file.filename().string().c_str(), a.channel_count(), sr, static_cast<double>(a.frames()) / sr,
                    in::db_of_gain(in::peak(a)), in::loudest_momentary_lufs(a), in::side_to_mid_db(a),
                    static_cast<double>(t60.start) / sr, static_cast<double>(t20.end - t20.start) / sr,
                    static_cast<double>(t40.end - t40.start) / sr, static_cast<double>(t60.end - t60.start) / sr);
        for (const auto& [from_s, len_s] : {std::pair{0.03, 0.5}, std::pair{0.3, 1.0}}) {
            const auto from = std::min<std::size_t>(m.channels[0].size(),
                                                    static_cast<std::size_t>(static_cast<double>(t60.start) + from_s * sr));
            const auto n = std::min<std::size_t>(m.channels[0].size() - from, static_cast<std::size_t>(len_s * sr));
            const auto partials = in::strongest_partials(std::span<const float>(m.channels[0].data() + from, n), sr, 8);
            std::printf("  partials %.2f-%.2f s:", from_s, from_s + len_s);
            for (const auto& p : partials) {
                const double note = 69.0 + 12.0 * std::log2(p.hz / 440.0);
                const int k = static_cast<int>(std::lround(note));
                std::printf(" %.1f Hz (%s%d %+.0f c, %.0f dB)", p.hz, names[((k % 12) + 12) % 12], k / 12 - 1,
                            (note - k) * 100.0, p.db);
            }
            std::printf("\n");
        }
    }
    return 0;
}

int main(int argc, char** argv)
{
    if (argc >= 3 && std::string(argv[1]) == "--info") {
        try {
            return info(argc - 2, argv + 2);
        } catch (const std::exception& ex) {
            std::fprintf(stderr, "%s\n", ex.what());
            return 2;
        }
    }
    if (argc == 4 && std::string(argv[1]) == "--probe") {
        try {
            return probe(fs::path(argv[2]), std::stoi(argv[3]));
        } catch (const std::exception& ex) {
            std::fprintf(stderr, "%s\n", ex.what());
            return 2;
        }
    }
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        const auto value = [&]() -> std::string {
            if (i + 1 >= argc) {
                throw BuildError(arg + " needs a value");
            }
            return argv[++i];
        };
        try {
            if (arg == "--pack") {
                o.pack = fs::path(value());
            } else if (arg == "--recipes") {
                o.pack = fs::path(value()) / "pack.json";
            } else if (arg == "--sources") {
                o.sources = fs::path(value());
            } else if (arg == "--out") {
                o.out = fs::path(value());
            } else if (arg == "--only") {
                o.only = split(value(), ',');
            } else if (arg == "--debug-key") {
                debug_key = std::stoi(value());
            } else if (arg == "--demo") {
                o.demo = true;
            } else {
                std::fprintf(stderr, "unknown argument %s\n", arg.c_str());
                return 2;
            }
        } catch (const std::exception& ex) {
            std::fprintf(stderr, "%s\n", ex.what());
            return 2;
        }
    }
    if (o.pack.empty() || o.out.empty()) {
        std::fprintf(stderr, "usage: make_instruments_pack (--pack <instruments-pack.json> | --recipes <folder with "
                             "pack.json>) [--sources <folder>] --out <folder> [--only <stem>,...] [--demo]\n");
        return 2;
    }
    try {
        return run(o);
    } catch (const std::exception& ex) {
        say("\nBUILD FAILED: %s\n", ex.what());
        std::error_code ec;
        fs::create_directories(o.out, ec);
        std::ofstream(o.out / "build-report.txt", std::ios::binary) << report_text;
        return 2;
    }
}
