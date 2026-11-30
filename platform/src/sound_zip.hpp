// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Shared by the set file and the instruments pack (issue #244, ADR 0285;
// platform only, not a public header): a saved sound read from a stream (a
// .punk3sound inside a pack's zip), and JSON text parsed with the set
// reader's depth limit.

#include <pun/platform/set_file.hpp>

#include <juce_core/juce_core.h>

#include <memory>
#include <string_view>

namespace pun::platform::detail {

// SetFile::read_sound's read, from `stream` (a zip; seekable, as a stored
// zip entry's or a memory stream). Reasons as read_sound's, NOT A ZIP for a
// stream that isn't one (SOUND NOT FOUND never: the stream is the file).
[[nodiscard]] SetReadResult read_sound_from(std::unique_ptr<juce::InputStream> stream);

// JSON text as JUCE's var; false when it isn't JSON, or nests deeper than
// the set reader allows (issue #200: JUCE's parser recurses per level).
[[nodiscard]] bool parse_json_text(std::string_view json, juce::var& root);

} // namespace pun::platform::detail
