// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/settings_file.hpp>

namespace pun::platform {

juce::File SettingsFile::default_location()
{
    return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
        .getChildFile("pun.ktu.red.3")
        .getChildFile("audio-device.xml");
}

std::unique_ptr<juce::XmlElement> SettingsFile::load() const
{
    if (!file_.existsAsFile()) {
        return nullptr;
    }
    return juce::XmlDocument::parse(file_);
}

bool SettingsFile::save(const juce::XmlElement& state) const
{
    if (!file_.getParentDirectory().createDirectory()) {
        return false;
    }
    return state.writeTo(file_); // XmlElement::writeTo uses a TemporaryFile and replaces the target
}

} // namespace pun::platform
