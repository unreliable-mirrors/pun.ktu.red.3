// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// One note-name convention for everything the UI prints (issue #94):
// C3 = 60 (ADR 0021), sharps as "C#". The TRACKS cell's IDLE root, the
// KEYS readout, SOUND IN's root and key, the utility window: all of them
// name notes through this function.

#include <string>

namespace pun::ui {

// "C3" for 60, "C#3" for 61, "A2" for 57, "C-2" for 0, "G8" for 127.
// Out-of-range notes are clamped to 0-127.
[[nodiscard]] std::string note_name(int note);

} // namespace pun::ui
