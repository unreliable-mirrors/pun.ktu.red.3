// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "FactorySounds.h"

#include "PunSounds.h"

#include <pun/platform/set_file.hpp>

namespace pun::app {

std::string_view factory_sounds_json()
{
    int size = 0;
    const char* data = PunSounds::getNamedResource(PunSounds::namedResourceList[0], size);
    return data != nullptr && size > 0 ? std::string_view(data, static_cast<std::size_t>(size)) : std::string_view();
}

std::vector<ui::FactorySound> read_factory_sounds(std::string_view json, std::string* reason)
{
    std::vector<ui::FactorySound> out;
    const auto read = platform::SetFile::library_from_json(json);
    if (!read) {
        if (reason != nullptr) {
            *reason = read.reason;
        }
        return out;
    }
    std::string skipped;
    for (const auto& s : read.sounds) {
        if (auto f = ui::factory_sound_of(s.name, s.family, s.state, s.group)) {
            out.push_back(std::move(*f));
        } else {
            skipped += (skipped.empty() ? "SKIPPED: " : ", ") + s.name;
        }
    }
    if (reason != nullptr) {
        *reason = skipped;
    }
    return out;
}

const std::vector<ui::FactorySound>& factory_sounds()
{
    static const std::vector<ui::FactorySound> library = read_factory_sounds(factory_sounds_json());
    return library;
}

} // namespace pun::app
