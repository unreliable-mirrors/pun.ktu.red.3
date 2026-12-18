// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/clip_edit.hpp>
#include <pun/engine/clip_history.hpp>

#include <algorithm>
#include <functional>
#include <utility>

namespace pun::engine {

std::vector<std::uint8_t> row_pitches(const ClipContents& contents)
{
    std::vector<std::uint8_t> pitches = used_pitches(contents);
    for (const std::uint8_t pitch : contents.rows) {
        if (pitch <= 127) {
            pitches.push_back(pitch);
        }
    }
    std::sort(pitches.begin(), pitches.end(), std::greater<>());
    pitches.erase(std::unique(pitches.begin(), pitches.end()), pitches.end());
    return pitches;
}

ClipContents add_row(ClipContents contents, std::uint8_t pitch)
{
    if (pitch <= 127) {
        contents.rows.push_back(pitch);
    }
    return normalize(std::move(contents));
}

ClipContents clear_row(ClipContents contents, std::uint8_t pitch)
{
    std::erase_if(contents.notes, [pitch](const ClipNote& n) { return n.pitch == pitch; });
    std::erase_if(contents.hidden, [pitch](const ClipNote& n) { return n.pitch == pitch; }); // issue #438
    std::erase(contents.rows, pitch);
    return normalize(std::move(contents));
}

ClipContents double_length(ClipContents contents)
{
    contents = normalize(std::move(contents));
    if (contents.beats * 2 > ClipContents::max_beats) {
        return contents;
    }
    const ClipTick length = contents.length_ticks();
    // What shows, twice (issue #438): hidden notes in the new half (and a
    // crossing note's hidden whole) are replaced; those past it stay hidden.
    std::erase_if(contents.hidden, [length](const ClipNote& n) { return n.start < 2 * length; });
    const std::size_t count = contents.notes.size();
    for (std::size_t i = 0; i < count; ++i) {
        ClipNote copy = contents.notes[i];
        copy.start += length;
        contents.notes.push_back(copy);
    }
    contents.beats *= 2; // the beats double (ADR 0323), whatever the meter
    return normalize(std::move(contents));
}

ClipContents shift_steps(ClipContents contents, std::int32_t steps)
{
    contents = normalize(std::move(contents));
    const auto length = static_cast<std::int64_t>(contents.length_ticks());
    const std::int64_t by = static_cast<std::int64_t>(steps) * static_cast<std::int64_t>(ticks_per_step(contents.step));
    const std::int64_t offset = ((by % length) + length) % length;
    if (offset == 0) {
        return contents;
    }
    std::vector<ClipNote> moved;
    moved.reserve(contents.notes.size() + 4);
    for (const ClipNote& n : contents.notes) {
        ClipNote m = n;
        m.start = static_cast<ClipTick>((static_cast<std::int64_t>(n.start) + offset) % length);
        const auto room = static_cast<ClipTick>(length - m.start);
        if (m.length <= room) {
            moved.push_back(m);
            continue;
        }
        ClipNote tail = m; // the part past the end, from the clip's start
        tail.start = 0;
        tail.length = m.length - room;
        m.length = room;
        moved.push_back(m);
        moved.push_back(tail);
    }
    contents.notes = std::move(moved);
    return normalize(std::move(contents));
}

ClipContents transposed(ClipContents contents, std::int32_t semitones)
{
    const auto move = [semitones](std::uint8_t pitch) {
        return static_cast<std::uint8_t>(std::clamp<std::int32_t>(static_cast<std::int32_t>(pitch) + semitones, 0, 127));
    };
    // Notes ordered so that, of notes clamped onto one pitch and tick, the
    // one nearest that pitch before the move wins (the last given is kept).
    std::stable_sort(contents.notes.begin(), contents.notes.end(),
                     [semitones](const ClipNote& a, const ClipNote& b) {
                         return semitones >= 0 ? a.pitch < b.pitch : a.pitch > b.pitch;
                     });
    for (ClipNote& n : contents.notes) {
        n.pitch = move(n.pitch);
    }
    // Hidden notes move with them (issue #438), so they come back in key.
    std::stable_sort(contents.hidden.begin(), contents.hidden.end(),
                     [semitones](const ClipNote& a, const ClipNote& b) {
                         return semitones >= 0 ? a.pitch < b.pitch : a.pitch > b.pitch;
                     });
    for (ClipNote& n : contents.hidden) {
        n.pitch = move(n.pitch);
    }
    for (std::uint8_t& pitch : contents.rows) {
        pitch = move(pitch);
    }
    return normalize(std::move(contents));
}

ClipContents clear_all(ClipContents contents)
{
    contents.notes.clear();
    contents.hidden.clear(); // issue #438
    contents.rows.clear();
    return normalize(std::move(contents));
}

ClipContents apply_edit(ClipContents contents, const ClipEdit& edit)
{
    switch (edit.kind) {
    case ClipEditKind::toggle_step:
        return toggle_step(std::move(contents), edit.pitch, edit.step, edit.velocity, edit.accent);
    case ClipEditKind::set_length:
        return set_step_length(std::move(contents), edit.pitch, edit.step,
                               static_cast<std::uint32_t>(std::max<std::int32_t>(edit.amount, 1)));
    case ClipEditKind::set_velocity:
        return set_step_velocity(std::move(contents), edit.pitch, edit.step,
                                 static_cast<std::uint8_t>(std::clamp<std::int32_t>(edit.amount, 1, 127)));
    case ClipEditKind::set_accent:
        return set_step_accent(std::move(contents), edit.pitch, edit.step, edit.accent);
    case ClipEditKind::add_row: return add_row(std::move(contents), edit.pitch);
    case ClipEditKind::clear_row: return clear_row(std::move(contents), edit.pitch);
    case ClipEditKind::double_length: return double_length(std::move(contents));
    case ClipEditKind::shift: return shift_steps(std::move(contents), edit.amount);
    case ClipEditKind::transpose: return transposed(std::move(contents), edit.amount);
    case ClipEditKind::clear_all: return clear_all(std::move(contents));
    }
    return normalize(std::move(contents));
}

// --- history -----------------------------------------------------------------

void ClipHistory::push(std::shared_ptr<const Clip> before, std::shared_ptr<const Clip> after)
{
    if (before == nullptr || after == nullptr || before->id() != after->id()) {
        return;
    }
    Steps& s = clips_[before->id()];
    s.redo.clear();
    s.undo.push_back({std::move(before), std::move(after)});
    while (s.undo.size() > depth_) {
        s.undo.pop_front();
    }
}

void ClipHistory::push_copy(std::shared_ptr<const Clip> original, std::shared_ptr<const Clip> copy, std::size_t track,
                            SceneId scene)
{
    if (original == nullptr || copy == nullptr || original->id() == copy->id()) {
        return;
    }
    Steps& s = clips_[copy->id()];
    s.redo.clear();
    const ClipId from = original->id();
    s.undo.push_back({std::move(original), std::move(copy), from, track, scene});
    while (s.undo.size() > depth_) {
        s.undo.pop_front();
    }
}

void ClipHistory::push_print(std::shared_ptr<const Clip> original, std::shared_ptr<const Clip> print,
                             std::size_t track, SceneId scene, std::uint32_t slots)
{
    if (original == nullptr || print == nullptr || original->id() == print->id()) {
        return;
    }
    Steps& s = clips_[print->id()];
    s.redo.clear();
    const ClipId from = original->id();
    s.undo.push_back({std::move(original), std::move(print), from, track, scene, true, slots});
    while (s.undo.size() > depth_) {
        s.undo.pop_front();
    }
}

void ClipHistory::discard_redo(ClipId clip)
{
    const auto it = clips_.find(clip);
    if (it != clips_.end() && !it->second.redo.empty()) {
        it->second.redo.pop_back();
    }
}

void ClipHistory::extend(std::shared_ptr<const Clip> before, std::shared_ptr<const Clip> after)
{
    if (before != nullptr && after != nullptr && before->id() == after->id()) {
        const auto it = clips_.find(before->id());
        if (it != clips_.end() && it->second.redo.empty() && !it->second.undo.empty() &&
            it->second.undo.back().after == before) {
            it->second.undo.back().after = std::move(after);
            return;
        }
    }
    push(std::move(before), std::move(after));
}

std::optional<ClipHistoryStep> ClipHistory::take_undo(ClipId clip)
{
    const auto it = clips_.find(clip);
    if (it == clips_.end() || it->second.undo.empty()) {
        return std::nullopt;
    }
    ClipHistoryStep step = std::move(it->second.undo.back());
    it->second.undo.pop_back();
    it->second.redo.push_back(step);
    return step;
}

std::optional<ClipHistoryStep> ClipHistory::take_redo(ClipId clip)
{
    const auto it = clips_.find(clip);
    if (it == clips_.end() || it->second.redo.empty()) {
        return std::nullopt;
    }
    ClipHistoryStep step = std::move(it->second.redo.back());
    it->second.redo.pop_back();
    it->second.undo.push_back(step); // at most depth: it came from there
    return step;
}

void ClipHistory::untake_undo(ClipId clip, ClipHistoryStep step)
{
    Steps& s = clips_[clip];
    if (!s.redo.empty()) {
        s.redo.pop_back();
    }
    s.undo.push_back(std::move(step));
}

void ClipHistory::untake_redo(ClipId clip, ClipHistoryStep step)
{
    Steps& s = clips_[clip];
    if (!s.undo.empty()) {
        s.undo.pop_back();
    }
    s.redo.push_back(std::move(step));
}

std::size_t ClipHistory::undo_count(ClipId clip) const noexcept
{
    const auto it = clips_.find(clip);
    return it == clips_.end() ? 0 : it->second.undo.size();
}

std::size_t ClipHistory::redo_count(ClipId clip) const noexcept
{
    const auto it = clips_.find(clip);
    return it == clips_.end() ? 0 : it->second.redo.size();
}

const ClipHistoryStep* ClipHistory::next_undo(ClipId clip) const noexcept
{
    const auto it = clips_.find(clip);
    return it == clips_.end() || it->second.undo.empty() ? nullptr : &it->second.undo.back();
}

const ClipHistoryStep* ClipHistory::next_redo(ClipId clip) const noexcept
{
    const auto it = clips_.find(clip);
    return it == clips_.end() || it->second.redo.empty() ? nullptr : &it->second.redo.back();
}

} // namespace pun::engine
