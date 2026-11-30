// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "PanelKnobs.h"

#include "TextCache.h"
#include "Theme.h"

#include <algorithm>

namespace pun::app {

namespace {
juce::Rectangle<int> to_juce(const ui::Rect& r)
{
    return {r.x, r.y, r.w, r.h};
}
ui::Rect from_juce(const juce::Rectangle<int>& r)
{
    return {r.getX(), r.getY(), r.getWidth(), r.getHeight()};
}
} // namespace

KnobTag::KnobTag()
{
    setInterceptsMouseClicks(false, false);
    setWantsKeyboardFocus(false);
    setOpaque(true);
}

void KnobTag::set_text(const juce::String& text)
{
    if (text != text_) {
        text_ = text;
        repaint();
    }
}

void KnobTag::paint(juce::Graphics& g)
{
    g.fillAll(theme::lavender);
    g.setFont(theme::font(11.0f));
    text_cache::draw(g, text_, getLocalBounds(), juce::Justification::centred, false, theme::background);
}

PanelFrameEdge::PanelFrameEdge()
{
    setInterceptsMouseClicks(false, false);
    setWantsKeyboardFocus(false);
    setOpaque(true);
}

void PanelFrameEdge::paint(juce::Graphics& g)
{
    g.fillAll(theme::lavender);
}

PanelKnobController::PanelKnobController(juce::Component& root) : root_(root)
{
    root_.addMouseListener(this, true);
}

PanelKnobController::~PanelKnobController()
{
    root_.removeMouseListener(this);
    for (auto& t : tags_) {
        root_.removeChildComponent(t.get());
    }
    for (auto& e : edges_) {
        root_.removeChildComponent(e.get());
    }
}

void PanelKnobController::add_source(juce::Component& block, Provider provider)
{
    sources_.push_back({&block, std::move(provider)});
}

std::vector<ui::KnobPanel> PanelKnobController::panels_of(const Source& s) const
{
    auto panels = s.provider ? s.provider() : std::vector<ui::KnobPanel>{};
    const bool showing = s.block->isShowing();
    for (auto& p : panels) {
        if (!showing) {
            p.areas.clear();
            p.control_rects.clear();
            continue;
        }
        for (auto& a : p.areas) {
            a = a.empty() ? ui::Rect{} : from_juce(root_.getLocalArea(s.block, to_juce(a)));
        }
        std::erase_if(p.areas, [](const ui::Rect& a) { return a.empty(); });
        for (auto& r : p.control_rects) {
            r = r.empty() ? ui::Rect{} : from_juce(root_.getLocalArea(s.block, to_juce(r)));
        }
    }
    return panels;
}

std::vector<ui::KnobPanel> PanelKnobController::panels() const
{
    std::vector<ui::KnobPanel> all;
    for (const auto& s : sources_) {
        auto p = panels_of(s);
        all.insert(all.end(), std::make_move_iterator(p.begin()), std::make_move_iterator(p.end()));
    }
    return ui::merge_panels(std::move(all));
}

void PanelKnobController::focus(const std::string& id, double now_ms)
{
    focus_.focus(id, now_ms);
    place(now_ms);
}

void PanelKnobController::mouseDown(const juce::MouseEvent& e)
{
    if (is_paused() || e.eventComponent == nullptr) {
        return;
    }
    const auto at = e.getEventRelativeTo(&root_).getPosition();
    for (const auto& s : sources_) {
        if (s.block != e.eventComponent && !s.block->isParentOf(e.eventComponent)) {
            continue;
        }
        const auto panels = panels_of(s);
        if (const auto* p = ui::panel_at(panels, at.x, at.y); p != nullptr && !p->controls.empty()) {
            focus_.focus(p->id, clock ? clock() : 0.0);
        }
        return;
    }
}

bool PanelKnobController::turn(const engine::AppAction& knob, float delta, double now_ms)
{
    if (is_paused() || !knob_number || !read || !perform) {
        return false;
    }
    const auto all = panels();
    const ui::KnobPanel* p = focus_.follow(all);
    if (p == nullptr) {
        return false;
    }
    const auto routed = ui::route_knob(false, knob_number(knob), p);
    if (routed.route != ui::KnobRoute::panel) {
        return false; // a knob past N: free
    }
    const std::string target = p->controls[routed.control];
    focus_.used(now_ms);
    if (intercept && intercept(knob, target, delta)) {
        return true;
    }
    const auto now = read(target);
    if (!now) {
        return true; // not there now: nothing moves (not the free knob's target either)
    }
    const float value = focus_.moved(routed.control, *now, delta);
    engine::AppAction set;
    set.name = target;
    set.pressed = true;
    set.time = knob.time;
    set.value = value;
    set.continuous = true;
    perform(set);
    focus_.wrote(routed.control, value, read(target).value_or(value), now_ms);
    return true;
}

void PanelKnobController::tick(double now_ms)
{
    place(now_ms);
}

juce::Component* PanelKnobController::top_of(juce::Component* c) const
{
    while (c != nullptr && c->getParentComponent() != &root_) {
        c = c->getParentComponent();
    }
    return c;
}

void PanelKnobController::restack(juce::Component& c, juce::Component* top)
{
    // Just above the block it belongs to: whatever is stacked over that block
    // (a panel, a strip, an overlay) stays over the frame and the tags too.
    if (top == nullptr) {
        c.toFront(false);
        return;
    }
    const int ti = root_.getIndexOfChildComponent(top);
    const int n = root_.getNumChildComponents();
    if (ti < 0 || ti + 1 >= n) {
        c.toFront(false);
        return;
    }
    auto* next = root_.getChildComponent(ti + 1);
    if (next != &c) {
        c.toBehind(next);
    }
}

void PanelKnobController::place(double now_ms)
{
    struct Want {
        juce::Rectangle<int> r;
        juce::Component* top = nullptr;
        juce::String text; // tags
    };
    std::vector<Want> edges;
    std::vector<Want> tags;
    std::vector<std::pair<std::string, int>> tagged;
    if (!is_paused() && focus_.has_focus()) {
        // Each block's panels once; the focus follows them (cleared when its
        // panel went).
        std::vector<std::vector<ui::KnobPanel>> by_source;
        std::vector<ui::KnobPanel> all;
        by_source.reserve(sources_.size());
        for (const auto& s : sources_) {
            by_source.push_back(panels_of(s));
            all.insert(all.end(), by_source.back().begin(), by_source.back().end());
        }
        all = ui::merge_panels(std::move(all));
        const ui::KnobPanel* focused = focus_.follow(all);
        const bool show_tags = focused != nullptr && (hold_tags_ || focus_.tags_shown(now_ms));
        std::size_t n_tagged = focused != nullptr ? focused->controls.size() : 0;
        if (const int known = knob_count ? knob_count() : 0; known > 0) {
            n_tagged = std::min(n_tagged, static_cast<std::size_t>(known));
        }
        for (std::size_t si = 0; focused != nullptr && si < sources_.size(); ++si) {
            const auto* p = ui::panel_by_id(by_source[si], focused->id);
            if (p == nullptr) {
                continue;
            }
            juce::Component* top = top_of(sources_[si].block);
            for (const auto& a : p->areas) {
                const auto r = to_juce(a);
                edges.push_back({r.withHeight(1), top, {}});
                edges.push_back({r.withTop(r.getBottom() - 1), top, {}});
                edges.push_back({r.withWidth(1), top, {}});
                edges.push_back({r.withLeft(r.getRight() - 1), top, {}});
            }
            if (!show_tags) {
                continue;
            }
            for (std::size_t i = 0; i < p->control_rects.size() && i < n_tagged; ++i) {
                const int k = static_cast<int>(i) + 1;
                const auto r = ui::knob_tag_rect(p->control_rects[i], k);
                if (r.empty()) {
                    continue;
                }
                tags.push_back({to_juce(r), top, juce::String(ui::knob_tag_text(k))});
                if (i < focused->controls.size()) {
                    tagged.emplace_back(focused->controls[i], k);
                }
            }
        }
    }
    tagged_ = std::move(tagged);

    std::vector<std::pair<juce::Rectangle<int>, int>> placed;
    placed.reserve(edges.size() + tags.size());
    for (const auto& e : edges) {
        placed.emplace_back(e.r, 0);
    }
    for (const auto& t : tags) {
        placed.emplace_back(t.r, t.text.getTrailingIntValue());
    }
    if (placed == placed_) {
        return;
    }
    placed_ = std::move(placed);
    const auto apply = [&](auto& pool, const std::vector<Want>& want, auto make) {
        while (pool.size() < want.size()) {
            pool.push_back(make());
            root_.addChildComponent(*pool.back());
        }
        for (std::size_t i = 0; i < pool.size(); ++i) {
            auto& c = *pool[i];
            if (i >= want.size()) {
                if (c.isVisible()) {
                    c.setVisible(false);
                }
                continue;
            }
            if (c.getBounds() != want[i].r) {
                c.setBounds(want[i].r);
            }
            restack(c, want[i].top);
            if (!c.isVisible()) {
                c.setVisible(true);
            }
        }
    };
    apply(edges_, edges, [] { return std::make_unique<PanelFrameEdge>(); });
    apply(tags_, tags, [] { return std::make_unique<KnobTag>(); });
    for (std::size_t i = 0; i < tags.size() && i < tags_.size(); ++i) {
        tags_[i]->set_text(tags[i].text);
    }
}

int PanelKnobController::tag_of(const std::string& action) const
{
    for (const auto& [a, k] : tagged_) {
        if (a == action) {
            return k;
        }
    }
    return 0;
}

int PanelKnobController::tag_inset(const std::string& action) const
{
    const int k = tag_of(action);
    return k > 0 ? ui::knob_tag_w(k) + 2 : 0;
}

std::vector<const KnobTag*> PanelKnobController::shown_tags() const
{
    std::vector<const KnobTag*> out;
    for (const auto& t : tags_) {
        if (t->isVisible()) {
            out.push_back(t.get());
        }
    }
    return out;
}

juce::Rectangle<int> PanelKnobController::frame_bounds() const
{
    juce::Rectangle<int> u;
    for (const auto& e : edges_) {
        if (e->isVisible()) {
            u = u.isEmpty() ? e->getBounds() : u.getUnion(e->getBounds());
        }
    }
    return u;
}

} // namespace pun::app
