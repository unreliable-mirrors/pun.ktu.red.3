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
// sends A / B) does it here, in mix_track_modulated. No allocation, locks,
// I/O or waiting on the audio thread (ADR 0003).

#include <pun/engine/engine.hpp>

#include <algorithm>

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

} // namespace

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
