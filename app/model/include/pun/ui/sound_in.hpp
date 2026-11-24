#pragma once

// SOUND IN (issue #81; ADR 0021, 0048, 0038, 0040, 0041): how an empty
// track gets its first sound. Plain code behind the SOUND block's empty-track
// view and the bottom row's RECENT SOUNDS, unit tested without a window; the
// app's SoundInComponent and RecentSoundsComponent (app/src/ui) draw it.
//
// - SoundIn: per engine track, where its sound-in is: LISTENING, ARMED,
//   NOTHING TO KEEP, TAKE LOST, LOADING, ANALYZING... (the checklist), then
//   LOADED, then the SOUND block opens SHAPE by itself. Folded from the view
//   state (take_armed, take results, key events) and from the app's loads.
//   A load error is the red line until the next action.
// - layout_sound_in(): the block at any width (a 960 px column at 1280).
// - The text the block shows: levels in dB, the STOP tile, the status line,
//   the checklist, the root (C3 = 60, 0021).
// - RecentList: RECENT SOUNDS' rows (newest first, no cap), then OPEN
//   FILE...; scrolling by whole rows, a highlight for MIDI.
// - Sound actions: the names MIDI learn binds (sound_stop, sound_take_4,
//   recent_next...).
//
// Message thread only.

#include <pun/engine/track.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/view_state.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pun::ui {

namespace sound_in {
inline constexpr int pad = 8;
inline constexpr int gap = 8;
inline constexpr int label_h = 18;          // the controls' Title Case line (0102)
inline constexpr int control_h = 44;        // the smallest pressable size
inline constexpr int row_h = label_h + control_h;
inline constexpr int source_w = 150;
inline constexpr int monitor_w = 96;
inline constexpr int take_w = 72;           // each of 1, 2, 4, 8 BARS
inline constexpr int take_gap = 6;
inline constexpr int load_w = 120;
inline constexpr int level_min_w = 160;
inline constexpr int reason_h = 20;         // a crossed-out length's reason
inline constexpr int stop_min_h = 88;
inline constexpr int stop_max_h = 240;
inline constexpr int status_h = 30;
inline constexpr int error_h = 28;
// After the take: ANALYZING... shows at least this long (a 2 s sound is
// analysed in ~6 ms), LOADED this long, then SHAPE opens (0021).
inline constexpr double analyzing_min_ms = 300.0;
inline constexpr double loaded_hold_ms = 900.0;
// Key events that never come (none posted, or one lost): ANALYZING... ends.
inline constexpr double analyzing_timeout_ms = 15000.0;
} // namespace sound_in

// ---------------------------------------------------------------------------
// Where a track's sound-in is

enum class SoundInPhase : std::uint8_t {
    listening,       // waiting for STOP or a load
    armed,           // STOP armed: the countdown to the bar line
    nothing_to_keep, // STOP on silence: nothing kept, still listening
    take_lost,       // the take could not be copied (the red line)
    loading,         // a RECENT SOUNDS pick, a file or a drop on its way
    analyzing,       // ANALYZING...: the checklist
    loaded,          // LOADED: SHAPE opens next, by itself
};

enum class LoadOrigin : std::uint8_t { take, recent, file };

// What a load brought, for the checklist.
struct LoadInfo {
    LoadOrigin origin = LoadOrigin::file;
    std::string name;         // the entry or file name
    std::string format;       // files: "WAV", "AIFF", "FLAC"
    std::uint32_t bits = 0;   // files: the bit depth
    double seconds = 0.0;     // its length
    double bars = 0.0;        // takes: their length in bars
    bool converted = false;   // its rate was converted to the engine's
    double file_rate = 0.0;
};

struct SoundInTrack {
    SoundInPhase phase = SoundInPhase::listening;
    LoadInfo load;             // the last load (or the take: origin take, bars)
    std::string error;         // the red line (a load that failed); clears at the next action
    double since_ms = 0.0;     // when the phase began
    std::uint32_t key_at = 0;  // key events when ANALYZING... began
    std::uint32_t serial = 0;  // bumped by every load and take (a newer one makes an older load stale)
};

class SoundIn {
public:
    // Once per frame with the view state. True when a track's phase changed.
    bool update(const ViewState& state, double now_ms);

    // Any action on the block (a tap, a learned control): clears the red line
    // and NOTHING TO KEEP.
    void action(std::size_t track);
    // A load begins: LOADING. Returns its serial (load_done / load_failed
    // with an older one are stale and ignored).
    std::uint32_t load_started(std::size_t track, LoadOrigin origin, std::string name, double now_ms);
    // Published (ViewModel::publish_sound): ANALYZING... from the next key events.
    void load_done(std::size_t track, std::uint32_t serial, LoadInfo info, const ViewState& state, double now_ms);
    // Refused (the track keeps its sound): the red line.
    void load_failed(std::size_t track, std::uint32_t serial, std::string error, double now_ms);
    [[nodiscard]] bool current(std::size_t track, std::uint32_t serial) const noexcept;

    [[nodiscard]] const SoundInTrack& track(std::size_t track) const noexcept;

    // What the SOUND block shows for a track: SOUND IN on an empty track, and
    // while its new sound is loading, analysed and LOADED; else SHAPE.
    [[nodiscard]] bool shows_sound_in(const ViewState& state, std::size_t track) const noexcept;

    // Debug (--demo-sound-in): puts a track in a phase and holds it there
    // (the timed steps, ANALYZING... to LOADED to SHAPE, wait).)
    void force(std::size_t track, SoundInPhase phase, LoadInfo info, std::string error, double now_ms);

private:
    void enter(SoundInTrack& t, SoundInPhase phase, double now_ms) noexcept;

    std::array<SoundInTrack, max_tracks> tracks_{};
    std::array<std::uint32_t, max_tracks> kept_seen_{};
    std::array<std::uint32_t, max_tracks> nothing_seen_{};
    bool primed_ = false;
};

// ---------------------------------------------------------------------------
// Text

// C3 = 60 (0021, 0034): "A2", "C#3".
[[nodiscard]] std::string root_name(int note);
// "ROOT A2 +06 CT (DETECTED)", "ROOT UNKNOWN: PLAYS ON C3", "ROOT D3 -12 CT (BY HAND)".
[[nodiscard]] std::string root_text(const TrackView& track);
// A peak as the meter's numbers: "-12.3", "-INF", "+0.4" (over 0 dB).
[[nodiscard]] std::string level_db_text(float peak);
// 0..1 along the flat level bar: -60 dB to 0 dB, linear in dB.
[[nodiscard]] float level_fraction(float peak) noexcept;

// One step of the post-take checklist (0021, 0009): [X] done, [>] running, [ ] waiting.
enum class StepMark : std::uint8_t { done, running, waiting };
struct ChecklistStep {
    StepMark mark = StepMark::waiting;
    std::string text;
    friend bool operator==(const ChecklistStep&, const ChecklistStep&) = default;
};
// "[X]", "[>]", "[ ]".
[[nodiscard]] std::string_view mark_text(StepMark mark) noexcept;
[[nodiscard]] std::vector<ChecklistStep> checklist(const SoundInTrack& sound_in, const TrackView& track);

// What the block's lines say.
struct SoundInText {
    std::string stop_title;    // "STOP"
    std::string stop_line;     // "KEEP LAST 4 BARS", "STOP AGAIN: KEEP NOW"
    bool armed = false;        // the armed look (40% fill on the beat, ARMED, squares)
    int beats = 0;             // the countdown squares
    int beats_lit = 0;
    std::string status;        // LISTENING ON IN 1-2..., ANALYZING..., LOADED...
    bool status_lavender = false; // NO SIGNAL
    std::vector<ChecklistStep> steps; // while ANALYZING... / LOADED
    std::string error;         // the red line: empty for none
    friend bool operator==(const SoundInText&, const SoundInText&) = default;
};
[[nodiscard]] SoundInText sound_in_text(const SoundInTrack& sound_in, const TrackView& track,
                                        const TakeLengthView& lengths, int input_channels,
                                        std::uint32_t beats_per_bar = 4);

// ---------------------------------------------------------------------------
// Layout (in the SOUND block's coordinates)

struct SoundInLayout {
    Rect header;        // SOUND IN · 03 TRACK 03
    Rect source;        // the source tile (label line above)
    Rect monitor;
    Rect level;         // numbers and the flat bars
    std::array<Rect, 4> take{}; // 1, 2, 4, 8 BARS
    Rect load;          // LOAD (RECENT SOUNDS in CONTEXT)
    Rect reason;        // a crossed-out take length's reason
    Rect stop;          // the big STOP tile
    Rect status;        // the state line, or the checklist
    Rect error;         // the red line
    Rect hint;          // what is left: DROP A FILE HERE...
};

[[nodiscard]] SoundInLayout layout_sound_in(int width, int height) noexcept;

// ---------------------------------------------------------------------------
// RECENT SOUNDS (the bottom row's CONTEXT on an empty track, 0048)

struct RecentRow {
    std::string name;
    double bars = 0.0;
    std::string root;               // "A2", "C3", "?" (unknown)
    std::int64_t kept_at_unix_ms = 0;
    bool audio_missing = false;
};

// "JUST NOW", "12 MIN AGO", "3 H AGO", "2 D AGO", else the date "2026-11-02"
// (UTC; past two weeks).
[[nodiscard]] std::string when_text(std::int64_t kept_at_unix_ms, std::int64_t now_unix_ms);
// "4.00 BARS", "0.98 BARS".
[[nodiscard]] std::string bars_text(double bars);

namespace recent {
inline constexpr int row_h = 44;
inline constexpr int header_h = 22;
inline constexpr int pad = 6;
inline constexpr int arrows_w = 52;   // ▲ / ▼ (a page), stacked or side by side
} // namespace recent

struct RecentLayout {
    Rect header;       // RECENT SOUNDS (n); empty when there is no room
    Rect rows;         // the rows' area
    int visible = 1;   // whole rows that fit
    Rect up;           // ▲
    Rect down;         // ▼
    // The columns, in the rows' x: name, bars, root, when.
    int col_bars = 0;
    int col_root = 0;
    int col_when = 0;
};

[[nodiscard]] RecentLayout layout_recent(int width, int height) noexcept;

class RecentList {
public:
    // Newest first. Keeps the scroll and the highlight (clamped).
    void set_rows(std::vector<RecentRow> rows);
    [[nodiscard]] const std::vector<RecentRow>& rows() const noexcept { return rows_; }
    // Rows plus OPEN FILE... (the last item).
    [[nodiscard]] std::size_t count() const noexcept { return rows_.size() + 1; }
    [[nodiscard]] bool is_open_file(std::size_t item) const noexcept { return item == rows_.size(); }

    [[nodiscard]] std::size_t offset() const noexcept { return offset_; }
    // By whole rows, clamped. True when it moved.
    bool scroll(int rows, int visible) noexcept;
    void set_offset(std::size_t offset, int visible) noexcept;
    // The item in a visible slot, if any.
    [[nodiscard]] std::optional<std::size_t> item_in_slot(int slot) const noexcept;

    // The highlight (MIDI: recent_prev / recent_next; recent_load loads it).
    // Moving it brings it into view. None at first: next goes to the first.
    [[nodiscard]] std::optional<std::size_t> highlight() const noexcept { return highlight_; }
    void move_highlight(int direction, int visible) noexcept;
    void clear_highlight() noexcept { highlight_.reset(); }

    [[nodiscard]] std::uint32_t serial() const noexcept { return serial_; }

private:
    void clamp(int visible) noexcept;

    std::vector<RecentRow> rows_;
    std::size_t offset_ = 0;
    std::optional<std::size_t> highlight_;
    std::uint32_t serial_ = 0;
};

// ---------------------------------------------------------------------------
// Actions (MIDI learn and the mapping's "app" actions, as the bar's and the
// row's): everything the block offers.

enum class SoundActionKind : std::uint8_t {
    stop,        // STOP on the selected track (arm; armed: keep now)
    take_length, // 1, 2, 4 or 8 bars (n)
    source,      // the next source
    monitor,     // monitor on / off
    load,        // LOAD: RECENT SOUNDS in CONTEXT
    recent_prev, // the highlight up
    recent_next, // the highlight down
    recent_load, // load the highlighted row (OPEN FILE... on that row)
    open_file,   // OPEN FILE...
};

struct SoundAction {
    SoundActionKind kind = SoundActionKind::stop;
    int n = 0; // bars, for take_length
    friend bool operator==(const SoundAction&, const SoundAction&) = default;
};

// "sound_stop", "sound_take_4", "sound_source", "sound_monitor",
// "sound_load", "recent_prev", "recent_next", "recent_load", "recent_open_file".
[[nodiscard]] std::string sound_action_name(const SoundAction& action);
[[nodiscard]] std::optional<SoundAction> parse_sound_action(std::string_view name);

// ---------------------------------------------------------------------------
// Debug (--demo-sound-in=<phase>): the selected track as an empty track in a
// phase, with a moving input level, and RECENT SOUNDS rows. Not engine state.

struct SoundInDemo {
    SoundInPhase phase = SoundInPhase::listening;
    bool failed = false; // listening, with a load error on the red line
    bool drop = false;   // listening, a file over the block (DROP TO LOAD)
    bool no_source = false; // an empty track with no source
};
// listening, armed, nothing, lost, loading, analyzing, loaded, failed, drop, nosource.
[[nodiscard]] std::optional<SoundInDemo> parse_sound_in_demo(std::string_view name);
void demo_sound_in_state(ViewState& state, const SoundInDemo& demo, double now_ms);
void demo_sound_in(SoundIn& sound_in, std::size_t track, const SoundInDemo& demo, double now_ms);
[[nodiscard]] std::vector<RecentRow> demo_recent_rows(std::int64_t now_unix_ms);

} // namespace pun::ui
