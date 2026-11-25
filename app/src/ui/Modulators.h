#pragma once

// The MODULATORS tab (issue #120; ADR 0064, 0157): the bottom row's F3, in
// lavender.
//
// - 220: 8 tiles of 128 x 99 (M1-8 or M9-16; PAGE turns), 400: all 16
//   (128 x 95), 64: a row of 16 mini tiles. A tile: the ON square (top
//   left), the number and type, ASN with its target count (top right), the
//   key settings, the moving trace of its output and the output bar. The
//   selected tile is the only filled one; an off modulator draws at 40%; an
//   empty slot is a dashed "+ M3" whose tap adds an LFO.
// - Left: the bank's count, PAGE (220), HEIGHT. Right: the selected
//   modulator's editor (issue #121, ADR 0158): the number, six type squares
//   (a tap sets that type's defaults), the key settings, the two-step CLEAR;
//   the live scope; the type's choices (choice tiles) over its knobs (tile
//   knobs; ENV and NOTE too, issue #122: ENV in 5 columns, its Track a knob
//   in the top row); the target list's place (#124). STEP (#123) shows a
//   placeholder for its controls.
// - A mini tile's tap selects and unfolds the row to 220; its ASN strip
//   selects. ASN's assign mode is #125 (a tap on ASN selects for now).
// - MIDI learn: every tile's ON, select and ASN, and PAGE; the editor's
//   choices (presses) and knobs (value actions, also free-knob targets), by
//   modulator (ui::ModAction).
// No part takes keyboard focus (Control, 0102). The logic is in
// pun/ui/modulators.hpp, unit tested.

#include "Controls.h"

#include <pun/engine/input_mapping.hpp>
#include <pun/ui/modulators.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace pun::app {

class ModulatorsComponent;

// A painted part of the tab.
class ModPart final : public Control {
public:
    // ed_*: the editor's number, its settings line, the scope, the
    // placeholder where a type's controls come later, the target list's place.
    enum class Kind { tile, info, page, height, ed_name, ed_summary, scope, ed_note, targets };
    ModPart(ModulatorsComponent& owner, Kind kind, int index = 0);

    void paint(juce::Graphics& g) override;
    void set_look(const juce::String& look); // repaints only on a change
    [[nodiscard]] Kind kind() const noexcept { return kind_; }
    [[nodiscard]] int index() const noexcept { return index_; }

private:
    void pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release) override;

    ModulatorsComponent& owner_;
    Kind kind_;
    int index_;
    juce::String look_;
};

class ModulatorsComponent final : public juce::Component {
public:
    explicit ModulatorsComponent(ui::ViewModel& model);
    ~ModulatorsComponent() override;

    // HEIGHT (64 -> 220 -> 400) and a tap on a mini tile (back to 220).
    std::function<void()> on_height;
    std::function<void()> on_unfold;

    void set_learn(ui::LearnSession* learn) noexcept { learn_ = learn; }
    void set_mapping(const engine::Mapping* mapping);
    void set_height(ui::BottomHeight height);

    // Once per frame, after the view model's update (while shown).
    void tick(std::uint32_t dirty, double now_ms);
    // A learned MIDI control (presses; the editor's knobs as values).
    void perform(const ui::ModAction& action, const engine::AppAction& app);
    // A knob's 0..1 for the free knob (issue #131); none: not a knob of the
    // modulator's type.
    [[nodiscard]] std::optional<float> knob_normal(const ui::ModAction& action) const;

    [[nodiscard]] const ui::ModulatorsUi& tab_ui() const noexcept { return ui_; }
    [[nodiscard]] const ui::ModulatorsLayout& tab_layout() const noexcept { return layout_; }
    [[nodiscard]] ModPart& tile(std::size_t modulator) noexcept { return *tiles_[modulator]; }
    [[nodiscard]] ModPart& part(ModPart::Kind kind) noexcept;
    // The editor's parts (by mod_editor_types; by control).
    [[nodiscard]] TapButton& type_button(std::size_t i) noexcept { return *types_[i]; }
    [[nodiscard]] DeleteButton& clear_button() noexcept { return *clear_; }
    [[nodiscard]] ChoiceTile* choice(ui::ModCtl ctl) noexcept { return choices_[static_cast<std::size_t>(ctl)].get(); }
    [[nodiscard]] TileKnob* knob(ui::ModCtl ctl) noexcept { return knobs_[static_cast<std::size_t>(ctl)].get(); }
    // Debug (--demo-modulators): the selection and page.
    void show_demo(const ui::ModulatorsDemo& demo);

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;
    void visibilityChanged() override;

    // ModPart's callbacks.
    void paint_part(juce::Graphics& g, const ModPart& part) const;
    void part_released(const ModPart& part, ui::PressGesture::Release release, juce::Point<int> at);
    [[nodiscard]] bool learning() const noexcept { return learn_ != nullptr && learn_->on(); }

private:
    struct Hit {
        ui::Rect rect;
        std::string action;
        juce::String tag; // its learned control, while learning
    };

    [[nodiscard]] const ui::ViewModel::ModulatorsView& view() const noexcept { return model_.modulators(); }
    [[nodiscard]] const engine::ModulatorSettings& selected_settings() const noexcept
    {
        return view().settings[ui_.selected()];
    }
    void paint_tile(juce::Graphics& g, const ModPart& part) const;
    void paint_scope(juce::Graphics& g, const ModPart& part) const;
    void after_change();
    void apply_layout();
    void place_editor();
    void refresh();
    void refresh_editor(bool force);
    [[nodiscard]] juce::String look_of(const ModPart& part) const;
    [[nodiscard]] juce::String learn_key() const;
    [[nodiscard]] juce::String learn_tag(const std::string& action) const;
    void apply_learn_mode();
    void build_hits();
    [[nodiscard]] bool editor_shown() const noexcept { return !layout_.mini && !layout_.editor.empty(); }

    ui::ViewModel& model_;
    ui::ModulatorsUi ui_;
    ui::ModulatorsLayout layout_;
    ui::BottomHeight height_ = ui::BottomHeight::normal;
    ui::LearnSession* learn_ = nullptr;
    const engine::Mapping* mapping_ = nullptr;

    std::array<std::unique_ptr<ModPart>, engine::modulator_count> tiles_;
    std::array<std::unique_ptr<ModPart>, 8> fixed_; // info .. targets

    // The editor (issue #121): its parts live in one opaque box, so the tab's
    // tiles don't each clip out every editor part when painting (JUCE clips
    // each child against all opaque siblings above it).
    struct EditorBox final : juce::Component {
        EditorBox();
        void paint(juce::Graphics& g) override;
    };
    EditorBox editor_;
    std::array<std::unique_ptr<TapButton>, ui::mod_editor_types.size()> types_;
    std::unique_ptr<DeleteButton> clear_;
    std::array<std::unique_ptr<ChoiceTile>, ui::mod_ctl_count> choices_; // null for a knob
    std::array<std::unique_ptr<TileKnob>, ui::mod_ctl_count> knobs_;      // null for a choice
    engine::ModulatorSettings shown_{};   // the selected modulator's settings the controls show
    std::size_t shown_selected_ = 0;

    std::vector<Hit> hits_;
    juce::String laid_key_;
    juce::String editor_key_;
    juce::String learn_key_;
};

} // namespace pun::app
