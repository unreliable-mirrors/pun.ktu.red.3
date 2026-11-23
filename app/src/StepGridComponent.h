#pragma once

// A minimal step grid for testing clip edits (issue #37), in the utility
// window. Not the product UI (that is the CLIP BAR, ADR 0056).
//
// It shows one clip: rows are its used pitches and added rows, high to low,
// plus one empty row above them (to start a new pitch); 16 steps per page,
// < > to page. A tap toggles a step. The tools: UNDO, REDO, x2, SHIFT < >,
// TRANS - +, and CLEAR ALL (two presses). The mouse wheel scrolls rows.
// Message thread only; every edit goes through Engine::edit_clip.

#include <pun/engine/engine.hpp>

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace pun::app {

class StepGridComponent final : public juce::Component {
public:
    explicit StepGridComponent(engine::Engine& engine);

    // The clip to show (no_clip: none). Cheap: call it from a timer; it
    // repaints only when the clip or its version changed.
    void show(engine::ClipId clip);

    void resized() override;
    void paint(juce::Graphics& g) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;

private:
    void edit(const engine::ClipEdit& edit);
    void report(const engine::ClipEditResult& r, const juce::String& what);
    void reload();
    void update_info();
    [[nodiscard]] std::uint32_t pages() const;
    [[nodiscard]] int visible_rows() const;

    engine::Engine& engine_;
    engine::ClipId clip_ = engine::no_clip;
    std::shared_ptr<const engine::Clip> shown_; // the version on screen
    std::vector<std::uint8_t> rows_;             // high to low, the empty row first
    bool empty_row_ = false;                     // rows_ starts with the empty row
    std::uint32_t page_ = 0;
    int row_offset_ = 0;
    bool clear_armed_ = false;
    juce::String last_; // what the last gesture did

    juce::TextButton prev_{"<"};
    juce::TextButton next_{">"};
    juce::TextButton undo_{"UNDO"};
    juce::TextButton redo_{"REDO"};
    juce::TextButton double_{"x2"};
    juce::TextButton shift_left_{"SH <"};
    juce::TextButton shift_right_{"SH >"};
    juce::TextButton trans_down_{"TR -"};
    juce::TextButton trans_up_{"TR +"};
    juce::TextButton clear_{"CLEAR"};
    juce::Label info_;
    juce::Rectangle<int> grid_;

    static constexpr int steps_per_page = 16;
    static constexpr int row_height = 20;
    static constexpr int label_width = 40;
};

} // namespace pun::app
