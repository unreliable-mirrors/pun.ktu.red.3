// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/macro_knobs.hpp>
#include <pun/ui/modulators.hpp>

#include <algorithm>
#include <cmath>

namespace pun::ui {

namespace {

ModAction value_action(std::size_t modulator)
{
    return ModAction{ModAction::Kind::ctl, modulator, ModCtl::macro_value};
}

std::optional<float> macro_value(const ViewModel& model, std::size_t modulator)
{
    return mod_knob_normal(model, value_action(modulator));
}

} // namespace

std::optional<std::size_t> parse_macro_knob_action(std::string_view name) noexcept
{
    constexpr std::string_view prefix = "mod_macro_k";
    if (name.size() != prefix.size() + 1 || !name.starts_with(prefix)) {
        return std::nullopt;
    }
    const char c = name.back();
    if (c < '1' || c > static_cast<char>('0' + macro_knob_count)) {
        return std::nullopt;
    }
    return static_cast<std::size_t>(c - '1');
}

std::string macro_knob_label(std::size_t knob)
{
    return "K" + std::to_string(knob + 1);
}

std::optional<std::size_t> macro_of_knob(const ModBank& bank, std::size_t knob) noexcept
{
    std::size_t n = 0;
    for (std::size_t m = 0; m < bank.size(); ++m) {
        if (bank[m].type == engine::ModType::macro) {
            if (n == knob) {
                return m;
            }
            ++n;
        }
    }
    return std::nullopt;
}

std::optional<std::size_t> knob_of_macro(const ModBank& bank, std::size_t modulator) noexcept
{
    if (modulator >= bank.size() || bank[modulator].type != engine::ModType::macro) {
        return std::nullopt;
    }
    std::size_t n = 0;
    for (std::size_t m = 0; m < modulator; ++m) {
        n += bank[m].type == engine::ModType::macro ? 1 : 0;
    }
    return n < macro_knob_count ? std::optional<std::size_t>(n) : std::nullopt;
}

bool macro_jumps(const engine::Mapping& mapping, std::size_t modulator) noexcept
{
    return modulator < engine::modulator_count && (mapping.macro_jump & (1u << modulator)) != 0;
}

engine::Mapping with_macro_jump(engine::Mapping mapping, std::size_t modulator, bool jump)
{
    if (modulator < engine::modulator_count) {
        const auto bit = static_cast<std::uint16_t>(1u << modulator);
        mapping.macro_jump = static_cast<std::uint16_t>(jump ? (mapping.macro_jump | bit) : (mapping.macro_jump & ~bit));
    }
    return mapping;
}

std::size_t add_macro_knobs(engine::Mapping& mapping)
{
    std::size_t added = 0;
    for (int k = 1; k <= engine::macro_knob_count; ++k) {
        const std::string control = "midi:*:cc:" + std::to_string(engine::macro_knob_first_cc + k - 1);
        const std::string action = engine::macro_knob_action(k);
        const bool has = std::any_of(mapping.bindings.begin(), mapping.bindings.end(), [&](const engine::Binding& b) {
            return b.control == control || (b.action.type == engine::ActionType::app && b.action.app == action);
        });
        if (has) {
            continue;
        }
        // Before the first pattern that would take it (the catch-all), so it wins.
        auto at = std::find_if(mapping.bindings.begin(), mapping.bindings.end(), [&](const engine::Binding& b) {
            return b.control.find('*') != std::string::npos && engine::control_matches(b.control, "midi:ch1:cc:" +
                                                                   std::to_string(engine::macro_knob_first_cc + k - 1));
        });
        mapping.bindings.insert(at, {control, engine::app_value_action(action)});
        ++added;
    }
    return added;
}

bool MacroPickup::following(const ViewModel& model, const Knob& k) const
{
    if (!k.picked || !k.macro) {
        return false;
    }
    const auto v = macro_value(model, *k.macro);
    return v && std::abs(*v - k.read_back) < 1e-4f;
}

MacroPickup::Turn MacroPickup::turn(ViewModel& model, std::size_t knob, float value, bool jump)
{
    if (knob >= knobs_.size()) {
        return Turn::none;
    }
    auto& k = knobs_[knob];
    const auto before = k.position;
    k.position = value;
    const auto m = macro_of_knob(model.modulators().settings, knob);
    if (!m) {
        k.macro.reset();
        k.picked = false;
        return Turn::none;
    }
    const auto now = macro_value(model, *m);
    if (!now) {
        return Turn::none;
    }
    bool take = jump || (k.macro == m && following(model, k));
    if (!take) {
        // PICKUP: reached, or passed since the last message on the same macro.
        const float v = *now;
        take = std::abs(value - v) <= reach || (before && k.macro == m && (*before - v) * (value - v) <= 0.0f);
    }
    k.macro = m;
    if (!take) {
        k.picked = false;
        return Turn::waiting;
    }
    (void)perform_mod_value(model, value_action(*m), value);
    k.picked = true;
    k.read_back = macro_value(model, *m).value_or(value);
    return Turn::moved;
}

std::optional<float> MacroPickup::hint(const ViewModel& model, std::size_t modulator, bool jump) const
{
    if (jump) {
        return std::nullopt;
    }
    const auto knob = knob_of_macro(model.modulators().settings, modulator);
    if (!knob) {
        return std::nullopt;
    }
    const auto& k = knobs_[*knob];
    if (!k.position || following(model, k)) {
        return std::nullopt;
    }
    // Where it sits now on the macro (it can't have picked this one up yet).
    if (const auto v = macro_value(model, modulator); v && std::abs(*v - *k.position) <= reach) {
        return std::nullopt;
    }
    return k.position;
}

bool MacroPickup::picked(const ViewModel& model, std::size_t knob) const
{
    return knob < knobs_.size() && following(model, knobs_[knob]);
}

} // namespace pun::ui
