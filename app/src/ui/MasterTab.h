// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The MASTER tab (issue #87; ADR 0066, 0089-0094, 0103, 0248): the bottom
// row's F4, in master grey, left to right in signal order (no returns since
// ADR 0245, issue #221).
//
// - COMP and LIMIT: heads with their GR, the knobs, AUTO, the grey
//   12-segment GR bars growing down (never red), LIMIT's latency; at 400
//   Knee, Lookahead, True Peak, the COMP curve and 8 bars of GR.
// - The master fader (cut only, -inf..0 dB) with MAIN's meter, the bar's peak
//   and CLIP (red until tapped); the last 8 bars at 400.
// - Outputs: MAIN over CUE (a tap opens the output picker across the tab),
//   CUE MIX, the CUE level, the tracks on cue in their colours with a meter
//   each and ALL TO MAIN (a tap on either sends them back to MAIN); dotted
//   with NEEDS 4 OUTS on a 2-output device. The click (on, level, route,
//   count-in): a column at 1920, a row under the cue list at 1280 (400
//   only). A full-height PANIC (press: PANIC; held 1 s: PANIC HOLD, which
//   clears every DELAY and REVERB tail). VIEW's place, HEIGHT.
// - 64: the COMP and LIMIT heads (ON, name, GR), the master meter (CLIP), a
//   horizontal master level and CUE MIX, who is on CUE, PANIC, HEIGHT.
// - MIDI learn: every part is an app action (ui::MasterAction; PANIC is the
//   top bar's "panic"); knobs are value actions.
// No part takes keyboard focus (Control, 0102). The logic is in
// pun/ui/master_tab.hpp, unit tested.

#include "Controls.h"

#include <pun/engine/input_mapping.hpp>
#include <pun/ui/master_tab.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace pun::app {

class MasterTabComponent;

// A painted part of the tab.
class MasterPart final : public Control {
public:
    enum class Kind {
        comp_head, limit_head, comp_gr, limit_gr, latency, comp_curve, comp_history, limit_history, history, meter,
        clip, main_out, cue_out, cue_list, cue_clear, click_title, panic, height, pick_title, pick, pick_cancel,
    };
    MasterPart(MasterTabComponent& owner, Kind kind, int index = 0);

    void paint(juce::Graphics& g) override;
    void set_look(const juce::String& look); // repaints only on a change
    [[nodiscard]] Kind kind() const noexcept { return kind_; }
    [[nodiscard]] int index() const noexcept { return index_; }

private:
    void pointer_down(const juce::MouseEvent& e) override;
    void pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release) override;

    MasterTabComponent& owner_;
    Kind kind_;
    int index_;
    juce::String look_;
    juce::Image image_; // a picture's curves, drawn once per look and size
    juce::String image_look_;
};

class MasterTabComponent final : public juce::Component {
public:
    explicit MasterTabComponent(ui::ViewModel& model);
    ~MasterTabComponent() override;

    // HEIGHT (64 -> 220 -> 400) and a tap on a folded head (back to 220).
    std::function<void()> on_height;
    std::function<void()> on_unfold;
    // The CUE output picked (the app's device adapter: NONE, a pair, or
    // another output device, issue #104).
    std::function<void(const ui::OutputChoice& choice)> on_pick_cue;
    // The TRACKS row's labels and colours for engine tracks ("T02").
    std::function<juce::String(std::size_t track)> track_label;
    std::function<juce::Colour(std::size_t track)> track_colour;

    void set_learn(ui::LearnSession* learn) noexcept { learn_ = learn; }
    void set_mapping(const engine::Mapping* mapping);
    void set_height(ui::BottomHeight height);

    // Once per frame, after the view model's update (while shown; PANIC's
    // hold is timed here).
    void tick(std::uint32_t dirty, double now_ms);
    // A learned MIDI control: a value action sets a knob, a press acts.
    void perform(const ui::MasterAction& action, const engine::AppAction& app);
    // Issue #131: a knob's value as 0..1 now, for the free knob (none: no such knob).
    [[nodiscard]] std::optional<float> knob_normal(const ui::MasterAction& action) const;

    [[nodiscard]] const ui::MasterUi& tab_ui() const noexcept { return ui_; }
    [[nodiscard]] const ui::MasterLayout& tab_layout() const noexcept { return layout_; }
    [[nodiscard]] MasterPart& part(MasterPart::Kind kind, int index = 0) noexcept;
    [[nodiscard]] ValueControl& knob(ui::MasterCtl ctl) noexcept; // the folded level and CUE MIX at 64
    [[nodiscard]] ChoiceTile* choice(ui::MasterSwitch sw) noexcept;  // nullptr for the ON squares
    // Debug (--demo-master): the picker open.
    void show_demo(const ui::MasterDemo& demo);

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;
    void visibilityChanged() override;

    // MasterPart's callbacks.
    void paint_part(juce::Graphics& g, const MasterPart& part) const;
    void part_down(const MasterPart& part);
    void part_released(const MasterPart& part, ui::PressGesture::Release release, juce::Point<int> at);
    [[nodiscard]] bool learning() const noexcept { return learn_ != nullptr && learn_->on(); }

private:
    struct Hit {
        ui::Rect rect;
        std::string action;
    };

    [[nodiscard]] const ui::ViewModel::MasterTabView& view() const noexcept { return model_.master_tab(); }
    [[nodiscard]] juce::String label_of(std::size_t track) const;
    [[nodiscard]] juce::Colour colour_of(std::size_t track) const;
    void apply_layout();
    void refresh(bool force);
    void after_change();
    void panic_release();
    [[nodiscard]] juce::String look_of(const MasterPart& part) const;
    [[nodiscard]] juce::String learn_key() const;
    [[nodiscard]] juce::String learn_tag(const std::string& action) const;
    void apply_learn_mode();
    void build_hits();
    [[nodiscard]] std::vector<MasterPart*> parts() const;

    ui::ViewModel& model_;
    ui::MasterUi ui_;
    ui::MasterLayout layout_;
    ui::MasterPickLayout pick_layout_;
    ui::BottomHeight height_ = ui::BottomHeight::normal;
    ui::LearnSession* learn_ = nullptr;
    const engine::Mapping* mapping_ = nullptr;
    double now_ms_ = 0.0;
    double panic_down_ms_ = -1.0;
    bool panic_held_fired_ = false;

    std::array<std::unique_ptr<MasterPart>, static_cast<std::size_t>(MasterPart::Kind::pick_title) + 1>
        fixed_parts_; // by Kind, comp_head .. pick_title
    std::vector<std::unique_ptr<MasterPart>> picks_;           // the picker's choices
    std::unique_ptr<MasterPart> pick_cancel_;
    std::array<std::unique_ptr<ValueControl>, ui::master_ctl_count> knobs_;
    std::unique_ptr<SliderKnob> level_folded_;
    std::unique_ptr<SliderKnob> cue_mix_folded_; // issue #221 (ADR 0248): CUE MIX at 64
    std::array<std::unique_ptr<ChoiceTile>, ui::master_switch_count> choices_;
    std::array<float, ui::master_ctl_count> knob_shown_{};
    std::array<int, ui::master_switch_count> choice_shown_{};

    std::vector<Hit> hits_;
    juce::String laid_key_;
    juce::String learn_key_;
};

} // namespace pun::app
