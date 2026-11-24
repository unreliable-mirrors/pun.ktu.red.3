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

std::unique_ptr<MidiEffect> make_midi_effect(MidiFxType type)
{
    switch (type) {
    case MidiFxType::pass_through:
        return std::make_unique<PassThroughMidiEffect>();
    case MidiFxType::none:
        break;
    }
    return nullptr;
}

MidiFxParams default_midi_fx_params(MidiFxType /*type*/) noexcept
{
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

    // The running chain now: the ON effects in slot order (none under BYPASS).
    Units next{};
    std::size_t n = 0;
    if (snap != nullptr && !bypass_.load(std::memory_order_relaxed)) {
        for (const auto& u : snap->slots) {
            if (u && u->on.load(std::memory_order_relaxed)) {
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
        // 2. The old effects from k on forget, and so do the new ones.
        for (std::size_t i = k; i < count_; ++i) {
            run_[i]->effect->reset();
        }
        for (std::size_t b = k + 1; b < held_.size(); ++b) {
            held_[b].clear();
        }
        run_ = next;
        count_ = n;
        for (std::size_t i = k; i < count_; ++i) {
            run_[i]->effect->reset();
        }
        // 3. The notes held going into k, through the new chain from there.
        const Held& into = held_[k];
        for (std::size_t p = 0; p < 128; ++p) {
            for (std::uint32_t r = 0; r < into.count[p]; ++r) {
                deliver(k, MidiNote{static_cast<std::uint8_t>(p), into.velocity[p], true}, time, sink);
            }
        }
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

void MidiFxChain::panic() noexcept
{
    for (std::size_t i = 0; i < count_; ++i) {
        run_[i]->effect->panic();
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
