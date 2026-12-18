// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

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
#include <pun/ui/slice_edit.hpp>
#include <pun/ui/speech_panel.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>
#include <pun/ui/warp_edit.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace pun::app {

class ShapeControls final : public juce::Component {
public:
    explicit ShapeControls(ui::ViewModel& model);
    ~ShapeControls() override;

    // The learn tag at a control's bottom right, and the 3 px frame of the one
    // waiting for a MIDI control (as SOUND IN's and the row's, 0052). SHAPE's
    // SpeechPanel draws it too (issue #353).
    static void learn_box(juce::Graphics& g, juce::Rectangle<int> r, const juce::String& tag, bool target);

    // An edited zone, to publish.
    std::function<void(const engine::SamplerZone& zone)> on_edit;
    // LOAD INTO A / B: the frame shows RECENT SOUNDS for that sound.
    std::function<void(engine::SoundSlot into)> on_load_into;
    // SOUNDS... (issue #182): the frame opens the factory sounds picker.
    std::function<void()> on_sounds;
    // SAVE SOUND (issue #194): the frame asks for the name and category.
    std::function<void()> on_save_sound;
    // Issue #186: a message for the top bar (SLICE TO CLIP's).
    std::function<void(const juce::String& text, ui::MessageKind kind)> post_message;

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
    // Issue #241 (ADR 0279): a choice's option lit now (0-based) or an ON
    // square's (0 OFF, 1 ON), for the panel knobs; none for other controls,
    // out of the view or unavailable (dotted: NO B, OSC). set_choice() sets
    // one as a tap on that option would (the envelope switch, Sound A / B and
    // SLICES' MODE change the view; PLAY into SLICES detects at once).
    [[nodiscard]] std::optional<int> choice_index(ui::ShapeCtl ctl) const;
    void set_choice(ui::ShapeCtl ctl, int option);
    // Issue #237 (ADR 0275): SHAPE's groups as panels for the knobs
    // (ui::shape_knob_panels), in this component's coordinates; none
    // without a zone.
    [[nodiscard]] std::vector<ui::KnobPanel> knob_panels() const;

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
    // Issue #444 (ADR 0466): the first page of a kind (A·B, SOURCE, TRACK), where there are pages.
    void show_page(ui::ShapePage kind);
    // Issue #353: what OSC A / OSC B offers while open, over the tile's row.
    void open_osc_strip(engine::SoundSlot slot);
    void close_osc_strip();
    void open_osc_strip_when_ready() noexcept { osc_strip_next_ = true; } // debug: OSC A's
    [[nodiscard]] bool osc_strip_open() const noexcept { return osc_strip_for_.has_value(); }
    [[nodiscard]] TapButton& osc_strip_osc() noexcept { return osc_strip_osc_; }
    [[nodiscard]] TapButton& osc_strip_speech() noexcept { return osc_strip_speech_; }
    [[nodiscard]] TapButton& osc_strip_cancel() noexcept { return osc_strip_cancel_; }
    // SPEECH chosen there (a tap): SHAPE makes the sound and opens its TEXT.
    std::function<void(engine::SoundSlot slot)> on_speech;
    // Issue #436 (ADR 0458): REMOVE B, the two-step delete (a learned press
    // arms it, a second confirms). Confirmed, the zone goes to `on_edit`
    // without B (ui::without_b) and the controls edit A; `on_remove_b` is
    // told first (SHAPE forgets what SPEECH kept for B's UNDO).
    std::function<void()> on_remove_b;
    [[nodiscard]] DeleteButton* remove_b_button() const noexcept;
    void arm_remove_b_when_ready() noexcept { remove_b_next_ = true; } // debug: "removeb"
    void edit_b_when_ready() noexcept { edit_b_next_ = true; } // debug: "nob" (issue #447): on B with no B
    [[nodiscard]] const ui::ShapeControlsLayout& controls_layout() const noexcept { return layout_; }
    [[nodiscard]] const ui::ShapeCtlStates& states() const noexcept { return states_; }
    [[nodiscard]] Control* control(ui::ShapeCtl ctl) const noexcept;
    [[nodiscard]] TapButton& page_button() noexcept { return page_; }

    // Issue #174 (ADR 0200): TEMPO FROM LOOP. TEMPO (a tap or a learned
    // press) opens the strip over its row: "2 BARS = 96.40 BPM", ÷2, ×2,
    // SET (greyed outside 20-300) and CANCEL. SET sets the song tempo
    // through the view model and closes it; the sound stays as it is.
    void open_tempo();
    void close_tempo();
    [[nodiscard]] bool tempo_open() const noexcept { return tempo_.has_value(); }
    [[nodiscard]] const std::optional<ui::TempoFromLoop>& tempo() const noexcept { return tempo_; }
    [[nodiscard]] const ui::TempoStripLayout& tempo_layout() const noexcept { return tempo_layout_; }
    [[nodiscard]] TapButton& tempo_halve_button() noexcept { return tempo_halve_; }
    [[nodiscard]] TapButton& tempo_double_button() noexcept { return tempo_double_; }
    [[nodiscard]] TapButton& tempo_set_button() noexcept { return tempo_set_; }
    [[nodiscard]] TapButton& tempo_cancel_button() noexcept { return tempo_cancel_; }
    // Debug (--demo-shape=tempo): open the strip once the sound is there.
    void open_tempo_when_ready() noexcept { tempo_wanted_ = true; }

    // Issue #185 (ADR 0209): SLICES. SLICE (a tap or a learned press) runs
    // the detection with MODE and its setting on the detector's thread; the
    // result replaces the markers of the sound shown (if it is still the
    // same wave and S..E), with undo. UNDO puts back the markers before the
    // sound's last edit (SLICE, a drag, an add, a delete).
    void run_slice();
    void undo_slices();
    // Issue #186 (ADR 0209): SLICE TO CLIP (a tap or a learned press): a new
    // clip on the selected track replaying the sound shown's slices
    // (ui::slice_clip), the CLIP BAR's clip, with the clip's undo, and the
    // message "SLICE TO CLIP: 8 NOTES · 2 BARS". The clip's id, or no_clip.
    engine::ClipId slice_to_clip();
    // An edit by hand (the wave's drags): the markers before it, for UNDO.
    void push_slice_undo(std::size_t track, engine::SoundSlot slot, std::span<const std::int64_t> before);
    [[nodiscard]] const engine::SliceSettings& slice_settings() const noexcept { return slice_settings_; }
    void set_slice_settings(const engine::SliceSettings& settings);
    [[nodiscard]] ui::SliceDetector& slice_detector() noexcept { return slice_detector_; }
    [[nodiscard]] const ui::SliceHistory& slice_history() const noexcept { return slice_history_; }
    // The last detection's time, ms (0 before one).
    [[nodiscard]] double last_slice_ms() const noexcept { return last_slice_ms_; }

    // Issue #191 (ADR 0209, 0218): WARP's edit view, for the sound shown
    // while it is a sample in BARS with KEEP PITCH (off by itself otherwise).
    // On, SHAPE draws its warp markers and the beat grid and takes their
    // drags; the strip has the count, SENS, AUTO WARP, CLEAR and UNDO.
    [[nodiscard]] bool warp_edit() const noexcept { return sound_view_.warp_edit; }
    void set_warp_edit(bool on);
    // Debug (--demo-shape=warp): the view on once the sound is there.
    void warp_edit_when_ready() noexcept { warp_wanted_ = true; }
    // AUTO WARP (engine::auto_warp at SENS on the detector's thread; the
    // result replaces the sound shown's markers if it is still the same
    // source, S..E and bars, with undo, and posts "AUTO WARP: 15 MARKERS ...").
    void run_auto_warp();
    void clear_warp();
    void undo_warp();
    // An edit by hand (the wave's drags): the markers before it, for UNDO.
    void push_warp_undo(std::size_t track, engine::SoundSlot slot, std::span<const engine::WarpMarker> before);
    [[nodiscard]] ui::WarpDetector& warp_detector() noexcept { return warp_detector_; }
    [[nodiscard]] const ui::WarpHistory& warp_history() const noexcept { return warp_history_; }
    [[nodiscard]] double warp_sens() const noexcept { return warp_sens_; }
    [[nodiscard]] double last_warp_ms() const noexcept { return last_warp_ms_; }

    // Issue #444 (ADR 0466): laid out again (the size, the edited sound, its
    // kind, the page): SHAPE takes the block's layout (controls_layout().shape).
    std::function<void()> on_layout;
    [[nodiscard]] TapButton& page_tile(std::size_t i) noexcept { return page_tiles_[i]; }

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;
    // Only where a control (or, learning, its place) is: the waves under
    // this see-through layer take the rest.
    bool hitTest(int x, int y) override;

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
    std::array<TapButton, 3> page_tiles_{TapButton{""}, TapButton{""}, TapButton{""}};
    ui::ShapeControlsLayout layout_;
    int page_wanted_ = 0;

    engine::SamplerZone zone_;
    bool has_zone_ = false;
    std::size_t track_ = 0;
    engine::SoundSlot target_ = engine::SoundSlot::a;
    // Issue #447: the track had a B at the last update (its going sends the
    // toggle back to A; on B with no B it stays, B's empty lane and row shown).
    bool had_b_ = false;
    bool edit_b_next_ = false;
    ui::EnvView env_view_ = ui::EnvView::amp;
    // Issue #169: the sound shown is a sample or an oscillator (its
    // controls in the sample's places); a change lays the controls out again.
    ui::ShapeSoundView sound_view_;
    void sync_sound_view();
    ui::ShapeCtlStates states_{};
    ui::ShapeCtlStates shown_{}; // as last applied
    bool applied_ = false;
    engine::TimeMode time_mode_ = engine::TimeMode::speed;
    bool cutoff_key_ = false; // issue #440: the Cutoff tile's range is KEY's
    // Issue #418: the voice kind the SPEECH controls' double-click defaults are for.
    ui::SpeechVoiceKind speech_kind_ = ui::SpeechVoiceKind::classic;
    std::vector<ui::TapeLeft> tape_left_;
    std::optional<double> pending_cents_; // Fine, to the engine once per frame
    juce::String learn_key_;
    // Issue #237: the panels for the inputs they were worked out for.
    struct KnobPanelsCache {
        bool valid = false;
        std::array<bool, ui::shape_ctl_count> visible{};
        std::array<ui::Rect, ui::shape_ctl_count> rects{};
        ui::EnvView env = ui::EnvView::amp;
        ui::ShapeSoundView sound;
        std::vector<ui::KnobPanel> panels;
    };
    mutable KnobPanelsCache knob_panels_cache_;

    // Issue #174: the tempo strip (open while set), its layout and buttons.
    [[nodiscard]] std::optional<ui::TempoFromLoop> tempo_guess() const;
    void refresh_tempo();
    void set_tempo_from_loop(const ui::TempoFromLoop& t);
    [[nodiscard]] bool covered(std::size_t i) const noexcept;
    std::optional<ui::TempoFromLoop> tempo_;
    ui::TempoStripLayout tempo_layout_;
    TapButton tempo_halve_{juce::String(juce::CharPointer_UTF8("\xc3\xb7" "2"))};  // ÷2
    TapButton tempo_double_{juce::String(juce::CharPointer_UTF8("\xc3\x97" "2"))}; // ×2
    TapButton tempo_set_{"SET"};
    TapButton tempo_cancel_{"CANCEL"};
    bool tempo_wanted_ = false;

    // Issue #353: the strip of OSC A / OSC B, and RATE, published after a
    // pause (a new one needs the words made again).
    void make_osc(engine::SoundSlot slot);
    void publish_rate();
    void remove_b();          // issue #436: confirmed
    bool remove_b_next_ = false;
    std::optional<engine::SoundSlot> osc_strip_for_;
    ui::OscStripLayout osc_strip_layout_;
    bool osc_strip_next_ = false;
    TapButton osc_strip_osc_{"OSC"};
    TapButton osc_strip_speech_{"SPEECH"};
    TapButton osc_strip_cancel_{"CANCEL"};
    struct Rate {
        std::size_t track = 0;
        engine::SoundSlot slot = engine::SoundSlot::a;
        int words_per_minute = 0;
    };
    ui::Pause<Rate> rate_{ui::rate_pause_ms};

    // Issue #185: SLICES.
    void poll_slice();
    engine::SliceSettings slice_settings_{};
    ui::SliceHistory slice_history_;
    ui::SliceDetector slice_detector_;
    double last_slice_ms_ = 0.0;

    // Issue #191: WARP.
    void poll_warp();
    bool warp_edit_ = false; // wanted; on only where warp applies (sound_view_.warp_edit)
    bool warp_wanted_ = false;
    double warp_sens_ = engine::default_slice_sensitivity;
    ui::WarpHistory warp_history_;
    ui::WarpDetector warp_detector_;
    double last_warp_ms_ = 0.0;
};

} // namespace pun::app
