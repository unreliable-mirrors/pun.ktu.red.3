// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// SHAPE (issue #82, #83; ADR 0025, 0055): the SOUND block once the selected
// track has a sound: the waveform, and under it the controls (ShapeControls).
//
// - The wave of the whole sound (its source), from WavePeaks' column peaks
//   (computed on its own thread), drawn once into an image per sound and
//   size; outside S..E at 40%. A and B stacked when B is there.
// - S / E tabs above, L tabs below when the loop is on (44 px squares,
//   solid while dragged), the loop as a solid bar under the wave, the
//   envelope (0055's curves) as a lavender line with A, D and R handles
//   (issue #152: the AMP or FILTER envelope, as the controls' switch has
//   it; the other ghosted behind it, no handles),
//   the 1/16 grid while SHIFT-dragging in BARS or SPEED (ADR 0126), the
//   snap named in a lavender box (filled while SHIFT is held), a playhead per sounding voice with its note tag and direction.
// - Dragging S, E, L, A, D or R publishes the edited zone at once (at most
//   once per frame); S, E and L drag free, SHIFT snaps (ADR 0126).
// - Issue #106 (ADR 0130, 0133): holding S, E or a loop marker loops its
//   region through the engine's audition voice (ui::TrimAudition, pushed
//   once per frame); the SNAP box line reads HEARING ON CUE / ON MAIN.
// - The values printed under the wave (ui::shape_readout).
// - Zoom (issue #97): each strip shows a view (fitted to S..E when its sound
//   arrives); the wheel or a pinch zooms about the pointer, Shift + wheel
//   scrolls, a double-tap on the empty wave toggles fit / whole, the
//   overview strip above the wave scrolls, a handle dragged to the edge
//   scrolls; the image is rebuilt from the pyramid at once (no wait).
// No keyboard focus (Control, 0102). The maths is in pun/ui/shape.hpp.

#include "Controls.h"
#include "ShapeControls.h"
#include "SpeechPanel.h"

#include <pun/ui/shape.hpp>
#include <pun/ui/slice_edit.hpp>
#include <pun/ui/trim_audition.hpp>
#include <pun/ui/view_model.hpp>
#include <pun/ui/warp_edit.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace pun::app {

class ShapeComponent final : public Control {
public:
    explicit ShapeComponent(ui::ViewModel& model);
    ~ShapeComponent() override;

    void set_track_label(const juce::String& number, const juce::String& name, juce::Colour colour);
    // Once per frame, after the view model's update.
    void tick(std::uint32_t dirty, double now_ms);
    // Debug (--demo-shape=drag): shows a handle as being dragged.
    void set_demo_drag(ui::Handle handle);
    // Debug (--demo-shape=...-zoom, issue #97): the view a sound gets when
    // it arrives (and, zooming, every tick).
    void set_demo_view(ui::ShapeDemo demo);

    // Zoom (issue #97): each strip's visible range (A and B independently).
    // Fitted to S..E when a sound arrives (a take, a load); a track's views
    // are kept while its sounds are.
    [[nodiscard]] ui::WaveView view(std::size_t strip) const noexcept;
    void set_view(std::size_t strip, const ui::WaveView& view);
    // The time the last wave image took (its column peaks from the pyramid
    // and the pixels), ms.
    [[nodiscard]] double last_wave_ms() const noexcept { return last_wave_ms_; }

    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;
    void mouseMagnify(const juce::MouseEvent& e, float scale) override;
    // MIDI learn (issue #83): the bar's session and the mapping; a tap on a
    // handle or a control picks it while learning.
    void set_learn(ui::LearnSession* learn) noexcept;
    void set_mapping(const engine::Mapping* mapping);
    // A learned control (a "shape_..." app action): a knob or a handle
    // follows a CC, the rest act on the press.
    void perform(const engine::AppAction& action);
    // Issue #131 (ADR 0151): a free knob's target. A grabbed handle is
    // touched (its learn action); a value action's 0..1 now (none: gone, or
    // not a value action); a wave handle's tab, in this component.
    std::function<void(const std::string& action)> on_knob_touch;
    [[nodiscard]] std::optional<float> knob_normal(std::string_view action) const;
    [[nodiscard]] std::optional<juce::Rectangle<int>> knob_rect(std::string_view action) const;
    // Issue #241 (ADR 0279): a choice's or an ON square's option now (none:
    // not one, or gone) and setting it, for the panel knobs
    // (ShapeControls::choice_index / set_choice).
    [[nodiscard]] std::optional<int> choice_index(std::string_view action) const;
    void set_choice(std::string_view action, int option);
    // Issue #237 (ADR 0275): SHAPE's panels for the knobs, in this
    // component's coordinates: the controls' groups (ShapeControls), and
    // each shapeable wave ("shape_wave_a" / "_b": S, E, the loop's L while
    // on; its strip the area, its tabs the K tags' places). None without a
    // zone.
    [[nodiscard]] std::vector<ui::KnobPanel> knob_panels() const;
    // LOAD INTO A / B: the frame shows RECENT SOUNDS for that sound.
    std::function<void(engine::SoundSlot into)> on_load_into;
    // SOUNDS... (issue #182): the frame opens the factory sounds picker.
    std::function<void()> on_sounds;
    // SAVE SOUND (issue #194): the frame asks for the name and category.
    std::function<void()> on_save_sound;
    // Issue #201 (ADR 0233): EDIT KEYMAP (a keymap sound): the frame opens
    // the keymap editor on that sound.
    std::function<void(engine::SoundSlot slot)> on_edit_keymap;
    [[nodiscard]] TapButton& edit_keymap_button() noexcept { return edit_keymap_; }
    // Issue #186: a message for the top bar (SLICE TO CLIP's).
    std::function<void(const juce::String& text, ui::MessageKind kind)> post_message;
    [[nodiscard]] ShapeControls& controls() noexcept { return *controls_; }
    // Issue #353 (ADR 0374): SPEECH's words over the waves.
    [[nodiscard]] SpeechEditor& speech() noexcept { return speech_; }
    // `slot` SPEECH (one step back with its UNDO); `type`: the cursor in its TEXT.
    void make_speech(engine::SoundSlot slot, bool type);
    // An edited zone: shown at once, published at the next tick.
    // Issue #455: `tag` names the step of the set's UNDO it makes when it is
    // published (publish_pending: in a transaction of the track's instrument).
    void edit_zone(const engine::SamplerZone& zone, const ui::UndoTag& tag);
    void publish_pending();

    [[nodiscard]] const ui::ShapeLayout& shape_layout() const noexcept { return layout_; }
    [[nodiscard]] const std::array<ui::ShapeSound, 2>& sounds() const noexcept { return sounds_; }
    [[nodiscard]] ui::HandleHit dragging() const noexcept { return drag_; }
    // Issue #185: a slice marker being dragged (its index at the grab).
    [[nodiscard]] bool dragging_slice() const noexcept { return slice_drag_.has_value(); }
    // The SNAP box line while a marker is heard (issue #106), else empty.
    [[nodiscard]] const juce::String& hearing() const noexcept { return hearing_; }
    [[nodiscard]] const engine::SamplerZone& zone() const noexcept { return zone_; }
    [[nodiscard]] ui::WavePeaks& peaks() noexcept { return peaks_; }
    // The wave image of a strip is drawn (its peaks have arrived).
    [[nodiscard]] bool wave_ready(std::size_t strip) const noexcept;
    // Issue #295: the channels the wave's image is drawn from.
    [[nodiscard]] engine::SoundChannels wave_channels(std::size_t strip) const noexcept
    {
        return strip < waves_.size() ? waves_[strip].channels : engine::SoundChannels::stereo;
    }

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override; // EDIT KEYMAP's learn tag
    void resized() override;
    void visibilityChanged() override;

private:
    void pointer_down(const juce::MouseEvent& e) override;
    void pointer_drag(const juce::MouseEvent& e) override;
    void pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release) override;
    void double_tap(const juce::MouseEvent& e) override;
    void drag_to(const juce::MouseEvent& e);
    void drag_at(double x, double y, bool free);
    // The drag ends where it is (published) and its audition stops: another
    // track selected, SHAPE hidden (issue #106).
    void cancel_drag();
    // The strip under y (its tabs, overview and wave), or -1.
    [[nodiscard]] int strip_at(int y) const noexcept;
    [[nodiscard]] std::size_t view_strip(engine::SoundSlot slot) const noexcept;
    void paint_overview(juce::Graphics& g, std::size_t i) const;

    void set_zone(const engine::SamplerZone& zone, bool has_zone);
    void place_edit_keymap();
    TapButton edit_keymap_{"EDIT KEYMAP"};
    void update_waves();
    void paint_header(juce::Graphics& g) const;
    void paint_strip(juce::Graphics& g, std::size_t i) const;
    void paint_lane(juce::Graphics& g, std::size_t i) const; // issue #444
    void paint_envelope(juce::Graphics& g, const ui::WaveStripLayout& strip) const;
    [[nodiscard]] juce::Rectangle<int> strips_area() const;
    [[nodiscard]] ui::Rect bounds_rect() const;
    // SHIFT held: the drag's, or the keyboard's when not dragging (ADR 0126).
    [[nodiscard]] bool snapping() const;
    [[nodiscard]] bool learning() const noexcept { return learn_ != nullptr && learn_->on(); }
    // Issue #152: the envelope view the controls' switch shows.
    [[nodiscard]] ui::EnvView env() const noexcept { return controls_->env_view(); }
    void paint_learn_tag(juce::Graphics& g, juce::Rectangle<int> r, const std::string& action, bool below = false) const;

    ui::ViewModel& model_;
    ui::WavePeaks peaks_;
    std::unique_ptr<ShapeControls> controls_;
    SpeechEditor speech_;
    void place_speech();
    void adopt_layout(); // issue #444: the controls' layout of the block
    ui::LearnSession* learn_ = nullptr;
    const engine::Mapping* mapping_ = nullptr;
    juce::String learn_key_;
    ui::ShapeLayout layout_;
    engine::SamplerZone zone_;
    bool has_zone_ = false;
    std::uint64_t serial_ = ~0ull;
    std::size_t track_ = ~std::size_t{0};
    std::array<ui::ShapeSound, 2> sounds_{};

    struct Wave {
        std::shared_ptr<const ui::PeakColumns> peaks;
        const engine::Sample* sound = nullptr;
        engine::SoundChannels channels = engine::SoundChannels::stereo; // issue #295: what the image shows of it
        int columns = 0;
        ui::WaveView view; // what the image shows
        juce::Image image;
        engine::OscWave osc = engine::OscWave::none; // issue #169: the cycle drawn, for an oscillator
        std::shared_ptr<const engine::Keymap> keymap; // issue #199: the key-span bar drawn, for a keymap
        int first_key = 0;                            // its keys, across the wave
        int last_key = 0;
    };
    std::array<Wave, 2> waves_{};
    // Issue #295: a wave's image still of other channels than its sound's
    // CHANNELS (its new pyramid on its way).
    [[nodiscard]] bool stale_channels(std::size_t i) const noexcept
    {
        return layout_.shown(i) && sounds_[i].has_wave() && waves_[i].image.isValid() &&
               waves_[i].channels != sounds_[i].channels;
    }
    double last_wave_ms_ = 0.0;

    // Zoom (issue #97).
    std::array<ui::WaveView, 2> views_{};
    std::array<const engine::Sample*, 2> view_sound_{}; // the sound views_ belong to
    struct Kept {
        std::weak_ptr<const engine::Sample> sound;
        ui::WaveView view;
    };
    std::array<std::array<Kept, 2>, ui::max_tracks> kept_views_{};
    int overview_drag_ = -1;   // the strip whose overview is being dragged
    bool drag_moved_ = false;  // a handle drag past the slop: the edges scroll
    double last_x_ = 0.0;      // the pointer, for scrolling at the edge between moves
    double last_y_ = 0.0;
    double last_tick_ms_ = -1.0;
    std::optional<ui::ShapeDemo> demo_;
    double demo_t0_ = -1.0;
    double demo_stretch_ms_ = -1.0; // issue #189 (--demo-shape=stretch): the last flip

    // Playheads of the selected track shown now, per strip.
    std::array<std::vector<ui::Playhead>, 2> heads_{};

    // Issue #185 (ADR 0209): a slice marker dragged (moved, or off the wave
    // to delete it), from the markers as they were when it was grabbed. A
    // tab (S or E) dragged in SLICES keeps the markers as they were too, so
    // they come back when S or E goes back.
    struct SliceDrag {
        engine::SoundSlot slot = engine::SoundSlot::a;
        std::size_t index = 0;            // in `base`
        std::vector<std::int64_t> base;   // the markers at the grab
        double frame = 0.0;               // where it is now (source frames)
        std::size_t at = 0;               // its index in the markers now (its key)
        bool moved = false;               // past a tap
        bool off = false;                 // off the wave: deleted on release
    };
    std::optional<SliceDrag> slice_drag_;
    std::vector<std::int64_t> tab_slice_base_; // a tab's drag in SLICES: the markers at the grab
    void slice_drag_at(double x, double y);
    void end_slice_drag(bool cancel);
    void paint_slices(juce::Graphics& g, std::size_t i) const;

    // Issue #191 (ADR 0209, 0218): WARP's view. A warp marker dragged (its
    // beat moved, or off the wave to delete it), from the markers at the grab;
    // the readout's line after a refused edit, until `warp_flash_until_`.
    struct WarpDrag {
        engine::SoundSlot slot = engine::SoundSlot::a;
        std::size_t index = 0;   // in `base`
        ui::WarpList base;       // the markers at the grab
        double grab_frame = 0.0; // the pointer's source frame at the grab
        double tab_frame = 0.0;  // where its tab is drawn now (follows the pointer)
        double beat = 0.0;       // the beat it lands on now
        engine::WarpRefusal refused = engine::WarpRefusal::none;
        bool moved = false;
        bool off = false;
        bool free = false;       // SHIFT at the last move
    };
    std::optional<WarpDrag> warp_drag_;
    juce::String warp_flash_;
    double warp_flash_until_ = -1.0;
    void warp_drag_at(double x, double y, bool free);
    void end_warp_drag();
    void sync_warp_view();
    void flash_warp(engine::WarpRefusal why);
    void paint_warp(juce::Graphics& g, std::size_t i) const;
    [[nodiscard]] bool any_drag() const noexcept
    {
        return drag_.handle != ui::Handle::none || slice_drag_.has_value() || warp_drag_.has_value();
    }

public:
    // Issue #191: a warp marker being dragged.
    [[nodiscard]] bool dragging_warp() const noexcept { return warp_drag_.has_value(); }

private:

    // Dragging.
    ui::HandleHit drag_;
    double grab_dx_ = 0.0; // the press's offset from the handle, so it does not jump
    double grab_dy_ = 0.0;
    bool drag_snap_ = false; // SHIFT at the drag's last event
    std::optional<engine::SamplerZone> pending_; // published at the next tick
    ui::UndoTag pending_tag_;                    // issue #455: names its step of the set's UNDO
    std::uint64_t gesture_ = 0;                  // issue #455: presses so far (a drag's merge key)
    bool demo_drag_ = false;

    juce::String number_ = "01";
    juce::String name_ = "TRACK 01";
    juce::Colour colour_;
    juce::String header_key_;
    juce::String readout_key_;
    std::array<juce::String, 2> lane_name_, lane_info_; // issue #444: each lane's band
    engine::SoundSlot painted_target_ = engine::SoundSlot::a;
    juce::String hearing_; // "HEARING ON CUE / ON MAIN" while a marker is heard (issue #106)
};

} // namespace pun::app
