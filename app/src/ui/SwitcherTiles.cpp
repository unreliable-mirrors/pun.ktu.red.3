#include "SwitcherTiles.h"

#include "TextCache.h"
#include "Theme.h"

#include <algorithm>
#include <string>

namespace pun::app {

namespace {

// The learn tag at a tile's bottom right, and the 3 px frame of the one
// waiting for a MIDI control (as the other parts', 0052, 0070).
void learn_box(juce::Graphics& g, juce::Rectangle<int> r, const juce::String& tag, bool target)
{
    if (target) {
        g.setColour(theme::lavender);
        g.drawRect(r, 3);
    }
    const juce::String label = tag.isNotEmpty() ? tag : juce::String("+ LEARN");
    const int w = std::min(r.getWidth() - 4, 7 * label.length() + 6);
    const juce::Rectangle<int> box(r.getRight() - w - 2, r.getBottom() - 15, w, 13);
    g.setFont(theme::font(10.0f));
    g.setColour(tag.isNotEmpty() ? theme::lavender : theme::background);
    g.fillRect(box);
    if (tag.isEmpty()) {
        g.setColour(theme::lavender);
        theme::dashed_frame(g, box.toFloat(), 2.0f, 2.0f);
    }
    text_cache::draw(g, label, box, juce::Justification::centred, false,
                     tag.isNotEmpty() ? theme::background : theme::lavender);
}

} // namespace

SwitcherTiles::SwitcherTiles()
{
    setWantsKeyboardFocus(false);
    setMouseClickGrabsKeyboardFocus(false);
}

void SwitcherTiles::set(const Look& look)
{
    Look next = look;
    next.learn = learn_ != nullptr && learn_->on();
    next.learn_target = -1;
    next.tags = {};
    if (next.learn) {
        for (std::size_t i = 0; i < ui::tab_count; ++i) {
            const auto action = ui::tab_action_name(static_cast<ui::Tab>(i));
            if (learn_->target() == action) {
                next.learn_target = static_cast<int>(i);
            }
            if (mapping_ != nullptr) {
                if (const auto tag = ui::learned_tag(*mapping_, action)) {
                    next.tags[i] = juce::String(*tag);
                }
            }
        }
    }
    if (!(next == look_)) {
        look_ = std::move(next);
        repaint();
    }
}

std::optional<ui::Tab> SwitcherTiles::tab_at(juce::Point<int> p) const noexcept
{
    for (std::size_t i = 0; i < ui::tab_count; ++i) {
        if (look_.tiles[i].contains(p)) {
            return static_cast<ui::Tab>(i);
        }
    }
    return std::nullopt;
}

void SwitcherTiles::mouseDown(const juce::MouseEvent& e)
{
    if (e.mods.isPopupMenu()) {
        return;
    }
    const auto tab = tab_at(e.getPosition());
    if (!tab) {
        return;
    }
    if (learn_ != nullptr && learn_->on()) {
        // MIDI learn: the tap picks the tab's action; the tab doesn't change.
        learn_->select(ui::tab_action_name(*tab));
        set(look_); // the target frame moves
        return;
    }
    pressed_ = tab;
    if (on_press) {
        on_press(*tab);
    }
}

void SwitcherTiles::mouseUp(const juce::MouseEvent&)
{
    if (const auto tab = pressed_) {
        pressed_.reset();
        if (on_release) {
            on_release(*tab);
        }
    }
}

void SwitcherTiles::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    for (std::size_t i = 0; i < ui::tab_count; ++i) {
        const auto tile = look_.tiles[i];
        const bool shown = static_cast<std::size_t>(look_.shown) == i;
        const bool latched = static_cast<std::size_t>(look_.latched) == i;
        const juce::String key = "F" + juce::String(static_cast<int>(i) + 1);
        if (shown && !look_.peeking) {
            g.setColour(theme::green);
            g.fillRect(tile);
            g.setColour(theme::background); // text on a solid fill
        } else if (shown) {
            // A peek: dashed frame, not latched.
            g.setColour(theme::green);
            theme::dashed_frame(g, tile.toFloat().reduced(0.5f), 4.0f, 3.0f); // filled, not stroked (issue #96)
        } else {
            theme::draw_frame(g, tile, latched ? theme::green : theme::dim(theme::green));
            g.setColour(latched ? theme::green : theme::dim(theme::green));
        }
        const juce::Colour ink = shown && !look_.peeking ? theme::background
                                 : shown || latched     ? theme::green
                                                        : theme::dim(theme::green);
        auto area = tile.reduced(6, 4);
        if (look_.folded) {
            g.setFont(theme::font(14.0f));
            text_cache::draw(g, key, area, juce::Justification::centred, false, ink);
        } else {
            g.setFont(theme::font(13.0f));
            text_cache::draw(g, key, area.removeFromTop(16), juce::Justification::topLeft, false, ink);
            g.setFont(theme::font(15.0f));
            text_cache::draw_fitted(g, look_.names[i], area, juce::Justification::topLeft, 2, 0.0f, ink);
        }
        if (look_.learn) {
            learn_box(g, tile, look_.tags[i], look_.learn_target == static_cast<int>(i));
        }
    }
}

} // namespace pun::app
