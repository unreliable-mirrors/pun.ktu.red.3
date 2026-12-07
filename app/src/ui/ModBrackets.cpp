// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "ModBrackets.h"

#include <pun/ui/assign_mode.hpp>
#include <pun/ui/mod_brackets.hpp>

#include <algorithm>

namespace pun::app {

ModBracketsDriver::ModBracketsDriver(ui::ViewModel& model, juce::Component& root) : model_(model), root_(root) {}

void ModBracketsDriver::collect(juce::Component& in)
{
    for (auto* child : in.getChildren()) {
        if (!child->isVisible()) {
            continue;
        }
        if (auto* knob = dynamic_cast<ModulatedControl*>(child); knob != nullptr) {
            const auto& action = knob->mod_action();
            if (!action.empty()) {
                if (const auto t = ui::mod_target_of(model_, action)) {
                    targets_.push_back({knob, *t});
                }
            }
            continue;
        }
        collect(*child);
    }
}

void ModBracketsDriver::tick(double now_ms, bool force)
{
    if (!force && now_ms - last_ms_ < ui::mod_brackets::interval_ms) {
        return;
    }
    last_ms_ = now_ms;
    changed_ = 0;
    const auto& view = model_.modulators();
    // Drop the gone controls (a TRACK FX slot rebuilt).
    bracketed_.erase(std::remove_if(bracketed_.begin(), bracketed_.end(),
                                    [](const auto& p) { return p.getComponent() == nullptr; }),
                     bracketed_.end());
    targets_.clear();
    if (view.readouts.empty() && bracketed_.empty() && !keep_bases_) {
        return;
    }
    ++walks_;
    collect(root_);
    if (keep_bases_) {
        bases_.clear();
        for (const auto& t : targets_) {
            bases_.push_back({t.address, t.control->mod_spec(), t.control->mod_normal()});
        }
    }

    std::vector<juce::Component::SafePointer<ModulatedControl>> now;
    for (const auto& t : targets_) {
        auto b = ui::mod_brackets_of(view, t.address, t.control->mod_spec());
        const bool has = !b.empty();
        if (t.control->set_mod_brackets(std::move(b))) {
            ++changed_;
        }
        if (has) {
            now.emplace_back(t.control);
        }
    }
    // The ones no longer on screen as a target lose theirs.
    for (auto& p : bracketed_) {
        auto* c = p.getComponent();
        if (c != nullptr && std::none_of(now.begin(), now.end(), [&](const auto& q) { return q.getComponent() == c; })) {
            if (c->set_mod_brackets({})) {
                ++changed_;
            }
        }
    }
    bracketed_ = std::move(now);
}

std::optional<float> ModBracketsDriver::shown_base(const engine::ModAddress& address, std::uint8_t kind) const
{
    for (const auto& b : bases_) {
        if (b.address == address) {
            const auto map = ui::mod_normal_map(address, kind, b.spec);
            return ui::mod_target_normal(address, kind, b.spec, map, b.normal);
        }
    }
    return std::nullopt;
}

} // namespace pun::app
