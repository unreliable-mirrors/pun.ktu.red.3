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
// it and may come back above it, or the user's mouse is over it (its real
// moves would end a press a test holds), it is moved to the first place on a
// display's work area where none of these is the case. The cursor isn't moved. The tests send
// window-local points, so a move doesn't change what they press. The user's
// windows are never moved, minimised or closed. Windows only.

namespace juce {
class Component;
}

namespace pun::test {

// True if no visible window that takes mouse events is above `window` (on
// the desktop) and overlaps it.
bool desktop_window_uncovered(juce::Component& window);

// addToDesktop and setVisible for a [desktop] test's window, kept in front.
void show_on_desktop(juce::Component& window);

} // namespace pun::test
