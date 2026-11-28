// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "ControlGallery.h"

#include "Theme.h"

#include <algorithm>

namespace pun::app {

namespace {

constexpr int margin = 24;
constexpr int title_height = 26;
constexpr int caption_height = 18;
constexpr int gap = 12;
constexpr int section_gap = 10;

ui::ValueSpec percent(float def = 50.0f)
{
    ui::ValueSpec s;
    s.min = 0.0f;
    s.max = 100.0f;
    s.def = def;
    s.decimals = 1;
    s.unit = "%";
    return s;
}

ui::ValueSpec semitones()
{
    ui::ValueSpec s;
    s.min = -24.0f;
    s.max = 24.0f;
    s.def = 0.0f;
    s.decimals = 0;
    s.unit = "ST";
    s.centred = true;
    return s;
}

ui::ValueSpec hertz()
{
    ui::ValueSpec s;
    s.min = 20.0f;
    s.max = 20000.0f;
    s.def = 1000.0f;
    s.decimals = 0;
    s.curve = ui::Curve::exponential;
    return s;
}

ui::ValueSpec decibels()
{
    ui::ValueSpec s;
    s.min = -60.0f;
    s.max = 6.0f;
    s.def = 0.0f;
    s.decimals = 1;
    s.unit = "DB";
    return s;
}

ui::ValueSpec pan()
{
    ui::ValueSpec s;
    s.min = -100.0f;
    s.max = 100.0f;
    s.def = 0.0f;
    s.decimals = 0;
    s.centred = true;
    return s;
}

ui::ModBracket bracket(float normal, float depth, ui::Polarity polarity, const char* tag, bool on = true)
{
    ui::ModBracket b;
    b.span = ui::mod_span(normal, depth, polarity);
    b.on = on;
    b.tag = tag;
    return b;
}

} // namespace

template <typename T, typename... Args>
T& ControlGallery::add(std::size_t section, const juce::String& caption, int width, int height, Args&&... args)
{
    auto control = std::make_unique<T>(std::forward<Args>(args)...);
    T& ref = *control;
    addAndMakeVisible(ref);
    cells_.push_back({&ref, caption, width, height});
    sections_[section].cells.push_back(cells_.size() - 1);
    owned_.push_back(std::move(control));
    return ref;
}

ControlGallery::ControlGallery()
{
    setOpaque(true);
    // Like the frame: the gallery holds the window's keyboard focus, and
    // no control takes it away.
    setWantsKeyboardFocus(true);

    sections_ = {{"TILE KNOB  (DRAG UP/DOWN, SHIFT FINE, DOUBLE-CLICK RESETS)", {}},
                 {"SLIDER KNOB", {}},
                 {"CHOICE TILE  (TAP CYCLES)   ON SQUARE   BUTTONS   TWO-STEP DELETE", {}},
                 {"LONG PRESS TARGETS  (TAP SELECTS; HOLD 500 MS OR RIGHT-CLICK OPENS THE EDIT STRIP)", {}},
                 {"EDIT STRIP", {}}};

    const auto tile = [&](const juce::String& caption, const juce::String& label, ui::ValueSpec spec, float value,
                          int width = 64) -> TileKnob& {
        auto& k = add<TileKnob>(0, caption, width, 112, label, std::move(spec), value);
        k.on_change = [this, &k](float) {
            show(k.label().toUpperCase() + " " + juce::String(ui::format_value(k.spec(), k.value()).c_str()).trim());
        };
        return k;
    };

    // --- Tile knobs, every state.
    tile("NORMAL", "Cutoff", percent(), 62.0f);
    tile("DIM 40%", "Reso", percent(), 35.0f).set_dim(true);
    tile("DRAGGED", "Fdbk", percent(), 48.0f).set_force_dragging(true);
    tile("BIPOLAR", "Offset", semitones(), 7.0f);
    tile("EXP HZ", "Freq", hertz(), 1000.0f, 72);
    {
        auto& k = tile("MOD BI", "Cutoff", percent(), 50.0f);
        k.set_modulation({bracket(0.5f, 0.25f, ui::Polarity::bipolar, "M1")}, 0.66f);
    }
    {
        auto& k = tile("MOD x2, M3 OFF", "Size", percent(), 40.0f, 72);
        k.set_modulation({bracket(0.4f, 0.3f, ui::Polarity::unipolar, "M1"),
                          bracket(0.4f, -0.2f, ui::Polarity::unipolar, "M3", false)},
                         0.55f);
    }
    {
        auto& k = tile("AT LIMIT", "Damp", percent(), 85.0f);
        k.set_modulation({bracket(0.85f, 0.3f, ui::Polarity::unipolar, "M2")}, 1.0f);
    }
    {
        auto& k = tile("LEARN SEL", "Mix", percent(), 70.0f);
        k.set_learn({ui::LearnMode::follows, "K1"});
    }
    {
        auto& k = tile("LEARN PINNED", "Gate", percent(), 30.0f, 80);
        k.set_learn({ui::LearnMode::pinned, "CC 21"});
    }
    {
        auto& k = tile("TRACK COLOUR", "Mix", percent(), 55.0f, 80);
        k.set_colour(theme::track_colour(1));
    }
    {
        auto& k = tile("MASTER", "Time", percent(), 25.0f);
        k.set_colour(theme::master);
    }
    {
        auto& k = tile("UNAVAILABLE", "Level", percent(), 60.0f, 88);
        k.set_unavailable("NEEDS 4 OUTS");
    }
    tile("44 PX", "Pre", percent(), 20.0f, 44);

    // --- Slider knobs.
    const auto slider = [&](const juce::String& caption, const juce::String& label, ui::ValueSpec spec, float value,
                            SliderKnob::Orientation o, int w, int h) -> SliderKnob& {
        auto& k = add<SliderKnob>(1, caption, w, h, label, std::move(spec), value, o);
        k.on_change = [this, &k](float) {
            show(k.label().toUpperCase() + " " + juce::String(ui::format_value(k.spec(), k.value()).c_str()).trim());
        };
        return k;
    };
    using O = SliderKnob::Orientation;
    slider("HORIZONTAL", "Level", decibels(), -6.0f, O::horizontal, 220, 48).set_notch(ui::to_normal(decibels(), 0.0f));
    slider("DRAGGED", "Balance", percent(), 50.0f, O::horizontal, 220, 48).set_force_dragging(true);
    slider("BIPOLAR", "Pan", pan(), -30.0f, O::horizontal, 220, 48);
    {
        auto& k = slider("MOD + LEARN", "Depth", percent(), 40.0f, O::horizontal, 220, 48);
        k.set_modulation({bracket(0.4f, 0.2f, ui::Polarity::bipolar, "M5")}, 0.3f);
        k.set_learn({ui::LearnMode::pinned, "CC 7"});
    }
    {
        auto& k = slider("UNAVAILABLE", "Cue Mix", percent(), 30.0f, O::horizontal, 200, 48);
        k.set_unavailable("NEEDS 4 OUTS");
    }
    {
        auto& k = slider("VERTICAL 0 DB", "Return", decibels(), 0.0f, O::vertical, 64, 168);
        k.set_notch(ui::to_normal(decibels(), 0.0f));
    }
    slider("V DRAGGED", "Level", decibels(), -12.0f, O::vertical, 64, 168).set_force_dragging(true);
    {
        auto& k = slider("V MOD MAX", "Level", decibels(), 3.0f, O::vertical, 64, 168);
        k.set_modulation({bracket(ui::to_normal(decibels(), 3.0f), 0.2f, ui::Polarity::bipolar, "M1")}, 0.9f);
        k.set_learn({ui::LearnMode::follows, "K2"});
    }

    // --- Choice tiles, ON squares, buttons, delete.
    const auto choice = [&](const juce::String& caption, const juce::String& label, juce::StringArray choices,
                            int index) -> ChoiceTile& {
        auto& c = add<ChoiceTile>(2, caption, 104, 64, label, choices, index);
        c.on_change = [this, &c, choices](int i) { show(c.label().toUpperCase() + " " + choices[i]); };
        return c;
    };
    choice("NORMAL", "Mode", {"UP", "DOWN", "UP-DN", "RANDOM"}, 2);
    choice("ACTIVE", "Latch", {"LATCH", "LATCH"}, 0).set_active(true);
    choice("DIM 40%", "Rate", {"1/4", "1/8", "1/16", "1/32"}, 2).set_dim(true);
    choice("UNAVAILABLE", "Direction", {"FWD", "REV", "P-P"}, 2).set_unavailable("NEEDS LOOP");
    {
        auto& c = choice("TRACK COLOUR", "Shape", {"MAJ", "MIN", "7TH", "SUS4", "POWER"}, 0);
        c.set_colour(theme::track_colour(0));
    }
    const auto square = [&](const juce::String& caption, bool on) -> OnSquare& {
        auto& s = add<OnSquare>(2, caption, 44, 44, on);
        s.on_change = [this](bool now_on) { show(now_on ? "ON" : "OFF"); };
        return s;
    };
    square("ON", true);
    square("OFF", false);
    square("TRACK", true).set_colour(theme::track_colour(2));
    square("UNAVAIL.", true).set_unavailable("NEEDS 4 OUTS");
    {
        auto& b = add<TapButton>(2, "BUTTON", 88, 44, "PANIC");
        b.on_tap = [this] { show("PANIC"); };
    }
    {
        auto& b = add<TapButton>(2, "DASHED", 88, 44, "+ ADD");
        b.set_dashed(true);
        b.on_tap = [this] { show("+ ADD"); };
    }
    {
        auto& d = add<DeleteButton>(2, "DELETE: BIN", 88, 44);
        d.on_delete = [this] { show("DELETED"); };
    }
    {
        auto& d = add<DeleteButton>(2, "ARMED: X / OK", 88, 44);
        d.arm();
        d.on_delete = [this] { show("DELETED"); };
    }

    // --- Long press targets and the edit strip.
    const juce::StringArray names{"ARP", "CHORD", "OFFSET"};
    const juce::StringArray details{"UP-DN  1/16  2 OCT", "MIN  INV 1  STRUM 20", "+7 ST  SEMITONES"};
    for (int i = 0; i < names.size(); ++i) {
        auto& t = add<TargetTile>(3, i == 1 ? "SELECTED, STRIP OPEN" : "TAP / HOLD", 220, 72, names[i], details[i]);
        const auto index = static_cast<std::size_t>(i);
        t.on_tap = [this, index] {
            select_target(index);
            show("SELECT " + juce::String(index + 1));
        };
        t.on_edit = [this, index] {
            strip_state_.long_press(static_cast<int>(index));
            select_target(index);
            show("EDIT STRIP " + juce::String(index + 1));
        };
        targets_.push_back(&t);
    }
    {
        auto& t = add<TargetTile>(3, "DIM 40%", 220, 72, "+ ADD", "4 SLOTS MAX");
        t.set_dim(true);
    }

    addAndMakeVisible(strip_);
    cells_.push_back({&strip_, "ACTIONS, TWO-STEP DELETE, DONE", 1100, 52});
    sections_[4].cells.push_back(cells_.size() - 1);
    strip_.set_actions({juce::String(juce::CharPointer_UTF8("\xe2\x97\x80 MOVE")),
                        juce::String(juce::CharPointer_UTF8("MOVE \xe2\x96\xb6")), "DUPLICATE", "REPLACE"});
    strip_.on_action = [this](int a) { show("STRIP ACTION " + juce::String(a + 1)); };
    strip_.on_delete = [this] { show("STRIP DELETE"); };
    strip_.on_done = [this] {
        strip_state_.close();
        select_target(targets_.size());
        show("STRIP DONE");
    };
    strip_state_.open(1);
    select_target(1);

    setSize(default_width, default_height);
}

void ControlGallery::select_target(std::size_t index)
{
    for (std::size_t i = 0; i < targets_.size(); ++i) {
        targets_[i]->set_selected(i == index);
    }
    const auto open = strip_state_.open_for();
    strip_.setVisible(open.has_value());
    if (open && static_cast<std::size_t>(*open) < targets_.size()) {
        static const char* const names[] = {"ARP", "CHORD", "OFFSET"};
        strip_.set_target(juce::String("SEL FX ") + juce::String(*open + 1) + "  " + names[*open], theme::green);
    }
}

void ControlGallery::show(const juce::String& line)
{
    last_ = line;
    repaint(0, getHeight() - 70, getWidth(), 70);
}

void ControlGallery::resized()
{
    int y = margin + 40;
    const int right = getWidth() - margin;
    for (auto& section : sections_) {
        section.y = y;
        y += title_height;
        int x = margin;
        int row_height = 0;
        for (const auto index : section.cells) {
            auto& cell = cells_[index];
            if (x > margin && x + cell.width > right) {
                x = margin;
                y += row_height + caption_height + gap;
                row_height = 0;
            }
            cell.control->setBounds(x, y, cell.width, cell.height);
            x += std::max(cell.width, 7 * cell.caption.length()) + gap + 4;
            row_height = std::max(row_height, cell.height);
        }
        y += row_height + caption_height + gap + section_gap;
    }
}

void ControlGallery::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    g.setColour(theme::green);
    g.setFont(theme::font(24.0f));
    g.drawText("CONTROL GALLERY", margin, margin - 4, 400, 30, juce::Justification::centredLeft, false);
    g.setColour(theme::lavender);
    g.setFont(theme::font(13.0f));
    g.drawText("ISSUE #77  EVERY PRIMITIVE, EVERY STATE", margin + 300,
               margin - 4, 1000, 30, juce::Justification::centredLeft, false);

    for (const auto& section : sections_) {
        g.setColour(theme::green);
        g.setFont(theme::font(15.0f));
        g.drawText(section.title, margin, section.y, getWidth() - 2 * margin, title_height - 6,
                   juce::Justification::centredLeft, false);
    }
    g.setFont(theme::font(11.0f));
    g.setColour(theme::lavender);
    for (const auto& cell : cells_) {
        if (!cell.control->isVisible()) {
            continue;
        }
        const auto b = cell.control->getBounds();
        g.drawText(cell.caption, b.getX(), b.getBottom() + 3, std::max(b.getWidth(), 7 * cell.caption.length()) + 4,
                   caption_height - 4, juce::Justification::topLeft, false);
    }

    // The footer: what the last gesture did, and the focus promise.
    auto footer = getLocalBounds().removeFromBottom(70).reduced(margin, 8);
    theme::draw_frame(g, footer, theme::dim(theme::green));
    auto text = footer.reduced(10, 6);
    g.setColour(theme::green);
    g.setFont(theme::font(15.0f));
    g.drawText("LAST: " + (last_.isEmpty() ? juce::String("-") : last_), text.removeFromTop(22),
               juce::Justification::centredLeft, true);
    g.setColour(theme::lavender);
    g.setFont(theme::font(13.0f));
    g.drawText("NO CONTROL TAKES KEYBOARD FOCUS: CLICK OR DRAG ANYTHING, THEN PLAY A W S E D F T G Y H U J.",
               text, juce::Justification::centredLeft, true);
}

bool ControlGallery::save_snapshot(const juce::File& file)
{
    const juce::Image image = createComponentSnapshot(getLocalBounds(), true, 1.0f);
    (void)file.getParentDirectory().createDirectory();
    (void)file.deleteFile();
    juce::FileOutputStream out(file);
    juce::PNGImageFormat png;
    return out.openedOk() && png.writeImageToStream(image, out);
}

double ControlGallery::measure_paint(int runs)
{
    juce::Image image(juce::Image::RGB, getWidth(), getHeight(), false);
    juce::Graphics g(image);
    paintEntireComponent(g, true); // warm the glyph cache
    const double start = juce::Time::getMillisecondCounterHiRes();
    for (int i = 0; i < runs; ++i) {
        paintEntireComponent(g, true);
    }
    return (juce::Time::getMillisecondCounterHiRes() - start) / std::max(1, runs);
}

double ControlGallery::measure_control_paint(int index, int runs)
{
    auto& c = control(index);
    juce::Image image(juce::Image::RGB, std::max(1, c.getWidth()), std::max(1, c.getHeight()), false);
    juce::Graphics g(image);
    c.paintEntireComponent(g, true);
    const double start = juce::Time::getMillisecondCounterHiRes();
    for (int i = 0; i < runs; ++i) {
        c.paintEntireComponent(g, true);
    }
    return (juce::Time::getMillisecondCounterHiRes() - start) / std::max(1, runs);
}

} // namespace pun::app
