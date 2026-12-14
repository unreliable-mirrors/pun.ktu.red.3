// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "Chain.h"

#include "Shortcut.h"
#include "TextCache.h"
#include "Theme.h"

#include <pun/ui/scenes_view.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace pun::app {

namespace {

using Kind = ChainPart::Kind;

juce::String str(const std::string& s)
{
    return juce::String::fromUTF8(s.data(), static_cast<int>(s.size()));
}

void text(juce::Graphics& g, const juce::String& s, juce::Rectangle<int> r, juce::Colour c, float size,
          juce::Justification just = juce::Justification::centredLeft)
{
    g.setFont(theme::font(size));
    text_cache::draw_fitted(g, s, r, just, 1, 0.75f, c);
}

// What text() will draw soon (the next bar's counter), made ahead (issue #150).
void prepare(juce::Graphics& g, const juce::String& s, juce::Rectangle<int> r, juce::Colour c, float size,
             juce::Justification just = juce::Justification::centredLeft)
{
    if (s.isNotEmpty()) {
        g.setFont(theme::font(size));
        text_cache::prepare_fitted(g, s, r, just, 1, 0.75f, c);
    }
}

void play_triangle(juce::Graphics& g, juce::Rectangle<float> r, juce::Colour c)
{
    juce::Path p;
    p.addTriangle(r.getX(), r.getY(), r.getRight(), r.getCentreY(), r.getX(), r.getBottom());
    g.setColour(c);
    g.fillPath(p);
}

// ◆ (the font may not have it).
void diamond(juce::Graphics& g, juce::Rectangle<float> r, juce::Colour c)
{
    juce::Path p;
    p.startNewSubPath(r.getCentreX(), r.getY());
    p.lineTo(r.getRight(), r.getCentreY());
    p.lineTo(r.getCentreX(), r.getBottom());
    p.lineTo(r.getX(), r.getCentreY());
    p.closeSubPath();
    g.setColour(c);
    g.fillPath(p);
}

// ↻ (the font may not have it): three quarters of a circle and an arrow head.
void loop_glyph(juce::Graphics& g, juce::Rectangle<float> r, juce::Colour c)
{
    const auto s = std::min(r.getWidth(), r.getHeight());
    const auto b = juce::Rectangle<float>(s, s).withCentre(r.getCentre()).reduced(1.5f);
    juce::Path arc;
    arc.addCentredArc(b.getCentreX(), b.getCentreY(), b.getWidth() / 2, b.getHeight() / 2, 0.0f, 0.5f,
                      juce::MathConstants<float>::twoPi - 0.2f, true);
    g.setColour(c);
    g.strokePath(arc, juce::PathStrokeType(2.0f));
    juce::Path head;
    const float x = b.getCentreX() + b.getWidth() / 2 * std::sin(0.5f);
    const float y = b.getCentreY() - b.getHeight() / 2 * std::cos(0.5f);
    head.addTriangle(x - 4.0f, y - 3.0f, x + 3.0f, y - 4.0f, x + 1.0f, y + 3.0f);
    g.fillPath(head);
}

} // namespace

// ---------------------------------------------------------------------------
// ChainPart

ChainPart::ChainPart(ChainComponent& owner, Kind kind) : owner_(owner), kind_(kind)
{
    setOpaque(true);
}

void ChainPart::paint(juce::Graphics& g)
{
    owner_.paint_part(g, *this);
}

void ChainPart::set_look(const juce::String& look)
{
    if (look != look_) {
        look_ = look;
        repaint();
    }
}

void ChainPart::pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release)
{
    if (release == ui::PressGesture::Release::tap) {
        owner_.part_tapped(*this, e.getPosition());
    }
}

// ---------------------------------------------------------------------------
// ChainStrip

ChainStrip::ChainStrip(ChainComponent& owner) : owner_(owner)
{
    setOpaque(true);
    // A long press (or right-click) on a tile selects it and grows the chain
    // to 400 (issue #147). Where: the press, or for a right-click the last
    // hover.
    on_edit = [this] {
        if (const auto i = ui::chain_tile_at(tiles_, down_x_ + offset_)) {
            owner_.step_long_pressed(*i);
        }
    };
}

void ChainStrip::mouseMove(const juce::MouseEvent& e)
{
    down_x_ = e.x;
}

juce::Rectangle<int> ChainStrip::tile_bounds(std::size_t index) const
{
    if (index >= tiles_.size()) {
        return {};
    }
    const auto& t = tiles_[index];
    return {t.x - offset_, 0, t.w, getHeight()};
}

void ChainStrip::set(std::vector<ui::ChainSpan> tiles, std::vector<ui::ChainTileLook> looks, int offset, bool empty)
{
    if (tiles != tiles_ || offset != offset_ || empty != empty_ || looks.size() != looks_.size()) {
        tiles_ = std::move(tiles);
        looks_ = std::move(looks);
        offset_ = offset;
        empty_ = empty;
        ++full_repaints_;
        repaint();
        return;
    }
    const auto view = getLocalBounds();
    for (std::size_t i = 0; i < looks.size(); ++i) {
        if (looks[i] == looks_[i]) {
            continue;
        }
        looks_[i] = std::move(looks[i]);
        const auto r = tile_bounds(i);
        if (r.intersects(view)) {
            ++tile_repaints_;
            repaint(r.getIntersection(view));
        }
    }
}

void ChainStrip::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    const auto r = getLocalBounds();
    if (empty_) {
        g.setColour(theme::dim(theme::green));
        theme::dashed_frame(g, r.reduced(1).toFloat(), 6.0f, 4.0f);
        text(g, chain_hint(), r, theme::green, 22.0f, juce::Justification::centred);
        return;
    }
    const auto clip = g.getClipBounds();
    // The tiles in view: the first one at or after the scroll, by x.
    const auto first = std::lower_bound(tiles_.begin(), tiles_.end(), offset_ + clip.getX(),
                                        [](const ui::ChainSpan& t, int x) { return t.right() < x; });
    for (auto it = first; it != tiles_.end(); ++it) {
        if (it->x - offset_ >= clip.getRight()) {
            break;
        }
        paint_tile(g, static_cast<std::size_t>(std::distance(tiles_.begin(), it)));
    }
}

juce::String ChainStrip::chain_hint()
{
    return ui::chain::empty_hint;
}

void ChainStrip::paint_tile(juce::Graphics& g, std::size_t index) const
{
    const auto r = tile_bounds(index);
    const auto& l = looks_[index];
    const auto green = theme::green;
    const bool playing = l.state == ui::ChainTileState::playing;
    const bool filled = playing && !l.held;
    const juce::Colour ink = filled ? theme::background : green;
    if (filled) {
        g.setColour(green);
        g.fillRect(r);
    } else if (playing) { // HELD: the 40% fill and a 3 px frame
        g.setColour(theme::dim(green));
        g.fillRect(r);
        g.setColour(green);
        g.drawRect(r, 3);
    } else if (l.state == ui::ChainTileState::cued) {
        g.setColour(theme::dim(green));
        g.fillRect(r);
        g.setColour(green);
        theme::dashed_frame(g, r.toFloat(), 6.0f, 4.0f, 2.0f);
    } else if (l.state == ui::ChainTileState::next) {
        g.setColour(green);
        theme::dashed_frame(g, r.toFloat(), 6.0f, 4.0f);
    } else {
        theme::draw_frame(g, r, theme::dim(green));
    }
    if (l.selected) { // 400 (issue #147): the selected step, outlined in lavender
        g.setColour(theme::lavender);
        g.drawRect(r, 3);
    }
    auto a = r.reduced(6, 4);
    if (a.getWidth() < 8) {
        return;
    }
    // Number and name; the length and ◆; the status; the bar cells.
    {
        auto line = a.removeFromTop(16);
        // The scene's TEMPO at the right (issue #340): "140 BPM", "TO 140 BPM";
        // in a narrow tile the number alone, or nothing.
        const auto font = theme::font(11.0f);
        const int room = line.getWidth() - static_cast<int>(text_cache::width(theme::font(12.0f), str(l.number))) - 6;
        for (const auto* t : {&l.tempo, &l.tempo_short}) {
            const int w = t->empty() ? 0 : static_cast<int>(std::ceil(text_cache::width(font, str(*t)))) + 1;
            if (w > 0 && w <= room) {
                text(g, str(*t), line.removeFromRight(w), filled ? ink : theme::lavender, 11.0f, juce::Justification::centredRight);
                break;
            }
        }
        text(g, str(l.number), line, ink, 12.0f);
    }
    text(g, str(l.name), a.removeFromTop(22), ink, 17.0f);
    {
        auto line = a.removeFromTop(18);
        const auto font = theme::font(12.0f);
        const auto meta = str(l.meta);
        if (l.diamond) {
            const float w = std::min(text_cache::width(font, meta), static_cast<float>(line.getWidth() - 14));
            text(g, meta, line.withWidth(static_cast<int>(w) + 2), ink, 12.0f);
            diamond(g, juce::Rectangle<float>(static_cast<float>(line.getX()) + w + 5.0f,
                                              static_cast<float>(line.getCentreY()) - 5.0f, 10.0f, 10.0f),
                    filled ? ink : theme::lavender);
        } else {
            text(g, meta, line, ink, 12.0f);
        }
    }
    if (!l.status.empty()) {
        const auto status = a.removeFromTop(18);
        const auto status_ink = filled ? ink : (l.held ? theme::lavender : green);
        text(g, str(l.status), status, status_ink, 12.0f);
        prepare(g, str(l.status_next), status, status_ink, 12.0f);
    }
    if (playing && l.cells > 0) {
        const int y = r.getBottom() - 4 - ui::chain::cells_h;
        const ui::ChainSpan tile{r.getX() + 4, r.getWidth() - 6};
        // Only the cells in view.
        const auto clip = g.getClipBounds();
        for (std::uint32_t c = 0; c < l.cells; ++c) {
            const auto cell = ui::chain_bar_cell(tile, l.cells, c);
            if (cell.right() < clip.getX()) {
                continue;
            }
            if (cell.x > clip.getRight()) {
                break;
            }
            const juce::Rectangle<int> cr(cell.x, y, cell.w, ui::chain::cells_h);
            const auto cell_ink = filled ? theme::background : green;
            if (static_cast<int>(c) < l.bar) {
                g.setColour(cell_ink.withAlpha(theme::dim_alpha));
                g.fillRect(cr);
            } else if (static_cast<int>(c) == l.bar) {
                g.setColour(cell_ink);
                g.fillRect(cr);
            } else {
                theme::draw_frame(g, cr, cell_ink);
            }
        }
    }
}

void ChainStrip::pointer_down(const juce::MouseEvent& e)
{
    drag_from_ = offset_;
    down_x_ = e.x;
}

void ChainStrip::pointer_drag(const juce::MouseEvent& e)
{
    owner_.hand_scroll(drag_from_ - e.getDistanceFromDragStartX());
}

void ChainStrip::pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release)
{
    if (release != ui::PressGesture::Release::tap) {
        return;
    }
    if (const auto i = ui::chain_tile_at(tiles_, e.x + offset_)) {
        owner_.step_tapped(*i);
    }
}

void ChainStrip::mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails& wheel)
{
    // Either wheel scrolls along the strip: 4 bars a notch.
    wheel_ += std::abs(wheel.deltaX) > std::abs(wheel.deltaY) ? wheel.deltaX : wheel.deltaY;
    const float step = 0.25f;
    int moved = 0;
    while (std::abs(wheel_) >= step) {
        const int dir = wheel_ > 0.0f ? -1 : 1;
        wheel_ += static_cast<float>(dir) * step;
        moved += dir * 4 * ui::chain::bar_px;
    }
    if (moved != 0) {
        owner_.hand_scroll(offset_ + moved);
    }
}

// ---------------------------------------------------------------------------
// ChainValue

ChainValue::ChainValue(int px_per_step) : px_(px_per_step) {}

void ChainValue::set_text(const juce::String& text)
{
    if (text != text_) {
        text_ = text;
        repaint();
    }
}

void ChainValue::pointer_down(const juce::MouseEvent&)
{
    steps_ = 0;
    changed_ = false;
}

void ChainValue::pointer_drag(const juce::MouseEvent& e)
{
    if (!dragging_) {
        dragging_ = true;
        repaint();
    }
    const auto travel = static_cast<float>(e.getDistanceFromDragStartX() - e.getDistanceFromDragStartY());
    const int steps = ui::chain_drag_steps(travel, px_);
    if (steps != steps_) {
        steps_ = steps;
        if (on_drag) {
            on_drag(steps, !changed_);
        }
        changed_ = true;
    }
}

void ChainValue::pointer_up(const juce::MouseEvent&, ui::PressGesture::Release)
{
    if (dragging_) {
        dragging_ = false;
        repaint();
    }
}

void ChainValue::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    const auto r = getLocalBounds();
    draw_border(g, r, dragging_);
    g.setFont(theme::font(16.0f));
    text_cache::draw_fitted(g, text_, r.reduced(6, 2), juce::Justification::centred, 1, 0.7f, ink());
}

// ---------------------------------------------------------------------------
// ChainComponent

namespace {

const std::array<const char*, 11> edit_names{"move<", "move>", "scene", "len-", "len+", "default",
                                             "rep-",  "rep+",  "dup",   "prev", "next"};

juce::String utf8(const char* s)
{
    return juce::String::fromUTF8(s);
}

} // namespace

ChainComponent::ChainComponent(ui::ViewModel& model) : model_(model)
{
    setOpaque(true);
    setWantsKeyboardFocus(false);
    setMouseClickGrabsKeyboardFocus(false);
    for (std::size_t k = 0; k < parts_.size(); ++k) {
        parts_[k] = std::make_unique<ChainPart>(*this, static_cast<Kind>(k));
        parts_[k]->set_colour(theme::green);
        addChildComponent(*parts_[k]);
    }
    strip_ = std::make_unique<ChainStrip>(*this);
    strip_->set_colour(theme::green);
    addChildComponent(*strip_);

    // The edit strip and the picker (issue #147): made once and kept, so a
    // button is never destroyed inside its own callback.
    for (const char* name : edit_names) {
        auto b = std::make_unique<TapButton>(name);
        const std::string n = name;
        b->on_tap = [this, n] { edit_action(n); };
        addChildComponent(*b);
        buttons_.emplace_back(n, std::move(b));
    }
    edit_button("move<")->set_text(utf8("\xe2\x97\x80 MOVE"));
    edit_button("move>")->set_text(utf8("MOVE \xe2\x96\xb6"));
    edit_button("len-")->set_text("-");
    edit_button("len+")->set_text("+");
    edit_button("default")->set_text("DEFAULT");
    edit_button("rep-")->set_text("-");
    edit_button("rep+")->set_text("+");
    edit_button("dup")->set_text("DUP");
    edit_button("prev")->set_text(utf8("\xe2\x97\x80"));
    edit_button("next")->set_text(utf8("\xe2\x96\xb6"));
    len_ = std::make_unique<ChainValue>(ui::chain::drag_bar_px);
    len_->on_drag = [this](int steps, bool first) { value_dragged(true, steps, first); };
    rep_ = std::make_unique<ChainValue>(ui::chain::drag_repeat_px);
    rep_->on_drag = [this](int steps, bool first) { value_dragged(false, steps, first); };
    addChildComponent(*len_);
    addChildComponent(*rep_);
    delete_.set_colour(theme::green);
    delete_.on_delete = [this] {
        const auto sel = selected();
        if (!sel) {
            return;
        }
        const auto number = ui::chain_step_number(*sel);
        if (model_.delete_chain_step(*sel)) {
            touched_chain();
            message("DELETED STEP " + str(number) + utf8(" \xc2\xb7 ") + shortcut_label("Z") + " UNDOES");
        }
        refresh(true);
    };
    addChildComponent(delete_);
}

ChainComponent::~ChainComponent() = default;

TapButton* ChainComponent::edit_button(const std::string& name) noexcept
{
    for (auto& [n, b] : buttons_) {
        if (n == name) {
            return b.get();
        }
    }
    return nullptr;
}

TapButton* ChainComponent::picker_tile(std::size_t i) noexcept
{
    return i < picker_.tiles.size() && i < picks_.size() ? picks_[i].get() : nullptr;
}

void ChainComponent::set_height(ui::BottomHeight height)
{
    if (height != height_) {
        height_ = height;
        apply_layout();
    }
}

void ChainComponent::resized()
{
    apply_layout();
}

void ChainComponent::place(juce::Component& c, const ui::Rect& r)
{
    c.setVisible(!r.empty());
    c.setBounds(r.x, r.y, r.w, r.h);
}

void ChainComponent::apply_layout()
{
    laid_held_ = head_.held;
    laid_learn_ = learning();
    // MIDI learn: laid out as if HELD, so RESUME shows to be learned (issue #149).
    layout_ = ui::layout_chain(getWidth(), height_, laid_held_ || laid_learn_);
    const auto& L = layout_.line;
    place(part(Kind::play), L.play);
    place(part(Kind::now), L.now);
    place(part(Kind::map), L.map);
    place(part(Kind::time), L.time);
    place(part(Kind::loop), L.loop);
    place(part(Kind::resume), L.resume);
    place(part(Kind::height), L.height);
    place(part(Kind::step), L.step);
    place(part(Kind::export_), L.export_); // issue #160
    place(*strip_, layout_.strip);
    layout_edit();
    hits_ = laid_learn_ ? ui::chain_learn_hits(layout_, editing()) : std::vector<ui::ChainLearnHit>{};
    apply_learn_mode();
    refresh(true);
}

void ChainComponent::layout_edit()
{
    const bool on = editing();
    picker_scenes_ = model_.scenes().scenes.size();
    edit_ = on ? ui::layout_chain_edit(getWidth()) : ui::ChainEditLayout{};
    picker_ = on ? ui::layout_chain_picker(getWidth(), picker_scenes_, picker_page_) : ui::ChainPickerLayout{};
    picker_page_ = picker_.page;
    const auto at = [](const ui::Rect& r) { return juce::Rectangle<int>(r.x, r.y, r.w, r.h); };
    edit_button("move<")->setBounds(at(edit_.move_left));
    edit_button("move>")->setBounds(at(edit_.move_right));
    edit_button("scene")->setBounds(at(edit_.scene));
    edit_button("len-")->setBounds(at(edit_.len_minus));
    edit_button("len+")->setBounds(at(edit_.len_plus));
    edit_button("default")->setBounds(at(edit_.len_default));
    edit_button("rep-")->setBounds(at(edit_.rep_minus));
    edit_button("rep+")->setBounds(at(edit_.rep_plus));
    edit_button("dup")->setBounds(at(edit_.dup));
    edit_button("prev")->setBounds(at(picker_.prev));
    edit_button("next")->setBounds(at(picker_.next));
    len_->setBounds(at(edit_.len));
    rep_->setBounds(at(edit_.rep));
    delete_.setBounds(at(edit_.del));
    part(Kind::hint).setBounds(at(edit_.hint));
    part(Kind::info).setBounds(at(edit_.info));
    part(Kind::pick_label).setBounds(at(picker_.label));
    while (picks_.size() < picker_.tiles.size()) {
        auto b = std::make_unique<TapButton>("");
        const auto i = picks_.size();
        b->set_colour(theme::green);
        b->on_tap = [this, i] { picked(i); };
        addChildComponent(*b);
        picks_.push_back(std::move(b));
    }
    for (std::size_t i = 0; i < picks_.size(); ++i) {
        picks_[i]->setBounds(i < picker_.tiles.size() ? at(picker_.tiles[i]) : juce::Rectangle<int>());
    }
}

void ChainComponent::show_demo(const ui::ChainDemo& demo)
{
    if (demo.scroll >= 0) {
        hand_scroll(demo.scroll);
    }
    if (demo.select >= 0) {
        selection_.select(chain(), static_cast<std::size_t>(demo.select));
        refresh(true);
    }
}

void ChainComponent::select_step(std::optional<std::size_t> index)
{
    selection_.select(chain(), index);
    if (const auto i = selection_.index(chain())) {
        reveal(*i);
    }
    refresh(true);
}

void ChainComponent::set_opened()
{
    selection_.clear();
    picker_mode_ = ui::ChainPickerMode::add;
    picker_page_ = 0;
    delete_.reset();
    layout_edit();
    refresh(true);
}

bool ChainComponent::undo(bool redo)
{
    const auto r = redo ? model_.redo_chain() : model_.undo_chain();
    message(r ? utf8(redo ? "REDO \xc2\xb7 SONG CHAIN" : "UNDO \xc2\xb7 SONG CHAIN")
              : juce::String(redo ? "NOTHING TO REDO IN THE CHAIN" : "NOTHING TO UNDO IN THE CHAIN"));
    refresh(true);
    return static_cast<bool>(r);
}

void ChainComponent::tick(std::uint32_t, double)
{
    const auto lk = learn_key();
    if (lk != learn_key_) {
        // Learn on or off, the target or the mapping moved: the line again
        // (RESUME, the split parts) and the tags.
        learn_key_ = lk;
        apply_layout();
        repaint();
        return;
    }
    refresh(false);
}

// ---------------------------------------------------------------------------
// MIDI learn (issue #149)

void ChainComponent::set_mapping(const engine::Mapping* mapping)
{
    mapping_ = mapping;
    learn_key_.clear(); // the tags again on the next tick
}

juce::String ChainComponent::learn_key() const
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

juce::String ChainComponent::learn_tag(ui::ChainAction action) const
{
    if (mapping_ != nullptr) {
        if (const auto tag = ui::learned_tag(*mapping_, ui::chain_action_name(action))) {
            return str(*tag);
        }
    }
    return {};
}

void ChainComponent::apply_learn_mode()
{
    // In learn the parts stop acting: the taps come here and pick a target.
    for (auto* c : getChildren()) {
        c->setInterceptsMouseClicks(!laid_learn_, !laid_learn_);
    }
}

void ChainComponent::mouseDown(const juce::MouseEvent& e)
{
    if (!learning() || e.mods.isPopupMenu()) {
        return;
    }
    for (const auto& h : hits_) {
        if (juce::Rectangle<int>(h.rect.x, h.rect.y, h.rect.w, h.rect.h).contains(e.getPosition())) {
            learn_->select(ui::chain_action_name(h.action));
            learn_key_.clear(); // the target frame moves
            repaint();
            return;
        }
    }
}

void ChainComponent::paintOverChildren(juce::Graphics& g)
{
    if (!laid_learn_ || learn_ == nullptr) {
        return;
    }
    for (const auto& h : hits_) {
        const juce::Rectangle<int> r(h.rect.x, h.rect.y, h.rect.w, h.rect.h);
        if (!g.clipRegionIntersects(r)) {
            continue; // a part's repaint (the map's playhead) draws only its own
        }
        const auto name = ui::chain_action_name(h.action);
        if (learn_->marked() == name) {
            g.setColour(theme::lavender);
            g.drawRect(r, 3);
        }
        // The tag at the part's bottom right (as the other parts', 0052, 0070).
        const auto tag = learn_tag(h.action);
        const juce::String label = tag.isNotEmpty() ? tag : juce::String("+ LEARN");
        const int w = std::min(r.getWidth() - 4, 7 * label.length() + 6);
        const juce::Rectangle<int> box(r.getRight() - w - 2, r.getBottom() - 15, w, 13);
        if (tag.isEmpty()) {
            theme::unlearned_tag(g, box, label); // one cached picture (issue #150)
            continue;
        }
        g.setFont(theme::font(10.0f));
        g.setColour(theme::lavender);
        g.fillRect(box);
        text_cache::draw(g, label, box, juce::Justification::centred, false, theme::background);
    }
}

void ChainComponent::set_export_look(bool open, bool running, float fill)
{
    if (open == export_open_ && running == export_running_ && fill == export_fill_) {
        return;
    }
    export_open_ = open;
    export_running_ = running;
    export_fill_ = running ? std::clamp(fill, 0.0f, 1.0f) : 0.0f;
    juce::String k;
    k << (export_open_ ? 1 : 0) << (export_running_ ? 1 : 0) << "|"
      << static_cast<int>(export_fill_ * static_cast<float>(layout_.line.export_.w));
    part(Kind::export_).set_look(k);
}

void ChainComponent::perform(ui::ChainAction action, bool pressed)
{
    const auto r = ui::perform_chain_action(model_, action, pressed, selected());
    if (r == ui::ChainPerformed::app) { // EXPORT, RENDER (issue #160)
        if (on_app_action) {
            on_app_action(action);
        }
        return;
    }
    if (r == ui::ChainPerformed::no_selection) {
        message("NO STEP SELECTED", ui::MessageKind::failure);
    } else if (r == ui::ChainPerformed::done && action == ui::ChainAction::play && !head_.playing && isShowing()) {
        ask_height(ui::ChainHeightCause::play_chain); // ▶ CHAIN folds it to 64, as the tap (0074)
    }
    if (r == ui::ChainPerformed::done && isShowing()) {
        refresh(true);
    }
}

void ChainComponent::refresh(bool force)
{
    const auto& c = chain();
    const auto& p = position();
    const auto& tr = model_.state().transport;
    const double tempo = model_.set_tempo_bpm(); // the chain's times start at it (issue #339)
    // The looks are made from the chain, the position, the scenes (names)
    // and the tempo; nothing else moves them.
    const bool moved = std::memcmp(&p, &last_position_, sizeof p) != 0;
    if (!force && !moved && c.version == last_version_ && tempo == last_tempo_ &&
        tr.beats_per_bar == last_bpb_ && scenes_generation_ == model_.scenes().generation) {
        return;
    }
    last_position_ = p;
    last_version_ = c.version;
    last_tempo_ = tempo;
    last_bpb_ = tr.beats_per_bar;
    scenes_generation_ = model_.scenes().generation;
    selection_.follow(c); // the selected step by its id (issue #147)

    head_ = ui::chain_head_look(c, p);
    if (head_.held != laid_held_) {
        apply_layout(); // RESUME comes or goes: the line is laid out again
        return;
    }
    if (editing() && model_.scenes().scenes.size() != picker_scenes_) {
        layout_edit(); // the picker's scenes
    }
    const auto& scenes = model_.scenes();
    spans_ = ui::chain_spans(c, p);
    now_next_ = ui::chain_now_next(c, scenes, p);
    const auto total = ui::chain_total_bars(spans_, p);
    const auto elapsed = ui::chain_elapsed_bars(p);
    const auto timeline = model_.chain_timeline();
    time_ = ui::chain_time_text(elapsed, total, timeline, tr.beats_per_bar);
    time_next_ = p.is_playing() && !p.is_held() && elapsed < total
                     ? ui::chain_time_text(elapsed + 1u, total, timeline, tr.beats_per_bar)
                     : ui::ChainTimeText{};
    const auto playing = ui::chain_playing_index(c, p);
    const auto cued = ui::chain_cued_index(c, p);
    const auto sel = selection_.index(c);

    // The line.
    {
        juce::String k;
        k << (head_.playing ? 1 : 0) << (head_.empty ? 1 : 0);
        part(Kind::play).set_look(k);
    }
    {
        juce::String k;
        k << str(now_next_.now) << "|" << str(now_next_.next) << "|" << static_cast<int>(now_next_.glyph)
          << (now_next_.held ? 1 : 0) << (now_next_.empty ? 1 : 0) << static_cast<int>(height_);
        part(Kind::now).set_look(k);
    }
    {
        const auto& m = layout_.line.map;
        map_ = ui::layout_chain_map(spans_, std::max(0, m.w - 8));
        playhead_ = ui::chain_map_playhead(elapsed, total, std::max(0, m.w - 8));
        juce::String k;
        k << m.w << "|" << playhead_ << "|" << (playing ? static_cast<int>(*playing) : -1) << "|"
          << (cued ? static_cast<int>(*cued) : -1) << "|" << (head_.held ? 1 : 0) << "|";
        for (const auto& b : map_) {
            k << b.x << "," << b.w << ";";
        }
        part(Kind::map).set_look(k);
    }
    part(Kind::time).set_look(str(time_.bars) + "|" + str(time_.clock));
    part(Kind::loop).set_look(juce::String(head_.loop ? 1 : 0));
    part(Kind::resume).set_look(juce::String(head_.held ? 1 : 0));
    part(Kind::height).set_look(juce::String(static_cast<int>(height_)));
    {
        // EXPORT (issue #160): open, and the progress in whole pixels.
        juce::String k;
        k << (export_open_ ? 1 : 0) << (export_running_ ? 1 : 0) << "|"
          << static_cast<int>(export_fill_ * static_cast<float>(layout_.line.export_.w));
        part(Kind::export_).set_look(k);
    }
    {
        // + STEP (64, 220), ▶ FROM SEL (400; unavailable without a selection).
        juce::String k;
        k << (editing() ? 1 : 0) << (sel ? 1 : 0);
        auto& s = part(Kind::step);
        s.set_look(k);
        s.set_unavailable(editing() && !sel ? "NO STEP" : "");
    }

    // The tiles (220, 400).
    if (layout_.strip.empty()) {
        refresh_edit();
        return;
    }
    tiles_ = ui::layout_chain_tiles(spans_);
    const int content = ui::chain_content_width(tiles_);
    const int viewport = layout_.strip.w;
    if (playing && follow_.update(p)) {
        const auto& tile = tiles_[*playing];
        const auto& l = ui::chain_tile_look(c, scenes, p, *playing);
        std::optional<ui::ChainSpan> focus;
        if (l.cells > 0 && l.bar >= 0) {
            focus = ui::chain_bar_cell(ui::ChainSpan{tile.x + 4, tile.w - 6}, l.cells, static_cast<std::uint32_t>(l.bar));
        }
        offset_ = ui::follow_chain_scroll(offset_, tile, focus, content, viewport);
    }
    if (reveal_ && *reveal_ < tiles_.size()) {
        // A step just selected (+ CHAIN, the picker, DUP, the map at 400): in
        // view, and the following holds until the next step.
        offset_ = ui::follow_chain_scroll(offset_, tiles_[*reveal_], std::nullopt, content, viewport);
        follow_.hand_scrolled();
    }
    reveal_.reset();
    offset_ = ui::clamp_chain_scroll(offset_, content, viewport);
    std::vector<ui::ChainTileLook> looks;
    looks.reserve(c.steps.size());
    for (std::size_t i = 0; i < c.steps.size(); ++i) {
        looks.push_back(ui::chain_tile_look(c, scenes, p, i));
        looks.back().selected = editing() && sel && *sel == i;
    }
    strip_->set(tiles_, std::move(looks), offset_, c.empty());
    refresh_edit();
}

void ChainComponent::refresh_edit()
{
    const bool on = editing();
    const auto sel = on ? selection_.index(chain()) : std::nullopt;
    if (!sel && picker_mode_ == ui::ChainPickerMode::scene) {
        picker_mode_ = ui::ChainPickerMode::add;
    }
    if (on) {
        edit_look_ = ui::chain_edit_look(chain(), model_.scenes(), sel);
    }
    const bool shown = on && edit_look_.shown;
    for (auto& [name, b] : buttons_) {
        const bool page = name == "prev" || name == "next";
        b->setVisible(on && (page ? !b->getBounds().isEmpty() : shown));
    }
    len_->setVisible(shown);
    rep_->setVisible(shown);
    delete_.setVisible(shown);
    part(Kind::hint).setVisible(on && !shown);
    part(Kind::info).setVisible(shown && !edit_.info.empty());
    part(Kind::pick_label).setVisible(on);
    const auto& scenes = model_.scenes();
    for (std::size_t i = 0; i < picks_.size(); ++i) {
        picks_[i]->setVisible(on && i < picker_.tiles.size());
    }
    if (!on) {
        delete_.reset();
        return;
    }
    part(Kind::hint).set_look(str(edit_look_.hint));
    part(Kind::info).set_look(str(edit_look_.info));
    {
        const auto label = ui::chain_picker_label(picker_mode_, sel);
        part(Kind::pick_label).set_look(str(label.top) + "|" + str(label.bottom) + "|" +
                                        juce::String(static_cast<int>(picker_mode_)));
    }
    if (shown) {
        const auto& l = edit_look_;
        edit_button("scene")->set_text(str(l.scene));
        edit_button("scene")->set_selected(picker_mode_ == ui::ChainPickerMode::scene);
        len_->set_text(str(l.len));
        rep_->set_text(str(l.rep));
        edit_button("default")->set_selected(l.len_default);
        edit_button("move<")->set_unavailable(l.first ? "FIRST" : "");
        edit_button("move>")->set_unavailable(l.last ? "LAST" : "");
        edit_button("len-")->set_unavailable(l.len_min ? "MIN" : "");
        edit_button("len+")->set_unavailable(l.len_max ? "MAX" : "");
        edit_button("rep-")->set_unavailable(l.rep_min ? "MIN" : "");
        edit_button("rep+")->set_unavailable(l.rep_max ? "MAX" : "");
        edit_button("dup")->set_unavailable(l.full ? "FULL" : "");
    }
    edit_button("prev")->set_unavailable(picker_.page == 0 ? "FIRST" : "");
    edit_button("next")->set_unavailable(picker_.page + 1 >= picker_.pages ? "LAST" : "");
    const engine::SceneId current = sel && *sel < chain().steps.size() ? chain().steps[*sel].step.scene : engine::no_scene;
    for (std::size_t i = 0; i < picker_.tiles.size() && i < picks_.size(); ++i) {
        const auto at = picker_.first + i;
        if (at >= scenes.scenes.size()) {
            continue;
        }
        const auto& s = scenes.scenes[at];
        picks_[i]->set_text(str(ui::scene_number(at) + " " + (s.contents.name.empty() ? std::string("SCENE") : s.contents.name)));
        picks_[i]->set_selected(picker_mode_ == ui::ChainPickerMode::scene && s.id == current);
    }
    // A new selection: the delete disarms.
    if (selection_.id() != edit_selected_) {
        edit_selected_ = selection_.id();
        delete_.reset();
    }
}

void ChainComponent::message(const juce::String& text, ui::MessageKind kind)
{
    if (post_message) {
        post_message(text, kind);
    }
}

void ChainComponent::touched_chain() noexcept
{
    if (undo_focus_ != nullptr) {
        undo_focus_->touched(ui::UndoSide::chain);
    }
}

void ChainComponent::ask_height(ui::ChainHeightCause cause)
{
    if (on_set_height) {
        on_set_height(ui::chain_height_after(cause, height_));
    }
}

void ChainComponent::reveal(std::size_t index)
{
    reveal_ = index;
}

void ChainComponent::hand_scroll(int offset)
{
    follow_.hand_scrolled();
    offset_ = ui::clamp_chain_scroll(offset, ui::chain_content_width(tiles_), layout_.strip.w);
    refresh(true);
}

void ChainComponent::step_tapped(std::size_t index)
{
    // At 400 a tap selects the step (or deselects the selected one, issue
    // #147).
    if (editing()) {
        selection_.tap(chain(), index);
        touched_chain();
        refresh(true);
        return;
    }
    // While the chain plays: on the next bar line. Stopped: the chain plays
    // from that step (0074: "it plays from that step at the next bar").
    if (position().is_playing()) {
        (void)model_.chain_jump(index);
    } else {
        (void)model_.play_chain(index);
    }
}

void ChainComponent::step_long_pressed(std::size_t index)
{
    // A long press: the step selected, the chain grown to 400 (0074).
    selection_.select(chain(), index);
    touched_chain();
    if (!editing()) {
        ask_height(ui::ChainHeightCause::long_press);
    }
    refresh(true);
}

void ChainComponent::edit_action(const std::string& name)
{
    if (name == "prev" || name == "next") {
        if (name == "prev" && picker_page_ > 0) {
            --picker_page_;
        } else if (name == "next" && picker_page_ + 1 < picker_.pages) {
            ++picker_page_;
        }
        layout_edit();
        refresh(true);
        return;
    }
    const auto sel = selected();
    if (!sel || *sel >= chain().steps.size()) {
        return;
    }
    const auto i = *sel;
    const auto row = chain().steps[i];
    engine::ChainEditResult r{engine::ChainEditStatus::unchanged, i, 0};
    if (name == "move<" && i > 0) {
        r = model_.move_chain_step(i, i - 1);
    } else if (name == "move>") {
        r = model_.move_chain_step(i, i + 1);
    } else if (name == "scene") {
        picker_mode_ = picker_mode_ == ui::ChainPickerMode::scene ? ui::ChainPickerMode::add : ui::ChainPickerMode::scene;
    } else if (name == "len-" || name == "len+") {
        r = model_.set_chain_step_length(i, ui::chain_length_after(row, name == "len-" ? -1 : 1));
    } else if (name == "default") {
        r = model_.set_chain_step_length(i, engine::ChainStep::default_length);
    } else if (name == "rep-" || name == "rep+") {
        r = model_.set_chain_step_repeat(i, ui::chain_repeat_after(row, name == "rep-" ? -1 : 1));
    } else if (name == "dup") {
        r = model_.duplicate_chain_step(i);
        if (r) {
            selection_.select(chain(), r.index);
            reveal(r.index);
        }
    }
    if (r.status == engine::ChainEditStatus::full) {
        message(utf8("THE CHAIN IS FULL \xc2\xb7 256 STEPS"), ui::MessageKind::failure);
    }
    if (r) {
        touched_chain();
        if (name == "move<" || name == "move>") {
            reveal(r.index);
        }
    }
    refresh(true);
}

void ChainComponent::value_dragged(bool length, int steps, bool first)
{
    const auto sel = selected();
    if (!sel || *sel >= chain().steps.size()) {
        return;
    }
    const auto& row = chain().steps[*sel];
    if (first) {
        drag_base_ = length ? ui::chain_length_after(row, 0) : row.step.repeat;
        drag_done_ = false;
    }
    const long long lo = length ? 1 : engine::ChainStep::repeat_min;
    const long long hi = length ? engine::ChainStep::max_length : engine::ChainStep::repeat_max;
    const auto value = static_cast<std::uint32_t>(std::clamp<long long>(static_cast<long long>(drag_base_) + steps, lo, hi));
    // The drag's first change is an undo step, the rest fold into it.
    const auto r = length ? model_.set_chain_step_length(*sel, value, drag_done_)
                          : model_.set_chain_step_repeat(*sel, value, drag_done_);
    if (r) {
        drag_done_ = true;
        touched_chain();
    }
    refresh(true);
}

void ChainComponent::picked(std::size_t tile)
{
    const auto& scenes = model_.scenes();
    const auto at = picker_.first + tile;
    if (at >= scenes.scenes.size()) {
        return;
    }
    const auto id = scenes.scenes[at].id;
    const auto sel = selected();
    engine::ChainEditResult r;
    if (picker_mode_ == ui::ChainPickerMode::scene && sel) {
        r = model_.set_chain_step_scene(*sel, id);
        picker_mode_ = ui::ChainPickerMode::add;
    } else {
        const auto where = ui::chain_insert_at(chain(), sel);
        r = where >= chain().steps.size() ? model_.append_chain_step(id) : model_.insert_chain_step(where, id);
        if (r) {
            selection_.select(chain(), r.index);
            reveal(r.index);
        } else if (r.status == engine::ChainEditStatus::full) {
            message(utf8("THE CHAIN IS FULL \xc2\xb7 256 STEPS"), ui::MessageKind::failure);
        }
    }
    if (r) {
        touched_chain();
    }
    refresh(true);
}

void ChainComponent::part_tapped(const ChainPart& part, juce::Point<int> at)
{
    switch (part.kind()) {
    case Kind::play:
        if (head_.playing) {
            (void)model_.stop(); // ■: the transport's STOP stops the chain
        } else if (!head_.empty) {
            (void)model_.play_chain(0);
            ask_height(ui::ChainHeightCause::play_chain); // ▶ CHAIN folds it to 64 (0074)
        }
        break;
    case Kind::map:
        if (const auto i = ui::chain_map_step_at(map_, at.x - 4)) {
            if (editing()) { // 400: selects it, and shows its tile
                selection_.select(chain(), *i);
                reveal(*i);
                touched_chain();
            } else {
                step_tapped(*i);
            }
        }
        break;
    case Kind::step:
        if (!editing()) {
            ask_height(ui::ChainHeightCause::add_step); // + STEP
        } else if (const auto sel = selected()) {
            (void)model_.play_chain(*sel); // ▶ FROM SEL
        }
        break;
    case Kind::export_:
        if (on_export) {
            on_export(); // the frame opens or closes the panel (issue #160)
        }
        break;
    case Kind::loop: (void)model_.set_chain_loop(!head_.loop); break;
    case Kind::resume: (void)model_.chain_resume(); break;
    case Kind::height:
        if (on_height) {
            on_height();
        }
        break;
    case Kind::now:
    case Kind::time:
    case Kind::hint:
    case Kind::info:
    case Kind::pick_label: break;
    }
    refresh(true);
}

void ChainComponent::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
}

void ChainComponent::paint_part(juce::Graphics& g, const ChainPart& part) const
{
    const auto r = part.getLocalBounds();
    g.fillAll(theme::background);
    const auto green = theme::green;
    if (laid_learn_ && (part.kind() == Kind::play || part.kind() == Kind::now)) {
        // MIDI learn (issue #149): two targets in the part, ▶ / ■ and
        // ◀ PREV / NEXT ▶; their tags are drawn over them.
        const bool play = part.kind() == Kind::play;
        auto left = r.withWidth(r.getWidth() / 2);
        auto right = r.withTrimmedLeft(left.getWidth());
        theme::draw_frame(g, left, green);
        theme::draw_frame(g, right, green);
        const float cy = static_cast<float>(r.getCentreY()) - 8.0f - 6.0f;
        if (play) {
            play_triangle(g, juce::Rectangle<float>(static_cast<float>(left.getCentreX()) - 8.0f, cy, 16.0f, 16.0f),
                          green);
            g.setColour(green);
            g.fillRect(juce::Rectangle<float>(static_cast<float>(right.getCentreX()) - 7.0f, cy + 1.0f, 14.0f, 14.0f));
        } else {
            text(g, utf8("\xe2\x97\x80 PREV"), left.reduced(6, 2).withTrimmedBottom(14), green, 15.0f,
                 juce::Justification::centred);
            text(g, utf8("NEXT \xe2\x96\xb6"), right.reduced(6, 2).withTrimmedBottom(14), green, 15.0f,
                 juce::Justification::centred);
        }
        return;
    }
    switch (part.kind()) {
    case Kind::play: {
        // ▶ CHAIN, ■ CHAIN while it plays (filled); greyed for the empty chain.
        const auto ink = head_.empty ? theme::dim(green) : green;
        if (head_.playing) {
            g.setColour(green);
            g.fillRect(r);
        } else if (head_.empty) {
            g.setColour(ink);
            theme::dashed_frame(g, r.toFloat(), 2.0f, 3.0f);
        } else {
            theme::draw_frame(g, r, green);
        }
        const auto fg = head_.playing ? theme::background : ink;
        const juce::Rectangle<float> glyph(12.0f, static_cast<float>(r.getCentreY()) - 8.0f, 16.0f, 16.0f);
        if (head_.playing) {
            g.setColour(fg);
            g.fillRect(glyph.reduced(1.0f));
        } else {
            play_triangle(g, glyph, fg);
        }
        text(g, "CHAIN", r.withTrimmedLeft(36), fg, 18.0f);
        break;
    }
    case Kind::now: {
        auto a = r.reduced(6, 2);
        if (now_next_.empty) {
            const auto hint = height_ == ui::BottomHeight::folded ? juce::String(ui::chain::empty_hint)
                                                                   : juce::String::fromUTF8("SONG CHAIN \xc2\xb7 NO STEPS");
            text(g, hint, a, height_ == ui::BottomHeight::folded ? green : theme::dim(green),
                 16.0f);
            break;
        }
        text(g, str(now_next_.now), a.removeFromTop(a.getHeight() / 2), now_next_.held ? theme::lavender : green, 16.0f);
        const auto next = str(now_next_.next);
        const auto ink = theme::dim(green).brighter(0.6f);
        if (now_next_.glyph == ui::ChainNextGlyph::loop) {
            const float w = std::min(text_cache::width(theme::font(14.0f), next), static_cast<float>(a.getWidth() - 20));
            text(g, next, a.withWidth(static_cast<int>(w) + 2), ink, 14.0f);
            loop_glyph(g, juce::Rectangle<float>(static_cast<float>(a.getX()) + w + 6.0f,
                                                 static_cast<float>(a.getCentreY()) - 7.0f, 14.0f, 14.0f),
                       ink);
        } else {
            text(g, next, a, ink, 14.0f);
        }
        break;
    }
    case Kind::map: {
        // Every step as a block in proportion, the playing one solid, the
        // cued one framed in lavender, the playhead a lavender line.
        const auto a = r.reduced(4, 0);
        const int y = a.getY() + 10;
        const int h = a.getHeight() - 20;
        const auto playing = ui::chain_playing_index(chain(), position());
        const auto cued = ui::chain_cued_index(chain(), position());
        g.setColour(theme::dim(green));
        for (std::size_t i = 0; i < map_.size(); ++i) {
            const auto& b = map_[i];
            const juce::Rectangle<int> br(a.getX() + b.x, y, b.w, h);
            if (playing && *playing == i) {
                g.setColour(green);
                g.fillRect(br.expanded(0, 4));
                g.setColour(theme::dim(green));
            } else if (cued && *cued == i) {
                g.setColour(theme::lavender);
                g.drawRect(br.expanded(0, 4), 2);
                g.setColour(theme::dim(green));
            } else {
                g.fillRect(br);
            }
        }
        if (!map_.empty()) {
            g.setColour(theme::lavender);
            g.fillRect(a.getX() + std::min(playhead_, a.getWidth() - 2), r.getY() + 2, 2, r.getHeight() - 4);
        }
        break;
    }
    case Kind::time: {
        auto a = r.reduced(6, 2);
        const auto ink = head_.empty ? theme::dim(green) : green;
        const auto top = a.removeFromTop(a.getHeight() / 2);
        text(g, str(time_.bars), top, ink, 14.0f, juce::Justification::centredRight);
        text(g, str(time_.clock), a, ink, 14.0f, juce::Justification::centredRight);
        prepare(g, str(time_next_.bars), top, ink, 14.0f, juce::Justification::centredRight);
        prepare(g, str(time_next_.clock), a, ink, 14.0f, juce::Justification::centredRight);
        break;
    }
    case Kind::loop: {
        if (head_.loop) {
            g.setColour(green);
            g.fillRect(r);
        } else {
            theme::draw_frame(g, r, green);
        }
        const auto fg = head_.loop ? theme::background : green;
        loop_glyph(g, juce::Rectangle<float>(10.0f, static_cast<float>(r.getCentreY()) - 8.0f, 16.0f, 16.0f), fg);
        text(g, "LOOP", r.withTrimmedLeft(32), fg, 16.0f);
        break;
    }
    case Kind::resume: {
        if (!head_.held) {
            // Shown only for MIDI learn (issue #149): framed, not HELD.
            theme::draw_frame(g, r, green);
            auto a = r.reduced(6, 2).withTrimmedBottom(12);
            play_triangle(g, juce::Rectangle<float>(static_cast<float>(a.getX()), static_cast<float>(a.getCentreY()) - 6.0f,
                                                    12.0f, 12.0f),
                          green);
            text(g, "RESUME", a.withTrimmedLeft(18), green, 16.0f);
            break;
        }
        // HELD clearly marked: lavender, inverted, over RESUME.
        g.setColour(theme::lavender);
        g.fillRect(r);
        auto a = r.reduced(6, 2);
        text(g, "HELD", a.removeFromTop(16), theme::background, 12.0f);
        play_triangle(g, juce::Rectangle<float>(static_cast<float>(a.getX()), static_cast<float>(a.getCentreY()) - 6.0f,
                                                12.0f, 12.0f),
                      theme::background);
        text(g, "RESUME", a.withTrimmedLeft(18), theme::background, 16.0f);
        break;
    }
    case Kind::height: {
        theme::draw_frame(g, r, green);
        auto a = r.reduced(4, 3);
        g.setFont(theme::font(10.0f));
        text_cache::draw(g, "HEIGHT", a.removeFromTop(13), juce::Justification::centred, false, green);
        g.setFont(theme::font(14.0f));
        text_cache::draw(g, juce::String(static_cast<int>(height_)), a, juce::Justification::centred, false, green);
        break;
    }
    case Kind::step: {
        // 64 / 220: + STEP (dashed, as + ADD); 400: ▶ FROM SEL.
        const bool from_sel = editing();
        const auto ink = part.unavailable() ? theme::dim(green) : green;
        g.setColour(ink);
        if (!from_sel || part.unavailable()) {
            theme::dashed_frame(g, r.toFloat().reduced(0.5f), 4.0f, 3.0f);
        } else {
            g.drawRect(r, 1);
        }
        if (from_sel) {
            play_triangle(g, juce::Rectangle<float>(10.0f, static_cast<float>(r.getCentreY()) - 7.0f, 14.0f, 14.0f),
                          ink);
            text(g, "FROM SEL", r.withTrimmedLeft(30), ink, 15.0f);
        } else {
            text(g, "+ STEP", r, ink, 16.0f, juce::Justification::centred);
        }
        break;
    }
    case Kind::export_: {
        // EXPORT (issue #160): filled while the panel is open; while an
        // export runs, its progress along the bottom.
        const auto fg = export_open_ ? theme::background : green;
        if (export_open_) {
            g.setColour(green);
            g.fillRect(r);
        } else {
            theme::draw_frame(g, r, green);
        }
        if (export_running_) {
            g.setColour(export_open_ ? theme::background : theme::lavender);
            g.fillRect(r.getX() + 3, r.getBottom() - 7,
                       static_cast<int>(export_fill_ * static_cast<float>(r.getWidth() - 6)), 4);
        }
        text(g, "EXPORT", r.withTrimmedBottom(export_running_ ? 6 : 0), fg, 16.0f, juce::Justification::centred);
        break;
    }
    case Kind::hint: text(g, str(edit_look_.hint), r.reduced(6, 2), theme::dim(green).brighter(0.6f), 16.0f); break;
    case Kind::info: text(g, str(edit_look_.info), r.reduced(10, 2), theme::lavender, 14.0f); break;
    case Kind::pick_label: {
        // "+ SCENE / AFTER 05", or (lavender) "SCENE OF / STEP 05".
        const auto label = ui::chain_picker_label(picker_mode_, selection_.index(chain()));
        const auto ink = picker_mode_ == ui::ChainPickerMode::scene ? theme::lavender : green;
        auto a = r.reduced(6, 2);
        text(g, str(label.top), a.removeFromTop(a.getHeight() / 2), ink, 16.0f);
        text(g, str(label.bottom), a, ink, 13.0f);
        break;
    }
    }
}

} // namespace pun::app
