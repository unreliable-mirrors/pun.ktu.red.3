// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/midi_fx.hpp>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <mutex>
#include <utility>

namespace pun::engine {

// ---- the test effect ----

void PassThroughMidiEffect::reset() noexcept
{
    sent_.fill(-1);
    sent_count_.fill(0);
    on_due_.fill(0);
    pending_count_ = 0;
    next_due_ = midi_fx_never;
}

void PassThroughMidiEffect::set_params(const MidiFxParams& params) noexcept
{
    const float t = params.values[transpose];
    transpose_ = t == t ? static_cast<int>(std::lround(std::clamp(t, -127.0f, 127.0f))) : 0;
    const float d = params.values[delay];
    delay_beats_ = d == d && d > 0.0f ? static_cast<double>(d) : 0.0;
}

void PassThroughMidiEffect::note(const MidiNote& in, const MidiFxTime& time, MidiNoteOut& out) noexcept
{
    ++received_;
    const std::size_t key = in.pitch & 127u;
    std::int64_t due = time.now;
    if (delay_beats_ > 0.0) {
        due += static_cast<std::int64_t>(std::llround(delay_beats_ * time.beat_frames));
    }
    MidiNote o = in;
    o.glide_from = -1; // notes of its own (ADR 0205)
    o.glide_frames = 0;
    if (in.on) {
        const int p = static_cast<int>(key) + transpose_;
        if (p < 0 || p > 127) {
            return; // pushed off the keyboard: nothing
        }
        o.pitch = static_cast<std::uint8_t>(p);
        sent_[key] = static_cast<std::int16_t>(p);
        sent_count_[key] = static_cast<std::uint8_t>(std::min(sent_count_[key] + 1, 255));
        on_due_[key] = due;
    } else {
        if (sent_count_[key] == 0) {
            return; // its note on never went out
        }
        o.pitch = static_cast<std::uint8_t>(sent_[key]);
        o.velocity = 0.0f;
        due = std::max(due, on_due_[key]); // never before its note on
        if (--sent_count_[key] == 0) {
            sent_[key] = -1;
        }
    }
    if (due <= time.now || pending_count_ == pending_.size()) {
        out.push(o); // (full: at once rather than lost)
        return;
    }
    pending_[pending_count_++] = Pending{due, order_++, o};
    next_due_ = std::min(next_due_, due);
}

void PassThroughMidiEffect::advance(const MidiFxTime& time, MidiNoteOut& out) noexcept
{
    while (pending_count_ > 0 && next_due_ <= time.now) {
        // The earliest, in the order they came in.
        std::size_t best = 0;
        for (std::size_t i = 1; i < pending_count_; ++i) {
            const Pending& a = pending_[i];
            const Pending& b = pending_[best];
            if (a.due < b.due || (a.due == b.due && a.order < b.order)) {
                best = i;
            }
        }
        out.push(pending_[best].note);
        pending_[best] = pending_[--pending_count_];
        update_next();
    }
}

void PassThroughMidiEffect::update_next() noexcept
{
    next_due_ = midi_fx_never;
    for (std::size_t i = 0; i < pending_count_; ++i) {
        next_due_ = std::min(next_due_, pending_[i].due);
    }
}

// ---- the arpeggiator (issue #55) ----

namespace {

constexpr double beat_epsilon = 1e-9;
constexpr std::int64_t unplaced = std::numeric_limits<std::int64_t>::min(); // a step frame not known yet

// xorshift64*: real-time safe, seeded, reproducible.
std::uint64_t next_random(std::uint64_t& state) noexcept
{
    std::uint64_t x = state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    state = x;
    return x * 0x2545F4914F6CDD1Dull;
}

float clamped(const MidiFxParams& p, std::size_t i, float lo, float hi, float fallback) noexcept
{
    const float v = p.values[i];
    return v == v ? std::clamp(v, lo, hi) : fallback;
}

} // namespace

double ArpMidiEffect::step_beats(int division_index, int feel_index, std::uint32_t beats_per_bar) noexcept
{
    const int d = std::clamp(division_index, min_division, max_division);
    const int f = std::clamp(feel_index, 0, feel_count - 1);
    // 1/4 = one beat, 1/2 two; 1 BAR the meter's (issue #437).
    const double base = d == bar_division ? static_cast<double>(beats_per_bar == 0 ? 4u : beats_per_bar)
                        : d < 0           ? static_cast<double>(1 << -d)
                                          : 1.0 / static_cast<double>(1 << d);
    return f == 1 ? base * 2.0 / 3.0 : f == 2 ? base * 1.5 : base;
}

const char* ArpMidiEffect::division_name(int division_index, int feel_index) noexcept
{
    static constexpr const char* names[division_count][feel_count] = {
        {"1 BAR", "1 BAR T", "1 BAR D"}, {"1/2", "1/2T", "1/2D"},    {"1/4", "1/4T", "1/4D"},
        {"1/8", "1/8T", "1/8D"},          {"1/16", "1/16T", "1/16D"}, {"1/32", "1/32T", "1/32D"}};
    const int d = std::clamp(division_index, min_division, max_division) - min_division;
    return names[d][std::clamp(feel_index, 0, feel_count - 1)];
}

const char* ArpMidiEffect::mode_name(int mode_index) noexcept
{
    static constexpr const char* names[mode_count] = {"UP", "DOWN", "UP-DN", "RANDOM", "AS PLAYED"};
    return names[std::clamp(mode_index, 0, mode_count - 1)];
}

const char* ArpMidiEffect::rate_mode_name(int rate_mode_index) noexcept
{
    return rate_mode_index == rate_mod ? "MOD" : "SYNC";
}

MidiFxParams ArpMidiEffect::defaults() noexcept
{
    MidiFxParams p{};
    p.values[mode] = static_cast<float>(up);
    p.values[division] = static_cast<float>(default_division); // 1/16
    p.values[feel] = 0.0f;
    p.values[octaves] = 1.0f;
    p.values[gate] = 0.5f;
    p.values[swing] = 0.5f;
    p.values[latch] = 0.0f;
    p.values[velocity] = 1.0f;
    p.values[rate_mode] = static_cast<float>(rate_sync);
    p.values[source] = 0.0f; // M1
    return p;
}

void ArpMidiEffect::reset() noexcept
{
    set_count_ = 0;
    in_set_.fill(false);
    down_.fill(0);
    down_count_ = 0;
    seq_len_ = 0;
    up_len_ = 0;
    running_ = false;
    regrid_ = false;
    cut_ = false;
    step_ = 0;
    pos_ = 0;
    sounding_ = -1;
    off_due_ = midi_fx_never;
    next_due_ = midi_fx_never;
    paused_ = false;
    rng_ = seed_;
}

void ArpMidiEffect::pause() noexcept
{
    if (!latch_ || set_count_ == 0) {
        reset();
        return;
    }
    // Keep the latched notes; the keys and what sounds are forgotten (the
    // chain ends the notes, and the keys go straight through meanwhile).
    down_.fill(0);
    down_count_ = 0;
    running_ = false;
    regrid_ = false;
    cut_ = false;
    sounding_ = -1;
    off_due_ = midi_fx_never;
    next_due_ = midi_fx_never;
    paused_ = true;
}

void ArpMidiEffect::resume() noexcept
{
    if (!paused_) {
        reset();
        return;
    }
    paused_ = false;
    pos_ = 0;
    if (set_count_ > 0) {
        running_ = true;
        regrid_ = true; // the next step from the next advance's time
        next_due_ = 0;
    }
}

void ArpMidiEffect::set_params(const MidiFxParams& params) noexcept
{
    const int m = static_cast<int>(std::lround(clamped(params, mode, 0.0f, mode_count - 1.0f, 0.0f)));
    const int o = static_cast<int>(std::lround(clamped(params, octaves, 1.0f, static_cast<float>(max_octaves), 1.0f)));
    division_ = static_cast<int>(std::lround(clamped(params, division, static_cast<float>(min_division),
                                                     static_cast<float>(max_division),
                                                     static_cast<float>(default_division))));
    feel_ = static_cast<int>(std::lround(clamped(params, feel, 0.0f, feel_count - 1.0f, 0.0f)));
    gate_ = clamped(params, gate, min_gate, 1.0f, 0.5f);
    swing_ = clamped(params, swing, min_swing, max_swing, 0.5f);
    latch_ = clamped(params, latch, 0.0f, 1.0f, 0.0f) >= 0.5f;
    if (m != mode_ || o != octaves_) {
        mode_ = m;
        octaves_ = o;
        build();
    }
    velocity_ = clamped(params, velocity, 0.0f, 1.0f, 1.0f);
    const bool to_mod = clamped(params, rate_mode, 0.0f, 1.0f, 0.0f) >= 0.5f;
    const int src = static_cast<int>(std::lround(clamped(params, source, 0.0f, source_count - 1.0f, 0.0f)));
    if (to_mod != mod_ || (to_mod && src != source_)) { // issue #303: the note sounding has lost its end
        cut_ = true;
        regrid_ = true; // back on the grid: from its next step on
        next_due_ = 0;
    }
    mod_ = to_mod;
    source_ = src;
    update_length();
}

void ArpMidiEffect::update_length() noexcept
{
    const double len = step_beats(division_, feel_, bar_beats_);
    double origin = 0.0;
    if (division_ == bar_division) { // issue #437: on the meter's bar lines
        const auto bar = static_cast<std::int64_t>(bar_beats_);
        origin = static_cast<double>(((meter_beat_ % bar) + bar) % bar);
    }
    if (len != step_len_ || origin != origin_) {
        step_len_ = len;
        origin_ = origin;
        if (running_) {
            regrid_ = true; // the new rate from its next step on
            next_due_ = 0;
        }
    }
}

void ArpMidiEffect::follow_meter(const MidiFxTime& time) noexcept
{
    const std::uint32_t bar = time.beats_per_bar == 0 ? 4u : time.beats_per_bar;
    if (bar != bar_beats_ || time.meter_beat != meter_beat_) {
        bar_beats_ = bar;
        meter_beat_ = time.meter_beat;
        update_length();
    }
}

void ArpMidiEffect::add(std::uint8_t pitch, float note_velocity) noexcept
{
    if (in_set_[pitch]) {
        for (std::size_t i = 0; i < set_count_; ++i) {
            if (set_[i].pitch == pitch) {
                set_[i].velocity = note_velocity;
            }
        }
        return;
    }
    in_set_[pitch] = true;
    set_[set_count_++] = Entry{pitch, note_velocity};
}

void ArpMidiEffect::remove(std::uint8_t pitch) noexcept
{
    if (!in_set_[pitch]) {
        return;
    }
    in_set_[pitch] = false;
    std::size_t w = 0;
    for (std::size_t i = 0; i < set_count_; ++i) {
        if (set_[i].pitch != pitch) {
            set_[w++] = set_[i];
        }
    }
    set_count_ = w;
}

void ArpMidiEffect::build() noexcept
{
    std::array<Entry, 128> base{};
    const std::size_t n = set_count_;
    std::copy_n(set_.begin(), n, base.begin());
    if (mode_ != as_played) {
        for (std::size_t i = 1; i < n; ++i) { // insertion sort: a handful of notes
            const Entry e = base[i];
            std::size_t j = i;
            for (; j > 0 && base[j - 1].pitch > e.pitch; --j) {
                base[j] = base[j - 1];
            }
            base[j] = e;
        }
    }
    std::size_t len = 0;
    for (int o = 0; o < octaves_; ++o) {
        for (std::size_t i = 0; i < n; ++i) {
            const int q = base[i].pitch + 12 * o;
            if (q <= 127) {
                seq_[len] = static_cast<std::uint8_t>(q);
                seq_vel_[len] = base[i].velocity;
                ++len;
            }
        }
    }
    up_len_ = len;
    if (mode_ == down) {
        std::reverse(seq_.begin(), seq_.begin() + static_cast<std::ptrdiff_t>(len));
        std::reverse(seq_vel_.begin(), seq_vel_.begin() + static_cast<std::ptrdiff_t>(len));
    } else if (mode_ == up_down && up_len_ > 1) {
        for (std::size_t i = up_len_ - 2; i >= 1; --i) {
            seq_[len] = seq_[i];
            seq_vel_[len] = seq_vel_[i];
            ++len;
        }
    }
    seq_len_ = len;
}

double ArpMidiEffect::step_beat(std::int64_t s) const noexcept
{
    double b = origin_ + static_cast<double>(s) * step_len_;
    if ((s & 1) != 0) {
        b += (2.0 * static_cast<double>(swing_) - 1.0) * step_len_;
    }
    return b;
}

std::int64_t ArpMidiEffect::step_frame(std::int64_t s, const MidiFxTime& time, std::int64_t& wake) const noexcept
{
    const double b = step_beat(s);
    const double whole = std::floor(b + beat_epsilon);
    double frac = b - whole;
    if (frac < beat_epsilon) {
        frac = 0.0;
    }
    const auto beat = static_cast<std::int64_t>(whole);
    const std::int64_t len = std::max<std::int64_t>(std::llround(time.beat_frames), 1);
    const std::int64_t boundary = time.now + time.frames_to_next_beat; // the frame of beat time.next_beat
    const auto into = [&] { return static_cast<std::int64_t>(std::ceil(frac * static_cast<double>(len) - 1e-6)); };
    if (beat < time.next_beat) { // in the beat in progress (exact), or past
        return boundary - (time.next_beat - beat) * len + into();
    }
    if (beat == time.next_beat && frac == 0.0) {
        return boundary;
    }
    // Inside a beat not yet begun: its length is known once it has begun
    // (a tempo change waits for a beat boundary). Look again just after
    // the next boundary.
    wake = boundary + 1;
    return unplaced;
}

std::int64_t ArpMidiEffect::first_step(const MidiFxTime& time) const noexcept
{
    auto s = static_cast<std::int64_t>(std::floor((time.grid_beat - origin_) / step_len_)) - 2;
    for (int i = 0; i < 8; ++i, ++s) {
        std::int64_t wake = 0;
        const std::int64_t f = step_frame(s, time, wake);
        if (f == unplaced || f >= time.now) {
            return s;
        }
    }
    return s;
}

void ArpMidiEffect::end_sounding(MidiNoteOut& out) noexcept
{
    if (sounding_ >= 0) {
        out.push(MidiNote{static_cast<std::uint8_t>(sounding_), 0.0f, false});
    }
    sounding_ = -1;
    off_due_ = midi_fx_never;
}

void ArpMidiEffect::play_step(std::int64_t frame, const MidiFxTime& time, MidiNoteOut& out) noexcept
{
    end_sounding(out);
    drop_unheld();
    if (set_count_ == 0 || seq_len_ == 0) {
        stop(out);
        return;
    }
    last_beat_ = step_beat(step_); // issue #424
    play_next(out);
    if (gate_ < 1.0f) {
        std::int64_t wake = 0;
        const std::int64_t next = step_frame(step_ + 1, time, wake);
        const double length = next != unplaced ? static_cast<double>(next - frame)
                                         : (step_beat(step_ + 1) - step_beat(step_)) * time.beat_frames;
        off_due_ = frame + std::max<std::int64_t>(std::llround(static_cast<double>(gate_) * length), 1);
    } // gate 1: legato, ended by the next step
}

void ArpMidiEffect::drop_unheld() noexcept
{
    if (latch_ || set_count_ <= down_count_) {
        return;
    }
    std::size_t w = 0;
    for (std::size_t i = 0; i < set_count_; ++i) {
        if (down_[set_[i].pitch] > 0) {
            set_[w++] = set_[i];
        } else {
            in_set_[set_[i].pitch] = false;
        }
    }
    set_count_ = w;
    build();
}

void ArpMidiEffect::stop(MidiNoteOut& out) noexcept
{
    end_sounding(out);
    pos_ = 0;
    if (running_) {
        running_ = false;
        out.push_step(MidiFxStep{}); // stopped
    }
}

void ArpMidiEffect::take_cut(MidiNoteOut& out) noexcept
{
    if (cut_) {
        cut_ = false;
        end_sounding(out);
    }
}

void ArpMidiEffect::play_next(MidiNoteOut& out) noexcept
{
    std::size_t idx = 0;
    if (mode_ == random) {
        idx = static_cast<std::size_t>(next_random(rng_) % up_len_);
    } else {
        idx = pos_ % seq_len_;
        pos_ = idx + 1;
    }
    const std::uint8_t pitch = seq_[idx];
    float played = seq_vel_[idx];
    if (velocity_ < 1.0f) { // issue #304
        played = std::max(played * velocity_, min_note_velocity);
    }
    MidiNote n{pitch, played, true};
    if (++step_number_ == 0) { // issue #410: a new number each step, never 0
        step_number_ = 1;
    }
    n.step = step_number_;
    out.push(n);
    sounding_ = pitch;
    MidiFxStep s;
    s.index = static_cast<std::uint16_t>(idx);
    s.count = static_cast<std::uint16_t>(seq_len_);
    s.pitch = pitch;
    s.velocity = static_cast<std::uint8_t>(std::clamp(std::lround(played * 127.0f), 1L, 127L));
    s.playing = true;
    out.push_step(s);
}

void ArpMidiEffect::note(const MidiNote& in, const MidiFxTime& time, MidiNoteOut& out) noexcept
{
    follow_meter(time); // issue #437: 1 BAR follows the meter
    const std::uint8_t p = in.pitch & 127u;
    take_cut(out);
    const auto from = static_cast<std::uint8_t>(in.glide_from & 127);
    if (in.legato() && from != p && down_[from] == 1 && down_[p] == 0 && in_set_[from] && !in_set_[p]) {
        // ADR 0358: a key held here moved (an OFFSET before it): the new
        // pitch takes the old one's place in the notes (and in AS PLAYED's
        // order). Its note off, right after, is no longer ours.
        down_[from] = 0;
        down_[p] = 1;
        in_set_[from] = false;
        in_set_[p] = true;
        for (std::size_t i = 0; i < set_count_; ++i) {
            if (set_[i].pitch == from) {
                set_[i] = Entry{p, in.velocity};
            }
        }
        build();
    } else if (in.on) {
        if (latch_ && down_count_ == 0 && set_count_ > 0) { // after all keys were up: replace
            for (std::size_t i = 0; i < set_count_; ++i) {
                in_set_[set_[i].pitch] = false;
            }
            set_count_ = 0;
        }
        if (set_count_ == 0) {
            pos_ = 0; // a new pattern from its start
        }
        if (down_[p]++ == 0) {
            ++down_count_;
        }
        if (down_[p] == 0) { // 255 notes on one key: keep it down
            down_[p] = 255;
        }
        add(p, in.velocity);
        build();
        if (!running_) {
            running_ = true;
            regrid_ = true;
        }
    } else {
        if (down_[p] == 0) {
            return; // not ours
        }
        if (--down_[p] == 0) {
            --down_count_;
            if (!latch_) {
                remove(p);
                build();
            }
        }
    }
    if (mod_) { // issue #303: a note starts in the advance() at this frame, with this frame's mod_high
        if (set_count_ == 0) {
            stop(out); // the last key up
        }
        return;
    }
    // A step due now waits for the advance() at this frame (issue #153):
    // the notes coming in on the same frame (a chord from the CHORD before
    // this arp, a clip's chord, keys played together) all join it first.
    take_regrid(time);
    if (sounding_ >= 0 && off_due_ <= time.now) {
        end_sounding(out);
    }
    update_next(time);
}

void ArpMidiEffect::take_regrid(const MidiFxTime& time) noexcept
{
    if (regrid_) {
        regrid_ = false;
        if (running_) {
            step_ = first_step(time);
        }
    }
}

void ArpMidiEffect::advance_mod(const MidiFxTime& time, MidiNoteOut& out) noexcept
{
    next_due_ = midi_fx_never; // the source decides (mod_wake)
    if (down_count_ == 0) {
        drop_unheld(); // LATCH turned off with no key down: the source may never drop
    }
    if (set_count_ == 0 || seq_len_ == 0) {
        stop(out);
    } else if (((time.mod_high >> source_) & 1u) == 0) {
        end_sounding(out);
    } else if (sounding_ < 0) { // a rise, or the first keys of this high stretch
        drop_unheld();
        play_next(out);
    }
}

void ArpMidiEffect::advance(const MidiFxTime& time, MidiNoteOut& out) noexcept
{
    follow_meter(time);
    const std::int64_t now = time.now;
    take_cut(out);
    if (mod_) {
        advance_mod(time, out);
        return;
    }
    take_regrid(time);
    if (sounding_ >= 0 && off_due_ <= now) {
        end_sounding(out);
    }
    if (running_) {
        std::int64_t wake = 0;
        const std::int64_t f = step_frame(step_, time, wake);
        if (f != unplaced && f <= now) {
            play_step(f, time, out);
            ++step_;
            const std::int64_t g = step_frame(step_, time, wake);
            if (g != unplaced && g <= now) { // the clock jumped: the next step from now on
                step_ = first_step(time);
                if (step_frame(step_, time, wake) == now) {
                    ++step_;
                }
            }
        }
    }
    update_next(time);
}

void ArpMidiEffect::update_next(const MidiFxTime& time) noexcept
{
    std::int64_t next = sounding_ >= 0 ? off_due_ : midi_fx_never;
    if (running_) {
        std::int64_t wake = midi_fx_never;
        const std::int64_t f = step_frame(step_, time, wake);
        next = std::min(next, f != unplaced ? f : wake);
    }
    next_due_ = next;
}

// ---- the chorder (issue #56) ----

namespace {

constexpr float max_custom_mask = static_cast<float>((1u << ChorderMidiEffect::max_interval) - 1u);
constexpr std::uint8_t added_turn = 255; // an interval added by hand after the capture: after the captured ones

constexpr std::uint32_t factorial(std::size_t n) noexcept
{
    std::uint32_t f = 1;
    for (std::size_t i = 2; i <= n; ++i) {
        f *= static_cast<std::uint32_t>(i);
    }
    return f;
}

// Each base interval's turn in the PLAYED strum (issue #289): the intervals
// of `mask` (with the root) in their captured order, the rest after.
void played_turns(std::uint32_t mask, std::uint32_t code,
                  std::array<std::uint8_t, ChorderMidiEffect::max_interval + 1>& turn) noexcept
{
    turn.fill(added_turn);
    std::array<int, ChorderMidiEffect::max_notes> asc{};
    std::size_t n = 0;
    asc[n++] = 0;
    for (int i = 1; i <= ChorderMidiEffect::max_interval; ++i) {
        if ((mask & (1u << (i - 1))) != 0) {
            asc[n++] = i;
        }
    }
    const std::size_t m = std::min(n, ChorderMidiEffect::order_notes);
    code = std::min(code, factorial(m) - 1);
    std::array<bool, ChorderMidiEffect::order_notes> used{};
    std::uint8_t t = 0;
    for (std::size_t i = 0; i < m; ++i) { // the Lehmer code's digits, the highest place first
        const std::uint32_t place = factorial(m - 1 - i);
        std::uint32_t d = code / place;
        code %= place;
        for (std::size_t k = 0; k < m; ++k) {
            if (used[k]) {
                continue;
            }
            if (d == 0) {
                used[k] = true;
                turn[static_cast<std::size_t>(asc[k])] = t++;
                break;
            }
            --d;
        }
    }
    for (std::size_t k = m; k < n; ++k) { // above the 8 lowest: ascending
        turn[static_cast<std::size_t>(asc[k])] = t++;
    }
}

// The strum's order over a chord's notes (ascending by pitch, `m` of them):
// UP, DOWN, or by turn (equal turns lowest first).
void strum_order(int direction, const std::uint8_t* turn, std::size_t m,
                 std::array<std::uint8_t, ChorderMidiEffect::max_notes>& idx) noexcept
{
    for (std::size_t j = 0; j < m; ++j) {
        idx[j] = static_cast<std::uint8_t>(direction == ChorderMidiEffect::dir_down ? m - 1 - j : j);
    }
    if (direction == ChorderMidiEffect::dir_played) {
        for (std::size_t j = 1; j < m; ++j) { // insertion sort, stable: no allocation
            const std::uint8_t x = idx[j];
            std::size_t k = j;
            while (k > 0 && turn[idx[k - 1]] > turn[x]) {
                idx[k] = idx[k - 1];
                --k;
            }
            idx[k] = x;
        }
    }
}

} // namespace

MidiFxParams ChorderMidiEffect::defaults() noexcept
{
    MidiFxParams p{};
    p.values[shape] = static_cast<float>(shape_maj);
    p.values[inversion] = 0.0f;
    p.values[voicing] = static_cast<float>(voicing_close);
    p.values[strum] = 0.0f;
    p.values[strum_sync] = 0.0f;
    p.values[strum_dir] = 0.0f;
    p.values[vel_tilt] = 0.0f;
    p.values[custom] = static_cast<float>(major_mask);
    p.values[capture] = 0.0f;
    p.values[order] = 0.0f;
    p.values[order_mask] = 0.0f;
    return p;
}

const char* ChorderMidiEffect::direction_name(int direction_index) noexcept
{
    static constexpr const char* names[direction_count] = {"UP", "DOWN", "PLAYED"};
    return names[std::clamp(direction_index, 0, direction_count - 1)];
}

const char* ChorderMidiEffect::shape_name(int shape_index) noexcept
{
    static constexpr const char* names[shape_count] = {"MAJ", "MIN", "7TH", "SUS4", "POWER", "CUSTOM"};
    return names[std::clamp(shape_index, 0, shape_count - 1)];
}

const char* ChorderMidiEffect::voicing_name(int voicing_index) noexcept
{
    static constexpr const char* names[voicing_count] = {"CLOSE", "OPEN", "DROP-2"};
    return names[std::clamp(voicing_index, 0, voicing_count - 1)];
}

const char* ChorderMidiEffect::sync_name(int sync_index) noexcept
{
    static constexpr const char* names[sync_count] = {"MS", "1/64", "1/32", "1/16", "1/8"};
    return names[std::clamp(sync_index, 0, sync_count - 1)];
}

double ChorderMidiEffect::sync_beats(int sync_index) noexcept
{
    static constexpr double beats[sync_count] = {0.0, 1.0 / 16.0, 1.0 / 8.0, 1.0 / 4.0, 1.0 / 2.0};
    return beats[std::clamp(sync_index, 0, sync_count - 1)];
}

std::size_t ChorderMidiEffect::intervals(int shape_index, std::uint32_t custom_mask, int inversion_index,
                                         int voicing_index, std::array<int, max_notes>& out) noexcept
{
    std::array<std::uint8_t, max_notes> turn{};
    return voiced(shape_index, custom_mask, inversion_index, voicing_index, 0, 0, out, turn);
}

std::size_t ChorderMidiEffect::voiced(int shape_index, std::uint32_t custom_mask, int inversion_index,
                                      int voicing_index, std::uint32_t order_mask_bits, std::uint32_t order_code,
                                      std::array<int, max_notes>& out, std::array<std::uint8_t, max_notes>& turn) noexcept
{
    struct Note {
        int iv = 0;
        std::uint8_t turn = 0;
    };
    const int s = std::clamp(shape_index, 0, shape_count - 1);
    const bool played = s == shape_custom && order_mask_bits != 0; // issue #289
    std::array<std::uint8_t, max_interval + 1> by_interval{};
    if (played) {
        played_turns(order_mask_bits, order_code, by_interval);
    }
    std::array<Note, max_notes> v{};
    std::size_t n = 0;
    const auto add = [&](std::initializer_list<int> list) {
        for (const int i : list) {
            v[n++] = Note{i, 0};
        }
    };
    switch (s) {
    case shape_maj: add({0, 4, 7}); break;
    case shape_min: add({0, 3, 7}); break;
    case shape_7th: add({0, 4, 7, 10}); break;
    case shape_sus4: add({0, 5, 7}); break;
    case shape_power: add({0, 7}); break;
    default: // CUSTOM
        v[n++] = Note{0, by_interval[0]};
        for (int i = 1; i <= max_interval; ++i) {
            if ((custom_mask & (1u << (i - 1))) != 0) {
                v[n++] = Note{i, by_interval[static_cast<std::size_t>(i)]};
            }
        }
        break;
    }
    const auto first = v.begin();
    const auto last = v.begin() + static_cast<std::ptrdiff_t>(n);
    // By pitch, and on one pitch the first turn first (kept by the unique).
    const auto less = [](const Note& a, const Note& b) { return a.iv < b.iv || (a.iv == b.iv && a.turn < b.turn); };
    // Inversion k: the lowest k notes up an octave.
    const int k = std::clamp(inversion_index, 0, static_cast<int>(n) - 1);
    for (int i = 0; i < k; ++i) {
        v[static_cast<std::size_t>(i)].iv += 12;
    }
    std::sort(first, last, less);
    if (n >= 3) {
        if (voicing_index == voicing_open) {
            v[1].iv += 12; // the second-lowest up an octave
        } else if (voicing_index == voicing_drop2) {
            v[n - 2].iv -= 12; // the second-highest down an octave
        }
        std::sort(first, last, less);
    }
    const auto end = std::unique(first, last, [](const Note& a, const Note& b) { return a.iv == b.iv; });
    // At most max_notes (the root and one per interval): the min is for GCC,
    // which can't see it through the sort (-Wstringop-overflow).
    const std::size_t m = std::min(static_cast<std::size_t>(end - first), max_notes);
    for (std::size_t i = 0; i < m; ++i) {
        out[i] = v[i].iv;
        turn[i] = played ? v[i].turn : static_cast<std::uint8_t>(i);
    }
    return m;
}

std::size_t ChorderMidiEffect::strum_sequence(int shape_index, std::uint32_t custom_mask, int inversion_index,
                                              int voicing_index, int direction_index, std::uint32_t order_mask_bits,
                                              std::uint32_t order_code, std::array<int, max_notes>& out) noexcept
{
    std::array<int, max_notes> iv{};
    std::array<std::uint8_t, max_notes> turn{};
    const std::size_t n =
        voiced(shape_index, custom_mask, inversion_index, voicing_index, order_mask_bits, order_code, iv, turn);
    std::array<std::uint8_t, max_notes> idx{};
    strum_order(std::clamp(direction_index, 0, direction_count - 1), turn.data(), n, idx);
    for (std::size_t j = 0; j < n; ++j) {
        out[j] = iv[idx[j]];
    }
    return n;
}

std::uint32_t ChorderMidiEffect::encode_order(const int* played, std::size_t count) noexcept
{
    count = std::min(count, max_notes);
    std::array<int, max_notes> asc{};
    for (std::size_t i = 0; i < count; ++i) { // insertion sort: no allocation
        std::size_t k = i;
        while (k > 0 && asc[k - 1] > played[i]) {
            asc[k] = asc[k - 1];
            --k;
        }
        asc[k] = played[i];
    }
    const std::size_t m = std::min(count, order_notes);
    if (m == 0) {
        return 0;
    }
    const int top = asc[m - 1];
    std::array<std::size_t, order_notes> rank{}; // the 8 lowest in the order played, by their rank
    std::size_t r = 0;
    for (std::size_t i = 0; i < count && r < m; ++i) {
        if (played[i] <= top) {
            rank[r++] = static_cast<std::size_t>(std::find(asc.begin(), asc.begin() + static_cast<std::ptrdiff_t>(m),
                                                           played[i]) -
                                                 asc.begin());
        }
    }
    std::uint32_t code = 0;
    for (std::size_t i = 0; i < m; ++i) {
        std::uint32_t d = 0;
        for (std::size_t j = i + 1; j < m; ++j) {
            d += rank[j] < rank[i] ? 1u : 0u;
        }
        code += d * factorial(m - 1 - i);
    }
    return code;
}

std::uint32_t ChorderMidiEffect::mask_of(const std::array<bool, 128>& pitches) noexcept
{
    int root = -1;
    std::uint32_t mask = 0;
    for (int p = 0; p < 128; ++p) {
        if (!pitches[static_cast<std::size_t>(p)]) {
            continue;
        }
        if (root < 0) {
            root = p;
        } else if (p - root <= max_interval) {
            mask |= 1u << (p - root - 1);
        }
    }
    return mask;
}

void ChorderMidiEffect::reset() noexcept
{
    held_.fill(Held{});
    keys_down_ = 0;
    out_count_.fill(0);
    pending_count_ = 0;
    next_due_ = midi_fx_never;
    capturing_ = false;
    captured_.fill(false);
}

void ChorderMidiEffect::set_params(const MidiFxParams& params) noexcept
{
    shape_ = static_cast<int>(std::lround(clamped(params, shape, 0.0f, shape_count - 1.0f, 0.0f)));
    inversion_ = static_cast<int>(std::lround(clamped(params, inversion, 0.0f, static_cast<float>(max_inversion), 0.0f)));
    voicing_ = static_cast<int>(std::lround(clamped(params, voicing, 0.0f, voicing_count - 1.0f, 0.0f)));
    strum_ms_ = clamped(params, strum, 0.0f, max_strum_ms, 0.0f);
    sync_ = static_cast<int>(std::lround(clamped(params, strum_sync, 0.0f, sync_count - 1.0f, 0.0f)));
    direction_ = static_cast<int>(std::lround(clamped(params, strum_dir, 0.0f, direction_count - 1.0f, 0.0f)));
    tilt_ = clamped(params, vel_tilt, -1.0f, 1.0f, 0.0f);
    custom_ = static_cast<std::uint32_t>(
        std::lround(clamped(params, custom, 0.0f, max_custom_mask, static_cast<float>(major_mask))));
    order_code_ = static_cast<std::uint32_t>(
        std::lround(clamped(params, order, 0.0f, static_cast<float>(order_count - 1), 0.0f)));
    order_mask_ = static_cast<std::uint32_t>(std::lround(clamped(params, order_mask, 0.0f, max_custom_mask, 0.0f)));
    armed_ = clamped(params, capture, 0.0f, 1.0f, 0.0f) >= 0.5f;
    if (!armed_ && capturing_) { // disarmed mid-capture: nothing taken
        capturing_ = false;
        captured_.fill(false);
    }
}

void ChorderMidiEffect::send(std::uint8_t key, std::size_t index, float velocity, MidiNoteOut& out) noexcept
{
    Held& h = held_[key];
    h.sent[index] = true;
    const std::uint8_t p = h.pitch[index];
    if (out_count_[p] == 0) {
        MidiNote n{p, velocity, true};
        n.step = h.step; // issue #410: the chord of an ARP's step is that step
        out.push(n);
    }
    if (out_count_[p] < 255) {
        ++out_count_[p];
    }
}

void ChorderMidiEffect::release(std::uint8_t key, MidiNoteOut& out) noexcept
{
    Held& h = held_[key];
    for (std::size_t i = 0; i < h.notes; ++i) {
        const std::uint8_t p = h.pitch[i];
        if (h.sent[i] && out_count_[p] > 0 && --out_count_[p] == 0) {
            out.push(MidiNote{p, 0.0f, false});
        }
    }
    std::size_t w = 0; // its strummed notes not yet out are dropped
    for (std::size_t i = 0; i < pending_count_; ++i) {
        if (pending_[i].key != key) {
            pending_[w++] = pending_[i];
        }
    }
    pending_count_ = w;
    h.notes = 0;
    update_next();
}

void ChorderMidiEffect::finish_capture(MidiNoteOut& out) noexcept
{
    // The order played (issue #289): each key at its first key down, the
    // keys of one frame lowest first, intervals above 24 left out.
    std::array<int, max_notes> seq{};
    std::array<std::int64_t, max_notes> at{};
    std::size_t n = 0;
    int root = -1;
    for (int p = 0; p < 128; ++p) {
        if (!captured_[static_cast<std::size_t>(p)]) {
            continue;
        }
        if (root < 0) {
            root = p;
        }
        if (p - root > max_interval) {
            break;
        }
        const std::int64_t t = captured_at_[static_cast<std::size_t>(p)];
        std::size_t k = n++;
        while (k > 0 && at[k - 1] > t) { // after the earlier and same-frame (lower) keys
            seq[k] = seq[k - 1];
            at[k] = at[k - 1];
            --k;
        }
        seq[k] = p - root;
        at[k] = t;
    }
    custom_ = mask_of(captured_);
    shape_ = shape_custom;
    order_code_ = encode_order(seq.data(), n);
    order_mask_ = custom_;
    direction_ = dir_played;
    armed_ = false;
    capturing_ = false;
    captured_.fill(false);
    out.push_param(custom, static_cast<float>(custom_));
    out.push_param(shape, static_cast<float>(shape_custom));
    out.push_param(order, static_cast<float>(order_code_));
    out.push_param(order_mask, static_cast<float>(order_mask_));
    out.push_param(strum_dir, static_cast<float>(dir_played));
    out.push_param(capture, 0.0f);
}

void ChorderMidiEffect::note(const MidiNote& in, const MidiFxTime& time, MidiNoteOut& out) noexcept
{
    const std::uint8_t key = in.pitch & 127u;
    Held& h = held_[key];
    if (!in.on) {
        if (h.count == 0 || --h.count > 0) {
            return; // not ours, or the key is still held by another note on
        }
        --keys_down_;
        release(key, out);
        if (keys_down_ == 0 && capturing_) {
            finish_capture(out);
        }
        return;
    }
    if (h.count > 0) { // the key again while held: its chord already sounds
        if (h.count < 255) {
            ++h.count;
        }
        return;
    }
    h.count = 1;
    h.step = in.step;
    ++keys_down_;
    if (armed_) { // capturing: the chord as played
        capturing_ = true;
        if (!captured_[key]) { // a key played again keeps its first place
            captured_[key] = true;
            captured_at_[key] = time.now;
        }
        h.pitch[0] = key;
        h.notes = 1;
        send(key, 0, in.velocity, out);
        return;
    }
    std::array<int, max_notes> iv{};
    std::array<std::uint8_t, max_notes> turn{};
    const std::size_t n = voiced(shape_, custom_, inversion_, voicing_, order_mask_, order_code_, iv, turn);
    std::array<std::uint8_t, max_notes> kept_turn{};
    std::size_t m = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const int p = static_cast<int>(key) + iv[i];
        if (p >= 0 && p <= 127) {
            h.pitch[m] = static_cast<std::uint8_t>(p);
            h.sent[m] = false;
            kept_turn[m] = turn[i];
            ++m;
        }
    }
    h.notes = static_cast<std::uint8_t>(m);
    std::array<std::uint8_t, max_notes> seq{};
    strum_order(direction_, kept_turn.data(), m, seq);
    const double beats = sync_beats(sync_);
    for (std::size_t j = 0; j < m; ++j) { // j: place in the strum
        const std::size_t idx = seq[j];
        const float x = m > 1 ? static_cast<float>(idx) / static_cast<float>(m - 1) : 0.5f;
        const float velocity = std::clamp(in.velocity * (1.0f + tilt_ * (x - 0.5f)), 1.0f / 127.0f, 1.0f);
        const double jd = static_cast<double>(j);
        const std::int64_t delay =
            sync_ > 0 ? std::llround(jd * beats * time.beat_frames)
                      : std::llround(jd * static_cast<double>(strum_ms_) * time.sample_rate / 1000.0);
        if (delay <= 0 || pending_count_ == pending_.size()) {
            send(key, idx, velocity, out); // (full: at once rather than lost)
        } else {
            pending_[pending_count_++] =
                Pending{time.now + delay, order_++, key, static_cast<std::uint8_t>(idx), velocity};
        }
    }
    update_next();
}

void ChorderMidiEffect::advance(const MidiFxTime& time, MidiNoteOut& out) noexcept
{
    while (pending_count_ > 0 && next_due_ <= time.now) {
        std::size_t best = 0;
        for (std::size_t i = 1; i < pending_count_; ++i) {
            const Pending& a = pending_[i];
            const Pending& b = pending_[best];
            if (a.due < b.due || (a.due == b.due && a.order < b.order)) {
                best = i;
            }
        }
        const Pending p = pending_[best];
        pending_[best] = pending_[--pending_count_];
        send(p.key, p.index, p.velocity, out);
        update_next();
    }
}

void ChorderMidiEffect::update_next() noexcept
{
    next_due_ = midi_fx_never;
    for (std::size_t i = 0; i < pending_count_; ++i) {
        next_due_ = std::min(next_due_, pending_[i].due);
    }
}

// ---- the semitone offset (issue #57) ----

const char* OffsetMidiEffect::mode_name(int mode_index) noexcept
{
    return mode_index == octaves ? "OCTAVES" : "SEMITONES";
}

int OffsetMidiEffect::shift_of(float offset_value, int mode_index) noexcept
{
    const float o = offset_value == offset_value
                        ? std::clamp(offset_value, -static_cast<float>(max_offset), static_cast<float>(max_offset))
                        : 0.0f;
    if (mode_index == octaves) {
        return 12 * static_cast<int>(std::lround(o / 12.0f));
    }
    return static_cast<int>(std::lround(o));
}

MidiFxParams OffsetMidiEffect::defaults() noexcept
{
    MidiFxParams p{};
    p.values[slide] = default_slide_ms;
    return p;
}

std::uint32_t OffsetMidiEffect::slide_frames(double sample_rate) const noexcept
{
    const double frames = static_cast<double>(slide_ms_) * sample_rate / 1000.0;
    return static_cast<std::uint32_t>(std::clamp(std::llround(frames), 0LL, static_cast<long long>(UINT32_MAX)));
}

void OffsetMidiEffect::reset() noexcept
{
    held_.fill(0);
    over_.fill(0);
    held_total_ = 0;
    move_due_ = false;
    moved_shift_ = shift_;
}

void OffsetMidiEffect::set_params(const MidiFxParams& params) noexcept
{
    const int m = clamped(params, mode, 0.0f, 1.0f, 0.0f) >= 0.5f ? octaves : semitones;
    const int s = shift_of(params.values[offset], m);
    slide_ms_ = clamped(params, slide, 0.0f, max_slide_ms, default_slide_ms);
    if (s != shift_) {
        shift_ = s;
        if (held_total_ > 0) {
            move_due_ = true; // ADR 0358: the held notes move at the next advance()
        } else {
            moved_shift_ = s;
        }
    }
}

void OffsetMidiEffect::advance(const MidiFxTime& time, MidiNoteOut& out) noexcept
{
    if (!move_due_) {
        return;
    }
    move_due_ = false;
    const std::uint32_t frames = slide_frames(time.sample_rate);
    // Up: the highest keys first (down: the lowest), so that no note moves
    // onto a pitch another held note is still to leave.
    const bool up = shift_ > moved_shift_;
    for (std::size_t n = 0; n < 128; ++n) {
        const std::size_t key = up ? 127 - n : n;
        const int target = static_cast<int>(key) + shift_;
        const bool in_range = target >= 0 && target <= 127;
        for (std::size_t i = 0; i < held_[key]; ++i) {
            std::int16_t& s = sent_[key][i];
            if (s == target || (s < 0 && !in_range)) {
                continue;
            }
            if (out.size() + 2 > midi_fx_out_capacity) {
                move_due_ = true; // the rest at the next advance() (a frame later)
                return;
            }
            if (s >= 0) {
                if (in_range) { // legato from the pitch it went out at, then that pitch's note off
                    MidiNote o{static_cast<std::uint8_t>(target), velocity_[key][i], true};
                    o.glide_from = s;
                    o.glide_frames = frames;
                    out.push(o);
                }
                out.push(MidiNote{static_cast<std::uint8_t>(s), 0.0f, false}); // out of range: stopped
            } else {
                out.push(MidiNote{static_cast<std::uint8_t>(target), velocity_[key][i], true}); // back in range
            }
            s = static_cast<std::int16_t>(in_range ? target : -1);
        }
    }
    moved_shift_ = shift_;
}

void OffsetMidiEffect::note(const MidiNote& in, const MidiFxTime& /*time*/, MidiNoteOut& out) noexcept
{
    const std::size_t key = in.pitch & 127u;
    if (in.on) {
        if (held_[key] == depth) {
            if (over_[key] < 255) {
                ++over_[key];
            }
            return; // too many on one key: dropped, with its note off
        }
        const int p = static_cast<int>(key) + shift_;
        const bool in_range = p >= 0 && p <= 127;
        // GLIDE's legato mark (ADR 0205), moved with the note: from the
        // pitch the note it glides from went out at (none: not marked).
        std::int16_t from = -1;
        if (in.legato()) {
            const std::size_t f = static_cast<std::size_t>(in.glide_from) & 127u;
            from = held_[f] > 0 ? sent_[f][held_[f] - 1] : static_cast<std::int16_t>(-1);
        }
        velocity_[key][held_[key]] = in.velocity;
        sent_[key][held_[key]++] = static_cast<std::int16_t>(in_range ? p : -1);
        ++held_total_;
        if (in_range) {
            MidiNote o{static_cast<std::uint8_t>(p), in.velocity, true};
            o.step = in.step; // issue #410
            if (from >= 0) {
                o.glide_from = from;
                o.glide_frames = in.glide_frames;
            }
            out.push(o);
        }
        return;
    }
    if (over_[key] > 0) {
        --over_[key];
        return;
    }
    if (held_[key] == 0) {
        return; // not ours
    }
    const std::int16_t p = sent_[key][--held_[key]];
    --held_total_;
    if (p >= 0) {
        out.push(MidiNote{static_cast<std::uint8_t>(p), 0.0f, false});
    }
}

// ---- GLIDE (issue #179, ADR 0205) ----

MidiFxParams GlideMidiEffect::defaults() noexcept
{
    MidiFxParams p{};
    p.values[time] = default_time_ms;
    p.values[sync] = 0.0f;
    p.values[hold] = 0.0f;
    return p;
}

const char* GlideMidiEffect::sync_name(int sync_index) noexcept
{
    static constexpr const char* names[sync_count] = {"OFF", "1/64", "1/32", "1/16", "1/8", "1/4", "1/2", "1 BAR"};
    return names[std::clamp(sync_index, 0, sync_count - 1)];
}

double GlideMidiEffect::sync_beats(int sync_index, std::uint32_t beats_per_bar) noexcept
{
    static constexpr double beats[sync_count - 1] = {1.0 / 16.0, 1.0 / 8.0, 1.0 / 4.0, 1.0 / 2.0, 1.0, 2.0};
    const int s = std::clamp(sync_index, 0, sync_count - 1);
    if (s == 0) {
        return 0.0;
    }
    return s == sync_count - 1 ? static_cast<double>(std::max<std::uint32_t>(beats_per_bar, 1)) : beats[s - 1];
}

std::uint32_t GlideMidiEffect::glide_frames(const MidiFxTime& at) const noexcept
{
    const double frames = sync_ > 0 ? sync_beats(sync_, at.beats_per_bar) * at.beat_frames
                                    : static_cast<double>(time_ms_) * at.sample_rate / 1000.0;
    return static_cast<std::uint32_t>(std::clamp(std::llround(frames), 0LL, static_cast<long long>(UINT32_MAX)));
}

void GlideMidiEffect::reset() noexcept
{
    stack_count_ = 0;
    down_.fill(0);
    sounding_ = -1;
    latched_ = false;
    release_due_ = false;
}

void GlideMidiEffect::set_params(const MidiFxParams& params) noexcept
{
    time_ms_ = clamped(params, time, 0.0f, max_time_ms, default_time_ms);
    sync_ = static_cast<int>(std::lround(clamped(params, sync, 0.0f, sync_count - 1.0f, 0.0f)));
    hold_ = clamped(params, hold, 0.0f, 1.0f, 0.0f) >= 0.5f;
    if (!hold_ && latched()) {
        release_due_ = true; // HOLD OFF: the latched note ends at the next advance()
    }
}

void GlideMidiEffect::remove_key(std::uint8_t pitch) noexcept
{
    std::size_t w = 0;
    for (std::size_t i = 0; i < stack_count_; ++i) {
        if (stack_[i] != pitch) {
            stack_[w++] = stack_[i];
        }
    }
    stack_count_ = w;
}

void GlideMidiEffect::sound(std::uint8_t pitch, float velocity, const MidiFxTime& at, MidiNoteOut& out,
                            std::uint32_t step) noexcept
{
    latched_ = false;
    if (sounding_ == pitch) {
        return; // already out: it keeps sounding
    }
    MidiNote n{pitch, velocity, true};
    n.step = step; // issue #410: an ARP's step before it
    if (sounding_ >= 0) { // legato: from the note sounding, which ends right after
        n.glide_from = static_cast<std::int16_t>(sounding_);
        n.glide_frames = glide_frames(at);
        out.push(n);
        out.push(MidiNote{static_cast<std::uint8_t>(sounding_), 0.0f, false});
    } else {
        out.push(n);
    }
    sounding_ = pitch;
}

void GlideMidiEffect::end(MidiNoteOut& out) noexcept
{
    if (sounding_ >= 0) {
        out.push(MidiNote{static_cast<std::uint8_t>(sounding_), 0.0f, false});
    }
    sounding_ = -1;
    latched_ = false;
}

void GlideMidiEffect::note(const MidiNote& in, const MidiFxTime& at, MidiNoteOut& out) noexcept
{
    const std::uint8_t p = in.pitch & 127u;
    if (in.legato()) {
        // ADR 0358: a key held here moved (an OFFSET before it): the new
        // pitch takes its place, and if it sounds it slides there with the
        // mark's time. Its note off, right after, is no longer ours.
        const auto f = static_cast<std::uint8_t>(in.glide_from & 127);
        if (f != p && down_[f] == 1 && down_[p] == 0) {
            down_[f] = 0;
            down_[p] = 1;
            velocity_[p] = in.velocity;
            for (std::size_t i = 0; i < stack_count_; ++i) {
                if (stack_[i] == f) {
                    stack_[i] = p;
                }
            }
            if (sounding_ == f) {
                MidiNote n{p, in.velocity, true};
                n.glide_from = static_cast<std::int16_t>(f);
                n.glide_frames = in.glide_frames;
                out.push(n);
                out.push(MidiNote{f, 0.0f, false});
                sounding_ = p;
                latched_ = false;
            }
            return;
        }
    }
    if (in.on) {
        if (down_[p] == 0) {
            down_[p] = 1;
        } else {
            down_[p] = static_cast<std::uint8_t>(std::min(down_[p] + 1, 255));
            remove_key(p); // again: the newest key now
        }
        stack_[stack_count_++] = p;
        velocity_[p] = in.velocity;
        sound(p, in.velocity, at, out, in.step);
        return;
    }
    if (down_[p] == 0 || --down_[p] > 0) {
        return; // not ours, or still held by another note on
    }
    remove_key(p);
    if (sounding_ != p) {
        return; // an older key: the newest one sounds on
    }
    if (stack_count_ > 0) { // back to the newest key still held, gliding
        const std::uint8_t q = stack_[stack_count_ - 1];
        sound(q, velocity_[q], at, out);
    } else if (hold_) {
        latched_ = true; // HOLD: it sounds on until the next note
    } else {
        end(out);
    }
}

void GlideMidiEffect::advance(const MidiFxTime& /*time*/, MidiNoteOut& out) noexcept
{
    if (release_due_) {
        release_due_ = false;
        if (!hold_ && latched()) {
            end(out);
        }
    }
}

void GlideMidiEffect::release_hold(const MidiFxTime& /*time*/, MidiNoteOut& out) noexcept
{
    release_due_ = false;
    if (latched()) {
        end(out);
    }
}

const char* midi_fx_type_name(MidiFxType t) noexcept
{
    switch (t) {
    case MidiFxType::pass_through: return "TEST";
    case MidiFxType::arp: return "ARP";
    case MidiFxType::chord: return "CHORD";
    case MidiFxType::offset: return "OFFSET";
    case MidiFxType::glide: return "GLIDE";
    case MidiFxType::none: break;
    }
    return "";
}

std::unique_ptr<MidiEffect> make_midi_effect(MidiFxType type)
{
    switch (type) {
    case MidiFxType::pass_through:
        return std::make_unique<PassThroughMidiEffect>();
    case MidiFxType::arp:
        return std::make_unique<ArpMidiEffect>();
    case MidiFxType::chord:
        return std::make_unique<ChorderMidiEffect>();
    case MidiFxType::offset:
        return std::make_unique<OffsetMidiEffect>();
    case MidiFxType::glide:
        return std::make_unique<GlideMidiEffect>();
    case MidiFxType::none:
        break;
    }
    return nullptr;
}

MidiFxParams default_midi_fx_params(MidiFxType type) noexcept
{
    switch (type) {
    case MidiFxType::arp: return ArpMidiEffect::defaults();
    case MidiFxType::chord: return ChorderMidiEffect::defaults();
    case MidiFxType::offset: return OffsetMidiEffect::defaults();
    case MidiFxType::glide: return GlideMidiEffect::defaults();
    case MidiFxType::pass_through:
    case MidiFxType::none: break;
    }
    return MidiFxParams{}; // the test effect: no transpose, no delay
}

const ModParamSpec* midi_fx_mod_spec(MidiFxType type, std::size_t index) noexcept
{
    // The MIDI FX tiles' ranges (app midi_fx_row.cpp), all linear, in the
    // parameters' own units (ADR 0143).
    static constexpr ModParamSpec semitones{-static_cast<float>(OffsetMidiEffect::max_offset),
                                            static_cast<float>(OffsetMidiEffect::max_offset), ModCurve::linear};
    static constexpr ModParamSpec gate{ArpMidiEffect::min_gate, 1.0f, ModCurve::linear};
    static constexpr ModParamSpec swing{ArpMidiEffect::min_swing, ArpMidiEffect::max_swing, ModCurve::linear};
    static constexpr ModParamSpec arp_velocity{0.0f, 1.0f, ModCurve::linear}; // issue #304
    // Issue #437 (ADR 0459): the Rate over its six steps, 1 BAR .. 1/32 (the ARP rounds).
    static constexpr ModParamSpec arp_rate{static_cast<float>(ArpMidiEffect::min_division),
                                           static_cast<float>(ArpMidiEffect::max_division), ModCurve::linear};
    static constexpr ModParamSpec strum{0.0f, ChorderMidiEffect::max_strum_ms, ModCurve::linear};
    static constexpr ModParamSpec tilt{-1.0f, 1.0f, ModCurve::linear};
    static constexpr ModParamSpec glide_time{0.0f, GlideMidiEffect::max_time_ms, ModCurve::linear};
    static constexpr ModParamSpec slide{0.0f, OffsetMidiEffect::max_slide_ms, ModCurve::linear};
    switch (type) {
    case MidiFxType::glide: return index == GlideMidiEffect::time ? &glide_time : nullptr; // ADR 0205
    case MidiFxType::arp:
        return index == ArpMidiEffect::division   ? &arp_rate
               : index == ArpMidiEffect::gate     ? &gate
               : index == ArpMidiEffect::swing    ? &swing
               : index == ArpMidiEffect::velocity ? &arp_velocity
                                                  : nullptr;
    case MidiFxType::chord:
        return index == ChorderMidiEffect::strum ? &strum : index == ChorderMidiEffect::vel_tilt ? &tilt : nullptr;
    case MidiFxType::offset: // the offset rounded by the effect; SLIDE (ADR 0358)
        return index == OffsetMidiEffect::offset ? &semitones : index == OffsetMidiEffect::slide ? &slide : nullptr;
    case MidiFxType::pass_through: return index == PassThroughMidiEffect::transpose ? &semitones : nullptr; // tests
    case MidiFxType::none: break;
    }
    return nullptr;
}

MidiFxUnit::MidiFxUnit(MidiFxType t) : type(t), effect(make_midi_effect(t))
{
    const MidiFxParams p = default_midi_fx_params(t);
    for (std::size_t i = 0; i < midi_fx_param_count; ++i) {
        params[i].store(p.values[i], std::memory_order_relaxed);
    }
}

// ---- the chain: control side ----

MidiFxChain::MidiFxChain(std::size_t retire_capacity) : exchange_(std::max<std::size_t>(retire_capacity, 2)) {}

MidiFxChain::~MidiFxChain()
{
    delete retiring_; // the audio thread has stopped; the exchange frees the rest
}

std::shared_ptr<MidiFxUnit> MidiFxChain::make_unit_locked(MidiFxType type) const
{
    if (!valid_midi_fx_type(type)) {
        return nullptr;
    }
    auto u = std::make_shared<MidiFxUnit>(type);
    if (!u->effect) {
        return nullptr;
    }
    if (rate_ > 0.0) {
        u->effect->prepare(rate_);
    }
    return u;
}

void MidiFxChain::publish_locked()
{
    auto s = std::make_unique<MidiFxChainSnapshot>();
    s->slots = slots_;
    exchange_.publish(std::move(s));
    changed();
}

bool MidiFxChain::set(std::size_t slot, MidiFxType type)
{
    if (slot >= midi_fx_slot_count) {
        return false;
    }
    if (type == MidiFxType::none) {
        return remove(slot);
    }
    std::shared_ptr<MidiFxUnit> replaced; // released after the lock
    std::lock_guard lock(mutex_);
    auto u = make_unit_locked(type);
    if (!u) {
        return false;
    }
    replaced = std::exchange(slots_[slot], std::move(u));
    publish_locked();
    return true;
}

bool MidiFxChain::remove(std::size_t slot)
{
    if (slot >= midi_fx_slot_count) {
        return false;
    }
    std::shared_ptr<MidiFxUnit> removed;
    std::lock_guard lock(mutex_);
    if (!slots_[slot]) {
        return false;
    }
    removed = std::move(slots_[slot]);
    slots_[slot].reset();
    publish_locked();
    return true;
}

bool MidiFxChain::duplicate(std::size_t slot)
{
    if (slot >= midi_fx_slot_count) {
        return false;
    }
    std::lock_guard lock(mutex_);
    const std::shared_ptr<MidiFxUnit> source = slots_[slot];
    if (!source) {
        return false;
    }
    std::size_t empty = slot + 1;
    while (empty < midi_fx_slot_count && slots_[empty]) {
        ++empty;
    }
    if (empty >= midi_fx_slot_count) {
        return false;
    }
    auto copy = make_unit_locked(source->type);
    if (!copy) {
        return false;
    }
    copy->on.store(source->on.load(std::memory_order_relaxed), std::memory_order_relaxed);
    for (std::size_t i = 0; i < midi_fx_param_count; ++i) {
        copy->params[i].store(source->params[i].load(std::memory_order_relaxed), std::memory_order_relaxed);
    }
    for (std::size_t i = empty; i > slot + 1; --i) {
        slots_[i] = std::move(slots_[i - 1]);
    }
    slots_[slot + 1] = std::move(copy);
    publish_locked();
    return true;
}

bool MidiFxChain::move(std::size_t slot, int direction)
{
    if (slot >= midi_fx_slot_count || (direction != -1 && direction != 1)) {
        return false;
    }
    if ((direction < 0 && slot == 0) || (direction > 0 && slot + 1 >= midi_fx_slot_count)) {
        return false;
    }
    const std::size_t to = direction < 0 ? slot - 1 : slot + 1;
    std::lock_guard lock(mutex_);
    if (!slots_[slot]) {
        return false;
    }
    std::swap(slots_[slot], slots_[to]);
    publish_locked();
    return true;
}

bool MidiFxChain::set_on(std::size_t slot, bool on)
{
    if (slot >= midi_fx_slot_count) {
        return false;
    }
    std::lock_guard lock(mutex_);
    if (!slots_[slot]) {
        return false;
    }
    slots_[slot]->on.store(on, std::memory_order_relaxed);
    changed();
    return true;
}

bool MidiFxChain::set_param(std::size_t slot, std::size_t index, float value)
{
    if (slot >= midi_fx_slot_count || index >= midi_fx_param_count || value != value) {
        return false;
    }
    std::lock_guard lock(mutex_);
    if (!slots_[slot]) {
        return false;
    }
    slots_[slot]->params[index].store(value, std::memory_order_relaxed);
    changed();
    return true;
}

void MidiFxChain::set_bypass(bool on) noexcept
{
    bypass_.store(on, std::memory_order_relaxed);
    changed();
}

MidiFxChainStatus MidiFxChain::status() const
{
    MidiFxChainStatus s;
    s.bypass = bypassed();
    std::lock_guard lock(mutex_);
    for (std::size_t i = 0; i < midi_fx_slot_count; ++i) {
        if (const auto& u = slots_[i]) {
            s.slots[i].type = u->type;
            s.slots[i].on = u->on.load(std::memory_order_relaxed);
            for (std::size_t k = 0; k < midi_fx_param_count; ++k) {
                s.slots[i].params.values[k] = u->params[k].load(std::memory_order_relaxed);
            }
        }
    }
    return s;
}

std::shared_ptr<MidiFxUnit> MidiFxChain::unit(std::size_t slot) const
{
    if (slot >= midi_fx_slot_count) {
        return nullptr;
    }
    std::lock_guard lock(mutex_);
    return slots_[slot];
}

void MidiFxChain::prepare(double sample_rate)
{
    std::lock_guard lock(mutex_);
    rate_ = sample_rate;
    const auto prepare_units = [&](const std::array<std::shared_ptr<MidiFxUnit>, midi_fx_slot_count>& slots) {
        for (const auto& u : slots) {
            if (u) {
                u->effect->prepare(sample_rate);
                u->effect->reset();
            }
        }
    };
    prepare_units(slots_);
    if (const MidiFxChainSnapshot* s = exchange_.current()) { // what the audio thread holds (not running now)
        prepare_units(s->slots);
    }
    // The voices are reset: nothing is held anywhere. The next sync()
    // builds the running chain afresh.
    run_.fill(nullptr);
    count_ = 0;
    follows_mod_ = false;
    arp_slots_ = 0;
    for (Held& h : held_) {
        h.clear();
    }
    mod_on_ = false; // the engine's modulation starts again (issue #115)
    mod_sums_.fill(0.0f);
    resync_ = true;
}

// ---- the chain: audio thread ----

void MidiFxChain::sync(const MidiFxTime& time, MidiNoteSink& sink) noexcept
{
    if (retiring_ != nullptr) {
        if (!exchange_.retire(retiring_)) {
            return; // the collector is behind: look again next block
        }
        retiring_ = nullptr;
    }
    const std::uint32_t c = changes_.load(std::memory_order_acquire);
    if (c == seen_ && !resync_) {
        return;
    }
    seen_ = c;
    resync_ = false;
    const MidiFxChainSnapshot* replaced = nullptr;
    const MidiFxChainSnapshot* snap = exchange_.acquire_keeping_replaced(replaced);
    snap_ = snap;

    // BYPASS turning on pauses the effects that leave; turning off resumes
    // the ones that join (issue #55: a latched arp keeps its notes).
    const bool bypass = bypass_.load(std::memory_order_relaxed);
    const bool pausing = bypass && !bypass_run_;
    const bool resuming = !bypass && bypass_run_;
    bypass_run_ = bypass;

    // The running chain now: the ON effects in slot order (none under BYPASS).
    Units next{};
    std::array<std::uint8_t, midi_fx_slot_count> next_slot{};
    std::size_t n = 0;
    if (snap != nullptr && !bypass) {
        for (std::size_t s = 0; s < midi_fx_slot_count; ++s) {
            const auto& u = snap->slots[s];
            if (u && u->on.load(std::memory_order_relaxed)) {
                next_slot[n] = static_cast<std::uint8_t>(s);
                next[n++] = u.get();
            }
        }
    }
    for (std::size_t i = 0; i < n; ++i) {
        next[i]->effect->set_params(params_for(*next[i], next_slot[i])); // with its modulation (issue #115)
    }
    follows_mod_ = false; // issue #303
    arp_slots_ = 0;       // issue #304
    for (std::size_t i = 0; i < n; ++i) {
        if (next[i]->type == MidiFxType::arp) {
            arp_slots_ |= std::uint32_t{1} << next_slot[i];
        }
        follows_mod_ = follows_mod_ || next[i]->effect->follows_mod();
    }

    // From the first effect that differs on (see the top of midi_fx.hpp).
    std::size_t k = 0;
    while (k < n && k < count_ && next[k] == run_[k]) {
        ++k;
    }
    if (k < n || k < count_) {
        // 1. What the chain sent ends at the instrument.
        const Held& sent = held_[count_];
        for (std::size_t p = 0; p < 128; ++p) {
            if (sent.count[p] > 0) {
                sink.midi_fx_out(MidiNote{static_cast<std::uint8_t>(p), 0.0f, false}, time.now);
            }
        }
        // 2. The old effects from k on forget (or pause, for BYPASS), and
        //    so do the new ones (or resume).
        for (std::size_t i = k; i < count_; ++i) {
            MidiEffect& e = *run_[i]->effect;
            if (e.stepping()) {
                sink.midi_fx_step(run_slot_[i], MidiFxStep{}, time.now); // its step strip goes dark
            }
            if (pausing) {
                e.pause();
            } else {
                e.reset();
            }
        }
        for (std::size_t b = k + 1; b < held_.size(); ++b) {
            held_[b].clear();
        }
        run_ = next;
        run_slot_ = next_slot;
        count_ = n;
        for (std::size_t i = k; i < count_; ++i) {
            if (resuming) {
                run_[i]->effect->resume();
            } else {
                run_[i]->effect->reset();
            }
        }
        // 3. The notes held going into k, through the new chain from there.
        const Held& into = held_[k];
        for (std::size_t p = 0; p < 128; ++p) {
            for (std::uint32_t r = 0; r < into.count[p]; ++r) {
                deliver(k, MidiNote{static_cast<std::uint8_t>(p), into.velocity[p], true}, time, sink);
            }
        }
    } else {
        run_slot_ = next_slot; // the same effects, maybe in other slots
    }
    if (replaced != nullptr && !exchange_.retire(replaced)) {
        retiring_ = replaced;
    }
}

void MidiFxChain::switch_off(std::uint32_t slots, const MidiFxTime& time, MidiNoteSink& sink) noexcept
{
    sync(time, sink); // the latest structure first
    if (snap_ == nullptr) {
        return;
    }
    bool any = false;
    for (std::size_t s = 0; s < midi_fx_slot_count; ++s) {
        if ((slots >> s & 1u) != 0 && snap_->slots[s] != nullptr) {
            snap_->slots[s]->on.store(false, std::memory_order_relaxed);
            any = true;
        }
    }
    if (any) {
        changed();
        sync(time, sink);
    }
}

bool MidiFxChain::mod_base(std::size_t slot, std::size_t param, MidiFxType& type, float& value) const noexcept
{
    if (snap_ == nullptr || slot >= midi_fx_slot_count || param >= midi_fx_param_count ||
        snap_->slots[slot] == nullptr) {
        return false;
    }
    const MidiFxUnit& u = *snap_->slots[slot];
    type = u.type;
    value = u.params[param].load(std::memory_order_relaxed);
    return true;
}

MidiFxParams MidiFxChain::params_for(const MidiFxUnit& u, std::size_t slot) const noexcept
{
    MidiFxParams p;
    const float* sums = mod_on_ ? mod_sums_.data() + slot * midi_fx_mod_params : nullptr;
    for (std::size_t k = 0; k < midi_fx_param_count; ++k) {
        p.values[k] = param_with(u, k, sums != nullptr && k < midi_fx_mod_params ? sums[k] : 0.0f);
    }
    return p;
}

float MidiFxChain::param_with(const MidiFxUnit& u, std::size_t param, float sum) noexcept
{
    const float base = u.params[param].load(std::memory_order_relaxed);
    const ModParamSpec* spec = sum != 0.0f ? midi_fx_mod_spec(u.type, param) : nullptr;
    return spec != nullptr ? mod_from_unit(*spec, std::clamp(mod_to_unit(*spec, base) + sum, 0.0f, 1.0f)) : base;
}

void MidiFxChain::set_arp_velocity(std::size_t slot, float sum) noexcept
{
    for (std::size_t i = 0; i < count_; ++i) {
        if (run_slot_[i] == slot && run_[i]->type == MidiFxType::arp) {
            const float v = param_with(*run_[i], ArpMidiEffect::velocity, sum);
            static_cast<ArpMidiEffect&>(*run_[i]->effect).set_velocity(std::clamp(v, 0.0f, 1.0f));
        }
    }
}

bool MidiFxChain::arp_grid(ArpMidiEffect::Grid& out) const noexcept
{
    const ArpMidiEffect* arp = nullptr;
    for (std::size_t i = 0; i < count_; ++i) {
        if (run_[i]->type == MidiFxType::arp) {
            if (arp != nullptr) {
                return false; // two: the second steps through the first's steps
            }
            arp = static_cast<const ArpMidiEffect*>(run_[i]->effect.get());
        }
    }
    if (arp == nullptr) {
        return false;
    }
    out = arp->grid();
    return true;
}

void MidiFxChain::modulate(const float* sums) noexcept
{
    if (sums == nullptr) {
        if (!mod_on_) {
            return;
        }
        mod_on_ = false;
        mod_sums_.fill(0.0f);
    } else {
        mod_on_ = true;
        std::copy_n(sums, midi_fx_mod_size, mod_sums_.begin());
    }
    for (std::size_t i = 0; i < count_; ++i) {
        run_[i]->effect->set_params(params_for(*run_[i], run_slot_[i]));
    }
}

void MidiFxChain::note(const MidiNote& n, const MidiFxTime& time, MidiNoteSink& sink) noexcept
{
    accept(0, n, time, sink);
}

void MidiFxChain::accept(std::size_t boundary, const MidiNote& n, const MidiFxTime& time, MidiNoteSink& sink) noexcept
{
    Held& h = held_[boundary];
    const std::size_t p = n.pitch & 127u;
    if (n.on) {
        if (h.count[p] < 255) {
            ++h.count[p];
            ++h.total;
        }
        h.velocity[p] = n.velocity;
    } else if (h.count[p] > 0) {
        --h.count[p];
        --h.total;
    } else if (boundary < count_) {
        return; // a note off for a note the effect never had: dropped
    }
    deliver(boundary, n, time, sink);
}

void MidiFxChain::deliver(std::size_t level, const MidiNote& n, const MidiFxTime& time, MidiNoteSink& sink) noexcept
{
    if (level >= count_) {
        sink.midi_fx_out(n, time.now);
        return;
    }
    out_[level].clear();
    run_[level]->effect->note(n, time, out_[level]);
    drain(level, time, sink);
}

void MidiFxChain::drain(std::size_t level, const MidiFxTime& time, MidiNoteSink& sink) noexcept
{
    const MidiNoteOut& out = out_[level];
    for (std::size_t i = 0; i < out.param_count(); ++i) { // the effect's own parameters (issue #56)
        run_[level]->params[out.param(i).index].store(out.param(i).value, std::memory_order_relaxed);
    }
    for (std::size_t i = 0; i < out.size(); ++i) {
        accept(level + 1, out[i], time, sink);
    }
    for (std::size_t i = 0; i < out.step_count(); ++i) {
        sink.midi_fx_step(run_slot_[level], out.step(i), time.now);
    }
}

void MidiFxChain::advance(const MidiFxTime& time, MidiNoteSink& sink) noexcept
{
    for (std::size_t i = 0; i < count_; ++i) {
        MidiEffect& e = *run_[i]->effect;
        if (e.next_due() <= time.now || (follows_mod_ && e.mod_wake())) {
            out_[i].clear();
            e.advance(time, out_[i]);
            drain(i, time, sink);
        }
    }
}

void MidiFxChain::release_holds(const MidiFxTime& time, MidiNoteSink& sink) noexcept
{
    for (std::size_t i = 0; i < count_; ++i) {
        out_[i].clear();
        run_[i]->effect->release_hold(time, out_[i]);
        drain(i, time, sink);
    }
}

std::int64_t MidiFxChain::next_due() const noexcept
{
    std::int64_t due = midi_fx_never;
    for (std::size_t i = 0; i < count_; ++i) {
        due = std::min(due, run_[i]->effect->next_due());
    }
    return due;
}

void MidiFxChain::retime() noexcept
{
    for (std::size_t i = 0; i < count_; ++i) {
        run_[i]->effect->retime();
    }
}

bool MidiFxChain::mod_wake() const noexcept
{
    for (std::size_t i = 0; follows_mod_ && i < count_; ++i) {
        if (run_[i]->effect->mod_wake()) {
            return true;
        }
    }
    return false;
}

void MidiFxChain::panic(MidiNoteSink* sink, std::int64_t now) noexcept
{
    // Every effect of the chain, running or not: a paused (BYPASSed) arp
    // drops its latched notes too (ADR 0094: PANIC turns the latch off).
    if (snap_ != nullptr) {
        for (std::size_t s = 0; s < midi_fx_slot_count; ++s) {
            if (const auto& u = snap_->slots[s]) {
                if (sink != nullptr && u->effect->stepping()) {
                    sink->midi_fx_step(s, MidiFxStep{}, now);
                }
                u->effect->panic();
            }
        }
    } else {
        for (std::size_t i = 0; i < count_; ++i) {
            run_[i]->effect->panic();
        }
    }
    for (Held& h : held_) {
        h.clear();
    }
}

std::uint64_t MidiFxChain::dropped() const noexcept
{
    std::uint64_t d = 0;
    for (const MidiNoteOut& o : out_) {
        d += o.dropped();
    }
    return d;
}

} // namespace pun::engine
