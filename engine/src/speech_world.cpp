// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// MODE WORLD (issue #420): a speech's WORLD analysis and a note's place in
// it. See speech_world.hpp.

#include <pun/engine/speech_world.hpp>

#include <pun/world/world.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace pun::engine {

namespace {

double median_of(std::vector<double>& v, double otherwise)
{
    if (v.empty()) {
        return otherwise;
    }
    const auto mid = v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2);
    std::nth_element(v.begin(), mid, v.end());
    return *mid;
}

} // namespace

std::shared_ptr<const SpeechWorld> SpeechWorld::analyse(const SpeechAudio& speech)
{
    auto w = std::shared_ptr<SpeechWorld>(new SpeechWorld());
    const Sample& sample = speech.sample();
    const std::span<const SpeechSyllable> syllables = speech.syllables();
    w->rate_ = sample.sample_rate();
    w->hop_ = std::max(w->rate_ * frame_seconds, 1.0);
    w->middles_.assign(syllables.size(), 60.0);
    w->vowels_.assign(syllables.size(), Vowel{});
    const std::int64_t frames = sample.frames();
    if (frames < 2 || !(w->rate_ > 0.0) || w->rate_ > max_rate) {
        return w;
    }
    const float* x = sample.channel(0);

    world::AnalysisOptions options;
    options.frame_period_ms = frame_seconds * 1000.0;
    options.pitch = world::PitchMethod::dio;
    for (const SpeechSyllable& s : syllables) {
        if (s.vowel_end > s.vowel_start) {
            options.voiced_spans.emplace_back(static_cast<std::size_t>(s.vowel_start), static_cast<std::size_t>(s.vowel_end));
        }
    }
    const world::Analysis a = world::analyse(x, static_cast<std::size_t>(frames), w->rate_, options);
    if (a.fft_size != fft_size || a.frames() < 2) {
        return w;
    }

    // The voice's own pitch, as WORLD sings it (the vowels filled).
    w->semitones_.resize(a.frames());
    std::vector<double> all;
    for (std::size_t f = 0; f < a.frames(); ++f) {
        const double hz = a.f0[f];
        if (hz > 0.0) {
            const double s = 69.0 + 12.0 * std::log2(hz / 440.0);
            w->semitones_[f] = static_cast<float>(s);
            all.push_back(s);
        } else {
            w->semitones_[f] = std::numeric_limits<float>::quiet_NaN();
        }
    }
    w->middle_ = median_of(all, 60.0);

    const double hop = w->hop_;
    for (std::size_t i = 0; i < syllables.size(); ++i) {
        const SpeechSyllable& s = syllables[i];
        // Its pitch's middle, over the vowel.
        std::vector<double> in;
        const auto first = static_cast<std::size_t>(std::max(0.0, std::floor(static_cast<double>(s.vowel_start) / hop)));
        const auto last = std::min(static_cast<std::size_t>(std::ceil(static_cast<double>(s.vowel_end) / hop)), a.frames());
        for (std::size_t f = first; f < last; ++f) {
            if (!std::isnan(w->semitones_[f])) {
                in.push_back(static_cast<double>(w->semitones_[f]));
            }
        }
        w->middles_[i] = median_of(in, w->middle_);

        // Its sounding part: the 5 ms windows within sounding_db of the
        // loudest (not the silence before a k, t or p), and its steady part.
        const auto window = static_cast<std::int64_t>(std::max(1.0, std::round(hop)));
        std::vector<double> levels;
        for (std::int64_t at = s.vowel_start; at + window <= std::min(s.vowel_end, frames); at += window) {
            double sum = 0.0;
            for (std::int64_t j = at; j < at + window; ++j) {
                sum += static_cast<double>(x[j]) * static_cast<double>(x[j]);
            }
            levels.push_back(sum / static_cast<double>(window));
        }
        if (levels.empty()) {
            continue;
        }
        const double loudest = *std::max_element(levels.begin(), levels.end());
        if (!(loudest > 0.0)) {
            continue;
        }
        const double sounding = loudest * std::pow(10.0, -sounding_db / 10.0);
        const double steady = loudest * std::pow(10.0, -arrived_db / 10.0);
        std::size_t lo = levels.size();
        std::size_t hi = 0;
        std::size_t steady_lo = levels.size();
        std::size_t steady_hi = 0;
        for (std::size_t k = 0; k < levels.size(); ++k) {
            if (levels[k] >= sounding) {
                lo = std::min(lo, k);
                hi = k;
            }
            if (levels[k] >= steady) {
                steady_lo = std::min(steady_lo, k);
                steady_hi = k;
            }
        }
        const auto at = [&](std::size_t k, double part) {
            return static_cast<double>(s.vowel_start) + (static_cast<double>(k) + part) * static_cast<double>(window);
        };
        Vowel& v = w->vowels_[i];
        v.from = at(lo, 0.0);
        v.to = at(hi, 1.0);
        v.steady_from = at(steady_lo, 0.5);
        v.steady_to = at(steady_hi, 0.5);
    }
    w->data_ = world::prepare(a);
    return w;
}

std::size_t SpeechWorld::bytes() const noexcept
{
    return sizeof(SpeechWorld) + (data_ != nullptr ? data_->bytes() : 0) + semitones_.size() * sizeof(float) +
           middles_.size() * sizeof(double) + vowels_.size() * sizeof(Vowel);
}

// ---- WorldReader --------------------------------------------------------------

bool WorldReader::start(const SpeechAudio& forward, const SpeechWorld& world, SpeechWords words,
                        std::uint32_t syllable, bool reverse) noexcept
{
    *this = WorldReader{};
    world_ = &world;
    syllables_ = forward.syllables();
    reversed_ = reverse;
    loops_ = words == SpeechWords::phrase_loop;
    rate_ = world.rate();
    hop_ = world.hop();
    from_ = 0.0;
    to_ = static_cast<double>(forward.sample().frames());
    if (words == SpeechWords::syllables) {
        const std::size_t count = syllables_.size();
        if (count == 0) {
            return false;
        }
        said_ = static_cast<std::int32_t>(syllable % count);
        const SpeechSyllable& s = syllables_[static_cast<std::size_t>(said_)];
        from_ = static_cast<double>(s.start);
        to_ = static_cast<double>(s.end);
        const SpeechWorld::Vowel& v = world.vowel(static_cast<std::size_t>(said_));
        if (v.on()) {
            const auto read = [&](double at) { return reverse ? to_ - at : at - from_; };
            ua_ = std::clamp(reverse ? read(v.to) : read(v.from), 0.0, to_ - from_);
            ub_ = std::clamp(reverse ? read(v.from) : read(v.to), ua_, to_ - from_);
            arrived_ = std::clamp(reverse ? read(v.steady_from) : read(v.steady_to), ua_, ub_);
            stretch_ = ub_ > ua_;
        }
        start_fade_ = std::min(rate_ * start_seconds, (to_ - from_) / 4.0);
        tail_ = (to_ - from_) - ub_ >= rate_ * tail_seconds;
    }
    length_ = to_ - from_;
    end_fade_ = std::max(std::min(rate_ * end_seconds, length_ / 4.0), 1.0);
    loop_fade_ = end_fade_;
    if (stretch_) {
        // Live: to where the vowel has arrived, over live_seconds, then held.
        stop_ = arrived_ > ua_ ? arrived_ : ub_;
        const double spoken = (stop_ - ua_) / rate_;
        pace_ = spoken > 0.0 ? spoken / std::max(live_seconds, spoken) : 1.0;
    }
    return length_ > 0.0;
}

void WorldReader::spread_over(double seconds) noexcept
{
    if (!stretch_ || !(seconds > 0.0)) {
        return;
    }
    stop_ = ub_;
    const double spoken = (ub_ - ua_) / rate_;
    pace_ = spoken / std::max(seconds, spoken);
}

double WorldReader::end_with(double seconds) noexcept
{
    if (!stretch_ || !(seconds > 0.0)) {
        return -1.0;
    }
    const double closing = tail_ ? jump_seconds + (length_ - ub_) / rate_ : 0.0;
    const double onset = ua_ / rate_;
    const double close_at = std::max(seconds - closing, onset + least_vowel_seconds);
    spread_over(close_at - onset);
    return tail_ ? close_at : -1.0;
}

bool WorldReader::release() noexcept
{
    if (leaving_) {
        return true;
    }
    if (!stretch_ || u_ < ua_ || !tail_) {
        return false; // the note's release ends it (or the vowel goes on through it)
    }
    leaving_ = true;
    frozen_ = false;
    jump_pace_ = std::max(1.0, (ub_ - u_) / (rate_ * jump_seconds));
    return true;
}

bool WorldReader::advance(double frames) noexcept
{
    bool wrapped = false;
    spoken_ += frames;
    double left = frames;
    for (int guard = 0; left > 0.0 && !done_ && guard < 8; ++guard) {
        double pace = 1.0;
        double until = length_;
        if (stretch_ && leaving_) {
            if (u_ < ub_) {
                pace = jump_pace_;
                until = ub_;
            }
        } else if (stretch_) {
            if (u_ < ua_) {
                until = ua_;
            } else if (!frozen_ && u_ < stop_) {
                pace = pace_;
                until = stop_;
            } else {
                frozen_ = true; // held where the vowel has arrived
                return wrapped;
            }
        }
        const double step = left * pace;
        if (u_ + step < until) {
            u_ += step;
            break;
        }
        left -= (until - u_) / pace;
        u_ = until;
        if (until >= length_) {
            if (loops_ && length_ > 2.0 * (end_fade_ + loop_fade_)) {
                u_ = 0.0;
                wrapped_ = true;
                wrapped = true;
            } else {
                done_ = true;
            }
        }
    }
    return wrapped;
}

float WorldReader::gain() const noexcept
{
    double g = 1.0;
    if (u_ < start_fade_) {
        g *= u_ / start_fade_;
    }
    if (wrapped_ && u_ < loop_fade_) {
        g *= u_ / loop_fade_;
    }
    if (const double left = length_ - u_; left < end_fade_) {
        g *= std::max(left, 0.0) / end_fade_;
    }
    return static_cast<float>(g);
}

float WorldReader::vowel() const noexcept
{
    constexpr double ramp_seconds = 0.020; // as SpeechReader's
    if (syllables_.empty()) {
        return 0.0f;
    }
    const double at = place();
    const SpeechSyllable* s = nullptr;
    if (said_ >= 0) {
        s = &syllables_[static_cast<std::size_t>(said_)];
    } else {
        const auto it = std::partition_point(syllables_.begin(), syllables_.end(), [at](const SpeechSyllable& x) {
            return static_cast<double>(x.start) <= at;
        });
        if (it == syllables_.begin()) {
            return 0.0f;
        }
        s = &*(it - 1);
    }
    const double ramp = std::max(rate_ * ramp_seconds, 1.0);
    const double begin = reversed_ ? static_cast<double>(s->vowel_end) - at : at - static_cast<double>(s->vowel_start);
    const double end = reversed_ ? at - static_cast<double>(s->vowel_start) : static_cast<double>(s->vowel_end) - at;
    const double in = begin / ramp;
    const double out = holding() ? 1.0 : end / ramp;
    return static_cast<float>(std::clamp(std::min(in, out), 0.0, 1.0));
}

} // namespace pun::engine
