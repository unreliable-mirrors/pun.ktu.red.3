// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "SoundPicker.h"

#include "FilePicker.h"
#include "SaveSound.h"
#include "Shortcut.h"
#include "TextCache.h"
#include "Theme.h"
#include "WindowPlacement.h"

#include <pun/platform/app_folders.hpp>
#include <pun/platform/dspreset_import.hpp>
#include <pun/platform/import_result.hpp>
#include <pun/platform/sfz_import.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/sound_in.hpp>

#include <algorithm>
#include <chrono>
#include <exception>
#include <utility>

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

std::string instruments_action()
{
    return ui::sound_action_name({ui::SoundActionKind::sounds_instruments}); // issue #245
}

// The largest size from `big` down to `small` at which `s` fits `width`.
float fit_size(const juce::String& s, int width, float big, float small)
{
    for (float size = big; size > small; size -= 1.0f) {
        if (text_cache::width(theme::font(size), s) <= static_cast<float>(width)) {
            return size;
        }
    }
    return small;
}

std::filesystem::path to_path(const juce::File& f)
{
    return f == juce::File() ? std::filesystem::path() : std::filesystem::path(f.getFullPathName().toWideCharPointer());
}

static_assert(ui::import_budget_bytes == platform::import_audio_budget_bytes, "the model's budget is the platform's");

// Issue #199: an instrument file parsed (any thread): the platform's
// ImportResult in the model's terms.
ui::ImportedSound parse_instrument(const std::filesystem::path& path, double rate)
{
    ui::ImportedSound out;
    try {
        const auto r = ui::import_kind(path) == ui::ImportKind::dspreset ? platform::import_dspreset(path, rate)
                                                                         : platform::import_sfz(path, rate);
        out.ok = r.ok;
        out.error = r.error;
        out.name = r.name.empty() ? path.stem().string() : r.name;
        out.zones = r.zones;
        out.envelope = r.envelope;
        out.report = r.report;
        out.audio_bytes = r.audio_bytes;
    } catch (const std::exception& e) {
        out.ok = false;
        out.error = e.what(); // the parsers never throw; out of memory might
    }
    return out;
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
    rebuild_instruments(); // issue #245: the built-in ones in their rows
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
    if (b == Button::import_file) {
        return ui::sound_action_name({ui::SoundActionKind::sounds_import}); // issue #199
    }
    if (b == Button::install_pack || b == Button::pack_tile) {
        return ui::sound_action_name({ui::SoundActionKind::sounds_install_pack}); // issue #245
    }
    if (b == Button::get_voices) {
        return ui::sound_action_name({ui::SoundActionKind::sounds_get_voices}); // issue #394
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
    // Issue #245: the packs listed again (one copied in by hand shows); the
    // track named after a pack sound lights it on INSTRUMENTS.
    drop_pack_load();
    chosen_pack_.reset();
    want_pack_.clear(); // issue #253
    list_packs();
    if (!picker_.chosen() && !shown_name.empty()) {
        for (std::size_t i = 0; i < pack_sounds_.size(); ++i) {
            if (pack_sounds_[i].name == shown_name) {
                chosen_pack_ = i;
                // Issue #253: on its pack's own tab, if it has one.
                if (pack_sounds_[i].own_tab && pack_sounds_[i].pack_index < packs_.size()) {
                    picker_.show_pack(packs_[pack_sounds_[i].pack_index].info.name);
                } else {
                    picker_.show_family(ui::SoundFamily::instruments);
                }
                break;
            }
        }
    }
    rebuild_pack_tab();
    follow_pack_tab();
    follow_instrument();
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
    drop_import();
    drop_pack_load(); // issue #245: a pack sound still reading doesn't load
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
    drop_import();
    drop_pack_load(); // issue #245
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
    chosen_pack_.reset(); // issue #245
    drop_pack_load();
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
    if (rows_tab_shown()) {
        // Issue #245: through the tab in row order, the packs' sounds too
        // (issue #253: a pack's tab, through its own).
        if (const auto item = ui::step_instrument(tab_order(), instrument_current(), direction)) {
            pick_item(*item);
        }
        return;
    }
    if (const auto i = picker_.step(direction)) {
        load(*i);
    }
}

void SoundPickerPanel::pick_shown(std::size_t place)
{
    if (rows_tab_shown()) {
        pick_instrument(place); // issue #245 (#253: a pack's tab too)
        return;
    }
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
    if (family != picker_.family() || picker_.mine() || pack_tab_shown()) {
        picker_.show_family(family);
        instruments_page_ = 0; // issue #253: shared with the pack tabs
        follow_instrument(); // issue #245: the page with the one loaded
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
    chosen_pack_.reset(); // issue #245
    drop_pack_load();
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
    if (window_placement::is_window_key(key)) {
        return false; // Alt+Enter and Alt+F4 go on to the frame (issue #374)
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
        if (ch > 0 && ch < 128 && !command_key_down(key.getModifiers()) && !key.getModifiers().isAltDown()) {
            (void)rename_.key(static_cast<char>(ch));
        }
    }
    repaint();
    return true; // every key: nothing plays while typing
}

// ---------------------------------------------------------------------------
// IMPORT... (issue #199)

void SoundPickerPanel::press_import()
{
    cancel_rename();
    disarm();
    if (!picker_.is_open()) {
        return;
    }
    if (import_.busy()) {
        set_line("STILL IMPORTING: WAIT FOR IT", true);
        return;
    }
    const auto chosen = [safe = juce::Component::SafePointer<SoundPickerPanel>(this)](std::filesystem::path path) {
        if (safe == nullptr) {
            return;
        }
        if (!path.empty() && !safe->import_file(std::move(path)) && !safe->picker_.is_open()) {
            if (safe->post_message) {
                safe->post_message(str(ui::cant_import_text("SOUNDS... CLOSED")), ui::MessageKind::failure);
            }
        }
        if (safe->return_focus) {
            safe->return_focus(); // the instrument keys again
        }
    };
    if (choose_import) {
        choose_import(chosen);
        return;
    }
    // Asynchronous: the message thread never waits on the dialog.
    const auto failed = [safe = juce::Component::SafePointer<SoundPickerPanel>(this)](const juce::String& why) {
        if (safe != nullptr) {
            const auto t = str(ui::cant_import_text(why.toStdString()));
            safe->set_line(t, true);
            if (safe->post_message) {
                safe->post_message(t, ui::MessageKind::failure);
            }
            if (safe->return_focus) {
                safe->return_focus();
            }
        }
    };
    const auto imports = platform::app_folder(platform::AppFolder::imports);
    if (file_picker::picks_documents()) {
        // Issue #274 (Android): the picker gives a file but not the samples
        // beside it, so IMPORT... picks the instrument's folder, copied in.
        file_picker::open_folder(
            chooser_, "Import an instrument: its folder (SFZ or Decent Sampler)", imports,
            [](std::string_view name) { return ui::is_import_folder_file(name); },
            [chosen, failed](const juce::File& folder, const juce::String& error) {
                if (error.isNotEmpty()) {
                    failed(error);
                    return;
                }
                if (folder == juce::File()) {
                    chosen({});
                    return;
                }
                std::vector<std::filesystem::path> files;
                for (const auto& f : folder.findChildFiles(juce::File::findFiles, true, "*",
                                                           juce::File::FollowSymlinks::no)) {
                    files.push_back(to_path(f));
                }
                if (const auto file = ui::import_file_in(to_path(folder), std::move(files))) {
                    chosen(*file);
                } else {
                    failed("NO SFZ OR DECENT SAMPLER FILE IN " + folder.getFileName().toUpperCase());
                }
            });
        return;
    }
    file_picker::open_file(chooser_, "Import an instrument (SFZ or Decent Sampler)",
                           juce::File::getSpecialLocation(juce::File::userMusicDirectory),
                           str(ui::import_file_patterns), imports,
                           [chosen, failed](const juce::File& file, const juce::String& error) {
                               if (error.isNotEmpty()) {
                                   failed(error);
                               } else {
                                   chosen(file == juce::File() ? std::filesystem::path() : to_path(file));
                               }
                           });
}

bool SoundPickerPanel::import_file(std::filesystem::path path)
{
    if (!picker_.is_open()) {
        return false;
    }
    cancel_rename();
    disarm();
    if (!import_.begin(path)) {
        set_line("STILL IMPORTING: WAIT FOR IT", true);
        return false;
    }
    const double rate = engine_rate ? engine_rate() : 0.0;
    // Off the message thread: reading the file and decoding its samples.
    parse_ = std::async(std::launch::async, [path, rate] { return parse_instrument(path, rate); });
    const auto t = str(ui::importing_text(path));
    set_line(t, false);
    if (post_message) {
        post_message(t, ui::MessageKind::info);
    }
    relayout_box();
    repaint();
    return true;
}

void SoundPickerPanel::finish_import()
{
    if (parse_.valid()) {
        parse_.wait();
        take_import();
    }
}

void SoundPickerPanel::take_import()
{
    if (!parse_.valid()) {
        return;
    }
    ui::ImportedSound sound = parse_.get();
    if (import_.stage() != ui::ImportFlow::Stage::parsing) {
        return; // dropped meanwhile
    }
    switch (import_.parsed(std::move(sound))) {
    case ui::ImportFlow::Next::fail: {
        const auto t = str(ui::cant_import_text(import_.reason()));
        set_line(t, true);
        if (post_message) {
            post_message(t, ui::MessageKind::failure);
        }
        break;
    }
    case ui::ImportFlow::Next::ask:
        set_line("OVER 1 GB OF AUDIO: OK IMPORTS IT, CANCEL DOESN'T", true);
        if (post_message) {
            post_message(str(ui::ask_title_text(import_.sound().name, import_.sound().audio_bytes)),
                         ui::MessageKind::info);
        }
        break;
    case ui::ImportFlow::Next::apply: apply_import(); break;
    }
    relayout_box();
    repaint();
}

void SoundPickerPanel::apply_import()
{
    const std::size_t t = picker_.track();
    const auto& sound = import_.sound();
    // Sound A the keymap (the engine's restore runs Keymap::make), the
    // envelope the file's; the rest of the track as it is.
    (void)model_.apply_track_sound(t, ui::plan_import(model_.track_sound(t), sound));
    const auto zone = model_.track_zone(t);
    const engine::Keymap* km = zone ? engine::keymap_of(*zone, engine::SoundSlot::a) : nullptr;
    if (km == nullptr) {
        import_.cancel();
        const auto text = str(ui::cant_import_text("NO PLAYABLE SAMPLES"));
        set_line(text, true);
        if (post_message) {
            post_message(text, ui::MessageKind::failure);
        }
        return;
    }
    picker_.pick_saved(); // UNDO has something to undo; no factory sound chosen
    loaded_own_.reset();
    chosen_pack_.reset(); // issue #245
    drop_pack_load();
    const std::string name = ui::import_track_name(sound.name);
    loaded_name_ = name;
    if (on_rename) {
        on_rename(t, name);
    }
    import_.applied(km->size());
    const auto text = str(ui::imported_text(name, km->size()));
    set_line(text, false);
    if (post_message) {
        post_message(text, ui::MessageKind::info);
    }
    relayout();
    relayout_box();
    repaint();
}

void SoundPickerPanel::answer_import(bool ok)
{
    if (import_.stage() != ui::ImportFlow::Stage::asking) {
        return;
    }
    if (import_.answer(ok)) {
        apply_import();
    } else {
        const auto t = "NOT IMPORTED: " + str(ui::import_track_name(import_.sound().name));
        set_line(t, false);
        if (post_message) {
            post_message(t, ui::MessageKind::info);
        }
    }
    relayout_box();
    repaint();
}

void SoundPickerPanel::dismiss_report()
{
    import_.dismiss();
    repaint();
}

void SoundPickerPanel::more_report()
{
    import_.next_report_page(box_.per_page);
    repaint();
}

void SoundPickerPanel::drop_import()
{
    // Closing: a parse running is let run out (its future kept, never
    // waited on here); a question or a report goes.
    if (parse_.valid()) {
        dropped_.push_back(std::move(parse_));
        if (post_message) {
            post_message("IMPORT DROPPED: SOUNDS... CLOSED", ui::MessageKind::info);
        }
    }
    import_.cancel();
}

void SoundPickerPanel::relayout_box()
{
    box_ = ui::layout_import_box(layout_.body, import_.stage() == ui::ImportFlow::Stage::asking,
                                 import_.report().size());
}

void SoundPickerPanel::paint_box(juce::Graphics& g)
{
    if (!box_shown()) {
        return;
    }
    const bool asking = import_.stage() == ui::ImportFlow::Stage::asking;
    const auto box = to_juce(box_.box);
    g.setColour(theme::background);
    g.fillRect(box);
    theme::draw_frame(g, box, asking ? theme::alarm : theme::lavender);
    const auto& sound = import_.sound();
    if (asking) {
        text(g, str(ui::ask_title_text(sound.name, sound.audio_bytes)), to_juce(box_.title), theme::lavender, 22.0f);
        if (!box_.lines.empty()) {
            text(g, str(ui::ask_line_text), to_juce(box_.lines.front()), theme::green, 18.0f);
        }
    } else {
        const auto& lines = import_.report();
        const std::string title = ui::imported_text(sound.name, import_.zones()) + "  \xc2\xb7  " +
                                  std::to_string(lines.size()) + (lines.size() == 1 ? " NOTE" : " NOTES");
        text(g, str(title), to_juce(box_.title), theme::lavender, 22.0f);
        const std::size_t first = import_.first_line(box_.per_page);
        for (std::size_t i = 0; i < box_.lines.size() && first + i < lines.size(); ++i) {
            text(g, str(lines[first + i]), to_juce(box_.lines[i]), theme::green, 15.0f);
        }
    }
    const auto button = [&](juce::Rectangle<int> r, const juce::String& word, bool filled, juce::Colour c) {
        if (r.isEmpty()) {
            return;
        }
        g.setColour(c);
        if (filled) {
            g.fillRect(r);
        } else {
            g.drawRect(r, 2);
        }
        text(g, word, r, filled ? theme::background : c, 20.0f, juce::Justification::centred);
    };
    button(to_juce(box_.ok), asking ? "IMPORT" : "OK", true, theme::green);
    if (asking) {
        button(to_juce(box_.cancel), "CANCEL", false, theme::lavender);
    } else if (!box_.more.empty()) {
        button(to_juce(box_.more),
               "MORE " + juce::String(static_cast<int>(import_.report_page() + 1)) + "/" +
                   juce::String(static_cast<int>(import_.report_pages(box_.per_page))),
               false, theme::green);
    }
}

// ---------------------------------------------------------------------------
// INSTRUMENTS (issue #245)

void SoundPickerPanel::set_packs_folder(std::filesystem::path folder)
{
    packs_folder_ = std::move(folder);
    if (pack_listing_.valid()) {
        (void)pack_listing_.get(); // the old folder's: dropped (pack.json only, quick)
    }
    // Listed when the picker opens (or an install ends).
    packs_listed_ = false;
    take_pack_listing({});
    packs_listed_ = false;
    if (picker_.is_open()) {
        list_packs();
    }
}

void SoundPickerPanel::list_packs()
{
    // One listing at a time; an install lists the folder itself when done.
    if (packs_folder_.empty() || pack_listing_.valid() || install_.valid()) {
        return;
    }
    // pack.json of each, off the message thread.
    pack_listing_ = std::async(std::launch::async, [folder = packs_folder_] {
        try {
            return platform::installed_packs(folder);
        } catch (const std::exception&) {
            return std::vector<platform::InstalledPack>{}; // out of memory
        }
    });
}

void SoundPickerPanel::finish_pack_listing()
{
    if (pack_listing_.valid()) {
        take_pack_listing(pack_listing_.get());
    }
}

void SoundPickerPanel::take_pack_listing(std::vector<platform::InstalledPack> packs)
{
    // The pack sound loaded (or loading) is found again by its pack and name.
    using Key = std::pair<std::string, std::string>;
    const auto key_of = [this](std::optional<std::size_t> i) -> std::optional<Key> {
        if (!i || *i >= pack_sounds_.size() || pack_sounds_[*i].pack_index >= packs_.size()) {
            return std::nullopt;
        }
        return Key{packs_[pack_sounds_[*i].pack_index].info.name, pack_sounds_[*i].name};
    };
    const auto chosen = key_of(chosen_pack_);
    const auto pending = key_of(pending_pack_);
    packs_ = std::move(packs);
    packs_listed_ = true;
    pack_sounds_.clear();
    pack_tabs_.clear();
    for (std::size_t p = 0; p < packs_.size(); ++p) {
        const auto& info = packs_[p].info;
        const auto title = ui::pack_title_text(info.name, info.version);
        const bool own_tab = ui::pack_has_own_tab(info.name); // issue #253
        if (own_tab) {
            pack_tabs_.push_back(p);
        }
        for (std::size_t s = 0; s < info.sounds.size(); ++s) {
            pack_sounds_.push_back({info.sounds[s].name, info.sounds[s].group, title, p, s, own_tab});
        }
    }
    const auto find = [this](const std::optional<Key>& k) -> std::optional<std::size_t> {
        if (k) {
            for (std::size_t i = 0; i < pack_sounds_.size(); ++i) {
                if (packs_[pack_sounds_[i].pack_index].info.name == k->first && pack_sounds_[i].name == k->second) {
                    return i;
                }
            }
        }
        return std::nullopt;
    };
    chosen_pack_ = find(chosen);
    pending_pack_ = find(pending);
    // Issue #253: a pack tab shown whose pack is gone: INSTRUMENTS; one asked
    // for before the listing came: shown now.
    if (!picker_.pack().empty() && !shown_pack()) {
        picker_.show_family(ui::SoundFamily::instruments);
    }
    if (!want_pack_.empty() && packs_listed_) {
        const std::string key = std::exchange(want_pack_, {});
        if (picker_.is_open()) {
            (void)show_pack_key(key); // or NO PACK <KEY> INSTALLED
        }
    }
    rebuild_instruments();
}

void SoundPickerPanel::rebuild_instruments()
{
    rows_ = ui::instrument_rows(picker_.library(), pack_sounds_);
    order_ = ui::instrument_order(rows_);
    rebuild_pack_tab(); // issue #253
    follow_pack_tab();
    follow_instrument();
    relayout();
    repaint();
}

// ---------------------------------------------------------------------------
// A tab per pack (issue #253)

std::optional<std::size_t> SoundPickerPanel::shown_pack() const
{
    if (!pack_tab_shown()) {
        return std::nullopt;
    }
    for (const std::size_t p : pack_tabs_) {
        if (p < packs_.size() && packs_[p].info.name == picker_.pack()) {
            return p;
        }
    }
    return std::nullopt;
}

void SoundPickerPanel::rebuild_pack_tab()
{
    const auto p = shown_pack();
    pack_rows_ = p ? ui::pack_tab_rows(pack_sounds_, *p) : std::vector<ui::InstrumentRow>{};
    pack_order_ = ui::instrument_order(pack_rows_);
}

void SoundPickerPanel::follow_pack_tab()
{
    // The row's window holds the pack tab shown (when they don't all fit).
    const auto p = shown_pack();
    if (!p) {
        return;
    }
    const auto at = std::find(pack_tabs_.begin(), pack_tabs_.end(), *p);
    const auto tab = static_cast<std::size_t>(at - pack_tabs_.begin());
    relayout();
    if (layout_.packs_shown > 0 && layout_.packs_shown < pack_tabs_.size()) {
        first_pack_tab_ = ui::pack_tabs_first(tab, layout_.packs_shown);
        relayout();
    }
}

void SoundPickerPanel::show_pack_tab(std::size_t tab)
{
    cancel_rename();
    disarm();
    if (tab >= pack_tabs_.size() || pack_tabs_[tab] >= packs_.size()) {
        return;
    }
    const auto& name = packs_[pack_tabs_[tab]].info.name;
    if (pack_tab_shown() && picker_.pack() == name) {
        return;
    }
    picker_.show_pack(name);
    instruments_page_ = 0;
    rebuild_pack_tab();
    follow_pack_tab();
    follow_instrument(); // the page with the one loaded, if it is on this tab
    relayout();
    repaint();
}

bool SoundPickerPanel::show_pack_key(std::string_view key)
{
    for (std::size_t t = 0; t < pack_tabs_.size(); ++t) {
        if (pack_tabs_[t] < packs_.size() && ui::pack_tab_key(packs_[pack_tabs_[t]].info.name) == key) {
            want_pack_.clear();
            show_pack_tab(t);
            return true;
        }
    }
    // Not (yet) among them: shown when the listing comes, if it is there.
    if (pack_listing_.valid() || install_.valid() || !packs_listed_) {
        want_pack_ = std::string(key);
    } else if (picker_.is_open()) {
        set_line("NO PACK " + str(ui::pack_tab_name(key)) + " INSTALLED", true);
    }
    return false;
}

void SoundPickerPanel::more_pack_tabs()
{
    cancel_rename();
    disarm();
    first_pack_tab_ = ui::pack_tabs_more(first_pack_tab_, layout_.packs_shown, pack_tabs_.size());
    relayout();
    repaint();
}

juce::Rectangle<int> SoundPickerPanel::pack_tab_bounds(std::size_t tab) const
{
    return tab < layout_.pack_tabs.size() ? to_juce(layout_.pack_tabs[tab]) : juce::Rectangle<int>();
}

juce::Rectangle<int> SoundPickerPanel::header_licence_bounds() const
{
    if (!pack_tab_shown() || !layout_.tab_line.empty()) {
        return {};
    }
    const juce::String licence = tab_licence_text();
    if (licence.isEmpty()) {
        return {};
    }
    // The header's right part, after SOUNDS and a short name.
    auto h = to_juce(layout_.header).withTrimmedLeft(96);
    const int want = static_cast<int>(text_cache::width(theme::font(16.0f), licence)) + 8;
    return h.removeFromRight(std::max(0, std::min(want, h.getWidth() - 140)));
}

juce::String SoundPickerPanel::tab_line_text() const
{
    const auto p = shown_pack();
    if (!p) {
        return {};
    }
    const auto& info = packs_[*p].info;
    return str(ui::pack_tab_title_text(info.name, info.version, info.sounds.size()));
}

juce::String SoundPickerPanel::tab_licence_text() const
{
    const auto p = shown_pack();
    return p ? str(ui::licensed_to_text(packs_[*p].info.licensed_to)) : juce::String();
}

std::optional<ui::InstrumentItem> SoundPickerPanel::instrument_current() const
{
    if (pending_pack_) {
        return ui::InstrumentItem{true, *pending_pack_};
    }
    if (chosen_pack_) {
        return ui::InstrumentItem{true, *chosen_pack_};
    }
    const auto& lib = picker_.library();
    if (const auto c = picker_.chosen(); c && *c < lib.size() && lib[*c].family == ui::SoundFamily::instruments) {
        return ui::InstrumentItem{false, *c};
    }
    return std::nullopt;
}

void SoundPickerPanel::follow_instrument()
{
    if (!rows_tab_shown()) {
        return;
    }
    relayout();
    if (const auto c = instrument_current()) {
        if (const auto p = ui::instrument_place(tab_order(), *c); p && *p < layout_.item_page.size()) {
            instruments_page_ = layout_.item_page[*p];
            relayout();
        }
    }
}

void SoundPickerPanel::pick_instrument(std::size_t place)
{
    cancel_rename();
    disarm();
    if (place < tab_order().size()) {
        pick_item(tab_order()[place]);
    }
}

void SoundPickerPanel::pick_item(ui::InstrumentItem item)
{
    if (!picker_.is_open()) {
        return;
    }
    if (item.pack) {
        load_pack_sound(item.index);
    } else if (const auto i = picker_.pick(item.index)) {
        load(*i);
    }
    follow_instrument();
    relayout();
    repaint();
}

void SoundPickerPanel::load_pack_sound(std::size_t entry)
{
    if (entry >= pack_sounds_.size()) {
        return;
    }
    const auto& e = pack_sounds_[entry];
    if (e.pack_index >= packs_.size() || e.sound_index >= packs_[e.pack_index].info.sounds.size()) {
        return;
    }
    drop_pack_load(); // the newest tap wins
    const auto path = packs_[e.pack_index].path;
    const auto sound = packs_[e.pack_index].info.sounds[e.sound_index];
    pending_pack_ = entry;
    // Decoding a sampled instrument takes a while: off the message thread.
    pack_load_ = std::async(std::launch::async, [path, sound] {
        try {
            return read_pack_sound(path, sound);
        } catch (const std::exception&) {
            SavedSoundRead r;
            r.reason = "OUT OF MEMORY";
            return r;
        }
    });
    set_line("LOADING " + str(e.name) + "...", false);
}

void SoundPickerPanel::finish_pack_load()
{
    if (pack_load_.valid()) {
        pack_load_.wait();
        take_pack_load();
    }
}

void SoundPickerPanel::take_pack_load()
{
    if (!pack_load_.valid()) {
        return;
    }
    SavedSoundRead read = pack_load_.get();
    const auto entry = pending_pack_;
    pending_pack_.reset();
    if (!picker_.is_open()) {
        return;
    }
    if (!read) {
        const juce::String name =
            entry && *entry < pack_sounds_.size() ? str(pack_sounds_[*entry].name) : juce::String("THE SOUND");
        const juce::String t = name + " CAN'T LOAD: " + str(read.reason);
        set_line(t, true);
        if (post_message) {
            post_message(t, ui::MessageKind::failure);
        }
        relayout();
        repaint();
        return;
    }
    // As a sound of your own (ADR 0224): UNDO and DONE, the track's name.
    picker_.pick_saved();
    loaded_own_.reset();
    apply(*read.sound);
    chosen_pack_ = entry;
    follow_instrument();
    relayout();
    repaint();
}

void SoundPickerPanel::drop_pack_load()
{
    if (pack_load_.valid()) {
        dropped_loads_.push_back(std::move(pack_load_)); // let run out, never waited on here
    }
    pending_pack_.reset();
}

void SoundPickerPanel::press_install()
{
    cancel_rename();
    disarm();
    if (installing()) {
        set_line("STILL INSTALLING: WAIT FOR IT", true);
        if (post_message) {
            post_message("STILL INSTALLING: WAIT FOR IT", ui::MessageKind::failure);
        }
        return;
    }
    const auto chosen = [safe = juce::Component::SafePointer<SoundPickerPanel>(this)](std::filesystem::path path) {
        if (safe == nullptr) {
            return;
        }
        if (!path.empty()) {
            (void)safe->install_pack(std::move(path));
        }
        if (safe->return_focus) {
            safe->return_focus(); // the instrument keys again
        }
    };
    if (choose_pack) {
        choose_pack(chosen);
        return;
    }
    // Asynchronous: the message thread never waits on the dialog. The pack
    // is a download: the chooser starts in Downloads.
    auto start = juce::File::getSpecialLocation(juce::File::userHomeDirectory).getChildFile("Downloads");
    if (!start.isDirectory()) {
        start = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory);
    }
    // Issue #274: through file_picker (Android: a copy in the app's imports,
    // which the install copies into the packs folder).
    file_picker::open_file(pack_chooser_, "Install a pack", start, str(ui::pack_file_patterns),
                           platform::app_folder(platform::AppFolder::imports),
                           [safe = juce::Component::SafePointer<SoundPickerPanel>(this),
                            chosen](const juce::File& file, const juce::String& error) {
                               if (error.isNotEmpty()) {
                                   if (safe != nullptr && safe->post_message) {
                                       safe->post_message(str(ui::pack_not_installed_text(error.toStdString(), {})),
                                                          ui::MessageKind::failure);
                                   }
                                   chosen({});
                                   return;
                               }
                               chosen(file == juce::File() ? std::filesystem::path() : to_path(file));
                           });
}

bool SoundPickerPanel::install_pack(std::filesystem::path path)
{
    const auto refuse = [this](const juce::String& t) {
        set_line(t, true);
        if (post_message) {
            post_message(t, ui::MessageKind::failure);
        }
        return false;
    };
    if (installing()) {
        return refuse("STILL INSTALLING: WAIT FOR IT");
    }
    if (packs_folder_.empty()) {
        return refuse(str(ui::pack_not_installed_text("NO PACKS FOLDER", {})));
    }
    if (picker_.is_open()) {
        cancel_rename();
        disarm();
        show_instruments(); // where it will show
    }
    if (pack_listing_.valid()) {
        (void)pack_listing_.get(); // the install lists the folder again when done
    }
    progress_ = std::make_shared<InstallProgress>();
    progress_shown_ = 0;
    // Checking decodes every sound: off the message thread, the progress
    // through the atomics (tick says it).
    install_ = std::async(std::launch::async, [path, folder = packs_folder_, voices_folder = voices_folder_,
                                               list = list_voices, data_use = data_folder_use, progress = progress_] {
        InstallOutcome o;
        const auto count = [&progress](std::size_t done, std::size_t total) {
            progress->total = total;
            progress->done = done;
        };
        try {
            // Issue #349: a VOICES pack unpacks into the voices folder.
            if (platform::VoicePack::is_voice_pack(path)) {
                progress->voices = true;
                if (voices_folder.empty()) {
                    o.voices = platform::VoicePackInstallResult{};
                    o.voices->reason = "NO VOICES FOLDER";
                } else {
                    o.voices = platform::install_voice_pack(path, voices_folder, count, data_use);
                    if (o.voices->ok && list) {
                        o.voice_items = list();
                    }
                }
                o.packs = platform::installed_packs(folder);
                return o;
            }
            o.result = platform::install_pack(path, folder, count);
            o.packs = platform::installed_packs(folder);
        } catch (const std::exception&) {
            o.result = platform::PackInstallResult{};
            o.result.reason = "OUT OF MEMORY";
        }
        return o;
    });
    const auto t = str(ui::pack_installing_text(path));
    set_line(t, false);
    if (post_message) {
        post_message(t, ui::MessageKind::info);
    }
    repaint();
    return true;
}

void SoundPickerPanel::finish_install()
{
    if (install_.valid()) {
        install_.wait();
        take_install();
    }
}

void SoundPickerPanel::take_install()
{
    if (!install_.valid()) {
        return;
    }
    InstallOutcome o = install_.get();
    progress_.reset();
    take_pack_listing(std::move(o.packs));
    juce::String t;
    const bool ok = o.voices.has_value() ? o.voices->ok && o.voices->installed.has_value()
                                         : o.result.ok && o.result.installed.has_value();
    if (o.voices.has_value()) { // issue #349: a VOICES pack
        if (ok) {
            const auto& info = o.voices->installed->info;
            t = str(ui::voice_pack_installed_text(info.name, info.version, info.voices.size(), info.licensed_to));
            if (o.voice_items && on_voices_installed) {
                on_voices_installed(std::move(*o.voice_items));
            }
        } else {
            t = str(ui::pack_not_installed_text(o.voices->reason, o.voices->detail));
        }
    } else if (ok) {
        const auto& info = o.result.installed->info;
        t = str(ui::pack_installed_text(info.name, info.version, info.sounds.size(), info.licensed_to));
        // Issue #253: a pack with a tab of its own shows there.
        if (picker_.is_open() && ui::pack_has_own_tab(info.name)) {
            for (std::size_t k = 0; k < pack_tabs_.size(); ++k) {
                if (pack_tabs_[k] < packs_.size() && packs_[pack_tabs_[k]].info.name == info.name) {
                    show_pack_tab(k);
                    break;
                }
            }
        }
    } else {
        t = str(ui::pack_not_installed_text(o.result.reason, o.result.detail));
    }
    set_line(t, !ok);
    if (post_message) {
        post_message(t, ok ? ui::MessageKind::info : ui::MessageKind::failure);
    }
    repaint();
}

void SoundPickerPanel::paint_instruments(juce::Graphics& g)
{
    const auto& lib = picker_.library();
    const auto current = instrument_current();
    const auto& rows = tab_rows(); // issue #253: INSTRUMENTS' or a pack tab's
    const auto& order = tab_order();

    // Issue #253: a pack tab's header line: the pack, its version and count;
    // a stamped one's LICENSED TO <name> at its right.
    if (const auto r = to_juce(layout_.tab_line); !r.isEmpty()) {
        auto in = r;
        const juce::String licence = tab_licence_text();
        if (licence.isNotEmpty()) {
            const int lw = std::min(in.getWidth() * 2 / 3,
                                    static_cast<int>(text_cache::width(theme::font(17.0f), licence)) + 24);
            const auto lr = in.removeFromRight(lw);
            text(g, licence, lr, theme::lavender, fit_size(licence, lr.getWidth() - 8, 17.0f, 11.0f),
                 juce::Justification::centredRight);
        }
        g.setColour(theme::dim(theme::green));
        g.fillRect(r.withHeight(2).withY(r.getBottom() - 2));
        const juce::String title = tab_line_text();
        text(g, title, in.reduced(4, 0), theme::green, fit_size(title, in.getWidth() - 8, 17.0f, 11.0f));
    }

    // The rows' titles: a bar and the group's name.
    for (std::size_t r = 0; r < rows.size() && r < layout_.row_titles.size(); ++r) {
        const auto rr = to_juce(layout_.row_titles[r]);
        if (rr.isEmpty()) {
            continue;
        }
        g.setColour(theme::dim(theme::green));
        g.fillRect(rr.withWidth(4));
        const juce::String title = str(rows[r].title);
        text(g, title, rr.withTrimmedLeft(14), theme::green, fit_size(title, rr.getWidth() - 14, 19.0f, 12.0f));
    }

    // The tiles: name, then what it is (a built-in's makings, a pack's name).
    for (std::size_t i = 0; i < order.size() && i < layout_.tiles.size(); ++i) {
        const auto r = tile_bounds(i);
        if (r.isEmpty()) {
            continue;
        }
        const auto item = order[i];
        const bool loading = item.pack && pending_pack_ == item.index;
        const bool lit = current == item && !loading;
        juce::String name;
        juce::String second;
        if (item.pack && item.index < pack_sounds_.size()) {
            name = str(pack_sounds_[item.index].name);
            second = loading ? juce::String("LOADING...") : str(pack_sounds_[item.index].pack);
        } else if (!item.pack && item.index < lib.size()) {
            name = str(lib[item.index].name);
            second = str(ui::factory_sound_tags(lib[item.index]));
        }
        if (lit) {
            g.setColour(theme::green);
            g.fillRect(r);
        } else {
            g.setColour(loading ? theme::lavender : theme::green);
            g.drawRect(r, loading ? 3 : 1);
        }
        const juce::Colour ink = lit ? theme::background : loading ? theme::lavender : theme::green;
        auto in = r.reduced(10, 6);
        const float big = fit_size(name, in.getWidth(), r.getHeight() >= 96 ? 24.0f : 19.0f, 13.0f);
        if (r.getHeight() >= 56) {
            text(g, name, in.removeFromTop(in.getHeight() * 3 / 5), ink, big, juce::Justification::bottomLeft);
            text(g, second, in, lit ? theme::background : theme::dim(ink), 12.0f, juce::Justification::topLeft);
        } else {
            text(g, name, in, ink, big);
        }
    }

    // Without a pack: where to get it (a tap installs one).
    if (const auto r = to_juce(layout_.pack_tile); !r.isEmpty()) {
        const bool busy = installing();
        g.setColour(theme::lavender);
        if (busy) {
            g.fillRect(r);
        } else {
            g.drawRect(r, 2);
        }
        const juce::String t = busy ? line_ : str(ui::pack_tile_text);
        text(g, t, r.reduced(16, 4), busy ? theme::background : theme::lavender,
             fit_size(t, r.getWidth() - 32, r.getHeight() >= 60 ? 22.0f : 18.0f, 12.0f), juce::Justification::centred);
    }
    if (order.empty() && layout_.pack_tile.empty() && layout_.hint.h >= 20) {
        text(g, packs_listed_ ? juce::String("NO INSTRUMENTS") : juce::String("LISTING THE PACKS..."),
             to_juce(layout_.hint).reduced(12, 0), theme::dim(theme::green), 18.0f, juce::Justification::centred);
    }

    // PAGE, when the rows take more than one.
    if (const auto r = button_bounds(Button::page); !r.isEmpty()) {
        g.setColour(theme::green);
        g.drawRect(r, 2);
        text(g, "PAGE " + juce::String(static_cast<int>(std::min(instruments_page_, layout_.pages - 1) + 1)) + "/" +
                    juce::String(static_cast<int>(layout_.pages)),
             r, theme::green, 15.0f, juce::Justification::centred);
    }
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
    // Issue #199: the import's parse; a closed picker's let run out.
    if (parse_.valid() && parse_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        take_import();
    }
    std::erase_if(dropped_, [](std::future<ui::ImportedSound>& f) {
        return !f.valid() || f.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    });
    // Issue #245: the packs' listing, a pack sound read, the install.
    const auto ready = [](const auto& f) {
        return f.valid() && f.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    };
    if (ready(pack_listing_)) {
        take_pack_listing(pack_listing_.get());
    }
    if (ready(pack_load_)) {
        take_pack_load();
    }
    std::erase_if(dropped_loads_, [&ready](std::future<SavedSoundRead>& f) { return !f.valid() || ready(f); });
    if (ready(install_)) {
        take_install();
    } else if (install_.valid() && progress_ != nullptr) {
        const std::size_t done = progress_->done.load();
        const std::size_t total = progress_->total.load();
        if (total > 0 && done != progress_shown_) {
            progress_shown_ = done;
            const auto t = str(ui::pack_checking_text(done, total, progress_->voices.load()));
            set_line(t, false);
            if (post_message) {
                post_message(t, ui::MessageKind::info);
            }
        }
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
    // Issue #253: the pack tabs on the tab row (MORE when they don't fit).
    if (first_pack_tab_ >= pack_tabs_.size()) {
        first_pack_tab_ = 0;
    }
    const auto tabs = picker_tabs();
    if (picker_.mine()) {
        layout_ = ui::layout_mine(getWidth(), getHeight(), own_.shown().size(), own_.page(),
                                  own_.listing().categories.size(), first_category_, tabs);
    } else if (pack_tab_shown()) {
        // Issue #253: a pack's tab, its rows under its header line.
        layout_ = ui::layout_pack_tab(getWidth(), getHeight(), ui::instrument_row_sizes(pack_rows_), instruments_page_,
                                      tabs);
        instruments_page_ = std::min(instruments_page_, layout_.pages - 1);
    } else if (instruments_shown()) {
        // Issue #245: rows by group; the wide tile once the folder is known to hold no pack
        // (and the pack is out: ADR 0357).
        layout_ = ui::layout_instruments(getWidth(), getHeight(), ui::instrument_row_sizes(rows_),
                                         ui::basic_pack_published && packs_listed_ && packs_.empty(),
                                         instruments_page_, tabs);
        instruments_page_ = std::min(instruments_page_, layout_.pages - 1);
    } else {
        layout_ = ui::layout_sound_picker(getWidth(), getHeight(), picker_.shown().size(), tabs);
    }
    relayout_box(); // issue #199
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
    case Button::import_file: return to_juce(layout_.import_file); // issue #199
    case Button::install_pack: return to_juce(layout_.install_pack); // issue #245
    case Button::get_voices: return to_juce(layout_.get_voices); // issue #394
    case Button::pack_tile: return to_juce(layout_.pack_tile);
    case Button::more_packs: return to_juce(layout_.more_packs); // issue #253
    case Button::tab_line: return to_juce(layout_.tab_line);
    case Button::box_ok: return box_shown() ? to_juce(box_.ok) : juce::Rectangle<int>();
    case Button::box_cancel: return box_shown() ? to_juce(box_.cancel) : juce::Rectangle<int>();
    case Button::box_more: return box_shown() ? to_juce(box_.more) : juce::Rectangle<int>();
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
    // Issue #199: the import's box over the tiles takes the taps on it; UNDO
    // and DONE still act (a question asked is cancelled, a report goes).
    if (box_shown()) {
        const bool asking = import_.stage() == ui::ImportFlow::Stage::asking;
        if (button_bounds(Button::box_ok).contains(p)) {
            if (asking) {
                answer_import(true);
            } else {
                dismiss_report();
            }
            return;
        }
        if (asking && button_bounds(Button::box_cancel).contains(p)) {
            answer_import(false);
            return;
        }
        if (!asking && button_bounds(Button::box_more).contains(p)) {
            more_report();
            return;
        }
        if (!button_bounds(Button::undo).contains(p) && !button_bounds(Button::done).contains(p)) {
            return;
        }
        if (asking) {
            answer_import(false);
        } else {
            dismiss_report();
        }
    }
    if (button_bounds(Button::import_file).contains(p)) {
        if (learning()) {
            learn_->select(action_of(Button::import_file)); // the next MIDI control binds
            repaint();
        } else {
            press_import();
        }
        return;
    }
    // Issue #394: GET VOICES... (the frame opens the list).
    if (button_bounds(Button::get_voices).contains(p)) {
        if (learning()) {
            learn_->select(action_of(Button::get_voices)); // the next MIDI control binds
            repaint();
        } else if (on_get_voices) {
            on_get_voices();
        }
        return;
    }
    // Issue #245: INSTALL PACK..., and the INSTRUMENTS tab learnable as MINE.
    if (button_bounds(Button::install_pack).contains(p)) {
        if (learning()) {
            learn_->select(action_of(Button::install_pack)); // the next MIDI control binds
            repaint();
        } else {
            press_install();
        }
        return;
    }
    if (learning() && tab_bounds(ui::SoundFamily::instruments).contains(p)) {
        learn_->select(instruments_action());
        repaint();
        return;
    }
    // Issue #253: a pack's tab (learnable, by the pack's key), MORE.
    for (std::size_t k = 0; k < pack_tabs_.size(); ++k) {
        if (pack_tab_bounds(k).contains(p)) {
            if (learning()) {
                if (pack_tabs_[k] < packs_.size()) {
                    learn_->select(ui::sound_action_name(
                        {ui::SoundActionKind::sounds_pack, 0, ui::pack_tab_key(packs_[pack_tabs_[k]].info.name)}));
                    repaint();
                }
            } else {
                show_pack_tab(k);
            }
            return;
        }
    }
    if (button_bounds(Button::more_packs).contains(p)) {
        more_pack_tabs();
        return;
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
    if (rows_tab_shown()) {
        // Issue #245: PAGE, the wide tile (INSTALL PACK...), the rows' tiles
        // (issue #253: a pack's tab's too).
        if (button_bounds(Button::page).contains(p)) {
            instruments_page_ = (instruments_page_ + 1) % std::max<std::size_t>(1, layout_.pages);
            relayout();
            repaint();
            return;
        }
        if (button_bounds(Button::pack_tile).contains(p)) {
            if (learning()) {
                learn_->select(action_of(Button::pack_tile));
                repaint();
            } else {
                press_install();
            }
            return;
        }
        for (std::size_t i = 0; i < layout_.tiles.size(); ++i) {
            if (tile_bounds(i).contains(p)) {
                pick_instrument(i);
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
        // Issue #253: a stamped pack's tab without room for its header line:
        // LICENSED TO <name> here, at the right.
        if (const auto r = header_licence_bounds(); !r.isEmpty()) {
            const juce::String licence = tab_licence_text();
            text(g, licence, r, theme::lavender, fit_size(licence, r.getWidth() - 4, 16.0f, 10.0f),
                 juce::Justification::centredRight);
            h = h.withRight(r.getX() - 8);
        }
        const juce::String name = chosen && *chosen < lib.size() ? str(lib[*chosen].name)
                                  : !loaded_name_.empty()         ? str(loaded_name_)
                                  : mine                          ? juce::String("MINE")
                                                                  : juce::String("FACTORY");
        text(g, name, h.removeFromLeft(std::min(h.getWidth(), 300)), theme::lavender, 18.0f);
        if (h.getWidth() >= 340) { // issue #199: IMPORT... took its room at 960
            text(g, "TAP: LOADS AT ONCE   UNDO: AS BEFORE   DONE: KEEP", h, theme::dim(theme::lavender), 12.0f,
                 juce::Justification::centredRight);
        }
    }
    // IMPORT... (issue #199): an SFZ or Decent Sampler instrument; lit while
    // it parses or asks.
    {
        const auto r = button_bounds(Button::import_file);
        if (import_.busy()) {
            g.setColour(theme::lavender);
            g.fillRect(r);
            text(g, "IMPORTING...", r, theme::background, 16.0f, juce::Justification::centred);
        } else {
            g.setColour(theme::lavender);
            g.drawRect(r, 2);
            text(g, "IMPORT...", r, theme::lavender, 18.0f, juce::Justification::centred);
        }
        if (learning()) {
            learn_box(r, action_of(Button::import_file), 12);
        }
    }
    // INSTALL PACK... (issue #245): an instruments pack; lit while it installs.
    if (const auto r = button_bounds(Button::install_pack); !r.isEmpty()) {
        g.setColour(theme::lavender);
        if (installing()) {
            g.fillRect(r);
            const juce::String t =
                progress_ != nullptr && progress_->total.load() > 0
                    ? "INSTALLING " + juce::String(static_cast<int>(progress_->done.load())) + "/" +
                          juce::String(static_cast<int>(progress_->total.load()))
                    : juce::String("INSTALLING...");
            text(g, t, r, theme::background, fit_size(t, r.getWidth() - 8, 16.0f, 11.0f), juce::Justification::centred);
        } else {
            g.drawRect(r, 2);
            text(g, "INSTALL PACK...", r, theme::lavender, fit_size("INSTALL PACK...", r.getWidth() - 8, 18.0f, 11.0f),
                 juce::Justification::centred);
        }
        if (learning()) {
            learn_box(r, action_of(Button::install_pack), 12);
        }
    }
    // GET VOICES... (issue #394): the VOICES packs to download.
    if (const auto r = button_bounds(Button::get_voices); !r.isEmpty()) {
        g.setColour(theme::lavender);
        g.drawRect(r, 2);
        text(g, "GET VOICES...", r, theme::lavender, fit_size("GET VOICES...", r.getWidth() - 8, 18.0f, 11.0f),
             juce::Justification::centred);
        if (learning()) {
            learn_box(r, action_of(Button::get_voices), 12);
        }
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
    // Issue #253: the pack sound loaded, and whether its pack has its own tab.
    const bool chosen_own_tab = chosen_pack_ && *chosen_pack_ < pack_sounds_.size() && pack_sounds_[*chosen_pack_].own_tab;
    // A tab's word, as big as fits (17 px down to 12: the row can be tight with packs).
    const auto tab_word = [&](const juce::String& word, juce::Rectangle<int> r, juce::Colour c) {
        text(g, word, r.reduced(6, 0), c, fit_size(word, r.getWidth() - 12, 17.0f, 12.0f), juce::Justification::centred);
    };
    for (const auto f : ui::sound_families) {
        const auto r = tab_bounds(f);
        const bool shown = !mine && !pack_tab_shown() && f == picker_.family();
        const bool has_chosen = (chosen && *chosen < lib.size() && lib[*chosen].family == f) ||
                                (f == ui::SoundFamily::instruments && chosen_pack_.has_value() &&
                                 !chosen_own_tab); // issue #245
        if (shown) {
            g.setColour(theme::green);
            g.fillRect(r);
        } else {
            g.setColour(has_chosen ? theme::green : theme::dim(theme::green));
            g.drawRect(r, has_chosen ? 2 : 1);
        }
        tab_word(str(ui::sound_family_name(f)), r, shown ? theme::background : theme::green);
        if (f == ui::SoundFamily::instruments && learning()) {
            learn_box(r, instruments_action(), 12); // issue #245
        }
    }
    // Issue #253: the packs' own tabs, then MORE when they don't all fit.
    {
        const auto shown_p = shown_pack();
        for (std::size_t k = 0; k < pack_tabs_.size(); ++k) {
            const auto r = pack_tab_bounds(k);
            const std::size_t p = pack_tabs_[k];
            if (r.isEmpty() || p >= packs_.size()) {
                continue;
            }
            const bool shown = shown_p == p;
            const bool has_chosen = chosen_own_tab && pack_sounds_[*chosen_pack_].pack_index == p;
            if (shown) {
                g.setColour(theme::green);
                g.fillRect(r);
            } else {
                g.setColour(has_chosen ? theme::green : theme::dim(theme::green));
                g.drawRect(r, has_chosen ? 2 : 1);
            }
            tab_word(str(ui::pack_tab_name(packs_[p].info.name)), r, shown ? theme::background : theme::green);
            if (learning()) {
                learn_box(r, ui::sound_action_name({ui::SoundActionKind::sounds_pack, 0,
                                                    ui::pack_tab_key(packs_[p].info.name)}),
                          12);
            }
        }
        if (const auto r = button_bounds(Button::more_packs); !r.isEmpty()) {
            g.setColour(theme::green);
            g.drawRect(r, 2);
            const auto hidden = pack_tabs_.size() - std::min(pack_tabs_.size(), layout_.packs_shown);
            tab_word("MORE +" + juce::String(static_cast<int>(hidden)), r, theme::green);
        }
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
        tab_word("MINE", r, mine ? theme::background : theme::lavender);
        if (learning()) {
            learn_box(r, mine_action(), 12);
        }
    }

    if (mine) {
        paint_mine(g);
    } else if (rows_tab_shown()) {
        paint_instruments(g); // issue #245 (#253: a pack's tab too)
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
    paint_box(g); // issue #199: the import's question or report, over the tiles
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
