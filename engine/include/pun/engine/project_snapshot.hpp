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
#include <pun/engine/resampler.hpp>
#include <pun/engine/sample.hpp>

#include <cstdint>
#include <memory>

namespace pun::engine {

// One sample mapped to every key (ADR 0006). A note plays the sample at
// rate 2^((note - root_key + fine_tune_cents / 100) / 12)
//         x (sample's sample rate / engine sample rate).
struct SamplerZone {
    std::shared_ptr<const Sample> sample; // nullptr: notes are silent
    std::uint8_t root_key = 60;           // the note that plays the sample at its own pitch
    double fine_tune_cents = 0.0;         // + raises the pitch
    AmpEnvelopeSettings amp;
    ResamplerKind resampler = ResamplerKind::linear;
};

struct ProjectSnapshot {
    float master_gain = 1.0f; // linear gain on the engine's output
    SamplerZone zone;
};

} // namespace pun::engine
