#include <pun/platform/platform.hpp>

#include <pun/engine/version.hpp>

namespace pun::platform {

juce::String describe()
{
    const auto engine_version = pun::engine::version();
    return "engine " + juce::String(engine_version.data(), engine_version.size())
         + ", JUCE " + juce::String(JUCE_MAJOR_VERSION) + "." + juce::String(JUCE_MINOR_VERSION)
         + "." + juce::String(JUCE_BUILDNUMBER);
}

} // namespace pun::platform
