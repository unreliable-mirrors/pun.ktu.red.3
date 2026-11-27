#include "SoundPicker.h"

#include "TextCache.h"
#include "Theme.h"

#include <pun/ui/shape_controls.hpp>
#include <pun/ui/sound_in.hpp>

#include <algorithm>

namespace pun::app {

namespace {

juce::String str(std::string_view s)
{
    return juce::String(juce::CharPointer_UTF8(s.data()), s.size());
}

juce::Rectangle<int> to_juce(const ui::Rect& r)
{
    return {r.x, r.y, r.w, r.h};
}

void text(juce::Graphics& g, const juce::String& s, juce::Rectangle<int> r, juce::Colour c, float size,
          juce::Justification just = juce::Justification::centredLeft)
{
    g.setFont(theme::font(size));
    text_cache::draw(g, s, r, just, true, c);
}

// ◀ or ▶ as a filled triangle (no glyph needed).
void arrow(juce::Graphics& g, juce::Rectangle<int> r, bool right, juce::Colour c)
{
    const auto box = r.toFloat().withSizeKeepingCentre(22.0f, 26.0f);
    juce::Path p;
    if (right) {
        p.addTriangle(box.getX(), box.getY(), box.getRight(), box.getCentreY(), box.getX(), box.getBottom());
    } else {
        p.addTriangle(box.getRight(), box.getY(), box.getX(), box.getCentreY(), box.getRight(), box.getBottom());
    }
    g.setColour(c);
    g.fillPath(p);
}

} // namespace

SoundPickerPanel::SoundPickerPanel(ui::ViewModel& model) : model_(model)
{
    setOpaque(true);
    setWantsKeyboardFocus(false); // the instrument keys keep playing
    setMouseClickGrabsKeyboardFocus(false);
}

void SoundPickerPanel::set_library(const std::vector<ui::FactorySound>* library)
{
    picker_.set_library(library);
    relayout();
}

void SoundPickerPanel::set_mapping(const engine::Mapping* mapping)
{
    mapping_ = mapping;
    repaint();
}

juce::String SoundPickerPanel::learn_tag(const std::string& action) const
{
    if (mapping_ != nullptr) {
        if (const auto tag = ui::learned_tag(*mapping_, action)) {
            return str(*tag);
        }
    }
    return {};
}

std::string SoundPickerPanel::action_of(Button b)
{
    if (b == Button::save) {
        return ui::shape_action_name(ui::ShapeCtl::save_sound); // issue #194: SAVE SOUND is one action
    }
    using K = ui::SoundActionKind;
    return ui::sound_action_name({b == Button::prev ? K::sounds_prev : K::sounds_next});
}

void SoundPickerPanel::open(std::size_t track, std::string own_name, const std::string& shown_name)
{
    picker_.open(track, model_.track_sound(track), std::move(own_name), shown_name);
    line_ = "TAP A SOUND: IT LOADS AT ONCE";
    line_warn_ = false;
    relayout();
    setVisible(true);
    toFront(false);
    repaint();
}

void SoundPickerPanel::done()
{
    if (!picker_.is_open()) {
        return;
    }
    picker_.close();
    setVisible(false);
    if (on_close) {
        on_close();
    }
}

void SoundPickerPanel::undo()
{
    if (!picker_.is_open()) {
        return;
    }
    const std::size_t t = picker_.track();
    if (picker_.loaded()) {
        // Exactly as before the picker opened: the sound, both chains, the bank.
        (void)model_.apply_track_sound(t, picker_.before());
        if (on_rename) {
            on_rename(t, picker_.before_name());
        }
    }
    picker_.close();
    setVisible(false);
    if (on_close) {
        on_close();
    }
}

void SoundPickerPanel::load(std::size_t index)
{
    const auto& lib = picker_.library();
    if (index >= lib.size()) {
        return;
    }
    apply(lib[index]);
}

bool SoundPickerPanel::load_saved(const ui::FactorySound& sound)
{
    if (!picker_.is_open()) {
        return false;
    }
    picker_.pick_saved();
    apply(sound);
    return true;
}

void SoundPickerPanel::apply(const ui::FactorySound& sound)
{
    const std::size_t t = picker_.track();
    ui::TrackSound base = model_.track_sound(t);
    base.modulators = picker_.release(std::move(base.modulators)); // the last sound's slots are free again
    const auto plan = ui::plan_factory_sound(sound, t, base);
    (void)model_.apply_track_sound(t, plan.sound);
    picker_.set_slots(plan.slots);
    if (on_rename) {
        on_rename(t, sound.name);
    }
    if (plan.dropped > 0) {
        line_ = str(ui::modulators_dropped_text(sound, plan.dropped));
        line_warn_ = true;
        if (post_message) {
            post_message(line_, ui::MessageKind::failure);
        }
    } else {
        line_ = str(sound.name) + " LOADED";
        line_warn_ = false;
    }
    relayout();
    repaint();
}

void SoundPickerPanel::step(int direction)
{
    if (const auto i = picker_.step(direction)) {
        load(*i);
    }
}

void SoundPickerPanel::pick_shown(std::size_t place)
{
    const auto list = picker_.shown();
    if (place < list.size()) {
        if (const auto i = picker_.pick(list[place])) {
            load(*i);
        }
    }
}

void SoundPickerPanel::show_family(ui::SoundFamily family)
{
    if (family != picker_.family()) {
        picker_.show_family(family);
        relayout();
        repaint();
    }
}

void SoundPickerPanel::tick(double, bool sound_block_shown)
{
    if (picker_.is_open() && (model_.state().selected != picker_.track() || !sound_block_shown)) {
        done(); // another track, or SCENES: what is loaded stays
    }
}

void SoundPickerPanel::resized()
{
    relayout();
}

void SoundPickerPanel::relayout()
{
    layout_ = ui::layout_sound_picker(getWidth(), getHeight(), picker_.shown().size());
}

juce::Rectangle<int> SoundPickerPanel::tab_bounds(ui::SoundFamily family) const
{
    return to_juce(layout_.tabs[static_cast<std::size_t>(family)]);
}

juce::Rectangle<int> SoundPickerPanel::tile_bounds(std::size_t place) const
{
    return place < layout_.tiles.size() ? to_juce(layout_.tiles[place]) : juce::Rectangle<int>();
}

juce::Rectangle<int> SoundPickerPanel::button_bounds(Button b) const
{
    switch (b) {
    case Button::prev: return to_juce(layout_.prev);
    case Button::next: return to_juce(layout_.next);
    case Button::undo: return to_juce(layout_.undo);
    case Button::save: return to_juce(layout_.save);
    case Button::done: break;
    }
    return to_juce(layout_.done);
}

void SoundPickerPanel::mouseDown(const juce::MouseEvent& e)
{
    const auto p = e.getPosition();
    for (const Button b : {Button::prev, Button::next, Button::save}) {
        if (button_bounds(b).contains(p)) {
            if (learning()) {
                learn_->select(action_of(b)); // the next MIDI control binds
                repaint();
            } else if (b == Button::save) {
                if (on_save_sound) {
                    on_save_sound(); // issue #194
                }
            } else {
                step(b == Button::prev ? -1 : 1);
            }
            return;
        }
    }
    if (button_bounds(Button::undo).contains(p)) {
        undo();
        return;
    }
    if (button_bounds(Button::done).contains(p)) {
        done();
        return;
    }
    for (const auto f : ui::sound_families) {
        if (tab_bounds(f).contains(p)) {
            show_family(f);
            return;
        }
    }
    for (std::size_t i = 0; i < layout_.tiles.size(); ++i) {
        if (tile_bounds(i).contains(p)) {
            pick_shown(i);
            return;
        }
    }
}

void SoundPickerPanel::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    theme::draw_frame(g, getLocalBounds(), theme::green);
    const auto& lib = picker_.library();
    const auto chosen = picker_.chosen();

    // The header: SOUNDS, the sound loaded, how it works.
    {
        auto h = to_juce(layout_.header);
        text(g, "SOUNDS", h.removeFromLeft(96), theme::green, 20.0f);
        const juce::String name = chosen && *chosen < lib.size() ? str(lib[*chosen].name) : juce::String("FACTORY");
        text(g, name, h.removeFromLeft(std::min(h.getWidth(), 320)), theme::lavender, 18.0f);
        text(g, "TAP: LOADS AT ONCE   UNDO: AS BEFORE   DONE: KEEP", h, theme::dim(theme::lavender), 12.0f,
             juce::Justification::centredRight);
    }
    // SAVE SOUND (issue #194): the track as a sound of your own.
    {
        const auto r = button_bounds(Button::save);
        g.setColour(theme::lavender);
        g.drawRect(r, 2);
        text(g, "SAVE SOUND", r, theme::lavender, 18.0f, juce::Justification::centred);
        if (learning()) {
            const auto action = action_of(Button::save);
            const auto tag = learn_tag(action);
            if (learn_->marked() == action) {
                g.drawRect(r, 3);
            }
            const auto box = juce::Rectangle<int>(r.getRight() - 64, r.getBottom() - 15, 60, 12);
            g.setColour(tag.isNotEmpty() ? theme::lavender : theme::background);
            g.fillRect(box);
            if (tag.isEmpty()) {
                g.setColour(theme::lavender);
                g.drawRect(box, 1);
            }
            text(g, tag.isNotEmpty() ? tag : juce::String("+ LEARN"), box,
                 tag.isNotEmpty() ? theme::background : theme::lavender, 10.0f, juce::Justification::centred);
        }
    }

    // The families.
    for (const auto f : ui::sound_families) {
        const auto r = tab_bounds(f);
        const bool shown = f == picker_.family();
        const bool has_chosen = chosen && *chosen < lib.size() && lib[*chosen].family == f;
        if (shown) {
            g.setColour(theme::green);
            g.fillRect(r);
        } else {
            g.setColour(has_chosen ? theme::green : theme::dim(theme::green));
            g.drawRect(r, has_chosen ? 2 : 1);
        }
        text(g, str(ui::sound_family_name(f)), r.reduced(8, 0), shown ? theme::background : theme::green, 17.0f,
             juce::Justification::centred);
    }

    // The tiles.
    const auto list = picker_.shown();
    for (std::size_t i = 0; i < list.size() && i < layout_.tiles.size(); ++i) {
        const auto r = tile_bounds(i);
        if (r.isEmpty()) {
            continue;
        }
        const auto& s = lib[list[i]];
        const bool lit = chosen && *chosen == list[i];
        if (lit) {
            g.setColour(theme::green);
            g.fillRect(r);
        } else {
            g.setColour(theme::green);
            g.drawRect(r, 1);
        }
        const juce::Colour ink = lit ? theme::background : theme::green;
        auto in = r.reduced(12, 8);
        const float big = r.getHeight() >= 96 ? 24.0f : 19.0f;
        text(g, str(s.name), in.removeFromTop(in.getHeight() * 3 / 5), ink, big, juce::Justification::bottomLeft);
        text(g, str(ui::factory_sound_tags(s)), in, lit ? theme::background : theme::dim(theme::green), 12.0f,
             juce::Justification::topLeft);
    }
    if (list.empty()) {
        text(g, "NO SOUNDS", to_juce(layout_.tiles.empty() ? layout_.line : layout_.tiles.front()),
             theme::dim(theme::green), 16.0f);
    }

    // ◀ ▶, the line, UNDO, DONE.
    for (const Button b : {Button::prev, Button::next}) {
        const auto r = button_bounds(b);
        g.setColour(theme::green);
        g.drawRect(r, 2);
        arrow(g, r, b == Button::next, theme::green);
        if (learning()) {
            const auto tag = learn_tag(action_of(b));
            if (learn_->marked() == action_of(b)) {
                g.setColour(theme::lavender);
                g.drawRect(r, 3);
            }
            const auto box = juce::Rectangle<int>(r.getRight() - 64, r.getBottom() - 17, 60, 13);
            g.setColour(tag.isNotEmpty() ? theme::lavender : theme::background);
            g.fillRect(box);
            if (tag.isEmpty()) {
                g.setColour(theme::lavender);
                g.drawRect(box, 1);
            }
            text(g, tag.isNotEmpty() ? tag : juce::String("+ LEARN"), box,
                 tag.isNotEmpty() ? theme::background : theme::lavender, 10.0f, juce::Justification::centred);
        }
    }
    text(g, line_, to_juce(layout_.line).reduced(8, 0), line_warn_ ? theme::lavender : theme::green, 16.0f);
    {
        const auto r = button_bounds(Button::undo);
        const juce::Colour c = picker_.loaded() ? theme::lavender : theme::dim(theme::lavender);
        g.setColour(c);
        g.drawRect(r, 2);
        text(g, "UNDO", r, c, 20.0f, juce::Justification::centred);
    }
    {
        const auto r = button_bounds(Button::done);
        g.setColour(theme::green);
        g.fillRect(r);
        text(g, "DONE", r, theme::background, 20.0f, juce::Justification::centred);
    }
}

} // namespace pun::app
