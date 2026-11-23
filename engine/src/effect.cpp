#include <pun/engine/effect.hpp>

#include <cmath>

namespace pun::engine {

bool valid_effect_type(EffectType type) noexcept
{
    return type == EffectType::pass_through;
}

const char* effect_type_name(EffectType type) noexcept
{
    switch (type) {
    case EffectType::none: return "none";
    case EffectType::pass_through: return "TEST";
    }
    return "?";
}

EffectParams default_effect_params(EffectType type) noexcept
{
    EffectParams p;
    if (type == EffectType::pass_through) {
        p.values[PassThroughEffect::gain] = 1.0f;
    }
    return p;
}

std::unique_ptr<Effect> make_effect(EffectType type)
{
    switch (type) {
    case EffectType::pass_through: return std::make_unique<PassThroughEffect>();
    case EffectType::none: break;
    }
    return nullptr;
}

void PassThroughEffect::prepare(double sample_rate, std::uint32_t /*max_block*/)
{
    rate_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    frames_ = 0;
}

void PassThroughEffect::set_params(const EffectParams& params) noexcept
{
    const float g = params.values[gain];
    const float o = params.values[offset];
    const float t = params.values[tail_ms];
    gain_ = std::isfinite(g) ? g : 1.0f;
    offset_ = std::isfinite(o) ? o : 0.0f;
    tail_frames_ = std::isfinite(t) && t > 0.0f ? static_cast<std::uint32_t>(std::lround(t * rate_ / 1000.0)) : 0u;
}

void PassThroughEffect::process(float* left, float* right, std::uint32_t frames) noexcept
{
    frames_ += frames;
    if (gain_ == 1.0f && offset_ == 0.0f) {
        return; // exactly as it is
    }
    for (std::uint32_t i = 0; i < frames; ++i) {
        left[i] = left[i] * gain_ + offset_;
        right[i] = right[i] * gain_ + offset_;
    }
}

void PassThroughEffect::copy_state_from(const Effect& other) noexcept
{
    frames_ = static_cast<const PassThroughEffect&>(other).frames_;
}

} // namespace pun::engine
