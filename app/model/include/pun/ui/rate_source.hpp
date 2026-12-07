// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// A Rate's MOD source (issue #305, ADR 0348): the modulator, M1..M16, an
// effect's Rate follows. The effect's Rate control picks it (a stepped tile
// knob, 0..15) and reads it with its type. TREMOLO and AUTOPAN (TRACK FX)
// and the ARP (MIDI FX, issue #306) use it.

#include <pun/engine/mod_matrix.hpp>
#include <pun/ui/controls.hpp>
#include <pun/ui/view_model.hpp>

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace pun::ui {

// The picker's range: 0..15, M1..M16 (a double tap: M1).
[[nodiscard]] ValueSpec rate_source_spec();
// The source (0..15) at a value of that range, the nearest.
[[nodiscard]] std::size_t rate_source_at(float value) noexcept;
// "M9 STEP"; "M9 OFF" while the modulator is off, "M9 EMPTY" without a type;
// "M9" without the bank's settings. The tile writes it on two lines
// (TileKnob::set_source).
[[nodiscard]] std::string rate_source_text(std::size_t source, std::span<const engine::ModulatorSettings> modulators);
// What the effect follows now, 0..1; none while the source is empty or OFF
// (no movement), or before the first readout.
[[nodiscard]] std::optional<float> rate_source_output(const ViewModel::ModulatorsView& view, std::size_t source) noexcept;

} // namespace pun::ui
