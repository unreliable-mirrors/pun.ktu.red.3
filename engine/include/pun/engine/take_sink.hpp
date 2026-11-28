// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Kept takes leave the engine (issue #15, ADR 0021, 0039).
//
// The engine does no file I/O (ADR 0001, 0003). It hands each kept take to
// a TakeSink, an interface it defines; platform/ implements it with the
// take library, which writes the take to disk on a thread of its own
// (platform/take_library.hpp).
//
// Two calls, never from the audio thread:
//   - take_kept: the take copier (the housekeeping thread, or a caller of
//     Engine::copy_takes()) kept a take. Called before the take is
//     published as the zone's sound, so it comes before any take_root for
//     the same id.
//   - take_root: the root of a kept take changed while it is the zone's
//     source: published as is (the root it starts with, analysing), key
//     detection landed (detected or unknown), or a root by hand (- / +,
//     fine, SET ROOT). From the control, shaper or analyser thread. It is
//     the take's own root, at speed 1: a varispeed's semitones are taken
//     out. Not called again once the zone plays another source.
//     A take read back from disk and announced with
//     Engine::expect_reloaded_take (issue #25) gets its roots here too,
//     under the id that call returned; the sink learns that id from its
//     caller (platform: TakeLibrary::adopt), never through take_kept.
//
// Both are called with engine locks held: an implementation only queues the
// work and returns, and never calls back into the engine. An exception it
// throws is swallowed (and the call is lost).

#include <pun/engine/event.hpp>
#include <pun/engine/sample.hpp>

#include <chrono>
#include <cstdint>
#include <memory>

namespace pun::engine {

struct KeptTake {
    std::uint64_t id = 0;                // unique per engine, from 1 (TakeInfo::id)
    std::uint32_t track = 0;
    std::shared_ptr<const Sample> sound; // the take, as kept
    std::uint32_t take_bars = 0;         // the take length kept (1, 2, 4 or 8; after any fallback)
    double bars = 0.0;                   // its exact length in bars at the tempo, e.g. 4.0000013
    double tempo_bpm = 120.0;            // of the bar the take ended in
    std::uint32_t beats_per_bar = 4;
    bool at_press = false;               // cut at a second press, not at the bar line
    std::int64_t padded_frames = 0;      // silence at the start
    std::chrono::system_clock::time_point kept_at{}; // when the copier kept it
};

struct TakeRoot {
    std::uint8_t note = 60;              // the root note (C3 = 60)
    double cents = 0.0;                  // the take's pitch above it
    RootOrigin origin = RootOrigin::given;
    bool analyzing = false;              // key detection is on its way: a later call follows
};

// A kept take read back from disk (issue #25, ADR 0045), about to be
// published as the zone's source (Engine::expect_reloaded_take).
struct ReloadedTake {
    std::shared_ptr<const Sample> source; // the zone source it will be published with
    bool root_by_hand = false;            // its stored root was set by hand: restored as such
    std::uint8_t note = 60;               // that root: the take's own, at speed 1
    double cents = 0.0;                   // the take's pitch above it
};

class TakeSink {
public:
    TakeSink() = default;
    TakeSink(const TakeSink&) = delete;
    TakeSink& operator=(const TakeSink&) = delete;
    virtual ~TakeSink() = default;

    virtual void take_kept(const KeptTake& take) = 0;
    virtual void take_root(std::uint64_t id, const TakeRoot& root) = 0;
};

} // namespace pun::engine
