// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// SOUND IN (issue #81; ADR 0021, 0048, 0038, 0040, 0041): how an empty
// track gets its first sound. Plain code behind the SOUND block's empty-track
// view and the bottom row's RECENT SOUNDS, unit tested without a window; the
// app's SoundInComponent and RecentSoundsComponent (app/src/ui) draw it.
//
// - SoundIn: per engine track, where its sound-in is: LISTENING, RECORDING
//   (REC), ARMED (a KEEP), NOTHING TO KEEP, TAKE LOST, LOADING, ANALYZING...
//   (the checklist), then LOADED, then the SOUND block opens SHAPE by
//   itself. Folded from the view state (take_recording, take_armed, take
//   results, key events) and from the app's loads. A load error is the red
//   line until the next action.
// - layout_sound_in(): the block at any width (a 960 px column at 1280).
// - The text the block shows: levels in dB, the REC tile (elapsed and time
//   left, ADR 0121), the KEEP 1 / 2 / 4 BARS tiles, the status line, the
//   checklist, the root (C3 = 60, 0021).
// - RecentList: RECENT SOUNDS' rows (newest first, no cap), then OPEN
//   FILE...; scrolling by whole rows, a highlight for MIDI.
// - Sound actions: the names MIDI learn binds (sound_rec, sound_keep_4,
//   recent_next...); old mapping files' STOP actions are migrated.
//
// Message thread only.

#include <pun/engine/input_mapping.hpp>
#include <pun/engine/sound_shape.hpp>
#include <pun/engine/track.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_state.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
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
inline constexpr int load_w = 120;
inline constexpr int osc_w = 96;            // OSC, left of LOAD (issue #169)
inline constexpr int speech_w = 96;         // SPEECH, left of OSC (issue #353)
inline constexpr int sounds_w = 112;        // SOUNDS..., left of OSC (issue #182)
inline constexpr int level_min_w = 160;
inline constexpr int reason_h = 20;         // a crossed-out KEEP's reason
// Issue #98 (ADR 0121): REC and the three KEEP tiles share the big row.
inline constexpr int rec_min_h = 88;
inline constexpr int rec_max_h = 240;
inline constexpr int keep_min_w = 104;      // each of KEEP 1 / 2 / 4 BARS
inline constexpr int keep_max_w = 180;
inline constexpr int keep_gap = 8;
inline constexpr std::array<std::uint32_t, 3> keep_bars{1, 2, 4};
// REC's last seconds before the cap: the time left is marked.
inline constexpr double near_cap_seconds = 5.0;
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
    listening,       // waiting for REC, a KEEP or a load
    armed,           // a KEEP armed: the countdown to the bar line
    nothing_to_keep, // a take of silence: nothing kept, still listening
    take_lost,       // the take could not be copied (the red line)
    loading,         // a RECENT SOUNDS pick, a file or a drop on its way
    analyzing,       // ANALYZING...: the checklist
    loaded,          // LOADED: SHAPE opens next, by itself
    recording,       // REC running (issue #98): the next REC stops and keeps it
};

enum class LoadOrigin : std::uint8_t { take, recent, file };

// What a load brought, for the checklist.
struct LoadInfo {
    LoadOrigin origin = LoadOrigin::file;
    std::string name;         // the entry or file name
    std::string format;       // files: "WAV", "AIFF", "FLAC"
    std::uint32_t bits = 0;   // files: the bit depth
    double seconds = 0.0;     // its length
    double bars = 0.0;        // takes: their length in bars (0: a REC take, `seconds` long)
    bool capped = false;      // a REC take the 30 s limit stopped
    bool converted = false;   // its rate was converted to the engine's
    double file_rate = 0.0;
    // How it was shaped (the checklist's SHAPED line): takes SPEED 1x (ADR
    // 0148), files the same (0149), a RECENT SOUNDS pick as it comes back.
    engine::TimeMode mode = engine::TimeMode::speed;
    double speed = 1.0;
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
    // Issue #169: OSC made A an oscillator (no analysis, no LOADED): a load
    // still on its way is stale, the red line clears; SHAPE shows next.
    void osc_made(std::size_t track, double now_ms);

    [[nodiscard]] const SoundInTrack& track(std::size_t track) const noexcept;

    // What the SOUND block shows for a track: SOUND IN on an empty track, and
    // while its new sound is loading, analysed and LOADED; else SHAPE.
    [[nodiscard]] bool shows_sound_in(const ViewState& state, std::size_t track) const noexcept;

    // Issue #102: messages for the top bar's slot since the last call (a
    // take that kept nothing on a track with a sound, where SHAPE shows: a
    // failure). Issue #295 (ADR 0337): a kept take with a silent side, set
    // to the other ("ONE SIDE SILENT: PLAYING L ON BOTH"): info.
    struct Message {
        std::string text;
        MessageKind kind = MessageKind::failure;
        friend bool operator==(const Message&, const Message&) = default;
    };
    [[nodiscard]] std::vector<Message> take_messages() { return std::exchange(messages_, {}); }

    // Debug (--demo-sound-in): puts a track in a phase and holds it there
    // (the timed steps, ANALYZING... to LOADED to SHAPE, wait).)
    void force(std::size_t track, SoundInPhase phase, LoadInfo info, std::string error, double now_ms);

private:
    void enter(SoundInTrack& t, SoundInPhase phase, double now_ms) noexcept;

    std::array<SoundInTrack, max_tracks> tracks_{};
    std::array<std::uint32_t, max_tracks> kept_seen_{};
    std::array<std::uint32_t, max_tracks> nothing_seen_{};
    std::vector<Message> messages_;
    bool primed_ = false;
};

// Issue #102 (ADR 0127): a REC / KEEP from SHAPE that kept nothing, for the
// message slot: "NOTHING TO KEEP: NO SOURCE" (the track listens to nothing)
// or "NOTHING TO KEEP: SILENCE".
[[nodiscard]] std::string shape_nothing_to_keep_text(const TrackView& track);
// Issue #295 (ADR 0337): a kept take's CHANNELS (the take event's: 1 L,
// 2 R) for the message slot: "ONE SIDE SILENT: PLAYING L ON BOTH" (or R);
// empty for STEREO (0) and anything else.
[[nodiscard]] std::string one_side_silent_text(std::uint8_t channels);

// ---------------------------------------------------------------------------
// Text

// Roots are named with note_name (C3 = 60, 0021, 0034; issue #94).
// "ROOT A2 +06 CT (DETECTED)", "ROOT UNKNOWN: C3 = ORIGINAL PITCH", "ROOT D3 -12 CT (BY HAND)".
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

// One KEEP N BARS tile (issue #98, ADR 0121).
struct KeepTileText {
    std::uint32_t bars = 4;
    std::string label;         // "1 BAR", "2 BARS", "4 BARS"
    bool fits = true;          // else crossed out, with its reason (it does nothing)
    bool armed = false;        // this one is armed: 40% fill on the beat, ARMED, the squares
    friend bool operator==(const KeepTileText&, const KeepTileText&) = default;
};

// What the block's lines say.
struct SoundInText {
    // REC (issue #98): a tap starts, a tap stops and keeps; free length.
    bool recording = false;
    std::string rec_title;     // "REC"
    std::string rec_line;      // "TAP: START. AGAIN: KEEP IT", "TAP: STOP AND KEEP", "STOPS AT 30 S"
    std::string rec_elapsed;   // recording: "7.4 S"
    std::string rec_left;      // recording: "22.6 S LEFT"
    float rec_fraction = 0.0f; // recording: elapsed / the 30 s cap
    bool near_cap = false;     // recording, the last near_cap_seconds
    // KEEP 1 / 2 / 4 BARS.
    std::array<KeepTileText, 3> keep{};
    std::string keep_reason;   // why a KEEP is crossed out, e.g. "4 BARS = 32.00 S > 30.00 S BUFFER"
    bool armed = false;        // a KEEP armed (the countdown)
    int beats = 0;             // the countdown squares
    int beats_lit = 0;
    std::string status;        // LISTENING ON IN 1-2..., RECORDING..., ANALYZING..., LOADED...
    bool status_lavender = false; // NO SIGNAL
    std::vector<ChecklistStep> steps; // while ANALYZING... / LOADED
    std::string error;         // the red line: empty for none
    friend bool operator==(const SoundInText&, const SoundInText&) = default;
};
// `rec_elapsed_s`: how long the track's REC take has run (take_rec_elapsed).
[[nodiscard]] SoundInText sound_in_text(const SoundInTrack& sound_in, const TrackView& track,
                                        const TakeLengthView& lengths, int input_channels,
                                        std::uint32_t beats_per_bar = 4, double rec_elapsed_s = 0.0);
// Issue #274 (Android): without the input permission the device has no
// inputs. A track on an input then says so: the status NO INPUT and the red
// line why (nothing else changes: the input is silent).
inline constexpr std::string_view input_refused_status = "NO INPUT: THE MICROPHONE ISN'T ALLOWED";
inline constexpr std::string_view input_refused_text = "ALLOW THE MICROPHONE IN ANDROID'S SETTINGS, APPS, PUN.KTU.RED/3";
void note_input_refused(SoundInText& text, const engine::TrackSource& source, bool refused);
// A REC take's elapsed seconds on `track` (0 when none runs): from its start
// to the engine's latest sample time, at most the take limit.
[[nodiscard]] double take_rec_elapsed(const ViewState& state, std::size_t track) noexcept;
// "7.4 S", "22.6 S LEFT" (tenths, rounded down; the time left rounded up).
[[nodiscard]] std::string rec_elapsed_text(double seconds);
[[nodiscard]] std::string rec_left_text(double seconds);

// ---------------------------------------------------------------------------
// Layout (in the SOUND block's coordinates)

struct SoundInLayout {
    Rect header;        // SOUND IN · 03 TRACK 03
    Rect source;        // the source tile (label line above)
    Rect monitor;
    Rect level;         // numbers and the flat bars
    Rect load;          // LOAD (RECENT SOUNDS in CONTEXT)
    Rect osc;           // OSC, left of LOAD (issue #169)
    Rect speech;        // SPEECH, left of OSC (issue #353)
    Rect sounds;        // SOUNDS..., left of OSC (issue #182)
    Rect rec;           // the big REC tile (issue #98)
    std::array<Rect, 3> keep{}; // KEEP 1 / 2 / 4 BARS, right of REC, as tall
    Rect reason;        // under the KEEP tiles: a crossed-out KEEP's reason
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
inline constexpr int hum_w = 92;      // HUM, right of them (issue #357)
} // namespace recent

struct RecentLayout {
    Rect header;       // RECENT SOUNDS (n); empty when there is no room
    Rect rows;         // the rows' area
    int visible = 1;   // whole rows that fit
    Rect up;           // ▲
    Rect down;         // ▼
    Rect hum;          // HUM: this track has no CLIP BAR yet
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
    rec,         // REC on the selected track (start; recording: stop and keep)
    keep,        // KEEP n BARS (1, 2 or 4: arm; armed: keep now)
    source,      // the next source
    monitor,     // monitor on / off
    load,        // LOAD: RECENT SOUNDS in CONTEXT
    recent_prev, // the highlight up
    recent_next, // the highlight down
    recent_load, // load the highlighted row (OPEN FILE... on that row)
    open_file,   // OPEN FILE...
    osc,         // OSC (issue #169, ADR 0191): A becomes an oscillator at once
    speech,      // SPEECH (issue #353): A becomes SPEECH at once, its words typed in SHAPE
    // Issue #182 (ADR 0208): SOUNDS... opens the factory sounds picker; its
    // ◀ ▶ step through the shown family (closed: they open it and step).
    sounds,
    sounds_prev,
    sounds_next,
    // Issue #195 (ADR 0223): the picker's MINE tab (closed: opens it there).
    sounds_mine,
    // Issue #199 (ADR 0223): the picker's IMPORT... (closed: opens it, then the chooser).
    sounds_import,
    // Issue #245 (ADR 0288): the picker's INSTRUMENTS tab, and its INSTALL
    // PACK... (closed: opens it there, then the chooser).
    sounds_instruments,
    sounds_install_pack,
    // Issue #394 (ADR 0416): GET VOICES..., beside INSTALL PACK... (opens the
    // list of VOICES packs to download; the picker needn't be open).
    sounds_get_voices,
    // Issue #253 (ADR 0297): a pack's own tab (closed: opens the picker
    // there), the pack by its key (ui::pack_tab_key: "lo-fi").
    sounds_pack,
};

struct SoundAction {
    SoundActionKind kind = SoundActionKind::rec;
    int n = 0; // bars, for keep
    std::string pack; // the pack's key, for sounds_pack
    friend bool operator==(const SoundAction&, const SoundAction&) = default;
};

// "sound_rec", "sound_keep_1", "sound_keep_2", "sound_keep_4", "sound_source",
// "sound_monitor", "sound_load", "recent_prev", "recent_next", "recent_load",
// "recent_open_file", "sound_osc" (issue #169), "sound_sounds", "sound_sounds_prev",
// "sound_sounds_next" (issue #182), "sound_sounds_mine" (issue #195), "sound_sounds_import" (issue #199),
// "sound_sounds_instruments", "sound_sounds_install_pack" (issue #245), "sound_sounds_get_voices" (issue #394),
// "sound_sounds_pack_<key>" (issue #253: "sound_sounds_pack_lo-fi"; no key: none). The STOP actions before issue #98 still parse:
// "sound_stop" as KEEP 4 (STOP's default length), "sound_take_1/2/4" as
// KEEP 1 / 2 / 4 (the length is the tile now); "sound_take_8" is gone.
[[nodiscard]] std::string sound_action_name(const SoundAction& action);
[[nodiscard]] std::optional<SoundAction> parse_sound_action(std::string_view name);

// Issue #98: renames the STOP actions of a mapping made before ADR 0121 to
// the actions that do the same now: sound_stop -> sound_keep_4,
// sound_take_N -> sound_keep_N (sound_take_8's binding is dropped: there is
// no 8 bars tile), shape_stop_into_b -> shape_keep_into_b_4. Returns how
// many bindings changed (0: the mapping is as it was).
std::size_t migrate_take_actions(engine::Mapping& mapping);

// ---------------------------------------------------------------------------
// Debug (--demo-sound-in=<phase>): the selected track as an empty track in a
// phase, with a moving input level, and RECENT SOUNDS rows. Not engine state.

struct SoundInDemo {
    SoundInPhase phase = SoundInPhase::listening;
    bool failed = false; // listening, with a load error on the red line
    bool drop = false;   // listening, a file over the block (DROP TO LOAD)
    bool no_source = false; // an empty track with no source
    bool near_cap = false;  // recording, in its last seconds (issue #98)
    bool rec_kept = false;  // analyzing a REC take (issue #98)
};
// listening, recording, nearcap, armed (KEEP 2 armed), nothing, lost,
// loading, analyzing, analyzingrec, loaded, failed, drop, nosource.
[[nodiscard]] std::optional<SoundInDemo> parse_sound_in_demo(std::string_view name);
void demo_sound_in_state(ViewState& state, const SoundInDemo& demo, double now_ms);
void demo_sound_in(SoundIn& sound_in, std::size_t track, const SoundInDemo& demo, double now_ms);
[[nodiscard]] std::vector<RecentRow> demo_recent_rows(std::int64_t now_unix_ms);

} // namespace pun::ui
