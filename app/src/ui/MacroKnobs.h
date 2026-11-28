// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The macro knobs K1-K8 (issue #128; ADR 0064, 0165): the frame's route for
// a macro knob's message ("mod_macro_k1" .. "mod_macro_k8", value actions;
// the default mapping binds CC 70-77). The logic is ui::MacroPickup
// (pun/ui/macro_knobs.hpp).
//
// - Kn with an Nth MACRO in bank order: while an ASN pad is held, the turn
//   assigns that MACRO's Value (AssignOverlay::learned_turn, as a learned
//   knob on Value would); else it moves the MACRO's Value, PICKUP or JUMP as
//   the mapping says (Mapping::macro_jump). The free knob still hears where
//   the knob is.
// - Kn with no such MACRO: a free knob (ADR 0151), the turn handed to the
//   free knob.
//
// Message thread only.

#include "AssignMode.h"
#include "FreeKnob.h"

#include <pun/engine/input_mapping.hpp>
#include <pun/ui/macro_knobs.hpp>
#include <pun/ui/view_model.hpp>

#include <cstddef>
#include <functional>
#include <optional>

namespace pun::app {

class MacroKnobController {
public:
    MacroKnobController(ui::ViewModel& model, FreeKnobController& free_knob, AssignOverlay& assign);

    // The mapping (its PICKUP / JUMP); unset or null: all PICKUP.
    std::function<const engine::Mapping*()> mapping;

    // An app action from the mapping: true when it was a macro knob's (taken).
    bool route(const engine::AppAction& action, double now_ms);
    // The PICKUP marker for a MACRO's tile (ModulatorsComponent::pickup_hint).
    [[nodiscard]] std::optional<float> hint(std::size_t modulator) const;
    [[nodiscard]] const ui::MacroPickup& pickup() const noexcept { return pickup_; }

private:
    [[nodiscard]] bool jumps(std::size_t modulator) const;

    ui::ViewModel& model_;
    FreeKnobController& free_knob_;
    AssignOverlay& assign_;
    ui::MacroPickup pickup_;
};

} // namespace pun::app
