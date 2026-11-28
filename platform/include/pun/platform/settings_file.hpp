// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Device settings remembered between runs (issue #5): the XML the JUCE
// device manager produces (driver type, devices, rate, buffer size, enabled
// channels), kept in a small file. Message thread.

#include <juce_core/juce_core.h>

#include <memory>

namespace pun::platform {

class SettingsFile {
public:
    explicit SettingsFile(juce::File file) : file_(std::move(file)) {}

    // %APPDATA%/pun.ktu.red.3/audio-device.xml on Windows.
    [[nodiscard]] static juce::File default_location();

    // nullptr if the file is missing or not valid XML.
    [[nodiscard]] std::unique_ptr<juce::XmlElement> load() const;

    // Writes atomically (temporary file, then replace). False on failure.
    bool save(const juce::XmlElement& state) const;

    [[nodiscard]] const juce::File& file() const noexcept { return file_; }

private:
    juce::File file_;
};

} // namespace pun::platform
