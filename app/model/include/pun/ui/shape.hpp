// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// SHAPE's waveform (issue #82; ADR 0025, 0033, 0042, 0046, 0049, 0055): the
// plain part, unit tested without a window. The app's ShapeComponent
// (app/src/ui/Shape) draws it.
//
// - The wave: a min / max overview of the whole sound (its source, so the
//   audio outside S..E stays visible at 40%), built once per sound as a mip
//   pyramid on WavePeaks' own thread (never the message or audio thread);
//   the peaks per pixel column come from the pyramid, on that thread too,
//   once per sound and width. The app draws them into an image once.
// - layout_shape(): the block's header, one strip per sound (A, then B
//   stacked under it when B is there: S / E tabs above the wave, L tabs
//   below), the readout line under the waves and the controls' area (#83).
// - ShapeSound: one sound of the zone as the waveform shows it (S, E, the
//   loop in source frames, the snap). Frames map to x over the whole sound.
// - The envelope on the wave (0055's curves), its A, D and R handles.
// - Playheads: a voice's position (frames of the shaped sound) as a frame
//   of the source, with a note tag and a direction arrow.
// - Dragging a handle: S, E and the loop's L on the sound's snap (BAR for
//   takes, ZERO-X for loaded files, SHIFT free), the envelope's A, D (and
//   S) and R; the edited zone is what the app publishes, live.
//
// Message thread, except WavePeaks' worker.

#include <pun/engine/amp_envelope.hpp>
#include <pun/engine/pitch_env.hpp>
#include <pun/engine/project_snapshot.hpp>
#include <pun/engine/sample.hpp>
#include <pun/engine/trim_snap.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/view_state.hpp>

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace pun::ui {

// ---------------------------------------------------------------------------
// The overview

struct Peak {
    float lo = 0.0f; // the lowest sample (of any channel) in the span
    float hi = 0.0f; // the highest
    friend bool operator==(const Peak&, const Peak&) = default;
};

// A mip pyramid of min / max: level 0 has one Peak per `base` frames, each
// level above it one per twice as many, up to a single Peak. The channels
// are folded together (one outline for a stereo sound).
struct WaveOverview {
    std::int64_t frames = 0;
    double sample_rate = 0.0;
    std::int64_t base = 1; // frames per Peak at level 0
    std::vector<std::vector<Peak>> levels;

    [[nodiscard]] std::int64_t span(std::size_t level) const noexcept { return base << level; }
};

// Level 0's bucket: about 64k Peaks for any length, at most 16 frames each
// (a 30 s sound at 48 kHz: 16 frames; a short sound: 1, its samples).
[[nodiscard]] std::int64_t overview_base(std::int64_t frames) noexcept;

// Issue #295 (ADR 0337): what the wave draws of a sound: the channel or
// channels its voices read. STEREO folds both (one outline, as before); L
// or R that side alone; MONO their mean, (L + R) / 2. A mono sample has
// one channel: STEREO whatever its CHANNELS says.
[[nodiscard]] engine::SoundChannels wave_channels(const engine::Sample& sound,
                                                  engine::SoundChannels channels) noexcept;

// Off the message thread (allocates, reads every sample once). Issue #295:
// of `channels` (wave_channels').
[[nodiscard]] WaveOverview build_overview(const engine::Sample& sound,
                                          engine::SoundChannels channels = engine::SoundChannels::stereo);

// The peaks of `columns` equal columns over source frames [from, to), each
// from the coarsest level whose Peaks are no wider than its column (level 0
// for columns narrower than a bucket: the bucket under it). Empty for no
// columns or an empty overview.
[[nodiscard]] std::vector<Peak> column_peaks(const WaveOverview& overview, double from, double to, int columns);

// The peaks of one sound at one width, ready to draw.
struct PeakColumns {
    const engine::Sample* sound = nullptr;
    engine::SoundChannels channels = engine::SoundChannels::stereo; // issue #295
    int columns = 0;
    std::vector<Peak> peaks; // over the whole sound
};

// Builds overviews and column peaks on a thread of its own. get() on the
// message thread returns the peaks once they are ready and asks for them
// (once) otherwise; a newer request goes first. Keeps the last few sounds'
// overviews, so a resize only computes columns.
// Issue #295: per sound and channels (wave_channels'): L, R and MONO each
// a pyramid of their own.
class WavePeaks {
public:
    WavePeaks();
    ~WavePeaks();
    WavePeaks(const WavePeaks&) = delete;
    WavePeaks& operator=(const WavePeaks&) = delete;

    [[nodiscard]] std::shared_ptr<const PeakColumns>
    get(const std::shared_ptr<const engine::Sample>& sound, int columns,
        engine::SoundChannels channels = engine::SoundChannels::stereo);
    // The sound's pyramid once it is built (asks for it, once, otherwise).
    // Issue #97: a zoomed view takes its column peaks from it on the message
    // thread (column_peaks: the level that fits, about two Peaks a column).
    [[nodiscard]] std::shared_ptr<const WaveOverview>
    overview(const std::shared_ptr<const engine::Sample>& sound,
             engine::SoundChannels channels = engine::SoundChannels::stereo);
    // Tests: waits until nothing waits or runs; true if idle.
    bool wait_idle(std::chrono::milliseconds timeout);

    struct Stats {
        std::uint64_t overviews = 0; // built
        std::uint64_t columns = 0;   // column sets computed
        double last_overview_ms = 0.0;
        double last_columns_ms = 0.0;
    };
    [[nodiscard]] Stats stats() const;

    static constexpr std::size_t kept_overviews = 4;
    static constexpr std::size_t kept_columns = 8;

private:
    struct Job {
        std::shared_ptr<const engine::Sample> sound;
        int columns = 0;
        engine::SoundChannels channels = engine::SoundChannels::stereo;
    };
    struct Kept {
        std::shared_ptr<const engine::Sample> sound;
        engine::SoundChannels channels = engine::SoundChannels::stereo;
        std::shared_ptr<const WaveOverview> overview;
    };
    void run();
    void keep_overview(const Job& job, const std::shared_ptr<const WaveOverview>& overview,
                       double ms); // under the lock

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::condition_variable idle_;
    std::deque<Job> jobs_;
    bool busy_ = false;
    bool quit_ = false;
    std::vector<Kept> overviews_;
    std::vector<std::shared_ptr<const PeakColumns>> done_;
    Stats stats_;
    std::thread thread_;
};

// ---------------------------------------------------------------------------
// Layout

namespace shape {
inline constexpr int pad = 10;           // the block's side margins
inline constexpr int header_h = 32;      // SHAPE, the track, the snap, the root
inline constexpr int tab = 44;           // S / E / L tabs: 44 px square (0025)
// The wave keeps at least this much before the controls take another row
// (issue #83): A alone, and each of A and B. Under it the controls keep one
// row of 44 px targets and the waves shrink (1280 with A/B: 34 px each).
inline constexpr int min_wave_h = 88;
inline constexpr int min_wave_h_ab = 34;
inline constexpr int floor_wave_h = 16;  // never less (a very short block)
inline constexpr int bottom_pad = 4;
inline constexpr int max_wave_h = 220;
inline constexpr int readout_h = 26;     // the values printed under the wave
inline constexpr int loop_bar_h = 8;     // the loop region's solid bar under the wave
inline constexpr int env_handle = 28;    // A / D / R drawn (0025)
inline constexpr int env_grab = 44;      // and grabbed
inline constexpr int tag_h = 20;         // a playhead's note tag
// Issue #97: the overview strip at the top of each wave's rectangle (the
// whole sound, S..E and the visible range), taken from the wave's height so
// the controls keep their rows (0116): 6 px and a 2 px gap; 4 and 1 when the
// wave is under 40 px (A/B at 1280 x 800).
inline constexpr int overview_h = 6;
inline constexpr int overview_gap = 2;
inline constexpr int overview_h_short = 4;
inline constexpr int overview_gap_short = 1;
inline constexpr int overview_short_below = 40;
inline constexpr int overview_grab = 22;  // the strip is grabbed 22 px tall, up from the wave
inline constexpr int edge_zone = 24;      // a handle dragged this close to the wave's edge scrolls the view
} // namespace shape

struct WaveStripLayout {
    Rect top_tabs;    // S and E
    Rect overview;    // issue #97: the whole sound, the visible range framed
    Rect wave;
    Rect bottom_tabs; // L
    friend bool operator==(const WaveStripLayout&, const WaveStripLayout&) = default;
};

// Issue #444 (ADR 0466): SHAPE's fixed layout. The A/B column at the left
// (the balance's line indicator), the lanes (a sound's wave over its band:
// its name and readout at the left, its row of REC, KEEP, LOAD, OSC /
// SPEECH right-aligned; B's adds B Offset and REMOVE B), and under them the
// SOURCE and TRACK zones, each a grid of 12 columns x 3 rows.
namespace shape {
inline constexpr int ab_w = 44;          // the A/B column
inline constexpr int lane_x = pad + ab_w + 6; // a lane's frame, after the column
inline constexpr int lane_inset = 4;     // the wave and the band inside the lane's frame
// Issue #467 (ADR 0491): the compact band, a 44 px row and 2 px around, no
// label line (the keys' captions inside them); the name and the readout on
// one line at its left.
inline constexpr int band_h = 48;
inline constexpr int band_key_y = 2;     // the row's keys, from the band's top
inline constexpr int label_line_h = 18;  // a label line (0102), and the band's name and readout line
inline constexpr int lane_gap = 6;       // between two lanes, and over the zones
inline constexpr int grid_col = 58;      // a SOURCE / TRACK column: a 52 px cell and its gap
inline constexpr int grid_cols = 12;
inline constexpr int grid_rows = 3;
inline constexpr int grid_w = grid_cols * grid_col - 6; // 690
inline constexpr int grid_row = 62;      // label line + 44
inline constexpr int grid_gap = 6;       // between two rows (squeezed to 0 in a very short block, and for two lanes: ADR 0491)
inline constexpr int grid_top = 4;
inline constexpr int grid_bottom = 6;
inline constexpr int zone_h = grid_top + grid_rows * grid_row + (grid_rows - 1) * grid_gap + grid_bottom; // 208
inline constexpr int zone_pad = 5;       // a zone's frame around its grid
inline constexpr int page_tile_w = 80;   // 1280: the A·B / SOURCE / TRACK page tiles
// Two lanes need at least this each (the band, the tabs and a 34 px wave),
// one lane the band, the tabs and a 16 px wave; below, the pages' strip.
// Issue #467 (ADR 0491): two lanes squeeze the zones' row gaps (to 0) before
// giving way to one lane (1920 maximised: 1440 x 581).
inline constexpr int min_two_lane_h = band_h + 2 * tab + min_wave_h_ab;  // 170
inline constexpr int min_one_lane_h = band_h + 2 * tab + floor_wave_h;   // 152
inline constexpr int min_strip_h = 2 * tab + floor_wave_h;               // 104
// The zones side by side need this width (1920's 1440 has it).
inline constexpr int zones_side_by_side_w = 2 * pad + 2 * grid_w + 20;  // 1420
} // namespace shape

// How SHAPE is laid out at its size.
enum class ShapeMode : std::uint8_t {
    lanes, // A's lane over B's, SOURCE and TRACK side by side (1920, bottom row 64 or 220)
    lane,  // the edited sound's lane alone (1920, bottom row 400)
    pages, // the edited sound's strip; A·B, SOURCE and TRACK on pages (1280, short blocks)
};

// A lane (lanes, lane): its frame, the band under the wave and its parts.
struct LaneLayout {
    Rect frame; // the lane, framed; empty: not shown
    Rect band;  // under the wave
    Rect name;  // "A · SAMPLE", left in the band (inverted with "· EDITING" while edited, at 220)
    Rect info;  // the sound's readout: the name's line (ADR 0491), drawn after the name
    friend bool operator==(const LaneLayout&, const LaneLayout&) = default;
};

struct ShapeLayout {
    ShapeMode mode = ShapeMode::lanes;
    Rect header;
    std::array<WaveStripLayout, 2> strips{}; // A, B (by sound); all empty when not shown
    std::array<LaneLayout, 2> lanes{};       // lanes, lane: A, B
    Rect ab;        // the A/B column: the balance's line indicator, the lanes' (or the strip's) height
    Rect readout;   // pages: the strip's readout, over its L tab row (empty otherwise)
    // The zones' grids (their 12 x 3 cells; the frames are zone_pad outside).
    // lanes, lane: SOURCE and TRACK side by side; pages: the one zone shown
    // (`source`), the page tiles at the right.
    Rect source;
    Rect track;
    std::array<int, shape::grid_rows> rows{}; // the grid rows' tops (label lines)
    int zone_rows = shape::grid_rows;         // pages: rows a page holds (3, or fewer in a very short block)
    Rect page_tiles;                          // pages: the page tiles' column (or the page button)
    [[nodiscard]] bool shown(std::size_t strip) const noexcept
    {
        return strip < strips.size() && !strips[strip].wave.empty();
    }
    friend bool operator==(const ShapeLayout&, const ShapeLayout&) = default;
};

// The SHAPE block at w x h (1440 x 652 at 1920 with the bottom row at 220,
// 960 x 372 at 1280; 0105 / 0108), the sound edited `edited` (the lane or
// strip shown alone). Issue #444 (ADR 0466): the zones side by side from
// zones_side_by_side_w; both lanes while each keeps min_two_lane_h (the
// zones' row gaps squeezed for it, down to 0: issue #467), else the
// edited one alone while it keeps min_one_lane_h; else pages, the strip
// over the zone (its rows' gaps squeezed, then fewer rows a page, so the
// strip keeps min_strip_h). Lanes and the strip take the rest, the waves
// at most max_wave_h.
[[nodiscard]] ShapeLayout layout_shape(int w, int h, bool has_b, engine::SoundSlot edited = engine::SoundSlot::a);
// A grid cell of a zone: `col`, `row` (0-based), `span` columns wide.
[[nodiscard]] Rect grid_cell(const ShapeLayout& layout, const Rect& zone, int col, int row, int span = 1) noexcept;

// ---------------------------------------------------------------------------
// The visible range (issue #97: zoom)

struct ShapeSound;

// The source frames [from, to) drawn across the wave. A and B have a view
// each (they zoom independently: their lengths differ).
struct WaveView {
    double from = 0.0;
    double to = 0.0;
    [[nodiscard]] double span() const noexcept { return to - from; }
    [[nodiscard]] bool valid() const noexcept { return to > from; }
    friend bool operator==(const WaveView&, const WaveView&) = default;
};

[[nodiscard]] WaveView whole_view(std::int64_t frames) noexcept;
// The narrowest view: 16 of the pyramid's level-0 buckets, at least 64
// frames (and never more than the sound). Deeper, the pyramid would only
// show its buckets wider.
[[nodiscard]] double min_view_span(std::int64_t frames) noexcept;
// Inside the sound, between min_view_span and the whole sound wide.
[[nodiscard]] WaveView clamp_view(const WaveView& view, std::int64_t frames) noexcept;
// `span` frames wide around `centre`, clamped.
[[nodiscard]] WaveView view_around(std::int64_t frames, double centre, double span) noexcept;
[[nodiscard]] bool in_view(const WaveView& view, double frame) noexcept;
// Zoom by `factor` (2: twice as close) about `anchor`, a source frame that
// stays where it is on screen (the pointer's).
[[nodiscard]] WaveView zoom_view(const WaveView& view, std::int64_t frames, double anchor, double factor) noexcept;
[[nodiscard]] WaveView scroll_view(const WaveView& view, std::int64_t frames, double delta) noexcept;
// What plays, S..E, with 1/16 of it either side (the tabs clear of the
// edges); the whole sound when S..E is all of it. After a take or a load.
[[nodiscard]] WaveView fit_view(const ShapeSound& sound) noexcept;
// A double-tap: the fitted view becomes the whole sound, any other the fit.
[[nodiscard]] WaveView toggle_fit(const WaveView& view, const ShapeSound& sound) noexcept;
// The view moved so `frame` lands at x on `wave` (a handle pinned at the
// edge, pressed: it comes to the pointer, its value unchanged).
[[nodiscard]] WaveView reveal_at(const WaveView& view, std::int64_t frames, const Rect& wave, double frame,
                                 double x) noexcept;
// Dragging a handle with the pointer at x: within edge_zone of the wave's
// edge or past it the view scrolls that way, faster the further (up to two
// views a second, 120 px out). Signed frames for `seconds`; 0 inside.
[[nodiscard]] double edge_scroll_frames(const WaveView& view, const Rect& wave, double x, double seconds) noexcept;
// MIDI (value actions "shape_zoom", "shape_scroll"): 0 = the whole sound,
// 1 = min_view_span, logarithmic, about the view's centre; the scroll from
// the sound's start (0) to its end (1).
[[nodiscard]] double zoom_amount(const WaveView& view, std::int64_t frames) noexcept;
[[nodiscard]] WaveView zoom_to_amount(const WaveView& view, std::int64_t frames, double amount) noexcept;
[[nodiscard]] double scroll_amount(const WaveView& view, std::int64_t frames) noexcept;
[[nodiscard]] WaveView scroll_to_amount(const WaveView& view, std::int64_t frames, double amount) noexcept;
// The overview strip: which strip's overview a press at (x, y) grabs (its
// band and the 16 px above it, never the wave), or -1; the frame under x there.
[[nodiscard]] int hit_overview(const ShapeLayout& layout, int x, int y) noexcept;
[[nodiscard]] double overview_frame(const Rect& overview, std::int64_t frames, double x) noexcept;
// The empty wave of a strip at (x, y) (its wave rectangle), or -1.
[[nodiscard]] int hit_wave(const ShapeLayout& layout, int x, int y) noexcept;

// ---------------------------------------------------------------------------
// A sound of the zone, as the waveform shows it

struct ShapeSound {
    bool present = false;   // the zone has this sound
    bool shapeable = false; // it has a source: S, E and L can move
    std::shared_ptr<const engine::Sample> wave; // what is drawn: the source, else the playable sample
    std::int64_t frames = 0;  // of `wave`
    double rate = 48000.0;
    std::int64_t start = 0;   // S, source frames (resolved, clamped)
    std::int64_t end = 0;     // E, one past the last
    engine::ShapeReadout readout; // speed, seconds, bars, the shaped sound's frames
    bool loop_on = false;
    std::int64_t loop_start = 0;  // resolved into S..E
    std::int64_t loop_end = 0;
    double crossfade_ms = 0.0;
    engine::TrimSnap snap = engine::TrimSnap::sixteenth; // with SHIFT (ADR 0126)
    double tempo_bpm = 120.0;     // the shape's (the 1/16 snap and the bar readout)
    std::uint32_t beats_per_bar = 4;
    // Issue #97: the visible range (shape_sound: the whole sound; the app
    // sets its own). Handles, tabs and hits map frames to x through it.
    WaveView view;
    // Issue #169 (ADR 0191): an oscillator. Present, not shapeable, with no
    // wave and no frames: no S, E, loop, envelope handles or view; the
    // display draws one cycle (osc_cycle).
    engine::OscSettings osc;
    [[nodiscard]] bool is_osc() const noexcept { return osc.on(); }
    // Issue #199 (ADR 0223, 0228): a KEYMAP. Present, not shapeable, with no
    // wave and no frames (as an oscillator): the display draws the zones'
    // key ranges (keymap_bars), read-only until the keymap editor (#201).
    std::shared_ptr<const engine::Keymap> keymap;
    [[nodiscard]] bool is_keymap() const noexcept { return keymap != nullptr; }
    // Issue #353: SPEECH. Present, not shapeable, with no wave and no frames
    // (as an oscillator): its panel (speech_panel.hpp) is in the wave's place.
    std::shared_ptr<const engine::SpeechSound> speech;
    [[nodiscard]] bool is_speech() const noexcept { return speech != nullptr; }
    // Issue #185 (ADR 0209, 0214): a sample in SLICES and its markers
    // (source frames, the first S). The loop is off in SLICES: loop_on is
    // false then (its points stay in the zone).
    bool slicing = false;
    std::vector<std::int64_t> markers;
    // Issue #191 (ADR 0209, 0218): warp. The sound's shape (tidy_warp checks
    // markers against it), its warp markers as kept (in use or not), whether
    // warp applies (a sample in BARS with KEEP PITCH), and whether the WARP
    // edit view is on for it (the app sets that): its loop's L tabs and its
    // slice markers are then neither drawn as tabs nor grabbed.
    engine::SoundShape shape;
    std::vector<engine::WarpMarker> warp;
    bool warpable = false;
    bool warp_edit = false;
    // Issue #295 (ADR 0337): what the wave draws (wave_channels of the
    // shape's CHANNELS): STEREO for a mono sample and a stereo one played
    // as is; L, R or MONO otherwise.
    engine::SoundChannels channels = engine::SoundChannels::stereo;
    // A sample drawn from its frames (the wave, the tabs, the view).
    [[nodiscard]] bool has_wave() const noexcept { return present && wave != nullptr; }
};

// Issue #169: one cycle of an oscillator's wave as the display draws it,
// `points` + 1 values in -1..1 at x = i / points across the cycle, from
// phase 0 (the naive shape: a picture, not the band-limited signal). NOISE
// has no cycle: `band`, with a fixed pseudo-random line for the band.
struct OscCycle {
    std::vector<float> y;
    bool band = false;
    friend bool operator==(const OscCycle&, const OscCycle&) = default;
};
[[nodiscard]] OscCycle osc_cycle(engine::OscWave wave, int points);

// The snap of a sound while SHIFT is held (0025, 0126): ZERO-X in SECONDS,
// 1/16 in BARS or SPEED (takes and loaded files start in SPEED, 0148/0149).
[[nodiscard]] engine::TrimSnap sound_snap(const engine::SoundShape& shape) noexcept;
[[nodiscard]] ShapeSound shape_sound(const engine::SamplerZone& zone, engine::SoundSlot slot);
// Issue #295: what the line under a wave drawn as one signal adds: "L ON BOTH", "R ON
// BOTH", "MONO L+R"; empty for STEREO (nothing to say).
[[nodiscard]] std::string_view wave_channels_tag(engine::SoundChannels channels) noexcept;

// Source frame <-> x over the whole sound drawn across `wave`; with a
// view, over the visible range (issue #97).
[[nodiscard]] double frame_x(const Rect& wave, std::int64_t frames, double frame) noexcept;
[[nodiscard]] double x_frame(const Rect& wave, std::int64_t frames, double x) noexcept;
[[nodiscard]] double frame_x(const Rect& wave, const WaveView& view, double frame) noexcept;
[[nodiscard]] double x_frame(const Rect& wave, const WaveView& view, double x) noexcept;
// The sound's view, or the whole sound when it has none.
[[nodiscard]] WaveView view_of(const ShapeSound& sound) noexcept;

// A voice's position (a frame of the shaped sound, ADR 0042) as a frame of
// the source: S + position x (E - S) / the shaped sound's frames.
[[nodiscard]] double playhead_frame(const ShapeSound& sound, double position) noexcept;
// The note tag: "C3 >" forward, "< C3" reverse.
[[nodiscard]] std::string playhead_tag(const Playhead& head);
// The selected track's playheads of one sound, in the round's order.
[[nodiscard]] std::vector<Playhead> playheads_of(const PlayheadsView& view, std::size_t track, engine::SoundSlot slot);

// The 1/16 grid drawn while SHIFT-dragging a wave handle in BARS or SPEED
// (ADR 0126): the lines inside `view` (source frames, at the shape's tempo,
// counted from the sound's first frame; frame 0 itself is not drawn), each
// a 1/16, a beat or a bar. A level is left out where its lines would be
// closer than `min_px` on a wave `width_px` wide (1/16s first, then beats;
// bars are always drawn, at most 1024 lines).
struct GridLine {
    enum class Level : std::uint8_t { sixteenth, beat, bar };
    double frame = 0.0;
    Level level = Level::sixteenth;
    friend bool operator==(const GridLine&, const GridLine&) = default;
};
[[nodiscard]] std::vector<GridLine> sixteenth_lines(const ShapeSound& sound, const WaveView& view, double width_px,
                                                   double min_px = 6.0);

// ---------------------------------------------------------------------------
// The envelope on the wave (0055)

// The note is drawn held from S, its release ending at E when it fits
// after the decay (else it starts at the end of the decay). Times map to
// source frames at the sound's speed (a played second is rate x speed
// source frames). Handles: A at the attack's peak, D at the end of the
// decay (on the sustain level), R at the note off (the release's start, on
// the sustain level). D and R also carry S, vertically.
struct EnvelopeGeometry {
    std::vector<std::array<double, 2>> points; // (source frame, level 0-1)
    std::array<double, 2> a{};
    std::array<double, 2> d{};
    std::array<double, 2> r{};
    double note_off_seconds = 0.0;
    // ADR 0134: with the loop off the sound stops at E, so what runs past it
    // is never heard. `cut`: the loop is off and the drawn envelope runs
    // past E. `cut_at` is where E cuts it (E, the curve's level there); it is
    // also in `points`, at `cut_index`: points [0, cut_index] are heard,
    // [cut_index, end) past E (drawn at 40%).
    bool cut = false;
    std::array<double, 2> cut_at{};
    std::size_t cut_index = 0;
};
[[nodiscard]] EnvelopeGeometry envelope_geometry(const engine::AmpEnvelopeSettings& amp, const ShapeSound& sound,
                                                 int points_per_curve = 24);

// Issue #152 (ADR 0174): which envelope the display and the A / D / S / R
// tiles edit, AMP or FILTER; the other is drawn ghosted behind it. A view's
// state (ShapeControls holds it), not the set's.
// Issue #171 (ADR 0192): and FM, the FM operator's envelope; the other two
// are ghosted.
// Issue #358 (ADR 0378): and PITCH, the pitch envelope (PITCH and P.DECAY);
// the other three are ghosted. It has no A / D / S / R.
enum class EnvView : std::uint8_t { amp, filter, fm, pitch };
inline constexpr std::size_t env_view_count = 4;
// The zone's envelope of that view: the amp ADSR, the filter's
// (FilterSettings::envelope) or the FM operator's (FmSettings::envelope).
// Drawn with the same curves (0055). PITCH has no ADSR: the amp's (its
// curve is pitch_env_geometry's).
[[nodiscard]] const engine::AmpEnvelopeSettings& shape_envelope(const engine::SamplerZone& zone, EnvView env) noexcept;
[[nodiscard]] engine::AmpEnvelopeSettings& shape_envelope(engine::SamplerZone& zone, EnvView env) noexcept;
inline constexpr std::array<EnvView, 2> envs_behind_amp{EnvView::filter, EnvView::fm};
inline constexpr std::array<EnvView, 2> envs_behind_filter{EnvView::amp, EnvView::fm};
inline constexpr std::array<EnvView, 2> envs_behind_fm{EnvView::amp, EnvView::filter};
inline constexpr std::array<EnvView, 3> envs_behind_pitch{EnvView::amp, EnvView::filter, EnvView::fm};
// The views ghosted behind `env`, in the switch's order. The pitch
// envelope is drawn in its own view only (its axis is semitones from the
// middle; elsewhere the switch carries a mark, issue #358).
[[nodiscard]] constexpr std::span<const EnvView> other_envs(EnvView env) noexcept
{
    switch (env) {
    case EnvView::amp: return envs_behind_amp;
    case EnvView::filter: return envs_behind_filter;
    case EnvView::fm: return envs_behind_fm;
    case EnvView::pitch: break;
    }
    return envs_behind_pitch;
}
// The view's word on the readout and the switch: "AMP", "FILTER", "FM",
// "PITCH".
[[nodiscard]] std::string_view env_view_name(EnvView env) noexcept;
// Issue #358 (ADR 0378): the pitch envelope on the wave. Semitones are
// levels from the middle: 0 at 0.5, +48 at the top, -48 at the bottom. The
// curve falls from PITCH at S to the middle over P.DECAY (the engine's
// exponential, 1% left there), then runs along the middle to E. One handle
// (`d`): P.DECAY across, PITCH's level up and down, so it sits at the
// corner over the curve's end. Cut at E as the others (ADR 0134). `a` is
// the fall's start; `r` isn't used (as `d`).
[[nodiscard]] EnvelopeGeometry pitch_env_geometry(const engine::PitchEnvSettings& pitch, const ShapeSound& sound,
                                                  int points_per_curve = 48);
[[nodiscard]] double pitch_level(double semitones) noexcept;
[[nodiscard]] double level_pitch(double level) noexcept; // whole semitones
// The curve of `env`'s view: pitch_env_geometry or envelope_geometry.
[[nodiscard]] EnvelopeGeometry view_env_geometry(const engine::SamplerZone& zone, EnvView env, const ShapeSound& sound,
                                                 int points_per_curve = 24);
// A handle's point past E on a cut envelope (drawn dim, still grabbed).
[[nodiscard]] bool past_e(const EnvelopeGeometry& g, const std::array<double, 2>& point) noexcept;
// The "CUT AT E" tag (ADR 0134), tag_h tall and `text_w` + 10 wide: beside
// E's line, past it (before it when it would leave the wave), centred on the
// level where E cuts the curve and kept inside the wave. Only on a cut
// envelope with E in the view (issue #97's zoom).
inline constexpr std::string_view cut_tag_text = "CUT AT E";
[[nodiscard]] std::optional<Rect> cut_tag_rect(const Rect& wave, const WaveView& view, const EnvelopeGeometry& g,
                                               int text_w) noexcept;
// A level (0-1) <-> y in the wave's rectangle (1 at the top, a few px in).
[[nodiscard]] double level_y(const Rect& wave, double level) noexcept;
[[nodiscard]] double y_level(const Rect& wave, double y) noexcept;
// An envelope handle's centre in px: on its point, kept inside `bounds`
// horizontally (a handle at S = 0 shows whole). Drawn and grabbed there.
[[nodiscard]] std::array<int, 2> envelope_handle_centre(const Rect& wave, std::int64_t frames,
                                                       const std::array<double, 2>& point, const Rect& bounds) noexcept;
[[nodiscard]] std::array<int, 2> envelope_handle_centre(const Rect& wave, const WaveView& view,
                                                       const std::array<double, 2>& point, const Rect& bounds) noexcept;

// ---------------------------------------------------------------------------
// Handles and dragging

// pitch: the pitch envelope's one handle (issue #358).
enum class Handle : std::uint8_t { none, start, end, loop_start, loop_end, attack, decay, release, pitch };
[[nodiscard]] std::string_view handle_name(Handle handle) noexcept; // "START", "END", "LOOP START", ...

// The tab's rectangle for a handle at `frame` (S / E above the wave, L
// below), 44 px square, centred on the frame and kept inside `bounds`.
[[nodiscard]] Rect tab_rect(const WaveStripLayout& strip, std::int64_t frames, double frame, bool top,
                            const Rect& bounds) noexcept;
// Over a view (issue #97): a handle outside it is pinned to that edge.
[[nodiscard]] Rect tab_rect(const WaveStripLayout& strip, const WaveView& view, double frame, bool top,
                            const Rect& bounds) noexcept;

struct HandleHit {
    Handle handle = Handle::none;
    engine::SoundSlot slot = engine::SoundSlot::a;
};
// What a press at (x, y) grabs: a tab (S, E, or L when the loop is on), an
// envelope handle (44 px around its 28 px square; on A's strip only), or
// nothing. Only a shapeable sound's S, E and L; the envelope always.
[[nodiscard]] HandleHit hit_handle(const ShapeLayout& layout, const std::array<ShapeSound, 2>& sounds,
                                   const engine::AmpEnvelopeSettings& amp, int x, int y, const Rect& bounds);
// The same with the envelope of `env`'s view: A, D and R, or PITCH's one
// handle (issue #358).
[[nodiscard]] HandleHit hit_handle(const ShapeLayout& layout, const std::array<ShapeSound, 2>& sounds,
                                   const engine::SamplerZone& zone, EnvView env, int x, int y, const Rect& bounds);

// The zone with `handle` of `slot` moved to `frame` (source frames) and, for
// D and R, the sustain to `level`. S, E and L land on the frame given, or
// on the sound's snap when `snap` (SHIFT held, ADR 0126); S stays before E, L inside S..E and at least 64
// frames long. A, D and R are clamped to 0..30 s. The rest of the zone is
// unchanged. A, D and R move the envelope of `env` (issue #152); pitch sets
// P.DECAY from `frame` and PITCH (whole semitones) from `level`.
[[nodiscard]] engine::SamplerZone drag_handle(const engine::SamplerZone& zone, engine::SoundSlot slot, Handle handle,
                                              double frame, double level, bool snap, EnvView env = EnvView::amp);

// ---------------------------------------------------------------------------
// Text

// "00:04.250": minutes, seconds, milliseconds.
[[nodiscard]] std::string time_text(double seconds);
// "BAR 3.2.1": bar, beat and sixteenth (1-based) of a source frame at the
// sound's tempo.
[[nodiscard]] std::string bar_position_text(const ShapeSound& sound, double frame);
// The snap box: "SNAP: FREE"; with SHIFT held (`snapping`), "SNAP: 1/16" or
// "SNAP: ZERO-X" (ADR 0126).
[[nodiscard]] std::string snap_text(engine::TrimSnap snap, bool snapping);

// The line under the waves. Idle: S, E, the length, the loop and the
// direction ("REV · PLAYS E -> S", "P-P · ALTERNATING", "P-P NEEDS LOOP");
// while dragging: that handle's value and how it landed (FREE; with SHIFT,
// bar.beat.sixteenth on the 1/16 snap, or ZERO-X). An envelope handle of
// the FILTER view reads "FILTER ATTACK  ..." (issue #152), the pitch
// envelope's "PITCH +24 ST, P.DECAY 80 MS" (issue #358).
[[nodiscard]] std::string shape_readout(const engine::SamplerZone& zone, const std::array<ShapeSound, 2>& sounds,
                                        const HandleHit& dragging, bool snapping, EnvView env = EnvView::amp);
// Issue #444 (ADR 0466): a lane's name, "A  ·  SAMPLE", "B  ·  OSC SAW",
// "B  ·  SPEECH", "A  ·  KEYMAP", "A  ·  SLICES" ("B  ·  NO B" without one),
// and its readout while nothing is dragged: a sample's S, E, bars, loop and
// direction; SLICES' count; an oscillator's OCT, cents and phase; SPEECH's
// rate; a keymap's zones and span.
[[nodiscard]] std::string shape_lane_name(const engine::SamplerZone& zone, engine::SoundSlot slot);
[[nodiscard]] std::string shape_lane_readout(const engine::SamplerZone& zone, const ShapeSound& sound,
                                             engine::SoundSlot slot);

// ---------------------------------------------------------------------------
// Debug (--demo-shape=<state>)

struct ShapeDemo {
    bool b = false;        // A and B stacked
    bool loop = false;
    engine::PlayDirection direction = engine::PlayDirection::forward;
    bool playheads = false;
    Handle drag = Handle::none; // shown as being dragged (with its snap)
    // Issue #83: the controls' states.
    bool tape = false;     // the tape on (RESUME), tape left on the playheads
    bool filter = false;   // the filter on (LP)
    int page = 0;          // the controls' page shown
    bool trim = false;     // issue #97 ("take"): A trimmed to bar 2 .. bar 4 beat 3
    bool cut = false;      // ADR 0134 ("cut", "cutdrag"): the envelope runs past E
    // Issue #152 ("fenv"): the filter on with Env, its own ADSR and VEL, the
    // FILTER view chosen (the amp's ghosted).
    bool filter_env = false;
    // Issue #97: the view after the sound arrives: fitted to S..E (the
    // default, as after a take), zoomed in on E, the whole sound, or zooming
    // in and out about E (a 6 s cycle, for timing the frame).
    enum class View : std::uint8_t { fit, zoom, whole, zooming };
    View view = View::fit;
    // Issue #169 ("osc", "oscab"): A an oscillator (SAW, OCT +1, -5 cents);
    // with "oscab" B a SQUARE oscillator too.
    bool osc = false;
    // Issue #171 ("fm"): FM on (RATIO 3.5, AMOUNT 2.0, FEEDBACK 20%, its own
    // ADSR and VEL), the FM view chosen (the amp's and the filter's ghosted).
    bool fm = false;
    // Issue #174 ("tempo"): the loop on, the TEMPO strip open.
    bool tempo = false;
    // Issue #185 ("slices"): A in SLICES, EQUAL 32 (32 markers), two slices
    // playing (D3 and A3).
    bool slices = false;
    // Issue #189 ("stretch"): A in BARS with KEEP PITCH, 4 bars (stretched);
    // the app flips it between 4 and 3.5 bars every 300 ms, so its copy is
    // always rendering (STRETCHING..., for timing the frame).
    bool stretch = false;
    // Issue #191 ("warp"): A in BARS with KEEP PITCH, 4 bars, 32 warp markers
    // on the 1/16 grid, the WARP view on (for timing the frame).
    bool warp = false;
    // Issue #199 ("keymap"): A a 120-zone keymap (30 ranges of 3 keys from
    // A-1, 4 velocity layers), the filter on, playheads (for timing the frame).
    bool keymap = false;
    // Issue #295 ("channels"): A a stereo take with its left side silent,
    // CHANNELS R (the wave drawn from R, "R ON BOTH"); playheads.
    bool channels = false;
    // Issue #297 ("-vari" after any state): the track's VARI at x1.50.
    bool vari = false;
    // Issue #334 ("pitchenv"): "fenv" with a pitch envelope, PITCH +24 ST
    // falling over P.DECAY 80 ms (a kick's drop), the PITCH view chosen
    // (issue #358; the others ghosted).
    bool pitch_env = false;
    // Issue #353 ("speech", "robot", "speechab"): A SPEECH with words, in TUNE;
    // in ROBOT with a SAW oscillator in B; A and B SPEECH. The app renders them.
    // "speechlist": the languages open; "speechmaking": the words never done.
    bool speech = false;
    bool robot = false;
    bool speech_list = false;
    bool speech_making = false;
    bool osc_strip = false; // "oscstrip": a sample, OSC A's strip open
    bool speech_ja = false; // "speechja": Japanese with a kanji word, the hint
    // Issue #431 (ADR 0402, the manual's pictures): "world", "speech" in MODE
    // WORLD; "speechvoices", "speech" with A's VOICE list open.
    bool world = false;
    bool speech_voices = false;
    // Issue #436: "removeb", "ab" with REMOVE B armed (cancel and confirm).
    bool remove_b = false;
    // Issue #447 ("nob"): "a" (no B) with the Sound toggle on B (B's empty lane and row).
    bool edit_b = false;
    // Issue #440 ("filterkey"): "tape" with the filter's Cutoff in KEY at +12 ST.
    bool filter_key = false;
};
// a, ab, loop, pingpong, reverse, playheads, drag; issue #83: tape (loop,
// tape on with tape left, the filter on), struck (P-P without the loop);
// issue #97: take (A trimmed to bars 2-4, so its fit is not the whole sound);
// ADR 0134: cut (the envelope past E, CUT AT E), cutdrag (and D dragged);
// issue #152: fenv (the FILTER envelope chosen, the amp's ghosted); issue
// #171: fm (FM on, the FM envelope chosen); issue #189: stretch (BARS with
// KEEP PITCH, always stretching); issue #191: warp (32 warp markers, the WARP
// view on); issue #295: channels (a silent left side, CHANNELS R); issue
// #334: pitchenv (fenv with PITCH +24 ST, P.DECAY 80 ms, the PITCH view); issue
// #440: filterkey (tape with Cutoff in KEY at +12 ST). A suffix
// "-p<n>" shows the controls' page n (from 1): "ab-p3".
// Issue #97: a view suffix before it: "-zoom", "-whole", "-zooming" ("-fit" is
// the default): "ab-zoom", "drag-zoom-p2".
[[nodiscard]] std::optional<ShapeDemo> parse_shape_demo(std::string_view name);
// A zone with generated sounds (A: 4 bars at 120 BPM of drum-like hits and
// a tone, trimmed a little at both ends; B: a slower pad, trimmed more):
// published to the selected track by the app.
[[nodiscard]] engine::SamplerZone demo_shape_zone(const ShapeDemo& demo, double sample_rate);
// The view state's playheads for the demo (they move), on `track`.
// The demo's view of a sound at `now_ms` (from the demo's start).
[[nodiscard]] WaveView demo_shape_view(const ShapeDemo& demo, const ShapeSound& sound, double now_ms) noexcept;
void demo_shape_state(ViewState& state, const ShapeDemo& demo, const engine::SamplerZone& zone, std::size_t track,
                      double now_ms);

} // namespace pun::ui
