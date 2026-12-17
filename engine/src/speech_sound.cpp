// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/speech_sound.hpp>

#include <pun/engine/set_state.hpp>

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace pun::engine {

void cut_text(std::string& text, std::size_t max_bytes)
{
    if (text.size() <= max_bytes) {
        return;
    }
    std::size_t cut = max_bytes;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0u) == 0x80u) {
        --cut;
    }
    text.resize(cut);
}

void clamp_speech(SpeechSettings& s)
{
    const SpeechSettings d;
    if (s.words != SpeechWords::syllables && s.words != SpeechWords::phrase && s.words != SpeechWords::phrase_loop) {
        s.words = d.words;
    }
    if (s.mode != SpeechMode::tune && s.mode != SpeechMode::robot && s.mode != SpeechMode::world) {
        s.mode = d.mode;
    }
    cut_text(s.voice, SpeechSettings::max_name_bytes);
    cut_text(s.language, SpeechSettings::max_name_bytes);
    if (s.voice.empty()) {
        s.voice = d.voice;
    }
    if (s.language.empty()) {
        s.language = d.language;
    }
    s.words_per_minute = std::clamp(s.words_per_minute, SpeechSettings::min_words_per_minute,
                                    SpeechSettings::max_words_per_minute);
    cut_text(s.text, SpeechSettings::max_text_bytes);
}

void clamp_speech_controls(SpeechControls& c) noexcept
{
    c.correct_ms = std::isfinite(c.correct_ms) ? std::clamp(c.correct_ms, 0.0, SpeechControls::max_correct_ms) : 0.0;
    c.bands = std::clamp(c.bands, SpeechControls::min_bands, SpeechControls::max_bands); // issue #352
    c.shift = std::isfinite(c.shift) ? std::clamp(c.shift, -SpeechControls::max_shift, SpeechControls::max_shift) : 0.0;
    c.blend = std::isfinite(c.blend) ? std::clamp(c.blend, 0.0, 1.0) : 0.0;
    // Issue #413: the pitch movement.
    const auto in = [](double v, double lo, double hi, double otherwise) noexcept {
        return std::isfinite(v) ? std::clamp(v, lo, hi) : otherwise;
    };
    c.vibrato = in(c.vibrato, 0.0, SpeechControls::max_vibrato, 0.0);
    c.vib_rate = in(c.vib_rate, SpeechControls::min_vib_rate, SpeechControls::max_vib_rate,
                    SpeechControls::default_vib_rate);
    c.vib_delay_ms = in(c.vib_delay_ms, 0.0, SpeechControls::max_vib_delay_ms, SpeechControls::default_vib_delay_ms);
    c.drift = in(c.drift, 0.0, SpeechControls::max_drift, 0.0);
    c.scoop_ms = in(c.scoop_ms, 0.0, SpeechControls::max_scoop_ms, 0.0);
    c.bright = in(c.bright, 0.0, 1.0, 0.0); // issue #417
    c.breath = in(c.breath, 0.0, 1.0, 0.0);
    c.early = in(c.early, 0.0, 1.0, 0.0); // issue #416
}

SpeechRequest speech_request(const SpeechSettings& s, std::string text)
{
    return {s.voice, s.language, s.words_per_minute, std::move(text)};
}

bool same_voice(const SpeechSettings& a, const SpeechSettings& b) noexcept
{
    return a.voice == b.voice && a.language == b.language && a.words_per_minute == b.words_per_minute;
}

bool same_voice(const SpeechSettings& a, const SpeechRequest& b) noexcept
{
    return a.voice == b.voice && a.language == b.language && a.words_per_minute == b.words_per_minute;
}

std::uint64_t speech_text_id(std::string_view text) noexcept
{
    if (text.find_first_not_of(" \t\r\n\v\f") == std::string_view::npos) {
        return 0;
    }
    std::uint64_t h = 14695981039346656037ull; // FNV-1a
    for (const char c : text) {
        h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ull;
    }
    return h != 0 ? h : 1;
}

namespace {

// How alike the `n` frames before a and before b are, -1 to 1, reading every
// `stride`-th.
double likeness(const float* x, std::int64_t a, std::int64_t b, std::int64_t n, std::int64_t stride) noexcept
{
    double ab = 0.0;
    double aa = 0.0;
    double bb = 0.0;
    for (std::int64_t i = 1; i <= n; i += stride) {
        const double p = static_cast<double>(x[a - i]);
        const double q = static_cast<double>(x[b - i]);
        ab += p * q;
        aa += p * p;
        bb += q * q;
    }
    const double e = std::sqrt(aa * bb);
    return e > 1e-12 ? ab / e : 0.0;
}

// The part of a vowel that sounds (issue #364): the stretch round its loudest
// place where the level stays within 6 dB of the vowel's own (9 dB where that
// is very short). The marks of a vowel can hold more: the silence before a k
// or t, the breath after one, a fade.
struct Sounding {
    std::int64_t from = 0;
    std::int64_t to = 0;
    std::vector<double> energy; // summed up to each frame from the vowel's start: one more than its frames
    double loudest = 0.0;       // the mean square at the loudest place
    double usual = 0.0;         // that of all that sounds
    double period = 0.0;        // of the voice there, in frames; 0: no pitch found
};

Sounding find_sounding(const Sample& sample, const SpeechSyllable& s, const SpeechPitch& pitch)
{
    Sounding out;
    const std::int64_t length = s.vowel_end - s.vowel_start;
    const float* x = sample.channel(0) + s.vowel_start;
    out.energy.reserve(static_cast<std::size_t>(length) + 1);
    out.energy.push_back(0.0);
    for (std::int64_t i = 0; i < length; ++i) {
        out.energy.push_back(out.energy.back() + static_cast<double>(x[i]) * static_cast<double>(x[i]));
    }
    // The vowel's longest voiced part, where there is a useful one.
    std::int64_t lo = 0;
    std::int64_t hi = length;
    const double rate = sample.sample_rate();
    double longest = std::min(rate * 0.020, static_cast<double>(length) * 0.5);
    for (const SpeechPitch::Voiced& v : pitch.voiced()) {
        const double from = std::max(v.from - static_cast<double>(s.vowel_start), 0.0);
        const double to = std::min(v.to - static_cast<double>(s.vowel_start), static_cast<double>(length));
        if (to - from > longest) {
            longest = to - from;
            lo = static_cast<std::int64_t>(std::ceil(from));
            hi = static_cast<std::int64_t>(to);
            const std::span<const SpeechPitch::Mark> marks = pitch.marks().subspan(v.first, v.count);
            const auto middle = static_cast<double>(s.vowel_start) + 0.5 * (from + to);
            const auto m = std::lower_bound(marks.begin(), marks.end(), middle * pitch.scale(),
                                            [](const SpeechPitch::Mark& a, double at) { return static_cast<double>(a.at) < at; });
            out.period = static_cast<double>(m != marks.end() ? m->period : marks.back().period);
        }
    }
    // The level over 12 ms, at least a period of a low voice.
    const std::int64_t window = std::clamp<std::int64_t>(std::llround(rate * 0.012), 1, hi - lo);
    const auto level = [&](std::int64_t from) {
        return (out.energy[static_cast<std::size_t>(from + window)] - out.energy[static_cast<std::size_t>(from)]) /
               static_cast<double>(window);
    };
    std::int64_t loudest = lo;
    for (std::int64_t i = lo; i + window <= hi; ++i) {
        if (const double l = level(i); l > out.loudest) {
            out.loudest = l;
            loudest = i;
        }
    }
    // The vowel's own level: that of all that sounds. The loudest place can
    // stand far over it, where a harmonic meets a formant.
    double sum = 0.0;
    std::int64_t count = 0;
    for (std::int64_t i = lo; i + window <= hi; ++i) {
        if (const double l = level(i); l >= out.loudest / 16.0) {
            sum += l;
            ++count;
        }
    }
    out.usual = sum / static_cast<double>(std::max<std::int64_t>(count, 1));
    // Room for a loop of two periods and what lies either side of it.
    const std::int64_t wanted = std::llround(std::max(rate * 0.020, 3.0 * out.period));
    std::int64_t from = loudest;
    std::int64_t to = loudest;
    for (const double part : {0.25, 0.125}) { // of its energy: 6 dB, 9 dB
        while (from > lo && level(from - 1) >= out.usual * part) {
            --from;
        }
        while (to + window < hi && level(to + 1) >= out.usual * part) {
            ++to;
        }
        if (to + window - from >= wanted + window / 2) {
            break;
        }
    }
    // A window at the limit lies a quarter in the sound and the rest past its
    // edge, where that is sharp.
    const std::int64_t past = window * 3 / 4;
    out.from = s.vowel_start + (from > lo ? std::min(from + past, loudest) : from);
    out.to = s.vowel_start + (to + window < hi ? std::max(to + window - past, loudest + window) : to + window);
    return out;
}

// `late` (issue #414): a short loop at the end of what sounds, where a vowel
// that moves has arrived; none (on() false) where that is 60 ms or less.
SpeechHold find_hold(const Sample& sample, const SpeechSyllable& s, const Sounding& sounding, bool late = false)
{
    const std::int64_t from = sounding.from;
    const std::int64_t length = sounding.to - sounding.from;
    const float* x = sample.channel(0);
    const double rate = sample.sample_rate();
    const auto ms = [rate](double m) { return static_cast<std::int64_t>(std::round(rate * m / 1000.0)); };
    const std::int64_t fade = std::max<std::int64_t>(std::min(ms(10.0), length / 6), 4);
    const std::int64_t window = std::max(fade, std::min(ms(12.0), length / 5));
    // The loop lies past the beginning (the consonant before still colours it)
    // and, where there is room, ends before the next one does.
    const std::int64_t first = from + std::max(window, length / 5);
    const std::int64_t longest = ms(350.0);
    // Half of what is there, so that it isn't one sound over and over; whole
    // periods of the voice, two if they fit: less would be a tone of its own.
    const std::int64_t room = length - (first - from);
    const double period = sounding.period;
    std::int64_t least = std::max<std::int64_t>(std::min(room / 2, ms(100.0)), 8);
    for (const double periods : {1.9, 0.9}) {
        if (const auto l = static_cast<std::int64_t>(std::ceil(period * periods)); l <= room * 9 / 10) {
            least = std::max(least, l);
            break;
        }
    }
    const bool roomy = length > ms(60.0);
    const int last = roomy ? 85 : 100;
    if (late && !roomy) {
        return {};
    }
    std::int64_t longest_here = longest;
    if (late) { // a few periods: what it arrived at, not more of the way there
        least = std::min(std::max(ms(25.0), static_cast<std::int64_t>(std::ceil(period * 1.9))), room * 9 / 10);
        longest_here = std::max(least, ms(60.0));
    }
    double best = -1.0e9;
    std::int64_t best_start = 0;
    std::int64_t best_end = 0;
    const auto score = [&](std::int64_t start, std::int64_t end, std::int64_t stride) {
        const double level = (sounding.energy[static_cast<std::size_t>(end - s.vowel_start)] -
                              sounding.energy[static_cast<std::size_t>(start - s.vowel_start)]) /
                             static_cast<double>(end - start);
        const double quiet = 10.0 * std::log10((sounding.loudest + 1.0e-12) / (level + 1.0e-12)); // dB
        const double loud = 10.0 * std::log10((level + 1.0e-12) / (sounding.usual + 1.0e-12));
        // A longer loop sounds less like a buzz. One quieter than the loud part
        // of the vowel is its end; one far louder than the vowel is a shout.
        return likeness(x, start, end, window, stride) + 0.05 * static_cast<double>(end - start) / static_cast<double>(length) -
               0.03 * (std::max(quiet - 3.0, 0.0) + std::max(loud - 2.0, 0.0));
    };
    const auto consider = [&](std::int64_t start, std::int64_t end, std::int64_t stride) {
        // A late one is held as long as the note: no quieter than the vowel's
        // usual level, less 3 dB.
        if (late && (sounding.energy[static_cast<std::size_t>(end - s.vowel_start)] -
                     sounding.energy[static_cast<std::size_t>(start - s.vowel_start)]) /
                            static_cast<double>(end - start) <
                        sounding.usual * 0.5) {
            return;
        }
        if (const double v = score(start, end, stride); v > best) {
            best = v;
            best_start = start;
            best_end = end;
        }
    };
    for (int percent = late ? 90 : roomy ? 60 : 40; percent <= (late ? 100 : last); percent += late ? 2 : 5) {
        const std::int64_t end = from + length * percent / 100;
        for (std::int64_t l = least; l <= longest_here && end - l >= first; l += 2) {
            consider(end - l, end, 3);
        }
    }
    if (best_end == 0) {
        return {};
    }
    const std::int64_t near = best_start;
    best = score(best_start, best_end, 1);
    for (std::int64_t start = std::max(near - 3, first); start <= near + 3; ++start) {
        consider(start, best_end, 1);
    }
    return {static_cast<double>(best_start), static_cast<double>(best_end), static_cast<double>(fade)};
}

// Issue #414: where a held vowel can move from, up to `hold`'s end; < 0 where
// it can't. The whole way, the hold's crossfade included, in one voiced part
// and 5 ms from its edges (where TUNE sings all of it, so nothing is read
// slowly as it is said), from the vowel's own start or later; the part begun
// by 30 ms after the vowel begins to sound (not a part of it only). Its marks: at least 3,
// no neighbours' periods more than `jump` apart and none more than `range`
// apart (an octave found, creak: the grains would be rough, the pitch heard
// could jump). On eSpeak's voices a vowel's neighbouring periods are within
// 7 % of each other in 99 of 100 that move, all of them within 50 %.
double find_move(const SpeechSyllable& s, double sounds_at, const SpeechHold& hold, const SpeechPitch& pitch, double rate)
{
    constexpr double jump = 1.2;
    constexpr double range = 1.5;
    if (!hold.on()) {
        return -1.0;
    }
    const double edge = rate * 0.005;
    const double before = hold.start - hold.fade;
    const auto parts = pitch.voiced();
    const auto v = std::find_if(parts.begin(), parts.end(), [&](const SpeechPitch::Voiced& p) {
        return p.from + edge <= before && hold.end + edge <= p.to;
    });
    if (v == parts.end()) {
        return -1.0;
    }
    const double from = std::max(static_cast<double>(s.vowel_start), v->from + edge);
    if (from >= before || v->from > sounds_at + rate * 0.030) {
        return -1.0;
    }
    const auto scale = static_cast<double>(pitch.scale());
    const std::span<const SpeechPitch::Mark> marks = pitch.marks().subspan(v->first, v->count);
    std::uint32_t count = 0;
    const SpeechPitch::Mark* last = nullptr;
    double shortest = 1.0e9;
    double longest = 0.0;
    for (const SpeechPitch::Mark& m : marks) {
        const double at = static_cast<double>(m.at) / scale;
        if (at < from || at > hold.end) {
            continue;
        }
        if (last != nullptr) {
            const double a = static_cast<double>(last->period);
            const double b = static_cast<double>(m.period);
            if (std::max(a, b) > jump * std::min(a, b)) {
                return -1.0;
            }
        }
        last = &m;
        ++count;
        shortest = std::min(shortest, static_cast<double>(m.period));
        longest = std::max(longest, static_cast<double>(m.period));
    }
    return count >= 3 && longest <= range * shortest ? from : -1.0;
}

// Issue #414: to the late hold where the vowel can move there, else to its
// own hold; neither: off.
SpeechMove find_move(const Sample& sample, const SpeechSyllable& s, const Sounding& sounding, const SpeechHold& own,
                     const SpeechPitch& pitch)
{
    // Where the vowel begins to sound: its level over 12 ms first within 12 dB
    // of its usual one (its marks can begin with a silence: before a k, t or
    // p, reversed).
    const double rate = sample.sample_rate();
    const auto window = static_cast<std::size_t>(std::max(std::llround(rate * 0.012), 1LL));
    const std::vector<double>& e = sounding.energy;
    std::size_t sounds = 0;
    while (sounds + window < e.size() && (e[sounds + window] - e[sounds]) / static_cast<double>(window) < sounding.usual / 16.0) {
        ++sounds;
    }
    const double sounds_at = static_cast<double>(s.vowel_start) + static_cast<double>(sounds);
    const SpeechHold late = find_hold(sample, s, sounding, true);
    for (const SpeechHold& hold : {late, own}) {
        if (const double from = find_move(s, sounds_at, hold, pitch, rate); from >= 0.0) {
            return {from, hold};
        }
    }
    return {};
}

} // namespace

SpeechAudio::SpeechAudio(std::shared_ptr<const Sample> audio, std::vector<SpeechSyllable> syllables, Pitch pitch)
    : audio_(std::move(audio)), syllables_(std::move(syllables))
{
    if (audio_ == nullptr) {
        throw std::invalid_argument("SpeechAudio: no audio");
    }
    std::int64_t at = 0;
    for (SpeechSyllable& s : syllables_) {
        s.start = std::clamp(s.start, at, audio_->frames());
        s.end = std::clamp(s.end, s.start, audio_->frames());
        s.vowel_start = std::clamp(s.vowel_start, s.start, s.end);
        s.vowel_end = std::clamp(s.vowel_end, s.vowel_start, s.end);
        at = s.end;
    }
    find_marks(pitch);
    reversed_ = std::shared_ptr<const SpeechAudio>(new SpeechAudio(Backwards{}, *this, pitch));
}

SpeechAudio::SpeechAudio(Backwards, const SpeechAudio& forward, Pitch pitch)
{
    // Issue #408: frame i is the forward one's n - 1 - i, so a place p
    // between frames is n - 1 - p there, and a stretch [from, to) is
    // [n - to, n - from).
    const std::int64_t n = forward.audio_->frames();
    const float* x = forward.audio_->channel(0);
    std::vector<float> back(static_cast<std::size_t>(n));
    for (std::int64_t i = 0; i < n; ++i) {
        back[static_cast<std::size_t>(i)] = x[n - 1 - i];
    }
    audio_ = Sample::make_mono(forward.audio_->sample_rate(), back);
    syllables_.reserve(forward.syllables_.size());
    for (auto s = forward.syllables_.rbegin(); s != forward.syllables_.rend(); ++s) {
        SpeechSyllable m = *s;
        m.start = n - s->end;
        m.end = n - s->start;
        m.vowel_start = n - s->vowel_end;
        m.vowel_end = n - s->vowel_start;
        syllables_.push_back(std::move(m));
    }
    find_marks(pitch);
}

void SpeechAudio::find_marks(Pitch pitch)
{
    if (pitch == Pitch::find) {
        pitch_ = SpeechPitch(*audio_, syllables_);
    }
    holds_.reserve(syllables_.size());
    moves_.reserve(syllables_.size());
    for (const SpeechSyllable& s : syllables_) {
        constexpr std::int64_t shortest = 64;
        if (s.vowel_end - s.vowel_start < shortest) {
            holds_.emplace_back();
            moves_.emplace_back();
            continue;
        }
        const Sounding sounding = find_sounding(*audio_, s, pitch_);
        holds_.push_back(find_hold(*audio_, s, sounding));
        moves_.push_back(find_move(*audio_, s, sounding, holds_.back(), pitch_));
    }
    bands_ = SpeechBands(*audio_, pitch_);
    // Issue #417: the vowels' RMS (BREATH's level is set against it).
    const float* x = audio_->channel(0);
    double sum = 0.0;
    std::int64_t count = 0;
    for (const SpeechSyllable& s : syllables_) {
        for (std::int64_t i = s.vowel_start; i < s.vowel_end; ++i) {
            sum += static_cast<double>(x[i]) * x[i];
        }
        count += s.vowel_end - s.vowel_start;
    }
    if (count == 0) {
        for (std::int64_t i = 0; i < audio_->frames(); ++i) {
            sum += static_cast<double>(x[i]) * x[i];
        }
        count = audio_->frames();
    }
    vowel_level_ = count > 0 ? static_cast<float>(std::sqrt(sum / static_cast<double>(count))) : 0.0f;
}

std::shared_ptr<const SpeechAudio> SpeechAudio::make(std::shared_ptr<const Sample> audio,
                                                     std::vector<SpeechSyllable> syllables, Pitch pitch)
{
    return std::make_shared<const SpeechAudio>(std::move(audio), std::move(syllables), pitch);
}

bool same_speech(const std::shared_ptr<const SpeechAudio>& a, const std::shared_ptr<const SpeechAudio>& b) noexcept
{
    if (a == b) {
        return true;
    }
    return a != nullptr && b != nullptr && std::ranges::equal(a->syllables(), b->syllables()) &&
           same_audio(a->audio(), b->audio());
}

SpeechSound::SpeechSound(SpeechSettings settings, std::vector<SpeechRender> renders)
    : settings_(std::move(settings)), renders_(std::move(renders))
{
    std::erase_if(renders_, [](const SpeechRender& r) { return r.speech == nullptr || speech_text_id(r.text) == 0; });
    std::stable_sort(renders_.begin(), renders_.end(),
                     [](const SpeechRender& a, const SpeechRender& b) { return a.text < b.text; });
    renders_.erase(std::unique(renders_.begin(), renders_.end(),
                               [](const SpeechRender& a, const SpeechRender& b) { return a.text == b.text; }),
                   renders_.end());
    index_.reserve(renders_.size());
    for (SpeechRender& r : renders_) {
        if (settings_.mode != SpeechMode::world) {
            r.world = nullptr; // issue #420: only a WORLD sound keeps the analysis
        }
        index_.push_back({speech_text_id(r.text), r.speech.get(), r.world.get()});
    }
    std::sort(index_.begin(), index_.end(), [](const Entry& a, const Entry& b) { return a.id < b.id; });
    if (const SpeechRender* r = render_of(settings_.text); r != nullptr) {
        default_ = {0, r->speech.get(), r->world.get()};
    }
}

std::shared_ptr<const SpeechSound> SpeechSound::make(SpeechSettings settings, std::vector<SpeechRender> renders)
{
    if (!settings.on) {
        return nullptr;
    }
    clamp_speech(settings);
    return std::shared_ptr<const SpeechSound>(new SpeechSound(std::move(settings), std::move(renders)));
}

std::shared_ptr<const SpeechSound> SpeechSound::with_settings(const std::shared_ptr<const SpeechSound>& from,
                                                              SpeechSettings settings)
{
    clamp_speech(settings);
    std::vector<SpeechRender> renders;
    if (from != nullptr && same_voice(from->settings_, settings)) {
        renders = from->renders_;
    }
    return make(std::move(settings), std::move(renders));
}

const SpeechRender* SpeechSound::render_of(std::string_view text) const noexcept
{
    const auto it = std::lower_bound(renders_.begin(), renders_.end(), text,
                                     [](const SpeechRender& r, std::string_view t) { return std::string_view(r.text) < t; });
    return it != renders_.end() && it->text == text ? &*it : nullptr;
}

const SpeechSound::Entry* SpeechSound::entry(std::uint64_t text_id) const noexcept
{
    if (text_id == 0) {
        return &default_;
    }
    const auto it = std::lower_bound(index_.begin(), index_.end(), text_id,
                                     [](const Entry& e, std::uint64_t id) { return e.id < id; });
    return it != index_.end() && it->id == text_id ? &*it : nullptr;
}

const SpeechAudio* SpeechSound::find(std::uint64_t text_id) const noexcept
{
    const Entry* e = entry(text_id);
    return e != nullptr ? e->speech : nullptr;
}

const SpeechWorld* SpeechSound::find_world(std::uint64_t text_id) const noexcept
{
    const Entry* e = entry(text_id);
    return e != nullptr ? e->world : nullptr;
}

std::size_t SpeechSound::unanalysed() const noexcept
{
    if (settings_.mode != SpeechMode::world) {
        return 0;
    }
    return static_cast<std::size_t>(
        std::count_if(renders_.begin(), renders_.end(), [](const SpeechRender& r) { return r.world == nullptr; }));
}

} // namespace pun::engine
