// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/add_last.hpp>

#include <algorithm>
#include <cmath>

namespace pun::engine {

namespace {

constexpr double bar_beats = static_cast<double>(clip_beats_per_bar);
constexpr double epsilon = 1e-6; // beats: a press on a bar line (give or take rounding) has passed it

// Ticks rounded to the nearest multiple of `step`, a half step up.
std::int64_t round_to_step(double ticks, std::int64_t step) noexcept
{
    return static_cast<std::int64_t>(std::floor(ticks / static_cast<double>(step) + 0.5)) * step;
}

std::int64_t floor_mod(std::int64_t value, std::int64_t length) noexcept
{
    const std::int64_t m = value % length;
    return m < 0 ? m + length : m;
}

} // namespace

AddLastWindow add_last_window(double press_beat, std::uint32_t length_beats, bool playing, double origin_beat,
                              std::uint32_t beats_per_bar, double meter_beat) noexcept
{
    length_beats = std::clamp<std::uint32_t>(length_beats, 1, ClipContents::max_beats);
    // Bar lines of the meter (ADR 0323): playing, from the clip's origin;
    // else the grid's, counted from the meter anchor.
    const double base = playing ? origin_beat : meter_beat;
    const double line = beats_per_bar == 0 ? bar_beats : static_cast<double>(beats_per_bar);
    AddLastWindow w;
    w.press_beat = press_beat;
    double bar = std::floor((press_beat - base) / line + epsilon); // the bar line just passed
    if (press_beat - base - bar * line >= line - 1.0 - epsilon) {
        bar += 1.0; // pressed in the bar's last beat: the coming bar line (ADR 0071)
    }
    w.to_beat = base + bar * line;
    w.from_beat = w.to_beat - static_cast<double>(length_beats);
    w.anchor_beat = playing ? origin_beat : w.from_beat;
    return w;
}

std::vector<ClipNote> place_played_notes(std::span<const PlayedNote> played, const AddLastWindow& window,
                                         ClipTick clip_length, StepLength step)
{
    return place_played_notes(played, window, clip_length, ticks_per_step(step));
}

std::vector<ClipNote> place_played_notes(std::span<const PlayedNote> played, const AddLastWindow& window,
                                         ClipTick clip_length, ClipTick quantum)
{
    std::vector<ClipNote> out;
    if (clip_length == 0) {
        return out;
    }
    const auto len = static_cast<std::int64_t>(clip_length);
    const auto t = static_cast<std::int64_t>(std::max<ClipTick>(quantum, 1));
    const double tpb = static_cast<double>(ticks_per_beat);
    const double window_ticks = (window.to_beat - window.from_beat) * tpb;
    // The window's end in clip ticks: a whole number of bars from the anchor.
    const std::int64_t end_in_clip = floor_mod(std::llround((window.to_beat - window.anchor_beat) * tpb), len);
    const auto window_length = static_cast<std::int64_t>(std::llround(window_ticks));

    // Ordered by note on, so the later played of two on one step is given last.
    std::vector<const PlayedNote*> order;
    order.reserve(played.size());
    for (const PlayedNote& n : played) {
        order.push_back(&n);
    }
    std::stable_sort(order.begin(), order.end(),
                     [](const PlayedNote* a, const PlayedNote* b) { return a->on_beat < b->on_beat; });

    for (const PlayedNote* n : order) {
        // Ticks from the window's end (negative inside it).
        const std::int64_t start = round_to_step((n->on_beat - window.to_beat) * tpb, t);
        if (start < -window_length || start > 0) {
            continue;
        }
        const double off_beat = n->held ? std::max(window.press_beat, n->on_beat) : n->off_beat;
        const std::int64_t end = round_to_step((off_beat - window.to_beat) * tpb, t);
        const std::int64_t length = std::max(end - start, t);

        ClipNote c;
        c.pitch = static_cast<std::uint8_t>(n->pitch & 127);
        c.start = static_cast<ClipTick>(floor_mod(start + end_in_clip, len));
        c.length = static_cast<ClipTick>(std::min(length, len)); // the model cuts it at the clip's end
        c.velocity = static_cast<std::uint8_t>(std::clamp<long>(std::lround(n->velocity * 127.0f), 1, 127));
        out.push_back(c);
    }
    return out;
}

} // namespace pun::engine
