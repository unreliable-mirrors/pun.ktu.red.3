// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The MIDI FX row block (issue #84; ADR 0059, 0095, 0096, 0097): the
// selected track's chain under the TRACKS row (72 px), in the track's
// colour, and one effect's detail (160 px under it, taken from SOUND).
//
// - The row: CHAIN ON / BYPASS (a tap toggles; BYPASS draws a wire across
//   the chain), up to 4 effect tiles (a 44 px ON square; the body's tap
//   opens or closes the detail, a long press or right-click opens the edit
//   strip), and a dashed + ADD after the last one.
// - The add strip (the row turns into it): ARP, CHORD, OFFSET, GLIDE, CANCEL; the
//   new effect goes at the end, on and open. REPLACE uses it for a slot.
// - The edit strip (EditStrip, 0102): MOVE left / right, DUPLICATE,
//   REPLACE, the two-step delete, DONE.
// - The detail: the effect's controls (choice tiles, tile knobs, taps) and
//   the ARP's step strip, the CHORD's chord or the OFFSET's IN -> OUT.
// - MIDI learn: every part is an app action that follows the selected track
//   (ui::MidiFxAction); while learning, a tap picks a part and the tags show;
//   knobs are value actions.
// - COPY / PASTE (issue #234; ADR 0270, 0273): COPY and PASTE ARP in the
//   edit strip, PASTE ARP first in + ADD's strip, learned midifx_copy /
//   midifx_paste (the last-touched slot). The clipboard is the row's (one
//   MIDI effect with the assignments pinned to its slot, kept until quit,
//   apart from TRACK FX's); the logic is pun/ui/fx_clipboard.hpp. A note
//   box over the row says what went, with UNDO for a paste (midifx_undo).
//   Learning, UNDO shows at the row's end and the edit strip's COPY / PASTE
//   are targets (a right-click on a tile opens the strip).
// No part takes keyboard focus (Control, 0102). The logic is in
// pun/ui/midi_fx_row.hpp, unit tested.

#include "Controls.h"

#include <pun/engine/input_mapping.hpp>
#include <pun/platform/clip_library.hpp>
#include <pun/ui/fx_clipboard.hpp>
#include <pun/ui/midi_fx_row.hpp>
#include <pun/ui/panel_knobs.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace pun::app {

class MidiFxRowComponent;

// One part of the row, painted by the row.
class FxPart final : public Control {
public:
    // A tile: its ON square (left 44 px) and its body. Issue #234: + ADD's
    // PASTE, the note box and its UNDO.
    enum class Kind { chain, tile, add, pick, cancel, paste, note, undo };
    FxPart(MidiFxRowComponent& owner, Kind kind, int index = 0);

    void paint(juce::Graphics& g) override;
    void set_look(const juce::String& look); // repaints only on a change
    [[nodiscard]] Kind kind() const noexcept { return kind_; }
    [[nodiscard]] int index() const noexcept { return index_; }

private:
    void pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release) override;

    MidiFxRowComponent& owner_;
    Kind kind_;
    int index_;
    juce::String look_;
};

// The open effect's detail (160 px).
class MidiFxDetailComponent final : public juce::Component {
public:
    explicit MidiFxDetailComponent(MidiFxRowComponent& owner);
    ~MidiFxDetailComponent() override;

    // Once per frame while open: the slot, what it shows and what goes
    // through it; GLIDE's hint (ui::midi_fx_glide_hint).
    void update(std::size_t slot, const engine::MidiFxSlotStatus& status, const ui::MidiFxStepView& steps,
                const std::vector<std::uint8_t>& in, const std::vector<std::uint8_t>& out, juce::Colour colour,
                const std::string& hint = {});
    [[nodiscard]] Control* control(std::size_t index) const noexcept;
    [[nodiscard]] engine::MidiFxType type() const noexcept { return type_; }
    void learn_changed();
    // Issue #236 (ADR 0275): the open slot's panel (the row lists it too):
    // the whole detail is its area, its controls' rects (the ON: the head's
    // ON / OFF line, issue #239). Detail coordinates.
    [[nodiscard]] std::vector<ui::KnobPanel> knob_panels() const;
    // The head's ON / OFF line.
    [[nodiscard]] juce::Rectangle<int> on_line() const;

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;

private:
    void rebuild();
    void apply(bool force);
    [[nodiscard]] juce::String strip_look() const;
    [[nodiscard]] bool rate_mod() const noexcept { return ui::midi_fx_rate_mod(type_, status_.params); } // issue #306

    MidiFxRowComponent& owner_;
    engine::MidiFxType type_ = engine::MidiFxType::none;
    std::size_t slot_ = 0;
    engine::MidiFxSlotStatus status_;
    ui::MidiFxStepView steps_;
    std::vector<std::uint8_t> in_;
    std::vector<std::uint8_t> out_;
    std::string hint_;
    juce::Colour colour_;
    ui::MidiFxDetailLayout layout_;
    bool laid_rate_mod_ = false;
    std::vector<std::unique_ptr<Control>> controls_;
    std::vector<ui::MidiFxCtlState> shown_;
    juce::String head_look_;
    juce::String strip_look_;
};

class MidiFxRowComponent final : public juce::Component {
public:
    explicit MidiFxRowComponent(ui::ViewModel& model);
    ~MidiFxRowComponent() override;

    // The detail opened or closed: the frame lays out again (it takes its
    // 160 px from SOUND).
    std::function<void()> on_detail_changed;
    // Issue #446 (PRINT FX): what PRINT says (the frame's message slot).
    std::function<void(const juce::String&, ui::MessageKind)> post_message;
    // Where PRINT keeps the original (KEEP; nullptr: not kept).
    void set_library(platform::ClipLibrary* library) noexcept { library_ = library; }

    void set_learn(ui::LearnSession* learn) noexcept { learn_ = learn; }
    void set_mapping(const engine::Mapping* mapping);
    // The selected track's colour (0059: the row is in it).
    void set_colour(juce::Colour colour);
    // The notes held at the chain's input now (the KEYS, before MIDI FX).
    void set_keys(std::vector<std::uint8_t> held);

    // Once per frame, after the view model's update.
    void tick(std::uint32_t dirty, double now_ms);
    // A learned MIDI control: a value action sets a knob, a press acts.
    void perform(const ui::MidiFxAction& action, const engine::AppAction& app);
    // Issue #131: a knob's value as 0..1 now, for the free knob (none: no such knob).
    [[nodiscard]] std::optional<float> knob_normal(const ui::MidiFxAction& action) const;
    // Issue #239 (ADR 0279): a slot's ON (0 OFF, 1 ON) or an effect's choice
    // (its option), for the panel knobs; none: not a choice or a switch, or
    // the slot is empty.
    [[nodiscard]] std::optional<int> choice_index(const ui::MidiFxAction& action) const;
    // Sets it to option `option` (as a tap on that option would).
    void set_choice(const ui::MidiFxAction& action, int option);
    // Issue #236 (ADR 0275): the effects as panels for the knobs
    // ("midifx_fx1" .. "midifx_fx4", following the selected track): the
    // slot's ON (a switch), then its tile knobs and choices in the order
    // shown (midi_fx_knob_controls; issue #239). Row coordinates: a slot's
    // tile and the 2 px round it are its area, its ON square the ON's rect,
    // while the row shows (the open detail lists itself as well).
    [[nodiscard]] std::vector<ui::KnobPanel> knob_panels() const;
    // "midifx_fx2": its ON, then its knob controls (kinds included).
    // `rate_mod`: the ARP's source in its Rate's place (issue #306).
    [[nodiscard]] static ui::KnobPanel knob_panel(std::size_t slot, engine::MidiFxType type, bool rate_mod = false);
    // The modulator bank's settings, for the ARP's source.
    [[nodiscard]] std::span<const engine::ModulatorSettings> modulators() const noexcept
    {
        return model_.modulators().settings;
    }
    // The row shows slot `slot`'s tile (no strip in its place).
    [[nodiscard]] bool shows_tile(std::size_t slot) const;

    [[nodiscard]] bool detail_open() const noexcept { return ui_.open().has_value(); }
    // Closes the open detail (the frame lays out again on the next tick).
    void close_detail() noexcept { ui_.close_detail(); }
    [[nodiscard]] MidiFxDetailComponent& detail() noexcept { return detail_; }
    [[nodiscard]] const ui::MidiFxRowUi& row_ui() const noexcept { return ui_; }
    [[nodiscard]] const ui::MidiFxRowLayout& row_layout() const noexcept { return layout_; }
    [[nodiscard]] FxPart& part(FxPart::Kind kind, int index = 0) noexcept;
    [[nodiscard]] EditStrip& edit_strip() noexcept { return strip_; }
    // Issue #446: PRINT (shown with a clip and a printable effect ON).
    [[nodiscard]] DeleteButton& print_button() noexcept { return print_; }
    [[nodiscard]] bool print_shown() const;
    [[nodiscard]] const ui::MidiFxTileLook& tile_look(std::size_t slot) const noexcept { return looks_[slot]; }
    // Debug (--demo-midi-fx): a strip or a detail open.
    void show_demo(const ui::MidiFxDemo& demo);
    // Issue #234 (ADR 0270): the MIDI FX clipboard of one effect, kept until
    // quit (across tracks and sets); the last paste, which UNDO takes back;
    // the note box's text as shown (empty: none), for tests.
    [[nodiscard]] const std::optional<ui::MidiFxClip>& clipboard() const noexcept { return clipboard_; }
    [[nodiscard]] const std::optional<ui::MidiFxPaste>& last_paste() const noexcept { return last_paste_; }
    [[nodiscard]] juce::String note_text() const;

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;

    // FxPart's callbacks.
    void paint_part(juce::Graphics& g, const FxPart& part) const;
    void part_released(const FxPart& part, ui::PressGesture::Release release, juce::Point<int> at);
    void part_long_pressed(const FxPart& part);

    // The detail's callbacks (by control index of the open effect).
    void detail_choice(std::size_t slot, std::size_t ctl, int index);
    void detail_value(std::size_t slot, std::size_t ctl, float value);
    void detail_tap(std::size_t slot, std::size_t ctl);
    [[nodiscard]] bool learning() const noexcept { return learn_ != nullptr && learn_->on(); }
    [[nodiscard]] ui::LearnSession* learn() const noexcept { return learn_; }
    [[nodiscard]] juce::String learn_tag(const std::string& action) const;

private:
    [[nodiscard]] std::size_t track() const noexcept;
    [[nodiscard]] const engine::MidiFxChainStatus& chain() const noexcept { return model_.midi_fx().chain; }
    [[nodiscard]] std::size_t count() const noexcept { return ui::midi_fx_count(chain()); }
    void write(std::size_t track, std::size_t slot, const ui::MidiFxWrites& writes);
    void apply_layout();
    void refresh();
    void after_change();
    void edit_action(int action);
    [[nodiscard]] juce::String look_of(const FxPart& part) const;
    [[nodiscard]] juce::String learn_key() const;
    void apply_learn_mode();
    void paint_learn(juce::Graphics& g, juce::Rectangle<int> r, const std::string& action) const;
    // Issue #234: COPY a slot; PASTE the clipboard into a slot (replacing its
    // effect, or filling the empty slot at the chain's end); UNDO a paste;
    // the note box and UNDO placed; the clipboard's type.
    bool copy_fx(std::size_t slot);
    bool paste_fx(std::size_t slot);
    bool undo_paste();
    [[nodiscard]] bool undo_available() const;
    [[nodiscard]] bool box_shown() const;
    // Issue #446: PRINT confirmed: the print, the original kept, the message.
    void print_fx();
    void place_note();
    [[nodiscard]] engine::MidiFxType clip_type() const noexcept
    {
        return clipboard_ ? clipboard_->settings.type : engine::MidiFxType::none;
    }

    ui::ViewModel& model_;
    ui::MidiFxRowUi ui_;
    ui::MidiFxRowLayout layout_;
    ui::MidiFxAddLayout add_layout_;
    ui::LearnSession* learn_ = nullptr;
    const engine::Mapping* mapping_ = nullptr;
    juce::Colour colour_;
    std::vector<std::uint8_t> keys_;
    ui::MidiFxFlow flow_;
    std::array<ui::MidiFxTileLook, ui::midi_fx_slots> looks_{};
    std::array<std::string, ui::midi_fx_slots> hints_{}; // GLIDE's, per slot

    std::unique_ptr<FxPart> chain_;
    std::array<std::unique_ptr<FxPart>, ui::midi_fx_slots> tiles_;
    std::unique_ptr<FxPart> add_;
    std::array<std::unique_ptr<FxPart>, ui::midi_fx_addable.size()> picks_;
    std::unique_ptr<FxPart> cancel_;
    EditStrip strip_;
    MidiFxDetailComponent detail_;
    DeleteButton print_; // issue #446
    platform::ClipLibrary* library_ = nullptr;
    bool laid_print_ = false;
    bool demo_arm_print_ = false; // --demo-midi-fx=printarmed

    // Issue #234: + ADD's PASTE, the note box and UNDO; the clipboard, the
    // last paste; the track shown (another forgets the touched slot and the
    // note); the clock; the demo's paste on the first tick.
    std::unique_ptr<FxPart> paste_add_, note_, undo_;
    std::optional<ui::MidiFxClip> clipboard_;
    std::optional<ui::MidiFxPaste> last_paste_;
    std::size_t shown_track_ = ~std::size_t{0};
    double now_ms_ = 0.0;
    std::optional<std::size_t> demo_paste_;
    bool demo_hold_ = false;
    engine::MidiFxType laid_clip_ = engine::MidiFxType::none;

    std::size_t laid_count_ = ~std::size_t{0};
    ui::MidiFxRowUi::Mode laid_mode_ = ui::MidiFxRowUi::Mode::row;
    bool laid_open_ = false;
    std::size_t laid_strip_ = ~std::size_t{0};
    juce::String learn_key_;
};

} // namespace pun::app
