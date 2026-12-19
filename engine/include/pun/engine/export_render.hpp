// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// EXPORT (issue #157, ADR 0008, 0182): an offline render of a set.
//
// An ExportRender renders a snapshot of a set (a SetState, captured as for
// a save, ADR 0166) in a fresh Engine of its own, with no device, block by
// block and as fast as the CPU allows, into a caller's sink. It runs on the
// caller's thread (the app runs it on a worker); progress() and cancel()
// work from any other thread. The live engine is not touched: nothing in
// the engine is global (ADR 0007), so the two only share the CPU.
//
// The range:
//   song       the SONG CHAIN once, from step 1 (LOOP is ignored);
//   from_step  from step k to the chain's end;
//   step       step k alone, for its length x repeat;
//   scene      scene s for N bars (0: the scene's length), hand launched.
// The transport starts at 001.1 at the export's first frame, with the
// range's first step (or the scene) launched at once, and stops on the
// range's last bar line, as at the chain's end (ADR 0171: clips stop,
// release tails ring). The output is lined up with the transport: the
// master limiter's latency (Engine::output_latency) is skipped at the
// start and rendered on at the end, so bar 1 is the first frame and the
// last bar line is frame music_frames.
//
// The tempo (issue #339): the set's at step 1, then the scenes' TEMPOs and
// ramps as played. A range inside the chain starts at the tempo the steps
// before it leave, a ramp still under way included; a scene alone at the
// set's. The length (frames, progress) is counted from the same timeline
// (Engine::timeline_after). KEEP PITCH plays the copies made for the
// scenes' tempos, all of them rendered in PREPARING.
//
// The tail, after the last bar line (transport stopped):
//   off            nothing;
//   seconds        that long (0..max_tail_seconds);
//   until_silence  until the master stays below -90 dBFS (both sides) for
//                  0.5 s, the 0.5 s included; at most max_tail_seconds.
//
// Determinism: two renders of the same set and settings give the same
// samples, bit for bit, whatever the machine's load. The engine runs with
// every background thread off (pitch caches, shapers, key analysis, take
// copier): all of it is done on the caller's thread, before the first
// block (PREPARING) or between blocks. Its random sources are already
// seeded (the RANDOM modulators and LFO S&H by their SEED, a set setting;
// the arpeggiator's RANDOM, the bitcrusher's dither and the pitch
// shifter's phases by fixed seeds) and start from a fresh engine's state.
//
// Quality: every track's sounds play through the sinc resampler, whatever
// the set says. The pitch caches render first (PREPARING): for every sound,
// the keys the range's clips play and the keys within
// pitch_range_semitones of its root. A key played without a copy anyway
// (a MIDI FX note outside both) is silent where it is first played, as
// live; it is rendered before the next block.
//
// Not rendered: live inputs (no input is given to the engine; SOUND IN and
// monitoring are not in a set) and record arming (not in a set either). No
// click, no count-in (Engine::set_export).
//
// No I/O here (ADR 0001): files are platform's (the writer, issue #159).

#include <pun/engine/audio_thread_guard.hpp>
#include <pun/engine/pitch_cache.hpp>
#include <pun/engine/scene.hpp>
#include <pun/engine/set_state.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace pun::engine {

enum class ExportRangeKind : std::uint8_t { song, from_step, step, scene };

struct ExportRange {
    ExportRangeKind kind = ExportRangeKind::song;
    std::size_t step = 0;     // from_step, step: the chain step (0-based)
    SceneId scene = no_scene; // scene
    std::uint32_t bars = 0;   // scene: how long (0: the scene's length)

    [[nodiscard]] static ExportRange song() noexcept { return {}; }
    [[nodiscard]] static ExportRange from_step(std::size_t k) noexcept { return {ExportRangeKind::from_step, k}; }
    [[nodiscard]] static ExportRange step_alone(std::size_t k) noexcept { return {ExportRangeKind::step, k}; }
    [[nodiscard]] static ExportRange scene_bars(SceneId s, std::uint32_t n = 0) noexcept
    {
        return {ExportRangeKind::scene, 0, s, n};
    }
};

enum class ExportTailKind : std::uint8_t { off, seconds, until_silence };

struct ExportTail {
    static constexpr double max_seconds = 30.0;
    static constexpr double silence_dbfs = -90.0;
    static constexpr double silence_hold_seconds = 0.5;

    ExportTailKind kind = ExportTailKind::off;
    double seconds = 0.0; // seconds: how long (clamped to 0..max_seconds)

    [[nodiscard]] static ExportTail off() noexcept { return {}; }
    [[nodiscard]] static ExportTail fixed(double s) noexcept { return {ExportTailKind::seconds, s}; }
    [[nodiscard]] static ExportTail until_silence() noexcept { return {ExportTailKind::until_silence, 0.0}; }
};

struct ExportSettings {
    ExportRange range;
    ExportTail tail;
    double sample_rate = 48000.0; // the engine renders at this rate
    std::uint32_t block_frames = 512;
    // The offline engine's tracks: 0, as many as the live one has by
    // default (EngineConfig::tracks), or more if the set holds more.
    std::size_t tracks = 0;
    // PREPARING renders the keys this far either side of each sound's root,
    // after the keys the clips play (the live cache's default range).
    int pitch_range_semitones = PitchCacheSettings{}.range_semitones;
    // Keys PREPARING renders besides those, on every track's sounds (issue
    // #449: the notes a preview's MIDI FX add to its clip).
    std::vector<std::uint8_t> keys;
    // Stems (issue #158): every block also carries each track
    // (ExportBlock::tracks). Off: the mix alone, at no cost.
    bool stems = false;
    // Debug builds: where the offline engine's audio-thread violations go
    // (nullptr: print and abort; EngineConfig). Ignored in release builds.
    ViolationHandler violation_handler = nullptr;
    void* violation_context = nullptr;
};

// A stereo block (left, right), valid during the sink's write() only.
struct ExportStereo {
    const float* left = nullptr;
    const float* right = nullptr;
};

// One block handed to the sink, with the stems (issue #158, ADR 0182) when
// ExportSettings::stems is on, under the same frame range as `master`:
//   tracks   one per offline-engine track (index = track): the track after
//            its TRACK FX (its DELAYs and REVERBs included: no returns
//            since ADR 0245), compressor and Level / Pan / MUTE.
// They are taken before the master, carry the master gain, and are shifted
// by the limiter's latency like the master, so they line up with it sample
// for sample: the tracks' sum = the master's input (exact within float
// rounding); with the master COMP and LIMIT off (and its fader at 0 dB),
// the master. Stems off: empty.
struct ExportBlock {
    std::int64_t first_frame = 0; // in the export: 0 is bar 1
    std::uint32_t frames = 0;
    ExportStereo master;          // MAIN: after the master COMP, LIMIT and fader
    std::span<const ExportStereo> tracks;
};

struct ExportStart {
    double sample_rate = 48000.0;
    std::int64_t music_frames = 0;     // the range, to its last bar line
    std::int64_t estimated_frames = 0; // with the tail (until silence: the shortest)
    // Stems: how many tracks each block carries (0 when off).
    std::size_t tracks = 0;
};

// Where an export's blocks go (platform's writer; tests' buffers). Called
// on the render's thread, in order. False from either: the export fails
// (the writer's own reason is the writer's to keep).
class ExportSink {
public:
    virtual ~ExportSink() = default;
    // Once, before the first block.
    virtual bool begin(const ExportStart& start)
    {
        (void)start;
        return true;
    }
    virtual bool write(const ExportBlock& block) = 0;
};

enum class ExportPhase : std::uint8_t { idle, preparing, rendering, finished };
enum class ExportStatus : std::uint8_t { done, cancelled, failed };

struct ExportProgress {
    ExportPhase phase = ExportPhase::idle;
    // PREPARING: pitch-cache keys (and shapes, key detections) done, and
    // done plus what is left (an estimate: a detection can change a root).
    std::uint64_t prepare_done = 0;
    std::uint64_t prepare_total = 0;
    // Rendering: frames handed to the sink, and the frames expected in all
    // (until silence: grows while the tail rings on).
    std::int64_t frames_done = 0;
    std::int64_t frames_total = 0;
};

struct ExportResult {
    ExportStatus status = ExportStatus::failed;
    std::int64_t frames = 0;       // handed to the sink
    std::int64_t music_frames = 0; // of them, the range (the rest is tail)
    std::string error;             // failed: why
    // Stems: each track's peak (absolute, both sides) over
    // the frames handed to the sink; 0: silent throughout (the writer
    // leaves it out). Empty when stems are off.
    std::vector<float> track_peaks;
};

class ExportRender {
public:
    ExportRender(SetState set, ExportSettings settings);

    ExportRender(const ExportRender&) = delete;
    ExportRender& operator=(const ExportRender&) = delete;

    // The caller's thread, once: renders into `sink` and returns how it
    // ended. A second call fails.
    ExportResult run(ExportSink& sink);

    // Any thread: stop soon (within a block or a pitch-cache key); run()
    // returns cancelled. Before run(): it is cancelled at once.
    void cancel() noexcept { cancel_.store(true, std::memory_order_relaxed); }
    [[nodiscard]] bool cancelled() const noexcept { return cancel_.load(std::memory_order_relaxed); }

    // Any thread. Each count only grows (frames_total aside); the phase
    // moves forward.
    [[nodiscard]] ExportProgress progress() const noexcept;

    [[nodiscard]] const ExportSettings& settings() const noexcept { return settings_; }

private:
    SetState set_;
    ExportSettings settings_;
    bool ran_ = false;
    std::atomic<bool> cancel_{false};
    std::atomic<std::uint8_t> phase_{0};
    std::atomic<std::uint64_t> prepare_done_{0};
    std::atomic<std::uint64_t> prepare_total_{0};
    std::atomic<std::int64_t> frames_done_{0};
    std::atomic<std::int64_t> frames_total_{0};
};

} // namespace pun::engine
