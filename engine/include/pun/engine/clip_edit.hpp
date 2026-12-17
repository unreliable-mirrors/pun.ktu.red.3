// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Clip editing (issue #37, ADR 0056, 0072): the CLIP BAR's edit gestures as
// pure functions on ClipContents (contents in, contents out, normalised),
// and the same gestures as plain values (ClipEdit) for Engine::edit_clip(),
// which publishes the result as a new clip version and keeps it for undo
// (clip_history.hpp). Control thread.
//
// The step-view edits (toggle a step, set a note's length, velocity and
// accent) are clip.hpp's. This file adds the row and clip tools:
//   - add_row: a pitch shown as a row with no notes yet (+ ROW);
//   - clear_row: the row's notes and the row itself go;
//   - double_length (×2): the clip gets twice as long and its notes are
//     copied into the new half (its beats double); one that would pass max_beats is left
//     as it is;
//   - shift_steps (SHIFT): every note moves by whole steps of the clip's
//     step length (positive: later), wrapping across the end. A note that
//     would now run past the end is split: the part past the end sounds
//     from the clip's start, as a second note with the same velocity and
//     accent;
//   - transpose (TRANS): every note and added row by semitones, each pitch
//     clamped to 0..127 (notes clamped onto one pitch follow the model's
//     overlap rule);
//   - clear_all (CLEAR ALL, two steps in the UI): every note and added row
//     go; length, step and the rest stay.
//
// Hidden notes (clip.hpp, issue #438): ×2 copies what shows, and the hidden
// notes in the new half are replaced (those past it stay hidden); SHIFT
// moves only what shows (a crossing note moved loses its hidden whole);
// TRANS moves the hidden notes too; clearing a row and CLEAR ALL clear them.

#include <pun/engine/clip.hpp>
#include <pun/engine/scene.hpp>

#include <cstdint>
#include <vector>

namespace pun::engine {

// The rows the step grid shows by default (USED NOTES): the pitches with
// notes and the rows added by hand, high to low, each once.
[[nodiscard]] std::vector<std::uint8_t> row_pitches(const ClipContents& contents);

[[nodiscard]] ClipContents add_row(ClipContents contents, std::uint8_t pitch);
[[nodiscard]] ClipContents clear_row(ClipContents contents, std::uint8_t pitch);
[[nodiscard]] ClipContents double_length(ClipContents contents);
[[nodiscard]] ClipContents shift_steps(ClipContents contents, std::int32_t steps);
[[nodiscard]] ClipContents transposed(ClipContents contents, std::int32_t semitones);
[[nodiscard]] ClipContents clear_all(ClipContents contents);

enum class ClipEditKind : std::uint8_t {
    toggle_step,   // pitch, step, velocity, accent (the new note's)
    set_length,    // pitch, step, amount: the length in steps
    set_velocity,  // pitch, step, amount: 1..127
    set_accent,    // pitch, step, accent
    add_row,       // pitch
    clear_row,     // pitch
    double_length, // ×2
    shift,         // amount: steps (positive: later)
    transpose,     // amount: semitones
    clear_all,
};

// One edit gesture, as a value (what a control or a mapping sends).
struct ClipEdit {
    ClipEditKind kind = ClipEditKind::toggle_step;
    std::uint8_t pitch = 60;
    std::uint32_t step = 0;
    std::int32_t amount = 0;
    std::uint8_t velocity = 100;
    bool accent = false;

    [[nodiscard]] static constexpr ClipEdit toggle(std::uint8_t pitch, std::uint32_t step, std::uint8_t velocity = 100,
                                                   bool accent = false) noexcept
    {
        return {ClipEditKind::toggle_step, pitch, step, 0, velocity, accent};
    }
    [[nodiscard]] static constexpr ClipEdit length(std::uint8_t pitch, std::uint32_t step,
                                                   std::uint32_t steps) noexcept
    {
        return {ClipEditKind::set_length, pitch, step, static_cast<std::int32_t>(steps), 100, false};
    }
    [[nodiscard]] static constexpr ClipEdit velocity_of(std::uint8_t pitch, std::uint32_t step,
                                                        std::uint8_t velocity) noexcept
    {
        return {ClipEditKind::set_velocity, pitch, step, velocity, velocity, false};
    }
    [[nodiscard]] static constexpr ClipEdit accent_of(std::uint8_t pitch, std::uint32_t step, bool accent) noexcept
    {
        return {ClipEditKind::set_accent, pitch, step, accent ? 1 : 0, 100, accent};
    }
    [[nodiscard]] static constexpr ClipEdit row_add(std::uint8_t pitch) noexcept
    {
        return {ClipEditKind::add_row, pitch, 0, 0, 100, false};
    }
    [[nodiscard]] static constexpr ClipEdit row_clear(std::uint8_t pitch) noexcept
    {
        return {ClipEditKind::clear_row, pitch, 0, 0, 100, false};
    }
    [[nodiscard]] static constexpr ClipEdit times_two() noexcept
    {
        return {ClipEditKind::double_length, 60, 0, 0, 100, false};
    }
    [[nodiscard]] static constexpr ClipEdit shift_by(std::int32_t steps) noexcept
    {
        return {ClipEditKind::shift, 60, 0, steps, 100, false};
    }
    [[nodiscard]] static constexpr ClipEdit transpose_by(std::int32_t semitones) noexcept
    {
        return {ClipEditKind::transpose, 60, 0, semitones, 100, false};
    }
    [[nodiscard]] static constexpr ClipEdit clear() noexcept
    {
        return {ClipEditKind::clear_all, 60, 0, 0, 100, false};
    }

    friend constexpr bool operator==(const ClipEdit&, const ClipEdit&) = default;
};

// The edit applied to `contents` (normalised).
[[nodiscard]] ClipContents apply_edit(ClipContents contents, const ClipEdit& edit);

// What Engine::edit_clip / undo_clip / redo_clip did.
enum class ClipEditStatus : std::uint8_t {
    done,      // a new version published
    unchanged, // the edit changes nothing: no version, no undo step
    no_such_clip, // no such clip
    recording, // a ● REC pass is armed or recording into the clip: refused
    nothing,   // undo / redo: no step to take
    busy,      // a shared clip's copy could not be pointed at (command queue full): nothing changed
};

struct ClipEditResult {
    ClipEditStatus status = ClipEditStatus::no_such_clip;
    std::uint64_t version = 0; // `clip`'s version now (0: no clip)
    // Shared clips (issue #39). The clip the gesture landed in: the clip
    // asked for, or the copy an edit made (the CLIP BAR shows it from
    // then), or the original an undo of that copy went back to.
    ClipId clip = no_clip;
    // An edit that copied: the original (`copied` true), kept by `kept_by`.
    // An undo of the copy step: the original it went back to (`relinked`
    // true); `clip` is that original.
    ClipId original = no_clip;
    bool copied = false;
    bool relinked = false;
    std::vector<std::uint32_t> kept_by; // tracks that keep the original (ascending)
    // Scenes (issue #58): the scene slots that keep the original (by scene
    // id, then track).
    std::vector<SceneSlot> kept_in;

    [[nodiscard]] explicit operator bool() const noexcept { return status == ClipEditStatus::done; }
};

} // namespace pun::engine
