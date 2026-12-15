// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/top_bar.hpp>

#include <pun/engine/double_from_chars.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>

namespace pun::ui {

// ---------------------------------------------------------------------------
// Tempo

double clamp_tempo(double bpm) noexcept
{
    if (!std::isfinite(bpm)) {
        return tempo_min;
    }
    return std::round(std::clamp(bpm, tempo_min, tempo_max) * 100.0) / 100.0;
}

double nudge_tempo(double bpm, int direction, bool fine) noexcept
{
    const double step = fine ? tempo_fine_step : tempo_step;
    return clamp_tempo(bpm + (direction < 0 ? -step : direction > 0 ? step : 0.0));
}

std::optional<TempoKey> tempo_key(char32_t key, char32_t typed, bool shift, bool numpad) noexcept
{
    int direction = 0;
    if (key == U'-' || key == U'_' || (!numpad && typed == U'-')) {
        direction = -1;
    } else if (key == U'=' || key == U'+' || (!numpad && typed == U'+')) {
        direction = 1;
    } else {
        return std::nullopt;
    }
    // A "+" typed with Shift off the keypad: Shift was what typed it.
    const bool shift_typed_plus = !numpad && typed == U'+';
    return TempoKey{direction, shift && !shift_typed_plus};
}

std::string tempo_text(double bpm)
{
    char buffer[24];
    std::snprintf(buffer, sizeof buffer, "%.2f", bpm);
    std::string s = buffer;
    while (s.back() == '0') {
        s.pop_back();
    }
    if (s.back() == '.') {
        s.pop_back();
    }
    return s;
}

TempoLook tempo_look(const TransportView& transport, bool sync_folded)
{
    TempoLook l;
    char buffer[24];
    std::snprintf(buffer, sizeof buffer, "%.2f", transport.tempo_bpm);
    l.value = buffer;
    if (transport.tempo_pending()) {
        l.kind = TempoTile::pending;
        l.label = "ON NEXT BEAT";
    } else if (transport.tempo_ramping()) {
        l.kind = TempoTile::ramp;
        l.label = "TO " + tempo_text(transport.song_tempo_bpm);
        l.rising = transport.song_tempo_bpm > transport.tempo_bpm;
    } else if (transport.tempo_from_scene()) {
        l.kind = TempoTile::scene;
        l.label = "SET'S " + tempo_text(transport.own_tempo_bpm);
    } else {
        l.label = sync_folded ? "BPM  INT" : "BPM";
    }
    return l;
}

void TempoTyping::begin(double current)
{
    active_ = true;
    fresh_ = true;
    char buffer[16];
    std::snprintf(buffer, sizeof buffer, "%.2f", clamp_tempo(current));
    text_ = buffer;
}

bool TempoTyping::key(char c)
{
    if (!active_) {
        return false;
    }
    const std::string current = fresh_ ? std::string() : text_;
    const auto dot = current.find('.');
    if (c == '.') {
        if (dot != std::string::npos) {
            return false;
        }
    } else if (c >= '0' && c <= '9') {
        if (dot == std::string::npos ? current.size() >= 3 : current.size() - dot - 1 >= 2) {
            return false;
        }
    } else {
        return false;
    }
    text_ = current + c;
    fresh_ = false;
    return true;
}

void TempoTyping::backspace()
{
    if (!active_) {
        return;
    }
    if (fresh_) {
        text_.clear();
        fresh_ = false;
    } else if (!text_.empty()) {
        text_.pop_back();
    }
}

std::optional<double> TempoTyping::commit()
{
    if (!active_) {
        return std::nullopt;
    }
    active_ = false;
    if (fresh_) {
        return std::nullopt; // Enter without typing: no change
    }
    std::string digits = text_;
    if (!digits.empty() && digits.back() == '.') {
        digits.pop_back(); // "120." is 120
    }
    if (digits.empty()) {
        return std::nullopt;
    }
    if (digits.front() == '.') {
        digits.insert(digits.begin(), '0'); // ".5"
    }
    double value = 0.0;
    const auto [end, error] = engine::double_from_chars(digits.data(), digits.data() + digits.size(), value);
    if (error != std::errc{} || end != digits.data() + digits.size()) {
        return std::nullopt;
    }
    return clamp_tempo(value);
}

void TempoTyping::cancel() noexcept
{
    active_ = false;
}

std::optional<double> TapTempo::tap(double now_ms) noexcept
{
    if (count_ > 0) {
        const double last = times_[count_ - 1];
        if (now_ms < last || now_ms - last > reset_ms) {
            count_ = 0;
        }
    }
    if (count_ == times_.size()) {
        std::rotate(times_.begin(), times_.begin() + 1, times_.end());
        --count_;
    }
    times_[count_++] = now_ms;
    if (count_ < 2) {
        return std::nullopt;
    }
    const double interval = (times_[count_ - 1] - times_[0]) / static_cast<double>(count_ - 1);
    if (interval <= 0.0) {
        return std::nullopt;
    }
    return clamp_tempo(60000.0 / interval);
}

// ---------------------------------------------------------------------------
// The Q tile

std::string_view launch_q_text(engine::LaunchQuantize q) noexcept
{
    switch (q) {
    case engine::LaunchQuantize::beat: return "BEAT";
    case engine::LaunchQuantize::immediate: return "NOW";
    case engine::LaunchQuantize::project:
    case engine::LaunchQuantize::bar: break;
    }
    return "BAR";
}

engine::LaunchQuantize next_launch_q(engine::LaunchQuantize q) noexcept
{
    switch (q) {
    case engine::LaunchQuantize::beat: return engine::LaunchQuantize::immediate;
    case engine::LaunchQuantize::immediate: return engine::LaunchQuantize::bar;
    case engine::LaunchQuantize::project:
    case engine::LaunchQuantize::bar: break;
    }
    return engine::LaunchQuantize::beat;
}

// ---------------------------------------------------------------------------
// KEYS

KeysView keys_view(const engine::InputMapper& mapper)
{
    KeysView view;
    for (const auto& h : mapper.held()) {
        const bool computer = h.control.view().starts_with("key:");
        const auto it = std::find_if(view.chips.begin(), view.chips.end(),
                                     [&](const KeyChip& c) { return c.note == h.note; });
        if (it == view.chips.end()) {
            view.chips.push_back({h.note, computer});
        } else if (computer) {
            it->computer = true; // held by both: shown once, filled
        }
    }
    std::sort(view.chips.begin(), view.chips.end(), [](const KeyChip& a, const KeyChip& b) { return a.note < b.note; });
    view.octave = mapper.octave();
    const float v = mapper.last_velocity();
    view.velocity = v > 0.0f ? std::clamp(static_cast<int>(std::lround(v * 127.0f)), 1, 127) : 0;
    return view;
}

// ---------------------------------------------------------------------------
// Messages

void MessageSlot::post(std::string text, MessageKind kind)
{
    text_ = std::move(text);
    kind_ = kind;
    ++serial_;
}

void MessageSlot::clear() noexcept
{
    if (!text_.empty()) {
        text_.clear();
        ++serial_;
    }
}

// ---------------------------------------------------------------------------
// MIDI learn

namespace {

std::vector<std::string_view> segments(std::string_view control)
{
    std::vector<std::string_view> out;
    for (;;) {
        const auto colon = control.find(':');
        out.push_back(control.substr(0, colon));
        if (colon == std::string_view::npos) {
            return out;
        }
        control.remove_prefix(colon + 1);
    }
}

std::string upper(std::string_view s)
{
    std::string out(s);
    for (char& c : out) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return out;
}

bool is_exact(const std::string& control)
{
    return control.find('*') == std::string::npos;
}

} // namespace

std::string learn_tag_text(std::string_view control)
{
    const auto s = segments(control);
    if (s.size() >= 3 && s[0] == "midi") {
        if (s[2] == "cc" && s.size() >= 4) {
            return "CC" + std::string(s[3]);
        }
        if (s[2] == "note" && s.size() >= 4) {
            return "N" + std::string(s[3]);
        }
        if (s[2] == "pitch") {
            return "PB";
        }
        if (s[2] == "pressure") {
            return "AT";
        }
    }
    if (s.size() == 2 && s[0] == "key") {
        if (s[1] == "Escape") {
            return "ESC";
        }
        return upper(s[1]);
    }
    return upper(control);
}

std::optional<std::string> learned_tag(const engine::Mapping& mapping, std::string_view app)
{
    for (const auto& b : mapping.bindings) {
        if (b.action.type == engine::ActionType::app && b.action.app == app && is_exact(b.control)) {
            return learn_tag_text(b.control);
        }
    }
    if (app == bar_action::panic) {
        for (const auto& b : mapping.bindings) {
            if (b.action.type == engine::ActionType::panic && is_exact(b.control)) {
                const auto tag = learn_tag_text(b.control);
                return b.action.presses >= 2 ? tag + " " + tag : tag;
            }
        }
    }
    return std::nullopt;
}

std::optional<std::string> learnable_control(const engine::ControlEvent& event)
{
    const auto control = event.control.view();
    if (!control.starts_with("midi:")) {
        return std::nullopt;
    }
    if (event.type != engine::ControlEventType::press && event.type != engine::ControlEventType::axis) {
        return std::nullopt;
    }
    return std::string(control);
}

engine::Mapping learn_binding(engine::Mapping mapping, std::string_view control, std::string_view app, bool value)
{
    std::erase_if(mapping.bindings, [&](const engine::Binding& b) {
        return b.control == control ||
               (b.action.type == engine::ActionType::app && b.action.app == app && is_exact(b.control));
    });
    mapping.bindings.insert(mapping.bindings.begin(),
                            engine::Binding{std::string(control), value ? engine::app_value_action(std::string(app))
                                                                   : engine::app_action(std::string(app))});
    return mapping;
}

engine::Mapping forget_binding(engine::Mapping mapping, std::string_view app)
{
    std::erase_if(mapping.bindings, [&](const engine::Binding& b) {
        return b.action.type == engine::ActionType::app && b.action.app == app;
    });
    return mapping;
}

std::optional<LearnSession::Learned> LearnSession::take(const engine::ControlEvent& event)
{
    if (!on_ || target_.empty()) {
        return std::nullopt;
    }
    auto control = learnable_control(event);
    if (!control) {
        return std::nullopt;
    }
    Learned learned{std::move(*control), target_};
    target_.clear();
    return learned;
}

void LearnSession::flash(std::string_view app, double now_ms)
{
    if (!on_ || !target_.empty()) {
        return;
    }
    flash_ = app;
    flash_from_ms_ = now_ms;
    lit_ = !flash_.empty();
}

void LearnSession::tick(double now_ms) noexcept
{
    if (flash_.empty()) {
        return;
    }
    const double t = now_ms - flash_from_ms_;
    if (t < 0.0 || t >= 2.0 * flash_on_ms * flash_count) {
        flash_.clear();
        lit_ = false;
        return;
    }
    lit_ = static_cast<int>(t / flash_on_ms) % 2 == 0;
}

// ---------------------------------------------------------------------------
// Layout

namespace {

struct PartSpec {
    BarPart part;
    std::array<int, 4> width; // compact, medium, full, wide; 0: not shown
    int group;
};

constexpr int grow = -1;

// Left to right (0070), by how often you reach for things.
constexpr std::array<PartSpec, 24> part_specs{{
    {BarPart::logo, {64, 88, 124, 124}, 0},
    {BarPart::view_a, {56, 56, 112, 112}, 1},
    {BarPart::view_b, {0, 48, 84, 84}, 1},
    {BarPart::play, {52, 56, 56, 56}, 2},
    {BarPart::stop, {52, 56, 56, 56}, 2},
    {BarPart::position, {108, 108, 136, 136}, 2},
    {BarPart::tempo_down, {44, 44, 44, 44}, 3},
    {BarPart::tempo, {84, 88, 104, 104}, 3},
    {BarPart::tempo_up, {44, 44, 44, 44}, 3},
    {BarPart::tap, {48, 48, 56, 56}, 3},
    {BarPart::meter, {48, 48, 56, 56}, 3}, // ADR 0323: beside the tempo
    {BarPart::launch_q, {44, 48, 56, 56}, 3}, // ADR 0404: beside the meter
    {BarPart::click, {48, 48, 64, 64}, 4},
    {BarPart::sync, {0, 0, 0, 72}, 5}, // folded into the tempo below 2560: the meter tile took its room (ADR 0323)
    {BarPart::message, {grow, grow, grow, grow}, 6},
    {BarPart::help, {44, 44, 48, 48}, 14}, // issue #366: beside the message, which covers it below 1920
    {BarPart::time, {0, 0, 0, 176}, 7},
    {BarPart::scene, {0, 0, 0, 176}, 8},
    {BarPart::keys, {150, 150, 196, 256}, 9},
    {BarPart::master, {88, 88, 140, 168}, 10},
    {BarPart::cpu_history, {0, 0, 0, 96}, 11},
    {BarPart::cpu, {64, 64, 104, 104}, 11},
    {BarPart::vis, {48, 48, 56, 56}, 12},
    {BarPart::panic, {72, 72, 80, 80}, 13},
}};

Rect part_rect(int x, int w)
{
    return {x, bar::part_top, w, bar::part_height};
}

} // namespace

BarWidth bar_width_class(int width) noexcept
{
    if (width >= 2560) {
        return BarWidth::wide;
    }
    if (width >= 1920) {
        return BarWidth::full;
    }
    if (width >= 1366) {
        return BarWidth::medium;
    }
    return BarWidth::compact;
}

bool is_pressable(BarPart part) noexcept
{
    switch (part) {
    case BarPart::logo:
    case BarPart::view_a:
    case BarPart::view_b:
    case BarPart::play:
    case BarPart::stop:
    case BarPart::tempo_down:
    case BarPart::tempo:
    case BarPart::tempo_up:
    case BarPart::tap:
    case BarPart::meter:
    case BarPart::launch_q:
    case BarPart::click:
    case BarPart::message:
    case BarPart::help:
    case BarPart::master:
    case BarPart::cpu:
    case BarPart::vis:
    case BarPart::panic:
    case BarPart::alert:
        return true;
    default:
        return false;
    }
}

TopBarLayout layout_top_bar(const TopBarOptions& options) noexcept
{
    TopBarLayout layout;
    layout.width_class = bar_width_class(options.width);
    const auto cls = static_cast<std::size_t>(layout.width_class);
    const int group_gap = layout.width_class == BarWidth::compact ? 4 : 6;
    constexpr int inner_gap = 2;
    auto& parts = layout.parts;
    const auto at = [&](BarPart p) -> Rect& { return parts[static_cast<std::size_t>(p)]; };

    if (options.fullscreen) {
        // Only the top-right strip (0070, 0076): position, tempo (read-only),
        // VIS (lit) and PANIC; the alert joins it when lit.
        const BarPart strip[] = {BarPart::alert, BarPart::position, BarPart::tempo, BarPart::vis, BarPart::panic};
        const int widths[] = {options.alert ? 120 : 0, 136, 104, 56, 96};
        int x = options.width - bar::margin;
        for (int i = 4; i >= 0; --i) {
            if (widths[i] == 0) {
                continue;
            }
            x -= widths[i];
            at(strip[i]) = part_rect(x, widths[i]);
            x -= group_gap;
        }
        return layout;
    }

    // The fixed widths and gaps; the message slot takes what is left.
    int fixed = 2 * bar::margin;
    int last_group = -1;
    bool first = true;
    for (const auto& spec : part_specs) {
        const int w = spec.width[cls];
        if (w == 0) {
            continue;
        }
        if (!first) {
            fixed += spec.group == last_group ? inner_gap : group_gap;
        }
        first = false;
        last_group = spec.group;
        if (w > 0) {
            fixed += w;
        }
    }
    const int message_w = std::max(0, options.width - fixed);

    int x = bar::margin;
    last_group = -1;
    first = true;
    for (const auto& spec : part_specs) {
        const int w = spec.width[cls] == grow ? message_w : spec.width[cls];
        if (spec.width[cls] == 0) {
            continue;
        }
        if (!first) {
            x += spec.group == last_group ? inner_gap : group_gap;
        }
        first = false;
        last_group = spec.group;
        at(spec.part) = part_rect(x, w);
        x += w;
    }

    // Below 1920 a message covers ? and KEYS until it clears (0070; the ?
    // beside it, issue #366, takes no room from a message); the recovery
    // offer (its RECOVER and DISCARD) at every width.
    if ((options.message_shown && layout.width_class < BarWidth::full) || options.offer) {
        Rect& message = at(BarPart::message);
        const Rect& keys = at(BarPart::keys);
        message.w = keys.right() - message.x;
        at(BarPart::keys) = {};
        at(BarPart::help) = {};
    }
    return layout;
}

SongPosition song_position(const TransportView& transport) noexcept
{
    if (transport.armed) {
        return {}; // 001.1 with the countdown squares
    }
    // The playhead's beat position: 0 before the first PLAY, held while
    // stopped. The epsilon keeps a beat line that lands a hair short.
    // ADR 0323: bars count from the song's meter anchor, in its meter.
    const double beats = std::floor(std::max(0.0, transport.song_beats - transport.song_meter_beat) + 1e-9);
    const std::uint32_t bpb = std::max<std::uint32_t>(1, transport.song_beats_per_bar);
    const auto whole = static_cast<std::uint64_t>(beats);
    return {transport.song_meter_bar + static_cast<std::uint32_t>(whole / bpb), static_cast<std::uint32_t>(whole % bpb)};
}

std::optional<SongPosition> song_position_next(const TransportView& transport) noexcept
{
    if (!transport.playing || transport.armed) {
        return std::nullopt;
    }
    auto p = song_position(transport);
    if (++p.beat >= std::max<std::uint32_t>(1, transport.song_beats_per_bar)) {
        p.beat = 0;
        ++p.bar;
    }
    return p;
}

std::string meter_text(std::uint32_t beats_per_bar)
{
    return std::to_string(beats_per_bar == 0 ? 4u : beats_per_bar) + "/4";
}

std::string meter_tile_text(const TransportView& transport)
{
    // "→3/4" while the new meter waits for the bar line (ADR 0323).
    return transport.meter_pending() ? "\xe2\x86\x92" + meter_text(transport.set_beats_per_bar)
                                     : meter_text(transport.beats_per_bar);
}

} // namespace pun::ui
