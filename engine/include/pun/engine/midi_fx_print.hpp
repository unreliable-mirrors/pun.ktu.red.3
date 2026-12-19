// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// PRINT FX (issue #446, ADR 0469): a clip's notes through a track's MIDI FX
// chain, worked out offline, as notes of a new clip.
//
// The print runs the real MIDI FX code (a MidiFxChain of its own, with the
// track's printable effects in their slots, their types, ON and settings)
// over the clip's note events, looping the clip, in frames as the engine
// renders them: notes off before notes on on a frame, each effect's
// scheduled events at their exact frames, the advance() after a frame's
// notes (issue #153). The clip's tick 0 sits on the grid where it will
// (MidiFxPrintSetup::start_beat: the engine gives the loop start the print
// lands on) at the set's tempo and meter, so ARP steps, swing, FEEL, gates,
// LATCH, CHORD strums (ms or synced) and OFFSET fall where they do when the
// clip plays there.
//
// Modulation: a ModMatrix of its own, prepared from the engine's bank (the
// control thread's copy), runs beside it from the clip's first bar, in
// blocks as the engine's, and its sums reach the chain as they do live
// (MidiFxChain::modulate at each sub-block, the ARP's Velocity at the note's
// frame, rate MOD from the modulators' highs). Its modulators start settled
// (a free LFO from its start, a RANDOM's own sequence: one take); NOTE
// modulators hear this track's printed notes; SCENE modulators sit at their
// DEFAULT; other tracks' notes, live input and pressure aren't heard.
//
// Printable: ARP, CHORD, OFFSET (midi_fx_printable). GLIDE (and the test
// effect) is left out of the run and stays live. Under BYPASS nothing
// prints.
//
// Length (ADR 0469, 3): the clip is played up to `max_passes` times; the
// printed clip is the fewest passes n (1..max_passes) whose output repeats
// (passes n..2n-1 are passes 0..n-1 again), else max_passes; n x the
// clip's beats fit in ClipContents::max_beats.
//
// Control thread (any thread but the audio thread): it allocates.

#include <pun/engine/clip.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/engine/scene.hpp>

#include <cstddef>
#include <cstdint>

namespace pun::engine {

class ModBank;

// ARP, CHORD and OFFSET.
[[nodiscard]] constexpr bool midi_fx_printable(MidiFxType t) noexcept
{
    return t == MidiFxType::arp || t == MidiFxType::chord || t == MidiFxType::offset;
}

// The slots (a bit each) holding a printable effect that is ON; 0 under BYPASS.
[[nodiscard]] std::uint32_t midi_fx_print_slots(const MidiFxChainStatus& chain) noexcept;

struct MidiFxPrintSetup {
    double tempo_bpm = 120.0;
    std::uint32_t beats_per_bar = 4;
    std::uint32_t max_passes = 4;
    // Where the clip's tick 0 falls on the bar grid (a grid beat: the ARP's
    // steps and the synced modulators sit on the grid), and the meter's
    // anchor there (MidiFxTime::meter_beat).
    double start_beat = 0.0;
    std::int64_t meter_beat = 0;
    // Modulation (nullptr: none): the bank, the track the chain is on and the
    // engine's track count (the targets' addresses).
    const ModBank* bank = nullptr;
    std::size_t track = 0;
    std::size_t track_count = 1;
};

struct MidiFxPrint {
    ClipContents contents;   // the printed notes (normalised); name, step, quantize and TEXT the clip's
    std::uint32_t passes = 0; // the clip's passes it holds (0: nothing printed)
    std::uint32_t slots = 0;  // the slots printed (midi_fx_print_slots)
    bool modulated = false;   // a modulator reached a printed effect's setting
};

// The print of `clip` through `chain` (its printable ON effects). passes 0
// when nothing prints (no such effect, BYPASS).
[[nodiscard]] MidiFxPrint print_midi_fx(const ClipContents& clip, const MidiFxChainStatus& chain,
                                        const MidiFxPrintSetup& setup);

// What Engine::print_midi_fx did.
enum class PrintFxStatus : std::uint8_t {
    done,
    no_such_clip, // no such track or clip
    nothing,   // no printable effect ON, or BYPASS
    recording, // a REC pass is armed or recording into the clip
    busy,      // the command queue is full, or an id too large: nothing changed
};

struct PrintFxResult {
    PrintFxStatus status = PrintFxStatus::no_such_clip;
    ClipId original = no_clip;
    ClipId printed = no_clip;
    std::uint32_t passes = 0;  // the original's passes the print holds (1..4)
    std::uint32_t slots = 0;   // the effects switched OFF (a bit per slot)
    SceneId scene = no_scene;  // the scene whose slot now holds the print (no_scene: none)
    bool waits = false;        // it lands at the clip's next loop start (the track plays it)
    bool modulated = false;    // a modulator moved a printed setting

    [[nodiscard]] explicit operator bool() const noexcept { return status == PrintFxStatus::done; }
};

} // namespace pun::engine
