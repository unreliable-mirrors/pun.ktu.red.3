#pragma once

// SHAPE's controls (issue #83; ADR 0025, 0102): under the waveform, built
// from the 0102 primitives (tile and slider knobs, choice tiles, ON squares,
// tap buttons), in sections that flow into rows of 44 px targets, with a
// page button when the rows do not fit (ui::layout_shape_controls).
//
// - Zone edits (TIME, direction, loop, envelope, tape, filter, A/B) go to
//   `on_edit` (ShapeComponent publishes them once per frame, as a drag).
// - ROOT goes to the engine's root by hand through the view model (Fine
//   once per frame); REC / KEEP into A or B to the take (issue #98, #102);
//   LOAD INTO A / B to `on_load_into`.
// - MIDI learn: while learning, a tap picks a control (the children stop
//   taking the mouse) and the tags show; knobs are value actions (a CC sets
//   them, every move), the rest presses (perform()).
// No keyboard focus anywhere (0102). The logic is in pun/ui/shape_controls.hpp.

#include "Controls.h"

#include <pun/engine/input_mapping.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace pun::app {

class ShapeControls final : public juce::Component {
public:
    explicit ShapeControls(ui::ViewModel& model);
    ~ShapeControls() override;

    // An edited zone, to publish.
    std::function<void(const engine::SamplerZone& zone)> on_edit;
    // LOAD INTO A / B: the frame shows RECENT SOUNDS for that sound.
    std::function<void(engine::SoundSlot into)> on_load_into;

    void set_learn(ui::LearnSession* learn) noexcept { learn_ = learn; }
    void set_mapping(const engine::Mapping* mapping);

    // Once per frame: the zone as shown (pending edits included), the
    // selected track's playheads (tape left).
    void update(const engine::SamplerZone& zone, bool has_zone, std::size_t track, const std::vector<ui::Playhead>& heads);
    // A learned MIDI control: a value action sets a knob, a press acts.
    void perform(const ui::ShapeAction& action, const engine::AppAction& app);
    // Issue #131: a tile's or slider's value as 0..1, for the free knob;
    // none for other controls or an unavailable one.
    [[nodiscard]] std::optional<float> knob_normal(ui::ShapeCtl ctl) const;

    [[nodiscard]] engine::SoundSlot target() const noexcept { return target_; }
    void set_target(engine::SoundSlot target);
    // Issue #152 (ADR 0174): AMP | FILTER (issue #171: | FM), the envelope
    // the display and the A / D / S / R tiles edit. This view's state, not the set's: it stays
    // across tracks and sets. `on_env_view` tells SHAPE to redraw.
    [[nodiscard]] ui::EnvView env_view() const noexcept { return env_view_; }
    [[nodiscard]] ui::ShapeSoundView sound_view() const noexcept { return sound_view_; }
    void set_env_view(ui::EnvView env);
    std::function<void(ui::EnvView env)> on_env_view;
    [[nodiscard]] int page() const noexcept { return layout_.page; }
    [[nodiscard]] int pages() const noexcept { return layout_.pages; }
    void set_page(int page);
    [[nodiscard]] const ui::ShapeControlsLayout& controls_layout() const noexcept { return layout_; }
    [[nodiscard]] const ui::ShapeCtlStates& states() const noexcept { return states_; }
    [[nodiscard]] Control* control(ui::ShapeCtl ctl) const noexcept;
    [[nodiscard]] TapButton& page_button() noexcept { return page_; }

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;

private:
    [[nodiscard]] ui::ShapeCtlContext context() const;
    void edit(const engine::SamplerZone& zone);
    void value_changed(ui::ShapeCtl ctl, float value);
    void choice_changed(ui::ShapeCtl ctl, int index);
    void on_changed(ui::ShapeCtl ctl, bool on);
    void tapped(ui::ShapeCtl ctl);
    void apply(bool force);
    void apply_learn_mode();
    [[nodiscard]] bool learning() const noexcept { return learn_ != nullptr && learn_->on(); }
    [[nodiscard]] juce::String learn_tag(const std::string& action) const;
    [[nodiscard]] juce::String learn_key() const;

    ui::ViewModel& model_;
    ui::LearnSession* learn_ = nullptr;
    const engine::Mapping* mapping_ = nullptr;
    std::array<std::unique_ptr<Control>, ui::shape_ctl_count> controls_{};
    TapButton page_{"1/1"};
    ui::ShapeControlsLayout layout_;
    int page_wanted_ = 0;

    engine::SamplerZone zone_;
    bool has_zone_ = false;
    std::size_t track_ = 0;
    engine::SoundSlot target_ = engine::SoundSlot::a;
    ui::EnvView env_view_ = ui::EnvView::amp;
    // Issue #169: the sound shown is a sample or an oscillator (its
    // controls in the sample's places); a change lays the controls out again.
    ui::ShapeSoundView sound_view_;
    void sync_sound_view();
    ui::ShapeCtlStates states_{};
    ui::ShapeCtlStates shown_{}; // as last applied
    bool applied_ = false;
    engine::TimeMode time_mode_ = engine::TimeMode::speed;
    std::vector<ui::TapeLeft> tape_left_;
    std::optional<double> pending_cents_; // Fine, to the engine once per frame
    juce::String learn_key_;
};

} // namespace pun::app
