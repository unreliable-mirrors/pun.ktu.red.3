// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The TRACK FX tab (issue #86; ADR 0060, 0067): the bottom row's F2, the
// selected track's channel in the track's colour.
//
// - CHAIN ON / BYPASS (a tap toggles; BYPASS dims the slots and runs a wire
//   across them) and the HEIGHT tile (64 -> 220 -> 400).
// - 8 fixed slots (issue #219, ADR 0248), two pages of 4 at 220 / 400: a
//   filled one is its head (the ON square; name, settings, the 8-segment
//   meter; a long press or right-click opens the edit strip) and its
//   controls inline (tile knobs and choice tiles; at 400 also the
//   second-level settings and a live picture). An empty slot is + ADD: the
//   add strip for that slot. PAGE (in the CHAIN column) flips 1-4 / 5-8;
//   the peek shows the other page's heads (ON works there, a tap on a name
//   or the title turns the page; a learned control moving one of them shows
//   its value there for a moment). Folded: the 8 heads in one row (from 110
//   px the ON square and a name that unfolds onto that slot's page; narrower
//   the whole head is the ON toggle).
// - The add strip (TREMOLO, DISTORTION, BITCRUSHER, FILTER, LO-FI, AUTOPAN, DELAY, REVERB, EQ, COMP,
//   CANCEL; DELAY's taps and REVERB's decay are their 400 pictures, issue #220; EQ's
//   response curve, issue #228; COMP in the dynamics grey and its transfer curve, issue #257) and the
//   edit strip (EditStrip, 0102: MOVE, DUPLICATE, REPLACE, the two-step
//   delete, DONE), each with all 8 heads under it: + ADD into any empty
//   one, or (editing) a tap on another head swaps the two.
// - The channel end: COMP (ON, the knobs, AUTO, the grey GR bar; Knee and
//   the transfer curve at 400), Level and the stereo meter, the bar's peak
//   and the CLIP latch (a tap clears it), the last 8 bars (400), a
//   full-width Pan with MUTE, SOLO and CUE stacked under it (ADR 0248; the
//   sends went, issue #221), F4 MASTER (400).
// - VIEW (issue #225, ADR 0255; CHAIN column, 220 / 400): SLOTS or SPECTRUM.
//   In SPECTRUM the selected track's spectrum (SpectrumView) takes the place
//   of the slots and the peek, all 8 heads in a row above it (their ON works;
//   a tap on a name goes back to SLOTS on its page), PRE / POST at its top
//   right (POST filled by default; at 400 the other tap dashed behind). The
//   readout under a finger or the mouse stays until touched again or the
//   view changes. The taps are wanted only while shown (and the track's POST
//   while an EQ picture shows at 400: drawn faintly behind its curve).
// - MIDI learn: every part is an app action that follows the selected track
//   (ui::TrackFxAction); while learning, a tap picks a part and the tags
//   show; knobs are value actions.
// - PICK + ARROWS (issue #230, ADR 0266): at 220 / 400 in SLOTS a tap on a
//   full slot's name picks it: lavender ◂ ▸ in its head (the ON square goes;
//   at 1280 "◂ DLY ▸"), a lavender frame round it, its tiles and picture
//   dim and take no touches. Each arrow moves it one slot (the engine's
//   neighbour MOVE), the pick follows, the page follows across 4 | 5; the
//   moved slot flashes (a 3 px lavender frame, 1.2 s) and a note with UNDO
//   MOVE shows at the slots' bottom left for 5 s. The pick ends on a tap on
//   the name, Esc, 5 s without a move, a strip, VIEW, PAGE, folding, assign
//   mode or another track. Learned: trackfx_fxN_pick, trackfx_move_left /
//   _right (the picked slot, else the last touched; at 64 and in SPECTRUM
//   too), trackfx_move_undo. Learning, a tap on a name picks it as well
//   (picking is silent), so its arrows and UNDO MOVE can be learned; the
//   pick and UNDO wait while learning.
// - COPY / PASTE (issue #231; ADR 0268, 0270, 0271): COPY and PASTE DELAY in
//   the edit strip, PASTE DELAY first in + ADD's strip, COPY and PASTE over
//   the picked slot's dimmed tiles, Ctrl+C / Ctrl+V while a slot is picked,
//   learned trackfx_copy / trackfx_paste (the picked slot, else the last
//   touched). The clipboard is the tab's (one effect with the assignments
//   pinned to its slot, kept until quit); the logic is pun/ui/fx_clipboard.hpp.
//   A paste's note and UNDO use the moves' box (the button reads UNDO; the
//   learned trackfx_move_undo takes back either).
// - COMP (issue #257; ADR 0300, 0306): its KEY tile opens the KEY list in
//   the add strip's room (SELF, the TRACKS row's tracks with their names and
//   colours, this track and those not in use dotted; CANCEL, Esc or folding
//   close it); its GR first on the head's settings line, live.
// - GATE (issue #336; ADR 0368, 0383): COMP's KEY list with DRY first, and
//   its light (OPEN filled, CLOSED a frame) and reduction over its tiles; a
//   head without them (folded, the peek) reads OPEN or CLOSED.
// - CHOP (issue #338; ADR 0369, 0387): its 16 steps over its tiles, painted
//   with a touch or a drag, the one sounding lit green; a tap on PATTERN (or on
//   steps too narrow to paint, a 1280 window) opens them big across the tab
//   with the 9 patterns over them (DONE, Esc or folding close it); a head
//   without them draws them small.
// - Rate MOD (issue #305, ADR 0348): on TREMOLO and AUTOPAN the Rate tile
//   picks the modulator (M9 over STEP, OFF or EMPTY); Shape, Phase and On
//   Scene Launch dim; at 400 TREMOLO's picture is the modulator's moving
//   trace, AUTOPAN's dot follows it.
// No part takes keyboard focus (Control, 0102). The logic is in
// pun/ui/track_fx.hpp, unit tested.

#include "Controls.h"
#include "SpectrumView.h"

#include <pun/engine/input_mapping.hpp>
#include <pun/ui/fx_clipboard.hpp>
#include <pun/ui/panel_knobs.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/track_fx.hpp>
#include <pun/ui/tracks_row.hpp>
#include <pun/ui/view_model.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace pun::app {

class TrackFxComponent;

// A painted part of the tab.
class TfxPart final : public Control {
public:
    enum class Kind {
        chain, info, height, slot, pick, cancel, add_title, comp_on, comp_head, comp_gr, meter, clip, history,
        mute_solo, // ADR 0332: one MUTE/SOLO button (OFF / MUTE / SOLO)
        page, peek, peek_title, strip_head, strip_text, // issue #219 (ADR 0248)
        cue, master, picture, comp_curve,
        view, spec_head, spec_taps, // issue #225 (ADR 0255): VIEW, the heads above the spectrum, PRE / POST
        move_note, move_undo,       // issue #230 (ADR 0266): the note after a move and UNDO (a paste's too, #231)
        paste_add, pick_copy, pick_paste, // issue #231 (ADR 0268): + ADD's PASTE, the picked slot's COPY / PASTE
        key_title, key_option,            // issue #257: a COMP's KEY list, its title and options (SELF, the tracks)
        gate,                             // issue #336: a GATE's light and reduction
        steps_title, steps_pattern,       // issue #338: over a CHOP's big steps: the title, the patterns
    };
    TfxPart(TrackFxComponent& owner, Kind kind, int index = 0);

    void paint(juce::Graphics& g) override;
    void set_look(const juce::String& look); // repaints only on a change
    [[nodiscard]] Kind kind() const noexcept { return kind_; }
    [[nodiscard]] int index() const noexcept { return index_; }

private:
    void pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release) override;

    TrackFxComponent& owner_;
    Kind kind_;
    int index_;
    juce::String look_;
    juce::Image image_; // a picture's curves, drawn once per look and size
    juce::String image_look_;
};

// A COMP's or a GATE's KEY tile (issue #257, ADR 0300): a choice tile whose tap opens
// the KEY list. It shows the KEY ("SELF", "T03") in the key track's colour,
// the track's name under it and a bar of its colour at the foot.
class KeyTile final : public Control {
public:
    KeyTile();

    // No callback; repaints only on a change.
    void set_key(const juce::String& text, const juce::String& name, juce::Colour colour, bool self);
    [[nodiscard]] const juce::String& text() const noexcept { return text_; }
    [[nodiscard]] const juce::String& name() const noexcept { return name_; }
    [[nodiscard]] juce::Colour key_colour() const noexcept { return key_colour_; }
    void paint(juce::Graphics& g) override;

    std::function<void()> on_tap;

private:
    void pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release) override;
    juce::String text_ = "SELF";
    juce::String name_;
    juce::Colour key_colour_;
    bool self_ = true;
};

// CHOP's 16 steps (issue #338, ADR 0387): one filled where the sound passes,
// the one sounding green, a mark under each beat, the steps that don't play
// faint. While a modulator moves PATTERN the pattern playing is lavender and
// the player's own a strip of the slot's colour along the top. A touch
// paints at once (on_steps) where the steps are wide enough, else it opens
// the big ones (on_open). Repaints only the steps that changed.
class ChopGrid final : public Control {
public:
    explicit ChopGrid(int rows);

    void show(const ui::ChopView& view, bool live);
    [[nodiscard]] const ui::ChopView& shown() const noexcept { return view_; }
    [[nodiscard]] const ui::ChopGridLayout& grid() const noexcept { return grid_; }

    void paint(juce::Graphics& g) override;
    void resized() override;

    std::function<void(std::uint16_t steps)> on_steps; // the player's pattern, painted
    std::function<void()> on_open;

private:
    void pointer_down(const juce::MouseEvent& e) override;
    void pointer_drag(const juce::MouseEvent& e) override;
    void pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release) override;

    int rows_;
    ui::ChopGridLayout grid_;
    ui::ChopPainter painter_;
    ui::ChopView view_;
    bool live_ = true;
};

class TrackFxComponent final : public juce::Component {
public:
    explicit TrackFxComponent(ui::ViewModel& model);
    ~TrackFxComponent() override;

    // HEIGHT (64 -> 220 -> 400) and a tap on a folded slot (back to 220):
    // the frame owns the bottom row's height.
    std::function<void()> on_height;
    std::function<void()> on_unfold;
    // F4 MASTER (400).
    std::function<void()> on_open_master;
    // Issue #257: the TRACKS row (its order, names and colours), for a
    // COMP's and GATE's KEY. Unset: the engine's first tracks as a row.
    std::function<const ui::TrackList&()> track_list;

    void set_learn(ui::LearnSession* learn) noexcept { learn_ = learn; }
    void set_mapping(const engine::Mapping* mapping);
    void set_colour(juce::Colour colour);
    void set_height(ui::BottomHeight height);
    // The track's number as the TRACKS row shows it ("T02").
    void set_track_label(const juce::String& label);

    // Once per frame, after the view model's update (while shown).
    void tick(std::uint32_t dirty, double now_ms);
    // A learned MIDI control (shown or not): a value action sets a knob, a
    // press acts.
    void perform(const ui::TrackFxAction& action, const engine::AppAction& app);
    // Issue #131: a knob's value as 0..1 now, for the free knob (none: no such knob).
    [[nodiscard]] std::optional<float> knob_normal(const ui::TrackFxAction& action) const;
    // Issue #239 (ADR 0279): a slot's ON (0 OFF, 1 ON) or an effect's choice
    // (its option), for the panel knobs; none: not a choice or a switch, or
    // the slot is empty.
    [[nodiscard]] std::optional<int> choice_index(const ui::TrackFxAction& action) const;
    // Sets it to option `option` (as a tap on that option would).
    void set_choice(const ui::TrackFxAction& action, int option);
    // Issue #236 (ADR 0275): the filled slots as panels for the knobs
    // ("trackfx_fx1" .. "trackfx_fx8", following the selected track): the
    // slot's ON (a switch), then its tiles and choices in reading order
    // (track_fx_knob_controls; issue #239). Tab coordinates; an area (the
    // slot and the 2 px round it) and the controls' rects only while the full
    // slot shows in SLOTS (the ON's not while the slot is picked: its arrows
    // are there).
    [[nodiscard]] std::vector<ui::KnobPanel> knob_panels() const;

    [[nodiscard]] const ui::TrackFxUi& tab_ui() const noexcept { return ui_; }
    [[nodiscard]] const ui::TrackFxLayout& tab_layout() const noexcept { return layout_; }
    [[nodiscard]] TfxPart& part(TfxPart::Kind kind, int index = 0) noexcept;
    [[nodiscard]] EditStrip& edit_strip() noexcept { return strip_; }
    // A slot's control by its index in track_fx_controls() (nullptr: none).
    [[nodiscard]] Control* slot_control(std::size_t slot, std::size_t ctl) const noexcept;
    [[nodiscard]] Control* end_control(ui::EndCtl ctl) const noexcept;
    [[nodiscard]] ChoiceTile& comp_auto() noexcept { return *comp_auto_; }
    // Issue #338: a slot's CHOP steps, the big ones and their layout; what they show.
    [[nodiscard]] ChopGrid& chop_grid(std::size_t slot) noexcept { return *chop_grids_[slot % ui::track_fx_slots]; }
    [[nodiscard]] ChopGrid& big_steps() noexcept { return *big_steps_; }
    [[nodiscard]] ui::ChopView chop_view(std::size_t slot) const;
    [[nodiscard]] const ui::TrackFxStepsLayout& steps_layout() const noexcept { return steps_layout_; }
    // Debug (--demo-track-fx): a strip open.
    void show_demo(const ui::TrackFxDemo& demo);
    // Issue #230: Esc ends a pick (true: it did); assign mode on ends it and
    // takes no picks.
    bool escape();
    void set_assigning(bool on);
    // The bounds the pick's and the flash's frames are drawn round (empty:
    // none shown), for tests.
    [[nodiscard]] juce::Rectangle<int> pick_frame() const noexcept { return pick_drawn_; }
    [[nodiscard]] juce::Rectangle<int> move_flash_frame() const noexcept { return flash_drawn_; }
    // Issue #231 (ADR 0268, 0270): Ctrl+C / Ctrl+V while a slot is picked
    // (true: it acted); the app's clipboard of one effect, kept until quit
    // (across tracks and sets); the last paste, which UNDO takes back.
    bool key_copy_paste(bool paste);
    [[nodiscard]] const std::optional<ui::TrackFxClip>& clipboard() const noexcept { return clipboard_; }
    [[nodiscard]] const std::optional<ui::TrackFxPaste>& last_paste() const noexcept { return last_paste_; }
    // The note box's text as shown (empty: none), for tests.
    [[nodiscard]] juce::String toast() const { return move_note_->isVisible() ? toast_text() : juce::String(); }
    // Issue #257: the KEY list as laid out (tests).
    [[nodiscard]] const ui::TrackFxKeyLayout& key_layout() const noexcept { return key_layout_; }
    // The KEYs a tap or a turn steps through for the selected track (a
    // GATE's DRY, SELF, then the row's other tracks).
    [[nodiscard]] std::vector<int> key_choices(engine::EffectType type = engine::EffectType::comp) const;

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;
    void visibilityChanged() override;

    // TfxPart's callbacks.
    void paint_part(juce::Graphics& g, const TfxPart& part) const;
    // Over a picture's cached image: AUTOPAN's dot where the sound is now (issue #215).
    void paint_picture_live(juce::Graphics& g, const TfxPart& part) const;
    // Issue #215 (tests): AUTOPAN's position in a slot as last drawn, -1..1.
    [[nodiscard]] float pan_position(std::size_t slot) const noexcept { return slot < pan_pos_.size() ? pan_pos_[slot] : 0.0f; }
    // Issue #219 (tests): what a peek head shows for a moment after a learned
    // control moved its slot (empty: nothing); the last edit's note.
    [[nodiscard]] juce::String flash(std::size_t slot) const { return slot < flash_.size() ? flash_[slot] : juce::String(); }
    [[nodiscard]] const juce::String& strip_note() const noexcept { return note_; }
    [[nodiscard]] const ui::TrackFxStripLayout& strip_layout() const noexcept { return strip_layout_; }
    // A slot as its 400 picture draws it: EQ's with the tiles' values after
    // modulation (their brackets' value, issue #228); the settings for the
    // others. Tests read it too.
    [[nodiscard]] engine::FxSlotStatus picture_slot(std::size_t slot) const;
    void part_released(const TfxPart& part, ui::PressGesture::Release release, juce::Point<int> at);
    void part_long_pressed(const TfxPart& part);
    [[nodiscard]] bool learning() const noexcept { return learn_ != nullptr && learn_->on(); }

    // Issue #225: the spectrum, its layout, the taps the tab holds (and for
    // which track); EQ's picture with the track's POST under its curve.
    [[nodiscard]] SpectrumView& spectrum_view() noexcept { return *spectrum_; }
    [[nodiscard]] const ui::TrackFxSpectrumLayout& spectrum_layout() const noexcept { return spec_layout_; }
    [[nodiscard]] ui::TrackFxSpectrumWants spectrum_held() const noexcept { return held_; }
    [[nodiscard]] std::size_t spectrum_track() const noexcept { return held_track_; }
    [[nodiscard]] bool picture_under(const TfxPart& part) const noexcept; // drawn on a transparent image
    void paint_picture_under(juce::Graphics& g, const TfxPart& part) const;

private:
    struct SlotControls {
        engine::EffectType type = engine::EffectType::none;
        std::vector<std::unique_ptr<Control>> controls;
        std::vector<ui::TfxCtlState> shown;
        ui::TrackFxSlotLayout layout;
        std::string rate; // issue #305: the Rate Mode shown, on MOD with its source ("M9 STEP")
    };
    struct Hit {
        ui::Rect rect;
        std::string action;
        int pick = -1; // issue #230: a slot's name, learning, picks it too
        std::function<void()> open = {}; // issue #338: not a target; learning, it opens or closes the big steps
    };

    // Issue #305: "M9 STEP" on Rate MOD, else the Rate Mode's number ("" without one).
    [[nodiscard]] std::string rate_key(const engine::FxSlotStatus& slot) const;
    [[nodiscard]] std::size_t track() const noexcept;
    [[nodiscard]] const ui::ViewModel::TrackFxView& view() const noexcept { return model_.track_fx(); }
    void rebuild_slot(std::size_t slot);
    void apply_layout();
    void refresh(bool force);
    void after_change();
    void edit_action(int action);
    void write(std::size_t track, std::size_t slot, const ui::TfxWrites& writes);
    void set_end_value(std::size_t track, ui::EndCtl ctl, float value);
    [[nodiscard]] juce::String look_of(const TfxPart& part) const;
    [[nodiscard]] juce::String learn_key() const;
    [[nodiscard]] juce::String learn_tag(const std::string& action) const;
    void apply_learn_mode();
    void build_hits();
    void update_pan_dots(double now_ms);
    // A head outside its full slot (the peek, the folded row, the strips).
    void paint_gate(juce::Graphics& g, juce::Rectangle<int> r, std::size_t slot) const; // issue #336
    // Issue #338: the player's steps of a slot's CHOP set; its big steps opened.
    void set_steps(std::size_t slot, std::uint16_t steps);
    void open_steps(std::size_t slot);
    void paint_head(juce::Graphics& g, juce::Rectangle<int> r, std::size_t slot, bool selected,
                    const juce::String& flash) const;
    void toggle_on(std::size_t slot);
    void swap_with(std::size_t slot);
    // Issue #230: the slot whose arrows show (picked, at 220 / 400 in SLOTS);
    // a move of the picked (else last touched) slot; UNDO MOVE; a learned
    // pick; the picked head; the note and UNDO MOVE placed; the frames.
    [[nodiscard]] std::optional<std::size_t> shown_pick() const noexcept;
    bool move_fx(int direction);
    bool undo_move();
    void learned_pick(std::size_t slot);
    void paint_pick_head(juce::Graphics& g, juce::Rectangle<int> r, std::size_t slot) const;
    [[nodiscard]] bool toast_shown() const;
    [[nodiscard]] bool undo_shown() const;
    [[nodiscard]] juce::String toast_text() const;
    void place_toast();
    void update_frames();
    [[nodiscard]] bool folded() const noexcept { return height_ == ui::BottomHeight::folded; }
    // Issue #231: COPY a slot (`strip`: from its edit strip, whose note line
    // says so; else the note box); PASTE the clipboard into a slot; UNDO (a
    // paste's, else a run of moves'); the slot hardware's COPY / PASTE act
    // on (picked, else last touched); the clipboard's type.
    bool copy_fx(std::size_t slot, bool strip);
    bool paste_fx(std::size_t slot);
    bool undo();
    bool undo_paste();
    [[nodiscard]] bool undo_available() const;
    [[nodiscard]] engine::EffectType clip_type() const noexcept
    {
        return clipboard_ ? clipboard_->settings.type : engine::EffectType::none;
    }
    // Issue #225: want the points shown, let go of the rest (and all of them
    // when hidden or gone); the spectrum's analyzers and caption.
    void update_spectrum();
    void release_spectrum();
    [[nodiscard]] bool spectrum_shown() const noexcept;
    [[nodiscard]] bool eq_picture_shown() const noexcept;
    // Issue #257: the row the KEY names, the KEY options for `track`, a
    // slot's place among them (SELF's when it isn't one), and whether a
    // slot's control is a KEY.
    [[nodiscard]] const ui::TrackList& row() const;
    [[nodiscard]] std::vector<int> key_choices_of(engine::EffectType type, std::size_t track) const;
    [[nodiscard]] int key_choice_index(const engine::FxSlotStatus& slot, std::size_t track) const;
    [[nodiscard]] static bool is_key_ctl(engine::EffectType type, std::size_t ctl) noexcept;

    ui::ViewModel& model_;
    ui::TrackFxUi ui_;
    ui::TrackFxLayout layout_;
    ui::TrackFxAddLayout add_layout_;
    ui::BottomHeight height_ = ui::BottomHeight::normal;
    ui::LearnSession* learn_ = nullptr;
    const engine::Mapping* mapping_ = nullptr;
    juce::Colour colour_;
    juce::String track_label_ = "T01";
    std::array<ui::TrackFxSlotLook, ui::track_fx_slots> looks_{};

    std::unique_ptr<TfxPart> chain_;
    std::unique_ptr<TfxPart> info_;
    std::unique_ptr<TfxPart> height_tile_;
    std::array<std::unique_ptr<TfxPart>, ui::track_fx_slots> slots_;
    std::array<std::unique_ptr<TfxPart>, ui::track_fx_slots> pictures_;
    std::array<std::unique_ptr<TfxPart>, ui::track_fx_slots> gates_; // issue #336
    std::array<SlotControls, ui::track_fx_slots> slot_controls_;
    std::unique_ptr<TfxPart> add_title_;
    std::array<std::unique_ptr<TfxPart>, ui::track_fx_addable.size()> picks_;
    std::unique_ptr<TfxPart> cancel_;
    EditStrip strip_;
    // Issue #219: PAGE, the peek, the strips' heads and lines.
    std::unique_ptr<TfxPart> page_tile_, peek_title_;
    std::array<std::unique_ptr<TfxPart>, ui::track_fx_slots> peeks_;
    std::array<std::unique_ptr<TfxPart>, ui::track_fx_slots> strip_heads_;
    std::array<std::unique_ptr<TfxPart>, 2> strip_text_; // the hint, the note
    ui::TrackFxStripLayout strip_layout_;
    std::array<juce::String, ui::track_fx_slots> flash_;
    std::array<double, ui::track_fx_slots> flash_until_{};
    juce::String note_;
    // The channel end.
    std::unique_ptr<TfxPart> comp_on_, comp_head_, comp_gr_, comp_curve_, meter_, clip_, history_, mute_solo_, cue_,
        master_;
    std::array<std::unique_ptr<ValueControl>, ui::end_ctl_count> end_;
    std::unique_ptr<SliderKnob> level_folded_; // horizontal at 64
    std::unique_ptr<ChoiceTile> comp_auto_;
    std::array<float, ui::end_ctl_count> end_shown_{};
    int auto_shown_ = -1;

    // AUTOPAN's live dots (issue #215): the position, FREE's own clock, where drawn.
    std::array<float, ui::track_fx_slots> pan_pos_{};
    std::array<double, ui::track_fx_slots> free_cycles_{};
    std::array<juce::Rectangle<int>, ui::track_fx_slots> dot_drawn_{};
    double last_tick_ms_ = -1.0;
    // Issue #305: the trace drawn in a TREMOLO's picture on Rate MOD (its revision).
    std::array<std::uint64_t, ui::track_fx_slots> trace_drawn_{};

    // Issue #225: VIEW, the spectrum, its heads and PRE / POST.
    std::unique_ptr<TfxPart> view_tile_, spec_taps_;
    std::array<std::unique_ptr<TfxPart>, ui::track_fx_slots> spec_heads_;
    std::unique_ptr<SpectrumView> spectrum_;
    ui::TrackFxSpectrumLayout spec_layout_;
    ui::TrackFxSpectrumWants held_;
    std::size_t held_track_ = 0;
    ui::TrackFxUi::View last_view_ = ui::TrackFxUi::View::slots;

    // Issue #230: the note and UNDO MOVE, the frames as drawn, the clock,
    // the track the moves are about, assign mode, the demo's held pick.
    std::unique_ptr<TfxPart> move_note_, move_undo_;
    juce::Rectangle<int> pick_drawn_, flash_drawn_;
    double now_ms_ = 0.0;
    std::size_t moves_track_ = ui::max_tracks;
    bool assigning_ = false;
    bool demo_hold_ = false;
    std::optional<std::pair<std::size_t, int>> demo_pick_; // the slot, its moves right
    std::optional<std::size_t> demo_flash_;

    // Issue #231: + ADD's PASTE, the picked slot's COPY and PASTE, the
    // clipboard, the last paste (for UNDO), the demo's paste on the first tick.
    std::unique_ptr<TfxPart> paste_add_, pick_copy_, pick_paste_;
    std::optional<ui::TrackFxClip> clipboard_;
    std::optional<ui::TrackFxPaste> last_paste_;
    std::optional<std::size_t> demo_paste_;

    // Issue #257: the KEY list (title, COMP's 17 options, GATE's 18; CANCEL is + ADD's),
    // its layout, and the row when no track_list is given.
    std::unique_ptr<TfxPart> key_title_;
    // Issue #338: the slots' CHOP steps, the big ones with their patterns, the
    // demo's made-up steps.
    std::array<std::unique_ptr<ChopGrid>, ui::track_fx_slots> chop_grids_;
    std::unique_ptr<TfxPart> steps_title_;
    std::array<std::unique_ptr<TfxPart>, ui::chop_pattern_count> steps_patterns_;
    std::unique_ptr<ChopGrid> big_steps_;
    ui::TrackFxStepsLayout steps_layout_;
    std::vector<ui::TrackFxDemo::ChopStep> demo_chops_;
    std::array<std::unique_ptr<TfxPart>, ui::fx_key_option_count> key_options_;
    ui::TrackFxKeyLayout key_layout_;
    mutable std::optional<ui::TrackList> own_row_;

    // Issue #236: each slot's knob controls, for the width, height and type
    // they were worked out for.
    struct KnobCtls {
        int width = -1;
        ui::BottomHeight height = ui::BottomHeight::normal;
        engine::EffectType type = engine::EffectType::none;
        std::vector<std::size_t> ctls;
        std::vector<ui::KnobControlKind> kinds; // by ctls (issue #239)
    };
    mutable std::array<KnobCtls, ui::track_fx_slots> knob_ctls_{};

    std::vector<Hit> hits_;
    juce::String laid_key_;
    juce::String learn_key_;
};

} // namespace pun::app
