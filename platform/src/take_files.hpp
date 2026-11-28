// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Shared by the take library and the RECENT SOUNDS index (platform only, not
// a public header): the sidecar's JSON, both ways, and the atomic write.

#include <pun/platform/take_library.hpp>

#include <juce_core/juce_core.h>

#include <filesystem>
#include <optional>
#include <string>

namespace pun::platform::detail {

// Writes `text` to `path` through `<path>.part` and a rename. Empty on
// success, else why not; leaves no partial file.
[[nodiscard]] std::string write_text_atomically(const std::filesystem::path& path, const std::string& text);

// The sidecar's JSON object; `extra` is inserted before "root" (lines of the
// form `  "key": value,\n`).
[[nodiscard]] std::string take_metadata_json(const TakeMetadata& m, const std::string& extra = {});

// A parsed sidecar object back; nullopt unless it is one.
[[nodiscard]] std::optional<TakeMetadata> take_metadata_from_json(const juce::var& v);

} // namespace pun::platform::detail
