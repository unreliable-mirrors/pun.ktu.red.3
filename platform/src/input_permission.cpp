// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/input_permission.hpp>

#include <juce_core/juce_core.h>

#include <memory>
#include <utility>

namespace pun::platform {

InputPermission::System InputPermission::juce_system()
{
    System s;
    s.granted = [] { return juce::RuntimePermissions::isGranted(juce::RuntimePermissions::recordAudio); };
    s.request = [](std::function<void(bool)> answer) {
        juce::RuntimePermissions::request(juce::RuntimePermissions::recordAudio, std::move(answer));
    };
    return s;
}

InputPermission::InputPermission(System system)
    : system_(std::move(system)), self_(std::make_shared<InputPermission*>(this))
{
    if (system_.granted && system_.granted()) {
        state_ = State::granted;
    }
}

bool InputPermission::need()
{
    if (state_ != State::not_asked) {
        return state_ == State::granted;
    }
    if (system_.granted && system_.granted()) { // allowed in the system's settings meanwhile
        state_ = State::granted;
        if (on_answer) {
            on_answer(true);
        }
        return true;
    }
    if (!system_.request) {
        state_ = State::refused;
        return false;
    }
    state_ = State::asking;
    system_.request([weak = std::weak_ptr<InputPermission*>(self_)](bool granted) {
        const auto self = weak.lock();
        if (self == nullptr || *self == nullptr) {
            return;
        }
        InputPermission& p = **self;
        p.state_ = granted ? State::granted : State::refused;
        if (p.on_answer) {
            p.on_answer(granted);
        }
    });
    return state_ == State::granted; // a request may answer at once (off Android)
}

} // namespace pun::platform
