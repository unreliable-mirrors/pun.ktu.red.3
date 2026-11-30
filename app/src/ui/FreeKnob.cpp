// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "FreeKnob.h"

#include "TextCache.h"
#include "Theme.h"

#include <pun/ui/panel_knobs.hpp>

#include <algorithm>

namespace pun::app {

FreeKnobTag::FreeKnobTag()
{
    setInterceptsMouseClicks(false, false);
    setWantsKeyboardFocus(false);
    setOpaque(true);
}

void FreeKnobTag::paint(juce::Graphics& g)
{
    g.fillAll(theme::lavender);
    g.setFont(theme::font(11.0f));
    text_cache::draw(g, "KNOB", getLocalBounds(), juce::Justification::centred, false, theme::background);
}

FreeKnobController::FreeKnobController(juce::Component& root) : root_(root)
{
    root_.addChildComponent(tag_);
    tag_.setAlwaysOnTop(true);
    root_.addMouseListener(this, true);
}

FreeKnobController::~FreeKnobController()
{
    root_.removeMouseListener(this);
    root_.removeChildComponent(&tag_);
}

void FreeKnobController::touch(const std::string& action)
{
    if (paused && paused()) {
        return;
    }
    model_.touch(action);
    if (control_ != nullptr && control_->knob_action() != action) {
        control_ = nullptr;
    }
}

void FreeKnobController::mouseDown(const juce::MouseEvent& e)
{
    if (paused && paused()) {
        return;
    }
    for (auto* c = e.eventComponent; c != nullptr && c != &root_; c = c->getParentComponent()) {
        if (auto* knob = dynamic_cast<ValueControl*>(c); knob != nullptr) {
            if (!knob->knob_action().empty() && !knob->unavailable()) {
                model_.touch(knob->knob_action());
                control_ = knob;
            }
            return;
        }
    }
}

void FreeKnobController::turn(const engine::AppAction& knob, double now_ms)
{
    const auto delta = model_.turn(knob.channel, knob.cc, ui::FreeKnob::cc_value(knob.value));
    if (!delta || (paused && paused())) {
        return;
    }
    if (panel_turn && panel_turn(knob, *delta, now_ms)) {
        return; // issue #236: a focused panel's knob
    }
    if (!model_.has_target() || !read || !perform) {
        return;
    }
    const std::string target = model_.target();
    if (intercept && intercept(knob, target, *delta)) {
        return;
    }
    const auto now = read(target);
    if (!now) {
        model_.clear();
        place_tag(now_ms);
        return;
    }
    const float value = model_.moved(*now, *delta);
    engine::AppAction set;
    set.name = target;
    set.pressed = true;
    set.time = knob.time;
    set.value = value;
    set.continuous = true;
    perform(set);
    model_.wrote(value, read(target).value_or(value), now_ms);
    place_tag(now_ms);
}

void FreeKnobController::hear(const engine::AppAction& knob)
{
    if (knob.cc >= 0) {
        (void)model_.turn(knob.channel, knob.cc, ui::FreeKnob::cc_value(knob.value));
    }
}

void FreeKnobController::tick(double now_ms)
{
    if (model_.has_target() && read && !read(model_.target())) {
        model_.clear(); // its control went away (an effect removed...)
    }
    place_tag(now_ms);
}

ValueControl* FreeKnobController::find(juce::Component& in) const
{
    for (auto* child : in.getChildren()) {
        if (!child->isVisible() || child == &tag_) {
            continue;
        }
        if (auto* knob = dynamic_cast<ValueControl*>(child); knob != nullptr) {
            if (knob->knob_action() == model_.target()) {
                return knob;
            }
            continue;
        }
        if (auto* found = find(*child)) {
            return found;
        }
    }
    return nullptr;
}

void FreeKnobController::place_tag(double now_ms)
{
    const auto hide = [&] {
        if (tag_.isVisible()) {
            tag_.setVisible(false);
        }
    };
    if (!model_.has_target()) {
        control_ = nullptr;
        hide();
        return;
    }
    const auto& target = model_.target();
    if (control_ != nullptr && (control_->knob_action() != target || !control_->isShowing())) {
        control_ = nullptr;
    }
    const bool dragging = control_ != nullptr && control_->dragging();
    if (!model_.tag_shown(now_ms, dragging)) {
        hide();
        return;
    }
    if (control_ == nullptr) {
        control_ = find(root_); // shown again, rebuilt, or another track's
        if (control_ != nullptr && !control_->isShowing()) {
            control_ = nullptr;
        }
    }
    std::optional<juce::Rectangle<int>> r;
    if (control_ != nullptr) {
        r = root_.getLocalArea(control_.getComponent(), control_->getLocalBounds());
    } else if (rect_of) {
        r = rect_of(target);
    }
    if (!r || r->isEmpty()) {
        hide();
        return;
    }
    const int inset = tag_inset ? tag_inset(target) : 0; // issue #236: left of a K tag
    juce::Rectangle<int> tag(r->getRight() - inset - FreeKnobTag::width, r->getY(), FreeKnobTag::width,
                             FreeKnobTag::height);
    if (control_ != nullptr) {
        // Issue #243: a value drawn in the label row (a horizontal slider's)
        // stays clear: the tag just left of it.
        if (const auto v = control_->label_row_value(); !v.isEmpty()) {
            const auto value = root_.getLocalArea(control_.getComponent(), v);
            if (tag.intersects(value)) {
                tag.setX(std::max(r->getX(), value.getX() - ui::knob_tag_value_gap - FreeKnobTag::width));
            }
        }
    }
    if (tag_.getBounds() != tag) {
        tag_.setBounds(tag);
    }
    if (!tag_.isVisible()) {
        tag_.setVisible(true);
    }
}

} // namespace pun::app
