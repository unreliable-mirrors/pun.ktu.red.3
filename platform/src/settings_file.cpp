// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/settings_file.hpp>

#include <pun/platform/app_folders.hpp>

namespace pun::platform {

juce::File SettingsFile::default_location()
{
    // Issue #274: the settings folder of app_folders.hpp.
    return juce::File(juce::String(app_folder(AppFolder::settings).wstring().c_str())).getChildFile("audio-device.xml");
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
