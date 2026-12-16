// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// ABOUT... (issue #401, ADR 0421): what this build is, for the ABOUT tab and
// its COPY. The version is the engine's (the app's); the commit, date and preset come from
// the header cmake/PunBuildInfo.cmake makes on every build ("unknown"
// without git); the platform and architecture from the compiler.

#include <pun/ui/about_view.hpp>

namespace pun::app {

[[nodiscard]] ui::BuildInfo build_info();

} // namespace pun::app
