// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// A line of text typed with the computer keyboard (issue #353): a click
// places the cursor; the system's shortcuts, paste, accents and an input
// method composing in place (juce::TextEditor's). While it has the focus the
// keys type: no note plays and no shortcut acts, but Alt+Enter (full screen)
// and Alt+F4. Enter and Esc leave it.
//
// The text to sing (SpeechPanel) and a list's search (PickListView); a
// clip's TEXT next (issue #354).

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>

namespace pun::app {

class TextField final : public juce::TextEditor {
public:
    TextField();

    // Typed, pasted, composed; not show()'s. A moment later, on the message thread.
    std::function<void()> on_typed;
    // Enter or Esc: the owner gives the keyboard back to the frame.
    std::function<void()> on_leave;
    // The focus went, by whatever way.
    std::function<void()> on_left;

    void show(const juce::String& text); // the cursor stays when it is the same
    void set_hint(const juce::String& text); // while empty
    // An input method's word isn't done yet.
    [[nodiscard]] bool composing() const noexcept { return composing_; }

    bool keyPressed(const juce::KeyPress& key) override;
    bool keyStateChanged(bool down) override;
    void focusLost(FocusChangeType cause) override;
    void setTemporaryUnderlining(const juce::Array<juce::Range<int>>& ranges) override;

private:
    bool composing_ = false;
};

} // namespace pun::app
