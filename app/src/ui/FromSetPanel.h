// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The FROM SET panel (issue #450, ADR 0474): another set, read-only, in
// SHAPE's place (the frame's SOUND block) at every size; the top bar, the
// TRACKS row (INTO: the selected track, a tap up top changes it), the MIDI FX
// row and the bottom row stay. CLOSE gives SHAPE back and closes the set.
//
// - Opened by the logo menu's FROM SET... (after OPEN RECENT), Ctrl+Shift+O,
//   or the fromset_open action. It starts on the recent sets (this set left
//   out, a missing one dim) with FILE... for a chooser; a set opened shows
//   its tracks as rows: track, sound A and B, TRACK FX, MIDI FX, its clips
//   ("+N" for what doesn't fit; a tap shows the next ones). ▲ ▼ move the
//   picked row, the view follows.
// - One tap hears and picks: a lavender frame on the item, the key that
//   copies it lit; a sound or a clip also plays through the preview (a
//   seam, Preview: issue #449's), solid while it plays. A tap on what plays,
//   or STOP, stops it. TRACK FX and MIDI FX tiles only pick.
// - The keys copy (FromSetSource::copy): COPY TRACK (into the selected
//   track when it's empty, else the first free one, named on the key),
//   TRACK OVER nn (✕ / ✓ first), SOUND, TRACK FX, MIDI FX, CLIP, ALL CLIPS
//   into the selected track; the line over them says what happened
//   (ui::from_set_note); UNDO takes the last copy back (ui::undo_from_set),
//   step by step.
// - MIDI learn: every key, ▲ ▼ and the item picks are "fromset_..." actions
//   (perform); a learn tap picks one.
//
// No part takes keyboard focus. The logic is in pun/ui/from_set_panel.hpp.

#include "Controls.h"
#include "FromSet.h"

#include <pun/engine/input_mapping.hpp>
#include <pun/ui/from_set_panel.hpp>
#include <pun/ui/recent_sets.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/tracks_row.hpp>
#include <pun/ui/view_model.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace pun::app {

// What the preview plays now (the other set's engine track; a sound or a
// clip), and how far through a clip's loop it is (0-1; a sound: 0).
struct FromSetPlaying {
    std::size_t track = 0;
    bool clip = false;
    engine::SoundSlot slot = engine::SoundSlot::a; // a sound's
    engine::ClipId id = engine::no_clip;           // a clip's (the other set's)
    double position = 0.0;
    bool starting = false; // preparing, or waiting for its quantize point: the mark dim
    friend bool operator==(const FromSetPlaying&, const FromSetPlaying&) = default;
};

class FromSetPanel final : public juce::Component {
public:
    explicit FromSetPanel(ui::ViewModel& model);
    ~FromSetPanel() override;

    // The preview (issue #449). Unset: a tap only picks. `sound` and `clip`
    // start one (the track's audio is loaded first; false: it didn't
    // start), `stop` stops it, `playing` says what plays now (asked once per
    // frame, after `update`; unset: what the panel started, until it stops
    // it), `reason` why the last tap was refused or its preview failed (the
    // note line says it).
    struct Preview {
        std::function<bool(const FromSetSource& source, std::size_t track, engine::SoundSlot slot)> sound;
        std::function<bool(const FromSetSource& source, std::size_t track, engine::ClipId clip)> clip;
        std::function<void()> stop;
        std::function<void()> update;
        std::function<std::optional<FromSetPlaying>()> playing;
        std::function<std::string()> reason;
    };
    void set_preview(Preview preview);
    // The real one (FromSetPreview, issue #449): the panel owns it, beside
    // its source (the first tap loads the track's audio into it), and fills
    // the seam with it.
    void attach_preview(engine::Engine& engine);
    [[nodiscard]] FromSetPreview* live_preview() noexcept { return live_preview_.get(); }

    // The TRACKS row (this set's): read, and edited by a copy and its UNDO.
    std::function<const ui::TrackList&()> this_row;
    std::function<void(const std::function<void(ui::TrackList&)>& edit)> edit_row;
    // The recent sets, newest first, and this set's file (left out).
    std::function<ui::RecentSetMenu()> recent_sets;
    std::function<std::filesystem::path()> current_set;
    // FILE...: the system chooser (async); tests stand in with one that
    // calls back with the file "chosen" (empty: cancelled).
    std::function<void(std::function<void(std::filesystem::path)> chosen)> choose_file;
    // Opened or closed: the frame shows or hides it (SHAPE comes back).
    std::function<void(bool open)> on_open_changed;

    void set_learn(ui::LearnSession* learn) noexcept { learn_ = learn; }
    void set_mapping(const engine::Mapping* mapping);

    // FROM SET...: opens on the recent sets (on the set open already, if one is).
    void open();
    // A set to browse (a recent one, FILE...'s): false when it can't be read
    // (the line says why; the list stays).
    bool open_set(const std::filesystem::path& path);
    // OTHER SET: back to the list (the set opened is let go).
    void other_set();
    // CLOSE, Esc: the preview stops, the set is let go, SHAPE comes back.
    void close();
    [[nodiscard]] bool is_open() const noexcept { return open_; }
    [[nodiscard]] bool browsing() const noexcept { return open_ && source_.is_open(); }
    [[nodiscard]] const FromSetSource& source() const noexcept { return source_; }

    // One tap on an item: picks it (and hears a sound or a clip).
    void tap(const ui::FromSetPick& item);
    // A copy key (TRACK OVER asks first; UNDO undoes).
    void press(ui::FromSetKey key);
    // TRACK OVER's ✓ (true) or ✕.
    void answer(bool replace);
    void undo();
    void stop_preview();
    // ▲ ▼: the picked row up or down (the view follows).
    void step_row(int delta);
    // A learned control.
    void perform(ui::FromSetCtl ctl, const engine::AppAction& action);
    // Once per frame: the selected track (INTO), the preview, learn mode.
    void tick();
    // Esc closes it (not while learning); true when it did.
    bool escape();

    // State, for the frame and the tests.
    [[nodiscard]] const ui::FromSetPick& pick() const noexcept { return pick_; }
    [[nodiscard]] const juce::String& note() const noexcept { return note_; }
    [[nodiscard]] bool asking() const noexcept { return asking_; }
    [[nodiscard]] std::size_t undo_steps() const noexcept { return undo_.size(); }
    [[nodiscard]] std::size_t first_row() const noexcept { return first_row_; }
    [[nodiscard]] const ui::FromSetInto& into() const noexcept { return into_; }
    [[nodiscard]] const std::optional<FromSetPlaying>& playing() const noexcept { return playing_; }
    [[nodiscard]] const ui::FromSetPanelLayout& panel_layout() const noexcept { return layout_; }
    [[nodiscard]] TapButton& key_button(ui::FromSetKey key) { return *keys_.at(static_cast<std::size_t>(key)); }
    [[nodiscard]] TapButton& stop_button() noexcept { return stop_; }
    [[nodiscard]] TapButton& other_button() noexcept { return other_; }
    [[nodiscard]] TapButton& close_button() noexcept { return close_; }
    [[nodiscard]] TapButton& file_button() noexcept { return file_; }
    [[nodiscard]] TapButton& answer_button(bool replace) noexcept { return replace ? yes_ : no_; }
    [[nodiscard]] TapButton& arrow_button(bool down) noexcept { return down ? down_ : up_; }
    // The recent sets listed (the picking screen).
    struct Listed {
        std::filesystem::path path;
        juce::String name;
        juce::String info;  // "7 TRACKS · 18 CLIPS · 124 BPM 4/4", or MISSING: ...
        juce::String date;  // "TODAY 18:02", "DEC 12"
        bool missing = false;
    };
    [[nodiscard]] const std::vector<Listed>& listed() const noexcept { return listed_; }
    // Where an item is drawn (panel coordinates; empty: not shown now), and
    // a recent set's row.
    [[nodiscard]] juce::Rectangle<int> item_bounds(const ui::FromSetPick& item) const;
    [[nodiscard]] juce::Rectangle<int> more_bounds(std::size_t row) const;
    [[nodiscard]] juce::Rectangle<int> listed_bounds(std::size_t index) const;
    [[nodiscard]] std::size_t clip_offset(std::size_t row) const;

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;

private:
    void show_list();
    void finish_open();
    void refresh();           // the buttons' looks
    void update_into();
    void start_preview(const ui::FromSetPick& item);
    void set_note(const juce::String& text, bool warn = false);
    void copy(const ui::FromSetRequest& request);
    void keep_in_view(std::size_t row);
    [[nodiscard]] bool learning() const noexcept { return learn_ != nullptr && learn_->on(); }
    [[nodiscard]] bool plays(const ui::FromSetPick& item) const;
    [[nodiscard]] juce::String this_track_label(std::size_t engine_track) const;
    void paint_header(juce::Graphics& g) const;
    void paint_list(juce::Graphics& g) const;
    void paint_grid(juce::Graphics& g) const;
    void paint_row(juce::Graphics& g, std::size_t row, std::size_t shown) const;
    void paint_clip(juce::Graphics& g, const ui::FromSetClip& clip, juce::Rectangle<int> r, juce::Colour colour,
                    bool picked, bool playing) const;

    ui::ViewModel& model_;
    FromSetSource source_;
    std::unique_ptr<FromSetPreview> live_preview_; // after source_: goes first
    Preview preview_;
    bool open_ = false;
    ui::FromSetPanelLayout layout_;
    ui::FromSetPick pick_;
    ui::FromSetInto into_;
    juce::String into_key_; // what into_ looked like when the keys were refreshed
    std::size_t first_row_ = 0;
    std::vector<std::size_t> clip_offsets_; // by row
    bool asking_ = false;
    juce::String note_;
    bool note_warn_ = false;
    struct Step {
        ui::FromSetUndo undo;
        std::string what; // the copy's note
    };
    std::vector<Step> undo_;
    std::optional<FromSetPlaying> playing_;
    std::vector<Listed> listed_;
    ui::LearnSession* learn_ = nullptr;
    const engine::Mapping* mapping_ = nullptr;
    juce::String learn_key_;

    TapButton stop_{"STOP"};
    TapButton other_{"OTHER SET"};
    TapButton close_{"CLOSE"};
    TapButton file_{"FILE..."};
    std::array<std::unique_ptr<TapButton>, ui::from_set_key_count> keys_;
    TapButton no_{juce::String(juce::CharPointer_UTF8("\xe2\x9c\x95"))};  // ✕
    TapButton yes_{juce::String(juce::CharPointer_UTF8("\xe2\x9c\x93"))}; // ✓
    TapButton up_{juce::String(juce::CharPointer_UTF8("\xe2\x96\xb2"))};  // ▲
    TapButton down_{juce::String(juce::CharPointer_UTF8("\xe2\x96\xbc"))}; // ▼
};

} // namespace pun::app
