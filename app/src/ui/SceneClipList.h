// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// A scene cell's clip list (issue #328, ADR 0362), over the whole frame:
// the rest dimmed, the cell marked PICKING, the list anchored to it (the
// header, the jump chips NEW · T0x · TRACKS · RECENT, the sections with
// their pinned headers, the rows, the controller's hint and the count).
//
// - HEAR (issue #330): a row of the set's clips has ▷ HEAR at its right
//   end (80 px); a tap there starts or stops it (ScenesComponent's
//   ClipListHear), the rest of the row picks. The playing row shows
//   ■ HEAR, waiting NEXT BAR (blinking); the foot says where it plays
//   (ON MAIN warns, in the alarm colour).
// - A tap on a row picks it; on a chip jumps there; on CLOSE or outside
//   the list closes it. A drag in the body or the wheel scrolls it.
// - The controller's lavender cursor (ScenesComponent moves it: MIDI and
//   the arrow keys); the body scrolls to keep it in view.
// - While MIDI learn is on, a tap picks the part's action
//   (scene_list_<part>; the foot shows the controller's parts) and the
//   learned tags show.
//
// It is the ScenesComponent's; the frame hosts it (its parent's whole area).
// No keyboard focus. The logic is in pun/ui/scene_clip_list.hpp.

#include "Controls.h"

#include <pun/engine/input_mapping.hpp>
#include <pun/ui/scene_clip_list.hpp>
#include <pun/ui/top_bar.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <string>
#include <vector>

namespace pun::app {

class SceneClipList final : public Control {
public:
    SceneClipList();

    // Opens (or refreshes) on `cell` (this component's coordinates), in the
    // cell track's colour; `cursor` the controller's row.
    void show_list(ui::ClipList list, juce::Rectangle<int> cell, juce::Colour colour, std::size_t cursor);
    // The cell moved (a resize): placed again.
    void move_to(juce::Rectangle<int> cell);
    void hide_list();
    [[nodiscard]] bool is_open() const noexcept { return open_; }
    [[nodiscard]] juce::Colour list_colour() const noexcept { return colour_; }

    void set_cursor(std::size_t cursor); // scrolls it into view
    [[nodiscard]] std::size_t cursor() const noexcept { return cursor_; }
    void set_status(const juce::String& status, bool error); // the foot's line (LOADING...)
    void set_learn(ui::LearnSession* learn) noexcept { learn_ = learn; }
    void set_mapping(const engine::Mapping* mapping) noexcept { mapping_ = mapping; repaint(); }
    // HEAR's state (the ScenesComponent's); the blink for NEXT BAR.
    void set_hear(const ui::ClipListHear* hear) noexcept { hear_ = hear; }
    void set_blink(bool on);

    std::function<void(std::size_t row)> on_pick;
    std::function<void()> on_close;
    std::function<void(std::size_t row)> on_cursor; // a chip moved the cursor
    std::function<void(std::size_t row)> on_hear;   // a tap on a row's HEAR

    // For tests.
    [[nodiscard]] const ui::ClipList& list() const noexcept { return list_; }
    [[nodiscard]] const ui::ClipListPlacement& placement() const noexcept { return place_; }
    [[nodiscard]] const ui::ClipListLayout& parts() const noexcept { return parts_; }
    [[nodiscard]] int scroll() const noexcept { return scroll_; }
    [[nodiscard]] const juce::String& status() const noexcept { return status_; }
    // A row's rect in this component's coordinates (empty when scrolled off).
    [[nodiscard]] juce::Rectangle<int> row_bounds(std::size_t row) const;
    [[nodiscard]] juce::Rectangle<int> close_bounds() const;
    // A row's HEAR button (empty: none, or scrolled off).
    [[nodiscard]] juce::Rectangle<int> hear_bounds(std::size_t row) const;
    [[nodiscard]] juce::Rectangle<int> chip_bounds(ui::ClipListSection section) const;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;
    bool hitTest(int x, int y) override;

private:
    struct Hit {
        juce::Rectangle<int> rect;
        std::string action;
    };

    void pointer_down(const juce::MouseEvent& e) override;
    void pointer_drag(const juce::MouseEvent& e) override;
    void pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release) override;

    void place();
    void scroll_to(int scroll);
    [[nodiscard]] bool learning() const noexcept { return learn_ != nullptr && learn_->on(); }
    [[nodiscard]] std::vector<Hit> learn_hits() const;
    [[nodiscard]] juce::Rectangle<int> list_area() const;
    [[nodiscard]] juce::Rectangle<int> body_area() const;
    [[nodiscard]] juce::Colour colour_of(int colour) const;

    void paint_item(juce::Graphics& g, const ui::ClipListItem& item, juce::Rectangle<int> r) const;
    void paint_row(juce::Graphics& g, const ui::ClipListRow& row, juce::Rectangle<int> r, bool cursor) const;
    void paint_hear(juce::Graphics& g, ui::ClipHearLook look, juce::Rectangle<int> r) const;

    ui::ClipList list_;
    ui::ClipListPlacement place_;
    ui::ClipListLayout parts_;
    juce::Rectangle<int> cell_;
    juce::Colour colour_;
    std::size_t cursor_ = 0;
    int scroll_ = 0;
    int scroll_at_down_ = 0;
    bool drag_body_ = false;
    bool open_ = false;
    juce::String status_;
    bool status_error_ = false;
    float wheel_ = 0.0f;
    ui::LearnSession* learn_ = nullptr;
    const engine::Mapping* mapping_ = nullptr;
    const ui::ClipListHear* hear_ = nullptr;
    bool blink_ = false;
};

} // namespace pun::app
