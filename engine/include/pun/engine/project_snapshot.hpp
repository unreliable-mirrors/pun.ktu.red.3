#pragma once

// The immutable project data the audio thread reads (ADR 0003). Built on the
// control thread, handed over through SnapshotExchange, picked up by the
// engine at the start of a block and read for the whole block.
//
// Minimal for now: a master gain (issue #3) and one sampler zone mapped
// across the whole keyboard (issue #4). Instruments with several zones,
// clips, scenes and automation join in later issues.
//
// Samples are shared between snapshots (std::shared_ptr, structural
// sharing, ADR 0003): publishing a new snapshot with the same sample copies
// a pointer, not the audio. The last snapshot holding a sample frees it,
// on the housekeeping thread. A voice keeps the snapshot it started under
// alive until it has finished (see Engine), so replacing the sample while
// notes play is safe.

#include <pun/engine/amp_envelope.hpp>
#include <pun/engine/loop.hpp>
#include <pun/engine/resampler.hpp>
#include <pun/engine/sample.hpp>
#include <pun/engine/sound_shape.hpp>

#include <cstdint>
#include <memory>

namespace pun::engine {

enum class PlayDirection : std::uint8_t {
    forward,
    reverse,
    ping_pong, // P-P: needs the loop (direction_refusal); turns at its points (issue #22)
};

// One sample mapped to every key (ADR 0006, 0024, 0027). The root key (with
// no fine tune) plays the sample as is, at
//   rate = sample's sample rate / engine sample rate.
// Every other key plays the sound pitch-shifted by
//   note - root_key + fine_tune_cents / 100 semitones,
// keeping its duration: from the pitch cache's copy for that key if there
// is one (pitch_cache.hpp), else through a live shifter if the zone may play
// un-cached keys, else not at all (see VoicePool::note_on).
//
// Shaping (issue #11, ADR 0024 steps 2-3): with `source` set, the zone plays
// the source trimmed and varispeeded by `shape`. The source stays whole; the
// Engine renders the shaped sound off the audio thread and publishes the
// snapshot with `sample` set to it (the caller's `sample` is ignored then)
// and `shape_readout` describing it. Without `source`, `sample` plays as
// given (and `shape` is ignored).
struct SamplerZone {
    std::shared_ptr<const Sample> sample; // the playable sound; nullptr: notes are silent
    std::shared_ptr<const Sample> source; // the sound as recorded or loaded, kept whole (nullptr: no shaping)
    SoundShape shape;                     // trim and time applied to `source`
    ShapeReadout shape_readout;           // set by the Engine: what `sample` is (trim, speed, readouts)
    std::uint8_t root_key = 60;           // the note that plays the sample at its own pitch
    double fine_tune_cents = 0.0;         // + raises the pitch
    AmpEnvelopeSettings amp;
    ResamplerKind resampler = ResamplerKind::sinc; // linear: cheap, aliases (issue #10)
    // The zone of the selected track (ADR 0027; tracks don't exist yet): it
    // may play keys that are not cached yet through the voice pool's few
    // live shifters, 16 ms late. Without it, un-cached keys are reported
    // (Event key_not_cached) and not sounded. With one zone today, it is the
    // selected one.
    bool may_play_uncached = true;
    // Playback direction (issue #16, ADR 0010): reverse starts at the shaped
    // sound's last frame and runs to its first, for every key (root, cached
    // copies read backwards, live). Changing it while notes sound turns them
    // around where they are, with a short crossfade (VoicePool). ping_pong
    // (issue #22) alternates at the loop's points; without the loop it is
    // refused (direction_refusal) and the zone plays forward.
    PlayDirection direction = PlayDirection::forward;
    // The loop (issue #22, loop.hpp): in source frames like S and E (the
    // sample's frames without a source). Moving it while notes sound moves
    // their loop without a glitch (VoicePool).
    ZoneLoop loop;
};

// Why the zone's direction cannot be used as set (ADR 0025), or nullptr:
// P-P without the loop. The engine then plays the zone forward.
[[nodiscard]] inline const char* direction_refusal(const SamplerZone& zone) noexcept
{
    return zone.direction == PlayDirection::ping_pong && !zone.loop.on ? "P-P NEEDS LOOP" : nullptr;
}

struct ProjectSnapshot {
    float master_gain = 1.0f; // linear gain on the engine's output
    SamplerZone zone;
};

} // namespace pun::engine
