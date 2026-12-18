// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// A SPEECH sound's words (issue #353, ADR 0374): the plain part, unit tested
// without a window. The app's SpeechPanel draws it over the sound's place in
// the waves' area; its other controls are SHAPE's (shape_controls.hpp).
//
// - layout_speech_panel(): the TEXT field, VOICE, LANGUAGE, UNDO (the sound
//   before SPEECH); the syllables; the line under them.
// - Pause: what is typed or turned, published after a pause.
// - layout_syllables(), sounding_syllables(): the syllables as boxes, and
//   which of them sound.
// - speech_line(): the line: what is wrong, what is being made, the hint.
// - PickList, layout_pick_list(): the voices and the languages, searched and
//   paged.
// - SoundsBefore: the sound SPEECH took the place of, for UNDO.
// - SpeechWork: what the engine misses, rendered one at a time on a thread.
//
// For a clip's own TEXT (issue #354): Pause for its field, layout_syllables()
// and sounding_syllables() with the SpeechAudio of its text
// (SpeechSound::render_of), speech_line() with its text, SpeechWork as it is
// (Engine::missing_speech() asks for the clips' texts too).

#include <pun/engine/project_snapshot.hpp>
#include <pun/engine/speech_sound.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/view_state.hpp>

#include <array>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace pun::ui {

// ---------------------------------------------------------------------------
// The panel's layout

namespace speech_panel {
inline constexpr int key_h = 44;
inline constexpr int gap = 6;
inline constexpr int line_h = 20;
inline constexpr int voice_w = 132;
inline constexpr int language_w = 196;
inline constexpr int undo_w = 72;
inline constexpr int syllable_h = 40;
inline constexpr int word_gap = 10; // between two words' boxes; a word's own touch
inline constexpr int syllable_min_w = 28;
// A box's label at most this wide, in characters (a CJK one counts two);
// longer, its start and "…" (a quoted text sung on one note, issue #412).
inline constexpr int label_width = 12;
} // namespace speech_panel

struct SpeechPanelLayout {
    Rect text;
    Rect voice;
    Rect language;
    Rect undo; // empty without a sound to go back to
    Rect syllables;
    Rect line;
};
// In `area`, the sound's place from its S / E tabs to its loop's.
// Issue #444 (ADR 0466): `keys` false, VOICE, LANGUAGE and UNDO are in
// SHAPE's SOURCE zone (empty here) and the TEXT field takes the width.
[[nodiscard]] SpeechPanelLayout layout_speech_panel(const Rect& area, bool undo, bool keys = true);

// ---------------------------------------------------------------------------
// The pitch line (issue #421, ADR 0434 decision 4)

// One held note's pitch as the sound's settings move it, drawn under the
// syllables: SCOOP's slide in, the voice's own intonation pulled onto the
// note by CORRECT, VIBRATO after VIB DELAY, DRIFT; EARLY's onset consonant
// ahead of the note on. Flat in ROBOT (the carrier sets the pitch).
namespace pitch_line {
inline constexpr double step_seconds = 0.010;
inline constexpr double after_seconds = 1.5;  // drawn after the note on
inline constexpr double before_seconds = 0.25; // and before it (EARLY's box)
inline constexpr double range_cents = 150.0;  // the edges, +/-
// The onset consonant as drawn (a typical one; EARLY takes a share of each
// syllable's own, up to SpeechControls::max_early_seconds).
inline constexpr double consonant_seconds = 0.12;
inline constexpr int min_h = 56;  // less room: not drawn
inline constexpr int max_h = 150;
inline constexpr int gap = 10;    // under the syllables
} // namespace pitch_line

struct PitchLine {
    std::vector<float> cents; // from the note on, every step_seconds, to after_seconds
    double early = 0.0;       // EARLY, 0-1: the consonant starts this share of its length before the note
    bool flat = false;        // ROBOT
    bool world = false;       // WORLD (issue #420): the line as TUNE's, made again by WORLD
    friend bool operator==(const PitchLine&, const PitchLine&) = default;
};
// The voice's own intonation as drawn, in cents at `seconds` into the note
// (a speaking voice's rise and fall).
[[nodiscard]] double own_intonation(double seconds) noexcept;
[[nodiscard]] PitchLine pitch_line_of(const engine::SpeechControls& controls, engine::SpeechMode mode);
// Where it goes in the panel's syllables' place, under the boxes (the
// lowest's bottom, `used_bottom`): the room left, at most max_h; empty when
// less than min_h.
[[nodiscard]] Rect layout_pitch_line(const Rect& syllables, int used_bottom) noexcept;
// The consonant box's start and end, seconds from the note on.
[[nodiscard]] std::pair<double, double> pitch_line_consonant(const PitchLine& line) noexcept;
// Whether the line shows EARLY's consonant box: not in ROBOT, where EARLY
// does nothing (issue #430, ADR 0434; the line is dimmed there).
[[nodiscard]] constexpr bool pitch_line_has_consonant(const PitchLine& line) noexcept { return !line.flat; }

// ---------------------------------------------------------------------------
// Publishing after a pause

inline constexpr double text_pause_ms = 600.0;
inline constexpr double rate_pause_ms = 300.0;

// The newest of a run of values, given out once nothing new came for `wait`
// ms. hold(): not while an input method is composing.
template <class T>
class Pause {
public:
    explicit Pause(double wait_ms) : wait_(wait_ms) {}
    void set(T value, double now_ms)
    {
        value_ = std::move(value);
        since_ = now_ms;
    }
    void hold(bool on) noexcept { held_ = on; }
    [[nodiscard]] bool pending() const noexcept { return value_.has_value(); }
    [[nodiscard]] const std::optional<T>& value() const noexcept { return value_; }
    [[nodiscard]] std::optional<T> take(double now_ms)
    {
        return !held_ && value_ && now_ms - since_ >= wait_ ? flush() : std::nullopt;
    }
    // Now: the field was left, another track selected.
    [[nodiscard]] std::optional<T> flush() { return std::exchange(value_, std::nullopt); }

private:
    double wait_;
    std::optional<T> value_;
    double since_ = 0.0;
    bool held_ = false;
};

// ---------------------------------------------------------------------------
// The syllables

struct SyllableRow {
    std::vector<Rect> boxes; // of syllables first, first + 1, ...
    std::size_t first = 0;
    int page = 0;
    int pages = 1;
};
// Boxes in `area`, as many rows as fit, a word's side by side and touching;
// more than fit in pages, the one with syllable `show`. `widths`: each box's
// (its text's and its padding), `words`: the word each is in.
[[nodiscard]] SyllableRow layout_syllables(const Rect& area, std::span<const int> widths,
                                           std::span<const std::uint32_t> words, std::size_t show);
// What the boxes say, one per syllable (issue #354): its letters, "-" where
// the spelling has none. Japanese in kana is cut
// anew, by split_kana(): the renderer's cut there is a guess. A label wider
// than speech_panel::label_width is shortened (a quotation's words).
[[nodiscard]] std::vector<std::string> syllable_labels(std::span<const engine::SpeechSyllable> syllables,
                                                       std::string_view language);
// A word in kana cut into `count` syllables as they are said (ADR 0392):
// small kana, a small tsu and the long mark go with the kana before; the n
// too at the word's end and before k, g, t, d, n, m and r. Where that gives
// another count, the likeliest cuts are added or taken away. Empty: not kana
// all through.
[[nodiscard]] std::vector<std::string> split_kana(std::string_view word, std::size_t count);
[[nodiscard]] bool is_japanese(std::string_view language) noexcept;
// The syllable at `position` of the audio (a playhead's); none without syllables.
[[nodiscard]] std::optional<std::size_t> syllable_at(std::span<const engine::SpeechSyllable> syllables,
                                                     double position) noexcept;
// Those the sound's playheads are in, in order, each once.
[[nodiscard]] std::vector<std::size_t> sounding_syllables(std::span<const engine::SpeechSyllable> syllables,
                                                          const std::vector<Playhead>& heads);

// ---------------------------------------------------------------------------
// The line

enum class SpeechWait : std::uint8_t {
    none,    // rendered, or nothing to say
    waiting, // others first
    making,
    failed,
    cannot, // this build can't make words
};

struct SpeechLine {
    enum class Kind : std::uint8_t { info, busy, hint, error };
    std::string text;
    Kind kind = Kind::info;
    friend bool operator==(const SpeechLine&, const SpeechLine&) = default;
};
struct SpeechLineInput {
    const engine::SpeechSettings* settings = nullptr; // the voice, the language and WORDS
    std::string_view text;                            // what the field says
    SpeechWait wait = SpeechWait::none;
    std::string_view error;    // SpeechWork's, when failed
    std::size_t behind = 0;    // texts still to make, this one too
    std::size_t syllables = 0; // of the rendered text
    bool clip_text = false;    // the playing clip sings its own text
    bool voice_missing = false; // the sound's voice isn't here (a NEURAL one not installed, issue #348)
    // The sound's language isn't here (a VOICES pack brought it, and it is
    // removed; issue #427): it plays its saved words.
    bool language_missing = false;
    // The Japanese dictionary is installed: CLASSIC reads kanji too (issue
    // #397), so only Latin letters ask for kana.
    bool japanese_dictionary = false;
};
[[nodiscard]] SpeechLine speech_line(const SpeechLineInput& in);
// The speech library's error in plain words.
[[nodiscard]] std::string speech_error_text(std::string_view error);
// A Japanese text with kanji (silent) or Latin letters (spelled out). With
// `kanji_read` (the Japanese dictionary installed: CLASSIC reads kanji through
// OpenJTalk, issue #397) only the Latin letters.
[[nodiscard]] bool needs_kana(std::string_view language, std::string_view text, bool kanji_read = false) noexcept;
// A voice that reads kanji itself: a NEURAL one (its Japanese voices read
// through OpenJTalk, issue #396), so no kana hint.
[[nodiscard]] bool reads_kanji(std::string_view voice) noexcept;
inline constexpr std::string_view kana_hint = "WRITE JAPANESE IN KANA, WITH SPACES BETWEEN WORDS";
// A NEURAL voice chosen, its words made (issue #392): in place of the syllable count.
inline constexpr std::string_view neural_licence_note = "VOICE LICENCES VARY: READ THIS VOICE'S BEFORE RELEASING A SONG";

// ---------------------------------------------------------------------------
// The voices and the languages

struct PickItem {
    std::string id;
    std::string name;
    std::string detail; // under the name: "CLASSIC", "NEURAL EN-US", "EN-US"
    std::string language; // a voice that speaks only this one (NEURAL, issue #348); "": any
    // Listed but can't be chosen now, and why ("NEEDS JAPANESE DICTIONARY",
    // issue #396); "": it can.
    std::string unavailable;
    // A voice's pitch range (issue #407): "HIGH", "MID", "LOW" (pitch_range);
    // "": none known (a whisper, a NEURAL voice whose pack didn't measure it).
    std::string range;
    friend bool operator==(const PickItem&, const PickItem&) = default;
};

// A voice's pitch range from its speaking pitch in Hz (issue #407, ADR 0433
// decision 16, ADR 0439; speech::Voice::pitch, a pack's `pitch`): LOW under
// 140 Hz, HIGH from 170 Hz, MID between; "" for none (0 or less, or not a
// number). From 45 voices measured (ADR 0439): the low voices (CLASSIC's
// masculine ones, 100-105 Hz; Piper's alan, norman, joe, john, bryce,
// 94-133 Hz) fall under 140, the high ones (CLASSIC's feminine ones, 173-200
// Hz; ljspeech, amy, lessac, 174-215 Hz) from 170; between, the ones a
// listener can't place at once (thorsten 141, ryan 146, kathleen 152,
// kristin 164, kerstin 167 Hz): MID, about C#3 to F3.
inline constexpr double pitch_low_below = 140.0;
inline constexpr double pitch_high_from = 170.0;
[[nodiscard]] std::string_view pitch_range(double hz) noexcept;
// A CLASSIC voice's detail (issue #425, ADR 0449 decision 3): its kind, never
// its gender; the cell reads "CLASSIC · HIGH", or "CLASSIC" with no range.
inline constexpr const char* classic_voice_detail = "CLASSIC";
// A cell's line under the name: its detail, then its range ("CLASSIC · HIGH").
[[nodiscard]] std::string pick_detail(const PickItem& item);
// The VOICE button's text: the voice's name, then its range ("SILVER · HIGH");
// the id itself when it isn't listed (item_name).
[[nodiscard]] std::string voice_button_text(const std::vector<PickItem>& voices, std::string_view id);
// A LANGUAGE list item (issue #427, ADR 0453): its name and id in capitals;
// a language an installed VOICES pack brings (speech::Language::from_pack)
// has the mark after its id: "HY · PACK".
inline constexpr std::string_view pack_language_mark = "PACK";
[[nodiscard]] PickItem language_item(std::string_view id, std::string_view name, bool from_pack);

namespace pick_list {
inline constexpr int key_h = 44;
inline constexpr int gap = 6;
inline constexpr int cell_w = 168; // at least
inline constexpr int close_w = 88;
inline constexpr int page_w = 56;
inline constexpr int title_w = 120;
inline constexpr int extra_w = 168; // GET VOICES... (issue #394), left of the page keys
} // namespace pick_list

struct PickListLayout {
    Rect title;
    Rect search;
    Rect up;
    Rect down;
    Rect close;
    Rect extra; // issue #394: GET VOICES... in VOICE's list (empty: none asked for)
    std::vector<Rect> cells; // a page's, row by row
};
[[nodiscard]] PickListLayout layout_pick_list(const Rect& area, bool extra = false);

class PickList {
public:
    void open(std::vector<PickItem> items, std::string chosen); // at the chosen one's page
    void set_cells(std::size_t cells);                          // a page's
    void search(std::string_view query);                        // in the names and ids, any case
    void turn(int by);

    [[nodiscard]] const std::string& chosen() const noexcept { return chosen_; }
    [[nodiscard]] std::size_t found() const noexcept { return found_.size(); }
    [[nodiscard]] int page() const noexcept { return page_; }
    [[nodiscard]] int pages() const noexcept;
    [[nodiscard]] const PickItem* at(std::size_t cell) const noexcept; // nullptr: an empty cell

private:
    void show_chosen();
    std::vector<PickItem> items_;
    std::vector<std::size_t> found_;
    std::string chosen_;
    std::size_t cells_ = 1;
    int page_ = 0;
};
// The item after `id`, round to the first (the first for an unknown one).
[[nodiscard]] const PickItem* next_item(const std::vector<PickItem>& items, std::string_view id) noexcept;
// Its name; the id itself when it isn't there.
[[nodiscard]] std::string item_name(const std::vector<PickItem>& items, std::string_view id);
// The VOICE list's order (issue #406, ADR 0433 decision 15): by kind, the
// CLASSIC voices (no `language`: they speak any) first, then the NEURAL ones;
// then by language, by the name the LANGUAGE list shows it by (`languages`,
// its items; "ENGLISH (AMERICA)"), a language not in it by its id in capitals;
// then by name, then id. A greyed voice (`unavailable`) keeps its place.
void order_voices(std::vector<PickItem>& voices, std::span<const PickItem> languages);

// ---------------------------------------------------------------------------
// The sound before SPEECH

// One a sound, until it stops being SPEECH by other means or another set is
// opened. Holds the sound itself (its sample, shape and markers).
class SoundsBefore {
public:
    void keep(std::size_t track, engine::SoundSlot slot, const engine::SamplerSound& sound); // an empty one: nothing
    void drop(std::size_t track, engine::SoundSlot slot) noexcept;
    void clear() noexcept;
    [[nodiscard]] bool has(std::size_t track, engine::SoundSlot slot) const noexcept;
    [[nodiscard]] std::optional<engine::SamplerSound> take(std::size_t track, engine::SoundSlot slot);

private:
    std::array<std::array<std::optional<engine::SamplerSound>, 2>, max_tracks> kept_{};
};

// ---------------------------------------------------------------------------
// Rendering

// Asks what is missing a few times a second, renders one at a time on a
// thread of its own and hands it back; all calls on the message thread. A
// request that failed isn't tried again until forget(). The destructor waits
// for the one being rendered.
class SpeechWork {
public:
    struct Result {
        std::shared_ptr<const engine::SpeechAudio> speech; // nullptr: failed
        std::string error;
    };
    using Render = std::function<Result(const engine::SpeechRequest&)>; // called on the thread
    using Missing = std::function<std::vector<engine::SpeechRequest>()>;
    using Add = std::function<void(const engine::SpeechRequest&, const std::shared_ptr<const engine::SpeechAudio>&)>;
    static constexpr double poll_ms = 100.0;

    SpeechWork() = default; // without a Render nothing is made
    explicit SpeechWork(Render render) : render_(std::move(render)) {}
    ~SpeechWork();
    SpeechWork(const SpeechWork&) = delete;
    SpeechWork& operator=(const SpeechWork&) = delete;

    void update(double now_ms, const Missing& missing, const Add& add);
    void forget(); // another set: the failures

    [[nodiscard]] bool can_render() const noexcept { return render_ != nullptr; }
    [[nodiscard]] std::size_t behind() const noexcept { return behind_; } // still to make
    // Of a request the engine misses.
    [[nodiscard]] SpeechWait wait_of(const engine::SpeechRequest& request) const;
    [[nodiscard]] std::string error_of(const engine::SpeechRequest& request) const;

private:
    void run();
    Render render_;
    std::vector<std::pair<engine::SpeechRequest, std::string>> failed_;
    std::optional<engine::SpeechRequest> making_;
    std::size_t behind_ = 0;
    double polled_ms_ = -1.0e9;

    std::thread thread_;
    std::mutex mutex_; // what follows
    std::condition_variable wake_;
    std::optional<engine::SpeechRequest> todo_;
    std::optional<Result> done_;
    bool stop_ = false;
};

} // namespace pun::ui
