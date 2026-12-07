// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "AssignMode.h"

#include "Controls.h"
#include "TextCache.h"
#include "Theme.h"

#include <pun/ui/mod_targets.hpp>

#include <algorithm>

namespace pun::app {

namespace {

juce::String str(const std::string& s)
{
    return juce::String::fromUTF8(s.c_str());
}

// The veil leaves what is under it at 30%.
constexpr float veil_alpha = 0.7f;

} // namespace

AssignOverlay::AssignOverlay(ui::ViewModel& model, juce::Component& root) : model_(model), root_(root)
{
    setWantsKeyboardFocus(false);
    setMouseClickGrabsKeyboardFocus(false);
    setAlwaysOnTop(true);
    setOpaque(false);
    root_.addChildComponent(*this);
}

AssignOverlay::~AssignOverlay()
{
    root_.removeChildComponent(this);
}

void AssignOverlay::latch(std::size_t modulator)
{
    const bool was = mode_.active();
    const auto before = mode_.modulator();
    if (!mode_.latch(model_, modulator)) {
        return;
    }
    down_action_.reset();
    down_done_ = false;
    hold_action_.clear();
    tick();
    if (on_active && (was != mode_.active() || before != mode_.modulator())) {
        on_active(mode_.active());
    }
}

void AssignOverlay::end()
{
    if (!mode_.active()) {
        return;
    }
    mode_.end();
    down_action_.reset();
    down_done_ = false;
    hold_action_.clear();
    tick();
    if (on_active) {
        on_active(false);
    }
}

void AssignOverlay::announce(bool was, std::size_t before)
{
    if (on_active && (was != mode_.active() || (mode_.active() && before != mode_.modulator()))) {
        on_active(mode_.active());
    }
}

void AssignOverlay::latch_one_shot(std::size_t modulator)
{
    const bool was = mode_.active();
    const auto before = mode_.modulator();
    if (!mode_.latch_one_shot(model_, modulator)) {
        return;
    }
    down_action_.reset();
    down_done_ = false;
    hold_action_.clear();
    tick();
    announce(was, before);
}

void AssignOverlay::pad(std::size_t modulator, bool pressed, double now_ms)
{
    const bool was = mode_.active();
    const auto before = mode_.modulator();
    if (pressed) {
        (void)mode_.pad_down(model_, modulator, now_ms);
        down_action_.reset();
        down_done_ = false;
    } else {
        (void)mode_.pad_up(modulator, now_ms);
    }
    if (!mode_.holding()) {
        hold_action_.clear();
    }
    tick();
    announce(was, before);
}

bool AssignOverlay::hold_turn(std::string_view knob, const std::string& action, float delta)
{
    if (!mode_.holding()) {
        return false;
    }
    const auto target = ui::assign_target(model_, action, mode_.modulator());
    if (!target) {
        return false; // no target here: the control moves as usual
    }
    report(mode_.turn(model_, knob, *target, delta));
    hold_action_ = action;
    tick();
    return true;
}

bool AssignOverlay::learned_turn(const engine::AppAction& action)
{
    return learned_turn(action, action.name);
}

bool AssignOverlay::learned_turn(const engine::AppAction& action, const std::string& target)
{
    if (!action.continuous) {
        return false;
    }
    float delta = 0.0f; // a knob not heard before: its first move only says where it is
    if (const auto it = learned_.find(action.name); it != learned_.end()) {
        delta = action.value - it->second;
        it->second = action.value;
    } else {
        learned_.emplace(action.name, action.value);
    }
    return hold_turn(action.name, target, delta);
}

bool AssignOverlay::free_turn(const engine::AppAction& knob, const std::string& target, float delta)
{
    const std::string name = "midi:ch" + std::to_string(knob.channel) + ":cc:" + std::to_string(knob.cc);
    return hold_turn(name, target, delta);
}

void AssignOverlay::collect(juce::Component& in, std::vector<Item>& out) const
{
    for (auto* child : in.getChildren()) {
        if (child == this || !child->isVisible()) {
            continue;
        }
        if (auto* knob = dynamic_cast<ModulatedControl*>(child); knob != nullptr) {
            const auto& action = knob->mod_action();
            if (!action.empty()) {
                if (const auto t = ui::assign_target(model_, action, mode_.modulator())) {
                    auto r = root_.getLocalArea(knob, knob->getLocalBounds());
                    // Clipped by the parents (a control half outside its block).
                    for (auto* p = knob->getParentComponent(); p != nullptr && p != &root_; p = p->getParentComponent()) {
                        r = r.getIntersection(root_.getLocalArea(p, p->getLocalBounds()));
                    }
                    if (!r.isEmpty()) {
                        out.push_back({action, *t, r, std::nullopt, false});
                    }
                }
            }
            continue;
        }
        collect(*child, out);
    }
}

void AssignOverlay::tick()
{
    const bool was = mode_.active();
    mode_.validate(model_);
    if (was && !mode_.active() && on_active) {
        on_active(false); // the modulator went away
    }
    if (!mode_.active()) {
        if (isVisible()) {
            setVisible(false);
        }
        items_.clear();
        down_action_.reset();
        return;
    }
    bool full = false;
    if (getBounds() != root_.getLocalBounds()) {
        setBounds(root_.getLocalBounds());
        full = true;
    }
    if (!isVisible()) {
        setVisible(true);
        toFront(false);
        full = true;
    }

    std::vector<Item> items;
    collect(root_, items);
    if (extra_targets) {
        for (auto& [action, rect] : extra_targets()) {
            if (const auto t = ui::assign_target(model_, action, mode_.modulator()); t && !rect.isEmpty()) {
                items.push_back({action, *t, rect, std::nullopt, false});
            }
        }
    }
    for (auto& it : items) {
        if (const auto a = ui::find_assignment(model_, mode_.modulator(), it.address)) {
            it.range = ui::mod_range_of(*a);
        }
        it.pressed = mode_.pressing() && ((down_action_ && *down_action_ == it.action) ||
                                         (mode_.holding() && hold_action_ == it.action));
    }
    if (mode_.pressing() && !down_action_ && !mode_.holding()) {
        mode_.cancel();
    }

    auto pass = pass_through ? pass_through() : std::vector<juce::Rectangle<int>>{};
    const auto area = banner_area ? banner_area() : std::nullopt;
    const auto asn = asn_area ? asn_area(mode_.modulator()) : std::nullopt;
    const auto text = str(ui::assign_banner_text(mode_.modulator(), model_.modulators().settings[mode_.modulator()].type,
                                                 mode_.one_shot(), mode_.holding()));
    juce::Rectangle<int> done;
    if (area) {
        int right = area->getRight() - 8;
        for (const auto& p : pass) {
            if (area->intersects(p)) {
                right = std::min(right, p.getX() - 8); // left of PANIC
            }
        }
        done = juce::Rectangle<int>(right - 96, area->getY() + 4, 96, area->getHeight() - 8);
    }

    if (!full && (items.size() != items_.size() || pass != pass_ || area != banner_area_ || asn != asn_ ||
                  text != banner_ || done != done_)) {
        full = true;
    }
    if (!full) {
        for (std::size_t i = 0; i < items.size(); ++i) {
            if (items[i].rect != items_[i].rect || items[i].action != items_[i].action) {
                full = true;
                break;
            }
        }
    }
    if (full) {
        repaint();
    } else {
        for (std::size_t i = 0; i < items.size(); ++i) {
            if (!(items[i] == items_[i])) {
                repaint(items[i].rect.expanded(2));
            }
        }
    }
    items_ = std::move(items);
    pass_ = std::move(pass);
    banner_area_ = area;
    asn_ = asn;
    banner_ = text;
    done_ = done;
}

const AssignOverlay::Item* AssignOverlay::item_at(juce::Point<int> p) const
{
    const Item* best = nullptr;
    for (const auto& it : items_) {
        if (it.rect.contains(p) && (best == nullptr || it.rect.getWidth() * it.rect.getHeight() <
                                                           best->rect.getWidth() * best->rect.getHeight())) {
            best = &it;
        }
    }
    return best;
}

void AssignOverlay::report(ui::AssignResult r)
{
    if (r == ui::AssignResult::full && post_message) {
        post_message("MODULATION FULL: 256 ASSIGNMENTS", true);
    }
}

void AssignOverlay::press_at(juce::Point<int> p)
{
    down_action_.reset();
    down_done_ = false;
    down_at_ = p;
    if (!mode_.active()) {
        return;
    }
    if (!done_.isEmpty() && done_.contains(p)) {
        down_done_ = true;
        return;
    }
    if (const auto* it = item_at(p); it != nullptr && mode_.press(model_, it->address)) {
        down_action_ = it->action;
    }
    tick();
}

void AssignOverlay::drag_to(juce::Point<int> p)
{
    if (!down_action_ || !mode_.pressing()) {
        return;
    }
    report(mode_.drag(model_, p.y - down_at_.y));
    tick();
}

void AssignOverlay::release_at(juce::Point<int> p)
{
    if (down_done_) {
        down_done_ = false;
        if (done_.contains(p)) {
            end();
        }
        return;
    }
    if (down_action_) {
        const bool was = mode_.active();
        const auto before = mode_.modulator();
        report(mode_.release(model_));
        down_action_.reset();
        tick();
        announce(was, before); // one-shot: ended
    }
}

bool AssignOverlay::hitTest(int x, int y)
{
    if (!mode_.active()) {
        return false;
    }
    const juce::Point<int> p(x, y);
    return std::none_of(pass_.begin(), pass_.end(), [&](const juce::Rectangle<int>& r) { return r.contains(p); });
}

void AssignOverlay::mouseDown(const juce::MouseEvent& e)
{
    press_at(e.getEventRelativeTo(&root_).getPosition());
}

void AssignOverlay::mouseDrag(const juce::MouseEvent& e)
{
    drag_to(e.getEventRelativeTo(&root_).getPosition());
}

void AssignOverlay::mouseUp(const juce::MouseEvent& e)
{
    release_at(e.getEventRelativeTo(&root_).getPosition());
}

// ---------------------------------------------------------------------------
// Painting

juce::String AssignOverlay::chip_text(const Item& item)
{
    return item.range ? str(ui::mod_range_percent_text(*item.range)) : juce::String("+");
}

juce::Rectangle<int> AssignOverlay::chip_rect(const Item& item)
{
    const int w = item.range ? std::max(40, 8 + 7 * chip_text(item).length()) : 16; // "-25..+25%": 72
    return juce::Rectangle<int>(item.rect.getRight() - w, item.rect.getY(), w, 14).getIntersection(item.rect);
}

void AssignOverlay::paint_item(juce::Graphics& g, const Item& item) const
{
    const auto lav = theme::lavender;
    g.setColour(lav);
    const auto r = item.rect;
    if (item.pressed) {
        g.drawRect(r, 3);
    } else if (item.range) {
        g.drawRect(r, 2);
    } else {
        theme::dashed_frame(g, r.toFloat().reduced(1.0f), 4.0f, 3.0f, 2.0f);
    }
    g.fillRect(chip_rect(item));
}

void AssignOverlay::paint(juce::Graphics& g)
{
    if (!mode_.active()) {
        return;
    }
    const auto clip = g.getClipBounds();
    const auto lav = theme::lavender;
    auto bounds = getLocalBounds();

    // The veil: everything but the targets, the lit ASN and the banner.
    {
        juce::Graphics::ScopedSaveState s(g);
        for (const auto& it : items_) {
            if (it.rect.intersects(clip)) {
                g.excludeClipRegion(it.rect);
            }
        }
        if (asn_) {
            g.excludeClipRegion(*asn_);
        }
        if (banner_area_) {
            g.excludeClipRegion(*banner_area_);
        }
        g.setColour(theme::background.withAlpha(veil_alpha));
        g.fillRect(bounds);
    }

    // The banner over the top bar (what passes through it, PANIC, stays).
    if (banner_area_ && banner_area_->intersects(clip)) {
        juce::Graphics::ScopedSaveState s(g);
        for (const auto& p : pass_) {
            if (banner_area_->intersects(p)) {
                g.excludeClipRegion(p);
            }
        }
        g.setColour(lav);
        g.fillRect(*banner_area_);
        g.setColour(theme::background);
        g.fillRect(done_);
        g.setFont(theme::font(16.0f));
        const auto line = banner_area_->withLeft(banner_area_->getX() + 16).withRight(done_.getX() - 12);
        text_cache::draw_fitted(g, banner_, line, juce::Justification::centredLeft, 1, 0.6f, theme::background);
        text_cache::draw(g, "DONE", done_, juce::Justification::centred, false, lav);
    }

    // The lit ASN of the assigning tile.
    if (asn_ && asn_->intersects(clip)) {
        g.setColour(lav);
        g.fillRect(*asn_);
        g.setFont(theme::font(asn_->getHeight() < 30 ? 10.0f : 11.0f));
        text_cache::draw(g, "ASN", *asn_, juce::Justification::centred, false, theme::background);
    }

    // The outlines and chips: shapes first, then the texts.
    for (const auto& it : items_) {
        if (it.rect.expanded(2).intersects(clip)) {
            paint_item(g, it);
        }
    }
    g.setFont(theme::font(11.0f));
    for (const auto& it : items_) {
        if (it.rect.intersects(clip)) {
            text_cache::draw(g, chip_text(it), chip_rect(it), juce::Justification::centred, false, theme::background);
        }
    }

    // The 4 px frame round the screen.
    g.setColour(lav);
    g.fillRect(bounds.removeFromTop(frame_px));
    g.fillRect(bounds.removeFromBottom(frame_px));
    g.fillRect(bounds.removeFromLeft(frame_px));
    g.fillRect(bounds.removeFromRight(frame_px));
}

} // namespace pun::app
