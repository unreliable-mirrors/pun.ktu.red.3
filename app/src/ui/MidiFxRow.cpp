// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "MidiFxRow.h"

#include "TextCache.h"
#include "Theme.h"

#include <algorithm>
#include <cmath>

namespace pun::app {

namespace {

using engine::MidiFxType;
using ui::FxCtlKind;
using Mode = ui::MidiFxRowUi::Mode;

juce::String str(const std::string& s)
{
    return juce::String(juce::CharPointer_UTF8(s.data()), s.size());
}

juce::String str(std::string_view s)
{
    return juce::String(juce::CharPointer_UTF8(s.data()), s.size());
}

juce::String utf8(const char* s)
{
    return juce::String(juce::CharPointer_UTF8(s));
}

juce::Rectangle<int> to_juce(const ui::Rect& r)
{
    return {r.x, r.y, r.w, r.h};
}


void no_focus(juce::Component& c)
{
    c.setWantsKeyboardFocus(false);
    c.setMouseClickGrabsKeyboardFocus(false);
}

void dashed_rect(juce::Graphics& g, juce::Rectangle<float> r, float on, float off)
{
    theme::dashed_frame(g, r, on, off, 1.0f); // filled, not stroked (issue #96)
}

// The learn tag at a part's bottom right, and the 3 px frame of the one
// waiting for a MIDI control (as SHAPE's, 0052).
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
    g.setColour(tag.isNotEmpty() ? theme::lavender : theme::background);
    g.fillRect(box);
    if (tag.isEmpty()) {
        g.setColour(theme::lavender);
        g.drawRect(box, 1);
    }
    text_cache::draw(g, label, box, juce::Justification::centred, false,
                     tag.isNotEmpty() ? theme::background : theme::lavender);
}

juce::String slot_name(std::size_t slot, MidiFxType type)
{
    return "FX " + juce::String(static_cast<int>(slot) + 1) + " " + str(ui::midi_fx_name(type));
}

} // namespace

// ---------------------------------------------------------------------------
// FxPart

FxPart::FxPart(MidiFxRowComponent& owner, Kind kind, int index) : owner_(owner), kind_(kind), index_(index)
{
    setOpaque(true);
}

void FxPart::paint(juce::Graphics& g)
{
    owner_.paint_part(g, *this);
}

void FxPart::set_look(const juce::String& look)
{
    if (look != look_) {
        look_ = look;
        repaint();
    }
}

void FxPart::pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release)
{
    owner_.part_released(*this, release, e.getPosition());
}

// ---------------------------------------------------------------------------
// The row

MidiFxRowComponent::MidiFxRowComponent(ui::ViewModel& model)
    : model_(model), colour_(theme::green), detail_(*this)
{
    no_focus(*this);
    setOpaque(true);
    chain_ = std::make_unique<FxPart>(*this, FxPart::Kind::chain);
    addChildComponent(*chain_);
    for (std::size_t i = 0; i < ui::midi_fx_slots; ++i) {
        tiles_[i] = std::make_unique<FxPart>(*this, FxPart::Kind::tile, static_cast<int>(i));
        tiles_[i]->on_edit = [this, i] { part_long_pressed(*tiles_[i]); };
        addChildComponent(*tiles_[i]);
    }
    add_ = std::make_unique<FxPart>(*this, FxPart::Kind::add);
    addChildComponent(*add_);
    for (std::size_t k = 0; k < picks_.size(); ++k) {
        picks_[k] = std::make_unique<FxPart>(*this, FxPart::Kind::pick, static_cast<int>(k));
        addChildComponent(*picks_[k]);
    }
    cancel_ = std::make_unique<FxPart>(*this, FxPart::Kind::cancel);
    addChildComponent(*cancel_);
    {
        juce::StringArray actions; // COPY, PASTE: issue #234
        for (std::size_t a = 0; a < ui::midi_fx_edit_count; ++a) {
            actions.add(str(ui::midi_fx_edit_name(static_cast<ui::MidiFxEdit>(a))));
        }
        strip_.set_actions(actions);
    }
    strip_.on_action = [this](int a) { edit_action(a); };
    strip_.on_delete = [this] {
        const auto slot = ui_.strip_slot();
        if (model_.remove_midi_fx(track(), slot)) {
            ui_.removed(slot);
        }
        after_change();
    };
    strip_.on_done = [this] {
        ui_.back();
        after_change();
    };
    addChildComponent(strip_);
    // Issue #234: + ADD's PASTE; the note box (taps pass to the tiles under
    // it) and UNDO, over the row's tiles.
    paste_add_ = std::make_unique<FxPart>(*this, FxPart::Kind::paste);
    addChildComponent(*paste_add_);
    note_ = std::make_unique<FxPart>(*this, FxPart::Kind::note);
    note_->setInterceptsMouseClicks(false, false);
    addChildComponent(*note_);
    undo_ = std::make_unique<FxPart>(*this, FxPart::Kind::undo);
    addChildComponent(*undo_);
    // Issue #446 (ADR 0469): PRINT, two steps as the bin, with its word.
    print_.set_word("PRINT");
    print_.set_bin(false);
    print_.set_colour(colour_);
    print_.on_delete = [this] { print_fx(); };
    addChildComponent(print_);
}

MidiFxRowComponent::~MidiFxRowComponent() = default;

FxPart& MidiFxRowComponent::part(FxPart::Kind kind, int index) noexcept
{
    switch (kind) {
    case FxPart::Kind::chain: return *chain_;
    case FxPart::Kind::tile: return *tiles_[static_cast<std::size_t>(index)];
    case FxPart::Kind::add: return *add_;
    case FxPart::Kind::pick: return *picks_[static_cast<std::size_t>(index)];
    case FxPart::Kind::paste: return *paste_add_;
    case FxPart::Kind::note: return *note_;
    case FxPart::Kind::undo: return *undo_;
    case FxPart::Kind::cancel: break;
    }
    return *cancel_;
}

std::size_t MidiFxRowComponent::track() const noexcept
{
    const auto t = model_.midi_fx().track;
    return t < ui::max_tracks ? t : model_.state().selected;
}

void MidiFxRowComponent::set_mapping(const engine::Mapping* mapping)
{
    mapping_ = mapping;
    learn_key_.clear();
}

void MidiFxRowComponent::set_colour(juce::Colour colour)
{
    if (colour != colour_) {
        colour_ = colour;
        for (auto* c : std::initializer_list<Control*>{&strip_.done_button(), &strip_.delete_button(), &print_}) {
            c->set_colour(colour);
        }
        laid_strip_ = ~std::size_t{0}; // the strip takes the colour again
        repaint();
        refresh();
    }
}

void MidiFxRowComponent::set_keys(std::vector<std::uint8_t> held)
{
    keys_ = std::move(held);
}

void MidiFxRowComponent::show_demo(const ui::MidiFxDemo& demo)
{
    if (demo.clipboard) {
        // Issue #234: an ARP at UP-DN, 2 OCT, Gate 75% on the clipboard.
        auto s = ui::midi_fx_defaults(*demo.clipboard);
        if (s.type == MidiFxType::arp) {
            s.params.values[engine::ArpMidiEffect::mode] = static_cast<float>(engine::ArpMidiEffect::up_down);
            s.params.values[engine::ArpMidiEffect::octaves] = 2.0f;
            s.params.values[engine::ArpMidiEffect::gate] = 0.75f;
        }
        clipboard_ = ui::MidiFxClip{s, {}};
        demo_paste_ = demo.paste_at;
    }
    const auto n = count();
    if (demo.open && *demo.open < n) {
        ui_.tap_body(*demo.open);
    }
    if (demo.mode == Mode::add) {
        ui_.tap_add(n);
    } else if (demo.mode == Mode::edit || demo.mode == Mode::replace) {
        ui_.long_press(demo.strip);
        if (demo.mode == Mode::replace) {
            ui_.replace();
        }
    }
    after_change();
    demo_arm_print_ = demo.print_armed; // issue #446: armed once it shows (the next tick)
}

// ---------------------------------------------------------------------------
// Per frame

void MidiFxRowComponent::tick(std::uint32_t, double now_ms)
{
    now_ms_ = now_ms;
    // Issue #234: another track shown forgets the touched slot and the note.
    if (track() != shown_track_) {
        if (shown_track_ != ~std::size_t{0}) {
            ui_.forget();
        }
        shown_track_ = track();
    }
    if (demo_paste_) { // pasted on the first tick; the note, UNDO and the flash held
        const auto slot = *demo_paste_;
        demo_paste_.reset();
        demo_hold_ = true;
        (void)paste_fx(slot);
    }
    const auto flash = ui_.flash();
    (void)ui_.expire(now_ms, learning() || demo_hold_);
    if (demo_hold_ && flash && !ui_.flash()) {
        ui_.pasted(*flash, chain().slots[*flash].type, track(), ui_.note(), now_ms); // the demo's flash held
    }
    after_change();
    if (demo_arm_print_ && print_.isVisible()) { // issue #446: the demo's PRINT armed (held)
        if (print_.state() != ui::TwoStepDelete::State::armed) {
            print_.arm();
        }
    }
}

void MidiFxRowComponent::after_change()
{
    const auto n = count();
    ui_.validate(n);
    ui_.validate_paste(chain()); // issue #234
    const auto t = track();
    static const std::array<ui::MidiFxStepView, ui::midi_fx_slots> no_steps{};
    auto steps = t < ui::max_tracks ? model_.state().tracks[t].fx_steps : no_steps;
    for (std::size_t i = 0; i < ui::midi_fx_slots; ++i) {
        // Issue #306: an ARP whose source went empty or OFF plays nothing (its last step was never ended).
        steps[i].playing = steps[i].playing && !ui::midi_fx_resting(chain().slots[i], modulators());
    }
    flow_ = ui::midi_fx_flow(chain(), steps, keys_);
    for (std::size_t i = 0; i < ui::midi_fx_slots; ++i) {
        hints_[i] = i < n ? ui::midi_fx_glide_hint(chain(), i) : std::string{};
        looks_[i] = i < n ? ui::midi_fx_tile_look(chain().slots[i], steps[i], flow_.in[i], flow_.out[i],
                                                  ui_.open() && *ui_.open() == i, chain().bypass, hints_[i],
                                                  modulators())
                          : ui::MidiFxTileLook{};
    }
    const bool open = detail_open();
    if (n != laid_count_ || ui_.mode() != laid_mode_ || ui_.strip_slot() != laid_strip_ || clip_type() != laid_clip_ ||
        print_shown() != laid_print_) {
        apply_layout();
    }
    place_note(); // issue #234
    refresh();
    if (open) {
        const auto slot = *ui_.open();
        detail_.update(slot, chain().slots[slot], steps[slot], flow_.in[slot], flow_.out[slot], colour_,
                       hints_[slot]);
    }
    if (open != laid_open_) {
        laid_open_ = open;
        if (on_detail_changed) {
            on_detail_changed();
        }
    }
    const auto key = learn_key();
    if (key != learn_key_) {
        learn_key_ = key;
        apply_learn_mode();
        detail_.learn_changed();
        repaint();
    }
}

void MidiFxRowComponent::resized()
{
    apply_layout();
}

void MidiFxRowComponent::apply_layout()
{
    const auto n = count();
    const auto mode = ui_.mode();
    const bool print = print_shown(); // issue #446
    layout_ = ui::layout_midi_fx_row(getWidth(), n, print);
    // Issue #234: + ADD (not REPLACE) shows PASTE first while the clipboard holds an effect.
    const bool paste = mode == Mode::add && clipboard_.has_value();
    add_layout_ = ui::layout_midi_fx_add(getWidth(), paste);
    paste_add_->setBounds(to_juce(add_layout_.paste));
    paste_add_->setVisible(paste);
    const bool row = mode == Mode::row;
    const bool add = mode == Mode::add || mode == Mode::replace;
    const bool edit = mode == Mode::edit;
    chain_->setBounds(to_juce(layout_.chain));
    chain_->setVisible(row);
    for (std::size_t i = 0; i < ui::midi_fx_slots; ++i) {
        tiles_[i]->setBounds(to_juce(layout_.tiles[i]));
        tiles_[i]->setVisible(row && i < n);
    }
    add_->setBounds(to_juce(layout_.add));
    add_->setVisible(row && !layout_.add.empty());
    print_.setBounds(to_juce(layout_.print));
    const bool print_visible = row && !layout_.print.empty();
    if (!print_visible && print_.state() == ui::TwoStepDelete::State::armed) {
        print_.reset(); // hidden (no clip, BYPASS, nothing printable, a strip open): disarmed
    }
    print_.setVisible(print_visible);
    laid_print_ = print;
    for (std::size_t k = 0; k < picks_.size(); ++k) {
        picks_[k]->setBounds(to_juce(add_layout_.types[k]));
        picks_[k]->setVisible(add);
    }
    cancel_->setBounds(to_juce(add_layout_.cancel));
    cancel_->setVisible(add);
    if (edit) {
        const auto slot = ui_.strip_slot();
        const auto type = slot < n ? chain().slots[slot].type : MidiFxType::none;
        if (slot != laid_strip_ || laid_mode_ != Mode::edit) {
            strip_.set_target(slot_name(slot, type), colour_);
        }
        const auto available = ui::midi_fx_edit_available(slot, n, clip_type());
        for (std::size_t a = 0; a < ui::midi_fx_edit_count; ++a) {
            if (auto* b = strip_.action(static_cast<int>(a))) {
                b->set_text(str(ui::midi_fx_edit_name(static_cast<ui::MidiFxEdit>(a), clip_type()))); // PASTE ARP
                b->set_unavailable(str(available.reason[a]));
            }
        }
        strip_.setBounds(getLocalBounds());
        strip_.resized(); // a button's width follows its name
    }
    strip_.setVisible(edit);
    laid_clip_ = clip_type();
    laid_count_ = n;
    laid_mode_ = mode;
    laid_strip_ = ui_.strip_slot();
    refresh();
    repaint();
}

juce::String MidiFxRowComponent::look_of(const FxPart& part) const
{
    juce::String k;
    k << static_cast<int>(colour_.getARGB()) << "|" << part.getWidth() << "x" << part.getHeight() << "|";
    switch (part.kind()) {
    case FxPart::Kind::chain: k << (chain().bypass ? "bypass" : "on"); break;
    case FxPart::Kind::tile: {
        const auto& l = looks_[static_cast<std::size_t>(part.index())];
        k << str(l.name) << "|" << str(l.settings) << "|" << str(l.now) << "|" << (l.on ? 1 : 0) << (l.open ? 1 : 0)
          << (l.bypassed ? 1 : 0) << (l.latch ? 1 : 0) << (l.armed ? 1 : 0) << "|" << l.steps << "|" << l.step << "|"
          << str(l.tag) << "|f" << (ui_.flash() == static_cast<std::size_t>(part.index()) ? 1 : 0); // issue #234
        break;
    }
    case FxPart::Kind::paste: k << static_cast<int>(clip_type()); break; // issue #234
    case FxPart::Kind::note: k << note_text(); break;
    case FxPart::Kind::undo: k << (undo_available() ? "on" : "off"); break;
    case FxPart::Kind::pick:
    case FxPart::Kind::add:
    case FxPart::Kind::cancel: break;
    }
    return k;
}

void MidiFxRowComponent::refresh()
{
    chain_->set_look(look_of(*chain_));
    for (auto& t : tiles_) {
        t->set_look(look_of(*t));
    }
    add_->set_look(look_of(*add_));
    for (auto& p : picks_) {
        p->set_look(look_of(*p));
    }
    cancel_->set_look(look_of(*cancel_));
    for (auto* p : {paste_add_.get(), note_.get(), undo_.get()}) { // issue #234
        if (p->isVisible()) {
            p->set_look(look_of(*p));
        }
    }
}

// ---------------------------------------------------------------------------
// Gestures

void MidiFxRowComponent::part_released(const FxPart& part, ui::PressGesture::Release release, juce::Point<int> at)
{
    if (release != ui::PressGesture::Release::tap) {
        return;
    }
    const auto t = track();
    const auto n = count();
    switch (part.kind()) {
    case FxPart::Kind::chain: (void)model_.set_midi_fx_bypass(t, !chain().bypass); break;
    case FxPart::Kind::tile: {
        const auto slot = static_cast<std::size_t>(part.index());
        if (slot >= n) {
            break;
        }
        if (at.x < ui::midi_fx_row::on_w) {
            (void)model_.set_midi_fx_on(t, slot, !chain().slots[slot].on); // the ON square
            ui_.touched(slot);
        } else {
            ui_.tap_body(slot);
        }
        break;
    }
    case FxPart::Kind::add: ui_.tap_add(n); break;
    case FxPart::Kind::paste: (void)paste_fx(n); break;  // issue #234: + ADD's PASTE fills the next slot
    case FxPart::Kind::undo: (void)undo_paste(); break;
    case FxPart::Kind::note: break;
    case FxPart::Kind::pick: {
        const auto type = ui::midi_fx_addable[static_cast<std::size_t>(part.index())];
        if (ui_.mode() == Mode::replace) {
            const auto slot = ui_.strip_slot();
            if (model_.replace_midi_fx(t, slot, type)) {
                ui_.replaced(slot);
            }
        } else if (const auto slot = model_.add_midi_fx(t, type)) {
            ui_.added(*slot);
        }
        break;
    }
    case FxPart::Kind::cancel: ui_.back(); break;
    }
    after_change();
}

void MidiFxRowComponent::part_long_pressed(const FxPart& part)
{
    if (part.kind() == FxPart::Kind::tile && static_cast<std::size_t>(part.index()) < count()) {
        ui_.long_press(static_cast<std::size_t>(part.index()));
        after_change();
    }
}

void MidiFxRowComponent::edit_action(int action)
{
    const auto t = track();
    const auto slot = ui_.strip_slot();
    switch (static_cast<ui::MidiFxEdit>(action)) {
    case ui::MidiFxEdit::move_left:
        if (model_.move_midi_fx(t, slot, -1)) {
            ui_.moved(slot, -1);
        }
        break;
    case ui::MidiFxEdit::move_right:
        if (model_.move_midi_fx(t, slot, +1)) {
            ui_.moved(slot, +1);
        }
        break;
    case ui::MidiFxEdit::duplicate:
        if (model_.duplicate_midi_fx(t, slot)) {
            ui_.duplicated(slot);
        }
        break;
    case ui::MidiFxEdit::replace: ui_.replace(); break;
    case ui::MidiFxEdit::copy: // issue #234: the strip closes, the note box says so
        if (copy_fx(slot)) {
            ui_.back();
        }
        break;
    case ui::MidiFxEdit::paste: (void)paste_fx(slot); break; // the row back, the note box says what went
    case ui::MidiFxEdit::count: break;
    }
    laid_strip_ = ~std::size_t{0}; // the strip's name again
    after_change();
}

void MidiFxRowComponent::write(std::size_t t, std::size_t slot, const ui::MidiFxWrites& writes)
{
    for (const auto& [index, value] : writes) {
        (void)model_.set_midi_fx_param(t, slot, index, value);
    }
}

void MidiFxRowComponent::detail_choice(std::size_t slot, std::size_t ctl, int index)
{
    if (slot < count()) {
        write(track(), slot, ui::midi_fx_set_choice(chain().slots[slot].type, ctl, index));
        ui_.touched(slot); // issue #234
        after_change();
    }
}

void MidiFxRowComponent::detail_value(std::size_t slot, std::size_t ctl, float value)
{
    if (slot < count()) {
        write(track(), slot, ui::midi_fx_set_value(chain().slots[slot].type, ctl, value));
        ui_.touched(slot);
        after_change();
    }
}

void MidiFxRowComponent::detail_tap(std::size_t slot, std::size_t ctl)
{
    if (slot < count()) {
        const auto& s = chain().slots[slot];
        write(track(), slot, ui::midi_fx_tap(s.type, ctl, s.params));
        ui_.touched(slot);
        after_change();
    }
}

void MidiFxRowComponent::perform(const ui::MidiFxAction& action, const engine::AppAction& app)
{
    using K = ui::MidiFxAction::Kind;
    const auto selected = track();
    const auto t = action.track.value_or(selected);
    const auto c = t == selected ? chain() : model_.track_midi_fx(t);
    const bool press = app.pressed && !app.continuous;
    const bool filled = action.slot < ui::midi_fx_slots && c.slots[action.slot].type != MidiFxType::none;
    if (filled && t == selected && (action.kind == K::on || action.kind == K::open || action.kind == K::control)) {
        ui_.touched(action.slot); // issue #234: a slot's control touches it
    }
    switch (action.kind) {
    case K::bypass:
        if (press) {
            (void)model_.set_midi_fx_bypass(t, !c.bypass);
        }
        break;
    case K::add:
        if (press && t == selected) {
            ui_.tap_add(count());
        }
        break;
    case K::on:
        if (press && filled) {
            (void)model_.set_midi_fx_on(t, action.slot, !c.slots[action.slot].on);
        }
        break;
    case K::open:
        if (press && filled && t == selected) {
            ui_.tap_body(action.slot);
        }
        break;
    case K::copy: // issue #234 (ADR 0270): the last-touched slot of the selected track
        if (press && ui_.last_touched()) {
            (void)copy_fx(*ui_.last_touched());
        }
        break;
    case K::paste: // there, with no strip open: over its effect, or into the empty slot at the end
        if (press && ui_.last_touched() && ui_.mode() == Mode::row) {
            (void)paste_fx(*ui_.last_touched());
        }
        break;
    case K::undo:
        if (press) {
            (void)undo_paste();
        }
        break;
    case K::print: // issue #446: a learned press arms PRINT; armed, confirms
        if (press && print_.isVisible()) {
            if (print_.state() == ui::TwoStepDelete::State::armed) {
                print_.confirm();
            } else {
                print_.arm();
            }
        }
        break;
    case K::control: {
        if (!filled) {
            break;
        }
        const auto& s = c.slots[action.slot];
        const auto learned = ui::midi_fx_control_index(s.type, action.key);
        if (!learned) {
            break; // that slot's effect has no such control
        }
        // Issue #437: the ARP's Rate on MOD picks the modulator.
        const std::optional<std::size_t> ctl = ui::midi_fx_acting_control(s.type, *learned, s.params);
        switch (ui::midi_fx_controls(s.type)[*ctl].kind) {
        case FxCtlKind::tile:
            if (app.continuous) {
                const float v = ui::from_normal(ui::midi_fx_ctl_value_spec(s.type, *ctl), app.value);
                write(t, action.slot, ui::midi_fx_set_value(s.type, *ctl, v));
            } else if (press && s.type == MidiFxType::arp && action.key == "rate") {
                // A learned press on the ARP's Rate: the next step (or modulator, on MOD).
                write(t, action.slot, ui::midi_fx_press_choice(s.type, *learned, s.params));
            }
            break;
        case FxCtlKind::choice:
            if (press) {
                write(t, action.slot, ui::midi_fx_press_choice(s.type, *ctl, s.params));
            }
            break;
        case FxCtlKind::tap:
            if (press) {
                write(t, action.slot, ui::midi_fx_tap(s.type, *ctl, s.params));
            }
            break;
        }
        break;
    }
    }
    after_change();
}

std::optional<float> MidiFxRowComponent::knob_normal(const ui::MidiFxAction& action) const
{
    if (action.kind != ui::MidiFxAction::Kind::control || action.slot >= ui::midi_fx_slots) {
        return std::nullopt;
    }
    const auto selected = track();
    const auto t = action.track.value_or(selected);
    std::optional<engine::MidiFxChainStatus> pinned;
    if (t != selected) {
        pinned = model_.track_midi_fx(t);
    }
    const auto& s = (pinned ? *pinned : chain()).slots[action.slot];
    if (s.type == MidiFxType::none) {
        return std::nullopt;
    }
    auto ctl = ui::midi_fx_control_index(s.type, action.key);
    if (ctl) {
        ctl = ui::midi_fx_acting_control(s.type, *ctl, s.params); // issue #437
    }
    if (!ctl || ui::midi_fx_controls(s.type)[*ctl].kind != FxCtlKind::tile) {
        return std::nullopt;
    }
    return ui::to_normal(ui::midi_fx_ctl_value_spec(s.type, *ctl), ui::midi_fx_ctl_state(s.type, *ctl, s.params).value);
}

std::optional<int> MidiFxRowComponent::choice_index(const ui::MidiFxAction& action) const
{
    using K = ui::MidiFxAction::Kind;
    if ((action.kind != K::on && action.kind != K::control) || action.slot >= ui::midi_fx_slots) {
        return std::nullopt;
    }
    const auto selected = track();
    const auto t = action.track.value_or(selected);
    std::optional<engine::MidiFxChainStatus> pinned;
    if (t != selected) {
        pinned = model_.track_midi_fx(t);
    }
    const auto& s = (pinned ? *pinned : chain()).slots[action.slot];
    if (s.type == MidiFxType::none) {
        return std::nullopt;
    }
    if (action.kind == K::on) {
        return s.on ? 1 : 0;
    }
    const auto ctl = ui::midi_fx_control_index(s.type, action.key);
    if (!ctl || ui::midi_fx_controls(s.type)[*ctl].kind != FxCtlKind::choice) {
        return std::nullopt;
    }
    return ui::midi_fx_ctl_state(s.type, *ctl, s.params).index;
}

void MidiFxRowComponent::set_choice(const ui::MidiFxAction& action, int option)
{
    using K = ui::MidiFxAction::Kind;
    const auto selected = track();
    const auto t = action.track.value_or(selected);
    const auto c = t == selected ? chain() : model_.track_midi_fx(t);
    if (action.slot >= ui::midi_fx_slots || c.slots[action.slot].type == MidiFxType::none) {
        return;
    }
    const auto& s = c.slots[action.slot];
    if (action.kind == K::on) {
        if (s.on != (option != 0)) {
            (void)model_.set_midi_fx_on(t, action.slot, option != 0);
        }
    } else if (action.kind == K::control) {
        const auto ctl = ui::midi_fx_control_index(s.type, action.key);
        if (!ctl || ui::midi_fx_controls(s.type)[*ctl].kind != FxCtlKind::choice) {
            return;
        }
        const int n = static_cast<int>(ui::midi_fx_ctl_choices(s.type, *ctl).size());
        if (n <= 0) {
            return;
        }
        write(t, action.slot, ui::midi_fx_set_choice(s.type, *ctl, std::clamp(option, 0, n - 1)));
    } else {
        return;
    }
    if (t == selected) {
        ui_.touched(action.slot); // issue #234: a slot's control touches it
    }
    after_change();
}

ui::KnobPanel MidiFxRowComponent::knob_panel(std::size_t slot, MidiFxType type, bool rate_mod)
{
    // The kinds by type (and the ARP's Rate Mode), worked out once (message thread only).
    const std::pair<MidiFxType, bool> cache_key{type, rate_mod};
    static std::vector<std::pair<std::pair<MidiFxType, bool>, std::vector<ui::KnobControlKind>>> kinds_by_type;
    auto it = std::find_if(kinds_by_type.begin(), kinds_by_type.end(),
                           [&](const auto& k) { return k.first == cache_key; });
    if (it == kinds_by_type.end()) {
        std::vector<ui::KnobControlKind> kinds;
        for (const auto c : ui::midi_fx_knob_controls(type, rate_mod)) {
            kinds.push_back(ui::midi_fx_controls(type)[c].kind == FxCtlKind::choice
                                ? ui::choice_kind(ui::midi_fx_ctl_choices(type, c))
                                : ui::KnobControlKind{});
        }
        kinds_by_type.emplace_back(cache_key, std::move(kinds));
        it = kinds_by_type.end() - 1;
    }
    ui::KnobPanel p;
    p.id = "midifx_fx" + std::to_string(slot + 1);
    p.follows_track = true;
    // Issue #239 (ADR 0279): the slot's ON first, then the tile knobs and the
    // choices in the order shown.
    ui::MidiFxAction on;
    on.kind = ui::MidiFxAction::Kind::on;
    on.slot = slot;
    p.add(ui::midi_fx_action_name(on), ui::KnobControlKind::toggle());
    const auto specs = ui::midi_fx_controls(type);
    const auto ctls = ui::midi_fx_knob_controls(type, rate_mod);
    for (std::size_t k = 0; k < ctls.size(); ++k) {
        ui::MidiFxAction a;
        a.kind = ui::MidiFxAction::Kind::control;
        a.slot = slot;
        a.key = std::string(specs[ctls[k]].key);
        p.add(ui::midi_fx_action_name(a), k < it->second.size() ? it->second[k] : ui::KnobControlKind{});
    }
    return p;
}

std::vector<ui::KnobPanel> MidiFxRowComponent::knob_panels() const
{
    // Issue #236 (ADR 0275): one panel per effect of the selected track.
    std::vector<ui::KnobPanel> out;
    if (model_.midi_fx().track >= ui::max_tracks) {
        return out;
    }
    const auto n = count();
    for (std::size_t i = 0; i < n && i < ui::midi_fx_slots; ++i) {
        const auto type = chain().slots[i].type;
        if (type == MidiFxType::none) {
            continue;
        }
        auto p = knob_panel(i, type, ui::midi_fx_rate_mod(type, chain().slots[i].params));
        if (shows_tile(i)) {
            const auto& t = layout_.tiles[i];
            p.areas.push_back(ui::Rect{t.x - 2, t.y - 2, t.w + 4, t.h + 4}); // the gap round it too
            p.control_rects.push_back(layout_.on[i]); // issue #239: the ON square's tag (the detail's for the rest)
        }
        out.push_back(std::move(p));
    }
    return out;
}

bool MidiFxRowComponent::shows_tile(std::size_t slot) const
{
    return ui_.mode() == Mode::row && slot < tiles_.size() && tiles_[slot] != nullptr && tiles_[slot]->isVisible();
}

// ---------------------------------------------------------------------------
// MIDI learn

juce::String MidiFxRowComponent::learn_tag(const std::string& action) const
{
    if (mapping_ != nullptr) {
        if (const auto tag = ui::learned_tag(*mapping_, action)) {
            return str(*tag);
        }
    }
    return {};
}

juce::String MidiFxRowComponent::learn_key() const
{
    if (!learning()) {
        return "off";
    }
    juce::String k = "on|" + str(learn_->marked()) + "|" +
                     juce::String::toHexString(reinterpret_cast<juce::pointer_sized_int>(mapping_));
    if (mapping_ != nullptr) {
        k << "|" << static_cast<int>(mapping_->bindings.size());
    }
    return k;
}

void MidiFxRowComponent::apply_learn_mode()
{
    const bool learn = learning();
    for (auto* c : getChildren()) {
        c->setInterceptsMouseClicks(!learn, !learn);
    }
    note_->setInterceptsMouseClicks(false, false); // issue #234: taps pass to the tiles under it
}


void MidiFxRowComponent::mouseDown(const juce::MouseEvent& e)
{
    if (!learning()) {
        return;
    }
    const auto p = e.getPosition();
    using K = ui::MidiFxAction::Kind;
    if (ui_.mode() == Mode::edit) {
        // Issue #234: the strip's COPY and PASTE are learn targets; DONE
        // still closes it (the strip is the row's whole block).
        for (const auto edit : {ui::MidiFxEdit::copy, ui::MidiFxEdit::paste}) {
            if (auto* b = strip_.action(static_cast<int>(edit)); b != nullptr && b->getBounds().contains(p)) {
                learn_->select(ui::midi_fx_action_name({edit == ui::MidiFxEdit::copy ? K::copy : K::paste}));
                learn_key_.clear();
                return;
            }
        }
        if (strip_.done_button().getBounds().contains(p)) {
            ui_.back();
            after_change();
        }
        return;
    }
    if (ui_.mode() != Mode::row) {
        return;
    }
    ui::MidiFxAction a;
    if (undo_->isVisible() && undo_->getBounds().contains(p)) {
        a.kind = K::undo; // issue #234
    } else if (chain_->getBounds().contains(p)) {
        a.kind = K::bypass;
    } else if (add_->isVisible() && add_->getBounds().contains(p)) {
        a.kind = K::add;
    } else if (print_.isVisible() && print_.getBounds().contains(p)) {
        a.kind = K::print; // issue #446
    } else {
        bool found = false;
        for (std::size_t i = 0; i < count(); ++i) {
            if (e.mods.isPopupMenu() && to_juce(layout_.tiles[i]).contains(p)) {
                // Issue #234: a right-click opens the edit strip (its COPY
                // and PASTE are learn targets), as outside learning.
                ui_.long_press(i);
                after_change();
                return;
            }
            if (to_juce(layout_.on[i]).contains(p)) {
                a.kind = K::on;
            } else if (to_juce(layout_.body[i]).contains(p)) {
                a.kind = K::open;
            } else {
                continue;
            }
            a.slot = i;
            found = true;
            break;
        }
        if (!found) {
            return;
        }
    }
    learn_->select(ui::midi_fx_action_name(a));
    learn_key_.clear(); // the target frame moves
}

void MidiFxRowComponent::paint_learn(juce::Graphics& g, juce::Rectangle<int> r, const std::string& action) const
{
    learn_box(g, r, learn_tag(action), learn_->marked() == action);
}

// ---------------------------------------------------------------------------
// Painting

void MidiFxRowComponent::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    if (ui_.mode() == Mode::row && count() == 0 && !layout_.add.empty()) {
        // An empty chain (a new track's): say what that means.
        auto r = to_juce(layout_.add);
        r = r.withX(r.getRight() + 16).withRight(getWidth() - 8);
        g.setFont(theme::font(14.0f));
        text_cache::draw(g, "NO MIDI FX: NOTES GO STRAIGHT TO THE SOUND", r, juce::Justification::centredLeft, true,
                         theme::dim(colour_));
    }
    if (ui_.mode() == Mode::add || ui_.mode() == Mode::replace) {
        auto r = to_juce(add_layout_.title).reduced(10, 6);
        g.setFont(theme::font(12.0f));
        text_cache::draw(g, ui_.mode() == Mode::add ? "ADD AN EFFECT" : "REPLACE", r.removeFromTop(16),
                         juce::Justification::topLeft, false, colour_);
        g.setFont(theme::font(16.0f));
        juce::String what = "AT THE END, ON";
        if (ui_.mode() == Mode::replace && ui_.strip_slot() < count()) {
            what = slot_name(ui_.strip_slot(), chain().slots[ui_.strip_slot()].type) + " WITH";
        }
        text_cache::draw_fitted(g, what, r, juce::Justification::centredLeft, 2, 0.8f, colour_);
    }
}

void MidiFxRowComponent::paintOverChildren(juce::Graphics& g)
{
    const auto n = count();
    if (learning() && ui_.mode() == Mode::edit) {
        // Issue #234: the strip's COPY and PASTE are learn targets.
        for (const auto edit : {ui::MidiFxEdit::copy, ui::MidiFxEdit::paste}) {
            if (auto* b = strip_.action(static_cast<int>(edit))) {
                paint_learn(g, b->getBounds(),
                            ui::midi_fx_action_name({edit == ui::MidiFxEdit::copy ? ui::MidiFxAction::Kind::copy
                                                                                   : ui::MidiFxAction::Kind::paste}));
            }
        }
        return;
    }
    if (learning() && ui_.mode() == Mode::row && undo_->isVisible()) {
        paint_learn(g, undo_->getBounds(), ui::midi_fx_action_name({ui::MidiFxAction::Kind::undo})); // issue #234
    }
    const juce::Graphics::ScopedSaveState keep(g);
    // Issue #234: the note box and UNDO lie over the tiles: nothing else is drawn over them.
    for (const auto* p : {note_.get(), undo_.get()}) {
        if (p->isVisible()) {
            g.excludeClipRegion(p->getBounds());
        }
    }
    if (ui_.mode() == Mode::row && chain().bypass && n > 0) {
        // BYPASS: a wire across the chain (0059), from CHAIN past the last effect.
        const auto& last = layout_.tiles[n - 1];
        const int y = layout_.chain.y + layout_.chain.h / 2;
        g.setColour(colour_);
        g.fillRect(juce::Rectangle<int>(layout_.chain.right(), y - 2, last.right() + ui::midi_fx_row::gap - layout_.chain.right(), 4));
    }
    if (!learning() || ui_.mode() != Mode::row) {
        return;
    }
    {
        ui::MidiFxAction a;
        a.kind = ui::MidiFxAction::Kind::bypass;
        paint_learn(g, to_juce(layout_.chain), ui::midi_fx_action_name(a));
        if (!layout_.add.empty()) {
            a.kind = ui::MidiFxAction::Kind::add;
            paint_learn(g, to_juce(layout_.add), ui::midi_fx_action_name(a));
        }
        if (print_.isVisible()) { // issue #446
            paint_learn(g, print_.getBounds(), ui::midi_fx_action_name({ui::MidiFxAction::Kind::print}));
        }
    }
    for (std::size_t i = 0; i < n; ++i) {
        ui::MidiFxAction a;
        a.slot = i;
        a.kind = ui::MidiFxAction::Kind::on;
        paint_learn(g, to_juce(layout_.on[i]), ui::midi_fx_action_name(a));
        a.kind = ui::MidiFxAction::Kind::open;
        paint_learn(g, to_juce(layout_.body[i]), ui::midi_fx_action_name(a));
    }
}

void MidiFxRowComponent::paint_part(juce::Graphics& g, const FxPart& part) const
{
    g.fillAll(theme::background);
    const auto r = part.getLocalBounds();
    switch (part.kind()) {
    case FxPart::Kind::chain: {
        const bool bypass = chain().bypass;
        const auto ink = bypass ? theme::background : colour_;
        if (bypass) {
            g.setColour(colour_);
            g.fillRect(r);
        } else {
            theme::draw_frame(g, r, colour_);
        }
        auto a = r.reduced(8, 6);
        g.setFont(theme::font(12.0f));
        text_cache::draw(g, "CHAIN", a.removeFromTop(16), juce::Justification::topLeft, false, ink);
        g.setFont(theme::font(18.0f));
        text_cache::draw_fitted(g, bypass ? "BYPASS" : "ON", a, juce::Justification::centredLeft, 1, 0.7f, ink);
        break;
    }
    case FxPart::Kind::tile: {
        const auto i = static_cast<std::size_t>(part.index());
        const auto& l = looks_[i];
        const bool live = l.on && !l.bypassed;
        const auto ink = live ? colour_ : theme::dim(colour_);
        const auto text = l.open ? theme::background : ink;
        if (l.open) {
            g.setColour(ink);
            g.fillRect(r);
        } else if (l.armed) {
            // Waiting for a played chord: the armed look (a 40% fill, 3 px).
            g.setColour(theme::dim(colour_));
            g.fillRect(r);
            g.setColour(colour_);
            g.drawRect(r, 3);
        } else {
            g.setColour(ink);
            g.drawRect(r, 1);
        }
        // The ON square: filled on, hollow off (28 px in its 44 px target).
        const int on_w = ui::midi_fx_row::on_w;
        const juce::Rectangle<int> square(8, (r.getHeight() - 28) / 2, 28, 28);
        g.setColour(text);
        if (l.on) {
            g.fillRect(square);
        } else {
            g.drawRect(square, 1);
        }
        auto body = r.withTrimmedLeft(on_w).reduced(4, 4);
        auto line1 = body.removeFromTop(20);
        if (l.latch) {
            // The inverted LATCH (ARP) / HOLD (GLIDE) tag.
            const auto tag = line1.removeFromRight(56).reduced(0, 2);
            g.setColour(text);
            g.fillRect(tag);
            g.setFont(theme::font(11.0f));
            text_cache::draw(g, str(l.tag), tag, juce::Justification::centred, false,
                             l.open ? colour_ : theme::background);
            line1.removeFromRight(4);
        }
        g.setFont(theme::font(16.0f));
        text_cache::draw(g, str(l.name), line1, juce::Justification::centredLeft, true, text);
        g.setFont(theme::font(13.0f));
        text_cache::draw_fitted(g, str(l.settings), body.removeFromTop(18), juce::Justification::centredLeft, 1, 0.7f,
                                text);
        const auto now_ink = l.open ? theme::background : live ? theme::lavender : theme::dim(theme::lavender);
        text_cache::draw_fitted(g, str(l.now), body.removeFromTop(16), juce::Justification::centredLeft, 1, 0.7f,
                                now_ink);
        // The arp's steps: a segment each, the one playing lit.
        if (l.steps > 0) {
            ui::MidiFxStepView v;
            v.steps = static_cast<std::uint16_t>(l.steps);
            v.step = static_cast<std::uint16_t>(std::max(0, l.step));
            v.playing = l.step >= 0;
            const auto segs = ui::step_segments(v, 16);
            const auto bar = r.withTrimmedLeft(on_w + 4).withTrimmedRight(4).withTop(r.getBottom() - 7).withHeight(4);
            const int n = static_cast<int>(segs.size());
            const int w = std::max(2, (bar.getWidth() - (n - 1) * 2) / n);
            for (int k = 0; k < n; ++k) {
                const juce::Rectangle<int> seg(bar.getX() + k * (w + 2), bar.getY(), w, bar.getHeight());
                g.setColour(segs[static_cast<std::size_t>(k)].lit ? now_ink : theme::dim(now_ink));
                g.fillRect(seg);
            }
        }
        if (ui_.flash() == i) {
            // Issue #234: pasted (or taken back): a lavender 3 px frame for a moment.
            g.setColour(theme::lavender);
            g.drawRect(r, 3);
        }
        break;
    }
    case FxPart::Kind::paste: {
        // Issue #234: + ADD's PASTE ARP, first; a 2 px frame sets it apart from the types.
        g.setColour(colour_);
        g.drawRect(r, 2);
        auto a = r.reduced(6, 8);
        g.setFont(theme::font(12.0f));
        text_cache::draw(g, "PASTE", a.removeFromTop(16), juce::Justification::centred, false, colour_);
        g.setFont(theme::font(18.0f));
        text_cache::draw_fitted(g, str(ui::midi_fx_name(clip_type())), a, juce::Justification::centred, 1, 0.6f,
                                colour_);
        break;
    }
    case FxPart::Kind::note: {
        // Issue #234: what went, lavender in a lavender frame (TRACK FX's box).
        g.setColour(theme::lavender);
        g.drawRect(r, 1);
        g.setFont(theme::font(ui::midi_fx_row::note_font));
        text_cache::draw_fitted(g, str(ui_.note()), r.reduced(10, 0), juce::Justification::centredLeft, 1, 0.6f,
                                theme::lavender);
        break;
    }
    case FxPart::Kind::undo: {
        // A paste to take back: filled lavender; learning without one, dotted (a learn target).
        const bool on = undo_available();
        g.setColour(theme::lavender);
        if (on) {
            g.fillRect(r);
        } else {
            theme::dashed_frame(g, r.toFloat().reduced(0.5f), 2.0f, 2.0f);
        }
        g.setFont(theme::font(15.0f));
        text_cache::draw(g, "UNDO", r, juce::Justification::centred, false, on ? theme::background : theme::lavender);
        break;
    }
    case FxPart::Kind::add: {
        g.setColour(colour_);
        dashed_rect(g, r.toFloat().reduced(0.5f), 4.0f, 3.0f);
        g.setFont(theme::font(15.0f));
        text_cache::draw(g, "+ ADD", r, juce::Justification::centred, false, colour_);
        break;
    }
    case FxPart::Kind::pick: {
        theme::draw_frame(g, r, colour_);
        g.setFont(theme::font(18.0f));
        text_cache::draw(g, str(ui::midi_fx_name(ui::midi_fx_addable[static_cast<std::size_t>(part.index())])), r,
                         juce::Justification::centred, false, colour_);
        break;
    }
    case FxPart::Kind::cancel: {
        theme::draw_frame(g, r, colour_);
        g.setFont(theme::font(15.0f));
        text_cache::draw(g, "CANCEL", r, juce::Justification::centred, false, colour_);
        break;
    }
    }
}

// ---------------------------------------------------------------------------
// COPY / PASTE (issue #234; ADR 0270, 0273)

bool MidiFxRowComponent::copy_fx(std::size_t slot)
{
    auto clip = ui::fx_copy<ui::MidiFxClipOps>(model_, track(), slot);
    if (!clip) {
        return false;
    }
    auto note = ui::fx_copied_note(ui::midi_fx_name(clip->settings.type));
    clipboard_ = std::move(clip);
    ui_.copied(slot, std::move(note), now_ms_);
    return true;
}

bool MidiFxRowComponent::paste_fx(std::size_t slot)
{
    if (!clipboard_ || slot >= ui::midi_fx_slots) {
        return false;
    }
    const auto t = track();
    auto p = ui::fx_paste<ui::MidiFxClipOps>(model_, t, slot, *clipboard_);
    if (!p) {
        return false;
    }
    const auto replaced = p->replaced ? ui::midi_fx_name(p->replaced->settings.type) : std::string();
    auto note = ui::fx_pasted_note(ui::midi_fx_name(p->pasted.type), replaced, slot, p->not_made_full,
                                   p->not_made_refused);
    ui_.pasted(slot, p->pasted.type, t, std::move(note), now_ms_); // the row back (from a strip)
    last_paste_ = std::move(p);
    return true;
}

bool MidiFxRowComponent::undo_paste()
{
    const auto t = track();
    if (!last_paste_ || last_paste_->track != t || !ui_.undo_paste(chain(), t, now_ms_)) {
        return false;
    }
    const auto u = ui::fx_undo_paste<ui::MidiFxClipOps>(model_, *last_paste_);
    if (!u) {
        return false;
    }
    last_paste_.reset();
    const auto restored = u->restored ? ui::midi_fx_name(u->restored->type) : std::string();
    ui_.unpasted(u->slot, ui::fx_unpasted_note(restored, u->slot, u->not_made), now_ms_);
    return true;
}

// ---------------------------------------------------------------------------
// PRINT FX (issue #446, ADR 0469)

bool MidiFxRowComponent::print_shown() const
{
    const auto& bar = model_.clip_bar();
    return track() == model_.state().selected && ui::midi_fx_print_shown(chain(), bar.clip != engine::no_clip);
}

void MidiFxRowComponent::print_fx()
{
    const auto say = [this](const juce::String& text, bool failure) {
        if (post_message) {
            post_message(text, failure ? ui::MessageKind::failure : ui::MessageKind::info);
        }
    };
    const auto original = model_.clip(model_.clip_bar().clip);
    const auto before = chain();
    const auto r = model_.print_midi_fx();
    if (!r) {
        using S = engine::PrintFxStatus;
        say(r.status == S::recording ? "PRINT: THE CLIP IS RECORDING"
            : r.status == S::nothing ? "PRINT: NO ARP, CHORD OR OFFSET ON"
            : r.status == S::busy    ? "PRINT: BUSY, TRY AGAIN"
                                     : "PRINT: NO CLIP",
            true);
        after_change();
        return;
    }
    // The original goes into the clip library, so it's never lost (KEEP).
    if (library_ != nullptr && original != nullptr) {
        library_->keep(original->contents(),
                       [safe = juce::Component::SafePointer<MidiFxRowComponent>(this)](const platform::ClipKeep& k) {
                           if (k.ok) {
                               return;
                           }
                           juce::MessageManager::callAsync([safe, k] {
                               if (safe != nullptr && safe->post_message) {
                                   safe->post_message(str(k.describe()), ui::MessageKind::failure);
                               }
                           });
                       });
    }
    juce::String off;
    for (std::size_t s = 0; s < ui::midi_fx_slots; ++s) {
        if ((r.slots >> s & 1u) != 0) {
            off << (off.isEmpty() ? "" : " ") << str(ui::midi_fx_name(before.slots[s].type));
        }
    }
    const auto printed = model_.clip(r.printed);
    const auto bars = printed != nullptr ? engine::bars_holding(printed->beats(), model_.state().transport.set_beats_per_bar) : 1u;
    say((printed != nullptr ? str(printed->name()) : juce::String("PRINT")) + utf8(" \xc2\xb7 ") + juce::String(bars) +
            (bars == 1 ? " BAR" : " BARS") + utf8(" \xc2\xb7 ") + off + " OFF" +
            (r.waits ? utf8(" \xc2\xb7 FROM THE LOOP START") : juce::String()) +
            (library_ != nullptr ? utf8(" \xc2\xb7 ORIGINAL KEPT") : juce::String()),
        false);
    after_change();
}

bool MidiFxRowComponent::undo_available() const
{
    return last_paste_.has_value() && ui_.undo_paste(chain(), track(), now_ms_).has_value();
}

bool MidiFxRowComponent::box_shown() const
{
    // In the row: the note for its seconds; learning, UNDO as a learn target.
    return ui_.mode() == Mode::row && (!ui_.note().empty() || learning());
}

juce::String MidiFxRowComponent::note_text() const
{
    return note_->isVisible() ? str(ui_.note()) : juce::String();
}

void MidiFxRowComponent::place_note()
{
    const bool shown = box_shown();
    const bool undo = shown && (learning() || undo_available());
    if (!shown) {
        note_->setVisible(false);
        undo_->setVisible(false);
        return;
    }
    const auto text = str(ui_.note());
    const int text_w =
        text.isEmpty() ? 0 : juce::roundToInt(text_cache::width(theme::font(ui::midi_fx_row::note_font), text)) + 20;
    const auto anchor = text.isEmpty() ? std::nullopt : ui_.note_slot();
    const auto l = ui::layout_midi_fx_note(layout_, getWidth(), anchor, text_w, undo);
    const auto show = [](FxPart& p, const ui::Rect& r, bool on) {
        p.setBounds(to_juce(r));
        if (on && !p.isVisible()) {
            p.toFront(false);
        }
        p.setVisible(on);
    };
    show(*note_, l.note, !l.note.empty());
    show(*undo_, l.undo, undo && !l.undo.empty());
}

// ---------------------------------------------------------------------------
// The detail

MidiFxDetailComponent::MidiFxDetailComponent(MidiFxRowComponent& owner) : owner_(owner), colour_(theme::green)
{
    no_focus(*this);
    setOpaque(true);
}

MidiFxDetailComponent::~MidiFxDetailComponent() = default;

Control* MidiFxDetailComponent::control(std::size_t index) const noexcept
{
    return index < controls_.size() ? controls_[index].get() : nullptr;
}

void MidiFxDetailComponent::rebuild()
{
    controls_.clear();
    shown_.clear();
    const auto specs = ui::midi_fx_controls(type_);
    for (std::size_t i = 0; i < specs.size(); ++i) {
        const auto& s = specs[i];
        std::unique_ptr<Control> c;
        switch (s.kind) {
        case FxCtlKind::choice: {
            juce::StringArray choices;
            for (const auto& ch : ui::midi_fx_ctl_choices(type_, i)) {
                choices.add(str(ch));
            }
            auto tile = std::make_unique<ChoiceTile>(str(s.label), choices);
            tile->on_change = [this, i](int index) { owner_.detail_choice(slot_, i, index); };
            c = std::move(tile);
            break;
        }
        case FxCtlKind::tile: {
            auto knob = std::make_unique<TileKnob>(str(s.label), ui::midi_fx_ctl_value_spec(type_, i), 0.0f);
            knob->on_change = [this, i](float v) { owner_.detail_value(slot_, i, v); };
            knob->set_source(s.key == "source"); // issue #306: M9 over STEP, lavender
            c = std::move(knob);
            break;
        }
        case FxCtlKind::tap: {
            auto tap = std::make_unique<TapButton>("");
            tap->on_tap = [this, i] { owner_.detail_tap(slot_, i); };
            c = std::move(tap);
            break;
        }
        }
        c->set_colour(colour_);
        addAndMakeVisible(*c);
        controls_.push_back(std::move(c));
    }
    shown_.resize(controls_.size());
    learn_changed();
    resized();
}

juce::Rectangle<int> MidiFxDetailComponent::on_line() const
{
    // Under "FX 2" (16), the name (28) and the settings (34): paint()'s head.
    return to_juce(layout_.head).withTrimmedTop(16 + 28 + 34).withHeight(16);
}

std::vector<ui::KnobPanel> MidiFxDetailComponent::knob_panels() const
{
    // Issue #236: the open slot (its row tile is listed by the row).
    const auto open = owner_.row_ui().open();
    if (!open || *open != slot_ || type_ == MidiFxType::none || !isVisible() || getHeight() <= 0) {
        return {};
    }
    auto p = MidiFxRowComponent::knob_panel(slot_, type_, rate_mod());
    p.areas.push_back(ui::Rect{0, 0, getWidth(), getHeight()});
    // The ON: the row's ON square wears its tag while the row shows the
    // slot's tile; else the head's ON / OFF line (at its right end, clear of
    // the word).
    if (owner_.shows_tile(slot_) && owner_.isShowing()) {
        p.control_rects.emplace_back();
    } else {
        const auto on = on_line();
        p.control_rects.push_back(ui::Rect{on.getX(), on.getY(), on.getWidth(), on.getHeight()});
    }
    for (const auto c : ui::midi_fx_knob_controls(type_, rate_mod())) {
        const auto* ctl = c < controls_.size() ? controls_[c].get() : nullptr;
        const auto b = ctl != nullptr && ctl->isVisible() ? ctl->getBounds() : juce::Rectangle<int>();
        p.control_rects.push_back(ui::Rect{b.getX(), b.getY(), b.getWidth(), b.getHeight()});
    }
    return {std::move(p)};
}

void MidiFxDetailComponent::update(std::size_t slot, const engine::MidiFxSlotStatus& status,
                                   const ui::MidiFxStepView& steps, const std::vector<std::uint8_t>& in,
                                   const std::vector<std::uint8_t>& out, juce::Colour colour, const std::string& hint)
{
    const bool rebuilt = status.type != type_;
    const bool moved = slot != slot_;
    slot_ = slot;
    status_ = status;
    steps_ = steps;
    in_ = in;
    out_ = out;
    hint_ = hint;
    if (rebuilt) {
        type_ = status.type;
        rebuild();
    }
    if (rebuilt || moved) {
        // Issue #131: the knobs' learn actions, for the free knob (the
        // selected track's slot).
        const auto specs = ui::midi_fx_controls(type_);
        for (std::size_t i = 0; i < controls_.size() && i < specs.size(); ++i) {
            if (specs[i].kind == FxCtlKind::tile) {
                ui::MidiFxAction a;
                a.kind = ui::MidiFxAction::Kind::control;
                a.slot = slot_;
                a.key = std::string(specs[i].key);
                static_cast<ValueControl*>(controls_[i].get())->set_knob_action(ui::midi_fx_action_name(a));
            }
        }
    }
    if (colour != colour_) {
        colour_ = colour;
        for (auto& c : controls_) {
            c->set_colour(colour);
        }
        repaint();
    }
    apply(rebuilt);
    if (rate_mod() != laid_rate_mod_) {
        resized(); // issue #306: the ARP's source in its Rate's place, or back
    }
    // The head and the strip repaint only when what they show changes.
    juce::String head;
    head << static_cast<int>(slot) << str(ui::midi_fx_settings(type_, status_.params, owner_.modulators()))
         << (status_.on ? 1 : 0) << static_cast<int>(colour_.getARGB());
    if (head != head_look_) {
        head_look_ = head;
        repaint(to_juce(layout_.head));
    }
    const auto strip = strip_look();
    if (strip != strip_look_) {
        strip_look_ = strip;
        repaint(to_juce(layout_.strip));
    }
}

juce::String MidiFxDetailComponent::strip_look() const
{
    juce::String k;
    for (const auto& line : ui::midi_fx_strip_lines(status_, steps_, in_, out_, hint_, owner_.modulators())) {
        k << str(line) << "|";
    }
    if (type_ == MidiFxType::arp) {
        for (const auto& s : ui::step_segments(steps_, 16)) {
            k << s.index << str(s.note) << (s.lit ? "*" : "") << ",";
        }
    }
    k << static_cast<int>(colour_.getARGB());
    return k;
}

void MidiFxDetailComponent::apply(bool force)
{
    const auto specs = ui::midi_fx_controls(type_);
    for (std::size_t i = 0; i < controls_.size(); ++i) {
        const auto s = ui::midi_fx_ctl_state(type_, i, status_.params, owner_.modulators());
        if (!force && s == shown_[i]) {
            continue;
        }
        auto* c = controls_[i].get();
        c->set_dim(s.dim);
        switch (specs[i].kind) {
        case FxCtlKind::choice: {
            auto* tile = static_cast<ChoiceTile*>(c);
            tile->set_index(s.index);
            tile->set_active(s.active);
            break;
        }
        case FxCtlKind::tile: {
            auto* knob = static_cast<ValueControl*>(c);
            if (!knob->dragging()) {
                knob->set_value(s.value);
            }
            if (s.text != shown_[i].text || force) {
                // GLIDE's Time while synced reads the note value; the ARP's source "M9 STEP".
                if (s.text.empty()) {
                    knob->set_format({});
                } else {
                    knob->set_format([t = str(s.text)](float) { return t; });
                }
            }
            break;
        }
        case FxCtlKind::tap: {
            auto* tap = static_cast<TapButton*>(c);
            tap->set_text(str(s.text));
            tap->set_selected(s.active);
            break;
        }
        }
        shown_[i] = s;
    }
}

void MidiFxDetailComponent::resized()
{
    laid_rate_mod_ = rate_mod();
    layout_ = ui::layout_midi_fx_detail(getWidth(), type_, laid_rate_mod_);
    const auto specs = ui::midi_fx_controls(type_);
    for (std::size_t i = 0; i < controls_.size() && i < layout_.controls.size(); ++i) {
        auto r = to_juce(layout_.controls[i]);
        if (specs[i].kind == FxCtlKind::tap) {
            r = r.withTrimmedTop(ui::midi_fx_detail::label_h); // the label line is drawn here
        }
        controls_[i]->setBounds(r);
        controls_[i]->setVisible(!layout_.controls[i].empty());
    }
    repaint();
}

void MidiFxDetailComponent::learn_changed()
{
    const bool learn = owner_.learning();
    for (auto& c : controls_) {
        c->setInterceptsMouseClicks(!learn, !learn);
    }
    repaint();
}

void MidiFxDetailComponent::mouseDown(const juce::MouseEvent& e)
{
    if (!owner_.learning()) {
        return;
    }
    const auto specs = ui::midi_fx_controls(type_);
    for (std::size_t i = 0; i < layout_.controls.size(); ++i) {
        if (to_juce(layout_.controls[i]).contains(e.getPosition())) {
            ui::MidiFxAction a;
            a.kind = ui::MidiFxAction::Kind::control;
            a.slot = slot_;
            a.key = std::string(specs[i].key);
            owner_.learn()->select(ui::midi_fx_action_name(a));
            repaint();
            return;
        }
    }
}

void MidiFxDetailComponent::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    theme::draw_frame(g, getLocalBounds(), colour_);
    // The head: the slot, the effect, its settings, ON / OFF.
    {
        auto r = to_juce(layout_.head);
        const auto ink = status_.on ? colour_ : theme::dim(colour_);
        g.setFont(theme::font(12.0f));
        text_cache::draw(g, "FX " + juce::String(static_cast<int>(slot_) + 1), r.removeFromTop(16),
                         juce::Justification::topLeft, false, ink);
        g.setFont(theme::font(22.0f));
        text_cache::draw_fitted(g, str(ui::midi_fx_name(type_)), r.removeFromTop(28), juce::Justification::centredLeft, 1,
                                0.7f, ink);
        g.setFont(theme::font(12.0f));
        text_cache::draw_fitted(g, str(ui::midi_fx_settings(type_, status_.params, owner_.modulators())),
                                r.removeFromTop(34), juce::Justification::topLeft, 2, 0.7f, ink);
        text_cache::draw(g, status_.on ? "ON" : "OFF", on_line(), juce::Justification::topLeft, false, ink);
    }
    // The taps' label lines (the knobs and choices draw their own); a label
    // spans the taps after it that have none (Nudge: -1 +1 0).
    const auto specs = ui::midi_fx_controls(type_);
    g.setFont(theme::font(14.0f));
    for (std::size_t i = 0; i < specs.size() && i < layout_.controls.size(); ++i) {
        if (specs[i].kind != FxCtlKind::tap || specs[i].label.empty()) {
            continue;
        }
        auto r = to_juce(layout_.controls[i]).withHeight(ui::midi_fx_detail::label_h);
        for (std::size_t k = i + 1; k < specs.size() && specs[k].label.empty(); ++k) {
            r = r.withRight(layout_.controls[k].right());
        }
        text_cache::draw(g, str(specs[i].label), r, juce::Justification::centredLeft, true, colour_);
    }
    // The strip.
    const auto strip = to_juce(layout_.strip);
    const auto lines = ui::midi_fx_strip_lines(status_, steps_, in_, out_, hint_, owner_.modulators());
    const bool armed = type_ == MidiFxType::chord && ui::midi_fx_ctl_state(type_, 1, status_.params).active;
    if (armed) {
        g.setColour(theme::dim(colour_));
        g.fillRect(strip);
        g.setColour(colour_);
        g.drawRect(strip, 3);
    } else {
        g.setColour(theme::dim(colour_));
        g.drawRect(strip, 1);
    }
    auto area = strip.reduced(8, 6);
    if (type_ == MidiFxType::arp) {
        // The step strip: a segment per step, its note, the step playing lit.
        const auto segs = ui::step_segments(steps_, 16);
        auto row = area.removeFromTop(36);
        if (!segs.empty()) {
            const int n = static_cast<int>(segs.size());
            const int w = std::min(72, (row.getWidth() - (n - 1) * 4) / n);
            for (int k = 0; k < n; ++k) {
                const auto& s = segs[static_cast<std::size_t>(k)];
                const juce::Rectangle<int> seg(row.getX() + k * (w + 4), row.getY(), w, row.getHeight());
                const auto ink = steps_.playing ? colour_ : theme::dim(colour_);
                if (s.lit) {
                    g.setColour(ink);
                    g.fillRect(seg);
                } else {
                    g.setColour(ink);
                    g.drawRect(seg, 1);
                }
                g.setFont(theme::font(13.0f));
                text_cache::draw(g, s.note.empty() ? juce::String("-") : str(s.note), seg, juce::Justification::centred,
                                 false, s.lit ? theme::background : ink);
            }
        } else {
            g.setFont(theme::font(13.0f));
            text_cache::draw(g, "NO STEPS YET", row, juce::Justification::centredLeft, false, theme::dim(colour_));
        }
        area.removeFromTop(6);
        g.setFont(theme::font(14.0f));
        if (!lines.empty()) {
            text_cache::draw(g, str(lines[0]), area, juce::Justification::centredLeft, true, theme::lavender);
        }
    } else {
        const int line_h = std::max(1, area.getHeight() / 2);
        for (std::size_t k = 0; k < lines.size() && k < 2; ++k) {
            g.setFont(theme::font(k == 0 ? 16.0f : 15.0f));
            text_cache::draw(g, str(lines[k]), area.removeFromTop(line_h), juce::Justification::centredLeft, true,
                             k == 0 ? colour_ : theme::lavender);
        }
    }
}

void MidiFxDetailComponent::paintOverChildren(juce::Graphics& g)
{
    if (!owner_.learning()) {
        return;
    }
    const auto specs = ui::midi_fx_controls(type_);
    for (std::size_t i = 0; i < specs.size() && i < layout_.controls.size(); ++i) {
        if (layout_.controls[i].empty()) {
            continue; // the ARP's Rate or its source, the one not shown
        }
        ui::MidiFxAction a;
        a.kind = ui::MidiFxAction::Kind::control;
        a.slot = slot_;
        a.key = std::string(specs[i].key);
        const auto name = ui::midi_fx_action_name(a);
        learn_box(g, to_juce(layout_.controls[i]), owner_.learn_tag(name), owner_.learn()->marked() == name);
    }
}

} // namespace pun::app
