// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/track_compressor.hpp>

#include <pun/engine/mod_params.hpp>

#include <algorithm>
#include <cmath>

namespace pun::engine {

namespace {

constexpr std::array<CompParamInfo, comp_param_count> infos{{
    {-60.0f, 0.0f, -18.0f, "Thresh", "dB"},
    {1.0f, 20.0f, 4.0f, "Ratio", ":1"},
    {0.1f, 100.0f, 10.0f, "Attack", "ms"},
    {5.0f, 2000.0f, 100.0f, "Release", "ms"},
    {0.0f, 24.0f, 0.0f, "Makeup", "dB"},
    {0.0f, 24.0f, 6.0f, "Knee", "dB"},
}};

constexpr float db_per_log2 = 6.02059991327962390f;   // 20 log10(2)
constexpr float log2_per_db = 0.166096404744368118f;  // log2(10) / 20
constexpr double flush_db = 1e-6;                     // a reduction below this is none

std::size_t index(CompParam p) noexcept
{
    return static_cast<std::size_t>(p);
}

float slope_of(float ratio) noexcept
{
    return 1.0f - 1.0f / ratio;
}

// The static curve with the slope already worked out (s = 1 - 1 / ratio).
float curve(float level_db, float threshold_db, float slope, float knee_db) noexcept
{
    const float d = level_db - threshold_db;
    if (2.0f * d <= -knee_db) {
        return 0.0f;
    }
    if (2.0f * d >= knee_db) {
        return slope * d;
    }
    const float q = d + 0.5f * knee_db;
    return slope * q * q / (2.0f * knee_db);
}

} // namespace

const CompParamInfo& comp_param_info(CompParam p) noexcept
{
    return infos[std::min(index(p), comp_param_count - 1)];
}

float comp_gain_reduction_db(float level_db, float threshold_db, float ratio, float knee_db) noexcept
{
    return curve(level_db, threshold_db, slope_of(std::max(ratio, 1.0f)), std::max(knee_db, 0.0f));
}

float comp_auto_makeup_db(float threshold_db, float ratio) noexcept
{
    return slope_of(std::max(ratio, 1.0f)) * -threshold_db;
}

TrackCompressor::TrackCompressor() noexcept
{
    for (std::size_t i = 0; i < comp_param_count; ++i) {
        params_[i].store(infos[i].def, std::memory_order_relaxed);
        seen_[i] = infos[i].def;
    }
}

bool TrackCompressor::set_param(CompParam p, float value) noexcept
{
    if (index(p) >= comp_param_count || !(value == value)) {
        return false;
    }
    const CompParamInfo& info = infos[index(p)];
    params_[index(p)].store(std::clamp(value, info.min, info.max), std::memory_order_relaxed);
    return true;
}

TrackCompressorStatus TrackCompressor::status() const noexcept
{
    TrackCompressorStatus s;
    s.on = on();
    s.auto_makeup = auto_makeup();
    for (std::size_t i = 0; i < comp_param_count; ++i) {
        s.params[i] = params_[i].load(std::memory_order_relaxed);
    }
    s.makeup_applied_db = s.auto_makeup ? comp_auto_makeup_db(s.params[index(CompParam::threshold)],
                                                              s.params[index(CompParam::ratio)])
                                        : s.params[index(CompParam::makeup)];
    return s;
}

float TrackCompressor::makeup_target() const noexcept
{
    return seen_auto_ ? comp_auto_makeup_db(seen_[index(CompParam::threshold)], seen_[index(CompParam::ratio)])
                      : seen_[index(CompParam::makeup)];
}

namespace {

double coefficient(float ms, double rate) noexcept
{
    return std::exp(-1.0 / (static_cast<double>(ms) * 0.001 * rate));
}

} // namespace

void TrackCompressor::prepare(double sample_rate, std::uint32_t ramp_frames) noexcept
{
    rate_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    ramp_frames_ = std::max<std::uint32_t>(ramp_frames, 1);
    running_ = false;
    gr_ = 0.0;
    gr_max_ = 0.0;
    posted_gr_ = false;
    wet_.jump(0.0f);
    pick_up(); // ON: running from the next block, settled
    wet_.jump(running_ ? 1.0f : 0.0f);
}

float TrackCompressor::effective(std::size_t i) const noexcept
{
    const float v = params_[i].load(std::memory_order_relaxed);
    return mod_ != nullptr ? mod_effective(*comp_mod_spec(i), v, mod_[i]) : v;
}

void TrackCompressor::pick_up() noexcept
{
    const bool on = on_.load(std::memory_order_relaxed);
    if (!running_) {
        if (!on) {
            return; // nothing runs; the settings are picked up when it is turned on
        }
        // Turned on from fully off: the current settings, no ramps, no
        // reduction yet; fade in.
        running_ = true;
        for (std::size_t i = 0; i < comp_param_count; ++i) {
            seen_[i] = effective(i);
        }
        seen_auto_ = auto_.load(std::memory_order_relaxed);
        threshold_.jump(seen_[index(CompParam::threshold)]);
        slope_.jump(slope_of(seen_[index(CompParam::ratio)]));
        knee_.jump(seen_[index(CompParam::knee)]);
        makeup_.jump(makeup_target());
        attack_coef_ = coefficient(seen_[index(CompParam::attack)], rate_);
        release_coef_ = coefficient(seen_[index(CompParam::release)], rate_);
        gr_ = 0.0;
        wet_.jump(0.0f);
        wet_.go(1.0f, ramp_frames_);
        return;
    }
    wet_.go(on ? 1.0f : 0.0f, ramp_frames_);
    for (std::size_t i = 0; i < comp_param_count; ++i) {
        const float v = effective(i);
        if (v == seen_[i]) {
            continue;
        }
        seen_[i] = v;
        switch (static_cast<CompParam>(i)) {
        case CompParam::threshold:
            threshold_.go(v, ramp_frames_);
            break;
        case CompParam::ratio:
            slope_.go(slope_of(v), ramp_frames_);
            break;
        case CompParam::knee:
            knee_.go(v, ramp_frames_);
            break;
        case CompParam::attack:
            attack_coef_ = coefficient(v, rate_);
            break;
        case CompParam::release:
            release_coef_ = coefficient(v, rate_);
            break;
        case CompParam::makeup:
            break; // below
        }
    }
    seen_auto_ = auto_.load(std::memory_order_relaxed);
    makeup_.go(makeup_target(), ramp_frames_);
}

void TrackCompressor::copy_state_from(const TrackCompressor& other) noexcept
{
    on_.store(other.on(), std::memory_order_relaxed);
    auto_.store(other.auto_makeup(), std::memory_order_relaxed);
    for (std::size_t i = 0; i < comp_param_count; ++i) {
        params_[i].store(other.params_[i].load(std::memory_order_relaxed), std::memory_order_relaxed);
    }
    rate_ = other.rate_;
    ramp_frames_ = other.ramp_frames_;
    running_ = other.running_;
    seen_auto_ = other.seen_auto_;
    seen_ = other.seen_;
    threshold_ = other.threshold_;
    slope_ = other.slope_;
    knee_ = other.knee_;
    makeup_ = other.makeup_;
    wet_ = other.wet_;
    attack_coef_ = other.attack_coef_;
    release_coef_ = other.release_coef_;
    gr_ = other.gr_;
    gr_max_ = other.gr_max_;
    posted_gr_ = other.posted_gr_;
}

void TrackCompressor::process(float* left, float* right, std::uint32_t frames, bool has_input, const float* mod,
                              const float* key_left, const float* key_right) noexcept
{
    mod_ = mod;
    pick_up();
    mod_ = nullptr;
    if (!running_ || frames == 0) {
        return;
    }
    // The detector's input: the key, or the bus itself.
    const float* const kl = key_left != nullptr ? key_left : left;
    const float* const kr = key_right != nullptr ? key_right : right;

    if (has_input) {
        const bool ramping = !threshold_.settled() || !slope_.settled() || !knee_.settled() || !makeup_.settled();
        const bool fading = !wet_.settled();
        // Below the knee's lower edge (the lowest it reaches in this block)
        // there is no reduction to compute: no log.
        const float low_db = std::min(threshold_.value, threshold_.target) - 0.5f * std::max(knee_.value, knee_.target);
        const float floor = std::exp2(low_db * log2_per_db);
        float t = threshold_.target;
        float s = slope_.target;
        float w = knee_.target;
        float m = makeup_.target;
        const float settled_gain = std::exp2(m * log2_per_db); // the makeup alone (exactly 1 at 0 dB)
        const double att = attack_coef_;
        const double rel = release_coef_;
        double gr = gr_;
        double gr_max = gr_max_;
        for (std::uint32_t i = 0; i < frames; ++i) {
            if (ramping) {
                t = threshold_.at(i);
                s = slope_.at(i);
                w = knee_.at(i);
                m = makeup_.at(i);
            }
            const float al = std::fabs(kl[i]);
            const float ar = std::fabs(kr[i]);
            const float x = al > ar ? al : ar;
            const double target = x > floor ? static_cast<double>(curve(db_per_log2 * std::log2(x), t, s, w)) : 0.0;
            gr = target + (target > gr ? att : rel) * (gr - target);
            if (gr < flush_db) {
                gr = 0.0;
            }
            gr_max = gr > gr_max ? gr : gr_max;
            float g = gr == 0.0 && !ramping ? settled_gain
                                            : std::exp2((m - static_cast<float>(gr)) * log2_per_db);
            if (fading) {
                g = 1.0f + wet_.at(i) * (g - 1.0f);
            }
            left[i] *= g;
            right[i] *= g;
        }
        gr_ = gr;
        gr_max_ = gr_max;
    } else if (gr_ > 0.0) {
        // Silence: the target is 0, the reduction releases.
        gr_ *= std::pow(release_coef_, static_cast<double>(frames));
        if (gr_ < flush_db) {
            gr_ = 0.0;
        }
    }

    threshold_.advance(frames);
    slope_.advance(frames);
    knee_.advance(frames);
    makeup_.advance(frames);
    wet_.advance(frames);
    if (wet_.settled() && wet_.value == 0.0f) { // OFF and faded out: rests, bit-exact
        running_ = false;
        gr_ = 0.0;
    }
}

bool TrackCompressor::take_meter(float& max_db, float& now_db) noexcept
{
    const bool reduced = gr_max_ > comp_gr_meter_floor_db;
    max_db = reduced ? static_cast<float>(gr_max_) : 0.0f;
    now_db = reduced && gr_ > comp_gr_meter_floor_db ? static_cast<float>(gr_) : 0.0f;
    const bool post = reduced || posted_gr_;
    posted_gr_ = reduced;
    gr_max_ = gr_; // the next window starts from the reduction now
    return post;
}

} // namespace pun::engine
