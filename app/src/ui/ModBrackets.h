// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Modulation brackets on the target controls (issue #126; ADR 0064, 0147,
// 0163): the driver. About 30 times a second (and at once when the bank
// changed) it walks the frame for visible ModulatedControls whose value action
// maps to a target (ui::mod_target_of, as assign mode's overlay does, 0162),
// and sets each one's brackets from the latest readout
// (ui::mod_brackets_of). A control repaints only when its brackets changed
// (ModulatedControl::set_mod_brackets; normals rounded to 1/2048); a control
// that had brackets and is gone from the walk (hidden, or no longer a
// target) is cleared. The controls draw them (ModulatedControl::draw_brackets),
// so assign mode's veil leaves them visible on its targets.
//
// Nothing is walked while the readout has no assignments and no control
// shows brackets.

#include "Controls.h"

#include <pun/engine/mod_params.hpp>
#include <pun/ui/view_model.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace pun::app {

class ModBracketsDriver {
public:
    ModBracketsDriver(ui::ViewModel& model, juce::Component& root);

    // Every frame, after the blocks' update. `force`: the bank changed (an
    // assignment came or went); else at most every mod_brackets::interval_ms.
    void tick(double now_ms, bool force = false);

    struct Target {
        ModulatedControl* control = nullptr; // valid until the next tick
        engine::ModAddress address{};
    };
    // The last walk's targets on screen, and how many controls changed.
    [[nodiscard]] const std::vector<Target>& targets() const noexcept { return targets_; }
    [[nodiscard]] std::size_t changed() const noexcept { return changed_; }
    [[nodiscard]] std::size_t walks() const noexcept { return walks_; }

    // Debug (--demo-modulators): keep what each target control shows, so
    // the demo's readouts can start from it (`shown_base`: the target's 0..1
    // under the control's value; none when no control shows it).
    void set_keep_bases(bool on) noexcept { keep_bases_ = on; }
    [[nodiscard]] std::optional<float> shown_base(const engine::ModAddress& address, std::uint8_t kind) const;

private:
    void collect(juce::Component& in);

    struct Base {
        engine::ModAddress address{};
        ui::ValueSpec spec;
        float normal = 0.0f;
    };

    ui::ViewModel& model_;
    juce::Component& root_;
    double last_ms_ = -1.0e9;
    std::vector<Target> targets_;
    std::vector<juce::Component::SafePointer<ModulatedControl>> bracketed_;
    std::size_t changed_ = 0;
    std::size_t walks_ = 0;
    bool keep_bases_ = false;
    std::vector<Base> bases_;
};

} // namespace pun::app
