// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "SaveSound.h"

#include "Shortcut.h"
#include "TextCache.h"
#include "Theme.h"
#include "WindowPlacement.h"

#include <algorithm>
#include <system_error>

namespace pun::app {

namespace fs = std::filesystem;

namespace {

juce::String str(std::string_view s)
{
    return juce::String(juce::CharPointer_UTF8(s.data()), s.size());
}

fs::path u8path(const std::string& s)
{
    return fs::path(std::u8string(s.begin(), s.end()));
}

std::string u8text(const fs::path& p)
{
    const auto u8 = p.u8string();
    return std::string(u8.begin(), u8.end());
}

void text(juce::Graphics& g, const juce::String& s, juce::Rectangle<int> r, juce::Colour c, float size,
          juce::Justification just = juce::Justification::centredLeft)
{
    g.setFont(theme::font(size));
    text_cache::draw(g, s, r, just, true, c);
}

} // namespace

SavedSoundRead read_saved_sound(const fs::path& path)
{
    SavedSoundRead r;
    auto read = platform::SetFile::read_sound(path);
    if (!read.state) {
        r.reason = read.reason;
        return r;
    }
    std::string name = u8text(path.stem());
    std::transform(name.begin(), name.end(), name.begin(),
                   [](char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; });
    r.sound = ui::saved_sound_of(std::move(name), *read.state);
    if (!r.sound) {
        r.reason = std::string(empty_sound_reason);
    }
    return r;
}

SavedSoundRead read_pack_sound(const fs::path& pack, const platform::PackSound& sound)
{
    SavedSoundRead r;
    auto read = platform::PackFile::read_sound(pack, sound);
    if (!read.state) {
        r.reason = read.reason;
        return r;
    }
    r.sound = ui::saved_sound_of(read.name, *read.state);
    if (!r.sound) {
        r.reason = std::string(empty_sound_reason);
    }
    return r;
}

platform::SetWriteResult write_saved_sound(const ui::ViewModel& model, std::size_t track, const fs::path& path)
{
    return platform::SetFile::write_sound(path, ui::sound_to_save(model.track_sound(track), track));
}

fs::path default_sounds_folder()
{
    const auto dir = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
                         .getChildFile("pun.ktu.red.3")
                         .getChildFile("sounds");
    return fs::path(dir.getFullPathName().toWideCharPointer());
}

// ---------------------------------------------------------------------------

SaveSoundPanel::SaveSoundPanel(ui::ViewModel& model) : model_(model)
{
    setOpaque(true);
    setWantsKeyboardFocus(true); // the keys type while it is open (nothing plays)
    addChildComponent(prompt_);
}

void SaveSoundPanel::set_folder(fs::path folder)
{
    folder_ = std::move(folder);
}

void SaveSoundPanel::open(std::size_t track, const std::string& shown_name)
{
    open_ = true;
    track_ = track;
    name_.begin(ui::sanitize_sound_name(shown_name));
    categories_ = ui::sound_categories(folder_);
    category_.reset();
    new_category_.cancel();
    for (std::size_t i = 0; i < categories_.size(); ++i) {
        if (categories_[i] == last_category_) {
            category_ = i;
        }
    }
    if (!category_ && !categories_.empty()) {
        category_ = 0;
    }
    if (!category_) {
        new_category_.begin(std::string(ui::default_sound_category)); // the first one
    }
    field_ = Field::name;
    set_line("TYPE A NAME   ENTER: SAVE   ESC: CANCEL", false);
    prompt_.dismiss();
    relayout();
    setVisible(true);
    toFront(false);
    grabKeyboardFocus();
    repaint();
}

void SaveSoundPanel::close()
{
    open_ = false;
    prompt_.dismiss();
    name_.cancel();
    new_category_.cancel();
    setVisible(false);
    if (return_focus) {
        return_focus();
    }
    if (on_close) {
        on_close();
    }
}

void SaveSoundPanel::cancel()
{
    if (open_) {
        close();
    }
}

void SaveSoundPanel::tick(bool sound_block_shown)
{
    if (open_ && (model_.state().selected != track_ || !sound_block_shown)) {
        cancel(); // another track, or SCENES
    }
}

void SaveSoundPanel::set_line(const juce::String& t, bool warn)
{
    line_ = t;
    line_warn_ = warn;
    repaint();
}

void SaveSoundPanel::pick_category(std::size_t index)
{
    if (index < categories_.size()) {
        category_ = index;
        new_category_.cancel();
        field_ = Field::name;
        repaint();
    }
}

void SaveSoundPanel::pick_new_category()
{
    if (category_ || !new_category_.active()) {
        category_.reset();
        new_category_.begin({});
    }
    field_ = Field::category;
    repaint();
}

std::string SaveSoundPanel::category_name() const
{
    if (category_ && *category_ < categories_.size()) {
        return categories_[*category_]; // the folder as it is
    }
    return ui::sanitize_sound_name(new_category_.text());
}

fs::path SaveSoundPanel::target() const
{
    const auto name = ui::sanitize_sound_name(name_.text());
    const auto cat = category_name();
    if (name.empty() || cat.empty() || folder_.empty()) {
        return {};
    }
    return folder_ / u8path(cat) / u8path(name + std::string(platform::SetFile::sound_extension));
}

void SaveSoundPanel::save()
{
    if (!open_) {
        return;
    }
    if (prompt_.asking()) {
        prompt_.press(0); // a second SAVE (Enter, the learned control): OVERWRITE
        return;
    }
    const auto name = ui::sanitize_sound_name(name_.text());
    if (name.empty()) {
        field_ = Field::name;
        set_line("TYPE A NAME FIRST", true);
        return;
    }
    if (category_name().empty()) {
        field_ = Field::category;
        set_line("TYPE A CATEGORY FIRST", true);
        return;
    }
    const auto path = target();
    std::error_code ec;
    if (fs::exists(path, ec)) {
        const juce::String cat = str(category_name());
        prompt_.ask("OVERWRITE " + str(name) + "?", cat + " ALREADY HOLDS " + str(name) + ": SAVING REPLACES IT",
                    {{"OVERWRITE"}, {"CANCEL"}}, 0, 1, [this, path, name](int chosen) {
                        if (chosen == 0) {
                            write(path, name);
                        } else {
                            set_line("NOT OVERWRITTEN: CHANGE THE NAME OR THE CATEGORY", false);
                            grabKeyboardFocus();
                        }
                    });
        return;
    }
    write(path, name);
}

void SaveSoundPanel::write(const fs::path& path, const std::string& name)
{
    const auto r = write_saved_sound(model_, track_, path);
    if (!r) {
        const juce::String t = "NOT SAVED: " + str(r.reason);
        set_line(t, true);
        if (post_message) {
            post_message(t, ui::MessageKind::failure);
        }
        grabKeyboardFocus();
        return;
    }
    last_category_ = category_name();
    if (post_message) {
        post_message("SAVED SOUND " + str(name), ui::MessageKind::info);
    }
    close();
}

void SaveSoundPanel::resized()
{
    relayout();
}

void SaveSoundPanel::relayout()
{
    const int w = std::max(0, getWidth() - 2 * pad);
    int y = pad + header_h + 4 + label_h;
    name_r_ = {pad, y, w, name_h};
    y += name_h + gap + label_h;
    const int bar_y = std::max(y, getHeight() - pad - bar_h);
    // The categories, then + NEW, in rows of tiles.
    const int cols = std::max(1, (w + gap) / (tile_w + gap));
    const int tw = std::max(0, (w - (cols - 1) * gap) / cols);
    category_r_.clear();
    const std::size_t n = categories_.size() + 1;
    for (std::size_t i = 0; i < n; ++i) {
        const int r = static_cast<int>(i) / cols;
        const int c = static_cast<int>(i) % cols;
        juce::Rectangle<int> t(pad + c * (tw + gap), y + r * (tile_h + gap), tw, tile_h);
        if (t.getBottom() > bar_y - gap) {
            t = {}; // doesn't fit
        }
        if (i < categories_.size()) {
            category_r_.push_back(t);
        } else {
            new_r_ = t;
        }
    }
    if (new_r_.isEmpty() && !category_r_.empty()) {
        // + NEW always shows: in the last tile's place.
        for (auto it = category_r_.rbegin(); it != category_r_.rend(); ++it) {
            if (!it->isEmpty()) {
                new_r_ = *it;
                *it = {};
                break;
            }
        }
    }
    save_r_ = {pad + w - button_w, bar_y, button_w, bar_h};
    cancel_r_ = {save_r_.getX() - gap - button_w, bar_y, button_w, bar_h};
    line_r_ = {pad, bar_y, std::max(0, cancel_r_.getX() - gap - pad), bar_h};
    if (prompt_.isVisible()) {
        prompt_.setBounds(getLocalBounds());
    }
}

juce::Rectangle<int> SaveSoundPanel::name_bounds() const
{
    return name_r_;
}

juce::Rectangle<int> SaveSoundPanel::category_bounds(std::size_t index) const
{
    return index < category_r_.size() ? category_r_[index] : juce::Rectangle<int>();
}

juce::Rectangle<int> SaveSoundPanel::new_category_bounds() const
{
    return new_r_;
}

juce::Rectangle<int> SaveSoundPanel::save_bounds() const
{
    return save_r_;
}

juce::Rectangle<int> SaveSoundPanel::cancel_bounds() const
{
    return cancel_r_;
}

void SaveSoundPanel::mouseDown(const juce::MouseEvent& e)
{
    if (!open_) {
        return;
    }
    const auto p = e.getPosition();
    grabKeyboardFocus();
    if (save_r_.contains(p)) {
        save();
        return;
    }
    if (cancel_r_.contains(p)) {
        cancel();
        return;
    }
    if (name_r_.contains(p)) {
        field_ = Field::name;
        repaint();
        return;
    }
    if (new_r_.contains(p)) {
        pick_new_category();
        return;
    }
    for (std::size_t i = 0; i < category_r_.size(); ++i) {
        if (category_r_[i].contains(p)) {
            pick_category(i);
            return;
        }
    }
}

bool SaveSoundPanel::keyPressed(const juce::KeyPress& key)
{
    if (!open_) {
        return false;
    }
    if (window_placement::is_fullscreen_key(key)) {
        return false; // Alt+Enter goes on to the frame
    }
    const int code = key.getKeyCode();
    if (code == juce::KeyPress::returnKey) {
        save();
        return true;
    }
    if (code == juce::KeyPress::escapeKey) {
        cancel();
        return true;
    }
    if (code == juce::KeyPress::tabKey) {
        if (field_ == Field::category) {
            field_ = Field::name;
        } else if (!category_) {
            field_ = Field::category;
        }
        repaint();
        return true;
    }
    ui::NameTyping& t = field_ == Field::category && !category_ ? new_category_ : name_;
    if (code == juce::KeyPress::backspaceKey) {
        t.backspace();
    } else {
        const auto c = key.getTextCharacter();
        if (c > 0 && c < 128 && !command_key_down(key.getModifiers()) && !key.getModifiers().isAltDown()) {
            (void)t.key(static_cast<char>(c));
        }
    }
    repaint();
    return true; // every key: nothing plays while typing
}

void SaveSoundPanel::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    theme::draw_frame(g, getLocalBounds(), theme::green);

    {
        juce::Rectangle<int> h(pad, pad, std::max(0, getWidth() - 2 * pad), header_h);
        text(g, "SAVE SOUND", h.removeFromLeft(150), theme::green, 20.0f);
        text(g, "TRACK " + juce::String(static_cast<int>(track_) + 1).paddedLeft('0', 2),
             h.removeFromLeft(std::min(h.getWidth(), 140)), theme::lavender, 16.0f);
        text(g, "ENTER: SAVE   ESC: CANCEL   TAB: NAME / NEW CATEGORY", h, theme::dim(theme::lavender), 12.0f,
             juce::Justification::centredRight);
    }

    // NAME
    const bool caret_on_name = field_ == Field::name;
    text(g, "NAME", name_r_.withY(name_r_.getY() - label_h).withHeight(label_h), theme::dim(theme::green), 14.0f);
    g.setColour(caret_on_name ? theme::lavender : theme::green);
    g.drawRect(name_r_, caret_on_name ? 3 : 1);
    {
        const juce::String s = str(name_.text()) + (caret_on_name ? "_" : "");
        const bool empty = name_.text().empty();
        text(g, empty && !caret_on_name ? juce::String("NO NAME") : s, name_r_.reduced(14, 4),
             empty ? theme::dim(theme::lavender) : theme::lavender, 30.0f);
    }

    // CATEGORY
    {
        const auto first = !category_r_.empty() && !category_r_.front().isEmpty() ? category_r_.front() : new_r_;
        if (!first.isEmpty()) {
            text(g, "CATEGORY   " + str(u8text(folder_)), first.withY(first.getY() - label_h).withHeight(label_h)
                                                              .withWidth(std::max(0, getWidth() - 2 * pad)),
                 theme::dim(theme::green), 14.0f);
        }
    }
    for (std::size_t i = 0; i < category_r_.size(); ++i) {
        const auto r = category_r_[i];
        if (r.isEmpty()) {
            continue;
        }
        const bool lit = category_ == i;
        g.setColour(theme::green);
        if (lit) {
            g.fillRect(r);
        } else {
            g.drawRect(r, 1);
        }
        text(g, str(categories_[i]), r.reduced(12, 4), lit ? theme::background : theme::green, 18.0f);
    }
    if (!new_r_.isEmpty()) {
        const bool lit = !category_;
        const bool typing = lit && field_ == Field::category;
        g.setColour(lit ? theme::lavender : theme::green);
        g.drawRect(new_r_, lit ? 3 : 1);
        const juce::String s = lit ? "+ " + str(new_category_.text()) + (typing ? "_" : "") : juce::String("+ NEW");
        text(g, s, new_r_.reduced(12, 4), lit ? theme::lavender : theme::green, 18.0f);
    }

    // The line, CANCEL, SAVE.
    text(g, line_, line_r_.reduced(8, 0), line_warn_ ? theme::alarm : theme::green, 16.0f);
    g.setColour(theme::lavender);
    g.drawRect(cancel_r_, 2);
    text(g, "CANCEL", cancel_r_, theme::lavender, 20.0f, juce::Justification::centred);
    g.setColour(theme::green);
    g.fillRect(save_r_);
    text(g, "SAVE", save_r_, theme::background, 20.0f, juce::Justification::centred);
}

} // namespace pun::app
