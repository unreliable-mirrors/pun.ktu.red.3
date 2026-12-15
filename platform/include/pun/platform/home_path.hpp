// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The log writes the user's home folder as `~` (issue #381, ADR 0408), so a
// pasted log doesn't carry the user's name:
//   C:\Users\ann\Documents\pun.ktu.red.3\sets\a.punset  ->  ~\Documents\pun.ktu.red.3\sets\a.punset
//   /home/ann/.config/pun.ktu.red.3/audio-device.xml    ->  ~/.config/pun.ktu.red.3/audio-device.xml
//
// Windows paths match whatever their case and with either slash; POSIX paths
// match exactly. Only a whole folder name matches: with the home C:\Users\ann,
// C:\Users\anna stays as it is. The rest of the path is kept as written.

#include <juce_core/juce_core.h>

#include <memory>
#include <string>
#include <string_view>

namespace pun::platform {

enum class PathStyle { windows, posix };

// `text` with every occurrence of the folder `home` written as `~`. A home
// that is empty or a root (`/`, `C:\`) changes nothing. Pure.
[[nodiscard]] std::string home_as_tilde(std::string_view text, std::string_view home, PathStyle style);

// This machine's home folder (%USERPROFILE% on Windows, $HOME elsewhere;
// JUCE's user home folder when the variable isn't set) and path style.
[[nodiscard]] std::string this_home_folder();
[[nodiscard]] PathStyle this_path_style() noexcept;

// `text` with this machine's home folder written as `~`.
[[nodiscard]] std::string home_as_tilde(std::string_view text);

// The app's log file: a juce::FileLogger that writes every message with the
// home folder as `~` (the home and style are given, so a test can pick them).
class HomeTildeFileLogger final : public juce::Logger {
public:
    HomeTildeFileLogger(const juce::File& file, const juce::String& welcome, juce::int64 max_initial_size,
                        std::string home, PathStyle style);

    // As juce::FileLogger's.
    [[nodiscard]] const juce::File& getLogFile() const noexcept { return inner_->getLogFile(); }

protected:
    void logMessage(const juce::String& message) override;

private:
    std::string home_;
    PathStyle style_;
    std::unique_ptr<juce::FileLogger> inner_;
};

} // namespace pun::platform
