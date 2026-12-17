// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/clip.hpp>

#include <pun/engine/speech_sound.hpp>

#include <algorithm>
#include <functional>
#include <limits>
#include <utility>

namespace pun::engine {

namespace {

// Per row: of notes starting on the same tick keep the last given, and cut
// each note where the next one of its row starts; then by start, then pitch.
void untangle(std::vector<ClipNote>& notes)
{
    std::stable_sort(notes.begin(), notes.end(), [](const ClipNote& a, const ClipNote& b) {
        return a.pitch != b.pitch ? a.pitch < b.pitch : a.start < b.start;
    });
    std::vector<ClipNote> kept;
    kept.reserve(notes.size());
    for (std::size_t i = 0; i < notes.size(); ++i) {
        const bool superseded =
            i + 1 < notes.size() && notes[i + 1].pitch == notes[i].pitch && notes[i + 1].start == notes[i].start;
        if (superseded) {
            continue;
        }
        if (!kept.empty() && kept.back().pitch == notes[i].pitch && kept.back().end() > notes[i].start) {
            kept.back().length = notes[i].start - kept.back().start;
        }
        kept.push_back(notes[i]);
    }
    std::sort(kept.begin(), kept.end(), [](const ClipNote& a, const ClipNote& b) {
        return a.start != b.start ? a.start < b.start : a.pitch < b.pitch;
    });
    notes = std::move(kept);
}

constexpr ClipTick max_ticks = ClipContents::max_beats * ticks_per_beat;

} // namespace

ClipContents normalize(ClipContents contents)
{
    contents.beats = std::clamp<std::uint32_t>(contents.beats, 1, ClipContents::max_beats);
    if (contents.quantize > LaunchQuantize::immediate) {
        contents.quantize = LaunchQuantize::project; // not a setting: follow the project (issue #33)
    }
    std::erase_if(contents.rows, [](std::uint8_t pitch) { return pitch > 127; });
    std::sort(contents.rows.begin(), contents.rows.end(), std::greater<>());
    contents.rows.erase(std::unique(contents.rows.begin(), contents.rows.end()), contents.rows.end());
    cut_text(contents.text, SpeechSettings::max_text_bytes); // issue #350
    const ClipTick clip_end = contents.length_ticks();

    std::vector<ClipNote>& notes = contents.notes;
    std::erase_if(notes, [clip_end](const ClipNote& n) { return n.pitch > 127 || n.start >= clip_end; });
    for (ClipNote& n : notes) {
        n.velocity = std::clamp<std::uint8_t>(n.velocity, 1, 127);
        n.length = std::clamp<ClipTick>(n.length, 1, clip_end - n.start);
    }
    untangle(notes);

    // Hidden notes (issue #438): what could still come back when the clip
    // is made longer, as far as the longest clip reaches.
    std::vector<ClipNote>& hidden = contents.hidden;
    if (!hidden.empty()) {
        std::erase_if(hidden, [](const ClipNote& n) { return n.pitch > 127 || n.start >= max_ticks; });
        for (ClipNote& n : hidden) {
            n.velocity = std::clamp<std::uint8_t>(n.velocity, 1, 127);
            n.length = std::clamp<ClipTick>(n.length, 1, max_ticks - n.start);
        }
        untangle(hidden);
        std::erase_if(hidden, [&](const ClipNote& h) {
            if (h.end() <= clip_end) {
                return true; // not past the end
            }
            if (h.start >= clip_end) {
                return false;
            }
            // Crossing the end: kept while its visible part still runs to it.
            return std::none_of(notes.begin(), notes.end(), [&](const ClipNote& n) {
                return n.pitch == h.pitch && n.start == h.start && n.end() == clip_end;
            });
        });
    }
    return contents;
}

ClipContents resized(ClipContents contents, std::uint32_t beats)
{
    contents = normalize(std::move(contents));
    beats = std::clamp<std::uint32_t>(beats, 1, ClipContents::max_beats);
    if (beats == contents.beats) {
        return contents;
    }
    // The clip's notes whole: a note cut at the old end gets its hidden
    // length back (keeping the velocity and accent it has now), the rest of
    // the hidden notes join them.
    const ClipTick old_end = contents.length_ticks();
    for (const ClipNote& h : contents.hidden) {
        if (h.start >= old_end) {
            contents.notes.push_back(h);
            continue;
        }
        const auto it = std::find_if(contents.notes.begin(), contents.notes.end(), [&](const ClipNote& n) {
            return n.pitch == h.pitch && n.start == h.start && n.end() == old_end;
        });
        if (it != contents.notes.end()) {
            it->length = h.length;
        }
    }
    contents.hidden.clear();
    contents.beats = beats;
    // Split at the new end: what runs past it is kept whole as hidden;
    // normalize() drops or cuts it in `notes`.
    const ClipTick end = contents.length_ticks();
    for (const ClipNote& n : contents.notes) {
        if (n.end() > end) {
            contents.hidden.push_back(n);
        }
    }
    return normalize(std::move(contents));
}

Clip::Clip(ClipId id, std::uint64_t version, ClipContents contents)
    : id_(id), version_(version), contents_(normalize(std::move(contents))), text_id_(speech_text_id(contents_.text)),
      syllables_(note_syllables(contents_.notes)), rests_(note_rests(contents_.notes, contents_.length_ticks()))
{
}

std::vector<std::uint32_t> note_syllables(std::span<const ClipNote> notes)
{
    std::vector<std::uint32_t> out;
    out.reserve(notes.size());
    std::uint32_t syllable = 0;
    ClipTick first = 0; // the chord's first note
    for (const ClipNote& n : notes) {
        if (out.empty()) {
            first = n.start;
        } else if (n.start - first >= syllable_chord_ticks) {
            ++syllable;
            first = n.start;
        }
        out.push_back(syllable);
    }
    return out;
}

std::vector<ClipTick> note_rests(std::span<const ClipNote> notes, ClipTick length)
{
    // Issue #417: from the latest end before each start (the previous pass's
    // notes a loop earlier).
    std::vector<ClipTick> out;
    out.reserve(notes.size());
    std::int64_t latest = std::numeric_limits<std::int64_t>::min();
    for (const ClipNote& n : notes) {
        latest = std::max(latest, static_cast<std::int64_t>(n.end()) - static_cast<std::int64_t>(length));
    }
    std::size_t i = 0;
    while (i < notes.size()) {
        std::size_t j = i; // the notes starting together
        while (j < notes.size() && notes[j].start == notes[i].start) {
            ++j;
        }
        const auto rest = std::max<std::int64_t>(static_cast<std::int64_t>(notes[i].start) - latest, 0);
        for (std::size_t k = i; k < j; ++k) {
            out.push_back(static_cast<ClipTick>(std::min<std::int64_t>(rest, std::numeric_limits<ClipTick>::max())));
            latest = std::max(latest, static_cast<std::int64_t>(notes[k].end()));
        }
        i = j;
    }
    return out;
}

std::size_t Clip::first_note_at_or_after(ClipTick tick) const noexcept
{
    const auto& notes = contents_.notes;
    const auto it = std::partition_point(notes.begin(), notes.end(),
                                         [tick](const ClipNote& n) { return n.start < tick; });
    return static_cast<std::size_t>(it - notes.begin());
}

// --- step view --------------------------------------------------------------

namespace {

struct StepSpan {
    ClipTick begin = 0;
    ClipTick end = 0;
};

StepSpan span_of(const ClipContents& contents, std::uint32_t step) noexcept
{
    const ClipTick t = ticks_per_step(contents.step);
    return {step * t, (step + 1) * t};
}

bool starts_in(const ClipNote& n, std::uint8_t pitch, StepSpan span) noexcept
{
    return n.pitch == pitch && n.start >= span.begin && n.start < span.end;
}

} // namespace

std::uint32_t step_count(const ClipContents& contents) noexcept
{
    // Rounded up: a length that isn't a whole number of steps (a 3-beat clip
    // at the 4/4 BAR step) ends in a part step; normalize() cuts notes there.
    const ClipTick t = ticks_per_step(contents.step);
    return (contents.length_ticks() + t - 1) / t;
}

std::vector<StepCell> row_steps(const ClipContents& contents, std::uint8_t pitch)
{
    const std::uint32_t steps = step_count(contents);
    const ClipTick t = ticks_per_step(contents.step);
    std::vector<StepCell> cells(steps);
    // Notes are visited by start, so the first note of a row starting in a
    // step is the one its cell shows; a start always wins over a tie.
    for (const ClipNote& n : contents.notes) {
        if (n.pitch != pitch) {
            continue;
        }
        const std::uint32_t first = n.start / t;
        if (first >= steps) {
            continue;
        }
        StepCell& start = cells[first];
        if (start.kind != StepCellKind::start) {
            start = {StepCellKind::start, n.velocity, n.accent, n.start % t == 0};
        }
        for (std::uint32_t s = first + 1; s < steps && s * t < n.end(); ++s) {
            if (cells[s].kind == StepCellKind::off) {
                cells[s] = {StepCellKind::tie, n.velocity, n.accent, true};
            }
        }
    }
    return cells;
}

std::vector<std::uint8_t> used_pitches(const ClipContents& contents)
{
    std::vector<std::uint8_t> pitches;
    for (const ClipNote& n : contents.notes) {
        pitches.push_back(n.pitch);
    }
    std::sort(pitches.begin(), pitches.end(), std::greater<>());
    pitches.erase(std::unique(pitches.begin(), pitches.end()), pitches.end());
    return pitches;
}

ClipContents toggle_step(ClipContents contents, std::uint8_t pitch, std::uint32_t step, std::uint8_t velocity,
                         bool accent)
{
    if (step >= step_count(contents)) {
        return contents;
    }
    const StepSpan span = span_of(contents, step);
    const auto removed =
        std::erase_if(contents.notes, [&](const ClipNote& n) { return starts_in(n, pitch, span); });
    if (removed == 0) {
        // normalize() cuts a note sounding through this step at span.begin.
        contents.notes.push_back({pitch, span.begin, span.end - span.begin, velocity, accent});
    }
    return normalize(std::move(contents));
}

ClipContents set_step_length(ClipContents contents, std::uint8_t pitch, std::uint32_t step,
                             std::uint32_t length_steps)
{
    if (step >= step_count(contents)) {
        return contents;
    }
    const StepSpan span = span_of(contents, step);
    auto& notes = contents.notes;
    const auto it = std::find_if(notes.begin(), notes.end(), [&](const ClipNote& n) { return starts_in(n, pitch, span); });
    if (it == notes.end()) {
        return contents;
    }
    const ClipTick t = ticks_per_step(contents.step);
    const std::uint32_t steps = std::max<std::uint32_t>(length_steps, 1);
    const ClipTick end = std::min<ClipTick>(span.begin + std::min(steps, step_count(contents)) * t,
                                            contents.length_ticks());
    const ClipNote resized{it->pitch, it->start, end - it->start, it->velocity, it->accent};
    std::erase_if(notes, [&](const ClipNote& n) {
        return n.pitch == pitch && n.start >= resized.start && n.start < end;
    });
    notes.push_back(resized);
    return normalize(std::move(contents));
}

ClipContents set_step_velocity(ClipContents contents, std::uint8_t pitch, std::uint32_t step,
                               std::uint8_t velocity)
{
    if (step >= step_count(contents)) {
        return contents;
    }
    const StepSpan span = span_of(contents, step);
    for (ClipNote& n : contents.notes) {
        if (starts_in(n, pitch, span)) {
            n.velocity = velocity;
        }
    }
    return normalize(std::move(contents));
}

ClipContents set_step_accent(ClipContents contents, std::uint8_t pitch, std::uint32_t step, bool accent)
{
    if (step >= step_count(contents)) {
        return contents;
    }
    const StepSpan span = span_of(contents, step);
    for (ClipNote& n : contents.notes) {
        if (starts_in(n, pitch, span)) {
            n.accent = accent;
        }
    }
    return normalize(std::move(contents));
}

} // namespace pun::engine
