#pragma once

// SHAPE's waveform (issue #82; ADR 0025, 0055): the SOUND block once the
// selected track has a sound. The controls under it are issue #83.
//
// - The wave of the whole sound (its source), from WavePeaks' column peaks
//   (computed on its own thread), drawn once into an image per sound and
//   size; outside S..E at 40%. A and B stacked when B is there.
// - S / E tabs above, L tabs below when the loop is on (44 px squares,
//   solid while dragged), the loop as a solid bar under the wave, the
//   envelope (0055's curves) as a lavender line with A, D and R handles,
//   bar lines while dragging with BAR snap, the snap named in a lavender
//   box, a playhead per sounding voice with its note tag and direction.
// - Dragging S, E, L, A, D or R publishes the edited zone at once (at most
//   once per frame); SHIFT drags free.
// - The values printed under the wave (ui::shape_readout).
// No keyboard focus (Control, 0102). The maths is in pun/ui/shape.hpp.

#include "Controls.h"

#include <pun/ui/shape.hpp>
#include <pun/ui/view_model.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <memory>
#include <optional>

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

    [[nodiscard]] const ui::ShapeLayout& shape_layout() const noexcept { return layout_; }
    [[nodiscard]] const std::array<ui::ShapeSound, 2>& sounds() const noexcept { return sounds_; }
    [[nodiscard]] ui::HandleHit dragging() const noexcept { return drag_; }
    [[nodiscard]] const engine::SamplerZone& zone() const noexcept { return zone_; }
    [[nodiscard]] ui::WavePeaks& peaks() noexcept { return peaks_; }
    // The wave image of a strip is drawn (its peaks have arrived).
    [[nodiscard]] bool wave_ready(std::size_t strip) const noexcept;

    void paint(juce::Graphics& g) override;
    void resized() override;

private:
    void pointer_down(const juce::MouseEvent& e) override;
    void pointer_drag(const juce::MouseEvent& e) override;
    void pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release) override;
    void drag_to(const juce::MouseEvent& e);

    void set_zone(const engine::SamplerZone& zone, bool has_zone);
    void update_waves();
    void paint_header(juce::Graphics& g) const;
    void paint_strip(juce::Graphics& g, std::size_t i) const;
    void paint_envelope(juce::Graphics& g, const ui::WaveStripLayout& strip) const;
    [[nodiscard]] juce::Rectangle<int> strips_area() const;
    [[nodiscard]] ui::Rect bounds_rect() const;
    [[nodiscard]] bool free_snap() const;

    ui::ViewModel& model_;
    ui::WavePeaks peaks_;
    ui::ShapeLayout layout_;
    engine::SamplerZone zone_;
    bool has_zone_ = false;
    std::uint64_t serial_ = ~0ull;
    std::size_t track_ = ~std::size_t{0};
    std::array<ui::ShapeSound, 2> sounds_{};

    struct Wave {
        std::shared_ptr<const ui::PeakColumns> peaks;
        const engine::Sample* sound = nullptr;
        int columns = 0;
        juce::Image image;
    };
    std::array<Wave, 2> waves_{};

    // Playheads of the selected track shown now, per strip.
    std::array<std::vector<ui::Playhead>, 2> heads_{};

    // Dragging.
    ui::HandleHit drag_;
    double grab_dx_ = 0.0; // the press's offset from the handle, so it does not jump
    double grab_dy_ = 0.0;
    bool drag_free_ = false;
    std::optional<engine::SamplerZone> pending_; // published at the next tick
    bool demo_drag_ = false;

    juce::String number_ = "01";
    juce::String name_ = "TRACK 01";
    juce::Colour colour_;
    juce::String header_key_;
    juce::String readout_key_;
};

} // namespace pun::app
