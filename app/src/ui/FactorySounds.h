// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The factory sounds (issue #182, ADR 0208): the library built into the exe
// (assets/sounds/factory-sounds.json, JUCE BinaryData `ui_sounds`), read
// once with the set file's track readers (platform::SetFile) into
// ui::FactorySound (pun/ui/factory_sounds.hpp). Message thread.

#include <pun/ui/factory_sounds.hpp>

#include <string>
#include <string_view>
#include <vector>

namespace pun::app {

// The built-in library's text.
[[nodiscard]] std::string_view factory_sounds_json();
// The built-in library, read on first use (empty if it could not be read:
// a test fails then, the picker shows no tiles).
[[nodiscard]] const std::vector<ui::FactorySound>& factory_sounds();
// A library's text as factory sounds; `reason` gets why it could not be
// read, or the names of entries skipped (an unknown family, no sound).
[[nodiscard]] std::vector<ui::FactorySound> read_factory_sounds(std::string_view json, std::string* reason = nullptr);

} // namespace pun::app
