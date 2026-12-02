// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Puts a [desktop] test's window on the desktop where the user's windows
// can't take its mouse events (issue #155). The tests drive the window
// through its peer (ADR 0118), and a point of it that another window covers
// is not the peer's (HWNDComponentPeer::contains asks WindowFromPoint), so
// its events go nowhere: a maximised Explorer, or the app itself, over the
// primary display's top-left made every [desktop] case fail.
//
// The window is always on top for the test (it is the test's own window and
// goes with it), shown without activation (no focus taken from the user
// beyond what a test asks for itself), and brought to the front of the
// topmost windows. If another window is still above it, or another
// process's always-on-top window (Task Manager's "always on top") overlaps
// it and may come back above it, or the user's mouse is over it, it is moved
// to the first place on a display's work area where none of these is the
// case; if there is none, to the least bad one (issue #173: covered is worst,
// then another's always-on-top window, then the cursor), still on top, and
// send_mouse waits while a point is covered. The cursor isn't moved. The
// tests send window-local points, so a move doesn't change what they press.
// The user's windows are never moved, minimised or closed. On Windows; on
// Linux (Xvfb, WSLg) the window is just shown in front.
//
// Issue #173: the user's real keyboard and mouse input never reaches the
// test's windows. Thread hooks (WH_KEYBOARD, WH_MOUSE) on the calling thread,
// for this process only, drop it before it is dispatched: a focus test that
// holds the OS focus no longer types what the user types elsewhere, and the
// real cursor's moves no longer end a press a test holds. The tests' own
// events go through the peer, not the message queue.

#include <juce_gui_basics/juce_gui_basics.h>

namespace pun::test {

// True if no visible window that takes mouse events is above `window` (on
// the desktop) and overlaps it.
bool desktop_window_uncovered(juce::Component& window);

// addToDesktop and setVisible for a [desktop] test's window, kept in front.
// Issue #268: a window larger than every display's work area SKIPs its test
// ("window W x H doesn't fit the screen's work area W x H"), on every
// platform; one that fits but lies partly off its work area is moved onto it.
void show_on_desktop(juce::Component& window);

// peer.handleMouseEvent / handleMouseWheel, once the point is the window's
// (issue #166). A window that appears over the test's after it was placed
// (a shell flyout: SearchHost's CoreWindow uncloaked over the EXPORT panel's
// RENDER) takes the point (WindowFromPoint), and the event went nowhere. A
// point inside the window that is covered waits, pumping messages, until it
// is the window's again (up to 10 s, noted on stderr), then goes. A point
// outside the window (a drag past its edge) goes at once.
void send_mouse(juce::ComponentPeer& peer, juce::MouseInputSource::InputSourceType type, juce::Point<float> at,
                juce::ModifierKeys mods, float pressure, float orientation, juce::int64 time);
void send_wheel(juce::ComponentPeer& peer, juce::MouseInputSource::InputSourceType type, juce::Point<float> at,
                juce::int64 time, const juce::MouseWheelDetails& wheel);

// Issue #173: the focus tests run in a HeadlessWindow (headless_window.hpp),
// whose peer is always the focused one; no test waits for the OS focus.

} // namespace pun::test
