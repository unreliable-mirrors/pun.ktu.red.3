// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// WARP's edit view in SHAPE (issue #191; ADR 0209, 0218): the plain part,
// unit tested without a window. The app's ShapeComponent draws the markers
// and takes the drags; ShapeControls has WARP, and in its strip the count,
// SENS, AUTO WARP, CLEAR and UNDO (shape_controls.hpp).
//
// - The markers are the sound's SoundShape::warp (source frame -> beat,
//   0218). They apply in BARS with KEEP PITCH (ShapeSound::warpable); the
//   view is reachable only then.
// - The beat grid is drawn along the warp map in use: the 1/16 line of beat
//   b is drawn at the source frame that lands on b (S -> 0, each marker in
//   use -> its beat, E -> the bars' end), so it bends through the markers.
// - A marker dragged keeps its source frame and changes its beat by the
//   beats the pointer moved over (on the map of the other markers), snapped
//   to 1/16 (SHIFT: free). A double-tap adds one at the frame tapped, its
//   beat the map's there, snapped. Dragged off the wave, it is deleted.
// - Every edit by hand goes through engine::tidy_warp: an edit whose marker
//   would be refused isn't made; the reason (warp_refusal_name) shows
//   briefly in the readout line.
// - AUTO WARP runs engine::auto_warp on WarpDetector's thread (never the
//   message thread) and replaces the markers; CLEAR removes them; UNDO puts
//   back the markers before the sound's last edit (WarpHistory).
//
// Message thread, except WarpDetector's job.

#include <pun/engine/project_snapshot.hpp>
#include <pun/engine/sound_shape.hpp>
#include <pun/engine/warp.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/shape.hpp>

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

using WarpList = std::vector<engine::WarpMarker>;

// A sound's warp markers as kept in the zone (A's are the zone's shape's,
// B's its b's).
[[nodiscard]] WarpList warp_of(const engine::SamplerZone& zone, engine::SoundSlot slot);
// The zone with `slot`'s markers set (sorted by source frame, at most
// WarpMarkers::capacity). An oscillator or no sound: unchanged.
[[nodiscard]] engine::SamplerZone with_warp_markers(const engine::SamplerZone& zone, engine::SoundSlot slot,
                                                    std::span<const engine::WarpMarker> markers);
// Warp applies to `slot`'s sound: a sample with a source in BARS with KEEP
// PITCH. Why not ("OSC", "NO SOURCE", "NOT BARS", "KEEP OFF"); "" when it does.
[[nodiscard]] bool sound_warpable(const engine::SamplerZone& zone, engine::SoundSlot slot) noexcept;
[[nodiscard]] std::string warp_unavailable(const engine::SamplerZone& zone, engine::SoundSlot slot);

// ---------------------------------------------------------------------------
// The map and the grid

// The bars' length in beats the markers are placed in (ShapeReadout::beats;
// 0 without a source or outside BARS).
[[nodiscard]] double warp_beats_of(const ShapeSound& sound) noexcept;
// The markers of `markers` in use for `sound` (engine::tidy_warp), sorted.
[[nodiscard]] WarpList warp_kept(const ShapeSound& sound, std::span<const engine::WarpMarker> markers);
// Why each of `markers` is refused (WarpRefusal::none: in use).
[[nodiscard]] std::vector<engine::WarpRefusal> warp_refusals(const ShapeSound& sound,
                                                             std::span<const engine::WarpMarker> markers);
// The beat a source frame lands on along the map through `pins` (sorted, in
// use): S -> 0, each pin -> its beat, E -> the bars' end; linear between,
// and past S or E along the end pieces. 0 when the sound has no beats.
[[nodiscard]] double warp_beat_at(const ShapeSound& sound, std::span<const engine::WarpMarker> pins,
                                  double frame) noexcept;
// Its inverse: the source frame that lands on `beat`.
[[nodiscard]] double warp_frame_at(const ShapeSound& sound, std::span<const engine::WarpMarker> pins,
                                   double beat) noexcept;
// The beat grid inside `view` along the map through the markers in use
// (the readout's): a line per 1/16, beat and bar from S (beat 0 and the end
// left out: S and E are drawn), levels thinned as sixteenth_lines does
// where they would be closer than `min_px` on a wave `width_px` wide.
[[nodiscard]] std::vector<GridLine> warp_grid_lines(const ShapeSound& sound, const WaveView& view, double width_px,
                                                    double min_px = 6.0);

// 1/16 (a quarter beat, 0218), the snap of a drag and an add.
inline constexpr double warp_snap_beats = 0.25;
[[nodiscard]] double snap_warp_beat(double beat) noexcept;
// A beat's tab text, 1-based like bar_position_text: "2.3" on a beat (bar 2,
// beat 3), "2.3.2" on a 1/16, "~2.3.2" off the 1/16 grid (the nearest).
[[nodiscard]] std::string warp_beat_text(double beat, std::uint32_t beats_per_bar);

// ---------------------------------------------------------------------------
// The markers on the wave

namespace warp_tab {
inline constexpr int w = 48;          // a beat tab, in the strip's bottom tab row
inline constexpr int line_grab = 10;  // a marker's line is grabbed this close on the wave
inline constexpr int off_margin = 12; // dragged this far past the wave (up) or its tab row (down): deleted
} // namespace warp_tab

// The beat tabs share the bottom tab row (the loop's L tabs and the slices'
// key tabs are not shown in the WARP view): one row of 44 px tabs, or two
// rows of 22 px when neighbours in the view are closer than a tab (marker i
// in row i % 2).
[[nodiscard]] int warp_tab_rows(const WaveStripLayout& strip, const WaveView& view,
                                std::span<const engine::WarpMarker> markers) noexcept;
// Marker `index`'s tab, centred on `frame` and kept inside `bounds`.
[[nodiscard]] Rect warp_tab_rect(const WaveStripLayout& strip, const WaveView& view, double frame, std::size_t index,
                                 int rows, const Rect& bounds) noexcept;
// What a press at (x, y) grabs on `strip` of a sound in the WARP view: a
// marker's tab (the top-most drawn, the later one) or its line on the wave
// (the nearest within line_grab); -1 for nothing.
[[nodiscard]] int hit_warp_marker(const WaveStripLayout& strip, const ShapeSound& sound, int x, int y,
                                  const Rect& bounds) noexcept;
// A marker dragged to y is off the wave: released there, it is deleted.
[[nodiscard]] bool warp_dragged_off(const WaveStripLayout& strip, double y) noexcept;

// An edit by hand: the markers it gives and, if the marker edited would be
// refused, why (the edit is then not made: `markers` is `base`).
struct WarpEdit {
    WarpList markers;
    engine::WarpRefusal refused = engine::WarpRefusal::none;
    std::size_t index = 0; // the marker edited, in `markers` (an add: where it went)
    [[nodiscard]] bool ok() const noexcept { return refused == engine::WarpRefusal::none; }
};
// The beat marker `index` of `base` lands on when dragged from source frame
// `grab_frame` to `frame`: its beat plus the beats between them on the map of
// the other markers in use, snapped to 1/16 unless `free`.
[[nodiscard]] double warp_drag_beat(const ShapeSound& sound, std::span<const engine::WarpMarker> base,
                                    std::size_t index, double grab_frame, double frame, bool free);
// `base` with marker `index` landing on `beat` (its source as it was).
[[nodiscard]] WarpEdit moved_warp(const ShapeSound& sound, std::span<const engine::WarpMarker> base, std::size_t index,
                                  double beat);
// `base` without marker `index`.
[[nodiscard]] WarpList without_warp(std::span<const engine::WarpMarker> base, std::size_t index);
// `base` with a marker at source frame `frame`, its beat the map's there
// (through the markers in use), snapped to 1/16 unless `free`.
[[nodiscard]] WarpEdit with_warp(const ShapeSound& sound, std::span<const engine::WarpMarker> base, double frame,
                                 bool free);

// The readout line in the WARP view: idle "WARP  12 MARKERS  ·  LOOP AND
// SLICES LOCKED IN WARP" (", 2 UNUSED" when some aren't used; "WARP  NO
// MARKERS: DOUBLE-TAP TO ADD, OR AUTO WARP"); while one is dragged "WARP 3
// BEAT 2.3.2  FROM 00:01.250", refused "WARP 3  2.3.2  REFUSED: OUT OF
// ORDER", off the wave "WARP 3  OFF THE WAVE: LET GO TO DELETE". A B
// sound's begins "B ".
[[nodiscard]] std::string warp_idle_text(const ShapeSound& sound, bool is_b);
[[nodiscard]] std::string warp_drag_text(const ShapeSound& sound, std::size_t index, double beat,
                                         engine::WarpRefusal refused, bool off, bool is_b);
// After a refused edit, shown for warp_refusal_ms: "WARP MARKER REFUSED: OUT
// OF ORDER".
inline constexpr double warp_refusal_ms = 2500.0;
[[nodiscard]] std::string warp_refused_text(engine::WarpRefusal why);
// The strip's count: "12 MARKERS" over "2 UNUSED" (or "ALL IN USE"); "NO
// MARKERS" over "DOUBLE-TAP ADDS"; while AUTO WARP runs, "AUTO WARP..." first.
[[nodiscard]] std::string warp_count_text(const ShapeSound& sound, bool busy);

// ---------------------------------------------------------------------------
// AUTO WARP

struct WarpJob {
    std::size_t track = 0;
    engine::SoundSlot slot = engine::SoundSlot::a;
    std::shared_ptr<const engine::Sample> source;
    engine::SoundShape shape;
    engine::AutoWarpSettings settings;
};
struct WarpJobResult {
    WarpJob job;
    engine::AutoWarpResult result;
    double ms = 0.0; // the detection's time
};
// The job for `slot`'s sound of `zone` at SENS `sensitivity` (0..1), or none
// (warp doesn't apply, an empty S..E).
[[nodiscard]] std::optional<WarpJob> warp_job_for(const engine::SamplerZone& zone, std::size_t track,
                                                  engine::SoundSlot slot, double sensitivity);
// The result still fits `zone`: the same source, S..E and bars for its
// sound, still warpable.
[[nodiscard]] bool warp_result_fits(const WarpJobResult& result, const engine::SamplerZone& zone) noexcept;
// "AUTO WARP: 15 MARKERS · 17 HITS, 2 DROPPED" (UTF-8); "AUTO WARP: NO HITS".
[[nodiscard]] std::string auto_warp_text(const engine::AutoWarpResult& result);

// One AUTO WARP at a time, on a thread of its own (std::async).
class WarpDetector {
public:
    WarpDetector() = default;
    ~WarpDetector();
    WarpDetector(const WarpDetector&) = delete;
    WarpDetector& operator=(const WarpDetector&) = delete;

    // False while one runs.
    bool start(WarpJob job);
    [[nodiscard]] bool busy() const noexcept { return future_.valid(); }
    // The result once it is ready (then not busy), else none. Never waits.
    [[nodiscard]] std::optional<WarpJobResult> poll();
    // Tests: waits up to `timeout`; true when it is ready (or none runs).
    bool wait(std::chrono::milliseconds timeout) const;

private:
    std::future<WarpJobResult> future_;
};

// ---------------------------------------------------------------------------
// UNDO

class WarpHistory {
public:
    static constexpr std::size_t capacity = 64; // edits kept, over every track and sound

    // The markers before an edit of `track`'s `slot`.
    void push(std::size_t track, engine::SoundSlot slot, std::span<const engine::WarpMarker> before);
    [[nodiscard]] bool can_undo(std::size_t track, engine::SoundSlot slot) const noexcept;
    [[nodiscard]] std::size_t size() const noexcept { return entries_.size(); }
    // The markers before the last edit of that sound (taken off), or none.
    [[nodiscard]] std::optional<WarpList> undo(std::size_t track, engine::SoundSlot slot);
    void clear() noexcept { entries_.clear(); }

private:
    struct Entry {
        std::size_t track = 0;
        engine::SoundSlot slot = engine::SoundSlot::a;
        WarpList markers;
    };
    std::deque<Entry> entries_;
};

} // namespace pun::ui
