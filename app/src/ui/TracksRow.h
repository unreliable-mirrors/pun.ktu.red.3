// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The TRACKS row block (issue #80; ADR 0052, 0074, 0021): the row both views
// share, at the top of the centre column (88 px: 80 px cells and the 8 px
// position bar).
//
// - Cells (152 x 80): a colour stripe, number and name, a state line, the
//   8-segment meter and its source tag. The state reads by shape: dashed
//   (no sound yet), solid (a sound), double (recording), dotted (source
//   lost), red (an error); muted: a hollow meter; STOP ARMED: frame and
//   stripe blink on the beat; selected: the only filled cell. Everything
//   comes from the view model's state (ui::cell_look).
// - MUTE/SOLO (issue #290, ADR 0332): the button in the cell's top right
//   corner (50 x 50 with the stripe): empty (OFF), a filled M (MUTE) or a
//   filled S (SOLO); a tap goes OFF -> MUTE -> SOLO -> OFF and doesn't
//   select. Tracks another's solo silences dim (cell and meter, never red).
// - A tap elsewhere on the cell selects (the engine's selected track); a long press or
//   right-click opens the edit strip; a swipe or the wheel scrolls by whole
//   cells; the position bar is a map of every track (a tap brings one into
//   view); a selected track scrolled off screen pins a 44 x 80 tab.
// - + ADD enables the next of the engine's 16 tracks (listening on IN 1-2).
//   MUTE MODE and SOLO MODE are gone (ADR 0332): + ADD has their room.
// - The edit strip (the row turns into it): DONE, Name (typed: a capture
//   takes the keys only while typing), Colour, Source, Monitor, MUTE/SOLO,
//   Move ◀ ▶, DUPLICATE, the two-step delete.
// - DUPLICATE (issue #233, ADR 0268): the strip's button, Ctrl+D or the
//   learned track_duplicate copies the selected track into the lowest free
//   engine track, right after it on the row, named "BASS 2", in the first
//   unused colour, MUTED and selected (the strip, if open, follows it).
//   Deleting the copy is its undo.
// - Keys (from the frame): 1-8 the cells on screen, [ ] previous / next,
//   Shift+[ ] scroll 8, Ctrl+T add, Ctrl+D duplicate, Ctrl+R rename, Ctrl+M
//   mute, Ctrl+← → move, Ctrl+Del delete (then Enter / Esc), Esc
//   closes.
// - MIDI learn: every part is an app action (ui::RowAction); while learning,
//   a cell wears its tag and a tap picks it (SELECT; its button: MUTE/SOLO;
//   the strip's DUPLICATE too).
//
// No part takes keyboard focus (Control, 0102). The logic is in
// pun/ui/tracks_row.hpp, unit tested.

#include "Controls.h"

#include <pun/engine/input_mapping.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/tracks_row.hpp>
#include <pun/ui/view_model.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <functional>
#include <memory>
#include <vector>

namespace pun::app {

class TracksRowComponent;

// One part of the row, painted by the row (like the top bar's tiles).
class RowTile final : public Control {
public:
    enum class Kind {
        cell, add, pin, bar,
        done, name, colour, swatch, source, monitor, mute_solo, move_left, move_right,
        duplicate, // issue #233
    };
    RowTile(TracksRowComponent& owner, Kind kind, int index = 0);

    void paint(juce::Graphics& g) override;
    void set_look(const juce::String& look); // repaints only on a change
    [[nodiscard]] Kind kind() const noexcept { return kind_; }
    [[nodiscard]] int index() const noexcept { return index_; }

private:
    void pointer_down(const juce::MouseEvent& e) override;
    void pointer_drag(const juce::MouseEvent& e) override;
    void pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release) override;

    TracksRowComponent& owner_;
    Kind kind_;
    int index_;
    juce::String look_;
};

class TracksRowComponent final : public juce::Component {
public:
    explicit TracksRowComponent(ui::ViewModel& model);
    ~TracksRowComponent() override;

    std::function<void()> return_focus; // after typing a name
    std::function<void(const juce::String& text, ui::MessageKind kind)> post_message;

    // MIDI learn (the top bar's session) and the mapping the tags come from.
    // Not owned; call set_mapping again when it changes.
    void set_learn(ui::LearnSession* learn) noexcept { learn_ = learn; }
    void set_mapping(const engine::Mapping* mapping);

    // Once per frame, after the view model's update.
    void tick(std::uint32_t dirty, double now_ms);

    // A row action (a key, a learned MIDI control). Acts on the press.
    void perform(const ui::RowAction& action, bool pressed);
    // A key the frame passes on; true when the row used it.
    bool key_pressed(const juce::KeyPress& key);
    void key_state_changed();

    // The debug demo (--demo-tracks): 14 named tracks.
    void load_demo();
    // Issue #140: an opened set's row. Its edit strip and typing end, the
    // row scrolls home and its first track is selected.
    void set_row(ui::TrackList list);
    void scroll_to(std::size_t offset);
    // Issue #81: a file dragged over the frame would load into this engine
    // track (its cell inverts, DROP TO LOAD); none when no file is over.
    void set_drop_track(std::optional<std::size_t> engine_track);
    // The engine track of the cell under `p` (row coordinates), if any.
    [[nodiscard]] std::optional<std::size_t> engine_track_at(juce::Point<int> p) const;

    [[nodiscard]] const ui::TrackList& track_list() const noexcept { return tracks_; }
    // Issue #458: the row the set's UNDO holds and puts back (the view
    // follows its serial in tick()).
    [[nodiscard]] ui::TrackList& row_for_history() noexcept { return tracks_; }
    // Issue #182: a factory sound names its track ("": back to the default).
    void rename_track(std::size_t engine_track, std::string name);
    // Issue #450: FROM SET's copies and their UNDO edit the row in place (a
    // track put on it or taken off, renamed, coloured); the view stays.
    void edit_row(const std::function<void(ui::TrackList&)>& edit);
    [[nodiscard]] const ui::RowScroll& row_scroll() const noexcept { return scroll_; }
    [[nodiscard]] const ui::TracksRowLayout& row_layout() const noexcept { return layout_; }
    [[nodiscard]] bool strip_open() const noexcept { return strip_.open_for().has_value(); }
    [[nodiscard]] bool typing() const noexcept { return typing_.active(); }
    [[nodiscard]] std::optional<std::size_t> selected_position() const noexcept;
    [[nodiscard]] RowTile& cell(int slot) noexcept { return *cells_[static_cast<std::size_t>(slot)]; }
    [[nodiscard]] RowTile& part(RowTile::Kind kind, int index = 0) noexcept;
    [[nodiscard]] DeleteButton& delete_button() noexcept { return delete_; }

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;

    // RowTile's callbacks.
    void paint_tile(juce::Graphics& g, const RowTile& tile) const;
    void tile_pressed(const RowTile& tile, juce::Point<float> at);
    void tile_dragged(const RowTile& tile, float dx);
    void tile_released(const RowTile& tile, ui::PressGesture::Release release);
    void tile_long_pressed(const RowTile& tile);

private:
    class KeyCapture;
    friend class KeyCapture;

    void apply_layout();
    void refresh_looks();
    [[nodiscard]] juce::String look_of(const RowTile& tile) const;
    [[nodiscard]] std::size_t position_in_slot(int slot) const noexcept { return scroll_.offset() + static_cast<std::size_t>(slot); }
    [[nodiscard]] ui::CellLook cell_look_at(std::size_t position) const;
    [[nodiscard]] juce::Colour colour_at(std::size_t position) const;
    [[nodiscard]] std::optional<std::size_t> strip_position() const noexcept;
    [[nodiscard]] bool learning() const noexcept { return learn_ != nullptr && learn_->on(); }
    [[nodiscard]] juce::String learn_tag(const std::string& action) const;
    [[nodiscard]] bool blink_on() const noexcept;

    void select_position(std::size_t position);
    void toggle_mute(std::size_t position);
    void toggle_solo(std::size_t position);
    void cycle_mute_solo(std::size_t position); // ADR 0332
    void add_track();
    void duplicate_track(); // issue #233: the selected track (the strip's, if open)
    void open_strip(std::size_t position);
    void close_strip();
    void delete_strip_track();
    void move_strip_track(int direction);
    void begin_typing();
    void typing_key(const juce::KeyPress& key);
    void end_typing(bool commit);
    void message(const juce::String& text, ui::MessageKind kind = ui::MessageKind::info);

    // Painters.
    void paint_cell(juce::Graphics& g, juce::Rectangle<int> r, std::size_t position) const;
    void paint_add(juce::Graphics& g, juce::Rectangle<int> r, bool down) const;
    void paint_cell_button(juce::Graphics& g, juce::Rectangle<int> r, const ui::CellLook& l, juce::Colour fg,
                           juce::Colour dim_fg, juce::Colour fill) const;
    void paint_pin(juce::Graphics& g, juce::Rectangle<int> r) const;
    void paint_bar(juce::Graphics& g, juce::Rectangle<int> r) const;
    void paint_strip_part(juce::Graphics& g, juce::Rectangle<int> r, const RowTile& tile) const;
    void paint_learn(juce::Graphics& g, juce::Rectangle<int> r, const std::string& action) const;

    ui::ViewModel& model_;
    ui::TrackList tracks_;
    ui::RowScroll scroll_;
    ui::TracksRowLayout layout_;
    ui::EditStripLayout strip_layout_;
    ui::EditStripState strip_;   // open for an engine track
    ui::NameTyping typing_;
    ui::LearnSession* learn_ = nullptr;
    const engine::Mapping* mapping_ = nullptr;

    std::array<std::unique_ptr<RowTile>, ui::max_tracks> cells_;
    std::unique_ptr<RowTile> add_;
    std::unique_ptr<RowTile> pin_;
    std::unique_ptr<RowTile> bar_;
    std::vector<std::unique_ptr<RowTile>> strip_parts_; // done, name, colour, 8 swatches, source, monitor, mute/solo, move ◀ ▶, duplicate
    DeleteButton delete_;
    std::unique_ptr<KeyCapture> capture_;

    double now_ms_ = 0.0;
    double beat_ms_ = 0.0;
    std::uint32_t last_bar_ = ~0u;
    std::uint32_t last_beat_ = ~0u;
    std::size_t last_selected_ = ui::max_tracks;
    // Issue #458: the row's serial as last seen (a change since is an UNDO's
    // or a REDO's), the selected track's position then, and a selected track
    // such a change took off (not put back on while the selection moves on).
    std::uint32_t row_serial_ = 0;
    std::size_t selected_pos_ = 0;
    std::optional<std::size_t> left_row_;
    std::size_t drag_offset_ = 0;    // the scroll when a swipe began
    bool dragged_ = false;
    bool on_button_ = false;         // the press began on a cell's MUTE/SOLO button
    float wheel_ = 0.0f;             // wheel travel not yet a whole cell
    std::vector<int> held_keys_;     // row keys down (OS repeat is ignored)
    std::optional<std::size_t> drop_track_;
};

} // namespace pun::app
