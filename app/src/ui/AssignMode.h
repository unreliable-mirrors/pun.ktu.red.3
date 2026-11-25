#pragma once

// Assign mode's overlay (issue #125; ADR 0064, 0162), one component over the
// whole frame, on top while assign mode is on:
//
// - the lavender banner in the top bar's place ("ASSIGN M03 LFO · TAP A
//   CONTROL · DRAG FOR DEPTH" and DONE; PANIC stays reachable), a 4 px
//   lavender frame round the screen;
// - every modulatable control on screen (a ValueControl whose knob action
//   maps to a target, ui::assign_target, and STEP's steps) with a dashed
//   lavender outline and a "+" chip, or a solid one and its depth ("+25%")
//   when the modulator already reaches it; everything else under a veil that
//   leaves it at 30%; the assigning tile's ASN lit;
// - the pointer: a tap on a control assigns it at +25%, a vertical drag sets
//   the depth live, 0 removes (ui::AssignMode). Controls underneath never see
//   the press, so they don't change their own value. The tiles, PAGE,
//   HEIGHT, the F1-F4 switcher and PANIC take their taps as usual
//   (pass-through: hitTest is false there).
//
// It finds the controls by walking the root's children each frame (the same
// way the free knob finds its target, 0156), and repaints only what changed:
// the whole overlay when the set of outlines moves, else each outline whose
// chip changed. Drawing follows 0117: dashed frames filled as rectangles,
// texts through the text cache, outlines outside the clip skipped.

#include <pun/ui/assign_mode.hpp>
#include <pun/ui/view_model.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace pun::app {

class AssignOverlay final : public juce::Component {
public:
    // A target on screen (root coordinates).
    struct Item {
        std::string action;
        engine::ModAddress address{};
        juce::Rectangle<int> rect;
        std::optional<float> depth; // assigned: its depth
        bool pressed = false;
        friend bool operator==(const Item&, const Item&) = default;
    };

    AssignOverlay(ui::ViewModel& model, juce::Component& root);
    ~AssignOverlay() override;

    // Root coordinates, asked each frame while active.
    std::function<std::optional<juce::Rectangle<int>>()> banner_area;      // none: no banner
    std::function<std::vector<juce::Rectangle<int>>()> pass_through;      // taps go to what is under
    std::function<std::optional<juce::Rectangle<int>>(std::size_t)> asn_area; // the assigning tile's ASN
    std::function<std::vector<std::pair<std::string, juce::Rectangle<int>>>()> extra_targets;
    std::function<void(const juce::String& text, bool failure)> post_message;
    std::function<void(bool active)> on_active; // started or ended

    // ASN of `modulator` (latch, end or switch); DONE / Esc.
    void latch(std::size_t modulator);
    void end();
    [[nodiscard]] bool active() const noexcept { return mode_.active(); }
    [[nodiscard]] const ui::AssignMode& mode() const noexcept { return mode_; }

    // Every frame after the view model's update.
    void tick();

    [[nodiscard]] const std::vector<Item>& items() const noexcept { return items_; }
    [[nodiscard]] const Item* item_at(juce::Point<int> p) const;
    [[nodiscard]] juce::Rectangle<int> done_rect() const noexcept { return done_; }
    [[nodiscard]] const juce::String& banner_text() const noexcept { return banner_; }

    // The pointer in root coordinates (the mouse handlers; tests drive them
    // directly without a window).
    void press_at(juce::Point<int> p);
    void drag_to(juce::Point<int> p);
    void release_at(juce::Point<int> p);

    bool hitTest(int x, int y) override;
    void paint(juce::Graphics& g) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;

    static constexpr int frame_px = 4;

private:
    void collect(juce::Component& in, std::vector<Item>& out) const;
    void report(ui::AssignResult r);
    void paint_item(juce::Graphics& g, const Item& item) const;
    [[nodiscard]] static juce::Rectangle<int> chip_rect(const Item& item);
    [[nodiscard]] static juce::String chip_text(const Item& item);

    ui::ViewModel& model_;
    juce::Component& root_;
    ui::AssignMode mode_;
    std::vector<Item> items_;
    std::vector<juce::Rectangle<int>> pass_;
    std::optional<juce::Rectangle<int>> banner_area_;
    std::optional<juce::Rectangle<int>> asn_;
    juce::Rectangle<int> done_;
    juce::String banner_;
    // The press: on an item (its action), on DONE, or nothing.
    std::optional<std::string> down_action_;
    bool down_done_ = false;
    juce::Point<int> down_at_;
};

} // namespace pun::app
