// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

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
//   modulator's editor (issue #121, ADR 0158): the number, seven type squares
//   (a tap sets that type's defaults), the key settings, the two-step CLEAR;
//   the live scope; the type's choices (choice tiles) over its knobs (tile
//   knobs; ENV and NOTE too, issue #122: ENV in 5 columns, its Track a knob
//   in the top row); the target list (TargetList, issue #124; at 1280 x 220
//   behind the TARGETS toggle, the number). STEP (issue #123): Count and
//   Length over Glide and Retrig, and the tap grid (StepGrid) beside them.
//   SCENE (issue #259, ADR 0303): PAGE over Smooth, and its grid (SceneGrid:
//   DEFAULT, then a bar per scene) beside them; its tile says the current
//   scene and the value now.
// - A mini tile's tap selects and unfolds the row to 220; its ASN strip
//   selects and latches assign mode (issue #125: on_asn; the frame's
//   AssignOverlay), as ASN on a full tile does.
// - MIDI learn: every tile's ON, select and ASN, and PAGE; the editor's
//   choices (presses) and knobs (value actions, also free-knob targets), by
//   modulator (ui::ModAction).
// - Issue #128: a MACRO's tile names its knob (MACRO K2) and, until the
//   knob picks the value up, shows a hollow marker at the knob's place on
//   the output bar; MACRO's editor has the Knob choice PICKUP / JUMP.
// No part takes keyboard focus (Control, 0102). The logic is in
// pun/ui/modulators.hpp, unit tested.

#include "Controls.h"

#include <pun/engine/input_mapping.hpp>
#include <pun/ui/mod_targets.hpp>
#include <pun/ui/modulators.hpp>
#include <pun/ui/panel_knobs.hpp>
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

// A modulator's trace across `box` (its bottom 0, its top 1), `thick` px
// wide; TRACK FX draws TREMOLO's level on Rate MOD with it (issue #305).
void draw_trace(juce::Graphics& g, const ui::ModTrace& trace, juce::Rectangle<int> box, juce::Colour c, int thick = 2);

// A painted part of the tab.
class ModPart final : public Control {
public:
    // ed_*: the editor's number (at 1280 x 220 also the TARGETS toggle,
    // issue #124), its settings line, the scope, the placeholder for an
    // empty slot, the GATE tile (issue #299).
    enum class Kind { tile, info, page, height, ed_name, ed_summary, scope, ed_note, ed_gate };
    ModPart(ModulatorsComponent& owner, Kind kind, int index = 0);

    void paint(juce::Graphics& g) override;
    void set_look(const juce::String& look); // repaints only on a change
    [[nodiscard]] Kind kind() const noexcept { return kind_; }
    [[nodiscard]] int index() const noexcept { return index_; }
    // Where the press now held went down (none: no press, or a right-click).
    [[nodiscard]] std::optional<juce::Point<int>> down_at() const noexcept { return down_at_; }

private:
    void pointer_down(const juce::MouseEvent& e) override;
    void pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release) override;

    ModulatorsComponent& owner_;
    Kind kind_;
    int index_;
    juce::String look_;
    std::optional<juce::Point<int>> down_at_;
};

// STEP's tap grid (issue #123): one bar per step, its height the value, the
// playing step in a green outline, the beat marks under the bars. A press
// sets the step under the pointer to its height; a drag paints the steps it
// passes. Repaints only what changed: a step's column, the outline's two
// columns, the label line.
class StepGrid final : public Control {
public:
    StepGrid();

    // What it shows; repaints the parts that differ.
    void show(const std::array<float, engine::step_max_count>& values, std::size_t count, int playing, bool on, int touched);
    [[nodiscard]] const ui::StepGridLayout& grid() const noexcept { return grid_; }
    [[nodiscard]] int playing() const noexcept { return playing_; }
    [[nodiscard]] std::size_t count() const noexcept { return count_; }
    [[nodiscard]] float shown_value(std::size_t step) const noexcept { return values_[step]; }

    void paint(juce::Graphics& g) override;
    void resized() override;

    // Local coordinates.
    std::function<void(int x, int y)> on_press;
    std::function<void(int x, int y)> on_drag;
    std::function<void()> on_release;

private:
    void pointer_down(const juce::MouseEvent& e) override;
    void pointer_drag(const juce::MouseEvent& e) override;
    void pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release) override;
    void repaint_step(int step);

    ui::StepGridLayout grid_;
    std::array<float, engine::step_max_count> values_{};
    std::size_t count_ = 0;
    int playing_ = -1;
    bool on_ = true;
    int touched_ = -1;
};

// SCENE's grid (issue #259, ADR 0303): DEFAULT's bar first, then a bar per
// scene of the page in view, each a column whose fill height is its value;
// an unset scene's bar dotted at DEFAULT's height; the scene's number and
// name under its bar, in the scenes' green (scenes have no colour of their
// own yet, 0172); the current scene's bar lit (a green outline, its name
// inverted; DEFAULT's while no scene is current). A press sets the bar
// under the pointer to its height, a drag paints the bars it passes, a
// double-click sets a scene's bar back to unset. Repaints when what it
// shows changed.
class SceneGrid final : public Control {
public:
    struct Bar {
        juce::String number; // "03"; "" for DEFAULT
        juce::String name;   // "CHORUS"; "DEFAULT"
        std::optional<float> value; // none: unset (drawn at DEFAULT's height)
        friend bool operator==(const Bar&, const Bar&) = default;
    };
    SceneGrid();

    // What it shows: DEFAULT's value, the page's scenes, the lit bar (0:
    // DEFAULT; -1: none on this page), on, the touched bar (-1: none), the
    // label line's right part.
    void show(float default_value, std::vector<Bar> scenes, int lit, bool on, int touched, const juce::String& note);
    [[nodiscard]] const ui::SceneGridLayout& grid() const noexcept { return grid_; }
    [[nodiscard]] int lit() const noexcept { return lit_; }
    [[nodiscard]] std::size_t scenes_shown() const noexcept { return scenes_.size(); }
    [[nodiscard]] const Bar& shown(std::size_t i) const noexcept { return scenes_[i]; }
    [[nodiscard]] float default_value() const noexcept { return default_; }
    // How many bars fit the width (DEFAULT and the scenes a page).
    [[nodiscard]] std::size_t fit() const noexcept { return grid_.fit; }

    void paint(juce::Graphics& g) override;
    void resized() override;

    // Local coordinates.
    std::function<void(int x, int y)> on_press;
    std::function<void(int x, int y)> on_drag;
    std::function<void()> on_release;
    std::function<void(int x, int y)> on_double;

private:
    void pointer_down(const juce::MouseEvent& e) override;
    void pointer_drag(const juce::MouseEvent& e) override;
    void pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release) override;
    void double_tap(const juce::MouseEvent& e) override;

    ui::SceneGridLayout grid_;
    float default_ = 0.0f;
    std::vector<Bar> scenes_;
    int lit_ = -1;
    bool on_ = true;
    int touched_ = -1;
    juce::String note_;
};

// SCENE's PAGE (issue #259): the label line "Page 1/2", then ◂ and ▸, two
// halves of a 44 px tile; a tap on a half turns the page that way. A half
// that can't turn is dimmed; with one page the whole is.
class ScenePager final : public Control {
public:
    ScenePager();
    void show(std::size_t page, std::size_t pages); // 0-based page
    [[nodiscard]] std::size_t page() const noexcept { return page_; }
    [[nodiscard]] std::size_t pages() const noexcept { return pages_; }
    // The halves (local coordinates).
    [[nodiscard]] juce::Rectangle<int> half(int direction) const;
    void paint(juce::Graphics& g) override;

    std::function<void(int direction)> on_turn; // -1 ◂, +1 ▸

private:
    void pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release) override;
    std::size_t page_ = 0;
    std::size_t pages_ = 1;
};

// The selected modulator's target list (issue #124, ADR 0161): one row per
// assignment, in bank order: the target's colour stripe, its name and
// range in its units (or why it adds nothing, dimmed), the lavender range
// slider (ADR 0188: FROM and TO handles over -100..+100%, 0 in the middle;
// drag a handle sideways, or between them to move both; an inverted range
// hatched) with the current value right of it, SEL (at 400, for per-track
// targets) and the two-step bin (armed: a cross and a check). A vertical
// drag or the wheel scrolls; the head's pager shows the next rows. Repaints
// only the rows whose look changed.
class TargetList final : public Control {
public:
    // What a row shows.
    struct Shown {
        ui::ModTargetRow row;
        juce::Colour stripe;
        bool sel = false; // SEL shown
    };
    TargetList();

    // The rows from `first`, the whole list's count, the armed row, whether
    // the modulator is on (off: all at 40%).
    void show(std::vector<Shown> rows, std::size_t first, std::size_t count, std::optional<std::size_t> armed, bool on);
    [[nodiscard]] const ui::ModTargetListLayout& list_layout() const noexcept { return layout_; }
    [[nodiscard]] std::size_t first() const noexcept { return first_; }
    [[nodiscard]] std::size_t shown_rows() const noexcept { return rows_.size(); }
    [[nodiscard]] const Shown& shown(std::size_t i) const noexcept { return rows_[i]; }
    // A shown row's parts (local coordinates); `i` counts from the first shown.
    [[nodiscard]] ui::ModTargetRowLayout row_layout(std::size_t i) const;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;

    // `row` is the row in the whole list (bank order).
    // A press on a slider: the handle grabbed (TO for both), the free knob's target.
    std::function<void(std::size_t row, ui::ModHandle handle)> on_range_touch;
    std::function<void(std::size_t row, const engine::ModRange& range)> on_range; // dragged
    std::function<void(std::size_t row, ui::ModRowZone zone)> on_tap; // a toggle, the bin, the cross, the check
    std::function<void(int rows)> on_scroll;
    std::function<void()> on_page;

private:
    void pointer_down(const juce::MouseEvent& e) override;
    void pointer_drag(const juce::MouseEvent& e) override;
    void pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release) override;
    [[nodiscard]] juce::String row_look(std::size_t i) const;
    [[nodiscard]] juce::String head_look() const;
    void paint_row(juce::Graphics& g, std::size_t i) const;
    [[nodiscard]] std::optional<std::size_t> row_at(juce::Point<int> p) const;

    ui::ModTargetListLayout layout_;
    std::vector<Shown> rows_;
    std::vector<juce::String> looks_;
    juce::String head_;
    std::size_t first_ = 0;
    std::size_t count_ = 0;
    std::optional<std::size_t> armed_;
    bool on_ = true;
    // The gesture: the row and zone pressed, a range drag or a scroll.
    enum class Drag { none, range, scroll };
    Drag drag_ = Drag::none;
    std::optional<std::size_t> down_row_; // in the whole list
    ui::ModRowZone down_zone_ = ui::ModRowZone::none;
    ui::ModRangeGrab grab_ = ui::ModRangeGrab::none; // what the press took
    engine::ModRange down_range_{};                  // the range at the press
    ui::Rect down_track_;                            // its row's track
    int scrolled_ = 0; // rows a vertical drag has scrolled so far
};

class ModulatorsComponent final : public juce::Component {
public:
    explicit ModulatorsComponent(ui::ViewModel& model);
    ~ModulatorsComponent() override;

    // HEIGHT (64 -> 220 -> 400) and a tap on a mini tile (back to 220).
    std::function<void()> on_height;
    std::function<void()> on_unfold;
    // A step pressed or painted on the tap grid: it becomes the free knob's
    // target (its value action, issue #123).
    std::function<void(const std::string& action)> on_knob_touch;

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
    // A shown step's column for the free knob's tag (tab coordinates); none
    // when the action isn't a step on the grid shown.
    [[nodiscard]] std::optional<juce::Rectangle<int>> knob_rect(const std::string& action) const;
    // Issue #238 (ADR 0275): the editor as a panel for the knobs: the open
    // modulator's ("mod_m03"; ui::mod_knob_panel: with its type and choices,
    // issue #242), none for an empty slot. Tab coordinates: the editor and
    // the 2 px round it is its area while it shows; its tiles' rects (a
    // choice tile's tag in its label row), the type squares' row (the tag on
    // the last square's top right corner, clear of its text), STEP's steps'
    // columns from the grid's label line (the tags sit there, never over a
    // bar).
    [[nodiscard]] std::vector<ui::KnobPanel> knob_panels() const;
    // Issue #242 (ADR 0279): the open modulator's type (by
    // ui::mod_editor_types), a choice's option or MACRO's Knob (0 PICKUP, 1
    // JUMP), for the panel knobs; none: not one, or not of its type.
    [[nodiscard]] std::optional<int> choice_index(const ui::ModAction& action) const;
    // Sets it to option `option`, as a tap on it would (a type: that type's
    // defaults, as its square).
    void set_choice(const ui::ModAction& action, int option);
    // Assign mode (issue #125): a tap on a tile's ASN (or a learned ASN
    // press) after it selected the modulator.
    std::function<void(std::size_t modulator)> on_asn;
    // Issue #127: a long press on a tile's ASN (one-shot assign mode), after
    // it selected; a learned ASN pad's press and release (the hold). Unset
    // on_asn_pad: a learned press calls on_asn.
    std::function<void(std::size_t modulator)> on_asn_hold;
    std::function<void(std::size_t modulator, bool pressed)> on_asn_pad;
    // Issue #128 (macro_knobs.hpp): MACRO's Knob choice was tapped (or its
    // learned press came): PICKUP (false) or JUMP for the modulator; the
    // frame writes it into the mapping (Mapping::macro_jump), which the
    // choice shows. Unset: the choice shows the tap only.
    std::function<void(std::size_t modulator, bool jump)> on_macro_jump;
    // The hollow PICKUP marker on a MACRO's tile (its knob's place, 0..1);
    // none: no marker. Read each frame.
    std::function<std::optional<float>(std::size_t modulator)> pickup_hint;
    // Where taps reach the tab while assigning (tab coordinates): the tiles,
    // PAGE, HEIGHT and GATE (its settings are targets, issue #299). A modulator's ASN zone (none when its tile isn't
    // shown). STEP's shown steps as targets (their value actions).
    [[nodiscard]] std::vector<juce::Rectangle<int>> assign_pass_rects() const;
    [[nodiscard]] std::optional<juce::Rectangle<int>> asn_rect(std::size_t modulator) const;
    [[nodiscard]] std::vector<std::pair<std::string, juce::Rectangle<int>>> assign_extra() const;
    [[nodiscard]] StepGrid& step_grid() noexcept { return *grid_; }
    [[nodiscard]] SceneGrid& scene_grid() noexcept { return *scene_grid_; }   // issue #259
    [[nodiscard]] ScenePager& scene_pager() noexcept { return *pager_; }
    [[nodiscard]] TargetList& target_list() noexcept { return *list_; }
    // The track colours for the list's stripes (the TRACKS row's); unset:
    // the palette by engine track.
    std::function<juce::Colour(std::size_t track)> track_colour;
    [[nodiscard]] const ui::StepPainter& step_painter() const noexcept { return painter_; }

    [[nodiscard]] const ui::ModulatorsUi& tab_ui() const noexcept { return ui_; }
    [[nodiscard]] const ui::ModulatorsLayout& tab_layout() const noexcept { return layout_; }
    [[nodiscard]] ModPart& tile(std::size_t modulator) noexcept { return *tiles_[modulator]; }
    [[nodiscard]] ModPart& part(ModPart::Kind kind) noexcept;
    // The editor's parts (by mod_editor_types; by control).
    [[nodiscard]] TapButton& type_button(std::size_t i) noexcept { return *types_[i]; }
    [[nodiscard]] DeleteButton& clear_button() noexcept { return *clear_; }
    [[nodiscard]] ChoiceTile* choice(ui::ModCtl ctl) noexcept { return choices_[static_cast<std::size_t>(ctl)].get(); }
    [[nodiscard]] TileKnob* knob(ui::ModCtl ctl) noexcept { return knobs_[static_cast<std::size_t>(ctl)].get(); }
    // Issue #128: MACRO's Knob choice (PICKUP / JUMP; below Op, issue #441).
    [[nodiscard]] ChoiceTile& knob_mode() noexcept { return *knob_mode_; }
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
    // A still press held for the long press (issue #127): on a tile's ASN it
    // selects and calls on_asn_hold; elsewhere nothing (its release is then
    // a tap, as before).
    void part_long_pressed(const ModPart& part, juce::Point<int> at);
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
    void paint_gate(juce::Graphics& g, const ModPart& part) const;
    // Issue #299: the GATE's page shows in place of the type's settings; its
    // tile shows (at 1280 not while CLEAR, armed, has its check there).
    [[nodiscard]] bool gate_page() const noexcept;
    [[nodiscard]] bool gate_tile_shown() const noexcept;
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
    std::array<std::unique_ptr<ModPart>, 8> fixed_; // info .. ed_gate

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
    std::unique_ptr<ChoiceTile> knob_mode_; // issue #128: MACRO's PICKUP / JUMP
    [[nodiscard]] bool jumps(std::size_t modulator) const noexcept;
    void refresh_knob_mode();
    [[nodiscard]] juce::String tile_type(std::size_t modulator) const; // "LFO", "MACRO K2"
    [[nodiscard]] int hint_key(std::size_t modulator, int length) const; // the marker's pixel; -1: none
    engine::ModulatorSettings shown_{};   // the selected modulator's settings the controls show
    std::size_t shown_selected_ = 0;
    std::unique_ptr<StepGrid> grid_;      // STEP's tap grid (issue #123)
    ui::StepPainter painter_;
    void step_touched(int before);
    // SCENE's grid and PAGE (issue #259).
    std::unique_ptr<SceneGrid> scene_grid_;
    std::unique_ptr<ScenePager> pager_;
    ui::ScenePainter scene_painter_;
    void scene_touched(int before);
    void follow_scenes();     // the page size from the grid, the page following the current scene
    void show_scene_grid();   // into the grid and PAGE (each frame)
    [[nodiscard]] std::size_t scene_count() const noexcept { return model_.scenes().scenes.size(); }
    // A shown bar's column (tab coordinates; from the label line down with
    // `with_label`); none when it isn't shown.
    [[nodiscard]] std::optional<juce::Rectangle<int>> scene_bar_rect(std::size_t bar, bool with_label) const;
    // The bar (0 DEFAULT, 1.. the page's scenes) of a SCENE action: Default,
    // or a scene's bar in view; none otherwise.
    [[nodiscard]] std::optional<std::size_t> scene_bar_of(const ui::ModAction& action) const;
    // The target list (issue #124).
    std::unique_ptr<TargetList> list_;
    ui::ModTargetBin bin_;
    std::vector<ui::ModTargetRow> rows_; // the selected modulator's, this frame
    std::int64_t values_rev_ = -1;       // the trace revision the list's values were taken at
    void refresh_targets(); // the rows, the scroll and the bin, before the editor's key
    void show_targets();    // into the list (each frame)
    [[nodiscard]] bool targets_swapped() const noexcept; // 1280 x 220, the TARGETS toggle on
    [[nodiscard]] ui::Rect targets_rect() const noexcept; // where the list goes now (editor coordinates of the tab)

    std::vector<Hit> hits_;
    juce::String laid_key_;
    juce::String editor_key_;
    juce::String learn_key_;
};

} // namespace pun::app
