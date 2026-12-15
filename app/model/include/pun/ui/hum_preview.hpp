// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// HUM TO CLIP's preview (issues #356, #360; ADR 0375, 0385): the plain part,
// unit tested without a window. The app's HumPanel draws it and passes the
// taps on. The CLIP BAR's HUM key (clip_hum) opens it.
//
// - HumSource: the recording to turn into notes, and where its bars are.
//   hum_source_of() makes one from a track's sound (FROM: TRACK SOUND); the
//   live HUM (SING, issue #357) fills one in for what it just recorded.
// - HumTrackSound: what FROM's TRACK SOUND has to read on the selected track.
// - HumPreview: the state. open() finds the notes once on a worker thread
//   (engine::find_hum_notes); every change of SCALE, ROOT, OCT, STRENGTH,
//   the tempo or the meter makes the clip again from them
//   (engine::hum_clip), on the message thread.
// - KEEP writes the clip on the selected track (keep_hum_clip: one undo
//   step, as SLICE TO CLIP's); AGAIN closes without writing.
// - The choices stay for the next time (hum_choices_text, a settings file).
// - The layout, the piano roll's rectangles, the words, the learn actions.
//
// Message thread, except HumFinder's job.

#include <pun/engine/clip.hpp>
#include <pun/engine/hum_to_clip.hpp>
#include <pun/engine/input_mapping.hpp>
#include <pun/engine/project_snapshot.hpp>
#include <pun/engine/sample.hpp>
#include <pun/engine/sound_shape.hpp>
#include <pun/ui/controls.hpp>
#include <pun/ui/frame_layout.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pun::ui {

class ViewModel;

// ---------------------------------------------------------------------------
// The choices

inline constexpr int hum_oct_max = 3; // OCT -3..+3

// Where the melody comes from: the panel's FROM row (ADR 0385).
enum class HumFrom : std::uint8_t {
    sing,        // the input, recorded now (issue #357, hum_sing.hpp)
    track_sound, // the recording in the selected track's sound
};

struct HumChoices {
    engine::HumScale scale = engine::HumScale::off;
    std::uint32_t root = 0; // 0 = C .. 11 = B
    int octaves = 0;
    double strength = 1.0; // 0..1
    // Issue #357: the FROM used last (the panel opens on it), SING's bars.
    HumFrom from = HumFrom::sing;
    std::uint32_t bars = 4; // 1, 2, 4 or 8
    friend bool operator==(const HumChoices&, const HumChoices&) = default;
};
// Within their ranges (a strength that isn't a number: 1).
[[nodiscard]] HumChoices tidy_hum_choices(HumChoices choices) noexcept;
// The settings file: "scale=minor\nroot=9\noct=1\nstrength=80\nfrom=sing\nbars=4\n".
// What is missing or unknown keeps its default.
[[nodiscard]] std::string hum_choices_text(const HumChoices& choices);
[[nodiscard]] HumChoices parse_hum_choices(std::string_view text);
// "C", "C#" .. "B"; "0", "+1", "-2".
[[nodiscard]] const char* hum_root_name(std::uint32_t root) noexcept;
[[nodiscard]] std::string hum_oct_text(int octaves);
// STRENGTH, the slider: 0..100 %, its default 100 % (HumChoices::strength x 100).
[[nodiscard]] ValueSpec hum_strength_spec();

// ---------------------------------------------------------------------------
// What is turned into notes

struct HumSource {
    HumFrom from = HumFrom::track_sound;
    std::shared_ptr<const engine::Sample> sound;
    std::int64_t start = 0; // the frames looked at
    std::int64_t end = 0;
    std::string name; // the new clip's (a free one is made from it); empty: the store's CLIP_012
    // Where bar 1 falls, seconds after `start` as heard (negative: before it).
    double bar_one_seconds = 0.0;
    double tempo_bpm = 0.0; // the recording's own tempo; 0: the set's, followed while the preview is open
    double beats = 0.0;     // its length from bar 1 (the clip: the set's whole bars that hold it); 0: the bars that hold the notes
    // How the sound plays, when not as recorded (its speed or stretch): the
    // notes are put where, and as high as, they are heard.
    std::optional<engine::ShapeReadout> heard;
};

// A track's sound (A or B) as a source, over its loop (LOOP on) or S..E:
//   - bar 1: the loop's start, or S. A take of whole bars (1, 2, 4 or 8, at
//     SPEED x1) keeps its own bar lines when S has moved off them;
//   - the tempo: BARS' own, a whole-bar take's own, else the set's;
//   - the length: in bars for BARS and whole-bar takes, else the bars the
//     notes fill.
// `source` is none when there is nothing to find notes in; `reason` then
// says so in plain words.
struct HumSourceOf {
    std::optional<HumSource> source;
    std::string reason;
};
[[nodiscard]] HumSourceOf hum_source_of(const engine::SamplerZone& zone, engine::SoundSlot slot, std::string name);

// The selected track as TRACK SOUND finds it now.
struct HumTrackSound {
    std::size_t track = 0; // the engine's
    std::string label;     // as the TRACKS row shows it: "T01 LEAD"
    HumSourceOf from;
};

// The notes as the sound plays them (HumSource::heard): times through its
// speed or stretch, pitches with a tape-style speed's shift.
[[nodiscard]] engine::HumTake hum_take_heard(engine::HumTake take, const HumSource& source);

// The clip's name: `name`, or with the first free number from 2 when a clip
// of the set has it ("VOX", "VOX 2"; ADR 0362).
[[nodiscard]] std::string free_clip_name(const std::string& name, const std::vector<std::string>& taken);

// ---------------------------------------------------------------------------
// The analysis

// One at a time, on a thread of its own. cancel() never waits: the result of
// a cancelled one is dropped, and a source started meanwhile runs after it.
class HumFinder {
public:
    HumFinder() = default;
    ~HumFinder(); // waits for the one running (a hundredth of its sound's length)
    HumFinder(const HumFinder&) = delete;
    HumFinder& operator=(const HumFinder&) = delete;

    void start(HumSource source);
    void cancel() noexcept;
    // Waiting for a result (a cancelled one isn't).
    [[nodiscard]] bool busy() const noexcept { return wanted_; }
    // A thread runs (or its result waits for poll), wanted or not.
    [[nodiscard]] bool running() const noexcept { return future_.valid(); }
    // The result once it is ready, else none. Never waits.
    [[nodiscard]] std::optional<engine::HumTake> poll();
    // Tests: waits up to `timeout` for the thread; true when none runs or it is done.
    bool wait(std::chrono::milliseconds timeout) const;

private:
    void run(HumSource source);
    std::future<engine::HumTake> future_;
    std::optional<HumSource> next_; // after the cancelled one
    bool wanted_ = false;
    bool stale_ = false; // the one running was cancelled
};

// ---------------------------------------------------------------------------
// The preview

enum class HumPhase : std::uint8_t {
    closed,
    sing,     // open on SING: nothing recorded yet, or recording (the caller's HumSinger)
    nothing,  // open with nothing to read: the track has no recording (reason())
    finding,  // the worker runs
    notes,    // a clip to keep
    no_notes, // nothing sung was found (or nothing inside the clip's bars)
};

class HumPreview {
public:
    // Opens on `source` (replacing what is open) and starts the analysis.
    void open(HumSource source, double set_tempo_bpm, std::uint32_t beats_per_bar);
    // TRACK SOUND: opens on the track's recording, or (it has none) with
    // nothing to read and the reason.
    void open_track(HumTrackSound sound, double set_tempo_bpm, std::uint32_t beats_per_bar);
    // SING (issue #357): opens without notes; open() follows with the recording.
    void open_sing(double set_tempo_bpm, std::uint32_t beats_per_bar);
    // With `selected` the track selected now, whether the open preview should
    // read it without being asked. What was found stays when another track is
    // selected (that track is KEEP's destination); only with nothing to lose
    // it follows: nothing to read (also when this track got a sound), or no
    // notes found and another track selected.
    [[nodiscard]] bool follows(const HumTrackSound& selected) const;
    // Once per frame: the analysis' result, the set's tempo and meter. True
    // when what shows changed.
    bool update(double set_tempo_bpm, std::uint32_t beats_per_bar);
    // AGAIN, Esc, another set: nothing is written. Never waits for the worker.
    void close() noexcept;

    [[nodiscard]] HumPhase phase() const noexcept { return phase_; }
    [[nodiscard]] bool is_open() const noexcept { return phase_ != HumPhase::closed; }
    [[nodiscard]] bool can_keep() const noexcept { return phase_ == HumPhase::notes; }
    [[nodiscard]] const HumSource& source() const noexcept { return source_; }
    // With nothing to read: why, in plain words.
    [[nodiscard]] const std::string& reason() const noexcept { return reason_; }
    // The track TRACK SOUND read (or found nothing on), and its label then.
    [[nodiscard]] std::optional<std::size_t> read_track() const noexcept { return read_track_; }
    [[nodiscard]] const std::string& read_label() const noexcept { return read_label_; }
    // As heard, unsnapped.
    [[nodiscard]] const engine::HumTake& take() const noexcept { return take_; }
    // What KEEP writes (its name the source's).
    [[nodiscard]] const engine::ClipContents& clip() const noexcept { return clip_; }
    // What the clip was made with.
    [[nodiscard]] const engine::HumClipSettings& settings() const noexcept { return settings_; }

    [[nodiscard]] const HumChoices& choices() const noexcept { return choices_; }
    // The clip again from the notes found, without a new analysis. False: the same.
    bool set_choices(const HumChoices& choices);

    // Analyses finished so far (tests).
    [[nodiscard]] std::size_t analyses() const noexcept { return analyses_; }
    [[nodiscard]] const HumFinder& finder() const noexcept { return finder_; }

private:
    void make_clip();
    HumPhase phase_ = HumPhase::closed;
    HumSource source_;
    std::string reason_;
    std::optional<std::size_t> read_track_;
    std::string read_label_;
    engine::HumTake take_;
    engine::ClipContents clip_;
    engine::HumClipSettings settings_;
    HumChoices choices_;
    double set_tempo_ = 120.0;
    std::uint32_t meter_ = engine::clip_beats_per_bar;
    std::size_t analyses_ = 0;
    HumFinder finder_;
};

// KEEP: the clip on the selected track as one edit (ViewModel::
// add_clip_as_edit), under a free name; the preview closes. Its id, or
// no_clip (no notes, or refused: the preview stays open).
engine::ClipId keep_hum_clip(ViewModel& model, HumPreview& preview);

// ---------------------------------------------------------------------------
// The words

// "8 NOTES · 2 BARS" ("1 NOTE", "1 BAR"), "FINDING THE NOTES...", "NO NOTES
// FOUND", "NOTHING TO READ".
[[nodiscard]] std::string hum_status_text(const HumPreview& preview);
// Under NO NOTES FOUND: what to try; under NOTHING TO READ: why, and what to
// do. Two lines (empty otherwise).
[[nodiscard]] std::array<std::string, 2> hum_hint(const HumPreview& preview);
// Beside TRACK SOUND, while another track than the one read is selected:
// "T02 BASS IS SELECTED: TAP TRACK SOUND TO READ IT", or why it can't be read.
[[nodiscard]] std::string hum_from_note(const HumPreview& preview, const HumTrackSound& selected);
// The message slot: "HUM TO CLIP: 8 NOTES · 2 BARS".
[[nodiscard]] std::string hum_kept_text(const engine::ClipContents& clip, std::uint32_t beats_per_bar);

// ---------------------------------------------------------------------------
// Layout

namespace hum_panel {
inline constexpr int pad = 10;
inline constexpr int header_h = 32;
inline constexpr int gap = 6;
inline constexpr int line_h = 44; // FROM's, SCALE's and ROOT's rows
inline constexpr int last_h = 60; // OCT, STRENGTH, AGAIN, KEEP
inline constexpr int label_w = 64; // "From", "Scale", "Root", "Oct"
inline constexpr int sing_w = 130;
inline constexpr int sing_bars_w = 48; // 1, 2, 4, 8
inline constexpr int track_sound_w = 220;
inline constexpr int settings_w = 220;
inline constexpr int oct_button_w = 52;
inline constexpr int oct_value_w = 56;
inline constexpr int again_w = 150;
inline constexpr int keep_w = 190;
inline constexpr int keys_w = 40; // the roll's note names
inline constexpr int min_h = 410; // what it takes at least, over the bottom row if need be
} // namespace hum_panel

// In the frame: under the TRACKS row (the destination stays in view, as do
// the transport and PANIC above it) down to the bottom row, over it only
// when less than min_h is left; as wide as the column.
[[nodiscard]] Rect hum_panel_bounds(const FrameLayout& frame, int height) noexcept;

struct HumPanelLayout {
    Rect title;
    Rect status; // the number of notes and bars, at the right
    // FROM (ADR 0385). SING and its bar count only with `sing`, else empty:
    // TRACK SOUND starts the row then.
    Rect from_label;
    Rect sing;
    std::array<Rect, 4> sing_bars{}; // 1, 2, 4, 8
    Rect track_sound;
    Rect from_note; // the rest of the row: hum_from_note
    Rect keys;   // the roll's note names
    Rect roll;
    Rect settings; // AUDIO SETTINGS, at the roll's bottom, while SING has no input
    Rect scale_label;
    std::array<Rect, engine::hum_scale_count> scales{};
    Rect root_label;
    std::array<Rect, 12> roots{};
    Rect oct_label, oct_down, oct_value, oct_up;
    Rect strength; // a horizontal slider, its label line inside
    Rect again, keep;
};
// In the panel's own coordinates. `sing`: with SING in the FROM row (the
// panel has it).
[[nodiscard]] HumPanelLayout layout_hum_panel(int width, int height, bool sing = false) noexcept;

// The roll over the clip's bars: a row per semitone, at least an octave.
struct HumRoll {
    struct Row {
        int note = 60;
        Rect r;
        bool in_scale = true; // SCALE's notes (all with OFF)
        bool root = false;    // SCALE's root
        bool named = false;   // its name fits in the keys
    };
    struct Line {
        int x = 0;
        bool bar = false; // else a beat
    };
    struct Note {
        Rect r;
        int note = 60;
    };
    std::vector<Row> rows; // high to low
    std::vector<Line> lines;
    std::vector<Note> sung;  // as sung: its own pitch (between the rows) and time, OCT on
    std::vector<Note> notes; // the clip's
};
[[nodiscard]] HumRoll hum_roll(const HumPreview& preview, const Rect& roll);

// ---------------------------------------------------------------------------
// MIDI learn: hum_scale, hum_root, hum_oct, hum_strength follow a CC
// (value actions); hum_keep, hum_again, hum_track_sound, hum_sing and
// hum_bars_1 / 2 / 4 / 8 are presses. The key that opens the panel is the CLIP
// BAR's (clip_hum); hum_sing opens it too.

enum class HumCtl : std::uint8_t {
    scale,
    root,
    oct,
    strength,
    keep,
    again,
    track_sound,
    sing,
    bars_1,
    bars_2,
    bars_4,
    bars_8,
    count
};
inline constexpr std::size_t hum_ctl_count = static_cast<std::size_t>(HumCtl::count);
// SING's bar count behind a control (0: not one).
[[nodiscard]] std::uint32_t hum_ctl_bars(HumCtl ctl) noexcept;
[[nodiscard]] std::string_view hum_action_name(HumCtl ctl) noexcept;
[[nodiscard]] std::optional<HumCtl> parse_hum_action(std::string_view name) noexcept;
[[nodiscard]] bool is_hum_value_action(std::string_view name) noexcept;
// `choices` with the control at 0..1 of its range.
[[nodiscard]] HumChoices with_hum_value(HumChoices choices, HumCtl ctl, float normal) noexcept;
// ADR 0385: drops a mapping's bindings to TO CLIP's old place in SHAPE
// ("shape_hum_to_clip", gone). Returns how many went.
std::size_t drop_hum_to_clip_actions(engine::Mapping& mapping);
// The part of the panel a learn tap at (x, y) picks.
[[nodiscard]] std::optional<HumCtl> hum_ctl_at(const HumPanelLayout& layout, int x, int y) noexcept;
// What a learned control's frame and tag go around.
[[nodiscard]] Rect hum_ctl_rect(const HumPanelLayout& layout, HumCtl ctl) noexcept;

// ---------------------------------------------------------------------------
// The demo (--demo-hum=notes|minor|none|finding): a made-up melody, "sung".
// --demo-hum=track: the HUM key on the selected track's own sound. SING (issue
// #357): sing (on the input there is), ready, waiting, recording.

struct HumDemo {
    enum class State : std::uint8_t { notes, minor, none, finding, track, sing, ready, waiting, recording };
    State state = State::notes;
};
[[nodiscard]] std::optional<HumDemo> parse_hum_demo(std::string_view name) noexcept;
[[nodiscard]] HumSource demo_hum_source(const HumDemo& demo);
[[nodiscard]] HumChoices demo_hum_choices(const HumDemo& demo) noexcept;

} // namespace pun::ui
