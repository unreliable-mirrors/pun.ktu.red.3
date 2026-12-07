// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/rate_source.hpp>

#include <pun/ui/modulators.hpp>

#include <algorithm>
#include <cmath>

namespace pun::ui {

ValueSpec rate_source_spec()
{
    return ValueSpec{0.0f, static_cast<float>(engine::modulator_count - 1), 0.0f, 0, Curve::linear, ""};
}

std::size_t rate_source_at(float value) noexcept
{
    const float v = std::clamp(value == value ? value : 0.0f, 0.0f, static_cast<float>(engine::modulator_count - 1));
    return static_cast<std::size_t>(std::lround(v));
}

std::string rate_source_text(std::size_t source, std::span<const engine::ModulatorSettings> modulators)
{
    auto text = mod_slot_name(source);
    if (source < modulators.size()) {
        const auto& m = modulators[source];
        text += " ";
        text += m.type == engine::ModType::none ? std::string_view("EMPTY")
                : m.on                          ? mod_type_name(m.type)
                                                : std::string_view("OFF");
    }
    return text;
}

std::optional<float> rate_source_output(const ViewModel::ModulatorsView& view, std::size_t source) noexcept
{
    if (source >= engine::modulator_count || !view.sounding[source]) {
        return std::nullopt;
    }
    return std::clamp(view.output[source], 0.0f, 1.0f);
}

} // namespace pun::ui
