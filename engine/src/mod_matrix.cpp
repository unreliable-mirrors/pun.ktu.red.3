// The modulation matrix (issue #108; see mod_matrix.hpp).

#include <pun/engine/mod_matrix.hpp>

#include <algorithm>
#include <cmath>

namespace pun::engine {

namespace {

[[nodiscard]] bool valid_type(ModType type) noexcept
{
    return static_cast<std::uint8_t>(type) <= static_cast<std::uint8_t>(ModType::macro);
}

// The types that run so far (the others put out 0 until their issue).
[[nodiscard]] bool runs(ModType type) noexcept
{
    return type == ModType::macro;
}

} // namespace

ModulatorSettings default_modulator_settings(ModType type) noexcept
{
    ModulatorSettings s;
    s.type = type;
    if (type == ModType::macro) {
        s.values[static_cast<std::size_t>(MacroSetting::value)] = 0.0f;
        s.values[static_cast<std::size_t>(MacroSetting::smoothing_ms)] = macro_default_smoothing_ms;
    }
    return s;
}

bool clamp_modulator_setting(ModType type, std::size_t setting, float& value) noexcept
{
    if (setting >= mod_setting_count || value != value) {
        return false;
    }
    if (type == ModType::macro) {
        switch (static_cast<MacroSetting>(setting)) {
        case MacroSetting::value: value = std::clamp(value, 0.0f, 1.0f); break;
        case MacroSetting::smoothing_ms: value = std::clamp(value, 0.0f, macro_smoothing_max_ms); break;
        }
    }
    return true;
}

std::size_t ModBank::find(std::size_t m, const ModAddress& target, bool follow_selected) const noexcept
{
    for (std::size_t i = 0; i < count_; ++i) {
        const ModAssignment& a = assignments_[i];
        if (a.modulator == m && a.target == target && a.follow_selected == follow_selected) {
            return i;
        }
    }
    return count_;
}

std::size_t ModBank::targets_of(std::size_t m) const noexcept
{
    std::size_t n = 0;
    for (std::size_t i = 0; i < count_; ++i) {
        n += assignments_[i].modulator == m ? 1 : 0;
    }
    return n;
}

ModResult ModBank::apply(const ModRequest& request, const ModParamIndex& index) noexcept
{
    const std::size_t m = request.modulator;
    if (m >= modulator_count) {
        return ModResult::invalid;
    }
    switch (request.op) {
    case ModOp::set_modulator: {
        ModulatorSettings s = request.settings;
        if (!valid_type(s.type)) {
            return ModResult::invalid;
        }
        for (std::size_t i = 0; i < mod_setting_count; ++i) {
            if (!clamp_modulator_setting(s.type, i, s.values[i])) {
                return ModResult::invalid;
            }
        }
        settings_[m] = s;
        return ModResult::ok;
    }
    case ModOp::set_setting: {
        float v = request.value;
        if (!clamp_modulator_setting(settings_[m].type, request.setting, v)) {
            return ModResult::invalid;
        }
        settings_[m].values[request.setting] = v;
        return ModResult::ok;
    }
    case ModOp::assign: {
        ModAssignment a = request.assignment;
        a.modulator = static_cast<std::uint8_t>(m);
        if (!index.valid(a.target) || a.depth != a.depth ||
            (a.polarity != ModPolarity::bi && a.polarity != ModPolarity::uni)) {
            return ModResult::invalid;
        }
        if (a.target.domain == ModDomain::modulator && a.target.slot == m) {
            return ModResult::invalid; // not its own settings (ADR 0064)
        }
        a.depth = std::clamp(a.depth, -1.0f, 1.0f);
        const std::size_t at = find(m, a.target, a.follow_selected);
        if (at < count_) {
            assignments_[at] = a; // a change keeps its place in the table
            return ModResult::ok;
        }
        if (count_ == mod_assignment_capacity) {
            return ModResult::full;
        }
        assignments_[count_++] = a;
        return ModResult::ok;
    }
    case ModOp::remove: {
        const std::size_t at = find(m, request.assignment.target, request.assignment.follow_selected);
        if (at == count_) {
            return ModResult::not_found;
        }
        std::copy(assignments_.begin() + static_cast<std::ptrdiff_t>(at + 1),
                  assignments_.begin() + static_cast<std::ptrdiff_t>(count_),
                  assignments_.begin() + static_cast<std::ptrdiff_t>(at));
        --count_;
        return ModResult::ok;
    }
    case ModOp::clear: {
        settings_[m] = default_modulator_settings(ModType::none);
        std::size_t w = 0;
        for (std::size_t i = 0; i < count_; ++i) {
            if (assignments_[i].modulator != m) {
                assignments_[w++] = assignments_[i];
            }
        }
        count_ = w;
        return ModResult::ok;
    }
    }
    return ModResult::invalid;
}

void ModMatrix::init(std::size_t track_count)
{
    index_ = ModParamIndex(track_count);
    slot_of_.assign(index_.size(), std::int16_t{-1});
}

void ModMatrix::prepare(double sample_rate, std::uint32_t max_block_size, const ModBank& bank)
{
    sample_rate_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    stride_ = (static_cast<std::size_t>(max_block_size) + mod_sub_block - 1) / mod_sub_block;
    sums_.assign(stride_ * mod_assignment_capacity, 0.0f);
    std::fill(slot_of_.begin(), slot_of_.end(), std::int16_t{-1});
    slot_count_ = 0;
    bank_ = bank;
    running_ = false;
    for (std::size_t m = 0; m < modulator_count; ++m) {
        settle(m);
    }
    frames_ = 0;
    sub_count_ = 0;
    evaluated_ = 0;
    dirty_ = true;
}

void ModMatrix::settle(std::size_t m) noexcept
{
    const ModulatorSettings& s = bank_.modulator(m);
    State& st = state_[m];
    st = State{};
    st.type = s.type;
    st.sounding = s.on && runs(s.type);
    if (s.type == ModType::macro) {
        st.out = st.target = s.values[static_cast<std::size_t>(MacroSetting::value)];
    }
    running_ = false;
    for (const State& x : state_) {
        running_ = running_ || x.type != ModType::none;
    }
}

void ModMatrix::configure(std::size_t m) noexcept
{
    const ModulatorSettings& s = bank_.modulator(m);
    State& st = state_[m];
    if (s.type != st.type) {
        settle(m); // a new type starts at its settings
        return;
    }
    st.sounding = s.on && runs(s.type);
    if (s.type == ModType::macro) {
        const float target = s.values[static_cast<std::size_t>(MacroSetting::value)];
        if (target == st.target) {
            return;
        }
        st.target = target;
        const double ms = s.values[static_cast<std::size_t>(MacroSetting::smoothing_ms)];
        const auto frames = static_cast<std::uint32_t>(std::llround(ms * 0.001 * sample_rate_));
        if (frames == 0) {
            st.out = target;
            st.left = 0;
            return;
        }
        st.step = (target - st.out) / static_cast<float>(frames);
        st.left = frames;
    }
}

void ModMatrix::run(std::size_t m, std::uint32_t frames) noexcept
{
    State& st = state_[m];
    if (st.type == ModType::macro) {
        if (st.left == 0) {
            return;
        }
        if (frames >= st.left) {
            st.left = 0;
            st.out = st.target;
            return;
        }
        st.left -= frames;
        st.out = st.target - st.step * static_cast<float>(st.left); // lands on the target exactly
    }
}

void ModMatrix::apply(const ModRequest& request) noexcept
{
    if (bank_.apply(request, index_) != ModResult::ok) {
        return;
    }
    switch (request.op) {
    case ModOp::set_modulator:
    case ModOp::set_setting: configure(request.modulator); break;
    case ModOp::clear:
        configure(request.modulator);
        dirty_ = true;
        break;
    case ModOp::assign:
    case ModOp::remove: dirty_ = true; break;
    }
}

void ModMatrix::begin_block(std::uint32_t frames, std::size_t selected) noexcept
{
    frames_ = frames;
    sub_count_ = (frames + mod_sub_block - 1) / mod_sub_block;
    evaluated_ = 0;
    selected_ = selected;
    dirty_ = true;
}

void ModMatrix::resolve() noexcept
{
    dirty_ = false;
    const std::span<const ModAssignment> list = bank_.assignments();
    for (std::size_t i = 0; i < list.size(); ++i) {
        ModAddress address = list[i].target;
        if (list[i].follow_selected && mod_domain_layout(address.domain).per_track) {
            address.track = static_cast<std::uint8_t>(selected_);
        }
        const std::size_t dense = selected_ < 256 ? index_.index(address) : ModParamIndex::npos;
        if (dense == ModParamIndex::npos) {
            slot_of_assignment_[i] = -1;
            continue;
        }
        std::int16_t slot = slot_of_[dense];
        if (slot < 0) {
            if (slot_count_ == mod_assignment_capacity) {
                slot_of_assignment_[i] = -1; // many targets swapped within one block: from the next
                continue;
            }
            slot = static_cast<std::int16_t>(slot_count_++);
            slot_of_[dense] = slot;
            slot_index_[static_cast<std::size_t>(slot)] = static_cast<std::uint32_t>(dense);
            // New in the middle of a block: nothing in the sub-blocks before.
            std::fill_n(sums_.data() + static_cast<std::size_t>(slot) * stride_, evaluated_, 0.0f);
        }
        slot_of_assignment_[i] = slot;
    }
}

void ModMatrix::evaluate(std::uint32_t k) noexcept
{
    const std::uint32_t start = k * mod_sub_block;
    const std::uint32_t n = std::min(mod_sub_block, frames_ - start);
    if (running_) {
        for (std::size_t m = 0; m < modulator_count; ++m) { // bank order, M1 first
            if (state_[m].type != ModType::none) {
                run(m, n);
            }
        }
    }
    float* sums = sums_.data();
    for (std::size_t s = 0; s < slot_count_; ++s) {
        sums[s * stride_ + k] = 0.0f;
    }
    const std::span<const ModAssignment> list = bank_.assignments();
    for (std::size_t i = 0; i < list.size(); ++i) {
        const std::int16_t slot = slot_of_assignment_[i];
        const ModAssignment& a = list[i];
        const State& st = state_[a.modulator];
        if (slot < 0 || !st.sounding) {
            continue;
        }
        const float source = a.polarity == ModPolarity::bi ? 2.0f * st.out - 1.0f : st.out;
        sums[static_cast<std::size_t>(slot) * stride_ + k] += a.depth * source;
    }
}

void ModMatrix::advance(std::uint32_t to) noexcept
{
    if (!running_ && slot_count_ == 0 && bank_.assignment_count() == 0) {
        // Nothing to do: no cost without modulation. The sub-blocks passed
        // count as evaluated, so an assignment made later in the block
        // starts from the next one.
        evaluated_ = std::min(sub_count_, std::max(evaluated_, (to + mod_sub_block - 1) / mod_sub_block));
        return;
    }
    if (dirty_) {
        resolve();
    }
    while (evaluated_ < sub_count_ && evaluated_ * mod_sub_block < to) {
        evaluate(evaluated_++);
    }
}

void ModMatrix::end_block() noexcept
{
    for (std::size_t s = 0; s < slot_count_; ++s) {
        slot_of_[slot_index_[s]] = -1;
    }
    slot_count_ = 0;
    dirty_ = true;
}

} // namespace pun::engine
