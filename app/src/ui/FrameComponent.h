// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The main window's content (ADR 0048, 0032; issue #76): the screen frame,
// drawn through a JUCE OpenGLContext. Every block is a placeholder with its
// name for now; the block issues fill them in.
//
// - Layout: ui::layout_frame (app/model), applied in resized().
// - Frame loop: a VBlankAttachment calls tick() at the display rate. tick()
//   updates the view model (draining the engine's events) and repaints
//   only the blocks whose text changed. With the GL context attached, a
//   repaint renders the dirty area into the context's cached frame buffer
//   on the GL thread, which then draws it to the screen.
// - Keys: F1-F4 the bottom-row switcher (tap latches, hold peeks), TAB the
//   INSTRUMENT / SCENES views. Everything else is left to the computer
//   keyboard source listening on the window (the instrument keys).
// - Diagnostics: measure_frames() times the frame loop; save_snapshot()
//   renders the frame to a PNG.

#include "AssignMode.h"
#include "Chain.h"
#include "ExportPanel.h"
#include "HumPanel.h"
#include "FrameCapture.h"
#include "FromSetPanel.h"
#include "MappingsPanel.h"
#include "ClipBar.h"
#include "FreeKnob.h"
#include "GetVoices.h"
#include "PanelKnobs.h"
#include "KeymapEditor.h"
#include "LayerCache.h"
#include "LicencePanel.h"
#include "MacroKnobs.h"
#include "MasterTab.h"
#include "MidiFxRow.h"
#include "ModBrackets.h"
#include "Modulators.h"
#include "SaveSound.h"
#include "Scenes.h"
#include "SetSession.h"
#include "SoundIn.h"
#include "SoundLoader.h"
#include "SoundPicker.h"
#include "SpeechKit.h"
#include "SwitcherTiles.h"
#include "TopBar.h"
#include "TrackFx.h"
#include "TracksRow.h"
#include "Visuals.h"

#include <pun/platform/input_manager.hpp>
#include <pun/platform/recent_sounds.hpp>
#include <pun/platform/sound_file.hpp>
#include <pun/platform/take_library.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/feedback.hpp>
#include <pun/ui/help_topics.hpp>
#include <pun/ui/switcher.hpp>
#include <pun/ui/view_model.hpp>

#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_opengl/juce_opengl.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace pun::app {

// A named, empty block: a 1 px frame, its name and an optional live line.
class BlockPlaceholder final : public juce::Component {
public:
    BlockPlaceholder(juce::String name, juce::Colour colour, bool dim = false);

    void set_title(const juce::String& title);
    void set_detail(const juce::String& detail); // repaints only on a change
    void paint(juce::Graphics& g) override;

private:
    juce::String title_;
    juce::String detail_;
    juce::Colour colour_;
    bool dim_;
};

class FrameComponent final : public juce::Component,
                             public juce::FileDragAndDropTarget,
                             private juce::OpenGLRenderer,
                             private juce::Timer {
public:
    struct Options {
        ui::View view = ui::View::instrument;
        ui::BottomHeight bottom = ui::BottomHeight::normal;
        bool visuals = true;
        bool opengl = true;
        bool fullscreen = false; // full-screen visuals (VIS, F11)
        bool learn = false;      // start in MIDI learn (Ctrl+L)
        // debug: with --measure-frames, each block's paint time logged
        // (--measure-components, issue #204)
        bool measure_components = false;
        int measure_components_depth = 3; // --measure-components=<depth>: 0 the blocks only
        bool mappings = false;   // debug: MAPPINGS... open once the inputs are attached (--mappings, issue #181)
        // debug (issue #389): the frame on ui::demo_learn's made-up mapping,
        // for the session only (nothing saved); with demo_learn_target set,
        // MIDI learn on with that part picked, waiting for a control
        // (--demo-learn=waiting[:<app action>]); --demo-mappings opens
        // MAPPINGS... on it.
        bool demo_mapping = false;
        std::string demo_learn_target;
        // debug: ABOUT... open from the start (--demo-licence: on AGPLv3, issue
        // #210; --demo-about[=about|voices|notices|content|agpl]: on that tab, issue
        // #401; on voices with made-up voices, nothing read)
        bool licence = false;
        std::string demo_about;
        // debug: the logo menu (logo) or the ? held's menu (help) open, inside the
        // frame so a snapshot shows it (--demo-menu=logo|help, issue #382)
        std::string demo_menu;
        // debug: the set shown as named this and changed (unsaved), in the
        // logo's small line and the logo menu's head; nothing is saved
        // (--demo-set-name=<name>, issue #386)
        std::string demo_set_name;
        // debug: the recovery offer for a made-up set (ui::demo_settings) in
        // the top bar; nothing read, written or deleted (--demo-recover, issue #388)
        bool demo_recover = false;
        bool sounds = false;    // debug: SOUNDS... open on the selected track (--sounds, issue #182)
        bool sounds_mine = false; // debug: ... on its MINE tab (--sounds-mine, issue #195)
        bool sounds_instruments = false; // debug: ... on its INSTRUMENTS tab (--sounds-instruments, issue #245)
        bool save_sound = false; // debug: SAVE SOUND's box open (--save-sound, issue #194)
        bool get_voices = false; // debug: GET VOICES... open (--get-voices, issue #394)
        // debug: SOUNDS... open on the selected track, importing this .sfz or
        // .dspreset (--import=<file>, issue #199)
        std::filesystem::path import_file;
        bool demo_tracks = false; // debug: 14 tracks in every state (--demo-tracks)
        bool demo_solo = false;   // debug: with demo_tracks, 01 and 04 soloed (--demo-solo, #177)
        // debug: the selected track as an empty track in a SOUND IN phase, and
        // RECENT SOUNDS rows (--demo-sound-in=<phase>)
        std::optional<ui::SoundInDemo> demo_sound_in;
        // debug: a generated sound on the selected track in a SHAPE state
        // (--demo-shape=<state>)
        std::optional<ui::ShapeDemo> demo_shape;
        // debug: the keymap editor open on the demo keymap, its zones sounding
        // (--demo-keymap, issue #201; implies --demo-shape=keymap)
        bool demo_keymap = false;
        // --demo-keymap=drag (issue #202): and the selected zone's Key Hi
        // edge dragged to and fro (frame timing while dragging)
        bool demo_keymap_drag = false;
        // debug: a MIDI FX chain on the selected track, a detail or a strip
        // open (--demo-midi-fx=<state>, issue #84)
        std::optional<ui::MidiFxDemo> demo_midi_fx;
        // debug: a sound and a clip on the selected track in a CLIP BAR state
        // (--demo-clip-bar=<state>, issue #85)
        std::optional<ui::ClipBarDemo> demo_clip_bar;
        // debug: effects and channel settings on the selected track, TRACK FX
        // latched (--demo-track-fx=<state>, issue #86)
        std::optional<ui::TrackFxDemo> demo_track_fx;
        // debug: this panel focused ("trackfx_fx2", "midifx_fx1", "shape_fm"), its K
        // tags held (--demo-panel-knobs=<id>, issue #236, #237)
        std::optional<std::string> demo_panel_knobs;
        // debug: MASTER (F4) latched in a state: engine settings, meters and GR
        // in the view state, the cue pair (--demo-master=<state>, issue #87)
        std::optional<ui::MasterDemo> demo_master;
        // debug: a modulator bank in the engine, MODULATORS (F3) latched, outputs
        // drawn from the settings (--demo-modulators=<state>, issue #120)
        std::optional<ui::ModulatorsDemo> demo_modulators;
        // debug: scenes and clips in the engine, SCENES shown, launches in the
        // polled view (--demo-scenes=<state>, issue #88)
        std::optional<ui::ScenesDemo> demo_scenes;
        // debug: a SONG CHAIN over the scenes demo's scenes, its position from the
        // clock (--demo-chain=<state>, issue #146; implies --demo-scenes=grid)
        std::optional<ui::ChainDemo> demo_chain;
        // debug: the EXPORT panel open over the chain, and (render) an export
        // running, started again when one ends (--demo-export=open|render,
        // issue #160; implies --demo-chain=playing)
        std::string demo_export;
        // debug: the hum preview open on a made-up melody (--demo-hum=notes|
        // minor|none|finding, issue #356; track: on the selected track's sound;
        // sing|ready|waiting|recording, issue #357)
        std::optional<ui::HumDemo> demo_hum;
        // debug: the FROM SET panel open on a made-up set written to a temp file
        // (--demo-from-set=pick|browse|hear|confirm|copied, issue #450)
        std::string demo_from_set;
        // debug, tests: exports go to this folder instead of the set's
        // exports folder (--export-folder=<path>)
        std::filesystem::path export_folder;
        // debug: music in the view state, KEYS held and the VISUALS block in a
        // state (--demo-visuals=<state>, issue #89)
        std::optional<ui::visuals::Demo> demo_visuals;
        // Where the VISUALS choice (GIF, look, rate, ...) is kept until sets
        // exist (issue #89); none: not kept.
        juce::File visuals_settings;
    };

    FrameComponent(ui::ViewModel& model, Options options);
    ~FrameComponent() override;

    // Called once, the first time the frame paints (startup timings).
    std::function<void()> on_first_paint;
    // Called every frame after the view model's update (the app polls the
    // device adapter here).
    std::function<void(double now_ms)> on_tick;
    // The logo's set menu (issue #79).
    std::function<void()> on_open_settings;
    std::function<void()> on_open_utility;
    // Alt+Enter (issue #99, ADR 0121): the window toggles borderless
    // full-screen. Seen first, whatever holds the keys.
    std::function<void()> on_toggle_fullscreen_window;
    // HELP (issue #366, ADR 0402, 0405): whether the SETTINGS window shows, and
    // how the manual opens (unset: in the default browser, off the message
    // thread; tests set it).
    std::function<bool()> settings_shown;
    std::function<void(const std::string& url)> open_url;
    // What is on screen for HELP, its topic, and the ? itself.
    [[nodiscard]] ui::HelpSituation help_situation();
    void open_help();
    // Debug (--demo-help-tap, issue #387): only the message a tap on ? posts
    // (MANUAL: <topic>), for the topic on screen; no browser opens.
    void show_help_message();
    // Help and feedback (issue #382, ADR 0408): the logo menu's and the ?
    // held's items, and their app actions. The app gives the audio device's
    // part of the system block (driver type, rate, buffer; empty: no device)
    // and the log file; tests set the rest: the clipboard (unset: the
    // system's) and the file manager (unset: the OS shows the file).
    std::function<ui::SystemInfo()> audio_info;
    // ABOUT...'s RUNNING (issue #401, ADR 0421): the driver, the device's
    // names, rate, block and the MIDI inputs open (unset: from audio_info).
    std::function<ui::RunningInfo()> running_info;
    std::function<juce::File()> log_file;
    std::function<void(const std::string& text)> copy_text;
    std::function<void(const juce::File& file)> show_file;
    void feedback(ui::FeedbackItem item);
    // The system block as REPORT A BUG copies it.
    [[nodiscard]] std::string system_block() const;

    // Issue #79: the input manager feeds the KEYS readout, runs the bar's
    // learned MIDI controls and MIDI learn; learned bindings are saved to
    // `mapping_file`. detach_inputs() before the manager goes.
    void attach_inputs(platform::InputManager& inputs, juce::File mapping_file);
    void detach_inputs();
    // Issue #81: SOUND IN loads through RECENT SOUNDS (its thread reads and
    // converts; the message thread publishes) and links reloaded takes to
    // the library. Not owned; detach_sounds() before they go.
    void attach_sounds(engine::Engine& engine, platform::TakeLibrary* library, platform::RecentSounds* recent);
    void detach_sounds();
    // Issue #85: KEEP and RECENT CLIPS in the CLIP BAR (the clip library's
    // thread). Not owned; nullptr before it goes.
    void attach_clips(platform::ClipLibrary* library);
    // Issue #140 (SETS): NEW, OPEN..., SAVE, SAVE AS... and the unsaved box,
    // on `engine` (not owned), the choosers starting in `folder`; OPEN
    // RECENT (issue #141) kept in `recent_file` (empty: in memory only).
    // detach_sets() before the engine goes (a save in flight finishes).
    // Autosave and recovery (issue #142) in `recovery.folder` (empty: off);
    // `clean`: a normal quit, which deletes the recovery file.
    void attach_sets(engine::Engine& engine, std::filesystem::path folder, std::filesystem::path recent_file = {},
                     SetSession::Recovery recovery = {});
    void detach_sets(bool clean = true);
    [[nodiscard]] SetSession* sets() noexcept { return sets_.get(); }
    // Issue #160: the EXPORT panel's choices kept in `settings_file` (empty:
    // in memory only).
    void attach_export(std::filesystem::path settings_file);
    [[nodiscard]] ExportPanel& export_panel() noexcept { return export_panel_; }
    // Issue #356 (ADR 0375): the hum preview's SCALE, ROOT, OCT and STRENGTH
    // kept in `settings_file` (empty: in memory only).
    void attach_hum(std::filesystem::path settings_file) { hum_panel_.set_settings_file(std::move(settings_file)); }
    // Opens the panel on a recording (SING, issue #357: its HumSource with
    // from = HumFrom::sing; `on_again` records once more). The CLIP BAR's HUM
    // key comes through toggle_hum.
    void open_hum(ui::HumSource source, std::function<void()> on_again = {});
    [[nodiscard]] HumPanel& hum_panel() noexcept { return hum_panel_; }
    // FROM SET (issue #450, ADR 0474): the panel in SHAPE's place (the
    // logo menu's FROM SET..., Ctrl+Shift+O, fromset_open).
    void open_from_set();
    [[nodiscard]] FromSetPanel& from_set() noexcept { return from_set_; }
    [[nodiscard]] bool export_open() const noexcept { return export_open_; }
    void set_export_open(bool open);
    // The window's close or Alt+F4: `quit` runs once the set is saved or let
    // go (at once without sets, or with no unsaved changes).
    void request_quit(std::function<void()> quit);
    [[nodiscard]] ClipBarComponent& clip_bar() noexcept { return clip_bar_; }
    [[nodiscard]] SoundInComponent& sound_in() noexcept { return sound_in_; }
    // SOUNDS... (issue #182): the factory sounds picker over the SOUND block.
    [[nodiscard]] SoundPickerPanel& sound_picker() noexcept { return sound_picker_; }
    void open_sounds();
    // SAVE SOUND (issue #194): the box on the selected track (open: SAVE).
    [[nodiscard]] SaveSoundPanel& save_sound() noexcept { return save_sound_; }
    void open_save_sound();
    // The keymap editor (issue #201): over the SOUND block, opened by SHAPE's
    // EDIT KEYMAP (or its learned control) on the selected track.
    [[nodiscard]] KeymapEditorComponent& keymap_editor() noexcept { return keymap_editor_; }
    void open_keymap_editor(engine::SoundSlot slot = engine::SoundSlot::a);
    // Where SAVE SOUND writes (--sounds-folder; default Documents\pun.ktu.red.3\sounds).
    void set_sounds_folder(std::filesystem::path folder);
    // Where packs install and INSTRUMENTS lists them (--packs-folder; default
    // Documents\pun.ktu.red.3\packs; issue #245).
    void set_packs_folder(std::filesystem::path folder);
    // GET VOICES... (issue #394, ADR 0416): over the SOUND block, opened from
    // SPEECH's VOICE list, the INSTRUMENTS tab or a learned control; its
    // index from --voices-index (default https://dl.ktu.red/voices/index.json).
    [[nodiscard]] GetVoicesPanel& get_voices() noexcept { return get_voices_; }
    void open_get_voices();
    void set_voices_index(std::string where) { get_voices_.set_index(std::move(where)); }
    [[nodiscard]] RecentSoundsComponent& recent_sounds() noexcept { return recent_; }
    // Loads into an engine track (a drop, a pick, OPEN FILE...).
    // `keep_zone`: into A over the track's sound (LOAD INTO A, issue #102).
    void load_file(const juce::File& file, std::size_t track, engine::SoundSlot into = engine::SoundSlot::a,
                   bool keep_zone = false);
    void load_recent(std::size_t row, std::size_t track, engine::SoundSlot into = engine::SoundSlot::a,
                     bool keep_zone = false);
    void open_file(std::size_t track, engine::SoundSlot into = engine::SoundSlot::a, bool keep_zone = false);
    // LOAD INTO A / B (issue #83, #102): RECENT SOUNDS shows in CONTEXT for
    // the track whose A or B the next pick (or OPEN FILE...) fills, the rest
    // of its zone kept; another track ends it.
    void start_load_into(engine::SoundSlot into);
    void end_load_into();
    void post_message(const juce::String& text, ui::MessageKind kind);
    [[nodiscard]] TopBarComponent& top_bar() noexcept { return top_bar_; }
    [[nodiscard]] TracksRowComponent& tracks_row() noexcept { return tracks_row_; }
    [[nodiscard]] MidiFxRowComponent& midi_fx_row() noexcept { return midi_fx_row_; }
    [[nodiscard]] TrackFxComponent& track_fx() noexcept { return track_fx_; }
    [[nodiscard]] MasterTabComponent& master_tab() noexcept { return master_tab_; }
    [[nodiscard]] ModulatorsComponent& modulators() noexcept { return modulators_; }
    [[nodiscard]] ScenesComponent& scenes() noexcept { return scenes_; }
    [[nodiscard]] ChainComponent& song_chain() noexcept { return chain_; }
    void toggle_view();
    void toggle_fullscreen();

    // Times the frame loop: `seconds` repainting only what changed, then
    // `seconds` repainting the whole frame every frame; `report` gets one
    // line per phase.
    void measure_frames(double seconds, std::function<void(const juce::String&)> report);

    // Renders the frame (software renderer) into a PNG.
    bool save_snapshot(const juce::File& file);
    // --snapshot-gl (issue #204): the components drawn by the OpenGL renderer, read back, with
    // the layers and with every part painted directly (<name>-direct.png); empty on failure,
    // else what was written and how the two differ.
    juce::String save_gl_snapshot(const juce::File& file);
    // --capture-frames (issue #205): spec.count frames of the visuals alone (the GL picture read
    // back, without the components over it; needs OpenGL) into spec.folder. The
    // UI clock steps 1 / spec.fps per frame (the visuals, the demo's music and every animation
    // read it), so the frames follow the rate exactly however long each takes to write.
    // done(summary or error, ok) once at the end; the clock is real again by then.
    void capture_frames(CaptureSpec spec, std::function<void(const juce::String&, bool)> done);

    [[nodiscard]] const ui::FrameLayout& frame_layout() const noexcept { return layout_; }

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    bool keyPressed(const juce::KeyPress& key) override;
    bool keyStateChanged(bool is_key_down) override;

    // juce::FileDragAndDropTarget (issue #81): a file over a TRACKS cell loads
    // into that track, anywhere else into the selected one; the target
    // inverts while the file is over it (DROP TO LOAD). Issue #245: a
    // .punk3pack anywhere installs (no track targeted). Issue #342 (ADR
    // 0371): a drop holding a .punk3 or .punset opens that set (the first;
    // ui::route_drop), whatever else is in it; DROP TO OPEN THE SET shows
    // across the frame while it is over.
    bool isInterestedInFileDrag(const juce::StringArray& files) override;
    void fileDragEnter(const juce::StringArray& files, int x, int y) override;
    void fileDragMove(const juce::StringArray& files, int x, int y) override;
    void fileDragExit(const juce::StringArray& files) override;
    void filesDropped(const juce::StringArray& files, int x, int y) override;

private:
    void tick();
    // While no vblank comes (minimised, display off), the timer ticks at
    // 10 Hz so the engine's queue keeps draining and the adapter is polled.
    void timerCallback() override;
    double last_tick_ms_ = 0.0;
    void apply_layout();
    // The row was raised: on a short window an open MIDI FX detail closes (issue #95).
    void make_room_for_bottom();
    void update_blocks(std::uint32_t dirty, double now_ms);
    void check_tab_release(double now_ms);
    void tab_press(ui::Tab tab, bool pressed, ui::Source source); // a click or a learned MIDI control (#154)
    [[nodiscard]] ui::Situation situation() const;

    // juce::OpenGLRenderer (GL thread): counts frames for measure_frames().
    void newOpenGLContextCreated() override;
    void renderOpenGL() override;
    void openGLContextClosing() override;

    ui::ViewModel& model_;
    Options options_;
    ui::FrameLayout layout_;
    ui::Switcher switcher_;
    ui::Situation situation_;
    // HELP (issue #366): a press anywhere in the frame marks the part
    // touched last (a listener on every child; the bar leaves it).
    ui::HelpArea help_area_ = ui::HelpArea::bottom;
    std::unique_ptr<juce::MouseListener> help_presses_;
    void help_pressed(const juce::Component* target);
    // Set-wide UNDO (issue #451): a pointer coming up anywhere in the frame
    // closes the undo step it held open (a drag is one step); Ctrl+Z / Ctrl+Y
    // and the UNDO / REDO actions (false: the stack doesn't answer, an old
    // route does); "UNDO . LABEL" in the message slot when one lands.
    std::unique_ptr<juce::MouseListener> undo_releases_;
    bool set_undo(bool redo);
    void show_undo_landed();
    // A link in the browser (open_url, else off the message thread), and
    // anything else the shell does, off it (issue #382).
    void launch_url(const std::string& url);
    static void in_shell(std::function<void()> fn);

    void apply_learned(const std::string& control, const std::string& app);
    // ADR 0206: in MIDI learn with no part picked, what a moved control or a
    // pressed key is mapped to (the learn strip's line, the part's flash).
    void what_is_mapped(const engine::ControlEvent& e);
    void open_mappings();
    // ABOUT... (issue #401; LICENCE..., issue #210) on `tab`.
    void open_about(ui::LicenceTab tab = ui::LicenceTab::about);
    void show_set_name(); // the logo's set name and dot (or --demo-set-name's, issue #386)
    void toggle_hum(); // the CLIP BAR's HUM (issue #360): opens the panel, or closes it
    [[nodiscard]] ui::HumTrackSound hum_track_sound();
    void raise_hum();
    [[nodiscard]] std::string take_clip_name(std::size_t engine_track) const;
    // hum_track_sound's last answer, good until one of these changes.
    struct HumSoundKey {
        std::uint64_t serial = 0;
        std::size_t track = 0;
        engine::SoundSlot slot = engine::SoundSlot::a;
        std::string label, name;
        bool operator==(const HumSoundKey&) const = default;
    };
    std::optional<HumSoundKey> hum_sound_key_;
    ui::HumSourceOf hum_sound_;
    std::string shown_control_; // WHAT'S MAPPED?'s control, while its line is fresh
    double shown_until_ms_ = 0.0;
    // An app action from the mapping (a learned control), to its block.
    void perform_app_action(const engine::AppAction& a);
    // Issue #131: a value action's 0..1 now (none: not a value action, or
    // its control is gone), for the free knob.
    [[nodiscard]] std::optional<float> knob_normal(const std::string& action);
    // Issue #239 (ADR 0279): a choice's or a switch's option now (none: not
    // one, or gone) and setting it, for the panel knobs. A block whose panels
    // list choices (#241 SHAPE, #242 MASTER and the modulator editor) adds
    // its actions to both.
    [[nodiscard]] std::optional<int> choice_index(const std::string& action);
    void set_choice(const std::string& action, int option);
    std::unique_ptr<FreeKnobController> free_knob_;
    // Issue #236 (ADR 0275): panel knobs. The knobs' order (the CCs each
    // MIDI input has sent, saved in the mapping); the input and channel of
    // the last CC (the message being handled); input names by (source,
    // device).
    std::unique_ptr<PanelKnobController> panel_knobs_;
    ui::KnobOrder knob_order_;
    std::string knob_input_;
    int knob_channel_ = 1;
    std::vector<std::pair<std::pair<std::uint32_t, std::uint32_t>, std::string>> input_names_;
    [[nodiscard]] std::string input_name(const engine::ControlEvent& e);
    [[nodiscard]] bool knob_learned(int channel, int cc) const;
    [[nodiscard]] std::optional<int> knob_number(const engine::AppAction& knob) const;
    [[nodiscard]] int knob_count() const;
    void save_knob_order(); // into the mapping (and its file) when it changed
public:
    [[nodiscard]] PanelKnobController& panel_knobs() noexcept { return *panel_knobs_; }
    [[nodiscard]] const ui::KnobOrder& knob_order() const noexcept { return knob_order_; }
private:
    std::unique_ptr<AssignOverlay> assign_; // issue #125: assign mode
    std::unique_ptr<MacroKnobController> macro_knobs_; // issue #128: K1-K8
    std::unique_ptr<ModBracketsDriver> brackets_; // issue #126: brackets on the targets
public:
    [[nodiscard]] AssignOverlay& assign() noexcept { return *assign_; }
    [[nodiscard]] ModBracketsDriver& brackets() noexcept { return *brackets_; }

private:
    void sound_action(const ui::SoundAction& action, bool pressed);
    void latch_context();
    void poll_recent();
    [[nodiscard]] std::optional<std::size_t> drop_target(int x, int y) const;
    void show_drop(std::optional<std::size_t> track);
    // Issue #342: the DROP TO OPEN THE SET banner, on or off, and where it shows.
    void show_drop_set(bool on);
    [[nodiscard]] juce::Rectangle<int> drop_set_banner() const;
    bool drop_set_ = false;

    platform::RecentSounds* recent_sounds_ = nullptr;
    std::vector<platform::RecentSound> recent_entries_;
    std::uint64_t recent_revision_ = ~0ull;
    std::unique_ptr<juce::FileChooser> chooser_;
    bool recent_shown_ = false;
    std::optional<std::size_t> load_into_;                   // the track LOAD INTO A / B is for
    engine::SoundSlot load_into_slot_ = engine::SoundSlot::b; // and the sound
    bool force_bottom_ = true;
    void apply_mapping(engine::Mapping mapping, const juce::String& done);
    // The input manager's mapping, handed to every block; no save, no message.
    void use_mapping(engine::Mapping mapping);

    TopBarComponent top_bar_;
    std::unique_ptr<SetSession> sets_; // issue #140
    void set_opened(ui::TrackList row);
    // The VISUALS (issue #89): the side columns, full-screen, the VIS strip.
    std::unique_ptr<VisualsController> visuals_;
    void open_gif_file();
    std::unique_ptr<juce::FileChooser> gif_chooser_;
    platform::InputManager* inputs_ = nullptr;
    juce::File mapping_file_;
    std::string suppress_control_; // just learned: its events wait a moment
    double suppress_until_ms_ = 0.0;
    TracksRowComponent tracks_row_;
    MidiFxRowComponent midi_fx_row_;
    ClipBarComponent clip_bar_; // CONTEXT on a track with a sound (issue #85)
    ui::ClipBarHeight bottom_;  // the bottom row's height: chosen, grown by REC (0056)
    double demo_clip_at_ms_ = -1.0; // --demo-clip-bar: its edits wait for the launches to land
    bool clip_shown_ = false;
    TrackFxComponent track_fx_; // F2 (issue #86)
    bool fx_shown_ = false;
    MasterTabComponent master_tab_; // F4 (issue #87)
    bool master_shown_ = false;
    ModulatorsComponent modulators_; // F3 (issue #120)
    bool mods_shown_ = false;
    [[nodiscard]] juce::String track_label(std::size_t engine_track) const;
    SpeechKit speech_kit_ = speech_kit();
    ui::SpeechWork speech_work_{speech_kit_.render}; // SPEECH's words (issue #353); before SHAPE, which asks it
    SoundInComponent sound_in_;
    RecentSoundsComponent recent_;
    SoundLoader loader_; // after sound_in_, whose SoundIn it reports to
    SoundPickerPanel sound_picker_; // SOUNDS... (issue #182)
    SaveSoundPanel save_sound_;     // SAVE SOUND (issue #194)
    GetVoicesPanel get_voices_;     // GET VOICES... (issue #394)
    KeymapEditorComponent keymap_editor_; // the keymap editor (issue #201)
    bool demo_keymap_opened_ = false;
    ScenesComponent scenes_; // the ■ row and the scene grid (issue #88)
    ui::ScenesDemoSetup demo_scenes_setup_;
    bool demo_scenes_shown_ = false;
    ChainComponent chain_; // CONTEXT in SCENES: the SONG CHAIN (issue #146)
    bool chain_shown_ = false;
    bool demo_chain_shown_ = false;
    ExportPanel export_panel_; // EXPORT, above the chain (issue #160)
    HumPanel hum_panel_;       // HUM TO CLIP's preview (issue #356)
    FromSetPanel from_set_;    // FROM SET (issue #450), in SHAPE's place
    std::unique_ptr<juce::FileChooser> from_set_chooser_;
    bool demo_from_set_opened_ = false;
    void show_from_set_demo(); // --demo-from-set
    std::optional<FromSetPlaying> demo_from_set_playing_;
    MappingsPanel mappings_;   // MAPPINGS... (issue #181)
    LicencePanel licence_;     // ABOUT... (issue #401, ADR 0421; LICENCE..., issue #210)
    bool demo_licence_opened_ = false;
    bool demo_menu_opened_ = false; // --demo-menu (issue #382)
    bool demo_recover_shown_ = false; // --demo-recover (issue #388)
    bool demo_hum_opened_ = false;
    bool export_open_ = false;
    bool demo_export_started_ = false;
    ui::ScenesUndoFocus undo_focus_; // Ctrl+Z in SCENES: the scenes or the chain (issue #147)
    int chain_undo_key_ = 0;         // the chain's undo key held (once per press)
    BlockPlaceholder bottom_content_;
    SwitcherTiles switcher_tiles_;

    juce::OpenGLContext gl_;
    std::unique_ptr<juce::VBlankAttachment> vblank_;
    bool painted_ = false;

    // Frame timing (measure_frames). frames_ and gl_thread_ are written on
    // the GL thread.
    struct Measure;
    std::unique_ptr<Measure> measure_;
    std::atomic<std::uint64_t> frames_{0};
    std::atomic<void*> gl_thread_{nullptr}; // the GL thread (a HANDLE on Windows, else its pthread_t)
    std::atomic<std::uint64_t> paints_{0};
    std::atomic<double> paint_ms_total_{0.0};
    std::atomic<double> paint_ms_max_{0.0};
    double paint_start_ms_ = 0.0;
    double paint_visuals_end_ms_ = 0.0;
    // The slowest paints of a measurement and the text-cache images each
    // made (issue #150). Written in paintOverChildren, read in the tick.
    struct SlowPaint {
        double ms = 0.0;
        std::uint64_t made = 0;
        double make_ms = 0.0;
        std::uint64_t cycles = 0; // the painting thread's CPU cycles (QueryThreadCycleTime)
        double visuals_ms = 0.0;  // of which the GL visuals (issue #204)
        std::uint64_t layers_made = 0; // layers (issue #204)
        std::uint64_t layers_drawn = 0;
        std::uint64_t layers_direct = 0;
    };
    std::atomic<bool> measuring_{false};
    std::mutex slow_mutex_;
    std::array<SlowPaint, 4> slow_{};
    std::uint64_t paint_made0_ = 0;
    double paint_make_ms0_ = 0.0;
    std::uint64_t paint_cycles0_ = 0;
    layer_cache::Stats paint_layers0_;
    bool force_full_repaint_ = false;
    // --measure-components (issue #204): a transparent probe above each
    // block marks the time; a probe's share is the block under it.
    class PaintProbe;
    std::vector<std::unique_ptr<PaintProbe>> probes_;
    struct ProbeTime {
        juce::Component* block = nullptr; // the frame: before the blocks (the visuals, the frame clear)
        juce::String name;
        double total_ms = 0.0;
        double max_ms = 0.0;
    };
    std::vector<ProbeTime> probe_times_;
    double probe_last_ms_ = 0.0;
    std::uint64_t probe_paints_ = 0;
    void probe_mark(juce::Component* block);
    void add_probes();
    juce::String probe_report(); // and resets
    // The frame's size for the GL thread (the visuals' areas are in it).
    std::atomic<int> gl_width_{0};
    std::atomic<int> gl_height_{0};
    bool gl_visuals_ = false; // the GL renderer draws the visuals (the areas are transparent)
    juce::File pending_gl_snapshot_;
    // --capture-frames (issue #205): the capture and the UI clock's time while it runs.
    std::unique_ptr<FrameCapture> capture_;
    double capture_clock_ms_ = 0.0;
    std::optional<juce::Image> capture_take();
};

} // namespace pun::app
