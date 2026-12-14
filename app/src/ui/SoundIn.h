// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The SOUND block's empty-track view, SOUND IN (issue #81; ADR 0021, 0048),
// and the bottom row's RECENT SOUNDS (0040, 0048).
//
// SoundInComponent fills the SOUND block:
// - on an empty track (and while its new sound loads, is analysed and is
//   LOADED): the source (a tap cycles, as the edit strip's), the monitor,
//   the live level (dB numbers and flat bars per side), LOAD (RECENT SOUNDS
//   in CONTEXT), the big REC tile (issue #98: a tap starts, a tap stops and
//   keeps; elapsed, time left, the 30 s cap) and KEEP 1 / 2 / 4 BARS beside
//   it (armed: 40% fill on the beat, ARMED and the beat squares steady; one
//   that does not fit is crossed out with its reason);
//   under it the state line (LISTENING, NOTHING TO KEEP, ANALYZING... with
//   its checklist, LOADED) and the red error line;
// - once the track has a sound: SHAPE (ShapeComponent, issue #82: the
//   waveform; its controls are issue #83), opened by itself after LOADED;
// - a file dragged over: the block inverts, DROP TO LOAD.
// RecentSoundsComponent fills CONTEXT on an empty track: one row per kept
// take, newest first (name, bars, root, when), then OPEN FILE...; a tap loads
// at once (no OK, no confirm); a swipe, the wheel or the arrows scroll.
//
// No part takes keyboard focus (Control, 0102). Every part is an app action
// MIDI learn binds (ui::SoundAction); while learning, a tap picks it. The
// logic is in pun/ui/sound_in.hpp, unit tested.

#include "Controls.h"
#include "Shape.h"

#include <pun/engine/input_mapping.hpp>
#include <pun/ui/sound_in.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <functional>
#include <memory>

namespace pun::app {

// A part painted by its owner (like the row's tiles), repainted only when
// its look string changes.
class OwnedTile final : public Control {
public:
    using Painter = std::function<void(juce::Graphics&, const OwnedTile&)>;
    using Press = std::function<void(const OwnedTile&, const juce::MouseEvent&)>;
    using Drag = std::function<void(const OwnedTile&, const juce::MouseEvent&)>;
    using Release = std::function<void(const OwnedTile&, const juce::MouseEvent&, ui::PressGesture::Release)>;

    OwnedTile(int kind, int index, Painter painter);

    void paint(juce::Graphics& g) override;
    void set_look(const juce::String& look);
    [[nodiscard]] int kind() const noexcept { return kind_; }
    [[nodiscard]] int index() const noexcept { return index_; }

    Press on_press;
    Drag on_drag;
    Release on_release;

private:
    void pointer_down(const juce::MouseEvent& e) override;
    void pointer_drag(const juce::MouseEvent& e) override;
    void pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release) override;

    int kind_;
    int index_;
    Painter painter_;
    juce::String look_;
};

class SoundInComponent final : public juce::Component {
public:
    enum Part { source, monitor, keep, load, rec, osc, sounds, speech }; // osc: issue #169; sounds: #182; speech: #353

    explicit SoundInComponent(ui::ViewModel& model);
    ~SoundInComponent() override;

    // LOAD: the frame shows RECENT SOUNDS in CONTEXT.
    std::function<void()> on_load;
    // SOUNDS... (issue #182, here and in SHAPE): the frame opens the picker.
    std::function<void()> on_sounds;
    // A take from SHAPE that kept nothing (issue #102, a failure), a take
    // with a silent side (issue #295, info): the message slot.
    std::function<void(const std::string& text, ui::MessageKind kind)> on_message;

    void set_learn(ui::LearnSession* learn) noexcept
    {
        learn_ = learn;
        shape_->set_learn(learn); // SHAPE's handles and controls (issue #83)
    }
    void set_mapping(const engine::Mapping* mapping);
    // The selected track's number, name and colour (the TRACKS row's).
    void set_track_label(const juce::String& number, const juce::String& name, juce::Colour colour);
    // A file is over the frame and would load into the selected track.
    void set_drop(bool over);
    [[nodiscard]] bool drop() const noexcept { return drop_; }

    // Once per frame, after the view model's update.
    void tick(std::uint32_t dirty, double now_ms);
    // A learned control or key (acts on the press): REC, a KEEP, the
    // source, the monitor, LOAD, OSC.
    void perform(const ui::SoundAction& action, bool pressed);

    [[nodiscard]] ui::SoundIn& sound_in() noexcept { return sound_in_; }
    [[nodiscard]] const ui::SoundIn& sound_in() const noexcept { return sound_in_; }
    [[nodiscard]] bool showing_sound_in() const noexcept { return showing_sound_in_; }
    [[nodiscard]] OwnedTile& part(Part part, int index = 0) noexcept;
    [[nodiscard]] const ui::SoundInLayout& block_layout() const noexcept { return layout_; }
    // SHAPE (issue #82): the block once the track has a sound.
    [[nodiscard]] ShapeComponent& shape() noexcept { return *shape_; }

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;

private:
    void apply_layout();
    void refresh();
    void paint_part(juce::Graphics& g, const OwnedTile& tile) const;
    void pressed(const OwnedTile& tile);
    [[nodiscard]] juce::String look_of(const OwnedTile& tile) const;
    [[nodiscard]] std::string action_of(const OwnedTile& tile) const;
    [[nodiscard]] bool learning() const noexcept { return learn_ != nullptr && learn_->on(); }
    [[nodiscard]] juce::String learn_tag(const std::string& action) const;
    void paint_learn(juce::Graphics& g, juce::Rectangle<int> r, const std::string& action) const;
    [[nodiscard]] bool blink_on() const noexcept;
    [[nodiscard]] std::size_t track() const noexcept;
    [[nodiscard]] const ui::TrackView& track_view() const noexcept;

    void paint_level(juce::Graphics& g, juce::Rectangle<int> r) const;
    void paint_lines(juce::Graphics& g) const;

    ui::ViewModel& model_;
    ui::SoundIn sound_in_;
    ui::SoundInLayout layout_;
    ui::LearnSession* learn_ = nullptr;
    const engine::Mapping* mapping_ = nullptr;

    std::unique_ptr<OwnedTile> source_;
    std::unique_ptr<OwnedTile> monitor_;
    std::array<std::unique_ptr<OwnedTile>, 3> keeps_; // KEEP 1 / 2 / 4 BARS (issue #98)
    std::unique_ptr<OwnedTile> load_;
    std::unique_ptr<OwnedTile> rec_;   // REC (issue #98)
    std::unique_ptr<OwnedTile> osc_;   // OSC (issue #169)
    std::unique_ptr<OwnedTile> sounds_; // SOUNDS... (issue #182)
    std::unique_ptr<OwnedTile> speech_; // SPEECH (issue #353)
    std::unique_ptr<ShapeComponent> shape_;

    juce::String number_ = "01";
    juce::String name_ = "TRACK 01";
    juce::Colour colour_;
    bool drop_ = false;
    bool showing_sound_in_ = true;
    ui::SoundInText text_;
    juce::String header_key_;
    juce::String level_key_;
    juce::String lines_key_;
    double now_ms_ = 0.0;
    double beat_ms_ = 0.0;
    std::uint32_t last_bar_ = ~0u;
    std::uint32_t last_beat_ = ~0u;
};

class RecentSoundsComponent final : public juce::Component {
public:
    enum Part { rows, up, down, hum };

    RecentSoundsComponent();
    ~RecentSoundsComponent() override;

    // A tap on a row (its index in rows()), and on OPEN FILE....
    std::function<void(std::size_t row)> on_pick;
    std::function<void()> on_open_file;
    // HUM (issue #357): the CLIP BAR's key, here while the track has no sound
    // (learned as clip_hum).
    std::function<void()> on_hum;
    void set_hum_open(bool open);

    void set_learn(ui::LearnSession* learn) noexcept { learn_ = learn; }
    void set_mapping(const engine::Mapping* mapping);
    void set_rows(std::vector<ui::RecentRow> rows);
    // The status under the title: LOADING..., the folder, etc. (dim).
    void set_note(const juce::String& note);

    void tick(double now_ms, std::int64_t now_unix_ms);
    // recent_prev / recent_next / recent_load / recent_open_file.
    void perform(const ui::SoundAction& action, bool pressed);

    [[nodiscard]] const ui::RecentList& list() const noexcept { return list_; }
    [[nodiscard]] const ui::RecentLayout& list_layout() const noexcept { return layout_; }
    [[nodiscard]] OwnedTile& part(Part part) noexcept;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;

private:
    void apply_layout();
    void refresh();
    void pick(std::size_t item);
    void paint_rows(juce::Graphics& g, juce::Rectangle<int> r) const;
    void paint_arrow(juce::Graphics& g, juce::Rectangle<int> r, bool up) const;
    void paint_hum(juce::Graphics& g, juce::Rectangle<int> r) const;
    [[nodiscard]] bool learning() const noexcept { return learn_ != nullptr && learn_->on(); }
    [[nodiscard]] juce::String learn_tag(const std::string& action) const;

    ui::RecentList list_;
    ui::RecentLayout layout_;
    ui::LearnSession* learn_ = nullptr;
    const engine::Mapping* mapping_ = nullptr;
    std::unique_ptr<OwnedTile> rows_;
    std::unique_ptr<OwnedTile> up_;
    std::unique_ptr<OwnedTile> down_;
    std::unique_ptr<OwnedTile> hum_;
    bool hum_open_ = false;
    juce::String note_;
    std::int64_t now_unix_ms_ = 0;
    std::size_t drag_offset_ = 0;
    bool dragged_ = false;
    float wheel_ = 0.0f;
    juce::String header_key_;
};

} // namespace pun::app
