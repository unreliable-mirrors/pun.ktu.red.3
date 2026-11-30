// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "SpectrumView.h"

#include "TextCache.h"
#include "Theme.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace pun::app {

namespace {

juce::String str(const std::string& s)
{
    return juce::String(juce::CharPointer_UTF8(s.data()), s.size());
}

const juce::String& dot()
{
    static const juce::String d(juce::CharPointer_UTF8(" \xc2\xb7 "));
    return d;
}

constexpr float grid_faint = 0.12f;
constexpr float grid_strong = 0.3f;
constexpr std::size_t first_parts = 3; // the first curve's readout: "1.2K HZ · ", "-18 DB", " · D5 +37 CT"

// The levels as y in `box`, one per pixel column of it (its centre on the
// axis): `box` in the coordinates drawn in (physical pixels for the image).
void column_ys(const ui::SpectrumAnalyzer& a, juce::Rectangle<float> box, bool peak, std::vector<float>& ys)
{
    const int n = std::max(0, juce::roundToInt(box.getWidth()));
    ys.resize(static_cast<std::size_t>(n));
    for (int c = 0; c < n; ++c) {
        const double x = (static_cast<double>(c) + 0.5) / static_cast<double>(n);
        const float db = std::clamp(peak ? a.peak_at(x) : a.level_at(x), ui::spectrum_floor_db, ui::spectrum_top_db);
        const float t = (ui::spectrum_top_db - db) / (ui::spectrum_top_db - ui::spectrum_floor_db);
        ys[static_cast<std::size_t>(c)] = box.getY() + box.getHeight() * t;
    }
}

// The image's pixels inside the plot, written directly.
class Pixels {
public:
    Pixels(juce::Image& image, juce::Rectangle<float> box)
        : data_(image, juce::Image::BitmapData::readWrite),
          x0_(std::max(0, juce::roundToInt(box.getX()))),
          y0_(std::max(0, juce::roundToInt(box.getY()))),
          x1_(std::min(image.getWidth(), juce::roundToInt(box.getRight()))),
          y1_(std::min(image.getHeight(), juce::roundToInt(box.getBottom())))
    {
    }

    // `colour` (with its alpha) blended under each column's level ys[c],
    // row by row (the memory's order); the pixel the level falls in covered
    // in part.
    void fill_under(const std::vector<float>& ys, juce::PixelARGB colour) noexcept
    {
        const int n = std::min(static_cast<int>(ys.size()), x1_ - x0_);
        tops_.resize(static_cast<std::size_t>(std::max(0, n)));
        for (int c = 0; c < n; ++c) {
            tops_[static_cast<std::size_t>(c)] = static_cast<int>(std::floor(ys[static_cast<std::size_t>(c)]));
        }
        for (int r = y0_; r < y1_; ++r) {
            auto* p = at(x0_, r);
            for (int c = 0; c < n; ++c, ++p) {
                const int top = tops_[static_cast<std::size_t>(c)];
                if (r > top) {
                    p->blend(colour);
                } else if (r == top) {
                    const float cover = static_cast<float>(top + 1) - ys[static_cast<std::size_t>(c)];
                    p->blend(colour, alpha(cover));
                }
            }
        }
    }
    // Column c, rows top .. bottom (fractional ends covered in part).
    void span(int c, float top, float bottom, juce::PixelARGB colour) noexcept
    {
        const int x = x0_ + c;
        if (x < x0_ || x >= x1_) {
            return;
        }
        top = std::max(top, static_cast<float>(y0_));
        bottom = std::min(bottom, static_cast<float>(y1_));
        for (int r = static_cast<int>(std::floor(top)); static_cast<float>(r) < bottom; ++r) {
            const float cover = std::min(bottom, static_cast<float>(r + 1)) - std::max(top, static_cast<float>(r));
            if (cover > 0.0f && r >= y0_ && r < y1_) {
                at(x, r)->blend(colour, alpha(cover));
            }
        }
    }

private:
    static juce::uint32 alpha(float cover) noexcept
    {
        return static_cast<juce::uint32>(juce::roundToInt(std::clamp(cover, 0.0f, 1.0f) * 255.0f));
    }
    juce::PixelARGB* at(int x, int y) noexcept { return reinterpret_cast<juce::PixelARGB*>(data_.getPixelPointer(x, y)); }

    juce::Image::BitmapData data_;
    int x0_, y0_, x1_, y1_;
    std::vector<int> tops_;
};

// A line along the columns' levels: each column spans from the last
// column's y to its own, `thick` more, so steep slopes stay joined; `dash`
// > 0 leaves columns out (`dash` on, `gap` off); columns at the floor are
// left out.
void line_columns(Pixels& px, const std::vector<float>& ys, juce::Rectangle<float> box, float thick, int dash, int gap,
                  juce::Colour colour)
{
    const auto argb = colour.getPixelARGB();
    const float floor_y = box.getBottom() - 0.5f;
    for (std::size_t c = 0; c < ys.size(); ++c) {
        if (dash > 0 && static_cast<int>(c) % (dash + gap) >= dash) {
            continue;
        }
        const float a = ys[c > 0 ? c - 1 : 0];
        const float y = ys[c];
        if (a >= floor_y && y >= floor_y) {
            continue;
        }
        px.span(static_cast<int>(c), std::min(a, y) - 0.5f * thick, std::max(a, y) + 0.5f * thick, argb);
    }
}

} // namespace

void draw_spectrum_fill(juce::Graphics& g, const ui::SpectrumAnalyzer& analyzer, juce::Rectangle<float> box, juce::Colour fill)
{
    if (box.getWidth() < 1.0f || box.getHeight() <= 0.0f) {
        return;
    }
    std::vector<float> ys;
    column_ys(analyzer, box, false, ys);
    juce::Path p;
    p.preallocateSpace(3 * static_cast<int>(ys.size()) + 16);
    p.startNewSubPath(box.getX(), box.getBottom());
    p.lineTo(box.getX(), ys.front());
    for (std::size_t c = 0; c < ys.size(); ++c) {
        p.lineTo(box.getX() + static_cast<float>(c) + 0.5f, ys[c]);
    }
    p.lineTo(box.getRight(), ys.back());
    p.lineTo(box.getRight(), box.getBottom());
    p.closeSubPath();
    g.setColour(fill);
    g.fillPath(p);
}

SpectrumView::SpectrumView() : caption_colour_(theme::master), frame_colour_(theme::master)
{
    setOpaque(true);
    setWantsKeyboardFocus(false);
    setMouseClickGrabsKeyboardFocus(false);
    setMouseCursor(juce::MouseCursor::CrosshairCursor);
}

void SpectrumView::stale()
{
    stale_ = true;
    repaint();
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
    stale();
}

void SpectrumView::set_caption(const juce::String& caption, juce::Colour colour)
{
    if (caption != caption_ || colour != caption_colour_) {
        caption_ = caption;
        caption_colour_ = colour;
        stale();
    }
}

void SpectrumView::set_frame_colour(juce::Colour colour)
{
    if (colour != frame_colour_) {
        frame_colour_ = colour;
        grid_ = {};
        stale();
    }
}

void SpectrumView::set_right_margin(int px)
{
    if (px != right_margin_) {
        right_margin_ = px;
        stale();
    }
}

void SpectrumView::set_readout(std::optional<double> x)
{
    if (x) {
        x = std::clamp(*x, 0.0, 1.0);
    }
    if (x != readout_) {
        readout_ = x;
        stale();
    }
}

void SpectrumView::changed()
{
    stale_ = true;
    if (isShowing()) {
        // At the scale the last paint asked for (the first: the display's).
        render(image_.isNull() ? static_cast<float>(juce::Component::getApproximateScaleFactorForComponent(this))
                               : image_scale_);
    }
    repaint();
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
    stale_ = true;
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
    // The first curve's in three parts, so the frequency and the note stay
    // cached text while the level moves.
    const auto r = ui::spectrum_readout(*curves_.front().analyzer, x);
    parts.push_back({str(ui::spectrum_hz_text(r.hz)) + dot(), theme::lavender});
    parts.push_back({str(ui::spectrum_db_text(r.db)), theme::lavender});
    parts.push_back({dot() + str(ui::spectrum_note_text(r.note, r.cents)), theme::lavender});
    for (std::size_t i = 1; i < curves_.size(); ++i) {
        const auto& c = curves_[i];
        if (c.analyzer != nullptr && c.label.isNotEmpty()) {
            parts.push_back({dot() + c.label + " " + str(ui::spectrum_db_text(c.analyzer->level_at(x))), c.colour});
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
    // The plot as one image, made again only when it changed (changed() from
    // the owner's tick; a size, scale or setting here).
    const float scale = g.getInternalContext().getPhysicalPixelScaleFactor();
    const int iw = juce::roundToInt(static_cast<float>(getWidth()) * scale);
    const int ih = juce::roundToInt(static_cast<float>(getHeight()) * scale);
    if (iw <= 0 || ih <= 0) {
        return;
    }
    if (stale_ || image_.isNull() || image_scale_ != scale || image_.getWidth() != iw || image_.getHeight() != ih) {
        render(scale);
    }
    g.setOpacity(1.0f);
    g.drawImage(image_, getLocalBounds().toFloat());
}

void SpectrumView::render(float scale)
{
    const int iw = juce::roundToInt(static_cast<float>(getWidth()) * scale);
    const int ih = juce::roundToInt(static_cast<float>(getHeight()) * scale);
    if (iw <= 0 || ih <= 0) {
        return;
    }
    const auto transform = juce::AffineTransform::scale(scale);
    // The frame, grid and labels: an image per size and display scale.
    if (grid_.isNull() || grid_scale_ != scale || grid_.getWidth() != iw || grid_.getHeight() != ih) {
        grid_ = juce::Image(juce::Image::ARGB, iw, ih, true, juce::SoftwareImageType());
        juce::Graphics ig(grid_);
        ig.addTransform(transform);
        paint_grid(ig);
        grid_scale_ = scale;
    }
    if (image_.isNull() || image_.getWidth() != iw || image_.getHeight() != ih) {
        image_ = juce::Image(juce::Image::ARGB, iw, ih, false, juce::SoftwareImageType());
    }
    image_scale_ = scale;
    stale_ = false;
    {
        juce::Graphics g(image_);
        g.drawImageAt(grid_, 0, 0); // the grid as it is (opaque): a copy
    }

    // The curves into the pixels: each filled one's area and line in order,
    // the peak lines over all of them.
    const auto pbox = plot() * scale;
    {
        Pixels px(image_, pbox);
        const int dash = std::max(1, juce::roundToInt(5.0f * scale));
        const int gap = std::max(1, juce::roundToInt(4.0f * scale));
        for (const auto& c : curves_) {
            if (c.analyzer == nullptr) {
                continue;
            }
            column_ys(*c.analyzer, pbox, false, ys_);
            if (c.filled) {
                px.fill_under(ys_, c.colour.withMultipliedAlpha(0.3f).getPixelARGB());
            }
            line_columns(px, ys_, pbox, (c.filled ? 1.5f : 2.0f) * scale, c.dashed ? dash : 0, gap, c.colour);
        }
        for (const auto& c : curves_) {
            if (c.analyzer != nullptr && c.peak) {
                column_ys(*c.analyzer, pbox, true, ys_);
                line_columns(px, ys_, pbox, 1.0f * scale, 0, 0, theme::lavender.withAlpha(0.75f));
            }
        }
    }

    juce::Graphics g(image_);
    g.addTransform(transform);
    paint_labels(g);
}

void SpectrumView::paint_labels(juce::Graphics& g) const
{
    // The caption, top left.
    const auto font = theme::font(10.0f);
    g.setFont(font);
    float caption_right = 6.0f;
    if (caption_.isNotEmpty()) {
        const float w = text_cache::width(font, caption_) + 6.0f;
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
    const auto width_of = [&](std::size_t from, std::size_t to) {
        float w = 0.0f;
        for (std::size_t i = from; i < to && i < parts.size(); ++i) {
            w += std::ceil(text_cache::width(font, parts[i].text));
        }
        return w;
    };
    const float right = p.getRight() - 6.0f - static_cast<float>(right_margin_);
    const float one = width_of(0, parts.size()) + 12.0f;
    const bool two = one > right - (caption_right + 8.0f) && parts.size() > first_parts;
    const float w = two ? std::max(width_of(0, first_parts), width_of(first_parts, parts.size())) + 12.0f : one;
    const float lo = two ? p.getX() + 5.0f : caption_right + 8.0f;
    const float hi = right - w;
    const float bx = std::round(hi < lo ? lo : std::clamp(cx - w / 2.0f, lo, hi));
    const juce::Rectangle<float> box(bx, two ? 24.0f : 6.0f, w, two ? 32.0f : 18.0f);
    g.setColour(theme::background);
    g.fillRect(box);
    g.setColour(theme::lavender);
    g.drawRect(box, 1.0f);
    float x = box.getX() + 6.0f;
    float y = box.getY() + 2.0f;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        auto text = parts[i].text;
        if (two && i == first_parts) {
            x = box.getX() + 6.0f; // the overlays on their own line
            y += 14.0f;
            text = text.fromFirstOccurrenceOf(juce::String(juce::CharPointer_UTF8("\xc2\xb7 ")), false, false);
        }
        const float pw = std::ceil(text_cache::width(font, text));
        text_cache::draw(g, text, juce::Rectangle<float>(x, y, pw + 1.0f, 14.0f), juce::Justification::centredLeft, false,
                         parts[i].colour);
        x += pw;
    }
}

} // namespace pun::app
