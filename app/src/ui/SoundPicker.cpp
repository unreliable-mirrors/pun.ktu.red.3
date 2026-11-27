#include "SoundPicker.h"

#include "SaveSound.h"
#include "TextCache.h"
#include "Theme.h"
#include "WindowPlacement.h"

#include <pun/ui/shape_controls.hpp>
#include <pun/ui/sound_in.hpp>

#include <algorithm>
#include <chrono>

namespace pun::app {

namespace {

juce::String str(std::string_view s)
{
    return juce::String(juce::CharPointer_UTF8(s.data()), s.size());
}

juce::Rectangle<int> to_juce(const ui::Rect& r)
{
    return {r.x, r.y, r.w, r.h};
}

void text(juce::Graphics& g, const juce::String& s, juce::Rectangle<int> r, juce::Colour c, float size,
          juce::Justification just = juce::Justification::centredLeft)
{
    g.setFont(theme::font(size));
    text_cache::draw(g, s, r, just, true, c);
}

// ◀ or ▶ as a filled triangle (no glyph needed).
void arrow(juce::Graphics& g, juce::Rectangle<int> r, bool right, juce::Colour c)
{
    const auto box = r.toFloat().withSizeKeepingCentre(22.0f, 26.0f);
    juce::Path p;
    if (right) {
        p.addTriangle(box.getX(), box.getY(), box.getRight(), box.getCentreY(), box.getX(), box.getBottom());
    } else {
        p.addTriangle(box.getRight(), box.getY(), box.getX(), box.getCentreY(), box.getRight(), box.getBottom());
    }
    g.setColour(c);
    g.fillPath(p);
}

std::string mine_action()
{
    return ui::sound_action_name({ui::SoundActionKind::sounds_mine}); // issue #195
}

} // namespace

SoundPickerPanel::SoundPickerPanel(ui::ViewModel& model) : model_(model)
{
    setOpaque(true);
    setWantsKeyboardFocus(false); // the instrument keys keep playing
    setMouseClickGrabsKeyboardFocus(false);
}

void SoundPickerPanel::set_library(const std::vector<ui::FactorySound>* library)
{
    picker_.set_library(library);
    relayout();
}

void SoundPickerPanel::set_folder(std::filesystem::path folder)
{
    folder_ = std::move(folder);
    if (picker_.is_open() && picker_.mine()) {
        refresh();
    }
}

void SoundPickerPanel::set_mapping(const engine::Mapping* mapping)
{
    mapping_ = mapping;
    repaint();
}

juce::String SoundPickerPanel::learn_tag(const std::string& action) const
{
    if (mapping_ != nullptr) {
        if (const auto tag = ui::learned_tag(*mapping_, action)) {
            return str(*tag);
        }
    }
    return {};
}

std::string SoundPickerPanel::action_of(Button b)
{
    if (b == Button::save) {
        return ui::shape_action_name(ui::ShapeCtl::save_sound); // issue #194: SAVE SOUND is one action
    }
    using K = ui::SoundActionKind;
    return ui::sound_action_name({b == Button::prev ? K::sounds_prev : K::sounds_next});
}

void SoundPickerPanel::set_line(const juce::String& t, bool warn)
{
    line_ = t;
    line_warn_ = warn;
    repaint();
}

void SoundPickerPanel::open(std::size_t track, std::string own_name, const std::string& shown_name)
{
    picker_.open(track, model_.track_sound(track), std::move(own_name), shown_name);
    line_ = "TAP A SOUND: IT LOADS AT ONCE";
    line_warn_ = false;
    loaded_name_.clear();
    loaded_own_.reset();
    rename_.cancel();
    disarm();
    if (picker_.mine()) {
        refresh(); // the last tab shown was MINE: listed again
    }
    relayout();
    setVisible(true);
    toFront(false);
    repaint();
}

void SoundPickerPanel::done()
{
    if (!picker_.is_open()) {
        return;
    }
    cancel_rename();
    disarm();
    picker_.close();
    setVisible(false);
    if (on_close) {
        on_close();
    }
}

void SoundPickerPanel::undo()
{
    if (!picker_.is_open()) {
        return;
    }
    cancel_rename();
    disarm();
    const std::size_t t = picker_.track();
    if (picker_.loaded()) {
        // Exactly as before the picker opened: the sound, both chains, the bank.
        (void)model_.apply_track_sound(t, picker_.before());
        if (on_rename) {
            on_rename(t, picker_.before_name());
        }
    }
    picker_.close();
    setVisible(false);
    if (on_close) {
        on_close();
    }
}

void SoundPickerPanel::load(std::size_t index)
{
    const auto& lib = picker_.library();
    if (index >= lib.size()) {
        return;
    }
    loaded_own_.reset();
    apply(lib[index]);
}

bool SoundPickerPanel::load_saved(const ui::FactorySound& sound)
{
    if (!picker_.is_open()) {
        return false;
    }
    picker_.pick_saved();
    apply(sound);
    return true;
}

void SoundPickerPanel::apply(const ui::FactorySound& sound)
{
    const std::size_t t = picker_.track();
    ui::TrackSound base = model_.track_sound(t);
    base.modulators = picker_.release(std::move(base.modulators)); // the last sound's slots are free again
    const auto plan = ui::plan_factory_sound(sound, t, base);
    (void)model_.apply_track_sound(t, plan.sound);
    picker_.set_slots(plan.slots);
    loaded_name_ = sound.name;
    if (on_rename) {
        on_rename(t, sound.name);
    }
    if (plan.dropped > 0) {
        line_ = str(ui::modulators_dropped_text(sound, plan.dropped));
        line_warn_ = true;
        if (post_message) {
            post_message(line_, ui::MessageKind::failure);
        }
    } else {
        line_ = str(sound.name) + " LOADED";
        line_warn_ = false;
    }
    relayout();
    repaint();
}

void SoundPickerPanel::step(int direction)
{
    cancel_rename();
    disarm();
    if (picker_.mine()) {
        // Issue #195: through the shown category; a file found broken on the
        // way is passed over (and said).
        const auto n = own_.shown().size();
        for (std::size_t k = 0; k < n; ++k) {
            const auto i = own_.step(direction);
            if (!i) {
                break;
            }
            load_own(*i);
            if (!own_.listing().sounds[*i].broken()) {
                break;
            }
        }
        if (n == 0) {
            set_line(own_.empty() ? str(ui::own_sounds_empty_hint) : juce::String("NO SOUNDS IN THIS CATEGORY"), false);
        }
        own_.follow(per_page());
        relayout();
        repaint();
        return;
    }
    if (const auto i = picker_.step(direction)) {
        load(*i);
    }
}

void SoundPickerPanel::pick_shown(std::size_t place)
{
    const auto list = picker_.shown();
    if (place < list.size()) {
        if (const auto i = picker_.pick(list[place])) {
            load(*i);
        }
    }
}

void SoundPickerPanel::show_family(ui::SoundFamily family)
{
    cancel_rename();
    disarm();
    if (family != picker_.family() || picker_.mine()) {
        picker_.show_family(family);
        relayout();
        repaint();
    }
}

// ---------------------------------------------------------------------------
// MINE (issue #195)

void SoundPickerPanel::show_mine()
{
    cancel_rename();
    disarm();
    picker_.show_mine();
    refresh();
    if (!loaded_own_) {
        set_line("TAP ONE OF YOURS: IT LOADS AT ONCE", false);
    }
    relayout();
    repaint();
}

void SoundPickerPanel::refresh()
{
    if (folder_.empty()) {
        own_.set_listing({});
        return;
    }
    // Names only, off the message thread: a folder of many files doesn't
    // hold the frame. The tiles come when it is in (tick).
    listing_ = std::async(std::launch::async, [folder = folder_] { return ui::list_own_sounds(folder); });
}

void SoundPickerPanel::take_listing()
{
    if (!listing_.valid()) {
        return;
    }
    own_.set_listing(listing_.get());
    first_category_ = 0;
    relayout();
    own_.follow(per_page());
    relayout();
    repaint();
}

void SoundPickerPanel::finish_listing()
{
    take_listing();
}

void SoundPickerPanel::show_category(std::optional<std::size_t> category)
{
    cancel_rename();
    disarm();
    own_.show_category(category);
    own_.follow(per_page());
    relayout();
    repaint();
}

void SoundPickerPanel::more_categories()
{
    cancel_rename();
    disarm();
    const auto n = own_.listing().categories.size();
    // The row's next categories: from the first one not shown.
    std::size_t shown = 0;
    for (std::size_t c = 0; c < n; ++c) {
        if (c + 1 < layout_.categories.size() && !layout_.categories[c + 1].empty()) {
            ++shown;
        }
    }
    first_category_ = n == 0 ? 0 : (first_category_ + std::max<std::size_t>(1, shown)) % n;
    relayout();
    repaint();
}

void SoundPickerPanel::next_page()
{
    cancel_rename();
    disarm();
    own_.next_page(per_page());
    relayout();
    repaint();
}

void SoundPickerPanel::pick_own(std::size_t place)
{
    cancel_rename();
    disarm();
    const auto list = own_.on_page(per_page());
    if (place >= list.size()) {
        return;
    }
    const std::size_t index = list[place];
    if (const auto i = own_.pick(index)) {
        load_own(*i);
    } else {
        // Known broken: never loaded; a tap says why.
        const auto& s = own_.listing().sounds[index];
        set_line(str(s.name) + " CAN'T LOAD: " + str(s.reason), true);
    }
    relayout();
    repaint();
}

void SoundPickerPanel::load_own(std::size_t index)
{
    if (index >= own_.listing().sounds.size()) {
        return;
    }
    const auto sound = own_.listing().sounds[index]; // a copy: mark_broken changes the listing
    const auto read = read_saved_sound(sound.path); // the file is read only now
    if (!read) {
        own_.mark_broken(index, read.reason);
        const juce::String t = str(sound.name) + " CAN'T LOAD: " + str(read.reason);
        set_line(t, true);
        if (post_message) {
            post_message(t, ui::MessageKind::failure);
        }
        return;
    }
    picker_.pick_saved();
    apply(*read.sound);
    loaded_own_ = sound.path;
}

void SoundPickerPanel::begin_rename()
{
    disarm();
    const auto c = own_.chosen();
    if (!picker_.mine() || !c || *c >= own_.listing().sounds.size()) {
        set_line("TAP ONE OF YOURS FIRST, THEN RENAME", true);
        return;
    }
    rename_.begin(own_.listing().sounds[*c].name);
    rename_index_ = c;
    set_line("TYPE THE NEW NAME   ENTER: RENAME   ESC: KEEP IT", false);
    setWantsKeyboardFocus(true); // the keys type while renaming (nothing plays)
    grabKeyboardFocus();
    repaint();
}

void SoundPickerPanel::cancel_rename()
{
    if (!rename_.active()) {
        return;
    }
    rename_.cancel();
    rename_index_.reset();
    setWantsKeyboardFocus(false);
    if (hasKeyboardFocus(true)) {
        giveAwayKeyboardFocus();
    }
    if (return_focus) {
        return_focus();
    }
    repaint();
}

void SoundPickerPanel::commit_rename()
{
    if (!rename_.active() || !rename_index_ || *rename_index_ >= own_.listing().sounds.size()) {
        cancel_rename();
        return;
    }
    const std::size_t index = *rename_index_;
    const auto old = own_.listing().sounds[index];
    const auto r = ui::rename_own_sound(old.path, rename_.text());
    if (!r) {
        set_line("NOT RENAMED: " + str(r.reason), true); // still typing: try another name
        return;
    }
    own_.renamed(index, r.path);
    std::string name;
    if (const auto c = own_.chosen(); c && *c < own_.listing().sounds.size()) {
        name = own_.listing().sounds[*c].name;
    }
    if (loaded_own_ && *loaded_own_ == old.path) {
        // The track is named after it: renamed too.
        loaded_own_ = r.path;
        loaded_name_ = name;
        if (on_rename) {
            on_rename(picker_.track(), name);
        }
    }
    cancel_rename();
    own_.follow(per_page());
    relayout();
    set_line(old.name == name ? juce::String("NAME KEPT: ") + str(name) : "RENAMED " + str(old.name) + " TO " + str(name),
             false);
    if (post_message && old.name != name) {
        post_message("RENAMED SOUND " + str(name), ui::MessageKind::info);
    }
}

void SoundPickerPanel::press_delete()
{
    cancel_rename();
    const auto c = own_.chosen();
    if (!picker_.mine() || !c || *c >= own_.listing().sounds.size()) {
        disarm();
        set_line("TAP ONE OF YOURS FIRST, THEN DELETE", true);
        return;
    }
    const auto s = own_.listing().sounds[*c];
    if (!delete_armed_) {
        delete_armed_ = true; // the first press arms it
        arm_until_ms_ = now_ms_ + arm_ms;
        set_line("DELETE AGAIN: " + str(s.name) + " GOES FOR GOOD", true);
        return;
    }
    disarm();
    const auto r = ui::delete_own_sound(s.path);
    if (!r) {
        const juce::String t = "NOT DELETED: " + str(r.reason);
        set_line(t, true);
        if (post_message) {
            post_message(t, ui::MessageKind::failure);
        }
        return;
    }
    own_.removed(*c);
    if (loaded_own_ && *loaded_own_ == s.path) {
        loaded_own_.reset(); // the track keeps the sound; UNDO still puts it back as it was
    }
    relayout();
    set_line("DELETED " + str(s.name), false);
    if (post_message) {
        post_message("DELETED SOUND " + str(s.name), ui::MessageKind::info);
    }
}

bool SoundPickerPanel::keyPressed(const juce::KeyPress& key)
{
    if (!rename_.active()) {
        return false;
    }
    if (window_placement::is_fullscreen_key(key)) {
        return false; // Alt+Enter goes on to the frame
    }
    const int code = key.getKeyCode();
    if (code == juce::KeyPress::returnKey) {
        commit_rename();
        return true;
    }
    if (code == juce::KeyPress::escapeKey) {
        cancel_rename();
        set_line("NOT RENAMED", false);
        return true;
    }
    if (code == juce::KeyPress::backspaceKey) {
        rename_.backspace();
    } else {
        const auto ch = key.getTextCharacter();
        if (ch > 0 && ch < 128 && !key.getModifiers().isCtrlDown() && !key.getModifiers().isAltDown()) {
            (void)rename_.key(static_cast<char>(ch));
        }
    }
    repaint();
    return true; // every key: nothing plays while typing
}

// ---------------------------------------------------------------------------

void SoundPickerPanel::tick(double now_ms, bool sound_block_shown)
{
    now_ms_ = now_ms;
    if (picker_.is_open() && (model_.state().selected != picker_.track() || !sound_block_shown)) {
        done(); // another track, or SCENES: what is loaded stays
        return;
    }
    if (listing_.valid() && listing_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        take_listing(); // issue #195: MINE's tiles
    }
    if (delete_armed_ && now_ms >= arm_until_ms_) {
        disarm();
        set_line("NOT DELETED", false);
    }
}

void SoundPickerPanel::resized()
{
    relayout();
}

void SoundPickerPanel::relayout()
{
    if (picker_.mine()) {
        layout_ = ui::layout_mine(getWidth(), getHeight(), own_.shown().size(), own_.page(),
                                  own_.listing().categories.size(), first_category_);
    } else {
        layout_ = ui::layout_sound_picker(getWidth(), getHeight(), picker_.shown().size());
    }
}

juce::Rectangle<int> SoundPickerPanel::tab_bounds(ui::SoundFamily family) const
{
    return to_juce(layout_.tabs[static_cast<std::size_t>(family)]);
}

juce::Rectangle<int> SoundPickerPanel::mine_bounds() const
{
    return to_juce(layout_.mine);
}

juce::Rectangle<int> SoundPickerPanel::category_bounds(std::optional<std::size_t> category) const
{
    const std::size_t i = category ? *category + 1 : 0;
    return i < layout_.categories.size() ? to_juce(layout_.categories[i]) : juce::Rectangle<int>();
}

juce::Rectangle<int> SoundPickerPanel::tile_bounds(std::size_t place) const
{
    return place < layout_.tiles.size() ? to_juce(layout_.tiles[place]) : juce::Rectangle<int>();
}

juce::Rectangle<int> SoundPickerPanel::button_bounds(Button b) const
{
    switch (b) {
    case Button::prev: return to_juce(layout_.prev);
    case Button::next: return to_juce(layout_.next);
    case Button::undo: return to_juce(layout_.undo);
    case Button::save: return to_juce(layout_.save);
    case Button::more: return to_juce(layout_.more);
    case Button::page: return to_juce(layout_.page);
    case Button::rename: return to_juce(layout_.rename);
    case Button::del: return to_juce(layout_.del);
    case Button::done: break;
    }
    return to_juce(layout_.done);
}

void SoundPickerPanel::mouseDown(const juce::MouseEvent& e)
{
    const auto p = e.getPosition();
    // RENAME: a second tap renames, CANCEL (DELETE's place) keeps the name;
    // anything else keeps it too, then acts.
    if (rename_.active()) {
        if (button_bounds(Button::rename).contains(p)) {
            commit_rename();
            return;
        }
        if (button_bounds(Button::del).contains(p)) {
            cancel_rename();
            set_line("NOT RENAMED", false);
            return;
        }
        cancel_rename();
    }
    if (mine_bounds().contains(p)) {
        if (learning()) {
            learn_->select(mine_action()); // the next MIDI control binds
            repaint();
        } else {
            show_mine();
        }
        return;
    }
    for (const Button b : {Button::prev, Button::next, Button::save}) {
        if (button_bounds(b).contains(p)) {
            if (learning()) {
                learn_->select(action_of(b)); // the next MIDI control binds
                repaint();
            } else if (b == Button::save) {
                disarm();
                if (on_save_sound) {
                    on_save_sound(); // issue #194
                }
            } else {
                step(b == Button::prev ? -1 : 1);
            }
            return;
        }
    }
    if (button_bounds(Button::undo).contains(p)) {
        undo();
        return;
    }
    if (button_bounds(Button::done).contains(p)) {
        done();
        return;
    }
    for (const auto f : ui::sound_families) {
        if (tab_bounds(f).contains(p)) {
            show_family(f);
            return;
        }
    }
    if (picker_.mine()) {
        if (button_bounds(Button::del).contains(p)) {
            press_delete();
            return;
        }
        disarm();
        if (button_bounds(Button::rename).contains(p)) {
            begin_rename();
            return;
        }
        if (button_bounds(Button::more).contains(p)) {
            more_categories();
            return;
        }
        if (button_bounds(Button::page).contains(p)) {
            next_page();
            return;
        }
        for (std::size_t i = 0; i < layout_.categories.size(); ++i) {
            if (to_juce(layout_.categories[i]).contains(p)) {
                show_category(i == 0 ? std::nullopt : std::optional<std::size_t>(i - 1));
                return;
            }
        }
        for (std::size_t i = 0; i < layout_.tiles.size(); ++i) {
            if (tile_bounds(i).contains(p)) {
                pick_own(i);
                return;
            }
        }
        return;
    }
    for (std::size_t i = 0; i < layout_.tiles.size(); ++i) {
        if (tile_bounds(i).contains(p)) {
            pick_shown(i);
            return;
        }
    }
}

void SoundPickerPanel::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    theme::draw_frame(g, getLocalBounds(), theme::green);
    const auto& lib = picker_.library();
    const auto chosen = picker_.chosen();
    const bool mine = picker_.mine();

    // A MIDI learn tag at a target's bottom right.
    const auto learn_box = [&](juce::Rectangle<int> r, const std::string& action, int h) {
        const auto tag = learn_tag(action);
        if (learn_->marked() == action) {
            g.setColour(theme::lavender);
            g.drawRect(r, 3);
        }
        const auto box = juce::Rectangle<int>(r.getRight() - 64, r.getBottom() - h - 3, 60, h);
        g.setColour(tag.isNotEmpty() ? theme::lavender : theme::background);
        g.fillRect(box);
        if (tag.isEmpty()) {
            g.setColour(theme::lavender);
            g.drawRect(box, 1);
        }
        text(g, tag.isNotEmpty() ? tag : juce::String("+ LEARN"), box,
             tag.isNotEmpty() ? theme::background : theme::lavender, 10.0f, juce::Justification::centred);
    };

    // The header: SOUNDS, the sound loaded, how it works.
    {
        auto h = to_juce(layout_.header);
        text(g, "SOUNDS", h.removeFromLeft(96), theme::green, 20.0f);
        const juce::String name = chosen && *chosen < lib.size() ? str(lib[*chosen].name)
                                  : !loaded_name_.empty()         ? str(loaded_name_)
                                  : mine                          ? juce::String("MINE")
                                                                  : juce::String("FACTORY");
        text(g, name, h.removeFromLeft(std::min(h.getWidth(), 320)), theme::lavender, 18.0f);
        text(g, "TAP: LOADS AT ONCE   UNDO: AS BEFORE   DONE: KEEP", h, theme::dim(theme::lavender), 12.0f,
             juce::Justification::centredRight);
    }
    // SAVE SOUND (issue #194): the track as a sound of your own.
    {
        const auto r = button_bounds(Button::save);
        g.setColour(theme::lavender);
        g.drawRect(r, 2);
        text(g, "SAVE SOUND", r, theme::lavender, 18.0f, juce::Justification::centred);
        if (learning()) {
            learn_box(r, action_of(Button::save), 12);
        }
    }

    // The families, then MINE.
    for (const auto f : ui::sound_families) {
        const auto r = tab_bounds(f);
        const bool shown = !mine && f == picker_.family();
        const bool has_chosen = chosen && *chosen < lib.size() && lib[*chosen].family == f;
        if (shown) {
            g.setColour(theme::green);
            g.fillRect(r);
        } else {
            g.setColour(has_chosen ? theme::green : theme::dim(theme::green));
            g.drawRect(r, has_chosen ? 2 : 1);
        }
        text(g, str(ui::sound_family_name(f)), r.reduced(8, 0), shown ? theme::background : theme::green, 17.0f,
             juce::Justification::centred);
    }
    {
        const auto r = mine_bounds();
        if (mine) {
            g.setColour(theme::lavender);
            g.fillRect(r);
        } else {
            g.setColour(loaded_own_ ? theme::lavender : theme::dim(theme::lavender));
            g.drawRect(r, loaded_own_ ? 2 : 1);
        }
        text(g, "MINE", r.reduced(8, 0), mine ? theme::background : theme::lavender, 17.0f,
             juce::Justification::centred);
        if (learning()) {
            learn_box(r, mine_action(), 12);
        }
    }

    if (mine) {
        paint_mine(g);
    } else {
        // The tiles.
        const auto list = picker_.shown();
        for (std::size_t i = 0; i < list.size() && i < layout_.tiles.size(); ++i) {
            const auto r = tile_bounds(i);
            if (r.isEmpty()) {
                continue;
            }
            const auto& s = lib[list[i]];
            const bool lit = chosen && *chosen == list[i];
            if (lit) {
                g.setColour(theme::green);
                g.fillRect(r);
            } else {
                g.setColour(theme::green);
                g.drawRect(r, 1);
            }
            const juce::Colour ink = lit ? theme::background : theme::green;
            auto in = r.reduced(12, 8);
            const float big = r.getHeight() >= 96 ? 24.0f : 19.0f;
            text(g, str(s.name), in.removeFromTop(in.getHeight() * 3 / 5), ink, big, juce::Justification::bottomLeft);
            text(g, str(ui::factory_sound_tags(s)), in, lit ? theme::background : theme::dim(theme::green), 12.0f,
                 juce::Justification::topLeft);
        }
        if (list.empty()) {
            text(g, "NO SOUNDS", to_juce(layout_.tiles.empty() ? layout_.line : layout_.tiles.front()),
                 theme::dim(theme::green), 16.0f);
        }
    }

    // ◀ ▶, the line, UNDO, DONE.
    for (const Button b : {Button::prev, Button::next}) {
        const auto r = button_bounds(b);
        g.setColour(theme::green);
        g.drawRect(r, 2);
        arrow(g, r, b == Button::next, theme::green);
        if (learning()) {
            learn_box(r, action_of(b), 13);
        }
    }
    text(g, line_, to_juce(layout_.line).reduced(8, 0), line_warn_ ? theme::lavender : theme::green, 16.0f);
    {
        const auto r = button_bounds(Button::undo);
        const juce::Colour c = picker_.loaded() ? theme::lavender : theme::dim(theme::lavender);
        g.setColour(c);
        g.drawRect(r, 2);
        text(g, "UNDO", r, c, 20.0f, juce::Justification::centred);
    }
    {
        const auto r = button_bounds(Button::done);
        g.setColour(theme::green);
        g.fillRect(r);
        text(g, "DONE", r, theme::background, 20.0f, juce::Justification::centred);
    }
}

void SoundPickerPanel::paint_mine(juce::Graphics& g)
{
    const auto& listing = own_.listing();
    const auto chosen = own_.chosen();

    // The category row: ALL, your categories, MORE, PAGE, RENAME, DELETE.
    for (std::size_t i = 0; i < layout_.categories.size(); ++i) {
        const auto r = to_juce(layout_.categories[i]);
        if (r.isEmpty()) {
            continue;
        }
        const bool shown = i == 0 ? !own_.category().has_value() : own_.category() == i - 1;
        g.setColour(theme::green);
        if (shown) {
            g.fillRect(r);
        } else {
            g.drawRect(r, 1);
        }
        const juce::String word = i == 0 ? juce::String("ALL") : str(listing.categories[i - 1]);
        text(g, word, r.reduced(8, 0), shown ? theme::background : theme::green, 15.0f, juce::Justification::centred);
    }
    if (const auto r = button_bounds(Button::more); !r.isEmpty()) {
        g.setColour(theme::dim(theme::green));
        g.drawRect(r, 1);
        text(g, "MORE", r, theme::green, 15.0f, juce::Justification::centred);
    }
    if (const auto r = button_bounds(Button::page); !r.isEmpty()) {
        const auto pages = own_.pages(per_page());
        g.setColour(theme::green);
        g.drawRect(r, 2);
        text(g, "PAGE " + juce::String(static_cast<int>(std::min(own_.page(), pages - 1) + 1)) + "/" +
                    juce::String(static_cast<int>(pages)),
             r, theme::green, 15.0f, juce::Justification::centred);
    }
    const bool can_manage = chosen.has_value() && *chosen < listing.sounds.size();
    if (const auto r = button_bounds(Button::rename); !r.isEmpty()) {
        const auto c = can_manage ? theme::lavender : theme::dim(theme::lavender);
        g.setColour(c);
        if (rename_.active()) {
            g.fillRect(r);
            text(g, "RENAME", r, theme::background, 17.0f, juce::Justification::centred);
        } else {
            g.drawRect(r, 2);
            text(g, "RENAME", r, c, 17.0f, juce::Justification::centred);
        }
    }
    if (const auto r = button_bounds(Button::del); !r.isEmpty()) {
        if (rename_.active()) {
            g.setColour(theme::lavender);
            g.drawRect(r, 2);
            text(g, "CANCEL", r, theme::lavender, 17.0f, juce::Justification::centred);
        } else if (delete_armed_) {
            g.setColour(theme::alarm);
            g.fillRect(r);
            text(g, "TAP AGAIN", r, theme::background, 15.0f, juce::Justification::centred);
        } else {
            const auto c = can_manage ? theme::lavender : theme::dim(theme::lavender);
            g.setColour(c);
            g.drawRect(r, 2);
            text(g, "DELETE", r, c, 17.0f, juce::Justification::centred);
        }
    }

    // The tiles: name, category; a broken one dimmed.
    const auto list = own_.on_page(per_page());
    for (std::size_t i = 0; i < list.size() && i < layout_.tiles.size(); ++i) {
        const auto r = tile_bounds(i);
        if (r.isEmpty()) {
            continue;
        }
        const auto& s = listing.sounds[list[i]];
        const bool lit = chosen == list[i];
        const bool broken = s.broken();
        const auto ink_on = broken ? theme::dim(theme::green) : theme::green;
        if (lit && !broken) {
            g.setColour(theme::green);
            g.fillRect(r);
        } else {
            g.setColour(lit ? theme::lavender : ink_on);
            g.drawRect(r, lit ? 3 : 1);
        }
        const juce::Colour ink = lit && !broken ? theme::background : ink_on;
        auto in = r.reduced(12, 8);
        const float big = r.getHeight() >= 96 ? 24.0f : 19.0f;
        text(g, str(s.name), in.removeFromTop(in.getHeight() * 3 / 5), ink, big, juce::Justification::bottomLeft);
        const juce::String second = broken ? str(s.category) + "   CAN'T LOAD" : str(s.category);
        text(g, second, in, lit && !broken ? theme::background : theme::dim(theme::green), 12.0f,
             juce::Justification::topLeft);
    }
    const auto room = to_juce(layout_.hint);
    if (listing_.valid() && own_.empty()) {
        text(g, "LISTING YOUR SOUNDS...", room.reduced(12, 0), theme::dim(theme::green), 18.0f,
             juce::Justification::centred);
    } else if (own_.empty()) {
        // The empty folder's hint.
        text(g, str(ui::own_sounds_empty_hint), room.reduced(12, 0), theme::lavender, 22.0f,
             juce::Justification::centred);
    } else if (own_.shown().empty()) {
        text(g, "NO SOUNDS IN THIS CATEGORY", room.reduced(12, 0), theme::dim(theme::green), 18.0f,
             juce::Justification::centred);
    } else if (list.empty() && room.getHeight() >= 20) {
        text(g, "NO ROOM FOR TILES: STEP WITH THE ARROWS", room.reduced(12, 0), theme::dim(theme::green), 14.0f,
             juce::Justification::centred);
    }

    // RENAME's entry, over the tiles (as SAVE SOUND's NAME).
    if (rename_.active() && room.getHeight() >= 60) {
        auto box = room.withHeight(std::min(room.getHeight(), 104));
        g.setColour(theme::background);
        g.fillRect(box);
        const auto label = box.removeFromTop(24);
        juce::String old;
        if (rename_index_ && *rename_index_ < listing.sounds.size()) {
            old = str(listing.sounds[*rename_index_].name);
        }
        text(g, "RENAME " + old + " TO", label, theme::dim(theme::green), 14.0f);
        const auto field = box.withHeight(std::min(box.getHeight(), 64));
        g.setColour(theme::lavender);
        g.drawRect(field, 3);
        text(g, str(rename_.text()) + "_", field.reduced(14, 4), theme::lavender, 30.0f);
    }
}

} // namespace pun::app
