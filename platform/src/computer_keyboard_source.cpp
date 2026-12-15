// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/computer_keyboard_source.hpp>

#include <pun/platform/input_manager.hpp>

#include <algorithm>
#include <string_view>

namespace pun::platform {

namespace {

int normalise(int key_code) noexcept
{
    return key_code >= 'a' && key_code <= 'z' ? key_code - 'a' + 'A' : key_code;
}

} // namespace

ComputerKeyboardSource::ComputerKeyboardSource(juce::Component* target, Hooks hooks)
    : target_(target), hooks_(std::move(hooks))
{
    if (!hooks_.is_key_down) {
        hooks_.is_key_down = [](int code) { return juce::KeyPress::isKeyCurrentlyDown(code); };
    }
    if (!hooks_.text_input_focused) {
        hooks_.text_input_focused = [] { return is_text_input(juce::Component::getCurrentlyFocusedComponent()); };
    }
    if (!hooks_.app_in_foreground) {
        hooks_.app_in_foreground = [] { return juce::Process::isForegroundProcess(); };
    }
}

ComputerKeyboardSource::~ComputerKeyboardSource()
{
    stop();
}

void ComputerKeyboardSource::start(InputSink& sink)
{
    JUCE_ASSERT_MESSAGE_THREAD
    sink_ = &sink;
    if (target_ != nullptr) {
        target_->addKeyListener(this);
    }
    juce::Desktop::getInstance().addFocusChangeListener(this);
}

void ComputerKeyboardSource::stop()
{
    if (sink_ == nullptr) {
        return;
    }
    release_all_keys();
    stopTimer();
    juce::Desktop::getInstance().removeFocusChangeListener(this);
    if (target_ != nullptr) {
        target_->removeKeyListener(this);
    }
    sink_ = nullptr;
}

juce::String ComputerKeyboardSource::control_for(int key_code, bool shift)
{
    int code = normalise(key_code);
    if (shift) {
        // Some platforms report Shift+1 as the character it types (US layout).
        static constexpr std::string_view us_shifted = ")!@#$%^&*(";
        if (code > 0 && code < 128) {
            if (const auto at = us_shifted.find(static_cast<char>(code)); at != std::string_view::npos) {
                code = '0' + static_cast<int>(at);
            }
        }
        if (code >= '0' && code <= '9') {
            return "key:Shift+" + juce::String::charToString(static_cast<juce::juce_wchar>(code));
        }
    }
    if ((code >= 'A' && code <= 'Z') || (code >= '0' && code <= '9')) {
        return "key:" + juce::String::charToString(static_cast<juce::juce_wchar>(code));
    }
    if (code == juce::KeyPress::upKey) {
        return "key:Up";
    }
    if (code == juce::KeyPress::downKey) {
        return "key:Down";
    }
    if (code == juce::KeyPress::leftKey) {
        return "key:Left";
    }
    if (code == juce::KeyPress::rightKey) {
        return "key:Right";
    }
    if (code == juce::KeyPress::escapeKey) {
        return "key:Escape"; // Esc Esc is PANIC (issue #53)
    }
    return {};
}

bool ComputerKeyboardSource::is_text_input(const juce::Component* component) noexcept
{
    return dynamic_cast<const juce::TextInputTarget*>(component) != nullptr;
}

bool ComputerKeyboardSource::keyPressed(const juce::KeyPress& key, juce::Component*)
{
    if (sink_ == nullptr || hooks_.text_input_focused()) {
        return false;
    }
    const auto mods = key.getModifiers();
    if (mods.isCtrlDown() || mods.isAltDown() || mods.isCommandDown()) {
        return false;
    }
    const int code = normalise(key.getKeyCode());
    const juce::String control = control_for(code, mods.isShiftDown());
    if (control.isEmpty()) {
        return false;
    }
    if (std::any_of(held_.begin(), held_.end(), [code](const Held& h) { return h.code == code; })) {
        return true; // OS key repeat
    }
    const double now = input_clock_seconds();
    held_.push_back({code, control});
    sink_->post(engine::ControlEvent::press(control.toRawUTF8(), 1.0f, now));
    if (!isTimerRunning()) {
        startTimerHz(30);
    }
    return true;
}

bool ComputerKeyboardSource::keyStateChanged(bool is_key_down, juce::Component*)
{
    if (!is_key_down) {
        check_held_keys();
    }
    return false; // others may want to see key state changes too
}

void ComputerKeyboardSource::check_held_keys()
{
    if (!hooks_.app_in_foreground()) {
        release_all_keys();
    } else {
        for (std::size_t i = held_.size(); i-- > 0;) {
            if (!hooks_.is_key_down(held_[i].code)) {
                release(held_[i].code);
            }
        }
    }
    if (held_.empty()) {
        stopTimer();
    }
}

void ComputerKeyboardSource::release(int key_code)
{
    const auto it = std::find_if(held_.begin(), held_.end(), [key_code](const Held& h) { return h.code == key_code; });
    if (it == held_.end()) {
        return;
    }
    const juce::String control = it->control;
    held_.erase(it);
    if (sink_ != nullptr) {
        sink_->post(engine::ControlEvent::release(control.toRawUTF8(), input_clock_seconds()));
    }
}

void ComputerKeyboardSource::release_all_keys()
{
    while (!held_.empty()) {
        release(held_.back().code);
    }
    stopTimer();
}

void ComputerKeyboardSource::focus_changed(juce::Component* focused)
{
    if (is_text_input(focused)) {
        release_all_keys(); // the keys now type
    }
}

} // namespace pun::platform
