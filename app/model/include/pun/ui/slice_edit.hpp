// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// SLICES in SHAPE (issue #185; ADR 0209, 0212, 0214): the plain part, unit
// tested without a window. The app's ShapeComponent draws the markers and
// takes the drags; ShapeControls has PLAY, MODE, SENS / PARTS / GRID, SLICE,
// UNDO, ONE-SHOT and CHOKE (shape_controls.hpp).
//
// - The markers are a sound's SoundSlices (source frames, like S and E; the
//   first is S). Every edit by hand goes through engine::tidy_slices with the
//   sound's rate and S..E: a drag (from the markers as they were when it
//   started, so crossing a neighbour is never lost mid-drag), a double-tap
//   that adds one, a drag off the wave that deletes one.
// - Slice i plays on key slice_base_key + i (C3, C#3, ...): its tab under the
//   wave carries that name; the slice a playhead's key plays is lit.
// - SLICE runs engine::detect_slices on SliceDetector's thread (never the
//   message thread) and replaces the markers; GRID passes the tempo by 0212's
//   convention (slice_settings_for).
// - SliceHistory: the markers before each edit, per track and sound, for
//   UNDO.
//
// Message thread, except SliceDetector's job.

#include <pun/engine/clip.hpp>
#include <pun/engine/project_snapshot.hpp>
#include <pun/engine/slice_detect.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/shape.hpp>
#include <pun/ui/view_state.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <future>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace pun::ui {

// A sound's slices (A's are the zone's, B's its b's).
[[nodiscard]] const engine::SoundSlices& slices_of(const engine::SamplerZone& zone, engine::SoundSlot slot) noexcept;
[[nodiscard]] engine::SoundSlices& slices_of(engine::SamplerZone& zone, engine::SoundSlot slot) noexcept;
// A sample sound (not an oscillator) in SLICES.
[[nodiscard]] bool sound_slicing(const engine::SamplerZone& zone, engine::SoundSlot slot) noexcept;

// "C3" for slice 0, "C#3" for slice 1 ... (slice_base_key + index).
[[nodiscard]] std::string slice_key_name(std::size_t index);
// "C3 - G3" for 8 slices, "C3" for one, "" for none.
[[nodiscard]] std::string slice_range_text(std::size_t count);

// The markers tidied for `sound` (its rate and S..E): engine::tidy_slices.
[[nodiscard]] std::vector<std::int64_t> tidy_markers(const ShapeSound& sound, std::vector<std::int64_t> markers);
// `base` with marker `index` moved to `frame` (kept inside S..E), tidied.
// Index 0 (S) doesn't move.
[[nodiscard]] std::vector<std::int64_t> moved_marker(const ShapeSound& sound, std::span<const std::int64_t> base,
                                                     std::size_t index, double frame);
// `base` without marker `index` (not S), tidied.
[[nodiscard]] std::vector<std::int64_t> without_marker(const ShapeSound& sound, std::span<const std::int64_t> base,
                                                       std::size_t index);
// `base` with a marker at `frame`, tidied (closer than 10 ms to another, or
// outside S..E, it isn't added).
[[nodiscard]] std::vector<std::int64_t> with_marker(const ShapeSound& sound, std::span<const std::int64_t> base,
                                                    double frame);
// After S or E moved: the markers after the first (S's) of `base`, tidied
// to the new S..E, so the first is the new S.
[[nodiscard]] std::vector<std::int64_t> retidy_markers(const ShapeSound& sound, std::span<const std::int64_t> base);
// The zone with `slot`'s markers set as given (already tidied).
[[nodiscard]] engine::SamplerZone with_markers(const engine::SamplerZone& zone, engine::SoundSlot slot,
                                               std::span<const std::int64_t> markers);
// The zone with `slot`'s PLAY mode set. Into SLICES with no markers yet, the
// markers become {S} (one slice, the whole S..E on C3). An oscillator or no
// sound: unchanged.
[[nodiscard]] engine::SamplerZone with_play(const engine::SamplerZone& zone, engine::SoundSlot slot,
                                            engine::PlayMode play);

// ---------------------------------------------------------------------------
// The markers on the wave

namespace slice_tab {
inline constexpr int w = 40;        // a key tab, in the strip's bottom tab row
inline constexpr int line_grab = 10; // a marker's line is grabbed this close on the wave
inline constexpr int off_margin = 12; // dragged this far past the wave (up) or its tab row (down): deleted
} // namespace slice_tab

// The key tabs share the bottom tab row (the loop's L tabs, off in SLICES):
// one row of 44 px tabs, or two rows of 22 px when neighbours in the view
// are closer than a tab (marker i in row i % 2).
[[nodiscard]] int slice_tab_rows(const WaveStripLayout& strip, const WaveView& view,
                                 std::span<const std::int64_t> markers) noexcept;
// Marker `index`'s tab, centred on its frame and kept inside `bounds`.
[[nodiscard]] Rect slice_tab_rect(const WaveStripLayout& strip, const WaveView& view, double frame, std::size_t index,
                                  int rows, const Rect& bounds) noexcept;
// What a press at (x, y) grabs on `strip`: a marker's tab (the top-most
// drawn, the later one) or its line on the wave (the nearest within
// line_grab). S's (index 0) is never grabbed: -1. -1 for nothing.
[[nodiscard]] int hit_slice_marker(const WaveStripLayout& strip, const ShapeSound& sound, int x, int y,
                                   const Rect& bounds) noexcept;
// A marker dragged to y is off the wave: released there, it is deleted.
[[nodiscard]] bool slice_dragged_off(const WaveStripLayout& strip, double y) noexcept;
// The slice a playhead's key plays (key - slice_base_key), or none.
[[nodiscard]] std::optional<std::size_t> playing_slice(const Playhead& head, std::size_t count) noexcept;
// The source frames [from, to) of slice `index` (the last ends at E).
[[nodiscard]] std::array<std::int64_t, 2> slice_span(const ShapeSound& sound, std::size_t index) noexcept;
// The readout while a marker is dragged: "SLICE 3  D3  00:01.250"; off the
// wave "SLICE 3  D3  OFF THE WAVE: LET GO TO DELETE".
[[nodiscard]] std::string slice_drag_text(const ShapeSound& sound, std::size_t index, double frame, bool off,
                                          bool is_b);

// ---------------------------------------------------------------------------
// Detection (SLICE)

// The choices of PARTS and GRID, in their order.
inline constexpr std::array<std::uint32_t, 4> slice_parts_choices{4, 8, 16, 32};
inline constexpr std::array<engine::SliceGrid, 3> slice_grid_choices{
    engine::SliceGrid::quarter, engine::SliceGrid::eighth, engine::SliceGrid::sixteenth};
[[nodiscard]] int slice_parts_index(std::uint32_t parts) noexcept; // the nearest choice
[[nodiscard]] int slice_grid_index(engine::SliceGrid grid) noexcept;

// `settings` with GRID's tempo and speed for `slot`'s sound (0212): in BARS
// the shape's tempo and the readout's speed; otherwise the song's tempo and
// the sound's speed (1 for a sound without a source).
[[nodiscard]] engine::SliceSettings slice_settings_for(const engine::SamplerZone& zone, engine::SoundSlot slot,
                                                       engine::SliceSettings settings, double song_tempo_bpm);

struct SliceJob {
    std::size_t track = 0;
    engine::SoundSlot slot = engine::SoundSlot::a;
    std::shared_ptr<const engine::Sample> sound; // the wave the markers are frames of (ShapeSound::wave)
    std::int64_t start = 0;                       // S..E
    std::int64_t end = 0;
    engine::SliceSettings settings;
};
struct SliceJobResult {
    SliceJob job;
    std::vector<std::int64_t> markers;
    double ms = 0.0; // the detection's time
};
// The job for `slot`'s sound of `zone`, or none (no sample, an empty S..E).
[[nodiscard]] std::optional<SliceJob> slice_job_for(const engine::SamplerZone& zone, std::size_t track,
                                                    engine::SoundSlot slot, const engine::SliceSettings& settings,
                                                    double song_tempo_bpm);
// The result still fits `zone`: the same wave and S..E for its sound.
[[nodiscard]] bool slice_result_fits(const SliceJobResult& result, const engine::SamplerZone& zone) noexcept;

// One detection at a time, on a thread of its own (std::async).
class SliceDetector {
public:
    SliceDetector() = default;
    ~SliceDetector();
    SliceDetector(const SliceDetector&) = delete;
    SliceDetector& operator=(const SliceDetector&) = delete;

    // False while one runs.
    bool start(SliceJob job);
    [[nodiscard]] bool busy() const noexcept { return future_.valid(); }
    // The result once it is ready (then not busy), else none. Never waits.
    [[nodiscard]] std::optional<SliceJobResult> poll();
    // Tests: waits up to `timeout` for the job; true when it is ready (or none runs).
    bool wait(std::chrono::milliseconds timeout) const;

private:
    std::future<SliceJobResult> future_;
};

// ---------------------------------------------------------------------------
// SLICE TO CLIP (issue #186, ADR 0209)

// A clip replaying `slot`'s slices in their order and timing, at the song's
// tempo: each slice's start where it is heard (its place in the shaped
// sound, engine::shaped_frame: its source frames from S at the sound's
// speed, its time mode's, or along a warp map; from S at speed 1 without a
// source; the root key, so no pitch), in ticks at `song_tempo_bpm`, rounded
// to the nearest 1/16. Note i on key slice_base_key + i, velocity 100, to the
// next later start (or the region's end, E, rounded the same way; a slice
// ending where it starts gets one 1/16). The clip is the region rounded up
// to whole bars of the set's meter (ADR 0323; at most 256 beats), STEP 1/16; normalized. None for a sound not in
// SLICES (or an oscillator), no wave or a bad tempo.
[[nodiscard]] std::optional<engine::ClipContents> slice_clip(const engine::SamplerZone& zone, engine::SoundSlot slot,
                                                             double song_tempo_bpm,
                                                             std::uint32_t beats_per_bar = engine::clip_beats_per_bar);
// "SLICE TO CLIP: 8 NOTES · 2 BARS" (UTF-8; "1 NOTE", "1 BAR").
[[nodiscard]] std::string slice_to_clip_text(const engine::ClipContents& contents,
                                             std::uint32_t beats_per_bar = engine::clip_beats_per_bar);

// ---------------------------------------------------------------------------
// UNDO

class SliceHistory {
public:
    static constexpr std::size_t capacity = 64; // edits kept, over every track and sound

    // The markers before an edit of `track`'s `slot`.
    void push(std::size_t track, engine::SoundSlot slot, std::span<const std::int64_t> before);
    [[nodiscard]] bool can_undo(std::size_t track, engine::SoundSlot slot) const noexcept;
    [[nodiscard]] std::size_t size() const noexcept { return entries_.size(); }
    // The markers before the last edit of that sound (taken off), or none.
    [[nodiscard]] std::optional<std::vector<std::int64_t>> undo(std::size_t track, engine::SoundSlot slot);
    void clear() noexcept { entries_.clear(); }

private:
    struct Entry {
        std::size_t track = 0;
        engine::SoundSlot slot = engine::SoundSlot::a;
        std::vector<std::int64_t> markers;
    };
    std::deque<Entry> entries_;
};

} // namespace pun::ui
