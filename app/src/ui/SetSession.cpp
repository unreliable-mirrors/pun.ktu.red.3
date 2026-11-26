#include "SetSession.h"

#include "Theme.h"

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
        const bool main = i == enter_;
        if (main) {
            g.setColour(theme::green);
            g.fillRect(r);
        } else {
            g.setColour(theme::green);
            g.drawRect(r, 2);
        }
        const auto ink = main ? theme::background : theme::green;
        auto t = r.reduced(8, 8);
        const auto& b = buttons_[static_cast<std::size_t>(i)];
        g.setColour(ink);
        g.setFont(theme::font(24.0f));
        g.drawFittedText(b.text, b.key.isEmpty() ? t : t.removeFromTop(t.getHeight() - 20),
                         juce::Justification::centred, 1, 0.7f);
        if (b.key.isNotEmpty()) {
            g.setFont(theme::font(14.0f));
            g.setColour(main ? ink : theme::dim(theme::green));
            g.drawText(b.key, t, juce::Justification::centred, false);
        }
    }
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
    if (key.getKeyCode() == juce::KeyPress::returnKey) {
        pick(enter_);
    } else if (key.getKeyCode() == juce::KeyPress::escapeKey) {
        pick(escape_);
    }
    return true; // every other key is eaten: nothing plays under the box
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
                       std::filesystem::path folder, std::filesystem::path recent_file)
    : engine_(engine), model_(model), host_(host), hooks_(std::move(hooks)), folder_(std::move(folder)),
      recent_file_(std::move(recent_file)), io_(std::make_unique<platform::SetIo>()),
      prompt_(std::make_unique<StagePrompt>()), self_(std::make_shared<SetSession*>(this))
{
    host_.addChildComponent(*prompt_);
    dirty_.mark_clean(mark()); // the set the app started with
    if (!recent_file_.empty()) { // OPEN RECENT (#141): a missing or corrupt file is an empty list
        std::ifstream in(recent_file_, std::ios::binary);
        if (in) {
            const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            recent_ = ui::parse_recent_sets(text);
        }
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
    return s;
}

ui::SetMark SetSession::mark() const
{
    return {engine_.set_revision(), hooks_.row ? hooks_.row().serial() : 0u};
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
    // Asynchronous: the message thread never waits on the dialog.
    chooser_ = std::make_unique<juce::FileChooser>(save ? "Save the set" : "Open a set", initial,
                                                   "*" + str(ui::set_extension));
    const int flags = save ? juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles |
                                 juce::FileBrowserComponent::warnAboutOverwriting
                           : juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles;
    chooser_->launchAsync(flags, [finish](const juce::FileChooser& c) { finish(c.getResult()); });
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

void SetSession::open_path(const std::filesystem::path& path)
{
    if (opening() || flow_.busy() || choosing_) {
        return;
    }
    open_after_ = path;
    handle(flow_.request(ui::SetAction::open_recent, dirty()));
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
                 {{"SAVE", "ENTER"}, {"DON'T SAVE", ""}, {"CANCEL", "ESC"}}, 0, 2, [this](int i) {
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
        path_.empty() ? folder_file().getChildFile(str(ui::untitled_set) + str(ui::set_extension)) : file_of(path_);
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
    case ui::SetAction::open_recent: start_open(open_after_); break;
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
        }
        remember(w.request.path); // OPEN RECENT (#141): SAVE AS included
        message("SAVED " + str(ui::set_display_name(w.request.path)));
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
    start_replace(std::move(*done.read.state), std::move(done.path));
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
    if (hooks_.opened) {
        hooks_.opened(ui::row_list(state, std::min(engine_.track_count(), ui::max_tracks)));
    }
    path_ = open_.path;
    ++generation_;
    dirty_.mark_clean(mark()); // after the restore: its own changes are the opened set
    open_ = Open{};
    if (!ok) {
        message("SET PARTLY OPENED: THE ENGINE WAS BUSY", ui::MessageKind::failure);
    } else if (path_.empty()) {
        message("NEW SET");
    } else {
        message("OPENED " + str(name()));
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
            if (done.kind == platform::SetIo::Kind::write) {
                save_done(done);
            } else {
                open_read(std::move(done));
            }
        }
    }
    step_open(now_ms);
}

} // namespace pun::app
