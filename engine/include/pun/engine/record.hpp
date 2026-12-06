// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// ● REC into a clip (issue #36, ADR 0056, 0069): records a longer pass of
// played notes into the track's clip as it loops.
//
// Timing (the audio thread, exact): REC arms the track and the pass starts
// at the grid's next bar line; REC again stops at the next bar line; a
// second press while stopping stops at once; a press while armed disarms.
// The countdowns go out as rec_armed events (as STOP's take_armed), the
// start and the end as rec_started / rec_stopped (event.hpp).
//
// Notes (the control thread, Engine::update_recording()): the pass is read
// from the MIDI always-listening buffer (played_notes.hpp) and placed with
// + ADD LAST's rules (add_last.hpp): on the clip's own loop (the grid beat
// its tick 0 started at), quantized to its step length (or to the tick with
// quantize off). Each call publishes a new clip version when the pass
// changed it, so what was played is heard on the next loop; when the pass
// ends, the result names the version from before the pass as `previous`:
// the whole pass is one undo step.
//
//   - ODUB (overdub, the default): the pass's notes are added to the clip.
//   - REPL (replace): the clip's notes (as they were before the pass) that
//     start in the steps the playhead passes while recording are removed,
//     and a note sounding into them is cut where they begin. While the
//     pass runs this is done a beat ahead of the playhead, so an old note
//     is gone before it would play; the final version clears exactly the
//     steps passed. Notes recorded in the pass are never cleared.

#include <pun/engine/clip.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace pun::engine {

enum class RecordMode : std::uint8_t {
    overdub, // ODUB: adds
    replace, // REPL: clears the steps the playhead passes
};

// Given with the press that arms (Engine::press_rec); a pass keeps them.
struct RecordOptions {
    RecordMode mode = RecordMode::overdub;
    bool quantize = true;                        // to the clip's step length; off: to the tick
    std::uint32_t new_bars = 2;                  // no clip on the track: the new clip's length, in bars of the set's meter
    StepLength new_step = StepLength::sixteenth; // and its step length
};

enum class RecPhase : std::uint8_t {
    idle,      // not recording
    armed,     // waits for the bar line to start
    recording, // a pass runs
    stopping,  // recording; stops at the next bar line
};

// A track's REC state as the audio thread last left it (Engine::rec_status()).
struct RecStatus {
    RecPhase phase = RecPhase::idle;
    std::uint32_t pass = 0;  // passes armed on the track so far (this one, or the last)
    double start_beat = 0.0; // the pass's bar line (grid beats; where it will start while armed)
};

// One finished pass (Engine::update_recording(), Engine::last_record()).
struct RecordResult {
    std::size_t track = 0;
    std::uint32_t pass = 0;
    ClipId clip = no_clip;      // the clip recorded into (no_clip: there was none)
    bool created = false;       // REC made it (an empty version 1, `previous`)
    bool started = false;       // the pass started (false: disarmed before its bar line)
    bool changed = false;       // the clip differs from `previous`
    RecordMode mode = RecordMode::overdub;
    std::uint64_t version = 0;          // the clip's version after the pass
    std::uint64_t previous_version = 0; // the version before it: one undo step
    std::shared_ptr<const Clip> previous;
    std::size_t added = 0;   // notes the pass placed
    std::size_t cleared = 0; // REPL: notes of `previous` removed
    double from_beat = 0.0;  // the pass (grid beats)
    double to_beat = 0.0;
    // Shared clips (issue #39): the track's clip was used elsewhere and not
    // LINKED, so the press recorded into a copy (`clip`) of `copied_from`.
    // A pass that changed nothing goes back to the original (`clip` is then
    // the original and `copied_from` no_clip; the copy is dropped).
    ClipId copied_from = no_clip;
    std::vector<std::uint32_t> kept_by;
};

// REPL: `contents` with the notes starting in ticks [from, from + length)
// of the loop (wrapping at the clip's end; a length of the clip or more is
// all of it) removed, and notes sounding into that range cut where it
// begins. Normalised.
[[nodiscard]] ClipContents clear_passed(ClipContents contents, ClipTick from, std::int64_t length);

} // namespace pun::engine
