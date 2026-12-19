// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Every app action name the app performs (FrameComponent::perform_app_action
// and the blocks' parsers), one of each kind and control, generated from the
// code's own tables (each family's kinds, controls and counts): a new kind or
// control is in the list without a change here. Shared by the MIDI learn
// words test and the set-wide UNDO test that runs every action (issue #462).

#include <string>
#include <vector>

namespace pun::test {

[[nodiscard]] std::vector<std::string> every_app_action();

} // namespace pun::test
