// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The TOP BAR's logic (issue #79; ADR 0070, 0071, 0021, 0061, 0094, 0020):
// plain code behind the bar, unit tested without a window. The app's
// TopBarComponent (app/src/ui) draws it and wires it to the view model.
//
// - Tempo: nudge (-/+, Shift for 0.10), typing (a capture that takes the
//   keys only while typing) and TAP (the average of the last taps).
// - KEYS readout (0071): what the instrument is receiving now, from the
//   input mapper (computer keys filled, MIDI outlined), the octave and the
//   velocity.
// - The message slot: one line, the newest wins, cleared by the next
//   action or a tap.
// - MIDI learn on the bar's parts: app actions (engine ActionType::app),
//   their tags, and learning a binding into a mapping.
// - The bar's layout at any width (classes at 1280, 1366, 1920, 2560; fluid
//   above, no cap: the message slot takes the extra width, #90) and in
//   full-screen visuals: 44 px parts in a 48 px bar.
//
// Message thread only.

#include <pun/engine/clip.hpp>
#include <pun/engine/control_event.hpp>
#include <pun/engine/input_mapping.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/note_name.hpp>
#include <pun/ui/view_state.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pun::ui {

// ---------------------------------------------------------------------------
// Tempo (0061, 0070): 20.00-300.00 BPM, two decimals.

inline constexpr double tempo_min = 20.0;
inline constexpr double tempo_max = 300.0;
inline constexpr double tempo_step = 1.0;      // - / +
inline constexpr double tempo_fine_step = 0.1; // Shift with - / +

// Clamped to the range and rounded to 0.01.
[[nodiscard]] double clamp_tempo(double bpm) noexcept;
// One step down (direction < 0) or up, fine with Shift.
[[nodiscard]] double nudge_tempo(double bpm, int direction, bool fine) noexcept;

// The tempo keys (issue #373): - (or _) steps down, = or + up; Shift makes
// it the fine step, except where Shift only types the + (Shift+= on a US
// layout): a typed "+" is the 1.00 step, as "-" is. `key` is the key's own
// character (the unshifted one where the platform says it, '=' for Shift+=
// on Windows), `typed` the character it typed (0 for none); `numpad` for the
// keypad's - and +, which need no Shift (`key` '-' or '+'), so Shift there
// is the fine step. Nothing for other keys.
struct TempoKey {
    int direction = 0; // -1 or +1
    bool fine = false;
};
[[nodiscard]] std::optional<TempoKey> tempo_key(char32_t key, char32_t typed, bool shift, bool numpad) noexcept;

// A tempo in as few digits as it needs: "140", "128.5", "123.45".
[[nodiscard]] std::string tempo_text(double bpm);

// The tempo tile (issue #340, ADR 0394): the value is always the tempo now;
// the small line over it says what it is.
enum class TempoTile : std::uint8_t {
    own,     // "BPM": the set's own tempo (with "INT" while SYNC is folded into it)
    pending, // "ON NEXT BEAT": set by hand, waiting for the beat
    ramp,    // "TO 140" and a slope up or down: a scene's RAMP is moving it there
    scene,   // "SET'S 120": a scene's TEMPO plays; what a save keeps is the set's
};
struct TempoLook {
    TempoTile kind = TempoTile::own;
    std::string label;
    std::string value; // "132.50"
    bool rising = false; // ramp: up (else down)
    friend bool operator==(const TempoLook&, const TempoLook&) = default;
};
[[nodiscard]] TempoLook tempo_look(const TransportView& transport, bool sync_folded);

// Typing a tempo: begin() shows the current value; the first key replaces
// it. Digits and one '.', at most three digits before it and two after.
// commit() (Enter) gives the typed tempo, clamped to the range, or nothing
// when nothing usable was typed; cancel() (Esc) drops it. Either ends it.
class TempoTyping {
public:
    void begin(double current);
    // False when the key is refused (not a digit or '.', or too long).
    bool key(char c);
    void backspace();
    [[nodiscard]] std::optional<double> commit();
    void cancel() noexcept;

    [[nodiscard]] bool active() const noexcept { return active_; }
    [[nodiscard]] bool fresh() const noexcept { return fresh_; } // no key typed yet
    // What the field shows: the typed text, or the old value while fresh.
    [[nodiscard]] const std::string& text() const noexcept { return text_; }

private:
    bool active_ = false;
    bool fresh_ = false;
    std::string text_;
};

// TAP (\): the tempo from the average interval of the last taps (up to
// max_intervals). A pause longer than reset_ms (a beat at 20 BPM is 3 s)
// starts over. The second tap gives the first tempo.
class TapTempo {
public:
    static constexpr double reset_ms = 3100.0;
    static constexpr std::size_t max_intervals = 4;

    std::optional<double> tap(double now_ms) noexcept;
    void reset() noexcept { count_ = 0; }
    [[nodiscard]] std::size_t taps() const noexcept { return count_; }

private:
    std::array<double, max_intervals + 1> times_{};
    std::size_t count_ = 0;
};

// ---------------------------------------------------------------------------
// Position readout (0070, 0125): the bar.beat number is the song (transport)
// position, not the always-running grid's. It counts from 001.1 on PLAY,
// STOP holds it, and it is 001.1 while armed and before the first PLAY. The
// beat squares beside it keep following the grid.

struct SongPosition {
    std::uint32_t bar = 0;  // 0-based (shown + 1)
    std::uint32_t beat = 0; // 0-based within the bar (shown + 1)
    friend bool operator==(const SongPosition&, const SongPosition&) = default;
};

[[nodiscard]] SongPosition song_position(const TransportView& transport) noexcept;

// While it plays, the position at the next beat (its readout is made ahead,
// issue #150); otherwise none.
[[nodiscard]] std::optional<SongPosition> song_position_next(const TransportView& transport) noexcept;

// ---------------------------------------------------------------------------
// The meter tile (ADR 0323): the set's meter beside the tempo, "4/4" or
// "3/4"; a tap switches it from the grid's next bar line. Until the bar line
// the new one shows pending, "→3/4" (UTF-8).

[[nodiscard]] std::string meter_text(std::uint32_t beats_per_bar);
[[nodiscard]] std::string meter_tile_text(const TransportView& transport);
// What a tap asks for: the other meter than the one asked for last.
[[nodiscard]] constexpr std::uint32_t switched_meter(std::uint32_t asked) noexcept
{
    return asked == 3 ? 4u : 3u;
}

// ---------------------------------------------------------------------------
// The Q tile (ADR 0404, issue #371): the set's launch quantize beside the
// meter, Q over BAR, BEAT or NOW; a tap cycles BAR -> BEAT -> NOW -> BAR.

[[nodiscard]] std::string_view launch_q_text(engine::LaunchQuantize q) noexcept; // project reads as BAR
[[nodiscard]] engine::LaunchQuantize next_launch_q(engine::LaunchQuantize q) noexcept;

// ---------------------------------------------------------------------------
// KEYS readout (0071)

struct KeyChip {
    std::uint8_t note = 60;
    bool computer = true; // computer keys: filled; MIDI: outlined
    friend bool operator==(const KeyChip&, const KeyChip&) = default;
};

struct KeysView {
    std::vector<KeyChip> chips; // sorted by note; a note held by both shows once, filled
    int octave = 0;             // the computer keys' octave shift
    int velocity = 0;           // the last note's, 1-127 (0: nothing played yet)
    friend bool operator==(const KeysView&, const KeysView&) = default;
};

// From the input mapper: the notes held now (before MIDI FX), the octave,
// the last velocity. Computer keys are the controls named `key:...`.
[[nodiscard]] KeysView keys_view(const engine::InputMapper& mapper);

// Chips are named with note_name (C3 = 60, issue #94).

// ---------------------------------------------------------------------------
// The message slot (0070): one line, the newest wins. A red square means
// failure, a lavender one information. Cleared by the next action or a tap.

enum class MessageKind : std::uint8_t { info, failure };

class MessageSlot {
public:
    void post(std::string text, MessageKind kind);
    // Any action on the bar (call before acting, so a message the action
    // posts stays).
    void action() noexcept { clear(); }
    void tap() noexcept { clear(); }
    void clear() noexcept;

    [[nodiscard]] bool shown() const noexcept { return !text_.empty(); }
    [[nodiscard]] const std::string& text() const noexcept { return text_; }
    [[nodiscard]] MessageKind kind() const noexcept { return kind_; }
    // Changes with every post and clear (for repainting).
    [[nodiscard]] std::uint32_t serial() const noexcept { return serial_; }

private:
    std::string text_;
    MessageKind kind_ = MessageKind::info;
    std::uint32_t serial_ = 0;
};

// ---------------------------------------------------------------------------
// MIDI learn on the bar (0070, 0020): the mappable parts are app actions.

namespace bar_action {
inline constexpr std::string_view play = "play";
inline constexpr std::string_view stop = "stop";
inline constexpr std::string_view play_stop = "play_stop"; // SPACE
inline constexpr std::string_view view = "view";           // TAB
inline constexpr std::string_view tempo_down = "tempo_down";
inline constexpr std::string_view tempo_up = "tempo_up";
inline constexpr std::string_view tap = "tap";             // \ (backslash)
inline constexpr std::string_view meter = "meter";         // 4/4 <-> 3/4 from the next bar line (ADR 0323)
inline constexpr std::string_view launch_q = "launch_q";   // the set's launch quantize, a press cycles (ADR 0404)
inline constexpr std::string_view click = "click";
inline constexpr std::string_view vis = "vis";             // F11
inline constexpr std::string_view panic = "panic";         // press: PANIC; held 1 s: PANIC HOLD
inline constexpr std::string_view help = "help";           // ? : the manual (issue #366); no key
inline constexpr std::string_view undo = "undo";           // the set's UNDO (issue #451, ADR 0477): Ctrl+Z / Cmd+Z
inline constexpr std::string_view redo = "redo";           // the set's REDO: Ctrl+Y / Cmd+Y
} // namespace bar_action

// A short tag for a control id: midi:ch1:cc:21 -> "CC21", midi:ch1:note:60
// -> "N60", midi:ch1:pitch -> "PB", key:Escape -> "ESC".
[[nodiscard]] std::string learn_tag_text(std::string_view control);

// The control bound to an app action (its first binding with an exact
// control), as a tag. For "panic" also the engine's PANIC binding (Esc Esc
// by default: "ESC ESC").
[[nodiscard]] std::optional<std::string> learned_tag(const engine::Mapping& mapping, std::string_view app);

// What MIDI learn takes: a MIDI press (a note) or a moved axis (a CC);
// releases, pitch bend, pressure and computer keys are not learned.
[[nodiscard]] std::optional<std::string> learnable_control(const engine::ControlEvent& event);

// `mapping` with `control` bound to app action `app`, first in the list:
// the app's earlier exact bindings and the control's earlier exact
// bindings go.
// `value`: a value action (issue #83: a CC sets a knob or a handle, every move).
[[nodiscard]] engine::Mapping learn_binding(engine::Mapping mapping, std::string_view control, std::string_view app,
                                            bool value = false);
// `mapping` without the app's bindings.
[[nodiscard]] engine::Mapping forget_binding(engine::Mapping mapping, std::string_view app);

// The learn session: off, on without a target (tap a part), or on with the
// part waiting for a MIDI control.
class LearnSession {
public:
    void start() noexcept { on_ = true; target_.clear(); flash_.clear(); lit_ = false; }
    void stop() noexcept { on_ = false; target_.clear(); flash_.clear(); lit_ = false; }
    void toggle() noexcept { on_ ? stop() : start(); }
    void select(std::string_view app) { target_ = app; flash_.clear(); lit_ = false; }

    [[nodiscard]] bool on() const noexcept { return on_; }
    [[nodiscard]] const std::string& target() const noexcept { return target_; }

    // WHAT'S MAPPED? (issue #181, ADR 0206): the part bound to the control
    // just moved flashes its lavender frame: lit for flash_on_ms, dark for
    // as long, flash_count times from `now_ms`. tick() follows the clock.
    static constexpr double flash_on_ms = 200.0;
    static constexpr int flash_count = 3;
    void flash(std::string_view app, double now_ms);
    void tick(double now_ms) noexcept;
    [[nodiscard]] const std::string& flashing() const noexcept { return flash_; }
    // The part drawn with the waiting frame: the picked part, else the
    // flashing part while lit (empty: none). Look keys use it too.
    [[nodiscard]] const std::string& marked() const noexcept { return !target_.empty() || !lit_ ? target_ : flash_; }
    [[nodiscard]] bool marked(std::string_view app) const noexcept { return !app.empty() && marked() == app; }
    // A MIDI event while a part is selected: the binding to make, and the
    // part is done (the next tap picks another). Learn mode stays on.
    struct Learned {
        std::string control;
        std::string app;
    };
    [[nodiscard]] std::optional<Learned> take(const engine::ControlEvent& event);

private:
    bool on_ = false;
    std::string target_;
    std::string flash_;
    double flash_from_ms_ = 0.0;
    bool lit_ = false;
};

// ---------------------------------------------------------------------------
// Layout (0070): every part a 44 px tile 2 px from the bar's top and
// bottom; widths fixed per width class, only the message slot grows, at
// any width with no cap (#90).

enum class BarPart : std::uint8_t {
    logo,
    view_a,     // INSTRUMENT; at 1280 the single view toggle
    view_b,     // SCENES
    play,
    stop,
    position,   // bar.beat and the beat squares
    tempo_down,
    tempo,      // the value; tap to type
    tempo_up,
    tap,
    meter,      // the set's meter, 4/4 or 3/4; a tap switches it (ADR 0323)
    launch_q,   // Q: the set's launch quantize, BAR / BEAT / NOW; a tap cycles (ADR 0404, issue #371)
    click,
    sync,       // INT, dotted (0012's sync comes later); folded into the tempo below 2560 (ADR 0323)
    message,
    help,       // ? : the manual at what is on screen (issue #366, ADR 0402, 0405)
    time,      // 2560: elapsed and wall clock
    scene,      // 2560: the current and next scene
    keys,
    master,     // the MAIN meter and CLIP; a tap opens MASTER
    cpu_history,// 2560
    cpu,
    vis,
    panic,
    alert,      // full-screen visuals: a red alarm, CLIP or an error
    count
};
inline constexpr std::size_t bar_part_count = static_cast<std::size_t>(BarPart::count);

enum class BarWidth : std::uint8_t {
    compact, // below 1366 (1280): the logo stacks, one view toggle
    medium,  // 1366 up to 1920: short labels, SYNC in the tempo, no voices or velocity
    full,    // 1920 up to 2560
    wide,    // 2560 and over, no cap (3440, 5120: the message grows): + TIME, SCENE, CPU history
};
[[nodiscard]] BarWidth bar_width_class(int width) noexcept;

struct TopBarOptions {
    int width = 1920;
    bool fullscreen = false;    // full-screen visuals: only the top-right strip
    bool alert = false;         // full-screen: the alert joins the strip
    bool message_shown = false; // below 1920 a message covers ? and KEYS
    bool offer = false;         // the recovery offer (issue #142) covers KEYS at every width
};

struct TopBarLayout {
    BarWidth width_class = BarWidth::full;
    std::array<Rect, bar_part_count> parts{};
    [[nodiscard]] const Rect& operator[](BarPart p) const noexcept { return parts[static_cast<std::size_t>(p)]; }
};

namespace bar {
inline constexpr int part_height = 44; // 44 in 48 (0070)
inline constexpr int part_top = 2;
inline constexpr int margin = 4;
} // namespace bar

[[nodiscard]] TopBarLayout layout_top_bar(const TopBarOptions& options) noexcept;
// Framed (pressable) parts: at least 44 x 44 wherever they show.
[[nodiscard]] bool is_pressable(BarPart part) noexcept;

} // namespace pun::ui
