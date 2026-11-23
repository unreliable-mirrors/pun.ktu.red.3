#pragma once

// The immutable project data the audio thread reads (ADR 0003). Built on the
// control thread, handed over through SnapshotExchange, picked up by the
// engine at the start of a block and read for the whole block.
//
// Minimal for now (issue #3); instruments, clips, scenes and automation
// join in later issues.

namespace pun::engine {

struct ProjectSnapshot {
    float master_gain = 1.0f; // linear gain on the engine's output
};

} // namespace pun::engine
