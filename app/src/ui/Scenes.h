// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The SCENES view's grid (issue #88; ADR 0074, 0098-0100, 0107): the ■ STOP
// row and the scene grid under the TRACKS row, in SCENES (TAB).
//
// - The ■ row: a STOP per column (the track's clip stops at its quantize),
//   STOP ALL and PUT in the fixed column.
// - The grid: a 152 x 88 cell per track and scene (the TRACKS row's columns
//   and horizontal scroll), the launch column (▶, name, follow action,
//   status), then + SCENE / CAPTURE. Rows scroll by whole rows (wheel, a
//   swipe, PageUp / PageDown); a playing, pending or follow-next scene off
//   screen pins a tab to the launch column's edge (a tap scrolls there).
// - A tap on ▶ launches the scene; on a cell with a clip launches that cell
//   alone (an empty cell opens its clip list, issue #328: SceneClipList;
//   stopping is the ■ row's); in PUT mode
//   (P held, or latched: double tap or the tile) a tap points the cell at
//   the CLIP BAR's clip. A long press or right-click opens the scene strip
//   (on ▶ or the name) or the cell strip (on a cell), across the row.
// - Keys (from the frame, SCENES only): Shift+1-8 launch the rows on screen,
//   P PUT, Ctrl+. STOP ALL, Ctrl+I + SCENE, Ctrl+D DUP, Ctrl+R rename (the
//   strip's scene), Ctrl+Z / Ctrl+Y the last edited scene's undo / redo,
//   Ctrl+Shift+Z undo a delete, PageUp / PageDown, Esc / Enter for the strip.
// - MIDI learn: every part is an app action (ui::SceneAction); while
//   learning a tap picks it and the tags show.
//
// No part takes keyboard focus (Control, 0102). The logic is in
// pun/ui/scenes_view.hpp, unit tested.

#include "Controls.h"
#include "SceneClipList.h"

#include <pun/engine/input_mapping.hpp>
#include <pun/platform/clip_library.hpp>
#include <pun/ui/scene_clip_list.hpp>
#include <pun/ui/scenes_view.hpp>
#include <pun/ui/song_chain.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/tracks_row.hpp>
#include <pun/ui/view_model.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace pun::app {

class ScenesComponent;

// One painted part of the grid.
class ScenePart final : public Control {
public:
    enum class Kind { stop, stop_all, put, cell, play, info, add, capture, pin_top, pin_bottom, text };
    ScenePart(ScenesComponent& owner, Kind kind, int row = 0, int column = 0);

    void paint(juce::Graphics& g) override;
    void set_look(const juce::String& look); // repaints only on a change
    void mouseEnter(const juce::MouseEvent& e) override;
    void mouseExit(const juce::MouseEvent& e) override;
    [[nodiscard]] Kind kind() const noexcept { return kind_; }
    [[nodiscard]] int row() const noexcept { return row_; }
    [[nodiscard]] int column() const noexcept { return column_; }
    [[nodiscard]] const juce::String& look() const noexcept { return look_; }

private:
    void pointer_down(const juce::MouseEvent& e) override;
    void pointer_drag(const juce::MouseEvent& e) override;
    void pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release) override;

    ScenesComponent& owner_;
    Kind kind_;
    int row_;
    int column_;
    juce::String look_;
};

class ScenesComponent final : public juce::Component {
public:
    explicit ScenesComponent(ui::ViewModel& model);
    ~ScenesComponent() override;

    std::function<void(const juce::String& text, ui::MessageKind kind)> post_message;
    // A sideways swipe or Shift+wheel scrolls the TRACKS row (the columns are
    // its cells: one scroll for both).
    std::function<void(int cells)> scroll_tracks;
    std::function<void()> return_focus; // after typing a name
    // Issue #147: + CHAIN appended the strip's scene as step `index` (the
    // frame shows the chain at 400 with it selected).
    std::function<void(std::size_t index)> on_added_to_chain;
    // The undo focus shared with the SONG CHAIN (not owned; may be null).
    void set_undo_focus(ui::ScenesUndoFocus* focus) noexcept { undo_focus_ = focus; }

    // The TRACKS row's list and scroll (not owned): the columns.
    void set_row(const ui::TrackList* list, const ui::RowScroll* scroll) noexcept;
    void set_learn(ui::LearnSession* learn) noexcept
    {
        learn_ = learn;
        clip_list_.set_learn(learn);
    }
    void set_mapping(const engine::Mapping* mapping);

    // Once per frame, after the view model's update (while shown).
    void tick(std::uint32_t dirty, double now_ms);
    // A scene action (a key, a learned MIDI control, the mapping's scenes).
    void perform(const ui::SceneAction& action, bool pressed);
    bool key_pressed(const juce::KeyPress& key);
    void key_state_changed();
    // Debug (--demo-scenes): scroll, PUT, a strip open.
    void show_demo(const ui::ScenesDemo& demo, const ui::ScenesDemoSetup& setup);
    // Issue #140: another set was opened: the strips close, PUT ends, the
    // clipboard and the last edited scene are forgotten, the grid scrolls home.
    void set_opened();

    // Issue #328 (ADR 0362): a cell's clip list. A tap on an empty cell (or
    // its mapped scene_cell_<row>_<col>) opens it, while the grid shows. The
    // list is a child of this component until the frame adopts it
    // (addChildComponent): it covers its parent.
    [[nodiscard]] SceneClipList& clip_list() noexcept { return clip_list_; }
    // RECENT CLIPS (the clip library, not owned; may be null).
    void set_library(platform::ClipLibrary* library) noexcept { library_ = library; }
    // `current`: the cell's clip, marked (CHANGE CLIP, issue #329). False
    // when the grid isn't showing or there is no such scene.
    bool open_clip_list(engine::SceneId scene, std::size_t engine_track, engine::ClipId current = engine::no_clip);
    void close_clip_list();
    [[nodiscard]] bool clip_list_open() const noexcept { return clip_list_.is_open(); }
    [[nodiscard]] engine::SceneId clip_list_scene() const noexcept { return list_scene_; }
    [[nodiscard]] std::size_t clip_list_track() const noexcept { return list_track_; }
    // The list's controller actions (scene_list_<part>): a press, or a
    // value action's move (scene_list_turn).
    void perform_list(ui::ClipListAction action, bool pressed, float value = 0.0f, bool continuous = false);
    // HEAR in the list (issue #330): a row's clip looped with the cell
    // track's sound; a second tap (or scene_list_hear) stops it. It stops
    // when the list closes, at a pick, and when the engine stops it.
    void hear_row(std::size_t row);
    [[nodiscard]] const ui::ClipListHear& clip_list_hear() const noexcept { return hear_; }
    // The pointer over a part (an empty cell under it invites a pick).
    void part_hover(const ScenePart& part, bool over);

    // For tests.
    [[nodiscard]] const ui::ScenesLayout& scenes_layout() const noexcept { return layout_; }
    [[nodiscard]] const ui::RowScroll& scene_scroll() const noexcept { return scroll_; }
    [[nodiscard]] const ui::HoldLatch& put_mode() const noexcept { return put_; }
    [[nodiscard]] ScenePart& cell(int row, int column) noexcept;
    [[nodiscard]] ScenePart& play(int row) noexcept { return *plays_[static_cast<std::size_t>(row)]; }
    [[nodiscard]] ScenePart& info(int row) noexcept { return *infos_[static_cast<std::size_t>(row)]; }
    [[nodiscard]] ScenePart& stop(int column) noexcept { return *stops_[static_cast<std::size_t>(column)]; }
    [[nodiscard]] ScenePart& stop_all_part() noexcept { return *stop_all_; }
    [[nodiscard]] ScenePart& put_part() noexcept { return *put_tile_; }
    [[nodiscard]] ScenePart& add_part() noexcept { return *add_; }
    [[nodiscard]] ScenePart& capture_part() noexcept { return *capture_; }
    [[nodiscard]] ScenePart& pin(bool top) noexcept { return top ? *pin_top_ : *pin_bottom_; }
    enum class StripKind { none, scene, cell };
    [[nodiscard]] StripKind strip_kind() const noexcept { return strip_; }
    [[nodiscard]] engine::SceneId strip_scene() const noexcept { return strip_scene_; }
    // The strip's buttons by name ("len+", "then", "dup", "put", "paste"...).
    [[nodiscard]] TapButton* strip_button(const std::string& name) noexcept;
    [[nodiscard]] DeleteButton& strip_delete() noexcept { return delete_; }
    [[nodiscard]] bool typing() const noexcept { return typing_.active() || tempo_typing_.active(); }
    [[nodiscard]] engine::ClipId clipboard() const noexcept { return clipboard_; }
    [[nodiscard]] engine::SceneId last_edited() const noexcept { return last_edited_; }

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    void visibilityChanged() override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;

    // ScenePart's callbacks.
    void paint_part(juce::Graphics& g, const ScenePart& part) const;
    void part_down(const ScenePart& part);
    void part_dragged(const ScenePart& part, float dx, float dy);
    void part_released(const ScenePart& part, ui::PressGesture::Release release);
    void part_long_pressed(const ScenePart& part);
    [[nodiscard]] bool learning() const noexcept { return learn_ != nullptr && learn_->on(); }

private:
    class KeyCapture;
    friend class KeyCapture;
    struct Hit {
        ui::Rect rect;
        std::string action;
    };

    [[nodiscard]] const ui::ViewModel::ScenesView& view() const noexcept { return model_.scenes(); }
    [[nodiscard]] std::size_t track_count() const noexcept;
    [[nodiscard]] std::optional<std::size_t> engine_track_in(int column) const noexcept;
    [[nodiscard]] std::optional<std::size_t> scene_in(int row) const noexcept; // the scene index on row `row`
    [[nodiscard]] juce::Colour column_colour(int column) const;
    [[nodiscard]] bool blink_on() const noexcept;
    // Scene `index`'s launch column look, with the SONG CHAIN (issue #148).
    [[nodiscard]] ui::SceneRowLook row_look(std::size_t index) const;
    [[nodiscard]] engine::ClipId put_clip() const noexcept;
    [[nodiscard]] std::size_t scroll_count() const noexcept { return view().scenes.size() + 1; } // + SCENE

    void apply_layout();
    void build_parts();
    void refresh_looks();
    void layout_strip();
    void refresh_strip();
    void build_hits();
    [[nodiscard]] juce::String learn_tag(const std::string& action) const;
    [[nodiscard]] juce::String learn_key() const;

    void launch_row(std::size_t index);
    void cell_tapped(std::size_t scene_index, std::size_t engine_track);
    void put_into(std::size_t scene_index, std::size_t engine_track);
    void make_strip_buttons();
    void open_strip(StripKind kind, engine::SceneId scene, std::size_t engine_track);
    void open_scene_strip(engine::SceneId scene);
    void open_cell_strip(engine::SceneId scene, std::size_t engine_track);
    void close_strip();
    void strip_action(const std::string& name);
    void edit(engine::SceneId scene, const engine::SceneContents& contents);
    void scroll_rows(int rows);
    void bring_into_view(std::size_t index);
    void add_scene(bool capture);
    void undo_last(bool redo);
    void edited(engine::SceneId scene); // the last edited scene; the undo focus on the scenes
    void begin_typing();
    // Issue #340: a scene's TEMPO typed, as the top bar's; TEMPO and RAMP of
    // the open scene strip's scene, else the playing one (learned controls).
    void begin_tempo_typing();
    void perform_tempo(ui::SceneActionKind kind);
    void start_capture();
    void typing_key(const juce::KeyPress& key);
    void end_typing(bool commit);
    void message(const juce::String& text, ui::MessageKind kind = ui::MessageKind::info);

    // The clip list (issue #328).
    [[nodiscard]] ui::ClipList build_list() const;
    [[nodiscard]] juce::Rectangle<int> list_cell_rect() const; // in the list's coordinates
    void refresh_list();
    void poll_library();
    void pick_row(std::size_t row);
    void picked(const ui::ClipListRow& row, const engine::ClipContents* loaded);
    void list_move(int delta);
    [[nodiscard]] juce::String track_text(std::size_t engine_track) const; // "T02"

    void paint_cell(juce::Graphics& g, juce::Rectangle<int> r, const ScenePart& part) const;
    [[nodiscard]] int pinned_inset(int row) const noexcept;
    void paint_play(juce::Graphics& g, juce::Rectangle<int> full, int row) const;
    void paint_info(juce::Graphics& g, juce::Rectangle<int> full, int row) const;
    void paint_stop(juce::Graphics& g, juce::Rectangle<int> r, int column) const;

    ui::ViewModel& model_;
    const ui::TrackList* list_ = nullptr;
    const ui::RowScroll* row_scroll_ = nullptr;
    ui::LearnSession* learn_ = nullptr;
    const engine::Mapping* mapping_ = nullptr;
    ui::ScenesLayout layout_;
    ui::RowScroll scroll_;
    ui::HoldLatch put_;
    bool put_key_down_ = false;

    std::vector<std::unique_ptr<ScenePart>> cells_; // rows x max_tracks
    std::vector<std::unique_ptr<ScenePart>> plays_;
    std::vector<std::unique_ptr<ScenePart>> infos_;
    std::vector<std::unique_ptr<ScenePart>> stops_;
    std::unique_ptr<ScenePart> stop_all_;
    std::unique_ptr<ScenePart> put_tile_;
    std::unique_ptr<ScenePart> add_;
    std::unique_ptr<ScenePart> capture_;
    std::unique_ptr<ScenePart> pin_top_;
    std::unique_ptr<ScenePart> pin_bottom_;
    std::optional<ui::ScenePin> pinned_top_;
    std::optional<ui::ScenePin> pinned_bottom_;

    // The strips.
    StripKind strip_ = StripKind::none;
    engine::SceneId strip_scene_ = engine::no_scene;
    std::size_t strip_track_ = 0;
    std::vector<std::pair<std::string, std::unique_ptr<TapButton>>> strip_buttons_;
    std::unique_ptr<ScenePart> strip_text_; // the name being typed, "reads as", the cell's info
    DeleteButton delete_;
    ui::NameTyping typing_;
    ui::TempoTyping tempo_typing_; // issue #340
    std::unique_ptr<KeyCapture> capture_key_;
    engine::ClipId clipboard_ = engine::no_clip;
    engine::SceneId last_edited_ = engine::no_scene;
    ui::ScenesUndoFocus* undo_focus_ = nullptr;

    std::vector<Hit> hits_;
    juce::String learn_key_;
    double now_ms_ = 0.0;
    double beat_ms_ = 0.0;
    std::uint32_t last_beat_ = ~0u;
    std::uint32_t last_bar_ = ~0u;
    bool last_blink_ = false;
    std::size_t last_offset_ = ~std::size_t{0};
    std::uint32_t last_list_serial_ = ~0u;
    float wheel_ = 0.0f;
    bool dragged_ = false;
    std::size_t drag_rows_from_ = 0;
    int drag_cells_done_ = 0;
    std::vector<int> held_keys_;

    // The clip list (issue #328).
    SceneClipList clip_list_;
    engine::SceneId list_scene_ = engine::no_scene;
    std::size_t list_track_ = 0;
    engine::ClipId list_current_ = engine::no_clip;
    bool list_shift_ = false;
    ui::ClipListTurn list_turn_;
    platform::ClipLibrary* library_ = nullptr;
    std::uint64_t library_revision_ = ~0ull;
    std::vector<platform::RecentClip> library_entries_;
    std::vector<ui::ClipListRecent> recent_rows_;
    bool demo_recent_ = false;
    std::uint64_t load_serial_ = 0;
    ui::ClipListHear hear_; // issue #330
    std::optional<engine::HearStatus> demo_hear_; // --demo-scenes=hear: the engine's status, as if it ran
    int hover_row_ = -1;
    int hover_column_ = -1;
};

} // namespace pun::app
