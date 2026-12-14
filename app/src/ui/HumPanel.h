// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The HUM panel (issues #356, #360; ADR 0375, 0382, 0385): the notes found in
// a sung or hummed recording on a small piano roll, before a clip is made of
// them. The CLIP BAR's HUM key (clip_hum) opens it.
//
//   HUM TO CLIP  VOX HOOK  -> T01 LEAD                      9 NOTES · 2 BARS
//   From   SING  1 2 4 8  TRACK SOUND    T02 BASS IS SELECTED: TAP TRACK SO...
//   C4 |  the clip's notes in the destination track's colour, named;     |
//      |  behind them what was sung, where and as high as it was sung    |
//   Scale  OFF  MAJOR  MINOR  PENTA MAJOR  PENTA MINOR  DORIAN  MIXOLYDIAN
//   Root   C  C#  D  D#  E  F  F#  G  G#  A  A#  B
//   Oct    -  +1  +     Strength ======     80%     AGAIN       KEEP
//
// - FROM, at the top. SING (issue #357, pun/ui/hum_sing.hpp) records the input
//   for 1, 2, 4 or 8 bars on the beat and then finds the notes; the roll shows
//   the count-in, the bars left and the recording as it grows. SING again (or
//   Esc) cancels it, AGAIN records once more. Without an input the roll says
//   what to do, with AUDIO SETTINGS where that is the way. The panel opens on
//   the FROM used last (open_last), SING the first time, and never records by
//   itself.
// - TRACK SOUND reads the recording in the selected
//   track's sound (open_track_sound, what the HUM key does). When there is
//   none (an oscillator, SPEECH, a keymap, nothing loaded) it is dim and the
//   panel says why where the roll would be. open() takes any
//   ui::HumSource, with `on_again` to record once more. The notes are found on a worker thread;
//   the controls work meanwhile.
// - Another track selected while it is open: the notes found stay (the track
//   is KEEP's destination) and the FROM row offers to read it; with nothing
//   found it is read at once (ui::HumPreview::follows).
// - KEEP writes a new clip on the selected track (one undo step) and closes;
//   AGAIN (and Esc) closes without writing. Another track picked meanwhile
//   in the TRACKS row, which stays in view, is the new destination.
// - SCALE, ROOT, OCT, STRENGTH, the FROM and SING's bars are kept in the app's settings
//   (hum-settings.txt) for the next time.
// - MIDI learn: hum_scale, hum_root, hum_oct, hum_strength (a CC), hum_keep,
//   hum_again, hum_track_sound, hum_sing, hum_bars_1 / 2 / 4 / 8 (a press);
//   they act while the panel is open, hum_sing also opens it.
//
// No part takes keyboard focus: the track can be played while it is open.
// The logic is in pun/ui/hum_preview.hpp.

#include "Controls.h"

#include <pun/engine/input_mapping.hpp>
#include <pun/ui/hum_preview.hpp>
#include <pun/ui/hum_sing.hpp>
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

    // The selected track as TRACK SOUND finds it now (the frame answers):
    // asked for on a tap, and once per frame while the panel is open.
    std::function<ui::HumTrackSound()> track_sound;
    // AUDIO SETTINGS, where SING has no input.
    std::function<void()> on_open_settings;

    // The settings file: read now (missing: the defaults), written when the
    // preview closes with other choices. Empty: in memory only.
    void set_settings_file(std::filesystem::path file);
    void set_learn(ui::LearnSession* learn) noexcept { learn_ = learn; }
    void set_mapping(const engine::Mapping* mapping);

    // Opens on `source` (replacing what is open). `on_again` runs after
    // AGAIN has closed it (none: there is nothing to record again).
    void open(ui::HumSource source, std::function<void()> on_again = {});
    // FROM: TRACK SOUND, also the HUM key: opens on the selected track's
    // recording. With none to read it opens with the reason; notes found
    // before are kept then (a message says why).
    void open_track_sound();
    // The HUM key: on the FROM used last. SING only shows itself.
    void open_last();
    void open_sing();
    // SING: records (opening the panel when it is closed); while it records,
    // cancels.
    void sing();
    void set_bars(std::uint32_t bars);
    [[nodiscard]] const ui::HumSinger& singer() const noexcept { return singer_; }
    [[nodiscard]] const ui::SingView& sing_view() const noexcept { return sing_view_; }
    // Debug (--demo-hum=waiting, recording): SING as it looks then.
    void demo_sing(const ui::SingView& view);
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
    [[nodiscard]] TapButton& track_sound_button() noexcept { return track_button_; }
    [[nodiscard]] TapButton& sing_button() noexcept { return sing_button_; }
    [[nodiscard]] TapButton& bars_button(std::size_t index) { return *bars_.at(index); } // 1, 2, 4, 8
    [[nodiscard]] TapButton& settings_button() noexcept { return settings_button_; }
    // Beside it: the track selected now, when it isn't the one read.
    [[nodiscard]] const juce::String& from_note() const noexcept { return from_note_; }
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
    void read(ui::HumTrackSound sound);
    void show_from(const ui::HumTrackSound& selected); // the FROM row
    void record(); // SING's start
    void tick_sing();
    void paint_sing(juce::Graphics& g, juce::Rectangle<int> area) const;
    void finish(); // closed: the frame hides it
    void save_choices();
    [[nodiscard]] bool learning() const noexcept { return learn_ != nullptr && learn_->on(); }

    ui::ViewModel& model_;
    ui::HumPreview preview_;
    ui::HumSinger singer_;
    ui::SingView sing_view_;
    bool demo_sing_ = false;
    ui::HumPanelLayout layout_;
    std::function<void()> on_again_;
    std::filesystem::path settings_file_;
    ui::LearnSession* learn_ = nullptr;
    const engine::Mapping* mapping_ = nullptr;
    juce::String learn_key_;
    juce::String destination_;
    juce::String from_note_;
    juce::Colour colour_;
    bool hold_ = false;
    bool unsaved_ = false; // the choices changed since the file was written
    std::array<std::unique_ptr<TapButton>, engine::hum_scale_count> scales_;
    std::array<std::unique_ptr<TapButton>, 12> roots_;
    TapButton sing_button_{"SING"};
    std::array<std::unique_ptr<TapButton>, 4> bars_;
    TapButton settings_button_{"AUDIO SETTINGS"};
    TapButton track_button_{"TRACK SOUND"};
    TapButton oct_down_{"-"};
    TapButton oct_up_{"+"};
    SliderKnob strength_;
    TapButton again_{"AGAIN"};
    TapButton keep_{"KEEP"};
};

} // namespace pun::app
