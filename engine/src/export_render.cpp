// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/export_render.hpp>

#include <pun/engine/command.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/event.hpp>

#include <algorithm>
#include <cmath>
#include <exception>
#include <memory>
#include <vector>

namespace pun::engine {

namespace {

// The offline engine: nothing on a thread of its own that changes what
// plays, so the render doesn't depend on timing.
EngineConfig offline_config(std::size_t tracks, const ExportSettings& settings)
{
    const int pitch_range = settings.pitch_range_semitones;
    EngineConfig config;
    config.violation_handler = settings.violation_handler;
    config.violation_context = settings.violation_context;
    config.tracks = tracks;
    config.pitch_cache.background = false;
    config.pitch_cache.range_semitones = std::clamp(pitch_range, 0, 127);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    config.pitch_workers = 1; // idle: the caches render on the caller's thread
    config.sound_workers = 1;
    config.voice_position_hz = 0.0; // no playheads to post
    config.meter_hz = 0.0;          // nor meters
    config.tempo_copies = 64;       // issue #339: rendered before the first block, so there is time
    config.tempo_copy_bytes = std::size_t{1} << 30;
    return config;
}

ExportResult failed(std::string why, std::int64_t frames = 0, std::int64_t music = 0)
{
    ExportResult r;
    r.status = ExportStatus::failed;
    r.frames = frames;
    r.music_frames = music;
    r.error = std::move(why);
    return r;
}

ExportResult cancelled_result(std::int64_t frames, std::int64_t music)
{
    ExportResult r;
    r.status = ExportStatus::cancelled;
    r.frames = frames;
    r.music_frames = music;
    return r;
}

void drain(Engine& engine) noexcept
{
    Event e;
    while (engine.pop_event(e)) {
    }
}

// Stems (issue #158): the engine's StemTap copies each source's block into
// its line (by track; left and right planar, `capacity`
// frames each). The master comes out of the limiter `latency` frames late,
// so the line holds the stems that long: after a block it holds `latency`
// frames more than it hands out, and the first `given` frames line up with
// the master's block.
struct StemLine {
    std::size_t sources = 0;
    std::uint32_t capacity = 0; // the latency plus a block
    std::uint32_t held = 0;     // frames in the line
    std::vector<float> data;
    std::vector<float> peaks; // per source, over the frames handed out

    [[nodiscard]] float* side(std::size_t source, std::size_t s) noexcept
    {
        return data.data() + (source * 2 + s) * static_cast<std::size_t>(capacity);
    }

    // Audio thread (inside Engine::render): no allocation.
    static void tap(void* context, std::size_t source, const float* left, const float* right, std::uint32_t frames,
                    float gain) noexcept
    {
        StemLine& line = *static_cast<StemLine*>(context);
        if (source >= line.sources || line.held + frames > line.capacity) {
            return; // not one of ours (never: the line is sized for the engine)
        }
        const float* in[2] = {left, right};
        for (std::size_t s = 0; s < 2; ++s) {
            float* out = line.side(source, s) + line.held;
            if (in[s] == nullptr) {
                std::fill_n(out, frames, 0.0f);
            } else if (gain == 1.0f) {
                std::copy_n(in[s], frames, out);
            } else {
                for (std::uint32_t i = 0; i < frames; ++i) {
                    out[i] = in[s][i] * gain;
                }
            }
        }
    }

    // After the block's tap: `frames` more are held.
    void rendered(std::uint32_t frames) noexcept { held += frames; }

    // The first `given` frames went to the sink: their peaks, then the rest
    // moves to the front.
    void handed(std::uint32_t given) noexcept
    {
        for (std::size_t source = 0; source < sources; ++source) {
            float p = peaks[source];
            for (std::size_t s = 0; s < 2; ++s) {
                float* d = side(source, s);
                for (std::uint32_t i = 0; i < given; ++i) {
                    p = std::max(p, std::abs(d[i]));
                }
                std::copy(d + given, d + held, d);
            }
            peaks[source] = p;
        }
        held -= given;
    }
};

} // namespace

ExportRender::ExportRender(SetState set, ExportSettings settings) : set_(std::move(set)), settings_(settings) {}

ExportProgress ExportRender::progress() const noexcept
{
    ExportProgress p;
    p.phase = static_cast<ExportPhase>(phase_.load(std::memory_order_acquire));
    p.prepare_done = prepare_done_.load(std::memory_order_relaxed);
    p.prepare_total = prepare_total_.load(std::memory_order_relaxed);
    p.frames_done = frames_done_.load(std::memory_order_relaxed);
    p.frames_total = frames_total_.load(std::memory_order_relaxed);
    return p;
}

ExportResult ExportRender::run(ExportSink& sink)
{
    if (ran_) {
        return failed("an export renders once");
    }
    ran_ = true;
    const auto finish = [this](ExportResult r) {
        phase_.store(static_cast<std::uint8_t>(ExportPhase::finished), std::memory_order_release);
        return r;
    };
    try {
        if (!(settings_.sample_rate > 0.0) || settings_.block_frames == 0) {
            return finish(failed("no sample rate or block size"));
        }
        phase_.store(static_cast<std::uint8_t>(ExportPhase::preparing), std::memory_order_release);

        // ---- the set, for this range ----------------------------------------
        SetState s = set_;
        clamp_set_state(s);
        for (SetTrack& t : s.tracks) {
            t.resampler = ResamplerKind::sinc; // the highest quality, whatever the set says
        }
        s.chain.loop = false; // the chain once
        const ExportRange& range = settings_.range;
        const bool scene_range = range.kind == ExportRangeKind::scene;
        std::vector<ChainStep> before; // the chain's steps before the range (issue #339: their tempos)
        switch (range.kind) {
        case ExportRangeKind::song:
            if (s.chain.steps.empty()) {
                return finish(failed("the chain is empty"));
            }
            break;
        case ExportRangeKind::from_step:
        case ExportRangeKind::step:
            if (range.step >= s.chain.steps.size()) {
                return finish(failed("no such chain step"));
            }
            for (std::size_t i = 0; i < range.step; ++i) {
                const SetChainStep& step = s.chain.steps[i];
                before.push_back({no_chain_step, step.scene, step.length, step.repeat});
            }
            if (range.kind == ExportRangeKind::step) {
                s.chain.steps = {s.chain.steps[range.step]};
            } else {
                s.chain.steps.erase(s.chain.steps.begin(),
                                    s.chain.steps.begin() + static_cast<std::ptrdiff_t>(range.step));
            }
            break;
        case ExportRangeKind::scene: {
            const bool held = std::any_of(s.scenes.begin(), s.scenes.end(),
                                          [&](const SetScene& sc) { return sc.id == range.scene; });
            if (range.scene == no_scene || !held) {
                return finish(failed("no such scene"));
            }
            s.chain.steps.clear(); // the scene by hand; nothing follows it
            break;
        }
        }

        // ---- a fresh engine holding it ----------------------------------------
        std::size_t tracks = settings_.tracks != 0 ? settings_.tracks : EngineConfig{}.tracks;
        tracks = std::max({tracks, s.tracks.size(), s.channels.size()});
        auto engine = std::make_unique<Engine>(offline_config(tracks, settings_));
        engine->set_export(true); // no click, no count-in
        const double rate = settings_.sample_rate;
        const std::uint32_t block = settings_.block_frames;
        engine->prepare(rate, block);
        if (!engine->restore_set(s)) {
            return finish(failed("the set did not fit the engine's queue"));
        }

        // The range's length, in bars of the set's meter (issue #332) at
        // the scenes' tempos (issue #339): the engine's own meter and tempo
        // only take the set's on its first block (they wait in the queue),
        // so they are not read here.
        std::vector<ChainStep> steps = engine->chain().steps;
        if (scene_range) {
            const std::uint32_t bars =
                range.bars != 0 ? range.bars : bars_holding(engine->scene_length_beats(range.scene), engine->set_meter());
            steps = {{no_chain_step, range.scene, std::max(bars, 1u), 1}};
        }
        SongTimeline timeline = engine->timeline_after(before, rate);
        const TempoMap start_tempo = timeline.map_at(0.0);
        engine->add_to_timeline(timeline, steps);
        if (timeline.beats() == 0) {
            return finish(failed("the range has no bars"));
        }
        if (start_tempo.from != s.transport.tempo_bpm) {
            if (!engine->push_command(Command::make_set_tempo(start_tempo.from))) {
                return finish(failed("the set did not fit the engine's queue"));
            }
            (void)engine->follow_tempo();
        }
        engine->set_start_ramp(start_tempo.to, start_tempo.beats);

        // Start it at 001.1 (the commands wait in the queue for the first
        // block; asking now also requests the clips' keys from the caches).
        if (scene_range) {
            if (!engine->launch_scene(range.scene, LaunchQuantize::bar) ||
                !engine->push_command(Command::make_transport(TransportAction::start, 0, false))) {
                return finish(failed("the scene could not be launched"));
            }
        } else if (!engine->play_chain(0)) {
            return finish(failed("the chain could not be played"));
        }
        if (!settings_.keys.empty()) { // issue #449
            for (std::size_t t = 0; t < engine->track_count(); ++t) {
                engine->request_pitch_keys(t, settings_.keys);
            }
        }

        // ---- PREPARING: shapes, key detection, pitch caches --------------------
        const auto caches_left = [&] {
            std::uint64_t n = 0;
            for (std::size_t t = 0; t < engine->track_count(); ++t) {
                n += engine->pitch_cache(t, SoundSlot::a).pending_keys();
                n += engine->pitch_cache(t, SoundSlot::b).pending_keys();
            }
            return n;
        };
        std::uint64_t done = 0;
        const auto step_done = [&] {
            ++done;
            prepare_done_.store(done, std::memory_order_relaxed);
            const std::uint64_t total = done + caches_left();
            prepare_total_.store(std::max(total, prepare_total_.load(std::memory_order_relaxed)),
                                 std::memory_order_relaxed);
        };
        prepare_total_.store(caches_left(), std::memory_order_relaxed);
        for (;;) {
            if (cancelled()) {
                return finish(cancelled_result(0, 0));
            }
            if (engine->render_shape_next() || engine->analyze_key_next()) {
                step_done();
                continue;
            }
            bool any = false;
            for (std::size_t t = 0; t < engine->track_count(); ++t) {
                for (const SoundSlot sound : {SoundSlot::a, SoundSlot::b}) {
                    while (engine->pitch_cache(t, sound).render_next()) {
                        any = true;
                        step_done();
                        if (cancelled()) {
                            return finish(cancelled_result(0, 0));
                        }
                    }
                }
            }
            if (!any) {
                break;
            }
        }
        prepare_total_.store(done, std::memory_order_relaxed);

        // Prepared again: every ramp, fade and the limiter settle in the
        // set's settings (no fade-in from the defaults at bar 1); sample time
        // and the grid start at 0, and the queued commands carry over.
        engine->prepare(rate, block);

        // ---- rendering ----------------------------------------------------------
        const std::int64_t latency = engine->output_latency();
        const std::int64_t music = timeline.frames();
        const ExportTail& tail = settings_.tail;
        const std::int64_t tail_max = std::llround(ExportTail::max_seconds * rate);
        std::int64_t total = music; // the output's length so far as known
        if (tail.kind == ExportTailKind::seconds) {
            const double secs = std::isfinite(tail.seconds) ? std::clamp(tail.seconds, 0.0, ExportTail::max_seconds) : 0.0;
            total += std::llround(secs * rate);
        }
        const std::int64_t hold = std::max<std::int64_t>(1, std::llround(ExportTail::silence_hold_seconds * rate));
        if (tail.kind == ExportTailKind::until_silence) {
            total += hold;
        }
        const float threshold = static_cast<float>(std::pow(10.0, ExportTail::silence_dbfs / 20.0));
        frames_total_.store(total, std::memory_order_relaxed);
        phase_.store(static_cast<std::uint8_t>(ExportPhase::rendering), std::memory_order_release);

        // Stems (issue #158): the line and the blocks' views of it, sized
        // here; the engine fills it from inside render().
        const std::size_t track_stems = settings_.stems ? engine->track_count() : 0;
        StemLine line;
        std::vector<ExportStereo> stems;
        if (settings_.stems) {
            line.sources = track_stems;
            line.capacity = static_cast<std::uint32_t>(latency) + block;
            line.data.assign(line.sources * 2 * static_cast<std::size_t>(line.capacity), 0.0f);
            line.peaks.assign(line.sources, 0.0f);
            for (std::size_t source = 0; source < line.sources; ++source) {
                stems.push_back({line.side(source, 0), line.side(source, 1)});
            }
            engine->set_stem_tap({&StemLine::tap, &line});
        }
        const std::span<const ExportStereo> track_views(stems.data(), track_stems);

        ExportStart start;
        start.sample_rate = rate;
        start.music_frames = music;
        start.estimated_frames = total;
        start.tracks = track_views.size();
        if (!sink.begin(start)) {
            return finish(failed("the sink refused the export"));
        }

        std::vector<float> left(block, 0.0f);
        std::vector<float> right(block, 0.0f);
        float* outs[2] = {left.data(), right.data()};
        std::uint64_t missed = engine->keys_not_cached();
        std::int64_t at = 0;      // engine frames rendered
        std::int64_t out = 0;     // frames handed to the sink
        std::int64_t quiet = 0;   // until silence: frames in a row below the threshold
        bool stop_sent = false;
        bool ended = false;
        while (!ended) {
            if (cancelled()) {
                return finish(cancelled_result(out, std::min(out, music)));
            }
            // The latency first (its own blocks), then whole blocks up to
            // the end as far as it is known.
            std::int64_t want = block;
            if (at < latency) {
                want = std::min<std::int64_t>(want, latency - at);
            } else if (tail.kind != ExportTailKind::until_silence) {
                want = std::min<std::int64_t>(want, total - out);
            }
            if (want <= 0) {
                break;
            }
            const auto n = static_cast<std::uint32_t>(want);
            // The transport stops on the range's last bar line, as the chain
            // does at its end (a scene by hand has no end of its own).
            if (!stop_sent && music < at + want) {
                stop_sent = engine->push_command(Command::make_transport(
                    TransportAction::stop, static_cast<std::uint32_t>(std::max<std::int64_t>(0, music - at))));
                if (!stop_sent) {
                    return finish(failed("the engine's queue is full", out, std::min(out, music)));
                }
            }
            engine->render(outs, 2, n);
            at += n;
            if (settings_.stems) {
                line.rendered(n);
            }
            drain(*engine);
            if (const std::uint64_t now = engine->keys_not_cached(); now != missed) {
                // A key without a copy was played (and was silent): render it
                // before the next block, so it sounds from then on.
                missed = now;
                for (std::size_t t = 0; t < engine->track_count(); ++t) {
                    (void)engine->pitch_cache(t, SoundSlot::a).render_all();
                    (void)engine->pitch_cache(t, SoundSlot::b).render_all();
                }
            }
            if (at <= latency) {
                continue; // the limiter's delay: before bar 1
            }
            std::uint32_t give = n;
            if (tail.kind == ExportTailKind::until_silence) {
                for (std::uint32_t i = 0; i < n; ++i) {
                    if (out + i < music) {
                        continue;
                    }
                    const bool silent = std::abs(left[i]) < threshold && std::abs(right[i]) < threshold;
                    quiet = silent ? quiet + 1 : 0;
                    if (quiet >= hold || out + i + 1 >= music + tail_max) {
                        give = i + 1;
                        ended = true;
                        break;
                    }
                }
            }
            ExportBlock b;
            b.first_frame = out;
            b.frames = give;
            b.master = {left.data(), right.data()};
            b.tracks = track_views;
            if (!sink.write(b)) {
                return finish(failed("the sink refused a block", out, std::min(out, music)));
            }
            if (settings_.stems) {
                line.handed(give);
            }
            out += give;
            frames_done_.store(out, std::memory_order_relaxed);
            if (tail.kind == ExportTailKind::until_silence) {
                if (ended) {
                    total = out;
                } else if (out >= music) {
                    total = std::max(total, out + hold - quiet);
                }
                frames_total_.store(total, std::memory_order_relaxed);
            } else if (out >= total) {
                ended = true;
            }
        }
        frames_total_.store(out, std::memory_order_relaxed);
        ExportResult r;
        r.status = ExportStatus::done;
        r.frames = out;
        r.music_frames = std::min(out, music);
        if (settings_.stems) {
            r.track_peaks = line.peaks;
        }
        return finish(std::move(r));
    } catch (const std::exception& e) {
        return finish(failed(e.what()));
    } catch (...) {
        return finish(failed("unknown error"));
    }
}

} // namespace pun::engine
