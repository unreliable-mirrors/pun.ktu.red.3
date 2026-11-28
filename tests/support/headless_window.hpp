// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// A top-level window for UI tests whose peer is the test's own, not the OS's
// (issue #173). JUCE only gives a component the keyboard focus while its
// peer reports the OS focus (Component::takeKeyboardFocus asks
// peer->isFocused()), and Windows may refuse a test process the foreground,
// so the focus tests skipped their focus checks and typing with a WARN. They
// test JUCE's focus (no control takes it; a typed tempo or name takes the
// keys and hands them back), not the OS's, so they run in a HeadlessWindow:
// its peer is always the focused one, takes no OS window, and is driven like
// a real one (handleMouseEvent, handleKeyPress: the same hit-testing, mouse
// sources, focus traversal and key listeners). Nothing is drawn (repaints
// are dropped) and the user's windows, mouse and keys can't reach it, so the
// cases need neither the desktop nor its lock: not [desktop].

#include <juce_gui_basics/juce_gui_basics.h>

namespace pun::test {

class HeadlessWindow : public juce::Component {
public:
    HeadlessWindow() = default;

    // addToDesktop and setVisible: the window gets its (headless) peer.
    void show();

protected:
    juce::ComponentPeer* createNewPeer(int style_flags, void* native_window_to_attach_to) override;
};

} // namespace pun::test
