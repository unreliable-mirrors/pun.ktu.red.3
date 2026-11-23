#pragma once

#include <juce_core/juce_core.h>

namespace pun::platform {

// One line describing the build: engine and JUCE versions, driver types.
[[nodiscard]] juce::String describe();

} // namespace pun::platform
