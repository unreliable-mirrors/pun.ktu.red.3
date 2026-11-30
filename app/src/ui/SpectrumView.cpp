// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "SpectrumView.h"

#include "TextCache.h"
#include "Theme.h"

#include <algorithm>
#include <cmath>

namespace pun::app {

namespace {

juce::String str(const std::string& s)
{
    return juce::String(juce::CharPointer_UTF8(s.data()), s.size());
}

void fill_each(juce::Graphics& g, const juce::RectangleList<int>& list)
{
    for (const auto& r : list) {
        g.fillRect(r);
    }
}

constexpr float grid_faint = 0.12f;
constexpr float grid_strong = 0.3f;

} // namespace

SpectrumView::SpectrumView() : caption_colour_(theme::master), frame_colour_(theme::master)
{
    setOpaque(true);
    setWantsKeyboardFocus(false);
    setMouseClickGrabsKeyboardFocus(false);
    setMouseCursor(juce::MouseCursor::CrosshairCursor);
}

void SpectrumView::set_curves(std::vector<Curve> curves)
{
    const auto same = [](const Curve& a, const Curve& b) {
        return a.analyzer == b.analyzer && a.colour == b.colour && a.filled == b.filled && a.dashed == b.dashed &&
               a.peak == b.peak && a.label == b.label;
    };
    if (curves.size() == curves_.size() && std::equal(curves.begin(), curves.end(), curves_.begin(), same)) {
        return;
    }
    curves_ = std::move(curves);
    repaint();
}

void SpectrumView::set_caption(const juce::String& caption, juce::Colour colour)
{
    if (caption != caption_ || colour != caption_colour_) {
        caption_ = caption;
        caption_colour_ = colour;
        repaint();
    }
}

void SpectrumView::set_frame_colour(juce::Colour colour)
{
    if (colour != frame_colour_) {
        frame_colour_ = colour;
        grid_ = {};
        repaint();
    }
}

void SpectrumView::set_readout(std::optional<double> x)
{
    if (x) {
        x = std::clamp(*x, 0.0, 1.0);
    }
    if (x != readout_) {
        readout_ = x;
        repaint();
    }
}

juce::Rectangle<float> SpectrumView::plot() const
{
    return getLocalBounds().toFloat().reduced(1.0f);
}

float SpectrumView::x_of(double x01) const
{
    const auto p = plot();
    return p.getX() + static_cast<float>(x01) * p.getWidth();
}

float SpectrumView::y_of(float db) const
{
    const auto p = plot();
    const float t = (ui::spectrum_top_db - std::clamp(db, ui::spectrum_floor_db, ui::spectrum_top_db)) /
                    (ui::spectrum_top_db - ui::spectrum_floor_db);
    return p.getY() + t * p.getHeight();
}

void SpectrumView::resized()
{
    grid_ = {};
}

void SpectrumView::touch(juce::Point<float> at)
{
    const auto p = plot();
    if (p.getWidth() <= 0.0f) {
        return;
    }
    const double x = std::clamp(static_cast<double>((at.x - p.getX()) / p.getWidth()), 0.0, 1.0);
    set_readout(x);
    if (on_touch) {
        on_touch(x);
    }
}

void SpectrumView::mouseDown(const juce::MouseEvent& e)
{
    touch(e.position);
}

void SpectrumView::mouseDrag(const juce::MouseEvent& e)
{
    touch(e.position);
}

juce::RectangleList<int> SpectrumView::columns(const ui::SpectrumAnalyzer& a, Columns kind, int thickness) const
{
    // Whole pixels: whole-pixel rectangles go to the GPU as they are (no
    // edge table, no antialiasing).
    const auto p = plot().toNearestInt();
    juce::RectangleList<int> out;
    const int n = std::max(1, p.getWidth());
    out.ensureStorageAllocated(n);
    const bool peaks = kind == Columns::peak;
    int last = 0;
    for (int i = 0; i < n; ++i) {
        const double x01 = (static_cast<double>(i) + 0.5) / static_cast<double>(n);
        const int y = juce::roundToInt(y_of(peaks ? a.peak_at(x01) : a.level_at(x01)));
        const int x = p.getX() + i;
        if (kind == Columns::fill) {
            if (y < p.getBottom()) {
                out.addWithoutMerging({x, y, 1, p.getBottom() - y});
            }
            continue;
        }
        const int prev = i == 0 ? y : last;
        last = y;
        if (kind == Columns::dashed && i % 9 >= 5) {
            continue; // 5 px on, 4 off
        }
        const int top = std::min(prev, y) - thickness / 2;
        const int bottom = std::max(prev, y) + (thickness + 1) / 2;
        out.addWithoutMerging({x, top, 1, std::max(1, bottom - top)});
    }
    return out;
}

void SpectrumView::paint_grid(juce::Graphics& g) const
{
    g.fillAll(theme::background);
    const auto p = plot();
    const auto ink = theme::lavender;
    const auto vline = [&](double hz, float alpha) {
        g.setColour(ink.withAlpha(alpha));
        g.fillRect(juce::Rectangle<float>(std::round(x_of(ui::spectrum_x(hz))), p.getY(), 1.0f, p.getHeight()));
    };
    for (const double decade : {10.0, 100.0, 1000.0}) {
        for (int k = 2; k <= 9; ++k) {
            const double hz = decade * k;
            if (hz > ui::spectrum_low_hz && hz < ui::spectrum_high_hz) {
                vline(hz, grid_faint);
            }
        }
    }
    for (const double hz : {100.0, 1000.0, 10000.0}) {
        vline(hz, grid_strong);
    }
    for (const float db : {-30.0f, -60.0f}) {
        g.setColour(ink.withAlpha(grid_faint));
        g.fillRect(juce::Rectangle<float>(p.getX(), std::round(y_of(db)), p.getWidth(), 1.0f));
    }
    // Labels: the frequencies along the bottom, the dB lines at the left.
    g.setFont(theme::font(9.0f));
    const auto label_ink = ink.withAlpha(0.7f);
    const bool wide = p.getWidth() > 600.0f;
    struct L {
        double hz;
        const char* text;
    };
    std::vector<L> labels{{50, "50"}, {100, "100"}, {200, "200"}, {500, "500"}, {1000, "1K"},
                          {2000, "2K"}, {5000, "5K"}, {10000, "10K"}};
    if (wide) {
        labels.insert(labels.begin(), L{30, "30"});
        labels.push_back(L{20000, "20K"});
    }
    for (const auto& l : labels) {
        const float x = x_of(ui::spectrum_x(l.hz));
        const juce::String t(l.text);
        const float w = text_cache::width(theme::font(9.0f), t) + 2.0f;
        auto box = juce::Rectangle<float>(x - w / 2.0f, p.getBottom() - 13.0f, w, 11.0f);
        if (box.getRight() > p.getRight() - 2.0f) {
            box.setX(p.getRight() - 2.0f - w);
        }
        text_cache::draw(g, t, box, juce::Justification::centred, false, label_ink);
    }
    const auto db_ink = ink.withAlpha(0.6f);
    text_cache::draw(g, juce::String(juce::CharPointer_UTF8("\xe2\x88\x92" "30 DB")),
                     juce::Rectangle<float>(p.getX() + 4.0f, y_of(-30.0f) - 12.0f, 60.0f, 11.0f),
                     juce::Justification::centredLeft, false, db_ink);
    text_cache::draw(g, juce::String(juce::CharPointer_UTF8("\xe2\x88\x92" "60")),
                     juce::Rectangle<float>(p.getX() + 4.0f, y_of(-60.0f) - 12.0f, 60.0f, 11.0f),
                     juce::Justification::centredLeft, false, db_ink);
    g.setColour(frame_colour_);
    g.drawRect(getLocalBounds(), 1);
}

std::vector<SpectrumView::Part> SpectrumView::readout_parts() const
{
    std::vector<Part> parts;
    if (!readout_ || curves_.empty() || curves_.front().analyzer == nullptr) {
        return parts;
    }
    const double x = *readout_;
    parts.push_back({str(ui::spectrum_readout(*curves_.front().analyzer, x).text), theme::lavender});
    for (std::size_t i = 1; i < curves_.size(); ++i) {
        const auto& c = curves_[i];
        if (c.analyzer != nullptr && c.label.isNotEmpty()) {
            parts.push_back({juce::String(juce::CharPointer_UTF8(" \xc2\xb7 ")) + c.label + " " +
                                 str(ui::spectrum_db_text(c.analyzer->level_at(x))),
                             c.colour});
        }
    }
    return parts;
}

juce::String SpectrumView::readout_text() const
{
    juce::String s;
    for (const auto& p : readout_parts()) {
        s << p.text;
    }
    return s;
}

void SpectrumView::paint(juce::Graphics& g)
{
    // The frame, grid and labels: an image per size and display scale.
    const float scale = g.getInternalContext().getPhysicalPixelScaleFactor();
    const int iw = juce::roundToInt(static_cast<float>(getWidth()) * scale);
    const int ih = juce::roundToInt(static_cast<float>(getHeight()) * scale);
    if (iw <= 0 || ih <= 0) {
        return;
    }
    if (grid_.isNull() || grid_scale_ != scale || grid_.getWidth() != iw || grid_.getHeight() != ih) {
        grid_ = juce::Image(juce::Image::ARGB, iw, ih, true, juce::SoftwareImageType());
        juce::Graphics ig(grid_);
        ig.addTransform(juce::AffineTransform::scale(scale));
        paint_grid(ig);
        grid_scale_ = scale;
    }
    g.drawImage(grid_, getLocalBounds().toFloat());

    {
        // Each curve as one rectangle per pixel column (the fill from the
        // curve down, the line spanning this column's and the last one's
        // level): a list of rectangles is far cheaper to draw than a stroked
        // path (paths cost about 1.2 ms a paint with MAIN and 4 overlays at
        // 1920; issue #226).
        juce::Graphics::ScopedSaveState clip(g);
        g.reduceClipRegion(plot().toNearestInt());
        for (const auto& c : curves_) {
            if (c.analyzer == nullptr) {
                continue;
            }
            if (c.filled) {
                g.setColour(c.colour.withAlpha(0.3f));
                fill_each(g, columns(*c.analyzer, Columns::fill, 0));
            }
            g.setColour(c.colour);
            fill_each(g, columns(*c.analyzer, c.dashed ? Columns::dashed : Columns::line, 2));
        }
        for (const auto& c : curves_) {
            if (c.analyzer != nullptr && c.peak) {
                g.setColour(theme::lavender.withAlpha(0.75f));
                fill_each(g, columns(*c.analyzer, Columns::peak, 1));
            }
        }
    }

    // The caption, top left.
    g.setFont(theme::font(10.0f));
    float caption_right = 6.0f;
    if (caption_.isNotEmpty()) {
        const float w = text_cache::width(theme::font(10.0f), caption_) + 6.0f;
        const juce::Rectangle<float> box(6.0f, 6.0f, w, 14.0f);
        g.setColour(theme::background);
        g.fillRect(box);
        text_cache::draw(g, caption_, box, juce::Justification::centred, false, caption_colour_);
        caption_right = box.getRight();
    }

    // The readout: a dotted line and the box at the top, beside the caption.
    if (!readout_) {
        return;
    }
    const auto p = plot();
    const float cx = std::round(x_of(*readout_));
    g.setColour(theme::lavender);
    for (float y = p.getY(); y < p.getBottom(); y += 5.0f) {
        g.fillRect(juce::Rectangle<float>(cx, y, 1.0f, std::min(2.0f, p.getBottom() - y)));
    }
    const auto parts = readout_parts();
    if (parts.empty()) {
        return;
    }
    // One line beside the caption when it fits; else two lines under it (the
    // first curve's, then the overlays': a narrow plot with 4 of them).
    const auto font = theme::font(10.0f);
    const auto width_of = [&](std::size_t from, std::size_t to) {
        float w = 0.0f;
        for (std::size_t i = from; i < to; ++i) {
            w += text_cache::width(font, parts[i].text);
        }
        return w;
    };
    const float one = width_of(0, parts.size()) + 12.0f;
    const bool two = one > p.getRight() - 6.0f - (caption_right + 8.0f) && parts.size() > 1;
    const float w = two ? std::max(width_of(0, 1), width_of(1, parts.size())) + 12.0f : one;
    const float lo = two ? p.getX() + 5.0f : caption_right + 8.0f;
    const float hi = p.getRight() - 6.0f - w;
    const float bx = hi < lo ? lo : std::clamp(cx - w / 2.0f, lo, hi);
    const juce::Rectangle<float> box(bx, two ? 24.0f : 6.0f, w, two ? 32.0f : 18.0f);
    g.setColour(theme::background);
    g.fillRect(box);
    g.setColour(theme::lavender);
    g.drawRect(box, 1.0f);
    g.setFont(font);
    float x = box.getX() + 6.0f;
    float y = box.getY() + 2.0f;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        auto text = parts[i].text;
        if (two && i == 1) {
            x = box.getX() + 6.0f; // the overlays on their own line
            y += 14.0f;
            text = text.fromFirstOccurrenceOf(juce::String(juce::CharPointer_UTF8("\xc2\xb7 ")), false, false);
        }
        const float pw = text_cache::width(font, text);
        text_cache::draw(g, text, juce::Rectangle<float>(x, y, pw + 1.0f, 14.0f), juce::Justification::centredLeft,
                         false, parts[i].colour);
        x += pw;
    }
}

} // namespace pun::app
