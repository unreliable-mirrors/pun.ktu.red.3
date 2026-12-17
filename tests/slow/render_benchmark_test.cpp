// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Render benchmark (issue #7, #9, ADR 0003, 0022): CPU per voice and
// worst-case block time, offline, through the engine's real render path
// (Engine::render with 2 inputs and 2 outputs, as the device adapter calls
// it; no device).
//
// Every row of the report is one configuration (scenario, sample channels,
// resampler, keys, voices, block size, sample rate). For each row the
// benchmark thread (pinned, raised priority) renders one warm-up run and
// then `runs` measured runs of the same notes, timing every Engine::render
// call with the high-resolution counter. Script commands, snapshot
// publishes and event draining happen between the timed calls.
//
// Keys (issue #9, ADR 0027): "root" plays every note on the root (the
// sound as is); "cache" plays keys other than the root from the pitch
// cache (rendered before the row, on this thread, not timed); "live" plays
// them through live shifters (no cache); "c+N" is 64 cached voices plus N
// live ones at once: the live pool size that fits the gate alongside a full
// cached pool. A/B rows (issue #17; "ab-r", "ab-c"): every voice plays A and
// B, at balance 0.5; ab-r both on their roots, ab-c A from its cache and B
// an octave down from B's own cache. Reported with both caches' memory, not
// gated. Filter rows (issue #24; "flt-r", "flt-c", churn "flt-c"): the
// same notes with the filter on (LP 2 kHz, reso 0.5, env +2 octaves), one
// filter per voice; reported, not gated. Tracks rows (issue #29; "t16-r",
// "t16-c"): the voices spread over 16 tracks, each with its own zone and
// pitch cache (the shared pool, 16 zones set per block); the 64-voice ones
// are gated like the single-zone rows.
// TRACK FX rows (issue #42; "t16-fx"): t16-c with 4 pass-through effects on
// every track (64 effects; the chain's own cost). Gated.
// Modulation rows (issue #119, ADR 0135; "mod16"): t16-fx with 16 LFOs, each on
// 16 targets over the 16 tracks (cutoff, Level, a TRACK FX parameter; one
// the master Level). Gated; its mean is reported against t16-fx's (same layout
// and resampler) when both ran (ADR 0135's 5% target, ADR 0147).
// DISTORTION rows (issue #44; "t16-dist"): t16-c with one distortion
// (default settings) on every track: 16 distortions. Gated.
// "t16-dist50" (issue #63): the same at Mix 0.5, where the chain also runs
// each distortion's phase-matched dry. Gated.
// LO-FI rows (issue #192; "t16-lofi"): t16-c with a LO-FI at AGE 0.8 on every
// track: 16 of them, every part on. Gated.
// AUTOPAN rows (issue #214; "t16-pan"): t16-c with an AUTOPAN at 1/16, RANDOM,
// depth 1 on every track: 16 of them, the image rotating every frame. Gated.
// DELAY rows (issue #217; "t16-delay"): t16-c with a DELAY (TRACK FX, its
// defaults: 1/8D, Fdbk 0.35, HP 80 Hz, LP 8 kHz, Mix 30%) on every track. Gated.
// EQ rows (issue #227; "t16-eq"): t16-c with an EQ on every track, every band
// active (the low cut, both shelves and the bell: five filter stages). Gated.
// REVERB rows (issue #218; "t16-reverb"): t16-c with a REVERB TRACK FX at its
// defaults (Size 0.5, Decay 2 s, Mix 25%) on every track: 16 of them. Gated.
// COMP rows (issue #255, ADR 0300; "t16-compfx"): t16-c with a COMP TRACK FX on
// every track, KEY T1 (issue #256: track 1 renders first and copies its key;
// on track 1 itself that is SELF), reducing all the time as t16-comp (threshold
// -40 dB, ratio 4, knee 6 dB, attack 1 ms) with its KEY HPF at 100 Hz (the
// detector's filter running). Gated.
// GATE rows (issue #335, ADR 0368; "t16-gate"): t16-c with a GATE TRACK FX on
// every track, KEY T1 (on track 1 itself SELF) with its KEY HPF at 100 Hz: the
// odd tracks' closed and attenuating (THRESHOLD 0 dB, RANGE -20 dB), the even
// tracks' held open (THRESHOLD -60 dB, HOLD 500 ms). Gated.
// CHOP rows (issue #337, ADR 0369; "t16-chop"): t16-c with a CHOP TRACK FX on
// every track at 1/32T, SWING 30 %, SMOOTH 50 ms (longer than a step, so every
// frame is on an edge: the worst case). Gated.
// Track compressor rows (issue #47; "t16-comp"): t16-c with every track's
// compressor ON, threshold -40 dB, ratio 4, knee 6 dB, attack 1 ms (always
// reducing: the gain computer, the smoother and a gain per frame on all 16
// buses). Gated.
// 8-slot rows (issue #221, ADR 0245; "t16-x8"): t16-c with all 8 TRACK FX
// slots of every track full, 2 DELAYs, 2 REVERBs, a FILTER, a DISTORTION,
// an AUTOPAN and an EQ (every band active): 128 effects, the worst case.
// Gated. (The sends and returns went with issue #221, and their rows,
// "t16-send", "ret-delay" and "ret-reverb", with them.)
// MASTER rows (issue #51; "master"): cache (64 cached voices) with the master
// COMP ON and reducing (AUTO makeup) driving the LIMIT (True Peak, 1 ms)
// into constant reduction. Every other row runs with both OFF. Gated.
// Oscillator rows (issue #168; "osc"): cache with every voice a SAW
// oscillator (ADR 0191) instead of the sample: no resampler, no cache. Gated.
// SPEECH rows (issue #350, #351, #352; "speech"), two per layout: "speech-tune",
// MODE TUNE (grains, two octaves up: notes 52-83), and "speech-robot", MODE
// ROBOT (a saw and the vocoder per voice, BLEND half, so that the plain
// speech is read too). Both: cache with every voice a syllable of a
// SPEECH sound (ADR 0374), its vowel held, instead of the sample: no cache,
// moved reads, the hold's crossfades; TUNE with VIBRATO, DRIFT and SCOOP on
// (issue #413), and BLEND half too (issue #422: the plain read beside the
// grains), BRIGHT and BREATH at half (issue #417). Gated. "speech-world"
// (issue #420, ADR 0436): as speech-tune in MODE WORLD, with 32 voices (its
// voice limit: 64 WORLD voices cannot pass the gate). Gated.
// FM rows (issue #170; "fm"): cache with FM on every voice (ADR 0192: RATIO
// 2, AMOUNT 2, FEEDBACK 0.3, the default FM envelope): the operator per voice
// and the moved reads. Gated.
// GLIDE rows (issue #179, ADR 0205; "glide"): c+8 with the 8 live voices
// GLIDE's: tracks 1-8 each hold one note on the root (plain), and every
// 1/8 s all 8 play legato to another key at the same frame (TIME 50 ms):
// each legato moves all 8 voices onto live shifters (two per 128 frames),
// they slide (a new shift per chunk), and each slide lands on its key's
// copy (issue #293, ADR 0334: a 10 ms crossfade, the shifter freed) before
// the next. Gated, as c+8.
// KEEP PITCH rows (issue #188, ADR 0209; "stretch"): cache on a BARS sound
// with KEEP PITCH (the 6 s sample set to 4 bars at 120 BPM: 8 s, its pitch
// kept), the stretched copy rendered first and cached like any sound, so
// its voices play as cached ones. Gated.
// KEYMAP rows (issue #196, ADR 0223; "keymap"): cache with the sound a keymap of 3
// velocity layers x 8 key ranges (24 zones over keys 28-59), each voice's velocity picking a
// layer, every zone's keys cached first: 64 cached voices across the zones. Gated.
// KEYMAP VARISPEED rows (issue #261, ADR 0307; "keymap-vs"): keymap with every
// zone VARISPEED: no copies, each voice reads its zone's sample at the pitch
// ratio (-1 to +2 semitones, so above the root the sinc reads widen). Gated;
// its mean reported against keymap's.
// VARI rows (issue #296, ADR 0340; "vari"): cache's 64 cached voices spread over
// 16 tracks (as t16-c) with one 2 Hz LFO sweeping every track's VARI over its
// whole range, x0.25 to x4, all of them together: the rates move all the
// time, and above x1 every sinc read widens. The sound loops whole, so no
// voice runs out. Gated; its mean reported against cache's.
// SPECTRUM rows (issue #223, ADR 0249; "spectrum"): cache with 8 analysis
// taps on, MAIN and the POST of tracks 1-7 (the voices on track 1, the
// other six read as silence), each read every 12 blocks (about 30 Hz)
// outside the timed render. Gated; its mean reported against cache's
// (0249's target: within 2%).
// Clips rows (issue #32; "clips"): the t16-c engine with every track looping a
// 1-bar clip of 1/16 two-note chords of its two cached keys at 150 BPM, from
// the transport's start on the run's first frame: at every 1/16 the 16
// tracks send 32 offs and 32 ons at one frame. With HEAR (issue #327, ADR
// 0362) playing track 1's clip with track 1's sound from the same bar
// line, on its own voices: 2 more voices, 2 more offs and ons. Gated.
//
// Gate (release builds only; debug builds report): for 64 voices at 128
// frames / 48 kHz, "worst" must be under 50% of the block duration
// (2.67 ms), for root and cached keys and for 64 cached + the default live
// pool (VoicePool::default_live_shifters). Each run plays exactly the same
// notes from a fresh prepare(), so a block that is slow because of the
// engine is slow at the same place in every run, while a stall from the
// machine (on the development laptop: ~1-1.5 ms, several a second, on every
// core at once, charged to the thread's own cycles) lands at a random
// place. worst = for each window of gate_window_blocks blocks, the
// smallest over the runs of that window's slowest block; then the largest
// of those (ADR 0044). An engine spike is in its window in every run and is
// kept; a stall would have to hit the same window in all runs. ADR 0022's
// statistic (the smallest per-run maximum, which a long enough run can no
// longer get clear of the stalls) is reported as "best run". The pooled
// max and p99.9 are reported next to it. 64 live voices are reported, not
// gated (ADR 0027: they don't fit).
//
// Quick mode (issue #67): the environment variable PUN_BENCH_ROWS, a comma
// list of row families (Row::family(): root, cache, live, c+4 ... c+24,
// ab-r, ab-c, flt-r, flt-c, t16-r, t16-c, t16-fx, mod16, t16-dist, t16-dist50, t16-lofi, t16-pan, t16-delay, t16-reverb, t16-eq,
// t16-compfx, t16-gate, t16-chop, t16-comp, t16-x8, master, osc, speech, fm, glide, stretch, keymap, keymap-vs, vari, spectrum, blocks, rates, churn, clips, swaps; "smoke" for none), runs only those
// rows, every layout and resampler, plus a fixed smoke set (in_smoke_set),
// with the same plan and gate. Unset: every row. An unknown name fails.
//
// The report goes to stdout (run with `ctest -V` or tests_slow.exe
// "[benchmark]" to see it) and to render_benchmark.csv / input_benchmark.csv
// / pitch_cache_benchmark.csv / listen_benchmark.csv in the tests build directory. The CSV columns
// are stable: add new ones at the end, so later phases (the Phase 2 sinc
// resampler) compare like with like.

#include "support/benchmark.hpp"
#include "support/offline_render.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/command.hpp>
#include <pun/engine/chop_effect.hpp>
#include <pun/engine/comp_effect.hpp>
#include <pun/engine/gate_effect.hpp>
#include <pun/engine/control_event.hpp>
#include <pun/engine/delay_effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/event.hpp>
#include <pun/engine/input_mapping.hpp>
#include <pun/engine/pitch_cache.hpp>
#include <pun/engine/speech_world.hpp>
#include <pun/engine/pitch_shifter.hpp>
#include <pun/engine/project_snapshot.hpp>
#include <pun/engine/resampler.hpp>
#include <pun/engine/sample.hpp>
#include <pun/engine/voice_pool.hpp>
#include <pun/engine/track.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <limits>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

#ifndef PUN_BENCHMARK_OUTPUT_DIR
#define PUN_BENCHMARK_OUTPUT_DIR "."
#endif

using pun::engine::Command;
using pun::engine::ControlEvent;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::InputMapper;
using pun::engine::ProjectSnapshot;
using pun::engine::ResamplerKind;
using pun::engine::Sample;
using pun::engine::VoicePool;
using pun::test::Script;

namespace {

// Every resampler the benchmark runs; every row is measured for each
// (issue #10 added the sinc resampler).
struct ResamplerEntry {
    ResamplerKind kind;
    const char* name;
};
constexpr ResamplerEntry benchmark_resamplers[] = {
    {ResamplerKind::linear, "linear"},
    {ResamplerKind::sinc, "sinc"},
};

enum class Kind {
    sustained, // `voices` notes held for the whole run, none runs out
    churn,     // dense random chords: voice stealing, releases, notes ending
    swaps,     // churn, plus a new snapshot (another sound) published every few blocks
    clips,     // issue #32: every track loops a clip (tracks rows' engine and keys)
};

const char* kind_name(Kind k)
{
    switch (k) {
    case Kind::sustained: return "sustained";
    case Kind::churn: return "churn";
    case Kind::swaps: return "swaps";
    case Kind::clips: return "clips";
    }
    return "?";
}

enum class Keys {
    root,   // every note on the root
    cached, // other keys, from the pitch cache
    live,   // other keys, through live shifters
};

const char* keys_name(Keys k)
{
    switch (k) {
    case Keys::root: return "root";
    case Keys::cached: return "cache";
    case Keys::live: return "live";
    }
    return "?";
}

// The gate statistic's window (ADR 0044): 8 blocks, 21 ms of audio at 128 /
// 48 kHz. Wide enough that an engine spike which moves by a block or two
// between runs stays in one window; narrow enough (a few ms of wall time)
// that a machine stall hits the same window in all 9 runs essentially never.
constexpr std::size_t gate_window_blocks = 8;

// The TRACK FX rows (t16-fx, mod16) fill 4 slots per track, as they did
// before the chain had 8 (issue #216: the rows stay as they were).
constexpr std::size_t bench_fx_slots = 4;

// The most live voices a "c+N" row plays next to 64 cached ones.
constexpr std::uint32_t max_live_pool = 24;

struct Row {
    Kind kind = Kind::sustained;
    bool stereo = false;
    ResamplerEntry resampler = benchmark_resamplers[0];
    Keys keys = Keys::cached;
    std::uint32_t voices = 64;
    std::uint32_t live = 0; // sustained, cached keys: live voices on top of `voices`
    bool ab = false;        // A/B dual sample (issue #17): every voice plays A and B (B offset -12 for cached keys)
    bool filter = false;    // the filter on (issue #24): LP 2 kHz, reso 0.5, env +2 octaves
    std::uint32_t tracks = 1; // issue #29: voice i plays on track i % tracks, each track its own zone and cache
    bool fx = false;          // issue #42: 4 pass-through effects on every track
    bool dist = false;        // issue #44: a distortion (defaults) in the first slot of every track
    float dist_mix = 1.0f;    // issue #63: its Mix (0.5: "t16-dist50", the phase-matched dry runs)
    bool lofi = false;        // issue #192: a LO-FI (AGE 0.8) in the first slot of every track ("t16-lofi")
    bool pan = false;         // issue #214: an AUTOPAN (1/16, RANDOM) in the first slot of every track ("t16-pan")
    bool fx_delay = false;    // issue #217: a DELAY (TRACK FX, defaults) in the first slot of every track ("t16-delay")
    bool eq = false;          // issue #227: an EQ (every band active) in the first slot of every track ("t16-eq")
    bool rvb = false;         // issue #218: a REVERB (defaults) in the first slot of every track ("t16-reverb")
    bool compfx = false;      // issues #255, #256: a COMP (TRACK FX, KEY T1, reducing, KEY HPF on) in the first slot of every track ("t16-compfx")
    bool gate = false;        // issue #335: a GATE (TRACK FX, KEY T1, KEY HPF on) in the first slot of every track, half of them closed ("t16-gate")
    bool chop = false;        // issue #337: a CHOP (TRACK FX, 1/32T, always on an edge) in the first slot of every track ("t16-chop")
    bool comp = false;        // issue #47: every track's compressor ON, always reducing
    bool x8 = false;          // issue #221: all 8 slots of every track full: 2 DELAY, 2 REVERB and 4 others ("t16-x8")
    bool master = false;      // issue #51: the master COMP (reducing, AUTO makeup) driving the LIMIT (TP); else both OFF
    bool mod = false;         // issue #119: t16-fx with 16 LFOs x 16 targets over the 16 tracks ("mod16")
    bool osc = false;         // issue #168: every voice a SAW oscillator, no sample ("osc")
    bool speech = false;      // issue #350: every voice a held syllable of a SPEECH sound ("speech")
    bool tune = false;        // issue #351: with speech: MODE TUNE, else ROBOT
    bool world = false;       // issue #420: with tune: MODE WORLD (32 voices, its limit)
    bool fm = false;          // issue #170: cache with FM on every voice ("fm")
    bool glide = false;       // issue #179: c+8 with the live voices GLIDE's, on tracks 1-8 ("glide")
    bool stretch = false;     // issue #188: cache on a BARS sound with KEEP PITCH, its stretched copy playing ("stretch")
    bool keymap = false;      // issue #196: 64 voices over the zones of a 3-layer keymap, cached ("keymap")
    bool varispeed = false;   // issue #261: with keymap, every zone VARISPEED, nothing cached ("keymap-vs")
    bool vari = false;        // issue #296: 64 cached voices over 16 tracks, an LFO on every track's VARI ("vari")
    bool spectrum = false;    // issue #223: cache with 8 analysis taps, MAIN + 7 tracks' POST ("spectrum")
    std::uint32_t block = 128;
    double rate = 48000.0;

    // MODE WORLD (issue #420): its voice limit, 32, is its gate setting.
    [[nodiscard]] bool gate_setting() const noexcept
    {
        return voices == (world ? 32U : 64U) && block == 128 && rate == 48000.0;
    }
    // Gated: 64 root or cached voices, and 64 cached + the default live pool.
    [[nodiscard]] bool gated() const noexcept
    {
        return gate_setting() && !ab && !filter && keys != Keys::live &&
               (live == 0 || live == VoicePool::default_live_shifters);
    }
    [[nodiscard]] std::string keys_label() const
    {
        if (keymap) {
            return varispeed ? "keymap-vs" : "keymap";
        }
        if (vari) {
            return "vari";
        }
        if (spectrum) {
            return "spectrum";
        }
        if (stretch) {
            return "stretch";
        }
        if (glide) {
            return "glide";
        }
        if (fm) {
            return "fm";
        }
        if (speech) {
            return world ? "speech-world" : tune ? "speech-tune" : "speech-robot";
        }
        if (osc) {
            return "osc";
        }
        if (ab) {
            return keys == Keys::root ? "ab-r" : "ab-c";
        }
        if (filter) {
            return keys == Keys::root ? "flt-r" : "flt-c";
        }
        if (master) {
            return "master";
        }
        if (kind == Kind::clips) {
            return "clips";
        }
        if (x8) {
            return "t" + std::to_string(tracks) + "-x8";
        }
        if (dist) {
            return "t" + std::to_string(tracks) + (dist_mix < 1.0f ? "-dist50" : "-dist");
        }
        if (lofi) {
            return "t" + std::to_string(tracks) + "-lofi";
        }
        if (rvb) {
            return "t" + std::to_string(tracks) + "-reverb";
        }
        if (pan) {
            return "t" + std::to_string(tracks) + "-pan";
        }
        if (fx_delay) {
            return "t" + std::to_string(tracks) + "-delay";
        }
        if (eq) {
            return "t" + std::to_string(tracks) + "-eq";
        }
        if (compfx) {
            return "t" + std::to_string(tracks) + "-compfx";
        }
        if (gate) {
            return "t" + std::to_string(tracks) + "-gate";
        }
        if (chop) {
            return "t" + std::to_string(tracks) + "-chop";
        }
        if (comp) {
            return "t" + std::to_string(tracks) + "-comp";
        }
        if (mod) {
            return "mod16";
        }
        if (fx) {
            return "t" + std::to_string(tracks) + "-fx";
        }
        if (tracks > 1) {
            return "t" + std::to_string(tracks) + (keys == Keys::root ? "-r" : "-c");
        }
        return live > 0 ? "c+" + std::to_string(live) : keys_name(keys);
    }
    // The row's family (issue #67): what PUN_BENCH_ROWS names. The keys
    // label for sustained rows at 128 / 48 kHz; "blocks" and "rates" for the
    // other block sizes and sample rates; the kind for churn, swaps, clips.
    [[nodiscard]] std::string family() const
    {
        if (kind != Kind::sustained) {
            return kind_name(kind);
        }
        if (block != 128) {
            return "blocks";
        }
        if (rate != 48000.0) {
            return "rates";
        }
        return speech ? "speech" : keys_label(); // both modes
    }
};

struct Plan {
    int runs;       // measured runs (after one warm-up run)
    double seconds; // audio per run
};

struct Result {
    Row row;
    int runs = 0;
    std::size_t blocks_per_run = 0;
    double budget_us = 0.0;
    double mean_us = 0.0;
    double p50_us = 0.0;
    double p99_us = 0.0;
    double p999_us = 0.0;
    double max_us = 0.0;   // pooled over every measured run
    double worst_us = 0.0;       // gate statistic: max over windows of the min over runs of the window's max
    std::size_t worst_block = 0; // the block that gives worst_us (0: the first, with the note ons)
    double best_run_max_us = 0.0;     // ADR 0022's statistic: smallest per-run maximum (reported)
    std::size_t best_run_block = 0;   // which block of that run
    double run_max_median_us = 0.0;
    double run_mean_spread_pct = 0.0; // (slowest run mean / fastest run mean - 1)
    double average_voices = 0.0;      // active voices after each block, averaged
    double steals_per_run = 0.0;
    double publishes_per_run = 0.0;
    bool voices_as_expected = true;
    double clip_notes_per_run = 0.0; // clips rows: clip_note events (ons and offs)
    double wall_seconds = 0.0;       // issue #67: wall time of the row, its engine's cache fill included

    [[nodiscard]] double pct(double us) const noexcept { return 100.0 * us / budget_us; }
    [[nodiscard]] double realtime_factor() const noexcept { return budget_us / mean_us; }
    [[nodiscard]] double ns_per_voice_frame() const noexcept
    {
        return average_voices > 0.0 ? 1000.0 * mean_us / (average_voices * row.block) : 0.0;
    }
};

// One sample per channel layout, at 44.1 kHz (so every engine rate
// resamples), long enough (6 s) that sustained notes never reach the end of
// a 5 s run (live ones start 16 ms late).
struct Samples {
    std::shared_ptr<const Sample> mono;
    std::shared_ptr<const Sample> stereo;
    std::shared_ptr<const Sample> stereo_alt; // for snapshot swaps
    std::shared_ptr<const Sample> mono_alt;

    Samples()
    {
        constexpr double rate = 44100.0;
        const auto frames = static_cast<std::size_t>(6.0 * rate);
        mono = pun::test::sine_sample(440.0, rate, 6.0, 0.02);
        mono_alt = pun::test::sine_sample(330.0, rate, 6.0, 0.02);
        stereo = Sample::make_stereo(rate, pun::test::sine_wave(440.0, rate, frames, 0.02),
                                     pun::test::sine_wave(444.4, rate, frames, 0.02));
        stereo_alt = Sample::make_stereo(rate, pun::test::sine_wave(330.0, rate, frames, 0.02),
                                         pun::test::sine_wave(333.3, rate, frames, 0.02));
    }

    // Four syllables of 0.5 s, mostly vowel, at the speech library's rate (issue
    // #350); a voice of 110 Hz, as the library's.
    [[nodiscard]] std::shared_ptr<const pun::engine::SpeechSound> speech(bool tune, bool world = false) const
    {
        constexpr double rate = 22050.0;
        constexpr std::int64_t syllable = 11025;
        std::vector<pun::engine::SpeechSyllable> marks;
        for (std::int64_t i = 0; i < 4; ++i) {
            marks.push_back({"", 0, i * syllable, (i + 1) * syllable, i * syllable + 1000, (i + 1) * syllable - 1000});
        }
        pun::engine::SpeechSettings settings;
        settings.on = true;
        settings.text = "speech";
        settings.mode = world ? pun::engine::SpeechMode::world : tune ? pun::engine::SpeechMode::tune : pun::engine::SpeechMode::robot;
        const auto audio = pun::engine::SpeechAudio::make(pun::test::sine_sample(110.0, rate, 2.0, 0.02), marks);
        // Issue #420: WORLD with its analysis, as the engine makes it.
        return pun::engine::SpeechSound::make(
            settings, {{settings.text, audio, world ? pun::engine::SpeechWorld::analyse(*audio) : nullptr}});
    }
};

constexpr std::uint8_t root_key = 60;
constexpr std::uint8_t first_shifted = 28; // sustained: notes 28-59, shifted -32 to -1
constexpr std::int64_t glide_every = 6000; // GLIDE rows: a legato every 1/8 s at 48 kHz (issue #179)
constexpr std::uint8_t first_live = 97;    // c+N rows: notes 97 up, never cached
constexpr std::uint8_t churn_low = 36;
constexpr std::uint8_t churn_high = 96;
constexpr double clips_bpm = 150.0; // clips rows (issue #32)
constexpr float keymap_velocities[3] = {0.2f, 0.5f, 0.9f}; // keymap rows (issue #196): MIDI 25, 64, 114

// Root: every note on the root (two notes may share a key). Cached and
// live: notes 28-59 (each key twice at 64 voices). Then `live` notes from
// 97 up, which have no copy and play live.
Script sustained_script(const Row& row)
{
    Script s;
    for (std::uint32_t i = 0; i < row.voices; ++i) {
        const auto note = row.keys == Keys::root ? root_key : static_cast<std::uint8_t>(first_shifted + i % 32);
        // Tracks rows (issue #29): spread over the tracks (the selected one, track 0, among them).
        const auto track = row.tracks > 1 ? static_cast<std::uint8_t>(i % row.tracks) : pun::engine::to_selected_track;
        // Keymap rows (issue #196): each voice's velocity picks one of the 3 layers.
        const float velocity = row.keymap ? keymap_velocities[i % 3] : 0.5f;
        s.push_back({static_cast<std::int64_t>(i), Command::make_note_on(note, velocity, 0, track)});
    }
    if (row.glide) {
        // GLIDE rows (issue #179): track 1 + j holds the root, then every 1/8 s
        // goes legato to another key (the old one let go a frame later: an
        // older key, so nothing ends), for 6 s.
        constexpr std::int64_t every = glide_every;
        const auto at = [&](std::int64_t k) { return static_cast<std::uint8_t>(k == 0 ? root_key : root_key + (k % 2 == 1 ? 7 : 3)); };
        for (std::uint32_t j = 0; j < row.live; ++j) {
            const auto track = static_cast<std::uint8_t>(1 + j);
            s.push_back({static_cast<std::int64_t>(row.voices + j), Command::make_note_on(root_key, 0.5f, 0, track)});
            for (std::int64_t k = 1; k * every < static_cast<std::int64_t>(6.0 * row.rate); ++k) {
                s.push_back({k * every, Command::make_note_on(at(k), 0.5f, 0, track)});
                s.push_back({k * every + 1, Command::make_note_off(at(k - 1), 0, track)});
            }
        }
        std::stable_sort(s.begin(), s.end(), [](const auto& a, const auto& b) { return a.time < b.time; });
        return s;
    }
    for (std::uint32_t j = 0; j < row.live; ++j) {
        s.push_back({static_cast<std::int64_t>(row.voices + j),
                     Command::make_note_on(static_cast<std::uint8_t>(first_live + j), 0.5f)});
    }
    return s;
}

// Dense playing: chords of 1-16 notes every 1.3-100 ms, notes held 0-1 s,
// one in ten left hanging. About 170 note ons a second, more than 64 voices
// can hold, so voices are stolen all the time. Same notes per second at any
// engine rate.
Script churn_script(double rate, std::int64_t frames, std::uint32_t seed)
{
    std::mt19937 rng(seed);
    const auto at = [rate](double seconds) { return static_cast<std::int64_t>(seconds * rate); };
    Script s;
    std::int64_t t = 0;
    while (t < frames) {
        const int chord = std::uniform_int_distribution<int>(1, 16)(rng);
        for (int i = 0; i < chord; ++i) {
            const auto note = static_cast<std::uint8_t>(std::uniform_int_distribution<int>(churn_low, churn_high)(rng));
            const std::int64_t on = t + std::uniform_int_distribution<std::int64_t>(0, at(0.001))(rng);
            const std::int64_t len = std::uniform_int_distribution<std::int64_t>(1, at(1.0))(rng);
            s.push_back({on, Command::make_note_on(note, std::uniform_real_distribution<float>(0.05f, 1.0f)(rng))});
            if (std::uniform_int_distribution<int>(0, 9)(rng) != 0) {
                s.push_back({on + len, Command::make_note_off(note)});
            }
        }
        t += std::uniform_int_distribution<std::int64_t>(at(0.0013), at(0.1))(rng);
    }
    std::stable_sort(s.begin(), s.end(), [](const auto& a, const auto& b) { return a.time < b.time; });
    while (!s.empty() && s.back().time >= frames) {
        s.pop_back();
    }
    return s;
}

std::unique_ptr<ProjectSnapshot> snapshot_for(std::shared_ptr<const Sample> sample, ResamplerKind resampler,
                                              bool may_play_uncached)
{
    auto s = pun::test::sampler_snapshot(std::move(sample), root_key);
    s->zone.resampler = resampler;
    s->zone.may_play_uncached = may_play_uncached;
    return s;
}

// A/B rows (issue #17): B is the other sound of the layout, rooted at C3
// too, at the balance's middle; cached keys play B an octave down (B notes
// 16-47, cached in B's own cache), root keys play B at its root.
constexpr int ab_cached_offset = -12;

std::unique_ptr<ProjectSnapshot> snapshot_for(const Row& row, const Samples& samples, bool may_play_uncached)
{
    auto s = snapshot_for(row.stereo ? samples.stereo : samples.mono, row.resampler.kind, may_play_uncached);
    if (row.ab) {
        s->zone.b.sample = row.stereo ? samples.stereo_alt : samples.mono_alt;
        s->zone.b.root_key = root_key;
        s->zone.b_offset_semitones = row.keys == Keys::root ? 0 : ab_cached_offset;
        s->zone.balance = 0.5f;
    }
    if (row.stretch) { // issue #188: 6 s set to 4 bars at 120 BPM (8 s), its pitch kept
        s->zone.source = s->zone.sample;
        s->zone.shape.mode = pun::engine::TimeMode::bars;
        s->zone.shape.bars = 4.0;
        s->zone.shape.keep_pitch = true;
    }
    if (row.keymap) { // issue #196: 3 velocity layers x 8 key ranges of 4 keys over 28-59, rooted inside
        std::vector<pun::engine::KeymapZone> zones;
        for (int layer = 0; layer < 3; ++layer) {
            for (int range = 0; range < 8; ++range) {
                pun::engine::KeymapZone z;
                z.sample = row.stereo ? (layer == 1 ? samples.stereo_alt : samples.stereo) : (layer == 1 ? samples.mono_alt : samples.mono);
                z.key_lo = static_cast<std::uint8_t>(first_shifted + 4 * range);
                z.key_hi = static_cast<std::uint8_t>(z.key_lo + 3);
                z.root_key = static_cast<std::uint8_t>(z.key_lo + 1);
                z.vel_lo = static_cast<std::uint8_t>(layer == 0 ? 1 : layer == 1 ? 43 : 85);
                z.vel_hi = static_cast<std::uint8_t>(layer == 0 ? 42 : layer == 1 ? 84 : 127);
                z.varispeed = row.varispeed; // issue #261
                zones.push_back(z);
            }
        }
        s->zone.keymap = pun::engine::Keymap::make(std::move(zones));
    }
    if (row.vari) { // issue #296: the whole sound loops (at up to x4 it would end)
        s->zone.loop.on = true;
        s->zone.loop.start = 0;
        s->zone.loop.end = s->zone.sample->frames();
    }
    if (row.osc) { // issue #168: a SAW instead of the sample (ignored), no cache
        s->zone.osc.wave = pun::engine::OscWave::saw;
    }
    if (row.speech) { // issue #350: instead of the sample, no cache
        s->zone.speech = samples.speech(row.tune, row.world);
        s->zone.speech_controls.blend = 0.5; // ROBOT (issue #352) and TUNE (issue #422)
        s->zone.osc.oct = row.tune ? 2 : 0; // TUNE: notes 52-83, the range that is sung
        if (row.tune) { // issue #413: the pitch movement, all of it, from the start
            s->zone.speech_controls.vibrato = 35.0;
            s->zone.speech_controls.vib_delay_ms = 0.0;
            s->zone.speech_controls.drift = 5.0;
            s->zone.speech_controls.scoop_ms = 50.0;
            s->zone.speech_controls.bright = 0.5; // issue #417: BRIGHT and BREATH too
            s->zone.speech_controls.breath = 0.5;
        }
    }
    if (row.fm) { // issue #170: FM on every voice, the default FM envelope (S 0.3)
        s->zone.fm.ratio = 2.0;
        s->zone.fm.amount = 2.0;
        s->zone.fm.feedback = 0.3;
    }
    if (row.filter) {
        s->zone.filter.type = pun::engine::FilterType::low_pass;
        s->zone.filter.cutoff_hz = 2000.0;
        s->zone.filter.resonance = 0.5f;
        s->zone.filter.env_octaves = 2.0;
    }
    return s;
}

// One engine per sample layout and kind of row, reused across rows
// (prepare() before every run resets it):
// - cached (root and cached rows): 64 voices, the default live pool, every
//   key the scripts play (28-96 but the root) cached once, up front;
// - pool (c+N rows): 64 + max_live_pool voices and live shifters, keys
//   28-59 cached;
// - live: 64 voices, 64 live shifters, nothing cached.
struct Engines {
    std::unique_ptr<Engine> cached[2];
    std::unique_ptr<Engine> pool[2];
    std::unique_ptr<Engine> live[2];
    // A/B (issue #17): A's keys 28-59 cached in A's cache, B's (16-47) in
    // B's; one engine per layout and keys (root rows play B at offset 0).
    std::unique_ptr<Engine> ab[2][2];
    // Tracks (issue #29): every track its own zone and cache, holding the
    // keys its voices play; one engine per layout and keys.
    std::unique_ptr<Engine> tracks[2][2];
    // Oscillators (issue #168): one engine per layout, nothing to cache.
    std::unique_ptr<Engine> osc[2];
    std::unique_ptr<Engine> speech[3][2]; // issue #350: the same; ROBOT, TUNE (issue #351), WORLD (issue #420)
    // GLIDE (issue #179): as `pool`, with GLIDE on tracks 1-8.
    std::unique_ptr<Engine> glide[2];
    // KEEP PITCH (issue #188): the stretched copy rendered first, then cached.
    std::unique_ptr<Engine> stretch[2];
    // Keymaps (issue #196): every zone's keys cached first; [1]: every zone
    // VARISPEED (issue #261), nothing to cache.
    std::unique_ptr<Engine> keymap[2][2];
    double fill_seconds[2] = {0.0, 0.0}; // of `cached`

    Engine& get(const Row& row, const Samples& samples)
    {
        const int s = row.stereo ? 1 : 0;
        if (row.stretch) {
            auto& slot = stretch[s];
            if (!slot) {
                EngineConfig config = pun::test::manual_pitch_cache({}, 0);
                config.command_capacity = 4096;
                config.sound_shaper.background = false;
                config.key_analyzer.background = false;
                slot = std::make_unique<Engine>(config);
                slot->prepare(48000.0, 128);
                slot->publish(snapshot_for(row, samples, true));
                while (slot->render_shape_next()) { // tape-style, then the stretched copy
                }
                const Engine::ShapeStatus status = slot->shape_status(0, pun::engine::SoundSlot::a);
                REQUIRE(status.up_to_date);
                REQUIRE(status.playing.stretch);
                std::vector<std::uint8_t> keys;
                for (int k = first_shifted; k <= churn_high; ++k) {
                    if (k != root_key) {
                        keys.push_back(static_cast<std::uint8_t>(k));
                    }
                }
                pun::test::fill_pitch_cache(*slot, keys);
            }
            return *slot;
        }
        if (row.keymap) {
            auto& slot = keymap[row.varispeed ? 1 : 0][s];
            if (!slot) {
                EngineConfig config = pun::test::manual_pitch_cache({}, 0);
                config.command_capacity = 4096;
                slot = std::make_unique<Engine>(config);
                slot->prepare(48000.0, 128);
                slot->publish(snapshot_for(row, samples, true));
                // The keys it plays (a keymap caches played and requested keys only, ADR 0294).
                std::vector<std::uint8_t> keys;
                for (int k = first_shifted; k < first_shifted + 32; ++k) {
                    keys.push_back(static_cast<std::uint8_t>(k));
                }
                slot->request_pitch_keys(0, keys);
                const std::size_t copies = slot->pitch_cache(0, pun::engine::SoundSlot::a).render_all();
                if (row.varispeed) {
                    REQUIRE(copies == 0); // issue #261: VARISPEED zones have none
                }
            }
            return *slot;
        }
        if (row.osc || row.speech) {
            auto& slot = row.speech ? speech[row.world ? 2 : row.tune ? 1 : 0][s] : osc[s];
            if (!slot) {
                EngineConfig config = pun::test::manual_pitch_cache({}, 0);
                config.command_capacity = 4096;
                slot = std::make_unique<Engine>(config);
                slot->prepare(48000.0, 128);
                slot->publish(snapshot_for(row, samples, true));
            }
            return *slot;
        }
        if (row.ab) {
            auto& slot = ab[s][row.keys == Keys::root ? 0 : 1];
            if (!slot) {
                EngineConfig config = pun::test::manual_pitch_cache({}, 0);
                config.command_capacity = 4096;
                slot = std::make_unique<Engine>(config);
                slot->prepare(48000.0, 128);
                slot->publish(snapshot_for(row, samples, true));
                std::vector<std::uint8_t> keys;
                for (int k = first_shifted; k < first_shifted + 32; ++k) {
                    keys.push_back(static_cast<std::uint8_t>(k));
                }
                slot->request_pitch_keys(keys); // B's cache gets the notes B plays (key - 12)
                (void)slot->pitch_cache(pun::engine::SoundSlot::a).render_all();
                (void)slot->pitch_cache(pun::engine::SoundSlot::b).render_all();
            }
            return *slot;
        }
        if (row.tracks > 1) {
            auto& slot = tracks[s][row.keys == Keys::root ? 0 : 1];
            if (!slot) {
                EngineConfig config = pun::test::manual_pitch_cache({}, 0);
                config.command_capacity = 4096;
                slot = std::make_unique<Engine>(config);
                slot->prepare(48000.0, 128);
                for (std::uint32_t t = 0; t < row.tracks; ++t) {
                    slot->publish(t, snapshot_for(row, samples, true));
                    std::vector<std::uint8_t> keys;
                    for (std::uint32_t i = t; i < 64; i += row.tracks) {
                        keys.push_back(static_cast<std::uint8_t>(first_shifted + i % 32));
                    }
                    slot->request_pitch_keys(t, keys);
                    if (row.keys != Keys::root) {
                        (void)slot->pitch_cache(t, pun::engine::SoundSlot::a).render_all();
                    }
                }
            }
            return *slot;
        }
        auto& slot = row.glide ? glide[s] : row.keys == Keys::live ? live[s] : row.live > 0 ? pool[s] : cached[s];
        if (slot) {
            return *slot;
        }
        EngineConfig config = pun::test::manual_pitch_cache({}, 0);
        config.command_capacity = 4096;
        if (row.keys == Keys::live) {
            config.live_shifters = 64;
        } else if (row.live > 0) {
            config.voices = 64 + max_live_pool;
            config.live_shifters = max_live_pool;
        }
        slot = std::make_unique<Engine>(config);
        slot->prepare(48000.0, 128);
        slot->publish(snapshot_for(row.stereo ? samples.stereo : samples.mono, row.resampler.kind, true));
        if (row.keys != Keys::live) {
            std::vector<std::uint8_t> keys;
            const int last = row.live > 0 ? first_shifted + 31 : churn_high;
            for (int k = first_shifted; k <= last; ++k) {
                if (k != root_key) {
                    keys.push_back(static_cast<std::uint8_t>(k));
                }
            }
            const auto t0 = std::chrono::steady_clock::now();
            pun::test::fill_pitch_cache(*slot, keys);
            if (row.live == 0) {
                fill_seconds[s] = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            }
        }
        return *slot;
    }
};

Result run_row(const Row& row, const Plan& plan, const Samples& samples, Engine& engine)
{
    Result r;
    r.row = row;
    r.runs = plan.runs;
    r.budget_us = 1e6 * row.block / row.rate;

    const auto blocks = static_cast<std::size_t>(std::llround(plan.seconds * row.rate / row.block));
    const auto frames = static_cast<std::int64_t>(blocks * row.block);
    r.blocks_per_run = blocks;

    const bool sustained = row.kind == Kind::sustained;
    const auto& sample = row.stereo ? samples.stereo : samples.mono;
    const auto& alt = row.stereo ? samples.stereo_alt : samples.mono_alt;
    // Swaps change the sound every few blocks: the cache is invalidated, and
    // the zone (not the selected track) plays the old copies.
    const bool flagged = row.kind != Kind::swaps;
    engine.publish(0, snapshot_for(row, samples, flagged));
    for (std::uint32_t t = 1; t < row.tracks; ++t) {
        engine.publish(t, snapshot_for(row, samples, flagged)); // the same settings: each keeps its cache
    }
    // GLIDE rows (issue #179): tracks 1-8 the same sound, each through a GLIDE
    // of 50 ms, with copies of the two keys it glides between, so every slide
    // lands (issue #293, ADR 0334): ~27 ms after it ends it crossfades onto
    // the copy and frees its shifter, and the next legato moves it back on.
    if (row.glide) {
        const std::uint8_t keys[] = {static_cast<std::uint8_t>(root_key + 3), static_cast<std::uint8_t>(root_key + 7)};
        for (std::uint32_t t = 1; t <= row.live; ++t) {
            engine.publish(t, snapshot_for(row, samples, flagged));
            REQUIRE(engine.set_track_midi_fx(t, 0, pun::engine::MidiFxType::glide));
            REQUIRE(engine.set_track_midi_fx_param(t, 0, pun::engine::GlideMidiEffect::time, 50.0f));
            engine.request_pitch_keys(t, keys);
            (void)engine.pitch_cache(t, pun::engine::SoundSlot::a).render_all();
        }
    }
    const bool clips = row.kind == Kind::clips;
    const Script script = sustained ? sustained_script(row) : clips ? Script{} : churn_script(row.rate, frames, 7);
    // Clips rows (issue #32): one 1-bar clip per track, 1/16 two-note chords
    // of the track's two cached keys, each note a 1/16 long: at every 1/16
    // all 16 tracks send their offs and ons at one frame.
    std::vector<pun::engine::ClipId> clip_ids;
    if (clips) {
        for (std::uint32_t t = 0; t < row.tracks; ++t) {
            pun::engine::ClipContents c;
            c.beats = 4;
            for (pun::engine::ClipTick s = 0; s < pun::engine::ticks_per_bar; s += 240) {
                for (const std::uint32_t key : {first_shifted + t, first_shifted + t + 16}) {
                    pun::engine::ClipNote n;
                    n.pitch = static_cast<std::uint8_t>(key);
                    n.start = s;
                    n.length = 240;
                    n.velocity = 64;
                    c.notes.push_back(n);
                }
            }
            clip_ids.push_back(engine.clip_store().create(std::move(c)));
        }
    }
    std::uint64_t clip_notes = 0;
    // TRACK FX rows (issue #42): every track's 4 slots filled (picked up,
    // settled, at the warm-up run's first block); emptied after the row.
    if (row.fx) {
        for (std::uint32_t t = 0; t < row.tracks; ++t) {
            for (std::size_t s = 0; s < bench_fx_slots; ++s) {
                REQUIRE(engine.set_track_fx(t, s, pun::engine::EffectType::pass_through));
            }
        }
    }
    // Modulation rows (issue #119, ADR 0135; "mod16"): the t16-fx engine
    // with 16 FREE LFOs (0.5-6 Hz, four shapes, spread phases), each with 16
    // BI targets, one on every track: by (m + t) % 3 the sound's cutoff, the
    // channel Level, or a TRACK FX parameter (a pass-through's Gain for even
    // m, its slot's Mix for odd m, in slot (m + t) % 4). M16's target on
    // track 16 is the master Level instead (a global target; return B's
    // REVERB Size until issue #221). 256 assignments, the matrix's capacity,
    // on 3-6 targets per track and the master. Every
    // modulated track's chain runs once per 32-frame sub-block. Cleared after
    // the row.
    if (row.mod) {
        using namespace pun::engine;
        // The request queue holds 256: a prepare() (not rendering) takes up
        // what waits, and the next push goes through.
        const auto push = [&](auto&& call) {
            ModResult result = call();
            if (result == ModResult::queue_full) {
                engine.prepare(row.rate, row.block);
                result = call();
            }
            REQUIRE(result == ModResult::ok);
        };
        for (std::uint8_t m = 0; m < modulator_count; ++m) {
            ModulatorSettings s = default_modulator_settings(ModType::lfo);
            s.values[static_cast<std::size_t>(LfoSetting::shape)] = static_cast<float>(m % 4);
            s.values[static_cast<std::size_t>(LfoSetting::rate_mode)] = static_cast<float>(LfoRateMode::free);
            s.values[static_cast<std::size_t>(LfoSetting::free_hz)] = 0.5f + 0.35f * static_cast<float>(m);
            s.values[static_cast<std::size_t>(LfoSetting::phase_deg)] = 22.5f * static_cast<float>(m);
            push([&] { return engine.set_modulator(m, s); });
            for (std::uint32_t t = 0; t < row.tracks; ++t) {
                ModAssignment a;
                a.modulator = m;
                switch ((m + t) % 3) {
                case 0:
                    a.target = sound_address(t, SoundParam::cutoff);
                    a.from = -0.2f; // BI (ADR 0188)
                    a.to = 0.2f;
                    break;
                case 1:
                    a.target = channel_address(t, ChannelParam::level);
                    a.from = -0.1f; // BI (ADR 0188)
                    a.to = 0.1f;
                    break;
                default:
                    a.target = track_fx_address(t, (m + t) % 4,
                                                m % 2 == 0 ? PassThroughEffect::gain : std::size_t{track_fx_mix_param});
                    a.from = -0.1f; // BI (ADR 0188)
                    a.to = 0.1f;
                    break;
                }
                if (m == modulator_count - 1 && t == row.tracks - 1) {
                    a.target = master_address(master_level_slot, 0);
                    a.from = -0.2f; // BI (ADR 0188)
                    a.to = 0.2f;
                }
                push([&] { return engine.assign_modulation(a); });
            }
        }
        REQUIRE(engine.modulation().assignment_count() == 16 * row.tracks);
    }
    // VARI rows (issue #296): one LFO on every track's VARI, its whole range.
    if (row.vari) {
        using namespace pun::engine;
        ModulatorSettings s = default_modulator_settings(ModType::lfo);
        s.values[static_cast<std::size_t>(LfoSetting::rate_mode)] = static_cast<float>(LfoRateMode::free);
        s.values[static_cast<std::size_t>(LfoSetting::free_hz)] = 2.0f;
        REQUIRE(engine.set_modulator(0, s) == ModResult::ok);
        for (std::uint32_t t = 0; t < row.tracks; ++t) {
            ModAssignment a;
            a.target = sound_address(t, SoundParam::vari);
            a.from = -0.5f;
            a.to = 0.5f;
            REQUIRE(engine.assign_modulation(a) == ModResult::ok);
        }
    }
    // DISTORTION rows (issue #44): one distortion per track, default settings.
    if (row.dist) {
        for (std::uint32_t t = 0; t < row.tracks; ++t) {
            REQUIRE(engine.set_track_fx(t, 0, pun::engine::EffectType::distortion));
            REQUIRE(engine.set_track_fx_mix(t, 0, row.dist_mix));
        }
    }
    // LO-FI rows (issue #192): one LO-FI per track at AGE 0.8 (every part on:
    // drive, wow and flutter through the sinc-read delay, hiss, crackle, both
    // band filters).
    if (row.lofi) {
        for (std::uint32_t t = 0; t < row.tracks; ++t) {
            REQUIRE(engine.set_track_fx(t, 0, pun::engine::EffectType::lofi));
            REQUIRE(engine.set_track_fx_param(t, 0, pun::engine::LofiEffect::age, 0.8f));
        }
    }
    // AUTOPAN rows (issue #214): one AUTOPAN per track at 1/16, RANDOM, depth 1
    // (the position moves, so the rotation is worked out every frame).
    if (row.pan) {
        using pun::engine::AutopanEffect;
        for (std::uint32_t t = 0; t < row.tracks; ++t) {
            REQUIRE(engine.set_track_fx(t, 0, pun::engine::EffectType::autopan));
            REQUIRE(engine.set_track_fx_param(t, 0, AutopanEffect::division, 6.0f));
            REQUIRE(engine.set_track_fx_param(t, 0, AutopanEffect::shape, static_cast<float>(AutopanEffect::random)));
            REQUIRE(engine.set_track_fx_param(t, 0, AutopanEffect::depth, 1.0f));
        }
    }
    // DELAY rows (issue #217): one DELAY per track at its defaults (1/8D,
    // Fdbk 0.35, HP and LP on, Mix 30%: the dry / wet blend runs too).
    if (row.fx_delay) {
        for (std::uint32_t t = 0; t < row.tracks; ++t) {
            REQUIRE(engine.set_track_fx(t, 0, pun::engine::EffectType::delay));
        }
    }
    // EQ rows (issue #227): one EQ per track with every band active (the low
    // cut at 80 Hz, the low shelf +4 dB at 120 Hz, the bell -6 dB at 900 Hz
    // Q 1.5, the high shelf +3 dB at 9 kHz): five filter stages per track.
    if (row.eq) {
        using pun::engine::EqEffect;
        for (std::uint32_t t = 0; t < row.tracks; ++t) {
            REQUIRE(engine.set_track_fx(t, 0, pun::engine::EffectType::eq));
            REQUIRE(engine.set_track_fx_param(t, 0, EqEffect::low_cut, 80.0f));
            REQUIRE(engine.set_track_fx_param(t, 0, EqEffect::low_gain, 4.0f));
            REQUIRE(engine.set_track_fx_param(t, 0, EqEffect::low_freq, 120.0f));
            REQUIRE(engine.set_track_fx_param(t, 0, EqEffect::mid_gain, -6.0f));
            REQUIRE(engine.set_track_fx_param(t, 0, EqEffect::mid_freq, 900.0f));
            REQUIRE(engine.set_track_fx_param(t, 0, EqEffect::mid_q, 1.5f));
            REQUIRE(engine.set_track_fx_param(t, 0, EqEffect::high_gain, 3.0f));
            REQUIRE(engine.set_track_fx_param(t, 0, EqEffect::high_freq, 9000.0f));
        }
    }
    // REVERB rows (issue #218): one REVERB per track at its defaults (Mix 25%:
    // the chain blends it with the dry).
    if (row.rvb) {
        for (std::uint32_t t = 0; t < row.tracks; ++t) {
            REQUIRE(engine.set_track_fx(t, 0, pun::engine::EffectType::reverb));
        }
    }
    // COMP rows (issue #255): a COMP TRACK FX per track, KEY T1 (issue #256), reducing
    // all the time (as t16-comp's settings), its KEY HPF at 100 Hz.
    if (row.compfx) {
        using pun::engine::CompEffect;
        for (std::uint32_t t = 0; t < row.tracks; ++t) {
            REQUIRE(engine.set_track_fx(t, 0, pun::engine::EffectType::comp));
            REQUIRE(engine.set_track_fx_param(t, 0, CompEffect::thresh, -40.0f));
            REQUIRE(engine.set_track_fx_param(t, 0, CompEffect::ratio, 4.0f));
            REQUIRE(engine.set_track_fx_param(t, 0, CompEffect::knee, 6.0f));
            REQUIRE(engine.set_track_fx_param(t, 0, CompEffect::attack, 1.0f));
            REQUIRE(engine.set_track_fx_param(t, 0, CompEffect::key_hpf, 100.0f));
            REQUIRE(engine.set_track_fx_param(t, 0, CompEffect::key, 1.0f)); // T1 (SELF on track 1)
        }
    }
    // GATE rows (issue #335): a GATE TRACK FX per track, KEY T1, its KEY HPF at
    // 100 Hz; every other one closed (-20 dB), the others held open.
    if (row.gate) {
        using pun::engine::GateEffect;
        for (std::uint32_t t = 0; t < row.tracks; ++t) {
            REQUIRE(engine.set_track_fx(t, 0, pun::engine::EffectType::gate));
            REQUIRE(engine.set_track_fx_param(t, 0, GateEffect::threshold, t % 2 == 0 ? 0.0f : -60.0f));
            REQUIRE(engine.set_track_fx_param(t, 0, GateEffect::hold, GateEffect::max_hold_ms));
            REQUIRE(engine.set_track_fx_param(t, 0, GateEffect::range, -20.0f));
            REQUIRE(engine.set_track_fx_param(t, 0, GateEffect::key_hpf, 100.0f));
            REQUIRE(engine.set_track_fx_param(t, 0, GateEffect::key, 1.0f)); // T1 (SELF on track 1)
        }
    }
    // CHOP rows (issue #337): a CHOP TRACK FX per track, always on an edge.
    if (row.chop) {
        using pun::engine::ChopEffect;
        for (std::uint32_t t = 0; t < row.tracks; ++t) {
            REQUIRE(engine.set_track_fx(t, 0, pun::engine::EffectType::chop));
            REQUIRE(engine.set_track_fx_param(t, 0, ChopEffect::rate, static_cast<float>(ChopEffect::rate_count - 1)));
            REQUIRE(engine.set_track_fx_param(t, 0, ChopEffect::smooth, ChopEffect::max_smooth_ms));
            REQUIRE(engine.set_track_fx_param(t, 0, ChopEffect::swing, 0.3f));
        }
    }
    // Track compressor rows (issue #47): ON on every track (settled from the
    // warm-up run's prepare), reducing all the time.
    // MASTER rows (issue #51): the master COMP ON and always reducing
    // (threshold -40 dB, ratio 4, knee 6 dB, attack 1 ms, AUTO makeup +30 dB)
    // driving the limiter (its defaults: ceiling -0.3 dBFS, True Peak,
    // lookahead 1 ms) into reduction on every frame. Every other row runs
    // with both OFF (MAIN as before issue #51). Settled from the warm-up
    // run's prepare.
    engine.set_master_comp_on(row.master);
    engine.set_master_limit_on(row.master);
    if (row.master) {
        REQUIRE(engine.set_master_comp_param(pun::engine::CompParam::threshold, -40.0f));
        REQUIRE(engine.set_master_comp_param(pun::engine::CompParam::ratio, 4.0f));
        REQUIRE(engine.set_master_comp_param(pun::engine::CompParam::knee, 6.0f));
        REQUIRE(engine.set_master_comp_param(pun::engine::CompParam::attack, 1.0f));
        engine.set_master_comp_auto_makeup(true);
    }
    if (row.comp) {
        for (std::uint32_t t = 0; t < row.tracks; ++t) {
            REQUIRE(engine.set_track_comp_param(t, pun::engine::CompParam::threshold, -40.0f));
            REQUIRE(engine.set_track_comp_param(t, pun::engine::CompParam::ratio, 4.0f));
            REQUIRE(engine.set_track_comp_param(t, pun::engine::CompParam::knee, 6.0f));
            REQUIRE(engine.set_track_comp_param(t, pun::engine::CompParam::attack, 1.0f));
            REQUIRE(engine.set_track_comp_on(t, true));
        }
    }

    // 8-slot rows (issue #221, ADR 0245): every slot of every track full,
    // FILTER (LP 2 kHz), DISTORTION, DELAY (1/8D), REVERB, AUTOPAN (1/16,
    // RANDOM), EQ (every band active), DELAY (FREE 250 ms, Fdbk 0.5), REVERB
    // (Size 0.8, Decay 4 s): 2 DELAYs and 2 REVERBs per track, 128 effects.
    // Emptied after the row.
    if (row.x8) {
        using pun::engine::AutopanEffect;
        using pun::engine::DelayEffect;
        using pun::engine::EffectType;
        using pun::engine::EqEffect;
        using pun::engine::ReverbEffect;
        static constexpr EffectType chain[] = {EffectType::filter, EffectType::distortion, EffectType::delay,
                                               EffectType::reverb, EffectType::autopan,   EffectType::eq,
                                               EffectType::delay,  EffectType::reverb};
        static_assert(std::size(chain) == pun::engine::fx_slot_count);
        for (std::uint32_t t = 0; t < row.tracks; ++t) {
            for (std::size_t s = 0; s < pun::engine::fx_slot_count; ++s) {
                REQUIRE(engine.set_track_fx(t, s, chain[s]));
            }
            REQUIRE(engine.set_track_fx_param(t, 0, pun::engine::FilterEffect::cutoff, 2000.0f));
            REQUIRE(engine.set_track_fx_param(t, 4, AutopanEffect::division, 6.0f));
            REQUIRE(engine.set_track_fx_param(t, 4, AutopanEffect::shape, static_cast<float>(AutopanEffect::random)));
            REQUIRE(engine.set_track_fx_param(t, 5, EqEffect::low_cut, 80.0f));
            REQUIRE(engine.set_track_fx_param(t, 5, EqEffect::low_gain, 4.0f));
            REQUIRE(engine.set_track_fx_param(t, 5, EqEffect::mid_gain, -6.0f));
            REQUIRE(engine.set_track_fx_param(t, 5, EqEffect::high_gain, 3.0f));
            REQUIRE(engine.set_track_fx_param(t, 6, DelayEffect::time_mode, 1.0f)); // FREE
            REQUIRE(engine.set_track_fx_param(t, 6, DelayEffect::free_ms, 250.0f));
            REQUIRE(engine.set_track_fx_param(t, 6, DelayEffect::feedback, 0.5f));
            REQUIRE(engine.set_track_fx_param(t, 7, ReverbEffect::size, 0.8f));
            REQUIRE(engine.set_track_fx_param(t, 7, ReverbEffect::decay, 4.0f));
        }
    }

    // SPECTRUM rows (issue #223): MAIN and tracks 1-7's POST, taken at the
    // warm-up run's first block; read every 12 blocks (untimed) as the UI
    // would at about 30 Hz; dropped after the row.
    std::vector<pun::engine::AnalysisTapId> taps;
    std::vector<float> tap_read(4096 + 2048);
    if (row.spectrum) {
        taps.push_back(engine.add_analysis_tap(pun::engine::AnalysisPoint::main));
        for (std::size_t t = 0; t < 7; ++t) {
            taps.push_back(engine.add_analysis_tap(pun::engine::AnalysisPoint::track_post, t));
        }
        for (const pun::engine::AnalysisTapId id : taps) {
            REQUIRE(id.valid());
        }
    }

    // The device adapter's default layout: 2 inputs (quiet noise), 2 outputs.
    std::vector<float> in_l(row.block), in_r(row.block), out_l(row.block), out_r(row.block);
    {
        std::mt19937 rng(1);
        std::uniform_real_distribution<float> noise(-0.001f, 0.001f);
        for (std::uint32_t i = 0; i < row.block; ++i) {
            in_l[i] = noise(rng);
            in_r[i] = noise(rng);
        }
    }
    const float* inputs[] = {in_l.data(), in_r.data()};
    float* outputs[] = {out_l.data(), out_r.data()};

    std::vector<double> times;
    times.reserve(blocks * static_cast<std::size_t>(plan.runs));
    std::vector<double> run_max;
    std::vector<double> run_mean;
    std::vector<std::size_t> run_worst_block;
    double voice_sum = 0.0;
    std::uint64_t steals = 0;
    std::uint64_t publishes = 0;
    constexpr std::size_t swap_every_blocks = 4;
    const double tick_us = 1e6 * pun::test::bench_seconds_per_tick();

    for (int run = -1; run < plan.runs; ++run) { // run -1: warm-up, not recorded
        const bool measured = run >= 0;
        engine.prepare(row.rate, row.block);
        Event e{};
        while (engine.pop_event(e)) {
        }
        if (clips) {
            // Untimed: stop, set the tempo, and render up to a bar line, so
            // every run starts the transport and the clips at its first frame.
            (void)engine.push_command(Command::make_transport(pun::engine::TransportAction::stop));
            (void)engine.push_command(Command::make_set_tempo(clips_bpm));
            for (std::uint32_t t = 0; t < row.tracks; ++t) {
                (void)engine.stop_clip(t);
            }
            while (true) {
                const pun::engine::GridState g = engine.clock().grid();
                if (g.frames_to_next_beat == 0 && g.next_beat_in_bar() == 0) {
                    break;
                }
                const auto n = static_cast<std::uint32_t>(
                    g.frames_to_next_beat == 0 ? 1 : std::min<std::int64_t>(row.block, g.frames_to_next_beat));
                engine.render(inputs, 2, outputs, 2, n);
                while (engine.pop_event(e)) {
                }
            }
            (void)engine.push_command(Command::make_transport(pun::engine::TransportAction::start));
            for (std::uint32_t t = 0; t < row.tracks; ++t) {
                (void)engine.play_clip(t, clip_ids[t]);
            }
            // HEAR (issue #327): track 1's clip again, with its sound, from this bar line.
            REQUIRE(engine.start_hear(0, clip_ids[0]));
        }
        std::size_t next = 0;
        double sum = 0.0;
        double worst = 0.0;
        std::size_t worst_index = 0;
        std::size_t glide_landings = 0; // issue #293
        bool glide_on_shifters = false;
        for (std::size_t b = 0; b < blocks; ++b) {
            const auto block_start = static_cast<std::int64_t>(b * row.block);
            while (next < script.size() && script[next].time < block_start + row.block) {
                Command c = script[next].command;
                c.sample_offset = static_cast<std::uint32_t>(script[next].time - block_start);
                (void)engine.push_command(c); // capacity 4096: never full here
                ++next;
            }
            if (row.kind == Kind::swaps && b % swap_every_blocks == 0) {
                engine.publish(
                    snapshot_for((b / swap_every_blocks) % 2 == 0 ? alt : sample, row.resampler.kind, flagged));
                publishes += measured ? 1 : 0;
            }
            const std::int64_t t0 = pun::test::bench_ticks();
            engine.render(inputs, 2, outputs, 2, row.block);
            const std::int64_t t1 = pun::test::bench_ticks();
            while (engine.pop_event(e)) {
                clip_notes += measured && e.type == pun::engine::EventType::clip_note ? 1u : 0u;
            }
            if (!taps.empty() && b % 12 == 11) {
                for (const pun::engine::AnalysisTapId id : taps) {
                    (void)engine.read_analysis_tap(id, tap_read);
                }
            }
            if (!measured) {
                continue;
            }
            const double us = static_cast<double>(t1 - t0) * tick_us;
            times.push_back(us);
            sum += us;
            if (us > worst) {
                worst = us;
                worst_index = b;
            }
            voice_sum += engine.voices().active_voices();
            if (row.glide) { // issue #293: all 8 on shifters, then all landed (none in use)
                const std::size_t in_use = engine.voices().live_shifters_in_use();
                if (in_use == row.live) {
                    glide_on_shifters = true;
                } else if (in_use == 0 && glide_on_shifters) {
                    ++glide_landings;
                    glide_on_shifters = false;
                }
            }
        }
        if (!measured) {
            continue;
        }
        if (row.glide) { // every legato but the run's last (it may be landing at the end) lands
            const auto legatos = static_cast<std::size_t>((frames - 1) / glide_every);
            if (glide_landings + 1 < legatos) {
                r.voices_as_expected = false;
            }
        }
        run_max.push_back(worst);
        run_worst_block.push_back(worst_index);
        run_mean.push_back(sum / static_cast<double>(blocks));
        steals += engine.voices().steals();
        if (sustained) {
            if (engine.voices().active_voices() != row.voices + row.live ||
                (!row.glide && // GLIDE: its shifters are freed as each slide lands (checked above)
                 engine.voices().live_shifters_in_use() != (row.keys == Keys::live ? row.voices : row.live)) ||
                engine.keys_not_cached() != 0) {
                r.voices_as_expected = false;
            }
        }
    }

    const auto n = static_cast<double>(times.size());
    double total = 0.0;
    for (const double t : times) {
        total += t;
    }
    r.mean_us = total / n;

    // The gate statistic (ADR 0044). `times` holds run after run, each in
    // block order.
    for (std::size_t w = 0; w < blocks; w += gate_window_blocks) {
        const std::size_t end = std::min(blocks, w + gate_window_blocks);
        double window = std::numeric_limits<double>::infinity();
        std::size_t window_block = w;
        for (std::size_t run = 0; run < run_max.size(); ++run) {
            const double* t = times.data() + run * blocks;
            const double* slowest = std::max_element(t + w, t + end);
            if (*slowest < window) {
                window = *slowest;
                window_block = static_cast<std::size_t>(slowest - t);
            }
        }
        if (window > r.worst_us) {
            r.worst_us = window;
            r.worst_block = window_block;
        }
    }

    std::sort(times.begin(), times.end());
    r.p50_us = pun::test::percentile_sorted(times, 0.50);
    r.p99_us = pun::test::percentile_sorted(times, 0.99);
    r.p999_us = pun::test::percentile_sorted(times, 0.999);
    r.max_us = times.back();
    const auto best_run = std::min_element(run_max.begin(), run_max.end()) - run_max.begin();
    r.best_run_block = run_worst_block[static_cast<std::size_t>(best_run)];
    std::sort(run_max.begin(), run_max.end());
    r.best_run_max_us = run_max.front();
    r.run_max_median_us = run_max[run_max.size() / 2];
    const auto [lo, hi] = std::minmax_element(run_mean.begin(), run_mean.end());
    r.run_mean_spread_pct = 100.0 * (*hi / *lo - 1.0);
    r.average_voices = voice_sum / n;
    r.steals_per_run = static_cast<double>(steals) / plan.runs;
    r.clip_notes_per_run = static_cast<double>(clip_notes) / plan.runs;
    if (clips) { // leave the engine as the other tracks rows expect it
        CHECK(engine.hear_status().state == pun::engine::HearState::playing); // issue #327: it played throughout
        (void)engine.push_command(Command::make_transport(pun::engine::TransportAction::stop));
        (void)engine.stop_hear(); // issue #327
        for (std::uint32_t t = 0; t < row.tracks; ++t) {
            (void)engine.stop_clip(t);
        }
        engine.render(inputs, 2, outputs, 2, row.block);
        Event e{};
        while (engine.pop_event(e)) {
        }
    }
    r.publishes_per_run = static_cast<double>(publishes) / plan.runs;
    if (row.dist || row.lofi || row.pan || row.fx_delay || row.rvb || row.eq || row.compfx || row.gate || row.chop) {
        for (std::uint32_t t = 0; t < row.tracks; ++t) {
            (void)engine.remove_track_fx(t, 0);
        }
    }
    if (row.x8) { // empty again (at rest from the next row's prepare)
        for (std::uint32_t t = 0; t < row.tracks; ++t) {
            for (std::size_t s = 0; s < pun::engine::fx_slot_count; ++s) {
                (void)engine.remove_track_fx(t, s);
            }
        }
    }
    for (const pun::engine::AnalysisTapId id : taps) { // gone from the next row's first block
        REQUIRE(engine.drop_analysis_tap(id));
    }
    if (row.comp) { // OFF again (at rest from the next row's prepare)
        for (std::uint32_t t = 0; t < row.tracks; ++t) {
            (void)engine.set_track_comp_on(t, false);
        }
    }
    if (row.mod || row.vari) { // no modulation for the next rows (from their prepare)
        for (std::size_t m = 0; m < pun::engine::modulator_count; ++m) {
            if (engine.clear_modulator(m) == pun::engine::ModResult::queue_full) {
                engine.prepare(row.rate, row.block);
                REQUIRE(engine.clear_modulator(m) == pun::engine::ModResult::ok);
            }
        }
        REQUIRE(engine.modulation().assignment_count() == 0);
    }
    if (row.glide) {
        for (std::uint32_t t = 1; t <= row.live; ++t) {
            (void)engine.remove_track_midi_fx(t, 0);
        }
    }
    if (row.fx) { // leave the engine as the other tracks rows expect it (settled at their next prepare)
        for (std::uint32_t t = 0; t < row.tracks; ++t) {
            for (std::size_t s = 0; s < bench_fx_slots; ++s) {
                (void)engine.remove_track_fx(t, s);
            }
        }
    }
    return r;
}

// Per sample layout, every resampler, with the swaps rows last, because they
// change the cached engine's sound (the engines are shared across
// resamplers: run_row publishes the row's resampler with the same sound,
// which keeps the cache).
std::vector<Row> benchmark_rows()
{
    std::vector<Row> rows;
    for (const bool stereo : {false, true}) {
        for (const ResamplerEntry& resampler : benchmark_resamplers) {
            auto add = [&](Kind kind, Keys keys, std::uint32_t voices, std::uint32_t block, double rate,
                           std::uint32_t live = 0) {
                Row row;
                row.kind = kind;
                row.stereo = stereo;
                row.resampler = resampler;
                row.keys = keys;
                row.voices = voices;
                row.live = live;
                row.block = block;
                row.rate = rate;
                rows.push_back(row);
            };
            // The per-voice curve at the ADR 0003 settings.
            for (const Keys keys : {Keys::root, Keys::cached, Keys::live}) {
                for (const std::uint32_t voices : {1u, 8u, 16u, 32u, 64u}) {
                    add(Kind::sustained, keys, voices, 128, 48000.0);
                }
            }
            // A/B (issue #17): every voice plays A and B (reported, not gated).
            for (const Keys keys : {Keys::root, Keys::cached}) {
                for (const std::uint32_t voices : {32u, 64u}) {
                    add(Kind::sustained, keys, voices, 128, 48000.0);
                    rows.back().ab = true;
                }
            }
            // The filter on (issue #24): reported, not gated.
            for (const Keys keys : {Keys::root, Keys::cached}) {
                for (const std::uint32_t voices : {32u, 64u}) {
                    add(Kind::sustained, keys, voices, 128, 48000.0);
                    rows.back().filter = true;
                }
            }
            // Several tracks sounding at once (issue #29): 64 voices over 16
            // tracks, 4 each, every track its own zone and pitch cache. Gated.
            for (const Keys keys : {Keys::root, Keys::cached}) {
                for (const std::uint32_t voices : {32u, 64u}) {
                    add(Kind::sustained, keys, voices, 128, 48000.0);
                    rows.back().tracks = 16;
                }
            }
            // TRACK FX (issue #42): t16-c with 4 pass-through effects per track. Gated.
            add(Kind::sustained, Keys::cached, 64, 128, 48000.0);
            rows.back().tracks = 16;
            rows.back().fx = true;
            // Modulation (issue #119, ADR 0135): t16-fx with 16 LFOs on 256 targets. Gated;
            // its mean is reported against t16-fx's.
            add(Kind::sustained, Keys::cached, 64, 128, 48000.0);
            rows.back().tracks = 16;
            rows.back().fx = true;
            rows.back().mod = true;
            // DISTORTION (issue #44): t16-c with a distortion on every track. Gated.
            add(Kind::sustained, Keys::cached, 64, 128, 48000.0);
            rows.back().tracks = 16;
            rows.back().dist = true;
            // ... at Mix 0.5 (issue #63): the phase-matched dry runs too. Gated.
            add(Kind::sustained, Keys::cached, 64, 128, 48000.0);
            rows.back().tracks = 16;
            rows.back().dist = true;
            rows.back().dist_mix = 0.5f;
            // LO-FI (issue #192): t16-c with a LO-FI at AGE 0.8 on every track. Gated.
            add(Kind::sustained, Keys::cached, 64, 128, 48000.0);
            rows.back().tracks = 16;
            rows.back().lofi = true;
            // AUTOPAN (issue #214): t16-c with an AUTOPAN at 1/16 RANDOM on every track. Gated.
            add(Kind::sustained, Keys::cached, 64, 128, 48000.0);
            rows.back().tracks = 16;
            rows.back().pan = true;
            // DELAY (issue #217): t16-c with a DELAY (TRACK FX, defaults) on every track. Gated.
            add(Kind::sustained, Keys::cached, 64, 128, 48000.0);
            rows.back().tracks = 16;
            rows.back().fx_delay = true;
            // EQ (issue #227): t16-c with an EQ, every band active, on every track. Gated.
            add(Kind::sustained, Keys::cached, 64, 128, 48000.0);
            rows.back().tracks = 16;
            rows.back().eq = true;
            // REVERB (issue #218): t16-c with a REVERB TRACK FX on every track. Gated.
            add(Kind::sustained, Keys::cached, 64, 128, 48000.0);
            rows.back().tracks = 16;
            rows.back().rvb = true;
            // COMP (issue #255): t16-c with a COMP TRACK FX (SELF, reducing, KEY HPF on) on every track. Gated.
            add(Kind::sustained, Keys::cached, 64, 128, 48000.0);
            rows.back().tracks = 16;
            rows.back().compfx = true;
            // GATE (issue #335): t16-c with a GATE TRACK FX (KEY T1, KEY HPF on, half of them closed) on every track. Gated.
            add(Kind::sustained, Keys::cached, 64, 128, 48000.0);
            rows.back().tracks = 16;
            rows.back().gate = true;
            // CHOP (issue #337): t16-c with a CHOP TRACK FX (always on an edge) on every track. Gated.
            add(Kind::sustained, Keys::cached, 64, 128, 48000.0);
            rows.back().tracks = 16;
            rows.back().chop = true;
            // Track compressor (issue #47): t16-c with every compressor ON. Gated.
            add(Kind::sustained, Keys::cached, 64, 128, 48000.0);
            rows.back().tracks = 16;
            rows.back().comp = true;
            // 8 full slots (issue #221): t16-c with 2 DELAYs, 2 REVERBs and 4 others on every track. Gated.
            add(Kind::sustained, Keys::cached, 64, 128, 48000.0);
            rows.back().tracks = 16;
            rows.back().x8 = true;
            // Oscillators (issue #168): 64 SAW voices, every layout (the sample is
            // ignored). Gated.
            add(Kind::sustained, Keys::cached, 64, 128, 48000.0);
            rows.back().osc = true;
            // SPEECH (issue #350): 64 held syllables, every layout (the sample is
            // ignored), in ROBOT (issue #352) and in TUNE (issue #351). Gated.
            for (const bool tune : {false, true}) {
                add(Kind::sustained, Keys::cached, 64, 128, 48000.0);
                rows.back().speech = true;
                rows.back().tune = tune;
            }
            // MODE WORLD (issue #420, ADR 0436): 32 held syllables (its voice
            // limit; 64 can't pass the gate), as TUNE's row. Gated.
            add(Kind::sustained, Keys::cached, 32, 128, 48000.0);
            rows.back().speech = true;
            rows.back().tune = true;
            rows.back().world = true;
            // FM (issue #170): cache with FM on every voice, every layout. Gated.
            add(Kind::sustained, Keys::cached, 64, 128, 48000.0);
            rows.back().fm = true;
            // KEEP PITCH (issue #188): cache on a stretched sound (BARS, its
            // stretched copy playing, cached like any sound). Gated.
            add(Kind::sustained, Keys::cached, 64, 128, 48000.0);
            rows.back().stretch = true;
            // KEYMAP (issue #196): 64 cached voices over the zones of a 3-layer keymap. Gated.
            add(Kind::sustained, Keys::cached, 64, 128, 48000.0);
            rows.back().keymap = true;
            // KEYMAP VARISPEED (issue #261): the same keymap, every zone VARISPEED. Gated.
            add(Kind::sustained, Keys::cached, 64, 128, 48000.0);
            rows.back().keymap = true;
            rows.back().varispeed = true;
            // VARI (issue #296): 64 cached voices over 16 tracks, every track's VARI swept. Gated.
            add(Kind::sustained, Keys::cached, 64, 128, 48000.0);
            rows.back().tracks = 16;
            rows.back().vari = true;
            // SPECTRUM (issue #223): cache with 8 analysis taps on. Gated.
            add(Kind::sustained, Keys::cached, 64, 128, 48000.0);
            rows.back().spectrum = true;
            // MASTER (issue #51): cache with the master COMP and LIMIT ON, reducing. Gated.
            add(Kind::sustained, Keys::cached, 64, 128, 48000.0);
            rows.back().master = true;
            // 64 cached voices and a live pool on top.
            for (const std::uint32_t live : {4u, 8u, 12u, 16u, 24u}) {
                add(Kind::sustained, Keys::cached, 64, 128, 48000.0, live);
            }
            // GLIDE (issue #179): c+8 with the 8 live voices sliding through GLIDE. Gated.
            add(Kind::sustained, Keys::cached, 64, 128, 48000.0, VoicePool::default_live_shifters);
            rows.back().glide = true;
            // Block sizes and sample rates at 64 cached voices.
            for (const std::uint32_t block : {64u, 256u, 512u}) {
                add(Kind::sustained, Keys::cached, 64, block, 48000.0);
            }
            for (const double rate : {44100.0, 96000.0}) {
                add(Kind::sustained, Keys::cached, 64, 128, rate);
            }
            // Playing that touches the rest of the render path.
            add(Kind::churn, Keys::cached, 64, 128, 48000.0);
            add(Kind::churn, Keys::cached, 64, 128, 48000.0);
            rows.back().filter = true;
            // Clips on every track (issue #32): 16 tracks, 64 voices. Gated.
            add(Kind::clips, Keys::cached, 64, 128, 48000.0);
            rows.back().tracks = 16;
        }
        for (const ResamplerEntry& resampler : benchmark_resamplers) {
            Row row;
            row.kind = Kind::swaps;
            row.stereo = stereo;
            row.resampler = resampler;
            rows.push_back(row);
        }
    }
    return rows;
}

// Quick mode (issue #67): PUN_BENCH_ROWS="t16-dist,c+8" runs only those
// families (every layout and resampler of each) plus the smoke set, with
// the same plan and gate. Unset or empty: every row (the full run).
// "smoke" alone runs only the smoke set.
//
// The smoke set: one gated row per engine path the other rows build on,
// all stereo sinc (the most expensive layout): 64 cached voices (the voice
// pool and the cache), c+8 (the default live pool next to them: the live
// shifters, the row closest to the gate), t16-fx (16 tracks with their
// zones and TRACK FX chains) and churn (stealing, releases, notes ending).
bool in_smoke_set(const Row& row)
{
    if (!row.stereo || row.resampler.kind != ResamplerKind::sinc || !row.gate_setting()) {
        return false;
    }
    const std::string f = row.family();
    return (f == "cache" || f == "c+8" || f == "t16-fx" || (f == "churn" && !row.filter));
}

std::string env_string(const char* name)
{
#ifdef _MSC_VER
    char* value = nullptr;
    std::size_t size = 0;
    if (_dupenv_s(&value, &size, name) != 0 || value == nullptr) {
        return {};
    }
    std::string s(value);
    std::free(value);
    return s;
#else
    const char* value = std::getenv(name);
    return value != nullptr ? std::string(value) : std::string();
#endif
}

struct RowFilter {
    std::vector<std::string> families; // empty: every row
    std::vector<std::string> unknown;  // names no row has

    [[nodiscard]] bool quick() const noexcept { return !families.empty(); }
    [[nodiscard]] bool selects(const Row& row) const
    {
        return !quick() || in_smoke_set(row) ||
               std::find(families.begin(), families.end(), row.family()) != families.end();
    }
};

RowFilter row_filter(const std::vector<Row>& rows)
{
    RowFilter filter;
    const std::string spec = env_string("PUN_BENCH_ROWS");
    std::size_t start = 0;
    while (start <= spec.size()) {
        std::size_t end = spec.find_first_of(", ", start);
        if (end == std::string::npos) {
            end = spec.size();
        }
        const std::string name = spec.substr(start, end - start);
        start = end + 1;
        if (name.empty()) {
            continue;
        }
        filter.families.push_back(name);
        const bool known = name == "smoke" || std::any_of(rows.begin(), rows.end(),
                                                          [&](const Row& r) { return r.family() == name; });
        if (!known) {
            filter.unknown.push_back(name);
        }
    }
    return filter;
}

struct Fit {
    double slope = 0.0;     // us per voice per block
    double intercept = 0.0; // us per block with no voices
    int points = 0;         // rows in the fit (a quick run may have fewer than 2)
};

Fit fit_curve(const std::vector<Result>& results, bool stereo, const char* resampler, Keys keys)
{
    double n = 0, sx = 0, sy = 0, sxx = 0, sxy = 0;
    for (const Result& r : results) {
        if (r.row.kind != Kind::sustained || r.row.stereo != stereo || r.row.block != 128 || r.row.rate != 48000.0 ||
            r.row.keys != keys || r.row.live != 0 || r.row.ab || r.row.filter || r.row.tracks != 1 || r.row.fx || r.row.dist || r.row.lofi || r.row.pan || r.row.fx_delay || r.row.rvb || r.row.eq || r.row.compfx || r.row.gate || r.row.chop || r.row.comp || r.row.x8 || r.row.osc || r.row.speech || r.row.fm || r.row.stretch || r.row.keymap || r.row.spectrum || std::string(r.row.resampler.name) != resampler) {
            continue;
        }
        const double x = r.row.voices;
        const double y = r.mean_us;
        n += 1;
        sx += x;
        sy += y;
        sxx += x * x;
        sxy += x * y;
    }
    Fit f;
    f.points = static_cast<int>(n);
    const double d = n * sxx - sx * sx;
    if (n >= 2 && d != 0.0) {
        f.slope = (n * sxy - sx * sy) / d;
        f.intercept = (sy - f.slope * sx) / n;
    }
    return f;
}

std::FILE* open_output(const char* name)
{
    const std::string path = std::string(PUN_BENCHMARK_OUTPUT_DIR) + "/" + name;
    std::FILE* f = nullptr;
#ifdef _MSC_VER
    if (fopen_s(&f, path.c_str(), "w") != 0) {
        f = nullptr;
    }
#else
    f = std::fopen(path.c_str(), "w");
#endif
    if (f != nullptr) {
        std::printf("written: %s\n", path.c_str());
    }
    return f;
}

} // namespace

TEST_CASE("render benchmark: CPU per voice and worst-case block time", "[benchmark][sampler]")
{
    const Plan plan = pun::test::is_release_build() ? Plan{9, 5.0} : Plan{3, 1.0};
    const Samples samples;
    std::vector<Row> rows = benchmark_rows();
    const RowFilter filter = row_filter(rows);
    if (!filter.unknown.empty()) {
        std::string families;
        for (const Row& r : rows) {
            const std::string f = r.family();
            if (families.find(" " + f + " ") == std::string::npos) {
                families += " " + f + " ";
            }
        }
        std::string unknown;
        for (const std::string& u : filter.unknown) {
            unknown += " " + u;
        }
        FAIL("PUN_BENCH_ROWS names no row family:" << unknown << ". Families:" << families << " smoke");
    }
    std::erase_if(rows, [&](const Row& r) { return !filter.selects(r); });
    std::vector<Result> results;
    std::string thread;
    Engines engines;
    {
        const pun::test::BenchmarkThreadScope scope;
        thread = scope.description();
        pun::test::spin_cpu(0.3);
        for (const Row& row : rows) {
            const auto row_start = std::chrono::steady_clock::now();
            Engine& engine = engines.get(row, samples); // fills the cache (untimed) the first time
            results.push_back(run_row(row, plan, samples, engine));
            results.back().wall_seconds =
                std::chrono::duration<double>(std::chrono::steady_clock::now() - row_start).count();
        }
    }

    const pun::engine::PitchShifterSettings shifter_info = EngineConfig{}.pitch_shifter;
    std::uint32_t shifter_latency = 0;
    {
        Engine e(pun::test::manual_pitch_cache());
        e.prepare(48000.0, 128);
        shifter_latency = e.voices().shifter_latency();
    }

    std::printf("\n== render benchmark (issue #7, #9, ADR 0003) ==\n");
    std::printf("machine:  %s\n", pun::test::machine_description().c_str());
    std::printf("build:    %s%s\n", pun::test::build_description().c_str(),
                pun::test::is_release_build() ? "" : " (reported, not gated)");
    std::printf("thread:   %s\n", thread.c_str());
    if (filter.quick()) {
        std::string spec;
        for (const std::string& f : filter.families) {
            spec += (spec.empty() ? "" : ",") + f;
        }
        std::printf("rows:     QUICK MODE (PUN_BENCH_ROWS=%s): %zu rows, those families + the smoke set (issue "
                    "#67); not the full gate\n",
                    spec.c_str(), rows.size());
    } else {
        std::printf("rows:     full run, %zu rows\n", rows.size());
    }
    std::printf("method:   per row 1 warm-up + %d measured runs of %.1f s audio; every Engine::render (2 in, 2 out) "
                "timed with the high-resolution counter\n",
                plan.runs, plan.seconds);
    std::printf("columns:  block times in us; worst = gate statistic: per window of %zu blocks the smallest over the "
                "runs of the window's slowest block, then the largest window (ADR 0044); best run = smallest per-run "
                "max (ADR 0022, reported); %% = of the block duration; ns/vf = mean ns per voice per frame; xRT = "
                "times faster than real time; run max med = median per-run max; spread = slowest/fastest run mean - 1\n",
                gate_window_blocks);
    std::printf("keys:     root = every note on the root; cache = other keys from the pitch cache; live = other keys "
                "through live shifters; c+N = 64 cached voices + N live (issue #9, ADR 0027)\n");
    std::printf("shifter:  live: block %u, interval %u frames at 48 kHz, split computation %s, pre-roll %s; a live "
                "note sounds %u frames after its note on. Cache: block %.0f ms, interval %.0f ms, offline\n",
                shifter_info.block_frames_48k, shifter_info.interval_frames_48k,
                shifter_info.split_computation ? "on" : "off", shifter_info.pre_roll ? "on" : "off", shifter_latency,
                1000.0 * pun::engine::PitchRenderSettings{}.block_seconds,
                1000.0 * pun::engine::PitchRenderSettings{}.interval_seconds);
    for (int s = 0; s < 2; ++s) {
        if (engines.cached[s]) {
            const auto stats = engines.cached[s]->pitch_cache().stats();
            std::printf("cache:    %s 6 s at 44.1 kHz: %zu keys rendered in %.2f s (%.1f ms per key), %.1f MB\n",
                        s == 1 ? "stereo" : "mono", static_cast<std::size_t>(stats.keys_rendered), engines.fill_seconds[s],
                        1000.0 * stats.total_render_seconds / static_cast<double>(std::max<std::uint64_t>(stats.keys_rendered, 1)),
                        static_cast<double>(stats.cached_bytes) / 1e6);
        }
    }
    for (int s = 0; s < 2; ++s) {
        if (engines.ab[s][1]) {
            const auto a = engines.ab[s][1]->pitch_cache(pun::engine::SoundSlot::a).stats();
            const auto b = engines.ab[s][1]->pitch_cache(pun::engine::SoundSlot::b).stats();
            std::printf("cache:    A/B %s 6 s at 44.1 kHz, 32 keys each: A %zu keys %.1f MB + B %zu keys %.1f MB = "
                        "%.1f MB (issue #17)\n",
                        s == 1 ? "stereo" : "mono", a.cached_keys, static_cast<double>(a.cached_bytes) / 1e6,
                        b.cached_keys, static_cast<double>(b.cached_bytes) / 1e6,
                        static_cast<double>(a.cached_bytes + b.cached_bytes) / 1e6);
        }
    }
    std::printf("keys:     flt-r / flt-c = root / cache with the filter on: LP 2 kHz, reso 0.5, env +2 oct, one per "
                "voice (issue #24)\n");
    std::printf("keys:     t16-r / t16-c = root / cache with the voices over 16 tracks, each its own zone and "
                "pitch cache (issue #29)\n");
    std::printf("keys:     osc = cache with every voice a SAW oscillator instead of the sample (no cache, no "
                "resampler; issue #168)\n");
    std::printf("keys:     speech-robot, speech-tune = cache with every voice a held syllable of a SPEECH sound instead of "
                "the sample (no cache): MODE ROBOT and MODE TUNE, both with BLEND half (issues #351, #352, #422); "
                "speech-world: as speech-tune in MODE WORLD, 32 voices, its limit (issue #420)\n");
    std::printf("keys:     fm = cache with FM on every voice: RATIO 2, AMOUNT 2, FEEDBACK 0.3, the default FM "
                "envelope (issue #170)\n");
    std::printf("keys:     t16-fx = t16-c with 4 pass-through effects on every track's TRACK FX chain (issue #42)\n");
    std::printf("keys:     mod16 = t16-fx with 16 FREE LFOs, each on 16 BI targets, one per track (cutoff, Level, a "
                "pass-through's Gain or Mix; M16 on track 16: the master Level): 256 assignments (issue #119); gated, "
                "its mean reported against t16-fx's (ADR 0147)\n");
    std::printf("keys:     t16-dist = t16-c with a DISTORTION (default settings: SOFT, Drive 12 dB, 4x) on every "
                "track (issue #44); t16-dist50 = the same at Mix 0.5, with the phase-matched dry (issue #63)\n");
    std::printf("keys:     t16-lofi = t16-c with a LO-FI at AGE 0.8 on every track (drive, wow and flutter, hiss, "
                "crackle, both band filters) (issue #192)\n");
    std::printf("keys:     t16-pan = t16-c with an AUTOPAN at 1/16, RANDOM, depth 1 on every track (the image "
                "rotating every frame) (issue #214)\n");
    std::printf("keys:     t16-delay = t16-c with a DELAY (TRACK FX at its defaults: 1/8D, Fdbk 0.35, HP 80 Hz, "
                "LP 8 kHz, Mix 30%%) on every track (issue #217)\n");
    std::printf("keys:     t16-eq = t16-c with an EQ on every track, every band active (low cut 80 Hz, low shelf "
                "+4 dB, bell -6 dB Q 1.5, high shelf +3 dB) (issue #227)\n");
    std::printf("keys:     t16-reverb = t16-c with a REVERB TRACK FX at its defaults on every track (16-line FDN, "
                "Size 0.5, Decay 2 s, Pre 10 ms, Mix 25%%) (issue #218)\n");
    std::printf("keys:     t16-compfx = t16-c with a COMP TRACK FX on every track (KEY T1, threshold -40 dB, ratio 4, "
                "knee 6 dB, attack 1 ms: always reducing; KEY HPF 100 Hz) (issues #255, #256)\n");
    std::printf("keys:     t16-gate = t16-c with a GATE TRACK FX on every track (KEY T1, KEY HPF 100 Hz; half of them "
                "closed at RANGE -20 dB, half held open) (issue #335)\n");
    std::printf("keys:     t16-chop = t16-c with a CHOP TRACK FX on every track (PULSE at 1/32T, SWING 30%%, SMOOTH 50 ms: "
                "always on an edge) (issue #337)\n");
    std::printf("keys:     t16-comp = t16-c with every track's compressor ON (threshold -40 dB, ratio 4, knee 6 dB, "
                "attack 1 ms: always reducing) (issue #47)\n");
    std::printf("keys:     t16-x8 = t16-c with all 8 TRACK FX slots of every track full: FILTER, DISTORTION, DELAY, "
                "REVERB, AUTOPAN, EQ, DELAY (FREE 250 ms), REVERB (Size 0.8, Decay 4 s): 128 effects (issue #221)\n");
    std::printf("keys:     master = cache with the master COMP ON (threshold -40 dB, ratio 4, knee 6 dB, attack 1 ms, "
                "AUTO makeup +30 dB) driving the LIMIT (ceiling -0.3 dBFS, True Peak, lookahead 1 ms) into constant "
                "reduction; every other row runs with both OFF (issue #51)\n");
    std::printf("keys:     spectrum = cache with 8 analysis taps on: MAIN and tracks 1-7's POST, each read every 12 "
                "blocks outside the timed render (issue #223); gated, its mean reported against cache's (ADR 0249)\n");
    std::printf("keys:     clips = 16 tracks each looping a 1-bar clip of 1/16 two-note chords (cached keys) at "
                "%.0f BPM: 32 offs + 32 ons at every 1/16 (issue #32), with HEAR looping track 1's clip with its "
                "sound on its own voices (issue #327)\n",
                clips_bpm);
    std::printf("keys:     ab-r = A and B on their roots; ab-c = A from its cache, B an octave down from its own "
                "cache; vox counts A/B pairs (issue #17)\n");
    std::printf("\n%-9s %-6s %-6s %-5s %3s %4s %6s | %7s %7s %7s %7s %7s %7s | %6s %6s %6s %6s | %5s %6s | %7s %6s | "
                "%6s %5s | %6s\n",
                "scenario", "sample", "interp", "keys", "vox", "blk", "rate", "mean", "p50", "p99", "p99.9", "max", "worst",
                "worst%", "brun%", "p999%", "max%", "ns/vf", "xRT", "run max", "spread", "voices", "steal", "wall s");
    for (const Result& r : results) {
        std::printf("%-9s %-6s %-6s %-5s %3u %4u %6.0f | %7.1f %7.1f %7.1f %7.1f %7.1f %7.1f | %5.1f%% %5.1f%% %5.1f%% "
                    "%5.1f%% | %5.2f %6.0f | %7.1f %5.1f%% | %6.1f %5.0f | %6.1f%s\n",
                    kind_name(r.row.kind), r.row.stereo ? "stereo" : "mono", r.row.resampler.name,
                    r.row.keys_label().c_str(), r.row.voices, r.row.block, r.row.rate, r.mean_us, r.p50_us, r.p99_us,
                    r.p999_us, r.max_us, r.worst_us, r.pct(r.worst_us), r.pct(r.best_run_max_us), r.pct(r.p999_us),
                    r.pct(r.max_us),
                    r.ns_per_voice_frame(), r.realtime_factor(), r.run_max_median_us, r.run_mean_spread_pct,
                    r.average_voices, r.steals_per_run, r.wall_seconds, r.row.gated() ? "  [gate]" : "");
    }
    // Wall time per family (issue #67): what a quick run of it costs.
    std::printf("\nwall time per row family (s, every layout and resampler, cache fills included):");
    {
        std::vector<std::pair<std::string, double>> families;
        for (const Result& r : results) {
            const std::string f = r.row.family();
            auto it = std::find_if(families.begin(), families.end(), [&](const auto& p) { return p.first == f; });
            if (it == families.end()) {
                families.emplace_back(f, r.wall_seconds);
            } else {
                it->second += r.wall_seconds;
            }
        }
        double total = 0.0;
        for (const auto& [f, s] : families) {
            std::printf(" %s %.1f;", f.c_str(), s);
            total += s;
        }
        std::printf(" total %.1f\n", total);
    }
    std::printf("\nper voice (sustained, 128 / 48 kHz, least-squares fit of mean block time over 1-64 voices):\n");
    for (const ResamplerEntry& resampler : benchmark_resamplers) {
        for (const Keys keys : {Keys::root, Keys::cached, Keys::live}) {
            for (const bool stereo : {false, true}) {
                const Fit f = fit_curve(results, stereo, resampler.name, keys);
                if (f.points < 2) {
                    continue; // quick mode without that curve's rows
                }
                std::printf("  %-5s %-6s %-6s: %.3f us per voice per block = %.2f ns per voice-frame = %.3f%% of the "
                            "budget per voice; fixed %.2f us per block\n",
                            keys_name(keys), stereo ? "stereo" : "mono", resampler.name, f.slope,
                            1000.0 * f.slope / 128.0, 100.0 * f.slope / (1e6 * 128.0 / 48000.0), f.intercept);
            }
        }
    }

    bool gate_ok = true;
    std::printf("\ngate (ADR 0003: worst < 50%% of the block duration, 64 voices (speech-world: 32), 128 / 48 kHz):\n");
    for (const Result& r : results) {
        if (!r.row.gate_setting()) {
            continue;
        }
        const bool ok = r.pct(r.worst_us) < 50.0;
        if (r.row.gated()) {
            gate_ok = gate_ok && ok;
        }
        std::printf("  %-9s %-6s %-6s %-5s worst %.1f us = %.1f%% of %.0f us at block %zu "
                    "(best run %.1f%% at block %zu, pooled max %.1f%%, p99.9 %.1f%%): %s%s\n",
                    kind_name(r.row.kind), r.row.stereo ? "stereo" : "mono", r.row.resampler.name,
                    r.row.keys_label().c_str(), r.worst_us, r.pct(r.worst_us), r.budget_us, r.worst_block,
                    r.pct(r.best_run_max_us), r.best_run_block, r.pct(r.max_us), r.pct(r.p999_us), ok ? "pass" : "FAIL",
                    r.row.gated() ? "" : " (reported)");
    }
    // The live pool: the most live voices next to 64 cached ones that pass,
    // for each layout (the default must be at most the smaller). Full run
    // only: a quick run has only some of the c+N rows.
    for (const bool stereo : {false, true}) {
        if (filter.quick()) {
            break;
        }
        std::uint32_t largest = 0;
        for (const Result& r : results) {
            if (r.row.stereo == stereo && r.row.live > 0 && r.pct(r.worst_us) < 50.0) {
                largest = std::max(largest, r.row.live);
            }
        }
        std::printf("  live pool, %s: up to %u live voices pass next to 64 cached (tried up to %u); default %zu\n",
                    stereo ? "stereo" : "mono", largest, max_live_pool, VoicePool::default_live_shifters);
    }
    // Issue #119 (ADR 0135, 0147): the modulation load's mean against the
    // t16-fx row it builds on (same layout and resampler), when both ran.
    // 0135's target is under 5% over; reported alongside the gate above,
    // not gated (ADR 0147: the sub-block design costs about 20 us per block
    // for this load, a fixed amount that is 8-56% of t16-fx's mean).
    std::printf("\nmodulation (ADR 0135 target: mod16 mean < 5%% over t16-fx's, same layout and resampler; "
                "reported, ADR 0147):\n");
    for (const Result& r : results) {
        if (!r.row.mod || !r.row.gate_setting()) {
            continue;
        }
        const auto base = std::find_if(results.begin(), results.end(), [&](const Result& b) {
            return b.row.family() == "t16-fx" && b.row.stereo == r.row.stereo &&
                   b.row.resampler.kind == r.row.resampler.kind && b.row.gate_setting();
        });
        if (base == results.end()) {
            std::printf("  %-6s %-6s mod16 mean %.1f us: no t16-fx row ran (run mod16,t16-fx)\n",
                        r.row.stereo ? "stereo" : "mono", r.row.resampler.name, r.mean_us);
            continue;
        }
        const double over = 100.0 * (r.mean_us / base->mean_us - 1.0);
        std::printf("  %-6s %-6s mod16 mean %.1f us, t16-fx %.1f us: %+.1f%% (%+.1f us = %+.2f%% of the block): %s\n",
                    r.row.stereo ? "stereo" : "mono", r.row.resampler.name, r.mean_us, base->mean_us, over,
                    r.mean_us - base->mean_us, r.pct(r.mean_us - base->mean_us), over < 5.0 ? "within" : "over");
    }
    // Issue #296: VARI's mean against cache's, when both ran; reported.
    std::printf("\nvari (mean against cache's, same layout and resampler; reported):\n");
    for (const Result& r : results) {
        if (!r.row.vari) {
            continue;
        }
        const auto base = std::find_if(results.begin(), results.end(), [&](const Result& b) {
            return b.row.family() == "cache" && b.row.stereo == r.row.stereo && b.row.voices == 64 &&
                   b.row.resampler.kind == r.row.resampler.kind && b.row.gate_setting();
        });
        if (base != results.end()) {
            std::printf("  %-6s %-6s vari mean %.1f us, worst %.1f%%; cache %.1f us: %+.1f%%\n",
                        r.row.stereo ? "stereo" : "mono", r.row.resampler.name, r.mean_us, r.pct(r.worst_us),
                        base->mean_us, 100.0 * (r.mean_us / base->mean_us - 1.0));
        }
    }
    // Issue #223 (ADR 0249): the 8 analysis taps' mean against cache's (same
    // layout and resampler), when both ran. Target: within 2%; reported.
    std::printf("\nspectrum (ADR 0249 target: spectrum mean within 2%% of cache's, same layout and resampler; "
                "reported):\n");
    for (const Result& r : results) {
        if (!r.row.spectrum || !r.row.gate_setting()) {
            continue;
        }
        const auto base = std::find_if(results.begin(), results.end(), [&](const Result& b) {
            return b.row.family() == "cache" && b.row.voices == r.row.voices && b.row.stereo == r.row.stereo &&
                   b.row.resampler.kind == r.row.resampler.kind && b.row.gate_setting();
        });
        if (base == results.end()) {
            std::printf("  %-6s %-6s spectrum mean %.1f us: no cache row ran\n", r.row.stereo ? "stereo" : "mono",
                        r.row.resampler.name, r.mean_us);
            continue;
        }
        const double over = 100.0 * (r.mean_us / base->mean_us - 1.0);
        std::printf("  %-6s %-6s spectrum mean %.1f us, cache %.1f us: %+.1f%% (%+.1f us = %+.2f%% of the block): %s\n",
                    r.row.stereo ? "stereo" : "mono", r.row.resampler.name, r.mean_us, base->mean_us, over,
                    r.mean_us - base->mean_us, r.pct(r.mean_us - base->mean_us), over <= 2.0 ? "within" : "over");
    }
    // Issue #261 (ADR 0307): VARISPEED zones (a resampler read at the pitch
    // ratio) against the same keymap played from cached copies; reported.
    std::printf("\nkeymap-vs (ADR 0307: VARISPEED zones' mean against keymap's cached copies, same layout and "
                "resampler; reported):\n");
    for (const Result& r : results) {
        if (!r.row.keymap || !r.row.varispeed || !r.row.gate_setting()) {
            continue;
        }
        const auto base = std::find_if(results.begin(), results.end(), [&](const Result& b) {
            return b.row.family() == "keymap" && b.row.stereo == r.row.stereo &&
                   b.row.resampler.kind == r.row.resampler.kind && b.row.gate_setting();
        });
        if (base == results.end()) {
            std::printf("  %-6s %-6s keymap-vs mean %.1f us: no keymap row ran (run keymap,keymap-vs)\n",
                        r.row.stereo ? "stereo" : "mono", r.row.resampler.name, r.mean_us);
            continue;
        }
        const double over = 100.0 * (r.mean_us / base->mean_us - 1.0);
        std::printf("  %-6s %-6s keymap-vs mean %.1f us, keymap %.1f us: %+.1f%% (%+.1f us = %+.2f%% of the block)\n",
                    r.row.stereo ? "stereo" : "mono", r.row.resampler.name, r.mean_us, base->mean_us, over,
                    r.mean_us - base->mean_us, r.pct(r.mean_us - base->mean_us));
    }
    std::printf("  %s%s\n", pun::test::is_release_build() ? (gate_ok ? "PASS" : "FAIL")
                                                         : (gate_ok ? "pass (debug: not gated)"
                                                                    : "over (debug: not gated)"),
                filter.quick() ? " (quick mode: these rows only)" : "");

    if (std::FILE* csv = open_output("render_benchmark.csv")) {
        std::fprintf(csv, "scenario,sample,resampler,voices,block,rate,runs,blocks_per_run,budget_us,mean_us,p50_us,"
                          "p99_us,p999_us,max_us,worst_us,worst_pct,p999_pct,max_pct,ns_per_voice_frame,realtime_x,"
                          "run_max_median_us,run_mean_spread_pct,average_voices,steals_per_run,publishes_per_run,"
                          "gated,worst_block,build,machine,keys,live_voices,best_run_max_us,best_run_max_pct,"
                          "best_run_block,gate_window_blocks,ab,filter,tracks,fx,dist,dist_mix,comp,send,delay,reverb,master,"
                          "mod\n");
        const std::string build = pun::test::build_description();
        const std::string machine = pun::test::machine_description();
        for (const Result& r : results) {
            std::fprintf(csv,
                         "%s,%s,%s,%u,%u,%.0f,%d,%zu,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.2f,%.2f,%.2f,%.3f,%.1f,"
                         "%.3f,%.2f,%.2f,%.1f,%.1f,%d,%zu,\"%s\",\"%s\",%s,%u,%.3f,%.2f,%zu,%zu,%d,%d,%u,%d,%d,%.2f,%d,%d,%d,%d,%d,"
                         "%d\n",
                         kind_name(r.row.kind), r.row.stereo ? "stereo" : "mono", r.row.resampler.name, r.row.voices,
                         r.row.block, r.row.rate, r.runs, r.blocks_per_run, r.budget_us, r.mean_us, r.p50_us,
                         r.p99_us, r.p999_us, r.max_us, r.worst_us, r.pct(r.worst_us), r.pct(r.p999_us),
                         r.pct(r.max_us), r.ns_per_voice_frame(), r.realtime_factor(), r.run_max_median_us,
                         r.run_mean_spread_pct, r.average_voices, r.steals_per_run, r.publishes_per_run,
                         r.row.gated() ? 1 : 0, r.worst_block, build.c_str(), machine.c_str(),
                         keys_name(r.row.keys), r.row.live, r.best_run_max_us, r.pct(r.best_run_max_us),
                         r.best_run_block, gate_window_blocks, r.row.ab ? 1 : 0, r.row.filter ? 1 : 0, r.row.tracks, r.row.fx ? 1 : 0,
                         r.row.dist ? 1 : 0, static_cast<double>(r.row.dist_mix), r.row.comp ? 1 : 0, 0,
                         0, 0, r.row.master ? 1 : 0, r.row.mod ? 1 : 0); // send, delay, reverb: 0 since issue #221 (the columns stay)
        }
        std::fclose(csv);
    }

    for (const Result& r : results) {
        INFO(kind_name(r.row.kind) << " " << (r.row.stereo ? "stereo" : "mono") << " " << r.row.keys_label() << " "
                                   << r.row.voices);
        CHECK(r.voices_as_expected);
        if (r.row.kind == Kind::churn || r.row.kind == Kind::swaps) {
            CHECK(r.steals_per_run > 10.0 * plan.seconds); // the churn really steals
        }
        if (r.row.kind == Kind::clips) {
            // 16 tracks x 2 notes x (on + off) per 1/16 at clips_bpm.
            CHECK(r.clip_notes_per_run > 0.9 * 64.0 * 4.0 * clips_bpm / 60.0 * plan.seconds);
        }
        if (r.row.kind == Kind::swaps) {
            CHECK(r.publishes_per_run > 50.0 * plan.seconds);
        }
    }
    if (pun::test::is_release_build()) {
        CHECK(gate_ok);
    }
}

TEST_CASE("pitch cache benchmark: render time and memory per key", "[benchmark][pitch-cache]")
{
    // Stereo 48 kHz sounds: 4 bars at 120 BPM (8 s) and 30 s. A few keys
    // each, timed on this thread (the cache thread does the same work).
    struct Sound {
        const char* name;
        double seconds;
    };
    const Sound sounds[] = {{"4 bars @120", 8.0}, {"30 s", 30.0}};
    const double shifts[] = {7.0, -12.0, 12.0, -5.0};
    const bool release = pun::test::is_release_build();
    std::printf("\n== pitch cache benchmark (issue #9, ADR 0027) ==\n");
    std::printf("build: %s; render: block %.0f ms, interval %.0f ms, stereo 48 kHz\n",
                pun::test::build_description().c_str(), 1000.0 * pun::engine::PitchRenderSettings{}.block_seconds,
                1000.0 * pun::engine::PitchRenderSettings{}.interval_seconds);
    std::FILE* csv = open_output("pitch_cache_benchmark.csv");
    if (csv != nullptr) {
        std::fprintf(csv, "sound,seconds,frames,channels,keys,mean_ms_per_key,max_ms_per_key,mb_per_key,"
                          "mb_for_48_keys,realtime_x,build\n");
    }
    for (const Sound& sound : sounds) {
        const double seconds = release ? sound.seconds : sound.seconds / 8.0;
        const auto frames = static_cast<std::size_t>(seconds * 48000.0);
        const auto sample = Sample::make_stereo(48000.0, pun::test::sine_wave(220.0, 48000.0, frames, 0.3),
                                                pun::test::sine_wave(331.0, 48000.0, frames, 0.3));
        double total = 0.0;
        double worst = 0.0;
        std::size_t bytes = 0;
        for (const double shift : shifts) {
            const auto t0 = std::chrono::steady_clock::now();
            const auto copy = pun::engine::render_pitch_shifted(*sample, shift);
            const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            REQUIRE(copy != nullptr);
            CHECK(copy->frames() == sample->frames());
            total += s;
            worst = std::max(worst, s);
            bytes = static_cast<std::size_t>(copy->frames()) * copy->channel_count() * sizeof(float);
        }
        const double mean = total / static_cast<double>(std::size(shifts));
        const double mb = static_cast<double>(bytes) / 1e6;
        std::printf("  %-12s %5.1f s stereo: %.1f ms per key (max %.1f), %.0fx real time; %.2f MB per key, "
                    "%.0f MB for +-24 keys\n",
                    sound.name, seconds, 1000.0 * mean, 1000.0 * worst, seconds / mean, mb, 48.0 * mb);
        if (csv != nullptr) {
            std::fprintf(csv, "\"%s\",%.1f,%zu,2,%zu,%.2f,%.2f,%.3f,%.1f,%.1f,\"%s\"\n", sound.name, seconds, frames,
                         std::size(shifts), 1000.0 * mean, 1000.0 * worst, mb, 48.0 * mb, seconds / mean,
                         pun::test::build_description().c_str());
        }
    }
    if (csv != nullptr) {
        std::fclose(csv);
    }
}

TEST_CASE("input path benchmark: InputMapper::handle", "[benchmark][input]")
{
    // Engine only: control event -> commands through the default mapping,
    // the work the message thread does per key or MIDI event (ADR 0020).
    InputMapper mapper;
    const char* keys[] = {"key:A", "key:W", "key:S", "key:E", "key:D", "key:F",
                          "key:T", "key:G", "key:Y", "key:H", "key:U", "key:J"};
    std::vector<ControlEvent> events;
    for (int round = 0; round < 1000; ++round) {
        for (const char* k : keys) {
            events.push_back(ControlEvent::press(k, 1.0f));
        }
        for (const char* k : keys) {
            events.push_back(ControlEvent::release(k));
        }
        for (int note = 48; note < 60; ++note) {
            const std::string id = "midi:ch1:note:" + std::to_string(note);
            events.push_back(ControlEvent::press(id, 0.8f));
            events.push_back(ControlEvent::release(id));
        }
        events.push_back(ControlEvent::axis("midi:ch1:cc:7", 0.5f));
        events.push_back(ControlEvent::press("key:Q", 1.0f)); // unbound
    }
    std::vector<Command> out;
    out.reserve(64);
    std::vector<double> times;
    times.reserve(events.size());
    std::size_t commands = 0;
    double total_us = 0.0;
    {
        const pun::test::BenchmarkThreadScope scope;
        for (const ControlEvent& e : events) { // warm-up
            out.clear();
            mapper.handle(e, out);
        }
        const double tick_us = 1e6 * pun::test::bench_seconds_per_tick();
        const std::int64_t start = pun::test::bench_ticks();
        for (const ControlEvent& e : events) {
            out.clear();
            const std::int64_t t0 = pun::test::bench_ticks();
            mapper.handle(e, out);
            const std::int64_t t1 = pun::test::bench_ticks();
            times.push_back(static_cast<double>(t1 - t0) * tick_us);
            commands += out.size();
        }
        total_us = static_cast<double>(pun::test::bench_ticks() - start) * tick_us;
    }
    std::sort(times.begin(), times.end());
    const double mean = total_us / static_cast<double>(events.size());
    const double p50 = pun::test::percentile_sorted(times, 0.5);
    const double p99 = pun::test::percentile_sorted(times, 0.99);
    const double p999 = pun::test::percentile_sorted(times, 0.999);
    const double tick = 1e6 * pun::test::bench_seconds_per_tick();
    std::printf("\n== input path benchmark (InputMapper::handle, default mapping) ==\n");
    std::printf("build: %s; %zu events -> %zu commands; counter resolution %.3f us\n",
                pun::test::build_description().c_str(), events.size(), commands, tick);
    std::printf("per event (us): mean %.3f (incl. timer reads), p50 %.3f, p99 %.3f, p99.9 %.3f, max %.3f\n", mean, p50,
                p99, p999, times.back());
    if (std::FILE* csv = open_output("input_benchmark.csv")) {
        std::fprintf(csv, "events,commands,mean_us,p50_us,p99_us,p999_us,max_us,timer_resolution_us,build\n");
        std::fprintf(csv, "%zu,%zu,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,\"%s\"\n", events.size(), commands, mean, p50, p99,
                     p999, times.back(), tick, pun::test::build_description().c_str());
        std::fclose(csv);
    }
    CHECK(commands == 1000u * (12u * 2u + 12u * 2u + 1u)); // notes on/off and the CC's set_parameter
    CHECK(mapper.held_count() == 0u);
}

TEST_CASE("resampler benchmark: ns per read, and offline resample() speed", "[benchmark][resampler]")
{
    // One channel read frame by frame at a fixed increment, as a voice does
    // (issue #10): the cost per read for each resampler and the increments a
    // voice meets (44.1 kHz sample at 48 kHz, same rate, 48 kHz sample at
    // 44.1 kHz, 96 kHz sample at 48 kHz). The engine rows above give the
    // same thing in context (ns/vf); this isolates the resampler.
    const double seconds = pun::test::is_release_build() ? 2.0 : 0.2;
    const auto sample = pun::test::sine_sample(440.0, 48000.0, 4.0, 0.5);
    const pun::engine::SincTable table;
    const pun::engine::LinearResampler linear;
    const pun::engine::SincResampler sinc(table);
    struct Step {
        const char* name;
        double increment;
    };
    const Step steps[] = {{"44.1k at 48k", 44100.0 / 48000.0},
                          {"same rate", 1.0},
                          {"48k at 44.1k", 48000.0 / 44100.0},
                          {"96k at 48k", 2.0}};
    std::printf("\n== resampler benchmark (issue #10) ==\nbuild: %s; one channel, %.0f s of output per row\n",
                pun::test::build_description().c_str(), seconds);
    const auto frames = static_cast<std::size_t>(seconds * 48000.0);
    const double end = static_cast<double>(sample->frames());
    const double tick_ns = 1e9 * pun::test::bench_seconds_per_tick();
    double sink = 0.0;
    std::FILE* csv = open_output("resampler_benchmark.csv");
    if (csv != nullptr) {
        std::fprintf(csv, "resampler,increment,ns_per_read,build\n");
    }
    {
        const pun::test::BenchmarkThreadScope scope;
        pun::test::spin_cpu(0.2);
        for (const Step& s : steps) {
            // Best of 3 runs, ns per read.
            auto time_reads = [&](const auto& r) {
                double best = 1e300;
                for (int run = 0; run < 3; ++run) {
                    double position = 0.0;
                    float acc = 0.0f;
                    const std::int64_t t0 = pun::test::bench_ticks();
                    for (std::size_t i = 0; i < frames; ++i) {
                        acc += r.read(sample->channel(0), position, s.increment);
                        position += s.increment;
                        if (position >= end) {
                            position -= end;
                        }
                    }
                    const std::int64_t t1 = pun::test::bench_ticks();
                    sink += acc;
                    best = std::min(best, static_cast<double>(t1 - t0) * tick_ns / static_cast<double>(frames));
                }
                return best;
            };
            const double ns[2] = {time_reads(linear), time_reads(sinc)};
            if (csv != nullptr) {
                for (int k = 0; k < 2; ++k) {
                    std::fprintf(csv, "%s,%.6f,%.3f,\"%s\"\n", k == 0 ? "linear" : "sinc", s.increment, ns[k],
                                 pun::test::build_description().c_str());
                }
            }
            std::printf("  %-13s (increment %.4f): linear %6.2f ns, sinc %6.2f ns per read (%.1fx)\n", s.name,
                        s.increment, ns[0], ns[1], ns[1] / ns[0]);
        }
        // Offline: a 10 s mono buffer converted.
        const auto input = pun::test::sine_wave(440.0, 44100.0, 441000, 0.5);
        for (const double step : {44100.0 / 48000.0, 1.5, 3.0}) {
            const std::int64_t t0 = pun::test::bench_ticks();
            const std::vector<float> out = pun::engine::resample(input, step, table);
            const std::int64_t t1 = pun::test::bench_ticks();
            sink += out[out.size() / 2];
            const double s = static_cast<double>(t1 - t0) * tick_ns * 1e-9;
            std::printf("  resample() 10 s mono, step %.4f: %.1f ms (%.0fx real time)\n", step, 1000.0 * s, 10.0 / s);
        }
    }
    if (csv != nullptr) {
        std::fclose(csv);
    }
    CHECK(std::isfinite(sink));
}

TEST_CASE("listen benchmark: CPU per listening track", "[benchmark][track]")
{
    // Issue #13: the always-listening buffers on the real render path
    // (2 inputs, 2 outputs, 128 frames at 48 kHz, no voices). Each row
    // listens on `tracks` tracks for 40 s of audio per run, so every ring
    // (30 s) wraps; the cost per track is the row's mean block time minus
    // the no-track row's, divided by the tracks. listen_mb: every track's
    // listen buffer (only live tracks have one; issue #28). Reported, not gated.
    struct ListenRow {
        const char* name;
        std::size_t tracks;
        pun::engine::TrackSource source;
        bool monitor;
    };
    const ListenRow rows[] = {
        {"none", 0, pun::engine::TrackSource::none(), false},
        {"stereo input", 1, pun::engine::TrackSource::stereo(0), false},
        {"stereo input", 8, pun::engine::TrackSource::stereo(0), false},
        {"mono input", 8, pun::engine::TrackSource::mono(0), false},
        {"stereo input, monitored", 8, pun::engine::TrackSource::stereo(0), true},
        {"master", 8, pun::engine::TrackSource::master(), false},
        // Issue #28: the TRACKS row allows 16 (ADR 0052).
        {"stereo input", 16, pun::engine::TrackSource::stereo(0), false},
        {"mono input", 16, pun::engine::TrackSource::mono(0), false},
        {"stereo input, monitored", 16, pun::engine::TrackSource::stereo(0), true},
        {"master", 16, pun::engine::TrackSource::master(), false},
    };
    constexpr std::uint32_t block = 128;
    constexpr double rate = 48000.0;
    constexpr int runs = 3;
    const auto blocks = static_cast<std::size_t>(40.0 * rate / block);
    const double budget_us = 1e6 * block / rate;
    const double tick_us = 1e6 * pun::test::bench_seconds_per_tick();

    std::vector<float> in_l(block), in_r(block), out_l(block), out_r(block);
    std::mt19937 rng(13);
    std::uniform_real_distribution<float> noise(-0.01f, 0.01f);
    for (std::uint32_t i = 0; i < block; ++i) {
        in_l[i] = noise(rng);
        in_r[i] = noise(rng);
    }
    const float* inputs[] = {in_l.data(), in_r.data()};
    float* outputs[] = {out_l.data(), out_r.data()};

    struct Measured {
        double mean_us = 0.0; // best run's mean
        double p999_us = 0.0;
        double worst_us = 0.0; // the smallest per-run maximum (ADR 0022)
        double listen_mb = 0.0; // every track's listen buffer (issue #28)
    };
    std::vector<Measured> measured;
    for (const ListenRow& row : rows) {
        Engine engine;
        engine.prepare(rate, block);
        for (std::size_t t = 0; t < row.tracks; ++t) {
            REQUIRE(engine.set_track_source(t, row.source));
            REQUIRE(engine.set_track_monitor(t, row.monitor));
        }
        Measured m;
        m.mean_us = 1e300;
        m.worst_us = 1e300;
        std::vector<double> times;
        times.reserve(blocks * runs);
        const pun::test::BenchmarkThreadScope scope;
        for (int run = -1; run < runs; ++run) {
            double total = 0.0;
            double max = 0.0;
            for (std::size_t b = 0; b < blocks; ++b) {
                const std::int64_t t0 = pun::test::bench_ticks();
                engine.render(inputs, 2, outputs, 2, block);
                const double us = static_cast<double>(pun::test::bench_ticks() - t0) * tick_us;
                Event e{};
                while (engine.pop_event(e)) {
                }
                if (run >= 0) {
                    total += us;
                    max = std::max(max, us);
                    times.push_back(us);
                }
            }
            if (run >= 0) {
                m.mean_us = std::min(m.mean_us, total / static_cast<double>(blocks));
                m.worst_us = std::min(m.worst_us, max);
            }
        }
        std::sort(times.begin(), times.end());
        m.p999_us = pun::test::percentile_sorted(times, 0.999);
        for (std::size_t t = 0; t < engine.track_count(); ++t) {
            if (const auto b = engine.track_status(t).buffer) {
                m.listen_mb += static_cast<double>(b->capacity() * b->channels() * sizeof(float)) / 1e6;
            }
        }
        measured.push_back(m);
        if (row.tracks > 0) {
            const auto& buffer = *engine.track_status(0).buffer;
            CHECK(buffer.available() == static_cast<std::int64_t>(buffer.held())); // full: it wrapped
        }
    }

    std::printf("\n== listen benchmark (issue #13: always-listening tracks, 2 in / 2 out, %u frames @ %.0f Hz, "
                "no voices) ==\n",
                block, rate);
    std::printf("build: %s; %d measured runs of 40 s audio per row (each ring wraps); budget %.1f us per block\n",
                pun::test::build_description().c_str(), runs, budget_us);
    std::printf("%-26s %6s %10s %10s %10s %14s %14s %10s\n", "source", "tracks", "mean_us", "p999_us", "worst_us",
                "us_per_track", "pct_per_track", "listen_mb");
    std::FILE* csv = open_output("listen_benchmark.csv");
    if (csv != nullptr) {
        std::fprintf(csv, "source,tracks,block,rate,runs,mean_us,p999_us,worst_us,us_per_track,pct_block_per_track,"
                          "listen_mb,build\n");
    }
    for (std::size_t i = 0; i < measured.size(); ++i) {
        const ListenRow& row = rows[i];
        const Measured& m = measured[i];
        const double per_track =
            row.tracks > 0 ? (m.mean_us - measured[0].mean_us) / static_cast<double>(row.tracks) : 0.0;
        const double pct = 100.0 * per_track / budget_us;
        std::printf("%-26s %6zu %10.3f %10.3f %10.3f %14.4f %13.3f%% %10.1f\n", row.name, row.tracks, m.mean_us,
                    m.p999_us, m.worst_us, per_track, pct, m.listen_mb);
        if (csv != nullptr) {
            std::fprintf(csv, "\"%s\",%zu,%u,%.0f,%d,%.4f,%.4f,%.4f,%.5f,%.5f,%.2f,\"%s\"\n", row.name, row.tracks,
                         block, rate, runs, m.mean_us, m.p999_us, m.worst_us, per_track, pct, m.listen_mb,
                         pun::test::build_description().c_str());
        }
    }
    if (csv != nullptr) {
        std::fclose(csv);
    }
}

TEST_CASE("direction benchmark: 64 voices turning around", "[benchmark][direction]")
{
    // Issue #16: a turn reads two directions for ~5 ms (turn_frames). Each
    // row plays 64 stereo voices on the root key (the plain voice path that
    // cached copies take too, without 64 copies' memory) for 5 s of audio
    // per run, either steady (forward, or reversed) or flipping the zone's
    // direction every 2 blocks, so every voice is always in a crossfade
    // (the worst case). 128 frames at 48 kHz, sinc. Reported, not gated.
    constexpr std::uint32_t block = 128;
    constexpr double rate = 48000.0;
    constexpr int runs = 3;
    const auto blocks = static_cast<std::size_t>(5.0 * rate / block);
    const double budget_us = 1e6 * block / rate;
    const double tick_us = 1e6 * pun::test::bench_seconds_per_tick();
    std::vector<float> out_l(block), out_r(block);
    float* outputs[] = {out_l.data(), out_r.data()};

    std::printf("\n== direction benchmark (issue #16: 64 stereo voices, plain path, %u frames @ %.0f Hz, sinc) ==\n",
                block, rate);
    std::printf("build: %s; 1 warm-up + %d measured runs of 5 s audio per row; budget %.1f us per block\n",
                pun::test::build_description().c_str(), runs, budget_us);
    std::printf("%-10s %-10s %10s %10s %10s %8s\n", "sample", "mode", "mean_us", "p999_us", "worst_us", "worst%");
    for (const double sample_rate : {48000.0, 44100.0}) {
        const auto frames = static_cast<std::size_t>(30.0 * sample_rate); // outlasts a row (2 + 20 s)
        const auto sound = Sample::make_stereo(sample_rate, pun::test::sine_wave(440.0, sample_rate, frames, 0.01),
                                               pun::test::sine_wave(445.0, sample_rate, frames, 0.01));
        Engine engine(pun::test::manual_pitch_cache({}, 0));
        engine.prepare(rate, block);
        auto snapshot = [&](pun::engine::PlayDirection d) {
            auto s = pun::test::sampler_snapshot(sound, 100);
            s->zone.direction = d;
            return s;
        };
        for (const char* mode : {"forward", "reverse", "turning"}) {
            const bool turning = std::string(mode) == "turning";
            bool reversed = std::string(mode) == "reverse";
            engine.publish(snapshot(reversed ? pun::engine::PlayDirection::reverse : pun::engine::PlayDirection::forward));
            for (int v = 0; v < 64; ++v) {
                (void)engine.push_command(Command::make_note_on(100, 0.5f)); // 64 voices on the root
            }
            // Untimed: 2 s in (turning: 15 s, mid-sound: when renders outrun
            // housekeeping some publishes wait, flips merge and the position
            // drifts a little).
            for (int i = 0; i < (turning ? 5625 : 750); ++i) {
                engine.render(outputs, 2, block);
                Event e{};
                while (engine.pop_event(e)) {
                }
            }
            double mean = 1e300;
            double worst = 1e300;
            std::vector<double> times;
            times.reserve(blocks * runs);
            const pun::test::BenchmarkThreadScope scope;
            for (int run = -1; run < runs; ++run) {
                double total = 0.0;
                double max = 0.0;
                for (std::size_t b = 0; b < blocks; ++b) {
                    if (turning && b % 2 == 0) { // published between blocks, off the timed region
                        reversed = !reversed;
                        engine.publish(snapshot(reversed ? pun::engine::PlayDirection::reverse
                                                         : pun::engine::PlayDirection::forward));
                    }
                    const std::int64_t t0 = pun::test::bench_ticks();
                    engine.render(outputs, 2, block);
                    const double us = static_cast<double>(pun::test::bench_ticks() - t0) * tick_us;
                    Event e{};
                    while (engine.pop_event(e)) {
                    }
                    if (run >= 0) {
                        total += us;
                        max = std::max(max, us);
                        times.push_back(us);
                    }
                }
                if (run >= 0) {
                    mean = std::min(mean, total / static_cast<double>(blocks));
                    worst = std::min(worst, max);
                }
            }
            CHECK(engine.voices().active_voices() == 64);
            std::sort(times.begin(), times.end());
            std::printf("%-10s %-10s %10.3f %10.3f %10.3f %7.2f%%\n", sample_rate == 48000.0 ? "48 kHz" : "44.1 kHz",
                        mode, mean, pun::test::percentile_sorted(times, 0.999), worst, 100.0 * worst / budget_us);
            (void)engine.push_command(Command::make_note_off(100));
            for (int i = 0; i < 400; ++i) { // the releases end
                engine.render(outputs, 2, block);
                Event e{};
                while (engine.pop_event(e)) {
                }
            }
            CHECK(engine.voices().active_voices() == 0);
        }
    }
}
