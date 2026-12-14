// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "TrackFx.h"

#include "Modulators.h"
#include "TextCache.h"
#include "Theme.h"

#include <pun/engine/chop_effect.hpp>
#include <pun/engine/delay_effect.hpp>
#include <pun/ui/mod_brackets.hpp>
#include <pun/ui/rate_source.hpp>

#include <algorithm>
#include <cmath>

namespace pun::app {

namespace {

using engine::EffectType;
using ui::EndCtl;
using ui::TfxCtlKind;
using Mode = ui::TrackFxUi::Mode;
using Kind = TfxPart::Kind;

juce::String str(const std::string& s)
{
    return juce::String(juce::CharPointer_UTF8(s.data()), s.size());
}

juce::String str(std::string_view s)
{
    return juce::String(juce::CharPointer_UTF8(s.data()), s.size());
}

// Issue #177 (ADR 0203): silenced by another track's solo (dimmed, never red).
bool solo_silenced(const ui::ViewModel::TrackFxView& v) noexcept
{
    return v.any_solo && !v.solo && !v.channel.mute;
}

juce::Rectangle<int> to_juce(const ui::Rect& r)
{
    return {r.x, r.y, r.w, r.h};
}

void no_focus(juce::Component& c)
{
    c.setWantsKeyboardFocus(false);
    c.setMouseClickGrabsKeyboardFocus(false);
}

void place(juce::Component& c, const ui::Rect& r, bool visible)
{
    c.setBounds(to_juce(r));
    c.setVisible(visible && !r.empty());
}

// A 1 px dashed frame of filled rectangles (no path stroking: cheap on every
// renderer).
void dashed_rect(juce::Graphics& g, juce::Rectangle<int> r, int on, int off)
{
    juce::RectangleList<int> dashes;
    for (int x = r.getX(); x < r.getRight(); x += on + off) {
        const int w = std::min(on, r.getRight() - x);
        dashes.addWithoutMerging({x, r.getY(), w, 1});
        dashes.addWithoutMerging({x, r.getBottom() - 1, w, 1});
    }
    for (int y = r.getY() + on + off; y < r.getBottom() - 1; y += on + off) {
        const int h = std::min(on, r.getBottom() - 1 - y);
        dashes.addWithoutMerging({r.getX(), y, 1, h});
        dashes.addWithoutMerging({r.getRight() - 1, y, 1, h});
    }
    g.fillRectList(dashes);
}

// The learn tag at a part's bottom right, and the 3 px frame of the one
// waiting for a MIDI control (as the MIDI FX row's, 0052).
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
        g.drawRect(box, 1);
    }
    text_cache::draw(g, label, box, juce::Justification::centred, false,
                     tag.isNotEmpty() ? theme::background : theme::lavender);
}

// A curve through 0..1 values across `r` (1 the top).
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

// AUTOPAN's picture (issue #215): the line's ends and height in a picture
// part's bounds (under the caption, inside the frame, room for L and R).
struct PanLine {
    float x0 = 0.0f;
    float x1 = 0.0f;
    float cy = 0.0f;
    [[nodiscard]] float at(float pos) const noexcept { return 0.5f * (x0 + x1) + 0.5f * (x1 - x0) * pos; }
};
constexpr float pan_dot = 18.0f; // the dot's diameter

PanLine pan_line(juce::Rectangle<int> r)
{
    r.removeFromTop(16); // the caption
    const auto box = r.reduced(3).toFloat();
    return {box.getX() + 22.0f, box.getRight() - 22.0f, box.getCentreY()};
}

juce::Rectangle<int> pan_dot_bounds(juce::Rectangle<int> r, float pos)
{
    const auto l = pan_line(r);
    const float x = l.at(std::clamp(pos, -1.0f, 1.0f));
    return juce::Rectangle<float>(x - pan_dot / 2.0f, l.cy - pan_dot / 2.0f, pan_dot, pan_dot).getSmallestIntegerContainer().expanded(2);
}

// The line, its centre and ends, L and R, and DEPTH's swing as a dim bar.
void draw_pan_line(juce::Graphics& g, juce::Rectangle<int> r, float reach, juce::Colour c)
{
    const auto l = pan_line(r);
    auto box = r.withTrimmedTop(16).reduced(3);
    g.setFont(theme::font(14.0f));
    text_cache::draw(g, "L", box.removeFromLeft(16), juce::Justification::centred, false, c);
    text_cache::draw(g, "R", box.removeFromRight(16), juce::Justification::centred, false, c);
    const float half = 0.5f * (l.x1 - l.x0);
    const float cx = 0.5f * (l.x0 + l.x1);
    g.setColour(theme::dim(c));
    g.fillRect(juce::Rectangle<float>(cx - half * reach, l.cy - 5.0f, 2.0f * half * reach, 10.0f));
    g.setColour(c);
    g.fillRect(juce::Rectangle<float>(l.x0, l.cy - 1.0f, l.x1 - l.x0, 2.0f));
    g.fillRect(juce::Rectangle<float>(cx - 1.0f, l.cy - 9.0f, 2.0f, 18.0f));
    g.fillRect(juce::Rectangle<float>(l.x0 - 1.0f, l.cy - 6.0f, 2.0f, 12.0f));
    g.fillRect(juce::Rectangle<float>(l.x1 - 1.0f, l.cy - 6.0f, 2.0f, 12.0f));
}

void draw_picture(juce::Graphics& g, const ui::FxPicture& pic, juce::Rectangle<int> r, juce::Colour c)
{
    const auto whole = r;
    g.setFont(theme::font(11.0f));
    text_cache::draw(g, str(pic.caption), r.removeFromTop(14), juce::Justification::centredLeft, true, c);
    r.removeFromTop(2);
    g.setColour(theme::dim(c));
    g.drawRect(r, 1);
    if (pic.pan_line) {
        draw_pan_line(g, whole, pic.reach, c);
        return; // the dot is drawn live over it (paint_picture_live)
    }
    const auto box = r.reduced(3).toFloat();
    // REVERB (issue #220): dim guides, then explicit polylines.
    g.setColour(theme::dim(c));
    for (const float y : pic.guides) {
        g.fillRect(juce::Rectangle<float>(box.getX(), box.getBottom() - box.getHeight() * y, box.getWidth(), 1.0f));
    }
    const auto polyline = [&](const std::vector<std::array<float, 2>>& pts) {
        juce::Path p;
        for (std::size_t i = 0; i < pts.size(); ++i) {
            const float x = box.getX() + box.getWidth() * pts[i][0];
            const float y = box.getBottom() - box.getHeight() * pts[i][1];
            if (i == 0) {
                p.startNewSubPath(x, y);
            } else {
                p.lineTo(x, y);
            }
        }
        return p;
    };
    if (!pic.dashed.empty()) {
        juce::Path dashed;
        const float dashes[] = {4.0f, 3.0f};
        juce::PathStrokeType(1.5f).createDashedStroke(dashed, polyline(pic.dashed), dashes, 2);
        g.setColour(c);
        g.fillPath(dashed);
    }
    if (!pic.solid.empty()) {
        g.setColour(c);
        g.strokePath(polyline(pic.solid), juce::PathStrokeType(2.0f));
    }
    // DELAY (issue #220): the taps as bars at even steps after the input's
    // edge (the left axis), PING's right side as dashed outlines.
    if (!pic.taps.empty()) {
        const auto area = box.reduced(4.0f, 2.0f).toNearestInt();
        g.setColour(theme::dim(c));
        g.fillRect(area.getX(), area.getY(), 1, area.getHeight());
        g.fillRect(area.getX(), area.getBottom() - 1, area.getWidth(), 1);
        const int n = static_cast<int>(pic.taps.size());
        const int bar = std::clamp(area.getWidth() / (2 * n + 2), 4, 12);
        const float step = static_cast<float>(area.getWidth() - bar - 2) / static_cast<float>(n);
        for (int i = 0; i < n; ++i) {
            const int h = juce::roundToInt(std::clamp(pic.taps[static_cast<std::size_t>(i)], 0.0f, 1.0f) *
                                           static_cast<float>(area.getHeight() - 1));
            if (h <= 0) {
                continue;
            }
            const juce::Rectangle<int> b(area.getX() + juce::roundToInt(step * static_cast<float>(i + 1)) - bar / 2 + 1,
                                         area.getBottom() - 1 - h, bar, h);
            g.setColour(c);
            if (pic.taps_ping && i % 2 == 1) {
                dashed_rect(g, b, 3, 2); // the second, fourth, ... repeat: the right side
            } else {
                g.fillRect(b);
            }
        }
    }
    if (!pic.grid_x.empty()) {
        // EQ (issue #228): the log axis's 100 Hz / 1 kHz / 10 kHz lines (and CHOP's beats, issue #338). The
        // track's POST spectrum goes here, faint behind the curve (#225).
        g.setColour(theme::dim(c).withMultipliedAlpha(0.6f));
        for (const float x : pic.grid_x) {
            g.fillRect(juce::Rectangle<float>(box.getX() + box.getWidth() * x, box.getY(), 1.0f, box.getHeight()));
        }
    }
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
    // EQ's bands (issue #228): a dot on the curve at each, ringed in the background.
    constexpr float dot_d = 9.0f;
    for (const auto& d : pic.dots) {
        const juce::Point<float> at(box.getX() + box.getWidth() * d[0], box.getBottom() - box.getHeight() * d[1]);
        const auto e = juce::Rectangle<float>(dot_d, dot_d).withCentre(at);
        g.setColour(theme::background);
        g.fillEllipse(e.expanded(2.0f));
        g.setColour(c);
        g.fillEllipse(e);
    }
}

// The levels of a vertical segment meter: `segs` segments, the top two red
// above 0 dB.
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

// A slot's 8-segment output meter, the 8th red above 0 dB.
void segment_meter(juce::Graphics& g, juce::Rectangle<int> bar, const ui::SegmentMeter& m, juce::Colour lit_ink,
                   juce::Colour unlit)
{
    const int w = std::max(2, (bar.getWidth() - 7 * 2) / 8);
    for (int k = 0; k < 8; ++k) {
        const juce::Rectangle<int> seg(bar.getX() + k * (w + 2), bar.getY(), w, bar.getHeight());
        const bool lit = k < 7 ? k < m.lit : m.over;
        if (lit) {
            g.setColour(k == 7 ? theme::alarm : lit_ink);
            g.fillRect(seg);
        } else {
            g.setColour(k == 7 ? theme::dim(theme::alarm).withMultipliedAlpha(0.6f) : unlit);
            g.drawRect(seg, 1);
        }
    }
}

// Issue #230 (ADR 0266): a picked head's arrow, lavender; dotted (and at
// half strength) where it can't move, at the chain's ends.
void move_arrow(juce::Graphics& g, juce::Rectangle<int> box, bool left, bool can)
{
    const auto ink = can ? theme::lavender : theme::lavender.withMultipliedAlpha(0.5f);
    g.setColour(ink);
    if (can) {
        g.drawRect(box, 1);
    } else {
        theme::dashed_frame(g, box.toFloat().reduced(0.5f), 2.0f, 2.0f);
    }
    const auto c = box.getCentre().toFloat();
    juce::Path p;
    if (left) {
        p.addTriangle(c.x - 6.0f, c.y, c.x + 6.0f, c.y - 8.0f, c.x + 6.0f, c.y + 8.0f);
    } else {
        p.addTriangle(c.x + 6.0f, c.y, c.x - 6.0f, c.y - 8.0f, c.x - 6.0f, c.y + 8.0f);
    }
    g.fillPath(p);
}

constexpr int toast_h = 44;      // the note and UNDO MOVE (issue #230)
constexpr int toast_undo_w = 112;
constexpr float toast_font = 13.0f;

juce::String slot_label(std::size_t slot, EffectType type)
{
    return juce::String(static_cast<int>(slot) + 1).paddedLeft('0', 2) + " " + str(ui::track_fx_name(type));
}

// Issue #257: a head's live readout, COMP's "GR -4.5"; a GATE's light (issue
// #336: "OPEN", "CLOSED").
juce::String head_readout(const ui::TrackFxSlotLook& l)
{
    return str(l.gate != ui::GateLight::none ? ui::gate_light_text(l.gate)
                                             : ui::fx_gr_text(static_cast<float>(l.gr_tenths) / 10.0f));
}

// CHOP's steps on a head (issue #338): the pattern playing, small, with a
// mark under the step sounding.
void mini_steps(juce::Graphics& g, juce::Rectangle<int> r, const ui::ChopView& v, juce::Colour ink)
{
    const int n = static_cast<int>(ui::chop_steps);
    const int pitch = r.getWidth() / n;
    if (pitch < 2 || r.getHeight() < 4) {
        return;
    }
    const auto bars = r.withTrimmedBottom(3);
    for (int i = 0; i < n; ++i) {
        const auto k = static_cast<std::size_t>(i);
        const int x = r.getX() + i * pitch;
        g.setColour(ink.withMultipliedAlpha(!v.used(k) ? 0.15f : v.plays(k) ? 1.0f : 0.3f));
        g.fillRect(x, v.plays(k) ? bars.getY() : bars.getBottom() - 2, pitch - 1, v.plays(k) ? bars.getHeight() : 2);
        if (i == v.step) {
            g.setColour(ink);
            g.fillRect(x - 1, r.getBottom() - 2, pitch + 1, 2);
        }
    }
}

juce::String dot_j()
{
    return juce::String(juce::CharPointer_UTF8(" · "));
}

// A channel end knob's value (its ValueSpec's units) in a track's view.
float end_value(const ui::ViewModel::TrackFxView& v, EndCtl ctl)
{
    const auto& cp = v.comp.params;
    const auto p = [&](engine::CompParam c) { return cp[static_cast<std::size_t>(c)]; };
    switch (ctl) {
    case EndCtl::comp_thresh: return p(engine::CompParam::threshold);
    case EndCtl::comp_ratio: return p(engine::CompParam::ratio);
    case EndCtl::comp_makeup: return v.comp.auto_makeup ? v.comp.makeup_applied_db : p(engine::CompParam::makeup);
    case EndCtl::comp_attack: return p(engine::CompParam::attack);
    case EndCtl::comp_release: return p(engine::CompParam::release);
    case EndCtl::comp_knee: return p(engine::CompParam::knee);
    case EndCtl::level: return ui::db_knob(v.channel.level_db);
    case EndCtl::pan: return v.channel.pan * 100.0f;
    case EndCtl::count: break;
    }
    return 0.0f;
}

} // namespace

// ---------------------------------------------------------------------------
// TfxPart

TfxPart::TfxPart(TrackFxComponent& owner, Kind kind, int index) : owner_(owner), kind_(kind), index_(index)
{
    setOpaque(true);
}

void TfxPart::paint(juce::Graphics& g)
{
    if (kind_ != Kind::picture && kind_ != Kind::comp_curve) {
        owner_.paint_part(g, *this);
        return;
    }
    // The live pictures are curves (paths, a dashed one): drawn once into an
    // image per look and size, then drawn as one image (as text_cache does
    // for strings, 0110).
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
    if (kind_ == Kind::picture && owner_.picture_under(*this)) {
        // EQ (issue #225): the track's POST spectrum, live, under the curve's
        // image (drawn on a transparent image for this).
        g.fillAll(theme::background);
        owner_.paint_picture_under(g, *this);
        g.setOpacity(1.0f); // drawImage takes the current colour's alpha
    }
    g.drawImage(image_, getLocalBounds().toFloat());
    if (kind_ == Kind::picture) {
        owner_.paint_picture_live(g, *this); // AUTOPAN's dot (issue #215)
    }
}

void TfxPart::set_look(const juce::String& look)
{
    if (look != look_) {
        look_ = look;
        repaint();
    }
}

void TfxPart::pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release)
{
    owner_.part_released(*this, release, e.getPosition());
}

// ---------------------------------------------------------------------------
// KeyTile (issue #257)

KeyTile::KeyTile()
{
    set_label("Key");
}

void KeyTile::set_key(const juce::String& text, const juce::String& name, juce::Colour colour, bool self)
{
    if (text != text_ || name != name_ || colour != key_colour_ || self != self_) {
        text_ = text;
        name_ = name;
        key_colour_ = colour;
        self_ = self;
        repaint();
    }
}

void KeyTile::pointer_up(const juce::MouseEvent&, ui::PressGesture::Release release)
{
    if (release == ui::PressGesture::Release::tap && on_tap) {
        on_tap();
    }
}

void KeyTile::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    auto tile = draw_label(g, getLocalBounds());
    // SELF in the slot's colour; a key track in its own, as the TRACKS row
    // draws it (dim with the slot).
    const juce::Colour c = self_ ? ink() : (dim() || unavailable() ? theme::dim(key_colour_) : key_colour_);
    auto a = tile.reduced(3, 2);
    if (!self_) {
        g.setColour(c);
        g.fillRect(a.removeFromBottom(5)); // the key track's colour at the foot
        a.removeFromBottom(1);
    }
    const bool named = name_.isNotEmpty() && a.getHeight() >= 34;
    auto top = named ? a.removeFromTop(a.getHeight() - 13) : a;
    g.setFont(theme::font(15.0f));
    text_cache::draw_fitted(g, text_, top, juce::Justification::centred, 1, 0.6f, c);
    if (named) {
        g.setFont(theme::font(10.0f));
        text_cache::draw_fitted(g, name_, a, juce::Justification::centred, 1, 0.6f, c);
    }
    draw_border(g, tile, false);
}

// ---------------------------------------------------------------------------
// ChopGrid (issue #338)

ChopGrid::ChopGrid(int rows) : rows_(rows)
{
    setOpaque(true);
}

void ChopGrid::resized()
{
    grid_ = ui::layout_chop_grid({0, 0, getWidth(), getHeight()}, rows_);
    repaint();
}

void ChopGrid::show(const ui::ChopView& view, bool live)
{
    if (view == view_ && live == live_) {
        return;
    }
    const auto was = view_;
    const bool all = live != live_ || was.modulated != view.modulated || was.loop != view.loop ||
                     was.beat_steps != view.beat_steps;
    view_ = view;
    live_ = live;
    if (all) {
        repaint();
        return;
    }
    for (std::size_t k = 0; k < ui::chop_steps; ++k) {
        const int i = static_cast<int>(k);
        if (was.owns(k) != view.owns(k) || was.plays(k) != view.plays(k) || (was.step == i) != (view.step == i)) {
            repaint(to_juce(grid_.cell[k]));
        }
    }
}

void ChopGrid::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    if (grid_.empty()) {
        return;
    }
    const auto clip = g.getClipBounds();
    for (std::size_t k = 0; k < ui::chop_steps; ++k) {
        const auto cell = to_juce(grid_.cell[k]);
        if (!clip.intersects(cell.getUnion(to_juce(grid_.tick[k])))) {
            continue;
        }
        const bool used = view_.used(k);
        // A step that is on, one that is off; faint past the loop's end.
        const auto fill = [&](juce::Rectangle<int> r, juce::Colour c, bool on) {
            if (on) {
                g.setColour(c.withMultipliedAlpha(!used ? 0.22f : live_ ? 1.0f : 0.4f));
                g.fillRect(r);
            } else {
                g.setColour(c.withMultipliedAlpha(!used ? 0.15f : live_ ? 0.45f : 0.25f));
                g.drawRect(r, 1);
            }
        };
        auto body = cell;
        if (view_.modulated) {
            // The player's own along the top, the one playing under it.
            fill(body.removeFromTop(std::max(10, cell.getHeight() / 4)), colour(), view_.owns(k));
            body.removeFromTop(2);
        }
        fill(body, view_.modulated ? theme::lavender : colour(), view_.plays(k));
        if (view_.step == static_cast<int>(k)) {
            g.setColour(theme::green);
            if (view_.plays(k)) {
                g.fillRect(body);
            } else {
                g.drawRect(body, 3);
            }
        }
        if (view_.on_beat(k)) {
            g.setColour(colour().withMultipliedAlpha(!used ? 0.22f : live_ ? 1.0f : 0.4f));
            g.fillRect(to_juce(grid_.tick[k]));
        }
        if (cell.getWidth() >= ui::chop::wide_w) {
            g.setFont(theme::font(12.0f));
            const auto ink = view_.plays(k) && used && live_ ? theme::background : theme::dim(colour());
            text_cache::draw(g, juce::String(static_cast<int>(k) + 1), body.reduced(5, 4).removeFromTop(14),
                             juce::Justification::centredLeft, false, ink);
        }
    }
}

void ChopGrid::pointer_down(const juce::MouseEvent& e)
{
    if (grid_.paint && on_steps) {
        on_steps(painter_.press(grid_, view_.own, e.getPosition().x, e.getPosition().y));
    }
}

void ChopGrid::pointer_drag(const juce::MouseEvent& e)
{
    if (painter_.down() && on_steps) {
        on_steps(painter_.drag(grid_, view_.own, e.getPosition().x, e.getPosition().y));
    }
}

void ChopGrid::pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release)
{
    if (painter_.down()) {
        if (release == ui::PressGesture::Release::drag) {
            pointer_drag(e); // where it was let go
        }
        painter_.release();
    } else if (release == ui::PressGesture::Release::tap && on_open) {
        on_open();
    }
}

// ---------------------------------------------------------------------------
// The tab

TrackFxComponent::TrackFxComponent(ui::ViewModel& model) : model_(model), colour_(theme::green)
{
    no_focus(*this);
    setOpaque(true);
    const auto make = [this](Kind kind, int index = 0) {
        auto p = std::make_unique<TfxPart>(*this, kind, index);
        addChildComponent(*p);
        return p;
    };
    chain_ = make(Kind::chain);
    info_ = make(Kind::info);
    height_tile_ = make(Kind::height);
    for (std::size_t i = 0; i < ui::track_fx_slots; ++i) {
        slots_[i] = make(Kind::slot, static_cast<int>(i));
        slots_[i]->on_edit = [this, i] { part_long_pressed(*slots_[i]); };
        pictures_[i] = make(Kind::picture, static_cast<int>(i));
        pictures_[i]->setInterceptsMouseClicks(false, false);
        gates_[i] = make(Kind::gate, static_cast<int>(i)); // issue #336
        gates_[i]->setInterceptsMouseClicks(false, false);
        chop_grids_[i] = std::make_unique<ChopGrid>(2); // issue #338
        chop_grids_[i]->set_colour(colour_);
        chop_grids_[i]->on_steps = [this, i](std::uint16_t steps) { set_steps(i, steps); };
        chop_grids_[i]->on_open = [this, i] { open_steps(i); };
        addChildComponent(*chop_grids_[i]);
    }
    page_tile_ = make(Kind::page);
    peek_title_ = make(Kind::peek_title);
    for (std::size_t i = 0; i < ui::track_fx_slots; ++i) {
        peeks_[i] = make(Kind::peek, static_cast<int>(i));
        peeks_[i]->on_edit = [this, i] { part_long_pressed(*peeks_[i]); };
        strip_heads_[i] = make(Kind::strip_head, static_cast<int>(i));
    }
    for (std::size_t k = 0; k < strip_text_.size(); ++k) {
        strip_text_[k] = make(Kind::strip_text, static_cast<int>(k));
        strip_text_[k]->setInterceptsMouseClicks(false, false);
    }
    add_title_ = make(Kind::add_title);
    for (std::size_t k = 0; k < picks_.size(); ++k) {
        picks_[k] = make(Kind::pick, static_cast<int>(k));
    }
    cancel_ = make(Kind::cancel);
    comp_on_ = make(Kind::comp_on);
    comp_head_ = make(Kind::comp_head);
    comp_gr_ = make(Kind::comp_gr);
    comp_curve_ = make(Kind::comp_curve);
    meter_ = make(Kind::meter);
    clip_ = make(Kind::clip);
    history_ = make(Kind::history);
    mute_solo_ = make(Kind::mute_solo);
    cue_ = make(Kind::cue);
    master_ = make(Kind::master);
    for (auto* p : {info_.get(), comp_head_.get(), comp_gr_.get(), comp_curve_.get(), history_.get()}) {
        p->setInterceptsMouseClicks(false, false);
    }
    // Issue #225: VIEW, the spectrum with its heads and PRE / POST over it.
    view_tile_ = make(Kind::view);
    spectrum_ = std::make_unique<SpectrumView>();
    spectrum_->set_frame_colour(colour_);
    addChildComponent(*spectrum_);
    for (std::size_t i = 0; i < ui::track_fx_slots; ++i) {
        spec_heads_[i] = make(Kind::spec_head, static_cast<int>(i));
    }
    spec_taps_ = make(Kind::spec_taps);
    // Issue #230: the note after a move (taps go through it) and UNDO MOVE.
    move_note_ = make(Kind::move_note);
    move_note_->setInterceptsMouseClicks(false, false);
    move_undo_ = make(Kind::move_undo);
    // Issue #231: + ADD's PASTE, the picked slot's COPY and PASTE.
    paste_add_ = make(Kind::paste_add);
    pick_copy_ = make(Kind::pick_copy);
    pick_paste_ = make(Kind::pick_paste);
    // Issue #257: a COMP's KEY list.
    key_title_ = make(Kind::key_title);
    key_title_->setInterceptsMouseClicks(false, false);
    for (std::size_t k = 0; k < key_options_.size(); ++k) {
        key_options_[k] = make(Kind::key_option, static_cast<int>(k));
    }
    // Issue #338: a CHOP's big steps, the patterns over them.
    steps_title_ = make(Kind::steps_title);
    steps_title_->setInterceptsMouseClicks(false, false);
    for (std::size_t k = 0; k < steps_patterns_.size(); ++k) {
        steps_patterns_[k] = make(Kind::steps_pattern, static_cast<int>(k));
    }
    big_steps_ = std::make_unique<ChopGrid>(1);
    big_steps_->set_colour(colour_);
    big_steps_->on_steps = [this](std::uint16_t steps) { set_steps(ui_.strip_slot(), steps); };
    addChildComponent(*big_steps_);

    // The channel end's knobs.
    for (std::size_t c = 0; c < ui::end_ctl_count; ++c) {
        const auto ctl = static_cast<EndCtl>(c);
        const auto spec = ui::end_ctl_value_spec(ctl);
        std::unique_ptr<ValueControl> knob;
        if (ctl == EndCtl::level) {
            knob = std::make_unique<SliderKnob>(str(ui::end_ctl_label(ctl)), spec, 0.0f, SliderKnob::Orientation::vertical);
            static_cast<SliderKnob&>(*knob).set_notch(ui::to_normal(spec, 0.0f));
        } else if (ctl == EndCtl::pan) {
            knob = std::make_unique<SliderKnob>(str(ui::end_ctl_label(ctl)), spec, 0.0f, SliderKnob::Orientation::horizontal);
        } else {
            knob = std::make_unique<TileKnob>(str(ui::end_ctl_label(ctl)), spec, spec.def);
        }
        knob->set_format([ctl](float v) {
            const auto t = ui::end_ctl_value_text(ctl, v);
            return t ? str(*t) : str(ui::format_value(ui::end_ctl_value_spec(ctl), v));
        });
        knob->on_change = [this, ctl](float v) { set_end_value(track(), ctl, v); };
        {
            ui::TrackFxAction a{ui::TrackFxAction::Kind::end_knob};
            a.knob = ctl;
            knob->set_knob_action(ui::track_fx_action_name(a)); // issue #131
        }
        addChildComponent(*knob);
        end_[c] = std::move(knob);
    }
    {
        const auto spec = ui::end_ctl_value_spec(EndCtl::level);
        level_folded_ = std::make_unique<SliderKnob>("Level", spec, 0.0f, SliderKnob::Orientation::horizontal);
        level_folded_->set_notch(ui::to_normal(spec, 0.0f));
        level_folded_->set_format([](float v) { return str(*ui::end_ctl_value_text(EndCtl::level, v)); });
        level_folded_->on_change = [this](float v) { set_end_value(track(), EndCtl::level, v); };
        ui::TrackFxAction a{ui::TrackFxAction::Kind::end_knob};
        a.knob = EndCtl::level;
        level_folded_->set_knob_action(ui::track_fx_action_name(a)); // issue #131
        addChildComponent(*level_folded_);
    }
    comp_auto_ = std::make_unique<ChoiceTile>("Auto", juce::StringArray{"OFF", "ON"});
    comp_auto_->on_change = [this](int index) {
        (void)model_.set_track_comp_auto(track(), index == 1);
        after_change();
    };
    addChildComponent(*comp_auto_);

    juce::StringArray actions;
    for (std::size_t a = 0; a < ui::track_fx_edit_count; ++a) {
        actions.add(str(ui::track_fx_edit_name(static_cast<ui::TrackFxEdit>(a)))); // COPY, PASTE: issue #231
    }
    strip_.set_actions(actions);
    strip_.on_action = [this](int a) { edit_action(a); };
    strip_.on_delete = [this] {
        if (model_.remove_track_fx(track(), ui_.strip_slot())) {
            ui_.removed();
        }
        after_change();
    };
    strip_.on_done = [this] {
        ui_.back();
        after_change();
    };
    addChildComponent(strip_);
}

TrackFxComponent::~TrackFxComponent()
{
    release_spectrum(); // the view model outlives the frame
}

TfxPart& TrackFxComponent::part(Kind kind, int index) noexcept
{
    const auto i = static_cast<std::size_t>(std::clamp(index, 0, static_cast<int>(ui::track_fx_slots) - 1));
    switch (kind) {
    case Kind::chain: return *chain_;
    case Kind::info: return *info_;
    case Kind::height: return *height_tile_;
    case Kind::slot: return *slots_[i];
    case Kind::picture: return *pictures_[i];
    case Kind::gate: return *gates_[i];
    case Kind::page: return *page_tile_;
    case Kind::peek: return *peeks_[i];
    case Kind::peek_title: return *peek_title_;
    case Kind::strip_head: return *strip_heads_[i];
    case Kind::strip_text: return *strip_text_[static_cast<std::size_t>(std::clamp(index, 0, 1))];
    case Kind::pick: return *picks_[static_cast<std::size_t>(std::clamp(index, 0, static_cast<int>(picks_.size()) - 1))];
    case Kind::cancel: return *cancel_;
    case Kind::add_title: return *add_title_;
    case Kind::comp_on: return *comp_on_;
    case Kind::comp_head: return *comp_head_;
    case Kind::comp_gr: return *comp_gr_;
    case Kind::comp_curve: return *comp_curve_;
    case Kind::meter: return *meter_;
    case Kind::clip: return *clip_;
    case Kind::history: return *history_;
    case Kind::mute_solo: return *mute_solo_;
    case Kind::cue: return *cue_;
    case Kind::view: return *view_tile_;
    case Kind::spec_head: return *spec_heads_[i];
    case Kind::spec_taps: return *spec_taps_;
    case Kind::move_note: return *move_note_;
    case Kind::move_undo: return *move_undo_;
    case Kind::paste_add: return *paste_add_;
    case Kind::pick_copy: return *pick_copy_;
    case Kind::pick_paste: return *pick_paste_;
    case Kind::key_title: return *key_title_; // issue #257
    case Kind::key_option: return *key_options_[static_cast<std::size_t>(std::clamp(index, 0, static_cast<int>(key_options_.size()) - 1))];
    case Kind::steps_title: return *steps_title_; // issue #338
    case Kind::steps_pattern: return *steps_patterns_[static_cast<std::size_t>(std::clamp(index, 0, static_cast<int>(steps_patterns_.size()) - 1))];
    case Kind::master: break;
    }
    return *master_;
}

Control* TrackFxComponent::slot_control(std::size_t slot, std::size_t ctl) const noexcept
{
    if (slot >= ui::track_fx_slots || ctl >= slot_controls_[slot].controls.size()) {
        return nullptr;
    }
    return slot_controls_[slot].controls[ctl].get();
}

Control* TrackFxComponent::end_control(EndCtl ctl) const noexcept
{
    if (ctl == EndCtl::level && height_ == ui::BottomHeight::folded) {
        return level_folded_.get();
    }
    return static_cast<std::size_t>(ctl) < end_.size() ? end_[static_cast<std::size_t>(ctl)].get() : nullptr;
}

std::size_t TrackFxComponent::track() const noexcept
{
    const auto t = view().track;
    return t < ui::max_tracks ? t : model_.state().selected;
}

void TrackFxComponent::set_mapping(const engine::Mapping* mapping)
{
    mapping_ = mapping;
    learn_key_.clear();
}

void TrackFxComponent::set_colour(juce::Colour colour)
{
    if (colour == colour_) {
        return;
    }
    colour_ = colour;
    for (auto& sc : slot_controls_) {
        for (auto& c : sc.controls) {
            c->set_colour(colour);
        }
    }
    for (auto& k : end_) {
        k->set_colour(colour);
    }
    for (auto& c : chop_grids_) {
        c->set_colour(colour); // issue #338
    }
    big_steps_->set_colour(colour);
    for (Control* c : std::initializer_list<Control*>{level_folded_.get(), comp_auto_.get(), &strip_.done_button(),
                                                       &strip_.delete_button()}) {
        c->set_colour(colour);
    }
    spectrum_->set_frame_colour(colour); // issue #225
    laid_key_.clear(); // the strip takes the colour again
    repaint();
    if (isVisible()) {
        after_change();
    }
}

void TrackFxComponent::set_height(ui::BottomHeight height)
{
    if (height != height_) {
        height_ = height;
        laid_key_.clear();
        if (isVisible()) {
            after_change();
        }
    }
}

void TrackFxComponent::set_track_label(const juce::String& label)
{
    if (label != track_label_) {
        track_label_ = label;
        info_->set_look({}); // the info line repaints with the look below
    }
}

void TrackFxComponent::show_demo(const ui::TrackFxDemo& demo)
{
    ui_.show(demo.page * ui::track_fx_page_slots); // issue #219
    if (demo.clipboard) {
        // Issue #231: a DELAY at FB 50%, Mix 40% on the clipboard.
        auto s = ui::track_fx_defaults(*demo.clipboard);
        if (s.type == EffectType::delay) {
            s.params.values[engine::DelayEffect::feedback] = 0.5f;
            s.mix = 0.4f;
        }
        clipboard_ = ui::TrackFxClip{s, {}};
        demo_paste_ = demo.paste_at;
    }
    demo_chops_ = demo.chops; // issue #338
    if (demo.mode == Mode::steps) {
        ui_.open_steps(demo.strip);
    } else if (demo.mode == Mode::key) {
        ui_.open_key(demo.strip); // issue #257: a COMP's KEY list
    } else if (demo.mode == Mode::add) {
        ui_.tap_add(demo.strip);
    } else if (demo.mode == Mode::edit || demo.mode == Mode::replace) {
        ui_.long_press(demo.strip);
        if (demo.mode == Mode::replace) {
            ui_.replace();
        }
    }
    if (demo.spectrum) { // issue #225
        ui_.set_view(ui::TrackFxUi::View::spectrum);
        ui_.set_pre(demo.pre);
    }
    after_change();
    if (demo.readout_hz) {
        spectrum_->set_readout(ui::spectrum_x(*demo.readout_hz));
    }
    if (demo.pick) { // issue #230: picked (and moved) on the first tick, at the height set; held
        demo_pick_ = std::pair<std::size_t, int>{*demo.pick, demo.pick_moves};
    }
}

void TrackFxComponent::visibilityChanged()
{
    if (isVisible()) {
        after_change();
    }
    update_spectrum(); // hidden: the taps go
}

// ---------------------------------------------------------------------------
// Per frame

void TrackFxComponent::tick(std::uint32_t dirty, double now_ms)
{
    now_ms_ = now_ms;
    // Issue #230: the pick's 5 s, the flash's 1.2 s, the note's and UNDO's
    // 5 s (learning, the pick and UNDO wait; the demo's stay, its flash too).
    if (demo_pick_) {
        const auto [slot, moves] = *demo_pick_;
        demo_pick_.reset();
        demo_hold_ = true;
        if (folded()) {
            ui_.touched(slot);
        } else {
            (void)ui_.pick(slot, view().chain, now_ms_);
        }
        for (int k = 0; k < moves; ++k) {
            (void)move_fx(+1);
        }
        demo_flash_ = ui_.move_flash();
    }
    if (demo_paste_) { // issue #231: pasted on the first tick; the note, UNDO and the flash held
        const auto slot = *demo_paste_;
        demo_paste_.reset();
        demo_hold_ = true;
        (void)paste_fx(slot);
        demo_flash_ = ui_.move_flash();
    }
    (void)ui_.expire(now_ms, learning() || demo_hold_);
    if (demo_flash_) {
        ui_.flash(*demo_flash_, now_ms);
    }
    for (std::size_t i = 0; i < flash_.size(); ++i) {
        if (flash_[i].isNotEmpty() && now_ms >= flash_until_[i]) {
            flash_[i].clear(); // the peek head's own line again (issue #219)
        }
    }
    if (isVisible()) {
        after_change();
    }
    update_pan_dots(now_ms);
    update_spectrum();
    if ((dirty & ui::dirty_spectrum) != 0) {
        // Issue #225: the curves moved (about 30 times a second).
        if (spectrum_->isShowing()) {
            spectrum_->changed(); // its image made again here, not in the paint
        }
        for (std::size_t i = 0; i < ui::track_fx_slots; ++i) {
            if (pictures_[i]->isShowing() && picture_under(*pictures_[i])) {
                pictures_[i]->repaint();
            }
        }
    }
}

bool TrackFxComponent::spectrum_shown() const noexcept
{
    return height_ != ui::BottomHeight::folded && ui_.view() == ui::TrackFxUi::View::spectrum &&
           ui_.mode() == Mode::slots;
}

bool TrackFxComponent::eq_picture_shown() const noexcept
{
    const auto& v = view();
    for (std::size_t i = 0; i < ui::track_fx_slots; ++i) {
        if (pictures_[i]->isVisible() && v.chain.slots[i].type == EffectType::eq) {
            return true;
        }
    }
    return false;
}

void TrackFxComponent::update_spectrum()
{
    // Issue #225 (ADR 0255, 0262): want the shown track's PRE / POST only
    // while they show; a new track is unwant + want.
    const auto want = ui::track_fx_spectrum_wants(isShowing(), height_, ui_, eq_picture_shown());
    const auto t = track();
    if (want != held_ || t != held_track_) {
        auto& taps = model_.spectrum();
        const bool moved = t != held_track_;
        if (held_.post && (!want.post || moved)) {
            taps.unwant(engine::AnalysisPoint::track_post, held_track_);
            held_.post = false;
        }
        if (held_.pre && (!want.pre || moved)) {
            taps.unwant(engine::AnalysisPoint::track_pre, held_track_);
            held_.pre = false;
        }
        held_track_ = t;
        if (want.post && !held_.post) {
            held_.post = taps.want(engine::AnalysisPoint::track_post, t); // false: 8 taps in use, again next frame
        }
        if (want.pre && !held_.pre) {
            held_.pre = taps.want(engine::AnalysisPoint::track_pre, t);
        }
    }
    // The spectrum's curves: the tap chosen filled, at 400 the other dashed.
    const auto& taps = model_.spectrum();
    const bool pre = ui_.pre();
    const bool grown = height_ == ui::BottomHeight::grown;
    const auto* filled = taps.find(pre ? engine::AnalysisPoint::track_pre : engine::AnalysisPoint::track_post, held_track_);
    const auto* dashed = grown ? taps.find(pre ? engine::AnalysisPoint::track_post : engine::AnalysisPoint::track_pre,
                                           held_track_)
                               : nullptr;
    if (!spectrum_shown()) {
        filled = nullptr;
        dashed = nullptr;
    }
    // The filled one first: it is the readout's (the dashed one drawn over
    // its fill, under nothing else).
    std::vector<SpectrumView::Curve> curves;
    if (filled != nullptr) {
        SpectrumView::Curve f;
        f.analyzer = filled;
        f.colour = colour_;
        f.filled = true;
        f.peak = true;
        curves.push_back(f);
        if (dashed != nullptr) {
            SpectrumView::Curve d;
            d.analyzer = dashed;
            d.colour = colour_.withAlpha(0.8f);
            d.dashed = true;
            curves.push_back(d);
        }
    }
    spectrum_->set_curves(std::move(curves));
    spectrum_->set_caption(str(ui::track_fx_spectrum_label(track_label_.toStdString(), pre, grown)), colour_);
}

void TrackFxComponent::release_spectrum()
{
    auto& taps = model_.spectrum();
    if (held_.post) {
        taps.unwant(engine::AnalysisPoint::track_post, held_track_);
    }
    if (held_.pre) {
        taps.unwant(engine::AnalysisPoint::track_pre, held_track_);
    }
    held_ = {};
    if (spectrum_ != nullptr) {
        spectrum_->set_curves({});
    }
}

bool TrackFxComponent::picture_under(const TfxPart& part) const noexcept
{
    const auto i = static_cast<std::size_t>(part.index());
    return part.kind() == Kind::picture && i < ui::track_fx_slots && view().chain.slots[i].type == EffectType::eq;
}

void TrackFxComponent::paint_picture_under(juce::Graphics& g, const TfxPart& part) const
{
    // Issue #225 (ADR 0250, 0255): the track's POST faintly behind EQ's
    // curve, in the box draw_picture draws the curve in.
    const auto* a = model_.spectrum().find(engine::AnalysisPoint::track_post, held_track_);
    if (a == nullptr || !held_.post) {
        return;
    }
    auto r = part.getLocalBounds();
    r.removeFromTop(16);
    const auto s = view().chain.slots[static_cast<std::size_t>(part.index()) % ui::track_fx_slots];
    const auto ink = s.on && !view().chain.bypass ? colour_ : theme::dim(colour_);
    draw_spectrum_fill(g, *a, r.reduced(3).toFloat(), ink.withMultipliedAlpha(0.2f));
}

void TrackFxComponent::update_pan_dots(double now_ms)
{
    // AUTOPAN (issue #215): where each slot's sound is now, from its settings
    // and the grid's beat (FREE: this clock's cycles); only the dot's old and
    // new squares repaint, the line stays the cached image.
    const double dt = last_tick_ms_ >= 0.0 ? std::clamp((now_ms - last_tick_ms_) / 1000.0, 0.0, 0.25) : 0.0;
    last_tick_ms_ = now_ms;
    const auto& v = view();
    const double beat = model_.grid_beat_position();
    const auto& mods = model_.modulators();
    for (std::size_t i = 0; i < ui::track_fx_slots; ++i) {
        const auto& s = v.chain.slots[i];
        if (s.type == EffectType::tremolo && ui::track_fx_rate_mod(s) && pictures_[i]->isShowing()) {
            // Issue #305: the source's trace moved on (30 Hz).
            const auto rev = mods.traces[s.rate_source % engine::modulator_count].revision();
            if (rev != trace_drawn_[i]) {
                trace_drawn_[i] = rev;
                pictures_[i]->repaint();
            }
        }
        if (s.type != EffectType::autopan) {
            free_cycles_[i] = 0.0;
            pan_pos_[i] = 0.0f;
            continue;
        }
        free_cycles_[i] += ui::autopan_free_hz(s) * dt;
        // Off or bypassed it doesn't move the sound: the dot rests in the centre.
        const bool live = s.on && !v.chain.bypass;
        pan_pos_[i] = live ? ui::autopan_position(s, beat, free_cycles_[i], ui::track_fx_seed(v.track, i),
                                                  ui::rate_source_output(mods, s.rate_source))
                           : 0.0f;
        auto& p = *pictures_[i];
        if (!p.isShowing()) {
            dot_drawn_[i] = {};
            continue;
        }
        const auto r = pan_dot_bounds(p.getLocalBounds(), pan_pos_[i]);
        if (r != dot_drawn_[i]) {
            p.repaint(dot_drawn_[i].isEmpty() ? r : dot_drawn_[i].getUnion(r));
            dot_drawn_[i] = r;
        }
    }
}

void TrackFxComponent::paint_picture_live(juce::Graphics& g, const TfxPart& part) const
{
    const auto i = static_cast<std::size_t>(part.index());
    const auto& v = view();
    if (i >= ui::track_fx_slots) {
        return;
    }
    const auto& s = v.chain.slots[i];
    const auto ink = s.on && !v.chain.bypass ? colour_ : theme::dim(colour_);
    if (s.type == EffectType::tremolo && ui::track_fx_rate_mod(s)) {
        // Issue #305: the level, from the source's trace: 100% at the top, 0%
        // down by Depth, in the box draw_picture draws its curves in.
        const auto& mods = model_.modulators();
        const auto pic = ui::track_fx_picture(s, 2, 120.0, v.sample_rate, mods.settings);
        if (pic.mod_trace) {
            constexpr int thick = 2;
            auto box = part.getLocalBounds().withTrimmedTop(16).reduced(3);
            box.setHeight(thick + juce::roundToInt(pic.reach * static_cast<float>(box.getHeight() - thick)));
            draw_trace(g, mods.traces[s.rate_source % engine::modulator_count], box,
                       shown_pick() == i ? theme::dim(colour_) : ink, thick);
        }
        return;
    }
    if (s.type != EffectType::autopan) {
        return;
    }
    const auto dot = pan_dot_bounds(part.getLocalBounds(), pan_pos_[i]).toFloat().reduced(2.0f);
    g.setColour(theme::background);
    g.fillEllipse(dot.expanded(2.0f)); // a ring of background: the dot stands off the line
    g.setColour(ink);
    g.fillEllipse(dot);
}

std::string TrackFxComponent::rate_key(const engine::FxSlotStatus& slot) const
{
    if (!engine::effect_has_rate_source(slot.type)) {
        return {};
    }
    return ui::track_fx_rate_mod(slot) ? ui::rate_source_text(slot.rate_source, model_.modulators().settings)
                                       : std::to_string(ui::track_fx_rate_mode(slot));
}

engine::FxSlotStatus TrackFxComponent::picture_slot(std::size_t slot) const
{
    auto s = view().chain.slots[slot % ui::track_fx_slots];
    const auto& sc = slot_controls_[slot % ui::track_fx_slots];
    if ((s.type != EffectType::eq && s.type != EffectType::chop) || sc.type != s.type) {
        return s;
    }
    // EQ (issue #228), CHOP (issue #338): the curve follows modulation, each tile's value after
    // it as its brackets show it (the bracket driver, ~30 Hz).
    const auto specs = ui::track_fx_controls(s.type);
    for (std::size_t k = 0; k < sc.controls.size() && k < specs.size(); ++k) {
        if (specs[k].kind != TfxCtlKind::tile) {
            continue;
        }
        const auto* knob = static_cast<const ValueControl*>(sc.controls[k].get());
        const auto& mod = knob->mod_brackets();
        if (!mod.value) {
            continue;
        }
        for (const auto& [p, value] : ui::track_fx_set_value(s, k, ui::from_normal(knob->spec(), *mod.value))) {
            if (p == ui::mix_index) {
                s.mix = value;
            } else if (p < s.params.values.size()) {
                s.params.values[p] = value;
            }
        }
    }
    return s;
}

void TrackFxComponent::after_change()
{
    const auto& v = view();
    // Issue #230: another track: the pick, the last touched, the note and
    // UNDO are the other track's; folded, nothing is picked.
    if (track() != moves_track_) {
        moves_track_ = track();
        ui_.forget_moves();
    }
    if (folded()) {
        ui_.end_pick();
    }
    ui_.validate(v.chain);
    if (ui_.mode() == Mode::slots) {
        note_.clear(); // the strip's note lasts while it is open
    }
    juce::String key;
    key << getWidth() << "x" << static_cast<int>(height_) << "|" << static_cast<int>(ui_.mode()) << "|"
        << static_cast<int>(ui_.strip_slot()) << "|" << static_cast<int>(colour_.getARGB()) << "|p"
        << static_cast<int>(ui_.page()) << "|v" << static_cast<int>(ui_.view()) << "|k"
        << (ui_.picked() ? static_cast<int>(*ui_.picked()) : -1) << "|c" << static_cast<int>(clip_type());
    if (ui_.view() != last_view_) {
        last_view_ = ui_.view();
        spectrum_->set_readout(std::nullopt); // issue #225: the readout goes when the view changes
    }
    for (const auto& s : v.chain.slots) {
        key << "|" << static_cast<int>(s.type);
    }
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

void TrackFxComponent::resized()
{
    laid_key_.clear();
    if (isVisible()) {
        after_change();
    }
}

void TrackFxComponent::rebuild_slot(std::size_t slot)
{
    auto& sc = slot_controls_[slot];
    for (auto& c : sc.controls) {
        removeChildComponent(c.get());
    }
    sc.controls.clear();
    sc.shown.clear();
    sc.type = view().chain.slots[slot].type;
    const auto specs = ui::track_fx_controls(sc.type);
    for (std::size_t i = 0; i < specs.size(); ++i) {
        const auto& s = specs[i];
        std::unique_ptr<Control> c;
        if (is_key_ctl(sc.type, i)) {
            // Issue #257: COMP's and GATE's KEY, a tap opens its list (SELF and the tracks).
            auto tile = std::make_unique<KeyTile>();
            tile->on_tap = [this, slot] {
                ui_.touched(slot);
                ui_.open_key(slot);
                after_change();
            };
            c = std::move(tile);
        } else if (s.kind == TfxCtlKind::choice) {
            juce::StringArray choices;
            for (const auto& ch : ui::track_fx_ctl_choices(sc.type, i)) {
                choices.add(str(ch));
            }
            auto tile = std::make_unique<ChoiceTile>(str(s.label), choices);
            tile->on_change = [this, slot, i](int index) {
                write(track(), slot, ui::track_fx_set_choice(view().chain.slots[slot], i, index));
                after_change();
            };
            c = std::move(tile);
        } else {
            const bool pattern = sc.type == EffectType::chop && s.key == "pattern";
            auto knob = std::make_unique<TileKnob>(str(s.label), ui::track_fx_ctl_value_spec(view().chain.slots[slot], i), 0.0f);
            knob->on_change = [this, slot, i](float value) {
                write(track(), slot, ui::track_fx_set_value(view().chain.slots[slot], i, value));
                after_change();
            };
            if (pattern) {
                knob->on_tap = [this, slot] { open_steps(slot); }; // issue #338
            }
            knob->set_format([this, slot, i, pattern, k = knob.get()](float value) {
                const auto& st = view().chain.slots[slot];
                if (pattern && k->getWidth() < 56) {
                    return str(ui::chop_pattern_short(juce::roundToInt(value))); // "TRESI" at 44 px
                }
                if (const auto t = ui::track_fx_value_text(st, i, value, view().sample_rate, model_.modulators().settings)) {
                    return str(ui::fit_tile_text(*t, k->getWidth())); // EQ's "+4.5 DB" reads "+4.5" at 44 px
                }
                return str(ui::format_value(ui::track_fx_ctl_value_spec(st, i), value));
            });
            ui::TrackFxAction a{ui::TrackFxAction::Kind::fx_control};
            a.slot = slot;
            a.key = std::string(s.key);
            knob->set_knob_action(ui::track_fx_action_name(a)); // issue #131
            c = std::move(knob);
        }
        c->set_colour(colour_);
        c->setInterceptsMouseClicks(!learning(), !learning());
        addChildComponent(*c);
        sc.controls.push_back(std::move(c));
    }
    sc.shown.assign(sc.controls.size(), ui::TfxCtlState{-1, -1.0e9f, false});
    // The strip stays on top.
    strip_.toFront(false);
}

void TrackFxComponent::apply_layout()
{
    const auto& v = view();
    layout_ = ui::layout_track_fx(getWidth(), height_, ui_.page());
    strip_layout_ = ui::layout_track_fx_strip(layout_);
    const bool folded = height_ == ui::BottomHeight::folded;
    const bool grown = height_ == ui::BottomHeight::grown;
    if (folded && (ui_.mode() == Mode::key || ui_.mode() == Mode::steps)) {
        ui_.back(); // issue #257: no KEY list folded (its tile is not shown), nor big steps (issue #338)
    }
    const auto mode = ui_.mode();
    const bool slots = mode == Mode::slots;
    const bool add = mode == Mode::add || mode == Mode::replace;
    const bool edit = mode == Mode::edit;
    const bool key = mode == Mode::key; // issue #257: a COMP's KEY list
    const bool steps = mode == Mode::steps; // issue #338: a CHOP's big steps
    // Issue #225: SPECTRUM in the slots' and the peek's place; the end stays.
    const bool spec = slots && !folded && ui_.view() == ui::TrackFxUi::View::spectrum;
    const bool slot_view = slots && !spec;
    spec_layout_ = ui::layout_track_fx_spectrum(layout_);

    place(*chain_, layout_.chain, true);
    place(*info_, layout_.info, !folded);
    place(*height_tile_, layout_.height_tile, true);
    place(*page_tile_, layout_.page_tile, !folded); // issue #219
    place(*view_tile_, layout_.view, !folded);     // issue #225
    place(*spectrum_, spec_layout_.plot, spec);
    place(*spec_taps_, spec_layout_.taps(), spec);
    spec_taps_->toFront(false);
    spectrum_->set_right_margin(spec_layout_.plot.right() - spec_layout_.pre.x + 4);
    for (std::size_t i = 0; i < ui::track_fx_slots; ++i) {
        place(*spec_heads_[i], spec_layout_.heads[i], spec);
    }

    // Issue #338: a CHOP's big steps, the whole height.
    steps_layout_ = ui::layout_track_fx_steps(layout_);
    for (std::size_t i = 0; i < ui::track_fx_slots; ++i) {
        const auto type = v.chain.slots[i].type;
        if (type != slot_controls_[i].type) {
            rebuild_slot(i);
        }
        auto& sc = slot_controls_[i];
        // The full slot on the page shown (folded: every head); nothing for the hidden page's.
        const bool shown = !layout_.slots[i].empty();
        sc.layout = ui::layout_track_fx_slot(layout_.slots[i], type, height_);
        const bool filled = type != EffectType::none;
        ui::Rect head = layout_.slots[i];
        if (filled) {
            head.h = sc.layout.on.h;
        }
        place(*slots_[i], head, slot_view && shown);
        const auto specs = ui::track_fx_controls(type);
        for (std::size_t k = 0; k < sc.controls.size() && k < specs.size(); ++k) {
            // Issue #338: a CHOP's tiles under its big steps while they are open.
            const bool under = steps && i == ui_.strip_slot() && k < steps_layout_.controls.size();
            const auto& at = under ? steps_layout_.controls[k] : sc.layout.controls[k];
            place(*sc.controls[k], at, under || (slot_view && !folded && shown));
            // DELAY's and REVERB's tiles (issue #220) go compact only where the
            // label doesn't fit ("Freeze" in a 44 px tile, not in an 81 px one).
            const int lw = at.w;
            const bool compact =
                !specs[k].compact.empty() &&
                (ui::track_fx_grid_columns(type) > 0
                     ? text_cache::width(theme::font(14.0f), str(specs[k].label)) > static_cast<float>(lw - 2)
                     : lw < 100);
            sc.controls[k]->set_label(str(compact ? specs[k].compact : specs[k].label));
        }
        place(*pictures_[i], sc.layout.picture, slot_view && grown && filled && shown);
        place(*gates_[i], sc.layout.gate, slot_view && !folded && filled && shown); // issue #336: a GATE's light
        place(*chop_grids_[i], sc.layout.steps, slot_view && !folded && filled && shown); // issue #338
        // The peek: the hidden page's heads (issue #219).
        place(*peeks_[i], layout_.peek_heads[i], slot_view && !folded);
        place(*strip_heads_[i], strip_layout_.heads[i], !slots && !key && !steps && !folded);
    }
    place(*peek_title_, layout_.peek_title, slot_view && !folded);
    // Issue #231 (ADR 0271): COPY and PASTE over the picked slot's dimmed tiles.
    {
        const auto pk = shown_pick();
        const auto pb = pk ? ui::layout_track_fx_pick_buttons(layout_.slots[*pk]) : ui::TrackFxPickButtons{};
        place(*pick_copy_, pb.copy, pk.has_value());
        place(*pick_paste_, pb.paste, pk.has_value());
        pick_copy_->toFront(false);
        pick_paste_->toFront(false);
    }

    // The add and edit strips: across the slots, the peek and the channel end,
    // the 8 heads under them (folded: 56 of the row's 64 px, no heads).
    const auto& bar = strip_layout_.bar;
    // Issue #231: + ADD (not REPLACE) shows PASTE first while the clipboard holds an effect.
    const bool paste = mode == Mode::add && clipboard_.has_value();
    add_layout_ = ui::layout_track_fx_add(bar, paste);
    place(*add_title_, add_layout_.title, add);
    place(*paste_add_, add_layout_.paste, paste);
    for (std::size_t k = 0; k < picks_.size(); ++k) {
        place(*picks_[k], add_layout_.types[k], add);
    }
    // Issue #257: the KEY list in the add strip's room, the hint under it.
    key_layout_ = ui::layout_track_fx_key(strip_layout_);
    place(*key_title_, key_layout_.title, key);
    // COMP's 17 (SELF and the tracks), GATE's 18 (DRY too).
    const auto options = key ? ui::fx_key_options(v.chain.slots[ui_.strip_slot()].type, row(), track()).size() : 0;
    for (std::size_t k = 0; k < key_options_.size(); ++k) {
        place(*key_options_[k], key_layout_.options[k], k < options);
    }
    // Issue #338: CANCEL's button says DONE over the big steps.
    place(*steps_title_, steps_layout_.title, steps);
    for (std::size_t k = 0; k < steps_patterns_.size(); ++k) {
        place(*steps_patterns_[k], steps_layout_.patterns[k], steps);
    }
    place(*big_steps_, steps_layout_.steps, steps);
    place(*cancel_, steps ? steps_layout_.done : key ? key_layout_.cancel : add_layout_.cancel, add || key || steps);
    place(*strip_text_[0], key ? key_layout_.hint : strip_layout_.hint, !slots && !steps && !folded);
    place(*strip_text_[1], strip_layout_.note, !slots && !key && !steps && !folded);
    if (edit) {
        const auto slot = ui_.strip_slot();
        strip_.set_target(slot_label(slot, v.chain.slots[slot].type), colour_);
        const auto available = ui::track_fx_edit_available(v.chain, slot, clip_type());
        const auto details = ui::track_fx_edit_details(v.chain, slot, clip_type());
        for (std::size_t a = 0; a < ui::track_fx_edit_count; ++a) {
            if (auto* b = strip_.action(static_cast<int>(a))) {
                b->set_text(str(ui::track_fx_edit_name(static_cast<ui::TrackFxEdit>(a), clip_type()))); // PASTE DELAY
                b->set_unavailable(str(available[a]));
                b->set_detail(str(details[a])); // issue #219: where it goes
            }
        }
    }
    place(strip_, bar, edit);
    strip_.resized(); // the buttons as wide as their details

    // The channel end.
    place(*comp_on_, layout_.comp_on, slots);
    place(*comp_head_, layout_.comp_head, slots);
    place(*comp_gr_, layout_.comp_gr, slots);
    place(*comp_curve_, layout_.comp_curve, slots && grown);
    place(*meter_, layout_.meter, slots);
    place(*clip_, layout_.clip, slots && !folded);
    place(*history_, layout_.history, slots && grown);
    place(*mute_solo_, layout_.mute_solo, slots);
    place(*cue_, layout_.cue, slots);
    place(*master_, layout_.master, slots && grown);
    for (std::size_t c = 0; c < ui::end_ctl_count; ++c) {
        place(*end_[c], layout_.ctl[c], slots && !folded);
        // Whole labels from 56 px; "Thr", "Atk" on a 44 px tile.
        end_[c]->set_label(str(ui::end_ctl_label(static_cast<EndCtl>(c), layout_.ctl[c].w < 56)));
    }
    place(*level_folded_, layout_.ctl[static_cast<std::size_t>(EndCtl::level)], slots && folded);
    place(*comp_auto_, layout_.comp_auto, slots && !folded);
    build_hits();
    apply_learn_mode(); // issue #230: the picked slot's tiles take no touches (and back)
    repaint();
}

juce::String TrackFxComponent::look_of(const TfxPart& part) const
{
    const auto& v = view();
    const auto t = track();
    const auto& tv = model_.state().tracks[t % ui::max_tracks];
    juce::String k;
    k << static_cast<int>(colour_.getARGB()) << "|" << part.getWidth() << "x" << part.getHeight() << "|";
    switch (part.kind()) {
    case Kind::chain: k << (v.chain.bypass ? "bypass" : "on") << static_cast<int>(ui::track_fx_count(v.chain)); break;
    case Kind::info: k << track_label_ << static_cast<int>(ui::track_fx_count(v.chain)); break;
    case Kind::height: k << static_cast<int>(height_); break;
    case Kind::view: k << static_cast<int>(ui_.view()) << static_cast<int>(height_); break; // issue #225
    case Kind::spec_taps: k << (ui_.pre() ? "pre" : "post"); break;
    case Kind::slot:
    case Kind::peek:
    case Kind::spec_head:
    case Kind::strip_head: {
        const auto i = static_cast<std::size_t>(part.index());
        const auto& l = looks_[i];
        k << static_cast<int>(part.kind()) << (l.empty ? "empty" : "fx") << "|" << str(l.name) << "|" << str(l.summary) << "|"
          << (l.on ? 1 : 0) << (l.bypassed ? 1 : 0) << "|" << l.meter.lit << (l.meter.over ? "!" : "") << "|"
          << static_cast<int>(ui::track_fx_count(v.chain)) << static_cast<int>(height_);
        if (l.gr) {
            k << "|gr" << l.gr_tenths << static_cast<int>(l.gate); // issue #257: COMP's GR, live; #336: GATE's light
        }
        if (l.chop) { // issue #338: the steps on the head
            k << "|st" << static_cast<int>(l.chop->playing) << "," << l.chop->step << "," << l.chop->loop;
        }
        if (part.kind() == Kind::peek) {
            k << "|" << flash_[i];
        } else if (part.kind() == Kind::slot) {
            k << (shown_pick() == i ? "|picked" : ""); // issue #230: ◂ name ▸
        } else if (part.kind() == Kind::strip_head) {
            k << "|" << static_cast<int>(ui_.mode()) << (ui_.strip_slot() == i ? "sel" : "");
        }
        break;
    }
    case Kind::page: k << static_cast<int>(ui_.page()) << static_cast<int>(height_); break;
    case Kind::peek_title: k << static_cast<int>(ui_.page()); break;
    case Kind::strip_text:
        k << part.index() << "|" << static_cast<int>(ui_.mode()) << static_cast<int>(ui_.strip_slot()) << "|"
          << static_cast<int>(ui::track_fx_count(v.chain)) << "|" << note_;
        break;
    case Kind::gate: { // issue #336: the light, the reduction and its bar in pixels
        const auto& l = looks_[static_cast<std::size_t>(part.index())];
        k << static_cast<int>(l.gate) << "|" << l.gr_tenths << "|"
          << juce::roundToInt(l.gate_fill * static_cast<float>(part.getWidth())) << (shown_pick() == static_cast<std::size_t>(part.index()) ? "p" : "");
        break;
    }
    case Kind::picture: {
        const auto s = picture_slot(static_cast<std::size_t>(part.index()));
        k << static_cast<int>(s.type) << (s.on ? 1 : 0) << (v.chain.bypass ? 1 : 0)
          << (shown_pick() == static_cast<std::size_t>(part.index()) ? "p" : "") << "|" << s.mix << "|" << v.sample_rate;
        for (const float p : s.params.values) {
            k << "," << p;
        }
        k << "|" << str(rate_key(s)); // issue #305: the source, its type and ON
        if (s.type == EffectType::delay) {
            k << "|" << model_.state().transport.tempo_bpm; // issue #220: the caption's synced ms
        }
        if (s.type == EffectType::chop) { // issue #338: the steps exactly; the edges' length, the bars
            k << "|" << static_cast<int>(engine::ChopEffect::user_steps_of(s.params)) << "|"
              << model_.state().transport.tempo_bpm << "|" << static_cast<int>(model_.state().transport.beats_per_bar);
        }
        if (s.type == EffectType::eq) {
            k << "|" << track_label_; // issue #225: "T03 SPECTRUM" in the caption
        }
        break;
    }
    case Kind::move_note: k << toast_text(); break; // issue #230
    case Kind::move_undo: k << (undo_available() ? "on" : "off"); break;
    case Kind::paste_add: // issue #231
    case Kind::pick_copy:
    case Kind::pick_paste: k << static_cast<int>(clip_type()); break;
    case Kind::key_title: // issue #257: the slot, its KEY, the row's names and colours
    case Kind::key_option: {
        const auto slot = ui_.strip_slot();
        k << static_cast<int>(slot) << "|" << ui::fx_key(v.chain.slots[slot % ui::track_fx_slots]) << "|"
          << static_cast<int>(row().serial()) << "," << static_cast<int>(row().count()) << "|" << static_cast<int>(t)
          << "|" << part.index();
        break;
    }
    case Kind::steps_title: // issue #338: the slot, its patterns, the one a modulator has it on
    case Kind::steps_pattern: {
        const auto slot = ui_.strip_slot() % ui::track_fx_slots;
        const auto c = chop_view(slot);
        const auto& params = v.chain.slots[slot].params;
        k << static_cast<int>(slot) << "|" << part.index() << "|" << c.pattern << (c.modulated ? "m" : "") << "|"
          << c.loop << "|" << engine::ChopEffect::pattern_of(params) << "|"
          << static_cast<int>(engine::ChopEffect::user_steps_of(params));
        break;
    }
    case Kind::pick: break;
    case Kind::cancel: k << (ui_.mode() == Mode::steps ? "done" : "cancel"); break;
    case Kind::add_title: k << static_cast<int>(ui_.mode()) << static_cast<int>(ui_.strip_slot())
                            << static_cast<int>(v.chain.slots[ui_.strip_slot()].type); break;
    case Kind::comp_on: k << (v.comp.on ? 1 : 0) << static_cast<int>(height_); break;
    case Kind::comp_head:
        k << str(ui::comp_summary(v.comp)) << "|" << juce::roundToInt(tv.comp_gr_db * 10.0f);
        break;
    case Kind::comp_gr: k << (v.comp.on ? 1 : 0) << juce::roundToInt(std::min(tv.comp_gr_db, 24.0f) * 4.0f); break;
    case Kind::comp_curve:
        k << (v.comp.on ? 1 : 0) << v.comp.makeup_applied_db;
        for (const float p : v.comp.params) {
            k << "," << p;
        }
        break;
    case Kind::meter: {
        const int segs = std::max(6, part.getHeight() / 9) - 2;
        k << juce::roundToInt(ui::meter_fill(tv.out_peak[0]) * static_cast<float>(segs)) << ","
          << juce::roundToInt(ui::meter_fill(tv.out_peak[1]) * static_cast<float>(segs)) << ","
          << (tv.out_peak[0] > 1.0f ? 1 : 0) << (tv.out_peak[1] > 1.0f ? 1 : 0) << (tv.clip_latched ? 1 : 0)
          << (v.channel.mute ? 1 : 0) << (solo_silenced(v) ? 1 : 0);
        if (height_ == ui::BottomHeight::folded) {
            k << str(ui::peak_text(tv.bar_peaks.back()));
        }
        break;
    }
    case Kind::clip: k << (tv.clip_latched ? "clip" : "") << str(ui::peak_text(tv.bar_peaks.back())); break;
    case Kind::history:
        for (const float p : tv.bar_peaks) {
            k << juce::roundToInt(ui::meter_fill(p) * 40.0f) << (p > 1.0f ? "!" : "") << ",";
        }
        break;
    case Kind::mute_solo: k << (v.channel.mute ? 1 : 0) << (v.solo ? 1 : 0) << (solo_silenced(v) ? 1 : 0); break;
    case Kind::cue:
        k << (v.cue ? 1 : 0) << (v.cue_live ? 1 : 0) << (model_.state().outputs.known() && !model_.state().outputs.cue_available() ? 1 : 0);
        break;
    case Kind::master: break;
    }
    return k;
}

void TrackFxComponent::refresh(bool force)
{
    const auto& v = view();
    const auto t = track();
    const auto& tv = model_.state().tracks[t % ui::max_tracks];
    const auto& tracks = row();
    for (std::size_t i = 0; i < ui::track_fx_slots; ++i) {
        // Issue #257: COMP's GR and its KEY by the row's number. GATE's GR
        // (issue #336) is the one now, the moment its light is read.
        const bool gate = v.chain.slots[i].type == EffectType::gate;
        const auto chop = chop_view(i); // issue #338
        looks_[i] = ui::track_fx_slot_look(i, v.chain.slots[i], v.chain.bypass, tv.fx_peak[i], v.sample_rate,
                                           gate ? tv.fx_gr_now_db[i] : tv.fx_gr_db[i], &tracks, t,
                                           model_.modulators().settings, tv.fx_gate_open[i], &chop);
        if (chop_grids_[i]->isVisible() && looks_[i].chop) {
            chop_grids_[i]->show(*looks_[i].chop, looks_[i].on && !looks_[i].bypassed && shown_pick() != i);
        }
    }
    if (const auto& l = looks_[ui_.strip_slot() % ui::track_fx_slots]; big_steps_->isVisible() && l.chop) {
        big_steps_->show(*l.chop, l.on && !l.bypassed);
    }
    for (auto& p : steps_patterns_) {
        if (p->isVisible()) {
            p->set_look(look_of(*p));
        }
    }
    if (steps_title_->isVisible()) {
        steps_title_->set_look(look_of(*steps_title_));
    }
    for (auto& p : key_options_) {
        if (p->isVisible()) {
            p->set_look(look_of(*p));
        }
    }
    if (key_title_->isVisible()) {
        key_title_->set_look(look_of(*key_title_));
    }
    for (auto* p : {chain_.get(), info_.get(), height_tile_.get(), add_title_.get(), comp_on_.get(), comp_head_.get(),
                    comp_gr_.get(), comp_curve_.get(), meter_.get(), clip_.get(), history_.get(), mute_solo_.get(), cue_.get(),
                    master_.get(), cancel_.get(), page_tile_.get(), peek_title_.get(), strip_text_[0].get(),
                    strip_text_[1].get(), view_tile_.get(), spec_taps_.get()}) {
        if (p->isVisible()) {
            p->set_look(look_of(*p));
        }
    }
    for (std::size_t i = 0; i < ui::track_fx_slots; ++i) {
        if (slots_[i]->isVisible()) {
            slots_[i]->set_look(look_of(*slots_[i]));
        }
        if (spec_heads_[i]->isVisible()) {
            spec_heads_[i]->set_look(look_of(*spec_heads_[i])); // issue #225
        }
        if (peeks_[i]->isVisible()) {
            peeks_[i]->set_look(look_of(*peeks_[i]));
        }
        if (strip_heads_[i]->isVisible()) {
            strip_heads_[i]->set_look(look_of(*strip_heads_[i]));
        }
        if (gates_[i]->isVisible()) {
            gates_[i]->set_look(look_of(*gates_[i]));
        }
        if (pictures_[i]->isVisible()) {
            pictures_[i]->set_look(look_of(*pictures_[i]));
        }
    }
    for (auto& p : picks_) {
        if (p->isVisible()) {
            p->set_look(look_of(*p));
        }
    }
    for (auto* p : {paste_add_.get(), pick_copy_.get(), pick_paste_.get()}) { // issue #231
        if (p->isVisible()) {
            p->set_look(look_of(*p));
        }
    }

    // Issue #230: the note and UNDO MOVE, the pick's and the flash's frames.
    place_toast();
    update_frames();

    // The slots' controls.
    const auto picked = shown_pick();
    for (std::size_t i = 0; i < ui::track_fx_slots; ++i) {
        auto& sc = slot_controls_[i];
        const auto& st = v.chain.slots[i];
        const auto specs = ui::track_fx_controls(sc.type);
        const bool dim = !st.on || v.chain.bypass || picked == i; // picked: dim while it moves (issue #230)
        // Issue #305: another Rate Mode or source (or its type, its ON) is
        // another range or text, also where the value is the same number.
        auto rate = rate_key(st);
        const bool rate_changed = rate != sc.rate;
        sc.rate = std::move(rate);
        for (std::size_t k = 0; k < sc.controls.size() && k < specs.size(); ++k) {
            auto* c = sc.controls[k].get();
            if (is_key_ctl(sc.type, k)) {
                c->set_dim(dim);
                // Issue #257: the KEY by the row's number, the key track's name and colour.
                const int key = ui::fx_key_shown(st, t); // its own track: SELF (ADR 0300)
                const bool other = key >= 1 && key <= engine::fx_key_tracks; // not SELF, nor a GATE's DRY
                const auto pos = other ? tracks.position_of(static_cast<std::size_t>(key - 1)) : std::nullopt;
                const auto colour = other ? theme::track_colour(tracks.colour(static_cast<std::size_t>(key - 1))) : colour_;
                static_cast<KeyTile*>(c)->set_key(str(ui::fx_key_label(key, &tracks)),
                                                   pos ? str(tracks.name(*pos)) : juce::String(), colour, !other);
                sc.shown[k] = ui::track_fx_ctl_state(st, k);
                continue;
            }
            const auto s = ui::track_fx_ctl_state(st, k);
            c->set_dim(dim || s.dim);
            if (!force && !rate_changed && s == sc.shown[k]) {
                continue;
            }
            if (specs[k].kind == TfxCtlKind::choice) {
                static_cast<ChoiceTile*>(c)->set_index(s.index);
                if (specs[k].lit) {
                    static_cast<ChoiceTile*>(c)->set_active(s.index == 1); // issue #220: FROZEN, Tail on Stop ON
                }
            } else {
                auto* knob = static_cast<ValueControl*>(c);
                const auto spec = ui::track_fx_ctl_value_spec(st, k);
                if (spec.min != knob->spec().min || spec.max != knob->spec().max || spec.unit != knob->spec().unit) {
                    knob->set_spec(spec); // TREMOLO's Rate: synced steps, FREE Hz or MOD's source
                }
                if (specs[k].key == "rate") {
                    static_cast<TileKnob*>(c)->set_source(ui::track_fx_rate_mod(st)); // issue #305
                }
                if (!knob->dragging()) {
                    knob->set_value(s.value);
                    knob->repaint(); // the readout may change with the settings (the bitcrusher's rate)
                }
            }
            sc.shown[k] = s;
        }
    }

    // The channel end's controls.
    const auto set_knob = [&](EndCtl ctl, float value, bool dim) {
        const auto c = static_cast<std::size_t>(ctl);
        end_[c]->set_dim(dim);
        if (!end_[c]->dragging() && (force || value != end_shown_[c])) {
            end_[c]->set_value(value);
            end_shown_[c] = value;
        }
    };
    const bool comp_dim = !v.comp.on;
    set_knob(EndCtl::comp_thresh, end_value(v, EndCtl::comp_thresh), comp_dim);
    set_knob(EndCtl::comp_ratio, end_value(v, EndCtl::comp_ratio), comp_dim);
    set_knob(EndCtl::comp_makeup, end_value(v, EndCtl::comp_makeup), comp_dim || v.comp.auto_makeup);
    set_knob(EndCtl::comp_attack, end_value(v, EndCtl::comp_attack), comp_dim);
    set_knob(EndCtl::comp_release, end_value(v, EndCtl::comp_release), comp_dim);
    set_knob(EndCtl::comp_knee, end_value(v, EndCtl::comp_knee), comp_dim);
    const float level = end_value(v, EndCtl::level);
    set_knob(EndCtl::level, level, v.channel.mute);
    level_folded_->set_dim(v.channel.mute);
    if (!level_folded_->dragging()) {
        level_folded_->set_value(level);
    }
    set_knob(EndCtl::pan, end_value(v, EndCtl::pan), v.channel.mute);
    comp_auto_->set_dim(comp_dim);
    const int auto_index = v.comp.auto_makeup ? 1 : 0;
    if (force || auto_index != auto_shown_) {
        comp_auto_->set_index(auto_index);
        comp_auto_->set_active(v.comp.auto_makeup);
        auto_shown_ = auto_index;
    }
}

// ---------------------------------------------------------------------------
// Gestures and edits

void TrackFxComponent::write(std::size_t t, std::size_t slot, const ui::TfxWrites& writes)
{
    if (t == track()) {
        ui_.touched(slot); // issue #230: the slot a learned move moves
    }
    for (const auto& [index, value] : writes) {
        if (index == ui::mix_index) {
            (void)model_.set_track_fx_mix(t, slot, value);
        } else if (index == ui::rate_source_index) { // issue #305
            (void)model_.set_track_fx_rate_source(t, slot, ui::rate_source_at(value));
        } else {
            (void)model_.set_track_fx_param(t, slot, index, value);
        }
    }
}

void TrackFxComponent::set_end_value(std::size_t t, EndCtl ctl, float value)
{
    switch (ctl) {
    case EndCtl::level: (void)model_.set_track_level(t, ui::knob_db(value)); break;
    case EndCtl::pan: (void)model_.set_track_pan(t, value / 100.0f); break;
    case EndCtl::count: break;
    default: (void)model_.set_track_comp_param(t, ui::comp_param_of(ctl), value); break;
    }
    if (isVisible()) {
        after_change();
    }
}

void TrackFxComponent::part_released(const TfxPart& part, ui::PressGesture::Release release, juce::Point<int> at)
{
    if (release != ui::PressGesture::Release::tap) {
        return;
    }
    const auto t = track();
    const auto& v = view();
    switch (part.kind()) {
    case Kind::chain: (void)model_.set_track_fx_bypass(t, !v.chain.bypass); break;
    case Kind::height:
        if (on_height) {
            on_height();
        }
        break;
    case Kind::slot: {
        const auto slot = static_cast<std::size_t>(part.index());
        const bool folded = height_ == ui::BottomHeight::folded;
        // Folded and under 110 px the whole head is the ON toggle (ADR 0248).
        const bool on_area = at.x < 44 || (folded && !ui::track_fx_head_wide(layout_.slots[slot]));
        if (shown_pick() == slot) {
            // Issue #230 (ADR 0266): ◂ and ▸ move it (dotted at the ends: nothing);
            // a tap on its name again ends the pick.
            const auto ph = ui::layout_track_fx_pick_head({0, 0, part.getWidth(), part.getHeight()});
            if (to_juce(ph.left).contains(at)) {
                (void)move_fx(-1);
            } else if (to_juce(ph.right).contains(at)) {
                (void)move_fx(+1);
            } else {
                ui_.end_pick();
            }
        } else if (v.chain.slots[slot].type == EffectType::none) {
            ui_.tap_add(slot);
        } else if (on_area) {
            toggle_on(slot); // the ON square
        } else if (folded) {
            ui_.show(slot); // 0060: a tap on a folded effect opens the row at 220, on its page
            laid_key_.clear();
            if (on_unfold) {
                on_unfold();
            }
        } else if (!assigning_) {
            (void)ui_.pick(slot, v.chain, now_ms_); // issue #230: a tap on the name picks it
        }
        break;
    }
    case Kind::move_undo: (void)undo(); break; // issue #230; a paste's too (#231)
    case Kind::paste_add: (void)paste_fx(ui_.strip_slot()); break; // issue #231: + ADD's PASTE
    case Kind::pick_copy:
        if (const auto p = shown_pick()) {
            (void)copy_fx(*p, false);
        }
        break;
    case Kind::pick_paste:
        if (const auto p = shown_pick()) {
            (void)paste_fx(*p);
        }
        break;
    case Kind::page:
    case Kind::peek_title: // issue #219: PAGE, and the peek's title, flip
        ui_.flip_page();
        break;
    case Kind::view: ui_.toggle_view(); break; // issue #225: SLOTS / SPECTRUM
    case Kind::spec_taps: ui_.set_pre(at.x < part.getWidth() / 2); break;
    case Kind::spec_head: {
        // Above the spectrum: ON works (from 110 px the left 44 px, narrower
        // the whole head); a tap on a name, or an empty head, goes back to
        // SLOTS on that slot's page.
        const auto slot = static_cast<std::size_t>(part.index());
        const bool filled = v.chain.slots[slot].type != EffectType::none;
        if (filled && (at.x < 44 || !ui::track_fx_head_wide(spec_layout_.heads[slot]))) {
            toggle_on(slot);
        } else {
            ui_.show(slot);
        }
        break;
    }
    case Kind::peek: {
        // The hidden page's head: ON works here; a tap on its name (or an
        // empty head) turns the page. Under 110 px the whole head is ON.
        const auto slot = static_cast<std::size_t>(part.index());
        const bool filled = v.chain.slots[slot].type != EffectType::none;
        if (filled && (at.x < 44 || !ui::track_fx_head_wide(layout_.peek_heads[slot]))) {
            toggle_on(slot);
        } else {
            ui_.show(slot);
        }
        break;
    }
    case Kind::strip_head: {
        // Under the strips: + ADD into another empty head; editing, a tap on
        // another head swaps the two. From 110 px the ON square still toggles.
        const auto slot = static_cast<std::size_t>(part.index());
        const bool filled = v.chain.slots[slot].type != EffectType::none;
        const bool wide = ui::track_fx_head_wide(strip_layout_.heads[slot]);
        if (filled && wide && at.x < 44) {
            toggle_on(slot);
        } else if (ui_.mode() == Mode::add && !filled) {
            ui_.tap_add(slot);
        } else if (ui_.mode() == Mode::edit && slot != ui_.strip_slot()) {
            swap_with(slot);
        }
        break;
    }
    case Kind::pick: {
        const auto type = ui::track_fx_addable[static_cast<std::size_t>(part.index())];
        if (model_.set_track_fx(t, ui_.strip_slot(), type)) {
            ui_.mode() == Mode::replace ? ui_.replaced() : ui_.added();
        }
        break;
    }
    case Kind::cancel: ui_.back(); break;
    case Kind::key_option: {
        // Issue #257: SELF or a track on the row sets the KEY and the list
        // closes; the dotted ones (this track, not in use) do nothing.
        const auto slot = ui_.strip_slot();
        const auto type = v.chain.slots[slot].type;
        const auto options = ui::fx_key_options(type, row(), t);
        const auto k = static_cast<std::size_t>(part.index());
        if (ui_.mode() == Mode::key && k < options.size() && options[k].state == ui::FxKeyOption::State::pick) {
            write(t, slot, ui::track_fx_set_choice(v.chain.slots[slot], *ui::track_fx_control_index(type, "key"),
                                                    options[k].key));
            ui_.back();
        }
        break;
    }
    case Kind::steps_pattern: // issue #338: the pattern; the steps stay open
        if (ui_.mode() == Mode::steps) {
            write(t, ui_.strip_slot(), {{engine::ChopEffect::pattern, static_cast<float>(part.index())}});
        }
        break;
    case Kind::comp_on: (void)model_.set_track_comp_on(t, !v.comp.on); break;
    case Kind::meter:
    case Kind::clip: model_.clear_track_clip(t); break;
    case Kind::mute_solo: (void)model_.cycle_track_mute_solo(t); break; // ADR 0332
    case Kind::cue: (void)model_.set_track_cue(t, !v.cue); break;
    case Kind::master:
        if (on_open_master) {
            on_open_master();
        }
        break;
    default: break;
    }
    after_change();
}

void TrackFxComponent::part_long_pressed(const TfxPart& part)
{
    const auto slot = static_cast<std::size_t>(part.index());
    if ((part.kind() == Kind::slot || part.kind() == Kind::peek) && view().chain.slots[slot].type != EffectType::none) {
        ui_.long_press(slot);
        after_change();
    }
}

void TrackFxComponent::toggle_on(std::size_t slot)
{
    const auto& v = view();
    if (slot < ui::track_fx_slots && v.chain.slots[slot].type != EffectType::none) {
        ui_.touched(slot); // issue #230
        (void)model_.set_track_fx_on(track(), slot, !v.chain.slots[slot].on);
    }
}

void TrackFxComponent::swap_with(std::size_t slot)
{
    // Issue #219 (ADR 0248): the edit strip's slot and the one tapped trade
    // places in one step, as the engine's neighbour moves.
    const auto t = track();
    const auto from = ui_.strip_slot();
    bool moved = false;
    for (const auto& [s, direction] : ui::track_fx_swap_moves(view().chain, from, slot)) {
        moved = model_.move_track_fx(t, s, direction) || moved;
    }
    if (moved) {
        ui_.swapped(slot);
        note_ = str(ui::track_fx_swap_note(view().chain, from, slot));
    }
    laid_key_.clear();
}

void TrackFxComponent::edit_action(int action)
{
    const auto t = track();
    const auto slot = ui_.strip_slot();
    switch (static_cast<ui::TrackFxEdit>(action)) {
    case ui::TrackFxEdit::move_left:
        if (model_.move_track_fx(t, slot, -1)) {
            ui_.moved(-1);
            note_ = str(ui::track_fx_swap_note(view().chain, slot, slot - 1));
        }
        break;
    case ui::TrackFxEdit::move_right:
        if (model_.move_track_fx(t, slot, +1)) {
            ui_.moved(+1);
            note_ = str(ui::track_fx_swap_note(view().chain, slot, slot + 1));
        }
        break;
    case ui::TrackFxEdit::duplicate:
        if (model_.duplicate_track_fx(t, slot)) {
            note_ = str(ui::track_fx_duplicate_note(view().chain, slot));
        }
        break;
    case ui::TrackFxEdit::replace: ui_.replace(); break;
    case ui::TrackFxEdit::copy: (void)copy_fx(slot, true); break; // issue #231: the strip stays, its note says so
    case ui::TrackFxEdit::paste: (void)paste_fx(slot); break;     // the strip closes, the note box says what went
    case ui::TrackFxEdit::count: break;
    }
    laid_key_.clear(); // the strip's name and its unavailable actions again
    after_change();
}

void TrackFxComponent::perform(const ui::TrackFxAction& action, const engine::AppAction& app)
{
    using K = ui::TrackFxAction::Kind;
    const auto selected = track();
    if (selected != moves_track_) {
        moves_track_ = selected; // issue #230: shown or not, the moves follow the selected track
        ui_.forget_moves();
    }
    const auto t = action.track.value_or(selected);
    const auto v = t == selected ? view() : model_.track_fx_of(t);
    if (v.track >= ui::max_tracks) {
        return;
    }
    const bool press = app.pressed && !app.continuous;
    const bool filled = action.slot < engine::fx_slot_count && v.chain.slots[action.slot].type != EffectType::none;
    switch (action.kind) {
    case K::bypass:
        if (press) {
            (void)model_.set_track_fx_bypass(t, !v.chain.bypass);
        }
        break;
    case K::fx_on:
        if (press && filled) {
            if (t == selected) {
                ui_.touched(action.slot); // issue #230
            }
            (void)model_.set_track_fx_on(t, action.slot, !v.chain.slots[action.slot].on);
        }
        break;
    case K::fx_pick: // issue #230 (ADR 0266): the tab's
        if (press && filled) {
            learned_pick(action.slot);
        }
        break;
    case K::move_left:
    case K::move_right:
        if (press) {
            (void)move_fx(action.kind == K::move_left ? -1 : +1);
        }
        break;
    case K::move_undo:
        if (press) {
            (void)undo(); // a paste's too (issue #231)
        }
        break;
    case K::copy: // issue #231 (ADR 0268): the picked slot, else the last touched
    case K::paste:
        if (press && ui_.move_slot()) {
            if (action.kind == K::copy) {
                (void)copy_fx(*ui_.move_slot(), false);
            } else if (ui_.mode() == Mode::slots) {
                (void)paste_fx(*ui_.move_slot());
            }
        }
        break;
    case K::fx_control: {
        if (!filled) {
            break;
        }
        const auto& s = v.chain.slots[action.slot];
        const auto ctl = ui::track_fx_control_index(s.type, action.key);
        if (!ctl) {
            break; // that slot's effect has no such control
        }
        bool wrote = false;
        if (ui::track_fx_controls(s.type)[*ctl].kind == TfxCtlKind::tile) {
            if (app.continuous) {
                write(t, action.slot,
                      ui::track_fx_set_value(s, *ctl, ui::from_normal(ui::track_fx_ctl_value_spec(s, *ctl), app.value)));
                wrote = true;
            }
        } else if (press && is_key_ctl(s.type, *ctl)) {
            // Issue #257: the KEY steps through SELF and the row's other
            // tracks (issue #336: a GATE's DRY before them).
            const auto keys = key_choices_of(s.type, t);
            const int next = ui::next_choice(key_choice_index(s, t), static_cast<int>(keys.size()));
            write(t, action.slot, ui::track_fx_set_choice(s, *ctl, keys[static_cast<std::size_t>(next)]));
            wrote = true;
        } else if (press) {
            const int next = ui::next_choice(ui::track_fx_ctl_state(s, *ctl).index,
                                             static_cast<int>(ui::track_fx_ctl_choices(s.type, *ctl).size()));
            write(t, action.slot, ui::track_fx_set_choice(s, *ctl, next));
            wrote = true;
        }
        // Issue #219 (ADR 0248): on the hidden page the page stays; the
        // slot's peek head shows the new value for a moment.
        if (wrote && t == selected && action.slot < ui::track_fx_slots &&
            ui::track_fx_page_of(action.slot) != ui_.page()) {
            flash_[action.slot] = str(ui::track_fx_flash_text(view().chain.slots[action.slot], *ctl, view().sample_rate,
                                                                  model_.modulators().settings));
            flash_until_[action.slot] = std::max(0.0, last_tick_ms_) + 1500.0;
        }
        break;
    }
    case K::fx_step: {
        // Issue #338: a learned step turns over, as a tap on it.
        if (!press || !filled || action.step >= ui::chop_steps || v.chain.slots[action.slot].type != EffectType::chop) {
            break;
        }
        const auto& s = v.chain.slots[action.slot];
        const unsigned bit = 1u << action.step;
        const unsigned steps = engine::ChopEffect::steps_of(s.params) ^ bit;
        write(t, action.slot, ui::track_fx_set_steps(s, static_cast<std::uint16_t>(steps)));
        if (t == selected && ui::track_fx_page_of(action.slot) != ui_.page()) {
            flash_[action.slot] = "STEP " + juce::String(static_cast<int>(action.step) + 1) + ((steps & bit) != 0 ? " ON" : " OFF");
            flash_until_[action.slot] = std::max(0.0, last_tick_ms_) + 1500.0;
        }
        break;
    }
    case K::page:
        if (press) {
            ui_.flip_page();
        }
        break;
    case K::view: // issue #225
        if (press) {
            ui_.toggle_view();
        }
        break;
    case K::spectrum_pre:
        if (press) {
            ui_.set_pre(!ui_.pre());
        }
        break;
    case K::comp_on:
        if (press) {
            (void)model_.set_track_comp_on(t, !v.comp.on);
        }
        break;
    case K::comp_auto:
        if (press) {
            (void)model_.set_track_comp_auto(t, !v.comp.auto_makeup);
        }
        break;
    case K::end_knob:
        if (app.continuous) {
            set_end_value(t, action.knob, ui::from_normal(ui::end_ctl_value_spec(action.knob), app.value));
        }
        break;
    case K::mute:
        if (press) {
            (void)model_.set_track_mute(t, !v.channel.mute);
        }
        break;
    case K::solo:
        if (press) {
            (void)model_.set_track_solo(t, !v.solo);
        }
        break;
    case K::mute_solo:
        if (press) {
            (void)model_.cycle_track_mute_solo(t); // ADR 0332: as the button
        }
        break;
    case K::cue:
        if (press) {
            (void)model_.set_track_cue(t, !v.cue);
        }
        break;
    case K::clip:
        if (press) {
            model_.clear_track_clip(t);
        }
        break;
    }
    if (isVisible()) {
        after_change();
    }
}

std::optional<float> TrackFxComponent::knob_normal(const ui::TrackFxAction& action) const
{
    using K = ui::TrackFxAction::Kind;
    const auto selected = track();
    const auto t = action.track.value_or(selected);
    std::optional<ui::ViewModel::TrackFxView> pinned;
    if (t != selected) {
        pinned = model_.track_fx_of(t);
    }
    const auto& v = pinned ? *pinned : view();
    if (v.track >= ui::max_tracks) {
        return std::nullopt;
    }
    if (action.kind == K::end_knob && action.knob != EndCtl::count) {
        return ui::to_normal(ui::end_ctl_value_spec(action.knob), end_value(v, action.knob));
    }
    if (action.kind != K::fx_control || action.slot >= engine::fx_slot_count) {
        return std::nullopt;
    }
    const auto& s = v.chain.slots[action.slot];
    if (s.type == EffectType::none) {
        return std::nullopt; // removed
    }
    const auto ctl = ui::track_fx_control_index(s.type, action.key);
    if (!ctl || ui::track_fx_controls(s.type)[*ctl].kind != TfxCtlKind::tile) {
        return std::nullopt;
    }
    return ui::to_normal(ui::track_fx_ctl_value_spec(s, *ctl), ui::track_fx_ctl_state(s, *ctl).value);
}

std::optional<int> TrackFxComponent::choice_index(const ui::TrackFxAction& action) const
{
    using K = ui::TrackFxAction::Kind;
    if ((action.kind != K::fx_on && action.kind != K::fx_control) || action.slot >= engine::fx_slot_count) {
        return std::nullopt;
    }
    const auto selected = track();
    const auto t = action.track.value_or(selected);
    std::optional<ui::ViewModel::TrackFxView> pinned;
    if (t != selected) {
        pinned = model_.track_fx_of(t);
    }
    const auto& v = pinned ? *pinned : view();
    if (v.track >= ui::max_tracks) {
        return std::nullopt;
    }
    const auto& s = v.chain.slots[action.slot];
    if (s.type == EffectType::none) {
        return std::nullopt; // removed
    }
    if (action.kind == K::fx_on) {
        return s.on ? 1 : 0;
    }
    const auto ctl = ui::track_fx_control_index(s.type, action.key);
    if (!ctl || ui::track_fx_controls(s.type)[*ctl].kind != TfxCtlKind::choice) {
        return std::nullopt;
    }
    if (is_key_ctl(s.type, *ctl)) {
        // Issue #257: the KEY's place among SELF and the row's other tracks
        // (its own track, or one off the row: SELF's).
        return key_choice_index(s, t);
    }
    return ui::track_fx_ctl_state(s, *ctl).index;
}

void TrackFxComponent::set_choice(const ui::TrackFxAction& action, int option)
{
    using K = ui::TrackFxAction::Kind;
    const auto selected = track();
    const auto t = action.track.value_or(selected);
    const auto v = t == selected ? view() : model_.track_fx_of(t);
    if (v.track >= ui::max_tracks || action.slot >= engine::fx_slot_count ||
        v.chain.slots[action.slot].type == EffectType::none) {
        return;
    }
    const auto& s = v.chain.slots[action.slot];
    if (action.kind == K::fx_on) {
        if (t == selected) {
            ui_.touched(action.slot); // issue #230, as a tap on it
        }
        if (s.on != (option != 0)) {
            (void)model_.set_track_fx_on(t, action.slot, option != 0);
        }
    } else if (action.kind == K::fx_control) {
        const auto ctl = ui::track_fx_control_index(s.type, action.key);
        if (!ctl || ui::track_fx_controls(s.type)[*ctl].kind != TfxCtlKind::choice) {
            return;
        }
        if (is_key_ctl(s.type, *ctl)) {
            // Issue #257: option N of SELF and the row's other tracks.
            const auto keys = key_choices_of(s.type, t);
            const auto k = static_cast<std::size_t>(std::clamp(option, 0, static_cast<int>(keys.size()) - 1));
            write(t, action.slot, ui::track_fx_set_choice(s, *ctl, keys[k]));
        } else {
            const int n = static_cast<int>(ui::track_fx_ctl_choices(s.type, *ctl).size());
            if (n <= 0) {
                return;
            }
            write(t, action.slot, ui::track_fx_set_choice(s, *ctl, std::clamp(option, 0, n - 1)));
        }
        // On the hidden page the page stays; the peek head shows the new value
        // for a moment (issue #219, as perform()).
        if (t == selected && ui::track_fx_page_of(action.slot) != ui_.page()) {
            flash_[action.slot] = str(ui::track_fx_flash_text(view().chain.slots[action.slot], *ctl, view().sample_rate,
                                                                  model_.modulators().settings));
            flash_until_[action.slot] = std::max(0.0, last_tick_ms_) + 1500.0;
        }
    } else {
        return;
    }
    if (isVisible()) {
        after_change();
    }
}

std::vector<ui::KnobPanel> TrackFxComponent::knob_panels() const
{
    // Issue #236 (ADR 0275): one panel per filled slot of the selected track.
    std::vector<ui::KnobPanel> out;
    const auto& v = view();
    if (v.track >= ui::max_tracks) {
        return out;
    }
    const bool slot_view = ui_.mode() == Mode::slots && !folded() && !spectrum_shown();
    for (std::size_t i = 0; i < ui::track_fx_slots; ++i) {
        const auto type = v.chain.slots[i].type;
        // Issue #338: a CHOP's big steps show all its tiles at every height, as 400 does.
        const bool steps = ui_.mode() == Mode::steps && !folded() && ui_.strip_slot() == i;
        const auto height = folded() ? ui::BottomHeight::normal : steps ? ui::BottomHeight::grown : height_;
        if (type == EffectType::none) {
            continue;
        }
        auto& cache = knob_ctls_[i];
        const auto specs = ui::track_fx_controls(type);
        if (cache.width != getWidth() || cache.height != height || cache.type != type) {
            cache = {getWidth(), height, type, ui::track_fx_knob_controls(getWidth(), height, i, type), {}};
            for (const auto c : cache.ctls) {
                cache.kinds.push_back(specs[c].kind == TfxCtlKind::choice
                                          ? ui::choice_kind(ui::track_fx_ctl_choices(type, c))
                                          : ui::KnobControlKind{});
            }
        }
        ui::KnobPanel p;
        p.id = "trackfx_fx" + std::to_string(i + 1);
        p.follows_track = true;
        p.controls.reserve(cache.ctls.size() + 1);
        p.kinds.reserve(cache.ctls.size() + 1);
        // Issue #239 (ADR 0279): the slot's ON first (the head's top left),
        // then the tiles and the choices in reading order.
        ui::TrackFxAction on{ui::TrackFxAction::Kind::fx_on};
        on.slot = i;
        p.add(ui::track_fx_action_name(on), ui::KnobControlKind::toggle());
        for (std::size_t k = 0; k < cache.ctls.size(); ++k) {
            ui::TrackFxAction a{ui::TrackFxAction::Kind::fx_control};
            a.slot = i;
            a.key = std::string(specs[cache.ctls[k]].key);
            // Issue #257: COMP's KEY has as many options as the row has other tracks, and SELF.
            p.add(ui::track_fx_action_name(a),
                  is_key_ctl(type, cache.ctls[k])
                      ? ui::KnobControlKind::choice(static_cast<int>(key_choices_of(type, v.track).size()))
                      : cache.kinds[k]);
        }
        const auto& r = layout_.slots[i];
        if (steps || (slot_view && !r.empty())) {
            const auto& first = steps_layout_.controls.front();
            p.areas.push_back(steps ? ui::Rect{first.x - 2, first.y - 2, steps_layout_.steps.w + 4, first.h + 4}
                                    : ui::Rect{r.x - 2, r.y - 2, r.w + 4, r.h + 4}); // in the gap round the slot
            const auto& sc = slot_controls_[i];
            p.control_rects.reserve(cache.ctls.size() + 1);
            // The ON square; not while picked (its arrows are there, issue #230).
            p.control_rects.push_back(steps || shown_pick() == i ? ui::Rect{} : sc.layout.on);
            for (const auto c : cache.ctls) {
                const auto* ctl = c < sc.controls.size() && sc.type == type ? sc.controls[c].get() : nullptr;
                const auto b = ctl != nullptr && ctl->isVisible() ? ctl->getBounds() : juce::Rectangle<int>();
                p.control_rects.push_back(ui::Rect{b.getX(), b.getY(), b.getWidth(), b.getHeight()});
            }
        }
        out.push_back(std::move(p));
    }
    return out;
}

// ---------------------------------------------------------------------------
// MIDI learn

void TrackFxComponent::build_hits()
{
    hits_.clear();
    using K = ui::TrackFxAction::Kind;
    // Issue #338: a CHOP's steps as learn targets, and what opens and closes
    // the big ones while learning.
    const auto add_steps = [&](const ChopGrid& c, std::size_t slot) {
        for (std::size_t k = 0; k < ui::chop_steps; ++k) {
            ui::TrackFxAction a{K::fx_step};
            a.slot = slot;
            a.step = k;
            const auto& r = c.grid().cell[k];
            hits_.push_back({ui::Rect{r.x + c.getX(), r.y + c.getY(), r.w, r.h}, ui::track_fx_action_name(a)});
        }
    };
    if (ui_.mode() == Mode::steps) {
        add_steps(*big_steps_, ui_.strip_slot());
        const auto specs = ui::track_fx_controls(EffectType::chop);
        for (std::size_t k = 0; k < specs.size() && k < steps_layout_.controls.size(); ++k) {
            if (!steps_layout_.controls[k].empty()) {
                ui::TrackFxAction a{K::fx_control};
                a.slot = ui_.strip_slot();
                a.key = std::string(specs[k].key);
                hits_.push_back({steps_layout_.controls[k], ui::track_fx_action_name(a)});
            }
        }
        hits_.push_back({steps_layout_.done, {}, -1, [this] {
                             ui_.back();
                             after_change();
                         }});
        return;
    }
    if (ui_.mode() != Mode::slots) {
        return;
    }
    const auto& v = view();
    const auto add = [&](const ui::Rect& r, ui::TrackFxAction a) {
        if (!r.empty()) {
            hits_.push_back({r, ui::track_fx_action_name(a)});
        }
    };
    add(layout_.chain, {K::bypass});
    add(layout_.page_tile, {K::page}); // issue #219
    add(layout_.view, {K::view});      // issue #225
    const bool folded = height_ == ui::BottomHeight::folded;
    const bool spec = spectrum_shown();
    if (spec) {
        add(spec_layout_.taps(), {K::spectrum_pre});
    }
    for (std::size_t i = 0; i < ui::track_fx_slots; ++i) {
        const auto& s = v.chain.slots[i];
        if (s.type == EffectType::none) {
            continue;
        }
        if (spec) {
            // Above the spectrum: the heads' ON (issue #225).
            ui::TrackFxAction on{K::fx_on};
            on.slot = i;
            add(ui::track_fx_head_on(spec_layout_.heads[i]), on);
            continue;
        }
        const auto& sl = slot_controls_[i].layout;
        ui::TrackFxAction on{K::fx_on};
        on.slot = i;
        // The hidden page's in the peek (issue #219); folded, the head's ON area.
        add(ui::track_fx_head_on(layout_.peek_heads[i]), on);
        if (layout_.slots[i].empty()) {
            continue;
        }
        const bool picked = shown_pick() == i;
        if (!folded) {
            // Issue #230: the name picks (learning, it picks too); the picked
            // slot's arrows move, in its ON square's place.
            ui::TrackFxAction pick{K::fx_pick};
            pick.slot = i;
            const ui::Rect head{sl.slot.x, sl.slot.y, sl.slot.w, sl.on.h};
            const auto ph = ui::layout_track_fx_pick_head(head);
            if (picked) {
                add(ph.left, {K::move_left});
                add(ph.right, {K::move_right});
            }
            const auto& name = picked ? ph.name : sl.head;
            if (!name.empty()) {
                hits_.push_back({name, ui::track_fx_action_name(pick), static_cast<int>(i)});
            }
        }
        if (!picked) {
            add(folded ? ui::track_fx_head_on(layout_.slots[i]) : sl.on, on);
        }
        const auto specs = ui::track_fx_controls(s.type);
        if (!folded && s.type == EffectType::chop && !picked) { // issue #338
            if (chop_grids_[i]->grid().paint) {
                add_steps(*chop_grids_[i], i);
            } else {
                hits_.push_back({sl.steps, {}, -1, [this, i] { open_steps(i); }});
            }
        }
        if (!folded) {
            for (std::size_t k = 0; k < specs.size() && k < sl.controls.size(); ++k) {
                ui::TrackFxAction a{K::fx_control};
                a.slot = i;
                a.key = std::string(specs[k].key);
                add(sl.controls[k], a);
            }
        }
    }
    add(layout_.comp_on, {K::comp_on});
    add(layout_.comp_auto, {K::comp_auto});
    for (std::size_t c = 0; c < ui::end_ctl_count; ++c) {
        ui::TrackFxAction a{K::end_knob};
        a.knob = static_cast<EndCtl>(c);
        add(layout_.ctl[c], a);
    }
    add(layout_.mute_solo, {K::mute_solo});
    add(layout_.cue, {K::cue});
    add(layout_.clip, {K::clip});
    // Issue #230: UNDO MOVE, while it shows.
    place_toast();
    if (move_undo_->isVisible()) {
        // First: it lies over the tiles under it.
        const auto b = move_undo_->getBounds();
        hits_.insert(hits_.begin(), Hit{ui::Rect{b.getX(), b.getY(), b.getWidth(), b.getHeight()},
                                        ui::track_fx_action_name({K::move_undo})});
    }
    // Issue #231: the picked slot's COPY and PASTE (over its tiles: first too).
    for (auto* p : {pick_paste_.get(), pick_copy_.get()}) {
        if (p->isVisible()) {
            const auto b = p->getBounds();
            hits_.insert(hits_.begin(), Hit{ui::Rect{b.getX(), b.getY(), b.getWidth(), b.getHeight()},
                                            ui::track_fx_action_name({p == pick_copy_.get() ? K::copy : K::paste})});
        }
    }
}

juce::String TrackFxComponent::learn_tag(const std::string& action) const
{
    if (mapping_ != nullptr) {
        if (const auto tag = ui::learned_tag(*mapping_, action)) {
            return str(*tag);
        }
    }
    return {};
}

juce::String TrackFxComponent::learn_key() const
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

void TrackFxComponent::apply_learn_mode()
{
    const bool learn = learning();
    for (auto* c : getChildren()) {
        c->setInterceptsMouseClicks(!learn, !learn);
    }
    // These never take the mouse (the parts under them do).
    for (auto* p : {info_.get(), comp_head_.get(), comp_gr_.get(), comp_curve_.get(), history_.get()}) {
        p->setInterceptsMouseClicks(false, false);
    }
    for (auto& p : pictures_) {
        p->setInterceptsMouseClicks(false, false);
    }
    for (auto& p : strip_text_) {
        p->setInterceptsMouseClicks(false, false);
    }
    move_note_->setInterceptsMouseClicks(false, false); // issue #230
    key_title_->setInterceptsMouseClicks(false, false);  // issue #257
    steps_title_->setInterceptsMouseClicks(false, false); // issue #338
    // Issue #230: the picked slot's tiles take no touches.
    if (const auto p = shown_pick()) {
        for (auto& c : slot_controls_[*p].controls) {
            c->setInterceptsMouseClicks(false, false);
        }
        chop_grids_[*p]->setInterceptsMouseClicks(false, false); // issue #338
    }
}

void TrackFxComponent::mouseDown(const juce::MouseEvent& e)
{
    if (!learning()) {
        return;
    }
    const auto p = e.getPosition();
    for (const auto& h : hits_) {
        if (to_juce(h.rect).contains(p)) {
            if (h.open) { // issue #338: hits_ is laid out again in it
                const auto open = h.open;
                open();
                return;
            }
            learn_->select(h.action);
            learn_key_.clear(); // the target frame moves
            if (h.pick >= 0 && !assigning_) {
                // Issue #230: a name picks (or ends the pick) while learning too,
                // so the arrows and UNDO MOVE show as targets; picking is silent.
                (void)ui_.pick(static_cast<std::size_t>(h.pick), view().chain, now_ms_);
                after_change();
            }
            return;
        }
    }
}

// ---------------------------------------------------------------------------
// Painting

void TrackFxComponent::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
}

void TrackFxComponent::paintOverChildren(juce::Graphics& g)
{
    const auto& v = view();
    if (ui_.mode() == Mode::slots && v.chain.bypass) {
        // BYPASS: a wire across the slots' heads (0059, 0060).
        // Across the peek too (issue #219), whichever side it is on.
        const auto& a = layout_.slots_area;
        const int y = a.y + std::min(a.h, 44) / 2;
        const int r = std::max(a.right(), layout_.peek.right());
        g.setColour(colour_);
        g.fillRect(juce::Rectangle<int>(layout_.chain.right(), y - 2, r - layout_.chain.right(), 4));
    }
    // Issue #230 (ADR 0266): the picked slot framed (2 px), the moved one's
    // flash (3 px), both lavender.
    if (!pick_drawn_.isEmpty()) {
        g.setColour(theme::lavender);
        g.drawRect(pick_drawn_, 2);
    }
    if (!flash_drawn_.isEmpty()) {
        g.setColour(theme::lavender);
        g.drawRect(flash_drawn_, 3);
    }
    if (!learning()) {
        return;
    }
    for (const auto& h : hits_) {
        if (h.open) {
            continue; // issue #338: not a target
        }
        learn_box(g, to_juce(h.rect), learn_tag(h.action), learn_->marked() == h.action);
    }
}

void TrackFxComponent::paint_part(juce::Graphics& g, const TfxPart& part) const
{
    if (!picture_under(part)) {
        g.fillAll(theme::background); // (EQ's picture: a transparent image over its spectrum, issue #225)
    }
    const auto r = part.getLocalBounds();
    const auto& v = view();
    const auto t = track();
    const auto& tv = model_.state().tracks[t % ui::max_tracks];
    const bool folded = height_ == ui::BottomHeight::folded;
    switch (part.kind()) {
    case Kind::chain: {
        const bool bypass = v.chain.bypass;
        const auto ink = bypass ? theme::background : colour_;
        if (bypass) {
            g.setColour(colour_);
            g.fillRect(r);
        } else {
            theme::draw_frame(g, r, colour_);
        }
        auto a = r.reduced(6, 4);
        g.setFont(theme::font(11.0f));
        text_cache::draw(g, "CHAIN", a.removeFromTop(14), juce::Justification::topLeft, false, ink);
        g.setFont(theme::font(folded ? 14.0f : 18.0f));
        text_cache::draw_fitted(g, bypass ? "BYPASS" : "ON", a, juce::Justification::centredLeft, 1, 0.6f, ink);
        break;
    }
    case Kind::info: {
        auto a = r.reduced(4, 2);
        g.setFont(theme::font(11.0f));
        text_cache::draw_fitted(g, "AUDIO FX", a.removeFromTop(14), juce::Justification::topLeft, 1, 0.6f, colour_);
        g.setFont(theme::font(20.0f));
        text_cache::draw(g, track_label_, a.removeFromTop(24), juce::Justification::topLeft, false, colour_);
        g.setFont(theme::font(11.0f));
        text_cache::draw(g, juce::String(static_cast<int>(ui::track_fx_count(v.chain))) + "/" +
                                juce::String(static_cast<int>(ui::track_fx_slots)) + " FX",
                         a.removeFromTop(14), juce::Justification::topLeft, false, colour_);
        break;
    }
    case Kind::page: {
        // Issue #219 (ADR 0248): PAGE 1-4 / 5-8, the page's square filled.
        theme::draw_frame(g, r, colour_);
        auto a = r.reduced(3, 2);
        const bool tall = a.getHeight() >= 50;
        g.setFont(theme::font(10.0f));
        text_cache::draw(g, "PAGE", a.removeFromTop(tall ? 14 : 11), juce::Justification::centred, false, colour_);
        g.setFont(theme::font(tall ? 16.0f : 14.0f));
        text_cache::draw(g, str(ui::track_fx_page_name(ui_.page())), a.removeFromTop(tall ? 20 : 16),
                         juce::Justification::centred, false, colour_);
        const auto dots = a.withSizeKeepingCentre(24, 8);
        for (std::size_t p = 0; p < ui::track_fx_pages; ++p) {
            const juce::Rectangle<int> d(dots.getX() + static_cast<int>(p) * 14, dots.getY(), 10, 8);
            g.setColour(colour_);
            if (p == ui_.page()) {
                g.fillRect(d);
            } else {
                g.drawRect(d, 1);
            }
        }
        break;
    }
    case Kind::peek_title: {
        g.setFont(theme::font(12.0f));
        const juce::String text = ui_.page() == 0 ? juce::String(juce::CharPointer_UTF8("PAGE 5-8 \xe2\x96\xb6"))
                                                  : juce::String(juce::CharPointer_UTF8("\xe2\x97\x80 PAGE 1-4"));
        text_cache::draw_fitted(g, text, r, juce::Justification::centredLeft, 1, 0.6f, colour_);
        break;
    }
    case Kind::peek: {
        const auto i = static_cast<std::size_t>(part.index());
        paint_head(g, r, i, false, flash_[i]);
        break;
    }
    case Kind::strip_head: {
        const auto i = static_cast<std::size_t>(part.index());
        paint_head(g, r, i, i == ui_.strip_slot(), {});
        break;
    }
    case Kind::spec_head: paint_head(g, r, static_cast<std::size_t>(part.index()), false, {}); break; // issue #225
    case Kind::view: {
        // Issue #225 (ADR 0255): VIEW, lit while SPECTRUM.
        const bool spec = ui_.view() == ui::TrackFxUi::View::spectrum;
        const auto ink = spec ? theme::background : colour_;
        if (spec) {
            g.setColour(colour_);
            g.fillRect(r);
        } else {
            theme::draw_frame(g, r, colour_);
        }
        auto a = r.reduced(2, 3);
        const bool tall = a.getHeight() >= 46;
        g.setFont(theme::font(10.0f));
        text_cache::draw(g, "VIEW", a.removeFromTop(tall ? 16 : 13), juce::Justification::centred, false, ink);
        g.setFont(theme::font(tall ? 12.0f : 11.0f));
        text_cache::draw_fitted(g, spec ? "SPECTRUM" : "SLOTS", a.withTrimmedBottom(tall ? 6 : 2), juce::Justification::centred,
                                1, 0.6f, ink);
        break;
    }
    case Kind::spec_taps: {
        // PRE / POST (issue #225): the tap drawn filled is lit.
        const int half = (r.getWidth() - 4) / 2;
        const std::array<juce::Rectangle<int>, 2> boxes{r.withWidth(half), r.withTrimmedLeft(r.getWidth() - half)};
        for (std::size_t k = 0; k < 2; ++k) {
            const bool lit = (k == 0) == ui_.pre();
            if (lit) {
                g.setColour(colour_);
                g.fillRect(boxes[k]);
            } else {
                theme::draw_frame(g, boxes[k], colour_);
            }
            g.setFont(theme::font(13.0f));
            text_cache::draw(g, k == 0 ? "PRE" : "POST", boxes[k], juce::Justification::centred, false,
                             lit ? theme::background : colour_);
        }
        break;
    }
    case Kind::strip_text: {
        g.setFont(theme::font(11.0f));
        if (part.index() == 0) {
            text_cache::draw_fitted(g, str(ui::track_fx_strip_hint(ui_.mode(), v.chain, ui_.strip_slot())), r,
                                    juce::Justification::centredLeft, 1, 0.6f, colour_);
        } else {
            text_cache::draw_fitted(g, note_, r, juce::Justification::centredLeft, 1, 0.6f, theme::lavender);
        }
        break;
    }
    case Kind::height: {
        theme::draw_frame(g, r, colour_);
        auto a = r.reduced(4, 3);
        g.setFont(theme::font(10.0f));
        text_cache::draw(g, "HEIGHT", a.removeFromTop(13), juce::Justification::centred, false, colour_);
        g.setFont(theme::font(14.0f));
        text_cache::draw(g, juce::String(static_cast<int>(height_)), a, juce::Justification::centred, false, colour_);
        break;
    }
    case Kind::slot: {
        const auto i = static_cast<std::size_t>(part.index());
        const auto& l = looks_[i];
        if (l.empty && !folded && r.getHeight() >= 80) {
            g.setColour(colour_);
            dashed_rect(g, r, 4, 3);
            auto a = r.withSizeKeepingCentre(r.getWidth(), 60);
            g.setFont(theme::font(22.0f));
            text_cache::draw(g, "+ ADD", a.removeFromTop(32), juce::Justification::centred, false, colour_);
            g.setFont(theme::font(11.0f));
            const int free = static_cast<int>(ui::track_fx_slots - ui::track_fx_count(v.chain));
            text_cache::draw_fitted(g,
                                    "SLOT " + juce::String(static_cast<int>(i) + 1) + dot_j() + juce::String(free) + " OF " +
                                        juce::String(static_cast<int>(ui::track_fx_slots)) + " FREE",
                                    a.reduced(4, 0), juce::Justification::centred, 1, 0.6f, colour_);
            break;
        }
        if (shown_pick() == i) {
            paint_pick_head(g, r, i); // issue #230: ◂ name ▸
            break;
        }
        paint_head(g, r, i, false, {});
        break;
    }
    case Kind::move_note: {
        // Issue #230: what moved, lavender in a lavender frame.
        g.setColour(theme::lavender);
        g.drawRect(r, 1);
        g.setFont(theme::font(toast_font));
        text_cache::draw_fitted(g, toast_text(), r.reduced(10, 0), juce::Justification::centredLeft, 1, 0.6f,
                                theme::lavender);
        break;
    }
    case Kind::move_undo: {
        // UNDO MOVE: offered, filled lavender; learning without a move to take
        // back, outlined (a learn target).
        // Issue #231: it takes back a paste too, so it reads UNDO.
        const bool on = undo_available();
        if (on) {
            g.setColour(theme::lavender);
            g.fillRect(r);
        } else {
            g.setColour(theme::lavender);
            theme::dashed_frame(g, r.toFloat().reduced(0.5f), 2.0f, 2.0f);
        }
        g.setFont(theme::font(15.0f));
        text_cache::draw(g, "UNDO", r, juce::Justification::centred, false, on ? theme::background : theme::lavender);
        break;
    }
    case Kind::paste_add: {
        // Issue #231: + ADD's PASTE DELAY, first; a 2 px frame sets it apart
        // from the types.
        g.setColour(colour_);
        g.drawRect(r, 2);
        auto a = r.reduced(6, 8);
        g.setFont(theme::font(12.0f));
        text_cache::draw(g, "PASTE", a.removeFromTop(16), juce::Justification::centred, false, colour_);
        g.setFont(theme::font(16.0f));
        text_cache::draw_fitted(g, str(ui::track_fx_name(clip_type())), a, juce::Justification::centred, 1, 0.6f,
                                colour_);
        break;
    }
    case Kind::pick_copy:
    case Kind::pick_paste: {
        // Issue #231: over the picked slot's dimmed tiles, lavender as the
        // pick; PASTE with nothing copied dotted at half strength.
        g.fillAll(theme::background);
        const bool can = part.kind() == Kind::pick_copy || clipboard_.has_value();
        const auto ink = can ? theme::lavender : theme::lavender.withMultipliedAlpha(0.5f);
        g.setColour(ink);
        if (can) {
            g.drawRect(r, 1);
        } else {
            theme::dashed_frame(g, r.toFloat().reduced(0.5f), 2.0f, 2.0f);
        }
        g.setFont(theme::font(15.0f));
        const auto text = part.kind() == Kind::pick_copy ? juce::String("COPY")
                                                         : str(ui::fx_paste_label(ui::track_fx_name(clip_type())));
        text_cache::draw_fitted(g, text, r.reduced(6, 0), juce::Justification::centred, 1, 0.6f, ink);
        break;
    }
    case Kind::picture: {
        const auto s = picture_slot(static_cast<std::size_t>(part.index()));
        const bool picked = shown_pick() == static_cast<std::size_t>(part.index()); // issue #230: dims while picked
        const auto ink = s.on && !v.chain.bypass && !picked ? colour_ : theme::dim(colour_);
        // EQ's curve (issue #228) more finely: drawn once per look, as every picture.
        auto pic = ui::track_fx_picture(s, s.type == EffectType::eq ? 192 : 120, model_.state().transport.tempo_bpm,
                                        v.sample_rate, model_.modulators().settings,
                                        model_.state().transport.beats_per_bar);
        if (s.type == EffectType::eq) {
            pic.caption += " \xc2\xb7 " + track_label_.toStdString() + " SPECTRUM"; // issue #225: faint behind the curve
        }
        draw_picture(g, pic, r, ink);
        break;
    }
    case Kind::add_title: {
        theme::draw_frame(g, r, colour_);
        auto a = r.reduced(10, 6);
        g.setFont(theme::font(12.0f));
        const bool replace = ui_.mode() == Mode::replace;
        text_cache::draw(g, replace ? "REPLACE" : "ADD TO SLOT", a.removeFromTop(16), juce::Justification::topLeft, false,
                         colour_);
        g.setFont(theme::font(16.0f));
        const auto slot = ui_.strip_slot();
        const juce::String what = replace ? slot_label(slot, v.chain.slots[slot].type) + " WITH"
                                          : juce::String(static_cast<int>(slot) + 1).paddedLeft('0', 2) + ", ON";
        text_cache::draw_fitted(g, what, a, juce::Justification::centredLeft, 2, 0.7f, colour_);
        break;
    }
    case Kind::pick: {
        // Issue #257: a dynamics effect (COMP) in the dynamics colour, the GR bars' grey.
        const auto type = ui::track_fx_addable[static_cast<std::size_t>(part.index())];
        const auto ink = ui::track_fx_dynamics(type) ? theme::master : colour_;
        theme::draw_frame(g, r, ink);
        g.setFont(theme::font(16.0f));
        text_cache::draw_fitted(g, str(ui::track_fx_name(type)), r.reduced(4, 0), juce::Justification::centred, 1, 0.6f,
                                ink);
        break;
    }
    case Kind::key_title: {
        // Issue #257: "KEY FOR" over "01 COMP", as + ADD's title.
        theme::draw_frame(g, r, colour_);
        auto a = r.reduced(10, 6);
        g.setFont(theme::font(12.0f));
        text_cache::draw(g, "KEY FOR", a.removeFromTop(16), juce::Justification::topLeft, false, colour_);
        g.setFont(theme::font(16.0f));
        const auto slot = ui_.strip_slot();
        text_cache::draw_fitted(g, slot_label(slot, v.chain.slots[slot % ui::track_fx_slots].type),
                                a.removeFromTop(40), juce::Justification::centredLeft, 2, 0.7f, colour_);
        g.setFont(theme::font(11.0f));
        text_cache::draw_fitted(g, str(ui::fx_key_title(v.chain.slots[slot % ui::track_fx_slots].type)), a,
                                juce::Justification::topLeft, 3, 0.7f, theme::dim(colour_));
        break;
    }
    case Kind::key_option: {
        // Issue #257: SELF and the row's tracks ("T03" over the name, in the
        // track's colour, a bar of it at the foot); the KEY in use filled;
        // this track and the tracks not in use dotted and dim.
        const auto slot = ui_.strip_slot() % ui::track_fx_slots;
        const auto type = v.chain.slots[slot].type;
        const auto options = ui::fx_key_options(type, row(), t);
        const auto k = static_cast<std::size_t>(part.index());
        if (k >= options.size()) {
            break;
        }
        const auto& o = options[k];
        const int key = ui::fx_key_shown(v.chain.slots[slot], t); // its own track is SELF
        const bool self = o.key == engine::fx_key_self || o.key == engine::fx_key_dry; // this track's own sound
        const auto track_ink = self ? colour_ : theme::track_colour(o.colour);
        if (o.state != ui::FxKeyOption::State::pick) {
            const auto ink = theme::dim(track_ink);
            g.setColour(ink);
            theme::dashed_frame(g, r.toFloat().reduced(0.5f), 2.0f, 3.0f);
            auto a = r.reduced(4, 6);
            if (o.state == ui::FxKeyOption::State::own) {
                g.setFont(theme::font(16.0f));
                text_cache::draw_fitted(g, str(o.label), a.removeFromTop(a.getHeight() / 2), juce::Justification::centred,
                                        1, 0.6f, ink);
                g.setFont(theme::font(10.0f));
                text_cache::draw_fitted(g, "THIS TRACK", a, juce::Justification::centredTop, 2, 0.6f, ink);
            } else {
                g.setFont(theme::font(11.0f));
                text_cache::draw_fitted(g, "NOT IN USE", a, juce::Justification::centred, 2, 0.6f, ink);
            }
            break;
        }
        const bool lit = o.key == key;
        const auto text_ink = lit ? theme::background : track_ink;
        if (lit) {
            g.setColour(track_ink);
            g.fillRect(r);
        } else {
            theme::draw_frame(g, r, track_ink);
            if (!self) {
                g.setColour(track_ink);
                g.fillRect(r.reduced(3).removeFromBottom(5));
            }
        }
        auto a = r.reduced(4, 6);
        if (!self && !lit) {
            a.removeFromBottom(6);
        }
        g.setFont(theme::font(18.0f));
        text_cache::draw_fitted(g, str(o.label), a.removeFromTop(a.getHeight() / 2 + 4), juce::Justification::centredBottom,
                                1, 0.6f, text_ink);
        g.setFont(theme::font(10.0f));
        text_cache::draw_fitted(g, str(ui::fx_key_caption(type, o)), a,
                                juce::Justification::centredTop, 2, 0.6f, text_ink);
        break;
    }
    case Kind::cancel: {
        theme::draw_frame(g, r, colour_);
        g.setFont(theme::font(15.0f));
        text_cache::draw(g, ui_.mode() == Mode::steps ? "DONE" : "CANCEL", r, juce::Justification::centred, false, colour_);
        break;
    }
    case Kind::steps_title: {
        // Issue #338: the slot, and what the steps show.
        const auto slot = ui_.strip_slot() % ui::track_fx_slots;
        const auto c = chop_view(slot);
        auto a = r.reduced(0, 2);
        g.setFont(theme::font(16.0f));
        text_cache::draw_fitted(g, slot_label(slot, v.chain.slots[slot].type), a.removeFromTop(22),
                                juce::Justification::centredLeft, 1, 0.7f, colour_);
        const auto text = c.modulated ? "PLAYS " + juce::String(engine::ChopEffect::pattern_name(c.pattern)) +
                                            ", MODULATED. YOURS ON TOP"
                          : c.loop < static_cast<int>(ui::chop_steps)
                              ? "STEPS 1-" + juce::String(c.loop) + " PLAY IN THIS METER AND RATE"
                              : juce::String("TAP OR DRAG THE STEPS");
        g.setFont(theme::font(11.0f));
        text_cache::draw_fitted(g, text, a, juce::Justification::topLeft, 3, 0.7f, c.modulated ? theme::lavender : colour_);
        break;
    }
    case Kind::steps_pattern: {
        // Issue #338: a pattern's name over its steps; the player's filled,
        // the one a modulator has it on framed in lavender.
        const auto slot = ui_.strip_slot() % ui::track_fx_slots;
        const auto& params = v.chain.slots[slot].params;
        const bool on = engine::ChopEffect::pattern_of(params) == part.index();
        if (on) {
            g.setColour(colour_);
            g.fillRect(r);
        } else {
            theme::draw_frame(g, r, colour_);
        }
        const auto ink = on ? theme::background : colour_;
        auto c = chop_view(slot);
        if (c.modulated && c.pattern == part.index()) {
            g.setColour(theme::lavender);
            g.drawRect(r, 3);
        }
        c.playing = part.index() == engine::ChopEffect::pattern_user ? engine::ChopEffect::user_steps_of(params)
                                                                      : engine::ChopEffect::preset_steps(part.index());
        c.step = -1;
        auto a = r.reduced(5, 8);
        const int n = static_cast<int>(ui::chop_steps);
        const auto steps = a.removeFromBottom(std::min(20, a.getHeight() / 3 + 2));
        mini_steps(g, steps.withSizeKeepingCentre(a.getWidth() / n * n, steps.getHeight()), c, ink);
        g.setFont(theme::font(15.0f));
        text_cache::draw_fitted(g, engine::ChopEffect::pattern_name(part.index()), a, juce::Justification::centred, 1, 0.6f, ink);
        break;
    }
    case Kind::gate: paint_gate(g, r, static_cast<std::size_t>(part.index())); break; // issue #336
    case Kind::comp_on: {
        const bool on = v.comp.on;
        if (on) {
            g.setColour(colour_);
            g.fillRect(r);
        } else {
            theme::draw_frame(g, r, theme::dim(colour_));
        }
        const auto ink = on ? theme::background : theme::dim(colour_);
        auto a = r.reduced(2, 4);
        g.setFont(theme::font(10.0f));
        text_cache::draw(g, "COMP", a.removeFromTop(13), juce::Justification::centred, false, ink);
        g.setFont(theme::font(14.0f));
        text_cache::draw(g, on ? "ON" : "OFF", a, juce::Justification::centred, false, ink);
        break;
    }
    case Kind::comp_head: {
        const auto ink = v.comp.on ? colour_ : theme::dim(colour_);
        auto a = r.reduced(0, 2);
        g.setFont(theme::font(15.0f));
        text_cache::draw(g, "COMP", a.removeFromTop(17), juce::Justification::centredLeft, false, ink);
        g.setFont(theme::font(11.0f));
        text_cache::draw_fitted(g, juce::String(juce::CharPointer_UTF8(ui::comp_summary(v.comp).c_str())),
                                a.removeFromTop(13), juce::Justification::centredLeft, 1, 0.6f, ink);
        const float gr = v.comp.on ? tv.comp_gr_db : 0.0f;
        text_cache::draw(g, "GR " + (gr > 0.05f ? "-" + juce::String(gr, 1) : juce::String("0.0")) + " DB", a,
                         juce::Justification::centredLeft, false, theme::master);
        break;
    }
    case Kind::comp_gr: {
        // The grey gain-reduction bar, from the top (never red, 0066 / 0067).
        g.setColour(theme::dim(theme::master));
        g.drawRect(r, 1);
        const float gr = v.comp.on ? std::clamp(tv.comp_gr_db, 0.0f, 24.0f) : 0.0f;
        g.setColour(theme::master);
        g.fillRect(r.withHeight(juce::roundToInt(gr / 24.0f * static_cast<float>(r.getHeight()))));
        break;
    }
    case Kind::comp_curve: draw_picture(g, ui::comp_picture(v.comp, 96), r, v.comp.on ? colour_ : theme::dim(colour_)); break;
    case Kind::meter: {
        const auto ink = v.channel.mute || solo_silenced(v) ? theme::dim(colour_) : colour_;
        if (folded) {
            // Two bars and the bar's peak; a red frame while CLIP is latched (a tap clears).
            if (tv.clip_latched) {
                g.setColour(theme::alarm);
                g.drawRect(r, 2);
            }
            auto a = r.reduced(4, 5);
            for (int s = 0; s < 2; ++s) {
                const auto bar = a.removeFromTop(6);
                a.removeFromTop(3);
                g.setColour(theme::dim(colour_));
                g.drawRect(bar, 1);
                const float pk = tv.out_peak[static_cast<std::size_t>(s)];
                g.setColour(pk > 1.0f && !solo_silenced(v) ? theme::alarm : ink);
                g.fillRect(bar.withWidth(juce::roundToInt(ui::meter_fill(pk) * static_cast<float>(bar.getWidth()))));
            }
            g.setFont(theme::font(11.0f));
            text_cache::draw(g, tv.clip_latched ? juce::String("CLIP") : str(ui::peak_text(tv.bar_peaks.back())), a,
                             juce::Justification::centred, false, tv.clip_latched ? theme::alarm : ink);
        } else {
            const int bw = (r.getWidth() - 4) / 2;
            vertical_meter(g, r.withWidth(bw), tv.out_peak[0], ink);
            vertical_meter(g, r.withTrimmedLeft(bw + 4), tv.out_peak[1], ink);
        }
        break;
    }
    case Kind::clip: {
        if (tv.clip_latched) {
            g.setColour(theme::alarm);
            g.fillRect(r);
            auto a = r.reduced(4, 4);
            g.setFont(theme::font(16.0f));
            text_cache::draw(g, "CLIP", a.removeFromTop(20), juce::Justification::centred, false, theme::background);
            g.setFont(theme::font(9.0f));
            text_cache::draw_fitted(g, "TAP TO CLEAR", a, juce::Justification::centred, 1, 0.6f, theme::background);
        } else {
            theme::draw_frame(g, r, theme::dim(colour_));
            auto a = r.reduced(4, 4);
            g.setFont(theme::font(10.0f));
            text_cache::draw(g, "BAR PEAK", a.removeFromTop(13), juce::Justification::centred, false, colour_);
            g.setFont(theme::font(15.0f));
            text_cache::draw(g, str(ui::peak_text(tv.bar_peaks.back())), a, juce::Justification::centred, false, colour_);
        }
        break;
    }
    case Kind::history: {
        auto a = r;
        g.setFont(theme::font(10.0f));
        text_cache::draw(g, "LAST 8 BARS", a.removeFromTop(13), juce::Justification::centredLeft, false, colour_);
        g.setColour(theme::dim(colour_));
        g.drawRect(a, 1);
        a = a.reduced(3);
        const int w = std::max(2, (a.getWidth() - 7 * 2) / 8);
        for (int k = 0; k < 8; ++k) {
            const float p = tv.bar_peaks[static_cast<std::size_t>(k)];
            const int h = juce::roundToInt(ui::meter_fill(p) * static_cast<float>(a.getHeight()));
            g.setColour(p > 1.0f ? theme::alarm : colour_);
            g.fillRect(a.getX() + k * (w + 2), a.getBottom() - h, w, h);
        }
        break;
    }
    case Kind::mute_solo: {
        // ADR 0332: one button, OFF / MUTE / SOLO; filled when not OFF (the
        // inverted block, 0052). OFF dims (never red) while another track's
        // solo silences this one, and says so where there is room.
        const auto state = ui::mute_solo_of(v.channel.mute, v.solo);
        const bool on = state != ui::MuteSolo::off;
        const bool silenced = solo_silenced(v);
        const auto ink = silenced ? theme::dim(colour_) : colour_;
        if (on) {
            g.setColour(colour_);
            g.fillRect(r);
        } else {
            theme::draw_frame(g, r, ink);
        }
        const juce::String word = ui::mute_solo_text(state);
        auto a = r.reduced(2, 4);
        if (silenced && !folded) {
            g.setFont(theme::font(15.0f));
            text_cache::draw(g, word, a.removeFromTop(22), juce::Justification::centred, false, ink);
            g.setFont(theme::font(9.0f));
            text_cache::draw_fitted(g, "OTHER SOLO", a, juce::Justification::centred, 2, 0.6f, ink);
        } else {
            g.setFont(theme::font(folded ? 13.0f : 15.0f));
            text_cache::draw_fitted(g, word, a, juce::Justification::centred, 1, 0.6f, on ? theme::background : ink);
        }
        break;
    }
    case Kind::cue: {
        const bool on = v.cue;
        const auto& outs = model_.state().outputs;
        if (outs.known() && !outs.cue_available()) {
            // 0066: on a 2-output device the CUE square is dotted (issue #87).
            g.setColour(theme::dim(colour_));
            theme::dashed_frame(g, r.toFloat().reduced(0.5f), 1.5f, 2.5f);
            auto a = r.reduced(2, 4);
            g.setFont(theme::font(13.0f));
            text_cache::draw(g, "CUE", a.removeFromTop(18), juce::Justification::centred, false, theme::dim(colour_));
            g.setFont(theme::font(9.0f));
            text_cache::draw_fitted(g, "NEEDS 4 OUTS", a, juce::Justification::centred, 2, 0.6f, theme::dim(colour_));
            break;
        }
        if (on) {
            g.setColour(colour_);
            g.fillRect(r);
        } else {
            theme::draw_frame(g, r, colour_);
        }
        const auto ink = on ? theme::background : colour_;
        auto a = r.reduced(2, 4);
        if (on && !v.cue_live) {
            // 0093: without a live cue pair a cued track stays on MAIN.
            g.setFont(theme::font(13.0f));
            text_cache::draw(g, "CUE", a.removeFromTop(18), juce::Justification::centred, false, ink);
            g.setFont(theme::font(9.0f));
            text_cache::draw_fitted(g, "NO CUE OUT", a, juce::Justification::centred, 2, 0.6f, ink);
        } else {
            g.setFont(theme::font(13.0f));
            text_cache::draw(g, "CUE", a, juce::Justification::centred, false, ink);
        }
        break;
    }
    case Kind::master: {
        theme::draw_frame(g, r, theme::master);
        g.setFont(theme::font(13.0f));
        text_cache::draw_fitted(g, juce::String(juce::CharPointer_UTF8("F4 MASTER \xe2\x96\xb8")), r.reduced(4, 0),
                                juce::Justification::centred, 1, 0.6f, theme::master);
        break;
    }
    }
}

void TrackFxComponent::paint_head(juce::Graphics& g, juce::Rectangle<int> r, std::size_t slot, bool selected,
                                  const juce::String& flash) const
{
    const auto& l = looks_[slot];
    const juce::String number(static_cast<int>(slot) + 1);
    const auto meter = [&](juce::Rectangle<int> bar, juce::Colour lit_ink, juce::Colour unlit) {
        segment_meter(g, bar, l.meter, lit_ink, unlit);
    };
    if (l.empty) {
        // + ADD (in a strip: here instead; in the peek: turn the page to it).
        g.setColour(colour_);
        dashed_rect(g, r, 4, 3);
        g.setFont(theme::font(14.0f));
        text_cache::draw_fitted(g, number + "  + ADD", r.reduced(4, 0), juce::Justification::centred, 1, 0.6f, colour_);
    } else if (ui::track_fx_head_wide(ui::Rect{r.getX(), r.getY(), r.getWidth(), r.getHeight()})) {
        const bool live = l.on && !l.bypassed;
        const auto ink = live ? colour_ : theme::dim(colour_);
        // The ON square: filled on, hollow off (28 px in its 44 px target).
        const juce::Rectangle<int> square(8, (r.getHeight() - 28) / 2, 28, 28);
        g.setColour(ink);
        if (l.on) {
            g.fillRect(square);
        } else {
            g.drawRect(square, 1);
        }
        auto body = r.withTrimmedLeft(48).reduced(0, 1);
        g.setFont(theme::font(r.getHeight() >= 80 ? 18.0f : 15.0f));
        auto name_row = body.removeFromTop(r.getHeight() >= 80 ? 21 : 17);
        if (l.chop && !chop_grids_[slot]->isVisible()) {
            // Issue #338: CHOP's steps beside its name, where its slot isn't shown.
            mini_steps(g, name_row.removeFromRight(name_row.getWidth() >= 132 ? 64 : 48).withTrimmedBottom(2), *l.chop, ink);
            name_row.removeFromRight(4);
        }
        text_cache::draw_fitted(g, str(l.name), name_row, juce::Justification::centredLeft, 1, 0.6f, ink);
        g.setFont(theme::font(11.0f));
        auto line = body.removeFromTop(14);
        // A GATE's light (issue #336) has its own place over the slot's tiles;
        // a head without it (folded, the peek) says OPEN or CLOSED here.
        const bool light_shown = gates_[slot]->isVisible();
        if (l.gr && !light_shown && flash.isEmpty()) {
            // Issue #257: COMP's GR, live, first on the settings line in the
            // dynamics grey ("GR -4.5"), the settings after it.
            const auto gr = head_readout(l);
            const int w = std::min(line.getWidth(), juce::roundToInt(text_cache::width(theme::font(11.0f), gr)) + 1);
            text_cache::draw_fitted(g, gr, line.removeFromLeft(w), juce::Justification::centredLeft, 1, 0.6f,
                                    live ? theme::master : theme::dim(theme::master));
            line.removeFromLeft(8);
        }
        // A learned control's value for a moment (issue #219), else the settings.
        text_cache::draw_fitted(g, flash.isNotEmpty() ? flash : juce::String(juce::CharPointer_UTF8(l.summary.c_str())),
                                line, juce::Justification::centredLeft, 1, 0.6f, flash.isNotEmpty() ? theme::lavender : ink);
        meter(body.removeFromBottom(7), ink, theme::dim(colour_).withMultipliedAlpha(0.6f));
    } else {
        // Under 110 px the whole head is the ON toggle: filled while on.
        const bool live = l.on && !l.bypassed;
        const auto ink = live ? colour_ : theme::dim(colour_);
        if (l.on) {
            g.setColour(ink);
            g.fillRect(r);
        } else {
            g.setColour(ink);
            g.drawRect(r, 1);
        }
        const auto text_ink = l.on ? theme::background : ink;
        auto a = r.reduced(5, 4);
        g.setFont(theme::font(14.0f));
        text_cache::draw_fitted(g, flash.isNotEmpty() ? flash : number + " " + str(ui::track_fx_code(view().chain.slots[slot].type)),
                                a.removeFromTop(16), juce::Justification::centredLeft, 1, 0.6f, text_ink);
        if (l.gr && a.getHeight() >= 18) {
            // Issue #257: COMP's GR on its own line ("GR -4.5"), under the code.
            g.setFont(theme::font(11.0f));
            text_cache::draw_fitted(g, head_readout(l),
                                    a.withTrimmedBottom(8), juce::Justification::centredLeft, 1, 0.6f,
                                    l.on ? theme::background : theme::dim(theme::master));
        }
        const auto level = a.removeFromBottom(7);
        if (l.chop) { // issue #338: its steps between the code and the meter
            mini_steps(g, a.withTrimmedTop(1).withTrimmedBottom(2), *l.chop, text_ink);
        }
        meter(level, text_ink, l.on ? theme::background.withAlpha(0.5f) : theme::dim(colour_).withMultipliedAlpha(0.6f));
    }
    if (flash.isNotEmpty()) {
        g.setColour(theme::lavender);
        g.drawRect(r, 2);
    }
    if (selected) {
        // The strip's slot (ADR 0248).
        g.setColour(theme::lavender);
        g.drawRect(r, 3);
    }
}

void TrackFxComponent::paint_gate(juce::Graphics& g, juce::Rectangle<int> r, std::size_t slot) const
{
    // Issue #336 (ADR 0383): the light, filled while the gate is open and an
    // empty frame while it is closed, so it reads from across a stage; then
    // the reduction, its number over a bar that is full when the gate has
    // closed all the way to its RANGE, in the dynamics grey.
    const auto& l = looks_[slot];
    const bool live = l.gate != ui::GateLight::off && shown_pick() != slot;
    const auto ink = live ? colour_ : theme::dim(colour_);
    const auto grey = live ? theme::master : theme::dim(theme::master);
    auto a = r;
    const auto light = a.removeFromLeft(r.getWidth() / 2);
    a.removeFromLeft(6);
    const bool open = l.gate == ui::GateLight::open;
    g.setColour(ink);
    if (open) {
        g.fillRect(light);
    } else {
        g.drawRect(light, 1);
    }
    g.setFont(theme::font(18.0f));
    text_cache::draw_fitted(g, str(ui::gate_light_text(l.gate)), light.reduced(4, 0), juce::Justification::centred, 1, 0.6f,
                            open ? theme::background : ink);
    const auto bar = a.removeFromBottom(12);
    g.setFont(theme::font(13.0f));
    text_cache::draw_fitted(g, str(ui::fx_gr_text(static_cast<float>(l.gr_tenths) / 10.0f)), a,
                            juce::Justification::centredLeft, 1, 0.6f, grey);
    g.setColour(theme::dim(theme::master));
    g.drawRect(bar, 1);
    g.setColour(grey);
    g.fillRect(bar.withWidth(juce::roundToInt(l.gate_fill * static_cast<float>(bar.getWidth()))));
}

void TrackFxComponent::paint_pick_head(juce::Graphics& g, juce::Rectangle<int> r, std::size_t slot) const
{
    // Issue #230 (ADR 0266): ◂ name ▸; from 200 px the name, the settings and
    // the meter between the arrows, narrower the type's code alone.
    const auto& l = looks_[slot];
    const auto ph = ui::layout_track_fx_pick_head({r.getX(), r.getY(), r.getWidth(), r.getHeight()});
    move_arrow(g, to_juce(ph.left), true, ui::track_fx_can_move(slot, -1));
    move_arrow(g, to_juce(ph.right), false, ui::track_fx_can_move(slot, +1));
    const bool live = l.on && !l.bypassed;
    const auto ink = live ? colour_ : theme::dim(colour_);
    auto body = to_juce(ph.name);
    if (r.getWidth() >= ui::track_fx::pick_name_wide) {
        body = body.reduced(0, 1);
        g.setFont(theme::font(15.0f));
        text_cache::draw_fitted(g, str(l.name), body.removeFromTop(17), juce::Justification::centredLeft, 1, 0.6f, ink);
        g.setFont(theme::font(11.0f));
        text_cache::draw_fitted(g, juce::String(juce::CharPointer_UTF8(l.summary.c_str())), body.removeFromTop(14),
                                juce::Justification::centredLeft, 1, 0.6f, ink);
        segment_meter(g, body.removeFromBottom(7), l.meter, ink, theme::dim(colour_).withMultipliedAlpha(0.6f));
    } else {
        g.setFont(theme::font(18.0f));
        text_cache::draw_fitted(g, str(ui::track_fx_code(view().chain.slots[slot].type)), body,
                                juce::Justification::centred, 1, 0.6f, ink);
    }
}

std::optional<std::size_t> TrackFxComponent::shown_pick() const noexcept
{
    const auto p = ui_.picked();
    if (!p || folded() || ui_.mode() != Mode::slots || ui_.view() != ui::TrackFxUi::View::slots ||
        layout_.slots[*p].empty()) {
        return std::nullopt;
    }
    return p;
}

bool TrackFxComponent::toast_shown() const
{
    // The note for 5 s after a move; learning with a slot picked, UNDO MOVE
    // shows as a learn target even without one.
    return ui_.mode() == Mode::slots && (!ui_.move_note().empty() || (learning() && shown_pick()));
}

bool TrackFxComponent::undo_shown() const
{
    return toast_shown() && (learning() || undo_available());
}

bool TrackFxComponent::undo_available() const
{
    const auto& v = view();
    const auto t = track();
    return ui_.undo_paste(v.chain, t, now_ms_).has_value() || ui_.undo_move(v.chain, t, now_ms_).has_value();
}

juce::String TrackFxComponent::toast_text() const
{
    if (!ui_.move_note().empty()) {
        return str(ui_.move_note());
    }
    return juce::String(juce::CharPointer_UTF8("\xe2\x97\x80 \xe2\x96\xb6 MOVE IT \xc2\xb7 UNDO TAKES IT BACK"));
}

void TrackFxComponent::place_toast()
{
    // Issue #230: at the bottom of the effect's slot (picked, its tiles are
    // dimmed and take no touches anyway), shifted left to stay clear of the
    // channel end; in SPECTRUM under its head; at 64 in the row's middle,
    // beside its head (after it, or before it where there is no room). The
    // note as wide as its text, UNDO MOVE after it.
    const bool shown = toast_shown();
    const bool undo = undo_shown();
    if (!shown) {
        move_note_->setVisible(false);
        move_undo_->setVisible(false);
        return;
    }
    const int lo = layout_.chain.right() + 8;
    const int right_max = (layout_.end.empty() ? getWidth() : layout_.end.x) - 8;
    const int undo_w = undo ? toast_undo_w + 4 : 0;
    const int text_w = juce::roundToInt(text_cache::width(theme::font(toast_font), toast_text())) + 20;
    // The effect's slot: the one moved (flashing), else the picked one.
    const auto at = ui_.move_flash() ? ui_.move_flash() : ui_.picked() ? ui_.picked() : ui_.last_touched();
    ui::Rect anchor{lo, 0, 0, 0};
    if (at && *at < ui::track_fx_slots) {
        anchor = spectrum_shown()                 ? spec_layout_.heads[*at]
                 : !layout_.slots[*at].empty()    ? layout_.slots[*at]
                 : !layout_.peek_heads[*at].empty() ? layout_.peek_heads[*at]
                                                    : anchor;
    }
    int room = right_max - lo;
    int left = anchor.x + 4;
    if (folded()) {
        // Beside the head, on the side with more room, never over it; the
        // note squeezed (or gone, UNDO MOVE alone) to fit.
        const int after = right_max - (anchor.right() + 4);
        const int before = anchor.x - 4 - lo;
        room = std::max(after, before);
        left = after >= before ? anchor.right() + 4 : -1;
    }
    int note_w = std::max(0, std::min(text_w, room - undo_w));
    if (folded() && note_w < 80) {
        note_w = 0;
    }
    const int w = note_w + undo_w;
    if (left < 0) {
        left = anchor.x - 4 - w; // before the head
    }
    left = std::clamp(left, lo, std::max(lo, right_max - w));
    const int y = folded() ? (getHeight() - toast_h) / 2 : getHeight() - 10 - toast_h;
    move_note_->setBounds(left, y, note_w, toast_h);
    move_note_->setVisible(note_w > 0);
    move_undo_->setBounds(left + note_w + 4, y, toast_undo_w, toast_h);
    move_undo_->setVisible(undo);
    move_note_->toFront(false);
    move_undo_->toFront(false);
    move_note_->set_look(look_of(*move_note_));
    move_undo_->set_look(look_of(*move_undo_));
}

void TrackFxComponent::update_frames()
{
    // Issue #230: the picked slot's 2 px frame and the moved slot's 3 px
    // flash, round whatever shows that slot (the full slot, a peek head, a
    // head above the spectrum, a folded head); drawn over the children.
    // A full slot's frames lie in the gap round it (3 px), clear of its
    // tiles; a head's inside it.
    juce::Rectangle<int> pick;
    if (const auto p = shown_pick()) {
        pick = to_juce(layout_.slots[*p]).expanded(3);
    }
    juce::Rectangle<int> flash;
    if (const auto f = ui_.move_flash(); f && ui_.mode() == Mode::slots) {
        if (spectrum_shown()) {
            flash = to_juce(spec_layout_.heads[*f]);
        } else if (!layout_.slots[*f].empty()) {
            flash = folded() ? slots_[*f]->getBounds() : to_juce(layout_.slots[*f]).expanded(3); // folded: the head
        } else {
            flash = to_juce(layout_.peek_heads[*f]);
        }
    }
    if (pick != pick_drawn_) {
        repaint(pick_drawn_.getUnion(pick));
        pick_drawn_ = pick;
    }
    if (flash != flash_drawn_) {
        repaint(flash_drawn_.getUnion(flash));
        flash_drawn_ = flash;
    }
}

bool TrackFxComponent::move_fx(int direction)
{
    // Issue #230 (ADR 0266): the picked slot, else the last touched, one step
    // with the engine's neighbour MOVE (a strip open: not here).
    const auto slot = ui_.move_slot();
    const auto& v = view();
    if (ui_.mode() != Mode::slots || !slot || *slot >= ui::track_fx_slots ||
        v.chain.slots[*slot].type == EffectType::none || !ui::track_fx_can_move(*slot, direction)) {
        return false;
    }
    const auto t = track();
    if (!model_.move_track_fx(t, *slot, direction)) {
        return false;
    }
    ui_.moved_fx(*slot, direction, view().chain, t, now_ms_, folded());
    laid_key_.clear();
    if (isVisible()) {
        after_change();
    }
    return true;
}

bool TrackFxComponent::undo_move()
{
    const auto t = track();
    const auto u = ui_.undo_move(view().chain, t, now_ms_);
    if (!u) {
        return false;
    }
    // Back the way it came: the effect's neighbour moves, reversed.
    const int direction = u->to < u->at ? -1 : +1;
    std::size_t at = u->at;
    while (at != u->to && model_.move_track_fx(t, at, direction)) {
        at = static_cast<std::size_t>(static_cast<int>(at) + direction);
    }
    ui_.undone({u->at, at}, view().chain, now_ms_, folded());
    laid_key_.clear();
    if (isVisible()) {
        after_change();
    }
    return true;
}

// ---------------------------------------------------------------------------
// COPY / PASTE (issue #231; ADR 0268, 0270, 0271)

bool TrackFxComponent::copy_fx(std::size_t slot, bool strip)
{
    auto clip = ui::fx_copy<ui::TrackFxClipOps>(model_, track(), slot);
    if (!clip) {
        return false;
    }
    const auto note = ui::fx_copied_note(ui::track_fx_name(clip->settings.type));
    clipboard_ = std::move(clip);
    ui_.touched(slot);
    if (strip) {
        note_ = str(note); // the edit strip's note line; the strip stays
    } else {
        ui_.copied(note, now_ms_);
    }
    laid_key_.clear(); // PASTE's name, + ADD's PASTE
    if (isVisible()) {
        after_change();
    }
    return true;
}

bool TrackFxComponent::paste_fx(std::size_t slot)
{
    if (!clipboard_ || slot >= ui::track_fx_slots) {
        return false;
    }
    const auto t = track();
    auto p = ui::fx_paste<ui::TrackFxClipOps>(model_, t, slot, *clipboard_);
    if (!p) {
        return false;
    }
    const auto replaced = p->replaced ? ui::track_fx_name(p->replaced->settings.type) : std::string();
    auto note = ui::fx_pasted_note(ui::track_fx_name(p->pasted.type), replaced, slot, p->not_made_full,
                                   p->not_made_refused);
    // From a strip: it closes on the slot (its page), as after + ADD or REPLACE.
    if (ui_.mode() == Mode::add) {
        ui_.added();
    } else if (ui_.mode() != Mode::slots) {
        ui_.replaced();
    }
    ui_.pasted(slot, p->pasted.type, t, std::move(note), now_ms_);
    last_paste_ = std::move(p);
    laid_key_.clear();
    if (isVisible()) {
        after_change();
    }
    return true;
}

bool TrackFxComponent::undo_paste()
{
    const auto t = track();
    if (!last_paste_ || last_paste_->track != t || !ui_.undo_paste(view().chain, t, now_ms_)) {
        return false;
    }
    const auto u = ui::fx_undo_paste<ui::TrackFxClipOps>(model_, *last_paste_);
    if (!u) {
        return false;
    }
    last_paste_.reset();
    const auto restored = u->restored ? ui::track_fx_name(u->restored->type) : std::string();
    ui_.unpasted(u->slot, ui::fx_unpasted_note(restored, u->slot, u->not_made), now_ms_);
    laid_key_.clear();
    if (isVisible()) {
        after_change();
    }
    return true;
}

bool TrackFxComponent::undo()
{
    return undo_paste() || undo_move();
}

bool TrackFxComponent::key_copy_paste(bool paste)
{
    // Ctrl+C / Ctrl+V while a slot is picked (ADR 0268); otherwise the key
    // is not the tab's.
    const auto p = shown_pick();
    if (!p) {
        return false;
    }
    (void)(paste ? paste_fx(*p) : copy_fx(*p, false));
    return true;
}

void TrackFxComponent::learned_pick(std::size_t slot)
{
    // A learned trackfx_fxN_pick: at 64 no pick shows; the slot becomes the
    // one a learned move moves, and its head flashes. In SPECTRUM back to
    // SLOTS on its page, as a tap on its name there.
    const auto& v = view();
    if (assigning_ || slot >= ui::track_fx_slots || v.chain.slots[slot].type == EffectType::none ||
        ui_.mode() != Mode::slots) {
        return;
    }
    if (folded()) {
        ui_.touched(slot);
        ui_.flash(slot, now_ms_);
        return;
    }
    if (ui_.view() == ui::TrackFxUi::View::spectrum) {
        ui_.show(slot);
    }
    (void)ui_.pick(slot, v.chain, now_ms_);
}

bool TrackFxComponent::escape()
{
    if (ui_.mode() == Mode::key || ui_.mode() == Mode::steps) {
        ui_.back(); // issue #257: Esc closes a COMP's KEY list, as CANCEL; a CHOP's big steps (issue #338)
        if (isVisible()) {
            after_change();
        }
        return true;
    }
    if (!ui_.picked()) {
        return false;
    }
    ui_.end_pick();
    if (isVisible()) {
        after_change();
    }
    return true;
}

void TrackFxComponent::set_assigning(bool on)
{
    if (on && ui_.picked()) {
        ui_.end_pick(); // no pick while assigning
        if (isVisible()) {
            after_change();
        }
    }
    assigning_ = on;
}

// ---------------------------------------------------------------------------
// CHOP's steps (issue #338; ADR 0369, 0387)

ui::ChopView TrackFxComponent::chop_view(std::size_t slot) const
{
    const auto& v = view();
    if (slot >= ui::track_fx_slots || v.chain.slots[slot].type != EffectType::chop) {
        return {};
    }
    const auto& s = v.chain.slots[slot];
    const auto beats = model_.state().transport.beats_per_bar;
    for (const auto& d : demo_chops_) {
        if (d.slot == slot) { // made up: no device needed
            const auto steps = d.pattern >= 0 ? engine::ChopEffect::preset_steps(d.pattern) : engine::ChopEffect::steps_of(s.params);
            return ui::chop_view(s, {static_cast<std::int8_t>(d.step), steps}, beats,
                                 d.pattern >= 0 ? std::optional<int>(d.pattern) : std::nullopt);
        }
    }
    // The choice a modulator has RATE and PATTERN on, as their tiles show it.
    const auto& mods = model_.modulators();
    const auto playing = [&](std::size_t param, const char* key) -> std::optional<int> {
        if (mods.readouts.empty()) {
            return std::nullopt;
        }
        const auto spec = ui::track_fx_ctl_value_spec(s, *ui::track_fx_control_index(EffectType::chop, key));
        return ui::mod_brackets_of(mods, engine::track_fx_address(track(), slot, param), spec).length;
    };
    return ui::chop_view(s, model_.track_fx_step(track(), slot), beats, playing(engine::ChopEffect::pattern, "pattern"),
                         playing(engine::ChopEffect::rate, "rate"));
}

void TrackFxComponent::set_steps(std::size_t slot, std::uint16_t steps)
{
    write(track(), slot, ui::track_fx_set_steps(view().chain.slots[slot % ui::track_fx_slots], steps));
    after_change();
}

void TrackFxComponent::open_steps(std::size_t slot)
{
    ui_.touched(slot);
    ui_.open_steps(slot);
    after_change();
}

// ---------------------------------------------------------------------------
// The KEY of COMP (issue #257) and GATE (issue #336)

const ui::TrackList& TrackFxComponent::row() const
{
    if (track_list) {
        return track_list();
    }
    // No TRACKS row (tests): the engine's first tracks, in order.
    const auto n = std::max<std::size_t>(1, std::min(model_.state().track_count, ui::max_tracks));
    if (!own_row_ || own_row_->count() != n) {
        own_row_.emplace(ui::max_tracks, n);
    }
    return *own_row_;
}

std::vector<int> TrackFxComponent::key_choices_of(EffectType type, std::size_t track) const
{
    return ui::fx_key_choices(type, row(), track);
}

int TrackFxComponent::key_choice_index(const engine::FxSlotStatus& slot, std::size_t track) const
{
    const auto keys = key_choices_of(slot.type, track);
    auto it = std::find(keys.begin(), keys.end(), ui::fx_key_shown(slot, track));
    if (it == keys.end()) {
        it = std::find(keys.begin(), keys.end(), engine::fx_key_self); // a track off the row
    }
    return static_cast<int>(it - keys.begin());
}

std::vector<int> TrackFxComponent::key_choices(EffectType type) const
{
    return key_choices_of(type, track());
}

bool TrackFxComponent::is_key_ctl(EffectType type, std::size_t ctl) noexcept
{
    return engine::effect_has_key(type) && ctl == ui::track_fx_control_index(type, "key");
}

} // namespace pun::app
