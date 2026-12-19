// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Set-wide UNDO / REDO (issue #451, ADR 0477 and its as-built note): one
// stack per open set, on the message thread, owned by the view model.
//
// A step is a command that carries its own before and after (command +
// memento): a label ("MASTER LIMIT ON", "TEMPO 120.00"), a scope (which
// parts of the set it holds), the state of that scope before and after, a
// merge key and the bytes of audio it keeps alive. Undo puts "before" back,
// redo "after", through the engine's restores that change only what differs
// and stop nothing that plays. There are no hand-written inverses.
//
// Steps are made by transactions. A set edit opens one around everything it
// changes (Transaction, RAII; begin / end underneath): the scope's "before"
// is captured at the start, its "after" at the end, and a transaction that
// changed nothing makes no step. Transactions nest: an inner one joins the
// outer (scopes add up, the outer's label stays), so a compound action is
// one step.
//
// Merging (ADR 0477 item 4): a transaction with a merge key (merge_key())
// folds into the step on top while that step is still open and has the same
// key and scope: its "after" and label become the new ones. A step stays
// open while the pointer that made it is down (pointer_released() closes
// it), else for merge_idle_ms after its last edit (a wheel or - / + run, a
// MIDI CC sweep: closed 500 ms after the last message for that target). Any
// other transaction, undo or redo closes it. Key 0 never merges.
//
// The guard (ADR 0477 item 11): the engine names the part of every change
// (Engine::take_set_changes); the history adds the TRACKS row's and the
// spectrum overlay's. A change outside a transaction is a violation, unless
// it is in a NotAStep bracket (a move played live: MUTE / SOLO, MACRO
// values, TAP tempo) or in a part still on set_changes_not_yet_steps (the
// areas whose issues haven't moved them yet: the list shrinks with each).
// A transaction that changes a part outside its scope is a violation too.
// Violations are counted (violations(), last_violation()) and go to the
// handler: by default an assert in debug builds, nothing in release. The
// guard is off until the first opened() (the set the app starts with).
//
// Ctrl+Z while areas move (owns_undo / owns_redo): the set's stack answers
// when its last step (made, undone or redone) is newer than the last change
// to a part that keeps its own Ctrl+Z (set_changes_with_own_undo_key);
// otherwise the old route does, as before.
//
// The saved marker: mark() at a save's capture, mark_saved() when it is
// written; at_saved() is true while the stack is back at that step and no
// change outside a step (a MUTE, an area not yet moved) came since. Opening
// a set clears the stack (opened()); saving doesn't.

#include <pun/engine/clips_part.hpp>
#include <pun/engine/chain.hpp>
#include <pun/engine/scene_store.hpp>
#include <pun/engine/set_state.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pun::engine {
class Engine;
}

namespace pun::ui {

class SpectrumOverlay;
class TrackList;

// The two parts the app holds, beside the engine's set_change_* bits.
inline constexpr std::uint32_t set_change_row = 1u << 8;      // the TRACKS row: order, names, colours
inline constexpr std::uint32_t set_change_spectrum = 1u << 9; // MASTER's spectrum overlay

// The exemption list: parts whose edits aren't steps yet. Each area issue
// took its part off when its edits became transactions; the TRACKS row
// (#458) was the last, so it is empty (issue #462 retires it).
inline constexpr std::uint32_t set_changes_not_yet_steps = 0;

// Parts with a Ctrl+Z of their own: none since the CLIP BAR (#459), SCENES
// and the SONG CHAIN (#460) moved to the set's stack.
inline constexpr std::uint32_t set_changes_with_own_undo_key = 0;

// Which parts a step holds. Area issues add theirs: a flag here, its bits in
// changes(), its state in SetParts, its capture and its restore in
// set_history.cpp.
struct UndoScope {
    bool transport = false; // tempo, meter, launch quantize, + ADD LAST's length
    bool master = false;    // COMP, LIMIT, level
    bool spectrum = false;  // MASTER's spectrum overlay (app-held)
    bool modulators = false; // the bank, the assignments, SCENE values (#454)
    // Issue #455: tracks' instruments (bit t: track t's SetTrack: its sounds,
    // SHAPE, slices, warp, the root by hand, the keymap...).
    std::uint32_t tracks = 0;
    // Issue #452: channel strips, a bit per track (Level, Pan, VARI, COMP,
    // TRACK FX, MIDI FX; MUTE / SOLO are held but never put back: played
    // live, ADR 0477 item 6).
    std::uint32_t channels = 0;
    // Issue #459: the clips (every clip, the scene slots and tracks pointing
    // at them: engine::ClipsPart; a step keeps only what it changed).
    bool clips = false;
    // Issue #460: every scene (made, removed, moved, its contents) and the
    // SONG CHAIN.
    bool scenes = false;
    bool chain = false;
    // Issue #458: the TRACKS row (app-held: which tracks, their order, names
    // and colours).
    bool row = false;

    static constexpr std::size_t max_tracks = 32; // the bits of `tracks` and `channels`

    // Designated, so a new flag needs no change here (GCC's
    // -Wmissing-field-initializers leaves designated initializers alone).
    [[nodiscard]] static UndoScope of_transport() noexcept { return {.transport = true}; }
    [[nodiscard]] static UndoScope of_master() noexcept { return {.master = true}; }
    [[nodiscard]] static UndoScope of_spectrum() noexcept { return {.spectrum = true}; }
    [[nodiscard]] static UndoScope of_modulators() noexcept { return {.modulators = true}; }
    // One track's instrument (none for a track past max_tracks).
    [[nodiscard]] static UndoScope of_track(std::size_t track) noexcept
    {
        return {.tracks = track < max_tracks ? std::uint32_t{1} << track : 0u};
    }
    // A track's channel (a track out of range: nothing).
    [[nodiscard]] static UndoScope of_channel(std::size_t track) noexcept
    {
        return {.channels = track < max_tracks ? std::uint32_t{1} << track : 0u};
    }
    // A track's channel and the modulators: an effect added, removed, moved
    // or pasted (the assignments aimed at its slot; issue #452).
    [[nodiscard]] static UndoScope of_channel_fx(std::size_t track) noexcept
    {
        return {.modulators = true, .channels = track < max_tracks ? std::uint32_t{1} << track : 0u};
    }
    [[nodiscard]] static UndoScope of_clips() noexcept { return {.clips = true}; }
    // Issue #460: the scenes; the SONG CHAIN.
    [[nodiscard]] static UndoScope of_scenes() noexcept { return {.scenes = true}; }
    [[nodiscard]] static UndoScope of_chain() noexcept { return {.chain = true}; }
    // Issue #458: the TRACKS row, and the spectrum overlay with it (a track
    // taken off the row leaves the overlay in the same step).
    [[nodiscard]] static UndoScope of_row() noexcept { return {.spectrum = true, .row = true}; }
    // Issue #458: a track as a whole, as + ADD, DUPLICATE and DELETE change
    // it: the row, its instrument, every channel (a delete sets the other
    // tracks' COMP / GATE keyed from it back to SELF), the modulators (the
    // modulation aimed at it, modulators listening to it), the clips and
    // the scenes (its slots).
    [[nodiscard]] static UndoScope of_whole_track(std::size_t track) noexcept
    {
        return {.spectrum = true,
                .modulators = true,
                .tracks = track < max_tracks ? std::uint32_t{1} << track : 0u,
                .channels = ~std::uint32_t{0},
                .clips = true,
                .scenes = true,
                .row = true};
    }
    // The set_change_* bits it covers.
    [[nodiscard]] std::uint32_t changes() const noexcept;
    [[nodiscard]] bool empty() const noexcept { return changes() == 0; }
    UndoScope& operator|=(const UndoScope& other) noexcept;
    friend bool operator==(const UndoScope&, const UndoScope&) = default;
};

// The state of a scope (a part not in it: nullopt).
struct SetParts {
    std::optional<engine::SetTransport> transport;
    std::optional<engine::SetMaster> master;
    std::optional<engine::SetSpectrum> spectrum;
    // Issue #452: the channels in scope, by track (ascending).
    struct Channel {
        std::size_t track = 0;
        engine::SetChannel channel;
        friend bool operator==(const Channel&, const Channel&) = default;
    };
    std::vector<Channel> channels;
    std::optional<engine::SetModulators> modulators;
    // Issue #455: the scope's tracks' instruments, by track, in order.
    std::vector<std::pair<std::size_t, engine::SetTrack>> tracks;
    // Issue #459: the clips this step changed (engine::keep_changes).
    std::optional<engine::ClipsPart> clips;
    // Issue #460: every scene in order (pointers to its versions), the chain.
    std::optional<engine::ScenesPart> scenes;
    std::optional<engine::ChainContents> chain;
    // Issue #458: the TRACKS row, left to right (engine track, name, colour).
    std::optional<engine::SetRow> row;
    friend bool operator==(const SetParts&, const SetParts&) = default;
};

// A merge key for a target: a name, and up to three numbers (a track, a
// slot, a parameter). Never 0 (0: never merges).
[[nodiscard]] constexpr std::uint64_t merge_key(std::string_view target, std::uint64_t a = 0, std::uint64_t b = 0,
                                                std::uint64_t c = 0) noexcept
{
    std::uint64_t h = 14695981039346656037ull; // FNV-1a
    for (const char ch : target) {
        h = (h ^ std::uint64_t{static_cast<unsigned char>(ch)}) * 1099511628211ull;
    }
    for (const std::uint64_t v : {a, b, c}) {
        for (int i = 0; i < 8; ++i) {
            h = (h ^ ((v >> (8 * i)) & 0xFFu)) * 1099511628211ull;
        }
    }
    return h == 0 ? 1 : h;
}

// Issue #455: a label for a track's edit, "CUTOFF 02" (track 0 reads 01),
// and for one of its sounds, "START 02 A".
[[nodiscard]] std::string track_undo_label(std::string_view what, std::size_t track);
[[nodiscard]] std::string sound_undo_label(std::string_view what, std::size_t track, engine::SoundSlot slot);

// Issue #455: what an edit made away from its transaction names its step
// with (SHAPE publishes its edits once a frame, in a transaction then).
struct UndoTag {
    std::string label;
    std::uint64_t merge = 0;
};

struct UndoStep {
    std::uint64_t id = 0; // never reused: the saved marker names a step by it
    std::string label;
    UndoScope scope;
    SetParts before;
    SetParts after;
    std::uint64_t merge = 0;
    std::size_t bytes = 0; // audio this step keeps alive
};

class SetHistory {
public:
    static constexpr std::size_t max_steps = 200;
    static constexpr std::size_t max_bytes = std::size_t{512} << 20; // 512 MB of audio kept alive
    static constexpr double merge_idle_ms = 500.0;

    using Clock = std::function<double()>; // a monotonic clock, ms
    using PointerProbe = std::function<bool()>; // true while a pointer (mouse button, touch) is down
    struct Violation {
        std::uint32_t changes = 0; // the parts at fault (set_change_* bits)
        bool outside_scope = false; // in a transaction, outside its scope (else: outside any)
        std::string label;          // the transaction's, for outside_scope
    };
    using ViolationHandler = std::function<void(const Violation&)>;
    // What an undo or a redo did: applied; nothing to do (or in a
    // transaction); waiting (a queue was full: it is tried again each tick).
    enum class Outcome : std::uint8_t { done, nothing, waiting };
    // A place in the history, for the saved marker.
    struct Mark {
        std::uint64_t position = 0;
        std::uint64_t outside = 0;
        friend bool operator==(const Mark&, const Mark&) = default;
    };

    explicit SetHistory(engine::Engine& engine);
    SetHistory(const SetHistory&) = delete;
    SetHistory& operator=(const SetHistory&) = delete;

    // The app-held parts (either may be null). Detach (nulls) before they go.
    void attach(TrackList* row, SpectrumOverlay* overlay);
    void set_clock(Clock clock);
    void set_pointer_probe(PointerProbe probe);
    void set_violation_handler(ViolationHandler handler);
    // Called after a step is applied (undone or redone), with its scope: the
    // view model refreshes what it shows.
    void set_on_applied(std::function<void(const UndoScope&)> on_applied);

    // ---- Transactions
    class [[nodiscard]] Transaction {
    public:
        Transaction(SetHistory& history, std::string label, UndoScope scope, std::uint64_t merge = 0);
        ~Transaction();
        Transaction(const Transaction&) = delete;
        Transaction& operator=(const Transaction&) = delete;
        // Audio the step keeps alive (sounds it replaced), for the byte budget.
        void keep_alive(std::size_t bytes) noexcept;
        // The label, once the edit knows it better (the outermost's counts).
        void relabel(std::string label);

    private:
        SetHistory& history_;
        int depth_ = 0; // 1: the outermost
    };
    void begin(std::string label, UndoScope scope, std::uint64_t merge = 0);
    void end();
    [[nodiscard]] bool in_transaction() const noexcept { return depth_ > 0; }
    // Issue #459: a step made of a before and an after the caller built (a
    // ● REC pass when it lands: its clip before the pass and after it), not
    // by a transaction. Not inside a transaction (ignored there); never
    // merges; nothing changed, no step.
    void add_step(std::string label, UndoScope scope, SetParts before, SetParts after);
    // Issue #459: the part's state now (for a step built by add_step).
    [[nodiscard]] SetParts capture_now(const UndoScope& scope) const { return capture(scope); }

    // A change that is set state but not a step (ADR 0477 item 6: MUTE /
    // SOLO, MACRO values, TAP tempo; or a change that follows another, as the
    // overlay losing a track taken off the TRACKS row): allowed outside a
    // transaction. Inside one it is part of the step.
    class [[nodiscard]] NotAStep {
    public:
        explicit NotAStep(SetHistory& history);
        ~NotAStep();
        NotAStep(const NotAStep&) = delete;
        NotAStep& operator=(const NotAStep&) = delete;

    private:
        SetHistory& history_;
    };

    // ---- Gestures
    // A pointer came up: a step it held open closes.
    void pointer_released() noexcept;
    // Issue #459: the open step (if its key is `merge`) stays open until
    // another step, an undo or a redo, not only for 500 ms: a gesture the
    // caller knows goes on (a visit's typing in a clip's TEXT).
    void keep_open(std::uint64_t merge) noexcept;
    // Once a frame: closes a run idle for merge_idle_ms, tries a waiting
    // undo or redo again, and runs the guard over what changed.
    void tick();
    // Looks at what changed now (the guard, the saved marker), as tick does
    // (not inside a transaction).
    void observe();

    // ---- Undo and redo
    Outcome undo();
    Outcome redo();
    [[nodiscard]] bool can_undo() const noexcept { return !done_.empty(); }
    [[nodiscard]] bool can_redo() const noexcept { return !undone_.empty(); }
    [[nodiscard]] std::string_view undo_label() const noexcept;
    [[nodiscard]] std::string_view redo_label() const noexcept;
    [[nodiscard]] bool waiting() const noexcept { return pending_.has_value(); }
    // Ctrl+Z / Ctrl+Y while areas move: true when this stack answers, false
    // when the old route does (a part in `local_parts` changed since this
    // stack's last step, undo or redo; or it has nothing to undo / redo).
    [[nodiscard]] bool owns_undo(std::uint32_t local_parts = set_changes_with_own_undo_key);
    [[nodiscard]] bool owns_redo(std::uint32_t local_parts = set_changes_with_own_undo_key);
    // The last undo or redo applied since the last call (immediately or after
    // waiting): its label, and whether it was a redo.
    struct Landed {
        std::string label;
        bool redo = false;
    };
    [[nodiscard]] std::optional<Landed> take_landed();

    // ---- The saved marker and opening
    [[nodiscard]] Mark mark() const noexcept { return {position(), outside_}; }
    void mark_saved(Mark mark) noexcept { saved_ = mark; }
    [[nodiscard]] bool at_saved() const noexcept { return saved_ && *saved_ == mark(); }
    // A set opened (or the one the app starts with): the stack empties, the
    // guard is on. `saved`: the opened state is the saved one (false for a
    // recovered set: no state is saved).
    void opened(bool saved = true);

    // ---- What it holds
    [[nodiscard]] std::size_t size() const noexcept { return done_.size(); }
    [[nodiscard]] std::size_t redo_size() const noexcept { return undone_.size(); }
    [[nodiscard]] std::size_t bytes() const noexcept { return bytes_; }
    [[nodiscard]] const UndoStep* top() const noexcept { return done_.empty() ? nullptr : &done_.back(); }
    [[nodiscard]] bool step_open() const noexcept { return open_; }
    [[nodiscard]] bool armed() const noexcept { return armed_; }
    // Issue #459: clips an undo took back that a track still plays (or waits
    // for): removed once nothing uses them (tick).
    [[nodiscard]] std::size_t letting_go() const noexcept { return letting_go_.size(); }
    [[nodiscard]] std::size_t violations() const noexcept { return violations_; }
    [[nodiscard]] const std::optional<Violation>& last_violation() const noexcept { return last_violation_; }

private:
    [[nodiscard]] double now() const;
    [[nodiscard]] std::uint64_t position() const noexcept { return done_.empty() ? base_id_ : done_.back().id; }
    [[nodiscard]] SetParts capture(const UndoScope& scope) const;
    // Applies `to` for the parts `step` changed (the others stay as they
    // are now); false (nothing applied) when a queue was full.
    bool apply(const UndoStep& step, bool undo);
    std::uint32_t take_changes();
    // What changed since the last look, outside any transaction.
    void observe_outside();
    void violation(Violation v);
    void push(UndoStep step);
    // A step made (end, add_step): merged into the open one, pushed, or
    // nothing (it changed nothing).
    void land(UndoStep step);
    void trim();
    // Issue #459: the clips letting go: removed once unused.
    void let_go();
    void keep_clips(const SetParts& parts);
    Outcome run(bool undo);
    void drop_changes(); // what changed is the restore's own

    engine::Engine& engine_;
    TrackList* row_ = nullptr;
    SpectrumOverlay* overlay_ = nullptr;
    std::uint32_t row_serial_ = 0;
    std::uint32_t overlay_serial_ = 0;
    Clock clock_;
    PointerProbe pointer_;
    ViolationHandler on_violation_;
    std::function<void(const UndoScope&)> on_applied_;

    std::deque<UndoStep> done_;   // newest at the back
    std::deque<UndoStep> undone_; // the next redo at the back
    std::size_t bytes_ = 0;
    std::uint64_t next_id_ = 0;
    std::uint64_t base_id_ = 0; // the state below the oldest step
    std::optional<Mark> saved_;
    std::uint64_t outside_ = 0; // changes outside a step so far

    // The transaction being made.
    int depth_ = 0;
    UndoStep txn_;
    std::uint32_t txn_changes_ = 0;
    int not_a_step_ = 0;

    // The top step's merging.
    bool open_ = false;
    bool open_held_ = false;
    bool open_kept_ = false; // keep_open (issue #459)
    double open_ms_ = 0.0;

    std::optional<bool> pending_; // a waiting undo (true) or redo (false)
    struct LettingGo {
        engine::ClipId clip = engine::no_clip;
        std::uint64_t fence = 0; // the commands sent before: taken first (a launch shows)
        bool fenced = false;     // taken: look on the next tick
    };
    std::vector<LettingGo> letting_go_;
    std::optional<Landed> landed_;

    // Routing: one counter for this stack's moves and the parts' changes.
    std::uint64_t seq_ = 0;
    std::uint64_t own_seq_ = 0;
    std::array<std::uint64_t, 32> part_seq_{};

    bool armed_ = false;
    std::size_t violations_ = 0;
    std::optional<Violation> last_violation_;
};

} // namespace pun::ui
