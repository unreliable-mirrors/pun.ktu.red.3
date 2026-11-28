// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "MacroKnobs.h"

#include <pun/ui/modulators.hpp>

#include <string>

namespace pun::app {

MacroKnobController::MacroKnobController(ui::ViewModel& model, FreeKnobController& free_knob, AssignOverlay& assign)
    : model_(model), free_knob_(free_knob), assign_(assign)
{
}

bool MacroKnobController::jumps(std::size_t modulator) const
{
    const engine::Mapping* m = mapping ? mapping() : nullptr;
    return m != nullptr && ui::macro_jumps(*m, modulator);
}

bool MacroKnobController::route(const engine::AppAction& action, double now_ms)
{
    const auto knob = ui::parse_macro_knob_action(action.name);
    if (!knob) {
        return false;
    }
    if (!action.continuous) {
        return true; // a macro knob bound to a key or a pad: nothing to turn
    }
    const auto macro = ui::macro_of_knob(model_.modulators().settings, *knob);
    if (!macro) {
        // No MACRO on this knob: it is a free knob (ADR 0151).
        (void)pickup_.turn(model_, *knob, action.value, false); // forgets its macro
        if (action.cc >= 0) {
            engine::AppAction free = action;
            free.name = std::string(engine::free_knob_action);
            free_knob_.turn(free, now_ms);
        }
        return true;
    }
    free_knob_.hear(action);
    const auto value = ui::mod_action_name({ui::ModAction::Kind::ctl, *macro, ui::ModCtl::macro_value});
    if (assign_.learned_turn(action, value)) {
        return true; // a held ASN pad assigned the MACRO's Value instead
    }
    (void)pickup_.turn(model_, *knob, action.value, jumps(*macro));
    return true;
}

std::optional<float> MacroKnobController::hint(std::size_t modulator) const
{
    return pickup_.hint(model_, modulator, jumps(modulator));
}

} // namespace pun::app
