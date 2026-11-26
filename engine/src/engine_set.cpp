// SETS (issue #135, ADR 0166): capture and restore a set's state, and the
// change counter behind the unsaved dot. Control thread only; the audio
// thread does no work for any of it.

#include <pun/engine/engine.hpp>
#include <pun/engine/set_state.hpp>

#include <algorithm>
#include <cmath>

namespace pun::engine {

void clamp_set_state(SetState& state) noexcept
{
    SetTransport& t = state.transport;
    t.tempo_bpm = std::isnan(t.tempo_bpm) ? SetTransport{}.tempo_bpm
                                          : std::clamp(t.tempo_bpm, set_tempo_min_bpm, set_tempo_max_bpm);
    t.beats_per_bar = std::clamp(t.beats_per_bar, set_beats_per_bar_min, set_beats_per_bar_max);
    const std::uint32_t unit = std::clamp(t.beat_unit, set_beat_unit_min, set_beat_unit_max);
    std::uint32_t pow2 = 1;
    while (pow2 * 2 <= unit) {
        pow2 *= 2;
    }
    t.beat_unit = pow2;
}

void Engine::note_set_command(const Command& command) noexcept
{
    if (command.type == CommandType::set_tempo) {
        const double bpm = command.payload.set_tempo.bpm;
        // The clock refuses what it cannot follow (and NaN): no change then.
        if (bpm >= InternalClock::min_tempo_bpm && bpm <= InternalClock::max_tempo_bpm && bpm != set_tempo_bpm_) {
            set_tempo_bpm_ = bpm;
            set_revision_.fetch_add(1, std::memory_order_acq_rel);
        }
    }
}

SetState Engine::capture_set() const noexcept
{
    SetState state;
    state.transport.tempo_bpm = set_tempo_bpm_;
    state.transport.beats_per_bar = beats_per_bar();
    state.transport.beat_unit = 4; // the engine is 4/4 only for now
    return state;
}

bool Engine::restore_set(const SetState& state) noexcept
{
    SetState s = state;
    clamp_set_state(s);
    bool ok = true;
    if (s.transport.tempo_bpm != set_tempo_bpm_) {
        ok = push_command(Command::make_set_tempo(s.transport.tempo_bpm)) && ok;
    }
    // The metre: kept in the set, not applied (the clock is 4/4 only).
    return ok;
}

} // namespace pun::engine
