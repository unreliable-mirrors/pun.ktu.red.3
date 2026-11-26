// SETS (issue #135, ADR 0166): the engine's SetState, capture and restore,
// and the change counter behind the unsaved dot.

#include <pun/engine/engine.hpp>
#include <pun/engine/set_state.hpp>

#include <catch2/catch_test_macros.hpp>

#include <limits>
#include <vector>

using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::SetState;

namespace {

void render_seconds(Engine& engine, double seconds)
{
    std::vector<float> l(256), r(256);
    float* outputs[] = {l.data(), r.data()};
    const int blocks = static_cast<int>(seconds * 48000.0 / 256.0) + 1;
    for (int b = 0; b < blocks; ++b) {
        engine.render(outputs, 2, 256);
    }
}

} // namespace

TEST_CASE("an empty set is 120 BPM in 4/4", "[sets]")
{
    Engine engine;
    const SetState s = engine.capture_set();
    CHECK(s.transport.tempo_bpm == 120.0);
    CHECK(s.transport.beats_per_bar == 4);
    CHECK(s.transport.beat_unit == 4);
    CHECK(s == SetState{});
}

TEST_CASE("a restored set's tempo is captured and played", "[sets]")
{
    Engine engine;
    engine.prepare(48000.0, 256);
    SetState s;
    s.transport.tempo_bpm = 133.37;
    REQUIRE(engine.restore_set(s));
    CHECK(engine.capture_set() == s); // at once, before the audio thread takes it
    render_seconds(engine, 1.0);      // the tempo applies from the next beat
    CHECK(engine.tempo_bpm() == 133.37);
    CHECK(engine.capture_set() == s);
}

TEST_CASE("restoring a set clamps its values", "[sets]")
{
    Engine engine;
    SetState s;
    s.transport.tempo_bpm = 5000.0;
    s.transport.beats_per_bar = 0;
    s.transport.beat_unit = 6;
    REQUIRE(engine.restore_set(s));
    CHECK(engine.capture_set().transport.tempo_bpm == pun::engine::set_tempo_max_bpm);

    pun::engine::clamp_set_state(s);
    CHECK(s.transport.tempo_bpm == pun::engine::set_tempo_max_bpm);
    CHECK(s.transport.beats_per_bar == 1);
    CHECK(s.transport.beat_unit == 4);

    SetState low;
    low.transport.tempo_bpm = std::numeric_limits<double>::quiet_NaN();
    low.transport.beats_per_bar = 99;
    low.transport.beat_unit = 0;
    pun::engine::clamp_set_state(low);
    CHECK(low.transport.tempo_bpm == 120.0);
    CHECK(low.transport.beats_per_bar == pun::engine::set_beats_per_bar_max);
    CHECK(low.transport.beat_unit == 1);
}

TEST_CASE("a change to set state bumps the set revision", "[sets]")
{
    Engine engine;
    const auto r0 = engine.set_revision();

    REQUIRE(engine.push_command(Command::make_set_tempo(140.0)));
    const auto r1 = engine.set_revision();
    CHECK(r1 != r0);

    // The same tempo again, or one the clock refuses: no change.
    REQUIRE(engine.push_command(Command::make_set_tempo(140.0)));
    REQUIRE(engine.push_command(Command::make_set_tempo(0.0)));
    REQUIRE(engine.push_command(Command::make_set_tempo(std::numeric_limits<double>::quiet_NaN())));
    CHECK(engine.set_revision() == r1);

    // Other commands are not set state.
    REQUIRE(engine.push_command(Command::make_transport(pun::engine::TransportAction::start)));
    CHECK(engine.set_revision() == r1);

    // A restore that changes the tempo bumps it; one that changes nothing doesn't.
    SetState s;
    s.transport.tempo_bpm = 90.0;
    REQUIRE(engine.restore_set(s));
    const auto r2 = engine.set_revision();
    CHECK(r2 != r1);
    REQUIRE(engine.restore_set(s));
    CHECK(engine.set_revision() == r2);
}
