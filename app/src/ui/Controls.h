// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The control primitives (issue #77; ADR 0019, 0025, 0052, 0059, 0060,
// 0064, 0066): the few controls every block is built from.
//
// - TileKnob: a square tile whose fill height is the value. Drag up/down,
//   Shift for fine, double-click (double-tap) resets. While dragged: a 3 px
//   border and the value printed inverted.
// - SliderKnob: a flat bar, horizontal or vertical, optionally with a notch
//   (the 0 dB of a return fader). Same gestures as the tile knob.
// - ChoiceTile: shows one of a few choices; a tap cycles.
// - OnSquare: filled when on, hollow when off (its owner then draws at 40%).
// - TapButton: a framed word; TargetTile: a tile that a tap selects and a
//   long press (500 ms, mouse or touch) or right-click opens the edit strip
//   for; EditStrip: the strip itself; DeleteButton: the two-step delete
//   (bin, then a cross to cancel and a check to confirm).
// - Lavender overlays on tile and slider knobs: modulation range brackets
//   (issue #126: ModBracketsDriver sets them from the readout) and a MIDI learn tag (an outline
//   follows the selected track, filled is pinned).
//
// Focus: no primitive ever takes keyboard focus, by click or otherwise
// (setWantsKeyboardFocus(false), setMouseClickGrabsKeyboardFocus(false)), so
// the window's keyboard source keeps playing the instrument keys whatever
// the mouse touched. Typed values (tempo, names) will use a dedicated
// capture that hands the keys back when done.
//
// The logic (value mapping, drag maths, long press, delete steps) is in
// pun/ui/controls.hpp, unit tested in tests_app_fast.

#include <pun/ui/controls.hpp>
#include <pun/ui/mod_brackets.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace pun::app {

// The base of every primitive: no keyboard focus, the colour that owns it,
// 40% dim, "unavailable" (dotted, dimmed, with a reason), the label line,
// and the tap / drag / long-press / right-click gesture.
class Control : public juce::Component {
public:
    Control();
    ~Control() override;

    void set_colour(juce::Colour colour);
    void set_dim(bool dim);                                // 40%: exists, not selected / off
    void set_unavailable(const juce::String& reason);      // empty: available
    void set_label(const juce::String& label);             // Title Case, its own line above
    // Issue #467 (ADR 0491): a small caption inside the target, on its top
    // line, the value under it (SHAPE's lane band: "KEEP" over 1). Set, it
    // replaces the label line (none drawn). Empty: none.
    void set_caption(const juce::String& caption);
    [[nodiscard]] const juce::String& caption() const noexcept { return caption_; }

    [[nodiscard]] juce::Colour colour() const noexcept { return colour_; }
    [[nodiscard]] bool dim() const noexcept { return dim_; }
    [[nodiscard]] bool unavailable() const noexcept { return reason_.isNotEmpty(); }
    [[nodiscard]] const juce::String& reason() const noexcept { return reason_; }
    [[nodiscard]] const juce::String& label() const noexcept { return label_; }

    // A long press (500 ms, mouse or touch) or a right-click. When unset,
    // there is no long press: a still press is a tap however long.
    std::function<void()> on_edit;

    void mouseDown(const juce::MouseEvent& e) final;
    void mouseDrag(const juce::MouseEvent& e) final;
    void mouseUp(const juce::MouseEvent& e) final;
    void mouseDoubleClick(const juce::MouseEvent& e) final;

    static constexpr int label_height = 18;

protected:
    // The colour to draw with: the owner's, at 40% when dim or unavailable.
    [[nodiscard]] juce::Colour ink() const noexcept;
    // The label line, when there is a label; returns what is left.
    juce::Rectangle<int> draw_label(juce::Graphics& g, juce::Rectangle<int> area) const;
    // The frame: 1 px solid, 3 px while dragged, dotted when unavailable.
    void draw_border(juce::Graphics& g, juce::Rectangle<int> r, bool thick) const;
    // Issue #467: with a caption, its line at the top of `target` and the
    // value's row under it (the caption drawn in `colour`); returns the row.
    static constexpr int caption_h = 14;
    static constexpr int caption_value_h = 20;
    juce::Rectangle<int> draw_caption(juce::Graphics& g, juce::Rectangle<int> target, juce::Colour colour) const;

    // Gestures, after the base has sorted tap / drag / long press.
    virtual void pointer_down(const juce::MouseEvent&) {}
    virtual void pointer_drag(const juce::MouseEvent&) {}                     // past the slop
    virtual void pointer_up(const juce::MouseEvent&, ui::PressGesture::Release) {}
    virtual void double_tap(const juce::MouseEvent&) {}

private:
    struct LongPressTimer;
    std::unique_ptr<LongPressTimer> timer_;
    ui::PressGesture gesture_;
    juce::Colour colour_;
    bool dim_ = false;
    juce::String reason_;
    juce::String label_;
    juce::String caption_;
};

// A control that can be a modulation target: its lavender brackets (issue
// #126). ValueControl, and ChoiceTile for STEP's Length (issue #301).
class ModulatedControl : public Control {
public:
    // The value action that names its target (ui::mod_target_of; empty: none)
    // and what it shows: its range and the player's value in it.
    [[nodiscard]] virtual const std::string& mod_action() const noexcept = 0;
    [[nodiscard]] virtual ui::ValueSpec mod_spec() const = 0;
    [[nodiscard]] virtual float mod_normal() const noexcept = 0;

    // As made by ui::mod_brackets_of (the driver, ~30 Hz). Repaints only when
    // they changed; true then.
    bool set_mod_brackets(ui::ModBrackets brackets);
    [[nodiscard]] const ui::ModBrackets& mod_brackets() const noexcept { return mod_; }

protected:
    // Vertical brackets along the right edge of `r` (tile, vertical slider)
    // or horizontal ones along its bottom edge (horizontal slider).
    void draw_brackets(juce::Graphics& g, juce::Rectangle<int> r, bool vertical) const;
    [[nodiscard]] juce::Colour value_ink() const noexcept; // lavender while modulated
    [[nodiscard]] bool modulated() const noexcept { return !mod_.empty(); }

    ui::ModBrackets mod_;

private:
    juce::String tag_, tag_short_; // mod_'s tags, and their widths (set with them)
    float tag_w_ = 0.0f, tag_short_w_ = 0.0f;
};

// Tile and slider knobs: a value in a ValueSpec, the drag, the overlays.
class ValueControl : public ModulatedControl {
public:
    ValueControl(const juce::String& label, ui::ValueSpec spec, float value);

    void set_value(float value); // no callback
    // A new range (issue #83: the TIME tile is SPEED, BARS or SECONDS); the
    // value is clamped into it.
    void set_spec(ui::ValueSpec spec);
    [[nodiscard]] float value() const noexcept { return value_; }
    [[nodiscard]] float normal() const noexcept { return ui::to_normal(spec_, value_); }
    [[nodiscard]] const ui::ValueSpec& spec() const noexcept { return spec_; }
    [[nodiscard]] bool dragging() const noexcept { return drag_.active() || force_dragging_; }

    // Lavender overlays: modulation brackets in bank order and the value
    // after modulation (a line), and the MIDI learn tag.
    void set_modulation(std::vector<ui::ModBracket> brackets, std::optional<float> modulated_normal);
    [[nodiscard]] const std::string& mod_action() const noexcept override { return knob_action_; }
    [[nodiscard]] ui::ValueSpec mod_spec() const override { return spec_; }
    [[nodiscard]] float mod_normal() const noexcept override { return normal(); }
    void set_learn(ui::LearnTag tag);
    // Issue #86: the readout where format_value would not say it (1/16T, -INF,
    // L40); unset: format_value.
    void set_format(std::function<juce::String(float value)> format);

    // The gallery draws the dragged state without a pointer.
    void set_force_dragging(bool on);

    // Issue #131 (ADR 0151): the learn action this knob sets (its owner's
    // name for it, following the selected track where the block does). A
    // click, drag or tap on it makes it the free knob's target. Empty: none.
    void set_knob_action(std::string action) { knob_action_ = std::move(action); }
    [[nodiscard]] const std::string& knob_action() const noexcept { return knob_action_; }

    // Issue #243: where the value's text is drawn when it is in the label row
    // (a horizontal slider: label left, value right), in local coordinates;
    // empty: under the label row (a tile, a vertical slider). The panel
    // knobs' K tags keep off it.
    [[nodiscard]] virtual juce::Rectangle<int> label_row_value() const { return {}; }

    std::function<void(float value)> on_change;
    // Issue #338: a tap that isn't a drag (CHOP's PATTERN opens its steps). Unset: nothing.
    std::function<void()> on_tap;

protected:
    // Along the drag axis, growing with the value.
    [[nodiscard]] virtual float drag_position(const juce::MouseEvent& e) const = 0;
    void pointer_drag(const juce::MouseEvent& e) override;
    void pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release) override;
    void double_tap(const juce::MouseEvent& e) override;

    // The learn tag on the label line, its right edge at `right`.
    void draw_learn_tag(juce::Graphics& g, int right) const;
    // The value's text; a modulated synced length's: the one playing, except
    // while dragged (issue #301).
    [[nodiscard]] juce::String value_text() const;

    ui::ValueSpec spec_;
    float value_;
    ui::KnobDrag drag_;
    bool force_dragging_ = false;
    ui::LearnTag learn_;
    std::function<juce::String(float)> format_;

private:
    void apply_normal(float normal);
    std::string knob_action_;
};

class TileKnob final : public ValueControl {
public:
    using ValueControl::ValueControl;
    // Issue #305 (ADR 0348): the tile picks a modulator (an effect's Rate on
    // MOD): "M9 STEP" in lavender on two lines, M9 over STEP.
    void set_source(bool source);
    [[nodiscard]] bool source() const noexcept { return source_; }
    // Issue #421: a small line at the tile's foot ("CLIPS ONLY" under
    // SPEECH's EARLY: what it moves). Empty: none.
    void set_note(const juce::String& note);
    // The value as written on the tile.
    [[nodiscard]] juce::String shown_text() const { return value_text(); }
    void paint(juce::Graphics& g) override;

private:
    [[nodiscard]] float drag_position(const juce::MouseEvent& e) const override;
    bool source_ = false;
    juce::String note_;
};

class SliderKnob final : public ValueControl {
public:
    enum class Orientation { horizontal, vertical };
    SliderKnob(const juce::String& label, ui::ValueSpec spec, float value, Orientation orientation);

    void set_notch(std::optional<float> normal); // e.g. 0 dB on a return fader
    // Issue #444 (ADR 0466): a line indicator, not a fill: a 3 px line at the
    // value with ticks outside the bar; vertical, the start at the top
    // (SHAPE's A/B: A at the top, B at the bottom), `start` and `end` written
    // dim at the ends. Unavailable, no line: the reason in the value's place.
    void set_line(juce::String start, juce::String end);
    void paint(juce::Graphics& g) override;
    [[nodiscard]] juce::Rectangle<int> label_row_value() const override;

private:
    [[nodiscard]] float drag_position(const juce::MouseEvent& e) const override;
    Orientation orientation_;
    std::optional<float> notch_;
    bool line_ = false;
    juce::String line_start_, line_end_;
};

// One of a few choices; a tap cycles. "Active" draws it inverted (a latched
// LATCH, 0059); unavailable crosses it out with the reason (P-P NEEDS LOOP).
// Modulated (STEP's Length, issue #301) it is drawn as a tile knob: the fill
// the player's choice along the list, the text the one playing, the brackets.
class ChoiceTile final : public ModulatedControl {
public:
    ChoiceTile(const juce::String& label, juce::StringArray choices, int index = 0);

    void set_index(int index); // no callback
    [[nodiscard]] int index() const noexcept { return index_; }
    void set_active(bool active);
    // Crossed out with `reason` under it, yet still tappable (P-P NEEDS LOOP:
    // the direction can still be changed; issue #83). Empty: not struck.
    void set_struck(const juce::String& reason);
    // Issue #358: a small square in the tile's top right corner: something
    // set in a choice that isn't shown (SHAPE's envelope switch: PITCH).
    void set_mark(bool mark);
    [[nodiscard]] bool marked() const noexcept { return mark_; }
    static constexpr int mark_size = 7;
    void paint(juce::Graphics& g) override;

    void set_mod_action(std::string action) { mod_action_ = std::move(action); }
    [[nodiscard]] const std::string& mod_action() const noexcept override { return mod_action_; }
    [[nodiscard]] ui::ValueSpec mod_spec() const override;
    [[nodiscard]] float mod_normal() const noexcept override;
    // The choice written on it: the player's, or the one playing.
    [[nodiscard]] const juce::String& shown_text() const;

    std::function<void(int index)> on_change;

private:
    void pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release) override;
    void paint_modulated(juce::Graphics& g, juce::Rectangle<int> tile) const;
    std::string mod_action_;
    juce::StringArray choices_;
    int index_;
    bool active_ = false;
    bool mark_ = false;
    juce::String struck_;
};

// Filled when on, hollow when off; a tap toggles. The square is drawn
// 28 px inside a 44 px target. Mixed (a switch over several things, some
// on, some off; issue #262): dotted at full colour, and a tap turns it on.
class OnSquare final : public Control {
public:
    explicit OnSquare(bool on = true);

    void set_on(bool on); // no callback
    [[nodiscard]] bool on() const noexcept { return on_; }
    void set_mixed(bool mixed); // no callback
    [[nodiscard]] bool mixed() const noexcept { return mixed_; }
    void paint(juce::Graphics& g) override;

    std::function<void(bool on)> on_change;

private:
    void pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release) override;
    bool on_;
    bool mixed_ = false;
};

// A framed word (+ ADD, DONE, MOVE ◀). Inverted while pressed or selected.
class TapButton final : public Control {
public:
    explicit TapButton(const juce::String& text);

    void set_text(const juce::String& text);
    [[nodiscard]] const juce::String& text() const noexcept { return text_; }
    // A small line under the text (issue #219: what an edit action does,
    // "SWAP WITH 3"); empty: none.
    void set_detail(const juce::String& detail);
    [[nodiscard]] const juce::String& detail() const noexcept { return detail_; }
    void set_selected(bool selected);
    [[nodiscard]] bool selected() const noexcept { return selected_; }
    void set_dashed(bool dashed); // + ADD
    // The text's size (15 px; issue #259: 12 for the modulator type squares
    // at 44 px).
    void set_text_height(float height);
    void paint(juce::Graphics& g) override;

    std::function<void()> on_tap;

private:
    void pointer_down(const juce::MouseEvent& e) override;
    void pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release) override;
    juce::String text_;
    juce::String detail_;
    float text_height_ = 15.0f;
    bool selected_ = false;
    bool dashed_ = false;
    bool down_ = false;
};

// A tile that a tap selects (the only filled one in its row) and a long
// press or right-click opens the edit strip for (0052, 0059, 0060).
class TargetTile final : public Control {
public:
    TargetTile(const juce::String& name, const juce::String& detail);

    void set_selected(bool selected);
    void paint(juce::Graphics& g) override;

    std::function<void()> on_tap;

private:
    void pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release) override;
    juce::String name_;
    juce::String detail_;
    bool selected_ = false;
};

// The two-step delete: a bin; tapped, a cross (cancel) and a check
// (confirm), each 44 px. Falls back to the bin after 4 s.
class DeleteButton final : public Control {
public:
    DeleteButton();
    ~DeleteButton() override;

    void arm(); // the gallery draws the armed state
    void reset();
    // Issue #436: armed, deletes as a tap on the check does (a learned
    // press's second step); else nothing.
    void confirm();
    [[nodiscard]] ui::TwoStepDelete::State state() const noexcept { return model_.state(); }
    void paint(juce::Graphics& g) override;
    // Issue #329: a word beside the bin ("REMOVE"); the whole button is then
    // the bin's target. Empty: the bin alone in the left half.
    void set_word(const juce::String& word);
    [[nodiscard]] const juce::String& word() const noexcept { return word_; }
    // Issue #446: without the bin (PRINT, a two-step that deletes nothing):
    // the word alone, centred. With a word only.
    void set_bin(bool bin);

    std::function<void()> on_delete;
    // Issue #428: the bin tapped, before it arms (unset, or true: it arms;
    // false: it stays the bin, the owner says why), and an armed delete
    // cancelled or timed out (not after a confirm).
    std::function<bool()> on_arm;
    std::function<void()> on_disarm;

private:
    juce::String word_;
    bool bin_ = true;
    void pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release) override;
    struct Timeout;
    std::unique_ptr<Timeout> timeout_;
    ui::TwoStepDelete model_;
};

// The edit strip: the target's name, its actions as tap buttons, the
// two-step delete and DONE.
class EditStrip final : public juce::Component {
public:
    EditStrip();

    void set_target(const juce::String& name, juce::Colour colour);
    void set_actions(const juce::StringArray& actions);
    // Issue #84: an action's button (to make it unavailable: MOVE at an end)
    // and the delete, for tests.
    [[nodiscard]] TapButton* action(int index) noexcept
    {
        return index >= 0 && index < static_cast<int>(actions_.size()) ? actions_[static_cast<std::size_t>(index)].get()
                                                                        : nullptr;
    }
    [[nodiscard]] DeleteButton& delete_button() noexcept { return delete_; }
    [[nodiscard]] TapButton& done_button() noexcept { return done_; }
    void paint(juce::Graphics& g) override;
    void resized() override;

    std::function<void(int action)> on_action;
    std::function<void()> on_delete;
    std::function<void()> on_done;

private:
    juce::String name_;
    juce::Colour colour_;
    std::vector<std::unique_ptr<TapButton>> actions_;
    DeleteButton delete_;
    TapButton done_{"DONE"};
};

} // namespace pun::app
