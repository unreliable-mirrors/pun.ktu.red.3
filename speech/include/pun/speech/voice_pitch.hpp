// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// A voice's speaking pitch (issue #407, ADR 0433 decision 16): the median F0
// of the voiced frames of a fixed test text, as WORLD's Harvest tracks it
// (world::track_pitch, 71 to 800 Hz). Measured offline only: the CLASSIC
// voices' are a table in the library (Voice::pitch; a test measures them
// again and fails when eSpeak NG's voices change), a NEURAL voice's by the
// VOICES pack builder into its pack.json. The app maps it to HIGH, MID or LOW
// (ui::pitch_range). Allocates, locks and takes a second or so a take: never
// the audio thread.

#include <cstddef>
#include <string>
#include <string_view>

namespace pun::speech {

// The text a voice is measured on, by the language it speaks it in
// ("en-us", "de"): English (any "en"), the first sentence of the Rainbow
// Passage, the reading phoneticians measure speaking pitch on; another
// language, the numbers one to ten as digits, which every reader here (eSpeak
// NG, OpenJTalk, most of piper-plus) says in its own language, so one text
// serves them all without a translation per language.
[[nodiscard]] std::string_view pitch_test_text(std::string_view language) noexcept;

// The median F0 (Hz) of the voiced frames of `audio`; 0 when under a fifth of
// a second, or under a third of its frames, is voiced (a whisper, silence).
[[nodiscard]] double median_pitch(const float* audio, std::size_t frames, double sample_rate);

// `voice` speaking pitch_test_text(language) in `language` (a NEURAL voice
// speaks its own whatever this says, but the text is chosen by it), `takes`
// times (a NEURAL voice's takes differ a little; a CLASSIC voice's never):
// the median of the takes' medians. When the language's text gives no pitch
// (piper-plus's Spanish, French and Portuguese say nothing for digits), the
// English one. 0 when it can't speak here or has no pitch.
[[nodiscard]] double speaking_pitch(const std::string& voice, const std::string& language, int takes = 1);

} // namespace pun::speech
