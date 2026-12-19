// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The TOP BAR block (issue #79; ADR 0070, 0071, 0021, 0061, 0094, 0103):
// the always-visible bar in the frame's top 48 px. Left to right: the logo
// (the set menu), INSTRUMENT / SCENES, PLAY / STOP / bar.beat with the beat
// squares, tempo - / value / + / TAP, CLICK, SYNC, the message slot, KEYS,
// the MAIN meter with CLIP, CPU / voices, VIS and PANIC.
//
// - Every part is a 44 px tile (a Control from the primitives, 0102: it
//   never takes keyboard focus) placed by ui::layout_top_bar() for the
//   width; each repaints only when what it shows changes.
// - Actions fire on the press (a stage instrument): PLAY, STOP, -, +, TAP,
//   CLICK, the view, VIS. PANIC fires PANIC on the press and PANIC HOLD
//   when still held after 1 s (0094). A tap on the tempo value types a
//   tempo: a capture takes the keys only while typing (Enter sets, Esc
//   keeps the old one) and hands them back.
// - Keys (from the frame): SPACE play / stop, \ TAP, F11 VIS, - / + the
//   tempo (Shift: 0.10), Ctrl+L MIDI learn, Esc leaves learn or full-screen.
//   Every action is also an app action a MIDI control can be learned to
//   (perform()).
// - MIDI learn: each mappable part wears its tag (or a dashed + LEARN);
//   a tap picks the part, and the message slot becomes the learn strip with
//   FORGET and DONE. With no part picked it shows notes (ADR 0206): what a
//   moved control is mapped to, and the warning when a note is taken.
// - Full-screen visuals: only the top-right strip (position, tempo, VIS,
//   PANIC, and an alert when the CPU alarm, CLIP or an error is lit).
// - Help and feedback (issue #382, ADR 0408): the logo menu ends with
//   MANUAL, ASK A QUESTION, SUGGEST AN IDEA, REPORT A BUG, OPEN LOG FOLDER;
//   the ? held 500 ms opens the same five beside it (a tap: the manual at
//   what is on screen, on the release).
//
// The logic (tempo, TAP, CPU levels, KEYS, messages, learn, layout) is in
// pun/ui/top_bar.hpp and pun/ui/cpu_monitor.hpp, unit tested.

#include "Controls.h"

#include <pun/engine/input_mapping.hpp>
#include <pun/ui/feedback.hpp>
#include <pun/ui/recent_sets.hpp>
#include <pun/ui/set_session.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace pun::app {

class TopBarComponent;

// One part of the bar: a Control (no focus, the press gesture) that the bar
// paints.
class BarTile final : public Control {
public:
    BarTile(TopBarComponent& owner, ui::BarPart part);

    void paint(juce::Graphics& g) override;
    void set_look(const juce::String& look); // repaints only on a change
    [[nodiscard]] ui::BarPart part() const noexcept { return part_; }
    [[nodiscard]] bool down() const noexcept { return down_; }
    [[nodiscard]] const juce::String& look() const noexcept { return look_; } // for tests

private:
    void pointer_down(const juce::MouseEvent& e) override;
    void pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release) override;

    TopBarComponent& owner_;
    ui::BarPart part_;
    juce::String look_;
    bool down_ = false;
};

class TopBarComponent final : public juce::Component {
public:
    explicit TopBarComponent(ui::ViewModel& model);
    ~TopBarComponent() override;

    // The frame and the app.
    std::function<void()> on_toggle_view;
    std::function<void()> on_toggle_visuals; // full-screen visuals
    // Issue #89: VIS held 500 ms opens the VIS strip (0076); with this set a
    // tap on VIS acts on the release.
    std::function<void()> on_hold_visuals;
    std::function<void()> on_open_master;    // the bottom row's MASTER tab (F4)
    std::function<void()> on_open_settings;  // the device dialog
    std::function<void()> on_open_utility;
    std::function<void()> on_learn_changed;
    std::function<void(const std::string& app)> on_forget; // the learn strip's FORGET
    std::function<void()> on_open_mappings;  // the set menu's MAPPINGS... (ADR 0206)
    std::function<void()> on_open_about;     // the logo menu's ABOUT... (issue #401, ADR 0421)
    std::function<void()> on_help;           // ? : the manual for what is on screen (issue #366)
    // Issue #382 (ADR 0408): an item of the logo menu's help part or of the
    // ? held (MANUAL, ASK A QUESTION, SUGGEST AN IDEA, REPORT A BUG, OPEN
    // LOG FOLDER).
    std::function<void(ui::FeedbackItem item)> on_feedback;
    // The logo menu and the ? held's menu (public for the demo states).
    void show_set_menu();
    void show_help_menu();
    // Where the menus open: unset, as windows of their own; set (tests),
    // inside that component.
    juce::Component* menu_parent = nullptr;
    // The demo states (--demo-menu): the logo menu or the ? held's drawn as
    // they open, in `parent` under their tile (a real menu closes at once
    // while the app is not in front, which a snapshot run never is).
    void show_menu_picture(bool help, juce::Component& parent);
    // ADR 0206: a line in the learn strip while no part is picked, for `ms`
    // (WHAT'S MAPPED?: "C2 (CH1) → TRACK FX SLOT 1 ON" with FORGET; the
    // warning "C2 WON'T PLAY NOTES ANY MORE" with UNDO), a button at its
    // right (empty: none) that calls `on_button` and takes the line away.
    // The next note replaces it; picking a part hides it.
    void show_learn_note(const juce::String& heading, const juce::String& text, const juce::String& button,
                         std::function<void()> on_button, double ms);
    void clear_learn_note();
    [[nodiscard]] bool learn_note_shown() const noexcept;
    [[nodiscard]] juce::String learn_note() const;        // shown now (tests)
    [[nodiscard]] juce::String learn_note_button() const;
    [[nodiscard]] juce::Range<int> learn_note_button_range() const; // in the message tile
    std::function<void()> return_focus;      // after typing or a menu
    // SETS (issue #140): the set menu's NEW / OPEN... / SAVE / SAVE AS... and
    // Ctrl+N / O / S / Shift+S, and whether they are available now.
    std::function<void(ui::SetCommand command)> on_set_command;
    std::function<ui::SetMenuState()> set_menu_state;
    // OPEN RECENT ▸ (issue #141), after OPEN...: the submenu as it shows when
    // the menu opens, an entry chosen, and CLEAR LIST.
    std::function<ui::RecentSetMenu()> recent_sets;
    std::function<void(const std::filesystem::path& path)> on_open_recent;
    std::function<void()> on_clear_recent;
    // The logo menu's entries as it would show now, top to bottom (tests;
    // issue #450: FROM SET... after OPEN RECENT), and choosing one by its
    // text as a tap does (true when it was there and enabled).
    [[nodiscard]] juce::StringArray set_menu_texts() const;
    bool choose_set_menu(const juce::String& text);
    // The recovery offer (issue #142): in the message slot until answered or
    // taken away, RECOVER (when it can) and DISCARD at its right. A message
    // posted meanwhile takes the line until tapped or cleared; the MIDI learn
    // strip comes first.
    std::function<void()> on_recover;
    std::function<void()> on_discard;
    void show_offer(const juce::String& text, bool can_recover);
    void hide_offer();
    [[nodiscard]] bool offering() const noexcept { return offer_shown_; }
    [[nodiscard]] bool offer_can_recover() const noexcept { return offer_can_recover_; }
    [[nodiscard]] const juce::String& offer_text() const noexcept { return offer_text_; }
    // A button's x range in the message tile (from its left; tests).
    [[nodiscard]] juce::Range<int> offer_button(bool recover) const;

    void set_view(ui::View view);
    void set_fullscreen(bool on);
    // The GPU budget froze the visuals: VIS reads "VIS ||" (0076).
    void set_vis_paused(bool paused);
    [[nodiscard]] bool fullscreen() const noexcept { return fullscreen_; }
    // The mapping the tags come from (the input manager's; call again when it
    // changes). Not owned.
    void set_mapping(const engine::Mapping* mapping);
    void set_keys(ui::KeysView keys);
    void post_message(const juce::String& text, ui::MessageKind kind);
    // Issue #160: a message with a button at its right (EXPORTED ... with OPEN
    // FOLDER), shown while that message is; a tap on it calls `on_action`.
    void post_message(const juce::String& text, ui::MessageKind kind, const juce::String& action,
                      std::function<void()> on_action);
    // The button's word while its message shows (empty: none), its x range
    // in the message tile (tests).
    [[nodiscard]] juce::String message_action() const;
    [[nodiscard]] juce::Range<int> message_action_button() const;
    // The set's name under the logo (UNTITLED, or the file's) and the unsaved dot.
    void set_set_name(const juce::String& name, bool dirty);
    [[nodiscard]] const juce::String& set_name() const noexcept { return set_name_; }
    [[nodiscard]] bool set_dirty() const noexcept { return set_dirty_; }

    // Once per frame, after the view model's update.
    void tick(std::uint32_t dirty, double now_ms);

    // A bar action (ui::bar_action), from a tap, a key or a learned MIDI
    // control. `fine`: Shift with - / +.
    void perform(std::string_view action, bool pressed, double now_ms, bool fine = false);
    // A key the frame did not use itself; true when the bar used it.
    bool key_pressed(const juce::KeyPress& key);
    // The frame's keyStateChanged: forgets bar keys let go (no OS repeat).
    void key_state_changed();

    [[nodiscard]] ui::LearnSession& learn() noexcept { return learn_; }
    void set_learn(bool on);
    [[nodiscard]] bool typing() const noexcept { return typing_.active(); }
    void begin_typing();
    [[nodiscard]] const ui::TopBarLayout& bar_layout() const noexcept { return layout_; }
    [[nodiscard]] const ui::MessageSlot& message() const noexcept { return message_; }
    [[nodiscard]] BarTile& tile(ui::BarPart part) noexcept { return *tiles_[static_cast<std::size_t>(part)]; }

    void paint(juce::Graphics& g) override;
    void resized() override;

    // BarTile's callbacks.
    void paint_part(juce::Graphics& g, const BarTile& tile);
    void part_pressed(ui::BarPart part, float x);
    void part_released(ui::BarPart part);

private:
    class KeyCapture;
    friend class KeyCapture;
    class MenuPicture;

    void apply_layout();
    void sync_layout(double now_ms);
    void refresh_looks(double now_ms);
    [[nodiscard]] juce::String look_of(ui::BarPart part, double now_ms) const;
    [[nodiscard]] juce::PopupMenu set_menu(const std::shared_ptr<ui::RecentSetMenu>& recent) const;
    void set_menu_chosen(int result, const ui::RecentSetMenu& recent);
    [[nodiscard]] juce::PopupMenu help_menu() const;
    void add_feedback_items(juce::PopupMenu& menu) const;
    bool feedback_chosen(int result);
    [[nodiscard]] juce::PopupMenu::Options menu_options(juce::Component& target) const;
    void typing_key(const juce::KeyPress& key);
    void end_typing(bool commit);
    [[nodiscard]] bool blink_on(double now_ms) const noexcept;
    [[nodiscard]] juce::String learn_text(ui::BarPart part) const;
    [[nodiscard]] juce::String alert_text() const;

    // The part painters.
    void paint_logo(juce::Graphics& g, juce::Rectangle<int> r) const;
    void paint_view(juce::Graphics& g, juce::Rectangle<int> r, ui::BarPart part, bool down) const;
    void paint_play(juce::Graphics& g, juce::Rectangle<int> r, bool down) const;
    void paint_position(juce::Graphics& g, juce::Rectangle<int> r) const;
    void paint_tempo(juce::Graphics& g, juce::Rectangle<int> r) const;
    void paint_meter(juce::Graphics& g, juce::Rectangle<int> r) const;
    void paint_launch_q(juce::Graphics& g, juce::Rectangle<int> r, bool down) const;
    void paint_message(juce::Graphics& g, juce::Rectangle<int> r) const;
    void paint_keys(juce::Graphics& g, juce::Rectangle<int> r) const;
    void paint_master(juce::Graphics& g, juce::Rectangle<int> r) const;
    void paint_cpu(juce::Graphics& g, juce::Rectangle<int> r) const;
    void paint_cpu_history(juce::Graphics& g, juce::Rectangle<int> r) const;
    void paint_time(juce::Graphics& g, juce::Rectangle<int> r) const;
    void paint_scene(juce::Graphics& g, juce::Rectangle<int> r) const;
    void paint_alert(juce::Graphics& g, juce::Rectangle<int> r) const;
    void paint_word(juce::Graphics& g, juce::Rectangle<int> r, const juce::String& word, bool lit, bool down,
                    juce::Colour colour) const;
    void paint_learn(juce::Graphics& g, juce::Rectangle<int> r, ui::BarPart part) const;

    ui::ViewModel& model_;
    ui::View view_ = ui::View::instrument;
    bool fullscreen_ = false;
    const engine::Mapping* mapping_ = nullptr;
    ui::KeysView keys_;
    juce::String set_name_ = "UNTITLED";
    bool set_dirty_ = false;
    ui::MessageSlot message_;
    ui::LearnSession learn_;
    ui::TempoTyping typing_;
    ui::TapTempo tap_;
    ui::TopBarLayout layout_;
    bool layout_message_shown_ = false;
    bool layout_offer_ = false;
    juce::String offer_text_;
    bool offer_shown_ = false;
    bool offer_can_recover_ = false;
    std::uint32_t offer_serial_ = 0; // the message slot's serial when the offer came
    juce::String action_text_;              // issue #160: the message's button
    std::function<void()> action_fn_;
    std::uint32_t action_serial_ = 0;      // the message it belongs to
    juce::String note_heading_;             // ADR 0206: the learn strip's note
    juce::String note_text_;
    juce::String note_button_;
    std::function<void()> note_fn_;
    double note_until_ms_ = 0.0;
    std::uint32_t note_serial_ = 0;
    std::array<std::unique_ptr<BarTile>, ui::bar_part_count> tiles_;
    std::unique_ptr<KeyCapture> capture_;
    std::unique_ptr<juce::LookAndFeel_V4> menu_look_;
    std::unique_ptr<juce::Component> menu_picture_; // --demo-menu (issue #382)

    // Times (ms, the frame's clock).
    double now_ms_ = 0.0;
    double beat_ms_ = 0.0;         // when the grid's last beat arrived
    std::uint32_t last_bar_ = ~0u;
    std::uint32_t last_beat_ = ~0u;
    double panic_down_ms_ = -1.0;  // PANIC held since (-1: not held)
    bool panic_held_fired_ = false;
    double vis_down_ms_ = -1.0;    // VIS held since (-1: not held)
    bool vis_held_fired_ = false;
    double help_down_ms_ = -1.0;   // ? held since (-1: not held; issue #382)
    bool help_held_fired_ = false;
    bool vis_paused_ = false;
    float peak_hold_ = 0.0f;       // MAIN's peak readout, held 2 s
    double peak_hold_until_ = 0.0;
    double play_start_ms_ = -1.0;  // TIME's elapsed
    double elapsed_ms_ = 0.0;
    bool was_playing_ = false;
    std::vector<int> held_keys_;   // bar keys down (OS repeat is ignored)
};

} // namespace pun::app
