// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

#include <juce_core/juce_core.h>

namespace pun::platform {

// One line describing the build: engine and JUCE versions, driver types.
[[nodiscard]] juce::String describe();

} // namespace pun::platform
