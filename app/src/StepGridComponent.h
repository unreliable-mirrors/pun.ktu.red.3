// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// A minimal step grid for testing clip edits (issue #37), in the utility
// window. Not the product UI (that is the CLIP BAR, ADR 0056).
//
// It shows one clip: rows are its used pitches and added rows, high to low,
// plus one empty row above them (to start a new pitch); 16 steps per page,
// < > to page. A tap toggles a step. The tools: x2, SHIFT < >, TRANS - +,
// and CLEAR ALL (two presses). The mouse wheel scrolls rows. Message thread
// only; every edit goes through Engine::edit_clip. Issue #39: a usage line
// ("USED BY T01 T03 · COPY" or "· LINKED") and a LINK toggle. Issue #465:
// each edit and LINK is a step of the set's UNDO ("X2 CLIP_001", undone
// with Ctrl+Z in the frame); the grid's own UNDO / REDO are gone.

#include <pun/engine/engine.hpp>
#include <pun/ui/set_history.hpp>

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace pun::app {

class StepGridComponent final : public juce::Component {
public:
    StepGridComponent(engine::Engine& engine, ui::SetHistory& history);

    // The clip to show (no_clip: none). Cheap: call it from a timer; it
    // repaints only when the clip or its version changed.
    // `track`: the use edits come from (issue #39: editing a clip another
    // track uses makes a copy for this one; the grid then shows the copy).
    void show(engine::ClipId clip, std::size_t track = engine::no_track);

    void resized() override;
    void paint(juce::Graphics& g) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;

    // Issue #465: the test that drives the utility window's controls.
    friend struct UtilityWindowProbe;

private:
    // One step of the set's UNDO, "<what> <CLIP>".
    void edit(const engine::ClipEdit& edit, std::string_view what);
    [[nodiscard]] std::string step_label(std::string_view what) const;
    void report(const engine::ClipEditResult& r, const juce::String& what);
    void reload();
    void update_info();
    [[nodiscard]] std::uint32_t pages() const;
    [[nodiscard]] int visible_rows() const;

    engine::Engine& engine_;
    ui::SetHistory& history_;
    engine::ClipId clip_ = engine::no_clip;
    std::size_t track_ = engine::no_track;
    // A copy an edit made of follow_from_ (issue #39): shown instead of it
    // (a track that did not use the clip is not repointed to the copy).
    engine::ClipId follow_from_ = engine::no_clip;
    engine::ClipId follow_ = engine::no_clip;
    std::shared_ptr<const engine::Clip> shown_; // the version on screen
    std::vector<std::uint8_t> rows_;             // high to low, the empty row first
    bool empty_row_ = false;                     // rows_ starts with the empty row
    std::uint32_t page_ = 0;
    int row_offset_ = 0;
    bool clear_armed_ = false;
    juce::String last_; // what the last gesture did

    juce::TextButton prev_{"<"};
    juce::TextButton next_{">"};
    juce::TextButton double_{"x2"};
    juce::TextButton shift_left_{"SH <"};
    juce::TextButton shift_right_{"SH >"};
    juce::TextButton trans_down_{"TR -"};
    juce::TextButton trans_up_{"TR +"};
    juce::TextButton clear_{"CLEAR"};
    juce::TextButton link_{"LINK"}; // issue #39
    juce::Label usage_;
    juce::Label info_;
    juce::Rectangle<int> grid_;

    static constexpr int steps_per_page = 16;
    static constexpr int row_height = 20;
    static constexpr int label_width = 40;
};

} // namespace pun::app
