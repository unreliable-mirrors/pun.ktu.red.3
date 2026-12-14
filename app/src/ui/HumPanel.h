// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// HUM TO CLIP's preview (issue #356, ADR 0375): the notes found in a sung or
// hummed recording on a small piano roll, before a clip is made of them.
//
//   HUM TO CLIP  VOX HOOK  -> T01 LEAD                      9 NOTES · 2 BARS
//   C4 |  the clip's notes in the destination track's colour, named;     |
//      |  behind them what was sung, where and as high as it was sung    |
//   Scale  OFF  MAJOR  MINOR  PENTA MAJOR  PENTA MINOR  DORIAN  MIXOLYDIAN
//   Root   C  C#  D  D#  E  F  F#  G  G#  A  A#  B
//   Oct    -  +1  +     Strength ======     80%     AGAIN       KEEP
//
// - It opens on any ui::HumSource: TO CLIP in SHAPE (FrameComponent::
//   open_hum), and the live HUM (issue #357), which passes `on_again` to
//   record once more. The notes are found on a worker thread; the controls
//   work meanwhile.
// - KEEP writes a new clip on the selected track (one undo step) and closes;
//   AGAIN (and Esc) closes without writing. Another track picked meanwhile
//   in the TRACKS row, which stays in view, is the new destination.
// - SCALE, ROOT, OCT and STRENGTH are kept in the app's settings
//   (hum-settings.txt) for the next time.
// - MIDI learn: hum_scale, hum_root, hum_oct, hum_strength (a CC), hum_keep,
//   hum_again (a press); they act while the preview is open.
//
// No part takes keyboard focus: the track can be played while it is open.
// The logic is in pun/ui/hum_preview.hpp.

#include "Controls.h"

#include <pun/engine/input_mapping.hpp>
#include <pun/ui/hum_preview.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <filesystem>
#include <functional>
#include <memory>

namespace pun::app {

class HumPanel final : public juce::Component {
public:
    explicit HumPanel(ui::ViewModel& model);
    ~HumPanel() override;

    std::function<void(const juce::String& text, ui::MessageKind kind)> post_message;
    // Opened or closed: the frame shows or hides it.
    std::function<void(bool open)> on_open_changed;

    // The settings file: read now (missing: the defaults), written when the
    // preview closes with other choices. Empty: in memory only.
    void set_settings_file(std::filesystem::path file);
    void set_learn(ui::LearnSession* learn) noexcept { learn_ = learn; }
    void set_mapping(const engine::Mapping* mapping);

    // Opens on `source` (replacing what is open). `on_again` runs after
    // AGAIN has closed it (none: there is nothing to record again).
    void open(ui::HumSource source, std::function<void()> on_again = {});
    void keep();
    void again();
    // Closes without writing and without `on_again` (Esc, another set).
    void close();
    [[nodiscard]] bool is_open() const noexcept { return preview_.is_open(); }
    [[nodiscard]] const ui::HumPreview& preview() const noexcept { return preview_; }
    void set_choices(const ui::HumChoices& choices);
    // Debug (--demo-hum=finding): the worker's result is left waiting.
    void hold_finding(bool hold) noexcept { hold_ = hold; }

    // The selected track, as the row shows it ("T01 LEAD") and its colour.
    void set_destination(const juce::String& label, juce::Colour colour);
    // Once per frame, open or not.
    void tick();
    // A learned control.
    void perform(ui::HumCtl ctl, const engine::AppAction& action);

    [[nodiscard]] const ui::HumPanelLayout& panel_layout() const noexcept { return layout_; }
    [[nodiscard]] TapButton& keep_button() noexcept { return keep_; }
    [[nodiscard]] TapButton& again_button() noexcept { return again_; }
    [[nodiscard]] TapButton& scale_button(std::size_t index) { return *scales_.at(index); }
    [[nodiscard]] TapButton& root_button(std::size_t index) { return *roots_.at(index); }
    [[nodiscard]] TapButton& oct_button(bool up) noexcept { return up ? oct_up_ : oct_down_; }
    [[nodiscard]] SliderKnob& strength_slider() noexcept { return strength_; }

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;

private:
    void refresh();
    void finish(); // closed: the frame hides it
    void save_choices();
    [[nodiscard]] bool learning() const noexcept { return learn_ != nullptr && learn_->on(); }

    ui::ViewModel& model_;
    ui::HumPreview preview_;
    ui::HumPanelLayout layout_;
    std::function<void()> on_again_;
    std::filesystem::path settings_file_;
    ui::LearnSession* learn_ = nullptr;
    const engine::Mapping* mapping_ = nullptr;
    juce::String learn_key_;
    juce::String destination_;
    juce::Colour colour_;
    bool hold_ = false;
    bool unsaved_ = false; // the choices changed since the file was written
    std::array<std::unique_ptr<TapButton>, engine::hum_scale_count> scales_;
    std::array<std::unique_ptr<TapButton>, 12> roots_;
    TapButton oct_down_{"-"};
    TapButton oct_up_{"+"};
    SliderKnob strength_;
    TapButton again_{"AGAIN"};
    TapButton keep_{"KEEP"};
};

} // namespace pun::app
