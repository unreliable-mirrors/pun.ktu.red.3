// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "TextField.h"

#include "Theme.h"
#include "WindowPlacement.h"

#include <pun/engine/speech_sound.hpp>

namespace pun::app {

TextField::TextField()
{
    setMultiLine(false);
    setPopupMenuEnabled(false); // the system's look, small targets; the shortcuts do it
    setEscapeAndReturnKeysConsumed(true);
    // Up to four bytes a character.
    setInputRestrictions(static_cast<int>(engine::SpeechSettings::max_text_bytes / 4));
    setFont(theme::font(20.0f));
    setJustification(juce::Justification::centredLeft);
    setBorder(juce::BorderSize<int>(1));
    setIndents(10, 0);
    setColour(backgroundColourId, theme::background);
    setColour(textColourId, theme::lavender);
    setColour(highlightColourId, theme::lavender);
    setColour(highlightedTextColourId, theme::background);
    setColour(outlineColourId, theme::green);
    setColour(focusedOutlineColourId, theme::lavender);
    setColour(shadowColourId, juce::Colours::transparentBlack);
    setColour(juce::CaretComponent::caretColourId, theme::green);
    applyColourToAllText(theme::lavender);
    onTextChange = [this] {
        if (on_typed) {
            on_typed();
        }
    };
}

void TextField::show(const juce::String& text)
{
    if (text != getText()) {
        setText(text, false);
    }
}

void TextField::set_hint(const juce::String& text)
{
    setTextToShowWhenEmpty(text, theme::dim(theme::lavender));
}

bool TextField::keyPressed(const juce::KeyPress& key)
{
    if (window_placement::is_fullscreen_key(key) ||
        (key.getKeyCode() == juce::KeyPress::F4Key && key.getModifiers().isAltDown())) {
        return false;
    }
    if (key.isKeyCode(juce::KeyPress::escapeKey) || key.isKeyCode(juce::KeyPress::returnKey)) {
        if (on_leave) {
            on_leave();
        }
        return true;
    }
    (void)juce::TextEditor::keyPressed(key);
    return true; // the function keys, Ctrl+S and Space too: the frame has shortcuts on them
}

bool TextField::keyStateChanged(bool)
{
    return true;
}

void TextField::focusLost(FocusChangeType cause)
{
    composing_ = false;
    juce::TextEditor::focusLost(cause);
    if (on_left) {
        on_left();
    }
}

void TextField::setTemporaryUnderlining(const juce::Array<juce::Range<int>>& ranges)
{
    composing_ = !ranges.isEmpty();
    juce::TextEditor::setTemporaryUnderlining(ranges);
}

} // namespace pun::app
