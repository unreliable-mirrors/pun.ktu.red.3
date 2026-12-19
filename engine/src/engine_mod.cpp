// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// MODULATION (issue #108, ADR 0064, 0135, 0136; see engine.hpp,
// mod_params.hpp and mod_matrix.hpp): the Engine's side of the modulation
// matrix.
//
// The control thread changes its own copy of the bank (mod_bank_; a
// refusal is known at once), then pushes the request on mod_requests_ and a
// modulation command carrying its serial; when the command is due, the
// audio thread pops requests up to that serial and applies it to the
// matrix's bank (the same rules, so the two stay alike). prepare() copies
// the control thread's bank to the matrix and drops the requests waiting.
//
// Targets hook in by their dense index (ModParamIndex): a processor asks
// mod_.offsets(index) for this block's per-sub-block sums (nullptr: not
// modulated) and adds them to its base in 0..1. The channel (Level, Pan)
// does it here, in mix_track_modulated; the track compressor and the
// master (issue #116, ADR 0144) in run_per_sub_block
// below. No allocation, locks, I/O or waiting on the audio thread (ADR
// 0003).

#include <pun/engine/engine.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>

namespace pun::engine {

namespace {

// The effective value of one parameter in sub-block k: the base as it is
// when nothing is added (bit-identical), else clamp(base + sum) in 0..1,
// mapped back to units.
[[nodiscard]] float effective(const float* offsets, std::uint32_t k, float base_unit, float base,
                              const ModParamSpec& spec) noexcept
{
    if (offsets == nullptr || offsets[k] == 0.0f) {
        return base;
    }
    return mod_from_unit(spec, std::clamp(base_unit + offsets[k], 0.0f, 1.0f));
}

// Issue #116: the registry's indices are the processors' own.
static_assert(comp_mod_params == comp_param_count);
// Issue #302: Rate MOD's sources are the matrix's modulators and sub-blocks.
static_assert(rate_source_count == modulator_count && rate_source_span == mod_sub_block);
static_assert(static_cast<std::size_t>(LimitParam::ceiling) == 0 && static_cast<std::size_t>(LimitParam::release) == 1 &&
              limit_param_count <= master_mod_params);

// Issue #116: run `f(offset, n, sums)` once per sub-block with the sums of
// the N parameters from dense index `first` (0 where not modulated), when
// one of them is not 0 somewhere in the block; false (nothing run)
// otherwise, and the caller runs the block as one.
template <std::size_t N, class F>
bool run_per_sub_block(const ModMatrix& mod, std::size_t first, std::uint32_t frames, F&& f) noexcept
{
    if (!mod.any_target()) {
        return false;
    }
    const float* off[N];
    bool any = false;
    for (std::size_t i = 0; i < N; ++i) {
        off[i] = mod.offsets(first + i);
        any = any || off[i] != nullptr;
    }
    if (!any) {
        return false;
    }
    const std::uint32_t subs = mod.sub_blocks();
    bool moves = false;
    for (std::size_t i = 0; i < N && !moves; ++i) {
        if (off[i] != nullptr) {
            for (std::uint32_t k = 0; k < subs; ++k) {
                if (off[i][k] != 0.0f) {
                    moves = true;
                    break;
                }
            }
        }
    }
    if (!moves) {
        return false;
    }
    for (std::uint32_t k = 0; k < subs; ++k) {
        const std::uint32_t offset = k * mod_sub_block;
        const std::uint32_t n = std::min(mod_sub_block, frames - offset);
        float sums[N];
        for (std::size_t i = 0; i < N; ++i) {
            sums[i] = off[i] != nullptr ? off[i][k] : 0.0f;
        }
        f(offset, n, sums);
    }
    return true;
}

} // namespace

bool Engine::comp_modulated(TrackCompressor& comp, std::size_t first, float* left, float* right, std::uint32_t frames,
                            bool has_input) noexcept
{
    return run_per_sub_block<comp_mod_params>(
        mod_, first, frames, [&](std::uint32_t offset, std::uint32_t n, const float* sums) noexcept {
            comp.process(left + offset, right + offset, n, has_input, sums);
        });
}


bool Engine::limiter_modulated(float* left, float* right, std::uint32_t frames) noexcept
{
    return run_per_sub_block<limit_param_count>(
        mod_, mod_.index().master(master_limit_slot, 0), frames,
        [&](std::uint32_t offset, std::uint32_t n, const float* sums) noexcept {
            limiter_.process(left + offset, right + offset, n, sums);
        });
}

bool Engine::master_fader_modulated(float* left, float* right, std::uint32_t frames) noexcept
{
    const float level_db = master_fader_.level_db();
    const float pan = master_fader_.pan();
    const ModParamSpec spec = master_level_mod_spec(mod_.bank().old_master_range(), level_db); // ADR 0381
    return run_per_sub_block<1>(mod_, mod_.index().master(master_level_slot, 0), frames,
                                [&](std::uint32_t offset, std::uint32_t n, const float* sums) noexcept {
                                    const float db = mod_effective(spec, level_db, sums[0]);
                                    master_fader_.begin_block(std::min(db, 0.0f), pan); // the cut (ADR 0376)
                                    master_fader_.apply(left + offset, right + offset, n);
                                });
}

// ADR 0376: the master level's boost, before the LIMIT, from the same sums
// as the fader's cut (reading them doesn't move the matrix).
bool Engine::master_boost_modulated(float* left, float* right, std::uint32_t frames) noexcept
{
    const float level_db = master_fader_.level_db();
    const ModParamSpec spec = master_level_mod_spec(mod_.bank().old_master_range(), level_db); // ADR 0381
    return run_per_sub_block<1>(mod_, mod_.index().master(master_level_slot, 0), frames,
                                [&](std::uint32_t offset, std::uint32_t n, const float* sums) noexcept {
                                    apply_master_boost(left + offset, right + offset, n,
                                                       mod_effective(spec, level_db, sums[0]));
                                });
}

void Engine::apply_master_boost(float* left, float* right, std::uint32_t frames, float db) noexcept
{
    GainRamp& g = master_boost_;
    g.start(level_gain(std::max(db, 0.0f)), master_ramp_);
    std::uint32_t i = 0;
    for (; i < frames && g.left > 0; ++i) {
        // From the target back, as TrackChannel's ramp: it lands exactly.
        --g.left;
        g.gain = g.target - g.step * static_cast<float>(g.left);
        left[i] *= g.gain;
        right[i] *= g.gain;
    }
    if (g.gain != 1.0f) { // settled: 0 dB leaves MAIN bit-identical
        const float k = g.gain;
        for (; i < frames; ++i) {
            left[i] *= k;
            right[i] *= k;
        }
    }
}

ModResult Engine::push_mod(const ModRequest& request) noexcept
{
    // Both pushes succeed or neither is made (one producer: free space only
    // grows until it pushes).
    if (!mod_requests_.can_push() || !commands_.can_push()) {
        return ModResult::queue_full;
    }
    const std::uint64_t changes = mod_bank_.changes();
    const ModResult result = mod_bank_.apply(request, mod_.index());
    if (result != ModResult::ok) {
        return result;
    }
    if (mod_bank_.changes() != changes) {
        bump_set_revision(set_change_modulators); // issue #139: the same value again doesn't
    }
    ModRequest r = request;
    r.serial = ++mod_serial_;
    (void)mod_requests_.try_push(r);
    (void)commands_.try_push(Command::make_modulation(r.serial));
    return ModResult::ok;
}

ModResult Engine::set_modulator(std::size_t modulator, const ModulatorSettings& settings) noexcept
{
    if (modulator >= modulator_count) {
        return ModResult::invalid;
    }
    ModRequest r;
    r.op = ModOp::set_modulator;
    r.modulator = static_cast<std::uint8_t>(modulator);
    r.settings = settings;
    const ModResult result = push_mod(r);
    if (result == ModResult::ok && settings.type != ModType::scene) {
        (void)clear_mod_scene_values(modulator); // issue #258: its per-scene values go with the type
    }
    return result;
}

ModResult Engine::set_modulator_setting(std::size_t modulator, std::size_t setting, float value) noexcept
{
    if (modulator >= modulator_count || setting >= mod_setting_count) {
        return ModResult::invalid;
    }
    ModRequest r;
    r.op = ModOp::set_setting;
    r.modulator = static_cast<std::uint8_t>(modulator);
    r.setting = static_cast<std::uint8_t>(setting);
    r.value = value;
    return push_mod(r);
}

ModResult Engine::assign_modulation(const ModAssignment& assignment) noexcept
{
    if (assignment.modulator >= modulator_count) {
        return ModResult::invalid;
    }
    ModRequest r;
    r.op = ModOp::assign;
    r.modulator = assignment.modulator;
    r.assignment = assignment;
    return push_mod(r);
}

ModResult Engine::remove_modulation(std::size_t modulator, const ModAddress& target, bool follow_selected) noexcept
{
    if (modulator >= modulator_count) {
        return ModResult::invalid;
    }
    ModRequest r;
    r.op = ModOp::remove;
    r.modulator = static_cast<std::uint8_t>(modulator);
    r.assignment.modulator = r.modulator;
    r.assignment.target = target;
    r.assignment.follow_selected = follow_selected;
    return push_mod(r);
}

ModResult Engine::clear_modulator(std::size_t modulator) noexcept
{
    if (modulator >= modulator_count) {
        return ModResult::invalid;
    }
    ModRequest r;
    r.op = ModOp::clear;
    r.modulator = static_cast<std::uint8_t>(modulator);
    const ModResult result = push_mod(r);
    if (result == ModResult::ok) {
        (void)clear_mod_scene_values(modulator); // issue #258
    }
    return result;
}

void Engine::prepare_modulation(double sample_rate, std::uint32_t max_block_size)
{
    ModRequest r;
    while (mod_requests_.try_pop(r)) {
    }
    mod_synced_serial_ = mod_serial_;
    // Issue #119: the readouts from the first block on.
    mod_readout_interval_ = std::max<std::uint32_t>(
        1u, static_cast<std::uint32_t>(std::lround(sample_rate * mod_readout_interval_ms / 1000.0)));
    mod_readout_due_ = 0;
    for (ModTargetBase& b : mod_target_base_) {
        b.known = false;
    }
    mod_scene_ = no_scene; // issue #258: no current scene at the start (the matrix's too)
    mod_scene_now_.store(no_scene, std::memory_order_relaxed);
    mod_.prepare(sample_rate, max_block_size, mod_bank_);
    // Issue #114: every track's sub-block frames, up front (the pool's zones
    // were reset by its prepare()).
    sound_mod_stride_ = (static_cast<std::size_t>(max_block_size) + mod_sub_block - 1) / mod_sub_block;
    sound_mod_frames_.assign(track_count_ * sound_mod_stride_, ZoneModFrame{});
    sound_mod_.assign(track_count_, SoundModTrack{});
    sound_mod_any_ = false;
    midi_mod_sub_.assign(track_count_, -1); // issue #115 (the chains' own state: MidiFxChain::prepare)
    midi_mod_any_ = false;
    for (std::size_t m = 0; m < modulator_count; ++m) {
        mod_outputs_[m].store(mod_.output(m), std::memory_order_relaxed);
        mod_steps_[m].store(mod_.step_index(m), std::memory_order_relaxed);
    }
}

void Engine::mod_command(std::uint32_t serial) noexcept
{
    if (serial <= mod_synced_serial_) {
        return; // already in the bank prepare() copied
    }
    ModRequest r;
    while (mod_requests_.try_pop(r)) {
        if (r.serial == serial) {
            mod_.apply(r);
            return;
        }
    }
}

void Engine::mod_end_block(std::uint32_t frames) noexcept
{
    // Issue #119: the readouts, before the block's target slots go.
    if (mod_readout_due_ <= frames) {
        mod_publish_readout(frames);
        mod_readout_due_ = mod_readout_interval_;
    } else {
        mod_readout_due_ -= frames;
    }
    mod_.end_block();
    for (std::size_t m = 0; m < modulator_count; ++m) {
        mod_outputs_[m].store(mod_.output(m), std::memory_order_relaxed);
        mod_steps_[m].store(mod_.step_index(m), std::memory_order_relaxed);
    }
    mod_scene_now_.store(mod_scene_, std::memory_order_relaxed);
}

// ---- SCENE modulators (issue #258, ADR 0303) ------------------------------------

void Engine::publish_mod_scene_values()
{
    auto table = std::make_unique<ModSceneTable>();
    table->values = mod_scene_values_;
    mod_scene_exchange_.publish(std::move(table));
}

bool Engine::clear_mod_scene_values(std::size_t m) noexcept
{
    if (m >= modulator_count || mod_scene_values_[m].empty()) {
        return false;
    }
    mod_scene_values_[m].clear();
    try {
        publish_mod_scene_values();
    } catch (...) {
        // Out of memory: the audio thread keeps the values it has until the next publish.
    }
    bump_set_revision(set_change_modulators);
    return true;
}

ModResult Engine::set_modulator_scene_value(std::size_t modulator, SceneId scene, float value)
{
    if (modulator >= modulator_count || mod_bank_.modulator(modulator).type != ModType::scene || value != value ||
        scene == no_scene || scene_store_.get(scene) == nullptr) {
        return ModResult::invalid;
    }
    value = std::clamp(value, 0.0f, 1.0f);
    std::vector<ModSceneValue>& list = mod_scene_values_[modulator];
    const auto it = std::lower_bound(list.begin(), list.end(), scene,
                                     [](const ModSceneValue& v, SceneId id) { return v.scene < id; });
    if (it != list.end() && it->scene == scene) {
        if (it->value == value) {
            return ModResult::ok; // the same value again: nothing to publish
        }
        it->value = value;
    } else {
        list.insert(it, ModSceneValue{scene, value});
    }
    publish_mod_scene_values();
    bump_set_revision(set_change_modulators);
    return ModResult::ok;
}

ModResult Engine::unset_modulator_scene_value(std::size_t modulator, SceneId scene)
{
    if (modulator >= modulator_count || mod_bank_.modulator(modulator).type != ModType::scene ||
        scene == no_scene || scene_store_.get(scene) == nullptr) {
        return ModResult::invalid;
    }
    std::vector<ModSceneValue>& list = mod_scene_values_[modulator];
    const auto it = std::lower_bound(list.begin(), list.end(), scene,
                                     [](const ModSceneValue& v, SceneId id) { return v.scene < id; });
    if (it == list.end() || it->scene != scene) {
        return ModResult::not_found;
    }
    list.erase(it);
    publish_mod_scene_values();
    bump_set_revision(set_change_modulators);
    return ModResult::ok;
}

std::optional<float> Engine::modulator_scene_value(std::size_t modulator, SceneId scene) const
{
    if (modulator >= modulator_count) {
        return std::nullopt;
    }
    const std::vector<ModSceneValue>& list = mod_scene_values_[modulator];
    const auto it = std::lower_bound(list.begin(), list.end(), scene,
                                     [](const ModSceneValue& v, SceneId id) { return v.scene < id; });
    if (it == list.end() || it->scene != scene) {
        return std::nullopt;
    }
    return it->value;
}

std::span<const ModSceneValue> Engine::modulator_scene_values(std::size_t modulator) const noexcept
{
    if (modulator >= modulator_count) {
        return {};
    }
    return mod_scene_values_[modulator];
}

void Engine::set_mod_scene(SceneId scene, std::int64_t now) noexcept
{
    if (scene == mod_scene_) {
        return;
    }
    mod_scene_ = scene;
    mod_.scene_change(scene, block_frame(now));
}

bool Engine::mod_base(const ModAddress& a, float& unit, std::uint8_t& kind) const noexcept
{
    // Issue #119: each processor's own base, read where it reads it (ADR
    // 0136, 0142-0145), in the spec it is modulated by.
    unit = 0.0f;
    kind = 0;
    const std::size_t t = a.track;
    const ModParamSpec* spec = nullptr;
    ModParamSpec master_spec = master_level_spec;
    float value = 0.0f;
    switch (a.domain) {
    case ModDomain::channel:
        if (t >= track_count_) {
            return false;
        }
        switch (static_cast<ChannelParam>(a.param)) {
        case ChannelParam::level: unit = channels_[t].level_unit(); return true;
        case ChannelParam::pan: unit = channels_[t].pan_unit(); return true;
        }
        return false;
    case ModDomain::sound: {
        const ProjectSnapshot* snapshot = t < instruments_.size() ? instruments_[t]->snapshot : nullptr;
        if (snapshot == nullptr || a.param >= sound_param_count) {
            return false;
        }
        const SamplerZone& zone = snapshot->zone;
        const auto p = static_cast<SoundParam>(a.param);
        switch (p) {
        case SoundParam::cutoff:
            if (zone.filter.key) { // issue #440: KEY's offset, in its own spec
                unit = mod_to_unit(sound_cutoff_key_spec, static_cast<float>(zone.filter.key_offset));
                kind = sound_cutoff_key_kind;
                return true;
            }
            value = static_cast<float>(zone.filter.cutoff_hz);
            break;
        case SoundParam::resonance: value = zone.filter.resonance; break;
        case SoundParam::filter_env: value = static_cast<float>(zone.filter.env_octaves); break;
        case SoundParam::attack: value = static_cast<float>(zone.amp.attack_seconds); break;
        case SoundParam::decay: value = static_cast<float>(zone.amp.decay_seconds); break;
        case SoundParam::sustain: value = zone.amp.sustain_level; break;
        case SoundParam::release: value = static_cast<float>(zone.amp.release_seconds); break;
        case SoundParam::filter_attack: value = static_cast<float>(zone.filter.envelope.attack_seconds); break;
        case SoundParam::filter_decay: value = static_cast<float>(zone.filter.envelope.decay_seconds); break;
        case SoundParam::filter_sustain: value = zone.filter.envelope.sustain_level; break;
        case SoundParam::filter_release: value = static_cast<float>(zone.filter.envelope.release_seconds); break;
        case SoundParam::filter_vel: value = zone.filter.env_velocity; break;
        case SoundParam::balance: value = zone.balance; break;
        case SoundParam::b_offset:
            value = static_cast<float>(
                std::clamp(zone.b_offset_semitones, -SamplerZone::max_b_offset, SamplerZone::max_b_offset));
            break;
        case SoundParam::a_oct: value = static_cast<float>(zone.osc.oct); break;
        case SoundParam::a_cents: value = static_cast<float>(zone.osc.cents); break;
        case SoundParam::b_oct: value = static_cast<float>(zone.b.osc.oct); break;
        case SoundParam::b_cents: value = static_cast<float>(zone.b.osc.cents); break;
        case SoundParam::fm_ratio: value = static_cast<float>(zone.fm.ratio); break; // issue #170
        case SoundParam::fm_fine: value = static_cast<float>(zone.fm.fine_cents); break;
        case SoundParam::fm_amount: value = static_cast<float>(zone.fm.amount); break;
        case SoundParam::fm_feedback: value = static_cast<float>(zone.fm.feedback); break;
        case SoundParam::fm_attack: value = static_cast<float>(zone.fm.envelope.attack_seconds); break;
        case SoundParam::fm_decay: value = static_cast<float>(zone.fm.envelope.decay_seconds); break;
        case SoundParam::fm_sustain: value = zone.fm.envelope.sustain_level; break;
        case SoundParam::fm_release: value = static_cast<float>(zone.fm.envelope.release_seconds); break;
        case SoundParam::fm_vel: value = zone.fm.env_velocity; break;
        case SoundParam::vari: value = sound_mod_[t].vari; break; // issue #296: the track's
        case SoundParam::pitch_env: value = static_cast<float>(zone.pitch_env.semitones); break; // issue #333
        case SoundParam::pitch_decay: value = static_cast<float>(zone.pitch_env.decay_seconds); break;
        // Issue #423 (ADR 0434): a SPEECH sound's alone; on any other sound
        // they are not a parameter (the assignment stays and does nothing).
        case SoundParam::speech_words: {
            const SpeechSound* s = speech_of(zone, SoundSlot::a);
            s = s != nullptr ? s : speech_of(zone, SoundSlot::b);
            if (s == nullptr) {
                return false;
            }
            value = speech_words_unit(static_cast<int>(s->settings().words));
            break;
        }
        case SoundParam::speech_direction:
            if (speech_of(zone, SoundSlot::a) == nullptr && speech_of(zone, SoundSlot::b) == nullptr) {
                return false;
            }
            // Issue #442: the SPEECH sound's own (A's if both are); the
            // modulation moves each sound's from its own at a note on.
            value = speech_direction_unit(
                direction_of(zone, speech_of(zone, SoundSlot::a) != nullptr ? SoundSlot::a : SoundSlot::b) ==
                PlayDirection::reverse);
            break;
        }
        spec = &sound_param_spec(p);
        break;
    }
    case ModDomain::track_fx: {
        if (t >= track_count_) {
            return false;
        }
        EffectType type = EffectType::none;
        const bool there = fx_[t]->mod_base(a.slot, a.param, type, value);
        kind = static_cast<std::uint8_t>(type);
        if (!there) {
            return false;
        }
        spec = pun::engine::mod_target_spec(a, kind);
        break;
    }
    case ModDomain::midi_fx: {
        if (t >= track_count_) {
            return false;
        }
        MidiFxType type = MidiFxType::none;
        const bool there = midi_fx_[t]->mod_base(a.slot, a.param, type, value);
        kind = static_cast<std::uint8_t>(type);
        if (!there) {
            return false;
        }
        spec = pun::engine::mod_target_spec(a, kind);
        break;
    }
    case ModDomain::track_comp:
        if (t >= track_count_) {
            return false;
        }
        spec = comp_mod_spec(a.param);
        if (spec != nullptr) {
            value = comps_[t].param(static_cast<CompParam>(a.param));
        }
        break;
    case ModDomain::master:
        if (a.slot == master_comp_slot) {
            spec = comp_mod_spec(a.param);
            if (spec != nullptr) {
                value = master_comp_.param(static_cast<CompParam>(a.param));
            }
        } else if (a.slot == master_limit_slot) {
            spec = limit_mod_spec(a.param);
            if (spec != nullptr) {
                value = limiter_.param(static_cast<LimitParam>(a.param));
            }
        } else if (a.slot == master_level_slot && a.param == 0) {
            value = master_fader_.level_db();
            master_spec = master_level_mod_spec(mod_.bank().old_master_range(), value); // ADR 0381
            kind = master_level_mod_kind(mod_.bank().old_master_range(), value);
            spec = &master_spec;
        }
        break;
    case ModDomain::modulator: {
        if (a.slot >= modulator_count || a.param >= mod_setting_count) {
            return false;
        }
        const ModulatorSettings& s = mod_.bank().modulator(a.slot);
        kind = static_cast<std::uint8_t>(s.type);
        spec = modulator_setting_mod_spec(s.type, a.param);
        value = s.values[a.param];
        break;
    }
    }
    if (spec == nullptr) {
        return false;
    }
    unit = mod_to_unit(*spec, value);
    return true;
}

void Engine::mod_publish_readout(std::uint32_t frames) noexcept
{
    ModReadout& r = mod_readout_.back();
    r.serial = ++mod_readout_serial_;
    r.sample_time = sample_time_ + frames;
    r.block_frames = frames;
    const std::size_t selected = mod_.selected();
    r.selected = static_cast<std::uint32_t>(selected);
    r.scene = mod_.scene();
    const ModBank& bank = mod_.bank();
    for (std::size_t m = 0; m < modulator_count; ++m) {
        ModulatorReadout& o = r.modulators[m];
        const ModulatorSettings& s = bank.modulator(m);
        o.type = s.type;
        o.on = s.on;
        o.sounding = mod_.sounding(m);
        o.output = mod_.output(m);
        o.step = mod_.step_index(m);
        o.length = mod_.length_index(m);
    }
    const std::span<const ModAssignment> list = bank.assignments();
    const std::uint32_t last = mod_.evaluated(); // the sums of sub-block last - 1
    for (std::size_t i = 0; i < list.size(); ++i) {
        const ModAssignment& a = list[i];
        ModAssignmentReadout& e = r.assignments[i];
        e.target = a.target;
        e.resolved = a.target;
        if (a.follow_selected && mod_domain_layout(a.target.domain).per_track) {
            e.resolved.track = static_cast<std::uint8_t>(selected);
        }
        e.modulator = a.modulator;
        e.follow_selected = a.follow_selected;
        e.from = a.from;
        e.to = a.to;
        const float out = mod_.output(a.modulator);
        e.contribution = mod_.sounding(a.modulator) ? mod_contribution(a.from, a.to, out) : 0.0f;
        e.kind = 0;
        e.active = false;
        e.base = e.lo = e.hi = e.value = 0.0f;
        e.lo_clipped = e.hi_clipped = false;
        const int slot = mod_.assignment_slot(i);
        if (slot < 0) {
            continue;
        }
        ModTargetBase& tb = mod_target_base_[static_cast<std::size_t>(slot)];
        if (!tb.known) { // once per target
            tb.known = true;
            tb.active = mod_base(e.resolved, tb.base, tb.kind);
        }
        e.kind = tb.kind;
        if (!tb.active) {
            continue;
        }
        e.active = true;
        const float base = tb.base;
        e.base = base;
        const float sum = last > 0 ? mod_.slot_sums(slot)[last - 1] : 0.0f;
        e.value = sum == 0.0f ? base : std::clamp(base + sum, 0.0f, 1.0f);
        const float lo = base + std::min(a.from, a.to);
        const float hi = base + std::max(a.from, a.to);
        e.lo = std::clamp(lo, 0.0f, 1.0f);
        e.hi = std::clamp(hi, 0.0f, 1.0f);
        e.lo_clipped = lo < 0.0f;
        e.hi_clipped = hi > 1.0f;
    }
    for (std::size_t i = 0; i < list.size(); ++i) {
        const int slot = mod_.assignment_slot(i);
        if (slot >= 0) {
            mod_target_base_[static_cast<std::size_t>(slot)].known = false;
        }
    }
    r.count = static_cast<std::uint32_t>(list.size());
    mod_readout_.publish();
}

std::uint8_t Engine::mod_target_kind(const ModAddress& a) const
{
    switch (a.domain) {
    case ModDomain::track_fx:
        return a.track < track_count_ && a.slot < fx_slot_count
                   ? static_cast<std::uint8_t>(fx_[a.track]->status().slots[a.slot].type)
                   : std::uint8_t{0};
    case ModDomain::midi_fx:
        return a.track < track_count_ && a.slot < midi_fx_slot_count
                   ? static_cast<std::uint8_t>(midi_fx_[a.track]->status().slots[a.slot].type)
                   : std::uint8_t{0};
    case ModDomain::modulator:
        return a.slot < modulator_count ? static_cast<std::uint8_t>(mod_bank_.modulator(a.slot).type) : std::uint8_t{0};
    case ModDomain::master:
        return is_master_level(a) ? master_level_mod_kind(mod_bank_.old_master_range(), master_fader_.level_db())
                                  : std::uint8_t{0}; // ADR 0381
    default: return 0;
    }
}

const ModParamSpec* Engine::mod_target_spec(const ModAddress& address) const
{
    if (mod_domain_layout(address.domain).per_track && address.track >= track_count_) {
        return nullptr;
    }
    return pun::engine::mod_target_spec(address, mod_target_kind(address));
}

float Engine::mod_display_value(const ModAddress& address, float unit) const
{
    const ModParamSpec* spec = mod_target_spec(address);
    return spec != nullptr ? mod_from_unit(*spec, unit) : std::numeric_limits<float>::quiet_NaN();
}

void Engine::sound_mod_begin_block() noexcept
{
    if (!sound_mod_any_) {
        return;
    }
    for (SoundModTrack& st : sound_mod_) {
        st.done = 0;
    }
}

void Engine::sound_mod_update() noexcept
{
    if (!sound_mod_any_ && !mod_.any_target()) {
        return; // no cost without modulation
    }
    const ModParamIndex& index = mod_.index();
    const std::uint32_t upto = std::min<std::uint32_t>(mod_.evaluated(), static_cast<std::uint32_t>(sound_mod_stride_));
    bool any = false;
    for (std::size_t t = 0; t < track_count_; ++t) {
        SoundModTrack& st = sound_mod_[t];
        const ProjectSnapshot* snapshot = t < instruments_.size() ? instruments_[t]->snapshot : nullptr;
        const float* off[sound_param_count] = {};
        bool modulated = false;
        if (snapshot != nullptr && mod_.any_target()) {
            for (std::size_t p = 0; p < sound_param_count; ++p) {
                off[p] = mod_.offsets(index.sound(t, static_cast<SoundParam>(p)));
                modulated = modulated || off[p] != nullptr;
            }
        }
        if (!modulated) {
            if (st.on) { // back to the zone's own values
                pool_.set_modulation(t, nullptr, 0, 0, 0, false);
                st.on = false;
            }
            st.base_of = nullptr;
            continue;
        }
        any = true;
        const SamplerZone& zone = snapshot->zone;
        if (!st.on) {
            st.on = true;
            st.done = 0;
        }
        // The zone's own values, once per snapshot (issue #119: not every
        // block). A snapshot is replaced, never changed, and the one held
        // here is compared at every block while the track is modulated, so a
        // new one at an old one's address is always seen as new.
        if (st.base_of != snapshot) {
            st.base_of = snapshot;
            st.unit[static_cast<std::size_t>(SoundParam::cutoff)] =
                zone.filter.key ? mod_to_unit(sound_cutoff_key_spec, static_cast<float>(zone.filter.key_offset)) // issue #440
                                : mod_to_unit(sound_cutoff_spec, static_cast<float>(zone.filter.cutoff_hz));
            st.unit[static_cast<std::size_t>(SoundParam::resonance)] = mod_to_unit(sound_resonance_spec, zone.filter.resonance);
            st.unit[static_cast<std::size_t>(SoundParam::filter_env)] =
                mod_to_unit(sound_filter_env_spec, static_cast<float>(zone.filter.env_octaves));
            st.unit[static_cast<std::size_t>(SoundParam::attack)] =
                mod_to_unit(sound_time_spec, static_cast<float>(zone.amp.attack_seconds));
            st.unit[static_cast<std::size_t>(SoundParam::decay)] =
                mod_to_unit(sound_time_spec, static_cast<float>(zone.amp.decay_seconds));
            st.unit[static_cast<std::size_t>(SoundParam::sustain)] = mod_to_unit(sound_sustain_spec, zone.amp.sustain_level);
            st.unit[static_cast<std::size_t>(SoundParam::release)] =
                mod_to_unit(sound_time_spec, static_cast<float>(zone.amp.release_seconds));
            const AmpEnvelopeSettings& fenv = zone.filter.envelope; // ADR 0174
            st.unit[static_cast<std::size_t>(SoundParam::filter_attack)] =
                mod_to_unit(sound_time_spec, static_cast<float>(fenv.attack_seconds));
            st.unit[static_cast<std::size_t>(SoundParam::filter_decay)] =
                mod_to_unit(sound_time_spec, static_cast<float>(fenv.decay_seconds));
            st.unit[static_cast<std::size_t>(SoundParam::filter_sustain)] =
                mod_to_unit(sound_sustain_spec, fenv.sustain_level);
            st.unit[static_cast<std::size_t>(SoundParam::filter_release)] =
                mod_to_unit(sound_time_spec, static_cast<float>(fenv.release_seconds));
            st.unit[static_cast<std::size_t>(SoundParam::filter_vel)] =
                mod_to_unit(sound_filter_vel_spec, zone.filter.env_velocity);
            st.unit[static_cast<std::size_t>(SoundParam::balance)] = mod_to_unit(sound_balance_spec, zone.balance);
            st.b_offset = std::clamp(zone.b_offset_semitones, -SamplerZone::max_b_offset, SamplerZone::max_b_offset);
            st.unit[static_cast<std::size_t>(SoundParam::b_offset)] =
                mod_to_unit(sound_b_offset_spec, static_cast<float>(st.b_offset));
            st.unit[static_cast<std::size_t>(SoundParam::a_oct)] =
                mod_to_unit(sound_osc_oct_spec, static_cast<float>(zone.osc.oct));
            st.unit[static_cast<std::size_t>(SoundParam::a_cents)] =
                mod_to_unit(sound_osc_cents_spec, static_cast<float>(zone.osc.cents));
            st.unit[static_cast<std::size_t>(SoundParam::b_oct)] =
                mod_to_unit(sound_osc_oct_spec, static_cast<float>(zone.b.osc.oct));
            st.unit[static_cast<std::size_t>(SoundParam::b_cents)] =
                mod_to_unit(sound_osc_cents_spec, static_cast<float>(zone.b.osc.cents));
            const FmSettings& fm = zone.fm; // issue #170
            const auto set_unit = [&st](SoundParam p, const ModParamSpec& spec, double v) {
                st.unit[static_cast<std::size_t>(p)] = mod_to_unit(spec, static_cast<float>(v));
            };
            set_unit(SoundParam::fm_ratio, sound_fm_ratio_spec, fm.ratio);
            set_unit(SoundParam::fm_fine, sound_fm_fine_spec, fm.fine_cents);
            set_unit(SoundParam::fm_amount, sound_fm_amount_spec, fm.amount);
            set_unit(SoundParam::fm_feedback, sound_fm_feedback_spec, fm.feedback);
            set_unit(SoundParam::fm_attack, sound_time_spec, fm.envelope.attack_seconds);
            set_unit(SoundParam::fm_decay, sound_time_spec, fm.envelope.decay_seconds);
            set_unit(SoundParam::fm_sustain, sound_sustain_spec, fm.envelope.sustain_level);
            set_unit(SoundParam::fm_release, sound_time_spec, fm.envelope.release_seconds);
            set_unit(SoundParam::fm_vel, sound_filter_vel_spec, fm.env_velocity);
            set_unit(SoundParam::pitch_env, sound_pitch_env_spec, zone.pitch_env.semitones); // issue #333
            set_unit(SoundParam::pitch_decay, sound_pitch_decay_spec, zone.pitch_env.decay_seconds);
            st.pitch_env = pitch_env_targets(zone.pitch_env, sample_rate_);
            st.envelope = AmpEnvelope::times(zone.amp, sample_rate_);
            st.filter = VoiceFilter::targets(zone.filter, sample_rate_);
            st.balance = balance_gains(zone);
            st.fm = fm_targets(zone.fm, sample_rate_);
        }
        if (st.done == 0) { // VARI (issue #296) is the track's, not the snapshot's: once per block
            st.unit[static_cast<std::size_t>(SoundParam::vari)] = mod_to_unit(sound_vari_spec, st.vari);
            st.vari_octaves = std::log2(static_cast<double>(st.vari));
        }
        ZoneModFrame* frames = sound_mod_frames_.data() + t * sound_mod_stride_;
        for (std::uint32_t k = st.done; k < upto; ++k) {
            // A parameter's value in sub-block k (units); `moved` when it differs from the zone's.
            bool moved = false;
            const auto value = [&](SoundParam p, double base) noexcept {
                const auto i = static_cast<std::size_t>(p);
                if (off[i] == nullptr || off[i][k] == 0.0f) {
                    return base; // as it is: bit-identical
                }
                moved = true;
                // Issue #440: Cutoff in KEY moves its offset, over the offset's range.
                const ModParamSpec& spec =
                    p == SoundParam::cutoff && zone.filter.key ? sound_cutoff_key_spec : sound_param_spec(p);
                return static_cast<double>(mod_from_unit(spec, std::clamp(st.unit[i] + off[i][k], 0.0f, 1.0f)));
            };
            ZoneModFrame& f = frames[k];
            AmpEnvelopeSettings amp = zone.amp;
            amp.attack_seconds = value(SoundParam::attack, amp.attack_seconds);
            amp.decay_seconds = value(SoundParam::decay, amp.decay_seconds);
            amp.sustain_level = static_cast<float>(value(SoundParam::sustain, amp.sustain_level));
            amp.release_seconds = value(SoundParam::release, amp.release_seconds);
            f.envelope = moved ? AmpEnvelope::times(amp, sample_rate_) : st.envelope;
            moved = false;
            FilterSettings filter = zone.filter;
            filter.resonance = static_cast<float>(value(SoundParam::resonance, filter.resonance));
            filter.env_octaves = value(SoundParam::filter_env, filter.env_octaves);
            filter.envelope.attack_seconds = value(SoundParam::filter_attack, filter.envelope.attack_seconds);
            filter.envelope.decay_seconds = value(SoundParam::filter_decay, filter.envelope.decay_seconds);
            filter.envelope.sustain_level =
                static_cast<float>(value(SoundParam::filter_sustain, filter.envelope.sustain_level));
            filter.envelope.release_seconds = value(SoundParam::filter_release, filter.envelope.release_seconds);
            filter.env_velocity = static_cast<float>(value(SoundParam::filter_vel, filter.env_velocity));
            const bool others = moved;
            if (filter.key) { // issue #440: KEY's offset
                filter.key_offset = value(SoundParam::cutoff, filter.key_offset);
            } else {
                filter.cutoff_hz = value(SoundParam::cutoff, filter.cutoff_hz);
            }
            if (others) {
                f.filter = VoiceFilter::targets(filter, sample_rate_);
            } else {
                f.filter = st.filter;
                if (moved && filter.key) { // KEY's offset alone, as targets() works it out
                    f.filter.key_offset = VoiceFilter::key_octaves(filter.key_offset);
                } else if (moved) { // the cutoff alone (issue #119): its pitch, as targets() works it out
                    f.filter.pitch = VoiceFilter::cutoff_pitch(filter.cutoff_hz, f.filter.max_pitch);
                }
            }
            moved = false;
            const double balance = value(SoundParam::balance, zone.balance);
            f.balance = moved ? balance_gains(static_cast<float>(balance), has_sound(zone, SoundSlot::a),
                                              has_sound(zone, SoundSlot::b))
                              : st.balance;
            moved = false;
            const double b_offset = value(SoundParam::b_offset, st.b_offset);
            f.b_offset = moved ? std::clamp(static_cast<int>(std::lround(b_offset)), -SamplerZone::max_b_offset,
                                            SamplerZone::max_b_offset)
                               : st.b_offset;
            // Issue #168: the oscillators' OCT (whole octaves) and cents.
            const OscSettings* oscs[2] = {&zone.osc, &zone.b.osc};
            for (std::size_t l = 0; l < 2; ++l) {
                const double oct = value(l == 0 ? SoundParam::a_oct : SoundParam::b_oct, oscs[l]->oct);
                const double cents = value(l == 0 ? SoundParam::a_cents : SoundParam::b_cents, oscs[l]->cents);
                f.osc_semitones[l] = 12.0 * std::round(oct) + cents / 100.0;
            }
            // Issue #170: the FM, latched as the filter's.
            moved = false;
            FmSettings fm = zone.fm;
            fm.ratio = value(SoundParam::fm_ratio, fm.ratio);
            fm.fine_cents = value(SoundParam::fm_fine, fm.fine_cents);
            fm.amount = value(SoundParam::fm_amount, fm.amount);
            fm.feedback = value(SoundParam::fm_feedback, fm.feedback);
            fm.envelope.attack_seconds = value(SoundParam::fm_attack, fm.envelope.attack_seconds);
            fm.envelope.decay_seconds = value(SoundParam::fm_decay, fm.envelope.decay_seconds);
            fm.envelope.sustain_level = static_cast<float>(value(SoundParam::fm_sustain, fm.envelope.sustain_level));
            fm.envelope.release_seconds = value(SoundParam::fm_release, fm.envelope.release_seconds);
            fm.env_velocity = static_cast<float>(value(SoundParam::fm_vel, fm.env_velocity));
            f.fm = moved ? fm_targets(fm, sample_rate_) : st.fm;
            moved = false; // issue #296
            const double vari = value(SoundParam::vari, st.vari);
            f.vari_octaves = moved ? std::log2(vari) : st.vari_octaves;
            moved = false; // issue #333: the pitch envelope
            PitchEnvSettings pitch_env = zone.pitch_env;
            pitch_env.semitones = value(SoundParam::pitch_env, pitch_env.semitones);
            pitch_env.decay_seconds = value(SoundParam::pitch_decay, pitch_env.decay_seconds);
            f.pitch_env = moved ? pitch_env_targets(pitch_env, sample_rate_) : st.pitch_env;
            // Issue #423: WORDS and DIRECTION, as sums; a note on quantises them.
            const auto sum = [&](SoundParam p) noexcept {
                const float* o = off[static_cast<std::size_t>(p)];
                return o != nullptr ? o[k] : 0.0f;
            };
            f.speech_words = sum(SoundParam::speech_words);
            f.speech_direction = sum(SoundParam::speech_direction);
        }
        st.done = std::max(st.done, upto);
        if (st.done > 0) {
            pool_.set_modulation(t, frames, st.done, sample_time_, mod_sub_block,
                                 off[static_cast<std::size_t>(SoundParam::b_offset)] != nullptr);
        }
    }
    sound_mod_any_ = any;
}

bool Engine::fx_process_modulated(std::size_t t, std::uint32_t frames, const EffectTime& time, bool& alive) noexcept
{
    const ModParamIndex& index = mod_.index();
    const float* off[fx_mod_size];
    bool any = false;
    for (std::size_t i = 0; i < fx_mod_size; ++i) {
        off[i] = mod_.offsets(index.track_fx(t, i / track_fx_mod_params, i % track_fx_mod_params));
        any = any || off[i] != nullptr;
    }
    if (!any) {
        return false;
    }
    // Every sum 0 (an assignment that adds nothing): the block as one, as
    // without modulation (bit-identical).
    const std::uint32_t subs = mod_.sub_blocks();
    bool moves = false;
    for (std::size_t i = 0; i < fx_mod_size && !moves; ++i) {
        if (off[i] != nullptr) {
            for (std::uint32_t k = 0; k < subs; ++k) {
                if (off[i][k] != 0.0f) {
                    moves = true;
                    break;
                }
            }
        }
    }
    if (!moves) {
        return false;
    }
    alive = false;
    const bool has_input = bus_used_[t] != 0;
    for (std::uint32_t k = 0; k < subs; ++k) {
        const std::uint32_t offset = k * mod_sub_block;
        const std::uint32_t n = std::min(mod_sub_block, frames - offset);
        float sums[fx_mod_size];
        for (std::size_t i = 0; i < fx_mod_size; ++i) {
            sums[i] = off[i] != nullptr ? off[i][k] : 0.0f;
        }
        EffectTime piece = time;
        piece.beat_position = time.beat_position + time.beats_per_frame * offset;
        piece.offset = offset; // issue #337
        FxKeys keys = fx_keys_; // issue #256: the keys at this sub-block
        keys.offset = offset;
        const FxRateSources sources{mod_.outputs() + k, mod_.outputs_stride()}; // issue #302: from this sub-block on
        if (fx_[t]->process(bus(t, 0) + offset, bus(t, 1) + offset, n, has_input, fx_scratch_, piece, sums, &keys,
                            &sources)) {
            alive = true;
        }
    }
    return true;
}

void Engine::midi_fx_mod_begin_block() noexcept
{
    if (midi_mod_any_) {
        std::fill(midi_mod_sub_.begin(), midi_mod_sub_.end(), -1);
    }
}

void Engine::midi_fx_mod_update() noexcept
{
    if (!midi_mod_any_ && !mod_.any_target()) {
        return; // no cost without modulation
    }
    const std::uint32_t evaluated = mod_.evaluated();
    if (evaluated == 0) {
        // The block's start: the targets are not resolved yet (ModMatrix
        // resolves them in advance(); end_block() cleared them), so
        // offsets() says nothing about them. Each chain keeps the last
        // sub-block's sums (the block before's), or none (issue #291: a
        // note on a block's first frame, every live note, played the base).
        return;
    }
    const ModParamIndex& index = mod_.index();
    bool any = false;
    for (std::size_t t = 0; t < track_count_; ++t) {
        MidiFxChain& chain = *midi_fx_[t];
        const float* off[midi_fx_mod_size] = {};
        bool modulated = false;
        if (mod_.any_target()) {
            for (std::size_t i = 0; i < midi_fx_mod_size; ++i) {
                off[i] = mod_.offsets(index.midi_fx(t, i / midi_fx_mod_params, i % midi_fx_mod_params));
                modulated = modulated || off[i] != nullptr;
            }
        }
        if (!modulated) {
            chain.modulate(nullptr); // back to the base (nothing when it was not modulated)
            continue;
        }
        any = true;
        const auto k = static_cast<std::int32_t>(evaluated - 1);
        if (midi_mod_sub_[t] == k) {
            continue; // it has this sub-block's
        }
        midi_mod_sub_[t] = k;
        float sums[midi_fx_mod_size];
        for (std::size_t i = 0; i < midi_fx_mod_size; ++i) {
            sums[i] = off[i] != nullptr ? off[i][k] : 0.0f;
        }
        chain.modulate(sums);
    }
    midi_mod_any_ = any;
}

void Engine::arp_velocity_update(std::size_t t, std::uint32_t pos) noexcept
{
    if (!midi_mod_any_ && mod_.bank().assignment_count() == 0) {
        return; // no cost without modulation
    }
    MidiFxChain& chain = *midi_fx_[t];
    for (std::uint32_t mask = chain.arp_slots(); mask != 0; mask &= mask - 1) {
        const auto slot = static_cast<std::size_t>(std::countr_zero(mask));
        chain.set_arp_velocity(slot, mod_.sum_at(midi_fx_address(t, slot, ArpMidiEffect::velocity), pos));
    }
}

bool Engine::mix_track_modulated(std::size_t t, float* left, float* right, std::uint32_t frames, bool to_cue) noexcept
{
    const ModParamIndex& index = mod_.index();
    const float* level = mod_.offsets(index.channel(t, ChannelParam::level));
    const float* pan = mod_.offsets(index.channel(t, ChannelParam::pan));
    if (level == nullptr && pan == nullptr) {
        return false;
    }
    TrackChannel& c = channels_[t];
    const float level_db = c.level_db();
    const float level_unit = c.level_unit();
    const float pan_base = c.pan();
    const float pan_unit = c.pan_unit();
    cue_routes_[t].begin_block(to_cue, cue_rose_);
    const std::uint32_t subs = mod_.sub_blocks();
    for (std::uint32_t k = 0; k < subs; ++k) {
        const std::uint32_t offset = k * mod_sub_block;
        const std::uint32_t n = std::min(mod_sub_block, frames - offset);
        c.begin_block(effective(level, k, level_unit, level_db, channel_level_spec),
                      effective(pan, k, pan_unit, pan_base, channel_pan_spec));
        mix_track(t, left, right, offset, n, frames);
    }
    return true;
}

} // namespace pun::engine
