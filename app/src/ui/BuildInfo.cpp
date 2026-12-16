// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "BuildInfo.h"

#include "pun_build_info.h"

#include <pun/engine/version.hpp>

#include <juce_core/juce_core.h>

#include <string>

namespace pun::app {

namespace {

constexpr const char* os_name()
{
#if JUCE_ANDROID
    return "Android";
#elif JUCE_IOS
    return "iOS";
#elif JUCE_WINDOWS
    return "Windows";
#elif JUCE_MAC
    return "macOS";
#elif JUCE_LINUX
    return "Linux";
#else
    return "unknown";
#endif
}

constexpr const char* arch_name()
{
#if defined(_M_ARM64) || defined(__aarch64__)
    return "arm64";
#elif defined(_M_X64) || defined(__x86_64__)
    return "x64";
#elif defined(_M_IX86) || defined(__i386__)
    return "x86";
#elif defined(__arm__) || defined(_M_ARM)
    return "arm";
#else
    return "unknown";
#endif
}

} // namespace

ui::BuildInfo build_info()
{
    ui::BuildInfo b;
    b.version = std::string(engine::version());
    b.date = PUN_BUILD_DATE;
    b.commit = PUN_BUILD_COMMIT;
    b.platform = std::string(os_name()) + " " + arch_name();
    b.preset = PUN_BUILD_PRESET;
    return b;
}

} // namespace pun::app
