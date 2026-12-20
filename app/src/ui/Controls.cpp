// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "Controls.h"

#include "LayerCache.h"
#include "TextCache.h"
#include "UiClock.h"
#include "Theme.h"

#include <algorithm>
#include <cmath>

namespace pun::app {

namespace {

double now_ms()
{
    return ui_clock::now_ms(); // long presses and the delete timeout (issue #166)
}

void no_focus(juce::Component& c)
{
    c.setWantsKeyboardFocus(false);
    c.setMouseClickGrabsKeyboardFocus(false);
}

// A frame of dashes (dashed: + ADD, a switched-off bracket) or dots
// (dotted: unavailable, a source lost).
void pattern_rect(juce::Graphics& g, juce::Rectangle<float> r, float on, float off, float thickness = 1.0f)
{
    theme::dashed_frame(g, r, on, off, thickness); // filled, not stroked (issue #96)
}

// Text in `ink`, and in the background colour where it crosses `fill`.
void split_text(juce::Graphics& g, const juce::String& text, juce::Rectangle<int> area, juce::Rectangle<int> fill,
                juce::Colour ink, juce::Justification just)
{
    {
        juce::Graphics::ScopedSaveState s(g);
        if (!fill.isEmpty()) {
            g.excludeClipRegion(fill);
        }
        text_cache::draw_fitted(g, text, area, just, 1, 0.7f, ink); // ADR 0110
    }
    if (!fill.isEmpty() && fill.intersects(area)) {
        juce::Graphics::ScopedSaveState s(g);
        g.reduceClipRegion(fill);
        text_cache::draw_fitted(g, text, area, just, 1, 0.7f, theme::background);
    }
}

// The brackets' lines are along the axes (issue #126): whole-pixel filled
// rectangles, `thickness` px across, centred on the line (0117: rectangles,
// not path strokes, so many brackets stay cheap).
juce::Rectangle<int> line_rect(const ui::ModLineF& l, int thickness)
{
    const int half = thickness / 2;
    if (std::abs(l.a.x - l.b.x) < 0.5f) { // vertical
        const int y0 = juce::roundToInt(std::min(l.a.y, l.b.y));
        const int y1 = juce::roundToInt(std::max(l.a.y, l.b.y));
        return {juce::roundToInt(l.a.x) - half, y0, thickness, std::max(1, y1 - y0)};
    }
    const int x0 = juce::roundToInt(std::min(l.a.x, l.b.x));
    const int x1 = juce::roundToInt(std::max(l.a.x, l.b.x));
    return {x0, juce::roundToInt(l.a.y) - half, std::max(1, x1 - x0), thickness};
}

// Dashes along the long side of `r`.
void dashes(juce::Graphics& g, juce::Rectangle<int> r, int on, int off)
{
    if (r.getHeight() > r.getWidth()) {
        for (int y = r.getY(); y < r.getBottom(); y += on + off) {
            g.fillRect(r.getX(), y, r.getWidth(), std::min(on, r.getBottom() - y));
        }
    } else {
        for (int x = r.getX(); x < r.getRight(); x += on + off) {
            g.fillRect(x, r.getY(), std::min(on, r.getRight() - x), r.getHeight());
        }
    }
}


// ▲ / ▼ and a word (MAX, MIN), drawn: fonts may lack the triangles.
void limit_mark(juce::Graphics& g, juce::Point<float> at, bool up, bool word)
{
    static const juce::String max_word("MAX");
    static const juce::String min_word("MIN");
    juce::Path t;
    if (up) {
        t.addTriangle(at.x, at.y + 7.0f, at.x + 7.0f, at.y + 7.0f, at.x + 3.5f, at.y + 1.0f);
    } else {
        t.addTriangle(at.x, at.y + 1.0f, at.x + 7.0f, at.y + 1.0f, at.x + 3.5f, at.y + 7.0f);
    }
    g.setColour(theme::lavender);
    g.fillPath(t);
    if (!word) {
        return;
    }
    g.setFont(theme::font(11.0f));
    text_cache::draw(g, up ? max_word : min_word,
                     juce::Rectangle<float>(at.x + 9.0f, at.y - 1.0f, 30.0f, 10.0f).toNearestInt(),
                     juce::Justification::centredLeft, false, theme::lavender);
}

} // namespace

// ---------------------------------------------------------------------------
// Control

struct Control::LongPressTimer final : juce::Timer {
    std::function<void()> callback;
    void timerCallback() override { callback(); }
};

Control::Control() : timer_(std::make_unique<LongPressTimer>()), colour_(theme::green)
{
    no_focus(*this);
    setOpaque(true);
    layer_cache::attach(*this); // issue #204: drawn from its last paint while it stays the same
    timer_->callback = [this] {
        if (gesture_.update(now_ms())) {
            timer_->stopTimer();
            if (on_edit) {
                on_edit();
            }
            repaint();
        } else if (!gesture_.pressed()) {
            timer_->stopTimer();
        }
    };
}

Control::~Control() = default;

void Control::set_colour(juce::Colour colour)
{
    if (colour != colour_) {
        colour_ = colour;
        repaint();
    }
}

void Control::set_dim(bool dim)
{
    if (dim != dim_) {
        dim_ = dim;
        repaint();
    }
}

void Control::set_unavailable(const juce::String& reason)
{
    if (reason != reason_) {
        reason_ = reason;
        repaint();
    }
}

void Control::set_label(const juce::String& label)
{
    if (label != label_) {
        label_ = label;
        repaint();
    }
}

juce::Colour Control::ink() const noexcept
{
    return dim_ || unavailable() ? theme::dim(colour_) : colour_;
}

void Control::set_caption(const juce::String& caption)
{
    if (caption != caption_) {
        caption_ = caption;
        repaint();
    }
}

juce::Rectangle<int> Control::draw_caption(juce::Graphics& g, juce::Rectangle<int> target, juce::Colour colour) const
{
    // The approved mockup's (ADR 0491): 3 px in, the caption's 14 px line
    // at the top, the value's 20 px row 4 px over the bottom.
    const auto inner = target.reduced(3, 0);
    g.setFont(theme::font(14.0f));
    text_cache::draw_fitted(g, caption_, inner.withY(target.getY() + 3).withHeight(caption_h),
                            juce::Justification::centred, 1, 0.6f, colour);
    return inner.withY(target.getBottom() - 4 - caption_value_h).withHeight(caption_value_h);
}

juce::Rectangle<int> Control::draw_label(juce::Graphics& g, juce::Rectangle<int> area) const
{
    if (label_.isEmpty() || caption_.isNotEmpty()) {
        return area;
    }
    const auto row = area.removeFromTop(label_height);
    g.setFont(theme::font(14.0f));
    // Issue #444: a long label narrower (to 70 %), not cut (SHAPE's 52 px cells: "Direction").
    text_cache::draw_fitted(g, label_, row.withTrimmedRight(2), juce::Justification::centredLeft, 1, 0.7f, ink());
    return area;
}

void Control::draw_border(juce::Graphics& g, juce::Rectangle<int> r, bool thick) const
{
    g.setColour(ink());
    if (unavailable()) {
        pattern_rect(g, r.toFloat().reduced(0.5f), 1.5f, 2.5f);
    } else if (thick) {
        g.drawRect(r, 3);
    } else {
        g.drawRect(r, 1);
    }
}

void Control::mouseDown(const juce::MouseEvent& e)
{
    if (unavailable()) {
        return;
    }
    if (e.mods.isPopupMenu()) { // right-click
        gesture_.cancel();
        if (on_edit) {
            on_edit();
        }
        return;
    }
    gesture_.down(now_ms(), e.position.x, e.position.y);
    if (on_edit) {
        timer_->startTimerHz(60);
    }
    pointer_down(e);
}

void Control::mouseDrag(const juce::MouseEvent& e)
{
    if (!gesture_.pressed() || gesture_.state() == ui::PressGesture::State::long_pressed) {
        return;
    }
    if (gesture_.move(e.position.x, e.position.y)) {
        pointer_drag(e);
    }
}

void Control::mouseUp(const juce::MouseEvent& e)
{
    if (!gesture_.pressed()) {
        return;
    }
    const double now = now_ms();
    if (on_edit && gesture_.update(now)) {
        on_edit(); // the timer had not run yet
    }
    auto release = gesture_.up(now);
    timer_->stopTimer();
    if (release == ui::PressGesture::Release::long_press && !on_edit) {
        release = ui::PressGesture::Release::tap; // no long press here: a slow tap
    }
    pointer_up(e, release);
}

void Control::mouseDoubleClick(const juce::MouseEvent& e)
{
    if (!unavailable() && !e.mods.isPopupMenu()) {
        double_tap(e);
    }
}

// ---------------------------------------------------------------------------
// ValueControl

ValueControl::ValueControl(const juce::String& label, ui::ValueSpec spec, float value)
    : spec_(std::move(spec)), value_(ui::from_normal(spec_, ui::to_normal(spec_, value)))
{
    set_label(label);
}

void ValueControl::set_value(float value)
{
    const float v = ui::from_normal(spec_, ui::to_normal(spec_, value));
    if (v != value_) {
        value_ = v;
        repaint();
    }
}

void ValueControl::set_spec(ui::ValueSpec spec)
{
    spec_ = std::move(spec);
    value_ = ui::from_normal(spec_, ui::to_normal(spec_, value_));
    repaint();
}

void ValueControl::set_modulation(std::vector<ui::ModBracket> brackets, std::optional<float> modulated_normal)
{
    (void)set_mod_brackets(ui::make_mod_brackets(std::move(brackets), modulated_normal));
}

bool ModulatedControl::set_mod_brackets(ui::ModBrackets brackets)
{
    if (brackets == mod_) {
        return false;
    }
    // The tags' texts and widths only when they change (no string work per
    // paint).
    if (brackets.tag != mod_.tag || brackets.tag_short != mod_.tag_short) {
        const auto font = theme::font(11.0f);
        tag_ = juce::String(juce::CharPointer_UTF8(brackets.tag.c_str()));
        tag_short_ = juce::String(juce::CharPointer_UTF8(brackets.tag_short.c_str()));
        tag_w_ = tag_.isEmpty() ? 0.0f : text_cache::width(font, tag_);
        tag_short_w_ = tag_short_.isEmpty() ? 0.0f : text_cache::width(font, tag_short_);
    }
    mod_ = std::move(brackets);
    repaint();
    return true;
}

void ValueControl::set_learn(ui::LearnTag tag)
{
    learn_ = std::move(tag);
    repaint();
}

void ValueControl::set_force_dragging(bool on)
{
    if (on != force_dragging_) {
        force_dragging_ = on;
        repaint();
    }
}

void ValueControl::apply_normal(float normal)
{
    const float v = ui::from_normal(spec_, normal);
    if (v != value_) {
        value_ = v;
        repaint();
        if (on_change) {
            on_change(value_);
        }
    }
}

void ValueControl::pointer_drag(const juce::MouseEvent& e)
{
    const float position = drag_position(e);
    if (!drag_.active()) {
        drag_.begin(normal(), position); // from here: no jump by the slop
        repaint();
        return;
    }
    apply_normal(drag_.move(position, e.mods.isShiftDown()));
}

void ValueControl::pointer_up(const juce::MouseEvent&, ui::PressGesture::Release release)
{
    if (drag_.active()) {
        drag_.end();
        repaint();
    } else if (release == ui::PressGesture::Release::tap && on_tap) {
        on_tap();
    }
}

void ValueControl::double_tap(const juce::MouseEvent&)
{
    drag_.end();
    apply_normal(ui::to_normal(spec_, spec_.def));
    repaint();
}

juce::Colour ModulatedControl::value_ink() const noexcept
{
    if (modulated()) {
        return dim() || unavailable() ? theme::dim(theme::lavender) : theme::lavender;
    }
    return ink();
}

void ValueControl::set_format(std::function<juce::String(float)> format)
{
    format_ = std::move(format);
    repaint();
}

juce::String ValueControl::value_text() const
{
    const float v = mod_.length && !dragging() ? static_cast<float>(*mod_.length) : value_;
    if (format_) {
        return format_(v);
    }
    const auto text = ui::format_value(spec_, v);
    return juce::String(juce::CharPointer_UTF8(text.c_str()));
}

void ValueControl::draw_learn_tag(juce::Graphics& g, int right) const
{
    if (learn_.mode == ui::LearnMode::none) {
        return;
    }
    const juce::String text(juce::CharPointer_UTF8(learn_.text.c_str()));
    const auto font = theme::font(11.0f);
    const int w = std::min(right, juce::roundToInt(text_cache::width(font, text)) + 8);
    const juce::Rectangle<int> tag(right - w, 1, w, 14);
    g.setFont(font);
    if (learn_.mode == ui::LearnMode::pinned) {
        g.setColour(theme::lavender);
        g.fillRect(tag);
        g.setColour(theme::background);
    } else {
        g.setColour(theme::background);
        g.fillRect(tag);
        theme::draw_frame(g, tag, theme::lavender);
        g.setColour(theme::lavender);
    }
    g.drawText(text, tag, juce::Justification::centred, false);
}

void ModulatedControl::draw_brackets(juce::Graphics& g, juce::Rectangle<int> r, bool vertical) const
{
    if (mod_.empty()) {
        return;
    }
    // Issue #126: the geometry from ui::layout_mod_brackets; shapes first,
    // then the texts (through the text cache).
    const auto rf = r.toFloat();
    const auto geo = ui::layout_mod_brackets({rf.getX(), rf.getY(), rf.getWidth(), rf.getHeight()},
                                             vertical ? ui::ModBracketAxis::vertical : ui::ModBracketAxis::horizontal,
                                             mod_, tag_w_, tag_short_w_);
    // Two passes: every background edge, then the lavender (an end's edge
    // doesn't notch its line).
    for (const bool edge : {true, false}) {
        g.setColour(edge ? theme::background : theme::lavender);
        const auto draw = [&](const ui::ModLineF& l, bool dashed) {
            const auto lr = line_rect(l, 2);
            if (edge) {
                g.fillRect(lr.expanded(1));
            } else if (dashed) {
                dashes(g, lr, 3, 3);
            } else {
                g.fillRect(lr);
            }
        };
        for (std::size_t i = 0; i < geo.count; ++i) {
            const auto& b = geo.brackets[i];
            draw(b.line, b.dashed);
            for (const auto& [end, stub] : {std::pair{b.lo_end, b.lo_stub}, std::pair{b.hi_end, b.hi_stub}}) {
                if (!stub) {
                    draw(end, false);
                } else if (!edge) {
                    dashes(g, line_rect(end, 2), 2, 2); // dots to the edge
                }
            }
        }
        if (geo.value) {
            draw(*geo.value, false);
        }
    }
    // The tags naming the modulators, in a box at the start of the range.
    if (!geo.tag.empty()) {
        const juce::Rectangle<float> box(geo.tag.x, geo.tag.y, geo.tag.w, geo.tag.h);
        g.setColour(theme::background);
        g.fillRect(box);
        g.setFont(theme::font(11.0f));
        text_cache::draw(g, geo.tag_short ? tag_short_ : tag_, box.toNearestInt(), juce::Justification::centred, false,
                         theme::lavender);
    }
    for (const auto& [at, up] : {std::pair{geo.max_at, true}, std::pair{geo.min_at, false}}) {
        if (!at) {
            continue;
        }
        if (!vertical) {
            g.setColour(theme::background);
            g.fillRect(juce::Rectangle<float>(at->x - 2.0f, at->y - 1.0f, 42.0f, 11.0f));
        }
        limit_mark(g, {at->x, at->y}, up, geo.mark_words);
    }
}

// ---------------------------------------------------------------------------
// TileKnob

float TileKnob::drag_position(const juce::MouseEvent& e) const
{
    return -e.position.y;
}

void TileKnob::set_source(bool source)
{
    if (source != source_) {
        source_ = source;
        repaint();
    }
}

void TileKnob::set_note(const juce::String& note)
{
    if (note != note_) {
        note_ = note;
        repaint();
    }
}

void TileKnob::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    if (caption().isNotEmpty()) {
        // Issue #467 (ADR 0491): a key of a lane's band: the caption over
        // the value, the value a 3 px bar along the bottom edge.
        const auto tile = getLocalBounds();
        const juce::Colour c = ink();
        const bool dragged = dragging();
        if (!unavailable()) {
            const int bar_w = std::max(3, juce::roundToInt(normal() * static_cast<float>(tile.getWidth() - 2)));
            g.setColour(c);
            g.fillRect(tile.getX() + 1, tile.getBottom() - 4, std::min(bar_w, tile.getWidth() - 2), 3);
        }
        auto value_row = draw_caption(g, tile, c);
        if (dragged && !unavailable()) {
            g.setColour(c);
            g.fillRect(value_row);
        }
        g.setFont(theme::font(unavailable() ? 11.0f : 15.0f));
        text_cache::draw_fitted(g, unavailable() ? reason() : value_text(), value_row, juce::Justification::centred, 1,
                                0.7f, dragged && !unavailable() ? theme::background : (unavailable() ? c : value_ink()));
        draw_brackets(g, tile, true);
        draw_border(g, tile, dragged);
        draw_learn_tag(g, getWidth());
        return;
    }
    auto tile = draw_label(g, getLocalBounds());
    const juce::Colour c = ink();
    const float n = normal();
    const float o = ui::fill_origin(spec_);
    // A source (issue #305): its place in M1..M16 fills under the two lines only, never through them.
    constexpr int source_text_h = 36;
    const int fill_h = tile.getHeight() - (source_ ? source_text_h : 0);
    const auto y_of = [&](float v) { return juce::roundToInt(static_cast<float>(tile.getBottom()) - v * static_cast<float>(fill_h)); };

    // The fill: its height is the value (from the middle when bipolar).
    const int top = y_of(std::max(n, o));
    const int bottom = y_of(std::min(n, o));
    const juce::Rectangle<int> fill(tile.getX(), top, tile.getWidth(), std::max(0, bottom - top));
    g.setColour(c);
    g.fillRect(fill);
    if (ui::is_bipolar(spec_)) {
        g.fillRect(tile.getX(), y_of(o), tile.getWidth(), 1);
    }

    // The value on the tile's top line; while dragged, inverted.
    const bool dragged = dragging();
    const auto value_row = tile.reduced(dragged ? 3 : 1).removeFromTop(source_ ? 34 : 20);
    g.setFont(theme::font(15.0f));
    if (source_) {
        // M9 over STEP (issue #305): a 44 px tile has no room for both on one line.
        const auto text = value_text();
        auto type_row = value_row.reduced(2, 1);
        const auto name_row = type_row.removeFromTop(18);
        const auto lavender = dim() || unavailable() ? theme::dim(theme::lavender) : theme::lavender;
        if (dragged) {
            g.setColour(lavender);
            g.fillRect(value_row);
        }
        const auto text_ink = dragged ? theme::background : lavender;
        text_cache::draw_fitted(g, text.upToFirstOccurrenceOf(" ", false, false), name_row, juce::Justification::centred, 1,
                                0.7f, text_ink);
        g.setFont(theme::font(13.0f));
        text_cache::draw_fitted(g, text.fromFirstOccurrenceOf(" ", false, false), type_row, juce::Justification::centred, 1,
                                0.7f, text_ink);
    } else if (dragged) {
        g.setColour(c);
        g.fillRect(value_row);
        text_cache::draw_fitted(g, value_text(), value_row.reduced(3, 0), juce::Justification::centred, 1, 0.7f,
                                theme::background);
    } else {
        split_text(g, value_text(), value_row.reduced(3, 0), fill, value_ink(), juce::Justification::centred);
    }
    if (unavailable()) {
        g.setFont(theme::font(11.0f));
        split_text(g, reason(), tile.reduced(3).removeFromBottom(28), fill, c, juce::Justification::centred);
    } else if (note_.isNotEmpty() && !source_) {
        g.setFont(theme::font(10.0f));
        split_text(g, note_, tile.reduced(2, 2).removeFromBottom(12), fill, c, juce::Justification::centred);
    }
    draw_brackets(g, tile, true);
    draw_border(g, tile, dragged);
    draw_learn_tag(g, getWidth());
}

// ---------------------------------------------------------------------------
// SliderKnob

SliderKnob::SliderKnob(const juce::String& label, ui::ValueSpec spec, float value, Orientation orientation)
    : ValueControl(label, std::move(spec), value), orientation_(orientation)
{
}

void SliderKnob::set_notch(std::optional<float> normal)
{
    notch_ = normal;
    repaint();
}

void SliderKnob::set_line(juce::String start, juce::String end)
{
    line_ = true;
    line_start_ = std::move(start);
    line_end_ = std::move(end);
    repaint();
}

float SliderKnob::drag_position(const juce::MouseEvent& e) const
{
    if (orientation_ == Orientation::horizontal) {
        return e.position.x;
    }
    return line_ ? e.position.y : -e.position.y; // issue #444: the line's start at the top
}

juce::Rectangle<int> SliderKnob::label_row_value() const
{
    if (orientation_ != Orientation::horizontal) {
        return {}; // the value at the bottom
    }
    // The top line's right: as wide as the text needs, at most half.
    const auto top = getLocalBounds().removeFromTop(label_height);
    const int value_w = std::min(top.getWidth() / 2, 9 * static_cast<int>(value_text().length()) + 8);
    return top.withTrimmedLeft(top.getWidth() - value_w);
}

void SliderKnob::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    const juce::Colour c = ink();
    const bool dragged = dragging();
    const float n = normal();
    const float o = ui::fill_origin(spec_);
    auto area = getLocalBounds();
    int learn_right = getWidth();
    g.setFont(theme::font(14.0f));

    if (orientation_ == Orientation::horizontal) {
        // Label left and value right on the top line; the bar under them.
        auto top = area.removeFromTop(label_height);
        const auto value_box = label_row_value();
        top.setRight(value_box.getX());
        learn_right = value_box.getX() - 4;
        text_cache::draw(g, label(), top, juce::Justification::centredLeft, true, c);
        if (dragged) {
            g.setColour(c);
            g.fillRect(value_box);
        }
        text_cache::draw_fitted(g, value_text(), value_box.reduced(3, 0), juce::Justification::centredRight, 1, 0.7f,
                                dragged ? theme::background : value_ink());

        auto bar = area.reduced(0, 3);
        const auto x_of = [&](float v) { return juce::roundToInt(static_cast<float>(bar.getX()) + v * static_cast<float>(bar.getWidth())); };
        const int left = x_of(std::min(n, o));
        const int right = x_of(std::max(n, o));
        g.setColour(c);
        g.fillRect(left, bar.getY(), std::max(0, right - left), bar.getHeight());
        if (ui::is_bipolar(spec_)) {
            g.fillRect(x_of(o), bar.getY(), 1, bar.getHeight());
        }
        if (notch_) {
            // Ticks outside the bar, and a line through it (dark across the fill).
            const int x = x_of(*notch_);
            g.setColour(c);
            g.fillRect(x - 1, bar.getY() - 3, 2, 3);
            g.fillRect(x - 1, bar.getBottom(), 2, 3);
            g.setColour(x >= left && x < right ? theme::background : theme::dim(c));
            g.fillRect(x, bar.getY() + 1, 1, bar.getHeight() - 2);
        }
        draw_brackets(g, bar, false);
        draw_border(g, bar, dragged);
    } else {
        // Label on top, value at the bottom, a 28 px bar between them.
        auto top = area.removeFromTop(label_height);
        text_cache::draw_fitted(g, label(), top, juce::Justification::centredLeft, 1, 0.7f, c);
        auto value_box = area.removeFromBottom(label_height);
        if (dragged) {
            g.setColour(c);
            g.fillRect(value_box);
        }
        text_cache::draw_fitted(g, line_ && unavailable() ? reason() : value_text(), value_box.reduced(2, 0),
                                juce::Justification::centred, 1, 0.7f,
                                dragged ? theme::background : (line_ && unavailable() ? c : value_ink()));

        auto bar = area.reduced(0, 3).withSizeKeepingCentre(std::min(area.getWidth(), 28), area.getHeight() - 6);
        if (line_) {
            // Issue #444 (ADR 0466): the start at the top, a 3 px line at the
            // value with 4 px ticks outside the bar; no line while unavailable.
            g.setFont(theme::font(11.0f));
            const auto marks = theme::dim(c);
            text_cache::draw(g, line_start_, bar.withHeight(16), juce::Justification::centred, false, marks);
            text_cache::draw(g, line_end_, bar.withTrimmedTop(bar.getHeight() - 16), juce::Justification::centred,
                             false, marks);
            if (!unavailable()) {
                const int y = juce::roundToInt(static_cast<float>(bar.getY()) + n * static_cast<float>(bar.getHeight()));
                const int ly = std::clamp(y - 1, bar.getY(), bar.getBottom() - 3);
                g.setColour(c);
                g.fillRect(bar.getX(), ly, bar.getWidth(), 3);
                g.fillRect(bar.getX() - 4, ly, 4, 3);
                g.fillRect(bar.getRight(), ly, 4, 3);
            }
            draw_brackets(g, bar, true);
            draw_border(g, bar, dragged);
            draw_learn_tag(g, learn_right);
            return;
        }
        const auto y_of = [&](float v) { return juce::roundToInt(static_cast<float>(bar.getBottom()) - v * static_cast<float>(bar.getHeight())); };
        const int top_y = y_of(std::max(n, o));
        const int bottom_y = y_of(std::min(n, o));
        g.setColour(c);
        g.fillRect(bar.getX(), top_y, bar.getWidth(), std::max(0, bottom_y - top_y));
        if (notch_) {
            const int y = y_of(*notch_);
            g.setColour(c);
            g.fillRect(bar.getX() - 4, y - 1, 4, 2);
            g.fillRect(bar.getRight(), y - 1, 4, 2);
            g.setColour(y >= top_y && y < bottom_y ? theme::background : theme::dim(c));
            g.fillRect(bar.getX() + 1, y, bar.getWidth() - 2, 1);
        }
        draw_brackets(g, bar, true);
        draw_border(g, bar, dragged);
    }
    draw_learn_tag(g, learn_right);
}

// ---------------------------------------------------------------------------
// ChoiceTile

ChoiceTile::ChoiceTile(const juce::String& label, juce::StringArray choices, int index)
    : choices_(std::move(choices)), index_(std::clamp(index, 0, std::max(0, choices_.size() - 1)))
{
    set_label(label);
}

void ChoiceTile::set_index(int index)
{
    index = std::clamp(index, 0, std::max(0, choices_.size() - 1));
    if (index != index_) {
        index_ = index;
        repaint();
    }
}

void ChoiceTile::set_struck(const juce::String& reason)
{
    if (reason != struck_) {
        struck_ = reason;
        repaint();
    }
}

void ChoiceTile::set_mark(bool mark)
{
    if (mark != mark_) {
        mark_ = mark;
        repaint();
    }
}

void ChoiceTile::set_active(bool active)
{
    if (active != active_) {
        active_ = active;
        repaint();
    }
}

void ChoiceTile::pointer_up(const juce::MouseEvent&, ui::PressGesture::Release release)
{
    if (release != ui::PressGesture::Release::tap || unavailable()) {
        return;
    }
    index_ = ui::next_choice(index_, choices_.size());
    repaint();
    if (on_change) {
        on_change(index_);
    }
}

ui::ValueSpec ChoiceTile::mod_spec() const
{
    ui::ValueSpec s;
    s.min = 0.0f;
    s.max = static_cast<float>(std::max(1, choices_.size() - 1));
    s.decimals = 0;
    return s;
}

float ChoiceTile::mod_normal() const noexcept
{
    return static_cast<float>(index_) / static_cast<float>(std::max(1, choices_.size() - 1));
}

const juce::String& ChoiceTile::shown_text() const
{
    return choices_[mod_.length ? std::clamp(*mod_.length, 0, std::max(0, choices_.size() - 1)) : index_];
}

void ChoiceTile::paint_modulated(juce::Graphics& g, juce::Rectangle<int> tile) const
{
    const int h = juce::roundToInt(mod_normal() * static_cast<float>(tile.getHeight()));
    const auto fill = tile.withTop(tile.getBottom() - h);
    g.setColour(ink());
    g.fillRect(fill);
    g.setFont(theme::font(15.0f));
    split_text(g, shown_text(), tile.reduced(1).removeFromTop(20).reduced(3, 0), fill, value_ink(),
               juce::Justification::centred);
    draw_brackets(g, tile, true);
    draw_border(g, tile, false);
}

void ChoiceTile::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    auto tile = draw_label(g, getLocalBounds());
    if (modulated()) {
        paint_modulated(g, tile);
        return;
    }
    const juce::Colour c = ink();
    const juce::String text = choices_[index_];
    auto text_area = tile.reduced(4, 2);
    juce::Colour text_ink = c;
    if (active_ && !unavailable()) {
        g.setColour(c);
        g.fillRect(tile);
        text_ink = theme::background;
    }
    if (caption().isNotEmpty()) {
        text_area = draw_caption(g, tile, text_ink); // issue #467: "SOUND" over A
    }
    // Unavailable, or struck (still tappable, issue #83): crossed out, with
    // the reason under it.
    const bool crossed = unavailable() || struck_.isNotEmpty();
    if (crossed) {
        const auto reason_row = text_area.removeFromBottom(14);
        g.setFont(theme::font(11.0f));
        text_cache::draw_fitted(g, unavailable() ? reason() : struck_, reason_row, juce::Justification::centred, 1,
                                0.7f, text_ink);
    }
    g.setFont(theme::font(15.0f));
    text_cache::draw_fitted(g, text, text_area, juce::Justification::centred, 1, 0.7f, text_ink);
    if (crossed) {
        // Crossed out (P-P NEEDS LOOP, 0025).
        const auto font = theme::font(15.0f);
        const float w = std::min(static_cast<float>(text_area.getWidth()),
                                 text_cache::width(font, text) + 6.0f);
        const auto mid = text_area.toFloat().getCentre();
        g.drawLine(mid.x - w / 2.0f, mid.y + 1.0f, mid.x + w / 2.0f, mid.y + 1.0f, 2.0f);
    }
    if (mark_) {
        g.setColour(theme::lavender);
        g.fillRect(tile.getRight() - 4 - mark_size, tile.getY() + 4, mark_size, mark_size);
    }
    draw_border(g, tile, false);
}

// ---------------------------------------------------------------------------
// OnSquare

OnSquare::OnSquare(bool on) : on_(on) {}

void OnSquare::set_on(bool on)
{
    if (on != on_) {
        on_ = on;
        repaint();
    }
}

void OnSquare::set_mixed(bool mixed)
{
    if (mixed != mixed_) {
        mixed_ = mixed;
        repaint();
    }
}

void OnSquare::pointer_up(const juce::MouseEvent&, ui::PressGesture::Release release)
{
    if (release != ui::PressGesture::Release::tap) {
        return;
    }
    on_ = mixed_ || !on_; // mixed: a tap sets all on
    mixed_ = false;
    repaint();
    if (on_change) {
        on_change(on_);
    }
}

void OnSquare::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    const int side = std::max(12, std::min(getWidth(), getHeight()) - 16);
    const auto square = getLocalBounds().withSizeKeepingCentre(side, side);
    // Off: hollow, and the owner draws at 40% (0059).
    const juce::Colour c = (on_ || mixed_) && !dim() && !unavailable() ? colour() : theme::dim(colour());
    g.setColour(c);
    if (mixed_ && !unavailable()) {
        pattern_rect(g, square.toFloat().reduced(1.0f), 3.0f, 3.0f, 2.0f); // mixed: dotted, full colour
    } else if (unavailable()) {
        pattern_rect(g, square.toFloat().reduced(0.5f), 1.5f, 2.5f);
    } else if (on_) {
        g.fillRect(square);
    } else {
        g.drawRect(square, 1);
    }
}

// ---------------------------------------------------------------------------
// TapButton

TapButton::TapButton(const juce::String& text) : text_(text) {}

void TapButton::set_text(const juce::String& text)
{
    if (text != text_) {
        text_ = text;
        repaint();
    }
}

void TapButton::set_detail(const juce::String& detail)
{
    if (detail != detail_) {
        detail_ = detail;
        repaint();
    }
}

void TapButton::set_selected(bool selected)
{
    if (selected != selected_) {
        selected_ = selected;
        repaint();
    }
}

void TapButton::set_dashed(bool dashed)
{
    if (dashed != dashed_) {
        dashed_ = dashed;
        repaint();
    }
}

void TapButton::pointer_down(const juce::MouseEvent&)
{
    down_ = true;
    repaint();
}

void TapButton::pointer_up(const juce::MouseEvent&, ui::PressGesture::Release release)
{
    down_ = false;
    repaint();
    if (release == ui::PressGesture::Release::tap && on_tap) {
        on_tap();
    }
}

void TapButton::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    const auto r = getLocalBounds();
    const juce::Colour c = ink();
    if ((selected_ || down_) && !unavailable()) {
        g.setColour(c);
        g.fillRect(r);
        g.setColour(theme::background);
    } else {
        if (dashed_) {
            g.setColour(c);
            pattern_rect(g, r.toFloat().reduced(0.5f), 4.0f, 3.0f);
        } else {
            draw_border(g, r, false);
        }
        g.setColour(c);
    }
    const auto ink = (selected_ || down_) && !unavailable() ? theme::background : c;
    if (caption().isNotEmpty()) {
        // Issue #467: the caption over the word ("KEEP" over 1).
        const auto value_row = draw_caption(g, r, ink);
        g.setFont(theme::font(text_height_));
        text_cache::draw_fitted(g, text_, value_row, juce::Justification::centred, 1, 0.7f, ink);
        return;
    }
    if (detail_.isNotEmpty() && r.getHeight() >= 44) {
        auto a = r.reduced(4, 2).withSizeKeepingCentre(r.getWidth() - 8, 34);
        g.setFont(theme::font(15.0f));
        text_cache::draw_fitted(g, text_, a.removeFromTop(19), juce::Justification::centred, 1, 0.7f, ink);
        g.setFont(theme::font(10.0f));
        text_cache::draw_fitted(g, detail_, a, juce::Justification::centred, 1, 0.6f, ink);
        return;
    }
    g.setFont(theme::font(text_height_));
    text_cache::draw_fitted(g, text_, r.reduced(6, 2), juce::Justification::centred, 1, 0.7f, ink);
}

void TapButton::set_text_height(float height)
{
    if (height != text_height_) {
        text_height_ = height;
        repaint();
    }
}

// ---------------------------------------------------------------------------
// TargetTile

TargetTile::TargetTile(const juce::String& name, const juce::String& detail) : name_(name), detail_(detail) {}

void TargetTile::set_selected(bool selected)
{
    if (selected != selected_) {
        selected_ = selected;
        repaint();
    }
}

void TargetTile::pointer_up(const juce::MouseEvent&, ui::PressGesture::Release release)
{
    if (release == ui::PressGesture::Release::tap && on_tap) {
        on_tap();
    }
}

void TargetTile::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    const auto r = getLocalBounds();
    const juce::Colour c = ink();
    if (selected_) {
        g.setColour(c);
        g.fillRect(r);
        g.setColour(theme::background);
    } else {
        draw_border(g, r, false);
        g.setColour(c);
    }
    auto text = r.reduced(8, 5);
    g.setFont(theme::font(16.0f));
    g.drawText(name_, text.removeFromTop(20), juce::Justification::topLeft, true);
    g.setFont(theme::font(12.0f));
    g.drawFittedText(detail_, text, juce::Justification::topLeft, 2, 0.8f);
}

// ---------------------------------------------------------------------------
// DeleteButton

struct DeleteButton::Timeout final : juce::Timer {
    std::function<void()> callback;
    void timerCallback() override { callback(); }
};

DeleteButton::DeleteButton() : timeout_(std::make_unique<Timeout>())
{
    timeout_->callback = [this] {
        const bool timed_out = model_.update(now_ms());
        if (timed_out || model_.state() != ui::TwoStepDelete::State::armed) {
            timeout_->stopTimer();
            repaint();
            if (timed_out && on_disarm) {
                on_disarm();
            }
        }
    };
}

DeleteButton::~DeleteButton() = default;

void DeleteButton::arm()
{
    model_.tap_bin(now_ms());
    timeout_->startTimerHz(4);
    repaint();
}

void DeleteButton::reset()
{
    model_.reset();
    timeout_->stopTimer();
    repaint();
}

void DeleteButton::set_word(const juce::String& word)
{
    if (word != word_) {
        word_ = word;
        repaint();
    }
}

void DeleteButton::set_bin(bool bin)
{
    if (bin != bin_) {
        bin_ = bin;
        repaint();
    }
}

void DeleteButton::pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release)
{
    if (release != ui::PressGesture::Release::tap) {
        return;
    }
    const bool left = e.position.x < static_cast<float>(getWidth()) / 2.0f;
    if (model_.state() == ui::TwoStepDelete::State::bin) {
        if ((left || word_.isNotEmpty()) && (!on_arm || on_arm())) {
            arm();
        }
        return;
    }
    if (left) {
        model_.tap_cancel();
        timeout_->stopTimer();
        repaint();
        if (on_disarm) {
            on_disarm();
        }
    } else {
        confirm();
    }
}

void DeleteButton::confirm()
{
    if (model_.tap_confirm(now_ms())) {
        timeout_->stopTimer();
        if (on_delete) {
            on_delete();
        }
        reset(); // the owner removes or hides what was deleted
    }
}

void DeleteButton::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    const juce::Colour c = ink();
    auto r = getLocalBounds();
    const auto left = r.removeFromLeft(r.getWidth() / 2);
    const auto right = r;
    const auto centre = left.toFloat().getCentre();

    if (model_.state() != ui::TwoStepDelete::State::armed) {
        // The bin (issue #329: with its word, framed whole, the bin at the left).
        float x = centre.x;
        const float y = centre.y;
        if (word_.isNotEmpty()) {
            draw_border(g, getLocalBounds(), false);
            x = 22.0f;
            g.setFont(theme::font(16.0f));
            text_cache::draw_fitted(g, word_, getLocalBounds().withTrimmedLeft(bin_ ? 38 : 6).withTrimmedRight(6),
                                    juce::Justification::centred, 1, 0.7f, c);
            if (!bin_) {
                return; // issue #446: the word alone
            }
        } else {
            draw_border(g, left, false);
        }
        g.setColour(c);
        g.drawLine(x - 9.0f, y - 7.0f, x + 9.0f, y - 7.0f, 2.0f);  // lid
        g.drawRect(juce::Rectangle<float>(x - 3.0f, y - 11.0f, 6.0f, 4.0f), 1.5f); // handle
        g.drawRect(juce::Rectangle<float>(x - 7.0f, y - 5.0f, 14.0f, 16.0f), 1.5f); // body
        g.drawLine(x - 2.5f, y - 2.0f, x - 2.5f, y + 8.0f, 1.0f);
        g.drawLine(x + 2.5f, y - 2.0f, x + 2.5f, y + 8.0f, 1.0f);
        return;
    }
    // Armed: a cross to cancel, a check (filled) to confirm.
    draw_border(g, left, false);
    g.setColour(c);
    g.drawLine(centre.x - 7.0f, centre.y - 7.0f, centre.x + 7.0f, centre.y + 7.0f, 2.5f);
    g.drawLine(centre.x - 7.0f, centre.y + 7.0f, centre.x + 7.0f, centre.y - 7.0f, 2.5f);
    g.fillRect(right);
    g.setColour(theme::background);
    const auto rc = right.toFloat().getCentre();
    juce::Path check;
    check.startNewSubPath(rc.x - 8.0f, rc.y);
    check.lineTo(rc.x - 2.5f, rc.y + 6.0f);
    check.lineTo(rc.x + 8.0f, rc.y - 7.0f);
    g.strokePath(check, juce::PathStrokeType(2.5f));
}

// ---------------------------------------------------------------------------
// EditStrip

EditStrip::EditStrip() : colour_(theme::green)
{
    no_focus(*this);
    setOpaque(true);
    addAndMakeVisible(delete_);
    addAndMakeVisible(done_);
    delete_.on_delete = [this] {
        if (on_delete) {
            on_delete();
        }
    };
    done_.on_tap = [this] {
        if (on_done) {
            on_done();
        }
    };
}

void EditStrip::set_target(const juce::String& name, juce::Colour colour)
{
    name_ = name;
    colour_ = colour;
    for (auto& a : actions_) {
        a->set_colour(colour);
    }
    delete_.set_colour(colour);
    done_.set_colour(colour);
    delete_.reset();
    repaint();
}

void EditStrip::set_actions(const juce::StringArray& actions)
{
    actions_.clear();
    for (int i = 0; i < actions.size(); ++i) {
        auto button = std::make_unique<TapButton>(actions[i]);
        button->set_colour(colour_);
        button->on_tap = [this, i] {
            if (on_action) {
                on_action(i);
            }
        };
        addAndMakeVisible(*button);
        actions_.push_back(std::move(button));
    }
    resized();
}

void EditStrip::resized()
{
    auto r = getLocalBounds().reduced(4);
    r.removeFromLeft(160); // the target's name
    done_.setBounds(r.removeFromRight(88));
    r.removeFromRight(8);
    for (auto& a : actions_) {
        // Issue #219: as wide as its detail line too (10 pt, ~6 px a character).
        const int w = std::max({ui::min_target_px, 10 * a->text().length() + 20, 6 * a->detail().length() + 12});
        a->setBounds(r.removeFromLeft(w));
        r.removeFromLeft(6);
    }
    delete_.setBounds(r.removeFromLeft(2 * ui::min_target_px));
}

void EditStrip::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    theme::draw_frame(g, getLocalBounds(), colour_);
    auto r = getLocalBounds().reduced(10, 4).withWidth(150);
    // Through the text cache, as every frame string (0110; issue #84).
    g.setColour(colour_);
    g.setFont(theme::font(12.0f));
    text_cache::draw(g, "EDIT", r.removeFromTop(16), juce::Justification::topLeft, false, colour_);
    g.setFont(theme::font(16.0f));
    text_cache::draw_fitted(g, name_, r, juce::Justification::centredLeft, 1, 0.8f, colour_);
}

} // namespace pun::app
