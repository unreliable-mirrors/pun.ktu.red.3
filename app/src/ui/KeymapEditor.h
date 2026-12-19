// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The keymap editor (issue #201, ADR 0233): over the SOUND block, opened by
// SHAPE's EDIT KEYMAP for a keymap sound; DONE or Esc goes back. The top bar,
// the TRACKS row and the MIDI FX row stay (the frame folds the bottom row to
// 64 on a short window while it is open).
//
// - The header: "A · KEYMAP · <NAME> · N ZONES OF 256", the info line
//   (SPEED 1, overlaps, missing samples), VEL AXIS LINEAR / BANDS, A / B,
//   DONE; compact (1280) the map's keys in view with ◀ ▶.
// - The map: keys across, velocity up; a tile per zone (a round-robin stack
//   as one tile with ■□ marks: a tap again selects the next member), its root
//   labelled and marked; the selected tile solid green over dimmed ones,
//   sounding tiles lavender (the playheads' keymap zones), overlaps hatched,
//   missing samples dashed red. Drawn once into an image (the tiles as they
//   are unselected); only the selected and sounding tiles are drawn over it,
//   and only the tiles whose look changed repaint. Compact: 40 keys, ◀ ▶ and
//   the overview strip (a tap moves the view there).
// - The key strip: a press plays the key at AUD VEL through the engine (a
//   note on, its release the note off); keys sounding light; the selected
//   zone's range bar and its layer's roots (dots). FOLLOW PLAY: a key played
//   here or on a keyboard selects what sounded; SET ROOT takes it as the root.
// - The selected zone: its wave (S..E, the loop, its X-Fade, the playhead),
//   its tabs (shown; dragging them is #202), the readout; the fields (Key Lo
//   / Hi, Root, Fine, SET ROOT, Vel Lo / Hi, Gain, Pan, PLAY RANGE, Round
//   Robin, Loop, X-Fade, Sample: a tap replaces it through a chooser;
//   VARISPEED, issue #262: the picked zones, dotted when mixed, a small V on
//   their tiles and "NO CACHED KEYS" in the readout); ◀ PREV
//   / NEXT ▶, FOLLOW PLAY, AUDITION, AUD VEL. A field edit republishes the
//   keymap (Keymap::make), only that zone changed, once per frame.
// - The shared row: SHAPE's controls (ShapeControls, in its keymap view: the
//   envelopes, the filter, FM, the direction, ...) on one row, its page
//   button the MORE; compact, the paged row's SHARED page.
// - MIDI learn: every control is a "keymap_..." app action (perform()).
//
// The editing actions (issue #202): the selected tile's edges drag on the
// map (44 px grab areas, snapped to keys and velocity steps; the map's image
// is drawn once without the dragged tile, which is drawn over it), the
// wave's S / E / L tabs drag (SHIFT: the nearest zero crossing); PICK ZONE /
// LAYER / STACK (group edits of Gain, Pan, Fine, X-Fade as offsets; the key
// and velocity fields ZONE ONLY); ADD ZONE... (armed: a tap on the map, then
// a file), a file dropped on the map (a new zone at that key, or onto a zone:
// REPLACE / ADD AS RR / CANCEL), on the wave (REPLACE); SPLIT KEY / VEL,
// MERGE ▶, a two-step DELETE. Every edit is a step of the set's UNDO (issue
// #457: Ctrl+Z; a drag or a knob turn one step; no UNDO button, ADR 0481).
// Every edit goes through apply_zones() (republished through Keymap::make);
// on_zones_edited sees every applied list. Files are read off the message
// thread (load_sample_file).
//
// No keyboard focus (Control, 0102). The maths is in pun/ui/keymap_edit.hpp.

#include "Controls.h"
#include "ShapeControls.h"

#include <pun/engine/input_mapping.hpp>
#include <pun/platform/sound_file.hpp>
#include <pun/ui/keymap_edit.hpp>
#include <pun/ui/shape.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <vector>

namespace pun::app {

class KeymapEditorComponent final : public juce::Component, public juce::FileDragAndDropTarget {
public:
    explicit KeymapEditorComponent(ui::ViewModel& model);
    ~KeymapEditorComponent() override;

    // EDIT KEYMAP: opens on `track`'s keymap in `slot` (the selected track's
    // zone as the view model has it). False when that sound isn't a keymap.
    bool open(std::size_t track, engine::SoundSlot slot = engine::SoundSlot::a);
    // DONE, Esc: pending edits go to the engine first.
    void close();
    [[nodiscard]] bool is_open() const noexcept { return open_; }
    // Opened or closed (the frame lays out again: the bottom row folds).
    std::function<void(bool open)> on_open_changed;
    std::function<void(const juce::String& text, ui::MessageKind kind)> post_message;
    // REPLACE...: the system chooser (async); tests set a stand-in that calls
    // back with the file "chosen".
    std::function<void(std::function<void(std::filesystem::path)> chosen)> choose_sample;
    // The engine's rate, for a replacing sample.
    std::function<double()> engine_rate;
    // Hook for #202: every zone list applied (an edit), before it is published.
    std::function<void(const std::vector<engine::KeymapZone>& zones)> on_zones_edited;

    void set_learn(ui::LearnSession* learn) noexcept;
    void set_mapping(const engine::Mapping* mapping);
    void set_track_label(const juce::String& name);
    // The notes held on the keyboards now (the KEYS view): a newly held one
    // is a played key (FOLLOW PLAY, SET ROOT).
    void set_keys(const ui::KeysView& keys);

    // Once per frame, after the view model's update.
    void tick(std::uint32_t dirty, double now_ms);
    // A learned control (a "keymap_..." app action).
    void perform(const engine::AppAction& action);
    [[nodiscard]] std::optional<float> knob_normal(std::string_view action) const;
    // Esc (and nothing else) closes it while open.
    bool key_pressed(const juce::KeyPress& key);

    // One edit, a new zone list for the keymap edited (a step of the set's
    // UNDO, "KEYMAP 01 A").
    void apply_zones(std::vector<engine::KeymapZone> zones);
    // A sample read (REPLACE..., ADD ZONE..., a drop; tests: waits for the
    // read and applies it).
    void finish_load();
    // A file dropped at (x, y) (as filesDropped): on the map a new zone at
    // that key, or onto a zone the REPLACE / ADD AS RR question; on the wave
    // REPLACE.
    void drop_file(const std::filesystem::path& path, juce::Point<int> at);
    // The drop's question (tests): open, and its answers.
    [[nodiscard]] bool asking_drop() const noexcept { return drop_.has_value(); }
    enum class DropAnswer : std::uint8_t { replace, round_robin, cancel };
    void answer_drop(DropAnswer answer);
    [[nodiscard]] Control* drop_button(DropAnswer answer) const noexcept;
    [[nodiscard]] ui::KeymapPick pick() const noexcept { return pick_; }
    [[nodiscard]] bool add_armed() const noexcept { return add_armed_; }
    [[nodiscard]] bool delete_armed() const noexcept { return del_armed_; }
    // --demo-keymap=drag: the selected zone's Key Hi edge dragged to and
    // fro, through the drag's own path (frame timing).
    void demo_drag(double now_ms);

    // juce::FileDragAndDropTarget.
    bool isInterestedInFileDrag(const juce::StringArray& files) override;
    void filesDropped(const juce::StringArray& files, int x, int y) override;

    // State, for the frame and the tests.
    [[nodiscard]] std::size_t track() const noexcept { return track_; }
    [[nodiscard]] engine::SoundSlot slot() const noexcept { return slot_; }
    [[nodiscard]] const std::vector<engine::KeymapZone>& zones() const noexcept { return zones_; }
    [[nodiscard]] const std::vector<ui::MapTile>& tiles() const noexcept { return tiles_; }
    [[nodiscard]] const std::vector<ui::Overlap>& overlaps() const noexcept { return overlaps_; }
    [[nodiscard]] std::size_t selected() const noexcept { return selected_; }
    void select(std::size_t zone);
    [[nodiscard]] ui::VelAxis vel_axis() const noexcept { return axis_; }
    void set_vel_axis(ui::VelAxis axis);
    [[nodiscard]] const ui::KeyView& key_view() const noexcept { return view_; }
    void set_key_view(ui::KeyView view);
    [[nodiscard]] const ui::KeymapEditLayout& editor_layout() const noexcept { return layout_; }
    [[nodiscard]] const ui::VelScale& scale() const noexcept { return scale_; }
    [[nodiscard]] bool follow() const noexcept { return follow_; }
    [[nodiscard]] bool set_root_armed() const noexcept { return set_root_; }
    [[nodiscard]] int aud_vel() const noexcept { return aud_vel_; }
    [[nodiscard]] const std::vector<bool>& sounding() const noexcept { return sounding_; }
    [[nodiscard]] Control* control(ui::KeymapCtl ctl) const noexcept;
    [[nodiscard]] ShapeControls& shared() noexcept { return *shared_; }
    void set_page(int page);
    // Where tile t is drawn, and key k on the strip (empty: not shown).
    [[nodiscard]] juce::Rectangle<int> tile_bounds(std::size_t t) const;
    [[nodiscard]] juce::Rectangle<int> key_bounds(int key) const;
    // The map's base image was drawn this many times (it is cached).
    [[nodiscard]] int map_draws() const noexcept { return map_draws_; }
    [[nodiscard]] bool wave_ready() const noexcept { return wave_.image.isValid(); }

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;

private:
    // Every edit: a step of the set's UNDO named by `tag` (a drag's or a
    // knob's frames fold into one: its merge key), published once a frame
    // (a tag that never merges: at once).
    void edit_zones(std::vector<engine::KeymapZone> zones, const ui::UndoTag& tag,
                    std::optional<std::size_t> select_after = std::nullopt);
    // An action's result: applied (a step named by `tag`), or its message.
    bool take(const ui::KeymapEdit& edit, const ui::UndoTag& tag);
    // An edited zone, published at the next tick; the edit waiting goes to
    // the engine first when this one is another step.
    void stage(const engine::SamplerZone& zone, const ui::UndoTag& tag);
    [[nodiscard]] ui::UndoTag tag_of(ui::KeymapCtl ctl, std::uint64_t gesture = 0) const;
    void message(const std::string& text, ui::MessageKind kind = ui::MessageKind::info);
    [[nodiscard]] std::vector<std::uint16_t> picked() const;
    [[nodiscard]] bool group_picked() const;                // more than one zone picked
    [[nodiscard]] bool zone_only(ui::KeymapCtl ctl) const;  // refused now ("ZONE ONLY")
    void refuse_zone_only(ui::KeymapCtl ctl);
    void end_gesture();
    std::uint64_t knob_gesture(ui::KeymapCtl ctl);
    void split(bool key);
    void merge();
    void delete_tapped();
    void choose_file(std::function<void(std::filesystem::path)> chosen);
    enum class LoadKind : std::uint8_t { replace, add, round_robin };
    void start_load(LoadKind kind, std::size_t zone, int key, const std::filesystem::path& path);
    void drag_to(juce::Point<int> p, bool shift);
    void end_drag();
    void place_drop_buttons();
    void paint_drop(juce::Graphics& g) const;
    void load_zone(const engine::SamplerZone& zone);
    void rebuild_map();
    void publish_pending();
    void apply_layout();
    void sync_controls(bool force);
    void apply_learn_mode();
    void value_changed(ui::KeymapCtl ctl, float value);
    void tapped(ui::KeymapCtl ctl);
    void on_changed(ui::KeymapCtl ctl, bool on);
    void choice_changed(ui::KeymapCtl ctl, int index);
    void play_key(int key, int vel, bool on);
    void played(int key, int vel, double now_ms);
    void audition();
    void play_range();
    void replace_sample();
    void poll_load();
    void step_view(int delta);
    void keep_selected_in_view();
    [[nodiscard]] bool learning() const noexcept { return learn_ != nullptr && learn_->on(); }
    [[nodiscard]] juce::String learn_tag(const std::string& action) const;
    [[nodiscard]] std::optional<std::size_t> selected_tile() const noexcept;
    [[nodiscard]] juce::String header_look() const;
    void update_images();
    void build_map_image(int columns, int rows, float scale);
    void build_strip_image(int columns, int rows, float scale);
    void build_overview_image(int columns, int rows, float scale);
    void update_wave(float scale);
    void paint_map_overlay(juce::Graphics& g) const;
    void paint_tile(juce::Graphics& g, std::size_t t, bool selected, bool lit) const;
    void paint_strip_overlay(juce::Graphics& g) const;
    void paint_wave(juce::Graphics& g) const;
    void paint_labels(juce::Graphics& g) const;
    void repaint_tile(std::size_t t);

    ui::ViewModel& model_;
    bool open_ = false;
    std::size_t track_ = 0;
    engine::SoundSlot slot_ = engine::SoundSlot::a;
    juce::String name_;

    engine::SamplerZone zone_;
    std::uint64_t serial_ = ~0ull;
    const engine::Keymap* keymap_ = nullptr; // the keymap zones_ came from
    std::vector<engine::KeymapZone> zones_;
    std::vector<ui::MapTile> tiles_;
    std::vector<ui::Overlap> overlaps_;
    std::size_t missing_ = 0;
    ui::VelScale scale_;
    ui::VelAxis axis_ = ui::VelAxis::linear;
    bool axis_chosen_ = false; // VEL AXIS tapped: kept across sizes
    ui::KeyView view_;
    std::size_t selected_ = 0;
    int page_ = 0;
    std::optional<engine::SamplerZone> pending_; // published at the next tick
    ui::UndoTag pending_tag_;                    // its step's name and merge key (issue #457)
    ui::KeymapEditLayout layout_;

    bool follow_ = true;
    bool set_root_ = false;
    int aud_vel_ = 80;
    std::vector<bool> sounding_;
    std::vector<int> sounding_keys_;
    std::vector<std::uint8_t> held_; // the keyboards' notes held at the last set_keys
    int last_velocity_ = 0;
    struct Follow {
        int key = 0;
        int vel = 0;
        double until_ms = 0.0;
    };
    std::optional<Follow> follow_note_; // the played key FOLLOW PLAY selects from, until its voices show
    int strip_key_ = -1;                // the key held on the strip
    struct Note {
        double at_ms = 0.0;
        int key = 0;
        int vel = 0;
        bool on = false;
    };
    std::vector<Note> notes_; // AUDITION's and PLAY RANGE's, due
    double now_ms_ = 0.0;

    std::array<std::unique_ptr<Control>, ui::keymap_ctl_count> controls_{};
    std::unique_ptr<ShapeControls> shared_;
    ui::LearnSession* learn_ = nullptr;
    const engine::Mapping* mapping_ = nullptr;
    juce::String learn_key_;

    // A sample read off the message thread: REPLACE (zone), ADD (key), ADD AS
    // RR (zone), for the keymap it was asked on.
    struct Load {
        LoadKind kind = LoadKind::replace;
        std::size_t zone = 0;
        int key = 60;
        const engine::Keymap* keymap = nullptr;
        std::future<platform::LoadedSound> result;
    };
    std::optional<Load> load_;

    // Issue #202: the editing state.
    ui::KeymapPick pick_ = ui::KeymapPick::zone;
    std::uint64_t next_gesture_ = 1;
    struct Knob {
        ui::KeymapCtl ctl = ui::KeymapCtl::count;
        std::uint64_t gesture = 0;
        std::vector<engine::KeymapZone> base; // the zones as it began (group offsets)
        double last_ms = 0.0;
        bool dragged = false;
    };
    std::optional<Knob> knob_;     // a knob turned (by the mouse, or MIDI within 600 ms)
    double refused_ms_ = -1e9;     // the last ZONE ONLY message
    bool add_armed_ = false;
    bool del_armed_ = false;
    double del_until_ms_ = 0.0;
    int last_key_ = -1;            // the key played last (SPLIT KEY)
    struct Drag {
        bool edge = true;          // an edge on the map, or a tab on the wave
        ui::ZoneEdge zone_edge = ui::ZoneEdge::none;
        ui::ZoneMarker marker = ui::ZoneMarker::none;
        std::vector<std::uint16_t> members;
        std::vector<engine::KeymapZone> base;
        juce::Point<int> from;
        bool moved = false;
        int value = -1;
        std::int64_t frame = -1;
        std::uint64_t gesture = 0;
    };
    std::optional<Drag> drag_;
    struct Drop {
        std::size_t zone = 0;
        const engine::Keymap* keymap = nullptr;
        std::filesystem::path path;
        juce::String text;
    };
    std::optional<Drop> drop_;
    std::array<std::unique_ptr<TapButton>, 3> drop_buttons_{};
    juce::Rectangle<int> drop_box_;
    bool demo_drag_ = false;
    std::unique_ptr<juce::FileChooser> chooser_;
    std::array<juce::String, ui::keymap_ctl_count> looks_{}; // each control as last applied

    // The cached images.
    struct MapImage {
        juce::Image image;
        std::uint64_t rev = 0; // what it shows: the tiles' revision
        ui::KeyView view;
        ui::VelAxis axis = ui::VelAxis::linear;
        int columns = 0;
        int rows = 0;
        bool for_drag = false; // drawn without the dragged tile (kept while it moves)
    };
    MapImage map_image_;
    MapImage strip_image_;
    MapImage overview_image_;
    std::uint64_t tiles_rev_ = 1;
    int map_draws_ = 0;
    struct Wave {
        const engine::Sample* sound = nullptr;
        int columns = 0;
        int rows = 0;
        juce::Image image;
    };
    Wave wave_;
    ui::WavePeaks peaks_;

    // What is drawn over the images now (repaints only what changed).
    std::optional<std::size_t> shown_selected_;
    std::vector<bool> shown_lit_;
    juce::String header_key_;
    juce::String readout_key_;
    juce::String strip_key_look_;
    juce::String wave_key_;
    double playhead_frame_ = -1.0;
};

} // namespace pun::app
