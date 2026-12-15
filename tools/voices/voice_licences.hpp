// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The VOICES pack builder's own allow-list (issue #349, ADR 0413): the
// licences a voice may have to go into a pack sold with the app. A Piper
// voice's rights come from the recordings it was trained on, and from those
// of the voice it was fine-tuned from (its base): both must be on this list.
// Only licences that allow selling, with at most an attribution, are here: no
// "NC" (non-commercial), no research-only, no share-alike (whether it would
// reach the pack is a lawyer's question, ADR 0413), no "all rights
// reserved". Changing this list is a decision: an ADR first.

#include <algorithm>
#include <array>
#include <string>
#include <string_view>

namespace pun::tools {

inline constexpr std::array<std::string_view, 5> allowed_voice_licences{
    "public-domain", // e.g. LJ Speech, LibriVox recordings
    "CC0-1.0",
    "CC-BY-4.0", // attribution in the pack's README and the app's notices
    "MIT",
    "Apache-2.0",
};

[[nodiscard]] inline bool voice_licence_allowed(std::string_view licence) noexcept
{
    return std::find(allowed_voice_licences.begin(), allowed_voice_licences.end(), licence) !=
           allowed_voice_licences.end();
}

// Why a voice may not go into the pack ("" when it may): its licence, and its
// base's when it was fine-tuned from another voice ("" base_licence: trained
// from scratch).
[[nodiscard]] inline std::string voice_licence_problem(std::string_view licence, std::string_view base_licence)
{
    std::string allowed;
    for (const auto l : allowed_voice_licences) {
        allowed += (allowed.empty() ? "" : ", ") + std::string(l);
    }
    if (licence.empty()) {
        return "no licence given (allowed: " + allowed + ")";
    }
    if (!voice_licence_allowed(licence)) {
        return "its licence " + std::string(licence) + " isn't allowed (allowed: " + allowed + ")";
    }
    if (!base_licence.empty() && !voice_licence_allowed(base_licence)) {
        return "its base voice's licence " + std::string(base_licence) + " isn't allowed (allowed: " + allowed + ")";
    }
    return {};
}

} // namespace pun::tools
