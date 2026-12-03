// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/platform.hpp>

#include <pun/engine/version.hpp>
#include <pun/platform/audio_device_adapter.hpp>

namespace pun::platform {

juce::String describe()
{
    const auto engine_version = pun::engine::version();
    return "engine " + juce::String(engine_version.data(), engine_version.size())
         + ", JUCE " + juce::String(JUCE_MAJOR_VERSION) + "." + juce::String(JUCE_MINOR_VERSION)
         + "." + juce::String(JUCE_BUILDNUMBER)
#if JUCE_WINDOWS
         + (asio_enabled() ? ", ASIO + WASAPI" : ", WASAPI only (built without the ASIO SDK)");
#elif JUCE_LINUX && JUCE_JACK
         + ", ALSA + JACK";
#elif JUCE_LINUX
         + ", ALSA only (built without JACK)";
#elif JUCE_ANDROID
         + ", Oboe"; // issue #274: AAudio, or OpenSL ES where Oboe finds AAudio unreliable
#else
         + ", CoreAudio";
#endif
}

} // namespace pun::platform
