#pragma once

// The SONG CHAIN strip (issue #146; ADR 0074, 0170, 0171): CONTEXT (F1) in
// SCENES, in the bottom row.
//
// - The line (64, and the top of 220 / 400): ▶ CHAIN (■ while the chain
//   plays: the transport's STOP), NOW · NEXT, the map of the whole song with
//   its playhead (a tap jumps to the step under it), the time (bars and
//   m:ss), LOOP, RESUME with HELD (only while HELD), HEIGHT.
// - 220 / 400: the step tiles (24 px a bar), the playing one filled with its
//   bar cells, the cued one dashed with the 40% fill, CHAIN NEXT dashed. A
//   drag or the wheel scrolls them; they follow the playing step (a hand
//   scroll holds until the next step). A tap jumps to the step on the next
//   bar line (stopped: plays the chain from it).
// - Repaints only what changed: each part when its look changes, and in the
//   strip only the tiles whose look changed (the playing tile on a bar line).
//
// No part takes keyboard focus (Control, 0102). The logic is in
// pun/ui/song_chain.hpp, unit tested.

#include "Controls.h"

#include <pun/ui/song_chain.hpp>
#include <pun/ui/view_model.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace pun::app {

class ChainComponent;

// One painted part of the line.
class ChainPart final : public Control {
public:
    enum class Kind { play, now, map, time, loop, resume, height };
    ChainPart(ChainComponent& owner, Kind kind);

    void paint(juce::Graphics& g) override;
    void set_look(const juce::String& look); // repaints only on a change
    [[nodiscard]] Kind kind() const noexcept { return kind_; }
    [[nodiscard]] const juce::String& look() const noexcept { return look_; }

private:
    void pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release) override;

    ChainComponent& owner_;
    Kind kind_;
    juce::String look_;
};

// The step tiles: one component, repainting only the tiles that changed.
class ChainStrip final : public Control {
public:
    explicit ChainStrip(ChainComponent& owner);

    // The tiles (content coordinates), their looks and the scroll; repaints
    // the tiles whose look changed, or everything when the tiles or the
    // scroll moved.
    void set(std::vector<ui::ChainSpan> tiles, std::vector<ui::ChainTileLook> looks, int offset, bool empty);
    [[nodiscard]] const std::vector<ui::ChainSpan>& tiles() const noexcept { return tiles_; }
    [[nodiscard]] const std::vector<ui::ChainTileLook>& looks() const noexcept { return looks_; }
    [[nodiscard]] int offset() const noexcept { return offset_; }
    // The tile's rect on screen (component coordinates).
    [[nodiscard]] juce::Rectangle<int> tile_bounds(std::size_t index) const;
    // Repaints asked since made (tests: only what changed).
    [[nodiscard]] std::uint64_t tile_repaints() const noexcept { return tile_repaints_; }
    [[nodiscard]] std::uint64_t full_repaints() const noexcept { return full_repaints_; }

    void paint(juce::Graphics& g) override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;

private:
    void pointer_down(const juce::MouseEvent& e) override;
    void pointer_drag(const juce::MouseEvent& e) override;
    void pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release) override;
    void paint_tile(juce::Graphics& g, std::size_t index) const;
    [[nodiscard]] static juce::String chain_hint();

    ChainComponent& owner_;
    std::vector<ui::ChainSpan> tiles_;
    std::vector<ui::ChainTileLook> looks_;
    int offset_ = 0;
    bool empty_ = true;
    int drag_from_ = 0;
    float wheel_ = 0.0f;
    std::uint64_t tile_repaints_ = 0;
    std::uint64_t full_repaints_ = 0;
};

class ChainComponent final : public juce::Component {
public:
    explicit ChainComponent(ui::ViewModel& model);
    ~ChainComponent() override;

    // HEIGHT (64 -> 220 -> 400), as the other tabs.
    std::function<void()> on_height;

    void set_height(ui::BottomHeight height);
    // Once per frame, after the view model's update (while shown).
    void tick(std::uint32_t dirty, double now_ms);
    // Debug (--demo-chain): the strip scrolled by hand.
    void show_demo(const ui::ChainDemo& demo);

    // For tests.
    [[nodiscard]] const ui::ChainLayout& chain_layout() const noexcept { return layout_; }
    [[nodiscard]] ChainPart& part(ChainPart::Kind kind) noexcept { return *parts_[static_cast<std::size_t>(kind)]; }
    [[nodiscard]] ChainStrip& strip() noexcept { return *strip_; }
    [[nodiscard]] const std::vector<ui::ChainSpan>& map_blocks() const noexcept { return map_; }
    [[nodiscard]] bool follow_held() const noexcept { return follow_.held(); }

    void paint(juce::Graphics& g) override;
    void resized() override;

    // The parts' callbacks.
    void paint_part(juce::Graphics& g, const ChainPart& part) const;
    void part_tapped(const ChainPart& part, juce::Point<int> at);
    void step_tapped(std::size_t index);
    void hand_scroll(int offset);

private:
    [[nodiscard]] const ui::ViewModel::ChainView& chain() const noexcept { return model_.chain(); }
    [[nodiscard]] const engine::ChainPositionEvent& position() const noexcept { return model_.state().chain; }
    void apply_layout();
    void refresh(bool force);
    void place(juce::Component& c, const ui::Rect& r);

    ui::ViewModel& model_;
    ui::BottomHeight height_ = ui::BottomHeight::normal;
    ui::ChainLayout layout_;
    bool laid_held_ = false;
    std::array<std::unique_ptr<ChainPart>, 7> parts_;
    std::unique_ptr<ChainStrip> strip_;

    // What the looks were made from (refresh only when one moved).
    engine::ChainPositionEvent last_position_{};
    std::uint64_t last_version_ = ~0ull;
    double last_tempo_ = 0.0;
    std::uint32_t last_bpb_ = 0;
    std::uint32_t scenes_generation_ = ~0u;
    std::vector<std::uint32_t> spans_;
    std::vector<ui::ChainSpan> tiles_;
    std::vector<ui::ChainSpan> map_;
    ui::ChainHeadLook head_;
    ui::ChainNowNext now_next_;
    ui::ChainTimeText time_;
    int playhead_ = 0;
    int offset_ = 0;
    ui::ChainFollow follow_;
};

} // namespace pun::app
