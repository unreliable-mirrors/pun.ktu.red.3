// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/fx_chain.hpp>

#include <algorithm>
#include <limits>
#include <mutex>
#include <utility>

namespace pun::engine {

namespace {

// Work buffers in FxScratch.
constexpr std::size_t bypass_left = 0; // the chain's input (BYPASS)
constexpr std::size_t bypass_right = 1;
constexpr std::size_t move_left = 2;   // the new order's signal (a move)
constexpr std::size_t move_right = 3;
constexpr std::size_t unit_left = 4;   // one effect's input (its Mix)
constexpr std::size_t unit_right = 5;
constexpr std::size_t matched_left = 6; // its phase-matched dry (issue #63)
constexpr std::size_t matched_right = 7;
constexpr std::size_t key_dry_left = 8; // the chain's input (GATE's KEY DRY, issue #335)
constexpr std::size_t key_dry_right = 9;
constexpr std::size_t scratch_buffers = 10;

constexpr std::uint64_t asleep = std::numeric_limits<std::uint64_t>::max() / 2;

bool contains(const std::array<FxUnit*, fx_slot_count * 2>& list, std::size_t count, const FxUnit* u) noexcept
{
    for (std::size_t i = 0; i < count; ++i) {
        if (list[i] == u) {
            return true;
        }
    }
    return false;
}

float wet_target(const FxUnit& u) noexcept
{
    if (u.leaving || !u.on.load(std::memory_order_relaxed)) {
        return 0.0f;
    }
    const float mix = u.mix.load(std::memory_order_relaxed);
    return std::clamp(mix, 0.0f, 1.0f);
}

// m: the matched dry while the slot is heard, the plain dry otherwise.
float match_target(const FxUnit& u, float wet) noexcept
{
    return u.matched_dry && wet > 0.0f ? 1.0f : 0.0f;
}

bool listens(const FxUnit& u) noexcept
{
    return u.running && u.type == EffectType::gate;
}

// Runs on a silent bus too, while the chain sleeps: a GATE follows its key
// (issue #335), a CHOP the grid (issue #337).
bool sleepless(const FxUnit& u) noexcept
{
    return listens(u) || (u.running && u.type == EffectType::chop);
}

void start_running(FxUnit& u) noexcept
{
    u.running = true;
    u.instance[0]->reset();
    u.instance[1]->reset();
}

void fresh(FxUnit& u) noexcept
{
    u.live = 0;
    u.running = false;
    u.leaving = false;
    u.spare_in_new = false;
    u.wet.jump(0.0f);
    u.dry_match.jump(0.0f);
}

// out = out * (1 - w) + other * w, w per frame from `ramp` (other: the
// signal it fades to).
void blend(float* out, const float* other, const FxRamp& ramp, std::uint32_t frames) noexcept
{
    if (ramp.settled()) {
        const float w = ramp.target;
        for (std::uint32_t i = 0; i < frames; ++i) {
            out[i] = out[i] * (1.0f - w) + other[i] * w;
        }
        return;
    }
    for (std::uint32_t i = 0; i < frames; ++i) {
        const float w = ramp.at(i);
        out[i] = out[i] * (1.0f - w) + other[i] * w;
    }
}

// The plain -> matched dry crossfade (issue #63), on a ramp that is moving:
// as blend(), with w = m * m. A dry path that starts from silence (a unit
// added or turned ON) rings for a few dozen frames before it follows its
// input; the square keeps its share of that below 1e-3.
void blend_squared(float* out, const float* other, const FxRamp& ramp, std::uint32_t frames) noexcept
{
    for (std::uint32_t i = 0; i < frames; ++i) {
        const float m = ramp.at(i);
        const float w = m * m;
        out[i] = out[i] * (1.0f - w) + other[i] * w;
    }
}

} // namespace

void FxRamp::go(float t, std::uint32_t frames) noexcept
{
    if (t == target) {
        return;
    }
    if (frames == 0 || value == t) {
        jump(t);
        return;
    }
    target = t;
    step = (t - value) / static_cast<float>(frames);
    left = frames;
}

void FxRamp::advance(std::uint32_t frames) noexcept
{
    if (left == 0) {
        return;
    }
    left = frames >= left ? 0 : left - frames;
    value = left > 0 ? target - step * static_cast<float>(left) : target;
}

FxUnit::FxUnit(EffectType t) : type(t)
{
    instance[0] = make_effect(t);
    instance[1] = make_effect(t);
    matched_dry = instance[0] != nullptr && instance[0]->has_dry_path();
    mix.store(default_effect_mix(t), std::memory_order_relaxed); // issue #217: DELAY 30%; #218: REVERB 25%
    const EffectParams p = default_effect_params(t);
    for (std::size_t i = 0; i < effect_param_count; ++i) {
        params[i].store(p.values[i], std::memory_order_relaxed);
    }
}

void FxScratch::prepare(std::uint32_t max_block)
{
    max_block_ = max_block;
    data_.assign(scratch_buffers * static_cast<std::size_t>(max_block), 0.0f);
}

FxChain::FxChain(std::size_t retire_capacity, std::uint64_t seed)
    : seed_(seed), exchange_(std::max<std::size_t>(retire_capacity, 2))
{
}

FxChain::~FxChain()
{
    delete held_; // the audio thread has stopped; the exchange frees the rest
}

// ---- control side ----

std::shared_ptr<FxUnit> FxChain::make_unit_locked(EffectType type, std::size_t slot) const
{
    if (!valid_effect_type(type)) {
        return nullptr;
    }
    auto u = std::make_shared<FxUnit>(type);
    if (!u->instance[0] || !u->instance[1]) {
        return nullptr;
    }
    // Issue #192: a seed of its own per chain and slot (splitmix64 of both).
    std::uint64_t z = seed_ * 0x9E3779B97F4A7C15ull + static_cast<std::uint64_t>(slot) + 1u;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    z ^= z >> 31;
    u->instance[0]->seed(z);
    u->instance[1]->seed(z);
    if (rate_ > 0.0) {
        u->instance[0]->prepare(rate_, max_block_);
        u->instance[1]->prepare(rate_, max_block_);
    }
    return u;
}

void FxChain::publish_locked()
{
    auto s = std::make_unique<FxChainSnapshot>();
    s->slots = slots_;
    exchange_.publish(std::move(s));
}

bool FxChain::set(std::size_t slot, EffectType type)
{
    if (slot >= fx_slot_count) {
        return false;
    }
    if (type == EffectType::none) {
        return remove(slot);
    }
    std::shared_ptr<FxUnit> replaced; // released after the lock
    std::lock_guard lock(mutex_);
    auto u = make_unit_locked(type, slot);
    if (!u) {
        return false;
    }
    replaced = std::exchange(slots_[slot], std::move(u));
    publish_locked();
    return true;
}

bool FxChain::remove(std::size_t slot)
{
    if (slot >= fx_slot_count) {
        return false;
    }
    std::shared_ptr<FxUnit> removed;
    std::lock_guard lock(mutex_);
    if (!slots_[slot]) {
        return false;
    }
    removed = std::move(slots_[slot]);
    slots_[slot].reset();
    publish_locked();
    return true;
}

bool FxChain::duplicate(std::size_t slot)
{
    if (slot >= fx_slot_count) {
        return false;
    }
    std::lock_guard lock(mutex_);
    const std::shared_ptr<FxUnit> source = slots_[slot];
    if (!source) {
        return false;
    }
    std::size_t empty = slot + 1;
    while (empty < fx_slot_count && slots_[empty]) {
        ++empty;
    }
    if (empty >= fx_slot_count) {
        return false;
    }
    auto copy = make_unit_locked(source->type, slot + 1);
    if (!copy) {
        return false;
    }
    copy->on.store(source->on.load(std::memory_order_relaxed), std::memory_order_relaxed);
    copy->mix.store(source->mix.load(std::memory_order_relaxed), std::memory_order_relaxed);
    for (std::size_t i = 0; i < effect_param_count; ++i) {
        copy->params[i].store(source->params[i].load(std::memory_order_relaxed), std::memory_order_relaxed);
    }
    copy->rate_source.store(source->rate_source.load(std::memory_order_relaxed), std::memory_order_relaxed);
    for (std::size_t i = empty; i > slot + 1; --i) {
        slots_[i] = std::move(slots_[i - 1]);
    }
    slots_[slot + 1] = std::move(copy);
    publish_locked();
    return true;
}

bool FxChain::move(std::size_t slot, int direction)
{
    if (slot >= fx_slot_count || (direction != -1 && direction != 1)) {
        return false;
    }
    if ((direction < 0 && slot == 0) || (direction > 0 && slot + 1 >= fx_slot_count)) {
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

bool FxChain::set_on(std::size_t slot, bool on)
{
    if (slot >= fx_slot_count) {
        return false;
    }
    std::lock_guard lock(mutex_);
    if (!slots_[slot]) {
        return false;
    }
    slots_[slot]->on.store(on, std::memory_order_relaxed);
    return true;
}

bool FxChain::set_mix(std::size_t slot, float mix)
{
    if (slot >= fx_slot_count || mix != mix) {
        return false;
    }
    std::lock_guard lock(mutex_);
    if (!slots_[slot]) {
        return false;
    }
    slots_[slot]->mix.store(std::clamp(mix, 0.0f, 1.0f), std::memory_order_relaxed);
    return true;
}

bool FxChain::set_param(std::size_t slot, std::size_t index, float value)
{
    if (slot >= fx_slot_count || index >= effect_param_count || value != value) {
        return false;
    }
    std::lock_guard lock(mutex_);
    if (!slots_[slot]) {
        return false;
    }
    slots_[slot]->params[index].store(value, std::memory_order_relaxed);
    return true;
}

bool FxChain::set_rate_source(std::size_t slot, std::size_t modulator)
{
    if (slot >= fx_slot_count || modulator >= rate_source_count) {
        return false;
    }
    std::lock_guard lock(mutex_);
    if (!slots_[slot] || !effect_has_rate_source(slots_[slot]->type)) {
        return false;
    }
    slots_[slot]->rate_source.store(static_cast<std::uint8_t>(modulator), std::memory_order_relaxed);
    return true;
}

FxChainStatus FxChain::status() const
{
    FxChainStatus s;
    s.bypass = bypassed();
    std::lock_guard lock(mutex_);
    for (std::size_t i = 0; i < fx_slot_count; ++i) {
        if (const auto& u = slots_[i]) {
            s.slots[i] = {u->type, u->on.load(std::memory_order_relaxed), u->mix.load(std::memory_order_relaxed)};
            for (std::size_t k = 0; k < effect_param_count; ++k) {
                s.slots[i].params.values[k] = u->params[k].load(std::memory_order_relaxed);
            }
            s.slots[i].rate_source = u->rate_source.load(std::memory_order_relaxed);
        }
    }
    return s;
}

std::shared_ptr<FxUnit> FxChain::unit(std::size_t slot) const
{
    if (slot >= fx_slot_count) {
        return nullptr;
    }
    std::lock_guard lock(mutex_);
    return slots_[slot];
}

void FxChain::prepare(double sample_rate, std::uint32_t max_block, std::uint32_t fade_frames)
{
    std::lock_guard lock(mutex_);
    rate_ = sample_rate;
    max_block_ = max_block;
    const auto prepare_units = [&](const std::array<std::shared_ptr<FxUnit>, fx_slot_count>& slots) {
        for (const auto& u : slots) {
            if (u) {
                u->instance[0]->prepare(sample_rate, max_block);
                u->instance[1]->prepare(sample_rate, max_block);
                u->meter.reset();
            }
        }
    };
    prepare_units(slots_);
    // What the audio thread holds (it is not rendering now): settled at the
    // next block, but prepared for the rate in case it still runs.
    if (const FxChainSnapshot* s = exchange_.current()) {
        prepare_units(s->slots);
    }
    if (held_ != nullptr) {
        prepare_units(held_->slots);
    }
    fade_frames_ = fade_frames;
    quiet_ = asleep;
    settle_next_ = true;
    slot_posted_sound_ = {};
    slot_posted_gr_ = {};
    slot_posted_open_ = {};
}

// ---- audio thread ----

void FxChain::begin_change(const FxChainSnapshot* old_snapshot, const FxChainSnapshot* new_snapshot) noexcept
{
    Units olds{};
    Units news{};
    std::size_t no = 0;
    std::size_t nn = 0;
    if (old_snapshot != nullptr) {
        for (const auto& u : old_snapshot->slots) {
            if (u) {
                olds[no++] = u.get();
            }
        }
    }
    if (new_snapshot != nullptr) {
        for (const auto& u : new_snapshot->slots) {
            if (u) {
                news[nn++] = u.get();
            }
        }
    }
    // Do the effects in both keep their order?
    Units common_old{};
    Units common_new{};
    std::size_t co = 0;
    std::size_t cn = 0;
    for (std::size_t i = 0; i < no; ++i) {
        if (contains(news, nn, olds[i])) {
            common_old[co++] = olds[i];
        }
    }
    for (std::size_t i = 0; i < nn; ++i) {
        if (contains(olds, no, news[i])) {
            common_new[cn++] = news[i];
        }
    }
    const bool same_order = std::equal(common_old.begin(), common_old.begin() + static_cast<std::ptrdiff_t>(co),
                                       common_new.begin());

    if (same_order) {
        // Per effect: removed ones fade out where they are, new ones fade
        // in where they go (a replaced effect, then its replacement).
        std::size_t n = 0;
        std::size_t j = 0;
        for (std::size_t i = 0; i < no; ++i) {
            FxUnit* u = olds[i];
            if (!contains(news, nn, u)) {
                u->leaving = true;
                ++leaving_count_;
                run_[n++] = u;
                continue;
            }
            while (j < nn && news[j] != u) {
                fresh(*news[j]);
                run_[n++] = news[j++];
            }
            run_[n++] = u;
            ++j;
        }
        while (j < nn) {
            fresh(*news[j]);
            run_[n++] = news[j++];
        }
        run_count_ = n;
        return;
    }

    // A move: crossfade the old order into the new one.
    old_ = olds;
    old_count_ = no;
    for (std::size_t i = 0; i < nn; ++i) {
        FxUnit* u = news[i];
        if (contains(olds, no, u)) {
            u->spare_in_new = true;
            if (u->running) {
                u->instance[1 - u->live]->copy_state_from(*u->instance[u->live]);
            }
        } else {
            fresh(*u); // added with the move: the crossfade fades it in
            const float t = wet_target(*u);
            if (t > 0.0f) {
                start_running(*u);
            }
            u->wet.jump(t);
            u->dry_match.jump(match_target(*u, t));
        }
        run_[i] = u;
    }
    run_count_ = nn;
    crossfading_ = true;
    xfade_.jump(0.0f);
    xfade_.go(1.0f, fade_frames_);
}

void FxChain::settle() noexcept
{
    bypass_ramp_.jump(bypass_ramp_.target);
    if (crossfading_) {
        xfade_.jump(1.0f);
    }
    for (std::size_t i = 0; i < run_count_; ++i) {
        run_[i]->wet.jump(run_[i]->wet.target);
        run_[i]->dry_match.jump(run_[i]->dry_match.target);
    }
    end_block(0);
}

void FxChain::end_block(std::uint32_t frames) noexcept
{
    bypass_ramp_.advance(frames);
    std::size_t n = 0;
    for (std::size_t i = 0; i < run_count_; ++i) {
        FxUnit& u = *run_[i];
        u.wet.advance(frames);
        u.dry_match.advance(frames);
        const bool silent = u.wet.settled() && u.wet.value == 0.0f;
        if (u.leaving && silent) { // faded out: it leaves
            u.leaving = false;
            u.running = false;
            --leaving_count_;
            continue;
        }
        if (u.running && silent && !u.on.load(std::memory_order_relaxed)) {
            u.running = false; // OFF and faded out: no longer processed
        }
        run_[n++] = &u;
    }
    run_count_ = n;
    if (crossfading_) {
        xfade_.advance(frames);
        if (xfade_.settled()) {
            for (std::size_t i = 0; i < run_count_; ++i) {
                FxUnit& u = *run_[i];
                if (u.spare_in_new) {
                    u.live = static_cast<std::uint8_t>(1 - u.live);
                    u.spare_in_new = false;
                }
            }
            old_count_ = 0;
            crossfading_ = false;
        }
    }
}

void FxChain::run_list(const Units& units, std::size_t count, bool newer, bool metered, float* left, float* right,
                       std::uint32_t frames, FxScratch& scratch) noexcept
{
    for (std::size_t k = 0; k < count; ++k) {
        FxUnit& u = *units[k];
        if (!u.running) {
            continue; // OFF: exactly as it is
        }
        run_unit(u, newer, left, right, frames, scratch);
        if (metered && !u.leaving) { // the slot's output after its Mix (issue #62)
            u.meter.add(left, right, frames);
        }
    }
}

// A GATE that runs keys from the chain's input (issue #335).
bool FxChain::wants_dry() const noexcept
{
    const auto wants = [](const Units& units, std::size_t count) noexcept {
        return std::any_of(units.begin(), units.begin() + static_cast<std::ptrdiff_t>(count), [](const FxUnit* u) {
            return listens(*u) && u->instance[u->live]->key_in_use() == fx_key_dry;
        });
    };
    return wants(run_, run_count_) || wants(old_, old_count_);
}

// COMP's and GATE's KEY from another track (issue #256): that track's buffer
// at this call's frame, for this call (each instance its own call). KEY DRY
// (issue #335): the chain's input.
void FxChain::give_key(Effect& e, EffectType type) const noexcept
{
    if (!effect_has_key(type)) {
        return;
    }
    const int key = e.key_in_use();
    if (key == fx_key_dry) {
        e.set_key(dry_left_, dry_right_);
    } else if (key != fx_key_self && keys_ != nullptr) {
        const auto source = static_cast<std::size_t>(key - 1);
        if (source >= keys_->tracks) {
            e.set_key(keys_->silence, keys_->silence);
        } else if (source != keys_->self) {
            e.set_key(keys_->left[source] + keys_->offset, keys_->right[source] + keys_->offset);
        }
    }
}

void FxChain::run_unit(FxUnit& u, bool newer, float* left, float* right, std::uint32_t frames,
                       FxScratch& scratch) noexcept
{
    float* dl = scratch.get(unit_left);
    float* dr = scratch.get(unit_right);
    Effect& e = *u.instance[newer && u.spare_in_new ? 1 - u.live : u.live];
    give_key(e, u.type);
    if (sources_ != nullptr && effect_has_rate_source(u.type)) { // Rate MOD (issue #302), for this call
        e.set_rate_source(sources_->outputs + u.rate_source.load(std::memory_order_relaxed) * sources_->stride);
    }
    if (u.wet.settled() && u.wet.target == 1.0f) {
        e.process(left, right, frames); // fully wet: the effect's output as it is
        return;
    }
    std::copy_n(left, frames, dl);
    std::copy_n(right, frames, dr);
    // The phase-matched dry (issue #63): run whenever the unit runs
    // (also at Mix 0, so it is warm when the Mix moves), used unless m
    // rests at 0.
    float* ml = scratch.get(matched_left);
    float* mr = scratch.get(matched_right);
    if (u.matched_dry) {
        std::copy_n(left, frames, ml);
        std::copy_n(right, frames, mr);
        e.process_with_dry(left, right, ml, mr, frames);
    } else {
        e.process(left, right, frames);
    }
    const bool matched = u.matched_dry && !(u.dry_match.settled() && u.dry_match.target == 0.0f);
    if (!matched && u.wet.settled() && u.wet.target == 0.0f) { // running, fully dry: the input as it was
        std::copy_n(dl, frames, left);
        std::copy_n(dr, frames, right);
        return;
    }
    float* xl = dl; // the dry side of the blend
    float* xr = dr;
    if (matched) {
        if (u.dry_match.settled()) { // m is 1: the matched dry alone
            xl = ml;
            xr = mr;
        } else { // plain -> matched
            blend_squared(dl, ml, u.dry_match, frames);
            blend_squared(dr, mr, u.dry_match, frames);
        }
    }
    // out = dry * (1 - w) + wet * w: blend() fades `xl` (the dry side)
    // to the effect's output.
    blend(xl, left, u.wet, frames);
    blend(xr, right, u.wet, frames);
    std::copy_n(xl, frames, left);
    std::copy_n(xr, frames, right);
}

void FxChain::run_chain(float* left, float* right, std::uint32_t frames, FxScratch& scratch, bool metered) noexcept
{
    if (!crossfading_) {
        run_list(run_, run_count_, false, metered, left, right, frames, scratch);
        return;
    }
    float* nl = scratch.get(move_left);
    float* nr = scratch.get(move_right);
    std::copy_n(left, frames, nl);
    std::copy_n(right, frames, nr);
    run_list(old_, old_count_, false, false, left, right, frames, scratch); // the old order, first instances
    run_list(run_, run_count_, true, metered, nl, nr, frames, scratch);     // the new order, second instances (metered)
    blend(left, nl, xfade_, frames);
    blend(right, nr, xfade_, frames);
}

std::size_t FxChain::take_meters(std::array<FxSlotMeter, fx_slot_count>& out) noexcept
{
    const FxChainSnapshot* now = exchange_.current();
    std::size_t n = 0;
    for (std::size_t s = 0; s < fx_slot_count; ++s) {
        FxUnit* u = now != nullptr ? now->slots[s].get() : nullptr;
        float l = 0.0f;
        float r = 0.0f;
        if (u != nullptr) {
            l = u->meter.left;
            r = u->meter.right;
            u->meter.left = 0.0f;
            u->meter.right = 0.0f;
        }
        const bool sound = l > 0.0f || r > 0.0f;
        if (sound || slot_posted_sound_[s]) {
            out[n++] = FxSlotMeter{static_cast<std::uint8_t>(s), l, r};
        }
        slot_posted_sound_[s] = sound;
    }
    return n;
}

std::size_t FxChain::take_gr_meters(std::array<FxSlotMeter, fx_slot_count>& out) noexcept
{
    const FxChainSnapshot* now = exchange_.current();
    std::size_t n = 0;
    for (std::size_t s = 0; s < fx_slot_count; ++s) {
        FxUnit* u = now != nullptr ? now->slots[s].get() : nullptr;
        float max_db = 0.0f;
        float now_db = 0.0f;
        bool open = false;
        if (u != nullptr) {
            // The instance the slot is heard from (during a move, the new
            // order's); an OFF slot once faded out reads nothing.
            Effect& e = *u->instance[crossfading_ && u->spare_in_new ? 1 - u->live : u->live];
            if (!e.take_gr_meter(max_db, now_db) || !u->running) {
                max_db = 0.0f;
                now_db = 0.0f;
            }
            open = u->running && e.gate_open();
        }
        const bool reduced = max_db > 0.0f;
        if (reduced || slot_posted_gr_[s] || open != slot_posted_open_[s]) {
            out[n++] = FxSlotMeter{static_cast<std::uint8_t>(s), max_db, now_db, open};
        }
        slot_posted_gr_[s] = reduced;
        slot_posted_open_[s] = open;
    }
    return n;
}

FxPlayingStep FxChain::playing_step(std::size_t slot) const noexcept
{
    const std::uint32_t v = slot < fx_slot_count ? playing_steps_[slot].load(std::memory_order_relaxed) : 0u;
    return {static_cast<std::int8_t>(static_cast<int>(v & 0xFFu) - 1), static_cast<std::uint16_t>(v >> 8)};
}

// The CHOPs' read-outs at the end of a process() call (issue #337).
void FxChain::post_steps() noexcept
{
    const auto plays = [](const FxUnit* u) noexcept { return u->running && u->type == EffectType::chop; };
    const bool any = std::any_of(run_.begin(), run_.begin() + static_cast<std::ptrdiff_t>(run_count_), plays);
    if (!any && !steps_posted_) {
        return;
    }
    steps_posted_ = any;
    const FxChainSnapshot* const now = exchange_.current();
    for (std::size_t s = 0; s < fx_slot_count; ++s) {
        const FxUnit* const u = now != nullptr ? now->slots[s].get() : nullptr;
        std::uint32_t v = 0;
        if (u != nullptr && plays(u)) {
            const FxPlayingStep p = u->instance[crossfading_ && u->spare_in_new ? 1 - u->live : u->live]->playing_step();
            v = static_cast<std::uint32_t>(p.step + 1) | static_cast<std::uint32_t>(p.steps) << 8;
        }
        playing_steps_[s].store(v, std::memory_order_relaxed);
    }
}

void FxChain::reset_effects() noexcept
{
    const auto reset = [](FxUnit& u) noexcept {
        for (auto& e : u.instance) {
            e->reset();
        }
    };
    for (std::size_t i = 0; i < run_count_; ++i) {
        reset(*run_[i]);
    }
    for (std::size_t i = 0; i < old_count_; ++i) {
        if (!contains(run_, run_count_, old_[i])) {
            reset(*old_[i]);
        }
    }
}

bool FxChain::mod_base(std::size_t slot, std::size_t param, EffectType& type, float& value) const noexcept
{
    const FxChainSnapshot* current = exchange_.current();
    if (current == nullptr || slot >= fx_slot_count || current->slots[slot] == nullptr) {
        return false;
    }
    const FxUnit& u = *current->slots[slot];
    type = u.type;
    if (param == track_fx_mix_param) {
        value = u.mix.load(std::memory_order_relaxed);
        return u.on.load(std::memory_order_relaxed);
    }
    if (param >= effect_param_count) {
        return false;
    }
    value = u.params[param].load(std::memory_order_relaxed);
    return true;
}

std::uint32_t FxChain::key_sources() const noexcept
{
    std::uint32_t mask = 0;
    const auto add = [&mask](const FxUnit& u) noexcept {
        if (!effect_has_key(u.type) || !(u.running || u.on.load(std::memory_order_relaxed))) {
            return;
        }
        // Not modulated: the base is what the effect gets.
        const int key = effect_key_source(u.type, u.params[fx_key_param].load(std::memory_order_relaxed));
        if (key != fx_key_self && key <= fx_key_tracks) { // DRY is the chain's own input
            mask |= 1u << (key - 1);
        }
    };
    for (std::size_t i = 0; i < run_count_; ++i) {
        add(*run_[i]);
    }
    for (std::size_t i = 0; i < old_count_; ++i) {
        add(*old_[i]);
    }
    return mask;
}

bool FxChain::process(float* left, float* right, std::uint32_t frames, bool has_input, FxScratch& scratch,
                      const EffectTime& time, const float* mod, const FxKeys* keys,
                      const FxRateSources* sources) noexcept
{
    // Structure: a finished change hands its old snapshot to the collector
    // (retried if its queue is full); then a newer snapshot may start one.
    if (held_ != nullptr && !changing() && exchange_.retire(held_)) {
        held_ = nullptr;
    }
    if (held_ == nullptr && !changing()) {
        const FxChainSnapshot* before = exchange_.current();
        const FxChainSnapshot* replaced = nullptr;
        const FxChainSnapshot* now = exchange_.acquire_keeping_replaced(replaced);
        if (now != before) {
            begin_change(before, now);
            held_ = replaced;
        }
    }

    const float bypass_target = bypass_.load(std::memory_order_relaxed) ? 1.0f : 0.0f;
    if (run_count_ == 0 && !crossfading_) { // empty: nothing to do
        bypass_ramp_.jump(bypass_target);
        settle_next_ = false;
        restarts_seen_ = restart_requests_.load(std::memory_order_relaxed); // nothing to restart
        post_steps();
        return has_input;
    }

    // Block start: settings and parameters.
    bypass_ramp_.go(bypass_target, fade_frames_);
    // The grid's time to every effect (issue #43), then a scene launch's
    // restart (which may anchor to it).
    const std::uint32_t restarts = restart_requests_.load(std::memory_order_relaxed);
    const bool restart = restarts != restarts_seen_;
    restarts_seen_ = restarts;
    const auto timed = [&](FxUnit& u) noexcept {
        for (auto& e : u.instance) {
            e->set_time(time);
            if (restart) {
                e->restart();
            }
        }
    };
    for (std::size_t i = 0; i < run_count_; ++i) {
        timed(*run_[i]);
    }
    for (std::size_t i = 0; i < old_count_; ++i) {
        if (!contains(run_, run_count_, old_[i])) {
            timed(*old_[i]);
        }
    }
    std::uint32_t tail = 0;
    const FxChainSnapshot* const current = mod != nullptr ? exchange_.current() : nullptr;
    for (std::size_t i = 0; i < run_count_; ++i) {
        FxUnit& u = *run_[i];
        // Modulation (issue #115): the sums of this unit's slot, unless it
        // is fading out of the chain.
        const float* sums = nullptr;
        if (current != nullptr && !u.leaving) {
            for (std::size_t s = 0; s < fx_slot_count; ++s) {
                if (current->slots[s].get() == &u) {
                    sums = mod + s * track_fx_mod_params;
                    break;
                }
            }
        }
        float target = wet_target(u); // the Mix while ON (0 when OFF)
        if (sums != nullptr && sums[track_fx_mix_param] != 0.0f && u.on.load(std::memory_order_relaxed)) {
            target = std::clamp(target + sums[track_fx_mix_param], 0.0f, 1.0f); // Mix: linear 0..1
        }
        if (target > 0.0f && !u.running) {
            start_running(u); // turned on: from silence, fading in
        }
        u.wet.go(target, fade_frames_);
        u.dry_match.go(match_target(u, target), fade_frames_);
        if (!u.running) {
            continue;
        }
        EffectParams p;
        for (std::size_t k = 0; k < effect_param_count; ++k) {
            p.values[k] = u.params[k].load(std::memory_order_relaxed);
            if (sums != nullptr && sums[k] != 0.0f) {
                if (const ModParamSpec* spec = effect_mod_spec(u.type, k)) {
                    p.values[k] = mod_from_unit(*spec, std::clamp(mod_to_unit(*spec, p.values[k]) + sums[k], 0.0f, 1.0f));
                }
            }
        }
        u.instance[u.live]->set_params(p);
        if (crossfading_ && u.spare_in_new) {
            u.instance[1 - u.live]->set_params(p);
        }
        tail = std::max(tail, u.instance[u.live]->tail_frames());
    }
    for (std::size_t i = 0; i < old_count_; ++i) {
        if (old_[i]->running) {
            tail = std::max(tail, old_[i]->instance[old_[i]->live]->tail_frames());
        }
    }

    const bool awake = has_input || tail == Effect::endless_tail || quiet_ < tail;
    if (settle_next_ || !awake) {
        settle(); // nothing to hear: changes apply at once
        settle_next_ = false;
    }
    if (!awake) {
        quiet_ = std::min(quiet_ + frames, asleep);
        // GATEs go on following their keys (issue #335), CHOPs the grid (issue
        // #337). Their output is the silent input's: silence; KEY DRY is that
        // input too (no dry_left_).
        keys_ = keys;
        for (std::size_t i = 0; i < run_count_; ++i) {
            if (sleepless(*run_[i])) {
                Effect& e = *run_[i]->instance[run_[i]->live];
                give_key(e, run_[i]->type);
                e.process(left, right, frames);
            }
        }
        keys_ = nullptr;
        post_steps();
        if (held_ != nullptr && exchange_.retire(held_)) {
            held_ = nullptr;
        }
        return false;
    }
    quiet_ = has_input ? 0 : std::min(quiet_ + frames, asleep);

    keys_ = keys; // for run_unit, this call only (issue #256)
    sources_ = sources;
    if (wants_dry()) { // issue #335
        float* const l = scratch.get(key_dry_left);
        float* const r = scratch.get(key_dry_right);
        std::copy_n(left, frames, l);
        std::copy_n(right, frames, r);
        dry_left_ = l;
        dry_right_ = r;
    }
    if (bypass_ramp_.settled() && bypass_ramp_.target == 0.0f) {
        run_chain(left, right, frames, scratch, true);
    } else {
        // BYPASS: the effects keep running; the output fades to the input.
        float* il = scratch.get(bypass_left);
        float* ir = scratch.get(bypass_right);
        std::copy_n(left, frames, il);
        std::copy_n(right, frames, ir);
        run_chain(left, right, frames, scratch, !bypass_ramp_.settled()); // fully bypassed: not metered
        if (bypass_ramp_.settled()) { // fully bypassed: the input exactly
            std::copy_n(il, frames, left);
            std::copy_n(ir, frames, right);
        } else {
            blend(left, il, bypass_ramp_, frames);
            blend(right, ir, bypass_ramp_, frames);
        }
    }
    keys_ = nullptr;
    dry_left_ = nullptr;
    dry_right_ = nullptr;
    sources_ = nullptr;
    end_block(frames);
    post_steps();
    if (held_ != nullptr && !changing() && exchange_.retire(held_)) {
        held_ = nullptr;
    }
    return true;
}

} // namespace pun::engine
