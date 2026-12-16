// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/controls.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace pun::ui {

namespace {

float clamp01(float x) noexcept
{
    return std::clamp(x, 0.0f, 1.0f);
}

bool exponential(const ValueSpec& spec) noexcept
{
    return spec.curve == Curve::exponential && spec.min > 0.0f && spec.max > spec.min;
}

std::string number(float value, int decimals, bool signed_range)
{
    char buffer[48];
    const int d = std::clamp(decimals, 0, 6);
    // Round first, so -0.00 prints as 0.00.
    const double scale = std::pow(10.0, d);
    double v = std::round(static_cast<double>(value) * scale) / scale;
    if (v == 0.0) {
        v = 0.0;
    }
    std::snprintf(buffer, sizeof buffer, signed_range && v > 0.0 ? "+%.*f" : "%.*f", d, v);
    return buffer;
}

} // namespace

float to_normal(const ValueSpec& spec, float value) noexcept
{
    if (!(spec.max > spec.min)) {
        return 0.0f;
    }
    const float v = std::clamp(value, spec.min, spec.max);
    const float n = exponential(spec) ? clamp01(std::log(v / spec.min) / std::log(spec.max / spec.min))
                                      : clamp01((v - spec.min) / (spec.max - spec.min));
    return spec.reversed ? 1.0f - n : n; // issue #405
}

float from_normal(const ValueSpec& spec, float normal) noexcept
{
    const float n = spec.reversed ? 1.0f - clamp01(normal) : clamp01(normal); // issue #405
    if (exponential(spec)) {
        return std::clamp(spec.min * std::pow(spec.max / spec.min, n), spec.min, spec.max);
    }
    return std::clamp(spec.min + n * (spec.max - spec.min), spec.min, spec.max);
}

bool is_bipolar(const ValueSpec& spec) noexcept
{
    if (exponential(spec)) {
        return spec.centred && spec.def > spec.min && spec.def < spec.max; // issue #297
    }
    return spec.centred && spec.min < 0.0f && spec.max > 0.0f;
}

float fill_origin(const ValueSpec& spec) noexcept
{
    return is_bipolar(spec) ? to_normal(spec, exponential(spec) ? spec.def : 0.0f) : 0.0f;
}

std::string format_value(const ValueSpec& spec, float value)
{
    const bool signed_range = spec.min < 0.0f;
    const float v = std::clamp(value, std::min(spec.min, spec.max), std::max(spec.min, spec.max));
    std::string text = number(v, spec.decimals, signed_range);
    const std::size_t width = std::max(number(spec.min, spec.decimals, signed_range).size(),
                                       number(spec.max, spec.decimals, signed_range).size());
    if (text.size() < width) {
        text.insert(0, width - text.size(), ' ');
    }
    return text + spec.unit;
}

// ---------------------------------------------------------------------------

void KnobDrag::begin(float normal, float position) noexcept
{
    active_ = true;
    normal_ = clamp01(normal);
    last_ = position;
}

float KnobDrag::move(float position, bool fine) noexcept
{
    if (!active_) {
        return normal_;
    }
    const float px = full_range_px * (fine ? fine_factor : 1.0f);
    normal_ = clamp01(normal_ + (position - last_) / px);
    last_ = position;
    return normal_;
}

// ---------------------------------------------------------------------------

void PressGesture::down(double now_ms, float x, float y) noexcept
{
    state_ = State::pressed;
    down_ms_ = now_ms;
    x_ = x;
    y_ = y;
}

bool PressGesture::move(float x, float y) noexcept
{
    if (state_ == State::pressed && std::hypot(x - x_, y - y_) > slop_px) {
        state_ = State::dragging;
    }
    return state_ == State::dragging;
}

bool PressGesture::update(double now_ms) noexcept
{
    if (state_ == State::pressed && now_ms - down_ms_ >= long_press_ms) {
        state_ = State::long_pressed;
        return true;
    }
    return false;
}

PressGesture::Release PressGesture::up(double now_ms) noexcept
{
    (void)update(now_ms); // a release after 500 ms still counts as a long press
    const State was = state_;
    state_ = State::idle;
    switch (was) {
    case State::pressed:
        return Release::tap;
    case State::dragging:
        return Release::drag;
    case State::long_pressed:
        return Release::long_press;
    case State::idle:
        break;
    }
    return Release::none;
}

// ---------------------------------------------------------------------------

void TwoStepDelete::tap_bin(double now_ms) noexcept
{
    if (state_ == State::bin) {
        state_ = State::armed;
        armed_ms_ = now_ms;
    }
}

bool TwoStepDelete::tap_confirm(double now_ms) noexcept
{
    (void)update(now_ms);
    if (state_ == State::armed) {
        state_ = State::deleted;
        return true;
    }
    return false;
}

void TwoStepDelete::tap_cancel() noexcept
{
    if (state_ == State::armed) {
        state_ = State::bin;
    }
}

bool TwoStepDelete::update(double now_ms) noexcept
{
    if (state_ == State::armed && now_ms - armed_ms_ >= timeout_ms) {
        state_ = State::bin;
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------

ModSpan mod_span(float normal, float depth, Polarity polarity) noexcept
{
    const float v = clamp01(normal);
    const float d = std::clamp(depth, -1.0f, 1.0f);
    float lo = v;
    float hi = v;
    if (polarity == Polarity::bipolar) {
        lo = v - std::abs(d);
        hi = v + std::abs(d);
    } else if (d >= 0.0f) {
        hi = v + d;
    } else {
        lo = v + d;
    }
    ModSpan s;
    s.clipped_lo = lo < 0.0f;
    s.clipped_hi = hi > 1.0f;
    s.lo = clamp01(lo);
    s.hi = clamp01(hi);
    return s;
}

} // namespace pun::ui
