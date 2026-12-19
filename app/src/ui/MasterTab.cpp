// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "MasterTab.h"

#include "TextCache.h"
#include "UiClock.h"
#include "Theme.h"

#include <algorithm>
#include <cmath>

namespace pun::app {

namespace {

using ui::MasterCtl;
using ui::MasterSwitch;
using Kind = MasterPart::Kind;
using Mode = ui::MasterUi::Mode;

constexpr double panic_hold_ms = 1000.0; // 0066, 0094: a 1 s hold is PANIC HOLD
constexpr int fixed_kinds = static_cast<int>(Kind::pick_title) + 1;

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

void place(juce::Component& c, const ui::Rect& r, bool visible)
{
    c.setBounds(to_juce(r));
    c.setVisible(visible && !r.empty());
}

juce::String dot_j()
{
    return juce::String(juce::CharPointer_UTF8(" \xc2\xb7 "));
}

// The learn tag at a part's bottom right, and the 3 px frame of the one
// waiting for a MIDI control (as TRACK FX's, 0052).
void learn_box(juce::Graphics& g, juce::Rectangle<int> r, const juce::String& tag, bool target)
{
    if (target) {
        g.setColour(theme::lavender);
        g.drawRect(r, 3);
    }
    const juce::String label = tag.isNotEmpty() ? tag : juce::String("+ LEARN");
    const int w = std::min(r.getWidth() - 4, 7 * label.length() + 6);
    const juce::Rectangle<int> box(r.getRight() - w - 2, r.getBottom() - 15, w, 13);
    if (tag.isEmpty()) {
        theme::unlearned_tag(g, box, label); // one cached picture (issue #150)
        return;
    }
    g.setFont(theme::font(10.0f));
    g.setColour(theme::lavender);
    g.fillRect(box);
    text_cache::draw(g, label, box, juce::Justification::centred, false, theme::background);
}

juce::Path curve_path(const std::vector<float>& ys, juce::Rectangle<float> r)
{
    juce::Path p;
    const auto n = ys.size();
    for (std::size_t i = 0; i < n; ++i) {
        const float x = r.getX() + r.getWidth() * static_cast<float>(i) / static_cast<float>(std::max<std::size_t>(1, n - 1));
        const float y = r.getBottom() - r.getHeight() * ys[i];
        if (i == 0) {
            p.startNewSubPath(x, y);
        } else {
            p.lineTo(x, y);
        }
    }
    return p;
}

void draw_picture(juce::Graphics& g, const ui::FxPicture& pic, juce::Rectangle<int> r, juce::Colour c)
{
    g.setFont(theme::font(11.0f));
    text_cache::draw(g, str(pic.caption), r.removeFromTop(14), juce::Justification::centredLeft, true, c);
    r.removeFromTop(2);
    g.setColour(theme::dim(c));
    g.drawRect(r, 1);
    const auto box = r.reduced(3).toFloat();
    if (!pic.b.empty()) {
        juce::Path dashed;
        const float dashes[] = {4.0f, 3.0f};
        juce::PathStrokeType(1.0f).createDashedStroke(dashed, curve_path(pic.b, box), dashes, 2);
        g.setColour(theme::dim(c));
        g.fillPath(dashed);
    }
    if (!pic.a.empty()) {
        g.setColour(c);
        g.strokePath(curve_path(pic.a, box), juce::PathStrokeType(2.0f));
    }
}

// A vertical segment meter, the top two red above 0 dB.
void vertical_meter(juce::Graphics& g, juce::Rectangle<int> r, float peak, juce::Colour c)
{
    const int segs = std::max(6, r.getHeight() / 9);
    const int normal = segs - 2;
    const int lit = juce::roundToInt(ui::meter_fill(peak) * static_cast<float>(normal));
    const bool over = peak > 1.0f;
    const float h = static_cast<float>(r.getHeight()) / static_cast<float>(segs);
    for (int i = 0; i < segs; ++i) {
        const auto seg = juce::Rectangle<float>(static_cast<float>(r.getX()), static_cast<float>(r.getBottom()) - (static_cast<float>(i) + 1.0f) * h,
                                                static_cast<float>(r.getWidth()), h - 2.0f);
        const bool red = i >= normal;
        const bool on = red ? over : i < lit;
        if (on) {
            g.setColour(red ? theme::alarm : c);
            g.fillRect(seg);
        } else {
            g.setColour(theme::dim(red ? theme::alarm : c).withMultipliedAlpha(0.6f));
            g.drawRect(seg, 1.0f);
        }
    }
}

// The 8-segment meter of a head (0060), the 8th red above 0 dB.
void segment_bar(juce::Graphics& g, juce::Rectangle<int> bar, const ui::SegmentMeter& m, juce::Colour ink)
{
    const int w = std::max(2, (bar.getWidth() - 7 * 2) / 8);
    for (int k = 0; k < 8; ++k) {
        const juce::Rectangle<int> seg(bar.getX() + k * (w + 2), bar.getY(), w, bar.getHeight());
        const bool lit = k < 7 ? k < m.lit : m.over;
        if (lit) {
            g.setColour(k == 7 ? theme::alarm : ink);
            g.fillRect(seg);
        } else {
            g.setColour(theme::dim(k == 7 ? theme::alarm : theme::master).withMultipliedAlpha(0.6f));
            g.drawRect(seg, 1);
        }
    }
}

// The grey GR bar: 12 segments lit from the top, never red (0066).
void gr_bar(juce::Graphics& g, juce::Rectangle<int> r, float db, bool on)
{
    const int lit = on ? ui::gr_lit(db) : 0;
    const float h = static_cast<float>(r.getHeight()) / static_cast<float>(ui::gr_segments);
    for (int i = 0; i < ui::gr_segments; ++i) {
        const auto seg = juce::Rectangle<float>(static_cast<float>(r.getX()), static_cast<float>(r.getY()) + static_cast<float>(i) * h,
                                                static_cast<float>(r.getWidth()), h - 2.0f);
        if (i < lit) {
            g.setColour(theme::master);
            g.fillRect(seg);
        } else {
            g.setColour(theme::dim(theme::master).withMultipliedAlpha(0.6f));
            g.drawRect(seg, 1.0f);
        }
    }
}

float max_peak(const std::array<float, 2>& p) noexcept
{
    return std::max(p[0], p[1]);
}

bool is_picture(Kind k) noexcept
{
    return k == Kind::comp_curve;
}

// Parts that never take the mouse (the parts and controls under them do).
bool is_passive(Kind k) noexcept
{
    switch (k) {
    case Kind::comp_gr:
    case Kind::limit_gr:
    case Kind::latency:
    case Kind::comp_curve:
    case Kind::comp_history:
    case Kind::limit_history:
    case Kind::history:
    case Kind::click_title:
    case Kind::spec_main:
    case Kind::pick_title: return true;
    default: break;
    }
    return false;
}

} // namespace

// ---------------------------------------------------------------------------
// MasterPart

MasterPart::MasterPart(MasterTabComponent& owner, Kind kind, int index) : owner_(owner), kind_(kind), index_(index)
{
    setOpaque(true);
}

void MasterPart::paint(juce::Graphics& g)
{
    if (!is_picture(kind_)) {
        owner_.paint_part(g, *this);
        return;
    }
    // Curves: drawn once into an image per look and size (as TRACK FX's, 0115).
    const float scale = g.getInternalContext().getPhysicalPixelScaleFactor();
    const int w = juce::roundToInt(static_cast<float>(getWidth()) * scale);
    const int h = juce::roundToInt(static_cast<float>(getHeight()) * scale);
    if (w <= 0 || h <= 0) {
        return;
    }
    if (image_.isNull() || image_look_ != look_ || image_.getWidth() != w || image_.getHeight() != h) {
        image_ = juce::Image(juce::Image::ARGB, w, h, true, juce::SoftwareImageType());
        juce::Graphics ig(image_);
        ig.addTransform(juce::AffineTransform::scale(scale));
        owner_.paint_part(ig, *this);
        image_look_ = look_;
    }
    g.drawImage(image_, getLocalBounds().toFloat());
}

void MasterPart::set_look(const juce::String& look)
{
    if (look != look_) {
        look_ = look;
        repaint();
    }
}

void MasterPart::pointer_down(const juce::MouseEvent&)
{
    owner_.part_down(*this);
}

void MasterPart::pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release)
{
    owner_.part_released(*this, release, e.getPosition());
}

// ---------------------------------------------------------------------------
// The tab

MasterTabComponent::MasterTabComponent(ui::ViewModel& model) : model_(model)
{
    setWantsKeyboardFocus(false);
    setMouseClickGrabsKeyboardFocus(false);
    setOpaque(true);
    for (int k = 0; k < fixed_kinds; ++k) {
        auto p = std::make_unique<MasterPart>(*this, static_cast<Kind>(k));
        p->set_colour(theme::master);
        addChildComponent(*p);
        fixed_parts_[static_cast<std::size_t>(k)] = std::move(p);
    }
    pick_cancel_ = std::make_unique<MasterPart>(*this, Kind::pick_cancel);
    addChildComponent(*pick_cancel_);
    // Issue #226: the spectrum and its chips (VIEW: SPECTRUM).
    spectrum_ = std::make_unique<SpectrumView>();
    addChildComponent(*spectrum_);
    for (std::size_t i = 0; i < ui::master::spec_chips; ++i) {
        auto p = std::make_unique<MasterPart>(*this, Kind::spec_chip, static_cast<int>(i));
        addChildComponent(*p);
        chips_.push_back(std::move(p));
    }

    for (std::size_t c = 0; c < ui::master_ctl_count; ++c) {
        const auto ctl = static_cast<MasterCtl>(c);
        const auto spec = ui::master_ctl_spec(ctl, view());
        std::unique_ptr<ValueControl> k;
        if (ctl == MasterCtl::level) {
            auto s = std::make_unique<SliderKnob>(str(ui::master_ctl_label(ctl)), spec, spec.def,
                                                  SliderKnob::Orientation::vertical);
            s->set_notch(ui::to_normal(spec, 0.0f)); // 0 dB (ADR 0372: +6 above it)
            k = std::move(s);
        } else {
            k = std::make_unique<TileKnob>(str(ui::master_ctl_label(ctl)), spec, spec.def);
        }
        k->set_colour(theme::master);
        k->set_format([this, ctl](float v) {
            const auto t = ui::master_ctl_text(ctl, view(), v);
            return t ? str(*t) : str(ui::format_value(ui::master_ctl_spec(ctl, view()), v));
        });
        k->on_change = [this, ctl](float v) {
            (void)ui::set_master_ctl(model_, ctl, v);
            after_change();
        };
        {
            ui::MasterAction a{ui::MasterAction::Kind::ctl};
            a.ctl = ctl;
            k->set_knob_action(ui::master_action_name(a)); // issue #131
        }
        addChildComponent(*k);
        knobs_[c] = std::move(k);
    }
    {
        const auto spec = ui::master_ctl_spec(MasterCtl::level, view());
        level_folded_ = std::make_unique<SliderKnob>("Master", spec, 0.0f, SliderKnob::Orientation::horizontal);
        level_folded_->set_notch(1.0f);
        level_folded_->set_colour(theme::master);
        level_folded_->set_format([this](float v) { return str(*ui::master_ctl_text(MasterCtl::level, view(), v)); });
        level_folded_->on_change = [this](float v) {
            (void)ui::set_master_ctl(model_, MasterCtl::level, v);
            after_change();
        };
        ui::MasterAction a{ui::MasterAction::Kind::ctl};
        a.ctl = MasterCtl::level;
        level_folded_->set_knob_action(ui::master_action_name(a)); // issue #131
        addChildComponent(*level_folded_);
    }
    {
        // Issue #221 (ADR 0248): CUE MIX at 64, as the level.
        const auto spec = ui::master_ctl_spec(MasterCtl::cue_mix, view());
        cue_mix_folded_ = std::make_unique<SliderKnob>("Cue Mix", spec, spec.def, SliderKnob::Orientation::horizontal);
        cue_mix_folded_->set_colour(theme::master);
        cue_mix_folded_->set_format([this](float v) { return str(*ui::master_ctl_text(MasterCtl::cue_mix, view(), v)); });
        cue_mix_folded_->on_change = [this](float v) {
            (void)ui::set_master_ctl(model_, MasterCtl::cue_mix, v);
            after_change();
        };
        ui::MasterAction a{ui::MasterAction::Kind::ctl};
        a.ctl = MasterCtl::cue_mix;
        cue_mix_folded_->set_knob_action(ui::master_action_name(a));
        addChildComponent(*cue_mix_folded_);
    }
    for (std::size_t s = 0; s < ui::master_switch_count; ++s) {
        const auto sw = static_cast<MasterSwitch>(s);
        if (ui::is_master_on_square(sw)) {
            continue;
        }
        juce::StringArray names;
        for (const auto& n : ui::master_switch_choices(sw)) {
            names.add(str(n));
        }
        auto tile = std::make_unique<ChoiceTile>(str(ui::master_switch_label(sw)), names);
        tile->set_colour(theme::master);
        tile->on_change = [this, sw](int index) {
            (void)ui::set_master_switch(model_, sw, index);
            after_change();
        };
        addChildComponent(*tile);
        choices_[s] = std::move(tile);
    }
    knob_shown_.fill(-1.0e9f);
    choice_shown_.fill(-1);
}

MasterTabComponent::~MasterTabComponent()
{
    wants_.sync(model_.spectrum(), false, overlay_); // issue #226: its taps go with it
}

MasterPart& MasterTabComponent::part(Kind kind, int index) noexcept
{
    if (kind == Kind::pick) {
        if (!picks_.empty()) {
            return *picks_[static_cast<std::size_t>(std::clamp(index, 0, static_cast<int>(picks_.size()) - 1))];
        }
        return *pick_cancel_;
    }
    if (kind == Kind::pick_cancel) {
        return *pick_cancel_;
    }
    if (kind == Kind::spec_chip) {
        return *chips_[static_cast<std::size_t>(std::clamp(index, 0, static_cast<int>(chips_.size()) - 1))];
    }
    return *fixed_parts_[static_cast<std::size_t>(kind)];
}

ValueControl& MasterTabComponent::knob(MasterCtl ctl) noexcept
{
    if (height_ == ui::BottomHeight::folded) {
        if (ctl == MasterCtl::level) {
            return *level_folded_;
        }
        if (ctl == MasterCtl::cue_mix) {
            return *cue_mix_folded_;
        }
    }
    return *knobs_[static_cast<std::size_t>(ctl)];
}

ChoiceTile* MasterTabComponent::choice(MasterSwitch sw) noexcept
{
    return choices_[static_cast<std::size_t>(sw)].get();
}

std::vector<MasterPart*> MasterTabComponent::parts() const
{
    std::vector<MasterPart*> out;
    for (const auto& p : fixed_parts_) {
        out.push_back(p.get());
    }
    for (const auto& p : picks_) {
        out.push_back(p.get());
    }
    out.push_back(pick_cancel_.get());
    for (const auto& p : chips_) {
        out.push_back(p.get());
    }
    return out;
}

juce::String MasterTabComponent::label_of(std::size_t track) const
{
    return track_label ? track_label(track) : "T" + juce::String(static_cast<int>(track) + 1).paddedLeft('0', 2);
}

juce::Colour MasterTabComponent::colour_of(std::size_t track) const
{
    return track_colour ? track_colour(track) : theme::track_colour(track);
}

void MasterTabComponent::set_mapping(const engine::Mapping* mapping)
{
    mapping_ = mapping;
    learn_key_.clear();
}

void MasterTabComponent::set_height(ui::BottomHeight height)
{
    if (height != height_) {
        height_ = height;
        laid_key_.clear();
        if (isVisible()) {
            after_change();
        }
    }
}

void MasterTabComponent::show_demo(const ui::MasterDemo& demo)
{
    if (demo.mode == Mode::pick_cue) {
        ui_.open_cue(model_.state().outputs);
    } else if (demo.mode == Mode::pick_main) {
        ui_.open_main();
    }
    if (demo.spectrum) { // issue #226: tracks 1-4 on, the readout at 1.2 kHz
        set_spectrum_view(true);
        ui::SetHistory::NotAStep not_a_step(model_.history()); // debug, not a step (issue #451)
        overlay_.set({0, 1, 2, 3});
        spectrum_->set_readout(ui::spectrum_x(1200.0));
    }
    after_change();
    sync_spectrum();
}

void MasterTabComponent::visibilityChanged()
{
    if (isVisible()) {
        after_change();
    } else {
        spectrum_->set_readout(std::nullopt); // the view changed (issue #226)
    }
    sync_spectrum(); // the taps only while the spectrum is on screen
}

void MasterTabComponent::resized()
{
    laid_key_.clear();
    if (isVisible()) {
        after_change();
    }
}

// ---------------------------------------------------------------------------
// Per frame

void MasterTabComponent::tick(std::uint32_t dirty, double now_ms)
{
    now_ms_ = now_ms;
    // PANIC: a press sent PANIC; still held after 1 s, PANIC HOLD (0066, 0094).
    if (panic_down_ms_ >= 0.0 && !panic_held_fired_ && now_ms - panic_down_ms_ >= panic_hold_ms) {
        panic_held_fired_ = true;
        (void)model_.panic(true);
    }
    // Issue #226: a track taken off the TRACKS row leaves the overlay. Since
    // issue #458 the row's steps do it themselves (SetHistory, in the same
    // step), so this finds nothing to take off.
    if (track_list && !overlay_.empty()) {
        const auto& list = track_list();
        (void)overlay_.retain([&list](std::size_t t) { return list.position_of(t).has_value(); });
    }
    sync_spectrum();
    if (isVisible()) {
        after_change();
        if ((dirty & ui::dirty_spectrum) != 0 && spectrum_->isVisible()) {
            spectrum_->changed(); // a curve or a peak line moved: its image made again here, not in the paint (#225)
        }
    }
}

// ---------------------------------------------------------------------------
// The spectrum (issue #226)

bool MasterTabComponent::spectrum_shown() const
{
    return spectrum_view_ && isVisible() && height_ != ui::BottomHeight::folded && ui_.mode() == Mode::controls &&
           getWidth() > 0;
}

void MasterTabComponent::set_spectrum_view(bool on)
{
    if (on != spectrum_view_) {
        spectrum_view_ = on;
        spectrum_->set_readout(std::nullopt); // the view changed: the readout goes
        laid_key_.clear();
        if (isVisible()) {
            after_change();
        }
        sync_spectrum();
    }
}

void MasterTabComponent::toggle_view()
{
    set_spectrum_view(!spectrum_view_);
}

std::size_t MasterTabComponent::row_count() const
{
    return track_list ? track_list().count() : 0;
}

std::size_t MasterTabComponent::chip_first() const
{
    // The chips follow the TRACKS row's scroll, 8 at a time (ADR 0255).
    const auto count = row_count();
    const auto n = ui::master::spec_chips;
    const auto offset = row_offset ? row_offset() : 0;
    return count > n ? std::min(offset, count - n) : 0;
}

std::optional<std::size_t> MasterTabComponent::chip_position(int chip) const
{
    const auto p = chip_first() + static_cast<std::size_t>(std::max(chip, 0));
    if (chip < 0 || chip >= static_cast<int>(ui::master::spec_chips) || p >= row_count()) {
        return std::nullopt;
    }
    return p;
}

void MasterTabComponent::toggle_position(std::size_t position)
{
    if (!track_list || position >= row_count()) {
        return;
    }
    const auto track = track_list().engine_track(position);
    // Issue #451 (ADR 0477): an undo step, "SPECTRUM T03 ON" / "OFF".
    ui::SetHistory::Transaction step(model_.history(),
                                     "SPECTRUM T" + ui::track_number(position) +
                                         (overlay_.contains(track) ? " OFF" : " ON"),
                                     ui::UndoScope::of_spectrum());
    if (overlay_.toggle(track) == ui::SpectrumOverlay::Toggle::full && on_note) {
        on_note(juce::String(std::string(ui::overlay_full_note)));
    }
    sync_spectrum();
}

void MasterTabComponent::clear_overlay()
{
    ui::SetHistory::Transaction step(model_.history(), "SPECTRUM CLEAR", ui::UndoScope::of_spectrum()); // issue #451
    (void)overlay_.clear();
    sync_spectrum();
}

void MasterTabComponent::sync_spectrum()
{
    const bool shown = spectrum_shown();
    wants_.sync(model_.spectrum(), shown, overlay_);
    // The curves from the analyzers the wants hold (their addresses stay
    // until the last unwant, which only this sync makes).
    std::vector<SpectrumView::Curve> curves;
    if (shown) {
        const auto& taps = model_.spectrum();
        SpectrumView::Curve main;
        main.analyzer = taps.find(engine::AnalysisPoint::main);
        main.colour = theme::master;
        main.filled = true;
        main.peak = true;
        curves.push_back(main);
        for (const auto t : overlay_.tracks()) {
            SpectrumView::Curve c;
            c.analyzer = taps.find(engine::AnalysisPoint::track_post, t);
            c.colour = colour_of(t);
            c.label = label_of(t);
            curves.push_back(c);
        }
    }
    spectrum_->set_curves(std::move(curves));
    spectrum_->set_caption(str(ui::spectrum_caption(overlay_.tracks().size())), theme::master);
}

void MasterTabComponent::after_change()
{
    const auto& outputs = model_.state().outputs;
    ui_.validate(outputs);
    const auto choices = ui_.mode() == Mode::pick_cue ? ui::cue_output_choices(outputs).size()
                                                       : (ui_.mode() == Mode::pick_main ? 1u : 0u);
    juce::String key;
    key << getWidth() << "x" << static_cast<int>(height_) << "|" << static_cast<int>(ui_.mode()) << "|"
        << static_cast<int>(choices) << "|" << (spectrum_view_ ? 1 : 0) << "|" << static_cast<int>(chip_first()) << "|"
        << static_cast<int>(row_count());
    if (key != laid_key_) {
        laid_key_ = key;
        apply_layout();
        refresh(true);
    } else {
        refresh(false);
    }
    const auto lk = learn_key();
    if (lk != learn_key_) {
        learn_key_ = lk;
        apply_learn_mode();
        repaint();
    }
}

void MasterTabComponent::apply_layout()
{
    layout_ = ui::layout_master(getWidth(), height_);
    const bool folded = height_ == ui::BottomHeight::folded;
    const bool controls = ui_.mode() == Mode::controls;
    const auto& L = layout_;
    const auto put = [&](Kind k, const ui::Rect& r, bool visible) { place(part(k), r, controls && visible); };
    // Issue #226: VIEW: SPECTRUM in the cue block's place (220 / 400).
    const bool spec = spectrum_view_ && !folded;
    put(Kind::comp_head, L.comp_head, true);
    put(Kind::limit_head, L.limit_head, true);
    put(Kind::comp_gr, L.comp_gr, true);
    put(Kind::limit_gr, L.limit_gr, true);
    put(Kind::latency, L.limit_latency, true);
    put(Kind::comp_curve, L.comp_curve, true);
    put(Kind::comp_history, L.comp_history, true);
    put(Kind::limit_history, L.limit_history, true);
    put(Kind::history, L.history, true);
    put(Kind::meter, L.meter, true);
    put(Kind::clip, L.clip, !folded); // folded: the meter is the CLIP tap
    put(Kind::main_out, L.main_out, !spec);
    put(Kind::cue_out, L.cue_out, !spec);
    put(Kind::cue_list, L.cue_list, !spec);
    put(Kind::cue_clear, L.cue_clear, !spec);
    put(Kind::click_title, L.click_title, !spec);
    put(Kind::panic, L.panic, true);
    put(Kind::view, L.view, !folded);
    put(Kind::spec_main, L.spec_main, spec);
    put(Kind::spec_clear, L.spec_clear, spec);
    for (std::size_t i = 0; i < chips_.size(); ++i) {
        place(*chips_[i], L.spec_chips[i], controls && spec && chip_position(static_cast<int>(i)).has_value());
    }
    place(*spectrum_, L.spec_plot, controls && spec);
    place(part(Kind::height), L.height_tile, true); // HEIGHT stays with the picker open
    for (std::size_t c = 0; c < ui::master_ctl_count; ++c) {
        const auto ctl = static_cast<MasterCtl>(c);
        auto& k = *knobs_[c];
        place(k, L.ctl[c], controls && !folded && !(spec && ui::in_cue_block(ctl)));
        k.set_label(str(ui::master_ctl_label(ctl, L.ctl[c].w < 80)));
    }
    place(*level_folded_, L.ctl[static_cast<std::size_t>(MasterCtl::level)], controls && folded);
    place(*cue_mix_folded_, L.ctl[static_cast<std::size_t>(MasterCtl::cue_mix)], controls && folded);
    for (std::size_t s = 0; s < ui::master_switch_count; ++s) {
        if (choices_[s]) {
            const auto msw = static_cast<MasterSwitch>(s);
            place(*choices_[s], L.sw[s], controls && !folded && !(spec && ui::in_cue_block(msw)));
            choices_[s]->set_label(str(ui::master_switch_label(msw, L.sw[s].w < 80)));
        }
    }

    // The output picker across the tab (0066: in place of the controls).
    std::vector<ui::OutputChoice> choices;
    if (ui_.mode() == Mode::pick_cue) {
        choices = ui::cue_output_choices(model_.state().outputs);
    } else if (ui_.mode() == Mode::pick_main) {
        choices.push_back({0, ui::main_output_text(model_.state().outputs)});
    }
    pick_layout_ = ui::layout_master_pick(getWidth() - (L.height_tile.w + 2 * ui::master::gap), height_, choices.size());
    while (picks_.size() < choices.size()) {
        auto p = std::make_unique<MasterPart>(*this, Kind::pick, static_cast<int>(picks_.size()));
        addChildComponent(*p);
        picks_.push_back(std::move(p));
    }
    for (std::size_t i = 0; i < picks_.size(); ++i) {
        place(*picks_[i], i < pick_layout_.choices.size() ? pick_layout_.choices[i] : ui::Rect{}, !controls && i < choices.size());
    }
    place(part(Kind::pick_title), pick_layout_.title, !controls);
    place(*pick_cancel_, pick_layout_.cancel, !controls);
    build_hits();
    apply_learn_mode();
    repaint();
}

juce::String MasterTabComponent::look_of(const MasterPart& part) const
{
    const auto& v = view();
    const auto& s = model_.state();
    const auto& m = s.master;
    juce::String k;
    k << part.getWidth() << "x" << part.getHeight() << "|" << static_cast<int>(height_) << "|";
    switch (part.kind()) {
    case Kind::comp_head:
        k << str(ui::comp_summary(v.comp)) << (v.comp.on ? 1 : 0) << juce::roundToInt(m.comp_gr_db * 10.0f);
        break;
    case Kind::limit_head:
        k << str(ui::limit_summary(v)) << (v.limit.on ? 1 : 0) << juce::roundToInt(m.limit_gr_db * 10.0f);
        break;
    case Kind::comp_gr: k << (v.comp.on ? ui::gr_lit(m.comp_gr_db) : 0); break;
    case Kind::limit_gr: k << (v.limit.on ? ui::gr_lit(m.limit_gr_db) : 0); break;
    case Kind::latency: k << str(ui::limit_latency_text(v)) << (v.limit.on ? 1 : 0); break;
    case Kind::comp_curve:
        k << (v.comp.on ? 1 : 0) << v.comp.makeup_applied_db;
        for (const float p : v.comp.params) {
            k << "," << p;
        }
        break;
    case Kind::comp_history:
    case Kind::limit_history: {
        const auto& bars = part.kind() == Kind::comp_history ? m.comp_gr_bars : m.limit_gr_bars;
        for (const float b : bars) {
            k << juce::roundToInt(std::clamp(b, 0.0f, 12.0f) * 4.0f) << ",";
        }
        k << ((part.kind() == Kind::comp_history ? v.comp.on : v.limit.on) ? 1 : 0);
        break;
    }
    case Kind::history:
        for (const float p : m.peak_bars) {
            k << juce::roundToInt(ui::meter_fill(p) * 40.0f) << (p > 1.0f ? "!" : "") << ",";
        }
        break;
    case Kind::meter: {
        const int segs = std::max(6, part.getHeight() / 9) - 2;
        k << juce::roundToInt(ui::meter_fill(m.peak[0]) * static_cast<float>(segs)) << ","
          << juce::roundToInt(ui::meter_fill(m.peak[1]) * static_cast<float>(segs)) << ","
          << (m.peak[0] > 1.0f ? 1 : 0) << (m.peak[1] > 1.0f ? 1 : 0) << (m.clip ? 1 : 0);
        if (height_ == ui::BottomHeight::folded) {
            k << str(ui::peak_text(m.peak_bars.back()));
        }
        break;
    }
    case Kind::clip: k << (m.clip ? "clip" : "") << str(ui::peak_text(m.peak_bars.back())); break;
    case Kind::main_out: k << str(ui::main_output_text(s.outputs)); break;
    case Kind::cue_out: k << str(ui::cue_output_text(s.outputs)) << str(ui::cue_out_title(s.outputs, v.cue_live)); break;
    case Kind::cue_list: {
        k << str(ui::cue_unavailable_reason(s.outputs)) << (v.cue_live ? 1 : 0) << "|";
        for (const auto t : ui::cued_tracks(v)) {
            const auto sm = ui::segment_meter(max_peak(s.tracks[t].out_peak));
            k << label_of(t) << static_cast<int>(colour_of(t).getARGB()) << ":" << sm.lit << ",";
        }
        const auto cue = ui::segment_meter(max_peak(m.cue_peak));
        k << "|" << cue.lit << (cue.over ? "!" : "");
        break;
    }
    case Kind::cue_clear:
        k << str(ui::cue_unavailable_reason(s.outputs)) << (ui::cued_tracks(v).empty() ? 0 : 1);
        break;
    case Kind::click_title:
        k << (s.click.on ? 1 : 0) << (s.click.route_main ? 1 : 0) << (s.click.on_cue ? 1 : 0)
          << static_cast<int>(s.click.count_in_bars) << "|" << static_cast<int>(s.click.count_in_left);
        break;
    case Kind::panic:
        k << (panic_down_ms_ >= 0.0 ? 1 : 0) << (panic_down_ms_ >= 0.0 && now_ms_ - panic_down_ms_ >= panic_hold_ms ? 1 : 0)
          << (v.panic_holding ? 1 : 0);
        break;
    case Kind::height: k << static_cast<int>(height_); break;
    case Kind::pick_title: k << static_cast<int>(ui_.mode()) << (s.outputs.cue_devices.empty() ? 0 : 1); break;
    case Kind::pick:
        k << static_cast<int>(ui_.mode()) << s.outputs.cue_pair << s.outputs.device_outputs << "|"
          << str(s.outputs.cue_device) << "|" << static_cast<int>(s.outputs.cue_devices.size());
        if (ui_.mode() == Mode::pick_cue) { // only while the picker is open
            const auto i = static_cast<std::size_t>(part.index());
            const auto choices = ui::cue_output_choices(s.outputs);
            k << "|" << (i < choices.size() ? str(choices[i].name) : juce::String());
        }
        break;
    case Kind::pick_cancel: break;
    case Kind::view: k << (spectrum_view_ ? 1 : 0); break;
    case Kind::spec_main: break;
    case Kind::spec_clear: k << (overlay_.empty() ? 0 : 1); break;
    case Kind::spec_chip:
        if (const auto pos = chip_position(part.index()); pos && track_list) {
            const auto& list = track_list();
            const auto t = list.engine_track(*pos);
            k << static_cast<int>(*pos) << "|" << str(list.name(*pos)) << "|" << static_cast<int>(colour_of(t).getARGB())
              << "|" << (overlay_.contains(t) ? 1 : 0) << (overlay_.full() ? 1 : 0);
        }
        break;
    }
    return k;
}

void MasterTabComponent::refresh(bool force)
{
    for (auto* p : parts()) {
        if (p->isVisible()) {
            p->set_look(look_of(*p));
        }
    }
    const auto& v = view();
    const auto& s = model_.state();
    const auto reason = str(ui::cue_unavailable_reason(s.outputs));
    for (std::size_t c = 0; c < ui::master_ctl_count; ++c) {
        const auto ctl = static_cast<MasterCtl>(c);
        auto& k = *knobs_[c];
        bool dim = false;
        if (ctl >= MasterCtl::comp_thresh && ctl <= MasterCtl::comp_knee) {
            dim = !v.comp.on || (ctl == MasterCtl::comp_makeup && v.comp.auto_makeup);
        } else if (ctl >= MasterCtl::limit_ceiling && ctl <= MasterCtl::limit_lookahead) {
            dim = !v.limit.on;
        } else if (ctl == MasterCtl::cue_mix || ctl == MasterCtl::cue_level) {
            dim = !v.cue_live;
            k.set_unavailable(reason); // 0066: dotted, NEEDS 4 OUTS
        }
        k.set_dim(dim);
        const auto spec = ui::master_ctl_spec(ctl, v);
        if (spec.min != k.spec().min || spec.max != k.spec().max || spec.unit != k.spec().unit) {
            k.set_spec(spec);
            knob_shown_[c] = -1.0e9f;
        }
        const float value = ui::master_ctl_value(ctl, v, s.click);
        if (!k.dragging() && (force || value != knob_shown_[c])) {
            k.set_value(value);
            k.repaint(); // the readout may follow other settings
            knob_shown_[c] = value;
        }
    }
    if (!level_folded_->dragging()) {
        level_folded_->set_value(ui::master_ctl_value(MasterCtl::level, v, s.click));
    }
    cue_mix_folded_->set_dim(!v.cue_live);
    cue_mix_folded_->set_unavailable(reason);
    if (!cue_mix_folded_->dragging()) {
        cue_mix_folded_->set_value(ui::master_ctl_value(MasterCtl::cue_mix, v, s.click));
    }
    for (std::size_t i = 0; i < ui::master_switch_count; ++i) {
        auto* tile = choices_[i].get();
        if (tile == nullptr) {
            continue;
        }
        const auto sw = static_cast<MasterSwitch>(i);
        bool dim = false;
        switch (sw) {
        case MasterSwitch::comp_auto: dim = !v.comp.on; break;
        case MasterSwitch::limit_tp: dim = !v.limit.on; break;
        default: break;
        }
        tile->set_dim(dim);
        if (sw == MasterSwitch::click_route) {
            // CUE chosen without a live pair: the click falls back to MAIN (0103).
            tile->set_struck(!s.click.route_main && !s.click.on_cue ? "ON MAIN" : "");
        }
        const int index = ui::master_switch_index(sw, v, s.click);
        if (force || index != choice_shown_[i]) {
            tile->set_index(index);
            const auto names = ui::master_switch_choices(sw);
            tile->set_active(names.size() == 2 && names[0] == "OFF" && index == 1);
            choice_shown_[i] = index;
        }
    }
}

// ---------------------------------------------------------------------------
// Gestures

void MasterTabComponent::part_down(const MasterPart& part)
{
    if (part.kind() == Kind::panic && !learning()) {
        (void)model_.panic(false); // at once; a 1 s hold adds PANIC HOLD
        panic_down_ms_ = now_ms_ > 0.0 ? now_ms_ : ui_clock::now_ms();
        panic_held_fired_ = false;
        after_change();
    }
}

void MasterTabComponent::panic_release()
{
    panic_down_ms_ = -1.0;
    panic_held_fired_ = false;
}

void MasterTabComponent::part_released(const MasterPart& part, ui::PressGesture::Release release, juce::Point<int> at)
{
    if (part.kind() == Kind::panic) {
        panic_release();
        after_change();
        return;
    }
    if (release != ui::PressGesture::Release::tap) {
        return;
    }
    const auto& v = view();
    const auto& s = model_.state();
    const bool folded = height_ == ui::BottomHeight::folded;
    const auto head = [&](MasterSwitch sw) {
        if (at.x < 44) {
            (void)ui::press_master_switch(model_, sw, v, s.click); // the ON square
        } else if (folded && on_unfold) {
            on_unfold(); // a tap on a folded head opens the row at 220
        }
    };
    switch (part.kind()) {
    case Kind::comp_head: head(MasterSwitch::comp_on); break;
    case Kind::limit_head: head(MasterSwitch::limit_on); break;
    case Kind::meter:
    case Kind::clip: model_.clear_master_clip(); break;
    case Kind::main_out: ui_.open_main(); break;
    case Kind::cue_out: ui_.open_cue(s.outputs); break;
    case Kind::cue_list:
    case Kind::cue_clear: model_.cue_all_to_main(); break;
    case Kind::height:
        if (on_height) {
            on_height();
        }
        break;
    case Kind::pick: {
        if (ui_.mode() == Mode::pick_cue) {
            const auto choices = ui::cue_output_choices(s.outputs);
            const auto i = static_cast<std::size_t>(part.index());
            if (i < choices.size()) {
                // Shows at once; the app may report what the adapter has.
                model_.report_outputs(ui::with_cue_choice(s.outputs, choices[i]));
                if (on_pick_cue) {
                    on_pick_cue(choices[i]);
                }
            }
        }
        ui_.back();
        break;
    }
    case Kind::pick_cancel: ui_.back(); break;
    case Kind::view: toggle_view(); break;
    case Kind::spec_chip:
        if (const auto pos = chip_position(part.index())) {
            toggle_position(*pos);
        }
        break;
    case Kind::spec_clear: clear_overlay(); break;
    default: break;
    }
    after_change();
}

void MasterTabComponent::perform(const ui::MasterAction& action, const engine::AppAction& app)
{
    using K = ui::MasterAction::Kind;
    const bool press = app.pressed && !app.continuous;
    switch (action.kind) {
    case K::ctl:
        if (app.continuous) {
            (void)ui::set_master_ctl(model_, action.ctl,
                                     ui::from_normal(ui::master_ctl_spec(action.ctl, view()), app.value));
        }
        break;
    case K::sw:
        if (press) {
            (void)ui::press_master_switch(model_, action.sw, view(), model_.state().click);
        }
        break;
    case K::clip:
        if (press) {
            model_.clear_master_clip();
        }
        break;
    case K::cue_clear:
        if (press) {
            model_.cue_all_to_main();
        }
        break;
    case K::view: // issue #226
        if (press) {
            toggle_view();
        }
        break;
    case K::spectrum_track:
        if (press && action.track >= 1) {
            toggle_position(static_cast<std::size_t>(action.track - 1));
        }
        break;
    case K::spectrum_clear:
        if (press) {
            clear_overlay();
        }
        break;
    }
    if (isVisible()) {
        after_change();
    }
}

std::optional<float> MasterTabComponent::knob_normal(const ui::MasterAction& action) const
{
    if (action.kind != ui::MasterAction::Kind::ctl || action.ctl == MasterCtl::count) {
        return std::nullopt;
    }
    const auto& v = view();
    return ui::to_normal(ui::master_ctl_spec(action.ctl, v), ui::master_ctl_value(action.ctl, v, model_.state().click));
}

std::optional<int> MasterTabComponent::choice_index(const ui::MasterAction& action) const
{
    if (action.kind != ui::MasterAction::Kind::sw || action.sw == MasterSwitch::count) {
        return std::nullopt;
    }
    return ui::master_switch_index(action.sw, view(), model_.state().click);
}

void MasterTabComponent::set_choice(const ui::MasterAction& action, int option)
{
    if (action.kind != ui::MasterAction::Kind::sw || action.sw == MasterSwitch::count) {
        return;
    }
    const int n = static_cast<int>(ui::master_switch_choices(action.sw).size());
    const int to = std::clamp(option, 0, n - 1);
    if (to != ui::master_switch_index(action.sw, view(), model_.state().click)) {
        (void)ui::set_master_switch(model_, action.sw, to);
    }
    if (isVisible()) {
        after_change();
    }
}

std::vector<ui::KnobPanel> MasterTabComponent::knob_panels() const
{
    return ui::master_knob_panels(getWidth(), height_, spectrum_view_, ui_.mode() == Mode::controls);
}

// ---------------------------------------------------------------------------
// MIDI learn

void MasterTabComponent::build_hits()
{
    hits_.clear();
    if (ui_.mode() != Mode::controls) {
        return;
    }
    using K = ui::MasterAction::Kind;
    const auto add = [&](const ui::Rect& r, const std::string& name) {
        if (!r.empty()) {
            hits_.push_back({r, name});
        }
    };
    const auto on_square = [](const ui::Rect& head) { return ui::Rect{head.x, head.y, std::min(44, head.w), head.h}; };
    const auto sw_name = [](MasterSwitch sw) {
        ui::MasterAction a{K::sw};
        a.sw = sw;
        return ui::master_action_name(a);
    };
    const bool spec = spectrum_view_ && height_ != ui::BottomHeight::folded; // issue #226
    add(on_square(layout_.comp_head), sw_name(MasterSwitch::comp_on));
    add(on_square(layout_.limit_head), sw_name(MasterSwitch::limit_on));
    for (std::size_t c = 0; c < ui::master_ctl_count; ++c) {
        ui::MasterAction a{K::ctl};
        a.ctl = static_cast<MasterCtl>(c);
        if (!(spec && ui::in_cue_block(a.ctl))) {
            add(layout_.ctl[c], ui::master_action_name(a));
        }
    }
    for (std::size_t s = 0; s < ui::master_switch_count; ++s) {
        if (choices_[s] && !(spec && ui::in_cue_block(static_cast<MasterSwitch>(s)))) {
            add(layout_.sw[s], sw_name(static_cast<MasterSwitch>(s)));
        }
    }
    add(height_ == ui::BottomHeight::folded ? layout_.meter : layout_.clip, ui::master_action_name({K::clip}));
    if (!spec) {
        add(height_ == ui::BottomHeight::folded ? layout_.cue_list : layout_.cue_clear,
            ui::master_action_name({K::cue_clear}));
    }
    add(layout_.panic, std::string(ui::bar_action::panic));
    add(layout_.view, ui::master_action_name({K::view}));
    if (spec) {
        for (std::size_t i = 0; i < chips_.size(); ++i) {
            if (const auto pos = chip_position(static_cast<int>(i))) {
                ui::MasterAction a{K::spectrum_track};
                a.track = static_cast<int>(*pos) + 1;
                add(layout_.spec_chips[i], ui::master_action_name(a));
            }
        }
        add(layout_.spec_clear, ui::master_action_name({K::spectrum_clear}));
    }
}

juce::String MasterTabComponent::learn_tag(const std::string& action) const
{
    if (mapping_ != nullptr) {
        if (const auto tag = ui::learned_tag(*mapping_, action)) {
            return str(*tag);
        }
    }
    return {};
}

juce::String MasterTabComponent::learn_key() const
{
    if (!learning()) {
        return "off";
    }
    juce::String k = "on|" + str(learn_->marked()) + "|" +
                     juce::String::toHexString(reinterpret_cast<juce::pointer_sized_int>(mapping_));
    if (mapping_ != nullptr) {
        k << "|" << static_cast<int>(mapping_->bindings.size());
    }
    return k;
}

void MasterTabComponent::apply_learn_mode()
{
    const bool learn = learning();
    for (auto* c : getChildren()) {
        c->setInterceptsMouseClicks(!learn, !learn);
    }
    for (auto* p : parts()) {
        if (is_passive(p->kind())) {
            p->setInterceptsMouseClicks(false, false);
        }
    }
}

void MasterTabComponent::mouseDown(const juce::MouseEvent& e)
{
    if (!learning()) {
        return;
    }
    const auto p = e.getPosition();
    for (const auto& h : hits_) {
        if (to_juce(h.rect).contains(p)) {
            learn_->select(h.action);
            learn_key_.clear(); // the target frame moves
            return;
        }
    }
}

// ---------------------------------------------------------------------------
// Painting

void MasterTabComponent::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    // COMP into LIMIT: the signal's way (ADR 0248).
    if (!layout_.arrow.empty() && ui_.mode() == Mode::controls) {
        g.setFont(theme::font(18.0f));
        text_cache::draw(g, juce::String(juce::CharPointer_UTF8("\xe2\x96\xb8")), to_juce(layout_.arrow),
                         juce::Justification::centred, false, theme::master);
    }
}

void MasterTabComponent::paintOverChildren(juce::Graphics& g)
{
    if (!learning()) {
        return;
    }
    for (const auto& h : hits_) {
        learn_box(g, to_juce(h.rect), learn_tag(h.action), learn_->marked() == h.action);
    }
}

void MasterTabComponent::paint_part(juce::Graphics& g, const MasterPart& part) const
{
    g.fillAll(theme::background);
    const auto r = part.getLocalBounds();
    const auto& v = view();
    const auto& s = model_.state();
    const auto& m = s.master;
    const auto grey = theme::master;
    const auto dimg = theme::dim(grey);
    const bool folded = height_ == ui::BottomHeight::folded;

    // A head: the ON square, the name and settings, a meter or the GR.
    const auto head = [&](const juce::String& name, const juce::String& summary, bool on, const std::array<float, 2>* peak,
                          const float* gr) {
        const auto ink = on ? grey : dimg;
        const juce::Rectangle<int> square(8, (r.getHeight() - 28) / 2, 28, 28);
        g.setColour(ink);
        if (on) {
            g.fillRect(square);
        } else {
            g.drawRect(square, 1);
        }
        auto body = r.withTrimmedLeft(48).reduced(0, 1);
        g.setFont(theme::font(15.0f));
        text_cache::draw_fitted(g, name, body.removeFromTop(17), juce::Justification::centredLeft, 1, 0.6f, ink);
        g.setFont(theme::font(11.0f));
        text_cache::draw_fitted(g, summary, body.removeFromTop(14), juce::Justification::centredLeft, 1, 0.6f, ink);
        if (peak != nullptr) {
            segment_bar(g, body.removeFromBottom(7), ui::segment_meter(max_peak(*peak)), ink);
        } else if (gr != nullptr) {
            g.setFont(theme::font(11.0f));
            text_cache::draw(g, str(ui::gr_text(on ? *gr : 0.0f)) + " DB", body, juce::Justification::centredLeft, false, ink);
        }
    };

    switch (part.kind()) {
    case Kind::comp_head: head("COMP", str(ui::comp_summary(v.comp)), v.comp.on, nullptr, &m.comp_gr_db); break;
    case Kind::limit_head: head("LIMIT", str(ui::limit_summary(v)), v.limit.on, nullptr, &m.limit_gr_db); break;
    case Kind::comp_gr: gr_bar(g, r, m.comp_gr_db, v.comp.on); break;
    case Kind::limit_gr: gr_bar(g, r, m.limit_gr_db, v.limit.on); break;
    case Kind::latency: {
        const auto ink = v.limit.on ? grey : dimg;
        auto a = r.reduced(2, 2);
        g.setFont(theme::font(10.0f));
        text_cache::draw(g, "LATENCY", a.removeFromTop(14), juce::Justification::centredLeft, false, ink);
        g.setFont(theme::font(11.0f));
        text_cache::draw_fitted(g, str(ui::limit_latency_text(v)), a.removeFromTop(28), juce::Justification::topLeft, 2,
                                0.6f, ink);
        break;
    }
    case Kind::comp_curve: draw_picture(g, ui::comp_picture(v.comp, 96), r, v.comp.on ? grey : dimg); break;
    case Kind::comp_history:
    case Kind::limit_history:
    case Kind::history: {
        auto a = r;
        g.setFont(theme::font(10.0f));
        const bool gr = part.kind() != Kind::history;
        const bool on = part.kind() == Kind::comp_history ? v.comp.on : (part.kind() == Kind::limit_history ? v.limit.on : true);
        const auto ink = on ? grey : dimg;
        text_cache::draw(g, gr ? "GR LAST 8 BARS" : "LAST 8 BARS", a.removeFromTop(13), juce::Justification::centredLeft,
                         false, ink);
        g.setColour(dimg);
        g.drawRect(a, 1);
        a = a.reduced(3);
        const int w = std::max(2, (a.getWidth() - 7 * 2) / 8);
        const auto& bars = part.kind() == Kind::comp_history ? m.comp_gr_bars
                                                             : (part.kind() == Kind::limit_history ? m.limit_gr_bars : m.peak_bars);
        for (int k = 0; k < 8; ++k) {
            const float b = bars[static_cast<std::size_t>(k)];
            if (gr) {
                // GR grows down from the top, grey (0066).
                const int h = juce::roundToInt(std::clamp(b, 0.0f, 12.0f) / 12.0f * static_cast<float>(a.getHeight()));
                g.setColour(ink);
                g.fillRect(a.getX() + k * (w + 2), a.getY(), w, h);
            } else {
                const int h = juce::roundToInt(ui::meter_fill(b) * static_cast<float>(a.getHeight()));
                g.setColour(b > 1.0f ? theme::alarm : grey);
                g.fillRect(a.getX() + k * (w + 2), a.getBottom() - h, w, h);
            }
        }
        break;
    }
    case Kind::meter: {
        if (folded) {
            // Two bars and the bar's peak; a red frame while CLIP is latched (a tap clears).
            if (m.clip) {
                g.setColour(theme::alarm);
                g.drawRect(r, 2);
            }
            auto a = r.reduced(4, 5);
            for (int sd = 0; sd < 2; ++sd) {
                const auto bar = a.removeFromTop(6);
                a.removeFromTop(3);
                g.setColour(dimg);
                g.drawRect(bar, 1);
                const float pk = m.peak[static_cast<std::size_t>(sd)];
                g.setColour(pk > 1.0f ? theme::alarm : grey);
                g.fillRect(bar.withWidth(juce::roundToInt(ui::meter_fill(pk) * static_cast<float>(bar.getWidth()))));
            }
            g.setFont(theme::font(11.0f));
            text_cache::draw(g, m.clip ? juce::String("CLIP") : str(ui::peak_text(m.peak_bars.back())), a,
                             juce::Justification::centred, false, m.clip ? theme::alarm : grey);
        } else {
            const int bw = (r.getWidth() - 4) / 2;
            vertical_meter(g, r.withWidth(bw), m.peak[0], grey);
            vertical_meter(g, r.withTrimmedLeft(bw + 4), m.peak[1], grey);
        }
        break;
    }
    case Kind::clip: {
        if (m.clip) {
            g.setColour(theme::alarm);
            g.fillRect(r);
            auto a = r.reduced(4, 4);
            g.setFont(theme::font(16.0f));
            text_cache::draw(g, "CLIP", a.removeFromTop(20), juce::Justification::centred, false, theme::background);
            g.setFont(theme::font(9.0f));
            text_cache::draw_fitted(g, "TAP TO CLEAR", a, juce::Justification::centred, 1, 0.6f, theme::background);
        } else {
            theme::draw_frame(g, r, dimg);
            auto a = r.reduced(4, 4);
            g.setFont(theme::font(10.0f));
            text_cache::draw(g, "BAR PEAK", a.removeFromTop(13), juce::Justification::centred, false, grey);
            g.setFont(theme::font(15.0f));
            text_cache::draw(g, str(ui::peak_text(m.peak_bars.back())), a, juce::Justification::centred, false, grey);
        }
        break;
    }
    case Kind::main_out:
    case Kind::cue_out: {
        const bool cue = part.kind() == Kind::cue_out;
        const auto reason = ui::cue_unavailable_reason(s.outputs);
        const bool off = cue && !reason.empty();
        const auto ink = off ? dimg : grey;
        g.setColour(ink);
        if (off) {
            theme::dashed_frame(g, r.toFloat().reduced(0.5f), 1.5f, 2.5f); // dotted: NEEDS 4 OUTS (0066)
        } else {
            g.drawRect(r, 1);
        }
        auto a = r.reduced(6, 3);
        g.setFont(theme::font(10.0f));
        text_cache::draw(g, cue ? str(ui::cue_out_title(s.outputs, v.cue_live)) : juce::String("MAIN OUT"),
                         a.removeFromTop(14), juce::Justification::centredLeft, false, ink);
        g.setFont(theme::font(16.0f));
        juce::String text = str(cue ? ui::cue_output_text(s.outputs) : ui::main_output_text(s.outputs));
        if (cue && reason.empty() && s.outputs.cue_pair <= 0 && s.outputs.cue_device.empty()) {
            text << dot_j() << "TAP TO PICK";
        }
        text_cache::draw_fitted(g, text, a, juce::Justification::centredLeft, 1, 0.6f, ink);
        break;
    }
    case Kind::cue_list: {
        const auto reason = str(ui::cue_unavailable_reason(s.outputs));
        const auto cued = ui::cued_tracks(v);
        if (reason.isNotEmpty()) {
            g.setColour(dimg);
            theme::dashed_frame(g, r.toFloat().reduced(0.5f), 1.5f, 2.5f);
        } else {
            theme::draw_frame(g, r, v.cue_live ? grey : dimg);
        }
        auto a = r.reduced(4, 3);
        if (folded) {
            // Who is on CUE: the first in its colour, "+N" (0066).
            std::vector<std::string> labels;
            for (const auto t : cued) {
                labels.push_back(label_of(t).toStdString());
            }
            g.setFont(theme::font(10.0f));
            text_cache::draw(g, "ON CUE", a.removeFromTop(13), juce::Justification::centredLeft, false, dimg);
            g.setFont(theme::font(14.0f));
            text_cache::draw_fitted(g, str(ui::cue_names(labels)), a, juce::Justification::centredLeft, 1, 0.6f,
                                    cued.empty() ? dimg : colour_of(cued.front()));
            break;
        }
        // The CUE output's meter on the right.
        auto meter = a.removeFromRight(20);
        g.setFont(theme::font(9.0f));
        text_cache::draw(g, "CUE", meter.removeFromTop(12), juce::Justification::centred, false, dimg);
        const int bw = (meter.getWidth() - 2) / 2;
        vertical_meter(g, meter.withWidth(bw), m.cue_peak[0], grey);
        vertical_meter(g, meter.withTrimmedLeft(bw + 2), m.cue_peak[1], grey);
        a.removeFromRight(4);
        g.setFont(theme::font(10.0f));
        text_cache::draw_fitted(g, reason.isNotEmpty() ? "ON CUE" + dot_j() + reason
                                                       : (cued.empty() ? juce::String("ON CUE")
                                                                       : "ON CUE" + dot_j() + juce::String(static_cast<int>(cued.size())) +
                                                                             (cued.size() == 1 ? " TRACK" : " TRACKS")),
                                a.removeFromTop(13), juce::Justification::centredLeft, 1, 0.6f, dimg);
        if (cued.empty()) {
            g.setFont(theme::font(13.0f));
            text_cache::draw(g, "NOBODY", a, juce::Justification::centredLeft, false, dimg);
            break;
        }
        // A chip per cued track: its colour, its label, its meter.
        const int chip_w = 64;
        const int per_row = std::max(1, (a.getWidth() + 4) / (chip_w + 4));
        const int rows = std::max(1, (a.getHeight() + 4) / 34);
        const std::size_t shown = std::min(cued.size(), static_cast<std::size_t>(per_row * rows));
        for (std::size_t i = 0; i < shown; ++i) {
            const auto t = cued[i];
            const int row = static_cast<int>(i) / per_row;
            const int c = static_cast<int>(i) % per_row;
            const juce::Rectangle<int> chip(a.getX() + c * (chip_w + 4), a.getY() + row * 34, chip_w, 30);
            const auto col = colour_of(t);
            const bool more = i + 1 == shown && shown < cued.size();
            g.setColour(col);
            g.drawRect(chip, 1);
            g.setFont(theme::font(11.0f));
            text_cache::draw(g, more ? "+" + juce::String(static_cast<int>(cued.size() - shown + 1)) : label_of(t),
                             chip.withTrimmedRight(10).reduced(3, 0), juce::Justification::centredLeft, false, col);
            if (!more) {
                const auto mb = chip.withTrimmedLeft(chip_w - 9).reduced(2, 3);
                const float fill = ui::meter_fill(max_peak(s.tracks[t].out_peak));
                g.fillRect(mb.withTrimmedTop(juce::roundToInt((1.0f - fill) * static_cast<float>(mb.getHeight()))));
            }
        }
        break;
    }
    case Kind::cue_clear: {
        const bool off = !ui::cue_unavailable_reason(s.outputs).empty() || ui::cued_tracks(v).empty();
        const auto ink = off ? dimg : grey;
        g.setColour(ink);
        g.drawRect(r, 1);
        g.setFont(theme::font(14.0f));
        text_cache::draw_fitted(g, "ALL TO MAIN", r.reduced(4, 0), juce::Justification::centred, 1, 0.6f, ink);
        break;
    }
    case Kind::click_title: {
        auto a = r.reduced(4, 2);
        const auto& c = s.click;
        g.setFont(theme::font(10.0f));
        const juce::String route = c.route_main || !c.on_cue ? "MAIN" : "CUE";
        text_cache::draw_fitted(g, "CLICK > " + route + (c.on ? juce::String() : dot_j() + "OFF"), a.removeFromTop(14),
                                juce::Justification::centredLeft, 1, 0.6f, c.on ? grey : dimg);
        if (c.count_in_left > 0) {
            g.setFont(theme::font(20.0f));
            text_cache::draw_fitted(g, "COUNT " + juce::String(static_cast<int>(c.count_in_left)), a,
                                    juce::Justification::centredLeft, 1, 0.6f, grey);
        } else {
            g.setFont(theme::font(11.0f));
            text_cache::draw_fitted(g, c.count_in_bars == 0 ? juce::String("NO COUNT-IN")
                                                            : "COUNT-IN " + juce::String(static_cast<int>(c.count_in_bars)) +
                                                                  (c.count_in_bars == 1 ? " BAR" : " BARS"),
                                    a, juce::Justification::topLeft, 2, 0.6f, dimg);
        }
        break;
    }
    case Kind::panic: {
        const bool held = panic_down_ms_ >= 0.0;
        const bool hold = (held && now_ms_ - panic_down_ms_ >= panic_hold_ms) || v.panic_holding;
        const bool lit = held || v.panic_holding;
        if (lit) {
            g.setColour(grey);
            g.fillRect(r);
        } else {
            g.setColour(grey);
            g.drawRect(r, 2);
        }
        const auto ink = lit ? theme::background : grey;
        auto a = r.reduced(6, 4);
        g.setFont(theme::font(folded ? 16.0f : 22.0f));
        text_cache::draw_fitted(g, hold ? "HOLD" : "PANIC", folded ? a : a.removeFromTop(a.getHeight() * 2 / 3),
                                juce::Justification::centred, 1, 0.6f, ink);
        if (!folded) {
            g.setFont(theme::font(10.0f));
            text_cache::draw_fitted(g, hold ? "TAILS CLEARED" : "HOLD 1 S: CLEARS EVERY DELAY AND REVERB TAIL", a,
                                    juce::Justification::centred, 3, 0.6f, ink);
        }
        break;
    }
    case Kind::height: {
        theme::draw_frame(g, r, grey);
        auto a = r.reduced(4, 3);
        g.setFont(theme::font(10.0f));
        text_cache::draw(g, "HEIGHT", a.removeFromTop(13), juce::Justification::centred, false, grey);
        g.setFont(theme::font(14.0f));
        text_cache::draw(g, juce::String(static_cast<int>(height_)), a, juce::Justification::centred, false, grey);
        break;
    }
    case Kind::view: { // issue #226: VIEW, lit on SPECTRUM
        const bool on = spectrum_view_;
        if (on) {
            g.setColour(grey);
            g.fillRect(r);
        } else {
            theme::draw_frame(g, r, grey);
        }
        const auto ink = on ? theme::background : grey;
        auto a = r.reduced(3, 4);
        g.setFont(theme::font(10.0f));
        text_cache::draw(g, "VIEW", a.removeFromTop(17), juce::Justification::centred, false, ink);
        g.setFont(theme::font(9.0f));
        text_cache::draw_fitted(g, on ? "SPECTRUM" : "CUE", a, juce::Justification::centred, 1, 0.6f, ink);
        break;
    }
    case Kind::spec_main: { // the legend: MAIN is the filled grey
        g.setColour(grey);
        g.fillRect(r);
        g.setFont(theme::font(12.0f));
        text_cache::draw(g, "MAIN", r, juce::Justification::centred, false, theme::background);
        break;
    }
    case Kind::spec_clear: {
        const auto ink = overlay_.empty() ? dimg : grey;
        theme::draw_frame(g, r, ink);
        g.setFont(theme::font(12.0f));
        text_cache::draw(g, "CLEAR", r, juce::Justification::centred, false, ink);
        break;
    }
    case Kind::spec_chip: {
        const auto pos = chip_position(part.index());
        if (!pos || !track_list) {
            break;
        }
        const auto& list = track_list();
        const auto t = list.engine_track(*pos);
        const auto col = colour_of(t);
        const bool on = overlay_.contains(t);
        // A 5th is refused: the chips off the overlay dim while 4 are on.
        const auto ink = !on && overlay_.full() ? theme::dim(col) : col;
        if (on) {
            g.setColour(col);
            g.fillRect(r);
        } else {
            g.setColour(ink);
            g.drawRect(r, 1);
        }
        const bool names = getWidth() >= ui::master::wide_min;
        g.setFont(theme::font(12.0f));
        text_cache::draw_fitted(g, str(ui::spectrum_chip_text(*pos, ui::cut_name(list.name(*pos), 10), names)),
                                r.reduced(4, 0), juce::Justification::centred, 1, 0.6f,
                                on ? theme::background : ink);
        break;
    }
    case Kind::pick_title: {
        theme::draw_frame(g, r, grey);
        auto a = r.reduced(10, 6);
        const bool cue = ui_.mode() == Mode::pick_cue;
        g.setFont(theme::font(12.0f));
        text_cache::draw(g, cue ? "CUE OUTPUT" : "MAIN OUTPUT", a.removeFromTop(16), juce::Justification::topLeft, false, grey);
        g.setFont(theme::font(11.0f));
        text_cache::draw_fitted(g,
                                cue ? (model_.state().outputs.cue_devices.empty() ? "PICK A PAIR" : "PICK A PAIR OR A DEVICE")
                                    : "MAIN IS THE FIRST PAIR",
                                a, juce::Justification::centredLeft, 2, 0.6f, grey);
        break;
    }
    case Kind::pick: {
        const auto i = static_cast<std::size_t>(part.index());
        juce::String name;
        bool selected = false;
        int lines = 1;
        if (ui_.mode() == Mode::pick_cue) {
            const auto choices = ui::cue_output_choices(s.outputs);
            if (i < choices.size()) {
                name = str(choices[i].name);
                selected = ui::cue_choice_selected(s.outputs, choices[i]);
                lines = choices[i].is_device() ? 2 : 1; // a device's name may be long
            }
        } else {
            name = str(ui::main_output_text(s.outputs));
            selected = true;
        }
        if (selected) {
            g.setColour(grey);
            g.fillRect(r);
        } else {
            theme::draw_frame(g, r, grey);
        }
        g.setFont(theme::font(16.0f));
        text_cache::draw_fitted(g, name, r.reduced(4, 0), juce::Justification::centred, lines, 0.6f,
                                selected ? theme::background : grey);
        break;
    }
    case Kind::pick_cancel: {
        theme::draw_frame(g, r, grey);
        g.setFont(theme::font(15.0f));
        text_cache::draw(g, "CANCEL", r, juce::Justification::centred, false, grey);
        break;
    }
    }
}

} // namespace pun::app
