// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SPEECH (issue #350, ADR 0374): which texts need rendering, the renders
// handed to the sounds, and the words of live notes. See engine.hpp.

#include <pun/engine/engine.hpp>

#include <algorithm>
#include <set>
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

void Engine::step_words(std::size_t track, std::uint32_t step) noexcept
{
    // Issue #410 (ADR 0433): each step of an ARP sings the next syllable. The
    // first step after a note went in sings that note's (a clip's note by its
    // place, so every pass and launch sings the same); the notes of one step
    // share it (a CHORD after the ARP).
    TrackWords& w = track_words_[track];
    if (step == w.step) {
        return;
    }
    w.step = step;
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
