// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// A spectrum on the log axis (issues #225, #226; ADR 0249, 0255, 0262, 0264,
// 0265): what a view draws from the view model's analyzers (ui::SpectrumTaps).
// TRACK FX's SPECTRUM (the selected track's PRE / POST) and MASTER's (MAIN and
// up to 4 track overlays) share it.
//
// - 20 Hz..20 kHz left to right (ui::spectrum_x), -90..0 dBFS bottom to
//   top; gridlines at every 10, 100 and 1000 Hz step, the decades (100, 1K,
//   10K) stronger, dB lines at -30 and -60; the frequencies along the bottom.
//   The frame, grid and labels are drawn once per size into an image.
// - Curves, the first drawn first: filled (a 30% fill under a 1.5 px line),
//   or a 2 px line (dashed if asked: TRACK FX's other tap at 400); a thin
//   peak line for any that asks.
// - The readout under a finger or the mouse button: a dotted line at that
//   frequency and a box at the top, "1.2K HZ · -18 DB · D5 +37 CT" from the
//   first curve, then each labelled curve's level in its colour
//   (" · T02 -24 DB"). It stays where it was left until the plot is touched
//   again or the owner clears it (the view changed). It keeps clear of the
//   caption and of a right margin (TRACK FX's PRE / POST).
// - A caption at the top left ("MAIN · AFTER LIMIT", "T03 POST (INTO MAIN)").
//
// Drawn cheaply: the whole plot is one image (software, physical pixels),
// made again only when it changed. The owner calls changed() on
// dirty_spectrum (about 30 times a second, from its tick: the work is done
// there, not in the paint); a paint, a full repaint of the frame included,
// draws that image. The curves are written into the image's pixels column by
// column (a line's column joined to the last, its ends anti-aliased): no
// paths, no rectangle lists (issue #225: a list of a thousand columns cost
// 2-10 ms a paint at 1920 x 400; this about 1 ms a change, outside the
// paint). Never takes the keyboard focus.

#include <pun/ui/spectrum.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <optional>
#include <vector>

namespace pun::app {

class SpectrumView final : public juce::Component {
public:
    struct Curve {
        const ui::SpectrumAnalyzer* analyzer = nullptr; // nullptr: not drawn (its tap not yet there)
        juce::Colour colour;
        bool filled = false;
        bool dashed = false;
        bool peak = false;   // its peak line too
        juce::String label;  // in the readout after the first ("T02"); empty: not
    };

    SpectrumView();

    // The curves, in drawing order; the first is the readout's (its level
    // and note). Repaints when they change.
    void set_curves(std::vector<Curve> curves);
    [[nodiscard]] const std::vector<Curve>& curves() const noexcept { return curves_; }
    void set_caption(const juce::String& caption, juce::Colour colour);
    void set_frame_colour(juce::Colour colour);
    // Room the readout keeps clear of at the right, in px (issue #225).
    void set_right_margin(int px);

    // The analyzers moved (dirty_spectrum): the image is made again now and
    // the view repainted.
    void changed();

    // The readout at x (0..1 across the plot), or none.
    void set_readout(std::optional<double> x);
    [[nodiscard]] std::optional<double> readout() const noexcept { return readout_; }
    // The readout's text as drawn: the first curve's, then " · T02 -24 DB"
    // for each labelled one (tests, the snapshot's checks).
    [[nodiscard]] juce::String readout_text() const;
    // A touch moved the readout (x 0..1).
    std::function<void(double x)> on_touch;

    // The plot's inside (the frame excluded), and x / dB to it.
    [[nodiscard]] juce::Rectangle<float> plot() const;
    [[nodiscard]] float x_of(double x01) const;
    [[nodiscard]] float y_of(float db) const;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;

private:
    struct Part {
        juce::String text;
        juce::Colour colour;
    };
    void touch(juce::Point<float> at);
    void stale();
    void render(float scale);
    void paint_grid(juce::Graphics& g) const;
    void paint_labels(juce::Graphics& g) const;
    [[nodiscard]] std::vector<Part> readout_parts() const;

    std::vector<Curve> curves_;
    juce::String caption_;
    juce::Colour caption_colour_;
    juce::Colour frame_colour_;
    int right_margin_ = 0;
    std::optional<double> readout_;
    juce::Image grid_; // the frame, grid and labels
    float grid_scale_ = 0.0f;
    juce::Image image_; // all of it, made again on a change
    float image_scale_ = 0.0f;
    bool stale_ = true;
    std::vector<float> ys_; // a curve's column levels, reused
};

// The area under a curve on the log axis in `box`, one polygon through its
// pixel columns' levels, in `fill`: the EQ picture's faint spectrum behind
// its curve (issue #225), drawn live in the picture's paint.
void draw_spectrum_fill(juce::Graphics& g, const ui::SpectrumAnalyzer& analyzer, juce::Rectangle<float> box,
                        juce::Colour fill);

} // namespace pun::app
