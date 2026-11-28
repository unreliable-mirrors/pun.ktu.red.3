// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The SONG CHAIN strip (issues #146, #147; ADR 0074, 0170, 0171): CONTEXT
// (F1) in SCENES, in the bottom row.
//
// - The line (64, and the top of 220 / 400): ▶ CHAIN (■ while the chain
//   plays: the transport's STOP; ▶ folds the chain to 64), NOW · NEXT, the
//   map of the whole song with its playhead (a tap jumps to the step under
//   it; at 400 it selects it), the time (bars and m:ss), RESUME with HELD
//   (only while HELD), + STEP (64 / 220: grows to 400) or ▶ FROM SEL (400),
//   LOOP, HEIGHT.
// - 220 / 400: the step tiles (24 px a bar), the playing one filled with its
//   bar cells, the cued one dashed with the 40% fill, CHAIN NEXT dashed. A
//   drag or the wheel scrolls them; they follow the playing step (a hand
//   scroll holds until the next step). At 64 / 220 a tap jumps to the step
//   on the next bar line (stopped: plays the chain from it); at 400 it
//   selects it (outlined). A long press selects it and grows the chain to
//   400.
// - 400 (issue #147): under the tiles the step edit strip (◀ MOVE, MOVE ▶,
//   the scene, LEN - / value / + / DEFAULT, REPEAT - / ×N / +, DUP, the
//   two-step delete, the info line), and the + SCENE picker under it.
// - Repaints only what changed: each part when its look changes, and in the
//   strip only the tiles whose look changed (the playing tile on a bar line).
//
// - MIDI learn (issue #149): the parts stop acting; a tap picks a learn
//   target (ui::chain_learn_hits: ▶ / ■, ◀ PREV / NEXT ▶ over NOW · NEXT,
//   RESUME, ▶ FROM SEL at 400, LOOP), each wearing its tag. A learned
//   control performs the action (perform), shown or not.
//
// No part takes keyboard focus (Control, 0102). The logic is in
// pun/ui/song_chain.hpp, unit tested.

#include "Controls.h"

#include <pun/ui/song_chain.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace pun::app {

class ChainComponent;

// One painted part of the line (and the edit strip's texts).
class ChainPart final : public Control {
public:
    enum class Kind { play, now, map, time, loop, resume, height, step, hint, info, pick_label, export_ };
    static constexpr std::size_t kinds = 12;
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
    void mouseMove(const juce::MouseEvent& e) override;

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
    int down_x_ = 0;
    float wheel_ = 0.0f;
    std::uint64_t tile_repaints_ = 0;
    std::uint64_t full_repaints_ = 0;
};

// A value of the edit strip (LEN, ×N): framed text. A drag (right or up is
// more) changes it by whole steps, one undo step for the whole drag.
class ChainValue final : public Control {
public:
    explicit ChainValue(int px_per_step);

    void set_text(const juce::String& text);
    [[nodiscard]] const juce::String& text() const noexcept { return text_; }
    void paint(juce::Graphics& g) override;

    // The steps from where the drag started; `first`: its first change.
    std::function<void(int steps, bool first)> on_drag;

private:
    void pointer_down(const juce::MouseEvent& e) override;
    void pointer_drag(const juce::MouseEvent& e) override;
    void pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release) override;

    int px_;
    juce::String text_;
    int steps_ = 0;
    bool changed_ = false;
    bool dragging_ = false;
};

class ChainComponent final : public juce::Component {
public:
    explicit ChainComponent(ui::ViewModel& model);
    ~ChainComponent() override;

    // HEIGHT (64 -> 220 -> 400), as the other tabs.
    std::function<void()> on_height;
    // Issue #147: a height asked for (+ STEP, a long press: 400; ▶ CHAIN: 64).
    std::function<void(ui::BottomHeight height)> on_set_height;
    std::function<void(const juce::String& text, ui::MessageKind kind)> post_message;
    // Issue #160: EXPORT tapped (the frame opens or closes the panel), and a
    // learned EXPORT or RENDER (ui::ChainPerformed::app).
    std::function<void()> on_export;
    std::function<void(ui::ChainAction action)> on_app_action;
    // EXPORT's look: filled while the panel is open, the progress along its
    // bottom while an export runs (0..1; repaints only on a change).
    void set_export_look(bool open, bool running, float fill);

    void set_height(ui::BottomHeight height);
    // The undo focus shared with the scene grid (not owned; may be null).
    void set_undo_focus(ui::ScenesUndoFocus* focus) noexcept { undo_focus_ = focus; }
    // Once per frame, after the view model's update (while shown).
    void tick(std::uint32_t dirty, double now_ms);
    // Debug (--demo-chain): the strip scrolled by hand, a step selected.
    void show_demo(const ui::ChainDemo& demo);
    // Selects a step (+ CHAIN: the new one) and scrolls it into view.
    void select_step(std::optional<std::size_t> index);
    // Ctrl+Z / Ctrl+Y on the chain: true if a step was undone or redone.
    bool undo(bool redo);
    // Another set was opened: no selection, the picker back to + SCENE.
    void set_opened();
    // MIDI learn (issue #149): the bar's session and the mapping (not owned).
    void set_learn(ui::LearnSession* learn) noexcept { learn_ = learn; }
    void set_mapping(const engine::Mapping* mapping);
    // A learned MIDI control: the action, as the part's tap.
    void perform(ui::ChainAction action, bool pressed);
    [[nodiscard]] bool learning() const noexcept { return learn_ != nullptr && learn_->on(); }
    [[nodiscard]] const std::vector<ui::ChainLearnHit>& learn_hits() const noexcept { return hits_; }

    // For tests.
    [[nodiscard]] const ui::ChainLayout& chain_layout() const noexcept { return layout_; }
    [[nodiscard]] const ui::ChainEditLayout& edit_layout() const noexcept { return edit_; }
    [[nodiscard]] const ui::ChainPickerLayout& picker_layout() const noexcept { return picker_; }
    [[nodiscard]] ChainPart& part(ChainPart::Kind kind) noexcept { return *parts_[static_cast<std::size_t>(kind)]; }
    [[nodiscard]] ChainStrip& strip() noexcept { return *strip_; }
    [[nodiscard]] const std::vector<ui::ChainSpan>& map_blocks() const noexcept { return map_; }
    [[nodiscard]] bool follow_held() const noexcept { return follow_.held(); }
    [[nodiscard]] std::optional<std::size_t> selected() const noexcept { return selection_.index(chain()); }
    [[nodiscard]] ui::ChainPickerMode picker_mode() const noexcept { return picker_mode_; }
    // The edit strip's buttons by name ("move<", "move>", "scene", "len-",
    // "len+", "default", "rep-", "rep+", "dup", "prev", "next").
    [[nodiscard]] TapButton* edit_button(const std::string& name) noexcept;
    [[nodiscard]] ChainValue& len_value() noexcept { return *len_; }
    [[nodiscard]] ChainValue& rep_value() noexcept { return *rep_; }
    [[nodiscard]] DeleteButton& step_delete() noexcept { return delete_; }
    // The picker's tile `i` on its page (nullptr past the page).
    [[nodiscard]] TapButton* picker_tile(std::size_t i) noexcept;

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;

    // The parts' callbacks.
    void paint_part(juce::Graphics& g, const ChainPart& part) const;
    void part_tapped(const ChainPart& part, juce::Point<int> at);
    void step_tapped(std::size_t index);
    void step_long_pressed(std::size_t index);
    void hand_scroll(int offset);

private:
    [[nodiscard]] const ui::ViewModel::ChainView& chain() const noexcept { return model_.chain(); }
    [[nodiscard]] const engine::ChainPositionEvent& position() const noexcept { return model_.state().chain; }
    [[nodiscard]] bool editing() const noexcept { return height_ == ui::BottomHeight::grown && !layout_.strip.empty(); }
    void apply_layout();
    void layout_edit();
    void refresh(bool force);
    void refresh_edit();
    void place(juce::Component& c, const ui::Rect& r);
    void ask_height(ui::ChainHeightCause cause);
    void touched_chain() noexcept;
    void edit_action(const std::string& name);
    void value_dragged(bool length, int steps, bool first);
    void picked(std::size_t tile);
    void reveal(std::size_t index);
    void message(const juce::String& text, ui::MessageKind kind = ui::MessageKind::info);
    [[nodiscard]] juce::String learn_key() const;
    [[nodiscard]] juce::String learn_tag(ui::ChainAction action) const;
    void apply_learn_mode();

    ui::ViewModel& model_;
    ui::BottomHeight height_ = ui::BottomHeight::normal;
    ui::ChainLayout layout_;
    bool laid_held_ = false;
    bool laid_learn_ = false; // laid out for MIDI learn (RESUME shows; issue #149)
    ui::LearnSession* learn_ = nullptr;
    const engine::Mapping* mapping_ = nullptr;
    juce::String learn_key_ = "off";
    std::vector<ui::ChainLearnHit> hits_;
    std::array<std::unique_ptr<ChainPart>, ChainPart::kinds> parts_;
    std::unique_ptr<ChainStrip> strip_;

    // The edit strip and the picker (400; issue #147). Made once and kept.
    ui::ChainEditLayout edit_;
    ui::ChainPickerLayout picker_;
    std::vector<std::pair<std::string, std::unique_ptr<TapButton>>> buttons_;
    std::unique_ptr<ChainValue> len_;
    std::unique_ptr<ChainValue> rep_;
    DeleteButton delete_;
    std::vector<std::unique_ptr<TapButton>> picks_;
    ui::ChainSelection selection_;
    ui::ChainPickerMode picker_mode_ = ui::ChainPickerMode::add;
    std::size_t picker_page_ = 0;
    std::size_t picker_scenes_ = ~std::size_t{0}; // the scene count the picker was laid out for
    ui::ChainEditLook edit_look_;
    ui::ScenesUndoFocus* undo_focus_ = nullptr;
    std::uint32_t drag_base_ = 0;
    bool drag_done_ = false; // the drag made its undo step (the rest fold into it)
    engine::ChainStepId edit_selected_ = engine::no_chain_step;
    std::optional<std::size_t> reveal_;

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
    ui::ChainTimeText time_next_; // one bar on, while it plays: made ahead (issue #150)
    int playhead_ = 0;
    int offset_ = 0;
    ui::ChainFollow follow_;
    bool export_open_ = false; // issue #160
    bool export_running_ = false;
    float export_fill_ = 0.0f;
};

} // namespace pun::app
