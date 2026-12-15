// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The computer keyboard as an input source (ADR 0005, 0019, 0020; issue #6).
//
// Emits press / release for letters (`key:A` .. `key:Z`), digits (`key:0`
// .. `key:9`), arrows (`key:Up`, `key:Down`, `key:Left`, `key:Right`) and
// Esc (`key:Escape`; twice is PANIC in the default mapping, issue #53),
// with velocity 1 (keys have none; the mapping gives notes a fixed
// velocity). What a key does is the mapping's business; the default plays
// A W S E D F T G Y H U J as C..B and shifts the octave with Up / Down.
// Keys are named by the character on them (the OS key code), not by their
// position, as in the original pun.ktu.red.
//
// - OS key repeat is filtered: a held key gives one press.
// - Keys with Ctrl, Alt or Cmd held are left alone (shortcuts).
// - While a text field has keyboard focus, keys go to it and play nothing;
//   a text field taking focus releases every held key.
// - No stuck notes: when the app loses focus or a key's release goes
//   missing (another window took it), the source notices within a timer
//   tick (~33 ms) and releases.
//
// Message thread only. It listens to the target window's key events (a
// juce::KeyListener on it, so it sees whatever the focused component does
// not consume).

#include <pun/platform/input_source.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <vector>

namespace pun::platform {

class ComputerKeyboardSource final : public InputSource,
                                     public juce::KeyListener,
                                     private juce::FocusChangeListener,
                                     private juce::Timer {
public:
    // System queries, replaceable for tests.
    struct Hooks {
        std::function<bool(int key_code)> is_key_down; // default: juce::KeyPress::isKeyCurrentlyDown
        std::function<bool()> text_input_focused;      // default: the focused component takes text
        std::function<bool()> app_in_foreground;       // default: juce::Process::isForegroundProcess
    };

    // `target`: the window whose key events play; nullptr for none (tests
    // call keyPressed / keyStateChanged directly).
    explicit ComputerKeyboardSource(juce::Component* target, Hooks hooks = {});
    ~ComputerKeyboardSource() override;

    [[nodiscard]] juce::String name() const override { return "Computer keyboard"; }
    [[nodiscard]] InputCapabilities capabilities() const override { return {}; }
    void start(InputSink& sink) override;
    void stop() override;

    // juce::KeyListener (public so tests can feed synthetic key events).
    // keyPressed is called for the first press and again for every OS
    // repeat; keyStateChanged when any key goes down or up.
    bool keyPressed(const juce::KeyPress& key, juce::Component* origin) override;
    bool keyStateChanged(bool is_key_down, juce::Component* origin) override;

    // Releases every held key.
    void release_all_keys();
    // Releases held keys that are no longer down, or all of them when the
    // app is not in the foreground. Runs on a timer while keys are held.
    void check_held_keys();

    // A component took keyboard focus (the Desktop focus listener calls this).
    void focus_changed(juce::Component* focused);

    [[nodiscard]] std::size_t held_count() const noexcept { return held_.size(); }

    // "key:A" for a key code the source plays, empty otherwise.
    // With Shift, the number keys are "key:Shift+1" .. "key:Shift+9", "key:Shift+0"
    // (ADR 0406: Shift+1-8 launch scenes); a US layout's shifted digits
    // ("!" for Shift+1, as some platforms report them) are the same keys.
    [[nodiscard]] static juce::String control_for(int key_code, bool shift = false);
    // True for components that take typed text (text editors).
    [[nodiscard]] static bool is_text_input(const juce::Component* component) noexcept;

private:
    void globalFocusChanged(juce::Component* focused) override { focus_changed(focused); }
    void timerCallback() override { check_held_keys(); }
    void release(int key_code);

    struct Held {
        int code;
        juce::String control; // as pressed: Shift may go up first
    };

    juce::Component* target_;
    Hooks hooks_;
    InputSink* sink_ = nullptr;
    std::vector<Held> held_; // in press order
};

} // namespace pun::platform
