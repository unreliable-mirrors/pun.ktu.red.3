// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// SETS in the app (issue #140; ADR 0166): NEW, OPEN..., SAVE and SAVE AS...
// from the logo's set menu and Ctrl+N / O / S / Shift+S, the set's name and
// unsaved dot under the logo, and the stage-styled box that asks before
// unsaved changes are lost (NEW, OPEN, quitting).
//
// - Saving: the set is captured here, on the control (message) thread, in
//   one go (Engine::capture_set, plus the TRACKS row), and written on the
//   set thread (platform::SetIo). The message slot says SAVING..., then
//   SAVED <name> or a red NOT SAVED: <reason>. The set is clean at the mark
//   taken at its capture, so a change made while it writes keeps the dot.
//   One save at a time: one asked for meanwhile waits, and several fold
//   into one more save.
// - Opening: the file is read, checked and decoded on the set thread; the
//   current set is untouched until that succeeded (else a red CAN'T OPEN:
//   <reason>). Then playback stops, recording stops, the notes fade (PANIC),
//   and once no track records (and the fade had its time) the new set
//   replaces the old one in one go (Engine::restore_set); the frame resets
//   what pointed into the old set (`opened`). NEW is the same with an empty
//   set.
// - The audio thread does no work for any of it.
//
// OPEN RECENT (#141): the last 8 sets opened or saved (ui::RecentSets),
// kept in recent-sets.txt next to the device settings and written when it
// changes; an entry opens through open_path(), and one whose file is gone
// says SET NOT FOUND and stays in the list.
//
// Autosave and recovery (#142): every 2 minutes while the dot shows, the set
// is captured and written on the same set thread to the recovery folder
// (recovery.punk3, then recovery.json; an older recovery.punset is still
// offered and deleted alike, ADR 0189), never while a save or open is
// asked for or running; the dot stays. A save, DON'T SAVE, NEW, an opened
// set and a clean quit (end_cleanly) delete it. At start a recovery file is
// read on the set thread and offered in the message slot: RECOVER <name>
// (<time>) with RECOVER / DISCARD, or CAN'T RECOVER: <reason> with DISCARD
// only. ui::AutosaveTimer and ui::RecoveryRules hold the rules.

#include <pun/platform/document_copy.hpp>
#include <pun/platform/recovery_file.hpp>
#include <pun/platform/set_io.hpp>
#include <pun/ui/master_tab.hpp>
#include <pun/ui/recent_sets.hpp>
#include <pun/ui/recovery.hpp>
#include <pun/ui/set_session.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/tracks_row.hpp>
#include <pun/ui/view_model.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace pun::app {

// A stage-styled box over the whole frame: a title, a line and up to three
// big buttons. It takes the keys while shown (nothing plays) and a press
// outside the box does nothing. Never an OS dialog.
//
// Keys (issue #235, ADR 0274): one button is highlighted (filled), starting
// on the default button. Left / Right move the highlight, wrapping at the
// ends; Tab / Shift+Tab the same. Enter presses the highlighted button, Esc
// the cancel button. The ENTER hint sits under the highlighted button, ESC
// under the cancel button. OS key repeat is ignored: one move per press. A
// tap presses the button it lands on.
class StagePrompt final : public juce::Component {
public:
    struct Button {
        juce::String text;
    };
    StagePrompt();

    // Shows it over its parent with the buttons; `chosen` gets the index.
    // `enter_index`: the default button, highlighted first.
    void ask(const juce::String& title, const juce::String& detail, std::vector<Button> buttons, int enter_index,
             int escape_index, std::function<void(int)> chosen);
    void dismiss();
    [[nodiscard]] bool asking() const noexcept { return isVisible(); }
    [[nodiscard]] juce::Rectangle<int> box_bounds() const;
    [[nodiscard]] juce::Rectangle<int> button_bounds(int index) const;
    [[nodiscard]] const juce::String& title() const noexcept { return title_; }
    [[nodiscard]] const juce::String& detail() const noexcept { return detail_; }
    // A button pressed (a tap on it; tests).
    void press(int index) { pick(index); }
    // The highlighted button: what Enter presses.
    [[nodiscard]] int highlighted() const noexcept { return highlight_; }
    // The key hint under a button: "ENTER", "ESC", "ENTER / ESC" or empty.
    [[nodiscard]] juce::String key_hint(int index) const;

    void paint(juce::Graphics& g) override;
    void mouseDown(const juce::MouseEvent& e) override;
    bool keyPressed(const juce::KeyPress& key) override;
    bool keyStateChanged(bool is_key_down) override;

    static constexpr int box_w = 760;
    static constexpr int box_h = 248;
    static constexpr int button_w = 220;
    static constexpr int button_h = 88;

private:
    void pick(int index);
    void move_highlight(int step);

    juce::String title_;
    juce::String detail_;
    std::vector<Button> buttons_;
    int enter_ = 0;
    int highlight_ = 0;
    std::vector<int> held_keys_; // keys down (OS repeat is ignored)
    int escape_ = 0;
    std::function<void(int)> chosen_;
};

// Autosave and recovery (#142). `folder`: <base>\recovery (empty: off,
// e.g. --quit-after runs); `interval_ms`: between autosaves.
// SetSession::Recovery. At namespace scope: GCC can't use a nested struct's
// default member initializers in the enclosing class's `= {}` default
// argument (GCC bug 96645).
struct SetSessionRecovery {
    std::filesystem::path folder;
    double interval_ms = ui::autosave_interval_ms;
};

class SetSession {
public:
    struct Hooks {
        // The TRACKS row as it is now (its serial is part of the dot).
        // The set's UNDO puts its steps back into it (issue #458).
        std::function<ui::TrackList&()> row;
        // A new set is in (opened, or NEW): its row. The frame resets what
        // pointed into the old set (open strips and editors, selection).
        std::function<void(ui::TrackList)> opened;
        // Issue #226: MASTER's spectrum overlay, saved with the set (its
        // serial is part of the dot); an opened set's replaces it.
        std::function<ui::SpectrumOverlay&()> spectrum_overlay;
        std::function<void(const juce::String& text, ui::MessageKind kind)> post_message;
        std::function<void()> return_focus; // after the box or a chooser
        // Tests: instead of the system file chooser. `save`: SAVE AS...;
        // `done` gets the file, or juce::File() when cancelled.
        std::function<void(bool save, const juce::File& initial, std::function<void(const juce::File&)> done)> choose;
        // The recovery offer in the message slot (#142): shown with its text
        // (RECOVER as well as DISCARD when `can_recover`), and taken away.
        std::function<void(const juce::String& text, bool can_recover)> show_offer;
        std::function<void()> hide_offer;
    };

    using Recovery = SetSessionRecovery;

    // `host`: the frame; the box is its child. `folder`: where the choosers
    // start (made on first use). `recent_file`: OPEN RECENT's list, read
    // here and written when it changes (empty: kept in memory only).
    SetSession(engine::Engine& engine, ui::ViewModel& model, juce::Component& host, Hooks hooks,
               std::filesystem::path folder, std::filesystem::path recent_file = {}, Recovery recovery = {});
    ~SetSession(); // a save in flight finishes first (not a clean quit: see end_cleanly)

    SetSession(const SetSession&) = delete;
    SetSession& operator=(const SetSession&) = delete;

    // The menu and the keys.
    void command(ui::SetCommand command);
    [[nodiscard]] ui::SetMenuState menu_state() const noexcept;
    // The window's close or Alt+F4: `quit` runs once the set is saved or let
    // go (at once when clean); CANCEL keeps the app running.
    void request_quit(std::function<void()> quit);

    // Without a chooser (OPEN RECENT #141, tests): through the unsaved box.
    // `note`: said after OPENED <NAME> ("OPENED GIG · <note>") if it opens.
    void open_path(const std::filesystem::path& path, std::string note = {});
    // A set from outside the app (issue #341, ADR 0371): the command line, a
    // second start handing its file over, a drop on the frame (#342); later
    // the OS's file association (#343-#345). As OPEN... from the menu:
    // through the unsaved box, then OPENED <NAME>, or CAN'T OPEN: <reason>
    // in red with the set as it was. A file that isn't there says CAN'T
    // OPEN: SET NOT FOUND without asking; while another open, the box or a
    // chooser is under way it says CAN'T OPEN: BUSY and nothing else
    // happens. True when the open (or the box) started. `note` as open_path's
    // (a drop's ignored files, ui::drop_ignored_note).
    bool open_from_outside(const std::filesystem::path& path, std::string note = {});
    // A save to `path` (with .punk3 added unless it ends in .punk3 or
    // .punset); it becomes the set's file once written.
    void save_to(const std::filesystem::path& path);

    // OPEN RECENT (#141): the submenu as it shows now (each file checked on
    // disk), an entry chosen (SET NOT FOUND when its file is gone; it stays
    // in the list), and CLEAR LIST.
    [[nodiscard]] ui::RecentSetMenu recent_menu() const;
    void open_recent(const std::filesystem::path& path);
    void clear_recent();
    [[nodiscard]] const ui::RecentSets& recent() const noexcept { return recent_; }

    // The recovery offer (#142): RECOVER opens the recovered set (through the
    // unsaved box) at its own path or as UNTITLED, with the dot; DISCARD
    // deletes the file.
    void recover();
    void discard_recovery();
    // The app quits normally: the recovery file goes (written before the set
    // thread finishes). Not called on a crash.
    void end_cleanly();
    [[nodiscard]] bool offering() const noexcept { return rules_.showing(); }
    [[nodiscard]] bool offer_can_recover() const noexcept { return rules_.can_recover(); }
    [[nodiscard]] const juce::String& offer_text() const noexcept { return offer_text_; }
    [[nodiscard]] const ui::RecoveryRules& recovery_rules() const noexcept { return rules_; }
    [[nodiscard]] const ui::AutosaveTimer& autosave() const noexcept { return timer_; }
    [[nodiscard]] const std::filesystem::path& recovery_folder() const noexcept { return recovery_.folder; }
    // "14:32" today, else "25 NOV 14:32" (local time).
    [[nodiscard]] static juce::String recovery_time_text(std::int64_t written_ms);

    // Once per frame (polls the set thread, runs an open's steps).
    void tick(double now_ms);

    // The set as a save writes it (the engine's, plus the TRACKS row) and
    // the mark it is clean at once written.
    [[nodiscard]] engine::SetState capture() const;
    [[nodiscard]] ui::SetMark mark() const;

    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }
    [[nodiscard]] std::string name() const { return ui::set_display_name(path_); }
    [[nodiscard]] bool dirty() const { return dirty_.dirty(mark()); }
    [[nodiscard]] bool saving() const noexcept { return queue_.writing(); }
    [[nodiscard]] bool opening() const noexcept { return open_.phase != OpenPhase::idle; }
    // An open, the unsaved box or a chooser is under way: a set from outside is turned away.
    [[nodiscard]] bool busy() const noexcept { return opening() || flow_.busy() || choosing_; }
    [[nodiscard]] const ui::UnsavedFlow& flow() const noexcept { return flow_; }
    [[nodiscard]] StagePrompt& prompt() noexcept { return *prompt_; }
    [[nodiscard]] platform::SetIo& io() noexcept { return *io_; }
    [[nodiscard]] const std::filesystem::path& folder() const noexcept { return folder_; }

    // How long an open waits for the PANIC fade before replacing the set,
    // and at most for recording to stop.
    static constexpr double fade_wait_ms = 60.0;
    static constexpr double record_wait_ms = 1500.0;

private:
    enum class OpenPhase : std::uint8_t { idle, reading, stopping };
    struct Open {
        OpenPhase phase = OpenPhase::idle;
        std::uint64_t ticket = 0;
        std::filesystem::path path; // empty: NEW
        std::optional<engine::SetState> state;
        double since_ms = -1.0;
        int idle_ticks = 0;
        bool recovered = false; // RECOVER: the recovery file's set
        std::string note;       // issue #222: what moving a 3.0.1 set's sends did ("": nothing)
        std::string extra;      // issue #342: open_path's note ("": none)
    };
    struct Writing {
        std::uint64_t ticket = 0;
        ui::SaveRequest request;
        ui::SetMark mark;
        ui::SetHistory::Mark history; // issue #451: the undo stack at the capture
        std::uint64_t generation = 0;
    };

    void handle(const ui::UnsavedFlow::Result& r);
    void run_action(ui::SetAction action);
    void ask();
    void save_for_flow();
    void choose_save_path(bool continues);
    void choose_open_path();
    void request_save(ui::SaveRequest request);
    void start_save(const ui::SaveRequest& request);
    void save_done(const platform::SetIo::Done& done);
    void start_open(const std::filesystem::path& path);
    void start_replace(engine::SetState state, std::filesystem::path path);
    void open_read(platform::SetIo::Done done);
    void step_open(double now_ms);
    void replace();
    void message(const juce::String& text, ui::MessageKind kind = ui::MessageKind::info);
    void focus_back();
    void choose(bool save, const juce::File& initial, std::function<void(const juce::File&)> done);
    [[nodiscard]] juce::File folder_file() const;
    void remember(const std::filesystem::path& path); // opened or saved: on top of OPEN RECENT
    void write_recent() const;
    // Autosave and recovery (#142).
    void offer_read(platform::SetIo::Done done);
    void start_recover();
    void step_autosave(double now_ms);
    void autosave_done(const platform::SetIo::Done& done);
    void recovery_event(ui::RecoveryEvent event);
    void delete_recovery();
    void withdraw_offer();

    engine::Engine& engine_;
    ui::ViewModel& model_;
    juce::Component& host_;
    Hooks hooks_;
    std::filesystem::path folder_;
    std::filesystem::path recent_file_;
    ui::RecentSets recent_;
    std::unique_ptr<platform::SetIo> io_;
    std::unique_ptr<StagePrompt> prompt_;
    std::unique_ptr<juce::FileChooser> chooser_;
    std::shared_ptr<SetSession*> self_; // the choosers' way back: null once destroyed
    // Issue #274 (Android): SAVE AS's document, which each save of `path`
    // (written in the sets folder) is copied out to, in this run.
    struct CopyOut {
        std::filesystem::path path;
        std::shared_ptr<platform::Document> document;
    };
    std::optional<CopyOut> copy_out_;

    std::filesystem::path path_; // empty: UNTITLED
    ui::SetDirty dirty_;
    ui::SaveQueue queue_;
    std::optional<Writing> writing_;
    std::uint64_t generation_ = 0; // counts the sets opened (a save of an older one doesn't clean this)
    ui::UnsavedFlow flow_;
    std::filesystem::path open_after_; // OPEN RECENT's file, while the box asks
    std::string open_after_note_;      // and open_path's note
    std::function<void()> quit_;
    Open open_;
    double now_ms_ = 0.0;
    bool choosing_ = false;

    Recovery recovery_;
    ui::RecoveryRules rules_;
    ui::AutosaveTimer timer_;
    std::optional<platform::RecoveryInfo> recovery_info_; // the offered file's recovery.json
    std::optional<engine::SetState> recovered_; // read at start, kept for RECOVER
    std::string recovered_note_;                // its note (issue #222), shown once it opens
    std::uint64_t offer_ticket_ = 0;
    std::uint64_t autosave_ticket_ = 0;
    // Issue #200: what the last autosave wrote, so the next one copies the
    // samples that haven't changed. Used only on the set thread (each
    // autosave job holds it).
    std::shared_ptr<platform::SetWriteCache> autosave_cache_ = std::make_shared<platform::SetWriteCache>();
    bool recover_next_ = false; // the unsaved box asks before RECOVER
    juce::String offer_text_;
};

} // namespace pun::app
