// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/shortcut.hpp>

namespace pun::ui {

namespace {

KeyPlatform current_platform = native_key_platform; // message thread only

} // namespace

KeyPlatform key_platform() noexcept
{
    return current_platform;
}

ScopedKeyPlatform::ScopedKeyPlatform(KeyPlatform platform) noexcept : previous_(current_platform)
{
    current_platform = platform;
}

ScopedKeyPlatform::~ScopedKeyPlatform()
{
    current_platform = previous_;
}

bool shortcut_down(ShortcutKeys keys) noexcept
{
    return shortcut_down(keys, key_platform());
}

std::string shortcut_label(std::string_view keys, KeyPlatform platform)
{
    std::string label(shortcut_name(platform));
    label += '+';
    label += keys;
    return label;
}

std::string shortcut_label(std::string_view keys)
{
    return shortcut_label(keys, key_platform());
}

std::string shortcut_title_label(std::string_view keys, KeyPlatform platform)
{
    std::string label(shortcut_title_name(platform));
    label += '+';
    label += keys;
    return label;
}

std::string shortcut_title_label(std::string_view keys)
{
    return shortcut_title_label(keys, key_platform());
}

} // namespace pun::ui
