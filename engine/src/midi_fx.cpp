#include <pun/engine/midi_fx.hpp>

#include <algorithm>
#include <cmath>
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

double ArpMidiEffect::step_beats(int division_index, int feel_index) noexcept
{
    const int d = std::clamp(division_index, 0, division_count - 1);
    const int f = std::clamp(feel_index, 0, feel_count - 1);
    const double base = 1.0 / static_cast<double>(1 << d); // 1/4 = one beat
    return f == 1 ? base * 2.0 / 3.0 : f == 2 ? base * 1.5 : base;
}

const char* ArpMidiEffect::division_name(int division_index, int feel_index) noexcept
{
    static constexpr const char* names[division_count][feel_count] = {
        {"1/4", "1/4T", "1/4D"}, {"1/8", "1/8T", "1/8D"}, {"1/16", "1/16T", "1/16D"}, {"1/32", "1/32T", "1/32D"}};
    return names[std::clamp(division_index, 0, division_count - 1)][std::clamp(feel_index, 0, feel_count - 1)];
}

const char* ArpMidiEffect::mode_name(int mode_index) noexcept
{
    static constexpr const char* names[mode_count] = {"UP", "DOWN", "UP-DN", "RANDOM", "AS PLAYED"};
    return names[std::clamp(mode_index, 0, mode_count - 1)];
}

MidiFxParams ArpMidiEffect::defaults() noexcept
{
    MidiFxParams p{};
    p.values[mode] = static_cast<float>(up);
    p.values[division] = 2.0f; // 1/16
    p.values[feel] = 0.0f;
    p.values[octaves] = 1.0f;
    p.values[gate] = 0.5f;
    p.values[swing] = 0.5f;
    p.values[latch] = 0.0f;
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
    division_ = static_cast<int>(std::lround(clamped(params, division, 0.0f, division_count - 1.0f, 2.0f)));
    feel_ = static_cast<int>(std::lround(clamped(params, feel, 0.0f, feel_count - 1.0f, 0.0f)));
    gate_ = clamped(params, gate, min_gate, 1.0f, 0.5f);
    swing_ = clamped(params, swing, min_swing, max_swing, 0.5f);
    latch_ = clamped(params, latch, 0.0f, 1.0f, 0.0f) >= 0.5f;
    if (m != mode_ || o != octaves_) {
        mode_ = m;
        octaves_ = o;
        build();
    }
    const double len = step_beats(division_, feel_);
    if (len != step_len_) {
        step_len_ = len;
        if (running_) {
            regrid_ = true; // the new rate from its next step on
            next_due_ = 0;
        }
    }
}

void ArpMidiEffect::add(std::uint8_t pitch, float velocity) noexcept
{
    if (in_set_[pitch]) {
        for (std::size_t i = 0; i < set_count_; ++i) {
            if (set_[i].pitch == pitch) {
                set_[i].velocity = velocity;
            }
        }
        return;
    }
    in_set_[pitch] = true;
    set_[set_count_++] = Entry{pitch, velocity};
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
    double b = static_cast<double>(s) * step_len_;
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
    auto s = static_cast<std::int64_t>(std::floor(time.grid_beat / step_len_)) - 2;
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
    if (!latch_ && set_count_ > down_count_) { // LATCH off: the notes no longer held go now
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
    if (set_count_ == 0 || seq_len_ == 0) {
        running_ = false;
        pos_ = 0;
        out.push_step(MidiFxStep{}); // stopped
        return;
    }
    std::size_t idx = 0;
    if (mode_ == random) {
        idx = static_cast<std::size_t>(next_random(rng_) % up_len_);
    } else {
        idx = pos_ % seq_len_;
        pos_ = idx + 1;
    }
    const std::uint8_t pitch = seq_[idx];
    const float velocity = seq_vel_[idx];
    out.push(MidiNote{pitch, velocity, true});
    sounding_ = pitch;
    if (gate_ < 1.0f) {
        std::int64_t wake = 0;
        const std::int64_t next = step_frame(step_ + 1, time, wake);
        const double length = next != unplaced ? static_cast<double>(next - frame)
                                         : (step_beat(step_ + 1) - step_beat(step_)) * time.beat_frames;
        off_due_ = frame + std::max<std::int64_t>(std::llround(static_cast<double>(gate_) * length), 1);
    } // gate 1: legato, ended by the next step
    MidiFxStep s;
    s.index = static_cast<std::uint16_t>(idx);
    s.count = static_cast<std::uint16_t>(seq_len_);
    s.pitch = pitch;
    s.velocity = static_cast<std::uint8_t>(std::clamp(std::lround(velocity * 127.0f), 1L, 127L));
    s.playing = true;
    out.push_step(s);
}

void ArpMidiEffect::note(const MidiNote& in, const MidiFxTime& time, MidiNoteOut& out) noexcept
{
    const std::uint8_t p = in.pitch & 127u;
    if (in.on) {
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
    advance(time, out);
}

void ArpMidiEffect::advance(const MidiFxTime& time, MidiNoteOut& out) noexcept
{
    const std::int64_t now = time.now;
    if (regrid_) {
        regrid_ = false;
        if (running_) {
            step_ = first_step(time);
        }
    }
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

const char* midi_fx_type_name(MidiFxType t) noexcept
{
    switch (t) {
    case MidiFxType::pass_through: return "TEST";
    case MidiFxType::arp: return "ARP";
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
    case MidiFxType::none:
        break;
    }
    return nullptr;
}

MidiFxParams default_midi_fx_params(MidiFxType type) noexcept
{
    if (type == MidiFxType::arp) {
        return ArpMidiEffect::defaults();
    }
    return MidiFxParams{}; // the test effect: no transpose, no delay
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
    for (Held& h : held_) {
        h.clear();
    }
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
        MidiFxParams p;
        for (std::size_t k = 0; k < midi_fx_param_count; ++k) {
            p.values[k] = next[i]->params[k].load(std::memory_order_relaxed);
        }
        next[i]->effect->set_params(p);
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
        if (e.next_due() <= time.now) {
            out_[i].clear();
            e.advance(time, out_[i]);
            drain(i, time, sink);
        }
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
