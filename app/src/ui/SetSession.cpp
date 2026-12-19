// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "SetSession.h"

#include "FilePicker.h"
#include "Theme.h"
#include "WindowPlacement.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>

namespace pun::app {

namespace {

juce::String str(std::string_view s) { return juce::String::fromUTF8(s.data(), static_cast<int>(s.size())); }

std::filesystem::path path_of(const juce::File& f)
{
    return std::filesystem::path(f.getFullPathName().toWideCharPointer());
}

juce::File file_of(const std::filesystem::path& p) { return juce::File(juce::String(p.wstring().c_str())); }

} // namespace

// ---------------------------------------------------------------------------
// StagePrompt

StagePrompt::StagePrompt()
{
    setVisible(false);
    setWantsKeyboardFocus(true);
    setInterceptsMouseClicks(true, false);
}

void StagePrompt::ask(const juce::String& title, const juce::String& detail, std::vector<Button> buttons,
                      int enter_index, int escape_index, std::function<void(int)> chosen)
{
    title_ = title;
    detail_ = detail;
    buttons_ = std::move(buttons);
    enter_ = enter_index;
    escape_ = escape_index;
    highlight_ = enter_index;
    // A key still held from before (the Enter that pressed an earlier box)
    // stays a repeat; one let go while the box was hidden is forgotten.
    std::erase_if(held_keys_, [](int code) { return !juce::KeyPress::isKeyCurrentlyDown(code); });
    chosen_ = std::move(chosen);
    if (auto* parent = getParentComponent()) {
        setBounds(parent->getLocalBounds());
    }
    setVisible(true);
    toFront(false);
    grabKeyboardFocus();
    repaint();
}

void StagePrompt::dismiss()
{
    chosen_ = {};
    setVisible(false);
}

juce::Rectangle<int> StagePrompt::box_bounds() const
{
    const int w = std::min(box_w, getWidth() - 32);
    const int h = std::min(box_h, getHeight() - 32);
    return getLocalBounds().withSizeKeepingCentre(std::max(0, w), std::max(0, h));
}

juce::Rectangle<int> StagePrompt::button_bounds(int index) const
{
    const auto box = box_bounds();
    const int n = static_cast<int>(buttons_.size());
    if (index < 0 || index >= n) {
        return {};
    }
    const int gap = 16;
    const int w = std::min(button_w, (box.getWidth() - 48 - gap * (n - 1)) / std::max(1, n));
    const int total = w * n + gap * (n - 1);
    const int x = box.getCentreX() - total / 2 + index * (w + gap);
    return {x, box.getBottom() - 24 - button_h, w, button_h};
}

void StagePrompt::paint(juce::Graphics& g)
{
    // The frame stays visible behind, dimmed: the box is part of the stage.
    g.fillAll(theme::background.withAlpha(0.82f));
    const auto box = box_bounds();
    g.setColour(theme::background);
    g.fillRect(box);
    g.setColour(theme::lavender);
    g.drawRect(box, 3);
    auto in = box.reduced(24, 20);
    g.setFont(theme::font(30.0f));
    g.setColour(theme::lavender);
    g.drawFittedText(title_, in.removeFromTop(40), juce::Justification::centredLeft, 1, 0.8f);
    in.removeFromTop(8);
    g.setFont(theme::font(20.0f));
    g.setColour(theme::green);
    g.drawFittedText(detail_, in.removeFromTop(28), juce::Justification::centredLeft, 1, 0.8f);
    for (int i = 0; i < static_cast<int>(buttons_.size()); ++i) {
        const auto r = button_bounds(i);
        // The highlighted button is filled and ringed; the others outlined.
        const bool lit = i == highlight_;
        g.setColour(theme::green);
        if (lit) {
            g.fillRect(r);
            g.drawRect(r.expanded(6), 3);
        } else {
            g.drawRect(r, 2);
        }
        const auto ink = lit ? theme::background : theme::green;
        auto t = r.reduced(8, 8);
        const auto& b = buttons_[static_cast<std::size_t>(i)];
        const auto hint = key_hint(i);
        g.setColour(ink);
        g.setFont(theme::font(24.0f));
        g.drawFittedText(b.text, hint.isEmpty() ? t : t.removeFromTop(t.getHeight() - 20),
                         juce::Justification::centred, 1, 0.7f);
        if (hint.isNotEmpty()) {
            g.setFont(theme::font(14.0f));
            g.setColour(lit ? ink : theme::dim(theme::green));
            g.drawText(hint, t, juce::Justification::centred, false);
        }
    }
}

juce::String StagePrompt::key_hint(int index) const
{
    if (index < 0 || index >= static_cast<int>(buttons_.size())) {
        return {};
    }
    if (index == highlight_) {
        return index == escape_ ? "ENTER / ESC" : "ENTER";
    }
    return index == escape_ ? "ESC" : "";
}

void StagePrompt::move_highlight(int step)
{
    const int n = static_cast<int>(buttons_.size());
    if (n == 0) {
        return;
    }
    highlight_ = ((highlight_ + step) % n + n) % n;
    repaint();
}

void StagePrompt::mouseDown(const juce::MouseEvent& e)
{
    // On the press, as every control of the instrument.
    for (int i = 0; i < static_cast<int>(buttons_.size()); ++i) {
        if (button_bounds(i).contains(e.getPosition())) {
            pick(i);
            return;
        }
    }
}

bool StagePrompt::keyPressed(const juce::KeyPress& key)
{
    if (window_placement::is_window_key(key)) {
        return false; // Alt+Enter and Alt+F4 go on to the frame (issue #374)
    }
    const int code = key.getKeyCode();
    const bool known = code == juce::KeyPress::returnKey || code == juce::KeyPress::escapeKey ||
                       code == juce::KeyPress::leftKey || code == juce::KeyPress::rightKey ||
                       code == juce::KeyPress::tabKey;
    if (!known || std::find(held_keys_.begin(), held_keys_.end(), code) != held_keys_.end()) {
        return true; // every other key and OS repeat are eaten: nothing plays under the box
    }
    held_keys_.push_back(code);
    if (code == juce::KeyPress::returnKey) {
        pick(highlight_);
    } else if (code == juce::KeyPress::escapeKey) {
        pick(escape_);
    } else if (code == juce::KeyPress::leftKey) {
        move_highlight(-1);
    } else if (code == juce::KeyPress::rightKey) {
        move_highlight(1);
    } else {
        move_highlight(key.getModifiers().isShiftDown() ? -1 : 1); // Tab, Shift+Tab
    }
    return true;
}

bool StagePrompt::keyStateChanged(bool)
{
    std::erase_if(held_keys_, [](int code) { return !juce::KeyPress::isKeyCurrentlyDown(code); });
    return false; // the frame forgets its own keys let go as well
}

void StagePrompt::pick(int index)
{
    if (!isVisible() || index < 0 || index >= static_cast<int>(buttons_.size())) {
        return;
    }
    auto chosen = std::move(chosen_);
    dismiss();
    if (chosen) {
        chosen(index);
    }
}

// ---------------------------------------------------------------------------
// SetSession

SetSession::SetSession(engine::Engine& engine, ui::ViewModel& model, juce::Component& host, Hooks hooks,
                       std::filesystem::path folder, std::filesystem::path recent_file, Recovery recovery)
    : engine_(engine), model_(model), host_(host), hooks_(std::move(hooks)), folder_(std::move(folder)),
      recent_file_(std::move(recent_file)), io_(std::make_unique<platform::SetIo>()),
      prompt_(std::make_unique<StagePrompt>()), self_(std::make_shared<SetSession*>(this)),
      recovery_(std::move(recovery)), timer_(recovery_.interval_ms)
{
    host_.addChildComponent(*prompt_);
    // Issue #451: the undo stack sees the parts the mark counts.
    model_.history().attach(hooks_.row ? &hooks_.row() : nullptr,
                            hooks_.spectrum_overlay ? &hooks_.spectrum_overlay() : nullptr);
    dirty_.mark_clean(mark()); // the set the app started with
    model_.history().opened(); // issue #451: the set the app started with, its undo stack empty
    if (!recent_file_.empty()) { // OPEN RECENT (#141): a missing or corrupt file is an empty list
        std::ifstream in(recent_file_, std::ios::binary);
        if (in) {
            const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            recent_ = ui::parse_recent_sets(text);
        }
    }
    // Recovery (#142): a file left by a session that didn't end cleanly is
    // read on the set thread, then offered.
    if (!recovery_.folder.empty() && platform::RecoveryFiles::exists(recovery_.folder)) {
        rules_.found();
        recovery_info_ = platform::RecoveryFiles::read_info(recovery_.folder);
        offer_ticket_ = io_->read(platform::RecoveryFiles::found_set_file(recovery_.folder));
    }
}

// ---- autosave and recovery ------------------------------------------------------

juce::String SetSession::recovery_time_text(std::int64_t written_ms)
{
    const juce::Time t(static_cast<juce::int64>(written_ms));
    const juce::Time now = juce::Time::getCurrentTime();
    const bool today =
        t.getYear() == now.getYear() && t.getMonth() == now.getMonth() && t.getDayOfMonth() == now.getDayOfMonth();
    return (today ? t.formatted("%H:%M") : t.formatted("%d %b %H:%M")).toUpperCase();
}

void SetSession::offer_read(platform::SetIo::Done done)
{
    offer_ticket_ = 0;
    if (rules_.offer() != ui::RecoveryRules::Offer::reading) {
        return; // withdrawn meanwhile (another set opened): the file stays for the next start
    }
    const bool ok = done.read.state.has_value();
    rules_.read(ok);
    if (ok) {
        recovered_ = std::move(*done.read.state);
        recovered_note_ = platform::legacy_sends_note(done.read.migrated); // issue #222
        std::string name = "UNTITLED";
        std::int64_t written = 0;
        if (recovery_info_) {
            name = recovery_info_->name.empty() ? ui::set_display_name(recovery_info_->set_path) : recovery_info_->name;
            written = recovery_info_->written_ms;
        }
        if (written == 0) { // no recovery.json: the set file's own time
            written = file_of(done.path).getLastModificationTime().toMilliseconds();
        }
        offer_text_ = str(ui::recovery_offer_text(name, recovery_time_text(written).toStdString()));
    } else {
        offer_text_ = str(ui::recovery_broken_text(done.read.reason));
    }
    if (hooks_.show_offer) {
        hooks_.show_offer(offer_text_, ok);
    }
}

void SetSession::recover()
{
    if (!rules_.can_recover() || !recovered_ || opening() || flow_.busy() || choosing_) {
        return;
    }
    recover_next_ = true; // through the unsaved box, as another OPEN
    handle(flow_.request(ui::SetAction::open_recent, dirty()));
}

void SetSession::start_recover()
{
    if (!recovered_) {
        return;
    }
    if (hooks_.hide_offer) {
        hooks_.hide_offer();
    }
    engine::SetState state = std::move(*recovered_);
    recovered_.reset();
    std::filesystem::path own = recovery_info_ ? recovery_info_->set_path : std::filesystem::path();
    start_replace(std::move(state), std::move(own)); // its own path, never the recovery file's
    open_.note = std::move(recovered_note_);
    recovered_note_.clear();
    open_.recovered = true;
}

void SetSession::discard_recovery()
{
    if (!rules_.showing() || flow_.busy() || (opening() && open_.recovered)) {
        return;
    }
    rules_.answered();
    recovered_.reset();
    offer_text_.clear();
    if (hooks_.hide_offer) {
        hooks_.hide_offer();
    }
    delete_recovery();
    focus_back();
}

void SetSession::withdraw_offer()
{
    // Another set came in before the player answered: no offer, the file
    // kept (the next start offers it again).
    const bool shown = rules_.showing();
    rules_.withdraw();
    recovered_.reset();
    offer_text_.clear();
    if (shown && hooks_.hide_offer) {
        hooks_.hide_offer();
    }
}

void SetSession::end_cleanly() { recovery_event(ui::RecoveryEvent::clean_quit); }

void SetSession::recovery_event(ui::RecoveryEvent event)
{
    if (!recovery_.folder.empty() && rules_.deletes(event)) {
        delete_recovery();
    }
}

void SetSession::delete_recovery()
{
    // On the set thread, after an autosave in flight: it can't come back.
    timer_.forget();
    (void)io_->run([folder = recovery_.folder] { return platform::RecoveryFiles::remove(folder); });
}

void SetSession::step_autosave(double now_ms)
{
    if (recovery_.folder.empty() || !rules_.may_autosave()) {
        return;
    }
    // Never ahead of a save or an open: it waits until they are done.
    const bool busy = io_->outstanding() > 0 || queue_.writing() || opening() || flow_.busy() || choosing_;
    const ui::SetMark m = mark();
    if (!timer_.due(now_ms, dirty_.dirty(m), m, busy)) {
        return;
    }
    timer_.started(m, now_ms);
    // Captured here like a save (not a save: the clean mark stays).
    platform::RecoveryInfo info{path_, name(), 0};
    autosave_ticket_ = io_->run(
        [folder = recovery_.folder, state = capture(), info = std::move(info), cache = autosave_cache_] {
            return platform::RecoveryFiles::write(folder, state, info, cache.get());
        });
}

void SetSession::autosave_done(const platform::SetIo::Done& done)
{
    autosave_ticket_ = 0;
    if (timer_.finished(done.written.ok)) {
        // Quiet, once: lavender, not red.
        message(str(ui::autosave_failed_text(done.written.reason)), ui::MessageKind::info);
    }
}

// ---- OPEN RECENT --------------------------------------------------------------

ui::RecentSetMenu SetSession::recent_menu() const
{
    return ui::recent_set_menu(recent_, [](const std::filesystem::path& p) {
        std::error_code ec;
        return std::filesystem::is_regular_file(p, ec);
    });
}

void SetSession::open_recent(const std::filesystem::path& path)
{
    if (opening() || flow_.busy() || choosing_) {
        return; // greyed in the menu
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) {
        message("SET NOT FOUND", ui::MessageKind::failure); // it stays in the list
        focus_back();
        return;
    }
    open_path(path);
}

void SetSession::clear_recent()
{
    if (recent_.clear()) {
        write_recent();
    }
}

void SetSession::remember(const std::filesystem::path& path)
{
    if (recent_.push(path)) {
        write_recent();
    }
}

void SetSession::write_recent() const
{
    // Next to the device settings; a temp file renamed over the old one, so
    // a failed write leaves the old list.
    if (recent_file_.empty()) {
        return;
    }
    std::error_code ec;
    std::filesystem::create_directories(recent_file_.parent_path(), ec);
    std::filesystem::path tmp = recent_file_;
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            return;
        }
        out << ui::recent_sets_text(recent_);
        out.flush();
        if (!out) {
            out.close();
            std::filesystem::remove(tmp, ec);
            return;
        }
    }
    std::filesystem::rename(tmp, recent_file_, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
    }
}

SetSession::~SetSession()
{
    model_.history().attach(nullptr, nullptr);
    *self_ = nullptr;
    chooser_.reset();
    host_.removeChildComponent(prompt_.get());
    io_.reset(); // a save in flight is written first
}

engine::SetState SetSession::capture() const
{
    engine::SetState s = engine_.capture_set();
    if (hooks_.row) {
        s.row = ui::row_of(hooks_.row());
    }
    if (hooks_.spectrum_overlay) {
        s.spectrum = hooks_.spectrum_overlay().to_set(); // issue #226
    }
    return s;
}

ui::SetMark SetSession::mark() const
{
    return {engine_.set_revision(), hooks_.row ? hooks_.row().serial() : 0u,
            hooks_.spectrum_overlay ? hooks_.spectrum_overlay().serial() : 0u};
}

ui::SetMenuState SetSession::menu_state() const noexcept
{
    return {opening(), flow_.busy()};
}

void SetSession::message(const juce::String& text, ui::MessageKind kind)
{
    if (hooks_.post_message) {
        hooks_.post_message(text, kind);
    }
}

void SetSession::focus_back()
{
    if (hooks_.return_focus) {
        hooks_.return_focus();
    }
}

juce::File SetSession::folder_file() const
{
    const auto f = file_of(folder_);
    (void)f.createDirectory(); // made on first use
    return f;
}

void SetSession::choose(bool save, const juce::File& initial, std::function<void(const juce::File&)> done)
{
    choosing_ = true;
    auto finish = [self = self_, done = std::move(done)](const juce::File& f) {
        if (*self == nullptr) {
            return;
        }
        (*self)->choosing_ = false;
        done(f);
        (*self)->focus_back();
    };
    if (hooks_.choose) {
        hooks_.choose(save, initial, std::move(finish));
        return;
    }
    // Asynchronous: the message thread never waits on the dialog. Issue #274:
    // through file_picker. Android: OPEN copies the picked set into the sets
    // folder and opens the copy; SAVE AS writes the set there under the new
    // document's name, then save_done copies it out to the document.
    if (save) {
        file_picker::save_file(chooser_, "Save the set", initial, "*" + str(ui::set_extension), folder_,
                               [self = self_, finish](const file_picker::SaveTarget& t) {
                                   if (*self != nullptr && t.document != nullptr) {
                                       (*self)->copy_out_ =
                                           CopyOut{ui::with_set_extension(path_of(t.local)), t.document};
                                   }
                                   finish(t.local);
                               });
        return;
    }
    file_picker::open_file(chooser_, "Open a set", initial, str(ui::open_set_filter), folder_,
                           [self = self_, finish](const juce::File& f, const juce::String& error) {
                               if (*self != nullptr && error.isNotEmpty()) {
                                   (*self)->message("CAN'T OPEN: " + error, ui::MessageKind::failure);
                               }
                               finish(f);
                           });
}

void SetSession::command(ui::SetCommand c)
{
    if (opening() || flow_.busy() || choosing_) {
        return; // greyed in the menu
    }
    switch (c) {
    case ui::SetCommand::new_set: handle(flow_.request(ui::SetAction::new_set, dirty())); break;
    case ui::SetCommand::open: handle(flow_.request(ui::SetAction::open, dirty())); break;
    case ui::SetCommand::save:
        if (path_.empty()) {
            choose_save_path(false); // an untitled set asks for a name and place first
        } else {
            request_save({path_, false});
        }
        break;
    case ui::SetCommand::save_as: choose_save_path(false); break;
    case ui::SetCommand::from_set: break; // the frame's FROM SET panel (issue #450)
    }
}

void SetSession::request_quit(std::function<void()> quit)
{
    if (flow_.busy() || choosing_) {
        return; // the box (or a chooser) is up: answer it first
    }
    quit_ = std::move(quit);
    handle(flow_.request(ui::SetAction::quit, dirty()));
}

void SetSession::open_path(const std::filesystem::path& path, std::string note)
{
    if (opening() || flow_.busy() || choosing_) {
        return;
    }
    open_after_ = path;
    open_after_note_ = std::move(note);
    recover_next_ = false;
    handle(flow_.request(ui::SetAction::open_recent, dirty()));
}

bool SetSession::open_from_outside(const std::filesystem::path& path, std::string note)
{
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) {
        message("CAN'T OPEN: SET NOT FOUND", ui::MessageKind::failure);
        return false;
    }
    if (busy()) {
        message("CAN'T OPEN: BUSY", ui::MessageKind::failure);
        return false;
    }
    open_path(path, std::move(note));
    return true;
}

void SetSession::save_to(const std::filesystem::path& path)
{
    request_save({ui::with_set_extension(path), false});
}

void SetSession::handle(const ui::UnsavedFlow::Result& r)
{
    switch (r.step) {
    case ui::UnsavedFlow::Step::none:
        if (r.action == ui::SetAction::quit) {
            quit_ = {};
        }
        if (!flow_.busy()) {
            recover_next_ = false; // cancelled
        }
        focus_back();
        break;
    case ui::UnsavedFlow::Step::ask: ask(); break;
    case ui::UnsavedFlow::Step::save: save_for_flow(); break;
    case ui::UnsavedFlow::Step::proceed: run_action(r.action); break;
    }
}

void SetSession::ask()
{
    prompt_->ask(str(ui::unsaved_title(name())), str(ui::unsaved_detail(flow_.action())),
                 {{"SAVE"}, {"DON'T SAVE"}, {"CANCEL"}}, 0, 2, [this](int i) {
                     if (i == 1) {
                         recovery_event(ui::RecoveryEvent::dont_save);
                     }
                     handle(flow_.choose(i == 0   ? ui::UnsavedChoice::save
                                         : i == 1 ? ui::UnsavedChoice::dont_save
                                                  : ui::UnsavedChoice::cancel));
                 });
}

void SetSession::save_for_flow()
{
    if (path_.empty()) {
        choose_save_path(true);
    } else {
        request_save({path_, true});
    }
}

void SetSession::choose_save_path(bool continues)
{
    const juce::File initial =
        path_.empty() ? folder_file().getChildFile(str(ui::untitled_set) + str(ui::set_extension))
                      : file_of(ui::with_new_set_extension(path_)); // an older .punset set: SAVE AS offers .punk3
    choose(true, initial, [this, continues](const juce::File& f) {
        if (f == juce::File()) {
            if (continues) {
                handle(flow_.saved(false)); // SAVE AS... cancelled: the action stops
            }
            return;
        }
        request_save({ui::with_set_extension(path_of(f)), continues});
    });
}

void SetSession::choose_open_path()
{
    choose(false, path_.empty() ? folder_file() : file_of(path_).getParentDirectory(), [this](const juce::File& f) {
        if (f != juce::File()) {
            start_open(path_of(f));
        }
    });
}

void SetSession::run_action(ui::SetAction action)
{
    switch (action) {
    case ui::SetAction::new_set: start_replace(engine::SetState{}, {}); break;
    case ui::SetAction::open: choose_open_path(); return;
    case ui::SetAction::open_recent:
        if (recover_next_) {
            recover_next_ = false;
            start_recover();
        } else {
            start_open(open_after_);
            open_.extra = std::exchange(open_after_note_, {});
        }
        break;
    case ui::SetAction::quit:
        if (auto quit = std::move(quit_)) {
            quit_ = {};
            quit();
        }
        return;
    case ui::SetAction::none: break;
    }
    focus_back();
}

// ---- saving -------------------------------------------------------------------

void SetSession::request_save(ui::SaveRequest request)
{
    if (auto start = queue_.request(std::move(request))) {
        start_save(*start);
    }
}

void SetSession::start_save(const ui::SaveRequest& request)
{
    // Captured here, in one go; written on the set thread.
    Writing w;
    w.request = request;
    w.mark = mark();
    w.history = model_.history().mark();
    w.generation = generation_;
    w.ticket = io_->write(request.path, capture());
    writing_ = std::move(w);
    message("SAVING...");
}

void SetSession::save_done(const platform::SetIo::Done& done)
{
    if (!writing_ || writing_->ticket != done.ticket) {
        return;
    }
    const Writing w = std::move(*writing_);
    writing_.reset();
    const bool ok = done.written.ok;
    if (ok) {
        if (w.generation == generation_) {
            path_ = w.request.path;
            dirty_.mark_clean(w.mark); // changed since the capture: the dot stays
            model_.history().mark_saved(w.history); // issue #451: undo back to it clears the dot
            recovery_event(ui::RecoveryEvent::saved);
        }
        remember(w.request.path); // OPEN RECENT (#141): SAVE AS included
        juce::String out;
        if (copy_out_ && copy_out_->path == w.request.path) {
            // Issue #274 (Android): out to SAVE AS's document too.
            const auto copied = platform::copy_out(w.request.path, *copy_out_->document);
            out = copied ? juce::String(" AND COPIED OUT")
                         : ", NOT COPIED OUT: " + str(copied.reason);
        }
        // Issue #340: a scene's tempo plays; the set keeps its own.
        if (const auto& tr = model_.state().transport; tr.tempo_from_scene()) {
            out << " " << juce::String::fromUTF8("\xc2\xb7") << " THE SET'S TEMPO: " << str(ui::tempo_text(tr.own_tempo_bpm));
        }
        message("SAVED " + str(ui::set_display_name(w.request.path)) + out,
                out.startsWith(",") ? ui::MessageKind::failure : ui::MessageKind::info);
    } else {
        message("NOT SAVED: " + str(done.written.reason), ui::MessageKind::failure);
    }
    if (auto next = queue_.finished()) {
        start_save(*next);
    }
    if (w.request.continues) {
        handle(flow_.saved(ok)); // SAVE in the box: on with the action, or stop
    }
}

// ---- opening ------------------------------------------------------------------

void SetSession::start_open(const std::filesystem::path& path)
{
    if (opening()) {
        return;
    }
    open_ = Open{};
    open_.phase = OpenPhase::reading;
    open_.path = path;
    open_.ticket = io_->read(path);
    message("OPENING " + str(ui::set_display_name(path)) + "...");
}

void SetSession::open_read(platform::SetIo::Done done)
{
    if (open_.phase != OpenPhase::reading || open_.ticket != done.ticket) {
        return;
    }
    if (!done.read.state) {
        open_ = Open{};
        message("CAN'T OPEN: " + str(done.read.reason), ui::MessageKind::failure); // nothing changed
        return;
    }
    std::string extra = std::move(open_.extra); // a drop's ignored files (#342)
    start_replace(std::move(*done.read.state), std::move(done.path));
    open_.note = platform::legacy_sends_note(done.read.migrated); // issue #222
    open_.extra = std::move(extra);
}

void SetSession::start_replace(engine::SetState state, std::filesystem::path path)
{
    open_ = Open{};
    open_.phase = OpenPhase::stopping;
    open_.state = std::move(state);
    open_.path = std::move(path);
    open_.since_ms = -1.0; // from the next frame
    // Playback and recording stop (a REC pass ends with the transport), the
    // notes fade out.
    (void)model_.stop();
    (void)model_.panic(false);
}

void SetSession::step_open(double now_ms)
{
    if (open_.phase != OpenPhase::stopping) {
        return;
    }
    if (open_.since_ms < 0.0) {
        open_.since_ms = now_ms; // the stop and PANIC went out since the last frame
    }
    // Recording stops with the transport on the audio thread; the view
    // model's update() finishes the pass the next frame. Wait for two quiet
    // frames and the PANIC fade (at most record_wait_ms, e.g. with no device).
    bool recording = false;
    const auto& tracks = model_.state().tracks;
    for (std::size_t t = 0; t < tracks.size() && t < engine_.track_count(); ++t) {
        recording = recording || tracks[t].rec_armed || tracks[t].recording || tracks[t].rec_stopping;
    }
    open_.idle_ticks = recording ? 0 : open_.idle_ticks + 1;
    const double waited = now_ms - open_.since_ms;
    if ((open_.idle_ticks >= 2 && waited >= fade_wait_ms) || waited >= record_wait_ms) {
        replace();
    }
}

void SetSession::replace()
{
    // A take armed or recording (SOUND IN) would land in the new set: it goes.
    const auto& tracks = model_.state().tracks;
    for (std::size_t t = 0; t < tracks.size() && t < engine_.track_count(); ++t) {
        if (tracks[t].take_armed || tracks[t].take_recording) {
            (void)engine_.clear_track_sound(t);
        }
    }
    const engine::SetState& state = *open_.state;
    const bool ok = engine_.restore_set(state);
    model_.set_opened();
    {
        auto row = ui::row_list(state, std::min(engine_.track_count(), ui::max_tracks));
        if (hooks_.spectrum_overlay) {
            // Issue #226: the set's overlay, of the tracks on its row.
            auto& overlay = hooks_.spectrum_overlay();
            overlay.set(state.spectrum.overlay);
            (void)overlay.retain([&row](std::size_t t) { return row.position_of(t).has_value(); });
        }
        if (hooks_.opened) {
            hooks_.opened(std::move(row));
        }
    }
    path_ = open_.path;
    ++generation_;
    dirty_.mark_clean(mark()); // after the restore: its own changes are the opened set
    const bool recovered = open_.recovered;
    // Issue #451 (ADR 0477 item 10): the opened set starts its own undo stack;
    // a recovered one has no saved state to come back to.
    model_.history().opened(!recovered);
    // Issue #222: a 3.0.1 set's sends moved into slots, said after the name.
    // Issue #342: then a drop's ignored files.
    juce::String note = open_.note.empty() ? juce::String() : str(" \xc2\xb7 " + open_.note);
    if (!open_.extra.empty()) {
        note += str(" \xc2\xb7 " + open_.extra);
    }
    open_ = Open{};
    if (recovered) {
        // Recovered (#142): unsaved, whatever the mark; the recovery file
        // holds it and is now this session's.
        dirty_.force_dirty();
        rules_.answered();
        offer_text_.clear();
        timer_.holds(mark());
    } else {
        if (rules_.offer() != ui::RecoveryRules::Offer::none) {
            withdraw_offer();
        }
        recovery_event(path_.empty() ? ui::RecoveryEvent::new_set : ui::RecoveryEvent::opened);
    }
    if (!ok) {
        message("SET PARTLY OPENED: THE ENGINE WAS BUSY", ui::MessageKind::failure);
    } else if (recovered) {
        message("RECOVERED " + str(name()) + note);
    } else if (path_.empty()) {
        message("NEW SET");
    } else {
        message("OPENED " + str(name()) + note);
    }
    if (!path_.empty()) {
        remember(path_); // OPEN RECENT (#141)
    }
}

void SetSession::tick(double now_ms)
{
    now_ms_ = now_ms;
    if (io_->outstanding() > 0) {
        for (auto& done : io_->take_done()) {
            if (offer_ticket_ != 0 && done.ticket == offer_ticket_) {
                offer_read(std::move(done));
            } else if (done.kind == platform::SetIo::Kind::task) {
                if (autosave_ticket_ != 0 && done.ticket == autosave_ticket_) {
                    autosave_done(done);
                } // a deletion: nothing to say
            } else if (done.kind == platform::SetIo::Kind::write) {
                save_done(done);
            } else {
                open_read(std::move(done));
            }
        }
    }
    step_open(now_ms);
    // Issue #451 (ADR 0477 item 10): undo or redo back to the saved state
    // clears the dot (the counters only go up; the stack knows).
    {
        auto& history = model_.history();
        history.observe();
        if (history.armed() && history.at_saved() && dirty_.dirty(mark())) {
            dirty_.mark_clean(mark());
        }
    }
    step_autosave(now_ms);
}

} // namespace pun::app
