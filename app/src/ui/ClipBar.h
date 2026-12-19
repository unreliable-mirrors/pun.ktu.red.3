// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The CLIP BAR block (issue #85; ADR 0056, 0062-0075): the bottom row's
// CONTEXT on a track with a sound, in the track's colour.
//
// - The clip panel: the name (a tap launches the clip on the selected track
//   at its quantize, or stops it there; a pending launch blinks), the info
//   lines (who uses it, a copy's original, a clip kept from the track
//   before), SHARE (COPY / LINKED), LAUNCH Q (GLOBAL, BAR, BEAT, NOW), HUM
//   (a melody sung or hummed as a new clip: the HUM panel, issue #360), NEW,
//   KEEP and RECENT ▲ (RECENT CLIPS opens upward over the column).
// - The grid (220, 400): a header of tools (ROWS, ▲ ▼, ◀ BARS 1.3–2.4 ▶ with
//   FOLLOW (half a page a press, ADR 0190), STEP, LENGTH, ×2, SHIFT ◀ ▶, TRANS −1 +1, CLEAR ALL in two taps,
//   HEIGHT), a ruler, rows of step cells (tap toggles, Shift+tap an accent;
//   a drag decides in 8 px: sideways the length, up or down the velocity)
//   with the playhead, the notes sounding now, heard notes dashed, and at
//   400 the velocity lane.
// - The right panel: ● REC (the armed look, the double frame while
//   recording), + ADD LAST (dashed, with what it would add), the undo line
//   (the set's next UNDO: Ctrl+Z, issue #459; no UNDO / REDO tiles, ADR
//   0481), ODUB / REPL, INPUT Q, and at 400 the LANE switch.
// - 64: the name, one overview lane of the whole clip (a tap unfolds to
//   220), HUM, ● REC, + ADD LAST and HEIGHT.
// - TEXT (issue #354, ADR 0374), on a track with a SPEECH sound: the clip's
//   words, or dim the sound's own that it sings without any; a tap opens a
//   field over the header's tools. Each note shows its syllable; a line says
//   when there are more or fewer of them than notes.
// - MIDI learn: every tile is an app action following the selected track
//   (ui::ClipBarAction); while learning a tap picks one and the tags show.
// No part takes keyboard focus (Control, 0102). The logic is in
// pun/ui/clip_bar.hpp, unit tested; edits go through the view model.

#include "Controls.h"
#include "TextField.h"

#include <pun/engine/input_mapping.hpp>
#include <pun/platform/clip_library.hpp>
#include <pun/ui/clip_bar.hpp>
#include <pun/ui/clip_text.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace pun::app {

class ClipBarComponent;

// One part of the bar, painted by the bar; repainted only when its look
// changes.
class ClipPart final : public Control {
public:
    enum class Kind {
        name, info, share, launch_q, hum, new_clip, keep, recent, header, ruler, rec, add_last, undo_line, mode, input_q,
        lane_toggle, height, overview,
        text, text_line, // issue #354
        add_last_len, // + ADD LAST's length picker (issue #372)
        grid, lane, // the rows and the lane: one part each, painting their elements
        label, cell, lane_label, lane_cell, hint // elements of grid and lane (not parts)
    };
    ClipPart(ClipBarComponent& owner, Kind kind, int index = 0, int row = 0);
    void paint(juce::Graphics& g) override;
    void set_look(const juce::String& look); // repaints only on a change
    [[nodiscard]] Kind kind() const noexcept { return kind_; }
    [[nodiscard]] int index() const noexcept { return index_; }
    [[nodiscard]] int row() const noexcept { return row_; }
    [[nodiscard]] const juce::String& look() const noexcept { return look_; }

private:
    void pointer_down(const juce::MouseEvent& e) override;
    void pointer_drag(const juce::MouseEvent& e) override;
    void pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release) override;
    ClipBarComponent& owner_;
    Kind kind_;
    int index_;
    int row_;
    juce::String look_;
};

// RECENT CLIPS (0043, 0073): opens upward over the column; 56 px rows,
// newest first; a tap loads the clip onto the selected track.
class RecentClipsOverlay final : public juce::Component {
public:
    RecentClipsOverlay();
    void set_rows(std::vector<ui::RecentClipRow> rows);
    [[nodiscard]] const std::vector<ui::RecentClipRow>& rows() const noexcept { return rows_; }
    void set_highlight(std::size_t row);
    [[nodiscard]] std::size_t highlight() const noexcept { return highlight_; }
    void set_colour(juce::Colour colour);
    void set_status(const juce::String& status, bool error);
    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseUp(const juce::MouseEvent& e) override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;
    std::function<void(std::size_t row)> on_pick;
    std::function<void()> on_close;

private:
    std::vector<ui::RecentClipRow> rows_;
    std::size_t highlight_ = 0;
    juce::Colour colour_;
    juce::String status_;
    bool error_ = false;
    ui::RecentClipsLayout layout_;
};

// The clip's TEXT being typed (issue #354), over the header's tools.
class ClipTextStrip final : public juce::Component {
public:
    ClipTextStrip();
    void place(const ui::ClipBarLayout& layout);
    void show(const ui::SpeechLine& line); // beside the field
    [[nodiscard]] TextField& field() noexcept { return field_; }
    [[nodiscard]] TapButton& done() noexcept { return done_; }
    void paint(juce::Graphics& g) override;
    void mouseDown(const juce::MouseEvent&) override {} // not the tools under it

private:
    TextField field_;
    TapButton done_{"DONE"};
    ui::SpeechLine line_;
    juce::Rectangle<int> line_area_;
};

class ClipBarComponent final : public juce::Component {
public:
    explicit ClipBarComponent(ui::ViewModel& model);
    ~ClipBarComponent() override;

    void set_learn(ui::LearnSession* learn) noexcept { learn_ = learn; }
    void set_mapping(const engine::Mapping* mapping);
    // KEEP and RECENT CLIPS (the clip library's thread). Not owned.
    void set_library(platform::ClipLibrary* library);
    // The selected track's colour (the bar is in it) and how a track is
    // named on screen (T01, as the TRACKS row numbers it).
    void set_colour(juce::Colour colour);
    std::function<juce::String(std::size_t engine_track)> track_label;
    // The bottom row's height now (the frame owns it: ui::ClipBarHeight).
    void set_height(ui::BottomHeight height);
    [[nodiscard]] ui::BottomHeight height() const noexcept { return height_; }
    // The HEIGHT tile, and a tap on the folded lane (unfold to 220).
    std::function<void()> on_height;
    std::function<void()> on_unfold;
    // HUM (issue #360, ADR 0385): the frame opens or closes the HUM panel,
    // and tells the key whether it is open (lit).
    std::function<void()> on_hum;
    void set_hum_open(bool open);
    // The clip's TEXT (issue #354): the frame has the keyboard again after
    // it; what makes the words (the frame's; outlives this).
    std::function<void()> return_focus;
    void set_speech(const ui::SpeechWork* work) noexcept { work_ = work; }
    struct TextView {
        bool on = false;    // the track has a SPEECH sound
        bool own = false;   // the clip has words; else the sound's own
        bool old = false;   // the syllables are still those before the last edit
        std::string words;  // what is sung, or will be
        ui::ClipTextLine line;
        std::shared_ptr<const engine::SpeechAudio> speech; // whose syllables show (nullptr: none, PHRASE)
        friend bool operator==(const TextView&, const TextView&) = default;
    };
    [[nodiscard]] const TextView& text_view() const noexcept { return text_; }
    [[nodiscard]] ClipTextStrip& text_strip() noexcept { return text_strip_; }
    [[nodiscard]] bool text_open() const noexcept { return text_open_; }
    void open_text();
    void close_text(bool keep = true); // `keep`: what was typed last too
    // Issue #459: what is typed in TEXT, published now: the last step before
    // the set's UNDO / REDO (the frame calls it first).
    void flush_text() { publish_text(); }
    // What the note in a cell of the grid sings, and where that stands in the
    // grid; empty: nothing.
    struct CellSyllable {
        juce::String text;
        juce::Rectangle<int> area;
    };
    [[nodiscard]] CellSyllable cell_syllable(std::size_t row, std::size_t cell) const;

    // The notes held at the input now (+ ROW takes the next one).
    void set_keys(std::vector<std::uint8_t> held);
    std::function<void(const juce::String&, ui::MessageKind)> post_message;

    // Once per frame, after the view model's update.
    void tick(std::uint32_t dirty, double now_ms);
    // A learned MIDI control: acts on the press.
    void perform(ui::ClipBarAction action, bool pressed);
    // Keys while the bar shows (Esc for its pickers). Ctrl+Z / Ctrl+Y are the
    // set's UNDO / REDO, the frame's (issue #459).
    bool key_pressed(const juce::KeyPress& key);

    [[nodiscard]] RecentClipsOverlay& recent() noexcept { return recent_; }
    [[nodiscard]] bool recent_open() const noexcept { return recent_open_; }
    std::function<void()> on_recent_changed; // opened or closed: the frame places it
    void open_recent(bool open);

    [[nodiscard]] const ui::ClipBarLayout& bar_layout() const noexcept { return layout_; }
    [[nodiscard]] const ui::ClipBarUi& bar_ui() const noexcept { return ui_; }
    [[nodiscard]] ClipPart* part(ClipPart::Kind kind, int index = 0, int row = 0) noexcept;
    [[nodiscard]] const std::vector<ui::ClipRow>& rows() const noexcept { return rows_; }
    // ADR 0365: the VEL tag of the velocity drag on now, in the bar
    // (nullopt: none).
    [[nodiscard]] std::optional<ui::VelocityTag> velocity_tag() const;

    // Debug (--demo-clip-bar): the demo's own pieces (heard notes, RECENT
    // CLIPS rows) and a few edits to undo.
    void show_demo(const ui::ClipBarDemo& demo);
    // Issue #140: another set was opened (RECENT CLIPS closes, the copies'
    // names go).
    void set_opened();

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;
    void visibilityChanged() override;

    // ClipPart's callbacks.
    void paint_part(juce::Graphics& g, const ClipPart& part) const;
    void part_down(const ClipPart& part, const juce::MouseEvent& e);
    void part_drag(const ClipPart& part, const juce::MouseEvent& e);
    void part_up(const ClipPart& part, const juce::MouseEvent& e, ui::PressGesture::Release release);

    [[nodiscard]] bool learning() const noexcept { return learn_ != nullptr && learn_->on(); }

private:
    [[nodiscard]] const ui::ViewModel::ClipBarView& view() const noexcept { return model_.clip_bar(); }
    [[nodiscard]] const engine::ClipContents* contents() const noexcept;
    // The set's meter (ADR 0323): lengths, bar.beat and the bar lines read in it.
    [[nodiscard]] std::uint32_t meter() const noexcept { return model_.state().transport.set_beats_per_bar; }
    [[nodiscard]] const std::vector<engine::ClipNote>& heard() const noexcept;
    void apply_layout();
    void refresh(double now_ms);
    void act(ui::ClipBarAction action);
    bool edit(const engine::ClipEdit& e, bool continues = false); // true: the clip changed
    void edit_contents(engine::ClipContents c, const std::string& label);
    void report(const engine::ClipEditResult& r, const std::string& label, bool continues);
    void message(const juce::String& text, bool error = false);
    void rec_press();
    void add_last_press();
    // Issue #372: the length picker shown as the model has it (open or not).
    void sync_add_last_picker();
    ClipPart* add_last_len_ = nullptr;
    void keep_clip();
    void load_recent(std::size_t row);
    void poll_library();
    void apply_learn_mode();
    [[nodiscard]] juce::String learn_tag(std::string_view action) const;
    [[nodiscard]] std::optional<ui::ClipBarAction> action_of(const ClipPart& part) const;
    [[nodiscard]] juce::String look_of(const ClipPart& part, double now_ms) const;
    [[nodiscard]] std::optional<std::uint32_t> playhead() const;
    [[nodiscard]] bool row_sounding(std::uint8_t pitch) const;
    [[nodiscard]] juce::String tracks_line() const;

    ui::ViewModel& model_;
    ui::ClipBarUi ui_;
    ui::ClipBarLayout layout_;
    ui::BottomHeight height_ = ui::BottomHeight::normal;
    ui::LearnSession* learn_ = nullptr;
    const engine::Mapping* mapping_ = nullptr;
    platform::ClipLibrary* library_ = nullptr;
    std::uint64_t library_revision_ = ~0ull;
    std::vector<platform::RecentClip> library_entries_;
    std::uint64_t load_serial_ = 0;
    juce::Colour colour_;
    std::vector<std::uint8_t> keys_;
    double now_ms_ = 0.0;
    std::int64_t blink_phase_ = -1;
    bool was_timed_ = false;

    // What the parts show (computed in refresh()).
    std::vector<ui::ClipRow> rows_;
    std::vector<std::vector<ui::StepLook>> cells_; // per visible row
    std::vector<std::uint8_t> overview_;
    std::vector<std::uint8_t> lane_;               // velocities of the lane row on the page
    std::uint8_t lane_pitch_ = 60;
    bool lane_has_row_ = false;
    double added_until_ms_ = 0.0;                  // + ADD LAST's ADDED flash
    juce::String added_text_;

    // A drag on a cell or the lane. A length drag held at the grid's edge
    // moves the view on (ADR 0190): `tick` times the hold.
    ui::CellDrag drag_;
    int drag_column_ = 0;
    bool length_drag_ = false;  // a length drag is on
    int length_column_ = 0;     // the column the pointer is over
    ui::EdgeHold edge_hold_;
    // The length drag at length_column_ (in the view now): `moved` (the
    // pointer moved) sends the length; then the edge hold, whose move
    // sends it again for the new view.
    void drag_length(bool moved, double now_ms);
    [[nodiscard]] std::uint32_t view_first() const noexcept; // the first step in view

    std::vector<std::unique_ptr<ClipPart>> parts_;
    std::array<ClipPart*, ui::clip_header_tiles> header_{};
    ClipPart* grid_ = nullptr;
    ClipPart* lane_part_ = nullptr;
    // The looks of the grid's and the lane's elements: a change repaints that
    // element only.
    std::array<std::array<juce::String, ui::clip_bar::max_cells>, ui::clip_bar::max_rows> cell_looks_;
    std::array<juce::String, ui::clip_bar::max_rows> label_looks_;
    std::array<juce::String, ui::clip_bar::max_cells> lane_looks_;
    juce::String lane_label_look_;
    juce::String hint_look_;
    juce::Rectangle<int> hint_rect_; // in the grid part (empty: none)
    // The element a press on the grid or the lane is on.
    struct Element {
        ClipPart::Kind kind = ClipPart::Kind::cell;
        int index = 0;
        int row = 0;
    };
    std::optional<Element> pressed_;
    // The cell or lane cell the drag is on, and the VEL tag painted over the
    // parts (ADR 0365; empty: none): a change repaints the old and new tag.
    std::optional<Element> drag_el_;
    juce::Rectangle<int> tag_rect_;
    juce::String tag_text_;
    void update_tag();
    void drag_velocity(float dy); // a velocity drag `dy` px below the press
    [[nodiscard]] std::optional<Element> element_at(const ClipPart& part, juce::Point<int> at) const;
    void paint_element(juce::Graphics& g, ClipPart::Kind kind, int index, int row, juce::Rectangle<int> r) const;
    [[nodiscard]] juce::String element_look(ClipPart::Kind kind, int index, int row, double now_ms) const;
    [[nodiscard]] juce::Rectangle<int> element_rect(ClipPart::Kind kind, int index, int row) const; // in its part
    void element_down(const Element& el);
    void element_drag(const Element& el, const juce::MouseEvent& e);
    void element_up(const Element& el, const juce::MouseEvent& e, ui::PressGesture::Release release);
    // TEXT (issue #354). A visit is the time the field is open: what it
    // publishes is one undo step, but for other edits of the clip between.
    struct TypedText {
        std::size_t track = 0;
        engine::ClipId clip = engine::no_clip;
        std::string text;
    };
    struct TextVisit {
        std::size_t track = 0;
        engine::ClipId clip = engine::no_clip;
        std::uint64_t version = 0; // the clip's after the visit's last publish (0: none yet)
        std::string text;          // the clip's, as the field last knew it
    };
    bool update_text();  // true: what shows changed
    void tick_text();
    void typed_text();
    void publish_text(); // what was typed, now
    void publish_text(TypedText typed);
    const ui::SpeechWork* work_ = nullptr;
    ClipTextStrip text_strip_;
    bool text_open_ = false;
    bool text_next_ = false; // once there is room (64 unfolds first)
    TextVisit visit_;
    ui::Pause<TypedText> typed_{ui::text_pause_ms};
    TextView text_;
    std::vector<juce::String> labels_; // text_.speech's syllables
    std::string labels_language_;
    std::size_t text_track_ = ~std::size_t{0}; // whose text_.speech is
    engine::ClipId text_clip_ = engine::no_clip;
    ui::SungPlaces places_; // of this version of the clip:
    std::pair<engine::ClipId, std::uint64_t> places_of_{};
    std::vector<std::vector<int>> cell_syllables_; // per visible row
    bool laid_text_ = false;

    RecentClipsOverlay recent_;
    bool recent_open_ = false;
    bool hum_open_ = false;
    std::optional<ui::ClipBarDemo> demo_;
    juce::String learn_key_;
    std::size_t laid_cells_ = 0;
    bool laid_lane_ = true;
    // Issue #370 (ADR 0404): a press anywhere but on the armed label
    // disarms CLEAR ROW? (a global mouse listener; last, so it goes first);
    // one anywhere but on + ADD LAST's open length picker closes it (#372).
    void press_anywhere(const juce::MouseEvent& e);
    struct OutsidePress;
    std::unique_ptr<OutsidePress> outside_;
};

} // namespace pun::app
