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
//   modulator's editor (#121; a placeholder until then).
// - A mini tile's tap selects and unfolds the row to 220; its ASN strip
//   selects. ASN's assign mode is #125 (a tap on ASN selects for now).
// - MIDI learn: every tile's ON, select and ASN, and PAGE (ui::ModAction).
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
#include <string>
#include <vector>

namespace pun::app {

class ModulatorsComponent;

// A painted part of the tab.
class ModPart final : public Control {
public:
    enum class Kind { tile, info, page, height, editor };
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
    // A learned MIDI control (presses).
    void perform(const ui::ModAction& action, const engine::AppAction& app);

    [[nodiscard]] const ui::ModulatorsUi& tab_ui() const noexcept { return ui_; }
    [[nodiscard]] const ui::ModulatorsLayout& tab_layout() const noexcept { return layout_; }
    [[nodiscard]] ModPart& tile(std::size_t modulator) noexcept { return *tiles_[modulator]; }
    [[nodiscard]] ModPart& part(ModPart::Kind kind) noexcept;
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
    };

    [[nodiscard]] const ui::ViewModel::ModulatorsView& view() const noexcept { return model_.modulators(); }
    void paint_tile(juce::Graphics& g, const ModPart& part) const;
    void after_change();
    void apply_layout();
    void refresh();
    [[nodiscard]] juce::String look_of(const ModPart& part) const;
    [[nodiscard]] juce::String learn_key() const;
    [[nodiscard]] juce::String learn_tag(const std::string& action) const;
    void apply_learn_mode();
    void build_hits();

    ui::ViewModel& model_;
    ui::ModulatorsUi ui_;
    ui::ModulatorsLayout layout_;
    ui::BottomHeight height_ = ui::BottomHeight::normal;
    ui::LearnSession* learn_ = nullptr;
    const engine::Mapping* mapping_ = nullptr;

    std::array<std::unique_ptr<ModPart>, engine::modulator_count> tiles_;
    std::array<std::unique_ptr<ModPart>, 4> fixed_; // info, page, height, editor

    std::vector<Hit> hits_;
    juce::String laid_key_;
    juce::String learn_key_;
};

} // namespace pun::app
