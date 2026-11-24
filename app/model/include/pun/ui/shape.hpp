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

// Off the message thread (allocates, reads every sample once).
[[nodiscard]] WaveOverview build_overview(const engine::Sample& sound);

// The peaks of `columns` equal columns over source frames [from, to), each
// from the coarsest level whose Peaks are no wider than its column (level 0
// for columns narrower than a bucket: the bucket under it). Empty for no
// columns or an empty overview.
[[nodiscard]] std::vector<Peak> column_peaks(const WaveOverview& overview, double from, double to, int columns);

// The peaks of one sound at one width, ready to draw.
struct PeakColumns {
    const engine::Sample* sound = nullptr;
    int columns = 0;
    std::vector<Peak> peaks; // over the whole sound
};

// Builds overviews and column peaks on a thread of its own. get() on the
// message thread returns the peaks once they are ready and asks for them
// (once) otherwise; a newer request goes first. Keeps the last few sounds'
// overviews, so a resize only computes columns.
class WavePeaks {
public:
    WavePeaks();
    ~WavePeaks();
    WavePeaks(const WavePeaks&) = delete;
    WavePeaks& operator=(const WavePeaks&) = delete;

    [[nodiscard]] std::shared_ptr<const PeakColumns> get(const std::shared_ptr<const engine::Sample>& sound,
                                                         int columns);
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
    };
    void run();

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::condition_variable idle_;
    std::deque<Job> jobs_;
    bool busy_ = false;
    bool quit_ = false;
    std::vector<std::pair<std::shared_ptr<const engine::Sample>, std::shared_ptr<const WaveOverview>>> overviews_;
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
} // namespace shape

struct WaveStripLayout {
    Rect top_tabs;    // S and E
    Rect wave;
    Rect bottom_tabs; // L
    friend bool operator==(const WaveStripLayout&, const WaveStripLayout&) = default;
};

struct ShapeLayout {
    Rect header;
    std::array<WaveStripLayout, 2> strips{}; // A, B
    std::size_t strip_count = 1;
    Rect readout;
    Rect controls;    // the controls (issue #83, layout_shape_controls)
    int control_rows = 0; // the rows of controls that fit
    friend bool operator==(const ShapeLayout&, const ShapeLayout&) = default;
};

// The SHAPE block at w x h (a 960 x 372 column at 1280, 0105 / 0108).
// The controls take as many rows (of the rows they need, shape_control_rows)
// as fit with the waves at min_wave_h (A alone) or min_wave_h_ab (each of A
// and B), and always one; the waves get the rest, up to max_wave_h.
[[nodiscard]] ShapeLayout layout_shape(int w, int h, bool has_b);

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
    engine::TrimSnap snap = engine::TrimSnap::bar;
    double tempo_bpm = 120.0;     // the shape's (BAR snap and the bar readout)
    std::uint32_t beats_per_bar = 4;
};

// The snap of a sound (0025): ZERO-X for a loaded file (shaped in SECONDS,
// as SoundFile loads it), BAR for the rest (takes from STOP, RECENT SOUNDS).
[[nodiscard]] engine::TrimSnap sound_snap(const engine::SoundShape& shape) noexcept;
[[nodiscard]] ShapeSound shape_sound(const engine::SamplerZone& zone, engine::SoundSlot slot);

// Source frame <-> x over the whole sound drawn across `wave`.
[[nodiscard]] double frame_x(const Rect& wave, std::int64_t frames, double frame) noexcept;
[[nodiscard]] double x_frame(const Rect& wave, std::int64_t frames, double x) noexcept;

// A voice's position (a frame of the shaped sound, ADR 0042) as a frame of
// the source: S + position x (E - S) / the shaped sound's frames.
[[nodiscard]] double playhead_frame(const ShapeSound& sound, double position) noexcept;
// The note tag: "C3 >" forward, "< C3" reverse.
[[nodiscard]] std::string playhead_tag(const Playhead& head);
// The selected track's playheads of one sound, in the round's order.
[[nodiscard]] std::vector<Playhead> playheads_of(const PlayheadsView& view, std::size_t track, engine::SoundSlot slot);

// The source frames of the bar lines (BAR snap, at the shape's tempo,
// counted from the sound's first frame), drawn while dragging.
[[nodiscard]] std::vector<double> bar_lines(const ShapeSound& sound);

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
};
[[nodiscard]] EnvelopeGeometry envelope_geometry(const engine::AmpEnvelopeSettings& amp, const ShapeSound& sound,
                                                 int points_per_curve = 24);
// A level (0-1) <-> y in the wave's rectangle (1 at the top, a few px in).
[[nodiscard]] double level_y(const Rect& wave, double level) noexcept;
[[nodiscard]] double y_level(const Rect& wave, double y) noexcept;
// An envelope handle's centre in px: on its point, kept inside `bounds`
// horizontally (a handle at S = 0 shows whole). Drawn and grabbed there.
[[nodiscard]] std::array<int, 2> envelope_handle_centre(const Rect& wave, std::int64_t frames,
                                                       const std::array<double, 2>& point, const Rect& bounds) noexcept;

// ---------------------------------------------------------------------------
// Handles and dragging

enum class Handle : std::uint8_t { none, start, end, loop_start, loop_end, attack, decay, release };
[[nodiscard]] std::string_view handle_name(Handle handle) noexcept; // "START", "END", "LOOP START", ...

// The tab's rectangle for a handle at `frame` (S / E above the wave, L
// below), 44 px square, centred on the frame and kept inside `bounds`.
[[nodiscard]] Rect tab_rect(const WaveStripLayout& strip, std::int64_t frames, double frame, bool top,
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

// The zone with `handle` of `slot` moved to `frame` (source frames) and, for
// D and R, the sustain to `level`. S, E and L land on the sound's snap
// unless `free_snap`; S stays before E, L inside S..E and at least 64
// frames long. A, D and R are clamped to 0..30 s. The rest of the zone is
// unchanged.
[[nodiscard]] engine::SamplerZone drag_handle(const engine::SamplerZone& zone, engine::SoundSlot slot, Handle handle,
                                              double frame, double level, bool free_snap);

// ---------------------------------------------------------------------------
// Text

// "00:04.250": minutes, seconds, milliseconds.
[[nodiscard]] std::string time_text(double seconds);
// "BAR 3.2.1": bar, beat and sixteenth (1-based) of a source frame at the
// sound's tempo.
[[nodiscard]] std::string bar_position_text(const ShapeSound& sound, double frame);
// The snap box: "SNAP · BAR", "SNAP · ZERO-X", "SNAP · FREE".
[[nodiscard]] std::string snap_text(engine::TrimSnap snap, bool free_snap);

// The line under the waves. Idle: S, E, the length, the loop and the
// direction ("REV · PLAYS E -> S", "P-P · ALTERNATING", "P-P NEEDS LOOP");
// while dragging: that handle's value and how it landed.
[[nodiscard]] std::string shape_readout(const engine::SamplerZone& zone, const std::array<ShapeSound, 2>& sounds,
                                        const HandleHit& dragging, bool free_snap);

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
};
// a, ab, loop, pingpong, reverse, playheads, drag; issue #83: tape (loop,
// tape on with tape left, the filter on), struck (P-P without the loop).
// A suffix "-p<n>" shows the controls' page n (from 1): "ab-p3".
[[nodiscard]] std::optional<ShapeDemo> parse_shape_demo(std::string_view name);
// A zone with generated sounds (A: 4 bars at 120 BPM of drum-like hits and
// a tone, trimmed a little at both ends; B: a slower pad, trimmed more):
// published to the selected track by the app.
[[nodiscard]] engine::SamplerZone demo_shape_zone(const ShapeDemo& demo, double sample_rate);
// The view state's playheads for the demo (they move), on `track`.
void demo_shape_state(ViewState& state, const ShapeDemo& demo, const engine::SamplerZone& zone, std::size_t track,
                      double now_ms);

} // namespace pun::ui
