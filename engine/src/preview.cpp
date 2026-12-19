// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// PREVIEW's offline renders (issue #449; see preview.hpp): the sound or the
// clip as a one-track set, rendered by ExportRender in an engine of its own.

#include <pun/engine/preview.hpp>

#include <pun/engine/export_render.hpp>
#include <pun/engine/midi_fx_print.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>
#include <utility>

namespace pun::engine {

namespace {

constexpr std::uint8_t preview_key = 60; // C3
constexpr std::uint8_t preview_velocity = 100;
constexpr double sound_min_seconds = 0.25;
constexpr double sound_max_seconds = 8.0;
constexpr double sound_other_seconds = 2.0; // an oscillator, keymap or SPEECH
constexpr float silence = 1.0e-4f;          // -80 dBFS: a sound's trailing silence is cut

// The render's blocks, kept.
class Collect final : public ExportSink {
public:
    explicit Collect(const std::atomic<bool>* cancel) : cancel_(cancel) {}
    bool write(const ExportBlock& block) override
    {
        if (cancel_ != nullptr && cancel_->load(std::memory_order_relaxed)) {
            return false;
        }
        left.insert(left.end(), block.master.left, block.master.left + block.frames);
        right.insert(right.end(), block.master.right, block.master.right + block.frames);
        return true;
    }
    std::vector<float> left;
    std::vector<float> right;

private:
    const std::atomic<bool>* cancel_;
};

// How long the note at C3 is held, in seconds.
double held_seconds(const SetSound& s)
{
    if (s.osc.on() || s.speech.on || !s.keymap.empty() || s.audio == nullptr || !(s.audio->sample_rate() > 0.0)) {
        return sound_other_seconds;
    }
    std::int64_t frames = s.audio->frames();
    if (s.shaped) {
        const std::int64_t end = s.shape.end < 0 ? frames : std::min(s.shape.end, frames);
        frames = std::max<std::int64_t>(1, end - std::clamp<std::int64_t>(s.shape.start, 0, frames));
    }
    return std::clamp(static_cast<double>(frames) / s.audio->sample_rate(), sound_min_seconds, sound_max_seconds);
}

// The keys the chain's ARP, CHORD and OFFSET play from the clip (PRINT FX's
// offline run), so their copies are rendered before the first note: none of
// them is silent the first time round.
std::vector<std::uint8_t> midi_fx_keys(const ClipContents& clip, const SetMidiFxChain& chain, double tempo,
                                       std::uint32_t meter)
{
    MidiFxChainStatus status;
    status.bypass = chain.bypass;
    for (std::size_t i = 0; i < midi_fx_slot_count; ++i) {
        status.slots[i].type = chain.slots[i].type;
        status.slots[i].on = chain.slots[i].on;
        status.slots[i].params.values = chain.slots[i].params;
    }
    if (midi_fx_print_slots(status) == 0) {
        return {};
    }
    MidiFxPrintSetup setup;
    setup.tempo_bpm = tempo;
    setup.beats_per_bar = meter;
    const MidiFxPrint print = print_midi_fx(clip, status, setup);
    return print.passes > 0 ? used_pitches(print.contents) : std::vector<std::uint8_t>{};
}

// A set of one track (the master's COMP and LIMIT off) with one clip in one
// scene, rendered for `bars` bars and `tail`.
PreviewRender render_set(const SetTrack& track, const SetChannel& channel, const ClipContents& clip,
                         std::uint32_t bars, ExportTail tail, std::vector<std::uint8_t> keys,
                         const PreviewSetup& setup, Collect& out)
{
    PreviewRender r;
    SetState s;
    s.transport.tempo_bpm = std::clamp(setup.tempo_bpm, set_tempo_min_bpm, set_tempo_max_bpm);
    s.transport.beats_per_bar = setup.beats_per_bar == 0 ? clip_beats_per_bar : setup.beats_per_bar;
    s.tracks = {track};
    s.channels = {channel};
    s.master.comp.on = false;
    s.master.limit_on = false;
    s.master.level_db = 0.0f;
    s.clips.push_back({1, clip, false});
    SceneContents scene;
    scene.slots = {1};
    s.scenes.push_back({1, scene});

    ExportSettings settings;
    settings.range = ExportRange::scene_bars(1, std::max(bars, 1u));
    settings.tail = tail;
    settings.sample_rate = setup.sample_rate;
    settings.tracks = 1;
    settings.pitch_range_semitones = 0; // the keys the clip plays
    settings.keys = std::move(keys);    // and those its MIDI FX add
    settings.violation_handler = setup.violation_handler;
    settings.violation_context = setup.violation_context;
    ExportRender render(std::move(s), settings);
    if (setup.cancel != nullptr && setup.cancel->load(std::memory_order_relaxed)) {
        render.cancel();
    }
    // The cancel flag reaches the render between blocks through the sink,
    // and before it starts; a long PREPARING is cut short by a watcher.
    std::atomic<bool> done{false};
    std::thread watch;
    if (setup.cancel != nullptr) {
        watch = std::thread([&] {
            while (!done.load(std::memory_order_acquire)) {
                if (setup.cancel->load(std::memory_order_relaxed)) {
                    render.cancel();
                    return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        });
    }
    const ExportResult result = render.run(out);
    done.store(true, std::memory_order_release);
    if (watch.joinable()) {
        watch.join();
    }
    if (result.status != ExportStatus::done) {
        const bool cancelled = result.status == ExportStatus::cancelled ||
                               (setup.cancel != nullptr && setup.cancel->load(std::memory_order_relaxed));
        r.error = cancelled ? std::string("cancelled") : result.error;
    }
    return r;
}

} // namespace

bool has_preview_sound(const SetTrack& track, SoundSlot slot) noexcept
{
    const SetSound& s = slot == SoundSlot::b ? track.b : track.a;
    return s.audio != nullptr || s.osc.on() || !s.keymap.empty() || s.speech.on;
}

PreviewRender render_sound_preview(const SetTrack& track, SoundSlot slot, const PreviewSetup& setup)
{
    if (!has_preview_sound(track, slot) || !(setup.sample_rate > 0.0)) {
        return {};
    }
    SetTrack t = track;
    if (slot == SoundSlot::a) {
        t.b = SetSound{}; // A alone plays at full level
    } else {
        t.balance = 1.0f; // B alone (its own offset, direction and tape kept)
    }
    const double tempo = std::clamp(setup.tempo_bpm, set_tempo_min_bpm, set_tempo_max_bpm);
    const std::uint32_t meter = setup.beats_per_bar == 0 ? clip_beats_per_bar : setup.beats_per_bar;
    const double beats = held_seconds(slot == SoundSlot::b ? track.b : track.a) * tempo / 60.0;
    const std::uint32_t bars = bars_holding(static_cast<std::uint32_t>(std::ceil(beats)), meter);

    ClipContents clip;
    clip.name = "PREVIEW";
    clip.beats = std::min(bars * meter, ClipContents::max_beats); // one pass in the bars rendered
    ClipNote note;
    note.pitch = preview_key;
    note.velocity = preview_velocity;
    note.start = 0;
    note.length = std::clamp<ClipTick>(static_cast<ClipTick>(std::llround(beats * ticks_per_beat)), 1,
                                       clip.length_ticks());
    clip.notes.push_back(note);
    clip = normalize(std::move(clip));

    Collect out(setup.cancel);
    PreviewRender r = render_set(t, SetChannel{}, clip, bars, ExportTail::until_silence(), {}, setup, out);
    if (!r.error.empty()) {
        return r;
    }
    // Played once: the silence after the sound (the rest of its bar, the
    // tail's last half second) is cut.
    std::size_t end = out.left.size();
    while (end > 0 && std::abs(out.left[end - 1]) < silence && std::abs(out.right[end - 1]) < silence) {
        --end;
    }
    if (end == 0) {
        return r; // silent
    }
    auto audio = std::make_unique<PreviewAudio>();
    audio->left.assign(out.left.begin(), out.left.begin() + static_cast<std::ptrdiff_t>(end));
    audio->right.assign(out.right.begin(), out.right.begin() + static_cast<std::ptrdiff_t>(end));
    audio->sample_rate = setup.sample_rate;
    audio->loop = false;
    audio->quantize = LaunchQuantize::immediate;
    audio->id = setup.id;
    r.audio = std::move(audio);
    return r;
}

PreviewRender render_clip_preview(const SetTrack& track, const SetChannel& channel, const ClipContents& clip,
                                  const PreviewSetup& setup)
{
    if ((!has_preview_sound(track, SoundSlot::a) && !has_preview_sound(track, SoundSlot::b)) ||
        !(setup.sample_rate > 0.0) || clip.beats == 0) {
        return {};
    }
    const double tempo = std::clamp(setup.tempo_bpm, set_tempo_min_bpm, set_tempo_max_bpm);
    const std::uint32_t meter = setup.beats_per_bar == 0 ? clip_beats_per_bar : setup.beats_per_bar;
    // The channel as heard without the mixing: Level, Pan, VARI, MIDI FX.
    SetChannel ch;
    ch.level_db = channel.level_db;
    ch.pan = channel.pan;
    ch.vari = channel.vari;
    ch.midi_fx = channel.midi_fx;

    const std::uint32_t beats = std::min(clip.beats, ClipContents::max_beats);
    const std::uint32_t bars = bars_holding(2 * beats, meter);
    Collect out(setup.cancel);
    PreviewRender r =
        render_set(track, ch, clip, bars, ExportTail::off(), midi_fx_keys(clip, ch.midi_fx, tempo, meter), setup, out);
    if (!r.error.empty()) {
        return r;
    }
    const double beat_frames = 60.0 * setup.sample_rate / tempo;
    const auto pass = static_cast<std::int64_t>(std::llround(static_cast<double>(beats) * beat_frames));
    const auto two = static_cast<std::int64_t>(std::llround(2.0 * static_cast<double>(beats) * beat_frames));
    if (pass <= 0 || static_cast<std::int64_t>(out.left.size()) < two) {
        // A new result, not r.error = "...": GCC 13's -Warray-bounds
        // misreads the literal's copy into r (a false positive).
        PreviewRender shortfall;
        shortfall.error = std::string("the render came out short");
        return shortfall;
    }
    auto audio = std::make_unique<PreviewAudio>();
    audio->left.assign(out.left.begin(), out.left.begin() + two);
    audio->right.assign(out.right.begin(), out.right.begin() + two);
    audio->sample_rate = setup.sample_rate;
    audio->loop = true;
    audio->loop_start = pass;
    audio->quantize = setup.quantize;
    audio->beats = beats;
    audio->id = setup.id;
    r.audio = std::move(audio);
    return r;
}

} // namespace pun::engine
