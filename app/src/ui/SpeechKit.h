// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The speech library for the UI (issue #353): its voices, its languages and
// its render. All empty in a build without speech_render (Android, ADR 0380):
// a set's SPEECH sounds play there, new words can't be made.

#include <pun/ui/speech_panel.hpp>

#include <vector>

namespace pun::app {

struct SpeechKit {
    std::vector<ui::PickItem> voices;
    std::vector<ui::PickItem> languages; // by name
    ui::SpeechWork::Render render;
};

[[nodiscard]] SpeechKit speech_kit();
// Issue #349: every voice, the NEURAL ones read again from the voices folder
// (after a VOICES pack is installed; any thread but the audio thread).
[[nodiscard]] std::vector<ui::PickItem> speech_voice_items();

} // namespace pun::app
