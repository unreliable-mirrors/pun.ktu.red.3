// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The audio input's run-time permission (issue #274, ADR 0320): Android's
// RECORD_AUDIO, asked the first time SOUND IN needs the input (a track's
// source set to an input), not at start. Until it is granted the device
// opens without inputs (the Oboe driver refuses to open them without it);
// once granted, the app opens them (AudioDeviceAdapter::set_inputs_allowed).
// Refused, the input stays silent and SOUND IN says why
// (ui::input_refused_text); it isn't asked again in this run (Android itself
// stops asking after a second refusal; the player can allow it in the app's
// settings).
//
// Elsewhere the permission is granted from the start (macOS asks itself,
// through the bundle's NSMicrophoneUsageDescription, when the device opens).
// The platform part is injected, so tests drive both.
//
// Message thread only.

#include <functional>
#include <memory>

namespace pun::platform {

class InputPermission {
public:
    enum class State { granted, not_asked, asking, refused };

    struct System {
        std::function<bool()> granted;
        // Shows the system's question; `answer` is called on the message
        // thread (true: granted).
        std::function<void(std::function<void(bool granted)> answer)> request;
    };
    // JUCE's RuntimePermissions (granted at once off Android).
    [[nodiscard]] static System juce_system();

    explicit InputPermission(System system);

    [[nodiscard]] State state() const noexcept { return state_; }
    [[nodiscard]] bool granted() const noexcept { return state_ == State::granted; }
    [[nodiscard]] bool refused() const noexcept { return state_ == State::refused; }

    // SOUND IN needs the input: asks if it wasn't asked yet in this run.
    // Returns true when it is granted (now or before).
    bool need();

    // Called once the question is answered.
    std::function<void(bool granted)> on_answer;

private:
    System system_;
    State state_ = State::not_asked;
    std::shared_ptr<InputPermission*> self_; // the answer's way back: null once destroyed
};

} // namespace pun::platform
