// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SPEECH (issue #350, ADR 0374): which texts need rendering, the renders
// handed to the sounds, and the words of live notes. See engine.hpp.

#include <pun/engine/engine.hpp>
#include <pun/engine/speech_world.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <set>
#include <span>
#include <string>
#include <utility>

namespace pun::engine {

namespace {

using Renders = std::vector<SpeechRender>;

bool has_render(const Renders& renders, const std::string& text) noexcept
{
    return std::any_of(renders.begin(), renders.end(), [&](const SpeechRender& r) { return r.text == text; });
}

void ask(std::vector<SpeechRequest>& out, const SetSound& sound, const std::string& text)
{
    if (!sound.speech.on || speech_text_id(text) == 0 || has_render(sound.speech_renders, text)) {
        return;
    }
    SpeechRequest r = speech_request(sound.speech, text);
    if (std::find(out.begin(), out.end(), r) == out.end()) {
        out.push_back(std::move(r));
    }
}

void drop_unused(SetSound& sound, const std::set<std::string>& texts)
{
    std::erase_if(sound.speech_renders, [&](const SpeechRender& r) {
        return r.text != sound.speech.text && texts.count(r.text) == 0;
    });
}

} // namespace

std::vector<SpeechRequest> missing_speech(const SetState& state)
{
    std::vector<SpeechRequest> out;
    for (std::size_t t = 0; t < state.tracks.size(); ++t) {
        for (const SetSound* sound : {&state.tracks[t].a, &state.tracks[t].b}) {
            if (!sound->speech.on) {
                continue;
            }
            ask(out, *sound, sound->speech.text);
            for (const SetScene& scene : state.scenes) {
                const ClipId id = t < scene.contents.slots.size() ? scene.contents.slots[t] : no_clip;
                for (const SetClip& c : state.clips) {
                    if (id != no_clip && c.id == id) {
                        ask(out, *sound, c.contents.text);
                    }
                }
            }
        }
    }
    return out;
}

std::size_t add_speech(SetState& state, const SpeechRequest& request, std::shared_ptr<const SpeechAudio> speech)
{
    if (speech == nullptr || speech_text_id(request.text) == 0) {
        return 0;
    }
    const bool of_a_clip = std::any_of(state.clips.begin(), state.clips.end(),
                                       [&](const SetClip& c) { return c.contents.text == request.text; });
    std::size_t taken = 0;
    for (SetTrack& t : state.tracks) {
        for (SetSound* s : {&t.a, &t.b}) {
            if (!s->speech.on || !same_voice(s->speech, request) || (s->speech.text != request.text && !of_a_clip)) {
                continue;
            }
            std::erase_if(s->speech_renders, [&](const SpeechRender& r) { return r.text == request.text; });
            const auto at = std::find_if(s->speech_renders.begin(), s->speech_renders.end(),
                                         [&](const SpeechRender& r) { return request.text < r.text; });
            s->speech_renders.insert(at, SpeechRender{request.text, speech}); // by text, as clamp_set_state keeps them
            ++taken;
        }
    }
    return taken;
}

std::vector<SpeechRequest> Engine::missing_speech() const
{
    std::vector<std::pair<std::size_t, std::shared_ptr<const SpeechSound>>> sounds;
    {
        std::lock_guard lock(shape_mutex_);
        for (const auto& in : instruments_) {
            for (const std::shared_ptr<const SpeechSound>& s : {in->given.zone.speech, in->given.zone.b.speech}) {
                if (s != nullptr) {
                    sounds.emplace_back(in->track, s);
                }
            }
        }
    }
    std::vector<SpeechRequest> out;
    for (const auto& [track, sound] : sounds) {
        const auto want = [&out, &s = *sound](const std::string& text) {
            if (speech_text_id(text) == 0 || s.render_of(text) != nullptr) {
                return;
            }
            SpeechRequest r = speech_request(s.settings(), text);
            if (std::find(out.begin(), out.end(), r) == out.end()) {
                out.push_back(std::move(r));
            }
        };
        const auto want_clip = [&](ClipId id) {
            if (const auto clip = id != no_clip ? clip_store_.get(id) : nullptr; clip != nullptr) {
                want(clip->contents().text);
            }
        };
        want(sound->settings().text);
        const TrackClip now = current_track_clip(track);
        want_clip(now.playing);
        want_clip(now.pending);
        for (const SceneId id : scene_store_.order()) {
            const auto scene = scene_store_.get(id);
            if (scene != nullptr && track < scene->slot_count()) {
                want_clip(scene->contents().slots[track]);
            }
        }
        if (const HearStatus hear = hear_status(); hear.state != HearState::off && hear.track == track) {
            want_clip(hear.clip);
        }
    }
    return out;
}

std::size_t Engine::add_speech(const SpeechRequest& request, const std::shared_ptr<const SpeechAudio>& speech)
{
    if (speech == nullptr || speech_text_id(request.text) == 0) {
        return 0;
    }
    std::set<std::string> texts;
    for (const ClipId id : clip_store_.ids()) {
        texts.insert(clip_store_.get(id)->contents().text);
    }
    std::size_t taken = 0;
    std::lock_guard lock(shape_mutex_);
    for (const auto& p : instruments_) {
        Instrument& in = *p;
        bool changed = false;
        for (std::shared_ptr<const SpeechSound>* sound : {&in.given.zone.speech, &in.given.zone.b.speech}) {
            if (*sound == nullptr || !same_voice((*sound)->settings(), request) ||
                ((*sound)->settings().text != request.text && texts.count(request.text) == 0)) {
                continue;
            }
            // Renders nothing asks for any more are kept a while: a text
            // changed back plays at once.
            constexpr std::size_t unused_max = 64;
            Renders renders;
            renders.push_back({request.text, speech});
            renders.insert(renders.end(), (*sound)->renders().begin(), (*sound)->renders().end());
            const auto unused = [&](const SpeechRender& r) {
                return r.text != (*sound)->settings().text && texts.count(r.text) == 0;
            };
            if (static_cast<std::size_t>(std::count_if(renders.begin(), renders.end(), unused)) > unused_max) {
                std::erase_if(renders, unused);
            }
            *sound = SpeechSound::make((*sound)->settings(), std::move(renders));
            changed = true;
            ++taken;
        }
        if (changed) {
            in.given_serial.fetch_add(1, std::memory_order_release); // the UI copies the zone again
            (void)publish_current_locked(in);
        }
    }
    return taken;
}

bool Engine::analyse_world_next()
{
    // Issue #420: the first WORLD sound's render without its analysis.
    std::shared_ptr<const SpeechAudio> speech;
    {
        std::lock_guard lock(shape_mutex_);
        if (closing_.load()) {
            return false;
        }
        for (const auto& in : instruments_) {
            for (const std::shared_ptr<const SpeechSound>& s : {in->given.zone.speech, in->given.zone.b.speech}) {
                if (s == nullptr || s->settings().mode != SpeechMode::world) {
                    continue;
                }
                for (const SpeechRender& r : s->renders()) {
                    if (r.world == nullptr) {
                        speech = r.speech;
                        break;
                    }
                }
                if (speech != nullptr) {
                    break;
                }
            }
            if (speech != nullptr) {
                break;
            }
        }
    }
    if (speech == nullptr) {
        return false;
    }
    std::shared_ptr<const SpeechWorld> made;
    try {
        made = SpeechWorld::analyse(*speech);
    } catch (...) {
        made = nullptr; // out of memory: tried again later
    }
    if (made == nullptr) {
        return true;
    }
    std::lock_guard lock(shape_mutex_);
    if (closing_.load()) {
        return false;
    }
    for (const auto& p : instruments_) {
        Instrument& in = *p;
        bool changed = false;
        for (std::shared_ptr<const SpeechSound>* sound : {&in.given.zone.speech, &in.given.zone.b.speech}) {
            if (*sound == nullptr || (*sound)->settings().mode != SpeechMode::world) {
                continue;
            }
            Renders renders((*sound)->renders().begin(), (*sound)->renders().end());
            bool took = false;
            for (SpeechRender& r : renders) {
                if (r.speech == speech && r.world == nullptr) {
                    r.world = made;
                    took = true;
                }
            }
            if (took) {
                *sound = SpeechSound::make((*sound)->settings(), std::move(renders));
                changed = true;
            }
        }
        if (changed) {
            in.given_serial.fetch_add(1, std::memory_order_release); // the UI copies the zone again
            (void)publish_current_locked(in);
        }
    }
    return true;
}

std::size_t Engine::world_waiting() const
{
    std::lock_guard lock(shape_mutex_);
    std::size_t n = 0;
    for (const auto& in : instruments_) {
        for (const std::shared_ptr<const SpeechSound>& s : {in->given.zone.speech, in->given.zone.b.speech}) {
            n += s != nullptr ? s->unanalysed() : 0;
        }
    }
    return n;
}

void Engine::share_speech_locked(Instrument& in, const std::shared_ptr<const SpeechSound> (&old)[2])
{
    for (std::shared_ptr<const SpeechSound>* sound : {&in.given.zone.speech, &in.given.zone.b.speech}) {
        if (*sound == nullptr) {
            continue;
        }
        const SpeechSound& given = **sound;
        Renders more;
        const auto from = [&](const std::shared_ptr<const SpeechSound>& other) {
            if (other == nullptr || other == *sound || !same_voice(other->settings(), given.settings())) {
                return;
            }
            for (const SpeechRender& r : other->renders()) {
                if (given.render_of(r.text) == nullptr && !has_render(more, r.text)) {
                    more.push_back(r);
                }
            }
        };
        from(old[0]);
        from(old[1]);
        for (const auto& other : instruments_) {
            from(other->given.zone.speech);
            from(other->given.zone.b.speech);
        }
        if (!more.empty()) {
            more.insert(more.begin(), given.renders().begin(), given.renders().end());
            *sound = SpeechSound::make(given.settings(), std::move(more));
        }
    }
}

bool Engine::holds_track_locked(const Instrument& in, const SetTrack& want) const
{
    SetTrack have = track_set_locked(in);
    const auto fit = [](SetSound& h, const SetSound& w) {
        std::erase_if(h.speech_renders, [&](const SpeechRender& r) { return !has_render(w.speech_renders, r.text); });
    };
    fit(have.a, want.a);
    fit(have.b, want.b);
    return have == want;
}

void Engine::drop_unused_speech(std::vector<SetTrack>& tracks) const
{
    const auto speaks = [](const SetTrack& t) { return t.a.speech.on || t.b.speech.on; };
    if (std::none_of(tracks.begin(), tracks.end(), speaks)) {
        return;
    }
    std::set<std::string> texts;
    for (const ClipId id : clip_store_.ids()) {
        texts.insert(clip_store_.get(id)->contents().text);
    }
    for (SetTrack& t : tracks) {
        drop_unused(t.a, texts);
        drop_unused(t.b, texts);
    }
}

// ---- the audio side ----------------------------------------------------------

void Engine::live_words(std::size_t track, std::int64_t now) noexcept
{
    const ClipPlayer& p = players_[track];
    const Clip* clip = p.started && clips_now_ != nullptr ? clips_now_->find(p.clip) : nullptr;
    const std::uint64_t text = clip != nullptr ? clip->text_id() : 0;
    TrackWords& w = track_words_[track];
    if (!w.live || w.live_text != text) {
        w.live = true;
        w.live_text = text;
        w.live_syllable = 0;
        w.live_at = now;
    } else if (now - w.live_at > chord_frames_) {
        ++w.live_syllable;
        w.live_at = now;
    }
    w.words = {text, w.live_syllable};
    w.from_live = true;
}

namespace {

// The steps of an ARP on `g` at grid beats below `y`, from a fixed origin
// (differences count the steps in a span). Step s sits at origin + s x step
// (issue #437: 1 BAR on the bar lines), an odd one `swing` later; a step a
// hair from `y` counts as at it (not below).
double steps_below(double y, const ArpMidiEffect::Grid& g) noexcept
{
    constexpr double eps = 1e-4; // beats: a tenth of a tick
    const double two = 2.0 * g.step;
    const double x = y - g.origin - eps;
    return std::ceil(x / two) + std::ceil((x - g.step - g.swing) / two);
}

} // namespace

bool Engine::clip_step_words(std::size_t track) noexcept
{
    // Issue #424 (ADR 0449): in a clip, each step sings the next syllable,
    // counted from the pass's start: the steps the ARP makes before this one
    // over the clip's notes (while one is held; with LATCH, from the pass's
    // first note on), so every pass, launch and join sings the same there.
    const ClipPlayer& p = players_[track];
    const Clip* clip = p.started && clips_now_ != nullptr ? clips_now_->find(p.clip) : nullptr;
    if (clip == nullptr || clip->length_ticks() == 0) {
        return false;
    }
    TrackWords& w = track_words_[track];
    w.words.text = clip->text_id();
    const auto len = static_cast<std::int64_t>(clip->length_ticks());
    constexpr auto tpb = static_cast<double>(ticks_per_beat);
    ArpMidiEffect::Grid g;
    if (!midi_fx_[track]->arp_grid(g) || !g.sync || !(g.step > 0.0)) {
        // Not on the grid (rate MOD) or two ARPs: the steps can't be counted
        // ahead; they count on in the pass, from 0 at its start.
        const std::int64_t tick = p.next_tick - 1 - p.origin;
        const std::int64_t pass = tick - ((tick % len) + len) % len;
        if (pass != w.pass) {
            w.pass = pass;
            w.pass_steps = 0;
        } else {
            ++w.pass_steps;
        }
        w.words.syllable = w.pass_steps;
        return true;
    }
    // The step's place: clip ticks from the clip's tick 0 of its pass.
    const double at = (g.last - p.grid_offset) * tpb - static_cast<double>(p.origin);
    const double pass = std::floor((at + 0.01) / static_cast<double>(len)) * static_cast<double>(len);
    const double x = at - pass;
    const auto beat_of = [&](double tick) { return (pass + tick + static_cast<double>(p.origin)) / tpb + p.grid_offset; };
    const auto steps = [&](double from, double to) {
        return to > from ? steps_below(beat_of(to), g) - steps_below(beat_of(from), g) : 0.0;
    };
    const std::span<const ClipNote> notes = clip->notes(); // by start
    double n = 0.0;
    if (g.latch) {
        // From the pass's first note on (before it, the latch playing on from
        // the last pass: from the pass's start).
        const double first = notes.empty() ? 0.0 : static_cast<double>(notes.front().start);
        n = x + 0.01 < first ? steps(0.0, x) : steps(first, x);
    } else {
        // The spans a note is held in, joined where they overlap; a note
        // running past the clip's end holds on into the next pass's start.
        double tail = 0.0;
        for (const ClipNote& c : notes) {
            tail = std::max(tail, static_cast<double>(c.end()) - static_cast<double>(len));
        }
        double from = 0.0;
        double to = tail;
        for (const ClipNote& c : notes) {
            const auto a = static_cast<double>(c.start);
            if (a >= x) {
                break;
            }
            const auto e = static_cast<double>(c.end());
            if (a <= to) {
                to = std::max(to, e);
            } else {
                n += steps(from, std::min(to, x));
                from = a;
                to = e;
            }
        }
        n += steps(from, std::min(to, x));
    }
    w.words.syllable = static_cast<std::uint32_t>(std::llround(std::max(0.0, n)));
    return true;
}

void Engine::step_words(std::size_t track, std::uint32_t step) noexcept
{
    // Issue #410 (ADR 0433): each step of an ARP sings the next syllable. A
    // clip's: counted from its position (issue #424, ADR 0449). Live: the
    // first step after a note went in sings that note's syllable, each later
    // one the next; the notes of one step share it (a CHORD after the ARP).
    TrackWords& w = track_words_[track];
    if (step == w.step) {
        return;
    }
    w.step = step;
    if (!w.from_live && clip_step_words(track)) {
        w.fresh = false;
        return;
    }
    if (w.fresh) {
        w.fresh = false;
        return;
    }
    ++w.words.syllable;
    if (w.from_live) {
        w.live_syllable = w.words.syllable; // the next key goes on from here
    }
}

void Engine::restart_live_words() noexcept
{
    for (TrackWords& w : track_words_) {
        w.live = false;
    }
}

} // namespace pun::engine
