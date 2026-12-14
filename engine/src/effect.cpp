// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/effect.hpp>

#include <pun/engine/chop_effect.hpp> // issue #337
#include <pun/engine/comp_effect.hpp> // issue #255
#include <pun/engine/delay_effect.hpp> // issue #217
#include <pun/engine/gate_effect.hpp> // issue #335
#include <pun/engine/reverb_network.hpp> // the REVERB's parameters (issue #218)

#include <algorithm>
#include <cmath>

namespace pun::engine {

bool valid_effect_type(EffectType type) noexcept
{
    return type == EffectType::pass_through || type == EffectType::tremolo || type == EffectType::distortion
           || type == EffectType::bitcrusher || type == EffectType::filter || type == EffectType::lofi
           || type == EffectType::autopan || type == EffectType::delay || type == EffectType::reverb
           || type == EffectType::eq || type == EffectType::comp || type == EffectType::gate
           || type == EffectType::chop;
}

const char* effect_type_name(EffectType type) noexcept
{
    switch (type) {
    case EffectType::none: return "none";
    case EffectType::pass_through: return "TEST";
    case EffectType::tremolo: return "TREMOLO";
    case EffectType::distortion: return "DISTORTION";
    case EffectType::bitcrusher: return "BITCRUSHER";
    case EffectType::filter: return "FILTER";
    case EffectType::lofi: return "LO-FI";
    case EffectType::autopan: return "AUTOPAN";
    case EffectType::delay: return "DELAY";
    case EffectType::eq: return "EQ";
    case EffectType::reverb: return "REVERB";
    case EffectType::comp: return "COMP";
    case EffectType::gate: return "GATE";
    case EffectType::chop: return "CHOP";
    }
    return "?";
}

EffectParams default_effect_params(EffectType type) noexcept
{
    EffectParams p;
    if (type == EffectType::pass_through) {
        p.values[PassThroughEffect::gain] = 1.0f;
    } else if (type == EffectType::tremolo) {
        p.values[TremoloEffect::rate_mode] = 0.0f;
        p.values[TremoloEffect::division] = 2.0f; // 1/8
        p.values[TremoloEffect::feel] = 0.0f;
        p.values[TremoloEffect::free_hz] = 4.0f;
        p.values[TremoloEffect::depth] = 0.5f;
        p.values[TremoloEffect::shape] = static_cast<float>(TremoloEffect::sine);
        p.values[TremoloEffect::stereo_phase] = 0.0f;
        p.values[TremoloEffect::on_scene_launch] = 1.0f;
    } else if (type == EffectType::distortion) {
        p.values[DistortionEffect::drive] = 12.0f;
        p.values[DistortionEffect::tone] = 0.8f;
        p.values[DistortionEffect::type] = static_cast<float>(DistortionEffect::soft);
        p.values[DistortionEffect::auto_gain] = 1.0f;
        p.values[DistortionEffect::output] = 0.0f;
    } else if (type == EffectType::bitcrusher) {
        p.values[BitcrusherEffect::bits] = 8.0f;
        p.values[BitcrusherEffect::downsample] = 4.0f;
        p.values[BitcrusherEffect::dither] = 0.0f;
    } else if (type == EffectType::filter) {
        p.values[FilterEffect::mode] = static_cast<float>(FilterEffect::low_pass);
        p.values[FilterEffect::cutoff] = FilterEffect::default_cutoff_hz;
        p.values[FilterEffect::reso] = 0.0f;
        p.values[FilterEffect::slope] = static_cast<float>(FilterEffect::db12);
    } else if (type == EffectType::autopan) { // issue #214
        p.values[AutopanEffect::rate_mode] = 0.0f;
        p.values[AutopanEffect::division] = static_cast<float>(AutopanEffect::default_division); // 1/2
        p.values[AutopanEffect::feel] = 0.0f;
        p.values[AutopanEffect::free_hz] = AutopanEffect::default_hz;
        p.values[AutopanEffect::depth] = 0.5f;
        p.values[AutopanEffect::shape] = static_cast<float>(AutopanEffect::sine);
        p.values[AutopanEffect::phase] = 0.0f;
        p.values[AutopanEffect::on_scene_launch] = 1.0f;
    } else if (type == EffectType::delay) { // issue #217: the return delay's defaults (ADR 0090)
        p.values[DelayEffect::time_mode] = 0.0f;
        p.values[DelayEffect::rate] = static_cast<float>(DelayEffect::default_rate); // 1/8D
        p.values[DelayEffect::free_ms] = DelayEffect::default_ms;
        p.values[DelayEffect::feedback] = DelayEffect::default_feedback;
        p.values[DelayEffect::hp_hz] = DelayEffect::default_hp_hz;
        p.values[DelayEffect::lp_hz] = DelayEffect::default_lp_hz;
        p.values[DelayEffect::ping_pong] = 0.0f;
        p.values[DelayEffect::tail_on_stop] = 1.0f;
    } else if (type == EffectType::eq) { // issue #227: every band at 0 dB, the low cut OFF (neutral)
        p.values[EqEffect::low_cut] = EqEffect::cut_off_hz;
        p.values[EqEffect::low_gain] = 0.0f;
        p.values[EqEffect::low_freq] = EqEffect::default_low_hz;
        p.values[EqEffect::mid_gain] = 0.0f;
        p.values[EqEffect::mid_freq] = EqEffect::default_mid_hz;
        p.values[EqEffect::mid_q] = EqEffect::default_q;
        p.values[EqEffect::high_gain] = 0.0f;
        p.values[EqEffect::high_freq] = EqEffect::default_high_hz;
    } else if (type == EffectType::reverb) { // issue #218: the return reverb's defaults (ADR 0091)
        for (std::size_t i = 0; i < ReverbEffect::param_count; ++i) {
            p.values[i] = reverb_param_info(static_cast<ReverbParam>(i)).def;
        }
    } else if (type == EffectType::comp) { // issue #255: the channel COMP's, Release 120 ms, KEY SELF, KEY HPF OFF
        for (std::size_t i = 0; i < comp_param_count; ++i) {
            p.values[i] = comp_param_info(static_cast<CompParam>(i)).def;
        }
        p.values[CompEffect::release] = CompEffect::default_release_ms;
        p.values[CompEffect::key] = static_cast<float>(CompEffect::key_self);
        p.values[CompEffect::key_hpf] = CompEffect::hpf_off_hz;
    } else if (type == EffectType::gate) { // issue #335: a gated reverb after a REVERB (KEY DRY)
        p.values[GateEffect::threshold] = GateEffect::default_threshold_db;
        p.values[GateEffect::attack] = GateEffect::default_attack_ms;
        p.values[GateEffect::hold] = GateEffect::default_hold_ms;
        p.values[GateEffect::release] = GateEffect::default_release_ms;
        p.values[GateEffect::range] = GateEffect::default_range_db;
        p.values[GateEffect::key] = static_cast<float>(fx_key_dry);
        p.values[GateEffect::key_hpf] = KeyHighPass::off_hz;
    } else if (type == EffectType::chop) { // issue #337: the first preset at 1/16, all the way down
        p.values[ChopEffect::rate] = static_cast<float>(ChopEffect::default_rate);
        p.values[ChopEffect::pattern] = static_cast<float>(ChopEffect::default_pattern);
        p.values[ChopEffect::steps] = static_cast<float>(ChopEffect::preset_steps(ChopEffect::default_pattern));
        p.values[ChopEffect::depth] = ChopEffect::default_depth;
        p.values[ChopEffect::smooth] = ChopEffect::default_smooth_ms;
    }
    // LO-FI (issue #192): every parameter 0 (neutral, the band open).
    return p;
}

float default_effect_mix(EffectType type) noexcept
{
    switch (type) {
    case EffectType::delay: return DelayEffect::default_mix;   // issue #217: dry / wet, 30%
    case EffectType::reverb: return ReverbEffect::default_mix; // issue #218: dry / wet, 25%
    default: return 1.0f;
    }
}

const ModParamSpec* effect_mod_spec(EffectType type, std::size_t index) noexcept
{
    // The TRACK FX tiles' ranges and curves (app track_fx.cpp), in the
    // parameters' own units (ADR 0143).
    static constexpr ModParamSpec unit{0.0f, 1.0f, ModCurve::linear};
    static constexpr ModParamSpec pass_gain{0.0f, 2.0f, ModCurve::linear};
    static constexpr ModParamSpec pass_offset{-1.0f, 1.0f, ModCurve::linear};
    static constexpr ModParamSpec tremolo_hz{TremoloEffect::min_hz, TremoloEffect::max_hz, ModCurve::log};
    static constexpr ModParamSpec tremolo_phase{0.0f, TremoloEffect::max_stereo_degrees, ModCurve::linear};
    static constexpr ModParamSpec drive{0.0f, DistortionEffect::max_drive_db, ModCurve::linear};
    static constexpr ModParamSpec output{DistortionEffect::min_output_db, DistortionEffect::max_output_db,
                                         ModCurve::linear};
    static constexpr ModParamSpec bits{static_cast<float>(BitcrusherEffect::min_bits),
                                       static_cast<float>(BitcrusherEffect::max_bits), ModCurve::linear};
    static constexpr ModParamSpec downsample{BitcrusherEffect::min_downsample, BitcrusherEffect::max_downsample,
                                             ModCurve::log};
    static constexpr ModParamSpec cutoff{FilterEffect::min_cutoff_hz, FilterEffect::max_cutoff_hz, ModCurve::log};
    static constexpr ModParamSpec autopan_hz{AutopanEffect::min_hz, AutopanEffect::max_hz, ModCurve::log};
    static constexpr ModParamSpec autopan_phase{0.0f, AutopanEffect::max_phase_degrees, ModCurve::linear};
    static constexpr ModParamSpec delay_ms{DelayEffect::min_ms, DelayEffect::max_ms, ModCurve::log};
    static constexpr ModParamSpec delay_feedback{0.0f, DelayEffect::max_feedback, ModCurve::linear};
    static constexpr ModParamSpec delay_filter{DelayEffect::min_hz, DelayEffect::max_hz, ModCurve::log};
    static constexpr ModParamSpec eq_cut{EqEffect::cut_off_hz, EqEffect::max_cut_hz, ModCurve::log};
    static constexpr ModParamSpec eq_gain{-EqEffect::max_gain_db, EqEffect::max_gain_db, ModCurve::linear};
    static constexpr ModParamSpec eq_low_hz{EqEffect::min_low_hz, EqEffect::max_low_hz, ModCurve::log};
    static constexpr ModParamSpec eq_mid_hz{EqEffect::min_mid_hz, EqEffect::max_mid_hz, ModCurve::log};
    static constexpr ModParamSpec eq_q{EqEffect::min_q, EqEffect::max_q, ModCurve::log};
    static constexpr ModParamSpec eq_high_hz{EqEffect::min_high_hz, EqEffect::max_high_hz, ModCurve::log};
    // The REVERB (issue #218; the return's specs until #221): Decay 0.2..20 s (log), Pre 0..200 ms.
    static constexpr ModParamSpec reverb_decay{0.2f, 20.0f, ModCurve::log};
    static constexpr ModParamSpec reverb_pre{0.0f, 200.0f, ModCurve::linear};
    static constexpr ModParamSpec comp_hpf{CompEffect::hpf_off_hz, CompEffect::max_hpf_hz, ModCurve::log};
    static constexpr ModParamSpec gate_db{GateEffect::min_db, 0.0f, ModCurve::linear}; // THRESHOLD, RANGE
    static constexpr ModParamSpec gate_attack{GateEffect::min_attack_ms, GateEffect::max_attack_ms, ModCurve::log};
    static constexpr ModParamSpec gate_hold{0.0f, GateEffect::max_hold_ms, ModCurve::linear};
    static constexpr ModParamSpec gate_release{GateEffect::min_release_ms, GateEffect::max_release_ms, ModCurve::log};
    static constexpr ModParamSpec chop_rate{0.0f, static_cast<float>(ChopEffect::rate_count - 1), ModCurve::linear};
    static constexpr ModParamSpec chop_pattern{0.0f, static_cast<float>(ChopEffect::pattern_count - 1), ModCurve::linear};
    static constexpr ModParamSpec chop_depth{0.0f, 1.0f, ModCurve::linear};
    static constexpr ModParamSpec chop_smooth{ChopEffect::min_smooth_ms, ChopEffect::max_smooth_ms, ModCurve::log};
    static constexpr ModParamSpec chop_swing{0.0f, ChopEffect::max_swing, ModCurve::linear};
    switch (type) {
    case EffectType::pass_through: // the test effect (no tile): gain and offset
        return index == PassThroughEffect::gain     ? &pass_gain
               : index == PassThroughEffect::offset ? &pass_offset
                                                    : nullptr;
    case EffectType::tremolo:
        return index == TremoloEffect::free_hz        ? &tremolo_hz // FREE's Rate (the synced Rate is a choice)
               : index == TremoloEffect::depth        ? &unit
               : index == TremoloEffect::stereo_phase ? &tremolo_phase
                                                      : nullptr;
    case EffectType::distortion:
        return index == DistortionEffect::drive    ? &drive
               : index == DistortionEffect::tone   ? &unit // 0..1 is the tile's 500 Hz-20 kHz, log
               : index == DistortionEffect::output ? &output
                                                   : nullptr;
    case EffectType::bitcrusher:
        return index == BitcrusherEffect::bits         ? &bits // whole bits (the effect rounds)
               : index == BitcrusherEffect::downsample ? &downsample
                                                       : nullptr;
    case EffectType::filter:
        return index == FilterEffect::cutoff ? &cutoff : index == FilterEffect::reso ? &unit : nullptr;
    case EffectType::lofi: // all 8 are 0..1 (the band knobs' Hz are log inside: LofiEffect)
        return index < effect_param_count ? &unit : nullptr;
    case EffectType::autopan: // issue #214: the continuous ones (the synced Rate is a choice)
        return index == AutopanEffect::free_hz ? &autopan_hz
               : index == AutopanEffect::depth ? &unit
               : index == AutopanEffect::phase ? &autopan_phase
                                               : nullptr;
    case EffectType::delay: // issue #217: the return delay's were (ADR 0144); Rate, the switches: choices
        return index == DelayEffect::free_ms    ? &delay_ms
               : index == DelayEffect::feedback ? &delay_feedback
               : index == DelayEffect::hp_hz    ? &delay_filter
               : index == DelayEffect::lp_hz    ? &delay_filter
                                                : nullptr;
    case EffectType::eq: // issue #227: all 8 are continuous (frequencies and Q log)
        switch (index) {
        case EqEffect::low_cut: return &eq_cut;
        case EqEffect::low_gain:
        case EqEffect::mid_gain:
        case EqEffect::high_gain: return &eq_gain;
        case EqEffect::low_freq: return &eq_low_hz;
        case EqEffect::mid_freq: return &eq_mid_hz;
        case EqEffect::mid_q: return &eq_q;
        case EqEffect::high_freq: return &eq_high_hz;
        default: return nullptr;
        }
    case EffectType::reverb: // issue #218: Size, Decay (log), Pre, Damp, Width; not the switches
        switch (static_cast<ReverbParam>(index)) {
        case ReverbParam::size:
        case ReverbParam::damp:
        case ReverbParam::width: return &unit;
        case ReverbParam::decay: return &reverb_decay;
        case ReverbParam::pre_delay: return &reverb_pre;
        default: return nullptr; // Freeze, Tail on Stop
        }
    case EffectType::comp: // issue #255: 0..5 as the channel COMP's (CompParam), KEY HPF log; KEY is a choice
        return index < comp_param_count       ? comp_mod_spec(index)
               : index == CompEffect::key_hpf ? &comp_hpf
                                              : nullptr;
    case EffectType::gate: // issue #335: all but KEY, a choice
        switch (index) {
        case GateEffect::threshold:
        case GateEffect::range: return &gate_db;
        case GateEffect::attack: return &gate_attack;
        case GateEffect::hold: return &gate_hold;
        case GateEffect::release: return &gate_release;
        case GateEffect::key_hpf: return &comp_hpf;
        default: return nullptr;
        }
    case EffectType::chop: // issue #337, ADR 0369: all, RATE and PATTERN as choices; not USER's steps
        switch (index) {
        case ChopEffect::rate: return &chop_rate;
        case ChopEffect::pattern: return &chop_pattern;
        case ChopEffect::depth: return &chop_depth;
        case ChopEffect::smooth: return &chop_smooth;
        case ChopEffect::swing: return &chop_swing;
        default: return nullptr;
        }
    default: return nullptr;
    }
}

static_assert(CompEffect::key == fx_key_param && GateEffect::key == fx_key_param);

bool effect_has_key(EffectType type) noexcept
{
    return type == EffectType::comp || type == EffectType::gate;
}

int effect_key_source(EffectType type, float value) noexcept
{
    if (!effect_has_key(type) || std::isnan(value)) {
        return fx_key_self;
    }
    const int last = type == EffectType::gate ? fx_key_dry : fx_key_tracks;
    return static_cast<int>(std::lround(std::clamp(value, 0.0f, static_cast<float>(last))));
}

bool effect_has_rate_source(EffectType type) noexcept
{
    return type == EffectType::tremolo || type == EffectType::autopan;
}

std::unique_ptr<Effect> make_effect(EffectType type)
{
    switch (type) {
    case EffectType::pass_through: return std::make_unique<PassThroughEffect>();
    case EffectType::tremolo: return std::make_unique<TremoloEffect>();
    case EffectType::distortion: return std::make_unique<DistortionEffect>();
    case EffectType::bitcrusher: return std::make_unique<BitcrusherEffect>();
    case EffectType::filter: return std::make_unique<FilterEffect>();
    case EffectType::lofi: return std::make_unique<LofiEffect>();
    case EffectType::autopan: return std::make_unique<AutopanEffect>();
    case EffectType::delay: return std::make_unique<DelayEffect>();
    case EffectType::eq: return std::make_unique<EqEffect>();
    case EffectType::reverb: return std::make_unique<ReverbEffect>();
    case EffectType::comp: return std::make_unique<CompEffect>();
    case EffectType::gate: return std::make_unique<GateEffect>();
    case EffectType::chop: return std::make_unique<ChopEffect>();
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

// ---- TREMOLO (issue #43) ----

namespace {

constexpr double two_pi = 6.283185307179586476925286766559;

double wrap(double phase) noexcept
{
    return phase - std::floor(phase);
}

// A parameter rounded to an index in [0, count), or `fallback` for NaN.
int index_param(float v, int count, int fallback) noexcept
{
    if (!std::isfinite(v)) {
        return fallback;
    }
    const long i = std::lround(v);
    return i < 0 ? 0 : i >= count ? count - 1 : static_cast<int>(i);
}

float clamp_param(float v, float lo, float hi, float fallback) noexcept
{
    if (std::isnan(v)) {
        return fallback;
    }
    return v < lo ? lo : v > hi ? hi : v;
}

// One frame of the slew limit: `g` moves toward `target` by at most `step`.
float slew(float g, float target, float step) noexcept
{
    const float d = target - g;
    return d > step ? g + step : d < -step ? g - step : target;
}

} // namespace

double TremoloEffect::cycle_beats(int division_index, int feel_index) noexcept
{
    // 1/2 = 2 beats, 1/4 = 1, 1/8 = 0.5, 1/16 = 0.25, 1/32 = 0.125.
    const int d = division_index < 0 ? 0 : division_index >= division_count ? division_count - 1 : division_index;
    const double straight = 2.0 / static_cast<double>(1 << d);
    switch (feel_index) {
    case 1: return straight * 2.0 / 3.0; // triplet
    case 2: return straight * 1.5;       // dotted
    default: return straight;
    }
}

float TremoloEffect::level(int shape_index, double phase) noexcept
{
    const double p = wrap(phase);
    switch (shape_index) {
    case triangle: return static_cast<float>(std::fabs(1.0 - 2.0 * p));
    case square: return p < 0.5 ? 1.0f : 0.0f;
    case saw_up: return static_cast<float>(p);
    case saw_down: return static_cast<float>(1.0 - p);
    default: return static_cast<float>(0.5 + 0.5 * std::cos(two_pi * p)); // sine
    }
}

const char* TremoloEffect::division_name(int division_index, int feel_index) noexcept
{
    static constexpr const char* names[division_count][feel_count] = {
        {"1/2", "1/2T", "1/2D"},     {"1/4", "1/4T", "1/4D"},     {"1/8", "1/8T", "1/8D"},
        {"1/16", "1/16T", "1/16D"}, {"1/32", "1/32T", "1/32D"},
    };
    if (division_index < 0 || division_index >= division_count || feel_index < 0 || feel_index >= feel_count) {
        return "?";
    }
    return names[division_index][feel_index];
}

void TremoloEffect::prepare(double sample_rate, std::uint32_t /*max_block*/)
{
    rate_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    max_step_ = static_cast<float>(1.0 / (edge_seconds * rate_));
    reset();
}

void TremoloEffect::reset() noexcept
{
    depth_ = depth_target_;
    anchor_beat_ = 0.0;
    free_phase_ = 0.0;
    gain_[0] = 1.0f;
    gain_[1] = 1.0f;
    primed_ = false;
    follower_.stop();
}

void TremoloEffect::set_params(const EffectParams& params) noexcept
{
    const auto& v = params.values;
    const int mode = index_param(v[rate_mode], rate_mode_count, 0);
    free_ = mode == 1;
    mod_ = mode == rate_mod;
    cycle_beats_ = cycle_beats(index_param(v[division], division_count, 2), index_param(v[feel], feel_count, 0));
    hz_ = static_cast<double>(clamp_param(v[free_hz], min_hz, max_hz, 4.0f));
    depth_target_ = clamp_param(v[depth], 0.0f, 1.0f, 0.5f);
    shape_ = index_param(v[shape], shape_count, sine);
    stereo_ = static_cast<double>(clamp_param(v[stereo_phase], 0.0f, max_stereo_degrees, 0.0f)) / 360.0;
    retrigger_ = index_param(v[on_scene_launch], 2, 1) == 1;
}

void TremoloEffect::restart() noexcept
{
    if (!retrigger_) {
        return;
    }
    anchor_beat_ = time_.beat_position;
    free_phase_ = 0.0;
}

void TremoloEffect::follow(const float* source, float* left, float* right, std::uint32_t frames) noexcept
{
    if (!primed_) {
        depth_ = depth_target_;
    }
    const float d0 = depth_;
    const float d1 = depth_target_;
    depth_ = d1;
    if (d0 == 0.0f && d1 == 0.0f && gain_[0] == 1.0f && gain_[1] == 1.0f) {
        primed_ = true;
        follower_.stop();
        return; // depth 0, settled: exactly as it is
    }

    const float ramp = (d1 - d0) / static_cast<float>(frames);
    for (std::uint32_t i = 0; i < frames; ++i) {
        if (i % rate_source_span == 0) {
            const float v = source != nullptr ? source[i / rate_source_span] : rate_source_none;
            follower_.go(v >= 0.0f ? v : 1.0f); // no source: full level
        }
        const float d = i + 1 == frames ? d1 : d0 + ramp * static_cast<float>(i + 1);
        const float target = 1.0f - d * (1.0f - follower_.next());
        if (primed_) {
            gain_[0] = slew(gain_[0], target, max_step_);
            gain_[1] = slew(gain_[1], target, max_step_);
        } else {
            gain_[0] = target;
            gain_[1] = target;
            primed_ = true;
        }
        left[i] *= gain_[0];
        right[i] *= gain_[1];
    }
}

void TremoloEffect::process(float* left, float* right, std::uint32_t frames) noexcept
{
    const float* const source = source_;
    source_ = nullptr; // this call's only
    if (frames == 0) {
        return;
    }
    if (mod_) {
        follow(source, left, right, frames);
        return;
    }
    follower_.stop();
    // Where the cycle is at the block's first frame, and how far it moves
    // per frame.
    double start = 0.0;
    double step = 0.0;
    if (free_) {
        start = free_phase_;
        step = hz_ / rate_;
        free_phase_ = wrap(free_phase_ + step * static_cast<double>(frames));
    } else {
        // ADR 0327: the cycles count from where the meter started (or a
        // later restart), as AUTOPAN's, so they meet its bar lines.
        const double origin = std::max(anchor_beat_, time_.meter_beat);
        start = wrap((time_.beat_position - origin) / cycle_beats_);
        step = time_.beats_per_frame / cycle_beats_;
    }
    if (!primed_) {
        depth_ = depth_target_;
    }
    const float d0 = depth_;
    const float d1 = depth_target_;
    depth_ = d1;
    if (d0 == 0.0f && d1 == 0.0f && gain_[0] == 1.0f && gain_[1] == 1.0f) {
        primed_ = true;
        return; // depth 0, settled: exactly as it is
    }

    const float ramp = (d1 - d0) / static_cast<float>(frames);
    for (std::uint32_t i = 0; i < frames; ++i) {
        const double p = start + step * static_cast<double>(i);
        const float d = i + 1 == frames ? d1 : d0 + ramp * static_cast<float>(i + 1);
        const float target_l = 1.0f - d * (1.0f - level(shape_, p));
        const float target_r = stereo_ == 0.0 ? target_l : 1.0f - d * (1.0f - level(shape_, p + stereo_));
        if (primed_) {
            gain_[0] = slew(gain_[0], target_l, max_step_);
            gain_[1] = slew(gain_[1], target_r, max_step_);
        } else {
            gain_[0] = target_l;
            gain_[1] = target_r;
            primed_ = true;
        }
        left[i] *= gain_[0];
        right[i] *= gain_[1];
    }
}

void TremoloEffect::copy_state_from(const Effect& other) noexcept
{
    const auto& o = static_cast<const TremoloEffect&>(other);
    depth_ = o.depth_;
    anchor_beat_ = o.anchor_beat_;
    free_phase_ = o.free_phase_;
    gain_[0] = o.gain_[0];
    gain_[1] = o.gain_[1];
    primed_ = o.primed_;
    follower_ = o.follower_;
    time_ = o.time_;
}

// ---- DISTORTION (issue #44) ----

namespace {

constexpr double pi = 3.14159265358979323846264338327950;

// One polyphase halfband step: the two allpass chains (even coefficients on
// `a`, odd ones on `b`), each section y = c (in - y1) + x1.
template <int N>
inline void allpass_pair(float& a, float& b, const float* c, float* x, float* y) noexcept
{
    static_assert(N % 2 == 0);
    for (int i = 0; i < N; i += 2) {
        const float t0 = (a - y[i]) * c[i] + x[i];
        const float t1 = (b - y[i + 1]) * c[i + 1] + x[i + 1];
        x[i] = a;
        x[i + 1] = b;
        y[i] = t0;
        y[i + 1] = t1;
        a = t0;
        b = t1;
    }
}

template <int N>
void flush_tiny(float (&v)[2][N]) noexcept
{
    for (auto& ch : v) {
        for (float& s : ch) {
            if (std::fabs(s) < 1e-15f) {
                s = 0.0f;
            }
        }
    }
}

float db_gain(float db) noexcept
{
    return std::pow(10.0f, db / 20.0f);
}

} // namespace

float DistortionEffect::shape(int type_index, float x) noexcept
{
    switch (type_index) {
    case hard: return x < -1.0f ? -1.0f : x > 1.0f ? 1.0f : x;
    case fold: {
        // 1 - |((x + 1) mod 4) - 2|: slope 1 through 0, folding at +-1.
        const float m = x + 1.0f;
        const float w = m - 4.0f * std::floor(m * 0.25f);
        return 1.0f - std::fabs(w - 2.0f);
    }
    default: { // soft
        if (x <= -3.0f) {
            return -1.0f;
        }
        if (x >= 3.0f) {
            return 1.0f;
        }
        const float x2 = x * x;
        return x * (27.0f + x2) / (27.0f + 9.0f * x2);
    }
    }
}

float DistortionEffect::tone_hz(float tone_value) noexcept
{
    const float t = tone_value < 0.0f ? 0.0f : tone_value > 1.0f ? 1.0f : tone_value;
    return min_tone_hz * std::pow(max_tone_hz / min_tone_hz, t);
}

float DistortionEffect::tone_open(float tone_value) noexcept
{
    const float u = (tone_value - tone_open_from) / (1.0f - tone_open_from);
    if (!(u > 0.0f)) {
        return 0.0f;
    }
    if (u >= 1.0f) {
        return 1.0f;
    }
    return u * u * (3.0f - 2.0f * u);
}

const char* DistortionEffect::type_name(int type_index) noexcept
{
    switch (type_index) {
    case soft: return "SOFT";
    case hard: return "HARD";
    case fold: return "FOLD";
    default: return "?";
    }
}

void DistortionEffect::design_halfband(float* coefs, int count, double transition) noexcept
{
    double k = std::tan((1.0 - transition * 2.0) * pi / 4.0);
    k *= k;
    const double kksqrt = std::pow(1.0 - k * k, 0.25);
    const double e = 0.5 * (1.0 - kksqrt) / (1.0 + kksqrt);
    const double e4 = e * e * e * e;
    const double q = e * (1.0 + e4 * (2.0 + e4 * (15.0 + 150.0 * e4)));
    const double order = static_cast<double>(count * 2 + 1);
    for (int index = 0; index < count; ++index) {
        const double c = static_cast<double>(index + 1);
        double num = 0.0;
        for (int i = 0, sign = 1; i < 64; ++i, sign = -sign) {
            const double qp = std::pow(q, static_cast<double>(i * (i + 1)));
            num += qp * std::sin(static_cast<double>(i * 2 + 1) * c * pi / order) * sign;
            if (qp < 1e-100) {
                break;
            }
        }
        num *= std::pow(q, 0.25);
        double den = 0.0;
        for (int i = 1, sign = -1; i < 64; ++i, sign = -sign) {
            const double qp = std::pow(q, static_cast<double>(i * i));
            den += qp * std::cos(static_cast<double>(i * 2) * c * pi / order) * sign;
            if (qp < 1e-100) {
                break;
            }
        }
        den += 0.5;
        const double ww = num / den;
        const double wwsq = ww * ww;
        const double x = std::sqrt((1.0 - wwsq * k) * (1.0 - wwsq / k)) / (1.0 + wwsq);
        coefs[index] = static_cast<float>((1.0 - x) / (1.0 + x));
    }
}

void DistortionEffect::prepare(double sample_rate, std::uint32_t /*max_block*/)
{
    rate_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    // Stage 1 (base -> 2x): the passband reaches 0.21 of the doubled rate
    // (20.2 kHz at 48 kHz). Stage 2 (2x -> 4x) only has to keep the base
    // band and stop the images from 3/4 of the base rate up: a wide band.
    design_halfband(c1_, stage1_coefs, 0.04);
    design_halfband(c2_, stage2_coefs, 0.125);
    follow_a_ = static_cast<float>(1.0 - std::exp(-1.0 / (auto_gain_seconds * rate_)));
    fade_frames_ = static_cast<std::uint32_t>(std::lround(type_fade_seconds * rate_ * oversampling));
    if (fade_frames_ == 0) {
        fade_frames_ = 1;
    }
    tail_frames_ = static_cast<std::uint32_t>(std::lround(0.005 * rate_));
    reset();
}

void DistortionEffect::reset() noexcept
{
    state_ = State{};
    state_.type = type_target_;
    state_.prev_type = type_target_;
}

void DistortionEffect::set_params(const EffectParams& params) noexcept
{
    const auto& v = params.values;
    drive_target_ = db_gain(clamp_param(v[drive], 0.0f, max_drive_db, 12.0f));
    const float tone_value = clamp_param(v[tone], 0.0f, 1.0f, 0.8f);
    const float hz = tone_hz(tone_value);
    open_target_ = tone_open(tone_value);
    const double fc = std::min(static_cast<double>(hz), 0.45 * rate_);
    const double g = std::tan(pi * fc / rate_);
    tone_target_ = static_cast<float>(g / (1.0 + g));
    type_target_ = index_param(v[type], type_count, soft);
    auto_target_ = index_param(v[auto_gain], 2, 1) == 1 ? 1.0f : 0.0f;
    out_target_ = db_gain(clamp_param(v[output], min_output_db, max_output_db, 0.0f));
}

// The dry path (issue #63): `x` up 4x and down again through the same
// halfbands as the wet path, in the same order, with no Drive and no shaper.
float DistortionEffect::through_halfbands(float x, int ch, Halfbands& h) const noexcept
{
    float p = x;
    float q = x;
    allpass_pair<stage1_coefs>(p, q, c1_, h.up1.x[ch], h.up1.y[ch]);
    float p0 = p;
    float p1 = p;
    allpass_pair<stage2_coefs>(p0, p1, c2_, h.up2.x[ch], h.up2.y[ch]);
    float q0 = q;
    float q1 = q;
    allpass_pair<stage2_coefs>(q0, q1, c2_, h.up2.x[ch], h.up2.y[ch]);
    allpass_pair<stage2_coefs>(p1, p0, c2_, h.down2.x[ch], h.down2.y[ch]);
    const float d0 = 0.5f * (p1 + p0);
    allpass_pair<stage2_coefs>(q1, q0, c2_, h.down2.x[ch], h.down2.y[ch]);
    float a = 0.5f * (q1 + q0); // d1
    float b = d0;
    allpass_pair<stage1_coefs>(a, b, c1_, h.down1.x[ch], h.down1.y[ch]);
    return 0.5f * (a + b);
}

void DistortionEffect::process(float* left, float* right, std::uint32_t frames) noexcept
{
    run<false>(left, right, nullptr, nullptr, frames);
    state_.dry_warm = false;
}

void DistortionEffect::process_with_dry(float* left, float* right, float* dry_left, float* dry_right,
                                        std::uint32_t frames) noexcept
{
    if (!state_.dry_warm) {
        state_.dry = Halfbands{}; // not run last block: from silence
    }
    run<true>(left, right, dry_left, dry_right, frames);
    state_.dry_warm = true;
}

template <bool Dry>
void DistortionEffect::run(float* left, float* right, [[maybe_unused]] float* dry_left,
                           [[maybe_unused]] float* dry_right, std::uint32_t frames) noexcept
{
    if (frames == 0) {
        return;
    }
    State& s = state_;
    if (!s.primed) {
        s.drive_gain = drive_target_;
        s.out_gain = out_target_;
        s.tone_g = tone_target_;
        s.tone_open = open_target_;
        s.auto_amount = auto_target_;
        s.type = type_target_;
        s.prev_type = type_target_;
        s.fade_left = 0;
        s.primed = true;
    }
    if (type_target_ != s.type) {
        s.prev_type = s.type;
        s.type = type_target_;
        s.fade_left = fade_frames_;
    }
    const float n = static_cast<float>(frames);
    const float drive0 = s.drive_gain;
    const float drive_step = (drive_target_ - drive0) / n;
    const float out0 = s.out_gain;
    const float out_step = (out_target_ - out0) / n;
    const float tone0 = s.tone_g;
    const float tone_step = (tone_target_ - tone0) / n;
    const float open0 = s.tone_open;
    const float open_step = (open_target_ - open0) / n;
    const float auto0 = s.auto_amount;
    const float auto_step = (auto_target_ - auto0) / n;
    const double a = static_cast<double>(follow_a_);
    const float min_auto = db_gain(min_auto_gain_db);
    const float max_auto = db_gain(max_auto_gain_db);
    const float fade_scale = 1.0f / static_cast<float>(fade_frames_);
    const int type_now = s.type;

    for (std::uint32_t i = 0; i < frames; ++i) {
        const bool last = i + 1 == frames;
        const float k = static_cast<float>(i + 1);
        const float drive_gain = last ? drive_target_ : drive0 + drive_step * k;
        const float out_gain = last ? out_target_ : out0 + out_step * k;
        const float tone_g = last ? tone_target_ : tone0 + tone_step * k;
        const float open = last ? open_target_ : open0 + open_step * k;
        const float auto_amount = last ? auto_target_ : auto0 + auto_step * k;

        const float in[2] = {left[i], right[i]};
        float y[2];
        // Up 4x: the four oversampled samples of both channels.
        float up[2][4];
        for (int ch = 0; ch < 2; ++ch) {
            float p = in[ch] * drive_gain;
            float q = p;
            allpass_pair<stage1_coefs>(p, q, c1_, s.up1.x[ch], s.up1.y[ch]);
            float p0 = p;
            float p1 = p;
            allpass_pair<stage2_coefs>(p0, p1, c2_, s.up2.x[ch], s.up2.y[ch]);
            float q0 = q;
            float q1 = q;
            allpass_pair<stage2_coefs>(q0, q1, c2_, s.up2.x[ch], s.up2.y[ch]);
            up[ch][0] = p0;
            up[ch][1] = p1;
            up[ch][2] = q0;
            up[ch][3] = q1;
        }
        // Shape, crossfading from the old Type after a change.
        if (s.fade_left == 0) {
            for (auto& ch : up) {
                for (float& v : ch) {
                    v = shape(type_now, v);
                }
            }
        } else {
            for (int j = 0; j < 4; ++j) {
                const float w = static_cast<float>(s.fade_left) * fade_scale; // the old shaper's share
                if (s.fade_left > 0) {
                    --s.fade_left;
                }
                for (auto& ch : up) {
                    ch[j] = shape(type_now, ch[j]) * (1.0f - w) + shape(s.prev_type, ch[j]) * w;
                }
            }
        }
        // Down 4x.
        for (int ch = 0; ch < 2; ++ch) {
            float p = up[ch][1];
            float q = up[ch][0];
            allpass_pair<stage2_coefs>(p, q, c2_, s.down2.x[ch], s.down2.y[ch]);
            const float d0 = 0.5f * (p + q);
            p = up[ch][3];
            q = up[ch][2];
            allpass_pair<stage2_coefs>(p, q, c2_, s.down2.x[ch], s.down2.y[ch]);
            const float d1 = 0.5f * (p + q);
            p = d1;
            q = d0;
            allpass_pair<stage1_coefs>(p, q, c1_, s.down1.x[ch], s.down1.y[ch]);
            y[ch] = 0.5f * (p + q);
        }

        // Tone: a one-pole low-pass (TPT) on the shaped signal, and the same
        // low-pass on the input for Auto Gain's reference. Near the top the
        // low-pass's output is crossfaded into its input (issue #70); the
        // filters keep running, so moving back down doesn't step.
        float ref[2];
        for (int ch = 0; ch < 2; ++ch) {
            const float v = (y[ch] - s.tone_s[ch]) * tone_g;
            const float lp = v + s.tone_s[ch];
            s.tone_s[ch] = lp + v;
            y[ch] = lp + open * (y[ch] - lp);
            const float vr = (in[ch] - s.ref_s[ch]) * tone_g;
            const float lpr = vr + s.ref_s[ch];
            s.ref_s[ch] = lpr + vr;
            ref[ch] = lpr + open * (in[ch] - lpr);
        }

        // Auto Gain: the toned output's RMS held at the toned input's.
        const double p_in = static_cast<double>(ref[0]) * ref[0] + static_cast<double>(ref[1]) * ref[1];
        const double p_out = static_cast<double>(y[0]) * y[0] + static_cast<double>(y[1]) * y[1];
        s.p_in += a * (p_in - s.p_in);
        s.p_out += a * (p_out - s.p_out);
        if (s.p_in > 1e-14) {
            const auto g = static_cast<float>(std::sqrt(s.p_in / std::max(s.p_out, 1e-30)));
            s.auto_gain = g < min_auto ? min_auto : g > max_auto ? max_auto : g;
        }
        const float gain = (1.0f + (s.auto_gain - 1.0f) * auto_amount) * out_gain;
        left[i] = y[0] * gain;
        right[i] = y[1] * gain;
        if constexpr (Dry) {
            dry_left[i] = through_halfbands(dry_left[i], 0, s.dry);
            dry_right[i] = through_halfbands(dry_right[i], 1, s.dry);
        }
    }
    s.drive_gain = drive_target_;
    s.out_gain = out_target_;
    s.tone_g = tone_target_;
    s.tone_open = open_target_;
    s.auto_amount = auto_target_;

    // No denormals in long quiet stretches.
    flush_tiny(s.up1.x);
    flush_tiny(s.up1.y);
    flush_tiny(s.up2.x);
    flush_tiny(s.up2.y);
    flush_tiny(s.down2.x);
    flush_tiny(s.down2.y);
    flush_tiny(s.down1.x);
    flush_tiny(s.down1.y);
    if constexpr (Dry) {
        flush_tiny(s.dry.up1.x);
        flush_tiny(s.dry.up1.y);
        flush_tiny(s.dry.up2.x);
        flush_tiny(s.dry.up2.y);
        flush_tiny(s.dry.down2.x);
        flush_tiny(s.dry.down2.y);
        flush_tiny(s.dry.down1.x);
        flush_tiny(s.dry.down1.y);
    }
    for (float& t : s.ref_s) {
        if (std::fabs(t) < 1e-15f) {
            t = 0.0f;
        }
    }
    for (float& t : s.tone_s) {
        if (std::fabs(t) < 1e-15f) {
            t = 0.0f;
        }
    }
    if (s.p_in < 1e-30) {
        s.p_in = 0.0;
    }
    if (s.p_out < 1e-30) {
        s.p_out = 0.0;
    }
}

void DistortionEffect::copy_state_from(const Effect& other) noexcept
{
    state_ = static_cast<const DistortionEffect&>(other).state_;
}

// ---- FILTER (issue #46) ----

namespace {

constexpr double sqrt2 = 1.4142135623730950488016887242097;
// A 4-pole Butterworth as two 2-pole stages: k = 2 cos(pi/8) (Q 0.541) and
// 2 cos(3 pi/8) (Q 1.307).
constexpr double butter4_k1 = 1.8477590650225735122563663787936;
constexpr double butter4_k2 = 0.76536686473017954345691996806;

// k (1 / Q) from `base` (reso 0) down to 1 / max_q (reso 1), exponential.
double reso_k(double base, double reso_value) noexcept
{
    return base * std::pow(1.0 / (FilterEffect::max_q * base), reso_value);
}

double glide_to(double now, double target, double a, double snap) noexcept
{
    const double d = target - now;
    return std::fabs(d) < snap ? target : now + a * d;
}

void flush_tiny(double (&v)[2][2]) noexcept
{
    for (auto& ch : v) {
        for (double& s : ch) {
            if (std::fabs(s) < 1e-20) {
                s = 0.0;
            }
        }
    }
}

} // namespace

const char* FilterEffect::mode_name(int mode_index) noexcept
{
    switch (mode_index) {
    case low_pass: return "LP";
    case high_pass: return "HP";
    case band_pass: return "BP";
    case notch: return "NOTCH";
    default: return "?";
    }
}

double FilterEffect::stage1_k(int mode_index, int slope_index, double reso_value) noexcept
{
    if (slope_index == db24 && (mode_index == low_pass || mode_index == high_pass)) {
        return butter4_k1;
    }
    return reso_k(sqrt2, reso_value);
}

double FilterEffect::stage2_k(int mode_index, int /*slope_index*/, double reso_value) noexcept
{
    // At 12 dB stage 2 is the input and its k does not matter: it already
    // has the 24 dB value, so a slope change only glides the weights.
    if (mode_index == low_pass || mode_index == high_pass) {
        return reso_k(butter4_k2, reso_value);
    }
    return reso_k(sqrt2, reso_value);
}

void FilterEffect::prepare(double sample_rate, std::uint32_t /*max_block*/)
{
    rate_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    glide_a_ = 1.0 - std::exp(-static_cast<double>(chunk) / (0.5 * glide_seconds * rate_));
    reset();
    update_targets();
}

void FilterEffect::reset() noexcept
{
    state_ = State{};
}

void FilterEffect::set_params(const EffectParams& params) noexcept
{
    const auto& v = params.values;
    mode_ = index_param(v[mode], mode_count, low_pass);
    cutoff_hz_ = clamp_param(v[cutoff], min_cutoff_hz, max_cutoff_hz, default_cutoff_hz);
    reso_ = clamp_param(v[reso], 0.0f, 1.0f, 0.0f);
    slope_ = index_param(v[slope], slope_count, db12);
    update_targets();
}

void FilterEffect::update_targets() noexcept
{
    const double top = std::min(static_cast<double>(max_cutoff_hz), 0.49 * rate_);
    const double hz = std::clamp(static_cast<double>(cutoff_hz_), static_cast<double>(min_cutoff_hz), top);
    const double r = static_cast<double>(reso_);
    const double k1 = stage1_k(mode_, slope_, r);
    const double k2 = stage2_k(mode_, slope_, r);
    target_[0] = std::log2(hz);
    target_[1] = std::log(k1);
    target_[2] = std::log(k2);
    static constexpr double weights[mode_count][3] = {
        {1.0, 0.0, 0.0}, // LP
        {0.0, 0.0, 1.0}, // HP
        {0.0, 1.0, 0.0}, // BP (k band: 0 dB at the centre)
        {1.0, 0.0, 1.0}, // NOTCH
    };
    const bool steep = slope_ == db24;
    for (int i = 0; i < 3; ++i) {
        target_[3 + i] = weights[mode_][i];
        target_[6 + i] = steep ? weights[mode_][i] : 1.0; // 12 dB: stage 2 is the input
    }
    // The dry: the input, one all-pass or two (see the class comment).
    double dry[3] = {1.0, 0.0, 0.0};
    if (mode_ == low_pass || mode_ == high_pass) {
        dry[0] = 0.0;
        if (steep) {
            dry[2] = 1.0;
        } else {
            dry[1] = mode_ == low_pass ? 1.0 : -1.0;
        }
    }
    for (int i = 0; i < 3; ++i) {
        target_[9 + i] = dry[i];
    }
    // The tail: the slowest stage's ring decays by 120 dB, at the lower of
    // the cutoff heard now and the one it glides to (envelope
    // exp(-pi f t / Q)).
    const double q = 1.0 / std::min(k1, steep ? k2 : k1);
    const double low = state_.primed ? std::min(hz, std::exp2(state_.glide[0])) : hz;
    const double seconds = std::log(1e6) * q / (pi * low);
    tail_frames_ = static_cast<std::uint32_t>(std::ceil(seconds * rate_)) + chunk;
}

void FilterEffect::begin_chunk() noexcept
{
    State& s = state_;
    const bool first = !s.primed;
    if (first) {
        s.glide1 = target_; // after reset: at the settings, no glide
        s.glide = target_;
        s.primed = true;
    } else {
        for (int i = 0; i < n_values; ++i) {
            const double snap = i < 3 ? 1e-6 : 1e-4;
            s.glide1[i] = glide_to(s.glide1[i], target_[i], glide_a_, snap);
            s.glide[i] = glide_to(s.glide[i], s.glide1[i], glide_a_, snap);
        }
    }
    Values end = s.glide;
    end[0] = std::tan(pi * std::exp2(s.glide[0]) / rate_);
    end[1] = std::exp(s.glide[1]);
    end[2] = std::exp(s.glide[2]);
    if (first) {
        s.now = end;
    }
    constexpr double inv = 1.0 / static_cast<double>(chunk);
    for (int i = 0; i < n_values; ++i) {
        s.step[i] = (end[i] - s.now[i]) * inv;
    }
    s.end = end;
    s.left = chunk;
    // Stage 2 runs unless it is the input over the whole chunk; it starts
    // from silence when it comes back (its weights are the input's then).
    bool through = true;
    for (int i = 6; i < 9; ++i) {
        through = through && s.now[i] == 1.0 && end[i] == 1.0;
    }
    if (through) {
        s.s2[0][0] = s.s2[0][1] = s.s2[1][0] = s.s2[1][1] = 0.0;
    }
    s.stage2 = !through;
    // No denormals in long silences.
    flush_tiny(s.s1);
    flush_tiny(s.s2);
    flush_tiny(s.ap);
}

void FilterEffect::process(float* left, float* right, std::uint32_t frames) noexcept
{
    run<false>(left, right, nullptr, nullptr, frames);
    state_.dry_warm = false;
}

void FilterEffect::process_with_dry(float* left, float* right, float* dry_left, float* dry_right,
                                    std::uint32_t frames) noexcept
{
    if (!state_.dry_warm) {
        state_.ap[0][0] = state_.ap[0][1] = state_.ap[1][0] = state_.ap[1][1] = 0.0; // from silence
    }
    run<true>(left, right, dry_left, dry_right, frames);
    state_.dry_warm = true;
}

template <bool Dry>
void FilterEffect::run(float* left, float* right, [[maybe_unused]] float* dry_left,
                       [[maybe_unused]] float* dry_right, std::uint32_t frames) noexcept
{
    State& s = state_;
    float* const out[2] = {left, right};
    [[maybe_unused]] float* const dry[2] = {dry_left, dry_right};
    std::uint32_t done = 0;
    while (done < frames) {
        if (s.left == 0) {
            begin_chunk();
        }
        const std::uint32_t n = std::min(s.left, frames - done);
        const bool stage2 = s.stage2;
        Values v = s.now;
        for (int ch = 0; ch < 2; ++ch) {
            v = s.now;
            double a1 = s.s1[ch][0];
            double a2 = s.s1[ch][1];
            double b1 = s.s2[ch][0];
            double b2 = s.s2[ch][1];
            [[maybe_unused]] double z1 = s.ap[ch][0];
            [[maybe_unused]] double z2 = s.ap[ch][1];
            float* const o = out[ch];
            for (std::uint32_t i = done; i < done + n; ++i) {
                for (int j = 0; j < n_values; ++j) {
                    v[j] += s.step[j];
                }
                const double g = v[0];
                const double x = o[i];
                double y;
                {
                    const double k = v[1];
                    const double c1 = 1.0 / (1.0 + g * (g + k));
                    const double c2 = g * c1;
                    const double c3 = g * c2;
                    const double v3 = x - a2;
                    const double v1 = c1 * a1 + c2 * v3;
                    const double v2 = a2 + c2 * a1 + c3 * v3;
                    a1 = 2.0 * v1 - a1;
                    a2 = 2.0 * v2 - a2;
                    y = v[3] * v2 + v[4] * k * v1 + v[5] * (x - k * v1 - v2);
                }
                if (stage2) {
                    const double k = v[2];
                    const double c1 = 1.0 / (1.0 + g * (g + k));
                    const double c2 = g * c1;
                    const double c3 = g * c2;
                    const double v3 = y - b2;
                    const double v1 = c1 * b1 + c2 * v3;
                    const double v2 = b2 + c2 * b1 + c3 * v3;
                    b1 = 2.0 * v1 - b1;
                    b2 = 2.0 * v2 - b2;
                    y = v[6] * v2 + v[7] * k * v1 + v[8] * (y - k * v1 - v2);
                }
                o[i] = static_cast<float>(y);
                if constexpr (Dry) {
                    // First-order TPT all-passes at the cutoff: 2 LP - in.
                    const double ga = g / (1.0 + g);
                    const double d = dry[ch][i];
                    const double u1 = (d - z1) * ga;
                    const double l1 = u1 + z1;
                    z1 = l1 + u1;
                    const double ap1 = 2.0 * l1 - d;
                    const double u2 = (ap1 - z2) * ga;
                    const double l2 = u2 + z2;
                    z2 = l2 + u2;
                    const double ap2 = 2.0 * l2 - ap1;
                    dry[ch][i] = static_cast<float>(v[9] * d + v[10] * ap1 + v[11] * ap2);
                }
            }
            s.s1[ch][0] = a1;
            s.s1[ch][1] = a2;
            s.s2[ch][0] = b1;
            s.s2[ch][1] = b2;
            if constexpr (Dry) {
                s.ap[ch][0] = z1;
                s.ap[ch][1] = z2;
            }
        }
        s.now = v;
        done += n;
        s.left -= n;
        if (s.left == 0) {
            s.now = s.end; // land exactly on the chunk's coefficients
        }
    }
}

void FilterEffect::copy_state_from(const Effect& other) noexcept
{
    state_ = static_cast<const FilterEffect&>(other).state_;
}

} // namespace pun::engine

// ---- BITCRUSHER (issue #45) ----

namespace pun::engine {

float BitcrusherEffect::step(int bit_count) noexcept
{
    const int b = bit_count < min_bits ? min_bits : bit_count > max_bits ? max_bits : bit_count;
    return std::ldexp(1.0f, 1 - b);
}

float BitcrusherEffect::quantize(float x, int bit_count, float dither_steps) noexcept
{
    if (x == 0.0f) {
        return 0.0f; // digital silence stays silent
    }
    const int b = bit_count < min_bits ? min_bits : bit_count > max_bits ? max_bits : bit_count;
    // Powers of two: the scaling is exact, so the levels are exact multiples
    // of the step.
    const float levels = std::ldexp(1.0f, b - 1);
    return std::round(x * levels + dither_steps) * std::ldexp(1.0f, 1 - b);
}

void BitcrusherEffect::prepare(double sample_rate, std::uint32_t /*max_block*/)
{
    const double rate = sample_rate > 0.0 ? sample_rate : 48000.0;
    fade_frames_ = static_cast<std::uint32_t>(std::lround(bits_fade_seconds * rate));
    if (fade_frames_ == 0) {
        fade_frames_ = 1;
    }
    reset();
}

void BitcrusherEffect::reset() noexcept
{
    state_ = State{};
}

void BitcrusherEffect::set_params(const EffectParams& params) noexcept
{
    const auto& v = params.values;
    bits_target_ = min_bits + index_param(v[bits] - static_cast<float>(min_bits), max_bits - min_bits + 1, 8 - min_bits);
    factor_target_ = clamp_param(v[downsample], min_downsample, max_downsample, 4.0f);
    dither_target_ = index_param(v[dither], 2, 0) == 1 ? 1.0f : 0.0f;
}

std::uint32_t BitcrusherEffect::tail_frames() const noexcept
{
    const float f = std::max(state_.factor, factor_target_);
    return static_cast<std::uint32_t>(std::ceil(f)) - 1u;
}

void BitcrusherEffect::take(float l, float r, float dither_amount) noexcept
{
    State& s = state_;
    const float in[2] = {l, r};
    for (int ch = 0; ch < 2; ++ch) {
        float noise = 0.0f;
        if (dither_amount > 0.0f) {
            // TPDF: the difference of two uniform values, -1..1 step.
            float u[2];
            for (float& x : u) {
                s.rng ^= s.rng << 13;
                s.rng ^= s.rng >> 17;
                s.rng ^= s.rng << 5;
                x = static_cast<float>(s.rng >> 8) * (1.0f / 16777216.0f);
            }
            noise = (u[0] - u[1]) * dither_amount;
        }
        s.held[ch] = in[ch];
        s.noise[ch] = noise;
        s.q[ch] = quantize(in[ch], s.bits, noise);
        if (s.fade_left > 0) {
            s.q_old[ch] = quantize(in[ch], s.old_bits, noise);
        }
    }
}

void BitcrusherEffect::process(float* left, float* right, std::uint32_t frames) noexcept
{
    if (frames == 0) {
        return;
    }
    State& s = state_;
    if (!s.primed) {
        s.factor = factor_target_;
        s.dither = dither_target_;
        s.bits = bits_target_;
        s.old_bits = bits_target_;
        s.fade_left = 0;
        s.primed = true;
    } else if (bits_target_ != s.bits && s.fade_left == 0) {
        // A bits change: the held sample's old quantization fades to the new.
        s.old_bits = s.bits;
        s.bits = bits_target_;
        s.fade_left = fade_frames_;
        for (int ch = 0; ch < 2; ++ch) {
            s.q_old[ch] = s.q[ch];
            s.q[ch] = quantize(s.held[ch], s.bits, s.noise[ch]);
        }
    }

    const float f0 = s.factor;
    const float f1 = factor_target_;
    const float d0 = s.dither;
    const float d1 = dither_target_;
    const float per_frame = 1.0f / static_cast<float>(frames);
    const float inv_fade = 1.0f / static_cast<float>(fade_frames_);
    for (std::uint32_t i = 0; i < frames; ++i) {
        const bool last = i + 1 == frames;
        const float t = static_cast<float>(i + 1) * per_frame;
        const float f = last ? f1 : f0 + (f1 - f0) * t;
        if (s.take_next) {
            s.take_next = false;
            s.since = 0.0;
            take(left[i], right[i], last ? d1 : d0 + (d1 - d0) * t);
        } else if (s.since >= static_cast<double>(f)) {
            s.since -= static_cast<double>(f);
            if (s.since >= static_cast<double>(f)) {
                s.since = 0.0; // the factor fell below the time held: start afresh
            }
            take(left[i], right[i], last ? d1 : d0 + (d1 - d0) * t);
        }
        if (s.fade_left > 0) {
            const float w = static_cast<float>(s.fade_left) * inv_fade; // the old bits' weight
            left[i] = s.q[0] + (s.q_old[0] - s.q[0]) * w;
            right[i] = s.q[1] + (s.q_old[1] - s.q[1]) * w;
            --s.fade_left;
        } else {
            left[i] = s.q[0];
            right[i] = s.q[1];
        }
        s.since += 1.0;
    }
    s.factor = f1;
    s.dither = d1;
}

void BitcrusherEffect::copy_state_from(const Effect& other) noexcept
{
    state_ = static_cast<const BitcrusherEffect&>(other).state_;
}

} // namespace pun::engine
