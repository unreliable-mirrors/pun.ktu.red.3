// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "FromSetPanel.h"

#include "TextCache.h"
#include "Theme.h"

#include <algorithm>
#include <utility>

namespace pun::app {

namespace {

juce::Rectangle<int> at(const ui::Rect& r)
{
    return {r.x, r.y, r.w, r.h};
}

juce::String str(std::string_view s)
{
    return juce::String(juce::CharPointer_UTF8(s.data()), s.size());
}

juce::File to_file(const std::filesystem::path& p)
{
    const auto u8 = p.u8string();
    return juce::File(juce::String(juce::CharPointer_UTF8(reinterpret_cast<const char*>(u8.c_str()))));
}

void text(juce::Graphics& g, const juce::String& s, juce::Rectangle<int> r, juce::Colour c, float size,
          juce::Justification just = juce::Justification::centredLeft)
{
    g.setFont(theme::font(size));
    text_cache::draw_fitted(g, s, r, just, 1, 0.7f, c);
}

// The label without its kind's word ("SAMPLE 2.5 S" -> "2.5 S"): the tile's
// small line says the kind.
std::string without_kind(const ui::FromSetSound& s)
{
    const auto kind = ui::from_set_kind_text(s.kind);
    if (!kind.empty() && s.label.size() > kind.size() + 1 && s.label.starts_with(kind) && s.label[kind.size()] == ' ') {
        return s.label.substr(kind.size() + 1);
    }
    return s.label;
}

const juce::String play_mark = juce::String(juce::CharPointer_UTF8("\xe2\x96\xb7"));    // ▷
const juce::String playing_mark = juce::String(juce::CharPointer_UTF8("\xe2\x96\xb6")); // ▶

juce::String date_text(const juce::Time& t)
{
    const auto now = juce::Time::getCurrentTime();
    if (t.getYear() == now.getYear() && t.getMonth() == now.getMonth() && t.getDayOfMonth() == now.getDayOfMonth()) {
        return "TODAY " + juce::String(t.getHours()).paddedLeft('0', 2) + ":" +
               juce::String(t.getMinutes()).paddedLeft('0', 2);
    }
    return t.getMonthName(true).toUpperCase() + " " + juce::String(t.getDayOfMonth()).paddedLeft('0', 2);
}

} // namespace

FromSetPanel::FromSetPanel(ui::ViewModel& model) : model_(model)
{
    setOpaque(true);
    setWantsKeyboardFocus(false);
    setMouseClickGrabsKeyboardFocus(false);
    const auto add = [this](TapButton& b, juce::Colour colour) {
        b.set_colour(colour);
        addChildComponent(b);
    };
    stop_.on_tap = [this] { stop_preview(); };
    other_.on_tap = [this] { other_set(); };
    close_.on_tap = [this] { close(); };
    file_.on_tap = [this] {
        if (choose_file) {
            choose_file([safe = juce::Component::SafePointer<FromSetPanel>(this)](std::filesystem::path p) {
                if (safe != nullptr && !p.empty()) {
                    (void)safe->open_set(p);
                }
            });
        }
    };
    add(stop_, theme::green);
    add(other_, theme::green);
    add(close_, theme::green);
    add(file_, theme::green);
    for (std::size_t i = 0; i < keys_.size(); ++i) {
        const auto key = static_cast<ui::FromSetKey>(i);
        keys_[i] = std::make_unique<TapButton>("");
        keys_[i]->on_tap = [this, key] { press(key); };
        add(*keys_[i], theme::green);
    }
    no_.on_tap = [this] { answer(false); };
    yes_.on_tap = [this] { answer(true); };
    add(no_, theme::lavender);
    add(yes_, theme::green);
    yes_.set_selected(true);
    up_.on_tap = [this] { step_row(-1); };
    down_.on_tap = [this] { step_row(1); };
    add(up_, theme::green);
    add(down_, theme::green);
    refresh();
}

FromSetPanel::~FromSetPanel() = default;

void FromSetPanel::set_preview(Preview preview)
{
    preview_ = std::move(preview);
}

void FromSetPanel::attach_preview(engine::Engine& engine)
{
    if (live_preview_ != nullptr) {
        live_preview_->stop();
    }
    live_preview_ = std::make_unique<FromSetPreview>(engine, source_);
    // The seam's source is the panel's own: the preview holds it already.
    Preview p;
    p.sound = [this](const FromSetSource&, std::size_t track, engine::SoundSlot slot) {
        return live_preview_->preview_sound(track, slot) == FromSetPreviewTap::started;
    };
    p.clip = [this](const FromSetSource&, std::size_t track, engine::ClipId clip) {
        return live_preview_->preview_clip(track, clip) == FromSetPreviewTap::started;
    };
    p.stop = [this] { live_preview_->stop(); };
    p.update = [this] { live_preview_->update(); };
    p.playing = [this]() -> std::optional<FromSetPlaying> {
        const auto& item = live_preview_->item();
        if (live_preview_->phase() == FromSetPreviewPhase::off || !item) {
            return std::nullopt;
        }
        FromSetPlaying now;
        now.track = item->track;
        now.clip = item->kind == FromSetPreviewItem::Kind::clip;
        now.slot = item->slot;
        now.id = item->clip;
        now.starting = live_preview_->phase() != FromSetPreviewPhase::playing;
        if (now.clip) {
            // The playhead: beats into the clip over its length.
            if (const auto beat = live_preview_->clip_beat()) {
                for (const auto& t : source_.outline().tracks) {
                    if (t.track != now.track) {
                        continue;
                    }
                    for (const auto& c : t.clips) {
                        if (c.id == now.id && c.beats > 0) {
                            now.position = *beat / static_cast<double>(c.beats);
                        }
                    }
                }
            }
        }
        return now;
    };
    p.reason = [this] { return live_preview_->reason(); };
    set_preview(std::move(p));
}

void FromSetPanel::set_mapping(const engine::Mapping* mapping)
{
    mapping_ = mapping;
    learn_key_.clear();
    repaint();
}

// ---------------------------------------------------------------------------
// Opening and closing

void FromSetPanel::open()
{
    const bool was = open_;
    open_ = true;
    if (!source_.is_open()) {
        show_list();
    }
    update_into();
    refresh();
    repaint();
    if (!was && on_open_changed) {
        on_open_changed(true);
    }
}

void FromSetPanel::show_list()
{
    listed_.clear();
    const auto current = current_set ? current_set() : std::filesystem::path{};
    const auto menu = recent_sets ? recent_sets() : ui::RecentSetMenu{};
    for (const auto& item : menu.items) {
        if (!current.empty() && ui::same_set_path(item.path, current)) {
            continue; // this set
        }
        Listed l;
        l.path = item.path;
        l.name = str(item.label);
        l.missing = item.missing;
        const auto file = to_file(item.path);
        if (l.missing) {
            l.info = "MISSING: MOVED OR DELETED";
        } else {
            FromSetSource peek; // set.json only
            const auto reason = peek.open(item.path);
            l.info = reason.empty() ? str(ui::from_set_summary(peek.outline())) : "CAN'T READ: " + str(reason);
            l.date = date_text(file.getLastModificationTime());
        }
        listed_.push_back(std::move(l));
    }
    set_note(listed_.empty() ? "NO RECENT SETS: FILE... PICKS ONE" : "TAP A SET TO OPEN IT READ-ONLY");
}

bool FromSetPanel::open_set(const std::filesystem::path& path)
{
    stop_preview();
    const auto reason = source_.open(path);
    if (!reason.empty()) {
        if (!open_) {
            open();
        }
        const auto stem = path.stem().u8string();
        set_note("CAN'T OPEN " + str(std::string(reinterpret_cast<const char*>(stem.c_str()), stem.size())) + ": " +
                     str(reason),
                 true);
        refresh();
        return false;
    }
    pick_ = {};
    asking_ = false;
    first_row_ = 0;
    clip_offsets_.assign(source_.outline().tracks.size(), 0);
    if (!open_) {
        open();
    }
    set_note(str(ui::from_set_picked_note(source_.outline(), pick_)));
    refresh();
    repaint();
    return true;
}

void FromSetPanel::other_set()
{
    if (!open_) {
        return;
    }
    stop_preview();
    source_.close();
    pick_ = {};
    asking_ = false;
    show_list();
    refresh();
    repaint();
}

void FromSetPanel::close()
{
    if (!open_) {
        return;
    }
    stop_preview();
    source_.close(); // its samples go (ADR 0471 item 7); what was copied stays
    open_ = false;
    pick_ = {};
    asking_ = false;
    undo_.clear();
    listed_.clear();
    note_.clear();
    refresh();
    if (on_open_changed) {
        on_open_changed(false);
    }
}

bool FromSetPanel::escape()
{
    if (!open_ || learning()) {
        return false;
    }
    if (asking_) {
        answer(false);
        return true;
    }
    close();
    return true;
}

// ---------------------------------------------------------------------------
// Picking and hearing

bool FromSetPanel::plays(const ui::FromSetPick& item) const
{
    if (!playing_ || item.row >= source_.outline().tracks.size()) {
        return false;
    }
    const auto& t = source_.outline().tracks[item.row];
    const auto& p = *playing_;
    if (p.track != t.track) {
        return false;
    }
    switch (item.item) {
    case ui::FromSetItem::sound_a: return !p.clip && p.slot == engine::SoundSlot::a;
    case ui::FromSetItem::sound_b: return !p.clip && p.slot == engine::SoundSlot::b;
    case ui::FromSetItem::clip: return p.clip && item.clip < t.clips.size() && t.clips[item.clip].id == p.id;
    default: return false;
    }
}

void FromSetPanel::tap(const ui::FromSetPick& item)
{
    if (!browsing()) {
        return;
    }
    const auto valid = ui::from_set_valid_pick(source_.outline(), item);
    if (valid.item == ui::FromSetItem::none) {
        return;
    }
    asking_ = false;
    if (valid == pick_ && plays(valid)) {
        stop_preview(); // tap again: stop
    } else {
        pick_ = valid;
        set_note(str(ui::from_set_picked_note(source_.outline(), pick_)));
        keep_in_view(pick_.row);
        if (pick_.item == ui::FromSetItem::clip && pick_.row < clip_offsets_.size()) {
            const auto& t = source_.outline().tracks[pick_.row];
            clip_offsets_[pick_.row] =
                ui::from_set_offset_showing(layout_, t.clips.size(), clip_offsets_[pick_.row], pick_.clip);
        }
        if (ui::from_set_pick_plays(source_.outline(), pick_)) {
            start_preview(pick_);
        }
    }
    refresh();
    repaint();
}

void FromSetPanel::start_preview(const ui::FromSetPick& item)
{
    const auto& t = source_.outline().tracks[item.row];
    const bool clip = item.item == ui::FromSetItem::clip;
    if ((clip && !preview_.clip) || (!clip && !preview_.sound)) {
        return; // no preview: a tap picks
    }
    if (const auto reason = source_.load(t.track); !reason.empty()) {
        set_note("CAN'T HEAR IT: " + str(reason), true);
        return;
    }
    FromSetPlaying p;
    p.track = t.track;
    p.clip = clip;
    bool started = false;
    if (clip) {
        p.id = t.clips[item.clip].id;
        started = preview_.clip(source_, t.track, p.id);
    } else {
        p.slot = item.item == ui::FromSetItem::sound_b ? engine::SoundSlot::b : engine::SoundSlot::a;
        started = preview_.sound(source_, t.track, p.slot);
    }
    if (started && !preview_.playing) {
        playing_ = p;
    } else if (started) {
        playing_ = preview_.playing();
    } else {
        playing_.reset();
        if (const auto why = preview_.reason ? preview_.reason() : std::string{}; !why.empty()) {
            set_note("CAN'T HEAR IT: " + str(why), true); // NO AUDIO DEVICE, NOTHING TO HEAR, ...
        }
    }
}

void FromSetPanel::stop_preview()
{
    if (playing_ && preview_.stop) {
        preview_.stop();
    }
    playing_.reset();
    refresh();
    repaint();
}

void FromSetPanel::keep_in_view(std::size_t row)
{
    first_row_ = ui::from_set_first_showing(first_row_, layout_.rows_shown, source_.outline().tracks.size(), row);
}

void FromSetPanel::step_row(int delta)
{
    if (!browsing()) {
        return;
    }
    const auto rows = source_.outline().tracks.size();
    if (rows == 0) {
        return;
    }
    std::size_t row = first_row_;
    if (pick_.item != ui::FromSetItem::none) {
        const auto r = static_cast<long long>(pick_.row) + delta;
        row = static_cast<std::size_t>(std::clamp<long long>(r, 0, static_cast<long long>(rows) - 1));
    }
    tap({ui::FromSetItem::track, row, 0});
}

// ---------------------------------------------------------------------------
// Copying

juce::String FromSetPanel::this_track_label(std::size_t engine_track) const
{
    if (!this_row) {
        return "T" + str(ui::track_number(engine_track));
    }
    const auto& list = this_row();
    const auto pos = list.position_of(engine_track);
    juce::String s = "T" + str(ui::track_number(pos ? *pos : engine_track));
    if (pos) {
        s << " " << str(list.name(*pos));
    }
    return s;
}

void FromSetPanel::press(ui::FromSetKey key)
{
    if (!browsing()) {
        return;
    }
    if (key == ui::FromSetKey::undo) {
        undo();
        return;
    }
    const auto& o = source_.outline();
    if (pick_.item == ui::FromSetItem::none) {
        set_note("PICK A TRACK, A SOUND, A CHAIN OR A CLIP FIRST", true);
        return;
    }
    if (key == ui::FromSetKey::track_over) {
        if (!ui::from_set_request(key, o, pick_, into_)) {
            set_note(into_.on_row ? "T" + str(into_.selected_number) + " IS EMPTY: COPY TRACK GOES THERE"
                                  : str(ui::from_set_refusal_note(ui::FromSetRefusal::out_of_range, {})),
                     true);
            return;
        }
        asking_ = true;
        set_note(str(ui::from_set_confirm_note(o, pick_, into_)), true);
        refresh();
        return;
    }
    asking_ = false;
    const auto request = ui::from_set_request(key, o, pick_, into_);
    if (!request) {
        const auto refusal = !into_.on_row && key != ui::FromSetKey::track ? ui::FromSetRefusal::out_of_range
                             : key == ui::FromSetKey::track                ? ui::FromSetRefusal::no_free_track
                                                                           : ui::FromSetRefusal::nothing;
        set_note(str(ui::from_set_refusal_note(refusal, {})), true);
        refresh();
        return;
    }
    copy(*request);
}

void FromSetPanel::answer(bool replace)
{
    if (!asking_) {
        return;
    }
    asking_ = false;
    if (!replace) {
        set_note("NOT REPLACED");
        refresh();
        return;
    }
    if (const auto request = ui::from_set_request(ui::FromSetKey::track_over, source_.outline(), pick_, into_)) {
        copy(*request);
    }
    refresh();
}

void FromSetPanel::copy(const ui::FromSetRequest& request)
{
    if (!edit_row) {
        return;
    }
    std::optional<FromSetSource::Copy> done;
    edit_row([&](ui::TrackList& list) { done = source_.copy(model_, list, request); });
    if (!done) {
        return;
    }
    const auto& o = source_.outline();
    std::string source_name;
    if (const auto* t = o.find(request.source_track)) {
        source_name = t->name;
        if (request.part == ui::FromSetPart::clip) {
            for (const auto& c : t->clips) {
                if (c.id == request.clip) {
                    source_name = c.name;
                }
            }
        }
    }
    if (!done->reason.empty()) {
        set_note("CAN'T COPY: " + str(done->reason), true);
        refresh();
        return;
    }
    const auto& r = done->result;
    const auto note =
        ui::from_set_note(request, r, source_name, this_track_label(r.track).toStdString());
    if (r.ok || r.refusal == ui::FromSetRefusal::engine) {
        undo_.push_back({r.undo, note});
    }
    set_note(str(note), !r.ok);
    update_into();
    refresh();
}

void FromSetPanel::undo()
{
    if (undo_.empty()) {
        set_note("NOTHING TO UNDO", true);
        return;
    }
    auto step = std::move(undo_.back());
    undo_.pop_back();
    if (edit_row) {
        edit_row([&](ui::TrackList& list) { (void)ui::undo_from_set(model_, list, step.undo); });
    }
    asking_ = false;
    set_note(str("UNDONE · ") + str(step.what));
    update_into();
    refresh();
}

// ---------------------------------------------------------------------------
// MIDI learn

void FromSetPanel::perform(ui::FromSetCtl ctl, const engine::AppAction& action)
{
    if (!action.pressed || action.continuous) {
        return;
    }
    if (ctl == ui::FromSetCtl::open) {
        open_ ? close() : open();
        return;
    }
    if (!open_) {
        return;
    }
    if (const auto key = ui::from_set_ctl_key(ctl)) {
        press(*key);
        return;
    }
    const std::size_t row = pick_.item != ui::FromSetItem::none ? pick_.row : first_row_;
    const auto pick_in_row = [&](ui::FromSetItem item) { tap({item, row, 0}); };
    switch (ctl) {
    case ui::FromSetCtl::stop: stop_preview(); break;
    case ui::FromSetCtl::other_set: other_set(); break;
    case ui::FromSetCtl::close: close(); break;
    case ui::FromSetCtl::file: file_.on_tap(); break;
    case ui::FromSetCtl::confirm: answer(true); break;
    case ui::FromSetCtl::cancel: answer(false); break;
    case ui::FromSetCtl::row_up: step_row(-1); break;
    case ui::FromSetCtl::row_down: step_row(1); break;
    case ui::FromSetCtl::pick_track: pick_in_row(ui::FromSetItem::track); break;
    case ui::FromSetCtl::pick_sound_a: pick_in_row(ui::FromSetItem::sound_a); break;
    case ui::FromSetCtl::pick_sound_b: pick_in_row(ui::FromSetItem::sound_b); break;
    case ui::FromSetCtl::pick_track_fx: pick_in_row(ui::FromSetItem::track_fx); break;
    case ui::FromSetCtl::pick_midi_fx: pick_in_row(ui::FromSetItem::midi_fx); break;
    case ui::FromSetCtl::pick_clip: {
        // The next clip of the row (the first after another item).
        if (!browsing() || row >= source_.outline().tracks.size()) {
            break;
        }
        const auto n = source_.outline().tracks[row].clips.size();
        if (n == 0) {
            break;
        }
        const std::size_t next = pick_.item == ui::FromSetItem::clip && pick_.row == row ? (pick_.clip + 1) % n : 0;
        tap({ui::FromSetItem::clip, row, next});
        break;
    }
    default: break;
    }
}

// ---------------------------------------------------------------------------
// Each frame

void FromSetPanel::update_into()
{
    ui::FromSetInto in;
    in.selected = model_.state().selected;
    if (this_row) {
        const auto& list = this_row();
        const auto pos = list.position_of(in.selected);
        in.on_row = pos.has_value();
        in.selected_number = ui::track_number(pos ? *pos : in.selected);
        in.selected_name = pos ? list.name(*pos) : std::string{};
        in.free = list.free_track();
        in.free_number = ui::track_number(list.count());
    } else {
        in.selected_number = ui::track_number(in.selected);
    }
    in.empty = in.on_row && ui::from_set_track_empty(model_, in.selected);
    const juce::String key = juce::String(static_cast<int>(in.selected)) + "|" + str(in.selected_number) + "|" +
                             str(in.selected_name) + "|" + (in.on_row ? "r" : "-") + (in.empty ? "e" : "u") + "|" +
                             juce::String(in.free ? static_cast<int>(*in.free) : -1) + "|" + str(in.free_number);
    into_ = std::move(in);
    if (key != into_key_) {
        into_key_ = key;
        if (asking_ && (!into_.on_row || into_.empty)) {
            asking_ = false; // another track picked up top meanwhile
            set_note(str(ui::from_set_picked_note(source_.outline(), pick_)));
        }
        refresh();
        repaint();
    }
}

void FromSetPanel::tick()
{
    // Learn mode: a tap picks a part; the buttons let the mouse through.
    {
        juce::String key = "off";
        if (learning()) {
            key = "on|" + str(learn_->marked()) + "|" +
                  juce::String(mapping_ != nullptr ? static_cast<int>(mapping_->bindings.size()) : 0);
        }
        if (key != learn_key_) {
            learn_key_ = key;
            for (auto* c : getChildren()) {
                c->setInterceptsMouseClicks(!learning(), !learning());
            }
            repaint();
        }
    }
    if (!open_) {
        return;
    }
    update_into();
    if (preview_.update) {
        preview_.update();
    }
    if (preview_.playing) {
        auto now = preview_.playing();
        if (now != playing_) {
            if (playing_ && !now && preview_.reason) {
                // Its render failed, or the device went: say why (a sound
                // played to its end leaves no reason).
                if (const auto why = preview_.reason(); !why.empty()) {
                    set_note("CAN'T HEAR IT: " + str(why), true);
                }
            }
            playing_ = std::move(now);
            refresh();
            repaint();
        }
    }
}

void FromSetPanel::set_note(const juce::String& t, bool warn)
{
    if (t != note_ || warn != note_warn_) {
        note_ = t;
        note_warn_ = warn;
        repaint();
    }
}

void FromSetPanel::refresh()
{
    const bool browse = browsing();
    const bool list = open_ && !browse;
    stop_.setVisible(browse);
    other_.setVisible(browse);
    close_.setVisible(open_);
    file_.setVisible(list);
    stop_.set_dim(!playing_);
    const auto& o = source_.outline();
    for (std::size_t i = 0; i < keys_.size(); ++i) {
        const auto key = static_cast<ui::FromSetKey>(i);
        const auto look = ui::from_set_key_look(key, o, pick_, into_, !undo_.empty());
        auto& b = *keys_[i];
        b.set_text(str(look.text));
        b.set_detail(str(look.detail));
        b.set_dim(!look.enabled);
        b.set_selected(look.lit);
        b.setVisible(browse && !(asking_ && key == ui::FromSetKey::track_over));
    }
    no_.setVisible(browse && asking_);
    yes_.setVisible(browse && asking_);
    const auto rows = o.tracks.size();
    up_.setVisible(browse);
    down_.setVisible(browse);
    up_.set_dim(rows == 0 || (pick_.item != ui::FromSetItem::none ? pick_.row == 0 : first_row_ == 0));
    down_.set_dim(rows == 0 || (pick_.item != ui::FromSetItem::none && pick_.row + 1 >= rows));
}

void FromSetPanel::resized()
{
    layout_ = ui::layout_from_set_panel(getWidth(), getHeight());
    stop_.setBounds(at(layout_.stop));
    other_.setBounds(at(layout_.other_set));
    close_.setBounds(at(layout_.close));
    file_.setBounds(at(layout_.file));
    for (std::size_t i = 0; i < keys_.size(); ++i) {
        keys_[i]->setBounds(at(layout_.keys[i]));
    }
    no_.setBounds(at(layout_.confirm_no));
    yes_.setBounds(at(layout_.confirm_yes));
    up_.setBounds(at(layout_.up));
    down_.setBounds(at(layout_.down));
    if (browsing() && pick_.item != ui::FromSetItem::none) {
        keep_in_view(pick_.row);
    } else if (browsing()) {
        first_row_ = ui::from_set_first_showing(first_row_, layout_.rows_shown, source_.outline().tracks.size(),
                                                first_row_);
    }
}

// ---------------------------------------------------------------------------
// Where things are

juce::Rectangle<int> FromSetPanel::item_bounds(const ui::FromSetPick& item) const
{
    if (!browsing() || item.row < first_row_ || item.row >= source_.outline().tracks.size()) {
        return {};
    }
    const auto shown = item.row - first_row_;
    switch (item.item) {
    case ui::FromSetItem::none: return {};
    case ui::FromSetItem::track: return at(ui::from_set_cell(layout_, shown, ui::FromSetColumn::track));
    case ui::FromSetItem::sound_a: return at(ui::from_set_cell(layout_, shown, ui::FromSetColumn::sound_a));
    case ui::FromSetItem::sound_b: return at(ui::from_set_cell(layout_, shown, ui::FromSetColumn::sound_b));
    case ui::FromSetItem::track_fx: return at(ui::from_set_cell(layout_, shown, ui::FromSetColumn::track_fx));
    case ui::FromSetItem::midi_fx: return at(ui::from_set_cell(layout_, shown, ui::FromSetColumn::midi_fx));
    case ui::FromSetItem::clip: {
        const auto tiles = ui::from_set_clip_tiles(layout_, shown, source_.outline().tracks[item.row].clips.size(),
                                                   clip_offset(item.row));
        if (item.clip < tiles.first || item.clip >= tiles.first + tiles.count) {
            return {};
        }
        return at(tiles.tiles[item.clip - tiles.first]);
    }
    }
    return {};
}

juce::Rectangle<int> FromSetPanel::more_bounds(std::size_t r) const
{
    if (!browsing() || r < first_row_ || r >= source_.outline().tracks.size()) {
        return {};
    }
    return at(ui::from_set_clip_tiles(layout_, r - first_row_, source_.outline().tracks[r].clips.size(), clip_offset(r))
                  .more);
}

juce::Rectangle<int> FromSetPanel::listed_bounds(std::size_t index) const
{
    return open_ && !browsing() && index < listed_.size() ? at(ui::from_set_list_row(layout_, index))
                                                          : juce::Rectangle<int>();
}

std::size_t FromSetPanel::clip_offset(std::size_t r) const
{
    return r < clip_offsets_.size() ? clip_offsets_[r] : 0;
}

void FromSetPanel::mouseDown(const juce::MouseEvent& e)
{
    if (learning()) {
        if (const auto c = ui::from_set_ctl_at(layout_, browsing(), e.x, e.y)) {
            learn_->select(ui::from_set_action_name(*c));
        }
        return;
    }
    if (!open_) {
        return;
    }
    const auto p = e.getPosition();
    if (!browsing()) {
        for (std::size_t i = 0; i < listed_.size(); ++i) {
            if (listed_bounds(i).contains(p) && !listed_[i].missing) {
                (void)open_set(listed_[i].path);
                return;
            }
        }
        return;
    }
    const auto& o = source_.outline();
    for (std::size_t s = 0; s < layout_.rows_shown && first_row_ + s < o.tracks.size(); ++s) {
        const auto r = first_row_ + s;
        if (more_bounds(r).contains(p)) {
            clip_offsets_[r] = ui::from_set_next_clip_offset(layout_, o.tracks[r].clips.size(), clip_offsets_[r]);
            repaint();
            return;
        }
        for (const auto item : {ui::FromSetItem::track, ui::FromSetItem::sound_a, ui::FromSetItem::sound_b,
                                ui::FromSetItem::track_fx, ui::FromSetItem::midi_fx}) {
            if (item_bounds({item, r, 0}).contains(p)) {
                tap({item, r, 0});
                return;
            }
        }
        for (std::size_t c = 0; c < o.tracks[r].clips.size(); ++c) {
            if (item_bounds({ui::FromSetItem::clip, r, c}).contains(p)) {
                tap({ui::FromSetItem::clip, r, c});
                return;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Painting

void FromSetPanel::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    theme::draw_frame(g, getLocalBounds(), theme::green);
    if (!open_) {
        return;
    }
    paint_header(g);
    if (browsing()) {
        paint_grid(g);
    } else {
        paint_list(g);
    }
    // The line over the keys.
    const auto note_area = browsing() ? at(layout_.note)
                                      : juce::Rectangle<int>::leftTopRightBottom(layout_.into.x, layout_.note.y,
                                                                                 layout_.note.right(), layout_.note.bottom());
    text(g, note_, note_area, note_warn_ ? theme::alarm : theme::green, 13.0f);
}

void FromSetPanel::paint_header(juce::Graphics& g) const
{
    text(g, "FROM SET", at(layout_.title), theme::green, 20.0f);
    auto h = at(layout_.name);
    g.setColour(theme::lavender);
    g.fillRect(h.removeFromLeft(4).withSizeKeepingCentre(4, 22));
    h.removeFromLeft(12);
    if (!browsing()) {
        text(g, "PICK A SET TO COPY FROM. THIS SET KEEPS PLAYING", h, theme::lavender, 15.0f);
        return;
    }
    const auto& o = source_.outline();
    const auto name = str(o.name);
    const int name_w = std::min(h.getWidth() / 3, static_cast<int>(text_cache::width(theme::font(18.0f), name)) + 8);
    text(g, name, h.removeFromLeft(name_w), theme::lavender, 18.0f);
    h.removeFromLeft(10);
    if (h.getWidth() > 110) {
        const auto tag = h.removeFromLeft(96).withSizeKeepingCentre(96, 20);
        g.setColour(theme::lavender);
        theme::dashed_frame(g, tag.toFloat(), 2.0f, 2.0f);
        text(g, "READ ONLY", tag, theme::lavender, 10.0f, juce::Justification::centred);
        h.removeFromLeft(12);
    }
    juce::String status;
    if (playing_) {
        status = playing_mark + " ";
        for (std::size_t r = 0; r < o.tracks.size(); ++r) {
            if (o.tracks[r].track != playing_->track) {
                continue;
            }
            ui::FromSetPick p{playing_->clip ? ui::FromSetItem::clip
                                             : playing_->slot == engine::SoundSlot::b ? ui::FromSetItem::sound_b
                                                                                      : ui::FromSetItem::sound_a,
                              r, 0};
            for (std::size_t c = 0; c < o.tracks[r].clips.size(); ++c) {
                if (o.tracks[r].clips[c].id == playing_->id) {
                    p.clip = c;
                }
            }
            status << (playing_->starting ? "STARTING " : playing_->clip ? "LOOPING " : "PLAYING ")
                   << str(ui::from_set_pick_text(o, p));
        }
    } else {
        status = str(ui::from_set_summary(o));
    }
    const auto ink = !playing_ ? theme::lavender : playing_->starting ? theme::dim(theme::green) : theme::green;
    text(g, status, h, ink, 13.0f);
}

void FromSetPanel::paint_list(juce::Graphics& g) const
{
    text(g, "RECENT SETS", at(layout_.list_head), theme::green, 13.0f);
    if (current_set) {
        if (const auto cur = current_set(); !cur.empty()) {
            const auto stem = cur.stem().u8string();
            text(g, "THIS SET (" + str(std::string(reinterpret_cast<const char*>(stem.c_str()), stem.size())) + ") IS NOT LISTED",
                 at(layout_.list_head), theme::dim(theme::green), 11.0f, juce::Justification::centredRight);
        }
    }
    for (std::size_t i = 0; i < listed_.size(); ++i) {
        const auto r = listed_bounds(i);
        if (r.isEmpty()) {
            break;
        }
        const auto& l = listed_[i];
        const auto c = l.missing ? theme::dim(theme::green) : theme::green;
        g.setColour(c);
        if (l.missing) {
            theme::dashed_frame(g, r.toFloat(), 4.0f, 4.0f);
        } else {
            g.drawRect(r, 1);
        }
        auto in = r.reduced(14, 0);
        text(g, l.name, in.removeFromLeft(in.getWidth() * 2 / 5), l.missing ? theme::dim(theme::lavender) : theme::lavender,
             18.0f);
        text(g, l.date, in.removeFromRight(std::min(in.getWidth() / 3, 140)), c, 13.0f,
             juce::Justification::centredRight);
        text(g, l.info, in, c, 13.0f);
    }
}

void FromSetPanel::paint_grid(juce::Graphics& g) const
{
    const auto& o = source_.outline();
    static const std::array<const char*, ui::from_set_column_count> heads{
        "Track", "Sound A", "Sound B", "Track FX", "MIDI FX", "Clips"};
    for (std::size_t c = 0; c < heads.size(); ++c) {
        juce::String h = heads[c];
        if (c + 1 == heads.size() && preview_.clip) {
            h << str(" · tap to hear");
        }
        text(g, h, at(layout_.heads[c]), theme::green, 14.0f);
    }
    if (o.tracks.empty()) {
        text(g, "NO TRACKS IN THIS SET", at(ui::from_set_cell(layout_, 0, ui::FromSetColumn::track)).withWidth(layout_.width / 2),
             theme::lavender, 18.0f);
    }
    for (std::size_t s = 0; s < layout_.rows_shown && first_row_ + s < o.tracks.size(); ++s) {
        paint_row(g, first_row_ + s, s);
    }
    // INTO: the selected track, as the row shows it.
    {
        text(g, "Tap a track up top", at(layout_.into_label), theme::green, 13.0f);
        const auto r = at(layout_.into);
        juce::Colour c = theme::green;
        if (this_row) {
            if (const auto pos = this_row().position_of(into_.selected)) {
                c = theme::track_colour(this_row().colour_at(*pos));
            }
        }
        g.setColour(c);
        g.drawRect(r, 2);
        g.fillRect(r.reduced(6, 8).removeFromLeft(4));
        text(g, "INTO " + str(into_.selected_number) + " " + str(into_.selected_name), r.reduced(16, 2), c, 16.0f);
        text(g, str(ui::from_set_range_text(first_row_, layout_.rows_shown, o.tracks.size())), at(layout_.range),
             theme::green, 12.0f, juce::Justification::centredRight);
    }
}

void FromSetPanel::paint_row(juce::Graphics& g, std::size_t r, std::size_t shown) const
{
    const auto& t = source_.outline().tracks[r];
    const auto colour = theme::track_colour(t.colour);
    const bool tall = layout_.row_h >= ui::from_set_panel::row_tall;
    const float big = tall ? 18.0f : 15.0f;
    const auto picked = [&](ui::FromSetItem item, std::size_t clip = 0) {
        return pick_.item == item && pick_.row == r && (item != ui::FromSetItem::clip || pick_.clip == clip);
    };
    const auto pick_frame = [&](juce::Rectangle<int> cell) {
        g.setColour(theme::lavender);
        g.drawRect(cell, 3);
    };

    // The track.
    {
        const auto cell = at(ui::from_set_cell(layout_, shown, ui::FromSetColumn::track));
        const bool lit = picked(ui::FromSetItem::track);
        g.setColour(colour);
        if (lit) {
            g.fillRect(cell);
        } else {
            g.drawRect(cell, 1);
        }
        g.setColour(lit ? theme::background : colour);
        g.fillRect(cell.reduced(6, 8).removeFromLeft(4));
        text(g, str(ui::track_number(t.number > 0 ? t.number - 1 : 0)) + " " + str(t.name), cell.reduced(16, 2),
             lit ? theme::background : colour, tall ? 20.0f : 17.0f);
        if (lit) {
            pick_frame(cell);
        }
    }
    // A tile: its small line, its big one; dashed and dim when empty.
    const auto tile = [&](ui::FromSetColumn column, ui::FromSetItem item, const juce::String& small,
                          const juce::String& label, const juce::String& empty, bool hearable) {
        const auto cell = at(ui::from_set_cell(layout_, shown, column));
        if (label.isEmpty()) {
            g.setColour(theme::dim(theme::green));
            theme::dashed_frame(g, cell.toFloat(), 3.0f, 3.0f);
            text(g, empty, cell, theme::dim(theme::green), 11.0f, juce::Justification::centred);
            return;
        }
        const ui::FromSetPick p{item, r, 0};
        const bool sounding = plays(p);
        const bool lit = sounding && !playing_->starting; // solid once it plays
        if (lit) {
            g.setColour(colour);
            g.fillRect(cell);
        } else {
            g.setColour(theme::green);
            g.drawRect(cell, 1);
        }
        const auto ink = lit ? theme::background : theme::green;
        auto in = cell.reduced(6, 3);
        auto top = in.removeFromTop(tall ? 16 : 14);
        if (hearable && (preview_.sound || sounding)) {
            text(g, sounding ? playing_mark : play_mark, top.removeFromRight(14),
                 lit || !sounding ? ink : theme::dim(ink), 11.0f, juce::Justification::centredRight);
        }
        text(g, small, top, lit ? ink : theme::dim(theme::green), 11.0f);
        text(g, label, in, ink, big);
        if (picked(item)) {
            pick_frame(cell);
        }
    };
    for (std::size_t slot = 0; slot < 2; ++slot) {
        const auto& s = t.sounds[slot];
        const bool there = s.kind != ui::FromSetSoundKind::none;
        tile(slot == 0 ? ui::FromSetColumn::sound_a : ui::FromSetColumn::sound_b,
             slot == 0 ? ui::FromSetItem::sound_a : ui::FromSetItem::sound_b, str(ui::from_set_kind_text(s.kind)),
             there ? str(without_kind(s)) : juce::String(), slot == 0 ? "NO A" : "NO B", true);
    }
    tile(ui::FromSetColumn::track_fx, ui::FromSetItem::track_fx, str(ui::from_set_chain_count(t.track_fx.size())),
         str(ui::from_set_chain_names(t.track_fx)), "NO TRACK FX", false);
    tile(ui::FromSetColumn::midi_fx, ui::FromSetItem::midi_fx, str(ui::from_set_chain_count(t.midi_fx.size())),
         str(ui::from_set_chain_names(t.midi_fx)), "NO MIDI FX", false);

    // The clips, and "+N".
    const auto tiles = ui::from_set_clip_tiles(layout_, shown, t.clips.size(), clip_offset(r));
    if (t.clips.empty()) {
        const auto cell = at(ui::from_set_cell(layout_, shown, ui::FromSetColumn::clips));
        text(g, "NO CLIPS IN ITS SCENES", cell.reduced(6, 0), theme::dim(theme::green), 11.0f);
    }
    for (std::size_t i = 0; i < tiles.count; ++i) {
        const auto c = tiles.first + i;
        paint_clip(g, t.clips[c], at(tiles.tiles[i]), colour, picked(ui::FromSetItem::clip, c),
                   plays({ui::FromSetItem::clip, r, c}) && !playing_->starting); // solid once it plays
    }
    if (tiles.hidden > 0) {
        const auto m = at(tiles.more);
        g.setColour(colour);
        g.drawRect(m, 1);
        text(g, "+" + juce::String(static_cast<int>(tiles.hidden)), m, colour, 15.0f, juce::Justification::centred);
    }
}

void FromSetPanel::paint_clip(juce::Graphics& g, const ui::FromSetClip& clip, juce::Rectangle<int> r,
                              juce::Colour colour, bool picked, bool sounding) const
{
    g.setColour(colour);
    if (sounding) {
        g.fillRect(r);
    } else {
        g.drawRect(r, 1);
    }
    const auto ink = sounding ? theme::background : colour;
    auto in = r.reduced(4, 2);
    auto top = in.removeFromTop(14);
    text(g, str(ui::from_set_bars_text(clip.bars)), top.removeFromRight(56), ink, 10.0f,
         juce::Justification::centredRight);
    text(g, str(clip.name), top, ink, 11.0f);
    // The notes, as a small roll.
    in = in.reduced(0, 3);
    if (!clip.notes.empty() && in.getHeight() > 4) {
        int lo = 127;
        int hi = 0;
        for (const auto& n : clip.notes) {
            lo = std::min(lo, static_cast<int>(n.pitch));
            hi = std::max(hi, static_cast<int>(n.pitch));
        }
        const int span = std::max(1, hi - lo);
        const double len = static_cast<double>(std::max<std::uint32_t>(1, clip.beats)) * engine::ticks_per_beat;
        g.setColour(ink);
        for (const auto& n : clip.notes) {
            const int x = in.getX() + static_cast<int>(static_cast<double>(n.start) / len * in.getWidth());
            const int w = std::max(2, static_cast<int>(static_cast<double>(n.length) / len * in.getWidth()));
            const int y = in.getBottom() - 2 - (static_cast<int>(n.pitch) - lo) * (in.getHeight() - 2) / span;
            g.fillRect(x, y, std::min(w, in.getRight() - x), 2);
        }
    }
    if (sounding && playing_) {
        g.setColour(theme::lavender);
        const int x = r.getX() + static_cast<int>(std::clamp(playing_->position, 0.0, 1.0) * (r.getWidth() - 2));
        g.fillRect(x, r.getY(), 2, r.getHeight());
    }
    if (picked) {
        g.setColour(theme::lavender);
        g.drawRect(r, 3);
    }
}

void FromSetPanel::paintOverChildren(juce::Graphics& g)
{
    if (!learning() || !open_) {
        return;
    }
    for (std::size_t i = 0; i < ui::from_set_ctl_count; ++i) {
        const auto c = static_cast<ui::FromSetCtl>(i);
        if (c == ui::FromSetCtl::confirm || c == ui::FromSetCtl::cancel) {
            continue; // in TRACK OVER's place, while it asks
        }
        const auto r = at(ui::from_set_ctl_rect(layout_, browsing(), c));
        if (r.isEmpty()) {
            continue;
        }
        const std::string name(ui::from_set_action_name(c));
        g.setColour(learn_->marked() == name ? theme::lavender : theme::dim(theme::lavender));
        g.drawRect(r, learn_->marked() == name ? 3 : 1);
        const auto tag = mapping_ != nullptr ? ui::learned_tag(*mapping_, name) : std::nullopt;
        const juce::String label = tag ? str(*tag) : juce::String("+ LEARN");
        const int w = std::min(r.getWidth() - 4, 7 * label.length() + 6);
        const juce::Rectangle<int> box(r.getRight() - w - 2, r.getBottom() - 15, w, 13);
        if (tag) {
            g.setColour(theme::lavender);
            g.fillRect(box);
            text(g, label, box, theme::background, 10.0f, juce::Justification::centred);
        } else {
            theme::unlearned_tag(g, box, label);
        }
    }
}

} // namespace pun::app
