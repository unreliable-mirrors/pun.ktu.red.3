// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/panel_knobs.hpp>

#include <algorithm>
#include <cmath>

namespace pun::ui {

namespace {
constexpr float same_epsilon = 1.0e-4f;

bool contains(const Rect& r, int x, int y) noexcept
{
    return !r.empty() && x >= r.x && x < r.right() && y >= r.y && y < r.bottom();
}
} // namespace

const KnobPanel* panel_by_id(const std::vector<KnobPanel>& panels, std::string_view id) noexcept
{
    if (id.empty()) {
        return nullptr;
    }
    for (const auto& p : panels) {
        if (p.id == id) {
            return &p;
        }
    }
    return nullptr;
}

const KnobPanel* panel_at(const std::vector<KnobPanel>& panels, int x, int y) noexcept
{
    for (auto it = panels.rbegin(); it != panels.rend(); ++it) {
        for (const auto& a : it->areas) {
            if (contains(a, x, y)) {
                return &*it;
            }
        }
    }
    return nullptr;
}

std::vector<KnobPanel> merge_panels(std::vector<KnobPanel> panels)
{
    std::vector<KnobPanel> out;
    out.reserve(panels.size());
    for (auto& p : panels) {
        auto it = std::find_if(out.begin(), out.end(), [&](const KnobPanel& o) { return o.id == p.id; });
        if (it == out.end()) {
            out.push_back(std::move(p));
            continue;
        }
        if (it->controls.empty()) {
            it->controls = std::move(p.controls);
        }
        it->follows_track = it->follows_track || p.follows_track;
        it->areas.insert(it->areas.end(), p.areas.begin(), p.areas.end());
        if (it->control_rects.size() < p.control_rects.size()) {
            it->control_rects.resize(p.control_rects.size());
        }
        for (std::size_t i = 0; i < p.control_rects.size(); ++i) {
            if (it->control_rects[i].empty()) {
                it->control_rects[i] = p.control_rects[i];
            }
        }
    }
    return out;
}

bool knob_learned(const engine::InputMapper& mapper, const ModBank& bank, int channel, int cc)
{
    const std::string control = "midi:ch" + std::to_string(channel) + ":cc:" + std::to_string(cc);
    const engine::Binding* b = mapper.find(control);
    if (b == nullptr) {
        return false;
    }
    if (b->action.type != engine::ActionType::app) {
        return b->control == control; // a pattern (the default's placeholder parameter) leaves it free
    }
    if (const auto k = parse_macro_knob_action(b->action.app)) {
        return macro_of_knob(bank, *k).has_value(); // a macro knob with no MACRO is a free knob
    }
    return true;
}

// ---------------------------------------------------------------------------
// The knobs' order

const engine::Mapping::InputKnobs* KnobOrder::find(std::string_view input) const noexcept
{
    for (const auto& i : inputs_) {
        if (i.input == input) {
            return &i;
        }
    }
    return nullptr;
}

bool KnobOrder::hear(std::string_view input, int cc)
{
    if (!engine::is_free_knob_cc(cc)) {
        return false;
    }
    auto it = std::find_if(inputs_.begin(), inputs_.end(), [&](const auto& i) { return i.input == input; });
    if (it == inputs_.end()) {
        inputs_.push_back({std::string(input), {}});
        it = inputs_.end() - 1;
    }
    auto& ccs = it->ccs;
    const auto at = std::lower_bound(ccs.begin(), ccs.end(), cc);
    if (at != ccs.end() && *at == cc) {
        return false;
    }
    ccs.insert(at, cc);
    return true;
}

void KnobOrder::load(std::vector<engine::Mapping::InputKnobs> inputs)
{
    inputs_ = std::move(inputs);
    for (auto& i : inputs_) {
        std::erase_if(i.ccs, [](int cc) { return !engine::is_free_knob_cc(cc); });
        std::sort(i.ccs.begin(), i.ccs.end());
        i.ccs.erase(std::unique(i.ccs.begin(), i.ccs.end()), i.ccs.end());
    }
}

std::optional<int> KnobOrder::knob(std::string_view input, int cc, const Learned& learned) const
{
    const auto* in = find(input);
    if (in == nullptr || !engine::is_free_knob_cc(cc) || (learned && learned(cc))) {
        return std::nullopt;
    }
    int k = 0;
    for (const int c : in->ccs) {
        if (learned && learned(c)) {
            continue;
        }
        ++k;
        if (c == cc) {
            return k;
        }
    }
    return std::nullopt;
}

int KnobOrder::count(std::string_view input, const Learned& learned) const
{
    const auto* in = find(input);
    if (in == nullptr) {
        return 0;
    }
    int n = 0;
    for (const int c : in->ccs) {
        if (!(learned && learned(c))) {
            ++n;
        }
    }
    return n;
}

RoutedKnob route_knob(bool learned, std::optional<int> knob, const KnobPanel* panel) noexcept
{
    if (learned) {
        return {KnobRoute::learned, 0};
    }
    if (panel != nullptr && knob && *knob >= 1 && static_cast<std::size_t>(*knob) <= panel->controls.size()) {
        return {KnobRoute::panel, static_cast<std::size_t>(*knob - 1)};
    }
    return {KnobRoute::free, 0};
}

// ---------------------------------------------------------------------------
// Focus

void PanelFocus::focus(std::string_view id, double now_ms)
{
    if (id != id_) {
        id_.assign(id);
        controls_.clear();
        forget();
    }
    used_ms_ = now_ms;
}

void PanelFocus::clear() noexcept
{
    id_.clear();
    controls_.clear();
    forget();
    used_ms_ = -1.0e18;
}

const KnobPanel* PanelFocus::follow(const std::vector<KnobPanel>& panels)
{
    if (id_.empty()) {
        return nullptr;
    }
    const KnobPanel* p = panel_by_id(panels, id_);
    if (p == nullptr || p->controls.empty()) {
        clear(); // its panel went
        return nullptr;
    }
    if (p->controls != controls_) {
        controls_ = p->controls; // another list (another type): the moves start afresh
        forget();
    }
    return p;
}

bool PanelFocus::tags_shown(double now_ms) const noexcept
{
    return !id_.empty() && now_ms >= used_ms_ && now_ms - used_ms_ < panel_tag_ms;
}

float PanelFocus::moved(std::size_t control, float now, float delta) const noexcept
{
    float from = now;
    if (control < moves_.size()) {
        const auto& m = moves_[control];
        if (m.written && std::abs(now - m.read_back) <= same_epsilon) {
            from = m.set; // the value set is the truer one (a lagging status, a rounded step)
        }
    }
    return std::clamp(from + delta, 0.0f, 1.0f);
}

void PanelFocus::wrote(std::size_t control, float set, float read_back, double now_ms) noexcept
{
    if (control < moves_.size()) {
        moves_[control] = {true, set, read_back};
    }
    used_ms_ = now_ms;
}

// ---------------------------------------------------------------------------
// The K tags

std::string knob_tag_text(int knob)
{
    return "K" + std::to_string(knob);
}

int knob_tag_w(int knob) noexcept
{
    return knob >= 10 ? 22 : 16; // "K1" at 11 px and 2 px each side
}

Rect knob_tag_rect(const Rect& control, int knob) noexcept
{
    if (control.empty()) {
        return {};
    }
    const int w = std::min(knob_tag_w(knob), control.w);
    return {control.right() - w, control.y, w, std::min(knob_tag_h, control.h)};
}

} // namespace pun::ui
