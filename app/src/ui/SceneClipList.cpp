// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "SceneClipList.h"

#include "TextCache.h"
#include "Theme.h"

#include <algorithm>
#include <cmath>

namespace pun::app {

namespace {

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

void triangle(juce::Graphics& g, juce::Rectangle<float> r, bool up, juce::Colour c)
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

constexpr float backdrop_alpha = 0.55f; // the rest of the screen, dimmed
constexpr float cursor_fill = 0.12f;

// The controller's parts in the foot while learning.
struct FootPart {
    ui::ClipListAction action;
    const char* label;
};
constexpr std::array<FootPart, 5> foot_parts{{
    {ui::ClipListAction::turn, "TURN"},
    {ui::ClipListAction::prev, "PREV"},
    {ui::ClipListAction::next, "NEXT"},
    {ui::ClipListAction::pick, "PUSH"},
    {ui::ClipListAction::shift, "SHIFT"},
}};
constexpr std::array<ui::ClipListAction, ui::clip_list_sections> chip_actions{
    ui::ClipListAction::jump_new, ui::ClipListAction::jump_track, ui::ClipListAction::jump_tracks,
    ui::ClipListAction::jump_recent};

} // namespace

SceneClipList::SceneClipList()
{
    setOpaque(false);
    setVisible(false);
}

void SceneClipList::show_list(ui::ClipList list, juce::Rectangle<int> cell, juce::Colour colour, std::size_t cursor)
{
    const bool was_open = open_;
    list_ = std::move(list);
    cell_ = cell;
    colour_ = colour;
    open_ = true;
    if (!was_open) {
        scroll_ = 0;
        status_.clear();
        status_error_ = false;
    }
    place();
    cursor_ = list_.rows.empty() ? 0 : std::min(cursor, list_.rows.size() - 1);
    scroll_to(ui::clip_list_scroll_for(list_, cursor_, scroll_, parts_.body.h));
    setVisible(true);
    toFront(false);
    repaint();
}

void SceneClipList::move_to(juce::Rectangle<int> cell)
{
    cell_ = cell;
    place();
    scroll_to(ui::clip_list_scroll_for(list_, cursor_, scroll_, parts_.body.h));
    repaint();
}

void SceneClipList::hide_list()
{
    open_ = false;
    setVisible(false);
}

void SceneClipList::resized()
{
    if (open_) {
        place();
    }
}

void SceneClipList::place()
{
    place_ = ui::place_clip_list({cell_.getX(), cell_.getY(), cell_.getWidth(), cell_.getHeight()}, getWidth(), getHeight());
    parts_ = ui::layout_clip_list(place_.list.w, place_.rows);
}

void SceneClipList::set_cursor(std::size_t cursor)
{
    if (list_.rows.empty()) {
        return;
    }
    cursor_ = std::min(cursor, list_.rows.size() - 1);
    scroll_to(ui::clip_list_scroll_for(list_, cursor_, scroll_, parts_.body.h));
    repaint();
}

void SceneClipList::set_status(const juce::String& status, bool error)
{
    status_ = status;
    status_error_ = error;
    repaint();
}

void SceneClipList::scroll_to(int scroll)
{
    const int s = ui::clip_list_clamp_scroll(list_, scroll, parts_.body.h);
    if (s != scroll_) {
        scroll_ = s;
        repaint();
    }
}

juce::Rectangle<int> SceneClipList::list_area() const
{
    return to_juce(place_.list);
}

juce::Rectangle<int> SceneClipList::body_area() const
{
    return to_juce(parts_.body).translated(place_.list.x, place_.list.y);
}

juce::Rectangle<int> SceneClipList::row_bounds(std::size_t row) const
{
    const auto* it = list_.item_of(row);
    if (it == nullptr) {
        return {};
    }
    const auto body = body_area();
    const juce::Rectangle<int> r(body.getX(), body.getY() + it->y - scroll_, body.getWidth(), it->h);
    return r.getIntersection(body);
}

juce::Rectangle<int> SceneClipList::hear_bounds(std::size_t row) const
{
    if (row >= list_.rows.size() || !ui::clip_list_can_hear(list_.rows[row])) {
        return {};
    }
    const auto r = row_bounds(row);
    if (r.getHeight() < ui::scene_list::row_h) {
        return {}; // partly scrolled off: not a target
    }
    const auto l = ui::layout_clip_row(r.getWidth(), ui::scene_list::hear_w);
    return to_juce(l.hear).translated(r.getX(), r.getY());
}

void SceneClipList::set_blink(bool on)
{
    if (blink_ == on) {
        return;
    }
    blink_ = on;
    if (open_ && hear_ != nullptr && hear_->active() && !hear_->playing()) {
        repaint(); // NEXT BAR blinks
    }
}

juce::Rectangle<int> SceneClipList::close_bounds() const
{
    return to_juce(parts_.close).translated(place_.list.x, place_.list.y);
}

juce::Rectangle<int> SceneClipList::chip_bounds(ui::ClipListSection section) const
{
    return to_juce(parts_.chips[static_cast<std::size_t>(section)]).translated(place_.list.x, place_.list.y);
}

juce::Colour SceneClipList::colour_of(int colour) const
{
    if (colour == ui::clip_list_lavender) {
        return theme::lavender;
    }
    if (colour < 0) {
        return theme::green;
    }
    return theme::track_colour(static_cast<std::size_t>(colour));
}

bool SceneClipList::hitTest(int, int)
{
    return open_; // the backdrop too: a tap outside closes
}

// ---------------------------------------------------------------------------
// Gestures

std::vector<SceneClipList::Hit> SceneClipList::learn_hits() const
{
    std::vector<Hit> hits;
    hits.push_back({close_bounds(), std::string(ui::clip_list_action_name(ui::ClipListAction::close))});
    for (std::size_t k = 0; k < chip_actions.size(); ++k) {
        hits.push_back({chip_bounds(static_cast<ui::ClipListSection>(k)), std::string(ui::clip_list_action_name(chip_actions[k]))});
    }
    // HEAR (issue #330): the cursor row's button, else the first one showing.
    auto hear = hear_bounds(cursor_);
    for (std::size_t row = 0; hear.isEmpty() && row < list_.rows.size(); ++row) {
        hear = hear_bounds(row);
    }
    if (!hear.isEmpty()) {
        hits.push_back({hear, std::string(ui::clip_list_action_name(ui::ClipListAction::hear))});
    }
    auto foot = to_juce(parts_.foot).translated(place_.list.x, place_.list.y);
    const int w = foot.getWidth() / static_cast<int>(foot_parts.size());
    for (std::size_t k = 0; k < foot_parts.size(); ++k) {
        const auto r = k + 1 == foot_parts.size() ? foot : foot.removeFromLeft(w);
        hits.push_back({r, std::string(ui::clip_list_action_name(foot_parts[k].action))});
    }
    return hits;
}

void SceneClipList::pointer_down(const juce::MouseEvent& e)
{
    drag_body_ = body_area().contains(e.getPosition());
    scroll_at_down_ = scroll_;
}

void SceneClipList::pointer_drag(const juce::MouseEvent& e)
{
    if (drag_body_ && !learning()) {
        scroll_to(scroll_at_down_ - e.getDistanceFromDragStartY());
    }
}

void SceneClipList::pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release)
{
    if (release != ui::PressGesture::Release::tap) {
        return;
    }
    const auto p = e.getPosition();
    if (learning()) {
        for (const auto& h : learn_hits()) {
            if (h.rect.contains(p)) {
                learn_->select(h.action);
                repaint();
                return;
            }
        }
        return; // outside: learning goes on, the list stays
    }
    if (!list_area().contains(p) || close_bounds().contains(p)) {
        if (on_close) {
            on_close();
        }
        return;
    }
    for (std::size_t k = 0; k < ui::clip_list_sections; ++k) {
        if (chip_bounds(static_cast<ui::ClipListSection>(k)).contains(p)) {
            if (const auto start = ui::clip_list_start(list_, static_cast<ui::ClipListSection>(k))) {
                set_cursor(*start);
                if (on_cursor) {
                    on_cursor(*start);
                }
            }
            return;
        }
    }
    const auto body = body_area();
    if (body.contains(p)) {
        if (const auto row = list_.row_at(p.y - body.getY() + scroll_)) {
            const bool on_hear_button = hear_bounds(*row).contains(p); // before the cursor scrolls
            set_cursor(*row);
            if (on_hear_button) { // HEAR, not a pick (issue #330)
                if (on_hear) {
                    on_hear(*row);
                }
                return;
            }
            if (on_pick) {
                on_pick(*row);
            }
        }
    }
}

void SceneClipList::mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails& wheel)
{
    // A quarter turn of the wheel: a row.
    wheel_ += wheel.deltaY;
    const float step = 0.25f;
    while (std::abs(wheel_) >= step) {
        const int dir = wheel_ > 0.0f ? -1 : 1;
        wheel_ += static_cast<float>(dir) * step;
        scroll_to(scroll_ + dir * ui::scene_list::row_h);
    }
}

// ---------------------------------------------------------------------------
// Painting

void SceneClipList::paint(juce::Graphics& g)
{
    if (!open_) {
        return;
    }
    g.setColour(theme::background.withAlpha(backdrop_alpha));
    g.fillAll();
    const auto c = colour_;
    const auto L = theme::lavender;
    const auto bg = theme::background;

    // The cell: PICKING ▼ / ▲, and the bridge to the list.
    {
        g.setColour(bg);
        g.fillRect(cell_);
        g.setColour(c);
        g.drawRect(cell_, 3);
        auto in = cell_.reduced(6, 0);
        const int mid = cell_.getCentreY();
        const auto word = str(list_.anchor);
        g.setFont(theme::font(13.0f));
        const int tw = static_cast<int>(text_cache::width(theme::font(13.0f), word));
        const int total = tw + 6 + 10;
        const int x0 = cell_.getCentreX() - total / 2;
        text(g, word, {x0, mid - 18, tw + 2, 18}, c, 13.0f);
        triangle(g, juce::Rectangle<float>(static_cast<float>(x0 + tw + 6), static_cast<float>(mid - 14), 10.0f, 9.0f),
                 !place_.down, c);
        text(g, str(list_.anchor_sub), in.withY(mid + 2).withHeight(14), L, 11.0f, juce::Justification::centred);
        g.setColour(c);
        g.fillRect(to_juce(place_.bridge));
    }

    // The list.
    const auto area = list_area();
    g.setColour(bg);
    g.fillRect(area);
    g.setColour(c);
    g.drawRect(area, ui::scene_list::border);
    const auto at = [&](const ui::Rect& r) { return to_juce(r).translated(area.getX(), area.getY()); };

    // The header: title, what a pick does, CLOSE.
    {
        auto t = at(parts_.title).withTrimmedRight(parts_.close.w).reduced(12, 6);
        text(g, str(list_.title), t.removeFromTop(20), c, 17.0f);
        t.removeFromTop(2);
        text(g, str(list_.sub), t.removeFromTop(14), L, 11.0f);
        const auto close = at(parts_.close);
        g.setColour(theme::dim(L));
        g.fillRect(close.getX(), close.getY(), 1, close.getHeight());
        text(g, "CLOSE", close, L, 13.0f, juce::Justification::centred);
    }
    // The chips.
    const auto here = list_.section_of(cursor_);
    for (std::size_t k = 0; k < ui::clip_list_sections; ++k) {
        const auto r = at(parts_.chips[k]);
        const auto section = static_cast<ui::ClipListSection>(k);
        const auto chip_colour = section == ui::ClipListSection::recent ? L : c;
        const bool has = ui::clip_list_start(list_, section).has_value();
        const bool on = has && !list_.rows.empty() && here == section;
        if (on) {
            g.setColour(chip_colour);
            g.fillRect(r);
        }
        if (has) {
            theme::draw_frame(g, r, chip_colour);
        } else {
            g.setColour(theme::dim(chip_colour));
            theme::dashed_frame(g, r.toFloat().reduced(0.5f), 3.0f, 3.0f);
        }
        text(g, str(list_.chips[k]), r, on ? bg : (has ? chip_colour : theme::dim(chip_colour)), 12.0f,
             juce::Justification::centred);
    }
    // The body: headers and rows; the section header pinned at the top.
    const auto body = body_area();
    g.setColour(c.withAlpha(0.4f));
    g.fillRect(body.getX(), body.getY() - 1, body.getWidth(), 1);
    {
        juce::Graphics::ScopedSaveState save(g);
        g.reduceClipRegion(body);
        for (const auto& it : list_.items) {
            const juce::Rectangle<int> r(body.getX(), body.getY() + it.y - scroll_, body.getWidth(), it.h);
            if (r.getBottom() <= body.getY() || r.getY() >= body.getBottom()) {
                continue;
            }
            paint_item(g, it, r);
        }
        if (const auto* pin = ui::clip_list_pinned(list_, scroll_)) {
            paint_item(g, *pin, {body.getX(), body.getY(), body.getWidth(), pin->h});
        }
    }
    // The scroll position: a thin lavender bar at the right edge.
    if (list_.content_h > body.getHeight() && body.getHeight() > 0) {
        const float shown = static_cast<float>(body.getHeight()) / static_cast<float>(list_.content_h);
        const int h = std::max(16, static_cast<int>(std::lround(static_cast<float>(body.getHeight()) * shown)));
        const int travel = body.getHeight() - h;
        const int range = list_.content_h - body.getHeight();
        const int y = body.getY() + (range > 0 ? travel * scroll_ / range : 0);
        g.setColour(L.withAlpha(0.6f));
        g.fillRect(body.getRight() - 4, y, 4, h);
    }
    // The foot: the controller's hint (or the status), the count; while
    // learning, the controller's parts with their tags.
    {
        const auto foot = at(parts_.foot);
        g.setColour(L.withAlpha(0.25f));
        g.fillRect(foot.getX(), foot.getY(), foot.getWidth(), 1);
        if (learning()) {
            for (const auto& h : learn_hits()) {
                const bool target = learn_->marked() == h.action;
                const auto tag = mapping_ != nullptr ? ui::learned_tag(*mapping_, h.action) : std::nullopt;
                if (foot.contains(h.rect.getCentre())) {
                    std::string label;
                    for (const auto& f : foot_parts) {
                        if (ui::clip_list_action_name(f.action) == h.action) {
                            label = f.label;
                        }
                    }
                    theme::draw_frame(g, h.rect.reduced(2), theme::dim(L));
                    text(g, str(label), h.rect.reduced(6, 2).withTrimmedBottom(14), L, 11.0f);
                }
                if (target) {
                    g.setColour(L);
                    g.drawRect(h.rect, 3);
                }
                const juce::String label = tag ? str(*tag) : juce::String("+ LEARN");
                const int w = std::min(h.rect.getWidth() - 4, 7 * label.length() + 6);
                const juce::Rectangle<int> box(h.rect.getRight() - w - 2, h.rect.getBottom() - 15, w, 13);
                if (!tag) {
                    theme::unlearned_tag(g, box, label);
                } else {
                    g.setColour(L);
                    g.fillRect(box);
                    g.setFont(theme::font(10.0f));
                    text_cache::draw(g, label, box, juce::Justification::centred, false, bg);
                }
            }
        } else {
            auto f = foot.reduced(12, 0);
            const juce::String count = list_.rows.empty() ? juce::String()
                                                          : juce::String(static_cast<int>(cursor_ + 1)) + " / " +
                                                                juce::String(static_cast<int>(list_.rows.size()));
            text(g, count, f.removeFromRight(80), L, 11.0f, juce::Justification::centredRight);
            const bool hearing = hear_ != nullptr && hear_->active();
            if (status_.isNotEmpty()) {
                text(g, status_, f, status_error_ ? theme::alarm : L, 11.0f);
            } else if (hearing) {
                // HEAR (issue #330): where it plays. ON MAIN warns: the audience hears it.
                std::string name;
                for (const auto& row : list_.rows) {
                    if (row.kind == ui::ClipPickKind::set_clip && row.clip == hear_->clip()) {
                        name = row.name;
                        break;
                    }
                }
                const auto hc = hear_->warns() ? theme::alarm : theme::green;
                if (hear_->warns()) {
                    g.setColour(theme::alarm.withAlpha(0.18f));
                    g.fillRect(foot.withTrimmedTop(1));
                    g.setColour(theme::alarm);
                    g.drawRect(foot.withTrimmedTop(1), 2);
                }
                auto line = f;
                const auto mark = line.removeFromLeft(14).withSizeKeepingCentre(10, 10).toFloat();
                g.setColour(hc);
                if (hear_->playing()) {
                    g.fillRect(mark);
                } else {
                    g.drawRect(mark, 1.5f);
                }
                line.removeFromLeft(6);
                text(g, str(hear_->line(name)), line, hc, 12.0f);
            } else {
                text(g, juce::String::fromUTF8("TURN MOVES \xc2\xb7 PUSH PICKS \xc2\xb7 SHIFT+TURN JUMPS"), f, L, 11.0f);
            }
        }
    }
}

void SceneClipList::paint_item(juce::Graphics& g, const ui::ClipListItem& it, juce::Rectangle<int> r) const
{
    const auto bg = theme::background;
    switch (it.kind) {
    case ui::ClipListItem::Kind::section: {
        const auto hc = colour_of(it.colour);
        g.setColour(hc);
        g.fillRect(r);
        text(g, str(it.label), r.reduced(12, 0), bg, 12.0f);
        return;
    }
    case ui::ClipListItem::Kind::group: {
        const auto hc = colour_of(it.colour);
        g.setColour(bg);
        g.fillRect(r);
        g.setColour(theme::dim(hc));
        g.fillRect(r.getX() + 12, r.getBottom() - 1, r.getWidth() - 24, 1);
        text(g, str(it.label), r.reduced(12, 0).withTrimmedTop(8).withTrimmedBottom(3), hc, 12.0f);
        return;
    }
    case ui::ClipListItem::Kind::row:
        if (it.row < list_.rows.size()) {
            paint_row(g, list_.rows[it.row], r, it.row == cursor_);
        }
        return;
    }
}

void SceneClipList::paint_row(juce::Graphics& g, const ui::ClipListRow& row, juce::Rectangle<int> r, bool cursor) const
{
    const auto L = theme::lavender;
    const auto l = ui::layout_clip_row(r.getWidth(), ui::scene_list::hear_w);
    const auto at = [&](const ui::Rect& p) { return to_juce(p).translated(r.getX(), r.getY()); };
    auto rc = colour_of(row.colour);
    if (row.current) {
        rc = rc.withAlpha(0.5f);
    }
    g.setColour(juce::Colours::white.withAlpha(0.08f));
    g.fillRect(r.getX(), r.getBottom() - 1, r.getWidth(), 1);
    if (cursor) {
        g.setColour(L.withAlpha(cursor_fill));
        g.fillRect(r);
    }
    // The stripe: dashed for NEW.
    const auto stripe = at(l.stripe);
    if (row.kind == ui::ClipPickKind::new_clip) {
        g.setColour(theme::green);
        theme::dashed_frame(g, stripe.toFloat().reduced(0.5f), 4.0f, 3.0f);
    } else {
        g.setColour(rc);
        g.fillRect(stripe);
    }
    auto t = at(l.text).reduced(0, 9);
    text(g, str(row.name), t.removeFromTop(20), rc, 16.0f);
    t.removeFromTop(3);
    text(g, str(row.sub), t.removeFromTop(13), row.current ? L : L.withAlpha(0.85f), 11.0f);
    // The first bar's steps (RECENT: its note count instead).
    const auto steps = at(l.steps);
    if (row.show_steps) {
        const auto off = rc.withAlpha(rc.getFloatAlpha() * theme::dim_alpha);
        for (int k = 0; k < std::min(static_cast<int>(row.step_count), 16); ++k) {
            const juce::Rectangle<int> s(steps.getX() + k * 8, steps.getY(), 6, 12);
            if (row.steps[static_cast<std::size_t>(k)]) {
                g.setColour(rc);
                g.fillRect(s);
            } else {
                g.setColour(off);
                g.drawRect(s, 1);
            }
        }
    } else if (row.kind == ui::ClipPickKind::recent) {
        text(g, juce::String(static_cast<int>(row.notes)) + (row.notes == 1 ? " NOTE" : " NOTES"), steps.expanded(0, 4), rc,
             11.0f, juce::Justification::centredRight);
    }
    text(g, str(row.where), at(l.where), rc, 11.0f, juce::Justification::centredRight);
    if (hear_ != nullptr) {
        paint_hear(g, hear_->look(row), at(l.hear));
    } else if (ui::clip_list_can_hear(row)) {
        paint_hear(g, ui::ClipHearLook::idle, at(l.hear));
    }
    if (cursor) {
        g.setColour(L);
        g.drawRect(r, 3);
    }
}

void SceneClipList::paint_hear(juce::Graphics& g, ui::ClipHearLook look, juce::Rectangle<int> r) const
{
    if (look == ui::ClipHearLook::none || r.isEmpty()) {
        return;
    }
    const auto L = theme::lavender;
    const auto G = theme::green;
    const auto bg = theme::background;
    const auto box = r.reduced(6, 8); // the 80 x 56 target, drawn 68 x 40
    g.setColour(juce::Colours::white.withAlpha(0.08f));
    g.fillRect(r.getX(), r.getY() + 8, 1, r.getHeight() - 16); // apart from the row's pick
    const bool playing = look == ui::ClipHearLook::playing;
    const bool waiting = look == ui::ClipHearLook::waiting;
    const bool filled = playing || (waiting && blink_);
    if (filled) {
        g.setColour(G);
        g.fillRect(box);
    } else {
        theme::draw_frame(g, box, waiting ? G : theme::dim(L));
    }
    const auto ink = filled ? bg : (waiting ? G : L);
    // ▷ HEAR, ■ HEAR; waiting: ■ over NEXT BAR. The marks are drawn: the font may not have them.
    auto in = box.reduced(8, 0);
    auto top = waiting ? in.removeFromTop(in.getHeight() * 3 / 5) : in;
    const int label_w = static_cast<int>(text_cache::width(theme::font(13.0f), "HEAR"));
    const int total = 10 + 5 + label_w;
    const int x0 = top.getCentreX() - total / 2;
    const auto mark = juce::Rectangle<float>(static_cast<float>(x0), static_cast<float>(top.getCentreY() - 5), 10.0f, 10.0f);
    g.setColour(ink);
    if (playing || waiting) {
        g.fillRect(mark.reduced(0.5f));
    } else {
        juce::Path p;
        p.addTriangle(mark.getX(), mark.getY(), mark.getRight(), mark.getCentreY(), mark.getX(), mark.getBottom());
        g.strokePath(p, juce::PathStrokeType(1.5f));
    }
    text(g, "HEAR", {x0 + 15, top.getY(), label_w + 4, top.getHeight()}, ink, 13.0f);
    if (waiting) {
        text(g, "NEXT BAR", in.translated(0, -3), ink, 10.0f, juce::Justification::centred);
    }
}

} // namespace pun::app
