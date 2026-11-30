// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/note_name.hpp>

#include <algorithm>

namespace pun::ui {

std::string note_name(int note)
{
    return note_name_unclamped(std::clamp(note, 0, 127));
}

std::string note_name_unclamped(int note)
{
    static const char* const names[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    const int pitch = ((note % 12) + 12) % 12;
    const int octave = (note - pitch) / 12 - 2; // C3 = 60
    return std::string(names[pitch]) + std::to_string(octave);
}

} // namespace pun::ui
