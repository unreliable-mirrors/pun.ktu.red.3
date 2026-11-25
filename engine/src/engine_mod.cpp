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
// modulated) and adds them to its base in 0..1. The channel (Level, Pan,
// sends A / B) does it here, in mix_track_modulated; the track compressor,
// the returns and the master (issue #116, ADR 0144) in run_per_sub_block
// below. No allocation, locks, I/O or waiting on the audio thread (ADR
// 0003).

#include <pun/engine/engine.hpp>

#include <algorithm>
#include <cmath>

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
static_assert(static_cast<std::size_t>(DelayParam::free_ms) == 3 && static_cast<std::size_t>(DelayParam::feedback) == 4 &&
              static_cast<std::size_t>(DelayParam::hp_hz) == 5 && static_cast<std::size_t>(DelayParam::lp_hz) == 6 &&
              static_cast<std::size_t>(DelayParam::mix) == 7 && delay_param_count <= return_level_param);
static_assert(static_cast<std::size_t>(ReverbParam::size) == 0 && static_cast<std::size_t>(ReverbParam::decay) == 1 &&
              static_cast<std::size_t>(ReverbParam::pre_delay) == 2 && static_cast<std::size_t>(ReverbParam::damp) == 3 &&
              static_cast<std::size_t>(ReverbParam::width) == 4 && reverb_param_count <= return_level_param);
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

bool Engine::return_fx_modulated(std::size_t r, std::uint32_t frames, bool has_input, const EffectTime& time,
                                 bool playing, bool& used) noexcept
{
    used = false;
    float* left = return_left_[r];
    float* right = return_right_[r];
    return run_per_sub_block<return_level_param>(
        mod_, mod_.index().returns(r, 0), frames, [&](std::uint32_t offset, std::uint32_t n, const float* sums) noexcept {
            if (r == 0) {
                const EffectTime piece{time.beat_position + time.beats_per_frame * offset, time.beats_per_frame};
                used = return_delay_.process(left + offset, right + offset, n, has_input, piece, playing, sums) || used;
            } else {
                used = return_reverb_.process(left + offset, right + offset, n, has_input, playing, sums) || used;
            }
        });
}

bool Engine::return_level_modulated(std::size_t r, float* left, float* right, std::uint32_t frames, bool used) noexcept
{
    TrackChannel& rc = returns_[r];
    const float level_db = rc.level_db();
    const float pan = rc.pan();
    return run_per_sub_block<1>(mod_, mod_.index().returns(r, return_level_param), frames,
                                [&](std::uint32_t offset, std::uint32_t n, const float* sums) noexcept {
                                    rc.begin_block(mod_effective(return_level_spec, level_db, sums[0]), pan);
                                    if (used) {
                                        rc.mix_into(return_left_[r] + offset, return_right_[r] + offset, left + offset,
                                                    right + offset, n);
                                    } else {
                                        rc.skip(n);
                                    }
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
    return run_per_sub_block<1>(mod_, mod_.index().master(master_level_slot, 0), frames,
                                [&](std::uint32_t offset, std::uint32_t n, const float* sums) noexcept {
                                    master_fader_.begin_block(mod_effective(master_level_spec, level_db, sums[0]), pan);
                                    master_fader_.apply(left + offset, right + offset, n);
                                });
}

ModResult Engine::push_mod(const ModRequest& request) noexcept
{
    // Both pushes succeed or neither is made (one producer: free space only
    // grows until it pushes).
    if (!mod_requests_.can_push() || !commands_.can_push()) {
        return ModResult::queue_full;
    }
    const ModResult result = mod_bank_.apply(request, mod_.index());
    if (result != ModResult::ok) {
        return result;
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
    return push_mod(r);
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
    return push_mod(r);
}

void Engine::prepare_modulation(double sample_rate, std::uint32_t max_block_size)
{
    ModRequest r;
    while (mod_requests_.try_pop(r)) {
    }
    mod_synced_serial_ = mod_serial_;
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

void Engine::mod_end_block() noexcept
{
    mod_.end_block();
    for (std::size_t m = 0; m < modulator_count; ++m) {
        mod_outputs_[m].store(mod_.output(m), std::memory_order_relaxed);
        mod_steps_[m].store(mod_.step_index(m), std::memory_order_relaxed);
    }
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
            continue;
        }
        any = true;
        const SamplerZone& zone = snapshot->zone;
        if (!st.on || st.done == 0) { // the zone's own values, once per block
            st.on = true;
            st.done = 0;
            st.unit[static_cast<std::size_t>(SoundParam::cutoff)] =
                mod_to_unit(sound_cutoff_spec, static_cast<float>(zone.filter.cutoff_hz));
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
            st.unit[static_cast<std::size_t>(SoundParam::balance)] = mod_to_unit(sound_balance_spec, zone.balance);
            st.b_offset = std::clamp(zone.b_offset_semitones, -SamplerZone::max_b_offset, SamplerZone::max_b_offset);
            st.unit[static_cast<std::size_t>(SoundParam::b_offset)] =
                mod_to_unit(sound_b_offset_spec, static_cast<float>(st.b_offset));
            st.envelope = AmpEnvelope::times(zone.amp, sample_rate_);
            st.filter = VoiceFilter::targets(zone.filter, sample_rate_);
            st.balance = balance_gains(zone);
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
                return static_cast<double>(
                    mod_from_unit(sound_param_spec(p), std::clamp(st.unit[i] + off[i][k], 0.0f, 1.0f)));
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
            filter.cutoff_hz = value(SoundParam::cutoff, filter.cutoff_hz);
            filter.resonance = static_cast<float>(value(SoundParam::resonance, filter.resonance));
            filter.env_octaves = value(SoundParam::filter_env, filter.env_octaves);
            f.filter = moved ? VoiceFilter::targets(filter, sample_rate_) : st.filter;
            moved = false;
            const double balance = value(SoundParam::balance, zone.balance);
            f.balance = moved ? balance_gains(static_cast<float>(balance), zone.sample != nullptr, zone.b.sample != nullptr)
                              : st.balance;
            moved = false;
            const double b_offset = value(SoundParam::b_offset, st.b_offset);
            f.b_offset = moved ? std::clamp(static_cast<int>(std::lround(b_offset)), -SamplerZone::max_b_offset,
                                            SamplerZone::max_b_offset)
                               : st.b_offset;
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
        const EffectTime piece{time.beat_position + time.beats_per_frame * offset, time.beats_per_frame};
        if (fx_[t]->process(bus(t, 0) + offset, bus(t, 1) + offset, n, has_input, fx_scratch_, piece, sums)) {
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
    const ModParamIndex& index = mod_.index();
    const std::uint32_t evaluated = mod_.evaluated();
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
        if (evaluated == 0) {
            continue; // the block's start: the chain keeps the last sub-block's (the block before)
        }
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

bool Engine::mix_track_modulated(std::size_t t, float* left, float* right, std::uint32_t frames, bool to_cue,
                                 unsigned& returns_written) noexcept
{
    const ModParamIndex& index = mod_.index();
    const float* level = mod_.offsets(index.channel(t, ChannelParam::level));
    const float* pan = mod_.offsets(index.channel(t, ChannelParam::pan));
    const float* send[send_count] = {mod_.offsets(index.channel(t, ChannelParam::send_a)),
                                     mod_.offsets(index.channel(t, ChannelParam::send_b))};
    if (level == nullptr && pan == nullptr && send[0] == nullptr && send[1] == nullptr) {
        return false;
    }
    TrackChannel& c = channels_[t];
    TrackSends& s = sends_[t];
    const float level_db = c.level_db();
    const float level_unit = c.level_unit();
    const float pan_base = c.pan();
    const float pan_unit = c.pan_unit();
    float send_db[send_count];
    float send_unit[send_count];
    for (std::size_t i = 0; i < send_count; ++i) {
        send_db[i] = s.amount_db(i);
        send_unit[i] = s.amount_unit(i);
    }
    cue_routes_[t].begin_block(to_cue, cue_rose_);
    const std::uint32_t subs = mod_.sub_blocks();
    for (std::uint32_t k = 0; k < subs; ++k) {
        const std::uint32_t offset = k * mod_sub_block;
        const std::uint32_t n = std::min(mod_sub_block, frames - offset);
        c.begin_block(effective(level, k, level_unit, level_db, channel_level_spec),
                      effective(pan, k, pan_unit, pan_base, channel_pan_spec));
        float amounts[send_count];
        for (std::size_t i = 0; i < send_count; ++i) {
            amounts[i] = effective(send[i], k, send_unit[i], send_db[i], send_amount_spec);
        }
        s.begin_block(c.cut(), to_cue, k == 0 && cue_rose_ && to_cue, amounts);
        returns_written |= mix_track(t, left, right, offset, n, frames);
    }
    return true;
}

} // namespace pun::engine
