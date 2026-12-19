// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "KeymapEditor.h"

#include "FilePicker.h"
#include "TextCache.h"
#include "Theme.h"

#include <pun/engine/trim_snap.hpp>
#include <pun/platform/app_folders.hpp>
#include <pun/ui/note_name.hpp>
#include <pun/ui/set_session.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>

namespace pun::app {

namespace {

using ui::CtlKind;
using ui::KeymapCtl;
namespace km = ui::keymap_edit;

juce::String str(const std::string& s)
{
    return juce::String(juce::CharPointer_UTF8(s.data()), s.size());
}

juce::String str(std::string_view s)
{
    return juce::String(juce::CharPointer_UTF8(s.data()), s.size());
}

juce::Rectangle<int> to_juce(const ui::Rect& r)
{
    return {r.x, r.y, r.w, r.h};
}

std::size_t idx(KeymapCtl c) noexcept
{
    return static_cast<std::size_t>(c);
}

void text(juce::Graphics& g, const juce::String& s, juce::Rectangle<int> r, juce::Colour c, float size,
          juce::Justification just = juce::Justification::centredLeft)
{
    g.setFont(theme::font(size));
    text_cache::draw(g, s, r, just, true, c);
}

float display_scale(const juce::Component& c)
{
    if (const auto* d = juce::Desktop::getInstance().getDisplays().getDisplayForRect(c.getScreenBounds())) {
        return static_cast<float>(d->scale);
    }
    return 1.0f;
}

const juce::Colour g40 = theme::dim(theme::green);
const juce::Colour g22 = theme::green.withAlpha(0.22f);
const juce::Colour g10 = theme::green.withAlpha(0.12f);

bool parent_labels(CtlKind k) noexcept
{
    return k == CtlKind::tap || k == CtlKind::on;
}

// The learn tag at a control's bottom right, and the 3 px frame of the one
// waiting for a MIDI control (as SHAPE's controls').
void learn_box(juce::Graphics& g, juce::Rectangle<int> r, const juce::String& tag, bool target)
{
    if (target) {
        g.setColour(theme::lavender);
        g.drawRect(r, 3);
    }
    const juce::String label = tag.isNotEmpty() ? tag : juce::String("+ LEARN");
    const int w = std::min(r.getWidth() - 4, 7 * label.length() + 6);
    const juce::Rectangle<int> box(r.getRight() - w - 2, r.getBottom() - 15, w, 13);
    g.setFont(theme::font(10.0f));
    if (tag.isNotEmpty()) {
        g.setColour(theme::lavender);
        g.fillRect(box);
    } else {
        g.setColour(theme::background);
        g.fillRect(box);
        g.setColour(theme::lavender);
        g.drawRect(box, 1);
    }
    text_cache::draw(g, label, box, juce::Justification::centred, false,
                     tag.isNotEmpty() ? theme::background : theme::lavender);
}

// Diagonal lines (135°) over r, clipped to it, in lavender: an overlap.
void hatch(juce::Graphics& g, juce::Rectangle<float> r)
{
    g.saveState();
    g.reduceClipRegion(r.toNearestIntEdges());
    g.setColour(theme::lavender.withAlpha(0.85f));
    for (float d = -r.getHeight(); d < r.getWidth(); d += 7.0f) {
        g.drawLine(r.getX() + d, r.getBottom(), r.getX() + d + r.getHeight(), r.getY(), 1.5f);
    }
    g.restoreState();
    g.setColour(theme::lavender);
    g.drawRect(r, 1.0f);
}

bool is_black(int key) noexcept
{
    const int pc = ((key % 12) + 12) % 12;
    return pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10;
}

// A VARISPEED tile's small V (issue #262): at its top right beside the root's
// name, or alone on a tile too narrow for the name. `cached`: through the
// text cache (drawn over the map), else plain (into the map's image).
void varispeed_mark(juce::Graphics& g, juce::Rectangle<float> box, juce::Colour ink, bool cached)
{
    if (box.getHeight() < 18.0f || box.getWidth() < 10.0f || (box.getWidth() >= 24.0f && box.getWidth() < 36.0f)) {
        return; // too small, or no room beside the root's name
    }
    const juce::Rectangle<float> r(box.getX() + 2.0f, box.getY() + 2.0f, box.getWidth() - 5.0f, 14.0f);
    const auto just = box.getWidth() >= 36.0f ? juce::Justification::centredRight : juce::Justification::centredLeft;
    g.setFont(theme::font(11.0f));
    if (cached) {
        text_cache::draw(g, "V", r, just, false, ink);
    } else {
        g.setColour(ink);
        g.drawText("V", r, just, false);
    }
}

const juce::String left_arrow =juce::String(juce::CharPointer_UTF8("\xe2\x97\x80"));  // ◀
const juce::String right_arrow = juce::String(juce::CharPointer_UTF8("\xe2\x96\xb6")); // ▶

} // namespace

KeymapEditorComponent::KeymapEditorComponent(ui::ViewModel& model)
    : model_(model), shared_(std::make_unique<ShapeControls>(model))
{
    setOpaque(true);
    setWantsKeyboardFocus(false);
    setMouseClickGrabsKeyboardFocus(false);
    for (std::size_t i = 0; i < ui::keymap_ctl_count; ++i) {
        const auto c = static_cast<KeymapCtl>(i);
        const auto& spec = ui::keymap_ctl_spec(c);
        std::unique_ptr<Control> control;
        switch (spec.kind) {
        case CtlKind::tile: {
            auto tile = std::make_unique<TileKnob>(str(spec.label), ui::keymap_value_spec(c), 0.0f);
            tile->on_change = [this, c](float v) { value_changed(c, v); };
            tile->set_format([this, c](float v) {
                return zone_only(c) ? str(ui::zone_only_text) : str(ui::keymap_value_text(c, v));
            });
            tile->set_knob_action(ui::keymap_action_name(c)); // a free knob turns it (0151)
            control = std::move(tile);
            break;
        }
        case CtlKind::choice: {
            juce::StringArray choices;
            for (const auto& s : ui::keymap_ctl_choices(c)) {
                choices.add(str(s));
            }
            auto choice = std::make_unique<ChoiceTile>(str(spec.label), choices);
            choice->on_change = [this, c](int index) { choice_changed(c, index); };
            control = std::move(choice);
            break;
        }
        case CtlKind::on: {
            auto on = std::make_unique<OnSquare>(false);
            on->on_change = [this, c](bool v) { on_changed(c, v); };
            control = std::move(on);
            break;
        }
        default: {
            auto tap = std::make_unique<TapButton>("");
            tap->on_tap = [this, c] { tapped(c); };
            control = std::move(tap);
            break;
        }
        }
        control->set_colour(theme::green);
        addChildComponent(*control);
        controls_[i] = std::move(control);
    }
    // The shared row: SHAPE's controls on the same zone (its keymap view).
    shared_->on_edit = [this](const engine::SamplerZone& zone, const ui::UndoTag& tag) {
        auto z = zone;
        z.keymap = zone_.keymap; // a field edited since its last update stays
        z.b.keymap = zone_.b.keymap;
        zone_ = z;
        stage(z, tag); // issue #457: a step named as SHAPE names it ("CUTOFF 01")
    };
    shared_->post_message = [this](const juce::String& t, ui::MessageKind kind) {
        if (post_message) {
            post_message(t, kind);
        }
    };
    addChildComponent(*shared_);
    // The drop's question (issue #202): REPLACE / ADD AS RR / CANCEL.
    const std::array<const char*, 3> words{"REPLACE", "ADD AS RR", "CANCEL"};
    for (std::size_t i = 0; i < drop_buttons_.size(); ++i) {
        auto b = std::make_unique<TapButton>(words[i]);
        b->set_colour(i == 2 ? theme::green : theme::lavender);
        b->on_tap = [this, i] { answer_drop(static_cast<DropAnswer>(i)); };
        addChildComponent(*b);
        drop_buttons_[i] = std::move(b);
    }
}

KeymapEditorComponent::~KeymapEditorComponent() = default;

Control* KeymapEditorComponent::control(KeymapCtl ctl) const noexcept
{
    return idx(ctl) < controls_.size() ? controls_[idx(ctl)].get() : nullptr;
}

void KeymapEditorComponent::set_learn(ui::LearnSession* learn) noexcept
{
    learn_ = learn;
    shared_->set_learn(learn);
}

void KeymapEditorComponent::set_mapping(const engine::Mapping* mapping)
{
    mapping_ = mapping;
    shared_->set_mapping(mapping);
    learn_key_ = "?";
}

void KeymapEditorComponent::set_track_label(const juce::String& name)
{
    if (name != name_) {
        name_ = name;
        header_key_.clear();
    }
}

// ---------------------------------------------------------------------------
// Opening, the zones, publishing

bool KeymapEditorComponent::open(std::size_t track, engine::SoundSlot slot)
{
    const auto& shape = model_.shape();
    std::optional<engine::SamplerZone> zone;
    if (shape.track == track && shape.has_zone) {
        zone = shape.zone;
    } else {
        zone = model_.track_zone(track);
    }
    if (!zone || ui::edited_keymap(*zone, slot) == nullptr) {
        return false;
    }
    const bool was_open = open_;
    open_ = true;
    track_ = track;
    slot_ = slot;
    selected_ = 0;
    set_root_ = false;
    follow_note_.reset();
    notes_.clear();
    serial_ = shape.track == track ? shape.serial : ~0ull;
    keymap_ = nullptr;
    // A new session: nothing armed.
    pick_ = ui::KeymapPick::zone;
    add_armed_ = false;
    del_armed_ = false;
    drag_.reset();
    knob_.reset();
    drop_.reset();
    place_drop_buttons();
    last_key_ = -1;
    load_zone(*zone);
    view_ = ui::initial_key_view(zones_, layout_.compact, selected_);
    setVisible(true);
    toFront(false);
    if (!was_open && on_open_changed) {
        on_open_changed(true); // the frame lays out: the bottom row folds
    }
    apply_layout();
    sync_controls(true);
    repaint();
    return true;
}

void KeymapEditorComponent::close()
{
    if (!open_) {
        return;
    }
    publish_pending();
    if (strip_key_ >= 0) {
        play_key(strip_key_, 0, false);
        strip_key_ = -1;
    }
    for (const auto& n : notes_) {
        if (!n.on) {
            play_key(n.key, 0, false); // a note AUDITION or PLAY RANGE left on
        }
    }
    notes_.clear();
    open_ = false;
    set_root_ = false;
    drag_.reset();
    knob_.reset();
    drop_.reset();
    place_drop_buttons();
    add_armed_ = false;
    del_armed_ = false;
    setVisible(false);
    if (on_open_changed) {
        on_open_changed(false);
    }
}

void KeymapEditorComponent::load_zone(const engine::SamplerZone& zone)
{
    zone_ = zone;
    const auto* k = ui::edited_keymap(zone, slot_);
    if (k == keymap_) {
        return;
    }
    keymap_ = k;
    if (k == nullptr) {
        zones_.clear();
    } else {
        zones_.assign(k->zones().begin(), k->zones().end());
    }
    // Another keymap (opened, A / B, or changed elsewhere: an undo, a load):
    // a knob turned or an edge dragged starts again from it.
    knob_.reset();
    drag_.reset();
    selected_ = zones_.empty() ? 0 : std::min(selected_, zones_.size() - 1);
    rebuild_map();
}

void KeymapEditorComponent::rebuild_map()
{
    auto tiles = ui::map_tiles(zones_);
    // While an edge is dragged the axis stays as it was (BANDS would move
    // under the pointer); it follows the zones once it lands.
    auto scale = drag_ && drag_->edge ? scale_ : ui::vel_scale(zones_, axis_);
    if (tiles != tiles_ || scale.edges != scale_.edges || scale.axis != scale_.axis) {
        tiles_ = std::move(tiles);
        overlaps_ = ui::map_overlaps(tiles_);
        scale_ = std::move(scale);
        ++tiles_rev_; // the map's image is drawn again
        shown_selected_.reset();
        shown_lit_.clear();
        repaint(to_juce(layout_.map).getUnion(to_juce(layout_.gutter)).getUnion(to_juce(layout_.overview)));
    }
    missing_ = ui::missing_count(zones_);
    if (sounding_.size() != zones_.size()) {
        sounding_.assign(zones_.size(), false);
    }
    header_key_.clear();
    readout_key_.clear();
    strip_key_look_.clear();
}

void KeymapEditorComponent::apply_zones(std::vector<engine::KeymapZone> zones)
{
    edit_zones(std::move(zones), {ui::sound_undo_label("KEYMAP", track_, slot_), 0});
}

ui::UndoTag KeymapEditorComponent::tag_of(KeymapCtl ctl, std::uint64_t gesture) const
{
    return ui::keymap_undo_tag(ctl, track_, slot_, gesture);
}

void KeymapEditorComponent::stage(const engine::SamplerZone& zone, const ui::UndoTag& tag)
{
    if (pending_ && (tag.merge == 0 || tag.merge != pending_tag_.merge)) {
        publish_pending(); // another step: the one waiting goes first
    }
    pending_ = zone;
    pending_tag_ = tag;
}

void KeymapEditorComponent::edit_zones(std::vector<engine::KeymapZone> zones, const ui::UndoTag& tag,
                                       std::optional<std::size_t> select_after)
{
    if (!open_ || zones.empty()) {
        return;
    }
    if (zones == zones_) {
        if (select_after) {
            select(*select_after);
        }
        return; // nothing changed: no step
    }
    if (on_zones_edited) {
        on_zones_edited(zones);
    }
    const auto edited = ui::with_keymap(zone_, slot_, std::move(zones));
    const auto* k = ui::edited_keymap(edited, slot_);
    if (k == nullptr || k == keymap_) {
        return; // nothing left: refused (a keymap keeps one zone)
    }
    zone_ = edited;
    stage(edited, tag);
    if (tag.merge == 0) {
        publish_pending(); // a tap, a choice, a file landing: its step now
    }
    keymap_ = k;
    zones_.assign(k->zones().begin(), k->zones().end()); // as clamped
    selected_ = std::min(selected_, zones_.size() - 1);
    if (sounding_.size() != zones_.size()) {
        sounding_.assign(zones_.size(), false);
    }
    rebuild_map();
    sync_controls(true);
    repaint(to_juce(layout_.wave).getUnion(to_juce(layout_.readout)).getUnion(to_juce(layout_.tabs)));
    if (pick_ != ui::KeymapPick::zone) {
        repaint(to_juce(layout_.map)); // the picked outlines
    }
    if (select_after) {
        select(*select_after);
    }
}

bool KeymapEditorComponent::take(const ui::KeymapEdit& edit, const ui::UndoTag& tag)
{
    end_gesture();
    if (!edit.ok) {
        message(edit.message, ui::MessageKind::failure);
        return false;
    }
    edit_zones(edit.zones, tag, edit.selected);
    message(edit.message);
    return true;
}

void KeymapEditorComponent::message(const std::string& text, ui::MessageKind kind)
{
    if (post_message && !text.empty()) {
        post_message(str(text), kind);
    }
}

std::vector<std::uint16_t> KeymapEditorComponent::picked() const
{
    return ui::picked_zones(zones_, tiles_, selected_, pick_);
}

bool KeymapEditorComponent::group_picked() const
{
    return pick_ != ui::KeymapPick::zone && picked().size() > 1;
}

bool KeymapEditorComponent::zone_only(KeymapCtl ctl) const
{
    return ui::keymap_zone_only(ctl) && group_picked();
}

void KeymapEditorComponent::refuse_zone_only(KeymapCtl ctl)
{
    if (now_ms_ - refused_ms_ > 1000.0) {
        refused_ms_ = now_ms_;
        message(std::string(ui::zone_only_text) + ": " + juce::String(str(ui::keymap_ctl_spec(ctl).label)).toUpperCase().toStdString() +
                    " EDITS ONE ZONE \xc2\xb7 PICK ZONE",
                ui::MessageKind::failure);
    }
    sync_controls(true);
}

void KeymapEditorComponent::end_gesture()
{
    knob_.reset();
}

std::uint64_t KeymapEditorComponent::knob_gesture(KeymapCtl ctl)
{
    const auto* v = dynamic_cast<const ValueControl*>(control(ctl));
    const bool dragging = v != nullptr && v->dragging();
    // The same knob: still dragged, or (MIDI) turned again within 600 ms.
    if (knob_ && knob_->ctl == ctl && (knob_->dragged ? dragging : now_ms_ - knob_->last_ms < 600.0)) {
        knob_->last_ms = now_ms_;
        return knob_->gesture;
    }
    knob_ = Knob{ctl, next_gesture_++, zones_, now_ms_, dragging};
    return knob_->gesture;
}

void KeymapEditorComponent::split(bool key)
{
    const auto p = picked();
    take(key ? ui::split_keymap_key(zones_, tiles_, p, selected_, last_key_ >= 0 ? std::optional<int>(last_key_) : std::nullopt)
             : ui::split_keymap_vel(zones_, tiles_, p, selected_, aud_vel_),
         tag_of(key ? KeymapCtl::split_key : KeymapCtl::split_vel));
}

void KeymapEditorComponent::merge()
{
    take(ui::merge_keymap_next(zones_, tiles_, selected_), tag_of(KeymapCtl::merge));
}

void KeymapEditorComponent::delete_tapped()
{
    const auto p = picked();
    if (!del_armed_) {
        if (p.size() >= zones_.size()) {
            message("CAN'T DELETE: A KEYMAP KEEPS ONE ZONE", ui::MessageKind::failure);
            return;
        }
        del_armed_ = true;
        del_until_ms_ = now_ms_ + 4000.0;
        message(ui::delete_armed_text(p.size()));
        return;
    }
    del_armed_ = false;
    if (take(ui::delete_keymap_zones(zones_, p, selected_), tag_of(KeymapCtl::del))) {
        if (pick_ != ui::KeymapPick::zone) {
            pick_ = ui::KeymapPick::zone; // the group is gone
            repaint(to_juce(layout_.map));
        }
    }
}

void KeymapEditorComponent::publish_pending()
{
    if (pending_) {
        // Issue #457 (ADR 0477): a step of the track's instrument, named by
        // the edit; a drag's or a knob's frames fold into one (its merge key).
        {
            ui::SetHistory::Transaction step(model_.history(),
                                             pending_tag_.label.empty() ? ui::sound_undo_label("KEYMAP", track_, slot_)
                                                                        : pending_tag_.label,
                                             ui::UndoScope::of_track(track_), pending_tag_.merge);
            (void)model_.publish_zone(track_, *pending_);
        }
        serial_ = model_.shape().track == track_ ? model_.shape().serial : serial_;
        pending_.reset();
        pending_tag_ = {};
    }
}

// ---------------------------------------------------------------------------
// The frame

void KeymapEditorComponent::tick(std::uint32_t dirty, double now_ms)
{
    (void)dirty;
    now_ms_ = now_ms;
    if (!open_) {
        return;
    }
    const auto& shape = model_.shape();
    const auto& state = model_.state();
    // Another track selected: its keymap, or back to SHAPE.
    if (shape.track != track_ && shape.track < ui::max_tracks) {
        publish_pending();
        if (!shape.has_zone || !open(shape.track, engine::SoundSlot::a)) {
            close();
        }
        return;
    }
    // An edit goes to the engine once per frame; the engine's zone, when it
    // changed elsewhere (an undo, a load), comes back.
    if (pending_) {
        publish_pending();
    } else if (shape.serial != serial_ && shape.has_zone) {
        serial_ = shape.serial;
        if (ui::edited_keymap(shape.zone, slot_) == nullptr) {
            if (slot_ == engine::SoundSlot::b && ui::edited_keymap(shape.zone, engine::SoundSlot::a) != nullptr) {
                slot_ = engine::SoundSlot::a;
                keymap_ = nullptr;
                load_zone(shape.zone);
            } else {
                close(); // the sound is no longer a keymap (LOAD A, OSC A)
                return;
            }
        } else {
            load_zone(shape.zone);
        }
        sync_controls(true);
    }
    // AUDITION's and PLAY RANGE's notes, due.
    for (auto it = notes_.begin(); it != notes_.end();) {
        if (it->at_ms <= now_ms) {
            play_key(it->key, it->vel, it->on);
            it = notes_.erase(it);
        } else {
            ++it;
        }
    }
    poll_load();
    // A knob let go ends its step; an armed DELETE times out.
    if (knob_ && knob_->dragged) {
        const auto* v = dynamic_cast<const ValueControl*>(control(knob_->ctl));
        if (v == nullptr || !v->dragging()) {
            end_gesture();
        }
    }
    if (del_armed_ && now_ms > del_until_ms_) {
        del_armed_ = false;
    }

    // Sounding zones (the playheads name their keymap zone) and keys.
    auto sounding = ui::sounding_zones(state.playheads, track_, slot_, zones_.size());
    if (sounding != sounding_) {
        for (std::size_t t = 0; t < tiles_.size(); ++t) {
            const auto lit = [&](const std::vector<bool>& s) {
                for (const auto z : tiles_[t].zones) {
                    if (z < s.size() && s[z]) {
                        return true;
                    }
                }
                return false;
            };
            if (lit(sounding) != lit(sounding_)) {
                repaint_tile(t);
            }
        }
        sounding_ = std::move(sounding);
    }
    sounding_keys_ = ui::sounding_keys(state.playheads, track_);
    // FOLLOW PLAY: the played key's zone, the round-robin member that took it
    // once its voice shows.
    if (follow_note_ && !drag_) {
        if (now_ms > follow_note_->until_ms) {
            follow_note_.reset();
        } else if (const auto z = ui::follow_zone(zones_, follow_note_->key, follow_note_->vel, sounding_)) {
            if (*z != selected_) {
                select(*z);
            }
            if (*z < sounding_.size() && sounding_[*z]) {
                follow_note_.reset();
            }
        }
    }

    // The header, the readout, the strip, the wave: repainted on a change.
    if (const auto look = header_look(); look != header_key_) {
        header_key_ = look;
        repaint(to_juce(layout_.header));
    }
    {
        const auto r = ui::zone_readout(zones_, tiles_, overlaps_, selected_);
        const auto look = str(r.text) + "|" + str(r.warning);
        if (look != readout_key_) {
            readout_key_ = look;
            repaint(to_juce(layout_.readout));
        }
    }
    {
        juce::String look;
        look << selected_ << "|" << view_.first << "|" << strip_key_ << "|" << aud_vel_ << "|"
             << (zones_.empty() ? 0 : zones_[selected_].key_lo) << "-" << (zones_.empty() ? 0 : zones_[selected_].key_hi)
             << "|" << static_cast<int>(tiles_rev_);
        for (const int k : sounding_keys_) {
            look << "," << k;
        }
        if (look != strip_key_look_) {
            strip_key_look_ = look;
            repaint(to_juce(layout_.strip).getUnion(to_juce(layout_.strip_gutter)));
        }
    }
    const float scale = display_scale(*this);
    if (!zones_.empty() && (wave_.sound != zones_[selected_].sample.get() || !wave_.image.isValid())) {
        update_wave(scale);
    }
    {
        double frame = -1.0;
        for (std::size_t i = 0; i < state.playheads.count && i < state.playheads.shown.size(); ++i) {
            const auto& h = state.playheads.shown[i];
            if (h.track == track_ && h.b == (slot_ == engine::SoundSlot::b) && h.keymap_zone == static_cast<int>(selected_)) {
                frame = static_cast<double>(ui::zone_wave(zones_[selected_]).start) + h.position;
                break;
            }
        }
        if (frame != playhead_frame_) {
            playhead_frame_ = frame;
            repaint(to_juce(layout_.wave));
        }
    }
    // The shared row: SHAPE's controls on the zone as shown here.
    if (shared_->isVisible()) {
        shared_->update(zone_, true, track_, ui::playheads_of(state.playheads, track_, slot_));
    }
    sync_controls(false);
    juce::String learn = learning() ? juce::String(learn_->marked()) + "|" +
                                          juce::String(mapping_ != nullptr ? static_cast<int>(mapping_->bindings.size()) : 0)
                                    : juce::String();
    if (learn != learn_key_) {
        learn_key_ = learn;
        apply_learn_mode();
        repaint();
    }
}

juce::String KeymapEditorComponent::header_look() const
{
    juce::String look = str(ui::keymap_title(slot_, name_.toStdString(), zones_.size(), layout_.compact));
    look << "|" << str(ui::keymap_info(overlaps_.size(), missing_, layout_.compact)) << "|" << view_.first;
    return look;
}

void KeymapEditorComponent::set_keys(const ui::KeysView& keys)
{
    std::vector<std::uint8_t> held;
    held.reserve(keys.chips.size());
    for (const auto& c : keys.chips) {
        held.push_back(c.note);
    }
    if (open_) {
        for (const auto n : held) {
            if (std::find(held_.begin(), held_.end(), n) == held_.end()) {
                played(n, keys.velocity > 0 ? keys.velocity : 100, now_ms_);
            }
        }
    }
    held_ = std::move(held);
    last_velocity_ = keys.velocity;
}

void KeymapEditorComponent::select(std::size_t zone)
{
    if (zones_.empty()) {
        return;
    }
    zone = std::min(zone, zones_.size() - 1);
    if (zone == selected_) {
        return;
    }
    const auto before = selected_tile();
    selected_ = zone;
    set_root_ = false;
    del_armed_ = false;
    knob_.reset();
    if (before) {
        repaint_tile(*before);
    }
    if (const auto now = selected_tile()) {
        repaint_tile(*now);
    }
    if (pick_ != ui::KeymapPick::zone) {
        repaint(to_juce(layout_.map)); // another group outlined
    }
    keep_selected_in_view();
    sync_controls(true);
    repaint(to_juce(layout_.wave).getUnion(to_juce(layout_.tabs)).getUnion(to_juce(layout_.readout)));
    repaint(to_juce(layout_.strip));
    repaint(to_juce(layout_.overview));
}

std::optional<std::size_t> KeymapEditorComponent::selected_tile() const noexcept
{
    return ui::tile_of_zone(tiles_, selected_);
}

void KeymapEditorComponent::set_vel_axis(ui::VelAxis axis)
{
    axis_chosen_ = true;
    if (axis != axis_) {
        axis_ = axis;
        rebuild_map();
        sync_controls(true);
    }
}

void KeymapEditorComponent::set_key_view(ui::KeyView view)
{
    if (!(view == view_)) {
        view_ = view;
        repaint();
    }
}

void KeymapEditorComponent::step_view(int delta)
{
    if (layout_.compact) {
        set_key_view(ui::compact_key_view(view_.first + delta * km::view_step));
    }
}

void KeymapEditorComponent::keep_selected_in_view()
{
    if (layout_.compact && !zones_.empty()) {
        set_key_view(ui::key_view_showing(view_, zones_[selected_].key_lo, zones_[selected_].key_hi));
    }
}

void KeymapEditorComponent::set_page(int page)
{
    page_ = layout_.compact ? ((page % ui::keymap_page_count) + ui::keymap_page_count) % ui::keymap_page_count : 0;
    apply_layout();
    sync_controls(true);
    repaint();
}

// ---------------------------------------------------------------------------
// Playing

void KeymapEditorComponent::play_key(int key, int vel, bool on)
{
    (void)model_.play_note(track_, static_cast<std::uint8_t>(std::clamp(key, 0, 127)),
                           static_cast<float>(std::clamp(vel, 1, 127)) / 127.0f, on);
}

void KeymapEditorComponent::played(int key, int vel, double now_ms)
{
    if (zones_.empty()) {
        return;
    }
    last_key_ = key;
    if (set_root_) {
        set_root_ = false;
        end_gesture();
        edit_zones(ui::set_keymap_root(zones_, selected_, key), tag_of(KeymapCtl::set_root)); // a step when it lands
        if (post_message) {
            post_message("ROOT SET: " + str(ui::note_name(key)), ui::MessageKind::info);
        }
        return;
    }
    if (follow_) {
        follow_note_ = Follow{key, vel, now_ms + 400.0};
        if (const auto z = ui::follow_zone(zones_, key, vel, sounding_)) {
            select(*z);
        }
    }
}

void KeymapEditorComponent::audition()
{
    if (zones_.empty()) {
        return;
    }
    const auto& z = zones_[selected_];
    const int vel = (z.vel_lo + z.vel_hi) / 2;
    notes_.push_back({now_ms_, z.root_key, vel, true});
    notes_.push_back({now_ms_ + 700.0, z.root_key, vel, false});
}

void KeymapEditorComponent::play_range()
{
    if (zones_.empty()) {
        return;
    }
    const auto& z = zones_[selected_];
    const int vel = (z.vel_lo + z.vel_hi) / 2;
    notes_.push_back({now_ms_, z.key_lo, vel, true});
    notes_.push_back({now_ms_ + 400.0, z.key_lo, vel, false});
    notes_.push_back({now_ms_ + 450.0, z.key_hi, vel, true});
    notes_.push_back({now_ms_ + 850.0, z.key_hi, vel, false});
}

void KeymapEditorComponent::replace_sample()
{
    if (zones_.empty() || load_) {
        return;
    }
    const auto zone = selected_;
    choose_file([this, zone](std::filesystem::path path) { start_load(LoadKind::replace, zone, 0, path); });
}

void KeymapEditorComponent::choose_file(std::function<void(std::filesystem::path)> chosen)
{
    auto start = [this, chosen = std::move(chosen)](std::filesystem::path path) {
        if (!path.empty() && open_) {
            chosen(std::move(path));
        }
    };
    if (choose_sample) {
        choose_sample(start);
        return;
    }
    // Issue #274: through file_picker (Android: a copy in the app's imports).
    file_picker::open_file(chooser_, "A SAMPLE FOR THE ZONE", juce::File(), "*.wav;*.wave;*.aif;*.aiff;*.aifc;*.flac;*.ogg;*.oga",
                           platform::app_folder(platform::AppFolder::imports),
                           [safe = juce::Component::SafePointer<KeymapEditorComponent>(this),
                            start](const juce::File& f, const juce::String& error) {
                               if (safe == nullptr) {
                                   return;
                               }
                               if (error.isNotEmpty()) {
                                   safe->message("CAN'T OPEN: " + error.toStdString(), ui::MessageKind::failure);
                               } else if (f != juce::File()) {
                                   start(std::filesystem::path(f.getFullPathName().toWideCharPointer()));
                               }
                           });
}

void KeymapEditorComponent::start_load(LoadKind kind, std::size_t zone, int key, const std::filesystem::path& path)
{
    if (path.empty() || !open_) {
        return;
    }
    if (load_) {
        message("STILL READING THE LAST FILE", ui::MessageKind::failure);
        return;
    }
    const double rate = engine_rate ? engine_rate() : 48000.0;
    load_ = Load{kind, zone, key, keymap_,
                 std::async(std::launch::async, [path, rate] { return platform::load_sample_file(path, rate); })};
    message("READING " + juce::String(str(path.filename().string())).toUpperCase().toStdString() + "...");
}

void KeymapEditorComponent::poll_load()
{
    if (!load_ || load_->result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        return;
    }
    auto loaded = load_->result.get();
    const auto kind = load_->kind;
    const auto zone = load_->zone;
    const auto key = load_->key;
    const auto* asked_on = load_->keymap;
    load_.reset();
    const char* verb = kind == LoadKind::replace ? "CAN'T REPLACE: " : kind == LoadKind::add ? "CAN'T ADD: " : "CAN'T ADD AS RR: ";
    if (!loaded.ok || loaded.sound == nullptr) {
        message(verb + loaded.error, ui::MessageKind::failure);
        return;
    }
    if (!open_) {
        return;
    }
    // A zone named by number: only on the keymap it was asked on.
    if (kind != LoadKind::add && (asked_on != keymap_ || zone >= zones_.size())) {
        message(std::string(verb) + "THE KEYMAP CHANGED MEANWHILE", ui::MessageKind::failure);
        return;
    }
    const auto name = juce::String(str(loaded.name)).toUpperCase().toStdString();
    switch (kind) {
    case LoadKind::replace:
        end_gesture();
        // Issue #457: a step when the file lands, against the keymap as it is then.
        edit_zones(ui::replace_keymap_sample(zones_, zone, loaded.sound), tag_of(KeymapCtl::sample), zone);
        message("REPLACED: " + name);
        break;
    case LoadKind::add: {
        auto edit = ui::add_keymap_zone(zones_, key, loaded.sound);
        if (edit.ok) {
            edit.message = name + " \xc2\xb7 " + edit.message;
        }
        take(edit, ui::keymap_add_undo_tag(false, track_, slot_));
        break;
    }
    case LoadKind::round_robin: {
        auto edit = ui::add_round_robin(zones_, zone, loaded.sound);
        if (edit.ok) {
            edit.message = name + " \xc2\xb7 " + edit.message;
        }
        take(edit, ui::keymap_add_undo_tag(true, track_, slot_));
        break;
    }
    }
}

// ---------------------------------------------------------------------------
// Dropping a file

bool KeymapEditorComponent::isInterestedInFileDrag(const juce::StringArray& files)
{
    // Issue #342 (ADR 0371): a drop holding a set is the frame's, which opens
    // it: JUCE offers the drop to the parents once this says no.
    const bool set = std::any_of(files.begin(), files.end(), [](const juce::String& f) {
        return ui::is_set_file(std::filesystem::path(f.toWideCharPointer()));
    });
    return open_ && !files.isEmpty() && !set;
}

void KeymapEditorComponent::filesDropped(const juce::StringArray& files, int x, int y)
{
    if (!files.isEmpty()) {
        drop_file(std::filesystem::path(juce::File(files[0]).getFullPathName().toWideCharPointer()), {x, y});
    }
}

void KeymapEditorComponent::drop_file(const std::filesystem::path& path, juce::Point<int> at)
{
    if (!open_ || zones_.empty() || path.empty()) {
        return;
    }
    drop_.reset();
    add_armed_ = false;
    if (to_juce(layout_.map).contains(at)) {
        // Onto a zone: the question. Elsewhere: a new zone at that key.
        if (const auto t = ui::hit_tile(layout_.map, view_, scale_, tiles_, at.x, at.y, selected_tile())) {
            const auto zone = tiles_[*t].holds(selected_) ? selected_ : static_cast<std::size_t>(tiles_[*t].zones.front());
            select(zone);
            const auto& z = zones_[zone];
            drop_ = Drop{zone, keymap_, path,
                         juce::String(str(path.filename().string())).toUpperCase() + " ON " +
                             str(ui::note_name(z.key_lo) + (z.key_hi != z.key_lo ? "-" + ui::note_name(z.key_hi) : "")) +
                             " VEL " + str(ui::vel_band_text(ui::VelBand{z.vel_lo, z.vel_hi}))};
            place_drop_buttons();
            repaint();
            return;
        }
        if (const auto key = ui::key_at(layout_.map, view_, at.x)) {
            start_load(LoadKind::add, 0, *key, path);
        }
        return;
    }
    if (to_juce(layout_.wave).getUnion(to_juce(layout_.tabs)).contains(at)) {
        start_load(LoadKind::replace, selected_, 0, path);
        return;
    }
    message("DROP ON THE MAP TO ADD A ZONE, ON A ZONE FOR ROUND ROBIN, ON THE WAVE TO REPLACE");
}

void KeymapEditorComponent::answer_drop(DropAnswer answer)
{
    if (!drop_) {
        return;
    }
    const auto d = *drop_;
    drop_.reset();
    place_drop_buttons();
    repaint();
    if (answer == DropAnswer::cancel) {
        return;
    }
    if (d.keymap != keymap_ || d.zone >= zones_.size()) {
        message("CAN'T: THE KEYMAP CHANGED MEANWHILE", ui::MessageKind::failure);
        return;
    }
    start_load(answer == DropAnswer::replace ? LoadKind::replace : LoadKind::round_robin, d.zone, 0, d.path);
}

Control* KeymapEditorComponent::drop_button(DropAnswer answer) const noexcept
{
    return drop_buttons_[static_cast<std::size_t>(answer)].get();
}

void KeymapEditorComponent::place_drop_buttons()
{
    if (!drop_ || !open_) {
        for (auto& b : drop_buttons_) {
            b->setVisible(false);
        }
        drop_box_ = {};
        return;
    }
    // A box over the map's middle: the file and zone, then the three answers.
    const auto map = to_juce(layout_.map);
    const int w = std::min(map.getWidth(), 460);
    const int h = std::min(map.getHeight(), 96);
    drop_box_ = juce::Rectangle<int>(w, h).withCentre(map.getCentre());
    const int bw = (w - 16 - 2 * 8) / 3;
    for (std::size_t i = 0; i < drop_buttons_.size(); ++i) {
        auto& b = *drop_buttons_[i];
        b.setBounds(drop_box_.getX() + 8 + static_cast<int>(i) * (bw + 8), drop_box_.getBottom() - 8 - 44, bw, 44);
        b.setVisible(true);
        b.toFront(false);
    }
}

void KeymapEditorComponent::paint_drop(juce::Graphics& g) const
{
    if (!drop_ || drop_box_.isEmpty()) {
        return;
    }
    g.setColour(theme::background);
    g.fillRect(drop_box_);
    g.setColour(theme::lavender);
    g.drawRect(drop_box_, 2);
    text(g, drop_->text, drop_box_.reduced(10, 0).withHeight(28).translated(0, 6), theme::lavender, 13.0f);
}

void KeymapEditorComponent::finish_load()
{
    if (load_) {
        load_->result.wait();
    }
    poll_load();
}

// ---------------------------------------------------------------------------
// The controls

void KeymapEditorComponent::value_changed(KeymapCtl ctl, float value)
{
    if (zones_.empty()) {
        return;
    }
    if (zone_only(ctl)) {
        refuse_zone_only(ctl);
        return;
    }
    // One step of the set's UNDO a turn; a group edit from the zones as the turn began.
    del_armed_ = false;
    const auto gesture = knob_gesture(ctl);
    if (ui::keymap_group_ctl(ctl) && group_picked()) {
        edit_zones(ui::group_keymap_value(knob_->base, picked(), selected_, ctl, value), tag_of(ctl, gesture));
    } else {
        edit_zones(ui::set_keymap_value(zones_, selected_, ctl, value), tag_of(ctl, gesture));
    }
}

void KeymapEditorComponent::on_changed(KeymapCtl ctl, bool on)
{
    if (ctl == KeymapCtl::follow) {
        follow_ = on;
        follow_note_.reset();
        sync_controls(true);
    } else if (ctl == KeymapCtl::loop && !zones_.empty()) {
        end_gesture();
        edit_zones(ui::set_keymap_loop(zones_, selected_, on), tag_of(KeymapCtl::loop));
    } else if (ctl == KeymapCtl::varispeed && !zones_.empty()) {
        // Every picked zone (PICK ZONE / LAYER / STACK); one step.
        end_gesture();
        del_armed_ = false;
        const auto p = picked();
        edit_zones(ui::set_keymap_varispeed(zones_, p, on), tag_of(KeymapCtl::varispeed));
        message(ui::varispeed_text(on, p.size()));
        sync_controls(true);
    }
}

void KeymapEditorComponent::choice_changed(KeymapCtl ctl, int index)
{
    if (ctl == KeymapCtl::vel_axis) {
        set_vel_axis(index == 1 ? ui::VelAxis::bands : ui::VelAxis::linear);
    } else if (ctl == KeymapCtl::pick) {
        pick_ = static_cast<ui::KeymapPick>(std::clamp(index, 0, 2));
        del_armed_ = false;
        end_gesture();
        if (!zones_.empty()) {
            const auto& z = zones_[selected_];
            const auto n = picked().size();
            if (pick_ == ui::KeymapPick::layer) {
                message("PICK LAYER: GAIN, PAN, FINE, X-FADE AND VARISPEED EDIT " + std::to_string(n) + " ZONES IN VEL " +
                        ui::vel_band_text(ui::VelBand{z.vel_lo, z.vel_hi}));
            } else if (pick_ == ui::KeymapPick::stack) {
                message(n > 1 ? "PICK STACK: GAIN, PAN, FINE, X-FADE AND VARISPEED EDIT THE " + std::to_string(n) +
                                    " ZONES OF ITS ROUND ROBIN"
                              : "PICK STACK: NOT IN A ROUND ROBIN \xc2\xb7 DROP A SAMPLE ON IT AND PICK ADD AS RR");
            }
        }
        repaint(to_juce(layout_.map));
        sync_controls(true);
    } else if (ctl == KeymapCtl::sound) {
        const auto slot = index == 1 ? engine::SoundSlot::b : engine::SoundSlot::a;
        if (slot != slot_ && ui::edited_keymap(zone_, slot) != nullptr) {
            publish_pending();
            slot_ = slot;
            keymap_ = nullptr;
            selected_ = 0;
            load_zone(zone_);
            view_ = ui::initial_key_view(zones_, layout_.compact, selected_);
            repaint();
        } else if (slot != slot_ && post_message) {
            post_message(slot == engine::SoundSlot::b ? "B IS NOT A KEYMAP" : "A IS NOT A KEYMAP",
                         ui::MessageKind::info);
        }
        sync_controls(true);
    }
}

void KeymapEditorComponent::tapped(KeymapCtl ctl)
{
    if (ctl != KeymapCtl::del) {
        del_armed_ = false; // anything else keeps the zones
    }
    if (ctl != KeymapCtl::add && ctl != KeymapCtl::page) {
        add_armed_ = false;
    }
    switch (ctl) {
    case KeymapCtl::set_root:
        if (zone_only(ctl)) {
            refuse_zone_only(ctl);
            return;
        }
        set_root_ = !set_root_;
        if (set_root_ && post_message) {
            post_message("SET ROOT: THE NEXT KEY PLAYED BECOMES THE ROOT", ui::MessageKind::info);
        }
        break;
    case KeymapCtl::play_range: play_range(); break;
    case KeymapCtl::round_robin:
        if (!zones_.empty()) {
            select(ui::next_in_stack(tiles_, selected_));
        }
        break;
    case KeymapCtl::sample: replace_sample(); break;
    case KeymapCtl::prev:
    case KeymapCtl::next:
        if (!zones_.empty()) {
            select(ui::step_zone(zones_, selected_, ctl == KeymapCtl::prev ? -1 : 1));
        }
        break;
    case KeymapCtl::audition: audition(); break;
    case KeymapCtl::aud_vel: aud_vel_ = ui::next_aud_vel(aud_vel_); break;
    case KeymapCtl::view_down: step_view(-1); break;
    case KeymapCtl::view_up: step_view(1); break;
    case KeymapCtl::done: close(); return;
    case KeymapCtl::page: set_page(page_ + 1); return;
    case KeymapCtl::add:
        add_armed_ = !add_armed_;
        if (add_armed_) {
#if JUCE_ANDROID // issue #274: no drag and drop on Android
            message("ADD ZONE: TAP A KEY ON THE MAP, THEN PICK ITS FILE");
#else
            message("ADD ZONE: TAP A KEY ON THE MAP, THEN PICK ITS FILE \xc2\xb7 OR DROP A FILE ON THE MAP");
#endif
        }
        break;
    case KeymapCtl::split_key: split(true); break;
    case KeymapCtl::split_vel: split(false); break;
    case KeymapCtl::merge: merge(); break;
    case KeymapCtl::del: delete_tapped(); break;
    default: break;
    }
    sync_controls(true);
}

void KeymapEditorComponent::sync_controls(bool force)
{
    if (zones_.empty()) {
        return;
    }
    const auto& z = zones_[selected_];
    for (std::size_t i = 0; i < ui::keymap_ctl_count; ++i) {
        const auto c = static_cast<KeymapCtl>(i);
        auto* control = controls_[i].get();
        if (control == nullptr || !control->isVisible()) {
            continue;
        }
        const auto kind = ui::keymap_ctl_spec(c).kind;
        juce::String look;
        juce::String word;
        bool selected = false;
        bool dim = false;
        const bool only = zone_only(c);
        if (kind == CtlKind::tile) {
            look << *ui::keymap_value(z, c);
            dim = c == KeymapCtl::xfade && !z.loop.on;
            look << (dim ? "d" : "") << (only ? "z" : "");
        } else {
            switch (c) {
            case KeymapCtl::set_root:
                word = only ? str(ui::zone_only_text) : set_root_ ? "PLAY A KEY" : "SET ROOT";
                selected = set_root_;
                dim = only;
                break;
            case KeymapCtl::add:
                word = add_armed_ ? "TAP THE MAP" : "ADD ZONE...";
                selected = add_armed_;
                break;
            case KeymapCtl::split_key: word = "SPLIT KEY"; break;
            case KeymapCtl::split_vel: word = "SPLIT VEL"; break;
            case KeymapCtl::merge: word = "MERGE " + right_arrow; break;
            case KeymapCtl::del:
                word = del_armed_ ? "TAP AGAIN" : "DELETE";
                selected = del_armed_;
                break;
            case KeymapCtl::play_range: word = "PLAY RANGE"; break;
            case KeymapCtl::round_robin: word = str(ui::round_robin_text(tiles_, selected_)); break;
            case KeymapCtl::sample: word = str(ui::sample_text(z)); break;
            case KeymapCtl::prev: word = left_arrow + " PREV"; break;
            case KeymapCtl::next: word = "NEXT " + right_arrow; break;
            case KeymapCtl::audition: word = "AUDITION"; break;
            case KeymapCtl::aud_vel: word = str(ui::aud_vel_text(aud_vel_)); break;
            case KeymapCtl::view_down: word = left_arrow; break;
            case KeymapCtl::view_up: word = right_arrow; break;
            case KeymapCtl::done: word = "DONE"; break;
            case KeymapCtl::page: word = juce::String(page_ + 1) + "/" + juce::String(layout_.pages) + " " + right_arrow; break;
            default: break;
            }
            look << word << (selected ? "s" : "") << (dim ? "d" : "");
            if (c == KeymapCtl::pick) {
                look << static_cast<int>(pick_);
            } else if (c == KeymapCtl::loop) {
                look << (z.loop.on ? "on" : "off");
            } else if (c == KeymapCtl::follow) {
                look << (follow_ ? "on" : "off");
            } else if (c == KeymapCtl::varispeed) {
                look << "v" << static_cast<int>(ui::varispeed_state(zones_, picked()));
            } else if (c == KeymapCtl::vel_axis) {
                look << static_cast<int>(axis_) << (layout_.compact ? "c" : "");
            } else if (c == KeymapCtl::sound) {
                look << static_cast<int>(slot_)
                     << (ui::edited_keymap(zone_, engine::SoundSlot::b) != nullptr ? "b" : "");
            } else if (c == KeymapCtl::sample) {
                look << (ui::zone_missing(z) ? "m" : "");
            }
        }
        if (!force && look == looks_[i]) {
            continue;
        }
        looks_[i] = look;
        if (auto* v = dynamic_cast<ValueControl*>(control)) {
            if (!v->dragging() || only) {
                v->set_value(*ui::keymap_value(z, c));
            }
            control->set_dim(dim || only);
        } else if (auto* t = dynamic_cast<TapButton*>(control)) {
            t->set_text(word);
            t->set_selected(selected);
            t->set_dim(dim);
            t->set_colour(c == KeymapCtl::sample && ui::zone_missing(z) ? theme::alarm
                          : c == KeymapCtl::del && del_armed_             ? theme::lavender
                                                                           : theme::green);
        } else if (auto* o = dynamic_cast<OnSquare*>(control)) {
            if (c == KeymapCtl::varispeed) {
                const auto s = ui::varispeed_state(zones_, picked());
                o->set_on(s == ui::SwitchState::on);
                o->set_mixed(s == ui::SwitchState::mixed);
            } else {
                o->set_on(c == KeymapCtl::loop ? z.loop.on : follow_);
            }
        } else if (auto* ch = dynamic_cast<ChoiceTile*>(control)) {
            if (c == KeymapCtl::vel_axis) {
                ch->set_index(axis_ == ui::VelAxis::bands ? 1 : 0);
            } else if (c == KeymapCtl::pick) {
                ch->set_index(static_cast<int>(pick_));
            } else {
                ch->set_index(slot_ == engine::SoundSlot::b ? 1 : 0);
                ch->set_dim(ui::edited_keymap(zone_, engine::SoundSlot::b) == nullptr);
            }
        }
        control->repaint();
    }
}

void KeymapEditorComponent::apply_learn_mode()
{
    const bool learn = learning();
    for (auto& c : controls_) {
        if (c != nullptr) {
            c->setInterceptsMouseClicks(!learn, !learn);
        }
    }
}

juce::String KeymapEditorComponent::learn_tag(const std::string& action) const
{
    if (mapping_ != nullptr) {
        if (const auto tag = ui::learned_tag(*mapping_, action)) {
            return str(*tag);
        }
    }
    return {};
}

void KeymapEditorComponent::perform(const engine::AppAction& action)
{
    const auto a = ui::parse_keymap_action(action.name);
    if (!a || !a->ctl || !open_) {
        return;
    }
    const auto c = *a->ctl;
    const auto kind = ui::keymap_ctl_spec(c).kind;
    if (kind == CtlKind::tile) {
        if (action.continuous || ui::is_keymap_value_action(action.name)) {
            value_changed(c, ui::from_normal(ui::keymap_value_spec(c), std::clamp(action.value, 0.0f, 1.0f)));
        }
        return;
    }
    if (!action.pressed) {
        return;
    }
    if (kind == CtlKind::on && c == KeymapCtl::varispeed) {
        // A learned press: as a tap (mixed or off: all on; on: all off).
        on_changed(c, ui::varispeed_after_tap(ui::varispeed_state(zones_, picked())));
    } else if (kind == CtlKind::on) {
        on_changed(c, c == KeymapCtl::follow ? !follow_ : !(zones_.empty() || zones_[selected_].loop.on));
    } else if (kind == CtlKind::choice) {
        if (c == KeymapCtl::vel_axis) {
            choice_changed(c, axis_ == ui::VelAxis::bands ? 0 : 1);
        } else if (c == KeymapCtl::pick) {
            choice_changed(c, (static_cast<int>(pick_) + 1) % 3);
        } else {
            choice_changed(c, slot_ == engine::SoundSlot::b ? 0 : 1);
        }
    } else {
        tapped(c);
    }
}

std::optional<float> KeymapEditorComponent::knob_normal(std::string_view action) const
{
    const auto a = ui::parse_keymap_action(action);
    if (!a || !a->ctl || zones_.empty() || ui::keymap_ctl_spec(*a->ctl).kind != CtlKind::tile) {
        return std::nullopt;
    }
    const auto v = ui::keymap_value(zones_[selected_], *a->ctl);
    return v ? std::optional<float>(ui::to_normal(ui::keymap_value_spec(*a->ctl), *v)) : std::nullopt;
}

bool KeymapEditorComponent::key_pressed(const juce::KeyPress& key)
{
    if (open_ && key.getKeyCode() == juce::KeyPress::escapeKey) {
        close();
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Layout

void KeymapEditorComponent::resized()
{
    apply_layout();
}

void KeymapEditorComponent::apply_layout()
{
    const bool was_compact = layout_.compact;
    const bool first = layout_.map.empty();
    layout_ = ui::layout_keymap_edit(getWidth(), getHeight(), page_);
    page_ = layout_.page;
    if (!axis_chosen_ && axis_ != ui::default_vel_axis(layout_.compact)) {
        axis_ = ui::default_vel_axis(layout_.compact);
        rebuild_map();
    }
    if (first || was_compact != layout_.compact) {
        view_ = ui::initial_key_view(zones_, layout_.compact, selected_);
    }
    for (std::size_t i = 0; i < ui::keymap_ctl_count; ++i) {
        auto* c = controls_[i].get();
        const auto& r = layout_.rects[i];
        if (r.empty() || !open_) {
            c->setVisible(false);
            continue;
        }
        if (parent_labels(ui::keymap_ctl_spec(static_cast<KeymapCtl>(i)).kind)) {
            c->setBounds(r.x, r.y + km::label_h, r.w, std::max(0, r.h - km::label_h));
        } else {
            c->setBounds(to_juce(r));
        }
        c->setVisible(true);
    }
    if (layout_.shared.empty() || !open_) {
        shared_->setVisible(false);
    } else {
        shared_->setBounds(to_juce(layout_.shared));
        shared_->setVisible(true);
        shared_->update(zone_, true, track_, {});
    }
    looks_ = {};
    apply_learn_mode();
    place_drop_buttons();
    header_key_.clear();
    repaint();
}

juce::Rectangle<int> KeymapEditorComponent::tile_bounds(std::size_t t) const
{
    if (t >= tiles_.size()) {
        return {};
    }
    const auto r = ui::tile_rect(layout_.map, view_, scale_, tiles_[t]);
    return r ? to_juce(*r) : juce::Rectangle<int>();
}

juce::Rectangle<int> KeymapEditorComponent::key_bounds(int key) const
{
    if (!view_.holds(key)) {
        return {};
    }
    const int x0 = ui::key_x(layout_.strip, view_, key);
    const int x1 = ui::key_x(layout_.strip, view_, key + 1);
    return {x0, layout_.strip.y, x1 - x0, layout_.strip.h};
}

void KeymapEditorComponent::repaint_tile(std::size_t t)
{
    const auto r = tile_bounds(t);
    if (!r.isEmpty()) {
        repaint(r.expanded(4));
    }
    if (layout_.compact) {
        repaint(to_juce(layout_.overview));
    }
}

// ---------------------------------------------------------------------------
// The mouse

void KeymapEditorComponent::mouseDown(const juce::MouseEvent& e)
{
    const auto p = e.getPosition();
    if (learning()) {
        for (std::size_t i = 0; i < ui::keymap_ctl_count; ++i) {
            if (!layout_.rects[i].empty() && to_juce(layout_.rects[i]).contains(p)) {
                learn_->select(ui::keymap_action_name(static_cast<KeymapCtl>(i)));
                learn_key_.clear();
                return;
            }
        }
        return;
    }
    if (layout_.compact && !layout_.overview.empty()) {
        auto grab = to_juce(layout_.overview);
        grab = grab.withSizeKeepingCentre(grab.getWidth(), km::overview_grab);
        if (grab.contains(p)) {
            const auto whole = ui::wide_key_view(zones_);
            if (const auto key = ui::key_at(layout_.overview, whole, p.x)) {
                set_key_view(ui::compact_key_view(*key - km::compact_keys / 2));
            }
            return;
        }
    }
    if (drop_) {
        return; // the question is answered with its buttons
    }
    if (to_juce(layout_.map).contains(p)) {
        // ADD ZONE... armed: this key, then its file.
        if (add_armed_) {
            add_armed_ = false;
            sync_controls(true);
            if (const auto key = ui::key_at(layout_.map, view_, p.x)) {
                const int k = *key;
                message("ADD ZONE ON " + ui::note_name(k) + ": PICK ITS FILE");
                choose_file([this, k](std::filesystem::path path) { start_load(LoadKind::add, 0, k, path); });
            }
            return;
        }
        // The selected tile's edges are dragged; a still press is a tap.
        if (const auto sel = selected_tile()) {
            const auto edge = ui::hit_edge(layout_.map, view_, scale_, tiles_[*sel], p.x, p.y);
            if (edge != ui::ZoneEdge::none) {
                end_gesture();
                drag_ = Drag{true, edge, ui::ZoneMarker::none, tiles_[*sel].zones, zones_, p, false, -1, -1,
                             next_gesture_++};
                return;
            }
        }
        if (const auto t = ui::hit_tile(layout_.map, view_, scale_, tiles_, p.x, p.y, selected_tile())) {
            select(ui::tap_tile(tiles_[*t], selected_));
        }
        return;
    }
    // The wave's S / E / L tabs.
    if (!zones_.empty() && !layout_.tabs.empty()) {
        const auto marker = ui::hit_zone_tab(layout_.tabs, layout_.wave, ui::zone_wave(zones_[selected_]), p.x, p.y);
        if (marker != ui::ZoneMarker::none) {
            end_gesture();
            drag_ = Drag{false, ui::ZoneEdge::none, marker, {static_cast<std::uint16_t>(selected_)}, zones_, p, false,
                         -1, -1, next_gesture_++};
            return;
        }
    }
    if (to_juce(layout_.strip).contains(p)) {
        if (const auto key = ui::key_at(layout_.strip, view_, p.x)) {
            if (strip_key_ >= 0) {
                play_key(strip_key_, 0, false);
            }
            strip_key_ = *key;
            play_key(*key, aud_vel_, true);
            played(*key, aud_vel_, now_ms_);
            repaint(to_juce(layout_.strip));
        }
    }
}

void KeymapEditorComponent::mouseDrag(const juce::MouseEvent& e)
{
    if (drag_) {
        drag_to(e.getPosition(), e.mods.isShiftDown());
    }
}

void KeymapEditorComponent::drag_to(juce::Point<int> p, bool shift)
{
    if (!drag_ || zones_.empty()) {
        return;
    }
    if (!drag_->moved) {
        if (p.getDistanceFrom(drag_->from) < 4) {
            return; // still a tap
        }
        drag_->moved = true;
        if (drag_->edge) {
            repaint(to_juce(layout_.map)); // the map's image drawn once without the dragged tile
        }
    }
    if (drag_->edge) {
        const int v = ui::edge_value_at(layout_.map, view_, scale_, drag_->zone_edge, p.x, p.y);
        if (v != drag_->value) {
            drag_->value = v;
            edit_zones(ui::drag_zone_edge(drag_->base, drag_->members, drag_->zone_edge, v),
                       ui::keymap_edge_undo_tag(drag_->zone_edge, track_, slot_, drag_->gesture));
        }
        return;
    }
    const auto& z = drag_->base[selected_];
    const auto w = ui::zone_wave(z);
    auto frame = ui::wave_frame_at(layout_.wave, w, p.x);
    if (shift && z.sample != nullptr) {
        frame = engine::nearest_zero_crossing(*z.sample, frame); // SHIFT: ZERO-X (as SHAPE, 0126)
    }
    if (frame != drag_->frame) {
        drag_->frame = frame;
        edit_zones(ui::drag_zone_marker(drag_->base, selected_, drag_->marker, frame),
                   ui::keymap_marker_undo_tag(drag_->marker, track_, slot_, drag_->gesture));
    }
}

void KeymapEditorComponent::end_drag()
{
    if (!drag_) {
        return;
    }
    const auto d = std::move(*drag_);
    drag_.reset();
    publish_pending(); // issue #457: the drag's step, as it ends
    if (!d.moved) {
        return;
    }
    if (d.edge) {
        rebuild_map(); // the axis follows the zones again; the image is drawn whole
        repaint(to_juce(layout_.map).getUnion(to_juce(layout_.gutter)));
        if (d.value >= 0) {
            message(ui::edge_text(d.zone_edge, d.value));
        }
    } else if (!zones_.empty()) {
        const auto w = ui::zone_wave(zones_[selected_]);
        const auto frame = d.marker == ui::ZoneMarker::start        ? w.start
                           : d.marker == ui::ZoneMarker::end        ? w.end
                           : d.marker == ui::ZoneMarker::loop_start ? w.loop_start
                                                                    : w.loop_end;
        message(std::string(ui::zone_marker_name(d.marker)) + " " +
                ui::time_text(static_cast<double>(frame) / std::max(1.0, w.rate)));
    }
}

void KeymapEditorComponent::mouseUp(const juce::MouseEvent& e)
{
    if (drag_) {
        const bool tap = !drag_->moved && drag_->edge;
        end_drag();
        if (tap) {
            const auto p = e.getPosition();
            if (const auto t = ui::hit_tile(layout_.map, view_, scale_, tiles_, p.x, p.y, selected_tile())) {
                select(ui::tap_tile(tiles_[*t], selected_));
            }
        }
        return;
    }
    if (strip_key_ >= 0) {
        play_key(strip_key_, 0, false);
        strip_key_ = -1;
        repaint(to_juce(layout_.strip));
    }
}

// ---------------------------------------------------------------------------
// The images

void KeymapEditorComponent::update_images()
{
    const float scale = display_scale(*this);
    const auto size = [scale](const ui::Rect& r) {
        return std::make_pair(std::max(1, juce::roundToInt(static_cast<float>(r.w) * scale)),
                              std::max(1, juce::roundToInt(static_cast<float>(r.h) * scale)));
    };
    const ui::Rect map_area{layout_.gutter.x, layout_.map.y, layout_.map.right() - layout_.gutter.x, layout_.map.h};
    {
        const auto [c, r] = size(map_area);
        // An edge dragged: the image without the dragged tile, drawn once and
        // kept while it moves (the tile is drawn over it, selected).
        const bool for_drag = drag_ && drag_->edge && drag_->moved;
        const bool stale = for_drag ? !map_image_.for_drag : map_image_.for_drag || map_image_.rev != tiles_rev_;
        if (stale || !(map_image_.view == view_) || map_image_.columns != c || map_image_.rows != r ||
            !map_image_.image.isValid()) {
            build_map_image(c, r, scale);
        }
    }
    {
        const auto [c, r] = size(layout_.strip);
        if (!(strip_image_.view == view_) || strip_image_.columns != c || strip_image_.rows != r ||
            !strip_image_.image.isValid()) {
            build_strip_image(c, r, scale);
        }
    }
    if (layout_.compact && !layout_.overview.empty()) {
        const auto [c, r] = size(layout_.overview);
        if (overview_image_.rev != tiles_rev_ || overview_image_.columns != c || overview_image_.rows != r ||
            !overview_image_.image.isValid()) {
            build_overview_image(c, r, scale);
        }
    }
}

void KeymapEditorComponent::build_map_image(int columns, int rows, float scale)
{
    ++map_draws_;
    const bool for_drag = drag_ && drag_->edge && drag_->moved;
    const auto dragged = [&](std::size_t t) {
        if (!for_drag || t >= tiles_.size()) {
            return false;
        }
        for (const auto z : tiles_[t].zones) {
            if (std::find(drag_->members.begin(), drag_->members.end(), z) != drag_->members.end()) {
                return true;
            }
        }
        return false;
    };
    const ui::Rect area{layout_.gutter.x, layout_.map.y, layout_.map.right() - layout_.gutter.x, layout_.map.h};
    juce::Image image(juce::Image::ARGB, columns, rows, true, juce::SoftwareImageType());
    {
        juce::Graphics g(image);
        g.addTransform(juce::AffineTransform::scale(scale));
        g.setOrigin(-area.x, -area.y);
        const auto& map = layout_.map;
        g.setColour(theme::background);
        g.fillRect(to_juce(area));
        // The velocity bands: a line at each edge, their ranges in the gutter.
        g.setFont(theme::font(layout_.compact ? 10.0f : 11.0f));
        for (const auto& b : ui::vel_bands(scale_)) {
            const int top = juce::roundToInt(ui::vel_y(map, scale_, b.hi));
            const int bot = juce::roundToInt(ui::vel_y(map, scale_, b.lo - 1));
            g.setColour(g10);
            g.fillRect(map.x, top, map.w, 1);
            g.setColour(g40);
            g.fillRect(layout_.gutter.x, top, layout_.gutter.w, 1);
            if (bot - top >= 14) {
                g.setColour(theme::green);
                g.drawText(str(ui::vel_band_text(b)), juce::Rectangle<int>(layout_.gutter.x, top + 2, layout_.gutter.w, 12),
                           juce::Justification::centredLeft, false);
            }
        }
        // The octaves.
        for (int k = view_.first; k <= view_.last(); ++k) {
            if (k % 12 == 0) {
                g.setColour(g10);
                g.fillRect(ui::key_x(map, view_, k), map.y, 1, map.h);
            }
        }
        // Every tile as it is unselected and silent (but the one dragged).
        for (std::size_t t = 0; t < tiles_.size(); ++t) {
            const auto r = ui::tile_rect(map, view_, scale_, tiles_[t]);
            if (!r || dragged(t)) {
                continue;
            }
            const auto& tile = tiles_[t];
            const auto box = to_juce(*r).toFloat().reduced(1.0f);
            if (tile.missing) {
                g.setColour(theme::alarm);
                theme::dashed_frame(g, box, 4.0f, 3.0f, 2.0f);
            } else {
                g.setColour(g40);
                g.drawRect(box, 1.0f);
            }
            const juce::Colour ink = tile.missing ? theme::alarm : theme::green;
            if (box.getWidth() >= 24.0f && box.getHeight() >= 18.0f) {
                g.setColour(ink);
                g.setFont(theme::font(12.0f));
                g.drawText(str((tile.missing ? "! " : "") + ui::note_name(tile.root)),
                           juce::Rectangle<float>(box.getX() + 3.0f, box.getY() + 2.0f, box.getWidth() - 4.0f, 14.0f),
                           juce::Justification::centredLeft, false);
                if (tile.stack() && box.getHeight() >= 32.0f) {
                    g.setFont(theme::font(10.0f));
                    g.drawText(str(ui::stack_marks(tile, std::nullopt)),
                               juce::Rectangle<float>(box.getX() + 3.0f, box.getY() + 16.0f, box.getWidth() - 4.0f, 11.0f),
                               juce::Justification::centredLeft, false);
                }
            }
            if (tile.varispeed) {
                varispeed_mark(g, box, ink, false);
            }
            if (view_.holds(tile.root) && tile.root >= tile.key_lo && tile.root <= tile.key_hi && box.getHeight() >= 12.0f) {
                const float kx = static_cast<float>(ui::key_x(map, view_, tile.root));
                const float kw = static_cast<float>(ui::key_x(map, view_, tile.root + 1)) - kx;
                const float m = std::min(8.0f, std::max(3.0f, kw - 2.0f));
                g.setColour(ink);
                g.fillRect(kx + (kw - m) * 0.5f, box.getBottom() - m - 2.0f, m, m);
            }
        }
        // The overlaps, hatched (the dragged tile's are drawn over it).
        for (const auto& o : overlaps_) {
            if (dragged(o.a) || dragged(o.b)) {
                continue;
            }
            if (const auto r = ui::range_rect(map, view_, scale_, o.key_lo, o.key_hi, o.vel_lo, o.vel_hi)) {
                hatch(g, to_juce(*r).toFloat());
            }
        }
    }
    map_image_ = {image, tiles_rev_, view_, axis_, columns, rows, for_drag};
}

void KeymapEditorComponent::build_strip_image(int columns, int rows, float scale)
{
    juce::Image image(juce::Image::ARGB, columns, rows, true, juce::SoftwareImageType());
    {
        juce::Graphics g(image);
        g.addTransform(juce::AffineTransform::scale(scale));
        const auto& s = layout_.strip;
        g.setOrigin(-s.x, -s.y);
        g.setColour(theme::background);
        g.fillRect(to_juce(s));
        g.setFont(theme::font(10.0f));
        for (int k = view_.first; k <= view_.last(); ++k) {
            const int x0 = ui::key_x(s, view_, k);
            const int x1 = ui::key_x(s, view_, k + 1);
            if (is_black(k)) {
                g.setColour(g22);
                g.fillRect(x0, s.y, x1 - x0 - 1, s.h);
            }
            g.setColour(g40);
            g.fillRect(x1 - 1, s.y, 1, s.h);
            if (k % 12 == 0) {
                g.setColour(theme::green);
                g.drawText(str(ui::note_name(k)), juce::Rectangle<int>(x0 + 2, s.bottom() - 13, 40, 11),
                           juce::Justification::centredLeft, false);
            }
        }
        g.setColour(g40);
        g.fillRect(s.x, s.bottom() - 1, s.w, 1);
    }
    strip_image_ = {image, 0, view_, axis_, columns, rows};
}

void KeymapEditorComponent::build_overview_image(int columns, int rows, float scale)
{
    juce::Image image(juce::Image::ARGB, columns, rows, true, juce::SoftwareImageType());
    {
        juce::Graphics g(image);
        g.addTransform(juce::AffineTransform::scale(scale));
        const auto& o = layout_.overview;
        g.setOrigin(-o.x, -o.y);
        const auto whole = ui::wide_key_view(zones_);
        g.setColour(g40);
        for (const auto& t : tiles_) {
            const int lane = t.vel_lo > 84 ? 0 : t.vel_lo > 42 ? 1 : 2;
            const int x0 = ui::key_x(o, whole, t.key_lo);
            const int x1 = ui::key_x(o, whole, t.key_hi + 1);
            g.fillRect(x0, o.y + lane * 4, std::max(1, x1 - x0 - 1), 3);
        }
    }
    overview_image_ = {image, tiles_rev_, ui::wide_key_view(zones_), axis_, columns, rows};
}

void KeymapEditorComponent::update_wave(float scale)
{
    const auto& z = zones_[selected_];
    const auto& rect = layout_.wave;
    const int columns = std::max(1, juce::roundToInt(static_cast<float>(rect.w) * scale));
    const int rows = std::max(1, juce::roundToInt(static_cast<float>(rect.h) * scale));
    if (ui::zone_missing(z)) {
        wave_ = {};
        return;
    }
    if (wave_.sound == z.sample.get() && wave_.columns == columns && wave_.rows == rows && wave_.image.isValid()) {
        return;
    }
    const auto overview = peaks_.overview(z.sample);
    if (overview == nullptr) {
        if (wave_.sound != z.sample.get()) {
            wave_ = {};
            wave_.sound = z.sample.get(); // asked for; drawn once its pyramid comes
        }
        return;
    }
    const auto peaks = ui::column_peaks(*overview, 0.0, static_cast<double>(z.sample->frames()), columns);
    juce::Image image(juce::Image::ARGB, columns, rows, true, juce::SoftwareImageType());
    {
        const juce::Image::BitmapData px(image, juce::Image::BitmapData::writeOnly);
        const juce::PixelARGB ink = theme::green.getPixelARGB();
        const float mid = static_cast<float>(rows) * 0.5f;
        const float amp = std::max(1.0f, mid - 1.0f);
        for (int x = 0; x < columns && x < static_cast<int>(peaks.size()); ++x) {
            const auto& p = peaks[static_cast<std::size_t>(x)];
            const int y0 = std::clamp(static_cast<int>(mid - std::clamp(p.hi, -1.0f, 1.0f) * amp), 0, rows - 1);
            const int y1 = std::clamp(static_cast<int>(mid - std::clamp(p.lo, -1.0f, 1.0f) * amp), y0, rows - 1);
            for (int y = y0; y <= y1; ++y) {
                *reinterpret_cast<juce::PixelARGB*>(px.getPixelPointer(x, y)) = ink;
            }
        }
    }
    wave_ = {z.sample.get(), columns, rows, image};
    repaint(to_juce(layout_.wave));
}

// ---------------------------------------------------------------------------
// Painting

void KeymapEditorComponent::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    if (!open_ || zones_.empty()) {
        return;
    }
    update_images();
    const auto clip = g.getClipBounds();
    // The header.
    if (clip.intersects(to_juce(layout_.header))) {
        text(g, str(ui::keymap_title(slot_, name_.toStdString(), zones_.size(), layout_.compact)), to_juce(layout_.title),
             theme::green, layout_.compact ? 16.0f : 20.0f);
        text(g, str(ui::keymap_info(overlaps_.size(), missing_, layout_.compact)), to_juce(layout_.info),
             theme::lavender, layout_.compact ? 11.0f : 12.0f);
        if (layout_.compact) {
            const auto& d = layout_.rect(KeymapCtl::view_down);
            const auto& u = layout_.rect(KeymapCtl::view_up);
            const juce::Rectangle<int> r(d.right() + 4, d.y + km::label_h, u.x - d.right() - 8, 44);
            g.setColour(theme::green);
            g.drawRect(r, 1);
            text(g, str(ui::note_name(view_.first) + "-" + ui::note_name(view_.last())), r, theme::green, 13.0f,
                 juce::Justification::centred);
        }
    }
    paint_labels(g);
    // The overview (compact): the whole keymap, the keys in view framed.
    if (layout_.compact && overview_image_.image.isValid() && clip.intersects(to_juce(layout_.overview).expanded(0, 2))) {
        const auto& o = layout_.overview;
        g.drawImage(overview_image_.image, to_juce(o).toFloat());
        const auto whole = ui::wide_key_view(zones_);
        if (const auto t = selected_tile()) {
            const auto& tile = tiles_[*t];
            const int lane = tile.vel_lo > 84 ? 0 : tile.vel_lo > 42 ? 1 : 2;
            const int x0 = ui::key_x(o, whole, tile.key_lo);
            const int x1 = ui::key_x(o, whole, tile.key_hi + 1);
            g.setColour(theme::green);
            g.fillRect(x0, o.y + lane * 4, std::max(1, x1 - x0 - 1), 3);
        }
        const int x0 = ui::key_x(o, whole, view_.first);
        const int x1 = ui::key_x(o, whole, view_.last() + 1);
        g.setColour(theme::lavender);
        g.drawRect(juce::Rectangle<int>(x0, o.y - 1, std::max(2, x1 - x0), o.h + 2), 1);
    }
    // The map: the cached tiles, then what is selected or sounding over them.
    const auto map_area =
        juce::Rectangle<int>(layout_.gutter.x, layout_.map.y, layout_.map.right() - layout_.gutter.x, layout_.map.h);
    if (clip.intersects(map_area)) {
        g.drawImage(map_image_.image, map_area.toFloat());
        paint_map_overlay(g);
        g.setColour(theme::green);
        g.fillRect(layout_.map.x, layout_.map.bottom() - 1, layout_.map.w, 1);
    }
    // The key strip.
    if (clip.intersects(to_juce(layout_.strip).getUnion(to_juce(layout_.strip_gutter)))) {
        g.drawImage(strip_image_.image, to_juce(layout_.strip).toFloat());
        paint_strip_overlay(g);
        const auto& sg = layout_.strip_gutter;
        text(g, "KEYS", {sg.x, sg.y + 6, sg.w, 14}, theme::green, 12.0f);
        text(g, "TAP " + str(ui::aud_vel_text(aud_vel_)), {sg.x, sg.y + 22, sg.w, 12}, theme::green, 10.0f);
    }
    // The selected zone's wave, its tabs and readout.
    if (clip.intersects(to_juce(layout_.wave).getUnion(to_juce(layout_.tabs)).getUnion(to_juce(layout_.readout)))) {
        paint_wave(g);
    }
    // The shared row's label (wide).
    if (!layout_.shared_label.empty() && clip.intersects(to_juce(layout_.shared_label))) {
        const auto& r = layout_.shared_label;
        g.setColour(theme::lavender);
        g.fillRect(r.x, r.y + 8, 3, r.h - 8);
        text(g, "SHARED", {r.x + 10, r.y + 12, r.w - 10, 18}, theme::lavender, 14.0f);
        text(g, "ALL " + juce::String(static_cast<int>(zones_.size())) + " ZONES", {r.x + 10, r.y + 32, r.w - 10, 14},
             theme::lavender, 11.0f);
    }
    // The drop's question, over the map (its buttons are children).
    if (drop_ && clip.intersects(drop_box_)) {
        paint_drop(g);
    }
}

void KeymapEditorComponent::demo_drag(double now_ms)
{
    if (!open_ || zones_.empty() || layout_.map.empty()) {
        return;
    }
    if (!demo_drag_) {
        // The selected zone's Key Hi edge, grabbed at its middle.
        demo_drag_ = true;
        const auto sel = selected_tile();
        if (!sel) {
            return;
        }
        const auto r = tile_bounds(*sel);
        const juce::Point<int> at(r.getRight(), r.getCentreY());
        drag_ = Drag{true, ui::ZoneEdge::key_hi, ui::ZoneMarker::none, tiles_[*sel].zones, zones_, at, false, -1, -1,
                     next_gesture_++};
    }
    if (!drag_) {
        return;
    }
    // Three keys out and back, a key every 100 ms or so.
    const auto& b = drag_->base[drag_->members.front()];
    const int key = std::clamp(b.key_hi + static_cast<int>(std::lround(3.0 * std::sin(now_ms / 300.0))) + 1, 1, 128);
    const int x = ui::key_x(layout_.map, view_, std::min(key, view_.last() + 1));
    drag_to({x, drag_->from.y + (drag_->moved ? 0 : 6)}, false);
}

void KeymapEditorComponent::paint_labels(juce::Graphics& g) const
{
    // The label lines of taps and ON squares (the knobs and choices draw their own).
    for (std::size_t i = 0; i < ui::keymap_ctl_count; ++i) {
        const auto c = static_cast<KeymapCtl>(i);
        const auto& r = layout_.rects[i];
        const auto& spec = ui::keymap_ctl_spec(c);
        if (r.empty() || !parent_labels(spec.kind)) {
            continue;
        }
        juce::String label = str(spec.label);
        if (c == KeymapCtl::page) {
            label = str(ui::keymap_page_name(static_cast<ui::KeymapPage>(page_)));
        }
        if (label.isEmpty()) {
            continue;
        }
        const bool lav = c == KeymapCtl::page && static_cast<ui::KeymapPage>(page_) == ui::KeymapPage::shared;
        text(g, label, {r.x, r.y, r.w, km::label_h}, lav ? theme::lavender : theme::green, 12.0f);
    }
}

void KeymapEditorComponent::paint_tile(juce::Graphics& g, std::size_t t, bool selected, bool lit) const
{
    const auto r = ui::tile_rect(layout_.map, view_, scale_, tiles_[t]);
    if (!r) {
        return;
    }
    const auto& tile = tiles_[t];
    const auto box = to_juce(*r).toFloat().reduced(1.0f);
    juce::Colour fill = theme::green;
    juce::Colour ink = theme::background;
    float border = 2.0f;
    juce::Colour edge = theme::green;
    if (lit) {
        fill = theme::lavender;
        border = selected ? 4.0f : 1.0f;
        edge = selected ? theme::green : theme::lavender;
    }
    g.setColour(fill);
    g.fillRect(box);
    g.setColour(edge);
    g.drawRect(box, border);
    if (box.getWidth() >= 24.0f && box.getHeight() >= 18.0f) {
        g.setFont(theme::font(12.0f));
        text_cache::draw(g, str(ui::note_name(tile.root)),
                         juce::Rectangle<float>(box.getX() + 4.0f, box.getY() + 2.0f, box.getWidth() - 6.0f, 14.0f),
                         juce::Justification::centredLeft, false, ink);
        if (tile.stack() && box.getHeight() >= 32.0f) {
            std::optional<std::size_t> shown;
            if (selected && tile.holds(selected_)) {
                shown = selected_;
            } else {
                for (const auto z : tile.zones) {
                    if (z < sounding_.size() && sounding_[z]) {
                        shown = z;
                    }
                }
            }
            g.setFont(theme::font(10.0f));
            text_cache::draw(g, str(ui::stack_marks(tile, shown)),
                             juce::Rectangle<float>(box.getX() + 4.0f, box.getY() + 16.0f, box.getWidth() - 6.0f, 11.0f),
                             juce::Justification::centredLeft, false, ink);
        }
    }
    if (tile.varispeed) {
        varispeed_mark(g, box, ink, true);
    }
    if (view_.holds(tile.root) && tile.root >= tile.key_lo && tile.root <= tile.key_hi && box.getHeight() >= 12.0f) {
        const auto& map = layout_.map;
        const float kx = static_cast<float>(ui::key_x(map, view_, tile.root));
        const float kw = static_cast<float>(ui::key_x(map, view_, tile.root + 1)) - kx;
        const float m = std::min(8.0f, std::max(3.0f, kw - 2.0f));
        g.setColour(ink);
        g.fillRect(kx + (kw - m) * 0.5f, box.getBottom() - m - 3.0f, m, m);
    }
}

void KeymapEditorComponent::paint_map_overlay(juce::Graphics& g) const
{
    g.saveState();
    g.reduceClipRegion(to_juce(layout_.map));
    const auto sel = selected_tile();
    std::vector<std::size_t> drawn;
    // A picked group (LAYER, STACK): outlined (issue #202).
    if (pick_ != ui::KeymapPick::zone) {
        const auto p = picked();
        for (std::size_t t = 0; t < tiles_.size(); ++t) {
            if (sel && *sel == t) {
                continue;
            }
            bool in = false;
            for (const auto z : tiles_[t].zones) {
                in = in || std::find(p.begin(), p.end(), z) != p.end();
            }
            if (const auto r = ui::tile_rect(layout_.map, view_, scale_, tiles_[t]); in && r) {
                const auto box = to_juce(*r).toFloat().reduced(1.0f);
                g.setColour(g22);
                g.fillRect(box);
                g.setColour(theme::green);
                g.drawRect(box, 2.0f);
            }
        }
    }
    for (std::size_t t = 0; t < tiles_.size(); ++t) {
        bool lit = false;
        for (const auto z : tiles_[t].zones) {
            lit = lit || (z < sounding_.size() && sounding_[z]);
        }
        if (lit && (!sel || *sel != t)) {
            paint_tile(g, t, false, true);
            drawn.push_back(t);
        }
    }
    if (sel) {
        bool lit = false;
        for (const auto z : tiles_[*sel].zones) {
            lit = lit || (z < sounding_.size() && sounding_[z]);
        }
        paint_tile(g, *sel, true, lit);
        drawn.push_back(*sel);
    }
    // The overlaps of the tiles drawn over stay hatched on top.
    for (const auto& o : overlaps_) {
        if (std::find(drawn.begin(), drawn.end(), o.a) != drawn.end() ||
            std::find(drawn.begin(), drawn.end(), o.b) != drawn.end()) {
            if (const auto r = ui::range_rect(layout_.map, view_, scale_, o.key_lo, o.key_hi, o.vel_lo, o.vel_hi)) {
                hatch(g, to_juce(*r).toFloat());
            }
        }
    }
    g.restoreState();
}

void KeymapEditorComponent::paint_strip_overlay(juce::Graphics& g) const
{
    const auto& s = layout_.strip;
    // Keys sounding (and the one held here) lavender.
    const auto lit_key = [&](int k) {
        const auto r = key_bounds(k);
        if (r.isEmpty()) {
            return;
        }
        g.setColour(theme::lavender);
        g.fillRect(r.withTrimmedRight(1));
        if (k % 12 == 0) {
            g.setFont(theme::font(10.0f));
            text_cache::draw(g, str(ui::note_name(k)), juce::Rectangle<int>(r.getX() + 2, s.bottom() - 13, 40, 11),
                             juce::Justification::centredLeft, false, theme::background);
        }
    };
    for (const int k : sounding_keys_) {
        lit_key(k);
    }
    if (strip_key_ >= 0) {
        lit_key(strip_key_);
    }
    const auto& z = zones_[selected_];
    // The selected zone's range bar.
    {
        const int lo = std::max<int>(z.key_lo, view_.first);
        const int hi = std::min<int>(z.key_hi, view_.last());
        if (lo <= hi) {
            const int x0 = ui::key_x(s, view_, lo);
            const int x1 = ui::key_x(s, view_, hi + 1);
            g.setColour(theme::green);
            g.fillRect(x0, s.y, x1 - x0 - 1, 5);
        }
    }
    // Its layer's roots: a dot each, its own larger.
    for (const auto& t : tiles_) {
        if (t.vel_lo != z.vel_lo || t.vel_hi != z.vel_hi || !view_.holds(t.root)) {
            continue;
        }
        const bool own = t.holds(selected_);
        const int d = own ? 10 : 6;
        const int x0 = ui::key_x(s, view_, t.root);
        const int x1 = ui::key_x(s, view_, t.root + 1);
        g.setColour(own ? theme::green : g40);
        g.fillRect((x0 + x1) / 2 - d / 2, s.y + (own ? 9 : 11), d, d);
    }
}

void KeymapEditorComponent::paint_wave(juce::Graphics& g) const
{
    const auto& z = zones_[selected_];
    const auto w = ui::zone_wave(z);
    const auto& r = layout_.wave;
    const auto wr = to_juce(r);
    g.setColour(g40);
    g.fillRect(r.x, r.y, r.w, 1);
    g.fillRect(r.x, r.bottom() - 1, r.w, 1);
    const auto fx = [&](double frame) {
        return static_cast<float>(ui::frame_x(r, std::max<std::int64_t>(1, w.frames), frame));
    };
    if (ui::zone_missing(z)) {
        g.setColour(theme::alarm);
        theme::dashed_frame(g, wr.toFloat().reduced(1.0f), 4.0f, 3.0f, 2.0f);
        text(g, "SAMPLE MISSING", wr, theme::alarm, 14.0f, juce::Justification::centred);
    } else if (wave_.image.isValid() && wave_.sound == z.sample.get()) {
        g.drawImage(wave_.image, wr.toFloat());
        // Outside S..E darker.
        g.setColour(theme::background.withAlpha(0.6f));
        g.fillRect(juce::Rectangle<float>(static_cast<float>(r.x), static_cast<float>(r.y), fx(static_cast<double>(w.start)) - static_cast<float>(r.x), static_cast<float>(r.h)));
        g.fillRect(juce::Rectangle<float>(fx(static_cast<double>(w.end)), static_cast<float>(r.y), static_cast<float>(r.right()) - fx(static_cast<double>(w.end)),
                                          static_cast<float>(r.h)));
        if (w.loop) {
            const float l0 = fx(static_cast<double>(w.loop_start));
            const float l1 = fx(static_cast<double>(w.loop_end));
            g.setColour(theme::green);
            g.fillRect(juce::Rectangle<float>(l0, static_cast<float>(r.y), std::max(1.0f, l1 - l0), 5.0f));
            const float xf = fx(static_cast<double>(w.loop_end) - w.crossfade_frames);
            juce::Path wedge;
            wedge.addTriangle(xf, static_cast<float>(r.y) + 5.0f, l1, static_cast<float>(r.y) + 5.0f, l1,
                              static_cast<float>(r.bottom()));
            g.setColour(theme::lavender.withAlpha(0.35f));
            g.fillPath(wedge);
            g.setColour(theme::green);
            g.fillRect(juce::Rectangle<float>(l0, static_cast<float>(r.y), 1.0f, static_cast<float>(r.h)));
            g.fillRect(juce::Rectangle<float>(l1 - 1.0f, static_cast<float>(r.y), 1.0f, static_cast<float>(r.h)));
        }
        g.setColour(theme::green);
        g.fillRect(juce::Rectangle<float>(fx(static_cast<double>(w.end)) - 1.0f, static_cast<float>(r.y), 2.0f,
                                          static_cast<float>(r.h)));
        if (playhead_frame_ >= 0.0) {
            g.setColour(theme::lavender);
            g.fillRect(juce::Rectangle<float>(fx(playhead_frame_) - 1.5f, static_cast<float>(r.y), 3.0f,
                                              static_cast<float>(r.h)));
            const juce::Rectangle<int> tag(r.right() - 96, r.y + 6, 92, 18);
            g.fillRect(tag);
            text(g, "SOUNDING", tag, theme::background, 12.0f, juce::Justification::centred);
        }
    }
    // The tabs: S and E filled, the loop's L hollow; dragged (issue #202),
    // the one held lavender.
    const auto& t = layout_.tabs;
    const auto held = drag_ && !drag_->edge ? drag_->marker : ui::ZoneMarker::none;
    const auto tab = [&](double frame, const juce::String& word, bool filled, ui::ZoneMarker m) {
        const auto b = to_juce(ui::zone_tab_rect(t, r, w.frames, frame));
        const juce::Colour ink = m == held ? theme::lavender : theme::green;
        g.setColour(filled || m == held ? ink : theme::background);
        g.fillRect(b);
        g.setColour(ink);
        g.drawRect(b, 1);
        text(g, word, b, filled || m == held ? theme::background : ink, 13.0f, juce::Justification::centred);
    };
    if (!ui::zone_missing(z)) {
        tab(static_cast<double>(w.start), "S", true, ui::ZoneMarker::start);
        tab(static_cast<double>(w.end), "E", true, ui::ZoneMarker::end);
        if (w.loop) { // on top: a tie grabs the loop's
            tab(static_cast<double>(w.loop_start), "L", false, ui::ZoneMarker::loop_start);
            tab(static_cast<double>(w.loop_end), "L", false, ui::ZoneMarker::loop_end);
        }
    }
    const auto ro = ui::zone_readout(zones_, tiles_, overlaps_, selected_);
    const auto& rr = layout_.readout;
    const auto ro_text = str(ro.text);
    g.setFont(theme::font(12.0f));
    const int tw = std::min(rr.w, juce::roundToInt(text_cache::width(theme::font(12.0f), ro_text)) + 2);
    text(g, ro_text, {rr.x, rr.y, tw, rr.h}, theme::green, 12.0f);
    if (!ro.warning.empty()) {
        text(g, str(ro.warning), {rr.x + tw, rr.y, std::max(0, rr.w - tw), rr.h}, theme::alarm, 12.0f);
    }
}

void KeymapEditorComponent::paintOverChildren(juce::Graphics& g)
{
    if (!learning() || !open_) {
        return;
    }
    for (std::size_t i = 0; i < ui::keymap_ctl_count; ++i) {
        const auto& r = layout_.rects[i];
        if (r.empty()) {
            continue;
        }
        const auto name = ui::keymap_action_name(static_cast<KeymapCtl>(i));
        learn_box(g, to_juce(r), learn_tag(name), learn_->marked(name));
    }
}

} // namespace pun::app
