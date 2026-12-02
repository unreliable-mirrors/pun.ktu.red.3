// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "TracksRow.h"

#include "Shortcut.h"
#include "TextCache.h"
#include "UiClock.h"
#include "Theme.h"
#include "WindowPlacement.h"

#include <algorithm>
#include <cmath>

namespace pun::app {

using Kind = RowTile::Kind;

namespace {

juce::String str(std::string_view s)
{
    return juce::String(juce::CharPointer_UTF8(s.data()), s.size());
}

const char* b(bool v)
{
    return v ? "1" : "0";
}

double now_ms()
{
    return ui_clock::now_ms(); // the MUTE MODE key's hold (issue #166)
}

void pattern_rect(juce::Graphics& g, juce::Rectangle<float> r, float on, float off, float thickness)
{
    theme::dashed_frame(g, r, on, off, thickness); // filled, not stroked (issue #96)
}

void text(juce::Graphics& g, const juce::String& s, juce::Rectangle<int> r, juce::Colour c, float size,
          juce::Justification just = juce::Justification::centredLeft)
{
    g.setColour(c); // callers may draw on in it
    g.setFont(theme::font(size));
    text_cache::draw_fitted(g, s, r, just, 1, 0.75f, c);
}

// ▶ / ◀ (drawn: the font may not have them).
void triangle(juce::Graphics& g, juce::Rectangle<float> r, bool right, bool filled, juce::Colour c)
{
    juce::Path p;
    if (right) {
        p.addTriangle(r.getX(), r.getY(), r.getRight(), r.getCentreY(), r.getX(), r.getBottom());
    } else {
        p.addTriangle(r.getRight(), r.getY(), r.getX(), r.getCentreY(), r.getRight(), r.getBottom());
    }
    g.setColour(c);
    if (filled) {
        g.fillPath(p);
    } else {
        g.strokePath(p, juce::PathStrokeType(1.5f));
    }
}

// The state line's glyph, 10 px.
void glyph(juce::Graphics& g, ui::CellGlyph kind, juce::Rectangle<float> r, juce::Colour c)
{
    switch (kind) {
    case ui::CellGlyph::none: break;
    case ui::CellGlyph::play: triangle(g, r.reduced(0.5f, 0.0f), true, true, c); break;
    case ui::CellGlyph::wait: triangle(g, r.reduced(1.0f), true, false, c); break;
    case ui::CellGlyph::rec:
        g.setColour(c);
        g.fillEllipse(r.reduced(0.5f));
        break;
    case ui::CellGlyph::stop:
        g.setColour(c);
        g.fillRect(r.reduced(1.0f));
        break;
    }
}

juce::Colour palette(std::uint8_t colour)
{
    return theme::track_colours[colour % theme::track_colours.size()];
}

juce::String cell_look_key(const ui::CellLook& l)
{
    juce::String k;
    k << static_cast<int>(l.frame) << l.frame_px << b(l.stripe) << b(l.selected) << static_cast<int>(l.glyph) << "|"
      << str(l.state) << "|" << b(l.state_alarm) << b(l.state_lavender) << l.beats << "/" << l.beats_lit << b(l.meter)
      << l.meter_lit << b(l.meter_over) << b(l.meter_hollow) << "|" << str(l.hint) << "|" << str(l.source_tag)
      << b(l.source_lost) << b(l.muted) << b(l.soloed) << b(l.solo_dim);
    return k;
}

} // namespace

// ---------------------------------------------------------------------------
// RowTile

RowTile::RowTile(TracksRowComponent& owner, Kind kind, int index) : owner_(owner), kind_(kind), index_(index)
{
    if (kind == Kind::cell) {
        on_edit = [this] { owner_.tile_long_pressed(*this); }; // long press or right-click: the edit strip
    } else if (kind == Kind::solo_mode) {
        // SOLO MODE (issue #177): a long press is a hold, so its release
        // ends the mode rather than latching it (a tap latches).
        on_edit = [] {};
    }
}

void RowTile::paint(juce::Graphics& g)
{
    owner_.paint_tile(g, *this);
}

void RowTile::set_look(const juce::String& look)
{
    if (look != look_) {
        look_ = look;
        repaint();
    }
}

void RowTile::pointer_down(const juce::MouseEvent& e)
{
    owner_.tile_pressed(*this, e.position);
}

void RowTile::pointer_drag(const juce::MouseEvent& e)
{
    owner_.tile_dragged(*this, static_cast<float>(e.getDistanceFromDragStartX()));
}

void RowTile::pointer_up(const juce::MouseEvent&, ui::PressGesture::Release release)
{
    owner_.tile_released(*this, release);
}

// ---------------------------------------------------------------------------
// The name capture: focused only while a name is typed, it takes every key
// (so nothing plays) and hands the focus back at Enter or Esc.

class TracksRowComponent::KeyCapture final : public juce::Component {
public:
    explicit KeyCapture(TracksRowComponent& owner) : owner_(owner)
    {
        setWantsKeyboardFocus(true);
        setMouseClickGrabsKeyboardFocus(false);
        setInterceptsMouseClicks(false, false);
    }

    bool keyPressed(const juce::KeyPress& key) override
    {
        if (window_placement::is_fullscreen_key(key)) {
            return false; // Alt+Enter goes on to the frame (issue #99)
        }
        owner_.typing_key(key);
        return true;
    }

    void focusLost(FocusChangeType) override
    {
        if (owner_.typing_.active()) {
            owner_.end_typing(false);
        }
    }

private:
    TracksRowComponent& owner_;
};

// ---------------------------------------------------------------------------
// TracksRowComponent

TracksRowComponent::TracksRowComponent(ui::ViewModel& model)
    : model_(model), capture_(std::make_unique<KeyCapture>(*this))
{
    setOpaque(true);
    setWantsKeyboardFocus(false);
    setMouseClickGrabsKeyboardFocus(false);
    for (std::size_t i = 0; i < cells_.size(); ++i) {
        cells_[i] = std::make_unique<RowTile>(*this, Kind::cell, static_cast<int>(i));
        addChildComponent(*cells_[i]);
    }
    add_ = std::make_unique<RowTile>(*this, Kind::add);
    mute_tile_ = std::make_unique<RowTile>(*this, Kind::mute_mode);
    solo_tile_ = std::make_unique<RowTile>(*this, Kind::solo_mode);
    pin_ = std::make_unique<RowTile>(*this, Kind::pin);
    bar_ = std::make_unique<RowTile>(*this, Kind::bar);
    for (auto* t : {add_.get(), mute_tile_.get(), solo_tile_.get(), bar_.get(), pin_.get()}) {
        addChildComponent(*t);
    }
    for (const Kind k : {Kind::done, Kind::name, Kind::colour}) {
        strip_parts_.push_back(std::make_unique<RowTile>(*this, k));
    }
    for (int i = 0; i < static_cast<int>(ui::tracks::colours); ++i) {
        strip_parts_.push_back(std::make_unique<RowTile>(*this, Kind::swatch, i));
    }
    for (const Kind k : {Kind::source, Kind::monitor, Kind::mute, Kind::solo, Kind::move_left, Kind::move_right,
                         Kind::duplicate}) {
        strip_parts_.push_back(std::make_unique<RowTile>(*this, k));
    }
    for (auto& p : strip_parts_) {
        addChildComponent(*p);
    }
    addChildComponent(delete_);
    delete_.on_delete = [this] { delete_strip_track(); };
    addChildComponent(*capture_);
}

TracksRowComponent::~TracksRowComponent() = default;

RowTile& TracksRowComponent::part(Kind kind, int index) noexcept
{
    switch (kind) {
    case Kind::cell: return *cells_[static_cast<std::size_t>(index)];
    case Kind::add: return *add_;
    case Kind::mute_mode: return *mute_tile_;
    case Kind::solo_mode: return *solo_tile_;
    case Kind::pin: return *pin_;
    case Kind::bar: return *bar_;
    default: break;
    }
    for (auto& p : strip_parts_) {
        if (p->kind() == kind && (kind != Kind::swatch || p->index() == index)) {
            return *p;
        }
    }
    return *add_;
}

void TracksRowComponent::set_mapping(const engine::Mapping* mapping)
{
    mapping_ = mapping;
    refresh_looks();
}

std::optional<std::size_t> TracksRowComponent::selected_position() const noexcept
{
    return tracks_.position_of(model_.state().selected);
}

std::optional<std::size_t> TracksRowComponent::strip_position() const noexcept
{
    if (const auto e = strip_.open_for()) {
        return tracks_.position_of(static_cast<std::size_t>(*e));
    }
    return std::nullopt;
}

juce::Colour TracksRowComponent::colour_at(std::size_t position) const
{
    return palette(tracks_.colour_at(position));
}

ui::CellLook TracksRowComponent::cell_look_at(std::size_t position) const
{
    const auto& s = model_.state();
    const auto e = tracks_.engine_track(position);
    ui::CellContext c;
    c.selected = e == s.selected;
    c.blink_on = blink_on();
    c.input_channels = s.input_channels;
    c.any_solo = s.any_solo();
    return ui::cell_look(e < ui::max_tracks ? s.tracks[e] : ui::TrackView{}, c);
}

bool TracksRowComponent::blink_on() const noexcept
{
    // Hard on / off, locked to the beat (0021): on for the first half.
    const double beat_ms = 60000.0 / std::max(20.0, static_cast<double>(model_.state().transport.grid_tempo_bpm));
    return now_ms_ - beat_ms_ < beat_ms * 0.5;
}

juce::String TracksRowComponent::learn_tag(const std::string& action) const
{
    if (mapping_ != nullptr) {
        if (const auto tag = ui::learned_tag(*mapping_, action)) {
            return str(*tag);
        }
    }
    return {};
}

void TracksRowComponent::message(const juce::String& text_in, ui::MessageKind kind)
{
    if (post_message) {
        post_message(text_in, kind);
    }
}

// ---------------------------------------------------------------------------
// Layout and looks

void TracksRowComponent::resized()
{
    apply_layout();
}

void TracksRowComponent::apply_layout()
{
    layout_ = ui::layout_tracks_row(getWidth());
    strip_layout_ = ui::layout_edit_strip(getWidth(), getHeight());
    const auto count = tracks_.count();
    scroll_.clamp(count, layout_.visible);
    const bool strip = strip_open();
    const auto place = [](juce::Component& c, const ui::Rect& r, bool shown) {
        c.setBounds(r.x, r.y, r.w, r.h);
        c.setVisible(shown && !r.empty());
    };
    for (int slot = 0; slot < static_cast<int>(cells_.size()); ++slot) {
        const bool shown = !strip && slot < layout_.visible && position_in_slot(slot) < count;
        place(*cells_[static_cast<std::size_t>(slot)], ui::cell_rect(layout_, slot), shown);
    }
    place(*add_, layout_.add, !strip);
    place(*mute_tile_, layout_.mute, !strip);
    place(*solo_tile_, layout_.solo, !strip);
    place(*bar_, layout_.position_bar, !strip && count > 0);
    const auto sel = selected_position();
    const auto pin = sel ? scroll_.pin(*sel, count, layout_.visible) : ui::PinSide::none;
    const int pin_x = pin == ui::PinSide::left ? layout_.cells.x : layout_.cells.right() - ui::tracks::pin_w;
    place(*pin_, {pin_x, 0, ui::tracks::pin_w, ui::tracks::cell_h}, !strip && pin != ui::PinSide::none);
    pin_->toFront(false);

    const auto& l = strip_layout_;
    for (auto& p : strip_parts_) {
        ui::Rect r;
        bool shown = strip;
        switch (p->kind()) {
        case Kind::done: r = l.done; break;
        case Kind::name: r = l.name; break;
        case Kind::colour: r = l.colour; shown = strip && !l.swatches; break;
        case Kind::swatch: r = l.swatch[static_cast<std::size_t>(p->index())]; shown = strip && l.swatches; break;
        case Kind::source: r = l.source; break;
        case Kind::monitor: r = l.monitor; break;
        case Kind::mute: r = l.mute; break;
        case Kind::solo: r = l.solo; break;
        case Kind::move_left: r = l.move_left; break;
        case Kind::move_right: r = l.move_right; break;
        case Kind::duplicate: r = l.dup; break;
        default: break;
        }
        place(*p, r, shown);
    }
    place(delete_, l.del, strip);
    if (typing_.active()) {
        place(*capture_, l.name, true);
    }
    refresh_looks();
    repaint();
}

juce::String TracksRowComponent::look_of(const RowTile& tile) const
{
    const auto& s = model_.state();
    const bool learn = learning();
    juce::String k;
    k << b(learn) << b(mute_mode_.active()) << b(solo_mode_.active()) << "|";
    if (learn) {
        k << str(learn_->marked()) << "|";
    }
    switch (tile.kind()) {
    case Kind::cell: {
        const auto pos = position_in_slot(tile.index());
        k << static_cast<int>(pos) << "|" << str(tracks_.name(pos)) << "|" << static_cast<int>(tracks_.colour_at(pos)) << "|"
          << cell_look_key(cell_look_at(pos));
        k << b(drop_track_ == tracks_.engine_track(pos));
        if (learn) {
            k << learn_tag(ui::row_action_name({ui::RowActionKind::select, static_cast<int>(pos) + 1}))
              << learn_tag(ui::row_action_name({ui::RowActionKind::mute, static_cast<int>(pos) + 1}))
              << learn_tag(ui::row_action_name({ui::RowActionKind::solo, static_cast<int>(pos) + 1}));
        }
        break;
    }
    case Kind::solo_mode:
        k << b(solo_mode_.latched()) << b(solo_mode_.held());
        if (learn) {
            k << learn_tag("track_solo_mode");
        }
        break;
    case Kind::add:
        k << b(tracks_.full());
        if (learn) {
            k << learn_tag("track_add");
        }
        break;
    case Kind::mute_mode:
        k << b(mute_mode_.latched()) << b(mute_mode_.held());
        if (learn) {
            k << learn_tag("track_mute_mode");
        }
        break;
    case Kind::pin:
    case Kind::bar:
        k << static_cast<int>(scroll_.offset()) << "|" << static_cast<int>(s.selected) << "|"
          << static_cast<int>(tracks_.count()) << "|" << static_cast<juce::int64>(tracks_.serial());
        break;
    default: {
        // The edit strip's parts: the track's settings.
        if (const auto pos = strip_position()) {
            const auto e = tracks_.engine_track(*pos);
            const auto& t = s.tracks[e];
            k << static_cast<int>(*pos) << "|" << static_cast<juce::int64>(tracks_.serial()) << "|"
              << str(tracks_.name(*pos)) << "|" << str(ui::source_text(t.source)) << b(t.monitor) << b(t.mute)
              << b(t.solo) << b(typing_.active()) << str(typing_.text()) << "|" << static_cast<int>(tracks_.count());
        }
        if (tile.kind() == Kind::duplicate && learn) {
            k << learn_tag(ui::row_action_name({ui::RowActionKind::duplicate, 0}));
        }
        break;
    }
    }
    return k;
}

void TracksRowComponent::refresh_looks()
{
    for (auto& c : cells_) {
        if (c->isVisible()) {
            c->set_look(look_of(*c));
        }
    }
    for (auto* t : {add_.get(), mute_tile_.get(), solo_tile_.get(), pin_.get(), bar_.get()}) {
        if (t->isVisible()) {
            t->set_look(look_of(*t));
        }
    }
    if (const auto pos = strip_position()) {
        const auto e = tracks_.engine_track(*pos);
        const auto& t = model_.state().tracks[e];
        const juce::Colour c = colour_at(*pos);
        for (auto& p : strip_parts_) {
            if (!p->isVisible()) {
                continue;
            }
            p->set_colour(c);
            if (p->kind() == Kind::monitor) {
                p->set_unavailable(t.source.kind == engine::SourceKind::master ? "MST" : "");
            } else if (p->kind() == Kind::move_left) {
                p->set_unavailable(*pos == 0 ? "-" : "");
            } else if (p->kind() == Kind::move_right) {
                p->set_unavailable(*pos + 1 >= tracks_.count() ? "-" : "");
            }
            p->set_look(look_of(*p));
        }
        delete_.set_colour(c);
        delete_.set_unavailable(tracks_.count() <= 1 ? "LAST TRACK" : "");
    }
}

void TracksRowComponent::tick(std::uint32_t, double now)
{
    now_ms_ = now;
    const auto& s = model_.state();
    if (s.transport.bar != last_bar_ || s.transport.beat != last_beat_) {
        last_bar_ = s.transport.bar;
        last_beat_ = s.transport.beat;
        beat_ms_ = now;
    }
    // The engine's selected track is always on the row (selected elsewhere:
    // the utility window, a mapping), and in view when it changes.
    bool layout = false;
    if (s.selected < s.track_count && s.selected < ui::max_tracks && !tracks_.position_of(s.selected)) {
        layout = tracks_.enable(s.selected).has_value();
    }
    if (s.selected != last_selected_) {
        last_selected_ = s.selected;
        if (const auto pos = tracks_.position_of(s.selected)) {
            scroll_.bring_into_view(*pos, tracks_.count(), layout_.visible);
            if (strip_open() && !strip_.is_open(static_cast<int>(s.selected))) {
                if (typing_.active()) {
                    end_typing(false);
                }
                strip_.open(static_cast<int>(s.selected)); // the strip follows the selection
            }
        }
        layout = true;
    }
    if (layout) {
        apply_layout();
    } else {
        refresh_looks();
    }
}

void TracksRowComponent::scroll_to(std::size_t offset)
{
    scroll_.set_offset(offset, tracks_.count(), layout_.visible);
    apply_layout();
}

void TracksRowComponent::set_drop_track(std::optional<std::size_t> engine_track)
{
    if (engine_track != drop_track_) {
        drop_track_ = engine_track;
        refresh_looks();
    }
}

std::optional<std::size_t> TracksRowComponent::engine_track_at(juce::Point<int> p) const
{
    if (strip_open()) {
        return std::nullopt;
    }
    for (int slot = 0; slot < layout_.visible; ++slot) {
        const auto r = ui::cell_rect(layout_, slot);
        if (juce::Rectangle<int>(r.x, r.y, r.w, r.h).contains(p)) {
            const auto pos = position_in_slot(slot);
            if (pos < tracks_.count()) {
                return tracks_.engine_track(pos);
            }
        }
    }
    return std::nullopt;
}

void TracksRowComponent::load_demo()
{
    tracks_ = ui::TrackList(ui::max_tracks, ui::demo_track_count);
    for (std::size_t t = 0; t < ui::demo_track_count; ++t) {
        tracks_.rename(t, ui::demo_track_name(t));
    }
    (void)model_.select_track(1);
    apply_layout();
}

void TracksRowComponent::set_row(ui::TrackList list)
{
    if (typing_.active()) {
        end_typing(false);
    }
    strip_.close();
    delete_.reset();
    mute_mode_.exit();
    solo_mode_.exit();
    tracks_.replace(std::move(list));
    scroll_.set_offset(0, tracks_.count(), layout_.visible);
    if (tracks_.count() > 0) {
        (void)model_.select_track(tracks_.engine_track(0));
    }
    apply_layout();
}

// ---------------------------------------------------------------------------
// Actions

void TracksRowComponent::select_position(std::size_t position)
{
    if (position >= tracks_.count()) {
        return;
    }
    (void)model_.select_track(tracks_.engine_track(position));
    if (scroll_.bring_into_view(position, tracks_.count(), layout_.visible)) {
        apply_layout();
    } else {
        refresh_looks();
    }
}

void TracksRowComponent::toggle_mute(std::size_t position)
{
    if (position >= tracks_.count()) {
        return;
    }
    const auto e = tracks_.engine_track(position);
    (void)model_.set_track_mute(e, !model_.state().tracks[e].mute);
    refresh_looks();
}

void TracksRowComponent::toggle_solo(std::size_t position)
{
    if (position >= tracks_.count()) {
        return;
    }
    const auto e = tracks_.engine_track(position);
    (void)model_.set_track_solo(e, !model_.state().tracks[e].solo);
    refresh_looks(); // every cell: the others dim or light again
}

void TracksRowComponent::latch_solo_mode()
{
    mute_mode_.exit();
    if (!solo_mode_.latched()) {
        solo_mode_.toggle_latch();
    }
    refresh_looks();
}

void TracksRowComponent::add_track()
{
    const auto pos = tracks_.add();
    if (!pos) {
        message("16 TRACKS: THE ROW IS FULL", ui::MessageKind::failure);
        return;
    }
    // A new track starts clean (issue #172) and listens on IN 1-2 (0052),
    // monitor off, not muted.
    (void)model_.new_track(tracks_.engine_track(*pos));
    select_position(*pos);
    apply_layout();
}

void TracksRowComponent::duplicate_track()
{
    // The selected track (the strip's while it is open: it follows the
    // selection). The copy takes the lowest free engine track (ADR 0269:
    // the row decides what is free), goes right after the original, named
    // "BASS 2", in the first unused colour, and is selected (ADR 0268).
    const auto src_pos = strip_position() ? strip_position() : selected_position();
    if (!src_pos) {
        return;
    }
    const auto dst = tracks_.free_track();
    if (!dst) {
        message(str(ui::tracks_in_use_note(tracks_)), ui::MessageKind::failure);
        return;
    }
    if (typing_.active()) {
        end_typing(true);
    }
    delete_.reset();
    const auto src = tracks_.engine_track(*src_pos);
    const std::string original = tracks_.name(*src_pos);
    const std::string name = ui::duplicate_name(tracks_, *src_pos);
    const auto result = model_.duplicate_track(src, *dst);
    if (!result.ok && result.error != engine::Engine::DuplicateError::queue_full) {
        message(str(ui::duplicate_refusal(result.error)), ui::MessageKind::failure); // nothing changed
        return;
    }
    const auto pos = tracks_.insert_after(*src_pos, *dst);
    if (!pos) {
        return; // not reached: dst was free
    }
    tracks_.rename(*dst, name);
    if (strip_open()) {
        strip_.open(static_cast<int>(*dst)); // the strip follows onto the copy (its delete is the undo)
    }
    select_position(*pos);
    apply_layout();
    if (result.ok) {
        message(str(ui::duplicate_note(original, result.mod_dropped.size())));
    } else {
        // queue_full: a command didn't get through; the copy may be partial
        // (it stays on the row: deleting it is the undo).
        message(str(ui::duplicate_refusal(result.error)), ui::MessageKind::failure);
    }
}

void TracksRowComponent::open_strip(std::size_t position)
{
    if (position >= tracks_.count()) {
        return;
    }
    select_position(position);
    strip_.open(static_cast<int>(tracks_.engine_track(position)));
    delete_.reset();
    apply_layout();
}

void TracksRowComponent::close_strip()
{
    if (typing_.active()) {
        end_typing(false);
    }
    strip_.close();
    delete_.reset();
    apply_layout();
}

void TracksRowComponent::delete_strip_track()
{
    const auto pos = strip_position();
    if (!pos || tracks_.count() <= 1) {
        return;
    }
    const auto e = tracks_.engine_track(*pos);
    const juce::String gone = str(ui::track_number(*pos)) + " " + str(tracks_.name(*pos));
    // The track goes quiet, stops listening and loses its sound; its engine
    // track is free for the next + ADD (issue #92).
    (void)model_.delete_track(e);
    tracks_.remove(*pos);
    strip_.close();
    select_position(*pos > 0 ? *pos - 1 : 0);
    apply_layout();
    message("DELETED " + gone);
}

void TracksRowComponent::move_strip_track(int direction)
{
    const auto pos = strip_position() ? strip_position() : selected_position();
    if (!pos) {
        return;
    }
    if (const auto to = tracks_.move(*pos, direction)) {
        scroll_.bring_into_view(*to, tracks_.count(), layout_.visible);
        apply_layout();
    }
}

void TracksRowComponent::perform(const ui::RowAction& action, bool pressed)
{
    if (!pressed) {
        return;
    }
    using K = ui::RowActionKind;
    const auto count = tracks_.count();
    const auto sel = selected_position();
    switch (action.kind) {
    case K::select:
        select_position(static_cast<std::size_t>(action.n - 1));
        break;
    case K::mute:
        toggle_mute(static_cast<std::size_t>(action.n - 1));
        break;
    case K::solo:
        toggle_solo(static_cast<std::size_t>(action.n - 1));
        break;
    case K::solo_mode:
        solo_mode_.toggle_latch();
        if (solo_mode_.active()) {
            mute_mode_.exit(); // one mode at a time
        }
        refresh_looks();
        break;
    case K::slot: {
        const auto pos = scroll_.offset() + static_cast<std::size_t>(action.n - 1);
        if (pos < count) {
            select_position(pos);
        }
        break;
    }
    case K::prev:
        if (sel && *sel > 0) {
            select_position(*sel - 1);
        }
        break;
    case K::next:
        if (sel && *sel + 1 < count) {
            select_position(*sel + 1);
        }
        break;
    case K::scroll_left:
    case K::scroll_right:
        if (scroll_.scroll(action.kind == K::scroll_left ? -8 : 8, count, layout_.visible)) {
            apply_layout();
        }
        break;
    case K::add: add_track(); break;
    case K::mute_mode:
        mute_mode_.toggle_latch();
        if (mute_mode_.active()) {
            solo_mode_.exit();
        }
        refresh_looks();
        break;
    case K::mute_selected:
        if (sel) {
            toggle_mute(*sel);
        }
        break;
    case K::edit:
        if (sel) {
            open_strip(*sel);
        }
        break;
    case K::duplicate: duplicate_track(); break;
    }
}

// ---------------------------------------------------------------------------
// Pointer

void TracksRowComponent::tile_pressed(const RowTile& tile, juce::Point<float> at)
{
    if (typing_.active() && tile.kind() != Kind::name) {
        end_typing(true);
    }
    const auto count = tracks_.count();
    const auto learn_select = [this](const std::string& action) {
        learn_->select(action); // the part to learn; the next MIDI control binds
        refresh_looks();
    };
    switch (tile.kind()) {
    case Kind::cell:
        drag_offset_ = scroll_.offset();
        dragged_ = false;
        return; // a tap selects on release; a swipe scrolls
    case Kind::add:
        if (learning()) {
            learn_select("track_add");
        } else if (mute_mode_.active() || solo_mode_.active()) {
            mute_mode_.exit(); // + ADD is MUTE MODE's (and SOLO MODE's) exit while it is on
            solo_mode_.exit();
            refresh_looks();
        } else {
            add_track();
        }
        return;
    case Kind::mute_mode:
        if (learning()) {
            learn_select("track_mute_mode");
        } else {
            mute_mode_.toggle_latch();
            if (mute_mode_.active()) {
                solo_mode_.exit();
            }
            refresh_looks();
        }
        return;
    case Kind::solo_mode:
        if (learning()) {
            learn_select("track_solo_mode");
        } else {
            solo_mode_.tile_down(); // held while down; a tap latches (issue #177)
            mute_mode_.exit();
            refresh_looks();
        }
        return;
    case Kind::pin:
        if (const auto sel = selected_position()) {
            scroll_.bring_into_view(*sel, count, layout_.visible); // the row jumps back
            apply_layout();
        }
        return;
    case Kind::bar:
        if (const auto pos = ui::position_at(layout_, count, static_cast<int>(at.x) + layout_.position_bar.x)) {
            if (scroll_.bring_into_view(*pos, count, layout_.visible)) {
                apply_layout(); // into view; the selection stays
            }
        }
        return;
    default: break;
    }

    // The edit strip.
    const auto pos = strip_position();
    if (!pos) {
        return;
    }
    if (tile.kind() == Kind::duplicate) {
        if (learning()) {
            learn_select(ui::row_action_name({ui::RowActionKind::duplicate, 0}));
        } else {
            duplicate_track();
        }
        return;
    }
    const auto e = tracks_.engine_track(*pos);
    const auto& t = model_.state().tracks[e];
    switch (tile.kind()) {
    case Kind::done: close_strip(); return;
    case Kind::name:
        if (!typing_.active()) {
            begin_typing();
        }
        return;
    case Kind::colour:
        tracks_.set_colour(e, static_cast<std::uint8_t>((tracks_.colour(e) + 1) % ui::tracks::colours));
        apply_layout();
        return;
    case Kind::swatch:
        tracks_.set_colour(e, static_cast<std::uint8_t>(tile.index()));
        apply_layout();
        return;
    case Kind::source:
        (void)model_.set_track_source(e, ui::next_source(t.source, model_.state().input_channels));
        if (model_.state().tracks[e].source.kind == engine::SourceKind::master && t.monitor) {
            (void)model_.set_track_monitor(e, false); // MST never monitors (0035)
        }
        break;
    case Kind::monitor: (void)model_.set_track_monitor(e, !t.monitor); break;
    case Kind::mute: (void)model_.set_track_mute(e, !t.mute); break;
    case Kind::solo: (void)model_.set_track_solo(e, !t.solo); break;
    case Kind::move_left: move_strip_track(-1); return;
    case Kind::move_right: move_strip_track(1); return;
    default: break;
    }
    refresh_looks();
}

void TracksRowComponent::tile_dragged(const RowTile& tile, float dx)
{
    if (tile.kind() != Kind::cell) {
        return;
    }
    // A swipe scrolls by whole cells (0052): half a cell's travel moves one.
    dragged_ = true;
    const auto cells = static_cast<long long>(std::lround(-dx / static_cast<float>(ui::tracks::pitch)));
    const auto target = std::max(0LL, static_cast<long long>(drag_offset_) + cells);
    if (static_cast<std::size_t>(target) != scroll_.offset()) {
        scroll_.set_offset(static_cast<std::size_t>(target), tracks_.count(), layout_.visible);
        apply_layout();
    }
}

namespace {

// The action a tap on a cell takes now (MIDI learn picks it).
ui::RowActionKind cell_action_kind(const ui::MuteMode& mute, const ui::SoloMode& solo) noexcept
{
    if (solo.active()) {
        return ui::RowActionKind::solo;
    }
    return mute.active() ? ui::RowActionKind::mute : ui::RowActionKind::select;
}

} // namespace

void TracksRowComponent::tile_released(const RowTile& tile, ui::PressGesture::Release release)
{
    if (tile.kind() == Kind::solo_mode) {
        if (solo_mode_.held()) {
            solo_mode_.tile_up(release == ui::PressGesture::Release::tap);
            refresh_looks();
        }
        return;
    }
    if (tile.kind() != Kind::cell || release != ui::PressGesture::Release::tap || dragged_) {
        return;
    }
    const auto pos = position_in_slot(tile.index());
    if (pos >= tracks_.count()) {
        return;
    }
    if (learning()) {
        learn_->select(ui::row_action_name({cell_action_kind(mute_mode_, solo_mode_), static_cast<int>(pos) + 1}));
        refresh_looks();
        return;
    }
    if (solo_mode_.active()) {
        toggle_solo(pos); // SOLO MODE: taps solo instead of selecting (issue #177)
        return;
    }
    if (mute_mode_.active()) {
        toggle_mute(pos); // MUTE MODE: taps mute instead of selecting
        return;
    }
    select_position(pos); // tap selects, nothing else (0052)
}

void TracksRowComponent::tile_long_pressed(const RowTile& tile)
{
    if (tile.kind() != Kind::cell || learning() || dragged_) {
        return;
    }
    open_strip(position_in_slot(tile.index()));
}

void TracksRowComponent::mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails& wheel)
{
    if (strip_open()) {
        return;
    }
    wheel_ += std::abs(wheel.deltaX) > std::abs(wheel.deltaY) ? -wheel.deltaX : -wheel.deltaY;
    int cells = 0;
    while (wheel_ >= 0.1f) {
        wheel_ -= 0.1f;
        ++cells;
    }
    while (wheel_ <= -0.1f) {
        wheel_ += 0.1f;
        --cells;
    }
    if (cells != 0 && scroll_.scroll(cells, tracks_.count(), layout_.visible)) {
        apply_layout();
    }
}

// ---------------------------------------------------------------------------
// Keys

bool TracksRowComponent::key_pressed(const juce::KeyPress& key)
{
    const auto mods = key.getModifiers();
    const int code = key.getKeyCode();
    const bool repeat = std::find(held_keys_.begin(), held_keys_.end(), code) != held_keys_.end();
    const auto act = [&](ui::RowAction a) {
        if (!repeat) {
            held_keys_.push_back(code);
            perform(a, true);
        }
        return true;
    };
    using K = ui::RowActionKind;
    if (shortcut_down(mods)) { // Cmd on a Mac (issue #269)
        if (mods.isAltDown()) {
            return false;
        }
        if (code == 'T' || code == 't') {
            return act({K::add, 0});
        }
        if (code == 'D' || code == 'd') {
            return act({K::duplicate, 0}); // issue #233 (SCENES takes it first while its scene strip is open)
        }
        if (code == 'M' || code == 'm') {
            return act({K::mute_selected, 0});
        }
        if (code == 'R' || code == 'r') {
            if (!repeat) {
                held_keys_.push_back(code);
                if (const auto sel = selected_position(); sel && !typing_.active()) {
                    if (!strip_open()) {
                        open_strip(*sel);
                    }
                    begin_typing(); // Ctrl+R renames (0074)
                }
            }
            return true;
        }
        if (code == juce::KeyPress::leftKey || code == juce::KeyPress::rightKey) {
            if (!repeat) {
                held_keys_.push_back(code);
                move_strip_track(code == juce::KeyPress::leftKey ? -1 : 1);
            }
            return true;
        }
        if (code == juce::KeyPress::deleteKey || code == juce::KeyPress::backspaceKey) {
            if (!repeat) {
                held_keys_.push_back(code);
                if (const auto sel = selected_position(); sel && tracks_.count() > 1) {
                    if (!strip_open()) {
                        open_strip(*sel);
                    }
                    delete_.arm(); // shows the cross and the check; Enter / Esc
                }
            }
            return true;
        }
        return false;
    }
    if (mods.isAltDown() || command_key_down(mods)) { // Ctrl on a Mac: no shortcut, no plain key
        return false;
    }
    if (code == juce::KeyPress::escapeKey) {
        if (strip_open()) {
            if (delete_.state() == ui::TwoStepDelete::State::armed) {
                delete_.reset();
            } else {
                close_strip();
            }
            return true;
        }
        if (mute_mode_.latched() || solo_mode_.latched()) {
            mute_mode_.exit();
            solo_mode_.exit();
            refresh_looks();
            return true;
        }
        return false;
    }
    if (code == juce::KeyPress::returnKey && strip_open()) {
        if (delete_.state() == ui::TwoStepDelete::State::armed) {
            delete_.reset();
            delete_strip_track();
        } else {
            close_strip();
        }
        return true;
    }
    if (code == '`' || code == '~') {
        if (!mute_key_down_) {
            mute_key_down_ = true;
            mute_mode_.key_down(now_ms());
            solo_mode_.exit(); // one mode at a time
            refresh_looks();
        }
        return true;
    }
    if (code == '[' || code == '{') {
        return act({mods.isShiftDown() ? K::scroll_left : K::prev, 0});
    }
    if (code == ']' || code == '}') {
        return act({mods.isShiftDown() ? K::scroll_right : K::next, 0});
    }
    if (!mods.isShiftDown() && code >= '1' && code <= '8') {
        return act({K::slot, code - '0'});
    }
    return false;
}

void TracksRowComponent::key_state_changed()
{
    std::erase_if(held_keys_, [](int code) { return !juce::KeyPress::isKeyCurrentlyDown(code); });
    if (mute_key_down_ && !juce::KeyPress::isKeyCurrentlyDown('`')) {
        mute_key_down_ = false;
        mute_mode_.key_up(now_ms());
        refresh_looks();
    }
}

void TracksRowComponent::begin_typing()
{
    const auto pos = strip_position();
    if (!pos) {
        return;
    }
    typing_.begin(tracks_.custom_name(tracks_.engine_track(*pos)));
    const auto& r = strip_layout_.name;
    capture_->setBounds(r.x, r.y, r.w, r.h);
    capture_->setVisible(true);
    capture_->toFront(false);
    capture_->grabKeyboardFocus();
    refresh_looks();
}

void TracksRowComponent::typing_key(const juce::KeyPress& key)
{
    const int code = key.getKeyCode();
    if (code == juce::KeyPress::returnKey) {
        end_typing(true);
        close_strip(); // Enter in Name closes the strip (0052)
        return;
    }
    if (code == juce::KeyPress::escapeKey) {
        end_typing(false);
        return;
    }
    if (code == juce::KeyPress::backspaceKey) {
        typing_.backspace();
    } else {
        const auto c = key.getTextCharacter();
        if (c > 0 && c < 128) {
            (void)typing_.key(static_cast<char>(c));
        }
    }
    refresh_looks();
}

void TracksRowComponent::rename_track(std::size_t engine_track, std::string name)
{
    tracks_.rename(engine_track, std::move(name));
    refresh_looks();
}

void TracksRowComponent::end_typing(bool commit)
{
    if (!typing_.active()) {
        return;
    }
    const auto pos = strip_position();
    if (commit && pos) {
        tracks_.rename(tracks_.engine_track(*pos), typing_.commit()); // empty: back to the default
    } else {
        typing_.cancel();
    }
    if (return_focus) {
        return_focus(); // the keys go back to the instrument
    }
    capture_->setVisible(false);
    refresh_looks();
}

// ---------------------------------------------------------------------------
// Painting

void TracksRowComponent::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    const auto pos = strip_position();
    if (!pos) {
        return;
    }
    // The edit strip: the row in the track's colour, the labels over the
    // controls.
    const juce::Colour c = colour_at(*pos);
    const auto& l = strip_layout_;
    g.setColour(c);
    g.drawRect(getLocalBounds().withHeight(ui::tracks::cell_h), 1);
    const auto label = [&](const ui::Rect& r, const juce::String& s) {
        text(g, s, {r.x, l.label_y, std::max(r.w, 80), 16}, c, 12.0f);
    };
    label(l.name, typing_.active() ? juce::String("NAME  ENTER / ESC") : "NAME  " + shortcut_label("R"));
    label(l.colour, "COLOUR");
    label(l.source, "SOURCE");
    label(l.monitor, "MONITOR");
    label(l.mute, "MUTE");
    label(l.solo, "SOLO");
    label(l.move_left, "MOVE");
    label(l.dup, "DUPLICATE");
    label(l.del, "DELETE");
}

void TracksRowComponent::paint_tile(juce::Graphics& g, const RowTile& tile) const
{
    const auto r = tile.getLocalBounds();
    switch (tile.kind()) {
    case Kind::cell: {
        const auto pos = position_in_slot(tile.index());
        if (pos < tracks_.count()) {
            paint_cell(g, r, pos);
        } else {
            g.fillAll(theme::background);
        }
        return;
    }
    case Kind::add: paint_add(g, r, false); return;
    case Kind::mute_mode: paint_mute_mode(g, r); return;
    case Kind::solo_mode: paint_solo_mode(g, r); return;
    case Kind::pin: paint_pin(g, r); return;
    case Kind::bar: paint_bar(g, r); return;
    default: paint_strip_part(g, r, tile); return;
    }
}

void TracksRowComponent::paint_cell(juce::Graphics& g, juce::Rectangle<int> r, std::size_t pos) const
{
    const auto l = cell_look_at(pos);
    // Silenced by another track's solo (issue #177): the whole cell dims.
    const juce::Colour c = l.solo_dim ? theme::dim(colour_at(pos)) : colour_at(pos);
    const bool sel = l.selected;
    const juce::Colour fg = sel ? theme::background : c;
    const juce::Colour dim_fg = sel ? theme::dim(theme::background) : theme::dim(c);
    g.setColour(sel ? c : theme::background);
    g.fillRect(r);

    // The frame: the state class by shape.
    const auto rf = r.toFloat();
    switch (l.frame) {
    case ui::CellFrame::error:
        g.setColour(theme::alarm);
        g.drawRect(r, l.frame_px);
        break;
    case ui::CellFrame::doubled:
        g.setColour(fg);
        g.drawRect(r, 1);
        g.drawRect(r.reduced(3), 1);
        break;
    case ui::CellFrame::dotted:
        g.setColour(fg);
        pattern_rect(g, rf.reduced(1.0f), 1.5f, 3.0f, 2.0f);
        break;
    case ui::CellFrame::dashed:
        if (l.frame_px > 1) {
            g.setColour(fg);
            g.drawRect(r, l.frame_px);
        } else {
            g.setColour(sel ? fg : dim_fg);
            pattern_rect(g, rf.reduced(0.5f), 5.0f, 3.0f, 1.0f);
        }
        break;
    case ui::CellFrame::solid:
        g.setColour(l.frame_px > 1 ? fg : dim_fg);
        g.drawRect(r, l.frame_px);
        break;
    }
    // The stripe: identity, always solid (gone in STOP ARMED's off half).
    if (l.stripe) {
        g.setColour(fg);
        g.fillRect(r.withHeight(ui::tracks::stripe_h));
    }

    constexpr int inset = 7;
    auto in = r.reduced(inset, 0).withTrimmedTop(ui::tracks::stripe_h + 3).withTrimmedBottom(6);

    // Number and name; the M block when muted (hollow in MUTE MODE).
    auto line1 = in.removeFromTop(18);
    const bool m_block = l.muted || mute_mode_.active();
    if (m_block) {
        const juce::Rectangle<int> box(line1.getRight() - 20, line1.getY(), 20, 18);
        if (l.muted) {
            g.setColour(fg);
            g.fillRect(box);
            text(g, "M", box, sel ? c : theme::background, 15.0f, juce::Justification::centred);
        } else {
            g.setColour(dim_fg);
            pattern_rect(g, box.toFloat().reduced(0.5f), 2.0f, 2.0f, 1.0f);
            text(g, "M", box, dim_fg, 15.0f, juce::Justification::centred);
        }
        line1.removeFromRight(24);
    }
    // The S block beside it when soloed (hollow in SOLO MODE; issue #177).
    if (l.soloed || solo_mode_.active()) {
        const juce::Rectangle<int> box(line1.getRight() - 20, line1.getY(), 20, 18);
        if (l.soloed) {
            g.setColour(fg);
            g.fillRect(box);
            text(g, "S", box, sel ? c : theme::background, 15.0f, juce::Justification::centred);
        } else {
            g.setColour(dim_fg);
            pattern_rect(g, box.toFloat().reduced(0.5f), 2.0f, 2.0f, 1.0f);
            text(g, "S", box, dim_fg, 15.0f, juce::Justification::centred);
        }
        line1.removeFromRight(24);
    }
    {
        const juce::String number = str(ui::track_number(pos));
        g.setColour(fg);
        g.setFont(theme::font(15.0f));
        text_cache::draw(g, number, line1.removeFromLeft(24), juce::Justification::centredLeft, false, fg);
        line1.removeFromLeft(4);
        text_cache::draw(g, str(ui::cut_name(tracks_.name(pos))), line1, juce::Justification::centredLeft, true, fg);
    }

    // The state line.
    in.removeFromTop(4);
    auto line2 = in.removeFromTop(17);
    if (l.state_alarm) {
        g.setColour(theme::alarm);
        g.fillRect(line2.withWidth(std::min(line2.getWidth(), 8 + juce::roundToInt(text_cache::width(
                                                                       theme::font(14.0f), str(l.state))))));
        text(g, str(l.state), line2.reduced(4, 0), theme::background, 14.0f);
    } else {
        const juce::Colour ink = l.state_lavender && !sel ? theme::lavender : fg;
        if (l.glyph != ui::CellGlyph::none) {
            glyph(g, l.glyph, line2.removeFromLeft(10).withSizeKeepingCentre(10, 10).toFloat(), ink);
            line2.removeFromLeft(5);
        }
        // Fitted from the line's left: the same glyphs as in a box of the
        // text's own width, and a box that does not move with the text, so
        // the next step's counter (CLIP_012 06/16) is made ahead in the
        // same box (issue #150).
        text(g, str(l.state), line2, ink, 14.0f);
        if (!l.state_next.empty()) {
            text_cache::prepare_fitted(g, str(l.state_next), line2, juce::Justification::centredLeft, 1, 0.75f, ink);
        }
        if (l.beats > 0) {
            // The countdown squares (0021): beats left to the bar line, steady.
            const int w = juce::roundToInt(text_cache::width(theme::font(14.0f), str(l.state)));
            line2.removeFromLeft(std::min(line2.getWidth(), w + 2));
            line2.removeFromLeft(4);
            for (int i = 0; i < l.beats && line2.getWidth() >= 9; ++i) {
                const auto sq = line2.removeFromLeft(9).withSizeKeepingCentre(9, 9);
                line2.removeFromLeft(3);
                if (i < l.beats_lit) {
                    g.setColour(fg);
                    g.fillRect(sq);
                } else {
                    g.setColour(dim_fg);
                    g.drawRect(sq, 1);
                }
            }
        }
    }

    // The meter and the source tag.
    auto line3 = in.removeFromBottom(12);
    if (learning()) {
        // MIDI learn: the cell's tag (SELECT, MUTE in MUTE MODE, SOLO in SOLO MODE).
        paint_learn(g, r, ui::row_action_name({cell_action_kind(mute_mode_, solo_mode_), static_cast<int>(pos) + 1}));
    }
    juce::String tag = str(l.source_tag);
    const int tag_w = tag.isEmpty() ? 0 : juce::roundToInt(text_cache::width(theme::font(12.0f), tag)) + (l.source_lost ? 14 : 2);
    auto tag_area = line3.removeFromRight(tag_w);
    if (l.meter) {
        for (int i = 0; i < ui::tracks::meter_segments; ++i) {
            const juce::Rectangle<int> seg(line3.getX() + i * 9, line3.getY() + 1, 7, 10);
            const bool lit = i < l.meter_lit;
            const juce::Colour sc = lit && i == ui::tracks::meter_segments - 1 && !l.solo_dim ? theme::alarm : fg; // dimmed: never red
            if (lit && !l.meter_hollow) {
                g.setColour(sc);
                g.fillRect(seg);
            } else {
                g.setColour(lit ? sc : dim_fg);
                g.drawRect(seg, 1);
            }
        }
    } else if (l.hint.size() > 0) {
        text(g, str(l.hint), line3, l.state_lavender && !sel ? theme::lavender : dim_fg, 11.0f);
    }
    if (!tag.isEmpty() && !learning()) {
        const juce::Colour tc = l.source_lost && !sel ? theme::lavender : fg;
        if (l.source_lost) {
            // ∅ (drawn): the source's channel is not on the device.
            const auto o = tag_area.removeFromRight(11).withSizeKeepingCentre(9, 9).toFloat();
            g.setColour(tc);
            g.drawEllipse(o, 1.2f);
            g.drawLine(o.getX() - 1.0f, o.getBottom() + 1.0f, o.getRight() + 1.0f, o.getY() - 1.0f, 1.2f);
            tag_area.removeFromRight(3);
        }
        text(g, tag, tag_area, tc, 12.0f, juce::Justification::centredRight);
    }
    if (drop_track_ && *drop_track_ == tracks_.engine_track(pos)) {
        // A file over the frame loads here (issue #81, 0021): the cell inverts.
        g.setColour(c);
        g.fillRect(r);
        text(g, "DROP TO LOAD", r.reduced(6, 0), theme::background, 15.0f, juce::Justification::centred);
    }
}

void TracksRowComponent::paint_learn(juce::Graphics& g, juce::Rectangle<int> r, const std::string& action) const
{
    // MIDI learn (0052): a lavender tag per part; the part waiting for a
    // control gets a 3 px lavender frame.
    if (learn_ != nullptr && learn_->marked() == action) {
        g.setColour(theme::lavender);
        g.drawRect(r, 3);
    }
    const juce::String tag = learn_tag(action);
    const juce::String label = tag.isNotEmpty() ? tag : juce::String("+ LEARN");
    const auto font = theme::font(10.0f);
    const int w = std::min(r.getWidth(), juce::roundToInt(text_cache::width(font, label)) + 6);
    const juce::Rectangle<int> box(r.getRight() - w - 4, r.getBottom() - 17, w, 13);
    g.setFont(font);
    if (tag.isNotEmpty()) {
        g.setColour(theme::lavender);
        g.fillRect(box);
        g.setColour(theme::background);
    } else {
        g.setColour(theme::background);
        g.fillRect(box);
        g.setColour(theme::lavender);
        pattern_rect(g, box.toFloat().reduced(0.5f), 2.0f, 2.0f, 1.0f);
    }
    text_cache::draw(g, label, box, juce::Justification::centred, false, tag.isNotEmpty() ? theme::background : theme::lavender);
}

void TracksRowComponent::paint_add(juce::Graphics& g, juce::Rectangle<int> r, bool) const
{
    g.fillAll(theme::background);
    auto in = r.reduced(8, 6);
    if (mute_mode_.active() || solo_mode_.active()) {
        // MUTE MODE and SOLO MODE: + ADD is their exit.
        g.setColour(theme::lavender);
        g.fillRect(r);
        text(g, "EXIT", in.removeFromTop(34), theme::background, 20.0f, juce::Justification::centred);
        text(g, solo_mode_.active() ? "SOLO MODE" : "MUTE MODE", in, theme::background, 12.0f,
             juce::Justification::centred);
    } else if (tracks_.full()) {
        g.setColour(theme::dim(theme::green));
        pattern_rect(g, r.toFloat().reduced(0.5f), 1.5f, 2.5f, 1.0f);
        text(g, "+ ADD", in.removeFromTop(34), theme::dim(theme::green), 20.0f, juce::Justification::centred);
        text(g, "16 TRACKS", in, theme::dim(theme::green), 12.0f, juce::Justification::centred);
    } else {
        g.setColour(theme::green);
        pattern_rect(g, r.toFloat().reduced(0.5f), 5.0f, 3.0f, 1.0f);
        text(g, "+ ADD", in.removeFromTop(34), theme::green, 20.0f, juce::Justification::centred);
        text(g, shortcut_label("T"), in, theme::lavender, 12.0f, juce::Justification::centred);
    }
    if (learning()) {
        paint_learn(g, r, "track_add");
    }
}

namespace {

// MUTE MODE and SOLO MODE (issue #177): two 66 x 44 tiles in the column
// beside + ADD; each paints 2 px short of the edge they share.
void paint_mode_tile(juce::Graphics& g, juce::Rectangle<int> r, const char* word, bool on, const char* sub,
                     juce::Colour colour)
{
    g.fillAll(theme::background);
    const juce::Colour ink = on ? theme::background : colour;
    if (on) {
        g.setColour(colour);
        g.fillRect(r);
    } else {
        theme::draw_frame(g, r, colour);
    }
    auto in = r.reduced(3, 3);
    text(g, word, in.removeFromTop(20), ink, 15.0f, juce::Justification::centred);
    text(g, sub, in, on ? ink : theme::lavender, 10.0f, juce::Justification::centred);
}

} // namespace

void TracksRowComponent::paint_mute_mode(juce::Graphics& g, juce::Rectangle<int> r) const
{
    const bool on = mute_mode_.active();
    g.fillAll(theme::background);
    const auto box = r.withTrimmedBottom(2);
    paint_mode_tile(g, box, "MUTE", on, on ? (mute_mode_.latched() ? "ON" : "HELD") : "HOLD `", theme::green);
    if (learning()) {
        paint_learn(g, box, "track_mute_mode");
    }
}

void TracksRowComponent::paint_solo_mode(juce::Graphics& g, juce::Rectangle<int> r) const
{
    // No key of its own (0203): hold the tile, or tap it to latch.
    const bool on = solo_mode_.active();
    g.fillAll(theme::background);
    const auto box = r.withTrimmedTop(2);
    paint_mode_tile(g, box, "SOLO", on, on ? (solo_mode_.latched() ? "ON" : "HELD") : "TAP / HOLD", theme::green);
    if (learning()) {
        paint_learn(g, box, "track_solo_mode");
    }
}

void TracksRowComponent::paint_pin(juce::Graphics& g, juce::Rectangle<int> r) const
{
    // A selected track scrolled off screen (0052): a tab in its colour at
    // the edge it went off; a tap brings it back.
    const auto sel = selected_position();
    if (!sel) {
        return;
    }
    const auto side = scroll_.pin(*sel, tracks_.count(), layout_.visible);
    g.setColour(colour_at(*sel));
    g.fillRect(r);
    auto in = r.reduced(4, 12);
    triangle(g, in.removeFromTop(18).withSizeKeepingCentre(12, 14).toFloat(), side == ui::PinSide::right, true,
             theme::background);
    in.removeFromTop(6);
    text(g, str(ui::track_number(*sel)), in.removeFromTop(20), theme::background, 15.0f, juce::Justification::centred);
}

void TracksRowComponent::paint_bar(juce::Graphics& g, juce::Rectangle<int> r) const
{
    g.fillAll(theme::background);
    const auto sel = selected_position();
    for (const auto& seg : ui::position_bar(layout_, tracks_.count(), scroll_, sel ? *sel : ui::max_tracks)) {
        const juce::Colour c = colour_at(seg.position);
        g.setColour(seg.on_screen ? c : theme::dim(c));
        g.fillRect(juce::Rectangle<int>(seg.r.x - layout_.position_bar.x, seg.r.y - layout_.position_bar.y, seg.r.w,
                                        seg.r.h)
                       .getIntersection(r));
    }
}

void TracksRowComponent::paint_strip_part(juce::Graphics& g, juce::Rectangle<int> r, const RowTile& tile) const
{
    g.fillAll(theme::background);
    const auto pos = strip_position();
    if (!pos) {
        return;
    }
    const auto e = tracks_.engine_track(*pos);
    const auto& t = model_.state().tracks[e];
    const juce::Colour c = colour_at(*pos);
    const auto boxed = [&](const juce::String& s, bool filled, float size = 16.0f) {
        if (tile.unavailable()) {
            g.setColour(theme::dim(c));
            pattern_rect(g, r.toFloat().reduced(0.5f), 1.5f, 2.5f, 1.0f);
            text(g, s, r.reduced(4), theme::dim(c), size, juce::Justification::centred);
            return;
        }
        if (filled) {
            g.setColour(c);
            g.fillRect(r);
        } else {
            theme::draw_frame(g, r, c);
        }
        text(g, s, r.reduced(4), filled ? theme::background : c, size, juce::Justification::centred);
    };
    switch (tile.kind()) {
    case Kind::done: {
        g.setColour(c);
        g.fillRect(r);
        auto in = r.reduced(4, 14);
        text(g, str(ui::track_number(*pos)), in.removeFromTop(24), theme::background, 18.0f, juce::Justification::centred);
        text(g, "DONE", in, theme::background, 16.0f, juce::Justification::centred);
        return;
    }
    case Kind::name: {
        const bool typing = typing_.active();
        g.setColour(c);
        g.drawRect(r, typing ? 3 : 1);
        const juce::String s = typing ? str(typing_.text()) + "_" : str(tracks_.name(*pos));
        text(g, s, r.reduced(8, 2), typing && typing_.text().empty() ? theme::dim(c) : c, 16.0f);
        return;
    }
    case Kind::colour: {
        g.setColour(c);
        g.fillRect(r);
        text(g, "NEXT", r.reduced(4), theme::background, 12.0f, juce::Justification::centredBottom);
        return;
    }
    case Kind::swatch: {
        const auto i = static_cast<std::uint8_t>(tile.index());
        g.setColour(palette(i));
        g.fillRect(r);
        if (tracks_.colour(e) == i) {
            g.setColour(theme::background);
            g.drawRect(r.reduced(3), 3);
            g.fillRect(r.withSizeKeepingCentre(10, 10));
        }
        return;
    }
    case Kind::source: {
        const juce::String s = t.source.live() ? str(ui::source_text(t.source)) : juce::String("NONE");
        theme::draw_frame(g, r, c);
        auto in = r.reduced(8, 0);
        triangle(g, in.removeFromRight(10).withSizeKeepingCentre(8, 12).toFloat(), true, true, c);
        text(g, s, in, c, 16.0f);
        return;
    }
    case Kind::monitor: boxed(t.monitor ? "ON" : "OFF", t.monitor); return;
    case Kind::mute: boxed("M", t.mute, 18.0f); return;
    case Kind::solo: boxed("S", t.solo, 18.0f); return;
    case Kind::move_left:
    case Kind::move_right: {
        const bool right = tile.kind() == Kind::move_right;
        const juce::Colour ink = tile.unavailable() ? theme::dim(c) : c;
        if (tile.unavailable()) {
            g.setColour(ink);
            pattern_rect(g, r.toFloat().reduced(0.5f), 1.5f, 2.5f, 1.0f);
        } else {
            theme::draw_frame(g, r, c);
        }
        triangle(g, r.withSizeKeepingCentre(12, 16).toFloat(), right, true, ink);
        return;
    }
    case Kind::duplicate: {
        // DUPLICATE (issue #233): dimmed and dotted while all 16 are on the
        // row, still tappable (it says "16 TRACKS IN USE").
        const bool full = tracks_.full();
        const juce::Colour ink = full ? theme::dim(c) : c;
        if (full) {
            g.setColour(ink);
            pattern_rect(g, r.toFloat().reduced(0.5f), 1.5f, 2.5f, 1.0f);
        } else {
            theme::draw_frame(g, r, c);
        }
        auto in = r.reduced(4, 3);
        text(g, "DUP", in.removeFromTop(22), ink, 16.0f, juce::Justification::centred);
        text(g, full ? juce::String(static_cast<int>(tracks_.capacity())) + " IN USE" : shortcut_label("D"), in, full ? ink : theme::lavender, 10.0f, juce::Justification::centred);
        if (learning()) {
            paint_learn(g, r, ui::row_action_name({ui::RowActionKind::duplicate, 0}));
        }
        return;
    }
    default: return;
    }
}

} // namespace pun::app
