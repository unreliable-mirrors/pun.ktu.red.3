#include <pun/engine/voice_pool.hpp>

#include <algorithm>
#include <cmath>

namespace pun::engine {

VoicePool::VoicePool(std::size_t voices, std::size_t fade_slots)
    : voices_(std::max<std::size_t>(voices, 1)),
      slots_(std::max<std::size_t>(voices, 1) + fade_slots)
{
    slots_array_ = std::make_unique<Voice[]>(slots_);
    finished_ = std::make_unique<std::int64_t[]>(voices_);
}

void VoicePool::prepare(double sample_rate) noexcept
{
    sample_rate_ = sample_rate;
    declick_frames_ = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::lround(sample_rate * 0.001)));
    inv_declick_ = 1.0 / static_cast<double>(declick_frames_);
    steals_ = 0;
    fade_cuts_ = 0;
    reset();
}

void VoicePool::reset() noexcept
{
    for (std::size_t i = 0; i < slots_; ++i) {
        slots_array_[i] = Voice{};
    }
    active_ = 0;
    finished_count_ = 0;
    next_serial_ = 0;
}

void VoicePool::free_slot(Voice& v) noexcept
{
    v.envelope.reset();
    v.sample = nullptr;
    v.owner = nullptr;
}

bool VoicePool::note_on(const SamplerZone& zone, const void* owner, std::uint8_t note, float velocity,
                        std::int64_t now) noexcept
{
    if (note > 127) {
        return false;
    }
    if (!(velocity > 0.0f)) {
        note_off(note);
        return false;
    }
    const Sample* sample = zone.sample.get();
    if (sample == nullptr) {
        return false;
    }

    std::size_t slot = voices_;
    for (std::size_t i = 0; i < voices_; ++i) {
        if (slots_array_[i].envelope.idle()) {
            slot = i;
            break;
        }
    }
    if (slot == voices_) {
        slot = choose_victim();
        Voice& victim = slots_array_[slot];
        if (slots_ > voices_) {
            Voice& fading = slots_array_[free_fade_slot()];
            fading = victim;
            fading.envelope.fade(declick_frames_);
            if (fading.envelope.idle()) {
                free_slot(fading);
            }
        }
        free_slot(victim);
        --active_;
        ++steals_;
    }

    Voice& v = slots_array_[slot];
    const double semitones =
        static_cast<double>(note) - static_cast<double>(zone.root_key) + zone.fine_tune_cents / 100.0;
    v.sample = sample;
    v.owner = owner;
    v.rate = std::exp2(semitones / 12.0) * (sample->sample_rate() / sample_rate_);
    v.inv_abs_rate = 1.0 / std::fabs(v.rate);
    v.position = v.rate >= 0.0 ? 0.0 : static_cast<double>(sample->frames() - 1);
    v.velocity = std::min(velocity, 1.0f);
    v.note = note;
    v.resampler = zone.resampler;
    v.linear.reset();
    v.serial = next_serial_++;
    v.start_time = now;
    v.frames_played = 0;
    v.envelope.start(zone.amp, sample_rate_);
    if (v.envelope.idle()) { // e.g. attack 0, decay 0, sustain 0: nothing to play
        free_slot(v);
        return true;
    }
    ++active_;
    return true;
}

void VoicePool::note_off(std::uint8_t note) noexcept
{
    for (std::size_t i = 0; i < voices_; ++i) {
        Voice& v = slots_array_[i];
        if (v.note == note && v.envelope.held()) {
            v.envelope.release();
            if (v.envelope.idle()) { // release time 0
                free_slot(v);
                --active_;
            }
        }
    }
}

std::size_t VoicePool::choose_victim() const noexcept
{
    // 1. The quietest released voice (ties: the oldest).
    std::size_t best = voices_;
    float best_level = 0.0f;
    for (std::size_t i = 0; i < voices_; ++i) {
        const Voice& v = slots_array_[i];
        if (v.envelope.stage() != AmpEnvelope::Stage::release) {
            continue;
        }
        const float level = v.envelope.level() * v.velocity;
        if (best == voices_ || level < best_level ||
            (level == best_level && v.serial < slots_array_[best].serial)) {
            best = i;
            best_level = level;
        }
    }
    if (best != voices_) {
        return best;
    }
    // 2. The oldest voice.
    best = 0;
    for (std::size_t i = 1; i < voices_; ++i) {
        if (slots_array_[i].serial < slots_array_[best].serial) {
            best = i;
        }
    }
    return best;
}

std::size_t VoicePool::free_fade_slot() noexcept
{
    std::size_t best = voices_;
    float best_level = 0.0f;
    for (std::size_t i = voices_; i < slots_; ++i) {
        const Voice& v = slots_array_[i];
        if (v.envelope.idle()) {
            return i;
        }
        const float level = v.envelope.level() * v.velocity;
        if (i == voices_ || level < best_level) {
            best = i;
            best_level = level;
        }
    }
    ++fade_cuts_;
    return best;
}

bool VoicePool::uses(const void* owner) const noexcept
{
    for (std::size_t i = 0; i < slots_; ++i) {
        if (slots_array_[i].owner == owner && !slots_array_[i].envelope.idle()) {
            return true;
        }
    }
    return false;
}

VoiceInfo VoicePool::info(std::size_t slot) const noexcept
{
    if (slot >= slots_) {
        return {};
    }
    const Voice& v = slots_array_[slot];
    VoiceInfo info;
    info.stage = v.envelope.stage();
    info.note = v.note;
    info.velocity = v.velocity;
    info.envelope_level = v.envelope.level();
    info.start_time = v.start_time;
    info.frames_played = v.frames_played;
    info.position = v.position;
    info.rate = v.rate;
    info.sample = v.sample;
    info.owner = v.owner;
    return info;
}

template <Resampler R, bool Stereo>
std::uint32_t VoicePool::render_voice(Voice& v, R& resampler, float* left, float* right,
                                      std::uint32_t frames) noexcept
{
    const Sample& sample = *v.sample;
    const float* c0 = sample.channel(0);
    const float* c1 = sample.channel(1);
    // Playable positions are (-1, frames): the last frame interpolates
    // towards the trailing guard zero (the first one, in reverse, towards
    // the leading one).
    const double end = static_cast<double>(sample.frames());
    const double declick = static_cast<double>(declick_frames_);
    const double rate = v.rate;
    double position = v.position;

    std::uint32_t ended = still_sounding;
    std::uint32_t i = 0;
    for (; i < frames; ++i) {
        const float env = v.envelope.next();
        if (v.envelope.idle()) { // the release or fade landed on 0: this frame is silent
            ended = i;
            break;
        }
        // Short fade as the sample runs out, so a sample that does not end
        // at zero doesn't click. `remaining`: output frames left.
        const double distance = rate >= 0.0 ? end - position : position + 1.0;
        const double remaining = distance * v.inv_abs_rate;
        float gain = env * v.velocity;
        if (remaining < declick) {
            gain *= static_cast<float>(remaining * inv_declick_);
        }
        const float l = resampler.read(c0, position, rate);
        if constexpr (Stereo) {
            left[i] += l * gain;
            right[i] += resampler.read(c1, position, rate) * gain;
        } else {
            const float s = l * gain;
            left[i] += s;
            right[i] += s;
        }
        position += rate;
        if (position >= end || position <= -1.0) {
            ended = i + 1;
            ++i;
            break;
        }
    }
    v.position = position;
    v.frames_played += i;
    return ended;
}

std::uint32_t VoicePool::render_voice(Voice& v, float* left, float* right, std::uint32_t frames) noexcept
{
    switch (v.resampler) {
    case ResamplerKind::linear:
        return v.sample->channel_count() == 2 ? render_voice<LinearResampler, true>(v, v.linear, left, right, frames)
                                              : render_voice<LinearResampler, false>(v, v.linear, left, right, frames);
    }
    return 0;
}

void VoicePool::render(float* left, float* right, std::uint32_t frames, std::int64_t start) noexcept
{
    finished_count_ = 0;
    for (std::size_t s = 0; s < slots_; ++s) {
        Voice& v = slots_array_[s];
        if (v.envelope.idle()) {
            continue;
        }
        const std::uint32_t ended = render_voice(v, left, right, frames);
        if (ended == still_sounding) {
            continue;
        }
        free_slot(v);
        if (s < voices_) {
            --active_;
            // Keep finished_ sorted ascending (insertion; at most voices_ entries).
            const std::int64_t t = start + ended;
            std::size_t j = finished_count_++;
            while (j > 0 && finished_[j - 1] > t) {
                finished_[j] = finished_[j - 1];
                --j;
            }
            finished_[j] = t;
        }
    }
}

} // namespace pun::engine
