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
// The user's windows are never moved, minimised or closed. Windows only.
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

// Gives `c` the keyboard focus for a test that types (issue #166). `c`
// grabs it (JUCE's SetFocus activates the window when Windows lets this
// process have the foreground, as for one started from the foreground
// console), and messages are pumped so that a pending activation or loss is
// handled, until the window has the OS focus and `c` JUCE's for 50 ms in a
// row; again if another window takes it meanwhile, up to 3 s. True if it
// has. A fixed 100 ms pump read the focus while Windows was still handing
// it over under load, and nothing took it back after another window (a shell
// flyout) had it. A test calls it right before each part that needs the OS
// focus; nothing beyond what the test asks for is taken.
bool take_keyboard_focus(juce::Component& c);

} // namespace pun::test
