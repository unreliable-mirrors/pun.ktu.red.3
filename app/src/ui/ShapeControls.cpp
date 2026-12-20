// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "ShapeControls.h"

#include "TextCache.h"
#include "Theme.h"
#include "UiClock.h"

#include <pun/ui/sound_in.hpp>

#include <algorithm>
#include <cmath>

namespace pun::app {

namespace {

using ui::CtlKind;
using ui::ShapeCtl;

juce::String str(const std::string& s)
{
    return juce::String(juce::CharPointer_UTF8(s.data()), s.size());
}

juce::String str(std::string_view s)
{
    return juce::String(juce::CharPointer_UTF8(s.data()), s.size());
}

juce::Rectangle<int> to_juce(const ui::Rect& r)
{
    return {r.x, r.y, r.w, r.h};
}

std::size_t idx(ShapeCtl c) noexcept
{
    return static_cast<std::size_t>(c);
}

juce::StringArray choices_of(ShapeCtl c)
{
    juce::StringArray out;
    for (const auto& s : ui::shape_ctl_choices(c)) {
        out.add(str(s));
    }
    return out;
}

// Taps and ON squares are 44 px under their label line (the parent draws
// the label); the knobs and choices draw their own.
bool parent_labels(CtlKind k) noexcept
{
    return k == CtlKind::tap || k == CtlKind::on;
}

} // namespace

void ShapeControls::learn_box(juce::Graphics& g, juce::Rectangle<int> r, const juce::String& tag, bool target)
{
    if (target) {
        g.setColour(theme::lavender);
        g.drawRect(r, 3);
    }
    const juce::String label = tag.isNotEmpty() ? tag : juce::String("+ LEARN");
    const int w = std::min(r.getWidth() - 4, 7 * label.length() + 6);
    const juce::Rectangle<int> box(r.getRight() - w - 2, r.getBottom() - 15, w, 13);
    g.setFont(theme::font(10.0f));
    g.setColour(theme::lavender);
    if (tag.isNotEmpty()) {
        g.fillRect(box);
    } else {
        g.setColour(theme::background);
        g.fillRect(box);
        g.setColour(theme::lavender);
        g.drawRect(box, 1);
    }
    text_cache::draw(g, label, box, juce::Justification::centred, false,
                     tag.isNotEmpty() ? theme::background : theme::lavender);
}

ShapeControls::ShapeControls(ui::ViewModel& model) : model_(model)
{
    setWantsKeyboardFocus(false);
    setMouseClickGrabsKeyboardFocus(false);
    // Issue #444 (ADR 0466): over the whole SHAPE block, see-through: the
    // waves under it take the mouse wherever no control is (hitTest).
    setOpaque(false);
    for (std::size_t i = 0; i < ui::shape_ctl_count; ++i) {
        const auto c = static_cast<ShapeCtl>(i);
        const auto& spec = ui::shape_ctl_spec(c);
        std::unique_ptr<Control> control;
        switch (spec.kind) {
        case CtlKind::choice: {
            auto choice = std::make_unique<ChoiceTile>(str(spec.label), choices_of(c));
            choice->on_change = [this, c](int index) { choice_changed(c, index); };
            if (c == ShapeCtl::speech_words || c == ShapeCtl::direction) {
                // Issue #423 (ADR 0434): targets on a SPEECH sound; modulated,
                // the tile writes the choice the next note takes, in lavender.
                choice->set_mod_action(ui::shape_action_name(c));
            }
            control = std::move(choice);
            break;
        }
        case CtlKind::tile: {
            auto tile = std::make_unique<TileKnob>(str(spec.label), ui::shape_ctl_value_spec(c), 0.0f);
            tile->on_change = [this, c](float v) { value_changed(c, v); };
            tile->set_knob_action(ui::shape_action_name(c)); // issue #131
            if (c == ShapeCtl::time_value) {
                // Issue #292 (ADR 0335): BARS "1/4 BAR", "2 BARS"; the
                // other modes their numbers.
                tile->set_format([this, c](float v) {
                    const auto t = ui::shape_ctl_value_text(c, v, time_mode_);
                    return t ? str(*t) : str(ui::format_value(ui::shape_ctl_value_spec(c, time_mode_), v));
                });
            } else if (ui::shape_ctl_value_text(c, 0.0f)) {
                // Issue #171: FM RATIO "×3.5", AMOUNT 0 "OFF".
                tile->set_format([c](float v) {
                    const auto t = ui::shape_ctl_value_text(c, v);
                    return t ? str(*t) : str(ui::format_value(ui::shape_ctl_value_spec(c), v));
                });
            }
            control = std::move(tile);
            break;
        }
        case CtlKind::slider: {
            // Issue #444 (ADR 0466): A/B upright in its column, a line from A (top) to B.
            const bool upright = c == ShapeCtl::balance;
            auto slider = std::make_unique<SliderKnob>(str(spec.label), ui::shape_ctl_value_spec(c), 0.0f,
                                                       upright ? SliderKnob::Orientation::vertical
                                                               : SliderKnob::Orientation::horizontal);
            if (upright) {
                slider->set_line("A", "B");
            }
            slider->on_change = [this, c](float v) { value_changed(c, v); };
            slider->set_knob_action(ui::shape_action_name(c)); // issue #131
            control = std::move(slider);
            break;
        }
        case CtlKind::on: {
            auto on = std::make_unique<OnSquare>(false);
            on->on_change = [this, c](bool v) { on_changed(c, v); };
            control = std::move(on);
            break;
        }
        case CtlKind::tap: {
            if (c == ShapeCtl::remove_b) {
                // Issue #436 (ADR 0458): the two-step delete with its word,
                // framed whole (wide at rest; armed, cancel and confirm).
                auto bin = std::make_unique<DeleteButton>();
                bin->set_word("REMOVE B");
                bin->setWantsKeyboardFocus(false);
                bin->setMouseClickGrabsKeyboardFocus(false);
                bin->on_delete = [this] { remove_b(); };
                control = std::move(bin);
                break;
            }
            auto tap = std::make_unique<TapButton>("");
            tap->on_tap = [this, c] { tapped(c); };
            control = std::move(tap);
            break;
        }
        case CtlKind::display: break; // painted here
        }
        if (control != nullptr) {
            control->set_colour(theme::green);
            addChildComponent(*control);
            controls_[i] = std::move(control);
        }
    }
    page_.set_colour(theme::green);
    page_.on_tap = [this] { set_page(layout_.page + 1 >= layout_.pages ? 0 : layout_.page + 1); };
    addChildComponent(page_);
    // Issue #444 (ADR 0466): 1280's three pages, a tile each.
    for (std::size_t i = 0; i < page_tiles_.size(); ++i) {
        auto& t = page_tiles_[i];
        t.set_colour(theme::green);
        t.set_text(i == 0 ? juce::String(juce::CharPointer_UTF8("A\xc2\xb7" "B")) : i == 1 ? "SOURCE" : "TRACK");
        t.on_tap = [this, i] { set_page(static_cast<int>(i)); };
        addChildComponent(t);
    }
    // Issue #174: the tempo strip's buttons, over TEMPO's row while open.
    for (auto* b : {&tempo_halve_, &tempo_double_, &tempo_set_, &tempo_cancel_}) {
        b->set_colour(theme::green);
        addChildComponent(*b);
    }
    tempo_halve_.on_tap = [this] {
        if (tempo_) {
            tempo_ = tempo_->halved();
            refresh_tempo();
        }
    };
    tempo_double_.on_tap = [this] {
        if (tempo_) {
            tempo_ = tempo_->doubled();
            refresh_tempo();
        }
    };
    tempo_set_.on_tap = [this] {
        if (tempo_) {
            set_tempo_from_loop(*tempo_);
        }
    };
    tempo_cancel_.on_tap = [this] { close_tempo(); };
    // Issue #353: OSC A / OSC B's strip.
    for (auto* b : {&osc_strip_osc_, &osc_strip_speech_, &osc_strip_cancel_}) {
        b->set_colour(theme::green);
        addChildComponent(*b);
    }
    osc_strip_osc_.on_tap = [this] {
        if (const auto slot = osc_strip_for_) {
            close_osc_strip();
            make_osc(*slot);
        }
    };
    osc_strip_speech_.on_tap = [this] {
        if (const auto slot = osc_strip_for_) {
            close_osc_strip();
            if (on_speech && has_zone_) {
                on_speech(*slot);
            }
        }
    };
    osc_strip_cancel_.on_tap = [this] { close_osc_strip(); };
}

ShapeControls::~ShapeControls() = default;

Control* ShapeControls::control(ShapeCtl ctl) const noexcept
{
    return idx(ctl) < controls_.size() ? controls_[idx(ctl)].get() : nullptr;
}

void ShapeControls::set_mapping(const engine::Mapping* mapping)
{
    mapping_ = mapping;
    learn_key_.clear();
    repaint();
}

void ShapeControls::set_target(engine::SoundSlot target)
{
    if (target != target_) {
        target_ = target;
        sync_sound_view();
        apply(false);
    }
}

void ShapeControls::sync_sound_view()
{
    const auto view = ui::shape_sound_view(zone_, target_, slice_settings_.mode, warp_edit_);
    if (!view.warp) {
        warp_edit_ = false; // issue #191: out of BARS with KEEP PITCH the WARP view closes
    }
    if (!(view == sound_view_)) {
        sound_view_ = view;
        resized(); // the oscillator's controls in the sample's places, or back
    }
}

void ShapeControls::set_env_view(ui::EnvView env)
{
    if (env == env_view_) {
        return;
    }
    env_view_ = env;
    resized(); // the other view's tiles in the same places
    states_ = ui::shape_ctl_states(zone_, model_.shape().keys, context());
    apply(true);
    if (on_env_view) {
        on_env_view(env);
    }
}

void ShapeControls::set_page(int page)
{
    page_wanted_ = page;
    resized();
}

void ShapeControls::show_page(ui::ShapePage kind)
{
    const auto& kinds = layout_.page_kinds;
    const auto it = std::find(kinds.begin(), kinds.end(), kind);
    if (layout_.pages > 1 && it != kinds.end()) {
        set_page(static_cast<int>(it - kinds.begin()));
    }
}

void ShapeControls::resized()
{
    layout_ = ui::layout_shape_controls({0, 0, getWidth(), getHeight()}, page_wanted_, env_view_, sound_view_);
    for (std::size_t i = 0; i < controls_.size(); ++i) {
        auto* c = controls_[i].get();
        if (c == nullptr) {
            continue;
        }
        const auto ctl = static_cast<ShapeCtl>(i);
        const auto kind = ui::shape_ctl_spec(ctl).kind;
        auto r = to_juce(layout_.rects[i]);
        // Issue #467 (ADR 0491): a lane's band has no label line; the
        // controls there carry their caption inside the key.
        const bool band = layout_.in_band[i];
        if (parent_labels(kind) && !band) {
            r = r.withTrimmedTop(ui::shape_ctl::label_h);
        }
        c->set_caption(band ? str(ui::shape_band_caption(ctl)) : juce::String());
        if (kind == CtlKind::tap && ctl != ShapeCtl::remove_b && !ui::shape_band_caption(ctl).empty()) {
            const bool keep = ui::shape_band_caption(ctl) == "KEEP";
            static_cast<TapButton*>(c)->set_text_height(band && keep ? 18.0f : 15.0f);
        }
        c->setBounds(r);
    }
    // Issue #174: the open tempo strip covers the rest of TEMPO's row.
    tempo_layout_ = ui::layout_tempo_strip(layout_, {0, 0, getWidth(), getHeight()});
    const bool strip = tempo_ && !tempo_layout_.empty();
    // Issue #353: OSC A's or OSC B's covers the tiles beside it (another page: closed).
    osc_strip_layout_ = osc_strip_for_ ? ui::layout_osc_strip(layout_, {0, 0, getWidth(), getHeight()}, *osc_strip_for_)
                                       : ui::OscStripLayout{};
    if (osc_strip_layout_.empty()) {
        osc_strip_for_.reset();
    }
    const std::array<std::pair<TapButton*, ui::Rect>, 3> osc_buttons{{{&osc_strip_osc_, osc_strip_layout_.osc},
                                                                      {&osc_strip_speech_, osc_strip_layout_.speech},
                                                                      {&osc_strip_cancel_, osc_strip_layout_.cancel}}};
    for (const auto& [b, r] : osc_buttons) {
        b->setBounds(to_juce(r));
        b->setVisible(osc_strip_open());
    }
    for (std::size_t i = 0; i < controls_.size(); ++i) {
        if (auto* c = controls_[i].get()) {
            c->setVisible(layout_.shown[i] && !covered(i));
        }
    }
    const std::array<std::pair<TapButton*, ui::Rect>, 4> buttons{{{&tempo_halve_, tempo_layout_.halve},
                                                                  {&tempo_double_, tempo_layout_.dbl},
                                                                  {&tempo_set_, tempo_layout_.set},
                                                                  {&tempo_cancel_, tempo_layout_.cancel}}};
    for (const auto& [b, r] : buttons) {
        b->setBounds(to_juce(r));
        b->setVisible(strip);
    }
    page_.setBounds(to_juce(layout_.page_button).withTrimmedTop(ui::shape_ctl::label_h));
    page_.set_text(juce::String(layout_.page + 1) + "/" + juce::String(layout_.pages) + " >");
    page_.setVisible(!layout_.page_button.empty());
    for (std::size_t i = 0; i < page_tiles_.size(); ++i) {
        page_tiles_[i].setBounds(to_juce(layout_.page_tiles[i]).withTrimmedTop(ui::shape_ctl::label_h));
        page_tiles_[i].set_selected(static_cast<int>(i) == layout_.page);
        page_tiles_[i].setVisible(!layout_.page_tiles[i].empty());
    }
    repaint();
    if (on_layout) {
        on_layout();
    }
}

bool ShapeControls::hitTest(int x, int y)
{
    const juce::Point<int> p{x, y};
    for (auto* child : getChildren()) {
        if (child->isVisible() && child->getBounds().contains(p)) {
            return true;
        }
    }
    if (learning()) {
        for (std::size_t i = 0; i < ui::shape_ctl_count; ++i) {
            if (layout_.shown[i] && to_juce(layout_.rects[i]).contains(p)) {
                return true;
            }
        }
    }
    return false;
}

bool ShapeControls::covered(std::size_t i) const noexcept
{
    return i < layout_.rects.size() && ((tempo_ && ui::tempo_strip_covers(tempo_layout_, layout_.rects[i])) ||
                                        ui::osc_strip_covers(osc_strip_layout_, layout_.rects[i]));
}

// ---------------------------------------------------------------------------
// An oscillator or SPEECH (issue #353)

void ShapeControls::open_osc_strip(engine::SoundSlot slot)
{
    close_tempo();
    osc_strip_for_ = slot;
    osc_strip_osc_.set_selected(engine::sound_of(zone_, slot).osc.on());
    osc_strip_speech_.set_selected(engine::speech_of(zone_, slot) != nullptr);
    resized();
}

void ShapeControls::close_osc_strip()
{
    if (osc_strip_for_) {
        osc_strip_for_.reset();
        resized();
    }
}

void ShapeControls::make_osc(engine::SoundSlot slot)
{
    if (!has_zone_) {
        return;
    }
    const auto z = ui::with_osc(zone_, slot);
    if (slot == engine::SoundSlot::b) {
        target_ = engine::SoundSlot::b; // the controls show the new B
    }
    edit(z, {ui::sound_undo_label("OSC", track_, slot), 0});
}

// ---------------------------------------------------------------------------
// REMOVE B (issue #436, ADR 0458)

DeleteButton* ShapeControls::remove_b_button() const noexcept
{
    return static_cast<DeleteButton*>(controls_[idx(ShapeCtl::remove_b)].get());
}

void ShapeControls::remove_b()
{
    if (!has_zone_ || !states_[idx(ShapeCtl::remove_b)].reason.empty()) {
        return; // no B (any more)
    }
    if (osc_strip_for_ == engine::SoundSlot::b) {
        close_osc_strip();
    }
    target_ = engine::SoundSlot::a; // the controls edit A
    if (on_remove_b) {
        on_remove_b();
    }
    edit(ui::without_b(zone_), {ui::track_undo_label("REMOVE B", track_), 0});
}

void ShapeControls::publish_rate()
{
    if (const auto r = rate_.flush()) {
        (void)model_.edit_speech(r->track, r->slot,
                                 [&](engine::SpeechSettings& s) { s.words_per_minute = r->words_per_minute; });
    }
}

// ---------------------------------------------------------------------------
// TEMPO FROM LOOP (issue #174, ADR 0200)

std::optional<ui::TempoFromLoop> ShapeControls::tempo_guess() const
{
    if (!has_zone_) {
        return std::nullopt;
    }
    return ui::tempo_from_loop(zone_, target_, model_.state().transport.beats_per_bar);
}

void ShapeControls::open_tempo()
{
    close_osc_strip();
    const bool was = tempo_open();
    tempo_ = tempo_guess();
    if (tempo_open() != was) {
        resized();
    }
    refresh_tempo();
}

void ShapeControls::close_tempo()
{
    if (tempo_) {
        tempo_.reset();
        resized();
    }
}

void ShapeControls::refresh_tempo()
{
    if (!tempo_) {
        return;
    }
    tempo_halve_.set_unavailable(tempo_->can_halve() ? "" : "1 BEAT");
    tempo_double_.set_unavailable(tempo_->can_double() ? "" : "64 BARS");
    tempo_set_.set_unavailable(tempo_->settable() ? "" : "20-300");
    repaint(to_juce(tempo_layout_.strip).withWidth(tempo_layout_.text.right() - tempo_layout_.strip.x));
}

void ShapeControls::set_tempo_from_loop(const ui::TempoFromLoop& t)
{
    // Exactly, through the normal tempo path; the sound stays as it is.
    if (t.settable()) {
        (void)model_.set_tempo(t.bpm());
        close_tempo();
    }
}

ui::ShapeCtlContext ShapeControls::context() const
{
    ui::ShapeCtlContext c;
    c.target = target_;
    c.tempo_bpm = model_.state().transport.tempo_bpm;
    c.beats_per_bar = model_.state().transport.beats_per_bar;
    c.fine = juce::ModifierKeys::currentModifiers.isShiftDown();
    c.env = env_view_;
    c.vari = model_.track_vari(track_); // issue #297
    // Issue #98, #102: the track's REC / KEEP, for REC / KEEP into A and B.
    const auto& s = model_.state();
    if (track_ < ui::max_tracks) {
        const auto& t = s.tracks[track_];
        c.recording = t.take_recording;
        c.rec_into = t.take_rec_into == 1 ? engine::SoundSlot::b : engine::SoundSlot::a;
        c.rec_seconds = ui::take_rec_elapsed(s, track_);
        c.keep_armed_bars = t.take_armed ? t.take_bars : 0;
        c.keep_into = t.take_keep_into == 1 ? engine::SoundSlot::b : engine::SoundSlot::a;
    }
    for (std::size_t i = 0; i < c.keep_fits.size(); ++i) {
        c.keep_fits[i] = s.take_length.fits[i];
    }
    // Issue #185: SLICE's settings, a detection running, an edit to undo.
    c.slice = slice_settings_;
    c.slice_busy = slice_detector_.busy();
    // Issue #189: STRETCHING... of the sound shown (the selected track's).
    const auto& shape = model_.shape();
    if (shape.track == track_) {
        const auto& st = shape.stretch[sound_view_.target == engine::SoundSlot::b ? 1 : 0];
        c.stretching = st.stretching;
        c.stretch_progress = static_cast<double>(st.percent) / 100.0;
    }
    // Issue #191: WARP.
    c.warp_edit = sound_view_.warp_edit;
    c.warp_busy = warp_detector_.busy();
    c.warp_sens = warp_sens_;
    // Issue #353: RATE while it is turned.
    if (const auto& r = rate_.value(); r && r->track == track_ && r->slot == sound_view_.target) {
        c.speech_rate = r->words_per_minute;
    }
    return c;
}

// ---------------------------------------------------------------------------
// WARP (issue #191, ADR 0209, 0218)

void ShapeControls::set_warp_edit(bool on)
{
    warp_edit_ = on;
    sync_sound_view(); // the strip opens or closes
    states_ = ui::shape_ctl_states(zone_, model_.shape().keys, context());
    apply(false);
}

void ShapeControls::run_auto_warp()
{
    if (!has_zone_ || warp_detector_.busy() || track_ >= ui::max_tracks) {
        return;
    }
    if (auto job = ui::warp_job_for(zone_, track_, sound_view_.target, warp_sens_)) {
        (void)warp_detector_.start(std::move(*job));
    }
    states_ = ui::shape_ctl_states(zone_, model_.shape().keys, context());
    apply(false);
}

void ShapeControls::poll_warp()
{
    auto result = warp_detector_.poll();
    if (!result) {
        return;
    }
    last_warp_ms_ = result->ms;
    // The sound still the one warped (the same track, source, S..E and
    // bars): its markers replaced.
    const auto slot = result->job.slot;
    if (has_zone_ && result->job.track == track_ && ui::warp_result_fits(*result, zone_)) {
        if (post_message) {
            post_message(juce::String::fromUTF8(ui::auto_warp_text(result->result).c_str()), ui::MessageKind::info);
        }
        const auto before = ui::warp_of(zone_, slot);
        if (before != result->result.markers) {
            edit(ui::with_warp_markers(zone_, slot, result->result.markers),
                 {ui::sound_undo_label("AUTO WARP", track_, slot), 0}); // issue #455: a step when it lands
            return;
        }
    }
    states_ = ui::shape_ctl_states(zone_, model_.shape().keys, context());
    apply(false);
}

void ShapeControls::clear_warp()
{
    const auto t = sound_view_.target;
    if (!has_zone_ || track_ >= ui::max_tracks || !ui::sound_warpable(zone_, t)) {
        return;
    }
    const auto before = ui::warp_of(zone_, t);
    if (!before.empty()) {
        edit(ui::with_warp_markers(zone_, t, {}), {ui::sound_undo_label("WARP CLEAR", track_, t), 0});
    }
}

// ---------------------------------------------------------------------------
// SLICES (issue #185, ADR 0209)

void ShapeControls::set_slice_settings(const engine::SliceSettings& settings)
{
    slice_settings_ = settings;
    slice_settings_.sensitivity = std::clamp(settings.sensitivity, 0.0, 1.0);
    sync_sound_view(); // SENS, PARTS or GRID in Fine's place
    states_ = ui::shape_ctl_states(zone_, model_.shape().keys, context());
    apply(false);
}

void ShapeControls::run_slice()
{
    if (!has_zone_ || slice_detector_.busy() || track_ >= ui::max_tracks) {
        return;
    }
    const auto t = sound_view_.target;
    if (auto job = ui::slice_job_for(zone_, track_, t, slice_settings_, model_.state().transport.tempo_bpm)) {
        (void)slice_detector_.start(std::move(*job));
    }
    states_ = ui::shape_ctl_states(zone_, model_.shape().keys, context());
    apply(false);
}

void ShapeControls::poll_slice()
{
    auto result = slice_detector_.poll();
    if (!result) {
        return;
    }
    last_slice_ms_ = result->ms;
    // The sound still the one sliced (the same track, wave and S..E): its
    // markers replaced: a step of the set's UNDO when it lands (issue #455).
    const auto slot = result->job.slot;
    if (has_zone_ && result->job.track == track_ && ui::slice_result_fits(*result, zone_) &&
        ui::sound_slicing(zone_, slot) && !result->markers.empty()) {
        const auto before = ui::slices_of(zone_, slot).markers();
        if (!std::ranges::equal(before, result->markers)) {
            edit(ui::with_markers(zone_, slot, result->markers), {ui::sound_undo_label("SLICE", track_, slot), 0});
            return;
        }
    }
    states_ = ui::shape_ctl_states(zone_, model_.shape().keys, context());
    apply(false);
}

engine::ClipId ShapeControls::slice_to_clip()
{
    // The sound shown, of the selected track (the CLIP BAR's), at the song's
    // tempo; not while SLICE runs.
    if (!has_zone_ || slice_detector_.busy() || track_ != model_.state().selected) {
        return engine::no_clip;
    }
    const std::uint32_t meter = model_.state().transport.set_beats_per_bar; // whole bars of the set's meter (ADR 0323)
    auto contents = ui::slice_clip(zone_, sound_view_.target, model_.state().transport.tempo_bpm, meter);
    if (!contents) {
        return engine::no_clip;
    }
    const auto text = ui::slice_to_clip_text(*contents, meter);
    // Issue #455, #459: one step of the set's UNDO, the clip and its notes.
    const engine::ClipId id = model_.add_clip_as_edit(std::move(*contents), ui::track_undo_label("SLICE TO CLIP", track_));
    if (post_message) {
        if (id != engine::no_clip) {
            post_message(juce::String::fromUTF8(text.c_str()), ui::MessageKind::info);
        } else {
            post_message("SLICE TO CLIP: NO CLIP MADE", ui::MessageKind::failure);
        }
    }
    states_ = ui::shape_ctl_states(zone_, model_.shape().keys, context());
    apply(false);
    return id;
}

// ---------------------------------------------------------------------------
// State in

void ShapeControls::update(const engine::SamplerZone& zone, bool has_zone, std::size_t track,
                           const std::vector<ui::Playhead>& heads)
{
    const bool other_track = track != track_;
    if (other_track) {
        publish_rate(); // issue #353: it is the other track's
        close_osc_strip();
        remove_b_button()->reset(); // issue #436: armed for the other track's B
    }
    zone_ = zone;
    has_zone_ = has_zone;
    track_ = track;
    // Fine goes to the engine once per frame (it republishes the zone).
    if (pending_cents_) {
        (void)model_.set_root_cents(track_, target_, *pending_cents_);
        pending_cents_.reset();
    }
    if (osc_strip_next_ && has_zone_ && layout_.shown[idx(ShapeCtl::osc_into_a)]) {
        osc_strip_next_ = false;
        open_osc_strip(engine::SoundSlot::a);
    }
    if (rate_.pending()) { // issue #353
        if (const auto r = rate_.take(ui_clock::now_ms())) {
            rate_.set(*r, 0.0);
            publish_rate();
        }
    }
    const bool b = engine::has_sound(zone, engine::SoundSlot::b); // issue #169: an oscillator B too
    // Issue #447: on B with no B the toggle stays on B (its empty lane and
    // row; making a B from there switches nothing). B going, or another
    // track without one, sends it back to A.
    if (!b && target_ == engine::SoundSlot::b && (had_b_ || other_track || !has_zone_)) {
        target_ = engine::SoundSlot::a; // B went: the controls edit A
    }
    had_b_ = b;
    if (edit_b_next_ && has_zone_) {
        edit_b_next_ = false;
        target_ = engine::SoundSlot::b;
    }
    const auto edited = b ? target_ : engine::SoundSlot::a;
    auto tape = ui::tape_left(heads, engine::tape_of(zone, edited), edited); // issue #443: the edited sound's
    if (tape != tape_left_) {
        tape_left_ = std::move(tape);
        repaint(to_juce(layout_.rects[idx(ShapeCtl::tape_left)]));
    }
    sync_sound_view();
    states_ = ui::shape_ctl_states(zone, model_.shape().keys, context(), heads);
    apply(false);
    // Issue #436: REMOVE B armed only while there is a B; the demo's armed.
    if (auto* bin = remove_b_button(); !sound_view_.b && bin->state() != ui::TwoStepDelete::State::bin) {
        bin->reset();
    } else if (remove_b_next_ && has_zone_ && sound_view_.b && bin->isShowing()) {
        remove_b_next_ = false;
        bin->arm();
    }
    // Issue #174: the strip follows the region (a moved marker, the time,
    // the metre), keeping its count; it closes when there is none.
    if (tempo_wanted_ && has_zone_ && !tempo_) {
        open_tempo();
        tempo_wanted_ = !tempo_open();
    }
    if (tempo_) {
        if (auto t = tempo_guess(); t && !sound_view_.osc && !sound_view_.bars) { // issue #189: KEEP PITCH there
            t->count = tempo_->count;
            if (!(*t == *tempo_)) {
                tempo_ = *t;
                refresh_tempo();
            }
        } else {
            close_tempo();
        }
    }
    const auto key = learn_key();
    if (key != learn_key_) {
        learn_key_ = key;
        apply_learn_mode();
        repaint();
    }
    // Issue #185: a detection done replaces the markers (published by SHAPE
    // at its next tick).
    if (slice_detector_.busy()) {
        poll_slice();
    }
    // Issue #191: AUTO WARP done replaces the markers; the demo's view.
    if (warp_detector_.busy()) {
        poll_warp();
    }
    if (warp_wanted_ && has_zone_ && sound_view_.warp) {
        warp_wanted_ = false;
        set_warp_edit(true);
    }
}

void ShapeControls::apply(bool force)
{
    // Issue #418: the SPEECH movement controls' double-click defaults are
    // their voice kind's.
    const auto* speech = engine::speech_of(zone_, target_);
    const auto voice_kind = speech != nullptr ? ui::speech_voice_kind(speech->settings().voice) : speech_kind_;
    const bool new_kind = voice_kind != speech_kind_ || force || !applied_;
    speech_kind_ = voice_kind;
    // The setters repaint a control only when what it shows changes.
    for (std::size_t i = 0; i < ui::shape_ctl_count; ++i) {
        const auto c = static_cast<ShapeCtl>(i);
        const auto& s = states_[i];
        auto* control = controls_[i].get();
        if (control == nullptr) {
            continue; // a display: painted here
        }
        if (c == ShapeCtl::sound) {
            // Issue #444 (ADR 0466): without a B a dim A (nothing else to
            // edit), not crossed out.
            control->set_unavailable({});
            control->set_dim(s.dim || !s.reason.empty());
        } else {
            control->set_unavailable(str(s.reason));
            control->set_dim(s.dim);
        }
        switch (ui::shape_ctl_spec(c).kind) {
        case CtlKind::choice: {
            auto* choice = static_cast<ChoiceTile*>(control);
            choice->set_index(s.index);
            choice->set_struck(str(s.struck));
            choice->set_mark(s.mark);
            break;
        }
        case CtlKind::tile:
        case CtlKind::slider: {
            auto* knob = static_cast<ValueControl*>(control);
            if (c == ShapeCtl::time_value) {
                const auto mode = engine::sound_of(zone_, target_).shape.mode;
                if (mode != time_mode_ || force || !applied_) {
                    time_mode_ = mode;
                    knob->set_spec(ui::shape_ctl_value_spec(c, mode));
                    knob->set_label(str(ui::time_label(mode)));
                }
            } else if (c == ShapeCtl::cutoff) {
                // Issue #440 (ADR 0462): HZ's range, or KEY's semitones.
                if (zone_.filter.key != cutoff_key_ || force || !applied_) {
                    cutoff_key_ = zone_.filter.key;
                    knob->set_spec(ui::shape_cutoff_value_spec(cutoff_key_));
                }
            } else if (new_kind && ui::speech_kind_ctl(c)) {
                knob->set_spec(ui::speech_ctl_value_spec(c, voice_kind));
            }
            if (!(c == ShapeCtl::root_fine && pending_cents_)) {
                knob->set_value(s.value);
            }
            if (ui::shape_ctl_spec(c).kind == CtlKind::tile) {
                static_cast<TileKnob*>(control)->set_note(str(s.text)); // issue #421: EARLY's CLIPS ONLY
            }
            break;
        }
        case CtlKind::on: static_cast<OnSquare*>(control)->set_on(s.on); break;
        case CtlKind::tap: {
            if (c == ShapeCtl::remove_b) {
                break; // a DeleteButton: its word is its own
            }
            auto* tap = static_cast<TapButton*>(control);
            tap->set_text(str(s.text));
            tap->set_selected(s.active);
            break;
        }
        case CtlKind::display: break;
        }
    }
    // The displays (time readouts, tape left) and the label lines repaint
    // on a change.
    for (std::size_t i = 0; i < ui::shape_ctl_count; ++i) {
        if (force || !applied_ || !(states_[i] == shown_[i])) {
            const auto kind = ui::shape_ctl_spec(static_cast<ShapeCtl>(i)).kind;
            if (kind == CtlKind::display || parent_labels(kind)) {
                repaint(to_juce(layout_.rects[i]).withHeight(kind == CtlKind::display ? layout_.rects[i].h
                                                                                       : ui::shape_ctl::label_h));
            }
        }
    }
    shown_ = states_;
    applied_ = true;
}

// ---------------------------------------------------------------------------
// Edits

void ShapeControls::edit(const engine::SamplerZone& zone, const ui::UndoTag& tag)
{
    zone_ = zone;
    sync_sound_view();
    states_ = ui::shape_ctl_states(zone_, model_.shape().keys, context());
    apply(false);
    if (on_edit) {
        on_edit(zone, tag);
    }
}

void ShapeControls::value_changed(ShapeCtl ctl, float value)
{
    if (!has_zone_) {
        return;
    }
    if (ctl == ShapeCtl::root_fine) {
        pending_cents_ = static_cast<double>(value);
        return;
    }
    if (ctl == ShapeCtl::vari) {
        // Issue #297: the track's, straight to the engine (the zone stays:
        // nothing is rendered, the notes playing bend).
        (void)model_.set_track_vari(track_, ui::shape_vari(value));
        states_ = ui::shape_ctl_states(zone_, model_.shape().keys, context());
        apply(false);
        return;
    }
    if (ctl == ShapeCtl::speech_rate) {
        const auto slot = sound_view_.target;
        if (rate_.pending() && rate_.value()->slot != slot) {
            publish_rate(); // the other sound's
        }
        rate_.set({track_, slot, juce::roundToInt(value)}, ui_clock::now_ms());
        states_ = ui::shape_ctl_states(zone_, model_.shape().keys, context());
        apply(false);
        return;
    }
    if (ctl == ShapeCtl::slice_sens) {
        // Issue #185: the view's, for the next SLICE.
        auto s = slice_settings_;
        s.sensitivity = static_cast<double>(value) / 100.0;
        set_slice_settings(s);
        return;
    }
    if (ctl == ShapeCtl::warp_sens) {
        // Issue #191: the view's, for the next AUTO WARP.
        warp_sens_ = std::clamp(static_cast<double>(value) / 100.0, 0.0, 1.0);
        states_ = ui::shape_ctl_states(zone_, model_.shape().keys, context());
        apply(false);
        return;
    }
    edit(ui::set_shape_value(zone_, ctl, value, context()), ui::shape_undo_tag(ctl, track_, sound_view_.target));
}

void ShapeControls::choice_changed(ShapeCtl ctl, int index)
{
    if (ctl == ShapeCtl::sound) {
        // Issue #447: a press toggles A / B always (on B with no B: B's empty lane and row).
        set_target(index == 1 ? engine::SoundSlot::b : engine::SoundSlot::a);
        states_ = ui::shape_ctl_states(zone_, model_.shape().keys, context());
        apply(true);
        return;
    }
    if (ctl == ShapeCtl::envelope) {
        // Issue #152: no zone edit. Issue #171: AMP, FILTER, FM.
        set_env_view(static_cast<ui::EnvView>(std::clamp(index, 0, static_cast<int>(ui::env_view_count) - 1)));
        return;
    }
    // Issue #185: MODE, PARTS and GRID are the view's (no zone edit).
    if (ctl == ShapeCtl::slice_mode || ctl == ShapeCtl::slice_parts || ctl == ShapeCtl::slice_grid) {
        auto s = slice_settings_;
        if (ctl == ShapeCtl::slice_mode) {
            s.mode = static_cast<engine::SliceMode>(std::clamp(index, 0, 2));
        } else if (ctl == ShapeCtl::slice_parts) {
            s.equal_parts = ui::slice_parts_choices[static_cast<std::size_t>(
                std::clamp(index, 0, static_cast<int>(ui::slice_parts_choices.size()) - 1))];
        } else {
            s.grid = ui::slice_grid_choices[static_cast<std::size_t>(
                std::clamp(index, 0, static_cast<int>(ui::slice_grid_choices.size()) - 1))];
        }
        set_slice_settings(s);
        return;
    }
    if (has_zone_) {
        // PLAY into SLICES for the first time (no markers yet): the slices
        // are detected at once with MODE as it is.
        const bool first_slices = ctl == ShapeCtl::play && index == 1 &&
                                  ui::slices_of(zone_, sound_view_.target).count == 0;
        edit(ui::set_shape_choice(zone_, ctl, index, context()), ui::shape_undo_tag(ctl, track_, sound_view_.target));
        if (first_slices && ui::sound_slicing(zone_, sound_view_.target)) {
            run_slice();
        }
    }
}

void ShapeControls::on_changed(ShapeCtl ctl, bool on)
{
    if (has_zone_) {
        edit(ui::set_shape_on(zone_, ctl, on, context()), ui::shape_undo_tag(ctl, track_, sound_view_.target));
    }
}

void ShapeControls::tapped(ShapeCtl ctl)
{
    switch (ctl) {
    case ShapeCtl::root_down: (void)model_.nudge_root(track_, target_, -1); break;
    case ShapeCtl::root_up: (void)model_.nudge_root(track_, target_, +1); break;
    case ShapeCtl::set_root: {
        // Armed, the next played key becomes the root (0021, 0025); a second
        // tap disarms.
        const bool armed = model_.shape().keys[target_ == engine::SoundSlot::b ? 1 : 0].armed;
        model_.arm_set_root(target_, !armed);
        break;
    }
    // Issue #98, #102: REC / KEEP into A or B; a crossed-out KEEP does
    // nothing (unavailable).
    case ShapeCtl::rec_into_a: (void)model_.press_take_rec(track_, engine::SoundSlot::a); break;
    case ShapeCtl::keep_into_a_1: (void)model_.press_keep(track_, 1, engine::SoundSlot::a); break;
    case ShapeCtl::keep_into_a_2: (void)model_.press_keep(track_, 2, engine::SoundSlot::a); break;
    case ShapeCtl::keep_into_a_4: (void)model_.press_keep(track_, 4, engine::SoundSlot::a); break;
    case ShapeCtl::rec_into_b: (void)model_.press_take_rec(track_, engine::SoundSlot::b); break;
    case ShapeCtl::keep_into_b_1: (void)model_.press_keep(track_, 1, engine::SoundSlot::b); break;
    case ShapeCtl::keep_into_b_2: (void)model_.press_keep(track_, 2, engine::SoundSlot::b); break;
    case ShapeCtl::keep_into_b_4: (void)model_.press_keep(track_, 4, engine::SoundSlot::b); break;
    case ShapeCtl::load_into_a:
    case ShapeCtl::load_into_b:
        if (on_load_into) {
            on_load_into(ctl == ShapeCtl::load_into_a ? engine::SoundSlot::a : engine::SoundSlot::b);
        }
        break;
    // Issue #169 (ADR 0191), #353: an oscillator or SPEECH, from the strip.
    case ShapeCtl::osc_into_a:
    case ShapeCtl::osc_into_b:
        if (has_zone_) {
            open_osc_strip(ctl == ShapeCtl::osc_into_a ? engine::SoundSlot::a : engine::SoundSlot::b);
        }
        return;
    case ShapeCtl::sounds: // issue #182: the factory sounds picker
        if (on_sounds) {
            on_sounds();
        }
        return;
    case ShapeCtl::remove_b: // issue #436: a learned press arms it; armed, confirms
        if (auto* bin = remove_b_button(); bin != nullptr && bin->isShowing()) {
            if (bin->state() == ui::TwoStepDelete::State::armed) {
                bin->confirm();
            } else {
                bin->arm();
            }
        }
        return;
    case ShapeCtl::save_sound: // issue #194: SAVE SOUND (crossed out without a sound: unavailable)
        if (on_save_sound && states_[idx(ShapeCtl::save_sound)].reason.empty()) {
            on_save_sound();
        }
        return;
    // Issue #185: SLICE and UNDO.
    case ShapeCtl::slice_run: run_slice(); return;
    case ShapeCtl::slice_to_clip: (void)slice_to_clip(); return; // issue #186
    // Issue #191: WARP's view, AUTO WARP, CLEAR and UNDO.
    case ShapeCtl::warp: set_warp_edit(!sound_view_.warp_edit); return;
    case ShapeCtl::warp_auto: run_auto_warp(); return;
    case ShapeCtl::warp_clear: clear_warp(); return;
    // Issue #189: KEEP PITCH on and off (lit: on).
    case ShapeCtl::keep_pitch:
        if (has_zone_) {
            const bool on = states_[idx(ShapeCtl::keep_pitch)].on;
            edit(ui::set_shape_on(zone_, ctl, !on, context()), ui::shape_undo_tag(ctl, track_, sound_view_.target));
            return;
        }
        break;
    // Issue #174: TEMPO opens the strip (open: closes it).
    case ShapeCtl::tempo:
        if (tempo_open()) {
            close_tempo();
        } else {
            open_tempo();
        }
        break;
    default: break;
    }
    states_ = ui::shape_ctl_states(zone_, model_.shape().keys, context());
    apply(false);
}

void ShapeControls::perform(const ui::ShapeAction& action, const engine::AppAction& app)
{
    if (action.page) {
        if (app.pressed && !app.continuous) {
            set_page(layout_.page + 1 >= layout_.pages ? 0 : layout_.page + 1);
        }
        return;
    }
    if (action.tempo_set) {
        // Issue #174: SET, the strip's tempo; closed, the guess's.
        if (app.pressed && !app.continuous && !sound_view_.osc && !sound_view_.bars) { // issue #189: not in BARS
            if (const auto t = tempo_ ? tempo_ : tempo_guess()) {
                set_tempo_from_loop(*t);
            }
        }
        return;
    }
    if (!action.ctl) {
        return;
    }
    const auto c = *action.ctl;
    const auto& spec = ui::shape_ctl_spec(c);
    auto* control = controls_[idx(c)].get();
    if (control == nullptr || control->unavailable()) {
        return;
    }
    // Issue #462: a learned control acts where SHAPE shows it for this kind
    // of sound (in any envelope view, with WARP's strip open, A's or B's own
    // OCT and cents on their sound): not an oscillator's LOOP or X-Fade, a
    // sample's OCT, SPEECH's settings on a sample.
    {
        auto view = sound_view_;
        view.warp_edit = true;
        if (c == ShapeCtl::a_oct || c == ShapeCtl::a_cents) {
            view = ui::shape_sound_view(zone_, engine::SoundSlot::a, slice_settings_.mode, true);
        } else if (c == ShapeCtl::b_oct || c == ShapeCtl::b_cents) {
            view = ui::shape_sound_view(zone_, engine::SoundSlot::b, slice_settings_.mode, true);
        }
        bool shown = false;
        for (const auto env : {ui::EnvView::amp, ui::EnvView::filter, ui::EnvView::fm, ui::EnvView::pitch}) {
            shown = shown || ui::shape_ctl_in_view(c, env, view);
        }
        if (!shown) {
            return;
        }
    }
    if (spec.kind == CtlKind::tile || spec.kind == CtlKind::slider) {
        if (!app.continuous) {
            return; // a knob follows a CC; a press does nothing
        }
        auto* knob = static_cast<ValueControl*>(control);
        const float v = c == ShapeCtl::vari ? ui::shape_vari_of_cc(app.value) // issue #297: 63 and 64 are x1
                                            : ui::from_normal(knob->spec(), app.value);
        knob->set_value(v);
        value_changed(c, v);
        return;
    }
    if (!app.pressed || app.continuous) {
        return; // the rest act on the press
    }
    switch (spec.kind) {
    case CtlKind::choice: {
        const auto* choice = static_cast<ChoiceTile*>(control);
        choice_changed(c, ui::next_choice(choice->index(), static_cast<int>(ui::shape_ctl_choices(c).size())));
        break;
    }
    case CtlKind::on: on_changed(c, !static_cast<OnSquare*>(control)->on()); break;
    case CtlKind::tap:
        if (c == ShapeCtl::osc_into_a || c == ShapeCtl::osc_into_b) {
            make_osc(c == ShapeCtl::osc_into_a ? engine::SoundSlot::a : engine::SoundSlot::b); // learned: at once
        } else {
            tapped(c);
        }
        break;
    default: break;
    }
}

std::optional<float> ShapeControls::knob_normal(ShapeCtl c) const
{
    const auto kind = ui::shape_ctl_spec(c).kind;
    const auto* control = controls_[idx(c)].get();
    if ((kind != CtlKind::tile && kind != CtlKind::slider) || control == nullptr || control->unavailable()) {
        return std::nullopt;
    }
    return static_cast<const ValueControl*>(control)->normal();
}

std::optional<int> ShapeControls::choice_index(ShapeCtl c) const
{
    const auto kind = ui::shape_ctl_spec(c).kind;
    const auto* control = controls_[idx(c)].get();
    if ((kind != CtlKind::choice && kind != CtlKind::on) || control == nullptr || control->unavailable() ||
        !has_zone_ || !ui::shape_ctl_in_view(c, env_view_, sound_view_)) {
        return std::nullopt;
    }
    const auto& s = states_[idx(c)];
    return kind == CtlKind::on ? (s.on ? 1 : 0) : s.index;
}

void ShapeControls::set_choice(ShapeCtl c, int option)
{
    if (!choice_index(c)) {
        return;
    }
    if (ui::shape_ctl_spec(c).kind == CtlKind::on) {
        on_changed(c, option != 0);
        return;
    }
    const int n = static_cast<int>(ui::shape_ctl_choices(c).size());
    choice_changed(c, std::clamp(option, 0, std::max(0, n - 1)));
}

std::vector<ui::KnobPanel> ShapeControls::knob_panels() const
{
    if (!has_zone_) {
        return {};
    }
    std::array<bool, ui::shape_ctl_count> visible{};
    for (std::size_t i = 0; i < visible.size(); ++i) {
        visible[i] = layout_.shown[i] && !covered(i);
    }
    // Asked several times a frame while a panel is focused: worked out again
    // only when the layout, the view or what is covered changed.
    auto& c = knob_panels_cache_;
    if (!c.valid || c.visible != visible || c.rects != layout_.rects || c.env != env_view_ || c.sound != sound_view_) {
        c.valid = true;
        c.visible = visible;
        c.rects = layout_.rects;
        c.env = env_view_;
        c.sound = sound_view_;
        c.panels = ui::shape_knob_panels(layout_, visible, env_view_, sound_view_);
    }
    return c.panels;
}

// ---------------------------------------------------------------------------
// MIDI learn

juce::String ShapeControls::learn_tag(const std::string& action) const
{
    if (mapping_ != nullptr) {
        if (const auto tag = ui::learned_tag(*mapping_, action)) {
            return str(*tag);
        }
    }
    return {};
}

juce::String ShapeControls::learn_key() const
{
    if (!learning()) {
        return "off";
    }
    juce::String k = "on|" + str(learn_->marked()) + "|" + juce::String::toHexString(reinterpret_cast<juce::pointer_sized_int>(mapping_));
    if (mapping_ != nullptr) {
        k << "|" << static_cast<int>(mapping_->bindings.size());
    }
    return k;
}

void ShapeControls::apply_learn_mode()
{
    // While learning, a tap picks a control: the children let the mouse through.
    const bool learn = learning();
    for (auto& c : controls_) {
        if (c != nullptr) {
            c->setInterceptsMouseClicks(!learn, !learn);
        }
    }
    page_.setInterceptsMouseClicks(!learn, !learn);
    for (auto& t : page_tiles_) {
        t.setInterceptsMouseClicks(!learn, !learn);
    }
    for (auto* b : {&tempo_halve_, &tempo_double_, &tempo_set_, &tempo_cancel_, &osc_strip_osc_, &osc_strip_speech_,
                    &osc_strip_cancel_}) {
        b->setInterceptsMouseClicks(!learn, !learn);
    }
}

void ShapeControls::mouseDown(const juce::MouseEvent& e)
{
    if (!learning()) {
        return;
    }
    const bool page_tile = std::any_of(layout_.page_tiles.begin(), layout_.page_tiles.end(),
                                       [&](const ui::Rect& r) { return to_juce(r).contains(e.getPosition()); });
    if (page_tile || (layout_.pages > 1 && to_juce(layout_.page_button).contains(e.getPosition()))) {
        learn_->select(ui::shape_page_action);
    } else if (tempo_set_.isVisible() && to_juce(tempo_layout_.set).contains(e.getPosition())) {
        learn_->select(ui::shape_tempo_set_action); // issue #174
    } else if (osc_strip_for_ && to_juce(osc_strip_layout_.speech).contains(e.getPosition())) {
        learn_->select(*osc_strip_for_ == engine::SoundSlot::b ? ui::shape_speech_into_b_action // issue #353
                                                               : ui::shape_speech_into_a_action);
    } else if (osc_strip_for_ && to_juce(osc_strip_layout_.osc).contains(e.getPosition())) {
        learn_->select(ui::shape_action_name(*osc_strip_for_ == engine::SoundSlot::b ? ShapeCtl::osc_into_b
                                                                                    : ShapeCtl::osc_into_a));
    } else {
        for (std::size_t i = 0; i < ui::shape_ctl_count; ++i) {
            const auto c = static_cast<ShapeCtl>(i);
            if (layout_.shown[i] && !covered(i) && ui::shape_ctl_spec(c).kind != CtlKind::display &&
                to_juce(layout_.rects[i]).contains(e.getPosition())) {
                learn_->select(ui::shape_action_name(c));
                break;
            }
        }
    }
    learn_key_.clear(); // the target frame moves
}

// ---------------------------------------------------------------------------
// Painting

void ShapeControls::paint(juce::Graphics& g)
{
    // Issue #444 (ADR 0466): see-through; the zones' frames and legends, the
    // ghosts (another kind's place, or nothing here for this sound: dashed,
    // the label over it, why inside) and the captions over free cells.
    for (const auto& z : layout_.zones) {
        if (z.frame.empty()) {
            continue;
        }
        const auto r = to_juce(z.frame);
        g.setColour(theme::dim(theme::green));
        g.drawRect(r, 1);
        g.setFont(theme::font(11.0f));
        const auto legend = str(z.legend);
        const int w = juce::roundToInt(juce::GlyphArrangement::getStringWidth(g.getCurrentFont(), legend)) + 10;
        const juce::Rectangle<int> box(r.getX() + 8, r.getY() - 7, w, 14);
        g.setColour(theme::background);
        g.fillRect(box);
        text_cache::draw(g, legend, box, juce::Justification::centred, false, theme::green);
    }
    const auto dashed = [&](juce::Rectangle<int> r, juce::Colour c, float dash) {
        const std::array<float, 2> d{dash, dash};
        const auto f = r.toFloat().reduced(0.5f);
        g.setColour(c);
        for (const auto& line : {juce::Line<float>(f.getTopLeft(), f.getTopRight()),
                                 juce::Line<float>(f.getTopRight(), f.getBottomRight()),
                                 juce::Line<float>(f.getBottomRight(), f.getBottomLeft()),
                                 juce::Line<float>(f.getBottomLeft(), f.getTopLeft())}) {
            g.drawDashedLine(line, d.data(), static_cast<int>(d.size()), 1.0f);
        }
    };
    for (const auto& gh : layout_.ghosts) {
        const auto r = to_juce(gh.rect);
        const auto body = gh.in_band ? r : r.withTrimmedTop(ui::shape_ctl::label_h);
        g.setFont(theme::font(14.0f));
        if (!gh.label.empty() && !gh.in_band) {
            text_cache::draw_fitted(g, str(gh.label), r.withHeight(ui::shape_ctl::label_h),
                                    juce::Justification::centredLeft, 1, 0.7f, theme::dim(theme::green));
        }
        dashed(body, theme::dim(theme::green), 4.0f);
        if (!gh.reason.empty()) {
            g.setFont(theme::font(11.0f));
            text_cache::draw_fitted(g, str(gh.reason), body.reduced(3, 2), juce::Justification::centred, 2, 0.7f,
                                    theme::dim(theme::green));
        }
    }
    for (const auto& cap : layout_.captions) {
        const auto r = to_juce(cap.rect);
        if (tempo_ && ui::tempo_strip_covers(tempo_layout_, cap.rect)) {
            continue; // the tempo strip is open there
        }
        dashed(r, theme::dim(theme::green), 2.0f);
        g.setFont(theme::font(13.0f));
        const auto lines = juce::StringArray::fromLines(str(cap.text));
        constexpr int line_h = 18;
        int y = r.getCentreY() - lines.size() * line_h / 2;
        for (const auto& line : lines) {
            text_cache::draw_fitted(g, line, r.withY(y).withHeight(line_h).reduced(6, 0), juce::Justification::centred,
                                    1, 0.7f, theme::dim(theme::green));
            y += line_h;
        }
    }
    g.setFont(theme::font(14.0f));
    // The label lines of taps and ON squares (the knobs draw their own).
    for (std::size_t i = 0; i < ui::shape_ctl_count; ++i) {
        const auto c = static_cast<ShapeCtl>(i);
        const auto& spec = ui::shape_ctl_spec(c);
        if (!layout_.shown[i] || covered(i) || !parent_labels(spec.kind) || spec.label.empty() || layout_.in_band[i]) {
            continue;
        }
        const auto r = to_juce(layout_.rects[i]);
        const auto& s = states_[i];
        const auto ink = s.dim || !s.reason.empty() ? theme::dim(theme::green) : theme::green;
        // "Root" spans - and + (and their gap).
        // "Keep A" and "Keep B" span their three lengths (issue #98, #102).
        const bool keep = c == ShapeCtl::keep_into_a_1 || c == ShapeCtl::keep_into_b_1;
        const int w = c == ShapeCtl::root_down ? 2 * r.getWidth() + ui::shape_ctl::item_gap
                      : keep                   ? 3 * r.getWidth() + 2 * ui::shape_ctl::item_gap
                                               : r.getWidth();
        text_cache::draw_fitted(g, str(spec.label), r.withHeight(ui::shape_ctl::label_h).withWidth(w),
                                juce::Justification::centredLeft, 1, 0.7f, ink);
    }
    if (!layout_.page_button.empty()) {
        text_cache::draw(g, "Page", to_juce(layout_.page_button).withHeight(ui::shape_ctl::label_h),
                         juce::Justification::centredLeft, true, theme::green);
    } else if (!layout_.page_tiles[0].empty()) {
        text_cache::draw(g, "Page", to_juce(layout_.page_tiles[0]).withHeight(ui::shape_ctl::label_h),
                         juce::Justification::centredLeft, true, theme::green);
    }
    // TIME's readouts: speed, duration, pitch change (0025, 0026); an
    // oscillator's in their place (issue #169): the wave, C3's pitch, the shift.
    for (const auto c : {ShapeCtl::time_readout, ShapeCtl::osc_readout}) {
        const auto i = idx(c);
        if (!layout_.shown[i] || covered(i)) {
            continue;
        }
        const auto r = to_juce(layout_.rects[i]).reduced(4, 0);
        const auto& s = states_[i];
        const auto lines = juce::StringArray::fromLines(str(s.text));
        const int line_h = r.getHeight() / 3;
        g.setFont(theme::font(14.0f));
        for (int k = 0; k < std::min(3, lines.size()); ++k) {
            text_cache::draw_fitted(g, lines[k], r.withY(r.getY() + k * line_h).withHeight(line_h),
                             juce::Justification::centredLeft, 1, 0.7f, // issue #297: long lines narrower, not cut
                             s.reason.empty() && k < 3 ? theme::lavender : theme::dim(theme::lavender));
        }
    }
    // Issue #191: WARP's count, "Markers" over its two lines, framed in
    // lavender like the tempo strip's text.
    if (const auto i = idx(ShapeCtl::warp_count); layout_.shown[i] && !covered(i)) {
        const auto r = to_juce(layout_.rects[i]);
        g.setFont(theme::font(14.0f));
        text_cache::draw(g, "Markers", r.withHeight(ui::shape_ctl::label_h), juce::Justification::centredLeft, true,
                         theme::green);
        const auto body = r.withTrimmedTop(ui::shape_ctl::label_h);
        g.setColour(theme::lavender);
        g.drawRect(body, 1);
        const auto lines = juce::StringArray::fromLines(str(states_[i].text));
        const auto inner = body.reduced(6, 2);
        const int line_h = inner.getHeight() / 2;
        for (int k = 0; k < std::min(2, lines.size()); ++k) {
            text_cache::draw(g, lines[k], inner.withY(inner.getY() + k * line_h).withHeight(line_h),
                             juce::Justification::centredLeft, true, k == 0 ? theme::lavender : theme::dim(theme::lavender));
        }
    }
    // Tape left per sounding note (0025): a bar each.
    if (const auto i = idx(ShapeCtl::tape_left); layout_.shown[i] && !covered(i)) {
        const auto r = to_juce(layout_.rects[i]);
        const auto& s = states_[i];
        const auto ink = s.dim ? theme::dim(theme::green) : theme::green;
        g.setFont(theme::font(14.0f));
        text_cache::draw(g, "Tape Left", r.withHeight(ui::shape_ctl::label_h), juce::Justification::centredLeft, true,
                         ink);
        auto body = r.withTrimmedTop(ui::shape_ctl::label_h);
        g.setColour(ink);
        g.drawRect(body, 1);
        body = body.reduced(3);
        if (tape_left_.empty()) {
            g.setFont(theme::font(12.0f));
            text_cache::draw(g, str(s.text), body, juce::Justification::centred, true, theme::dim(theme::green));
        } else {
            constexpr int row = 12;
            const int rows = std::max(1, body.getHeight() / row);
            g.setFont(theme::font(11.0f));
            for (int k = 0; k < std::min(rows, static_cast<int>(tape_left_.size())); ++k) {
                const auto& t = tape_left_[static_cast<std::size_t>(k)];
                auto line = body.withY(body.getY() + k * row).withHeight(row - 2);
                text_cache::draw(g, str(t.note), line.removeFromLeft(30), juce::Justification::centredLeft, false,
                                 theme::lavender);
                g.setColour(theme::dim(theme::lavender));
                g.drawRect(line, 1);
                g.setColour(theme::lavender);
                g.fillRect(line.withWidth(juce::roundToInt(static_cast<float>(line.getWidth()) * t.fraction)));
            }
        }
    }
    // Issue #353: ROBOT's carrier, its name framed as a value.
    if (const auto i = idx(ShapeCtl::speech_carrier); layout_.shown[i] && !covered(i)) {
        const auto r = to_juce(layout_.rects[i]);
        const auto& s = states_[i];
        const auto ink = s.dim ? theme::dim(theme::lavender) : theme::lavender;
        g.setFont(theme::font(14.0f));
        text_cache::draw_fitted(g, "Carrier", r.withHeight(ui::shape_ctl::label_h), juce::Justification::centredLeft, 1,
                                0.7f, s.dim ? theme::dim(theme::green) : theme::green);
        const auto body = r.withTrimmedTop(ui::shape_ctl::label_h);
        g.setColour(theme::dim(ink));
        g.drawRect(body, 1);
        g.setFont(theme::font(16.0f));
        text_cache::draw_fitted(g, str(s.text), body.reduced(4, 2), juce::Justification::centred, 1, 0.7f, ink);
    }
    // Issue #353: the strip of OSC A / OSC B.
    if (osc_strip_for_) {
        const auto strip = to_juce(osc_strip_layout_.strip);
        g.setColour(theme::background);
        g.fillRect(strip);
        if (osc_strip_layout_.label) {
            g.setFont(theme::font(14.0f));
            text_cache::draw(g, *osc_strip_for_ == engine::SoundSlot::b ? "New Sound B" : "New Sound A",
                             strip.withHeight(ui::shape_ctl::label_h), juce::Justification::centredLeft, true,
                             theme::green);
        }
    }
    // Issue #174: the tempo strip, "Tempo From Loop" (or S-E) over the
    // guess, framed in lavender like the readouts' values.
    if (tempo_ && !tempo_layout_.empty()) {
        const auto strip = to_juce(tempo_layout_.strip);
        g.setColour(theme::background);
        g.fillRect(strip);
        g.setFont(theme::font(14.0f));
        text_cache::draw(g, tempo_->loop ? "Tempo From Loop" : "Tempo From S-E",
                         strip.withHeight(ui::shape_ctl::label_h), juce::Justification::centredLeft, true,
                         theme::green);
        const auto text = to_juce(tempo_layout_.text);
        g.setColour(theme::lavender);
        g.drawRect(text, 1);
        g.setFont(theme::font(16.0f));
        text_cache::draw_fitted(g, str(tempo_->text()), text.reduced(8, 2), juce::Justification::centredLeft, 1, 0.7f,
                                tempo_->settable() ? theme::lavender : theme::dim(theme::lavender));
    }
}

void ShapeControls::paintOverChildren(juce::Graphics& g)
{
    if (!learning()) {
        return;
    }
    for (std::size_t i = 0; i < ui::shape_ctl_count; ++i) {
        const auto c = static_cast<ShapeCtl>(i);
        if (!layout_.shown[i] || covered(i) || ui::shape_ctl_spec(c).kind == CtlKind::display) {
            continue;
        }
        const auto name = ui::shape_action_name(c);
        learn_box(g, to_juce(layout_.rects[i]), learn_tag(name), learn_->marked() == name);
    }
    if (osc_strip_for_) { // issue #353
        const bool b = *osc_strip_for_ == engine::SoundSlot::b;
        const std::string osc = ui::shape_action_name(b ? ShapeCtl::osc_into_b : ShapeCtl::osc_into_a);
        const std::string speech(b ? ui::shape_speech_into_b_action : ui::shape_speech_into_a_action);
        learn_box(g, to_juce(osc_strip_layout_.osc), learn_tag(osc), learn_->marked() == osc);
        learn_box(g, to_juce(osc_strip_layout_.speech), learn_tag(speech), learn_->marked() == speech);
    }
    if (tempo_set_.isVisible()) {
        const std::string name(ui::shape_tempo_set_action);
        learn_box(g, to_juce(tempo_layout_.set), learn_tag(name), learn_->marked() == name);
    }
    if (!layout_.page_button.empty()) {
        learn_box(g, to_juce(layout_.page_button), learn_tag(std::string(ui::shape_page_action)),
                  learn_->marked() == ui::shape_page_action);
    } else if (!layout_.page_tiles[0].empty()) {
        // Issue #444: the three tiles, one press stepping through them.
        const auto r = to_juce(layout_.page_tiles[0]).getUnion(to_juce(layout_.page_tiles[2]));
        learn_box(g, r, learn_tag(std::string(ui::shape_page_action)), learn_->marked() == ui::shape_page_action);
    }
}

} // namespace pun::app
