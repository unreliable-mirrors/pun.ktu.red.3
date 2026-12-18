// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// PRINT FX (issue #446, ADR 0469): see midi_fx_print.hpp.

#include <pun/engine/midi_fx_print.hpp>

#include <pun/engine/clock.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/engine/mod_params.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <memory>
#include <tuple>
#include <vector>

namespace pun::engine {

namespace {

// The print's frames: a beat is 24000 of them whatever the tempo (the rate
// follows the tempo), so a clip tick is exactly 25 frames and the engine's
// "tick q of a beat of L frames sounds at ceil(q L / 960)" is 25 q.
constexpr std::int64_t beat_frames = 24000;
constexpr std::int64_t tick_frames = beat_frames / static_cast<std::int64_t>(ticks_per_beat);
static_assert(tick_frames * static_cast<std::int64_t>(ticks_per_beat) == beat_frames);
constexpr std::uint32_t block_frames = 512;

struct ClipEvent {
    std::int64_t frame = 0;
    std::uint8_t pitch = 0;
    std::uint8_t velocity = 0;
    bool on = false;
};

struct Printed {
    std::int64_t start = 0; // ticks from the first pass's start
    std::int64_t length = 0;
    std::uint8_t pitch = 0;
    std::uint8_t velocity = 0;
    friend bool operator==(const Printed&, const Printed&) = default;
    friend bool operator<(const Printed& a, const Printed& b) noexcept
    {
        return std::tie(a.start, a.pitch, a.length, a.velocity) < std::tie(b.start, b.pitch, b.length, b.velocity);
    }
};

std::int64_t to_tick(std::int64_t frame) noexcept
{
    return (frame + tick_frames / 2) / tick_frames;
}

class Recorder final : public MidiNoteSink {
public:
    ModMatrix* mod = nullptr;
    std::uint32_t track = 0;
    std::int64_t block_start = 0;
    std::vector<Printed> notes;

    void midi_fx_out(const MidiNote& n, std::int64_t now) noexcept override
    {
        if (mod != nullptr && mod->hears_notes()) {
            mod->note(ModNote{track, n.pitch, n.velocity, n.on}, static_cast<std::uint32_t>(now - block_start));
        }
        const std::size_t p = n.pitch & 127u;
        if (n.on) {
            close(p, now); // a legato note (OFFSET's move): a note of its own; its old pitch ends right after
            open_[p] = now;
            velocity_[p] = static_cast<std::uint8_t>(
                std::clamp(static_cast<int>(std::lround(n.velocity * 127.0f)), 1, 127));
        } else {
            close(p, now);
        }
    }

    void close_all(std::int64_t now)
    {
        for (std::size_t p = 0; p < 128; ++p) {
            close(p, now);
        }
    }

private:
    void close(std::size_t p, std::int64_t now)
    {
        if (open_[p] < 0) {
            return;
        }
        const std::int64_t start = to_tick(open_[p]);
        notes.push_back(Printed{start, std::max<std::int64_t>(1, to_tick(now) - start), static_cast<std::uint8_t>(p),
                                velocity_[p]});
        open_[p] = -1;
    }

    std::array<std::int64_t, 128> open_ = [] {
        std::array<std::int64_t, 128> a{};
        a.fill(-1);
        return a;
    }();
    std::array<std::uint8_t, 128> velocity_{};
};

// The grid the print runs on: frame f of the print is grid frame
// origin + f (origin: the clip's tick 0 on the grid, in frames).
struct PrintGrid {
    double rate = 48000.0;
    double tempo = 120.0;
    std::uint32_t bpb = 4;
    std::int64_t origin = 0;
    std::int64_t meter_beat = 0;

    [[nodiscard]] GridState at(std::int64_t frame) const noexcept
    {
        const std::int64_t a = origin + frame;
        GridState g;
        g.beat_position = static_cast<double>(a) / static_cast<double>(beat_frames);
        g.tempo_bpm = tempo;
        g.next_tempo_bpm = tempo;
        g.beats_per_bar = bpb;
        g.next_beats_per_bar = bpb;
        g.next_beat = a >= 0 ? (a + beat_frames - 1) / beat_frames : -((-a) / beat_frames);
        g.frames_to_next_beat = g.next_beat * beat_frames - a;
        g.beat_frames = beat_frames;
        g.meter_beat = meter_beat;
        g.meter_bar = 0;
        return g;
    }

    [[nodiscard]] MidiFxTime time(std::int64_t frame) const noexcept
    {
        const GridState g = at(frame);
        MidiFxTime t;
        t.now = frame;
        t.sample_rate = rate;
        t.grid_beat = g.beat_position;
        t.beat_frames = static_cast<double>(beat_frames);
        t.frames_to_next_beat = g.frames_to_next_beat;
        t.next_beat = g.next_beat;
        t.beats_per_bar = bpb;
        t.meter_beat = meter_beat;
        t.tempo_bpm = tempo;
        t.playing = true;
        t.song_beat = g.beat_position;
        return t;
    }
};

// The notes starting in passes [from, from + n), moved to start at 0, sorted.
std::vector<Printed> window(const std::vector<Printed>& all, std::int64_t pass_ticks, std::uint32_t from,
                            std::uint32_t n)
{
    std::vector<Printed> v;
    const std::int64_t lo = pass_ticks * from;
    const std::int64_t hi = pass_ticks * (from + n);
    for (const Printed& p : all) {
        if (p.start >= lo && p.start < hi) {
            Printed q = p;
            q.start -= lo;
            v.push_back(q);
        }
    }
    std::sort(v.begin(), v.end());
    return v;
}

} // namespace

std::uint32_t midi_fx_print_slots(const MidiFxChainStatus& chain) noexcept
{
    if (chain.bypass) {
        return 0;
    }
    std::uint32_t slots = 0;
    for (std::size_t s = 0; s < midi_fx_slot_count; ++s) {
        if (chain.slots[s].on && midi_fx_printable(chain.slots[s].type)) {
            slots |= std::uint32_t{1} << s;
        }
    }
    return slots;
}

MidiFxPrint print_midi_fx(const ClipContents& source, const MidiFxChainStatus& status, const MidiFxPrintSetup& setup)
{
    MidiFxPrint result;
    result.slots = midi_fx_print_slots(status);
    if (result.slots == 0) {
        return result;
    }
    const ClipContents clip = normalize(source);
    const double tempo = setup.tempo_bpm > 0.0 ? std::clamp(setup.tempo_bpm, 1.0, 999.0) : 120.0;
    const std::uint32_t bpb = setup.beats_per_bar > 0 ? setup.beats_per_bar : clip_beats_per_bar;
    const double rate = tempo / 60.0 * static_cast<double>(beat_frames);
    PrintGrid grid;
    grid.rate = rate;
    grid.tempo = tempo;
    grid.bpb = bpb;
    grid.origin = std::llround(setup.start_beat * static_cast<double>(beat_frames));
    grid.meter_beat = setup.meter_beat;

    // The chain: the printable effects that are ON, in their own slots (the
    // modulation sums are by slot), with their settings.
    MidiFxChain chain;
    chain.prepare(rate);
    for (std::size_t s = 0; s < midi_fx_slot_count; ++s) {
        if ((result.slots >> s & 1u) == 0) {
            continue;
        }
        (void)chain.set(s, status.slots[s].type);
        for (std::size_t i = 0; i < midi_fx_param_count; ++i) {
            (void)chain.set_param(s, i, status.slots[s].params.values[i]);
        }
    }

    // Its modulation, from the bank.
    std::unique_ptr<ModMatrix> mod;
    if (setup.bank != nullptr && setup.bank->assignment_count() > 0 && setup.track < setup.track_count) {
        mod = std::make_unique<ModMatrix>();
        mod->init(setup.track_count);
        mod->prepare(rate, block_frames, *setup.bank);
    }

    // The passes to play: enough to see a repeat of up to max_n - 1 passes
    // twice, and one more (notes still sounding at the end are cut there).
    const std::uint32_t max_n = std::max<std::uint32_t>(
        1, std::min<std::uint32_t>(std::max<std::uint32_t>(setup.max_passes, 1), ClipContents::max_beats / clip.beats));
    const std::uint32_t passes = std::max(max_n, 2 * (max_n - 1)) + 1;
    const auto pass_ticks = static_cast<std::int64_t>(clip.length_ticks());
    const std::int64_t pass_frames = pass_ticks * tick_frames;
    const std::int64_t total = pass_frames * passes;

    std::vector<ClipEvent> events;
    events.reserve(clip.notes.size() * 2 * passes);
    for (std::uint32_t k = 0; k < passes; ++k) {
        const std::int64_t base = pass_frames * k;
        for (const ClipNote& n : clip.notes) {
            events.push_back({base + static_cast<std::int64_t>(n.start) * tick_frames, n.pitch, n.velocity, true});
            events.push_back({base + static_cast<std::int64_t>(n.end()) * tick_frames, n.pitch, 0, false});
        }
    }
    // By frame; on a frame the notes off first (the clip player's order),
    // then the notes on in the clip's order (stable).
    std::stable_sort(events.begin(), events.end(), [](const ClipEvent& a, const ClipEvent& b) {
        return a.frame != b.frame ? a.frame < b.frame : (!a.on && b.on);
    });

    Recorder sink;
    sink.mod = mod.get();
    sink.track = static_cast<std::uint32_t>(setup.track);

    std::int32_t last_sub = -1;
    const auto mod_update = [&] {
        if (!mod) {
            return;
        }
        const std::uint32_t evaluated = mod->evaluated();
        if (evaluated == 0) {
            return;
        }
        const float* off[midi_fx_mod_size] = {};
        bool any = false;
        if (mod->any_target()) {
            for (std::size_t i = 0; i < midi_fx_mod_size; ++i) {
                off[i] = mod->offsets(
                    mod->index().midi_fx(setup.track, i / midi_fx_mod_params, i % midi_fx_mod_params));
                any = any || off[i] != nullptr;
            }
        }
        if (!any) {
            chain.modulate(nullptr);
            return;
        }
        const auto k = static_cast<std::int32_t>(evaluated - 1);
        if (k == last_sub) {
            return;
        }
        last_sub = k;
        float sums[midi_fx_mod_size];
        for (std::size_t i = 0; i < midi_fx_mod_size; ++i) {
            sums[i] = off[i] != nullptr ? off[i][k] : 0.0f;
            if (sums[i] != 0.0f && (result.slots >> (i / midi_fx_mod_params) & 1u) != 0) {
                result.modulated = true;
            }
        }
        chain.modulate(sums);
    };
    const auto arp_velocity = [&](std::uint32_t pos) {
        if (!mod) {
            return;
        }
        for (std::uint32_t mask = chain.arp_slots(); mask != 0; mask &= mask - 1) {
            const auto slot = static_cast<std::size_t>(std::countr_zero(mask));
            const float sum = mod->sum_at(midi_fx_address(setup.track, slot, ArpMidiEffect::velocity), pos);
            result.modulated = result.modulated || sum != 0.0f;
            chain.set_arp_velocity(slot, sum);
        }
    };

    std::size_t next_event = 0;
    for (std::int64_t start = 0; start < total; start += block_frames) {
        const auto frames = static_cast<std::uint32_t>(std::min<std::int64_t>(block_frames, total - start));
        sink.block_start = start;
        last_sub = -1;
        if (mod) {
            mod->begin_block(frames, setup.track);
            mod->set_time(0, grid.at(start));
        }
        chain.sync(grid.time(start), sink);
        std::uint32_t pos = 0;
        while (pos < frames) {
            const std::int64_t now = start + pos;
            if (mod && mod->running() && pos > 0) {
                mod->set_time(pos, grid.at(now));
            }
            mod_update();
            const MidiFxTime time = grid.time(now);
            for (; next_event < events.size() && events[next_event].frame <= now; ++next_event) {
                const ClipEvent& e = events[next_event];
                chain.note(MidiNote{e.pitch, e.on ? static_cast<float>(e.velocity) / 127.0f : 0.0f, e.on}, time, sink);
            }
            std::uint32_t end = frames;
            if (next_event < events.size()) {
                end = static_cast<std::uint32_t>(std::min<std::int64_t>(end, events[next_event].frame - start));
            }
            // What the engine's midi_fx_advance() does for one chain.
            std::int64_t next = midi_fx_never;
            if (chain.running() > 0) {
                MidiFxTime t = time;
                if (!chain.follows_mod()) {
                    if (chain.next_due() <= now) {
                        arp_velocity(pos);
                        chain.advance(t, sink);
                    }
                } else {
                    if (mod) {
                        mod->advance(pos + 1);
                        mod_update();
                        t.mod_high = mod->high();
                    }
                    if (chain.next_due() <= now || chain.mod_wake()) {
                        arp_velocity(pos);
                        chain.advance(t, sink);
                    }
                    if (chain.mod_wake()) {
                        end = std::min(end, (pos / mod_sub_block + 1) * mod_sub_block);
                    }
                }
                next = chain.next_due();
            }
            if (next != midi_fx_never) {
                const std::int64_t frames_to = std::max<std::int64_t>(next - now, 1);
                if (frames_to < static_cast<std::int64_t>(end - pos)) {
                    end = pos + static_cast<std::uint32_t>(frames_to);
                }
            }
            end = std::max(end, pos + 1);
            if (mod) {
                mod->advance(end);
            }
            pos = end;
        }
        if (mod) {
            mod->advance(frames);
            mod_update();
            mod->end_block();
        }
    }
    sink.close_all(total);

    // The fewest passes whose output repeats.
    std::uint32_t n = max_n;
    for (std::uint32_t c = 1; c < max_n; ++c) {
        if (window(sink.notes, pass_ticks, 0, c) == window(sink.notes, pass_ticks, c, c)) {
            n = c;
            break;
        }
    }
    const std::vector<Printed> kept = window(sink.notes, pass_ticks, 0, n);

    ClipContents out;
    out.name = clip.name;
    out.beats = clip.beats * n;
    out.step = clip.step;
    out.quantize = clip.quantize;
    out.text = clip.text;
    out.notes.reserve(kept.size());
    for (const Printed& p : kept) {
        out.notes.push_back(ClipNote{p.pitch, static_cast<ClipTick>(p.start), static_cast<ClipTick>(p.length),
                                     p.velocity, false});
    }
    result.contents = normalize(std::move(out));
    result.passes = n;
    return result;
}

} // namespace pun::engine
