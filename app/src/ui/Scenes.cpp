// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "Scenes.h"

#include "Shortcut.h"
#include "TextCache.h"
#include "Theme.h"
#include "WindowPlacement.h"

#include <algorithm>
#include <cmath>

namespace pun::app {

namespace {

using Kind = ScenePart::Kind;

juce::Rectangle<int> to_juce(const ui::Rect& r)
{
    return {r.x, r.y, r.w, r.h};
}

juce::String str(const std::string& s)
{
    return juce::String::fromUTF8(s.data(), static_cast<int>(s.size()));
}

void text(juce::Graphics& g, const juce::String& s, juce::Rectangle<int> r, juce::Colour c, float size,
          juce::Justification just = juce::Justification::centredLeft)
{
    g.setColour(c);
    g.setFont(theme::font(size));
    text_cache::draw_fitted(g, s, r, just, 1, 0.75f, c);
}

// What text() will draw soon (the next bar's counter), made ahead (issue #150).
void prepare(juce::Graphics& g, const juce::String& s, juce::Rectangle<int> r, juce::Colour c, float size)
{
    if (s.isNotEmpty()) {
        g.setFont(theme::font(size));
        text_cache::prepare_fitted(g, s, r, juce::Justification::centredLeft, 1, 0.75f, c);
    }
}

void triangle(juce::Graphics& g, juce::Rectangle<float> r, bool right, juce::Colour c)
{
    juce::Path p;
    if (right) {
        p.addTriangle(r.getX(), r.getY(), r.getRight(), r.getCentreY(), r.getX(), r.getBottom());
    } else {
        p.addTriangle(r.getRight(), r.getY(), r.getX(), r.getCentreY(), r.getRight(), r.getBottom());
    }
    g.setColour(c);
    g.fillPath(p);
}

void vertical_triangle(juce::Graphics& g, juce::Rectangle<float> r, bool up, juce::Colour c)
{
    juce::Path p;
    if (up) {
        p.addTriangle(r.getX(), r.getBottom(), r.getCentreX(), r.getY(), r.getRight(), r.getBottom());
    } else {
        p.addTriangle(r.getX(), r.getY(), r.getCentreX(), r.getBottom(), r.getRight(), r.getY());
    }
    g.setColour(c);
    g.fillPath(p);
}

// The meta line's glyph, 8 px (the font may not have them).
void glyph(juce::Graphics& g, ui::SceneGlyph kind, juce::Rectangle<float> r, juce::Colour c)
{
    switch (kind) {
    case ui::SceneGlyph::none: return;
    case ui::SceneGlyph::play: triangle(g, r, true, c); return;
    case ui::SceneGlyph::wait: {
        juce::Path p;
        p.addTriangle(r.getX(), r.getY(), r.getRight(), r.getCentreY(), r.getX(), r.getBottom());
        g.setColour(c);
        g.strokePath(p, juce::PathStrokeType(1.0f));
        return;
    }
    case ui::SceneGlyph::stop:
        g.setColour(c);
        g.fillRect(r.reduced(0.5f));
        return;
    case ui::SceneGlyph::rec:
        g.setColour(c);
        g.fillEllipse(r);
        return;
    }
}

// The learn tag at a part's bottom right and the 3 px frame of the one
// waiting for a MIDI control (as the other blocks', 0052).
void learn_box(juce::Graphics& g, juce::Rectangle<int> r, const juce::String& tag, bool target)
{
    if (target) {
        g.setColour(theme::lavender);
        g.drawRect(r, 3);
    }
    const juce::String label = tag.isNotEmpty() ? tag : juce::String("+ LEARN");
    const int w = std::min(r.getWidth() - 4, 7 * label.length() + 6);
    const juce::Rectangle<int> box(r.getRight() - w - 2, r.getBottom() - 15, w, 13);
    if (tag.isEmpty()) {
        theme::unlearned_tag(g, box, label); // one cached picture (issue #150)
        return;
    }
    g.setFont(theme::font(10.0f));
    g.setColour(theme::lavender);
    g.fillRect(box);
    text_cache::draw(g, label, box, juce::Justification::centred, false, theme::background);
}

} // namespace

// ---------------------------------------------------------------------------
// ScenePart

ScenePart::ScenePart(ScenesComponent& owner, Kind kind, int row, int column)
    : owner_(owner), kind_(kind), row_(row), column_(column)
{
    setOpaque(true);
    if (kind == Kind::cell || kind == Kind::play || kind == Kind::info) {
        on_edit = [this] { owner_.part_long_pressed(*this); };
    }
    if (kind == Kind::text) {
        setInterceptsMouseClicks(false, false);
    }
}

void ScenePart::paint(juce::Graphics& g)
{
    owner_.paint_part(g, *this);
}

void ScenePart::set_look(const juce::String& look)
{
    if (look != look_) {
        look_ = look;
        repaint();
    }
}

void ScenePart::mouseEnter(const juce::MouseEvent&)
{
    owner_.part_hover(*this, true);
}

void ScenePart::mouseExit(const juce::MouseEvent&)
{
    owner_.part_hover(*this, false);
}

void ScenePart::pointer_down(const juce::MouseEvent&)
{
    owner_.part_down(*this);
}

void ScenePart::pointer_drag(const juce::MouseEvent& e)
{
    owner_.part_dragged(*this, static_cast<float>(e.getDistanceFromDragStartX()),
                        static_cast<float>(e.getDistanceFromDragStartY()));
}

void ScenePart::pointer_up(const juce::MouseEvent&, ui::PressGesture::Release release)
{
    owner_.part_released(*this, release);
}

// ---------------------------------------------------------------------------
// Typing a scene's name: a capture that takes the keys only while typing.

class ScenesComponent::KeyCapture final : public juce::Component {
public:
    explicit KeyCapture(ScenesComponent& owner) : owner_(owner)
    {
        setWantsKeyboardFocus(true);
        setMouseClickGrabsKeyboardFocus(false);
        setInterceptsMouseClicks(false, false);
    }

    bool keyPressed(const juce::KeyPress& key) override
    {
        if (window_placement::is_window_key(key)) {
            return false; // Alt+Enter and Alt+F4 go on to the frame (issues #99, #374)
        }
        owner_.typing_key(key);
        return true;
    }
    bool keyStateChanged(bool) override { return true; } // no note plays while typing

    void focusLost(FocusChangeType) override
    {
        if (owner_.typing()) {
            owner_.end_typing(false);
        }
    }

private:
    ScenesComponent& owner_;
};

// ---------------------------------------------------------------------------
// ScenesComponent

ScenesComponent::ScenesComponent(ui::ViewModel& model)
    : model_(model), capture_key_(std::make_unique<KeyCapture>(*this))
{
    setOpaque(true);
    setWantsKeyboardFocus(false);
    setMouseClickGrabsKeyboardFocus(false);
    stop_all_ = std::make_unique<ScenePart>(*this, Kind::stop_all);
    put_tile_ = std::make_unique<ScenePart>(*this, Kind::put);
    add_ = std::make_unique<ScenePart>(*this, Kind::add);
    capture_ = std::make_unique<ScenePart>(*this, Kind::capture);
    pin_top_ = std::make_unique<ScenePart>(*this, Kind::pin_top);
    pin_bottom_ = std::make_unique<ScenePart>(*this, Kind::pin_bottom);
    strip_text_ = std::make_unique<ScenePart>(*this, Kind::text);
    for (auto* p : {stop_all_.get(), put_tile_.get(), add_.get(), capture_.get(), pin_top_.get(), pin_bottom_.get(),
                    strip_text_.get()}) {
        addChildComponent(*p);
    }
    addChildComponent(delete_);
    delete_.set_colour(theme::green);
    delete_.on_delete = [this] {
        if (strip_ == StripKind::scene) {
            const auto id = strip_scene_;
            const auto title = ui::scene_title(view(), id);
            const auto uses = ui::chain_uses(model_.chain(), id); // its steps go with it (0170)
            close_strip();
            if (model_.delete_scene(id)) {
                message("DELETED " + str(title) +
                        (uses > 0 ? juce::String::fromUTF8(" \xc2\xb7 ") + str(ui::in_chain_text(uses)) : juce::String()) +
                        juce::String::fromUTF8(" \xc2\xb7 ") + shortcut_label("SHIFT+Z") + " BRINGS IT BACK");
            }
        } else if (strip_ == StripKind::cell) {
            // REMOVE (issue #329, was CLEAR): the cell empties; one scene undo step.
            const auto look = ui::cell_strip_look(view(), strip_scene_, strip_track_);
            const auto* gone = view().clip(look.clip);
            const juce::String name = gone != nullptr ? str(gone->name) : juce::String("THE CLIP");
            if (look.full && model_.set_scene_slot(strip_scene_, strip_track_, engine::no_clip)) {
                edited(strip_scene_);
                const auto dot = juce::String::fromUTF8(" \xc2\xb7 ");
                message("REMOVED " + name + " FROM " + str(ui::scene_title(view(), strip_scene_)) + dot +
                        track_text(strip_track_) + dot + shortcut_label("Z") + " UNDOES");
            }
            refresh_looks();
        }
    };
    addChildComponent(*capture_key_);
    make_strip_buttons();
    // The clip list (issue #328): here until the frame adopts it.
    addChildComponent(clip_list_);
    clip_list_.on_close = [this] { close_clip_list(); };
    clip_list_.on_pick = [this](std::size_t row) { pick_row(row); };
    clip_list_.on_hear = [this](std::size_t row) { hear_row(row); }; // issue #330
    clip_list_.set_hear(&hear_);
}

ScenesComponent::~ScenesComponent() = default;

void ScenesComponent::set_row(const ui::TrackList* list, const ui::RowScroll* scroll) noexcept
{
    list_ = list;
    row_scroll_ = scroll;
}

void ScenesComponent::set_mapping(const engine::Mapping* mapping)
{
    mapping_ = mapping;
    clip_list_.set_mapping(mapping);
    learn_key_.clear();
    repaint();
}

std::size_t ScenesComponent::track_count() const noexcept
{
    return list_ != nullptr ? list_->count() : std::min<std::size_t>(1, model_.state().track_count);
}

std::optional<std::size_t> ScenesComponent::engine_track_in(int column) const noexcept
{
    if (column < 0 || column >= layout_.columns) {
        return std::nullopt;
    }
    const std::size_t offset = row_scroll_ != nullptr ? row_scroll_->offset() : 0;
    const std::size_t pos = offset + static_cast<std::size_t>(column);
    if (list_ == nullptr) {
        return pos == 0 && model_.state().track_count > 0 ? std::optional<std::size_t>(0) : std::nullopt;
    }
    if (pos >= list_->count()) {
        return std::nullopt;
    }
    return list_->engine_track(pos);
}

std::optional<std::size_t> ScenesComponent::scene_in(int row) const noexcept
{
    const auto index = scroll_.offset() + static_cast<std::size_t>(row);
    if (row < 0 || row >= layout_.rows || index >= view().scenes.size()) {
        return std::nullopt;
    }
    return index;
}

juce::Colour ScenesComponent::column_colour(int column) const
{
    const std::size_t offset = row_scroll_ != nullptr ? row_scroll_->offset() : 0;
    const std::size_t pos = offset + static_cast<std::size_t>(std::max(0, column));
    if (list_ != nullptr && pos < list_->count()) {
        return theme::track_colour(list_->colour_at(pos));
    }
    return theme::track_colour(pos);
}

bool ScenesComponent::blink_on() const noexcept
{
    // Hard on / off, locked to the beat (0021): on for the first half.
    const double beat = 60000.0 / std::max(20.0, static_cast<double>(model_.state().transport.grid_tempo_bpm));
    return now_ms_ - beat_ms_ < beat * 0.5;
}

ui::SceneRowLook ScenesComponent::row_look(std::size_t index) const
{
    const auto& v = view();
    const auto in_chain = index < v.scenes.size() ? model_.chain_steps_of(v.scenes[index].id) : 0;
    return ui::scene_row_look(v, index, model_.state(), blink_on(), model_.chain(), in_chain);
}

engine::ClipId ScenesComponent::put_clip() const noexcept
{
    return model_.clip_bar().clip; // the CLIP BAR's clip (0074)
}

void ScenesComponent::resized()
{
    apply_layout();
}

void ScenesComponent::apply_layout()
{
    layout_ = ui::layout_scenes(getWidth(), getHeight());
    build_parts();
    scroll_.clamp(scroll_count(), layout_.rows);
    stop_all_->setBounds(to_juce(layout_.stop_all));
    put_tile_->setBounds(to_juce(layout_.put));
    stop_all_->setVisible(true);
    put_tile_->setVisible(true);
    for (int c = 0; c < static_cast<int>(stops_.size()); ++c) {
        stops_[static_cast<std::size_t>(c)]->setBounds(to_juce(ui::stop_rect(layout_, c)));
    }
    for (int r = 0; r < layout_.rows; ++r) {
        for (int c = 0; c < static_cast<int>(stops_.size()); ++c) {
            cell(r, c).setBounds(to_juce(ui::scene_cell_rect(layout_, r, c)));
        }
        plays_[static_cast<std::size_t>(r)]->setBounds(to_juce(ui::play_rect(layout_, r)));
        infos_[static_cast<std::size_t>(r)]->setBounds(to_juce(ui::info_rect(layout_, r)));
    }
    pin_top_->setBounds(to_juce(ui::pin_rect(layout_, true)));
    pin_bottom_->setBounds(to_juce(ui::pin_rect(layout_, false)));
    last_offset_ = ~std::size_t{0};
    refresh_looks();
    if (clip_list_.is_open()) { // the cell moved
        if (auto* host = clip_list_.getParentComponent()) {
            clip_list_.setBounds(host->getLocalBounds());
        }
        clip_list_.move_to(list_cell_rect());
    }
}

void ScenesComponent::visibilityChanged()
{
    if (!isVisible() && clip_list_.is_open()) {
        close_clip_list(); // another view
    }
}

void ScenesComponent::build_parts()
{
    const auto rows = static_cast<std::size_t>(std::max(1, layout_.rows));
    const auto cols = static_cast<std::size_t>(std::clamp(layout_.columns, 0, static_cast<int>(ui::max_tracks)));
    if (plays_.size() == rows && stops_.size() == cols) {
        return;
    }
    for (auto* v : {&cells_, &plays_, &infos_, &stops_}) {
        for (auto& p : *v) {
            removeChildComponent(p.get());
        }
        v->clear();
    }
    for (std::size_t c = 0; c < cols; ++c) {
        stops_.push_back(std::make_unique<ScenePart>(*this, Kind::stop, 0, static_cast<int>(c)));
    }
    for (std::size_t r = 0; r < rows; ++r) {
        for (std::size_t c = 0; c < cols; ++c) {
            cells_.push_back(std::make_unique<ScenePart>(*this, Kind::cell, static_cast<int>(r), static_cast<int>(c)));
        }
        plays_.push_back(std::make_unique<ScenePart>(*this, Kind::play, static_cast<int>(r)));
        infos_.push_back(std::make_unique<ScenePart>(*this, Kind::info, static_cast<int>(r)));
    }
    for (auto* v : {&cells_, &plays_, &infos_, &stops_}) {
        for (auto& p : *v) {
            addChildComponent(*p);
        }
    }
    // The strip and the pins over the grid.
    for (auto& [name, b] : strip_buttons_) {
        b->toFront(false);
    }
    delete_.toFront(false);
    strip_text_->toFront(false);
    pin_top_->toFront(false);
    pin_bottom_->toFront(false);
    capture_key_->toBack();
    if (clip_list_.getParentComponent() == this) {
        clip_list_.toFront(false);
    }
}

ScenePart& ScenesComponent::cell(int row, int column) noexcept
{
    return *cells_[static_cast<std::size_t>(row) * stops_.size() + static_cast<std::size_t>(column)];
}

// ---------------------------------------------------------------------------
// Frame

void ScenesComponent::tick(std::uint32_t dirty, double now)
{
    now_ms_ = now;
    const auto& s = model_.state();
    if (s.transport.bar != last_bar_ || s.transport.beat != last_beat_) {
        last_bar_ = s.transport.bar;
        last_beat_ = s.transport.beat;
        beat_ms_ = now;
    }
    // The pending part of a deleted strip scene, the CUE of the row's scroll.
    if (strip_ != StripKind::none && view().find(strip_scene_) == nullptr) {
        close_strip();
    }
    const bool blink = blink_on();
    const auto offset = row_scroll_ != nullptr ? row_scroll_->offset() : 0;
    const auto serial = list_ != nullptr ? list_->serial() : 0u;
    const bool moved = offset != last_offset_ || serial != last_list_serial_;
    constexpr std::uint32_t shown = ui::dirty_scenes | ui::dirty_tracks | ui::dirty_selection | ui::dirty_transport |
                                    ui::dirty_clip_bar | ui::dirty_chain; // the chain: + CHAIN, IN CHAIN ×N (issue #147)
    if (moved || blink != last_blink_ || (dirty & shown) != 0) {
        last_blink_ = blink;
        last_offset_ = offset;
        last_list_serial_ = serial;
        refresh_looks();
    }
    // The clip list: its scene gone closes it; the scenes or the library
    // changed rebuild it (the cursor stays).
    if (clip_list_.is_open()) {
        const bool library_moved = library_ != nullptr && library_->revision() != library_revision_;
        if (view().find(list_scene_) == nullptr) {
            close_clip_list();
        } else if ((dirty & ui::dirty_scenes) != 0 || moved || library_moved) {
            refresh_list();
        }
    }
    // HEAR (issue #330): follows the engine (STOP ALL, PANIC end it there).
    if (hear_.active()) {
        if (!clip_list_.is_open()) {
            (void)hear_.stop(model_);
        } else if (hear_.poll(demo_hear_ ? *demo_hear_ : model_.hear_status(), now)) {
            clip_list_.repaint();
        }
    }
    clip_list_.set_blink(blink);
    const auto lk = learn_key();
    if (lk != learn_key_) {
        learn_key_ = lk;
        const bool learn = learning();
        for (auto* c : getChildren()) {
            if (c != strip_text_.get() && c != capture_key_.get()) {
                c->setInterceptsMouseClicks(!learn, !learn);
            }
        }
        build_hits();
        repaint();
    }
}

void ScenesComponent::refresh_looks()
{
    const auto& v = view();
    const auto& s = model_.state();
    scroll_.clamp(scroll_count(), layout_.rows);
    const bool blink = blink_on();
    ui::SceneCellContext ctx;
    ctx.blink_on = blink;
    ctx.put = put_.active();
    ctx.put_clip = put_clip();
    const auto offset = scroll_.offset();
    const int cols = static_cast<int>(stops_.size());
    if (hover_row_ >= 0 && hover_column_ >= 0) {
        if (const auto t = engine_track_in(hover_column_)) {
            ctx.hover_scene = offset + static_cast<std::size_t>(hover_row_);
            ctx.hover_track = *t;
        }
    }

    // The strip's row, if on screen.
    std::optional<int> strip_row;
    if (strip_ != StripKind::none) {
        const auto i = v.index_of(strip_scene_);
        if (i >= offset && i < offset + static_cast<std::size_t>(layout_.rows)) {
            strip_row = static_cast<int>(i - offset);
        }
    }

    // The ■ row.
    for (int c = 0; c < cols; ++c) {
        auto& p = *stops_[static_cast<std::size_t>(c)];
        const auto t = engine_track_in(c);
        p.setVisible(t.has_value());
        if (t) {
            const auto l = ui::stop_look(v, *t, s);
            p.set_look(juce::String(l.lit ? "L" : "-") + (l.waiting ? (blink ? "W1" : "W0") : "") +
                       column_colour(c).toString() + juce::String(static_cast<int>(*t)));
        }
    }
    {
        bool any = false;
        for (std::size_t t = 0; t < ui::max_tracks; ++t) {
            any = any || v.tracks[t].playing != engine::no_clip;
        }
        stop_all_->set_look(juce::String(any ? "L" : "-") + (v.launch.stop_pending ? (blink ? "W1" : "W0") : ""));
        put_tile_->set_look(juce::String(put_.active() ? "ON" : "OFF") + (put_.latched() ? "L" : "") +
                            juce::String(static_cast<int>(ctx.put_clip)));
    }

    // The pinned tabs.
    {
        const auto at = [&](engine::SceneId id) -> std::optional<std::size_t> {
            const auto i = v.index_of(id);
            return i < v.scenes.size() ? std::optional<std::size_t>(i) : std::nullopt;
        };
        const auto playing = at(v.launch.playing != engine::no_scene ? v.launch.playing : s.scene.playing);
        const auto pending = at(v.launch.pending);
        // Issue #148: the SONG CHAIN's next scene (HELD: the one RESUME plays).
        const auto chain_next = ui::chain_next_scene(model_.chain(), s.chain);
        const auto next = chain_next ? at(chain_next->scene) : std::nullopt;
        const auto pins = ui::scene_pins(scroll_, layout_.rows, playing, pending, next, chain_next && chain_next->on_resume);
        pinned_top_ = pins.top;
        pinned_bottom_ = pins.bottom;
        pin_top_->setVisible(pins.top.has_value());
        pin_bottom_->setVisible(pins.bottom.has_value());
        // Only a pending pin blinks (a next one is steady: repainted only when it changes).
        const auto pin_look = [&](const ui::ScenePin& pin) {
            return str(ui::pin_text(v, pin)) + juce::String(static_cast<int>(pin.kind)) +
                   (pin.kind == ui::ScenePinKind::pending ? (blink ? "1" : "0") : "");
        };
        if (pins.top) {
            pin_top_->set_look(pin_look(*pins.top));
        }
        if (pins.bottom) {
            pin_bottom_->set_look(pin_look(*pins.bottom));
        }
    }
    // The rows.
    for (int r = 0; r < layout_.rows; ++r) {
        const auto index = offset + static_cast<std::size_t>(r);
        const bool scene = index < v.scenes.size() && strip_row != r;
        for (int c = 0; c < cols; ++c) {
            auto& p = cell(r, c);
            const auto t = engine_track_in(c);
            p.setVisible(scene && t.has_value());
            if (scene && t) {
                const auto l = ui::scene_cell_look(v, index, *t, s, ctx);
                juce::String k;
                k << static_cast<int>(l.kind) << (l.filled ? "F" : "") << (l.dashed ? "D" : "") << (l.pending_fill ? "P" : "")
                  << "|" << str(l.name) << "|" << str(l.meta) << "|" << static_cast<int>(l.glyph) << "|" << str(l.next) << "|"
                  << str(l.tag) << (l.tag_filled ? "T" : "") << "|" << juce::String(l.playhead, 3) << "|";
                k << static_cast<int>(l.step_count) << ":";
                for (const bool on : l.steps) {
                    k << (on ? '1' : '0');
                }
                k << column_colour(c).toString();
                p.set_look(k);
            }
        }
        auto& play = *plays_[static_cast<std::size_t>(r)];
        auto& info = *infos_[static_cast<std::size_t>(r)];
        play.setVisible(scene);
        info.setVisible(scene);
        if (scene) {
            const auto l = row_look(index);
            juce::String k;
            k << str(l.number) << "|" << str(l.name) << "|" << static_cast<int>(l.play) << (l.armed_fill ? "A" : "") << "|"
              << str(l.play_text) << (l.status_dim ? "M" : "");
            k << pinned_inset(r);
            play.set_look(k);
            juce::String ki;
            ki << str(l.name) << "|" << str(l.follow) << "|" << str(l.tempo) << (l.tempo_moves ? "F" : "") << "|" << str(l.status) << (l.status_dashed ? "D" : "")
               << (l.status_dim ? "M" : "") << "|"
               << static_cast<int>(l.play) << "|" << juce::String(l.progress, 3);
            ki << pinned_inset(r);
            info.set_look(ki);
        }
    }
    // + SCENE / CAPTURE: the row after the last scene.
    {
        const auto n = v.scenes.size();
        const bool on = n >= offset && n < offset + static_cast<std::size_t>(layout_.rows);
        add_->setVisible(on);
        capture_->setVisible(on);
        if (on) {
            const auto r = launch_rect(layout_, static_cast<int>(n - offset));
            add_->setBounds(r.x, r.y, ui::tracks::add_w, r.h);
            capture_->setBounds(r.x + ui::tracks::add_w + ui::tracks::gap, r.y, ui::tracks::side_w, r.h);
            bool any = false;
            for (std::size_t t = 0; t < ui::max_tracks; ++t) {
                any = any || v.tracks[t].current() != engine::no_clip;
            }
            add_->set_look(n == 0 ? "first" : "more");
            capture_->set_look(any ? "on" : "off");
        }
    }
    // The strip.
    const bool strip_shown = strip_row.has_value();
    if (!strip_shown) {
        for (auto& [name, b] : strip_buttons_) {
            b->setVisible(false);
        }
    }
    delete_.setVisible(strip_shown);
    strip_text_->setVisible(strip_shown);
    if (strip_shown) {
        layout_strip();
        refresh_strip();
    }
    build_hits();
}

// ---------------------------------------------------------------------------
// The strips

TapButton* ScenesComponent::strip_button(const std::string& name) noexcept
{
    for (auto& [n, b] : strip_buttons_) {
        if (n == name) {
            return b.get();
        }
    }
    return nullptr;
}

namespace {
const std::array<const char*, 27> strip_names{"tempo-", "tempo", "tempo+", "now", "off", "ramp-", "ramp", "ramp+", // issue #340
                                              "name", "len-", "len",  "len+", "auto", "q",    "chain", "dup", "up",
                                              "down", "undo", "redo", "done", "put",  "share", "copy", "paste",
                                              "in_chain", "change"};
} // namespace

void ScenesComponent::make_strip_buttons()
{
    // Made once and kept: a button that closes its own strip is not
    // destroyed inside its callback; a strip shows the ones it lays out.
    for (const char* name : strip_names) {
        auto b = std::make_unique<TapButton>(name);
        const std::string n = name;
        b->on_tap = [this, n] { strip_action(n); };
        addChildComponent(*b);
        strip_buttons_.emplace_back(n, std::move(b));
    }
    if (auto* chain = strip_button("chain")) {
        chain->set_text("+ CHAIN"); // issue #147: appends the scene to the SONG CHAIN
    }
}

void ScenesComponent::open_strip(StripKind kind, engine::SceneId scene, std::size_t engine_track)
{
    if (typing()) {
        end_typing(false);
    }
    close_strip();
    strip_ = kind;
    strip_scene_ = scene;
    strip_track_ = engine_track;
    juce::Colour colour = theme::green;
    if (kind == StripKind::cell && list_ != nullptr) {
        if (const auto pos = list_->position_of(engine_track)) {
            colour = theme::track_colour(list_->colour_at(*pos));
        }
    }
    for (auto& [name, b] : strip_buttons_) {
        b->set_colour(colour);
        b->toFront(false);
    }
    delete_.set_colour(colour);
    delete_.reset();
    delete_.set_word(kind == StripKind::cell ? "REMOVE" : ""); // issue #329: was CLEAR, a bin alone
    delete_.set_unavailable("");
    delete_.toFront(false);
    if (auto* b = strip_button("in_chain")) {
        b->set_colour(theme::lavender);
    }
    if (undo_focus_ != nullptr) { // opening a strip: Ctrl+Z is the scenes' (issue #147)
        undo_focus_->touched(ui::UndoSide::scene);
    }
    strip_text_->toFront(false);
    pin_top_->toFront(false);
    pin_bottom_->toFront(false);
    bring_into_view(view().index_of(scene));
    refresh_looks();
}

void ScenesComponent::open_scene_strip(engine::SceneId scene)
{
    open_strip(StripKind::scene, scene, 0);
}

void ScenesComponent::open_cell_strip(engine::SceneId scene, std::size_t engine_track)
{
    open_strip(StripKind::cell, scene, engine_track);
}

void ScenesComponent::close_strip()
{
    if (typing()) {
        end_typing(false);
    }
    for (auto& [name, b] : strip_buttons_) {
        b->setVisible(false);
    }
    strip_ = StripKind::none;
    strip_scene_ = engine::no_scene;
    delete_.reset();
    delete_.setVisible(false);
    strip_text_->setVisible(false);
    repaint();
    refresh_looks(); // the row's cells come back
}

void ScenesComponent::set_opened()
{
    close_clip_list();
    close_strip();
    put_.exit();
    clipboard_ = engine::no_clip;
    last_edited_ = engine::no_scene;
    scroll_.set_offset(0, 0, 0);
    last_offset_ = ~std::size_t{0};
    last_list_serial_ = ~0u;
    refresh_looks();
}

void ScenesComponent::layout_strip()
{
    const auto i = view().index_of(strip_scene_);
    const auto row = static_cast<int>(i - scroll_.offset());
    const auto rr = ui::scene_row_rect(layout_, row);
    const auto at = [&](const ui::Rect& r) { return juce::Rectangle<int>(rr.x + r.x, rr.y + r.y, r.w, r.h); };
    for (auto& [name, b] : strip_buttons_) {
        b->setVisible(false); // the strip shows the ones it lays out
    }
    const auto place = [&](const std::string& name, const ui::Rect& r) {
        if (auto* b = strip_button(name)) {
            b->setBounds(at(r));
            b->setVisible(!r.empty());
        }
    };
    if (strip_ == StripKind::scene) {
        const auto l = ui::layout_scene_strip(rr.w);
        place("name", l.name);
        place("len-", l.len_minus);
        place("len", l.len);
        place("len+", l.len_plus);
        place("auto", l.auto_len);
        place("q", l.quantize);
        place("chain", l.chain);
        place("dup", l.dup);
        place("up", l.move_up);
        place("down", l.move_down);
        place("undo", l.undo);
        place("redo", l.redo);
        place("done", l.done);
        place("in_chain", ui::chain_uses(model_.chain(), strip_scene_) > 0 ? l.in_chain : ui::Rect{});
        delete_.setBounds(at(l.del));
        place("tempo-", l.tempo_minus); // issue #340
        place("tempo", l.tempo);
        place("tempo+", l.tempo_plus);
        place("now", l.tempo_now);
        place("off", l.tempo_off);
        place("ramp-", l.ramp_minus);
        place("ramp", l.ramp);
        place("ramp+", l.ramp_plus);
        strip_text_->setVisible(false);
        capture_key_->setBounds(at(tempo_typing_.active() ? l.tempo : l.name));
    } else {
        const auto l = ui::layout_cell_strip(rr.w);
        place("change", l.change);
        place("put", l.put);
        place("share", l.share);
        place("q", l.quantize);
        place("copy", l.copy);
        place("paste", l.paste);
        place("done", l.done);
        delete_.setBounds(at(l.remove));
        strip_text_->setBounds(at(l.info));
    }
}

void ScenesComponent::refresh_strip()
{
    const auto& v = view();
    const auto* scene = v.find(strip_scene_);
    if (scene == nullptr) {
        return;
    }
    const auto set = [&](const std::string& name, const juce::String& t) {
        if (auto* b = strip_button(name)) {
            if (b->text() != t) {
                b->set_text(t);
            }
        }
    };
    const auto& c = scene->contents;
    if (strip_ == StripKind::scene) {
        set("name", typing_.active() ? str(typing_.text()) + "_" : str(ui::scene_number(v.index_of(strip_scene_)) + " " + c.name));
        if (auto* b = strip_button("name")) {
            b->set_selected(typing_.active());
        }
        set("len-", "-");
        set("len+", "+");
        set("len", c.is_auto() ? juce::String("LEN ") + juce::String(static_cast<int>(scene->length_bars))
                               : juce::String("LEN ") + juce::String(static_cast<int>(engine::bars_holding(c.beats, model_.state().transport.set_beats_per_bar))));
        set("auto", "AUTO");
        if (auto* b = strip_button("auto")) {
            b->set_selected(c.is_auto());
        }
        set("q", "Q " + str(ui::quantize_text(c.quantize)));
        set("dup", "DUP");
        set("up", "MOVE UP");
        set("down", "MOVE DN");
        set("undo", "UNDO");
        set("redo", "REDO");
        set("done", "DONE");
        const auto i = v.index_of(strip_scene_);
        if (auto* b = strip_button("up")) {
            b->set_unavailable(i == 0 ? "FIRST" : "");
        }
        if (auto* b = strip_button("down")) {
            b->set_unavailable(i + 1 >= v.scenes.size() ? "LAST" : "");
        }
        if (auto* b = strip_button("undo")) {
            b->set_unavailable(scene->undo == 0 ? "NONE" : "");
        }
        if (auto* b = strip_button("redo")) {
            b->set_unavailable(scene->redo == 0 ? "NONE" : "");
        }
        // Issue #147: + CHAIN (unavailable at 256 steps), and the delete's
        // IN CHAIN ×N beside it while the scene is in the chain.
        if (auto* b = strip_button("chain")) {
            b->set_unavailable(model_.chain().steps.size() >= engine::chain_steps_max ? "FULL" : "");
        }
        if (auto* b = strip_button("in_chain")) {
            const auto uses = ui::chain_uses(model_.chain(), strip_scene_);
            set("in_chain", str(ui::in_chain_text(uses)));
            b->set_colour(theme::lavender);
            if (b->isVisible() != (uses > 0)) {
                layout_strip();
            }
        }
        // TEMPO and RAMP (issue #340): RAMP is dimmed while TEMPO is OFF.
        const auto tempo = ui::scene_tempo_look(c);
        set("tempo-", "-");
        set("tempo+", "+");
        set("tempo", tempo_typing_.active() ? str(tempo_typing_.text()) + "_" : str(tempo.tempo));
        set("now", "USE NOW");
        set("off", "OFF");
        set("ramp-", "-");
        set("ramp+", "+");
        set("ramp", str(tempo.ramp));
        if (auto* b = strip_button("tempo")) {
            b->set_selected(tempo_typing_.active());
        }
        if (auto* b = strip_button("off")) {
            b->set_selected(!tempo.on);
        }
        for (const char* n : {"ramp-", "ramp", "ramp+"}) {
            if (auto* b = strip_button(n)) {
                const bool end = std::string_view(n) == "ramp-" ? tempo.ramp_min : std::string_view(n) == "ramp+" && tempo.ramp_max;
                b->set_unavailable(!tempo.on ? "TEMPO OFF" : end ? "END" : "");
            }
        }
    } else {
        const auto slot = strip_track_ < c.slots.size() ? c.slots[strip_track_] : engine::no_clip;
        const auto* clip = v.clip(slot);
        // Issue #329: CHANGE CLIP on a full cell, PICK CLIP (dashed, as the
        // empty cell's + CLIP) on an empty one; REMOVE dimmed there.
        const auto look = ui::cell_strip_look(v, strip_scene_, strip_track_);
        set("change", str(look.change));
        if (auto* b = strip_button("change")) {
            b->set_dashed(!look.full);
        }
        delete_.set_unavailable(look.remove_available ? "" : "EMPTY");
        if (!look.remove_available && delete_.state() == ui::TwoStepDelete::State::armed) {
            delete_.reset();
        }
        const auto* put = v.clip(put_clip());
        set("put", put != nullptr ? "PUT " + str(put->name) : juce::String("PUT"));
        if (auto* b = strip_button("put")) {
            b->set_unavailable(put == nullptr ? "NO CLIP" : "");
        }
        set("share", clip != nullptr && clip->linked ? juce::String("SHARE LINKED") : juce::String("SHARE COPY"));
        set("q", "Q " + str(ui::quantize_text(clip != nullptr ? clip->quantize : engine::LaunchQuantize::project)));
        set("copy", "COPY");
        const auto* board = v.clip(clipboard_);
        set("paste", board != nullptr ? "PASTE " + str(board->name) : juce::String("PASTE"));
        set("done", "DONE");
        for (const char* n : {"share", "q", "copy"}) {
            if (auto* b = strip_button(n)) {
                b->set_unavailable(clip == nullptr ? "EMPTY" : "");
            }
        }
        if (auto* b = strip_button("paste")) {
            b->set_unavailable(board == nullptr ? "NOTHING COPIED" : "");
        }
        juce::String label = "T";
        if (list_ != nullptr) {
            if (const auto pos = list_->position_of(strip_track_)) {
                label = "T" + str(ui::track_number(*pos));
            }
        }
        strip_text_->set_look(str(ui::cell_info(v, strip_scene_, strip_track_, label.toStdString())));
    }
}

void ScenesComponent::strip_action(const std::string& name)
{
    const auto& v = view();
    const auto* scene = v.find(strip_scene_);
    if (name == "done") {
        close_strip();
        return;
    }
    if (scene == nullptr) {
        return;
    }
    const auto id = strip_scene_;
    const auto c = scene->contents;
    if (strip_ == StripKind::scene) {
        if (name == "name") {
            begin_typing();
        } else if (name == "len-") {
            edit(id, ui::with_length(c, scene->length_bars, -1, model_.state().transport.set_beats_per_bar));
        } else if (name == "len+") {
            edit(id, ui::with_length(c, scene->length_bars, +1, model_.state().transport.set_beats_per_bar));
        } else if (name == "auto") {
            edit(id, ui::with_auto(c, scene->length_bars, model_.state().transport.set_beats_per_bar));
        } else if (name == "tempo") { // issue #340
            if (!tempo_typing_.active()) {
                begin_tempo_typing();
            }
        } else if (name == "tempo-" || name == "tempo+") {
            perform_tempo(name == "tempo-" ? ui::SceneActionKind::tempo_down : ui::SceneActionKind::tempo_up);
        } else if (name == "now") {
            perform_tempo(ui::SceneActionKind::tempo_now);
        } else if (name == "off") {
            perform_tempo(ui::SceneActionKind::tempo_off);
        } else if (name == "ramp-" || name == "ramp+") {
            perform_tempo(name == "ramp-" ? ui::SceneActionKind::ramp_down : ui::SceneActionKind::ramp_up);
        } else if (name == "ramp") {
            edit(id, ui::with_next_ramp(c)); // OFF, 1, 2, 4, 8, 16
        } else if (name == "q") {
            edit(id, ui::with_next_quantize(c));
        } else if (name == "dup") {
            if (const auto copy = model_.duplicate_scene(id)) {
                message("DUPLICATED AS " + str(ui::scene_title(view(), copy)));
                open_scene_strip(copy);
                return;
            }
        } else if (name == "chain") {
            // + CHAIN (issue #147): the scene as the chain's last step; the
            // frame grows the chain to 400 with it selected.
            const auto r = model_.append_chain_step(id);
            if (r) {
                if (undo_focus_ != nullptr) {
                    undo_focus_->touched(ui::UndoSide::chain);
                }
                message(str(ui::scene_title(v, id)) + juce::String::fromUTF8(" \xc2\xb7 STEP ") +
                        str(ui::chain_step_number(r.index)) + " OF THE CHAIN");
                if (on_added_to_chain) {
                    on_added_to_chain(r.index);
                }
            } else if (r.status == engine::ChainEditStatus::full) {
                message(juce::String::fromUTF8("THE CHAIN IS FULL \xc2\xb7 256 STEPS"), ui::MessageKind::failure);
            }
        } else if (name == "up" || name == "down") {
            (void)model_.move_scene(id, name == "up" ? -1 : 1);
            bring_into_view(view().index_of(id));
        } else if (name == "undo" || name == "redo") {
            const auto r = name == "undo" ? model_.undo_scene(id) : model_.redo_scene(id);
            edited(id);
            if (!r) {
                message(name == "undo" ? "NOTHING TO UNDO" : "NOTHING TO REDO");
            } else if (const auto* now = view().find(id); now != nullptr) {
                if (const auto what = ui::scene_tempo_change(c, now->contents); !what.empty()) { // issue #340
                    message((name == "undo" ? "UNDO " : "REDO ") + str(ui::scene_title(view(), id)) +
                            juce::String::fromUTF8(" \xc2\xb7 ") + str(what));
                }
            }
        }
    } else {
        const auto track = strip_track_;
        const auto slot = track < c.slots.size() ? c.slots[track] : engine::no_clip;
        const auto* clip = v.clip(slot);
        if (name == "change") {
            // Issue #329: the clip list for this cell (it closes the strip),
            // the cell's clip marked IN THIS CELL NOW; a pick replaces it.
            (void)open_clip_list(id, track, clip != nullptr ? slot : engine::no_clip);
            return;
        }
        if (name == "put") {
            put_into(v.index_of(id), track);
        } else if (name == "share" && clip != nullptr) {
            (void)model_.set_clip_linked_of(slot, !clip->linked);
        } else if (name == "q" && clip != nullptr) {
            (void)model_.set_cell_quantize(id, track, ui::next_quantize(clip->quantize));
        } else if (name == "copy" && clip != nullptr) {
            clipboard_ = slot;
            message("COPIED " + str(clip->name));
        } else if (name == "paste" && clipboard_ != engine::no_clip) {
            if (model_.set_scene_slot(id, track, clipboard_)) {
                edited(id);
            }
        }
    }
    refresh_looks();
}

void ScenesComponent::edit(engine::SceneId scene, const engine::SceneContents& contents)
{
    (void)model_.edit_scene(scene, contents);
    edited(scene);
    refresh_looks();
}

void ScenesComponent::begin_typing()
{
    const auto* scene = view().find(strip_scene_);
    if (strip_ != StripKind::scene || scene == nullptr) {
        return;
    }
    if (tempo_typing_.active()) {
        end_typing(false);
    }
    typing_.begin(scene->contents.name);
    start_capture();
}

void ScenesComponent::start_capture()
{
    layout_strip(); // the capture over the part typed into
    capture_key_->setVisible(true);
    capture_key_->grabKeyboardFocus();
    refresh_looks();
}

void ScenesComponent::begin_tempo_typing()
{
    const auto* scene = view().find(strip_scene_);
    if (strip_ != StripKind::scene || scene == nullptr) {
        return;
    }
    if (typing_.active()) {
        end_typing(false);
    }
    tempo_typing_.begin(scene->contents.has_tempo() ? scene->contents.tempo_bpm : model_.state().transport.tempo_bpm);
    start_capture();
}

void ScenesComponent::perform_tempo(ui::SceneActionKind kind)
{
    using K = ui::SceneActionKind;
    const bool strip = strip_ == StripKind::scene && isShowing(); // not one left open behind INSTRUMENT
    const auto& v = view();
    const auto id = strip ? strip_scene_ : (v.launch.playing != engine::no_scene ? v.launch.playing : model_.state().scene.playing);
    const auto* scene = v.find(id);
    if (scene == nullptr) {
        message("NO SCENE PLAYING", ui::MessageKind::failure);
        return;
    }
    if (tempo_typing_.active()) {
        end_typing(false);
    }
    const auto c = scene->contents;
    const double now = model_.state().transport.tempo_bpm; // in a ramp: where it is
    const bool fine = juce::ModifierKeys::getCurrentModifiers().isShiftDown(); // as the top bar's - / +
    auto next = c;
    switch (kind) {
    case K::tempo_down: next = ui::with_tempo_step(c, now, -1, fine); break;
    case K::tempo_up: next = ui::with_tempo_step(c, now, 1, fine); break;
    case K::tempo_now: next = ui::with_tempo(c, now); break;
    case K::tempo_off: next = ui::without_tempo(c); break;
    case K::ramp_down:
    case K::ramp_up:
        if (!c.has_tempo()) {
            message(str(ui::scene_title(v, id)) + juce::String::fromUTF8(" \xc2\xb7 ") + "RAMP NEEDS A TEMPO",
                    ui::MessageKind::failure);
            return;
        }
        next = ui::with_ramp_step(c, kind == K::ramp_down ? -1 : 1);
        break;
    case K::launch:
    case K::slot:
    case K::cell:
    case K::stop:
    case K::stop_all:
    case K::put:
    case K::up:
    case K::down:
    case K::add: return;
    }
    const auto what = ui::scene_tempo_change(c, next);
    if (what.empty()) {
        return; // as it was: no undo step
    }
    edit(id, next);
    if (!strip) { // a learned control without the strip: say what it did
        message(str(ui::scene_title(view(), id)) + juce::String::fromUTF8(" \xc2\xb7 ") + str(what));
    }
}

void ScenesComponent::typing_key(const juce::KeyPress& key)
{
    const int code = key.getKeyCode();
    if (code == juce::KeyPress::returnKey) {
        end_typing(true);
        return;
    }
    if (code == juce::KeyPress::escapeKey) {
        end_typing(false);
        return;
    }
    const bool tempo = tempo_typing_.active(); // issue #340
    if (code == juce::KeyPress::backspaceKey) {
        tempo ? tempo_typing_.backspace() : typing_.backspace();
    } else {
        const auto ch = key.getTextCharacter();
        if (ch > 0 && ch < 128) {
            (void)(tempo ? tempo_typing_.key(static_cast<char>(ch)) : typing_.key(static_cast<char>(ch)));
        }
    }
    refresh_looks();
}

void ScenesComponent::end_typing(bool commit)
{
    if (!typing()) {
        return;
    }
    if (tempo_typing_.active()) { // issue #340
        const auto* scene = view().find(strip_scene_);
        // Enter on the tempo shown: a scene without one takes it.
        const bool shown = tempo_typing_.fresh() && scene != nullptr && !scene->contents.has_tempo();
        const bool typed = !tempo_typing_.fresh();
        const double now = model_.state().transport.tempo_bpm;
        auto bpm = commit ? tempo_typing_.commit() : std::nullopt;
        tempo_typing_.cancel();
        if (commit && shown) {
            bpm = now;
        }
        if (bpm && scene != nullptr) {
            const auto next = ui::with_tempo(scene->contents, *bpm);
            if (next.tempo_bpm != scene->contents.tempo_bpm) {
                edit(strip_scene_, next);
            }
        } else if (commit && typed) {
            message("TEMPO 20 - 300", ui::MessageKind::failure);
        }
    } else if (commit) {
        const auto name = typing_.commit();
        if (const auto* scene = view().find(strip_scene_); scene != nullptr && !name.empty()) {
            auto c = scene->contents;
            c.name = name;
            edit(strip_scene_, c);
        }
    } else {
        typing_.cancel();
    }
    capture_key_->setVisible(false);
    if (return_focus) {
        return_focus();
    }
    refresh_looks();
}

// ---------------------------------------------------------------------------
// Acting

void ScenesComponent::message(const juce::String& text, ui::MessageKind kind)
{
    if (post_message) {
        post_message(text, kind);
    }
}

void ScenesComponent::launch_row(std::size_t index)
{
    const auto& v = view();
    if (index >= v.scenes.size()) {
        return;
    }
    (void)model_.launch_scene(v.scenes[index].id); // no auto-scroll: the pinned tab says where it is
    refresh_looks();
}

void ScenesComponent::cell_tapped(std::size_t scene_index, std::size_t engine_track)
{
    const auto& v = view();
    if (scene_index >= v.scenes.size()) {
        return;
    }
    if (put_.active()) {
        put_into(scene_index, engine_track);
        return;
    }
    const auto& scene = v.scenes[scene_index];
    const auto slot = engine_track < scene.contents.slots.size() ? scene.contents.slots[engine_track] : engine::no_clip;
    if (slot == engine::no_clip) {
        // ADR 0362: an empty cell opens the clip list (stopping lives in the ■ row, 0074).
        (void)open_clip_list(scene.id, engine_track);
        return;
    }
    (void)model_.launch_cell(scene.id, engine_track);
    refresh_looks();
}

void ScenesComponent::put_into(std::size_t scene_index, std::size_t engine_track)
{
    const auto& v = view();
    if (scene_index >= v.scenes.size()) {
        return;
    }
    const auto clip = put_clip();
    const auto* c = v.clip(clip);
    if (clip == engine::no_clip) {
        message("PUT: THE CLIP BAR HAS NO CLIP", ui::MessageKind::failure);
        return;
    }
    const auto id = v.scenes[scene_index].id;
    if (model_.set_scene_slot(id, engine_track, clip)) {
        edited(id);
        message("PUT " + (c != nullptr ? str(c->name) : juce::String("CLIP")) + " INTO " + str(ui::scene_title(view(), id)) +
                juce::String::fromUTF8(" \xc2\xb7 ") + shortcut_label("Z") + " UNDOES");
    }
    refresh_looks();
}

// ---------------------------------------------------------------------------
// A cell's clip list (issue #328, ADR 0362)

juce::String ScenesComponent::track_text(std::size_t engine_track) const
{
    if (list_ != nullptr) {
        if (const auto pos = list_->position_of(engine_track)) {
            return "T" + str(ui::track_number(*pos));
        }
    }
    return "T" + str(ui::track_number(engine_track));
}

bool ScenesComponent::open_clip_list(engine::SceneId scene, std::size_t engine_track, engine::ClipId current)
{
    const auto index = view().index_of(scene);
    if (!isVisible() || index >= view().scenes.size() || engine_track >= ui::max_tracks) {
        return false;
    }
    if (strip_ != StripKind::none) {
        close_strip();
    }
    if (put_.latched()) {
        put_.exit();
    }
    list_scene_ = scene;
    list_track_ = engine_track;
    list_current_ = current;
    list_shift_ = false;
    list_turn_.reset();
    bring_into_view(index);
    if (auto* host = clip_list_.getParentComponent()) {
        clip_list_.setBounds(host->getLocalBounds());
    }
    library_revision_ = ~0ull; // read the library afresh
    poll_library();
    const auto list = build_list();
    const auto first = list.first_cursor();
    const auto colour = [&] {
        if (list_ != nullptr) {
            if (const auto pos = list_->position_of(engine_track)) {
                return theme::track_colour(list_->colour_at(*pos));
            }
        }
        return theme::track_colour(engine_track);
    }();
    clip_list_.show_list(list, list_cell_rect(), colour, first);
    refresh_looks();
    return true;
}

void ScenesComponent::close_clip_list()
{
    ++load_serial_; // a load in flight lands nowhere
    (void)hear_.stop(model_); // HEAR ends with the list (issue #330)
    demo_hear_.reset();
    if (!clip_list_.is_open()) {
        return;
    }
    clip_list_.hide_list();
    list_scene_ = engine::no_scene;
    list_current_ = engine::no_clip;
    list_shift_ = false;
    refresh_looks();
}

void ScenesComponent::poll_library()
{
    if (demo_recent_ || library_ == nullptr || library_->revision() == library_revision_) {
        return;
    }
    library_revision_ = library_->revision();
    library_entries_ = library_->entries();
    recent_rows_.clear();
    recent_rows_.reserve(library_entries_.size());
    for (const auto& e : library_entries_) {
        recent_rows_.push_back({e.name, e.beats, e.notes, e.kept_at_unix_ms});
    }
}

ui::ClipList ScenesComponent::build_list() const
{
    ui::ClipListInput in;
    in.view = &view();
    in.clips = model_.set_clips();
    if (list_ != nullptr) {
        for (std::size_t pos = 0; pos < list_->count(); ++pos) {
            const auto t = list_->engine_track(pos);
            ui::ClipListTrack row;
            row.engine_track = t;
            row.number = "T" + ui::track_number(pos);
            row.name = list_->renamed(t) ? list_->custom_name(t) : std::string();
            row.colour = list_->colour_at(pos);
            in.tracks.push_back(std::move(row));
        }
    } else {
        in.tracks.push_back({0, "T01", {}, 0});
    }
    in.scene = list_scene_;
    in.track = list_track_;
    in.current = list_current_;
    in.recent = recent_rows_;
    in.now_unix_ms = juce::Time::currentTimeMillis();
    in.meter = model_.state().transport.set_beats_per_bar;
    return ui::build_clip_list(in);
}

juce::Rectangle<int> ScenesComponent::list_cell_rect() const
{
    const auto* host = clip_list_.getParentComponent();
    const auto index = view().index_of(list_scene_);
    juce::Rectangle<int> r = getLocalBounds().withSizeKeepingCentre(ui::tracks::cell_w, ui::scenes::row_h);
    if (index >= scroll_.offset() && index < scroll_.offset() + static_cast<std::size_t>(layout_.rows)) {
        const int row = static_cast<int>(index - scroll_.offset());
        for (int c = 0; c < layout_.columns; ++c) {
            if (engine_track_in(c) == std::optional<std::size_t>(list_track_)) {
                r = to_juce(ui::scene_cell_rect(layout_, row, c));
                break;
            }
        }
    }
    return host != nullptr && host != this ? host->getLocalArea(this, r) : r;
}

void ScenesComponent::refresh_list()
{
    poll_library();
    const auto at = clip_list_.cursor();
    const auto colour = clip_list_.list_colour();
    clip_list_.show_list(build_list(), list_cell_rect(), colour, at);
}

void ScenesComponent::list_move(int delta)
{
    clip_list_.set_cursor(ui::clip_list_move(clip_list_.list(), clip_list_.cursor(), delta));
}

void ScenesComponent::pick_row(std::size_t row)
{
    if (!clip_list_.is_open() || row >= clip_list_.list().rows.size()) {
        return;
    }
    const auto r = clip_list_.list().rows[row];
    if (hear_.stop(model_)) { // a pick ends HEAR (issue #330)
        demo_hear_.reset();
        clip_list_.repaint();
    }
    if (r.current) {
        message("NO CHANGE" + juce::String::fromUTF8(" \xc2\xb7 ") + str(r.name) + " STAYS");
        close_clip_list();
        return;
    }
    if (r.kind != ui::ClipPickKind::recent) {
        picked(r, nullptr);
        return;
    }
    // RECENT: read from the library first (its thread), then put in.
    if (demo_recent_ || library_ == nullptr || r.recent >= library_entries_.size()) {
        clip_list_.set_status(demo_recent_ ? "DEMO ROWS: NOTHING TO LOAD" : "NO CLIP LIBRARY", true);
        return;
    }
    const auto entry = library_entries_[r.recent];
    clip_list_.set_status("LOADING " + str(entry.name) + "...", false);
    const std::uint64_t serial = ++load_serial_;
    library_->load(entry, [safe = juce::Component::SafePointer<ScenesComponent>(this), serial, r](const platform::LoadedClip& l) {
        juce::MessageManager::callAsync([safe, l, serial, r] {
            if (safe == nullptr || safe->load_serial_ != serial || !safe->clip_list_.is_open()) {
                return;
            }
            if (!l.ok) {
                safe->clip_list_.set_status("LOAD FAILED: " + str(l.error), true);
                return;
            }
            safe->picked(r, &l.contents);
        });
    });
}

void ScenesComponent::picked(const ui::ClipListRow& row, const engine::ClipContents* loaded)
{
    const auto scene = list_scene_;
    const auto track = list_track_;
    const auto result = ui::pick_clip_into(model_, scene, track, row, loaded, model_.state().transport.set_beats_per_bar);
    if (!result.changed) {
        clip_list_.set_status("NOTHING CHANGED", true);
        return;
    }
    edited(scene);
    const auto clip = model_.clip(result.clip);
    const juce::String name = clip ? str(clip->name()) : str(row.name);
    const auto dot = juce::String::fromUTF8(" \xc2\xb7 ");
    juce::String how = row.kind == ui::ClipPickKind::set_clip ? juce::String("SHARED")
                       : row.kind == ui::ClipPickKind::new_clip ? juce::String("NEW, EMPTY")
                                                                : juce::String("FROM RECENT CLIPS");
    message(name + " INTO " + str(ui::scene_title(view(), scene)) + dot + track_text(track) + dot + how +
            (result.launched ? dot + "LAUNCHES AT THE QUANTIZE" : juce::String()) + dot + shortcut_label("Z") +
            " UNDOES");
    close_clip_list();
}

void ScenesComponent::hear_row(std::size_t row)
{
    if (!clip_list_.is_open() || row >= clip_list_.list().rows.size()) {
        return;
    }
    const auto& r = clip_list_.list().rows[row];
    demo_hear_.reset();
    using Result = ui::ClipListHear::Result;
    switch (hear_.toggle(model_, list_track_, r, model_.master_tab().cue_live, now_ms_)) {
    case Result::none:
        clip_list_.set_status(r.kind == ui::ClipPickKind::new_clip ? "NEW IS EMPTY: NOTHING TO HEAR"
                                                                   : "PICK IT FIRST: RECENT CLIPS HAVE NO HEAR",
                              true);
        break;
    case Result::refused: clip_list_.set_status("HEAR REFUSED: TRY AGAIN", true); break;
    case Result::started:
    case Result::stopped: clip_list_.set_status({}, false); break;
    }
    clip_list_.repaint();
}

void ScenesComponent::perform_list(ui::ClipListAction action, bool pressed, float value, bool continuous)
{
    using A = ui::ClipListAction;
    if (action == A::shift) {
        list_shift_ = pressed; // held
        return;
    }
    if (!clip_list_.is_open()) {
        return;
    }
    const auto& l = clip_list_.list();
    const auto step = [&](int delta) {
        if (delta == 0) {
            return;
        }
        if (list_shift_) {
            auto c = clip_list_.cursor();
            for (int k = 0; k < std::abs(delta); ++k) {
                c = ui::clip_list_jump(l, c, delta);
            }
            clip_list_.set_cursor(c);
        } else {
            list_move(delta);
        }
    };
    if (action == A::turn) {
        if (continuous) {
            step(list_turn_.turn(value));
        }
        return;
    }
    if (!pressed) {
        return;
    }
    const auto jump = [&](ui::ClipListSection s) {
        if (const auto start = ui::clip_list_start(l, s)) {
            clip_list_.set_cursor(*start);
        }
    };
    switch (action) {
    case A::prev: step(-1); break;
    case A::next: step(1); break;
    case A::pick: pick_row(clip_list_.cursor()); break;
    case A::close: close_clip_list(); break;
    case A::jump_new: jump(ui::ClipListSection::new_clip); break;
    case A::jump_track: jump(ui::ClipListSection::this_track); break;
    case A::jump_tracks: jump(ui::ClipListSection::other_tracks); break;
    case A::jump_recent: jump(ui::ClipListSection::recent); break;
    case A::hear: hear_row(clip_list_.cursor()); break; // issue #330
    case A::turn:
    case A::shift: break;
    }
}

void ScenesComponent::part_hover(const ScenePart& part, bool over)
{
    if (part.kind() != Kind::cell) {
        return;
    }
    const int row = over ? part.row() : -1;
    const int column = over ? part.column() : -1;
    if (!over && (hover_row_ != part.row() || hover_column_ != part.column())) {
        return; // another cell took it already
    }
    if (row != hover_row_ || column != hover_column_) {
        hover_row_ = row;
        hover_column_ = column;
        refresh_looks();
    }
}

void ScenesComponent::scroll_rows(int rows)
{
    if (scroll_.scroll(rows, scroll_count(), layout_.rows)) {
        refresh_looks();
    }
}

void ScenesComponent::bring_into_view(std::size_t index)
{
    if (scroll_.bring_into_view(index, scroll_count(), layout_.rows)) {
        refresh_looks();
    }
}

void ScenesComponent::add_scene(bool capture)
{
    const auto id = capture ? model_.capture_scene() : model_.create_scene();
    if (id == engine::no_scene) {
        return;
    }
    edited(id);
    bring_into_view(view().index_of(id) + 1); // the + row stays in view under it
    message((capture ? "CAPTURED " : "NEW ") + str(ui::scene_title(view(), id)));
    refresh_looks();
}

void ScenesComponent::edited(engine::SceneId scene)
{
    last_edited_ = scene;
    if (undo_focus_ != nullptr) {
        undo_focus_->touched(ui::UndoSide::scene);
    }
}

void ScenesComponent::undo_last(bool redo)
{
    if (last_edited_ == engine::no_scene || view().find(last_edited_) == nullptr) {
        message(redo ? "NOTHING TO REDO" : "NOTHING TO UNDO");
        return;
    }
    const auto before = view().find(last_edited_)->contents;
    const auto r = redo ? model_.redo_scene(last_edited_) : model_.undo_scene(last_edited_);
    // Issue #340: "UNDO 04 DROP · TEMPO OFF".
    const auto* now = view().find(last_edited_);
    const auto what = now != nullptr ? ui::scene_tempo_change(before, now->contents) : std::string();
    message(r ? (redo ? "REDO " : "UNDO ") + str(ui::scene_title(view(), last_edited_)) +
                    (what.empty() ? juce::String() : juce::String::fromUTF8(" \xc2\xb7 ") + str(what))
              : juce::String(redo ? "NOTHING TO REDO" : "NOTHING TO UNDO"));
    refresh_looks();
}

void ScenesComponent::perform(const ui::SceneAction& action, bool pressed)
{
    using K = ui::SceneActionKind;
    if (!pressed) {
        return;
    }
    switch (action.kind) {
    case K::launch: launch_row(static_cast<std::size_t>(action.n - 1)); break;
    case K::slot: launch_row(scroll_.offset() + static_cast<std::size_t>(action.n - 1)); break;
    case K::cell:
        if (const auto t = engine_track_in(action.m - 1)) {
            cell_tapped(scroll_.offset() + static_cast<std::size_t>(action.n - 1), *t);
        }
        break;
    case K::stop:
        if (list_ != nullptr && static_cast<std::size_t>(action.n - 1) < list_->count()) {
            (void)model_.stop_track(list_->engine_track(static_cast<std::size_t>(action.n - 1)));
        } else if (list_ == nullptr && action.n == 1) {
            (void)model_.stop_track(0);
        }
        break;
    case K::stop_all: (void)model_.stop_all(); break;
    case K::put: put_.toggle_latch(); break;
    case K::up: scroll_rows(-1); break;
    case K::down: scroll_rows(1); break;
    case K::add: add_scene(false); break;
    case K::tempo_down: // issue #340
    case K::tempo_up:
    case K::tempo_now:
    case K::tempo_off:
    case K::ramp_down:
    case K::ramp_up: perform_tempo(action.kind); break;
    }
    refresh_looks();
}

bool ScenesComponent::key_pressed(const juce::KeyPress& key)
{
    const auto mods = key.getModifiers();
    const int code = key.getKeyCode();
    const bool repeat = std::find(held_keys_.begin(), held_keys_.end(), code) != held_keys_.end();
    const auto once = [&](auto&& f) {
        if (!repeat) {
            held_keys_.push_back(code);
            f();
        }
        return true;
    };
    if (mods.isAltDown()) {
        return false;
    }
    // The clip list (issue #328): Esc closes, ▲ ▼ move the cursor (Shift: a
    // section), PageUp / PageDown a page, Enter picks.
    if (clip_list_.is_open() && !shortcut_down(mods) && !command_key_down(mods)) {
        if (code == juce::KeyPress::escapeKey) {
            close_clip_list();
            return true;
        }
        if (code == juce::KeyPress::upKey || code == juce::KeyPress::downKey) {
            const int dir = code == juce::KeyPress::upKey ? -1 : 1;
            const auto& l = clip_list_.list();
            clip_list_.set_cursor(mods.isShiftDown() ? ui::clip_list_jump(l, clip_list_.cursor(), dir)
                                                     : ui::clip_list_move(l, clip_list_.cursor(), dir));
            return true;
        }
        if (code == juce::KeyPress::pageUpKey || code == juce::KeyPress::pageDownKey) {
            list_move((code == juce::KeyPress::pageUpKey ? -1 : 1) * std::max(1, clip_list_.placement().rows - 1));
            return true;
        }
        if (code == juce::KeyPress::returnKey) {
            pick_row(clip_list_.cursor()); // an auto-repeat finds the list closed
            return true;
        }
    }
    if (shortcut_down(mods)) { // Cmd on a Mac (issue #269)
        if (code == '.' || code == '>') {
            return once([&] { perform({ui::SceneActionKind::stop_all}, true); });
        }
        if (code == 'I' || code == 'i') {
            return once([&] { add_scene(false); });
        }
        if ((code == 'D' || code == 'd') && strip_ == StripKind::scene) {
            return once([&] { strip_action("dup"); });
        }
        if ((code == 'R' || code == 'r') && strip_ == StripKind::scene) {
            return once([&] { begin_typing(); });
        }
        if (code == 'Z' || code == 'z') {
            if (mods.isShiftDown()) {
                return once([&] {
                    const auto id = model_.undo_delete_scene();
                    if (id != engine::no_scene) {
                        bring_into_view(view().index_of(id));
                        message("BACK: " + str(ui::scene_title(view(), id)));
                    } else {
                        message("NO DELETED SCENE");
                    }
                });
            }
            return once([&] { undo_last(false); });
        }
        if (code == 'Y' || code == 'y') {
            return once([&] { undo_last(true); });
        }
        if ((code == juce::KeyPress::deleteKey || code == juce::KeyPress::backspaceKey) && strip_ != StripKind::none) {
            return once([&] {
                if (!delete_.unavailable()) { // an empty cell has nothing to REMOVE
                    delete_.arm();
                }
            });
        }
        return false;
    }
    if (command_key_down(mods)) { // Ctrl on a Mac: no shortcut, no plain key
        return false;
    }
    if (code == juce::KeyPress::escapeKey) {
        if (strip_ != StripKind::none) {
            if (delete_.state() == ui::TwoStepDelete::State::armed) {
                delete_.reset();
            } else {
                close_strip();
                refresh_looks();
            }
            return true;
        }
        if (put_.latched()) {
            put_.exit();
            refresh_looks();
            return true;
        }
        return false;
    }
    if (code == juce::KeyPress::returnKey && strip_ != StripKind::none) {
        if (delete_.state() == ui::TwoStepDelete::State::armed) {
            delete_.reset();
            if (delete_.on_delete) {
                delete_.on_delete();
            }
        } else {
            close_strip();
            refresh_looks();
        }
        return true;
    }
    if (code == 'P' || code == 'p') {
        if (!put_key_down_) {
            put_key_down_ = true;
            put_.key_down(now_ms_);
            refresh_looks();
        }
        return true;
    }
    if (code == juce::KeyPress::pageUpKey || code == juce::KeyPress::pageDownKey) {
        return once([&] { scroll_rows((code == juce::KeyPress::pageUpKey ? -1 : 1) * std::max(1, layout_.rows - 1)); });
    }
    // Shift+1-8: the rows on screen (US layout: Shift+1 is '!').
    if (mods.isShiftDown()) {
        static const juce::String shifted = "!@#$%^&*";
        int n = 0;
        if (code >= '1' && code <= '8') {
            n = code - '0';
        } else if (const int at = shifted.indexOfChar(static_cast<juce::juce_wchar>(code)); at >= 0) {
            n = at + 1;
        }
        if (n > 0) {
            return once([&] { perform({ui::SceneActionKind::slot, n}, true); });
        }
    }
    return false;
}

void ScenesComponent::key_state_changed()
{
    std::erase_if(held_keys_, [](int code) { return !juce::KeyPress::isKeyCurrentlyDown(code); });
    if (put_key_down_ && !juce::KeyPress::isKeyCurrentlyDown('P')) {
        put_key_down_ = false;
        put_.key_up(now_ms_);
        refresh_looks();
    }
}

void ScenesComponent::show_demo(const ui::ScenesDemo& demo, const ui::ScenesDemoSetup& setup)
{
    scroll_.set_offset(static_cast<std::size_t>(std::max(0, demo.scroll_rows)), scroll_count(), layout_.rows);
    if (demo.put) {
        put_.toggle_latch();
    }
    if (demo.strip_scene >= 0 && static_cast<std::size_t>(demo.strip_scene) < setup.scenes.size()) {
        open_scene_strip(setup.scenes[static_cast<std::size_t>(demo.strip_scene)]);
    }
    if (demo.cell_strip_scene >= 0 && static_cast<std::size_t>(demo.cell_strip_scene) < setup.scenes.size()) {
        clipboard_ = setup.clips.empty() ? engine::no_clip : setup.clips.front();
        open_cell_strip(setup.scenes[static_cast<std::size_t>(demo.cell_strip_scene)],
                        static_cast<std::size_t>(std::max(0, demo.cell_strip_track)));
    }
    if (demo.new_scene) {
        bring_into_view(view().scenes.size()); // the newest and + SCENE in view
    }
    if (demo.pick_scene >= 0 && static_cast<std::size_t>(demo.pick_scene) < setup.scenes.size()) {
        // Issue #328: the clip list open, with the demo's RECENT CLIPS rows.
        demo_recent_ = true;
        recent_rows_.clear();
        for (const auto& r : ui::demo_recent_clip_rows(juce::Time::currentTimeMillis())) {
            recent_rows_.push_back({r.name, r.bars * engine::clip_beats_per_bar, r.notes, r.kept_at_unix_ms});
        }
        const auto scene = setup.scenes[static_cast<std::size_t>(demo.pick_scene)];
        std::size_t track = static_cast<std::size_t>(std::max(0, demo.pick_track));
        if (demo.pick_track < 0) { // the row's last empty cell on screen
            const auto* row = view().find(scene);
            for (int c = layout_.columns - 1; c >= 0 && row != nullptr; --c) {
                const auto t = engine_track_in(c);
                if (t && (*t >= row->contents.slots.size() || row->contents.slots[*t] == engine::no_clip)) {
                    track = *t;
                    break;
                }
            }
        }
        if (open_clip_list(scene, track)) {
            clip_list_.set_cursor(static_cast<std::size_t>(std::max(0, demo.pick_cursor)));
            if (demo.pick_hear) { // issue #330: HEAR on the cursor's row, its status as if the engine ran
                hear_row(clip_list_.cursor());
                if (hear_.active()) {
                    engine::HearStatus s;
                    s.clip = hear_.clip();
                    s.track = static_cast<std::uint32_t>(hear_.track());
                    s.state = engine::HearState::playing;
                    s.on_cue = demo.hear_on_cue;
                    demo_hear_ = s;
                    (void)hear_.poll(s, now_ms_);
                }
            }
        }
    }
    refresh_looks();
}

// ---------------------------------------------------------------------------
// Gestures

void ScenesComponent::part_down(const ScenePart&)
{
    dragged_ = false;
    drag_rows_from_ = scroll_.offset();
    drag_cells_done_ = 0;
}

void ScenesComponent::part_dragged(const ScenePart&, float dx, float dy)
{
    // A swipe scrolls by whole rows (up / down) or whole cells (sideways, the
    // TRACKS row's scroll), along the larger move.
    dragged_ = true;
    if (std::abs(dy) >= std::abs(dx)) {
        const int rows = static_cast<int>(std::lround(-dy / static_cast<float>(ui::scenes::row_pitch)));
        scroll_.set_offset(static_cast<std::size_t>(std::max<long long>(0, static_cast<long long>(drag_rows_from_) + rows)),
                           scroll_count(), layout_.rows);
        refresh_looks();
    } else if (scroll_tracks) {
        const int cells = static_cast<int>(std::lround(-dx / static_cast<float>(ui::tracks::pitch)));
        if (cells != drag_cells_done_) {
            scroll_tracks(cells - drag_cells_done_);
            drag_cells_done_ = cells;
        }
    }
}

void ScenesComponent::part_released(const ScenePart& part, ui::PressGesture::Release release)
{
    if (release != ui::PressGesture::Release::tap || learning()) {
        return;
    }
    const auto& v = view();
    switch (part.kind()) {
    case Kind::stop:
        if (const auto t = engine_track_in(part.column())) {
            (void)model_.stop_track(*t);
        }
        break;
    case Kind::stop_all: (void)model_.stop_all(); break;
    case Kind::put: put_.toggle_latch(); break;
    case Kind::cell:
        if (const auto t = engine_track_in(part.column()); t && scene_in(part.row())) {
            cell_tapped(*scene_in(part.row()), *t);
        }
        break;
    case Kind::play:
        if (const auto i = scene_in(part.row())) {
            launch_row(*i);
        }
        break;
    case Kind::info:
        if (const auto i = scene_in(part.row())) {
            launch_row(*i); // the whole row of the launch column is one target
        }
        break;
    case Kind::add: add_scene(false); break;
    case Kind::capture: add_scene(true); break;
    case Kind::pin_top:
        if (pinned_top_) {
            bring_into_view(pinned_top_->index);
        }
        break;
    case Kind::pin_bottom:
        if (pinned_bottom_) {
            bring_into_view(pinned_bottom_->index);
        }
        break;
    case Kind::text: break;
    }
    (void)v;
    refresh_looks();
}

void ScenesComponent::part_long_pressed(const ScenePart& part)
{
    if (learning()) {
        return;
    }
    const auto i = scene_in(part.row());
    if (!i) {
        return;
    }
    const auto id = view().scenes[*i].id;
    if (part.kind() == Kind::cell) {
        if (const auto t = engine_track_in(part.column())) {
            open_cell_strip(id, *t);
        }
    } else {
        open_scene_strip(id);
    }
}

void ScenesComponent::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel)
{
    // The wheel scrolls rows; Shift or a sideways wheel the columns (whole
    // steps, 0052).
    const bool sideways = e.mods.isShiftDown() || std::abs(wheel.deltaX) > std::abs(wheel.deltaY);
    wheel_ += sideways ? (std::abs(wheel.deltaX) > 0.0f ? wheel.deltaX : wheel.deltaY) : wheel.deltaY;
    const float step = 0.25f;
    while (std::abs(wheel_) >= step) {
        const int dir = wheel_ > 0.0f ? -1 : 1;
        wheel_ += static_cast<float>(dir) * step;
        if (sideways) {
            if (scroll_tracks) {
                scroll_tracks(dir);
            }
        } else {
            scroll_rows(dir);
        }
    }
}

// ---------------------------------------------------------------------------
// MIDI learn

void ScenesComponent::build_hits()
{
    hits_.clear();
    if (!learning()) {
        return;
    }
    using K = ui::SceneActionKind;
    const auto add = [&](const ui::Rect& r, const ui::SceneAction& a) {
        if (!r.empty()) {
            hits_.push_back({r, ui::scene_action_name(a)});
        }
    };
    add(layout_.stop_all, {K::stop_all});
    add(layout_.put, {K::put});
    const auto offset = row_scroll_ != nullptr ? row_scroll_->offset() : 0;
    for (int c = 0; c < static_cast<int>(stops_.size()); ++c) {
        if (engine_track_in(c)) {
            add(ui::stop_rect(layout_, c), {K::stop, static_cast<int>(offset) + c + 1});
        }
    }
    for (int r = 0; r < layout_.rows; ++r) {
        const auto i = scene_in(r);
        if (!i) {
            continue;
        }
        if (strip_ == StripKind::scene && view().scenes[*i].id == strip_scene_) {
            // The open scene strip (issue #340): its TEMPO and RAMP.
            const auto l = ui::layout_scene_strip(ui::scene_row_rect(layout_, r).w);
            const auto rr = ui::scene_row_rect(layout_, r);
            const std::pair<const ui::Rect*, K> parts[] = {
                {&l.tempo_minus, K::tempo_down}, {&l.tempo_plus, K::tempo_up}, {&l.tempo_now, K::tempo_now},
                {&l.tempo_off, K::tempo_off},    {&l.ramp_minus, K::ramp_down}, {&l.ramp_plus, K::ramp_up}};
            for (const auto& [p, kind] : parts) {
                add({rr.x + p->x, rr.y + p->y, p->w, p->h}, {kind});
            }
            continue;
        }
        add(ui::launch_rect(layout_, r), {K::launch, static_cast<int>(*i) + 1});
        if (r < ui::scenes::slot_keys) {
            for (int c = 0; c < static_cast<int>(stops_.size()) && c < static_cast<int>(ui::tracks::slot_keys); ++c) {
                if (engine_track_in(c)) {
                    add(ui::scene_cell_rect(layout_, r, c), {K::cell, r + 1, c + 1});
                }
            }
        }
    }
    if (add_->isVisible()) {
        const auto b = add_->getBounds();
        add({b.getX(), b.getY(), b.getWidth(), b.getHeight()}, {K::add});
    }
}

juce::String ScenesComponent::learn_tag(const std::string& action) const
{
    if (mapping_ != nullptr) {
        if (const auto tag = ui::learned_tag(*mapping_, action)) {
            return str(*tag);
        }
    }
    return {};
}

juce::String ScenesComponent::learn_key() const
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

void ScenesComponent::mouseDown(const juce::MouseEvent& e)
{
    if (!learning()) {
        return;
    }
    const auto p = e.getPosition();
    for (const auto& h : hits_) {
        if (to_juce(h.rect).contains(p)) {
            learn_->select(h.action);
            learn_key_.clear(); // the target frame moves
            return;
        }
    }
}

// ---------------------------------------------------------------------------
// Painting

void ScenesComponent::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    if (strip_ == StripKind::none) {
        return;
    }
    const auto i = view().index_of(strip_scene_);
    if (i < scroll_.offset() || i >= scroll_.offset() + static_cast<std::size_t>(layout_.rows)) {
        return;
    }
    // The strip: the row in its colour at 8%, framed.
    const auto rr = to_juce(ui::scene_row_rect(layout_, static_cast<int>(i - scroll_.offset())));
    juce::Colour c = theme::green;
    if (strip_ == StripKind::cell && list_ != nullptr) {
        if (const auto pos = list_->position_of(strip_track_)) {
            c = theme::track_colour(list_->colour_at(*pos));
        }
    }
    g.setColour(c.withAlpha(0.08f));
    g.fillRect(rr);
}

void ScenesComponent::paintOverChildren(juce::Graphics& g)
{
    if (!learning()) {
        return;
    }
    for (const auto& h : hits_) {
        learn_box(g, to_juce(h.rect), learn_tag(h.action), learn_->marked() == h.action);
    }
}

void ScenesComponent::paint_part(juce::Graphics& g, const ScenePart& part) const
{
    g.fillAll(theme::background);
    const auto r = part.getLocalBounds();
    const auto& v = view();
    const auto& s = model_.state();
    const bool blink = blink_on();
    const auto G = theme::green;
    switch (part.kind()) {
    case Kind::cell: paint_cell(g, r, part); return;
    case Kind::play: paint_play(g, r, part.row()); return;
    case Kind::info: paint_info(g, r, part.row()); return;
    case Kind::stop: paint_stop(g, r, part.column()); return;
    case Kind::stop_all: {
        bool any = false;
        for (std::size_t t = 0; t < ui::max_tracks; ++t) {
            any = any || v.tracks[t].playing != engine::no_clip;
        }
        const bool waiting = v.launch.stop_pending;
        const bool fill = waiting && blink;
        g.setColour(fill ? G : theme::background);
        g.fillRect(r);
        const auto ink = fill ? theme::background : (any || waiting ? G : theme::dim(G));
        theme::draw_frame(g, r, any || waiting ? G : theme::dim(G));
        glyph(g, ui::SceneGlyph::stop, juce::Rectangle<float>(8.0f, 16.0f, 11.0f, 11.0f), ink);
        text(g, waiting ? "STOP ALL WAIT" : "STOP ALL", r.withTrimmedLeft(26).reduced(0, 4), ink, 13.0f);
        return;
    }
    case Kind::put: {
        const bool on = put_.active();
        g.setColour(on ? theme::lavender : theme::background);
        g.fillRect(r);
        const auto ink = on ? theme::background : theme::lavender;
        if (on && !put_.latched()) {
            g.setColour(theme::background);
            theme::dashed_frame(g, r.toFloat().reduced(2.5f), 3.0f, 2.0f);
        }
        theme::draw_frame(g, r, theme::lavender);
        text(g, "PUT", r.reduced(4, 2), ink, 15.0f, juce::Justification::centred);
        return;
    }
    case Kind::add: {
        g.setColour(G);
        theme::dashed_frame(g, r.toFloat().reduced(0.5f), 5.0f, 3.0f);
        auto in = r.reduced(8, 8);
        text(g, "+ SCENE", in.removeFromTop(22), G, 16.0f);
        text(g, v.scenes.empty() ? juce::String::fromUTF8("EMPTY \xc2\xb7 THE FIRST")
                                 : juce::String::fromUTF8("EMPTY \xc2\xb7 ") + shortcut_label("I"),
             in.removeFromTop(16),
             theme::lavender, 10.0f);
        return;
    }
    case Kind::capture: {
        const bool on = part.look() == "on";
        const auto c = on ? G : theme::dim(G);
        theme::draw_frame(g, r, c);
        auto in = r.reduced(4, 8);
        g.setColour(c);
        g.fillEllipse(juce::Rectangle<float>(static_cast<float>(in.getCentreX() - 5), static_cast<float>(in.getY() + 2), 10.0f, 10.0f));
        in.removeFromTop(18);
        text(g, "CAPTURE", in.removeFromTop(16), c, 10.0f, juce::Justification::centred);
        text(g, "PLAYING", in.removeFromTop(14), on ? theme::lavender : theme::dim(theme::lavender), 9.0f,
             juce::Justification::centred);
        return;
    }
    case Kind::pin_top:
    case Kind::pin_bottom: {
        const auto& pin = part.kind() == Kind::pin_top ? pinned_top_ : pinned_bottom_;
        if (!pin) {
            return;
        }
        const bool filled = pin->kind == ui::ScenePinKind::playing || (pin->kind == ui::ScenePinKind::pending && blink);
        g.setColour(filled ? G : theme::background);
        g.fillRect(r);
        const auto ink = filled ? theme::background : (pin->on_resume ? theme::dim(G) : G);
        if (pin->kind == ui::ScenePinKind::next) {
            g.setColour(ink); // steady; HELD (ON RESUME): dimmed
            theme::dashed_frame(g, r.toFloat().reduced(0.5f), 4.0f, 3.0f);
        } else {
            theme::draw_frame(g, r, G);
        }
        vertical_triangle(g, juce::Rectangle<float>(6.0f, static_cast<float>(r.getCentreY() - 4), 9.0f, 8.0f),
                          part.kind() == Kind::pin_top, ink);
        text(g, str(ui::pin_text(v, *pin)), r.withTrimmedLeft(20).reduced(0, 2), ink, 11.0f);
        return;
    }
    case Kind::text: {
        juce::Colour c = G;
        if (strip_ == StripKind::cell && list_ != nullptr) {
            if (const auto pos = list_->position_of(strip_track_)) {
                c = theme::track_colour(list_->colour_at(*pos));
            }
        }
        g.setColour(c.withAlpha(0.08f));
        g.fillRect(r);
        text(g, part.look(), r.reduced(6, 2), strip_ == StripKind::scene ? theme::lavender : c, 12.0f);
        return;
    }
    }
    (void)s;
}

void ScenesComponent::paint_cell(juce::Graphics& g, juce::Rectangle<int> r, const ScenePart& part) const
{
    const auto i = scene_in(part.row());
    const auto t = engine_track_in(part.column());
    if (!i || !t) {
        return;
    }
    ui::SceneCellContext ctx;
    ctx.blink_on = blink_on();
    ctx.put = put_.active();
    ctx.put_clip = put_clip();
    if (hover_row_ == part.row() && hover_column_ == part.column()) {
        ctx.hover_scene = *i;
        ctx.hover_track = *t;
    }
    const auto l = ui::scene_cell_look(view(), *i, *t, model_.state(), ctx);
    const juce::Colour c = column_colour(part.column());
    const auto rf = r.toFloat();
    if (l.kind == ui::SceneCellKind::empty) {
        if (l.invite) {
            // ADR 0362: the newest scene's, or under the pointer: a dashed
            // "+ CLIP" in the track's colour (a tap opens the clip list).
            g.setColour(c.withAlpha(0.6f));
            theme::dashed_frame(g, rf.reduced(0.5f), 5.0f, 3.0f);
            text(g, str(l.name), r, c.withAlpha(0.85f), 15.0f, juce::Justification::centred);
        } else {
            g.setColour(c.withAlpha(0.2f)); // a hairline at 20%, a small dim +
            g.drawRect(r, 1);
            text(g, str(l.name), r, c.withAlpha(0.35f), 16.0f, juce::Justification::centred);
        }
        return;
    }
    if (l.kind == ui::SceneCellKind::put_target) {
        g.setColour(c);
        theme::dashed_frame(g, rf.reduced(0.5f), 5.0f, 3.0f);
        auto in = r.reduced(8, 6);
        text(g, str(l.name), in.removeFromTop(17), c, 14.0f);
        text(g, str(l.meta), in.removeFromTop(14), c, 10.0f);
        return;
    }
    const auto ink = l.filled ? theme::background : c;
    if (l.filled) {
        g.setColour(c);
        g.fillRect(r);
    }
    if (l.pending_fill) {
        g.setColour(c.withAlpha(theme::dim_alpha));
        g.fillRect(r.withTrimmedTop(r.getHeight() * 6 / 10));
    }
    // The frame by shape.
    if (l.kind == ui::SceneCellKind::recording) {
        g.setColour(c);
        g.drawRect(r, 1);
        g.drawRect(r.reduced(3), 1);
    } else if (l.dashed) {
        g.setColour(c);
        theme::dashed_frame(g, rf.reduced(0.5f), 5.0f, 3.0f);
    } else {
        theme::draw_frame(g, r, l.kind == ui::SceneCellKind::pending && !l.pending_fill ? theme::dim(c) : c);
    }

    auto in = r.reduced(8, 0).withTrimmedTop(6);
    // Name and the share tag.
    auto line1 = in.removeFromTop(17);
    if (!l.tag.empty()) {
        const auto tag = str(l.tag);
        const int w = 8 + 7 * tag.length();
        const juce::Rectangle<int> box(line1.getRight() - w, line1.getY() + 2, w, 13);
        if (l.tag_filled) {
            g.setColour(ink);
            g.fillRect(box);
            text(g, tag, box, l.filled ? c : theme::background, 9.0f, juce::Justification::centred);
        } else {
            theme::draw_frame(g, box, ink);
            text(g, tag, box, ink, 9.0f, juce::Justification::centred);
        }
        line1.removeFromRight(w + 4);
    }
    text(g, str(l.name), line1, ink, 14.0f);
    in.removeFromTop(3);
    // The meta line (state first), or the inverted NEXT line.
    auto line2 = in.removeFromTop(13);
    if (!l.next.empty()) {
        const auto next = str(l.next);
        const int w = std::min(line2.getWidth(), 8 + static_cast<int>(text_cache::width(theme::font(10.0f), next)));
        const juce::Rectangle<int> box(line2.getX(), line2.getY(), w, 13);
        g.setColour(ink);
        g.fillRect(box);
        text(g, next, box.reduced(3, 0), l.filled ? c : theme::background, 10.0f);
    } else {
        if (l.glyph != ui::SceneGlyph::none) {
            glyph(g, l.glyph, juce::Rectangle<float>(static_cast<float>(line2.getX()), static_cast<float>(line2.getY() + 2), 8.0f, 8.0f),
                  ink);
            line2.removeFromLeft(12);
        }
        text(g, str(l.meta), line2, ink, 10.0f);
        prepare(g, str(l.meta_next), line2, ink, 10.0f);
    }
    // The first bar as 1/16 steps (16, or 12 in 3/4), 6 x 12 px.
    if (l.show_steps) {
        const int y = r.getBottom() - 10 - 12;
        const auto off = ink.withAlpha(theme::dim_alpha);
        for (int k = 0; k < std::min(static_cast<int>(l.step_count), ui::scenes::steps); ++k) { // 12 in 3/4 (ADR 0323)
            const int x = r.getX() + 8 + k * 8;
            if (l.steps[static_cast<std::size_t>(k)]) {
                g.setColour(ink);
                g.fillRect(x, y, 6, 12);
            } else {
                g.setColour(off);
                g.fillRect(x, y + 10, 6, 2);
            }
        }
    }
    // The playhead: 5 px across the bottom, the whole clip.
    if (l.playhead >= 0.0f) {
        g.setColour(l.filled ? theme::background : c);
        g.fillRect(r.getX(), r.getBottom() - 5, static_cast<int>(std::lround(static_cast<float>(r.getWidth()) * l.playhead)), 5);
    }
}

int ScenesComponent::pinned_inset(int row) const noexcept
{
    // A pinned tab covers the top of the first row's launch column (or the
    // bottom of the last): its contents move out from under it.
    if (row == 0 && pinned_top_) {
        return ui::scenes::tab_h;
    }
    if (row == layout_.rows - 1 && pinned_bottom_) {
        return -ui::scenes::tab_h;
    }
    return 0;
}

void ScenesComponent::paint_play(juce::Graphics& g, juce::Rectangle<int> full, int row) const
{
    const int inset = pinned_inset(row);
    const auto r = inset > 0 ? full.withTrimmedTop(inset) : full.withTrimmedBottom(-inset);
    const auto i = scene_in(row);
    if (!i) {
        return;
    }
    const auto l = row_look(*i);
    const auto G = theme::green;
    const bool filled = l.play == ui::ScenePlay::playing;
    if (filled) {
        g.setColour(G);
        g.fillRect(r);
    } else if (l.armed_fill) {
        g.setColour(G.withAlpha(theme::dim_alpha));
        g.fillRect(r.withTrimmedTop(r.getHeight() * 6 / 10));
    }
    if (l.play == ui::ScenePlay::next) { // the chain's next (issue #148): dashed, steady; HELD: dimmed
        g.setColour(l.status_dim ? theme::dim(G) : G);
        theme::dashed_frame(g, r.toFloat().reduced(0.5f), 4.0f, 3.0f);
    } else {
        theme::draw_frame(g, r, l.play == ui::ScenePlay::idle ? theme::dim(G) : G);
    }
    const auto ink = filled ? theme::background : (l.status_dim ? theme::dim(G) : G);
    auto in = r.reduced(6, 4);
    text(g, str(l.number), in.removeFromTop(16), ink, 13.0f);
    const auto tri = juce::Rectangle<float>(static_cast<float>(r.getCentreX() - 9), static_cast<float>(r.getCentreY() - 11), 18.0f, 22.0f);
    triangle(g, tri, true, ink);
    if (!l.play_text.empty()) {
        text(g, str(l.play_text), in.removeFromBottom(14), ink, 9.0f, juce::Justification::centred);
    }
}

void ScenesComponent::paint_info(juce::Graphics& g, juce::Rectangle<int> full, int row) const
{
    const int inset = pinned_inset(row);
    const auto r = inset > 0 ? full.withTrimmedTop(inset) : full.withTrimmedBottom(-inset);
    const bool tight = inset != 0; // 66 px: the lines closer together
    const auto i = scene_in(row);
    if (!i) {
        return;
    }
    const auto l = row_look(*i);
    const auto G = theme::green;
    g.setColour(theme::dim(G));
    g.fillRect(r.withTop(r.getBottom() - 1)); // the row's hairline
    auto in = r.reduced(2, 4);
    text(g, str(l.name), in.removeFromTop(18), G, 14.0f);
    in.removeFromTop(tight ? 1 : 4);
    auto follow = in.removeFromTop(16);
    if (!l.tempo.empty()) {
        // Its TEMPO (issue #340), at the right: filled when a launch would
        // change the tempo, framed when it is the one playing.
        const auto tempo = str(l.tempo);
        const int w = 8 + static_cast<int>(std::ceil(text_cache::width(theme::font(10.0f), tempo)));
        const auto box = follow.removeFromRight(w).withSizeKeepingCentre(w, 15);
        follow.removeFromRight(4);
        if (l.tempo_moves) {
            g.setColour(theme::lavender);
            g.fillRect(box);
        } else {
            theme::draw_frame(g, box, theme::lavender);
        }
        text(g, tempo, box, l.tempo_moves ? theme::background : theme::lavender, 10.0f, juce::Justification::centred);
    }
    text(g, str(l.follow), follow, theme::lavender, 11.0f);
    in.removeFromTop(tight ? 1 : 6);
    auto status = in.removeFromTop(18);
    const auto status_ink = (l.play == ui::ScenePlay::idle && !l.status_dashed) || l.status_dim ? theme::dim(G) : G;
    if (l.status_dashed) {
        g.setColour(status_ink);
        theme::dashed_frame(g, status.toFloat().reduced(0.5f), 4.0f, 3.0f);
        status = status.reduced(4, 0);
    }
    text(g, str(l.status), status, status_ink, 11.0f);
    prepare(g, str(l.status_next), status, status_ink, 11.0f);
    if (l.progress >= 0.0f) {
        const int w = static_cast<int>(std::lround(static_cast<float>(r.getWidth()) * l.progress));
        g.setColour(G);
        g.fillRect(r.getX(), r.getBottom() - 4, w, 3);
    }
}

void ScenesComponent::paint_stop(juce::Graphics& g, juce::Rectangle<int> r, int column) const
{
    const auto t = engine_track_in(column);
    if (!t) {
        return;
    }
    const auto l = ui::stop_look(view(), *t, model_.state());
    const juce::Colour c = column_colour(column);
    const bool fill = l.waiting && blink_on();
    if (fill) {
        g.setColour(c);
        g.fillRect(r);
    }
    theme::draw_frame(g, r, l.lit ? c : theme::dim(c));
    const auto ink = fill ? theme::background : (l.lit ? c : theme::dim(c));
    glyph(g, ui::SceneGlyph::stop, juce::Rectangle<float>(static_cast<float>(r.getX() + 10), static_cast<float>(r.getCentreY() - 6), 12.0f, 12.0f),
          ink);
    text(g, l.waiting ? "STOP WAIT" : "STOP", r.withTrimmedLeft(30).reduced(0, 4), ink, 13.0f);
}

} // namespace pun::app
