#pragma once

// The modulation matrix (issue #108, ADR 0064, 0135, 0136): one global bank
// of 16 modulators and up to 256 assignments, all allocated up front.
//
// - ModBank: the modulators' settings and the assignment table, and the
//   rules for changing them (assign or change, remove, clear, refused when
//   full). The Engine keeps one on the control thread (what the UI reads,
//   and where a request is refused at once) and the matrix keeps one on the
//   audio thread; both apply the same ModRequests in the same order.
// - ModMatrix: the audio thread's side. Once per 32-frame sub-block of an
//   engine block (sub-block k: frames [32k, min(32k + 32, frames))), the
//   modulators run in bank order (M1 first), then every assignment adds
//   depth x source into its target's sum for that sub-block. A target is
//   found by its dense index (ModParamIndex); offsets() gives the block's
//   per-sub-block sums of one target, or nullptr when nothing modulates it.
//   The processor adds the sum to its base in 0..1, clamps and maps back:
//   effective = clamp(base + sum, 0, 1).
// - Sources: every modulator puts out 0..1. A BI assignment hears it as
//   2v - 1 (-1..1, swinging around the base), a UNI one as v (0..1, pushing
//   from it); a negative depth inverts. A modulator switched off (`on`
//   false) adds nothing.
//
// The types (ADR 0064): LFO, ENV, NOTE, RANDOM, STEP and MACRO. MACRO (#108)
// and LFO (#109, ADR 0137) run; the others come with #110-#113 (a modulator
// of a type not built yet puts out 0). A type's settings are its slots in
// ModulatorSettings::values, named by its own enum (MacroSetting, ...).
//
// Time and events (ADR 0137): the render loop tells the matrix where the
// bar grid is (set_time: at the block's start and at the start of each
// stretch, before that stretch's notes), feeds it every track's notes after
// their MIDI FX at their frames (note) and every scene launch at its frame
// (scene_launch). A modulator's value in a sub-block is its value at the
// sub-block's first frame.
//
// No allocation, locks, I/O or waiting on the audio thread (ADR 0003):
// ModMatrix allocates in init() / prepare() (control thread).

#include <pun/engine/clock.hpp>
#include <pun/engine/mod_params.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace pun::engine {

inline constexpr std::size_t modulator_count = 16;
inline constexpr std::size_t mod_assignment_capacity = 256;
inline constexpr std::uint32_t mod_sub_block = 32; // frames
inline constexpr std::size_t mod_setting_count = 16;

enum class ModType : std::uint8_t { none, lfo, env, note, random, step, macro };
enum class ModPolarity : std::uint8_t { bi, uni };

// ADR 0064: LFO and RANDOM swing (BI); ENV, NOTE, STEP and MACRO push (UNI).
[[nodiscard]] constexpr ModPolarity default_polarity(ModType type) noexcept
{
    return type == ModType::lfo || type == ModType::random ? ModPolarity::bi : ModPolarity::uni;
}

// MACRO's settings: its value (0..1) and how long it glides to a new one
// (linear, 0..10000 ms; 0 jumps).
enum class MacroSetting : std::uint8_t { value, smoothing_ms };
inline constexpr float macro_smoothing_max_ms = 10000.0f;
inline constexpr float macro_default_smoothing_ms = 20.0f;

// LFO's settings (issue #109, ADR 0064, 0137). Choices are stored as whole
// numbers (clamp_modulator_setting rounds them).
// - shape: LfoShape (SINE, TRIANGLE, SAW, SQUARE, S&H).
// - rate_mode: LfoRateMode, synced to the bar grid or FREE in Hz.
// - division: synced cycle, 0..8: 1/32, 1/16, 1/8, 1/4, 1/2, 1 bar, 2, 4,
//   8 bars (a beat is a quarter note; a bar is the grid's beats per bar).
// - feel: LfoFeel, the synced cycle straight, triplet (x 2/3) or dotted
//   (x 3/2), as TREMOLO's and ARP's feel (0079, 0096).
// - free_hz: FREE's rate, 0.01..40 Hz.
// - phase_deg: the phase offset, 0..360 degrees (added before the shape).
// - retrigger: LfoRetrigger FREE / NOTE / SCENE.
// - note_track: the track whose note-ons (after its MIDI FX) restart a NOTE
//   LFO, 0..255 (a track the engine doesn't have never restarts it; SEL is
//   #118).
enum class LfoSetting : std::uint8_t { shape, rate_mode, division, feel, free_hz, phase_deg, retrigger, note_track };
enum class LfoShape : std::uint8_t { sine, triangle, saw, square, sample_hold };
enum class LfoRateMode : std::uint8_t { synced, free };
enum class LfoFeel : std::uint8_t { straight, triplet, dotted };
enum class LfoRetrigger : std::uint8_t { free, note, scene };
inline constexpr std::size_t lfo_shape_count = 5;
inline constexpr std::size_t lfo_division_count = 9;
inline constexpr std::size_t lfo_default_division = 5; // 1 bar
inline constexpr float lfo_min_hz = 0.01f;
inline constexpr float lfo_max_hz = 40.0f;
inline constexpr float lfo_default_hz = 1.0f;
// A division's cycle in beats (bars as `beats_per_bar` beats), feel applied.
[[nodiscard]] double lfo_cycle_beats(std::size_t division, LfoFeel feel, std::uint32_t beats_per_bar) noexcept;
// The shape's value (0..1) at `position` cycles (any real number: its whole
// part is the cycle, which S&H draws its value from with `seed`). SINE and
// TRIANGLE start at the middle rising, SAW at its bottom rising, SQUARE high
// for the first half; S&H holds a value per cycle.
[[nodiscard]] float lfo_value(LfoShape shape, double position, std::uint32_t seed) noexcept;

// A note of a track after its MIDI FX (issue #109; ENV, NOTE and RANDOM
// hear the same feed, #110-#112).
struct ModNote {
    std::uint32_t track = 0;
    std::uint8_t pitch = 0;
    float velocity = 0.0f;
    bool on = false;
};

struct ModulatorSettings {
    ModType type = ModType::none;
    bool on = true;
    std::array<float, mod_setting_count> values{};
};

// A type's defaults (MACRO: value 0, 20 ms).
[[nodiscard]] ModulatorSettings default_modulator_settings(ModType type) noexcept;
// A setting clamped to its range for the type; NaN is refused (false).
[[nodiscard]] bool clamp_modulator_setting(ModType type, std::size_t setting, float& value) noexcept;

struct ModAssignment {
    std::uint8_t modulator = 0; // 0..15 (M1..M16)
    ModAddress target{};
    float depth = 0.25f;        // -1..1 (clamped)
    ModPolarity polarity = ModPolarity::uni;
    // SEL (ADR 0064, 0135): the target follows the selected track (its
    // track field is replaced by the selected track, by slot). One
    // assignment per (modulator, target, follow_selected).
    bool follow_selected = false;
};

enum class ModResult : std::uint8_t {
    ok,
    invalid,    // a modulator out of range, a target not modulatable, a modulator's own setting, NaN
    full,       // 256 assignments: no room (the message is the UI's)
    not_found,  // remove: no such assignment
    queue_full, // Engine: the command could not be sent; nothing changed
};

enum class ModOp : std::uint8_t { set_modulator, set_setting, assign, remove, clear };

// One change to the bank. Built by the Engine's modulation calls.
struct ModRequest {
    std::uint32_t serial = 0;
    ModOp op = ModOp::clear;
    std::uint8_t modulator = 0;
    std::uint8_t setting = 0;      // set_setting
    float value = 0.0f;            // set_setting
    ModulatorSettings settings{};  // set_modulator
    ModAssignment assignment{};    // assign; remove (modulator, target, follow_selected)
};

class ModBank {
public:
    // Applies `request` (as the Engine's calls describe it); false-y results
    // change nothing. `index` checks the targets.
    ModResult apply(const ModRequest& request, const ModParamIndex& index) noexcept;

    [[nodiscard]] const ModulatorSettings& modulator(std::size_t m) const noexcept { return settings_[m]; }
    [[nodiscard]] std::span<const ModAssignment> assignments() const noexcept { return {assignments_.data(), count_}; }
    [[nodiscard]] std::size_t assignment_count() const noexcept { return count_; }
    // The assignment's place in the table, or count when there is none.
    [[nodiscard]] std::size_t find(std::size_t m, const ModAddress& target, bool follow_selected) const noexcept;
    // Assignments of one modulator.
    [[nodiscard]] std::size_t targets_of(std::size_t m) const noexcept;

private:
    std::array<ModulatorSettings, modulator_count> settings_{};
    std::array<ModAssignment, mod_assignment_capacity> assignments_{};
    std::size_t count_ = 0;
};

class ModMatrix {
public:
    // Control thread: the engine's track count (sizes the target lookup).
    void init(std::size_t track_count);
    // Control thread, not while rendering: the sub-block storage for
    // `max_block_size`, the bank as `bank` (the control thread's copy), the
    // modulators settled at their settings.
    void prepare(double sample_rate, std::uint32_t max_block_size, const ModBank& bank);

    [[nodiscard]] const ModParamIndex& index() const noexcept { return index_; }
    [[nodiscard]] const ModBank& bank() const noexcept { return bank_; }

    // Audio thread.
    // A request (from the Engine's side queue), applied where the block is:
    // a sub-block already evaluated keeps its sums; the change is heard from
    // the next one.
    void apply(const ModRequest& request) noexcept;
    // The start of an engine block of `frames` frames; `selected` resolves
    // SEL targets for this block.
    void begin_block(std::uint32_t frames, std::size_t selected) noexcept;
    // Where the bar grid is at frame `frame` of this block (`grid` as the
    // clock gives it there): synced LFOs read the grid's beat at each
    // sub-block's first frame from it, up to the next beat boundary
    // exactly and past it at the tempo from that beat. The engine calls it
    // at the block's start and at each stretch's first frame, before that
    // frame's notes. Only needed while running().
    void set_time(std::uint32_t frame, const GridState& grid) noexcept;
    // A note of a track after its MIDI FX, at frame `frame` of this block
    // (the frame of the stretch being rendered). Cheap to skip when
    // !hears_notes().
    void note(const ModNote& note, std::uint32_t frame) noexcept;
    // A scene launch (a scene started) at frame `frame` of this block.
    void scene_launch(std::uint32_t frame) noexcept;
    // A modulator has a type (set_time is worth calling).
    [[nodiscard]] bool running() const noexcept { return running_; }
    // A modulator listens to notes (an LFO set to NOTE).
    [[nodiscard]] bool hears_notes() const noexcept { return hears_notes_; }
    // Evaluates every sub-block that starts before frame `to` (in this
    // block) and is not evaluated yet.
    void advance(std::uint32_t to) noexcept;
    // The end of the block (after the processors read offsets()).
    void end_block() noexcept;
    // This block's sums for the target with dense index `index`, one per
    // sub-block (evaluated ones), or nullptr when no assignment reaches it.
    [[nodiscard]] const float* offsets(std::size_t index) const noexcept
    {
        const std::int16_t s = slot_of_[index];
        return s < 0 ? nullptr : sums_.data() + static_cast<std::size_t>(s) * stride_;
    }
    // Any target modulated in this block (else offsets() is nullptr for all).
    [[nodiscard]] bool any_target() const noexcept { return slot_count_ > 0; }
    [[nodiscard]] std::uint32_t sub_blocks() const noexcept { return sub_count_; }
    // The modulator's output (0..1) in the last evaluated sub-block.
    [[nodiscard]] float output(std::size_t m) const noexcept { return state_[m].out; }

private:
    struct State {
        float out = 0.0f;
        float target = 0.0f;
        float step = 0.0f;
        std::uint32_t left = 0; // frames still to glide
        ModType type = ModType::none;
        bool sounding = false; // on, and of a type that runs: its assignments add
        // LFO (#109): FREE's position in cycles at the next sub-block's first
        // frame (unbounded: its whole part counts cycles for S&H), and a
        // synced LFO's anchor beat (0, the grid's origin, until a restart).
        double position = 0.0;
        double anchor_beat = 0.0;
        LfoRetrigger retrigger = LfoRetrigger::free;
    };
    void settle(std::size_t m) noexcept;      // jumps to its settings
    void configure(std::size_t m) noexcept;   // follows a change of its settings (glides)
    void refresh() noexcept;                  // running_, hears_notes_
    void restart(std::size_t m, std::uint32_t frame) noexcept; // an LFO restarts at `frame`
    void run(std::size_t m, std::uint32_t start, std::uint32_t frames) noexcept;
    [[nodiscard]] double beat_at(std::uint32_t frame) const noexcept;
    void resolve() noexcept;                  // assignments -> target slots for this block
    void evaluate(std::uint32_t k) noexcept;  // sub-block k

    ModParamIndex index_;
    ModBank bank_;
    std::array<State, modulator_count> state_{};
    double sample_rate_ = 48000.0;

    // Target slots of this block: slot_of_[dense] (-1: none), the dense
    // index of each slot, each slot's sums (stride_ sub-blocks).
    std::vector<std::int16_t> slot_of_;
    std::array<std::uint32_t, mod_assignment_capacity> slot_index_{};
    std::array<std::int16_t, mod_assignment_capacity> slot_of_assignment_{};
    std::vector<float> sums_;
    std::size_t stride_ = 0;
    std::size_t slot_count_ = 0;
    std::uint32_t frames_ = 0;
    std::uint32_t sub_count_ = 0;
    std::uint32_t evaluated_ = 0; // sub-blocks done in this block
    std::size_t selected_ = 0;
    bool dirty_ = true;           // the assignments changed: resolve again
    bool running_ = false;        // a modulator has a type: something to evaluate
    bool hears_notes_ = false;

    // The grid as set_time() gave it: the beat at time_frame_, linear up to
    // the next boundary (time_to_next_ frames on, beat time_next_beat_),
    // then time_after_ beats a frame.
    std::uint32_t time_frame_ = 0;
    double time_beat_ = 0.0;
    double time_slope_ = 0.0;
    double time_to_next_ = 0.0;
    double time_next_beat_ = 0.0;
    double time_after_ = 0.0;
    std::uint32_t beats_per_bar_ = 4;
};

} // namespace pun::engine
