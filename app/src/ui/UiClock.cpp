#include "UiClock.h"

#include <juce_core/juce_core.h>

#include <utility>

namespace pun::app::ui_clock {

namespace {

std::function<double()>& test_clock()
{
    static std::function<double()> clock;
    return clock;
}

} // namespace

double now_ms()
{
    const auto& clock = test_clock();
    return clock ? clock() : juce::Time::getMillisecondCounterHiRes();
}

void set(std::function<double()> clock)
{
    test_clock() = std::move(clock);
}

} // namespace pun::app::ui_clock
