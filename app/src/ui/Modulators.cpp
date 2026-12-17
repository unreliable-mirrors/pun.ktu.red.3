// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "Modulators.h"

#include "TextCache.h"
#include "UiClock.h"
#include "Theme.h"

#include <pun/ui/macro_knobs.hpp>
#include <pun/ui/scenes_view.hpp>

#include <algorithm>
#include <cmath>

namespace pun::app {

namespace {

using Kind = ModPart::Kind;
using engine::ModType;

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

void place(juce::Component& c, const ui::Rect& r, bool visible)
{
    c.setBounds(to_juce(r));
    c.setVisible(visible && !r.empty());
}

juce::String dot_j()
{
    return juce::String(juce::CharPointer_UTF8(" \xc2\xb7 "));
}

// theme::dashed_frame(g, r.toFloat(), 2, 2, 2) on a whole-pixel box, as integer
// rectangles (the same pixels; the float path costs more, and learn mode
// draws ~55 of these in this tab, issue #121).
void dashed_box(juce::Graphics& g, juce::Rectangle<int> r)
{
    const int x0 = r.getX();
    const int y0 = r.getY();
    const int x1 = r.getRight();
    const int y1 = r.getBottom();
    for (int d = 0; d < r.getWidth(); d += 4) {
        const int len = std::min(2, r.getWidth() - d);
        g.fillRect(x0 + d, y0 - 1, len, 2);
        g.fillRect(x1 - d - len, y1 - 1, len, 2);
    }
    for (int d = 0; d < r.getHeight(); d += 4) {
        const int len = std::min(2, r.getHeight() - d);
        g.fillRect(x1 - 1, y0 + d, 2, len);
        g.fillRect(x0 - 1, y1 - d - len, 2, len);
    }
}

// The learn tags at the parts' bottom right, and the 3 px frame of the one
// waiting for a MIDI control (as MASTER's, 0052). Drawn in passes by colour
// (the fills, then the lavender frames and dashes, then the labels), so the
// renderer doesn't switch between fills and text images for every tag
// (issue #121: ~55 tags at 400).
struct LearnBox {
    juce::Rectangle<int> part;
    juce::Rectangle<int> box;
    juce::String label;
    bool mapped = false;
    bool target = false;
};

LearnBox learn_box_of(juce::Rectangle<int> r, const juce::String& tag, bool target)
{
    LearnBox b;
    b.part = r;
    b.mapped = tag.isNotEmpty();
    b.label = b.mapped ? tag : juce::String(r.getWidth() < 59 ? "+" : "+ LEARN"); // a step (issue #123): "+"
    const int w = std::min(r.getWidth() - 4, 7 * b.label.length() + 6);
    b.box = {r.getRight() - w - 2, r.getBottom() - 15, w, 13};
    b.target = target;
    return b;
}

// An unmapped tag ("+ LEARN" in a dashed box), drawn directly.
void draw_unmapped(juce::Graphics& g, const LearnBox& b)
{
    g.setColour(theme::background);
    g.fillRect(b.box);
    g.setColour(theme::lavender);
    dashed_box(g, b.box); // theme::dashed_frame(2, 2, 2 px)'s pixels, in whole-pixel rectangles
    g.setFont(theme::font(10.0f));
    text_cache::draw(g, b.label, b.box, juce::Justification::centred, false, theme::lavender);
}

// The unmapped tag as one image (its dashes reach 1 px outside the box), made
// once per size: ~55 of them at 400 cost one image each instead of ~40
// rectangles and a text (issue #121). Only at a display scale of 1 (else
// drawn directly).
const juce::Image* unmapped_image(juce::Graphics& g, const LearnBox& b)
{
    if (std::abs(g.getInternalContext().getPhysicalPixelScaleFactor() - 1.0f) > 1.0e-4f) {
        return nullptr;
    }
    struct Made {
        int w = 0;
        int h = 0;
        juce::String label;
        juce::Image image;
    };
    static std::vector<Made> made;
    for (const auto& m : made) {
        if (m.w == b.box.getWidth() && m.h == b.box.getHeight() && m.label == b.label) {
            return &m.image;
        }
    }
    if (made.size() >= 8) {
        made.clear();
    }
    Made m{b.box.getWidth(), b.box.getHeight(), b.label, juce::Image(juce::Image::ARGB, b.box.getWidth() + 2, b.box.getHeight() + 2, true)};
    {
        juce::Graphics ig(m.image);
        LearnBox at = b;
        at.box = {1, 1, b.box.getWidth(), b.box.getHeight()};
        draw_unmapped(ig, at);
    }
    made.push_back(std::move(m));
    return &made.back().image;
}

void draw_learn_boxes(juce::Graphics& g, const std::vector<LearnBox>& boxes)
{
    g.setColour(theme::lavender);
    for (const auto& b : boxes) {
        if (b.target) {
            g.drawRect(b.part, 3);
        }
        if (b.mapped) {
            g.fillRect(b.box);
        }
    }
    g.setFont(theme::font(10.0f));
    for (const auto& b : boxes) {
        if (b.mapped && b.box.getWidth() < 7 * b.label.length() + 6) {
            text_cache::draw_fitted(g, b.label, b.box, juce::Justification::centred, 1, 0.5f, theme::background); // a step's narrow tag
        } else if (b.mapped) {
            text_cache::draw(g, b.label, b.box, juce::Justification::centred, false, theme::background);
        } else if (const auto* image = unmapped_image(g, b)) {
            g.setOpacity(1.0f);
            g.drawImageAt(*image, b.box.getX() - 1, b.box.getY() - 1);
        } else {
            draw_unmapped(g, b);
            g.setFont(theme::font(10.0f));
        }
    }
}

} // namespace

// The trace: a polyline `thick` px wide of filled rectangles (integer
// geometry, no path), each spanning from the point before to this one. A
// run of level steps (S&H, STEP, RANDOM, MACRO) fills as one rectangle: the
// same pixels, fewer rectangles (issue #121).
void draw_trace(juce::Graphics& g, const ui::ModTrace& trace, juce::Rectangle<int> box, juce::Colour c, int thick)
{
    const auto pts = ui::trace_points(trace, box.getWidth(), box.getHeight() - thick + 1);
    g.setColour(c);
    juce::Rectangle<int> run;
    for (std::size_t i = 0; i < pts.size(); ++i) {
        const auto& p = pts[i];
        const auto& q = i == 0 ? p : pts[i - 1];
        const int x0 = i == 0 ? p.x : q.x;
        const int x1 = std::max(p.x, x0 + 1);
        const int y0 = std::min(p.y, q.y);
        const int y1 = std::max(p.y, q.y) + thick;
        const juce::Rectangle<int> rect(box.getX() + x0, box.getY() + y0, x1 - x0 + 1, y1 - y0);
        if (!run.isEmpty() && rect.getY() == run.getY() && rect.getHeight() == run.getHeight() &&
            rect.getX() <= run.getRight()) {
            run = run.getUnion(rect);
            continue;
        }
        if (!run.isEmpty()) {
            g.fillRect(run);
        }
        run = rect;
    }
    if (!run.isEmpty()) {
        g.fillRect(run);
    }
}

namespace {

std::string action(ui::ModAction::Kind kind, std::size_t m)
{
    return ui::mod_action_name({kind, m});
}

} // namespace

// ---------------------------------------------------------------------------
// The editor's box

ModulatorsComponent::EditorBox::EditorBox()
{
    setWantsKeyboardFocus(false);
    setMouseClickGrabsKeyboardFocus(false);
    setOpaque(true);
    setInterceptsMouseClicks(false, true);
}

void ModulatorsComponent::EditorBox::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
}

// ---------------------------------------------------------------------------
// StepGrid (issue #123)

StepGrid::StepGrid()
{
    setOpaque(true);
    set_colour(theme::lavender);
}

void StepGrid::resized()
{
    grid_ = ui::layout_step_grid({0, 0, getWidth(), getHeight()}, count_);
    repaint();
}

void StepGrid::repaint_step(int step)
{
    if (step >= 0 && step < static_cast<int>(grid_.count)) {
        repaint(to_juce(grid_.step[static_cast<std::size_t>(step)]));
    }
}

void StepGrid::show(const std::array<float, engine::step_max_count>& values, std::size_t count, int playing, bool on,
                    int touched)
{
    if (count != count_ || on != on_) {
        count_ = count;
        on_ = on;
        values_ = values;
        playing_ = playing;
        touched_ = touched;
        grid_ = ui::layout_step_grid({0, 0, getWidth(), getHeight()}, count_);
        repaint();
        return;
    }
    bool label = touched != touched_;
    for (std::size_t i = 0; i < count_; ++i) {
        if (values[i] != values_[i]) {
            values_[i] = values[i];
            repaint_step(static_cast<int>(i));
            label = label || static_cast<int>(i) == touched;
        }
    }
    values_ = values;
    if (playing != playing_) {
        repaint_step(playing_); // the outline moves
        repaint_step(playing);
        playing_ = playing;
    }
    if (label) {
        touched_ = touched;
        repaint(to_juce(grid_.label));
    }
}

void StepGrid::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    const auto clip = g.getClipBounds();
    const auto ink = on_ ? theme::lavender : theme::dim(theme::lavender);
    const auto faint = ink.withMultipliedAlpha(0.18f);
    // The shapes: each shown step's empty part and its bar, the outline on
    // the playing step, the beat marks (only where the clip reaches).
    for (std::size_t i = 0; i < grid_.count; ++i) {
        const auto c = to_juce(grid_.step[i]);
        if (!clip.intersects(c.withHeight(c.getHeight() + ui::mods::step_tick_h))) {
            continue;
        }
        const int fill = ui::step_bar_fill(values_[i], c.getHeight());
        g.setColour(faint);
        g.fillRect(c.withBottom(c.getBottom() - fill));
        g.setColour(ink);
        g.fillRect(c.withTop(c.getBottom() - fill));
        if (ui::step_on_beat(i, grid_.count)) {
            g.fillRect(c.getX(), c.getBottom() + 2, c.getWidth(), 3);
        }
        if (static_cast<int>(i) == playing_) {
            g.setColour(theme::green);
            g.drawRect(c, 3);
        }
    }
    // The label line: "Steps", the touched step's value.
    if (clip.intersects(to_juce(grid_.label))) {
        const auto r = to_juce(grid_.label);
        g.setFont(theme::font(11.0f));
        text_cache::draw(g, "Steps", r.withTrimmedLeft(2), juce::Justification::centredLeft, false, ink);
        if (touched_ >= 0 && touched_ < static_cast<int>(grid_.count)) {
            text_cache::draw(g,
                             "STEP " + juce::String(touched_ + 1) + dot_j() +
                                 juce::String(juce::roundToInt(values_[static_cast<std::size_t>(touched_)] * 100.0f)) + "%",
                             r.withTrimmedRight(2), juce::Justification::centredRight, false, ink);
        }
    }
}

void StepGrid::pointer_down(const juce::MouseEvent& e)
{
    if (on_press) {
        on_press(e.getPosition().x, e.getPosition().y);
    }
}

void StepGrid::pointer_drag(const juce::MouseEvent& e)
{
    if (on_drag) {
        on_drag(e.getPosition().x, e.getPosition().y);
    }
}

void StepGrid::pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release)
{
    if (release == ui::PressGesture::Release::drag && on_drag) {
        on_drag(e.getPosition().x, e.getPosition().y); // where it was let go
    }
    if (on_release) {
        on_release();
    }
}

// ---------------------------------------------------------------------------
// SceneGrid (issue #259)

SceneGrid::SceneGrid()
{
    setOpaque(true);
    set_colour(theme::lavender);
}

void SceneGrid::resized()
{
    grid_ = ui::layout_scene_grid({0, 0, getWidth(), getHeight()}, scenes_.size());
    repaint();
}

void SceneGrid::show(float default_value, std::vector<Bar> scenes, int lit, bool on, int touched, const juce::String& note)
{
    if (default_value == default_ && scenes == scenes_ && lit == lit_ && on == on_ && touched == touched_ && note == note_) {
        return;
    }
    const bool relay = scenes.size() != scenes_.size();
    default_ = default_value;
    scenes_ = std::move(scenes);
    lit_ = lit;
    on_ = on;
    touched_ = touched;
    note_ = note;
    if (relay) {
        grid_ = ui::layout_scene_grid({0, 0, getWidth(), getHeight()}, scenes_.size());
    }
    repaint();
}

void SceneGrid::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    const auto ink = on_ ? theme::lavender : theme::dim(theme::lavender);
    const auto faint = ink.withMultipliedAlpha(0.18f);
    const auto green = on_ ? theme::green : theme::dim(theme::green);
    const int def_fill = grid_.count > 0 ? ui::output_bar_fill(default_, grid_.bar[0].h) : 0;
    // The shapes first: each bar's empty part and its fill (an unset scene
    // dotted at DEFAULT's height), the lit bar's outline and name strip.
    for (std::size_t i = 0; i < grid_.count; ++i) {
        const auto c = to_juce(grid_.bar[i]);
        const std::optional<float> v = i == 0 ? std::optional<float>(default_) : scenes_[i - 1].value;
        if (v) {
            const int fill = ui::output_bar_fill(*v, c.getHeight());
            g.setColour(faint);
            g.fillRect(c.withBottom(c.getBottom() - fill));
            g.setColour(ink);
            g.fillRect(c.withTop(c.getBottom() - fill));
        } else {
            g.setColour(faint);
            g.fillRect(c.withBottom(c.getBottom() - def_fill));
            g.setColour(ink);
            const auto box = c.withTop(c.getBottom() - std::max(def_fill, 2)).toFloat();
            theme::dashed_frame(g, box.reduced(1.0f, 0.0f), 3.0f, 3.0f, 2.0f);
        }
        if (static_cast<int>(i) == lit_) {
            g.setColour(theme::green);
            g.drawRect(c, 3);
            g.fillRect(to_juce(grid_.name[i]));
        } else if (static_cast<int>(i) == touched_) {
            g.setColour(ink);
            g.drawRect(to_juce(grid_.name[i]), 1);
        }
    }
    // The names: the scene's number over its name, in the scenes' green;
    // DEFAULT's in lavender; the lit one inverted.
    for (std::size_t i = 0; i < grid_.count; ++i) {
        auto r = to_juce(grid_.name[i]).reduced(2, 2);
        const bool lit = static_cast<int>(i) == lit_;
        if (i == 0) {
            g.setFont(theme::font(10.0f));
            text_cache::draw_fitted(g, "DEFAULT", r, juce::Justification::centred, 1, 0.6f, lit ? theme::background : ink);
            continue;
        }
        const auto& b = scenes_[i - 1];
        const auto c = lit ? theme::background : green;
        g.setFont(theme::font(12.0f));
        text_cache::draw(g, b.number, r.removeFromTop(13), juce::Justification::centred, false, c);
        g.setFont(theme::font(10.0f));
        text_cache::draw_fitted(g, b.name, r, juce::Justification::centred, 1, 0.5f, c);
    }
    if (scenes_.empty() && grid_.count > 0) {
        const auto rest = to_juce(grid_.bars).withTrimmedLeft(grid_.bar[0].right() + 12 - grid_.bars.x);
        g.setFont(theme::font(11.0f));
        text_cache::draw_fitted(g, "NO SCENES YET", rest, juce::Justification::centredLeft, 1, 0.6f, faint.withAlpha(0.7f));
    }
    // The label line: "Scenes", the touched bar or the current scene.
    const auto r = to_juce(grid_.label);
    g.setFont(theme::font(11.0f));
    text_cache::draw(g, "Scenes", r.withTrimmedLeft(2), juce::Justification::centredLeft, false, ink);
    if (note_.isNotEmpty()) {
        text_cache::draw_fitted(g, note_, r.withTrimmedLeft(64).withTrimmedRight(2), juce::Justification::centredRight, 1,
                                0.6f, ink);
    }
}

void SceneGrid::pointer_down(const juce::MouseEvent& e)
{
    if (on_press) {
        on_press(e.getPosition().x, e.getPosition().y);
    }
}

void SceneGrid::pointer_drag(const juce::MouseEvent& e)
{
    if (on_drag) {
        on_drag(e.getPosition().x, e.getPosition().y);
    }
}

void SceneGrid::pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release)
{
    if (release == ui::PressGesture::Release::drag && on_drag) {
        on_drag(e.getPosition().x, e.getPosition().y);
    }
    if (on_release) {
        on_release();
    }
}

void SceneGrid::double_tap(const juce::MouseEvent& e)
{
    if (on_double) {
        on_double(e.getPosition().x, e.getPosition().y);
    }
}

// ---------------------------------------------------------------------------
// ScenePager (issue #259)

ScenePager::ScenePager()
{
    setOpaque(true);
    set_colour(theme::lavender);
    set_label("Page");
}

void ScenePager::show(std::size_t page, std::size_t pages)
{
    if (page != page_ || pages != pages_) {
        page_ = page;
        pages_ = pages;
        repaint();
    }
}

juce::Rectangle<int> ScenePager::half(int direction) const
{
    const auto tile = getLocalBounds().withTrimmedTop(label_height);
    const int w = (tile.getWidth() - 6) / 2;
    return direction < 0 ? tile.withWidth(w) : tile.withTrimmedLeft(tile.getWidth() - w);
}

void ScenePager::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    (void)draw_label(g, getLocalBounds());
    const auto c = ink();
    for (const int d : {-1, 1}) {
        const bool can = d < 0 ? page_ > 0 : page_ + 1 < pages_;
        const auto col = can ? c : theme::dim(c);
        const auto r = half(d);
        theme::draw_frame(g, r, col);
        const auto m = r.toFloat().getCentre();
        juce::Path p; // ◂ / ▸
        p.addTriangle(m.x - 6.0f * static_cast<float>(d), m.y - 8.0f, m.x - 6.0f * static_cast<float>(d), m.y + 8.0f,
                      m.x + 7.0f * static_cast<float>(d), m.y);
        g.setColour(col);
        g.fillPath(p);
    }
    g.setFont(theme::font(11.0f));
    text_cache::draw(g, juce::String(static_cast<int>(page_ + 1)) + "/" + juce::String(static_cast<int>(pages_)),
                     getLocalBounds().withHeight(label_height).withTrimmedRight(2), juce::Justification::centredRight,
                     false, c);
}

void ScenePager::pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release)
{
    if (release == ui::PressGesture::Release::tap && on_turn) {
        on_turn(e.getPosition().x < getWidth() / 2 ? -1 : 1);
    }
}

// ---------------------------------------------------------------------------
// TargetList (issue #124)

TargetList::TargetList()
{
    setOpaque(true);
    set_colour(theme::lavender);
}

void TargetList::resized()
{
    layout_ = ui::layout_mod_target_list({0, 0, getWidth(), getHeight()});
    looks_.clear();
    head_.clear();
    repaint();
}

ui::ModTargetRowLayout TargetList::row_layout(std::size_t i) const
{
    if (i >= rows_.size() || i >= layout_.fit) {
        return {};
    }
    return ui::layout_mod_target_row(layout_.row[i], rows_[i].sel);
}

juce::String TargetList::row_look(std::size_t i) const
{
    if (i >= rows_.size()) {
        return "-";
    }
    const auto& s = rows_[i];
    const auto& r = s.row;
    juce::String k;
    k << static_cast<int>(first_ + i) << "|" << str(r.name) << "|" << str(r.value) << "|" << str(r.range) << "|"
      << str(r.reason) << "|" << juce::roundToInt(r.assignment.from * 1000.0f) << ","
      << juce::roundToInt(r.assignment.to * 1000.0f)
      << (r.assignment.follow_selected ? "S" : "-") << (s.sel ? "s" : "-") << (on_ ? "1" : "0")
      << (armed_ && *armed_ == first_ + i ? "A" : "-") << static_cast<int>(s.stripe.getARGB());
    return k;
}

juce::String TargetList::head_look() const
{
    juce::String k;
    k << static_cast<int>(count_) << "|" << static_cast<int>(first_) << "|" << static_cast<int>(layout_.fit) << "|"
      << (on_ ? 1 : 0);
    return k;
}

void TargetList::show(std::vector<Shown> rows, std::size_t first, std::size_t count, std::optional<std::size_t> armed,
                      bool on)
{
    rows_ = std::move(rows);
    if (rows_.size() > layout_.fit) {
        rows_.resize(layout_.fit);
    }
    first_ = first;
    count_ = count;
    armed_ = armed;
    on_ = on;
    const auto head = head_look();
    if (head != head_) {
        const bool empty_changed = (count_ == 0) != head_.startsWith("0|");
        head_ = head;
        repaint(to_juce(layout_.head));
        if (empty_changed) {
            repaint(); // the empty list's line
        }
    }
    looks_.resize(layout_.fit);
    for (std::size_t i = 0; i < layout_.fit; ++i) {
        const auto look = row_look(i);
        if (look != looks_[i]) {
            looks_[i] = look;
            repaint(to_juce(layout_.row[i]));
        }
    }
}

std::optional<std::size_t> TargetList::row_at(juce::Point<int> p) const
{
    for (std::size_t i = 0; i < rows_.size() && i < layout_.fit; ++i) {
        if (to_juce(layout_.row[i]).contains(p)) {
            return i;
        }
    }
    return std::nullopt;
}

void TargetList::pointer_down(const juce::MouseEvent& e)
{
    drag_ = Drag::none;
    scrolled_ = 0;
    down_row_.reset();
    down_zone_ = ui::ModRowZone::none;
    const auto p = e.getPosition();
    const auto i = row_at(p);
    if (!i) {
        return;
    }
    const auto r = row_layout(*i);
    const bool armed = armed_ && *armed_ == first_ + *i;
    down_row_ = first_ + *i;
    down_zone_ = ui::mod_target_row_zone(r, armed, p.x, p.y);
    grab_ = ui::ModRangeGrab::none;
    if (down_zone_ == ui::ModRowZone::slider) {
        down_range_ = ui::mod_range_of(rows_[*i].row.assignment);
        down_track_ = r.track;
        grab_ = ui::mod_range_grab(r.track, down_range_, p.x);
        if (on_range_touch) {
            on_range_touch(*down_row_, grab_ == ui::ModRangeGrab::from ? ui::ModHandle::from
                                                                       : ui::ModHandle::to); // the free knob's target
        }
    }
}

void TargetList::pointer_drag(const juce::MouseEvent& e)
{
    if (drag_ == Drag::none) {
        // The first move past the slop decides: sideways moves the range (on
        // a slider), up or down scrolls.
        const int dx = std::abs(e.getDistanceFromDragStartX());
        const int dy = std::abs(e.getDistanceFromDragStartY());
        drag_ = dy > dx || down_zone_ != ui::ModRowZone::slider || grab_ == ui::ModRangeGrab::none ? Drag::scroll
                                                                                                    : Drag::range;
    }
    if (drag_ == Drag::range && down_row_) {
        const auto r = ui::mod_range_drag(down_track_, down_range_, grab_, e.getDistanceFromDragStartX(),
                                          e.mods.isShiftDown());
        if (on_range) {
            on_range(*down_row_, r);
        }
        return;
    }
    // Scroll: a row per row height dragged (up shows the rows below).
    const int rows = -e.getDistanceFromDragStartY() / ui::mod_targets::row_h;
    if (rows != scrolled_ && on_scroll) {
        on_scroll(rows - scrolled_);
    }
    scrolled_ = rows;
}

void TargetList::pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release)
{
    grab_ = ui::ModRangeGrab::none;
    const auto drag = drag_;
    drag_ = Drag::none;
    if (release != ui::PressGesture::Release::tap || drag != Drag::none) {
        return;
    }
    if (to_juce(layout_.pager).contains(e.getPosition()) && count_ > layout_.fit) {
        if (on_page) {
            on_page();
        }
        return;
    }
    if (down_row_ && down_zone_ != ui::ModRowZone::slider && down_zone_ != ui::ModRowZone::none && on_tap) {
        on_tap(*down_row_, down_zone_);
    }
}

void TargetList::mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails& wheel)
{
    if (on_scroll && wheel.deltaY != 0.0f) {
        on_scroll(wheel.deltaY > 0.0f ? -1 : 1);
    }
}

void TargetList::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    const auto clip = g.getClipBounds();
    const auto lav = on_ ? theme::lavender : theme::dim(theme::lavender);
    const auto faint = theme::dim(lav);
    // The head: "TARGETS 3", the pager.
    if (clip.intersects(to_juce(layout_.head))) {
        auto h = to_juce(layout_.head).reduced(2, 0);
        const auto pager = juce::String(ui::mod_target_pager_text(first_, layout_.fit, count_));
        if (pager.isNotEmpty()) {
            const auto p = to_juce(layout_.pager).reduced(1, 2);
            g.setColour(lav);
            g.drawRect(p, 1);
            // The arrow: the next rows (back to the top from the last page).
            const bool last = first_ + layout_.fit >= count_;
            const float ax = static_cast<float>(p.getRight() - 12);
            const float ay = static_cast<float>(p.getCentreY());
            juce::Path arrow;
            if (last) {
                arrow.addTriangle(ax - 5.0f, ay + 3.0f, ax + 5.0f, ay + 3.0f, ax, ay - 4.0f);
            } else {
                arrow.addTriangle(ax - 5.0f, ay - 3.0f, ax + 5.0f, ay - 3.0f, ax, ay + 4.0f);
            }
            g.fillPath(arrow);
            g.setFont(theme::font(11.0f));
            text_cache::draw_fitted(g, pager, p.withTrimmedRight(22).withTrimmedLeft(4), juce::Justification::centredLeft,
                                    1, 0.6f, lav);
            h.setRight(p.getX() - 4);
        }
        g.setFont(theme::font(10.0f));
        text_cache::draw(g, "TARGETS", h, juce::Justification::centredLeft, false, faint);
        g.setFont(theme::font(14.0f));
        text_cache::draw(g, juce::String(static_cast<int>(count_)), h.withTrimmedLeft(62), juce::Justification::centredLeft,
                         false, lav);
    }
    if (count_ == 0) {
        // Nothing assigned: what to do (assign mode, #125).
        const auto body = getLocalBounds().withTrimmedTop(layout_.head.h);
        g.setColour(faint);
        g.drawRect(body, 1);
        g.setFont(theme::font(12.0f));
        text_cache::draw_fitted(g, str(ui::mod_targets_empty_text), body.reduced(8, 4), juce::Justification::centred, 2, 0.6f, lav);
        return;
    }
    for (std::size_t i = 0; i < rows_.size() && i < layout_.fit; ++i) {
        if (clip.intersects(to_juce(layout_.row[i]))) {
            paint_row(g, i);
        }
    }
}

void TargetList::paint_row(juce::Graphics& g, std::size_t i) const
{
    const auto& s = rows_[i];
    const auto& r = s.row;
    const auto L = row_layout(i);
    const auto row = to_juce(layout_.row[i]);
    const bool live = on_ && r.active;
    const auto lav = live ? theme::lavender : theme::dim(theme::lavender);
    const auto faint = theme::dim(lav);
    const bool armed = armed_ && *armed_ == first_ + i;
    // The shapes first, then the texts (see paint_tile).
    g.setColour(theme::dim(theme::lavender));
    g.fillRect(row.getX(), row.getBottom() - 1, row.getWidth(), 1); // the line between rows
    g.setColour(live ? s.stripe : theme::dim(s.stripe));
    g.fillRect(to_juce(L.stripe));
    // The range slider (ADR 0188): the track with 0 in the middle, the range
    // between the handles filled (hatched when inverted: TO below FROM), FROM
    // a framed handle, TO a solid one, standing the bar line's height.
    const auto track = to_juce(L.track);
    const auto bar = to_juce(L.bar);
    const auto range = ui::mod_range_of(r.assignment);
    const int xf = ui::mod_range_x(L.track, range.from);
    const int xt = ui::mod_range_x(L.track, range.to);
    g.setColour(faint);
    g.drawRect(track, 1);
    g.setColour(lav);
    if (xf != xt) {
        const auto span = juce::Rectangle<int>(std::min(xf, xt), track.getY() + 1, std::abs(xt - xf),
                                               std::max(0, track.getHeight() - 2));
        if (range.to >= range.from) {
            g.fillRect(span);
        } else {
            // Inverted: diagonal stripes, 2 px every 5 px, in the span.
            juce::Graphics::ScopedSaveState keep(g);
            g.reduceClipRegion(span);
            const int h = span.getHeight();
            for (int x = span.getX() - h; x < span.getRight(); x += 5) {
                g.drawLine(static_cast<float>(x), static_cast<float>(span.getBottom()), static_cast<float>(x + h),
                           static_cast<float>(span.getY()), 2.0f);
            }
        }
    }
    const int mid = ui::mod_range_x(L.track, 0.0f);
    g.fillRect(mid, track.getY() - 3, 1, track.getHeight() + 6); // 0
    {
        using ui::mod_targets::handle_w;
        const int top = bar.getY();
        const int hh = bar.getHeight();
        const auto from = juce::Rectangle<int>(xf - handle_w / 2, top, handle_w, hh);
        const auto to = juce::Rectangle<int>(xt - handle_w / 2, top, handle_w, hh);
        g.setColour(theme::background);
        g.fillRect(from);
        g.setColour(lav);
        g.drawRect(from, 2);
        g.fillRect(to);
    }
    // SEL: framed, filled when on; the bin (armed: cross, check).
    const auto sel = to_juce(L.sel);
    const auto bin = to_juce(L.bin);
    const auto cross = to_juce(L.cross);
    if (!sel.isEmpty() && !(armed && L.cross == L.sel)) {
        if (r.assignment.follow_selected) {
            g.fillRect(sel);
        } else {
            g.drawRect(sel, 1);
        }
    }
    if (armed) {
        g.setColour(theme::background);
        g.fillRect(cross); // no SEL: over the slider's right end
        g.setColour(lav);
        g.drawRect(cross, 1);
        const auto c = cross.toFloat().getCentre();
        g.drawLine(c.x - 7.0f, c.y - 7.0f, c.x + 7.0f, c.y + 7.0f, 2.5f);
        g.drawLine(c.x - 7.0f, c.y + 7.0f, c.x + 7.0f, c.y - 7.0f, 2.5f);
        g.fillRect(bin);
        g.setColour(theme::background);
        const auto rc = bin.toFloat().getCentre();
        juce::Path check;
        check.startNewSubPath(rc.x - 8.0f, rc.y);
        check.lineTo(rc.x - 2.5f, rc.y + 6.0f);
        check.lineTo(rc.x + 8.0f, rc.y - 7.0f);
        g.strokePath(check, juce::PathStrokeType(2.5f));
        g.setColour(lav);
    } else {
        g.drawRect(bin, 1);
        const auto c = bin.toFloat().getCentre();
        g.drawLine(c.x - 8.0f, c.y - 6.0f, c.x + 8.0f, c.y - 6.0f, 2.0f);                    // lid
        g.drawRect(juce::Rectangle<float>(c.x - 3.0f, c.y - 10.0f, 6.0f, 4.0f), 1.5f);      // handle
        g.drawRect(juce::Rectangle<float>(c.x - 6.0f, c.y - 4.0f, 12.0f, 14.0f), 1.5f);     // body
    }
    // The texts: the name, the range in units or the reason; the current
    // value; SEL. Armed without SEL, the cross covers the slider's right end.
    auto text = to_juce(L.text);
    auto value = to_juce(L.value);
    if (armed && sel.isEmpty()) {
        text.setRight(std::min(text.getRight(), cross.getX() - 2));
        value = {};
    }
    g.setFont(theme::font(13.0f));
    const auto detail = r.active ? str(r.range) : str(r.reason);
    const int dw = detail.isEmpty() ? 0 : std::min(text.getWidth() * 3 / 5, 7 * detail.length() + 4);
    text_cache::draw_fitted(g, str(r.name), text.withTrimmedRight(dw), juce::Justification::centredLeft, 1, 0.6f, lav);
    if (dw > 0) {
        g.setFont(theme::font(11.0f));
        text_cache::draw_fitted(g, detail, text.withTrimmedLeft(text.getWidth() - dw), juce::Justification::centredRight, 1,
                                0.6f, r.active ? lav : theme::lavender.withAlpha(on_ ? 0.75f : theme::dim_alpha));
    }
    if (!value.isEmpty()) {
        g.setFont(theme::font(11.0f));
        const auto v = r.active ? str(r.value) : str(ui::mod_range_percent_text(range));
        text_cache::draw_fitted(g, v, value, juce::Justification::centredRight, 1, 0.6f, r.active ? lav : faint);
    }
    if (!sel.isEmpty() && !(armed && L.cross == L.sel)) {
        g.setFont(theme::font(12.0f));
        text_cache::draw(g, "SEL", sel, juce::Justification::centred, false,
                         r.assignment.follow_selected ? theme::background : lav);
    }
}

// ---------------------------------------------------------------------------
// ModPart

ModPart::ModPart(ModulatorsComponent& owner, Kind kind, int index) : owner_(owner), kind_(kind), index_(index)
{
    setOpaque(true);
    set_colour(theme::lavender);
}

void ModPart::paint(juce::Graphics& g)
{
    owner_.paint_part(g, *this);
}

void ModPart::set_look(const juce::String& look)
{
    if (look != look_) {
        look_ = look;
        repaint();
    }
}

void ModPart::pointer_down(const juce::MouseEvent& e)
{
    down_at_ = e.getPosition();
}

void ModPart::pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release)
{
    down_at_.reset();
    owner_.part_released(*this, release, e.getPosition());
}

// ---------------------------------------------------------------------------
// The tab

ModulatorsComponent::ModulatorsComponent(ui::ViewModel& model) : model_(model)
{
    setWantsKeyboardFocus(false);
    setMouseClickGrabsKeyboardFocus(false);
    setOpaque(true);
    for (std::size_t m = 0; m < engine::modulator_count; ++m) {
        tiles_[m] = std::make_unique<ModPart>(*this, Kind::tile, static_cast<int>(m));
        tiles_[m]->on_edit = [this, m] { // issue #127: a long press (a right-click has no press)
            if (const auto at = tiles_[m]->down_at()) {
                part_long_pressed(*tiles_[m], *at);
            }
        };
        addChildComponent(*tiles_[m]);
    }
    addChildComponent(editor_);
    for (std::size_t k = 0; k < fixed_.size(); ++k) {
        const auto kind = static_cast<Kind>(k + 1);
        fixed_[k] = std::make_unique<ModPart>(*this, kind);
        const bool in_editor = kind != Kind::info && kind != Kind::page && kind != Kind::height;
        (in_editor ? static_cast<juce::Component&>(editor_) : *this).addChildComponent(*fixed_[k]);
    }
    // The editor (issue #121): the type squares, CLEAR, each type's controls.
    for (std::size_t i = 0; i < types_.size(); ++i) {
        const auto type = ui::mod_editor_types[i];
        auto b = std::make_unique<TapButton>(str(ui::mod_type_name(type)));
        b->set_colour(theme::lavender);
        b->on_tap = [this, type] {
            (void)ui::set_mod_type(model_, ui_.selected(), type);
            after_change();
        };
        editor_.addChildComponent(*b);
        types_[i] = std::move(b);
    }
    clear_ = std::make_unique<DeleteButton>();
    clear_->set_colour(theme::lavender);
    clear_->on_delete = [this] {
        (void)model_.clear_modulator(ui_.selected());
        after_change();
    };
    editor_.addChildComponent(*clear_);
    for (std::size_t c = 0; c < ui::mod_ctl_count; ++c) {
        const auto ctl = static_cast<ui::ModCtl>(c);
        const auto label = str(ui::mod_ctl_label(ctl));
        if (ui::mod_ctl_is_choice(ctl)) {
            juce::StringArray names;
            for (const auto& n : ui::mod_ctl_choices(ctl)) {
                names.add(str(n));
            }
            auto tile = std::make_unique<ChoiceTile>(label, names);
            tile->set_colour(theme::lavender);
            tile->on_change = [this, ctl](int index) {
                (void)ui::set_mod_choice(model_, ui_.selected(), ctl, index);
                after_change();
            };
            editor_.addChildComponent(*tile);
            choices_[c] = std::move(tile);
        } else {
            const auto spec = ui::mod_ctl_spec(ctl, ui::mod_type_settings(ui::mod_ctl_type(ctl), true));
            auto k = std::make_unique<TileKnob>(label, spec, spec.def);
            k->set_colour(theme::lavender);
            k->set_format([this, ctl](float v) { return str(ui::mod_ctl_text(ctl, selected_settings(), v)); });
            k->on_change = [this, ctl](float v) {
                (void)ui::set_mod_ctl(model_, ui_.selected(), ctl, v);
                after_change();
            };
            editor_.addChildComponent(*k);
            knobs_[c] = std::move(k);
        }
    }
    // MACRO's Knob choice (issue #128): PICKUP / JUMP for its hardware knob.
    knob_mode_ = std::make_unique<ChoiceTile>("Knob", juce::StringArray{"PICKUP", "JUMP"});
    knob_mode_->set_colour(theme::lavender);
    knob_mode_->on_change = [this](int index) {
        if (on_macro_jump) {
            on_macro_jump(ui_.selected(), index == 1);
        }
        refresh_knob_mode();
    };
    editor_.addChildComponent(*knob_mode_);
    // STEP's tap grid (issue #123): a press sets a step, a drag paints.
    grid_ = std::make_unique<StepGrid>();
    grid_->on_press = [this](int x, int y) {
        (void)painter_.press(model_, ui_.selected(), grid_->grid(), x, y);
        step_touched(-1); // a press always makes its step the target
        after_change();
    };
    grid_->on_drag = [this](int x, int y) {
        const int before = painter_.touched();
        (void)painter_.drag(model_, ui_.selected(), grid_->grid(), x, y);
        step_touched(before);
        after_change();
    };
    grid_->on_release = [this] { painter_.release(); };
    editor_.addChildComponent(*grid_);
    // SCENE's grid (issue #259): a press sets a bar, a drag paints, a
    // double-click unsets a scene's bar; PAGE turns the scenes in view.
    scene_grid_ = std::make_unique<SceneGrid>();
    scene_grid_->on_press = [this](int x, int y) {
        (void)scene_painter_.press(model_, ui_.selected(), scene_grid_->grid(), ui_.scene_first(), x, y);
        scene_touched(-1); // a press always makes its bar the target
        after_change();
    };
    scene_grid_->on_drag = [this](int x, int y) {
        const int before = scene_painter_.touched();
        (void)scene_painter_.drag(model_, ui_.selected(), scene_grid_->grid(), ui_.scene_first(), x, y);
        scene_touched(before);
        after_change();
    };
    scene_grid_->on_release = [this] { scene_painter_.release(); };
    scene_grid_->on_double = [this](int x, int) {
        (void)ui::ScenePainter::unset(model_, ui_.selected(), scene_grid_->grid(), ui_.scene_first(), x);
        after_change();
    };
    editor_.addChildComponent(*scene_grid_);
    pager_ = std::make_unique<ScenePager>();
    pager_->on_turn = [this](int direction) {
        if (ui_.page_scenes(direction, scene_count())) {
            scene_painter_.reset(); // its bars were the other page's
        }
        after_change();
    };
    editor_.addChildComponent(*pager_);
    // The target list (issue #124): the range (ADR 0188), SEL, the two-step
    // bin; scroll and page.
    list_ = std::make_unique<TargetList>();
    list_->on_range_touch = [this](std::size_t row, ui::ModHandle handle) {
        if (on_knob_touch) {
            ui::ModAction a;
            a.kind = ui::ModAction::Kind::target;
            a.row = row;
            a.handle = handle;
            on_knob_touch(ui::mod_action_name(a)); // the free knob's target
        }
    };
    list_->on_range = [this](std::size_t row, const engine::ModRange& range) {
        (void)ui::set_mod_target_range(model_, ui_.selected(), row, range);
        after_change();
    };
    list_->on_tap = [this](std::size_t row, ui::ModRowZone zone) {
        const auto m = ui_.selected();
        const double now = ui_clock::now_ms();
        switch (zone) {
        case ui::ModRowZone::sel: bin_.cancel(); (void)ui::toggle_mod_target_sel(model_, m, row); break;
        case ui::ModRowZone::bin: bin_.arm(row, now); break;
        case ui::ModRowZone::cross: bin_.cancel(); break;
        case ui::ModRowZone::check:
            if (bin_.confirm(row, now)) {
                (void)ui::remove_mod_target(model_, m, row);
            }
            break;
        default: break;
        }
        after_change();
    };
    list_->on_scroll = [this](int rows) {
        ui_.scroll_targets(rows, rows_.size(), list_->list_layout().fit);
        after_change();
    };
    list_->on_page = [this] {
        ui_.page_targets(rows_.size(), list_->list_layout().fit);
        after_change();
    };
    editor_.addChildComponent(*list_);
    part(Kind::ed_gate).toFront(false); // over CLEAR's free half at 1280 (issue #299)
}

bool ModulatorsComponent::gate_page() const noexcept
{
    return ui_.gate_open() && selected_settings().type != ModType::none && !targets_swapped();
}

bool ModulatorsComponent::gate_tile_shown() const noexcept
{
    const auto& E = layout_.ed;
    const bool over_clear = E.gate.x < E.clear.right() && E.clear.x < E.gate.right();
    return editor_shown() && selected_settings().type != ModType::none &&
           !(over_clear && clear_->state() == ui::TwoStepDelete::State::armed);
}

bool ModulatorsComponent::targets_swapped() const noexcept
{
    return !layout_.ed.targets_swap.empty() && ui_.targets_open();
}

ui::Rect ModulatorsComponent::targets_rect() const noexcept
{
    if (!layout_.ed.targets.empty()) {
        return layout_.ed.targets;
    }
    return targets_swapped() ? layout_.ed.targets_swap : ui::Rect{};
}

void ModulatorsComponent::refresh_targets()
{
    if (!editor_shown()) {
        rows_.clear();
        return;
    }
    rows_ = ui::mod_target_rows(model_, ui_.selected());
    const auto fit = ui::layout_mod_target_list(targets_rect()).fit;
    ui_.clamp_targets(rows_.size(), fit);
    if (bin_.update(ui_clock::now_ms()) || (bin_.armed() && *bin_.armed() >= rows_.size())) {
        bin_.cancel(); // timed out, or its row is gone
    }
}

void ModulatorsComponent::show_targets()
{
    if (!list_->isVisible()) {
        return;
    }
    const auto fit = list_->list_layout().fit;
    std::vector<TargetList::Shown> shown;
    const auto first = ui_.target_first();
    // The values follow the readout at the traces' 30 Hz (each new text is a
    // new cached string; per frame they cost ~0.3 ms at 400): a row keeps
    // the value it showed until the selected modulator's trace moves on, or
    // its target changes.
    const auto rev = static_cast<std::int64_t>(view().traces[ui_.selected()].revision());
    const bool fresh = rev != values_rev_;
    values_rev_ = rev;
    for (std::size_t i = first; i < rows_.size() && i < first + fit; ++i) {
        const auto& r = rows_[i];
        TargetList::Shown s;
        s.row = r;
        const auto k = i - first;
        if (!fresh && k < list_->shown_rows()) {
            const auto& was = list_->shown(k).row;
            if (was.name == r.name && was.active == r.active && was.known == r.known) {
                s.row.value = was.value;
            }
        }
        switch (r.stripe) {
        case ui::ModStripe::track: s.stripe = track_colour ? track_colour(r.track) : theme::track_colour(r.track); break;
        case ui::ModStripe::master: s.stripe = theme::master; break;
        case ui::ModStripe::modulator: s.stripe = theme::lavender; break;
        }
        s.sel = ui::mod_target_sel_shown(height_, r);
        shown.push_back(std::move(s));
    }
    list_->show(std::move(shown), first, rows_.size(), bin_.armed(), selected_settings().on);
}

void ModulatorsComponent::step_touched(int before)
{
    const int now = painter_.touched();
    if (now >= 0 && now != before && on_knob_touch) {
        on_knob_touch(ui::mod_action_name({ui::ModAction::Kind::step, ui_.selected(), ui::ModCtl::count,
                                           static_cast<std::size_t>(now)})); // the free knob's target
    }
}

void ModulatorsComponent::scene_touched(int before)
{
    const int now = scene_painter_.touched();
    if (now < 0 || now == before || !on_knob_touch) {
        return;
    }
    const auto m = ui_.selected();
    if (const auto pos = scene_painter_.touched_position()) {
        on_knob_touch(ui::mod_action_name({ui::ModAction::Kind::scene, m, ui::ModCtl::count, *pos}));
    } else {
        on_knob_touch(ui::mod_action_name({ui::ModAction::Kind::ctl, m, ui::ModCtl::scene_default})); // DEFAULT's bar
    }
}

void ModulatorsComponent::follow_scenes()
{
    if (!editor_shown() || selected_settings().type != ModType::scene) {
        return;
    }
    // The page size from the grid's width (as place_editor lays it), and
    // the page following the current scene.
    const auto E = ui::layout_mod_editor(layout_.editor, height_, ModType::scene);
    const auto G = ui::layout_scene_grid({0, 0, E.grid.w, E.grid.h}, 0);
    ui_.set_scene_per_page(std::max<std::size_t>(1, ui::scene_page_size(G)));
    const auto first = ui_.scene_first();
    ui_.follow_scene(view().scene, ui::current_scene_position(model_), scene_count());
    if (ui_.scene_first() != first) {
        scene_painter_.reset(); // its bars were the other page's
    }
}

void ModulatorsComponent::show_scene_grid()
{
    const auto m = ui_.selected();
    const auto& s = selected_settings();
    const auto& scenes = model_.scenes().scenes;
    const auto count = scenes.size();
    const auto first = ui_.scene_first();
    const auto n = ui_.scenes_shown(count);
    std::vector<SceneGrid::Bar> bars;
    bars.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        const auto& sc = scenes[first + i];
        bars.push_back({str(ui::scene_number(first + i)), str(sc.contents.name), ui::mod_scene_value(model_, m, sc.id)});
    }
    // Lit: the current scene's bar (DEFAULT's with none); -1 off the page.
    const auto now = ui::current_scene_position(model_);
    int lit = 0;
    if (now) {
        lit = *now >= first && *now < first + n ? static_cast<int>(*now - first + 1) : -1;
    }
    // The touched bar (its page's), else the current scene and the value now.
    const float def = ui::mod_scene_default(model_, m);
    const auto pct = [](float v) { return juce::String(juce::roundToInt(v * 100.0f)) + "%"; };
    int touched = -1;
    juce::String note;
    if (scene_painter_.touched() == 0) {
        touched = 0;
        note = "DEFAULT" + dot_j() + pct(def);
    } else if (const auto pos = scene_painter_.touched_position(); pos && *pos >= first && *pos < first + n) {
        touched = static_cast<int>(*pos - first + 1);
        const auto v = ui::mod_scene_value(model_, m, scenes[*pos].id);
        note = str(ui::scene_bar_name(model_, *pos)) + dot_j() + (v ? pct(*v) : "UNSET " + pct(def));
    } else {
        note = (now ? "NOW " + str(ui::scene_bar_name(model_, *now)) : juce::String("NO SCENE")) + dot_j() +
               pct(view().output[m]);
    }
    scene_grid_->show(def, std::move(bars), lit, s.on, touched, note);
    const auto per = std::max<std::size_t>(1, ui_.scene_per_page());
    const auto pages = std::max<std::size_t>(1, (count + per - 1) / per);
    pager_->show(std::min(first / per, pages - 1), pages);
    pager_->set_dim(!s.on || pages <= 1);
}

std::optional<juce::Rectangle<int>> ModulatorsComponent::scene_bar_rect(std::size_t bar, bool with_label) const
{
    if (!scene_grid_->isVisible() || !editor_.isVisible()) {
        return std::nullopt;
    }
    const auto& g = scene_grid_->grid();
    if (bar >= g.count) {
        return std::nullopt;
    }
    const auto& r = g.bar[bar];
    const int top = with_label ? g.label.y : r.y;
    return getLocalArea(scene_grid_.get(), juce::Rectangle<int>(r.x, top, r.w, g.name[bar].bottom() - top));
}

std::optional<std::size_t> ModulatorsComponent::scene_bar_of(const ui::ModAction& a) const
{
    if (a.modulator != ui_.selected() || selected_settings().type != ModType::scene) {
        return std::nullopt;
    }
    if (a.kind == ui::ModAction::Kind::ctl && a.ctl == ui::ModCtl::scene_default) {
        return 0;
    }
    const auto first = ui_.scene_first();
    if (a.kind == ui::ModAction::Kind::scene && a.step >= first && a.step < first + ui_.scenes_shown(scene_count())) {
        return a.step - first + 1;
    }
    return std::nullopt;
}

ModulatorsComponent::~ModulatorsComponent() = default;

ModPart& ModulatorsComponent::part(Kind kind) noexcept
{
    if (kind == Kind::tile) {
        return *tiles_[ui_.selected()];
    }
    return *fixed_[static_cast<std::size_t>(kind) - 1];
}

void ModulatorsComponent::set_mapping(const engine::Mapping* mapping)
{
    mapping_ = mapping;
    learn_key_.clear();
    if (knob_mode_ != nullptr && knob_mode_->isVisible()) {
        refresh_knob_mode(); // issue #128: the choice shows the mapping's
    }
}

void ModulatorsComponent::set_height(ui::BottomHeight height)
{
    if (height != height_) {
        height_ = height;
        laid_key_.clear();
        if (isVisible()) {
            after_change();
        }
    }
}

void ModulatorsComponent::show_demo(const ui::ModulatorsDemo& demo)
{
    ui_.select(demo.selected);
    ui_.set_page(demo.page);
    ui_.set_targets_open(demo.targets); // issue #124: the list at 1280 x 220
    ui_.set_gate_open(demo.gate);       // issue #299
    ui_.scroll_targets(static_cast<int>(demo.target_first), engine::mod_assignment_capacity, 0); // clamped next frame
    after_change();
}

void ModulatorsComponent::visibilityChanged()
{
    if (isVisible()) {
        after_change();
    }
}

void ModulatorsComponent::resized()
{
    laid_key_.clear();
    if (isVisible()) {
        after_change();
    }
}

void ModulatorsComponent::tick(std::uint32_t, double)
{
    if (isVisible()) {
        after_change();
    }
}

void ModulatorsComponent::after_change()
{
    juce::String key;
    key << getWidth() << "x" << static_cast<int>(height_) << "|"
        << (height_ == ui::BottomHeight::normal ? static_cast<int>(ui_.page()) : 0);
    if (key != laid_key_) {
        laid_key_ = key;
        apply_layout();
    }
    // The editor's parts follow the selected modulator and its type.
    juce::String ed;
    ed << laid_key_ << "|" << static_cast<int>(ui_.selected()) << "|" << static_cast<int>(selected_settings().type);
    if (selected_settings().type == ModType::step) {
        ed << "|" << static_cast<int>(ui::step_count_of(selected_settings())); // the learn hits per step
    }
    if (selected_settings().type == ModType::scene) {
        // Issue #259: the page in view (the learn hits per bar).
        follow_scenes();
        ed << "|s" << static_cast<int>(scene_count()) << "," << static_cast<int>(ui_.scene_first()) << ","
           << static_cast<int>(ui_.scene_per_page());
    }
    // The target list (issue #124): the toggle, and the rows shown (their
    // learn hits).
    refresh_targets();
    ed << "|" << (targets_swapped() ? 1 : 0) << (gate_page() ? "g|" : "|") << static_cast<int>(rows_.size()) << ","
       << static_cast<int>(ui_.target_first());
    for (std::size_t i = ui_.target_first(); i < rows_.size() && i < ui_.target_first() + ui::mod_targets::max_rows; ++i) {
        ed << (rows_[i].per_track ? "p" : "g"); // SEL shown or not moves the slider's hit
        if (learning()) { // FROM's and TO's learn halves follow the handles (ADR 0188)
            ed << juce::roundToInt(rows_[i].assignment.from * 100.0f) << ","
               << juce::roundToInt(rows_[i].assignment.to * 100.0f);
        }
    }
    if (ed != editor_key_) {
        editor_key_ = ed;
        place_editor();
    }
    refresh();
    const auto lk = learn_key();
    if (lk != learn_key_) {
        learn_key_ = lk;
        apply_learn_mode();
        repaint();
    }
}

void ModulatorsComponent::apply_layout()
{
    layout_ = ui::layout_modulators(getWidth(), height_, ui_.page());
    for (std::size_t m = 0; m < engine::modulator_count; ++m) {
        place(*tiles_[m], layout_.tile[m], true);
    }
    place(part(Kind::info), layout_.info, true);
    place(part(Kind::page), layout_.page, true);
    place(part(Kind::height), layout_.height_tile, true);
    editor_key_.clear(); // place_editor next
    repaint();
}

void ModulatorsComponent::place_editor()
{
    const bool shown = editor_shown();
    const auto m = ui_.selected();
    const auto& s = selected_settings();
    const bool typed = s.type != ModType::none;
    // The type's columns (ENV: 5, issue #122; STEP: 3 and its grid, #123, #285).
    const bool step = s.type == ModType::step;
    const bool scene = s.type == ModType::scene; // issue #259: 1 column and its grid
    const bool gate = gate_page();               // issue #299: the GATE's settings in place of the type's
    if (shown) {
        layout_.ed = gate ? ui::layout_mod_gate_page(layout_.editor, height_)
                          : ui::layout_mod_editor(layout_.editor, height_, s.type);
    }
    const auto& E = layout_.ed;
    // 1280 x 220 (issue #124): the TARGETS toggle shows the list instead of
    // the scope, the controls and the grid.
    const bool swapped = targets_swapped();
    const bool body = shown && !swapped;
    const bool controls = ui::mod_type_has_controls(s.type) && body;
    // The parts in the editor's box (its own coordinates).
    place(editor_, layout_.editor, shown);
    const auto place_ed = [&](juce::Component& c, const ui::Rect& r, bool visible) {
        place(c, {r.x - layout_.editor.x, r.y - layout_.editor.y, r.w, r.h}, visible);
    };
    place_ed(part(Kind::ed_name), E.name, shown);
    place_ed(part(Kind::ed_summary), E.summary, shown);
    place_ed(part(Kind::scope), E.scope, body);
    place_ed(part(Kind::ed_note), E.controls, body && !ui::mod_type_has_controls(s.type));
    place_ed(*list_, targets_rect(), shown);
    place_ed(*grid_, E.grid, body && step && !gate);
    place_ed(*scene_grid_, E.grid, body && scene && !gate);
    place_ed(*pager_, E.choice[0], body && scene && !gate);
    place_ed(part(Kind::ed_gate), E.gate, gate_tile_shown());
    for (std::size_t i = 0; i < types_.size(); ++i) {
        place_ed(*types_[i], E.types[i], shown);
        // Seven squares at 1280 are 44 px: the names a size smaller there.
        types_[i]->set_text_height(E.types[i].w < 52 ? 12.0f : 15.0f);
    }
    place_ed(*clear_, E.clear, shown && typed);
    if (m != shown_selected_) {
        clear_->reset(); // an armed CLEAR doesn't follow to another modulator
        painter_.reset(); // nor the touched step
        scene_painter_.reset(); // nor the touched bar
        bin_.cancel();    // nor an armed target bin (issue #124)
        shown_selected_ = m;
    }
    for (std::size_t c = 0; c < ui::mod_ctl_count; ++c) {
        if (choices_[c] != nullptr) {
            choices_[c]->setVisible(false);
        }
        if (knobs_[c] != nullptr) {
            knobs_[c]->setVisible(false);
        }
    }
    if (controls) {
        // Each row's controls in its places: choice tiles or tile knobs (ENV's
        // Track is a knob in the top row).
        const auto row = [&](std::span<const ui::ModCtl> ctls, const auto& rects) {
            for (std::size_t i = 0; i < ctls.size() && i < rects.size(); ++i) {
                const auto c = static_cast<std::size_t>(ctls[i]);
                if (knobs_[c] != nullptr) {
                    place_ed(*knobs_[c], rects[i], true);
                    knobs_[c]->set_knob_action(ui::mod_action_name({ui::ModAction::Kind::ctl, m, ctls[i]})); // issue #131
                } else {
                    place_ed(*choices_[c], rects[i], true);
                    choices_[c]->set_mod_action(ui::mod_action_name({ui::ModAction::Kind::ctl, m, ctls[i]})); // issue #301
                }
            }
        };
        const auto rows = gate ? ui::mod_gate_rows() : ui::mod_type_rows(s.type);
        row(rows.top, E.choice);
        row(rows.bottom, E.knob);
    }
    // Issue #128: MACRO's Knob choice; below, after Value and Smooth (issue
    // #441: the top row is the inputs' and the Op).
    place_ed(*knob_mode_, E.knob[2], controls && s.type == ModType::macro && !gate);
    refresh_editor(true);
    build_hits();
    apply_learn_mode();
}

void ModulatorsComponent::refresh_editor(bool force)
{
    if (!editor_shown()) {
        return;
    }
    const auto& s = selected_settings();
    for (std::size_t i = 0; i < types_.size(); ++i) {
        types_[i]->set_selected(s.type == ui::mod_editor_types[i]);
    }
    if (s.type == ModType::step && grid_->isVisible()) {
        // The grid: its values, count, the playing step (each frame; it
        // repaints only the columns that changed).
        std::array<float, engine::step_max_count> values{};
        for (std::size_t i = 0; i < values.size(); ++i) {
            values[i] = s.values[engine::step_value_setting(i)];
        }
        grid_->show(values, ui::step_count_of(s), view().step[ui_.selected()], s.on, painter_.touched());
    }
    if (s.type == ModType::scene && scene_grid_->isVisible()) {
        show_scene_grid(); // issue #259 (each frame; it repaints only on a change)
    }
    if (knob_mode_->isVisible()) {
        refresh_knob_mode(); // issue #128 (cheap: repaints only on a change)
    }
    const bool same = s.type == shown_.type && s.on == shown_.on && s.values == shown_.values;
    if (same && !force) {
        return;
    }
    shown_ = s;
    const auto show_choice = [&](ui::ModCtl ctl) {
        auto& tile = *choices_[static_cast<std::size_t>(ctl)];
        tile.set_dim(!s.on || ui::mod_ctl_dim(ctl, s));
        tile.set_index(ui::mod_ctl_index(ctl, s));
    };
    const auto show_knob = [&](ui::ModCtl ctl) {
        auto& k = *knobs_[static_cast<std::size_t>(ctl)];
        k.set_dim(!s.on || ui::mod_ctl_dim(ctl, s));
        const auto spec = ui::mod_ctl_spec(ctl, s);
        if (spec.min != k.spec().min || spec.max != k.spec().max || spec.unit != k.spec().unit ||
            spec.decimals != k.spec().decimals || spec.def != k.spec().def) {
            k.set_spec(spec); // LFO Rate: synced steps or FREE Hz
        }
        if (!k.dragging()) {
            k.set_value(ui::mod_ctl_value(ctl, s));
        }
        k.repaint(); // the readout may follow other settings (Rate with Feel)
    };
    if (gate_page()) { // issue #299
        std::ranges::for_each(ui::mod_gate_rows().top, show_choice);
        std::ranges::for_each(ui::mod_gate_rows().bottom, show_knob);
        return;
    }
    std::ranges::for_each(ui::mod_type_choices(s.type), show_choice);
    std::ranges::for_each(ui::mod_type_knobs(s.type), show_knob);
}

bool ModulatorsComponent::jumps(std::size_t modulator) const noexcept
{
    return mapping_ != nullptr && ui::macro_jumps(*mapping_, modulator);
}

juce::String ModulatorsComponent::tile_type(std::size_t modulator) const
{
    const auto& s = view().settings[modulator];
    auto type = str(ui::mod_type_name(s.type));
    if (const auto k = ui::knob_of_macro(view().settings, modulator)) {
        type << " " << str(ui::macro_knob_label(*k)); // issue #128: the knob it is on
    }
    return type;
}

int ModulatorsComponent::hint_key(std::size_t modulator, int length) const
{
    const auto hint = pickup_hint ? pickup_hint(modulator) : std::nullopt;
    return hint ? static_cast<int>(std::lround(*hint * static_cast<float>(length))) : -1;
}

void ModulatorsComponent::refresh_knob_mode()
{
    // Issue #128: the mapping's PICKUP / JUMP; struck for a MACRO with no
    // knob (the 9th or later).
    const auto m = ui_.selected();
    const auto& s = selected_settings();
    if (mapping_ != nullptr) {
        knob_mode_->set_index(jumps(m) ? 1 : 0);
    }
    knob_mode_->set_dim(!s.on);
    knob_mode_->set_struck(ui::knob_of_macro(view().settings, m) ? juce::String() : juce::String("NO K1-K8"));
}

juce::String ModulatorsComponent::look_of(const ModPart& part) const
{
    const auto& v = view();
    juce::String k;
    k << part.getWidth() << "x" << part.getHeight() << "|" << static_cast<int>(height_) << "|";
    switch (part.kind()) {
    case Kind::tile: {
        const auto m = static_cast<std::size_t>(part.index());
        const auto& s = v.settings[m];
        k << (ui_.selected() == m ? 1 : 0) << static_cast<int>(s.type);
        if (s.type == ModType::none) {
            break;
        }
        k << (s.on ? 1 : 0) << (ui::mod_gate_on(s) ? "g" : "") << static_cast<int>(v.targets[m]) << "|"
          << str(ui::mod_tile_line(model_, m)) << "|";
        if (layout_.mini) {
            k << ui::output_bar_fill(v.output[m], part.getWidth() - 8);
        } else {
            k << static_cast<juce::int64>(v.traces[m].revision()) << ","
              << ui::output_bar_fill(v.output[m], part.getHeight() - ui::mods::zone - 26);
        }
        if (s.type == ModType::macro) { // issue #128: its knob, the PICKUP marker
            k << "|" << tile_type(m) << "|" << hint_key(m, layout_.mini ? part.getWidth() - 8 : part.getHeight() - ui::mods::zone - 26);
        }
        break;
    }
    case Kind::info: k << static_cast<int>(ui::mod_typed_count(v)) << "," << static_cast<int>(v.assignments); break;
    case Kind::page: k << static_cast<int>(ui_.page()); break;
    case Kind::height: break;
    case Kind::ed_name:
    case Kind::ed_summary:
    case Kind::ed_note: {
        const auto m = ui_.selected();
        const auto& s = v.settings[m];
        k << static_cast<int>(m) << static_cast<int>(s.type) << (s.on ? 1 : 0) << static_cast<int>(v.targets[m]);
        if (part.kind() == Kind::ed_summary) {
            k << "|" << str(ui::modulator_summary(s));
        }
        if (part.kind() == Kind::ed_name) {
            k << "|" << (layout_.ed.targets_swap.empty() ? 0 : 1) << (ui_.targets_open() ? 1 : 0); // the TARGETS toggle
        }
        break;
    }
    case Kind::scope: {
        // Repainted at the trace's 30 Hz: its revision, the newest point.
        const auto m = ui_.selected();
        const auto& s = v.settings[m];
        k << static_cast<int>(m) << static_cast<int>(s.type) << (s.on ? 1 : 0) << "|"
          << static_cast<juce::int64>(v.traces[m].revision());
        if (const auto lines = ui::mod_gate_lines(s)) { // issue #299
            k << "|" << lines->low << "," << lines->high;
        }
        break;
    }
    case Kind::ed_gate: {
        const auto& s = selected_settings();
        k << (s.on ? 1 : 0) << (ui::mod_gate_on(s) ? 1 : 0) << (gate_page() ? 1 : 0);
        break;
    }
    }
    return k;
}

void ModulatorsComponent::refresh()
{
    part(Kind::ed_gate).setVisible(gate_tile_shown()); // CLEAR armed or back (issue #299)
    for (auto& t : tiles_) {
        if (t->isVisible()) {
            t->set_look(look_of(*t));
        }
    }
    for (auto& p : fixed_) {
        if (p->isVisible()) {
            p->set_look(look_of(*p));
        }
    }
    refresh_editor(false);
    show_targets();
}

// ---------------------------------------------------------------------------
// Gestures

void ModulatorsComponent::part_released(const ModPart& part, ui::PressGesture::Release release, juce::Point<int> at)
{
    if (release == ui::PressGesture::Release::long_press && part.kind() == Kind::tile &&
        ui::mod_tile_zone(part.getWidth(), part.getHeight(), layout_.mini, at.x, at.y) != ui::ModZone::asn) {
        release = ui::PressGesture::Release::tap; // only ASN has a long press (issue #127): a slow tap
    }
    if (release != ui::PressGesture::Release::tap) {
        return;
    }
    switch (part.kind()) {
    case Kind::tile: {
        const auto m = static_cast<std::size_t>(part.index());
        const auto zone = ui::mod_tile_zone(part.getWidth(), part.getHeight(), layout_.mini, at.x, at.y);
        (void)ui::tap_modulator(model_, ui_, m, zone);
        if (zone == ui::ModZone::asn && on_asn) {
            on_asn(m); // issue #125: assign mode latches (or ends, or switches)
        }
        if (layout_.mini && zone == ui::ModZone::body && on_unfold) {
            on_unfold(); // a tap on a mini tile opens the row at 220, on its page
        }
        break;
    }
    case Kind::page: ui_.next_page(); break;
    case Kind::height:
        if (on_height) {
            on_height();
        }
        break;
    case Kind::ed_name:
        if (!layout_.ed.targets_swap.empty()) {
            ui_.toggle_targets(); // 1280 x 220 (issue #124): the list instead of the controls, or back
            bin_.cancel();
        }
        break;
    case Kind::ed_gate: // issue #299: the GATE's page, or back
        ui_.toggle_gate();
        bin_.cancel();
        break;
    default: break; // the editor's other painted parts take no taps
    }
    after_change();
}

void ModulatorsComponent::part_long_pressed(const ModPart& part, juce::Point<int> at)
{
    if (part.kind() != Kind::tile) {
        return;
    }
    const auto m = static_cast<std::size_t>(part.index());
    if (ui::mod_tile_zone(part.getWidth(), part.getHeight(), layout_.mini, at.x, at.y) != ui::ModZone::asn) {
        return;
    }
    (void)ui::tap_modulator(model_, ui_, m, ui::ModZone::asn); // selects, as a tap does
    if (on_asn_hold) {
        on_asn_hold(m); // one-shot assign mode
    }
    after_change();
}

void ModulatorsComponent::perform(const ui::ModAction& action, const engine::AppAction& app)
{
    if (app.continuous && action.kind == ui::ModAction::Kind::target) {
        (void)ui::perform_mod_target_value(model_, ui_, action, app.value); // a row's FROM / TO (issue #124, ADR 0188)
    } else if (app.continuous) {
        (void)ui::perform_mod_value(model_, action, app.value); // an editor's knob (issue #121)
    } else if (action.kind == ui::ModAction::Kind::asn && on_asn_pad) {
        if (app.pressed) {
            (void)ui::perform_mod_action(model_, ui_, action); // selects
        }
        on_asn_pad(action.modulator, app.pressed); // issue #127: held, a turned knob assigns
    } else if (action.kind == ui::ModAction::Kind::pickup) {
        // Issue #128: a learned press toggles a MACRO's PICKUP / JUMP.
        if (app.pressed && action.modulator < engine::modulator_count &&
            view().settings[action.modulator].type == ModType::macro && on_macro_jump) {
            on_macro_jump(action.modulator, !jumps(action.modulator));
        }
    } else if (app.pressed) {
        (void)ui::perform_mod_action(model_, ui_, action);
        if (action.kind == ui::ModAction::Kind::asn && on_asn) {
            on_asn(action.modulator); // issue #125: a learned ASN latches too
        }
    }
    if (isVisible()) {
        after_change();
    }
}

std::optional<float> ModulatorsComponent::knob_normal(const ui::ModAction& action) const
{
    if (action.kind == ui::ModAction::Kind::target) {
        return ui::mod_target_normal(model_, ui_, action); // a row's FROM / TO (issue #124, ADR 0188)
    }
    return ui::mod_knob_normal(model_, action);
}

// ---------------------------------------------------------------------------
// MIDI learn

void ModulatorsComponent::build_hits()
{
    hits_.clear();
    using K = ui::ModAction::Kind;
    const auto add = [&](const ui::Rect& r, const std::string& name) {
        if (!r.empty()) {
            hits_.push_back({r, name});
        }
    };
    for (std::size_t m = 0; m < engine::modulator_count; ++m) {
        const auto& t = layout_.tile[m];
        if (t.empty()) {
            continue;
        }
        const auto z = ui::mod_tile_zones(t.w, t.h, layout_.mini);
        const auto at = [&](const ui::Rect& r) { return ui::Rect{t.x + r.x, t.y + r.y, r.w, r.h}; };
        if (!layout_.mini) {
            add(at(z.on), action(K::on, m));
        }
        add(at(z.asn), action(K::asn, m));
        add(layout_.mini ? at(z.body) : t, action(K::select, m)); // after ON and ASN: the rest of the tile
    }
    add(layout_.page, ui::mod_action_name({K::page, 0}));
    if (editor_shown() && selected_settings().type != ModType::none) {
        add(layout_.ed.gate, ui::mod_action_name({K::gate_page, 0})); // issue #299
    }
    // The editor's controls (issue #121), by the selected modulator.
    for (std::size_t c = 0; c < ui::mod_ctl_count; ++c) {
        const juce::Component* ctl = choices_[c] != nullptr ? static_cast<const juce::Component*>(choices_[c].get())
                                                            : knobs_[c].get();
        if (ctl != nullptr && ctl->isVisible()) {
            const auto b = ctl->getBounds() + editor_.getPosition(); // in the tab
            add({b.getX(), b.getY(), b.getWidth(), b.getHeight()},
                ui::mod_action_name({K::ctl, ui_.selected(), static_cast<ui::ModCtl>(c)}));
        }
    }
    if (knob_mode_->isVisible()) { // issue #128: MACRO's Knob choice
        const auto b = knob_mode_->getBounds() + editor_.getPosition();
        add({b.getX(), b.getY(), b.getWidth(), b.getHeight()}, ui::mod_action_name({K::pickup, ui_.selected()}));
    }
    // STEP's steps (issue #123): each shown step's column, a value action.
    if (grid_->isVisible()) {
        const auto g = ui::layout_step_grid({0, 0, grid_->getWidth(), grid_->getHeight()},
                                            ui::step_count_of(selected_settings()));
        const auto o = grid_->getPosition() + editor_.getPosition();
        for (std::size_t i = 0; i < g.count; ++i) {
            const auto& r = g.step[i];
            add({r.x + o.x, r.y + o.y, r.w, r.h}, ui::mod_action_name({K::step, ui_.selected(), ui::ModCtl::count, i}));
        }
    }
    // SCENE's bars (issue #259): DEFAULT's is its Default knob, each scene's
    // a value action by position; PAGE's halves, presses.
    if (scene_grid_->isVisible()) {
        const auto g = ui::layout_scene_grid({0, 0, scene_grid_->getWidth(), scene_grid_->getHeight()},
                                             ui_.scenes_shown(scene_count()));
        const auto o = scene_grid_->getPosition() + editor_.getPosition();
        for (std::size_t i = 0; i < g.count; ++i) {
            const auto& r = g.bar[i];
            const auto name = i == 0 ? ui::mod_action_name({K::ctl, ui_.selected(), ui::ModCtl::scene_default})
                                     : ui::mod_action_name({K::scene, ui_.selected(), ui::ModCtl::count,
                                                            ui_.scene_first() + i - 1});
            add({r.x + o.x, r.y + o.y, r.w, g.name[i].bottom() - r.y}, name);
        }
    }
    if (pager_->isVisible()) {
        const auto o = pager_->getPosition() + editor_.getPosition();
        for (const int d : {-1, 1}) {
            const auto r = pager_->half(d) + o;
            add({r.getX(), r.getY(), r.getWidth(), r.getHeight()},
                ui::mod_action_name({K::scene_page, 0, ui::ModCtl::count, d < 0 ? 0u : 1u}));
        }
    }
    // The TARGETS toggle (1280 x 220) and the rows' FROM / TO (ADR 0188), by
    // row of the selected modulator.
    if (editor_shown() && !layout_.ed.targets_swap.empty()) {
        add(layout_.ed.name, ui::mod_action_name({K::targets, 0}));
    }
    if (list_->isVisible()) {
        const auto o = list_->getPosition() + editor_.getPosition();
        const auto L = ui::layout_mod_target_list({0, 0, list_->getWidth(), list_->getHeight()});
        const auto first = ui_.target_first();
        for (std::size_t i = 0; i < L.fit && first + i < rows_.size(); ++i) {
            // FROM and TO (ADR 0188): the slider zone split between the handles.
            const auto R = ui::layout_mod_target_row(L.row[i], ui::mod_target_sel_shown(height_, rows_[first + i]));
            const auto halves = ui::mod_range_learn_halves(R.track, R.slider, ui::mod_range_of(rows_[first + i].assignment));
            ui::ModAction a;
            a.kind = K::target;
            a.row = first + i;
            for (const auto h : {ui::ModHandle::from, ui::ModHandle::to}) {
                const auto& r = h == ui::ModHandle::from ? halves.from : halves.to;
                a.handle = h;
                add({r.x + o.x, r.y + o.y, r.w, r.h}, ui::mod_action_name(a));
            }
        }
    }
}

std::optional<juce::Rectangle<int>> ModulatorsComponent::knob_rect(const std::string& action) const
{
    const auto a = ui::parse_mod_action(action);
    if (a && a->kind == ui::ModAction::Kind::target && list_->isVisible() && editor_.isVisible()) {
        // A shown row's FROM or TO handle (issue #124, ADR 0188).
        const auto first = list_->first();
        if (a->row < first || a->row - first >= list_->shown_rows()) {
            return std::nullopt;
        }
        const auto R = list_->row_layout(a->row - first);
        const auto& as = list_->shown(a->row - first).row.assignment;
        const auto r = ui::mod_range_handle_rect(R.track, R.slider, a->handle == ui::ModHandle::from ? as.from : as.to);
        return getLocalArea(list_.get(), juce::Rectangle<int>(r.x, r.y, r.w, r.h));
    }
    if (a) {
        if (const auto bar = scene_bar_of(*a)) {
            return scene_bar_rect(*bar, false); // issue #259: SCENE's bar in view
        }
    }
    if (!a || a->kind != ui::ModAction::Kind::step || a->modulator != ui_.selected() || !grid_->isVisible() ||
        !editor_.isVisible()) {
        return std::nullopt;
    }
    const auto& g = grid_->grid();
    if (a->step >= g.count) {
        return std::nullopt;
    }
    const auto& r = g.step[a->step];
    return getLocalArea(grid_.get(), juce::Rectangle<int>(r.x, r.y, r.w, r.h));
}

std::vector<ui::KnobPanel> ModulatorsComponent::knob_panels() const
{
    // Issue #238 (ADR 0275): the open modulator's settings; issue #242 (ADR
    // 0279): its type and its choices with them.
    const auto m = ui_.selected();
    // SCENE (issue #259): the bars of the page in view.
    auto p = ui::mod_knob_panel(m, selected_settings(), ui_.scene_first(), ui_.scenes_shown(scene_count()),
                                gate_page()); // issue #299: the GATE's page
    if (p.controls.empty()) {
        return {};
    }
    if (editor_shown() && editor_.isVisible()) {
        const auto& e = layout_.editor;
        p.areas.push_back(ui::Rect{e.x - 2, e.y - 2, e.w + 4, e.h + 4}); // in the gap and the pad round it
        const auto eo = editor_.getPosition();
        const auto go = grid_->getPosition() + eo;
        const auto& g = grid_->grid();
        const auto shown = [&](const juce::Component* c) {
            if (c == nullptr || !c->isVisible()) {
                return ui::Rect{};
            }
            const auto b = c->getBounds() + eo;
            return ui::Rect{b.getX(), b.getY(), b.getWidth(), b.getHeight()};
        };
        p.control_rects.reserve(p.controls.size());
        for (const auto& name : p.controls) {
            ui::Rect r;
            if (const auto a = ui::parse_mod_action(name)) {
                using K = ui::ModAction::Kind;
                if (const auto bar = scene_bar_of(*a)) {
                    // SCENE's DEFAULT and scene bars (issue #259): from the
                    // label line down, as STEP's steps.
                    if (const auto b = scene_bar_rect(*bar, true)) {
                        r = {b->getX(), b->getY(), b->getWidth(), b->getHeight()};
                    }
                } else if (a->kind == K::ctl && a->ctl < ui::ModCtl::count) {
                    const auto c = static_cast<std::size_t>(a->ctl);
                    // A tile knob, or a choice tile (its tag in the label row).
                    r = shown(knobs_[c] != nullptr ? static_cast<const juce::Component*>(knobs_[c].get())
                                                   : choices_[c].get());
                } else if (a->kind == K::pickup) {
                    r = shown(knob_mode_.get()); // issue #128: MACRO's Knob
                } else if (a->kind == K::type) {
                    // The squares' row: the tag on the last square's top
                    // right corner, above its centred name.
                    juce::Rectangle<int> row;
                    for (const auto& t : types_) {
                        if (t->isVisible()) {
                            row = row.isEmpty() ? t->getBounds() : row.getUnion(t->getBounds());
                        }
                    }
                    if (!row.isEmpty()) {
                        row += eo;
                        r = {row.getX(), row.getY(), row.getWidth(), row.getHeight()};
                    }
                } else if (a->kind == K::step && grid_->isVisible() && a->step < g.count) {
                    const auto& s = g.step[a->step]; // from the label line down: the tag sits in it
                    r = {s.x + go.x, g.label.y + go.y, s.w, s.bottom() - g.label.y};
                }
            }
            p.control_rects.push_back(r);
        }
    }
    return {std::move(p)};
}

std::optional<int> ModulatorsComponent::choice_index(const ui::ModAction& action) const
{
    using K = ui::ModAction::Kind;
    if (action.modulator >= engine::modulator_count) {
        return std::nullopt;
    }
    const auto& s = view().settings[action.modulator];
    switch (action.kind) {
    case K::type:
        for (std::size_t i = 0; i < ui::mod_editor_types.size(); ++i) {
            if (ui::mod_editor_types[i] == s.type) {
                return static_cast<int>(i);
            }
        }
        return std::nullopt; // empty
    case K::ctl:
        if (action.ctl >= ui::ModCtl::count || !ui::mod_ctl_is_choice(action.ctl) ||
            !ui::mod_ctl_fits(action.ctl, s.type)) {
            return std::nullopt;
        }
        return ui::mod_ctl_index(action.ctl, s);
    case K::pickup:
        if (s.type != ModType::macro) {
            return std::nullopt;
        }
        return jumps(action.modulator) ? 1 : 0;
    default: return std::nullopt;
    }
}

void ModulatorsComponent::set_choice(const ui::ModAction& action, int option)
{
    using K = ui::ModAction::Kind;
    if (action.modulator >= engine::modulator_count || !choice_index(action)) {
        return; // not one, or not of its type now
    }
    switch (action.kind) {
    case K::type: {
        const auto n = static_cast<int>(ui::mod_editor_types.size());
        (void)ui::set_mod_type(model_, action.modulator,
                               ui::mod_editor_types[static_cast<std::size_t>(std::clamp(option, 0, n - 1))]);
        break;
    }
    case K::ctl: {
        const auto n = static_cast<int>(ui::mod_ctl_choices(action.ctl).size());
        (void)ui::set_mod_choice(model_, action.modulator, action.ctl, std::clamp(option, 0, n - 1));
        break;
    }
    case K::pickup:
        if (on_macro_jump && (option != 0) != jumps(action.modulator)) {
            on_macro_jump(action.modulator, option != 0); // the frame writes the mapping
        }
        if (action.modulator == ui_.selected()) {
            refresh_knob_mode();
        }
        break;
    default: return;
    }
    if (isVisible()) {
        after_change();
    }
}

// ---------------------------------------------------------------------------
// Assign mode (issue #125)

std::vector<juce::Rectangle<int>> ModulatorsComponent::assign_pass_rects() const
{
    std::vector<juce::Rectangle<int>> out;
    for (std::size_t m = 0; m < engine::modulator_count; ++m) {
        if (!layout_.tile[m].empty()) {
            out.push_back(to_juce(layout_.tile[m]));
        }
    }
    for (const auto& r : {layout_.page, layout_.height_tile}) {
        if (!r.empty()) {
            out.push_back(to_juce(r));
        }
    }
    if (gate_tile_shown()) {
        out.push_back(to_juce(layout_.ed.gate)); // issue #299: to reach the GATE's settings
    }
    return out;
}

std::optional<juce::Rectangle<int>> ModulatorsComponent::asn_rect(std::size_t modulator) const
{
    if (modulator >= engine::modulator_count || layout_.tile[modulator].empty()) {
        return std::nullopt;
    }
    const auto& t = layout_.tile[modulator];
    const auto z = ui::mod_tile_zones(t.w, t.h, layout_.mini).asn;
    return juce::Rectangle<int>(t.x + z.x, t.y + z.y, z.w, z.h);
}

std::vector<std::pair<std::string, juce::Rectangle<int>>> ModulatorsComponent::assign_extra() const
{
    std::vector<std::pair<std::string, juce::Rectangle<int>>> out;
    if (const auto r = scene_bar_rect(0, false)) {
        // SCENE's DEFAULT (issue #259): a setting, so a target; the scenes'
        // own values aren't settings.
        out.emplace_back(ui::mod_action_name({ui::ModAction::Kind::ctl, ui_.selected(), ui::ModCtl::scene_default}), *r);
    }
    if (!grid_->isVisible() || !editor_.isVisible()) {
        return out;
    }
    const auto& g = grid_->grid();
    for (std::size_t i = 0; i < g.count; ++i) {
        const auto& r = g.step[i];
        out.emplace_back(ui::mod_action_name({ui::ModAction::Kind::step, ui_.selected(), ui::ModCtl::count, i}),
                         getLocalArea(grid_.get(), juce::Rectangle<int>(r.x, r.y, r.w, r.h)));
    }
    return out;
}

juce::String ModulatorsComponent::learn_tag(const std::string& name) const
{
    if (mapping_ != nullptr) {
        if (const auto tag = ui::learned_tag(*mapping_, name)) {
            return str(*tag);
        }
    }
    return {};
}

juce::String ModulatorsComponent::learn_key() const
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

void ModulatorsComponent::apply_learn_mode()
{
    const bool learn = learning();
    // The tags, looked up once (not per paint: a scan of the mapping per hit).
    for (auto& h : hits_) {
        h.tag = learn ? learn_tag(h.action) : juce::String();
    }
    for (auto* c : getChildren()) {
        c->setInterceptsMouseClicks(!learn, !learn);
    }
    editor_.setInterceptsMouseClicks(false, !learn); // its parts take taps (not while learning)
    part(Kind::info).setInterceptsMouseClicks(false, false);
    for (const auto k : {Kind::ed_summary, Kind::scope, Kind::ed_note}) {
        part(k).setInterceptsMouseClicks(false, false);
    }
    // The number takes taps where it is the TARGETS toggle (issue #124).
    part(Kind::ed_name).setInterceptsMouseClicks(!learn && !layout_.ed.targets_swap.empty(), false);
}

void ModulatorsComponent::mouseDown(const juce::MouseEvent& e)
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

void ModulatorsComponent::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
}

void ModulatorsComponent::paintOverChildren(juce::Graphics& g)
{
    if (!learning()) {
        return;
    }
    std::vector<LearnBox> boxes;
    boxes.reserve(hits_.size());
    for (const auto& h : hits_) {
        boxes.push_back(learn_box_of(to_juce(h.rect), h.tag, learn_->marked() == h.action));
    }
    draw_learn_boxes(g, boxes);
}

void ModulatorsComponent::paint_tile(juce::Graphics& g, const ModPart& part) const
{
    const auto r = part.getLocalBounds();
    const auto& v = view();
    const auto m = static_cast<std::size_t>(part.index());
    const auto& s = v.settings[m];
    const bool selected = ui_.selected() == m;
    const bool mini = layout_.mini;
    const auto lav = theme::lavender;
    g.fillAll(theme::background);

    if (s.type == ModType::none) {
        // An empty slot: a dashed "+ M3"; a tap adds an LFO.
        const auto ink = selected ? lav : theme::dim(lav);
        g.setColour(ink);
        theme::dashed_frame(g, r.toFloat().reduced(0.5f), 4.0f, 3.0f, selected ? 2.0f : 1.0f);
        const auto name = "+ " + str(ui::mod_slot_name(m));
        if (mini) {
            g.setFont(theme::font(13.0f));
            text_cache::draw_fitted(g, name, r.reduced(3), juce::Justification::centred, 1, 0.6f, ink);
        } else {
            auto a = r.reduced(6, 0).withSizeKeepingCentre(r.getWidth() - 12, 40);
            g.setFont(theme::font(18.0f));
            text_cache::draw(g, name, a.removeFromTop(24), juce::Justification::centred, false, ink);
            g.setFont(theme::font(10.0f));
            text_cache::draw(g, "TAP TO ADD LFO", a, juce::Justification::centred, false, ink);
        }
        return;
    }

    // The selected tile is the only filled one (0064); off: 40%.
    const auto body = s.on ? lav : theme::dim(lav);
    juce::Colour ink = body;
    if (selected) {
        g.setColour(body);
        g.fillRect(r);
        ink = theme::background;
    } else {
        theme::draw_frame(g, r, body);
    }
    const auto faint = selected ? theme::background.withAlpha(0.45f) : theme::dim(body);
    const auto name = str(ui::mod_slot_name(m));
    const auto type = tile_type(m);
    const auto hint = pickup_hint ? pickup_hint(m) : std::nullopt; // issue #128
    const auto targets = str(ui::mod_targets_text(v.targets[m]));
    const bool gated = ui::mod_gate_on(s); // issue #299: the mark, a filled box
    const auto mark = [&](juce::Rectangle<int> box, const juce::String& text) {
        g.setColour(ink);
        g.fillRect(box);
        g.setFont(theme::font(10.0f));
        text_cache::draw(g, text, box, juce::Justification::centred, false, selected ? body : theme::background);
    };

    if (mini) {
        // Number and type, the live bar, ASN with its count.
        auto a = r.reduced(4, 3);
        auto head = a.removeFromTop(15);
        if (gated) {
            mark(head.removeFromRight(11).withSizeKeepingCentre(11, 13), "G");
            head.removeFromRight(2);
        }
        g.setFont(theme::font(12.0f));
        text_cache::draw_fitted(g, name + " " + type, head, juce::Justification::centredLeft, 1, 0.6f, ink);
        a.removeFromTop(3);
        const auto bar = a.removeFromTop(8);
        g.setColour(faint);
        g.drawRect(bar, 1);
        g.setColour(ink);
        g.fillRect(bar.withWidth(ui::output_bar_fill(v.output[m], bar.getWidth())));
        if (hint) { // issue #128: the knob's place, hollow, until it picks the value up
            const int x = bar.getX() + static_cast<int>(std::lround(*hint * static_cast<float>(bar.getWidth())));
            g.setColour(ink);
            g.drawRect(juce::Rectangle<int>(x - 3, bar.getY() - 3, 6, bar.getHeight() + 6), 2);
        }
        const auto asn = r.withTop(r.getBottom() - ui::mods::mini_asn_h);
        g.setColour(faint);
        g.fillRect(asn.getX() + 3, asn.getY(), asn.getWidth() - 6, 1);
        g.setFont(theme::font(10.0f));
        text_cache::draw(g, "ASN " + targets, asn, juce::Justification::centred, false, ink);
        return;
    }

    // The shapes first, then the texts (issue #121: the renderer then
    // switches between fills and text images once per tile, not per line).
    // The ON square (its zone: the top left 44 px).
    const juce::Rectangle<int> square(12, 12, 20, 20);
    g.setColour(ink);
    if (s.on) {
        g.fillRect(square);
    } else {
        g.drawRect(square, 1);
    }
    // ASN's box (the top right 44 px).
    const int zone = ui::mods::zone;
    const juce::Rectangle<int> asn(r.getWidth() - zone + 4, 4, zone - 8, zone - 8);
    g.drawRect(asn, 1);
    // The trace and the output bar.
    const int top = zone + 20;
    const juce::Rectangle<int> bar(r.getWidth() - 14, top, 8, r.getHeight() - top - 6);
    const juce::Rectangle<int> box(6, top, bar.getX() - 6 - 6, bar.getHeight());
    g.setColour(faint);
    g.fillRect(box.getX(), box.getBottom() - 1, box.getWidth(), 1); // the 0 line
    g.drawRect(bar, 1);
    const int fill = ui::output_bar_fill(v.output[m], bar.getHeight());
    g.setColour(ink);
    g.fillRect(bar.withTop(bar.getBottom() - fill));
    if (hint) { // issue #128: the knob's place, hollow, until it picks the value up
        const int y = bar.getBottom() - static_cast<int>(std::lround(*hint * static_cast<float>(bar.getHeight())));
        g.drawRect(juce::Rectangle<int>(bar.getX() - 4, y - 3, bar.getWidth() + 8, 6), 2);
    }
    draw_trace(g, v.traces[m], box, ink);
    // Number and type.
    g.setFont(theme::font(16.0f));
    text_cache::draw(g, name, juce::Rectangle<int>(zone, 5, r.getWidth() - 2 * zone, 19), juce::Justification::centredLeft,
                     false, ink);
    g.setFont(theme::font(11.0f));
    text_cache::draw_fitted(g, type, juce::Rectangle<int>(zone, 24, r.getWidth() - 2 * zone, 14),
                            juce::Justification::centredLeft, 1, 0.6f, ink);
    // ASN with its target count.
    g.setFont(theme::font(9.0f));
    text_cache::draw(g, "ASN", asn.withHeight(13).translated(0, 2), juce::Justification::centred, false, ink);
    g.setFont(theme::font(15.0f));
    text_cache::draw(g, targets, asn.withTrimmedTop(14), juce::Justification::centred, false, ink);
    // The key settings (SCENE, issue #259: the current scene and the value now).
    juce::Rectangle<int> line(6, zone + 2, r.getWidth() - 12, 14);
    if (gated) {
        mark(line.removeFromRight(32), "GATE");
        line.removeFromRight(4);
    }
    g.setFont(theme::font(11.0f));
    text_cache::draw_fitted(g, str(ui::mod_tile_line(model_, m)), line, juce::Justification::centredLeft, 1, 0.6f, ink);
}

void ModulatorsComponent::paint_part(juce::Graphics& g, const ModPart& part) const
{
    if (part.kind() == Kind::tile) {
        paint_tile(g, part);
        return;
    }
    g.fillAll(theme::background);
    const auto r = part.getLocalBounds();
    const auto& v = view();
    const auto lav = theme::lavender;
    const auto dimv = theme::dim(lav);
    switch (part.kind()) {
    case Kind::tile: break;
    case Kind::info: {
        auto a = r.reduced(2, 2);
        g.setFont(theme::font(10.0f));
        text_cache::draw(g, "BANK", a.removeFromTop(14), juce::Justification::centredLeft, false, dimv);
        g.setFont(theme::font(13.0f));
        text_cache::draw_fitted(g, str(ui::mod_bank_text(v)), a.removeFromTop(18), juce::Justification::centredLeft, 1,
                                0.6f, lav);
        g.setFont(theme::font(10.0f));
        text_cache::draw_fitted(g, juce::String(static_cast<int>(v.assignments)) + " TGT", a.removeFromTop(14),
                                juce::Justification::centredLeft, 1, 0.6f, dimv);
        break;
    }
    case Kind::page: {
        theme::draw_frame(g, r, lav);
        auto a = r.reduced(4, 4);
        g.setFont(theme::font(10.0f));
        text_cache::draw(g, "PAGE", a.removeFromTop(13), juce::Justification::centred, false, lav);
        g.setFont(theme::font(14.0f));
        text_cache::draw_fitted(g, ui_.page() == 0 ? "M1-8" : "M9-16", a.removeFromTop(20), juce::Justification::centred, 1,
                                0.6f, lav);
        const auto dots = a.withSizeKeepingCentre(22, 8);
        for (int p = 0; p < 2; ++p) {
            const juce::Rectangle<int> d(dots.getX() + p * 14, dots.getY(), 8, 8);
            g.setColour(lav);
            if (static_cast<std::size_t>(p) == ui_.page()) {
                g.fillRect(d);
            } else {
                g.drawRect(d, 1);
            }
        }
        break;
    }
    case Kind::height: {
        theme::draw_frame(g, r, lav);
        auto a = r.reduced(4, 3);
        g.setFont(theme::font(10.0f));
        text_cache::draw(g, "HEIGHT", a.removeFromTop(13), juce::Justification::centred, false, lav);
        g.setFont(theme::font(14.0f));
        text_cache::draw(g, juce::String(static_cast<int>(height_)), a, juce::Justification::centred, false, lav);
        break;
    }
    case Kind::ed_name: {
        // The number, the target count, OFF.
        const auto m = ui_.selected();
        const auto& s = v.settings[m];
        const bool typed = s.type != ModType::none;
        juce::Colour ink = typed && s.on ? lav : dimv;
        auto a = r.reduced(2, 2);
        if (!layout_.ed.targets_swap.empty()) {
            // 1280 x 220 (issue #124): the TARGETS toggle, framed; filled
            // while the list shows.
            if (ui_.targets_open()) {
                g.setColour(ink);
                g.fillRect(r);
                ink = theme::background;
            } else {
                theme::draw_frame(g, r, ink);
            }
            a = r.reduced(5, 3);
        }
        g.setFont(theme::font(22.0f));
        text_cache::draw_fitted(g, str(ui::mod_slot_name(m)), a.removeFromTop(24), juce::Justification::centredLeft, 1,
                                0.6f, ink);
        g.setFont(theme::font(10.0f));
        const juce::String line = !typed ? juce::String("EMPTY")
                                  : !s.on ? juce::String("OFF")
                                          : juce::String(static_cast<int>(v.targets[m])) + " TGT";
        text_cache::draw_fitted(g, line, a, juce::Justification::centredLeft, 1, 0.6f, ink);
        break;
    }
    case Kind::ed_summary: {
        const auto m = ui_.selected();
        const auto& s = v.settings[m];
        if (s.type == ModType::none) {
            break;
        }
        const auto ink = s.on ? lav : dimv;
        auto a = r.reduced(4, 4);
        g.setFont(theme::font(10.0f));
        text_cache::draw(g, "SETTINGS", a.removeFromTop(14), juce::Justification::centredLeft, false, dimv);
        g.setFont(theme::font(14.0f));
        text_cache::draw_fitted(g, str(ui::modulator_summary(s)) + (s.on ? juce::String() : dot_j() + "OFF"), a,
                                juce::Justification::centredLeft, 1, 0.6f, ink);
        break;
    }
    case Kind::scope: paint_scope(g, part); break;
    case Kind::ed_gate: paint_gate(g, part); break;
    case Kind::ed_note: {
        // STEP (#123), or an empty slot.
        theme::draw_frame(g, r, dimv);
        const auto m = ui_.selected();
        const auto& s = v.settings[m];
        auto a = r.reduced(10, 8).withSizeKeepingCentre(r.getWidth() - 20, 44);
        g.setFont(theme::font(16.0f));
        const bool typed = s.type != ModType::none;
        text_cache::draw_fitted(g, typed ? str(ui::mod_type_name(s.type)) + " CONTROLS COME NEXT" : juce::String("PICK A TYPE"),
                                a.removeFromTop(24), juce::Justification::centred, 1, 0.6f, lav);
        g.setFont(theme::font(11.0f));
        text_cache::draw_fitted(g,
                                typed ? str(ui::modulator_summary(s))
                                      : "TAP LFO, ENV, NOTE, RANDOM, STEP, MACRO OR SCENE TO ADD " + str(ui::mod_slot_name(m)),
                                a, juce::Justification::centred, 1, 0.6f, dimv);
        break;
    }
    }
}

void ModulatorsComponent::paint_gate(juce::Graphics& g, const ModPart& part) const
{
    // The GATE tile (issue #299): its name over ON (a filled box) or OFF;
    // filled while its page shows, as the TARGETS toggle.
    const auto r = part.getLocalBounds();
    const auto& s = selected_settings();
    const auto lav = s.on ? theme::lavender : theme::dim(theme::lavender);
    const bool open = gate_page();
    const auto ink = open ? theme::background : lav;
    if (open) {
        g.setColour(lav);
        g.fillRect(r);
    } else {
        theme::draw_frame(g, r, lav);
    }
    auto a = r.reduced(4, 4);
    g.setFont(theme::font(12.0f));
    text_cache::draw_fitted(g, "GATE", a.removeFromTop(16), juce::Justification::centred, 1, 0.6f, ink);
    const bool on = ui::mod_gate_on(s);
    if (on) {
        g.setColour(ink);
        g.fillRect(a);
    }
    g.setFont(theme::font(15.0f));
    text_cache::draw(g, on ? "ON" : "OFF", a, juce::Justification::centred, false,
                     !on ? ink : open ? lav : theme::background);
}

void ModulatorsComponent::paint_scope(juce::Graphics& g, const ModPart& part) const
{
    // The live scope (issue #121): the selected modulator's trace, larger
    // than a tile's (no BI mid line: a range, ADR 0188), the output bar and its
    // value (the newest point, so it repaints with the trace).
    const auto r = part.getLocalBounds();
    const auto& v = view();
    const auto m = ui_.selected();
    const auto& s = v.settings[m];
    const auto lav = theme::lavender;
    const auto ink = s.on ? lav : theme::dim(lav);
    const auto faint = theme::dim(ink);
    theme::draw_frame(g, r, faint);
    auto a = r.reduced(6, 4);
    auto head = a.removeFromTop(16);
    if (s.type == ModType::none) {
        g.setFont(theme::font(12.0f));
        text_cache::draw(g, "EMPTY", a, juce::Justification::centred, false, faint);
        g.setFont(theme::font(10.0f));
        text_cache::draw(g, "SCOPE", head, juce::Justification::centredLeft, false, faint);
        return;
    }
    const auto& trace = v.traces[m];
    const float last = trace.last();
    a.removeFromBottom(2);
    const auto bar = a.removeFromRight(10);
    a.removeFromRight(6);
    const auto box = a;
    g.setColour(faint);
    g.fillRect(box.getX(), box.getBottom() - 1, box.getWidth(), 1); // 0
    g.fillRect(box.getX(), box.getY(), box.getWidth(), 1);          // 1
    g.drawRect(bar, 1);
    const int fill = ui::output_bar_fill(last, bar.getHeight());
    g.setColour(ink);
    g.fillRect(bar.withTop(bar.getBottom() - fill));
    if (const auto lines = ui::mod_gate_lines(s)) {
        // The GATE (issue #299): LOW and HIGH dashed, at the trace's heights.
        const auto dashed = [&](float at) {
            const int y = box.getBottom() - 3 - juce::roundToInt(at * static_cast<float>(box.getHeight() - 3));
            for (int x = box.getX(); x < box.getRight(); x += 9) {
                g.fillRect(x, y, std::min(5, box.getRight() - x), 2);
            }
        };
        dashed(lines->low);
        if (lines->high != lines->low) {
            dashed(lines->high);
        }
    }
    draw_trace(g, trace, box, ink, 3);
    g.setFont(theme::font(10.0f)); // the texts after the shapes (see paint_tile)
    text_cache::draw(g, "SCOPE", head, juce::Justification::centredLeft, false, faint);
    g.setFont(theme::font(13.0f));
    text_cache::draw(g, juce::String(juce::roundToInt(last * 100.0f)) + "%", head, juce::Justification::centredRight,
                     false, ink);
}

} // namespace pun::app
