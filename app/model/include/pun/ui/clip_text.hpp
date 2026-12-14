// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// A clip's TEXT on a track with a SPEECH sound (issue #354, ADR 0374): the
// plain part, unit tested without a window. The CLIP BAR's TEXT tile opens a
// field over its tools; each note of the grid shows its syllable.
//
// - clip_words(): the words the clip's notes sing, its own or the sound's,
//   and the sound that sings them.
// - sung_places(), row_syllables(): which syllable the notes of a row sing,
//   as the engine plays them (engine::note_syllables).
// - clip_text_line(): how many syllables and notes there are, and what
//   happens where the two don't fit; or what is wrong, or being made.
//
// Message thread only.

#include <pun/engine/clip.hpp>
#include <pun/engine/project_snapshot.hpp>
#include <pun/ui/speech_panel.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace pun::ui {

struct ClipWords {
    // The zone's SPEECH sound whose syllables show: the first of A and B that
    // sings SYLLABLES, else the first; nullptr: none is SPEECH.
    const engine::SpeechSound* sound = nullptr;
    std::string text;   // what is sung
    bool own = false;   // the clip's; else the sound's own words
};
[[nodiscard]] ClipWords clip_words(const engine::SamplerZone& zone, std::string_view clip_text);

// How many syllables the notes ask for: a chord's notes share one.
struct SungPlaces {
    std::size_t count = 0;
    bool chords = false;
};
[[nodiscard]] SungPlaces sung_places(std::span<const engine::ClipNote> notes);

// The syllable of the note that each of `cells` steps from `first_step`
// begins, in the row of `pitch`; at the first one also of a note that goes on
// from before it. -1: none. Round to the first past the last of `syllables`.
[[nodiscard]] std::vector<int> row_syllables(const engine::ClipContents& contents, std::uint8_t pitch,
                                             std::uint32_t first_step, std::size_t cells, std::size_t syllables);

struct ClipTextLine {
    SpeechLine line;   // the sentence
    std::string brief; // where there is no room for it
    friend bool operator==(const ClipTextLine&, const ClipTextLine&) = default;
};
// `in` as for a sound's panel, of the words sung. `locked`: a REC pass writes
// into the clip, its text waits.
[[nodiscard]] ClipTextLine clip_text_line(const SpeechLineInput& in, const SungPlaces& places, bool locked);

} // namespace pun::ui
