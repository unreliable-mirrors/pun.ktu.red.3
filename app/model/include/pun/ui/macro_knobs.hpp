// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The macro knobs K1-K8 (issue #128; ADR 0064, 0165): MACROs on hardware
// knobs, with PICKUP by default and JUMP per macro.
//
// - Kn (the app value action "mod_macro_kn", engine::macro_knob_action; the
//   default mapping binds CC 70-77 on any channel) turns the Nth MACRO in
//   bank order (M1 first; a MACRO switched off still counts, so ON / OFF
//   doesn't move the others to another knob). With fewer than n MACROs, Kn
//   is a free knob (the frame hands its turn to the free knob, ADR 0151).
// - PICKUP (the default): a knob doesn't move its macro until it reaches or
//   passes the macro's value (its base value, the MACRO's Value setting;
//   what other modulators add to it doesn't count). Until then the tile
//   shows a hollow marker at the knob's position (hint()). Once picked up it
//   follows the knob, until the value is changed some other way (the
//   screen, a learned knob, a free knob) or the knob gets another macro.
// - JUMP: the macro takes the knob's value at once.
// - The choice is per modulator, an app-side setting saved with the mapping
//   (engine::Mapping::macro_jump); the editor shows it as MACRO's "Knob"
//   choice (PICKUP / JUMP), learnable as "mod_mNN_macro_pickup" (a press
//   toggles).
//
// JUCE-free; message thread only.

#include <pun/engine/input_mapping.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/ui/view_model.hpp>

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace pun::ui {

inline constexpr std::size_t macro_knob_count = static_cast<std::size_t>(engine::macro_knob_count);

// "mod_macro_k1" .. "mod_macro_k8" -> 0..7.
[[nodiscard]] std::optional<std::size_t> parse_macro_knob_action(std::string_view name) noexcept;
// "K1" .. "K8".
[[nodiscard]] std::string macro_knob_label(std::size_t knob);

using ModBank = std::array<engine::ModulatorSettings, engine::modulator_count>;
// The MACRO knob `knob` (0..7) turns: the (knob + 1)th MACRO in bank order.
[[nodiscard]] std::optional<std::size_t> macro_of_knob(const ModBank& bank, std::size_t knob) noexcept;
// The knob a MACRO is on (none: not a MACRO, or the 9th or later).
[[nodiscard]] std::optional<std::size_t> knob_of_macro(const ModBank& bank, std::size_t modulator) noexcept;

// PICKUP / JUMP, by modulator (Mapping::macro_jump).
[[nodiscard]] bool macro_jumps(const engine::Mapping& mapping, std::size_t modulator) noexcept;
[[nodiscard]] engine::Mapping with_macro_jump(engine::Mapping mapping, std::size_t modulator, bool jump);

// A mapping saved before issue #128 has no macro knobs: the default
// mapping's K bindings are added (before the catch-all CC pattern) for each
// knob with no binding on its control pattern ("midi:*:cc:70") and none to
// its action. Returns how many were added.
std::size_t add_macro_knobs(engine::Mapping& mapping);

class MacroPickup {
public:
    enum class Turn {
        none,    // no MACRO on this knob (the caller's fallback: the free knob)
        moved,   // the macro took the knob's value
        waiting, // PICKUP: not reached yet; the hint shows where the knob is
    };
    // One message from knob `knob` (0..7) at `value` (0..1).
    Turn turn(ViewModel& model, std::size_t knob, float value, bool jump);
    // A hollow marker's place (0..1) on MACRO `modulator`'s tile: its knob's
    // position while the knob hasn't picked the value up; none otherwise (and
    // always for a MACRO that JUMPs).
    [[nodiscard]] std::optional<float> hint(const ViewModel& model, std::size_t modulator, bool jump = false) const;
    // True while knob `knob` moves its macro (picked up, and the value is
    // still what it set).
    [[nodiscard]] bool picked(const ViewModel& model, std::size_t knob) const;

    // Within this of the value counts as reaching it (half a CC step).
    static constexpr float reach = 0.5f / 127.0f;

private:
    struct Knob {
        std::optional<float> position;      // the last message; none: not heard yet
        std::optional<std::size_t> macro;   // the macro it was on
        bool picked = false;
        float read_back = -1.0f;            // what the macro read right after the knob set it
    };
    [[nodiscard]] bool following(const ViewModel& model, const Knob& k) const;
    std::array<Knob, macro_knob_count> knobs_{};
};

} // namespace pun::ui
