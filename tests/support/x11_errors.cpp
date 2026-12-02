// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Linux (issue #265): X errors don't end a test. JUCE sets window
// properties that a window manager defines (WM_PROTOCOLS and others). Under
// a bare X server such as Xvfb, with no window manager, those atoms don't
// exist, the request fails with BadAtom, and Xlib's default handler ends the
// process. The app has JUCE's own handler, which ignores them; JUCE installs
// it only in a standalone app, so the tests install the same here before a
// test runs.

#include <catch2/reporters/catch_reporter_event_listener.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>

#include <X11/Xlib.h>

namespace {

int ignore_x_error(Display*, XErrorEvent*)
{
    return 0; // as JUCE's own handler in the app
}

class X11Errors final : public Catch::EventListenerBase {
public:
    using Catch::EventListenerBase::EventListenerBase;

    void testRunStarting(const Catch::TestRunInfo&) override { (void)XSetErrorHandler(ignore_x_error); }
};

} // namespace

CATCH_REGISTER_LISTENER(X11Errors)
