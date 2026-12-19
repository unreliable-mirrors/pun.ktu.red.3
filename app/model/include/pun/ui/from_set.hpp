// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// FROM SET (issue #448, ADR 0471): the plain part of copying from another
// set, unit tested without a window. The other set is read read-only by
// platform::SetFile (read_outline: no audio; read_tracks: the samples of the
// tracks wanted); pun::app::FromSetSource (app/src/ui/FromSet) holds it and
// gives this file what it read. The FROM SET panel (#450) and the preview
// (#449) are built on these.
//
// - FromSetOutline: what the panel shows of the other set: its tracks (the
//   row's number, name, colour), each with sound A and B (kind and a short
//   label), its TRACK FX and MIDI FX chains (the effects' names) and its
//   clips (name, length, notes). Made from a state read without audio and
//   what each sound names (from_set_outline).
// - copy_from_set(): one copy into this set, through the view model, as the
//   controls make it:
//     track     sounds A and B with SHAPE (the whole SetTrack), the channel
//               (Level, Pan, VARI, COMP, TRACK FX, MIDI FX; MUTE and SOLO
//               stay this track's), its clips, the row's name and colour.
//               Into `into` when given (an empty or free track; a used one
//               only with `confirm`, the panel's two-step), else the
//               selected track when it is empty, else the first free track
//               (put on the row at its end). Its clips take this track's
//               scene column: each scene of this set gets the clip at the
//               same place in the other set's column, or empty.
//     sound     A and B with SHAPE into the track (the selected one), as
//               LOAD does: the channel and the modulators stay.
//     track_fx  the TRACK FX chain (slots and BYPASS), as PASTE does.
//     midi_fx   the MIDI FX chain, likewise.
//     clip      one clip (by its id in the other set) as a new clip.
//     clips     every clip of the track's column, each once, as new clips.
//   A chain replaced takes the modulation pinned to its slots with it (as
//   PASTE: ADR 0270), and UNDO makes it again. A clip copied is a new clip
//   (its notes, length, STEP, quantize, rows and SPEECH TEXT; never LINKED);
//   for clip / clips it goes into an empty slot of the track's column: the
//   scene at its place in the other set first, else the first empty one;
//   with none left it stays in the set unplaced (the cell list's NOT ON A
//   TRACK). Nothing launches. Samples travel as the engine's samples: once
//   in this set they are saved in its file like any sound's (ADR 0471 item
//   4); the other file is never needed again.
//   Each copy is one step of the set's UNDO (issue #461, ADR 0477): Ctrl+Z
//   puts back the track's instrument and channel, the modulators (the
//   modulation a replaced chain took with it), the scene slots, and takes
//   the clips made out once nothing uses them ("FROM SET TRACK 05", "FROM
//   SET SOUND 03", ...). The TRACKS row's part (a track put on the row, its
//   name and colour) is not in the step until the row has a scope (#458).
//
// Modulators, scenes and the SONG CHAIN are not copied (ADR 0471).
//
// Message thread only (the view model's).

#include <pun/engine/clip.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/engine/scene.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/ui/factory_sounds.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace pun::ui {

class ViewModel;
class TrackList;

// ---------------------------------------------------------------------------
// The outline

// What a sound's entry in set.json names, read without its audio
// (platform::SetSoundAudio, as the app passes it on).
struct FromSetAudio {
    bool sample = false;
    std::int64_t frames = 0;
    double sample_rate = 0.0;
    std::size_t zones = 0;
};

enum class FromSetSoundKind : std::uint8_t { none, sample, osc, keymap, speech };

struct FromSetSound {
    FromSetSoundKind kind = FromSetSoundKind::none;
    // "SAMPLE 2.5 S" (no length given: "SAMPLE"), "SAW" (the wave),
    // "KEYMAP 24 ZONES", "SPEECH SILVER" (the voice's name), "" for none.
    std::string label;
    friend bool operator==(const FromSetSound&, const FromSetSound&) = default;
};

struct FromSetClip {
    engine::ClipId id = engine::no_clip; // the other set's
    std::string name;
    std::uint32_t beats = 4;
    std::uint32_t bars = 1; // in the other set's meter, a part bar rounded up
    std::vector<engine::ClipNote> notes;
    std::string text; // its SPEECH TEXT ("" none)
    friend bool operator==(const FromSetClip&, const FromSetClip&) = default;
};

struct FromSetTrack {
    std::size_t track = 0;   // the other set's engine track (0-based)
    std::size_t number = 0;  // its place on the other set's row, from 1
    std::string name;        // the row's ("TRACK 03" until renamed)
    std::uint8_t colour = 0; // the palette's index
    std::array<FromSetSound, 2> sounds{}; // A, B
    std::vector<std::string> track_fx;    // the effects' names, slot order, empty slots skipped
    std::vector<std::string> midi_fx;
    std::vector<FromSetClip> clips;       // its scene column's, by first scene, each once
    friend bool operator==(const FromSetTrack&, const FromSetTrack&) = default;
};

struct FromSetOutline {
    std::string name; // the file's (no extension)
    double tempo_bpm = 120.0;
    std::uint32_t beats_per_bar = 4;
    // The other set's row, in its order; a set without a row: every track
    // that holds something (a sound, an effect, a clip), by engine track.
    std::vector<FromSetTrack> tracks;
    [[nodiscard]] const FromSetTrack* find(std::size_t track) const noexcept;
};

// `state` as read without audio (clamped), `audio` by track (A, B).
[[nodiscard]] FromSetOutline from_set_outline(std::string name, const engine::SetState& state,
                                              std::span<const std::array<FromSetAudio, 2>> audio);
// A sound's kind and label (`audio`: what its entry names).
[[nodiscard]] FromSetSound from_set_sound(const engine::SetSound& sound, const FromSetAudio& audio);
// The clips of `track`'s scene column, by first scene, each once.
[[nodiscard]] std::vector<engine::ClipId> from_set_column_clips(const engine::SetState& state, std::size_t track);

// ---------------------------------------------------------------------------
// Copying

enum class FromSetPart : std::uint8_t { track, sound, track_fx, midi_fx, clip, clips };

// What the source needs loaded with its audio for a part (track, sound).
[[nodiscard]] constexpr bool from_set_needs_audio(FromSetPart part) noexcept
{
    return part == FromSetPart::track || part == FromSetPart::sound;
}

struct FromSetRequest {
    FromSetPart part = FromSetPart::track;
    std::size_t source_track = 0;           // the other set's engine track
    engine::ClipId clip = engine::no_clip;  // part clip: the other set's clip id
    // This set's engine track. None: the selected track (track: the
    // selected one if empty, else the first free one).
    std::optional<std::size_t> into;
    // track: copy over a used track (the two-step confirm was given).
    bool confirm = false;
};

enum class FromSetRefusal : std::uint8_t {
    none,
    no_source,     // the other set has no such track (or clip)
    nothing,       // the part is empty there (no sound, an empty chain, no clips)
    no_free_track, // every track is on the row and the selected one is used
    used,          // a whole track over a used one without `confirm`
    out_of_range,  // `into` isn't one of this set's tracks
    engine,        // the engine refused (a full queue: the copy may be partial)
};

struct FromSetResult {
    bool ok = false;
    FromSetRefusal refusal = FromSetRefusal::none;
    std::size_t track = 0;          // where it went (this set's engine track)
    bool added = false;             // a whole track put on the row (a free track)
    std::size_t clips_copied = 0;   // clips made
    std::size_t clips_placed = 0;   // of them, put in a scene slot
};

// The set UNDO step's label of a copy into `track` (`over`: a whole track
// over a used one): "FROM SET TRACK 05", "FROM SET TRACK OVER 05", "FROM SET
// SOUND 05", "FROM SET TRACK FX 05", "FROM SET MIDI FX 05", "FROM SET CLIP
// 05", "FROM SET ALL CLIPS 05".
[[nodiscard]] std::string from_set_step_label(FromSetPart part, std::size_t track, bool over);

// Whether this set's track `track` holds nothing: no sound in A or B, empty
// TRACK FX and MIDI FX chains, no clip on it or in its scene column.
[[nodiscard]] bool from_set_track_empty(const ViewModel& model, std::size_t track);

// One copy from `source` (the other set as read: for track and sound, with
// that track's audio, read_tracks) into this set: one step of the set's
// UNDO. Refused: nothing changed, no step.
[[nodiscard]] FromSetResult copy_from_set(ViewModel& model, TrackList& row, const engine::SetState& source,
                                          const FromSetRequest& request);

// The message slot's lines: "BASS COPIED FROM LIVE_A TO TRACK 05",
// "SOUND OF BASS COPIED", "TRACK FX OF BASS COPIED", "MIDI FX OF BASS
// COPIED", "CLIP_003 COPIED", "4 CLIPS COPIED" (plus " · 1 NOT IN A SCENE"
// when some found no slot); the refusals ("TRACK 05 IS IN USE: COPY AGAIN TO
// REPLACE IT", "16 TRACKS IN USE", "NOTHING TO COPY", ...).
[[nodiscard]] std::string from_set_note(const FromSetRequest& request, const FromSetResult& result,
                                        const std::string& source_name, const std::string& track_name);
[[nodiscard]] std::string from_set_refusal_note(FromSetRefusal refusal, const std::string& track_name);

} // namespace pun::ui
