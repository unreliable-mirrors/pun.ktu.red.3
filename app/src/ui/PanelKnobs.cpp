// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "PanelKnobs.h"

#include "Controls.h"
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

// Issue #243: the shown value controls under `c` that draw their value in
// their label row (a horizontal slider), by knob action, in `root`'s
// coordinates.
void collect_label_row_values(const juce::Component& root, const juce::Component& c,
                              std::vector<std::pair<std::string, ui::Rect>>& out)
{
    for (const auto* child : c.getChildren()) {
        if (!child->isVisible()) {
            continue;
        }
        if (const auto* v = dynamic_cast<const ValueControl*>(child); v != nullptr && !v->knob_action().empty()) {
            if (const auto r = v->label_row_value(); !r.isEmpty()) {
                out.emplace_back(v->knob_action(), from_juce(root.getLocalArea(v, r)));
            }
            continue;
        }
        collect_label_row_values(root, *child, out);
    }
}
} // namespace

std::vector<std::pair<std::string, ui::Rect>> PanelKnobController::label_row_values(const juce::Component& block) const
{
    std::vector<std::pair<std::string, ui::Rect>> out;
    collect_label_row_values(root_, block, out);
    return out;
}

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
    if (is_paused() || !knob_number) {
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
    const auto kind = p->kind_of(routed.control);
    focus_.used(now_ms);
    if (stepped_ && stepped_->panel == p->id && stepped_->control == routed.control && stepped_->action != target) {
        if (now_ms - stepped_->last_ms < step_rest_ms) {
            stepped_->last_ms = now_ms; // still the turn that changed the panel's controls
            return true;
        }
        stepped_.reset();
    }
    if (kind.stepped()) {
        if (intercept && intercept(knob, target, delta)) {
            return true; // a choice that is a target (STEP's Length, issue #301), ASN held
        }
        // Issue #239 (ADR 0279): a choice or a switch steps, one option per
        // 8 CC units, the rest carried; stops at the ends.
        const auto now = read_choice ? read_choice(target) : std::nullopt;
        if (!now || !set_choice) {
            return true; // not there now: nothing moves
        }
        if (const auto to = focus_.stepped(routed.control, *now, kind.options, delta)) {
            set_choice(target, *to);
            focus_.chose(routed.control, *to, read_choice(target).value_or(*to));
            stepped_ = Stepped{p->id, routed.control, target, now_ms};
        }
        return true;
    }
    if (!read || !perform) {
        return false;
    }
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
    // (a panel, a strip, an overlay) stays over the tags too.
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
    std::vector<Want> tags;
    std::vector<Tagged> tagged;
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
        for (std::size_t si = 0; show_tags && si < sources_.size(); ++si) {
            const auto* p = ui::panel_by_id(by_source[si], focused->id);
            if (p == nullptr) {
                continue;
            }
            juce::Component* top = top_of(sources_[si].block);
            const auto values = label_row_values(*sources_[si].block);
            for (std::size_t i = 0; i < p->control_rects.size() && i < n_tagged; ++i) {
                const int k = static_cast<int>(i) + 1;
                const std::string* action = i < focused->controls.size() ? &focused->controls[i] : nullptr;
                ui::Rect value;
                if (action != nullptr) {
                    for (const auto& [a, v] : values) {
                        if (a == *action) {
                            value = v;
                            break;
                        }
                    }
                }
                const auto& control = p->control_rects[i];
                const auto r = ui::knob_tag_rect(control, k, value);
                if (r.empty()) {
                    continue;
                }
                tags.push_back({to_juce(r), top, juce::String(ui::knob_tag_text(k))});
                if (action != nullptr) {
                    tagged.push_back({*action, k, control.right() - r.x});
                }
            }
        }
    }
    tagged_ = std::move(tagged);

    std::vector<std::pair<juce::Rectangle<int>, int>> placed;
    placed.reserve(tags.size());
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
    apply(tags_, tags, [] { return std::make_unique<KnobTag>(); });
    for (std::size_t i = 0; i < tags.size() && i < tags_.size(); ++i) {
        tags_[i]->set_text(tags[i].text);
    }
}

int PanelKnobController::tag_of(const std::string& action) const
{
    for (const auto& t : tagged_) {
        if (t.action == action) {
            return t.knob;
        }
    }
    return 0;
}

int PanelKnobController::tag_inset(const std::string& action) const
{
    for (const auto& t : tagged_) {
        if (t.action == action) {
            return t.inset + 2;
        }
    }
    return 0;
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

juce::Rectangle<int> PanelKnobController::focus_area() const
{
    juce::Rectangle<int> u;
    if (!focus_.has_focus()) {
        return u;
    }
    const auto all = panels();
    if (const auto* p = ui::panel_by_id(all, focus_.id()); p != nullptr) {
        for (const auto& a : p->areas) {
            u = u.isEmpty() ? to_juce(a) : u.getUnion(to_juce(a));
        }
    }
    return u;
}

} // namespace pun::app
