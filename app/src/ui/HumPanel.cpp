// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "HumPanel.h"

#include "TextCache.h"
#include "Theme.h"

#include <pun/ui/note_name.hpp>

#include <algorithm>
#include <utility>

namespace pun::app {

namespace {

juce::Rectangle<int> at(const ui::Rect& r)
{
    return {r.x, r.y, r.w, r.h};
}

juce::String str(std::string_view s)
{
    return juce::String(juce::CharPointer_UTF8(s.data()), s.size());
}

juce::File to_file(const std::filesystem::path& p)
{
    const auto u8 = p.u8string();
    return juce::File(juce::String(juce::CharPointer_UTF8(reinterpret_cast<const char*>(u8.c_str()))));
}

void text(juce::Graphics& g, const juce::String& s, juce::Rectangle<int> r, juce::Colour c, float size,
          juce::Justification just = juce::Justification::centredLeft)
{
    g.setFont(theme::font(size));
    text_cache::draw_fitted(g, s, r, just, 1, 0.7f, c);
}

} // namespace

HumPanel::HumPanel(ui::ViewModel& model)
    : model_(model), colour_(theme::track_colour(0)),
      strength_("Strength", {0.0f, 100.0f, 100.0f, 0, ui::Curve::linear, "%", false}, 100.0f,
                SliderKnob::Orientation::horizontal)
{
    setOpaque(true);
    setWantsKeyboardFocus(false);
    setMouseClickGrabsKeyboardFocus(false);
    const auto add = [this](Control& c, juce::Colour colour) {
        c.set_colour(colour);
        addAndMakeVisible(c);
    };
    for (std::size_t i = 0; i < scales_.size(); ++i) {
        const auto scale = static_cast<engine::HumScale>(i);
        scales_[i] = std::make_unique<TapButton>(engine::hum_scale_name(scale));
        scales_[i]->on_tap = [this, scale] {
            auto c = preview_.choices();
            c.scale = scale;
            set_choices(c);
        };
        add(*scales_[i], theme::green);
    }
    for (std::size_t i = 0; i < roots_.size(); ++i) {
        const auto root = static_cast<std::uint32_t>(i);
        roots_[i] = std::make_unique<TapButton>(ui::hum_root_name(root));
        roots_[i]->on_tap = [this, root] {
            auto c = preview_.choices();
            c.root = root;
            set_choices(c);
        };
        add(*roots_[i], theme::green);
    }
    track_button_.on_tap = [this] { open_track_sound(); };
    add(track_button_, theme::lavender);
    const auto step = [this](int by) {
        auto c = preview_.choices();
        c.octaves += by;
        set_choices(c);
    };
    oct_down_.on_tap = [step] { step(-1); };
    oct_up_.on_tap = [step] { step(1); };
    strength_.on_change = [this](float v) {
        auto c = preview_.choices();
        c.strength = static_cast<double>(v) / 100.0;
        set_choices(c);
    };
    again_.on_tap = [this] { again(); };
    keep_.on_tap = [this] { keep(); };
    keep_.set_text_height(22.0f);
    add(oct_down_, theme::green);
    add(oct_up_, theme::green);
    add(strength_, theme::green);
    add(again_, theme::lavender);
    add(keep_, theme::green);
    refresh();
}

void HumPanel::set_settings_file(std::filesystem::path file)
{
    settings_file_ = std::move(file);
    if (!settings_file_.empty()) {
        if (const auto f = to_file(settings_file_); f.existsAsFile()) {
            (void)preview_.set_choices(ui::parse_hum_choices(f.loadFileAsString().toStdString()));
            refresh();
        }
    }
}

void HumPanel::set_choices(const ui::HumChoices& choices)
{
    unsaved_ |= preview_.set_choices(choices);
    refresh();
}

void HumPanel::save_choices()
{
    if (unsaved_ && !settings_file_.empty()) {
        const auto f = to_file(settings_file_);
        (void)f.getParentDirectory().createDirectory();
        (void)f.replaceWithText(str(ui::hum_choices_text(preview_.choices())));
    }
    unsaved_ = false;
}

HumPanel::~HumPanel()
{
    save_choices();
}

void HumPanel::set_mapping(const engine::Mapping* mapping)
{
    mapping_ = mapping;
    learn_key_.clear();
    repaint();
}

void HumPanel::set_destination(const juce::String& label, juce::Colour colour)
{
    if (label != destination_ || colour != colour_) {
        destination_ = label;
        colour_ = colour;
        repaint();
    }
}

void HumPanel::open(ui::HumSource source, std::function<void()> on_again)
{
    on_again_ = std::move(on_again);
    again_.set_detail(on_again_ ? "SING IT AGAIN" : "KEEPS NOTHING");
    const auto& t = model_.state().transport;
    preview_.open(std::move(source), t.tempo_bpm, t.set_beats_per_bar);
    refresh();
    if (on_open_changed) {
        on_open_changed(true);
    }
}

void HumPanel::open_track_sound()
{
    if (!track_sound) {
        return;
    }
    auto sound = track_sound();
    const auto phase = preview_.phase();
    if (!sound.from.source && (phase == ui::HumPhase::finding || phase == ui::HumPhase::notes)) {
        if (post_message) { // what was found stays
            post_message("NO NOTES FROM " + str(sound.label) + ": " + str(sound.from.reason), ui::MessageKind::info);
        }
        return;
    }
    read(std::move(sound));
}

void HumPanel::read(ui::HumTrackSound sound)
{
    const auto& t = model_.state().transport;
    const bool was_open = is_open();
    on_again_ = {};
    again_.set_detail("KEEPS NOTHING");
    preview_.open_track(std::move(sound), t.tempo_bpm, t.set_beats_per_bar);
    if (track_sound) {
        show_from(track_sound());
    }
    refresh();
    if (!was_open && on_open_changed) {
        on_open_changed(true);
    }
}

void HumPanel::show_from(const ui::HumTrackSound& selected)
{
    // Lit: what is shown came from it. Dim: the selected track has nothing to
    // read. Under its name the track read, or the one a tap would read.
    const bool read = preview_.phase() != ui::HumPhase::nothing && preview_.source().from == ui::HumFrom::track_sound;
    track_button_.set_selected(read);
    track_button_.set_dim(!selected.from.source && !read);
    track_button_.set_detail(str(read && preview_.read_track() ? preview_.read_label() : selected.label));
    if (const auto note = str(ui::hum_from_note(preview_, selected)); note != from_note_) {
        from_note_ = note;
        repaint(at(layout_.from_note));
    }
}

void HumPanel::finish()
{
    save_choices();
    refresh();
    if (on_open_changed) {
        on_open_changed(false);
    }
}

void HumPanel::keep()
{
    if (!preview_.can_keep()) {
        return;
    }
    const auto line = str(ui::hum_kept_text(preview_.clip(), preview_.settings().beats_per_bar));
    const bool kept = ui::keep_hum_clip(model_, preview_) != engine::no_clip;
    if (post_message) {
        post_message(kept ? line : juce::String("HUM TO CLIP: NO CLIP MADE"),
                     kept ? ui::MessageKind::info : ui::MessageKind::failure);
    }
    if (kept) {
        finish();
    }
}

void HumPanel::again()
{
    if (!is_open()) {
        return;
    }
    const auto record = std::exchange(on_again_, {});
    close();
    if (record) {
        record();
    }
}

void HumPanel::close()
{
    if (is_open()) {
        on_again_ = {};
        preview_.close();
        finish();
    }
}

void HumPanel::tick()
{
    const auto& t = model_.state().transport;
    if (!hold_ && preview_.update(t.tempo_bpm, t.set_beats_per_bar)) {
        refresh();
    }
    if (!is_open()) {
        return;
    }
    if (track_sound) {
        auto selected = track_sound();
        if (preview_.follows(selected)) {
            read(std::move(selected));
        } else {
            show_from(selected);
        }
    }
    juce::String key = "off";
    if (learning()) {
        key = "on|" + str(learn_->marked()) + "|" +
              juce::String(mapping_ != nullptr ? static_cast<int>(mapping_->bindings.size()) : 0);
    }
    if (key != learn_key_) {
        learn_key_ = key;
        // While learning a tap picks a control: the children let the mouse through.
        for (auto* c : getChildren()) {
            c->setInterceptsMouseClicks(!learning(), !learning());
        }
        repaint();
    }
}

void HumPanel::perform(ui::HumCtl ctl, const engine::AppAction& action)
{
    if (!is_open()) {
        return;
    }
    if (ui::is_hum_value_action(ui::hum_action_name(ctl))) {
        if (action.continuous) {
            set_choices(ui::with_hum_value(preview_.choices(), ctl, action.value));
        }
    } else if (action.pressed && !action.continuous) {
        switch (ctl) {
        case ui::HumCtl::keep: keep(); break;
        case ui::HumCtl::again: again(); break;
        case ui::HumCtl::track_sound: open_track_sound(); break;
        default: break;
        }
    }
}

void HumPanel::refresh()
{
    const auto& c = preview_.choices();
    for (std::size_t i = 0; i < scales_.size(); ++i) {
        scales_[i]->set_selected(static_cast<std::size_t>(c.scale) == i);
    }
    const bool off = c.scale == engine::HumScale::off; // ROOT does nothing then
    for (std::size_t i = 0; i < roots_.size(); ++i) {
        roots_[i]->set_selected(!off && c.root == i);
        roots_[i]->set_dim(off);
    }
    oct_down_.set_dim(c.octaves <= -ui::hum_oct_max);
    oct_up_.set_dim(c.octaves >= ui::hum_oct_max);
    strength_.set_value(static_cast<float>(c.strength * 100.0));
    keep_.set_selected(preview_.can_keep()); // filled: the way on
    keep_.set_dim(!preview_.can_keep());
    repaint();
}

void HumPanel::resized()
{
    layout_ = ui::layout_hum_panel(getWidth(), getHeight());
    for (std::size_t i = 0; i < scales_.size(); ++i) {
        scales_[i]->setBounds(at(layout_.scales[i]));
    }
    for (std::size_t i = 0; i < roots_.size(); ++i) {
        roots_[i]->setBounds(at(layout_.roots[i]));
    }
    track_button_.setBounds(at(layout_.track_sound));
    oct_down_.setBounds(at(layout_.oct_down));
    oct_up_.setBounds(at(layout_.oct_up));
    strength_.setBounds(at(layout_.strength));
    again_.setBounds(at(layout_.again));
    keep_.setBounds(at(layout_.keep));
}

void HumPanel::mouseDown(const juce::MouseEvent& e)
{
    if (learning()) {
        if (const auto c = ui::hum_ctl_at(layout_, e.x, e.y)) {
            learn_->select(ui::hum_action_name(*c));
        }
    }
}

void HumPanel::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    theme::draw_frame(g, getLocalBounds(), theme::green);

    // The header: what it was made from, where KEEP puts it; the count.
    {
        auto h = at(layout_.title);
        const auto piece = [&](const juce::String& s, juce::Colour c, float size) {
            const int w = std::min(h.getWidth(), static_cast<int>(text_cache::width(theme::font(size), s)) + 4);
            text(g, s, h.removeFromLeft(w), c, size);
            h.removeFromLeft(std::min(h.getWidth(), 16));
        };
        piece("HUM TO CLIP", theme::green, 18.0f);
        if (!preview_.source().name.empty()) {
            piece(str(preview_.source().name), theme::lavender, 16.0f);
        }
        g.setColour(colour_);
        g.fillRect(h.removeFromLeft(6).withSizeKeepingCentre(6, 18));
        h.removeFromLeft(6);
        piece("TO " + destination_, colour_, 16.0f);
        const auto phase = preview_.phase();
        text(g, str(ui::hum_status_text(preview_)), at(layout_.status),
             phase == ui::HumPhase::no_notes ? theme::alarm : theme::lavender, 20.0f,
             juce::Justification::centredRight);
    }

    text(g, "From", at(layout_.from_label), theme::green, 14.0f);
    if (from_note_.isNotEmpty()) {
        g.setFont(theme::font(14.0f));
        text_cache::draw_fitted(g, from_note_, at(layout_.from_note), juce::Justification::centredLeft, 2, 0.8f,
                                theme::lavender);
    }
    text(g, "Scale", at(layout_.scale_label), theme::green, 14.0f);
    text(g, "Root", at(layout_.root_label),
         preview_.choices().scale == engine::HumScale::off ? theme::dim(theme::green) : theme::green, 14.0f);
    text(g, "Oct", at(layout_.oct_label), theme::green, 14.0f);
    text(g, str(ui::hum_oct_text(preview_.choices().octaves)), at(layout_.oct_value), theme::lavender, 20.0f,
         juce::Justification::centred);

    // The roll.
    const auto area = at(layout_.roll);
    if (area.isEmpty()) {
        return;
    }
    if (preview_.phase() != ui::HumPhase::notes) {
        g.setColour(theme::dim(theme::green));
        g.drawRect(area, 1);
        const auto hint = ui::hum_hint(preview_);
        if (preview_.phase() == ui::HumPhase::finding) {
            text(g, "LISTENING FOR THE MELODY...", area.reduced(16), theme::lavender, 20.0f,
                 juce::Justification::centred);
        } else {
            auto mid = area.reduced(16).withSizeKeepingCentre(area.getWidth() - 32, std::min(area.getHeight(), 100));
            const bool nothing = preview_.phase() == ui::HumPhase::nothing;
            text(g, str(ui::hum_status_text(preview_)) + (nothing ? " ON " + str(preview_.read_label()) : juce::String()),
                 mid.removeFromTop(40), nothing ? theme::lavender : theme::alarm, 24.0f, juce::Justification::centred);
            text(g, str(hint[0]), mid.removeFromTop(26), theme::lavender, 16.0f, juce::Justification::centred);
            text(g, str(hint[1]), mid.removeFromTop(26), theme::lavender, 16.0f, juce::Justification::centred);
        }
        return;
    }
    const auto roll = ui::hum_roll(preview_, layout_.roll);
    const auto keys = at(layout_.keys);
    for (const auto& r : roll.rows) {
        const auto row = at(r.r);
        // The scale's rows lighter (its root the most); OFF: the white keys'.
        const bool lit = preview_.choices().scale == engine::HumScale::off
                             ? engine::in_hum_scale(engine::HumScale::major, 0, r.note)
                             : r.in_scale;
        if (lit) {
            g.setColour(theme::green.withAlpha(r.root ? 0.22f : 0.09f));
            g.fillRect(row.withTrimmedBottom(row.getHeight() > 4 ? 1 : 0));
        }
        if (r.named) {
            text(g, str(ui::note_name(r.note)), keys.withY(row.getY()).withHeight(row.getHeight()).withTrimmedRight(4),
                 r.root ? theme::lavender : theme::dim(lit ? theme::lavender : theme::green),
                 std::min(13.0f, static_cast<float>(std::max(row.getHeight(), 9))), juce::Justification::centredRight);
        }
    }
    for (const auto& l : roll.lines) {
        g.setColour(theme::green.withAlpha(l.bar ? 0.7f : 0.25f));
        g.fillRect(l.x, area.getY(), l.bar ? 2 : 1, area.getHeight());
    }
    g.setColour(theme::dim(theme::green));
    g.drawRect(area, 1);
    for (const auto& n : roll.sung) { // behind: as it was sung
        const auto r = at(n.r);
        g.setColour(theme::lavender.withAlpha(0.35f));
        g.fillRect(r);
        g.setColour(theme::lavender.withAlpha(0.8f));
        g.drawRect(r, 1);
    }
    for (const auto& n : roll.notes) {
        const auto r = at(n.r);
        g.setColour(colour_);
        g.fillRect(r);
        if (r.getHeight() >= 11 && r.getWidth() >= 26) {
            text(g, str(ui::note_name(n.note)), r.withTrimmedLeft(4), theme::background,
                 std::min(14.0f, static_cast<float>(r.getHeight())));
        }
    }
}

void HumPanel::paintOverChildren(juce::Graphics& g)
{
    if (!learning()) {
        return;
    }
    for (std::size_t i = 0; i < ui::hum_ctl_count; ++i) {
        const auto c = static_cast<ui::HumCtl>(i);
        const std::string name(ui::hum_action_name(c));
        const auto r = at(ui::hum_ctl_rect(layout_, c));
        g.setColour(learn_->marked() == name ? theme::lavender : theme::dim(theme::lavender));
        g.drawRect(r, learn_->marked() == name ? 3 : 1);
        const auto tag = mapping_ != nullptr ? ui::learned_tag(*mapping_, name) : std::nullopt;
        const juce::String label = tag ? str(*tag) : juce::String("+ LEARN");
        const int w = std::min(r.getWidth() - 4, 7 * label.length() + 6);
        const juce::Rectangle<int> box(r.getRight() - w - 2, r.getBottom() - 15, w, 13);
        if (tag) {
            g.setColour(theme::lavender);
            g.fillRect(box);
            text(g, label, box, theme::background, 10.0f, juce::Justification::centred);
        } else {
            theme::unlearned_tag(g, box, label);
        }
    }
}

} // namespace pun::app
