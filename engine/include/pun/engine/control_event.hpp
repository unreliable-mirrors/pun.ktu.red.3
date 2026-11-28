// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Normalized control events (ADR 0005, issue #6): what every input source
// turns its raw device data into, and what the mapping layer reads.
//
// A control is named by an id such as `midi:ch1:note:60`, `midi:ch1:cc:7`,
// `key:A` or `pad:3`: segments separated by ':'. The engine knows nothing
// about the devices behind the names; the mapping (input_mapping.hpp) binds
// ids to actions.
//
// ControlEvent is fixed-size and trivially copyable, so a device thread can
// hand events to the control thread through an SpscQueue without allocating.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <type_traits>

namespace pun::engine {

class ControlId {
public:
    static constexpr std::size_t max_length = 31;

    constexpr ControlId() noexcept = default;

    // An id longer than max_length is not a valid control: the result is
    // empty, and an empty id matches no binding.
    explicit ControlId(std::string_view text) noexcept
    {
        if (text.size() <= max_length) {
            std::memcpy(text_.data(), text.data(), text.size());
            length_ = static_cast<std::uint8_t>(text.size());
        }
    }

    [[nodiscard]] std::string_view view() const noexcept { return {text_.data(), length_}; }
    [[nodiscard]] bool empty() const noexcept { return length_ == 0; }

    friend bool operator==(const ControlId& a, const ControlId& b) noexcept { return a.view() == b.view(); }

private:
    std::array<char, max_length> text_{};
    std::uint8_t length_ = 0;
};

enum class ControlEventType : std::uint8_t {
    press,      // value: velocity 0..1 (a source without velocity sends 1)
    release,    // value unused
    axis,       // value: 0..1 (knob, fader, CC) or -1..1 (stick)
    pitch,      // value: -1..1 (pitch bend; 0 = centre)
    aftertouch, // value: 0..1 (channel pressure, or per note on a note control)
};

struct ControlEvent {
    ControlEventType type = ControlEventType::press;
    ControlId control;
    float value = 0.0f;
    // Which source and which of its devices sent it. `source` is assigned by
    // the input manager; `device` is the source's own key for one physical
    // device (0 when a source has only one). Held notes are tracked per
    // (source, device, control), so a device that goes away releases only
    // its own notes.
    std::uint32_t source = 0;
    std::uint32_t device = 0;
    // When the device produced it, in seconds on the platform's monotonic
    // clock (JUCE's high-resolution millisecond counter / 1000). Not used for
    // timing yet: commands go out with sample offset 0 (ADR 0016, 0020).
    double time = 0.0;

    [[nodiscard]] static ControlEvent press(std::string_view control, float velocity, double time = 0.0) noexcept
    {
        return make(ControlEventType::press, control, velocity, time);
    }
    [[nodiscard]] static ControlEvent release(std::string_view control, double time = 0.0) noexcept
    {
        return make(ControlEventType::release, control, 0.0f, time);
    }
    [[nodiscard]] static ControlEvent axis(std::string_view control, float value, double time = 0.0) noexcept
    {
        return make(ControlEventType::axis, control, value, time);
    }
    [[nodiscard]] static ControlEvent pitch(std::string_view control, float value, double time = 0.0) noexcept
    {
        return make(ControlEventType::pitch, control, value, time);
    }
    [[nodiscard]] static ControlEvent aftertouch(std::string_view control, float value, double time = 0.0) noexcept
    {
        return make(ControlEventType::aftertouch, control, value, time);
    }

private:
    [[nodiscard]] static ControlEvent make(ControlEventType type, std::string_view control, float value,
                                           double time) noexcept
    {
        ControlEvent e;
        e.type = type;
        e.control = ControlId(control);
        e.value = value;
        e.time = time;
        return e;
    }
};

static_assert(std::is_trivially_copyable_v<ControlEvent>);

} // namespace pun::engine
