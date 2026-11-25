#include "Modulators.h"

#include "TextCache.h"
#include "Theme.h"

#include <algorithm>
#include <cmath>

namespace pun::app {

namespace {

using Kind = ModPart::Kind;
using engine::ModType;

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

// theme::dashed_frame(g, r.toFloat(), 2, 2, 2) on a whole-pixel box, as integer
// rectangles (the same pixels; the float path costs more, and learn mode
// draws ~55 of these in this tab, issue #121).
void dashed_box(juce::Graphics& g, juce::Rectangle<int> r)
{
    const int x0 = r.getX();
    const int y0 = r.getY();
    const int x1 = r.getRight();
    const int y1 = r.getBottom();
    for (int d = 0; d < r.getWidth(); d += 4) {
        const int len = std::min(2, r.getWidth() - d);
        g.fillRect(x0 + d, y0 - 1, len, 2);
        g.fillRect(x1 - d - len, y1 - 1, len, 2);
    }
    for (int d = 0; d < r.getHeight(); d += 4) {
        const int len = std::min(2, r.getHeight() - d);
        g.fillRect(x1 - 1, y0 + d, 2, len);
        g.fillRect(x0 - 1, y1 - d - len, 2, len);
    }
}

// The learn tags at the parts' bottom right, and the 3 px frame of the one
// waiting for a MIDI control (as MASTER's, 0052). Drawn in passes by colour
// (the fills, then the lavender frames and dashes, then the labels), so the
// renderer doesn't switch between fills and text images for every tag
// (issue #121: ~55 tags at 400).
struct LearnBox {
    juce::Rectangle<int> part;
    juce::Rectangle<int> box;
    juce::String label;
    bool mapped = false;
    bool target = false;
};

LearnBox learn_box_of(juce::Rectangle<int> r, const juce::String& tag, bool target)
{
    LearnBox b;
    b.part = r;
    b.mapped = tag.isNotEmpty();
    b.label = b.mapped ? tag : juce::String(r.getWidth() < 59 ? "+" : "+ LEARN"); // a step (issue #123): "+"
    const int w = std::min(r.getWidth() - 4, 7 * b.label.length() + 6);
    b.box = {r.getRight() - w - 2, r.getBottom() - 15, w, 13};
    b.target = target;
    return b;
}

// An unmapped tag ("+ LEARN" in a dashed box), drawn directly.
void draw_unmapped(juce::Graphics& g, const LearnBox& b)
{
    g.setColour(theme::background);
    g.fillRect(b.box);
    g.setColour(theme::lavender);
    dashed_box(g, b.box); // theme::dashed_frame(2, 2, 2 px)'s pixels, in whole-pixel rectangles
    g.setFont(theme::font(10.0f));
    text_cache::draw(g, b.label, b.box, juce::Justification::centred, false, theme::lavender);
}

// The unmapped tag as one image (its dashes reach 1 px outside the box), made
// once per size: ~55 of them at 400 cost one image each instead of ~40
// rectangles and a text (issue #121). Only at a display scale of 1 (else
// drawn directly).
const juce::Image* unmapped_image(juce::Graphics& g, const LearnBox& b)
{
    if (std::abs(g.getInternalContext().getPhysicalPixelScaleFactor() - 1.0f) > 1.0e-4f) {
        return nullptr;
    }
    struct Made {
        int w = 0;
        int h = 0;
        juce::String label;
        juce::Image image;
    };
    static std::vector<Made> made;
    for (const auto& m : made) {
        if (m.w == b.box.getWidth() && m.h == b.box.getHeight() && m.label == b.label) {
            return &m.image;
        }
    }
    if (made.size() >= 8) {
        made.clear();
    }
    Made m{b.box.getWidth(), b.box.getHeight(), b.label, juce::Image(juce::Image::ARGB, b.box.getWidth() + 2, b.box.getHeight() + 2, true)};
    {
        juce::Graphics ig(m.image);
        LearnBox at = b;
        at.box = {1, 1, b.box.getWidth(), b.box.getHeight()};
        draw_unmapped(ig, at);
    }
    made.push_back(std::move(m));
    return &made.back().image;
}

void draw_learn_boxes(juce::Graphics& g, const std::vector<LearnBox>& boxes)
{
    g.setColour(theme::lavender);
    for (const auto& b : boxes) {
        if (b.target) {
            g.drawRect(b.part, 3);
        }
        if (b.mapped) {
            g.fillRect(b.box);
        }
    }
    g.setFont(theme::font(10.0f));
    for (const auto& b : boxes) {
        if (b.mapped && b.box.getWidth() < 7 * b.label.length() + 6) {
            text_cache::draw_fitted(g, b.label, b.box, juce::Justification::centred, 1, 0.5f, theme::background); // a step's narrow tag
        } else if (b.mapped) {
            text_cache::draw(g, b.label, b.box, juce::Justification::centred, false, theme::background);
        } else if (const auto* image = unmapped_image(g, b)) {
            g.setOpacity(1.0f);
            g.drawImageAt(*image, b.box.getX() - 1, b.box.getY() - 1);
        } else {
            draw_unmapped(g, b);
            g.setFont(theme::font(10.0f));
        }
    }
}

// The trace: a polyline `thick` px wide of filled rectangles (integer
// geometry, no path), each spanning from the point before to this one. A
// run of level steps (S&H, STEP, RANDOM, MACRO) fills as one rectangle: the
// same pixels, fewer rectangles (issue #121).
void draw_trace(juce::Graphics& g, const ui::ModTrace& trace, juce::Rectangle<int> box, juce::Colour c, int thick = 2)
{
    const auto pts = ui::trace_points(trace, box.getWidth(), box.getHeight() - thick + 1);
    g.setColour(c);
    juce::Rectangle<int> run;
    for (std::size_t i = 0; i < pts.size(); ++i) {
        const auto& p = pts[i];
        const auto& q = i == 0 ? p : pts[i - 1];
        const int x0 = i == 0 ? p.x : q.x;
        const int x1 = std::max(p.x, x0 + 1);
        const int y0 = std::min(p.y, q.y);
        const int y1 = std::max(p.y, q.y) + thick;
        const juce::Rectangle<int> rect(box.getX() + x0, box.getY() + y0, x1 - x0 + 1, y1 - y0);
        if (!run.isEmpty() && rect.getY() == run.getY() && rect.getHeight() == run.getHeight() &&
            rect.getX() <= run.getRight()) {
            run = run.getUnion(rect);
            continue;
        }
        if (!run.isEmpty()) {
            g.fillRect(run);
        }
        run = rect;
    }
    if (!run.isEmpty()) {
        g.fillRect(run);
    }
}

std::string action(ui::ModAction::Kind kind, std::size_t m)
{
    return ui::mod_action_name({kind, m});
}

} // namespace

// ---------------------------------------------------------------------------
// The editor's box

ModulatorsComponent::EditorBox::EditorBox()
{
    setWantsKeyboardFocus(false);
    setMouseClickGrabsKeyboardFocus(false);
    setOpaque(true);
    setInterceptsMouseClicks(false, true);
}

void ModulatorsComponent::EditorBox::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
}

// ---------------------------------------------------------------------------
// StepGrid (issue #123)

StepGrid::StepGrid()
{
    setOpaque(true);
    set_colour(theme::lavender);
}

void StepGrid::resized()
{
    grid_ = ui::layout_step_grid({0, 0, getWidth(), getHeight()}, count_);
    repaint();
}

void StepGrid::repaint_step(int step)
{
    if (step >= 0 && step < static_cast<int>(grid_.count)) {
        repaint(to_juce(grid_.step[static_cast<std::size_t>(step)]));
    }
}

void StepGrid::show(const std::array<float, engine::step_max_count>& values, std::size_t count, int playing, bool on,
                    int touched)
{
    if (count != count_ || on != on_) {
        count_ = count;
        on_ = on;
        values_ = values;
        playing_ = playing;
        touched_ = touched;
        grid_ = ui::layout_step_grid({0, 0, getWidth(), getHeight()}, count_);
        repaint();
        return;
    }
    bool label = touched != touched_;
    for (std::size_t i = 0; i < count_; ++i) {
        if (values[i] != values_[i]) {
            values_[i] = values[i];
            repaint_step(static_cast<int>(i));
            label = label || static_cast<int>(i) == touched;
        }
    }
    values_ = values;
    if (playing != playing_) {
        repaint_step(playing_); // the outline moves
        repaint_step(playing);
        playing_ = playing;
    }
    if (label) {
        touched_ = touched;
        repaint(to_juce(grid_.label));
    }
}

void StepGrid::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    const auto clip = g.getClipBounds();
    const auto ink = on_ ? theme::lavender : theme::dim(theme::lavender);
    const auto faint = ink.withMultipliedAlpha(0.18f);
    // The shapes: each shown step's empty part and its bar, the outline on
    // the playing step, the beat marks (only where the clip reaches).
    for (std::size_t i = 0; i < grid_.count; ++i) {
        const auto c = to_juce(grid_.step[i]);
        if (!clip.intersects(c.withHeight(c.getHeight() + ui::mods::step_tick_h))) {
            continue;
        }
        const int fill = ui::step_bar_fill(values_[i], c.getHeight());
        g.setColour(faint);
        g.fillRect(c.withBottom(c.getBottom() - fill));
        g.setColour(ink);
        g.fillRect(c.withTop(c.getBottom() - fill));
        if (ui::step_on_beat(i, grid_.count)) {
            g.fillRect(c.getX(), c.getBottom() + 2, c.getWidth(), 3);
        }
        if (static_cast<int>(i) == playing_) {
            g.setColour(theme::green);
            g.drawRect(c, 3);
        }
    }
    // The label line: "Steps", the touched step's value.
    if (clip.intersects(to_juce(grid_.label))) {
        const auto r = to_juce(grid_.label);
        g.setFont(theme::font(11.0f));
        text_cache::draw(g, "Steps", r.withTrimmedLeft(2), juce::Justification::centredLeft, false, ink);
        if (touched_ >= 0 && touched_ < static_cast<int>(grid_.count)) {
            text_cache::draw(g,
                             "STEP " + juce::String(touched_ + 1) + dot_j() +
                                 juce::String(juce::roundToInt(values_[static_cast<std::size_t>(touched_)] * 100.0f)) + "%",
                             r.withTrimmedRight(2), juce::Justification::centredRight, false, ink);
        }
    }
}

void StepGrid::pointer_down(const juce::MouseEvent& e)
{
    if (on_press) {
        on_press(e.getPosition().x, e.getPosition().y);
    }
}

void StepGrid::pointer_drag(const juce::MouseEvent& e)
{
    if (on_drag) {
        on_drag(e.getPosition().x, e.getPosition().y);
    }
}

void StepGrid::pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release)
{
    if (release == ui::PressGesture::Release::drag && on_drag) {
        on_drag(e.getPosition().x, e.getPosition().y); // where it was let go
    }
    if (on_release) {
        on_release();
    }
}

// ---------------------------------------------------------------------------
// ModPart

ModPart::ModPart(ModulatorsComponent& owner, Kind kind, int index) : owner_(owner), kind_(kind), index_(index)
{
    setOpaque(true);
    set_colour(theme::lavender);
}

void ModPart::paint(juce::Graphics& g)
{
    owner_.paint_part(g, *this);
}

void ModPart::set_look(const juce::String& look)
{
    if (look != look_) {
        look_ = look;
        repaint();
    }
}

void ModPart::pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release)
{
    owner_.part_released(*this, release, e.getPosition());
}

// ---------------------------------------------------------------------------
// The tab

ModulatorsComponent::ModulatorsComponent(ui::ViewModel& model) : model_(model)
{
    setWantsKeyboardFocus(false);
    setMouseClickGrabsKeyboardFocus(false);
    setOpaque(true);
    for (std::size_t m = 0; m < engine::modulator_count; ++m) {
        tiles_[m] = std::make_unique<ModPart>(*this, Kind::tile, static_cast<int>(m));
        addChildComponent(*tiles_[m]);
    }
    addChildComponent(editor_);
    for (std::size_t k = 0; k < fixed_.size(); ++k) {
        const auto kind = static_cast<Kind>(k + 1);
        fixed_[k] = std::make_unique<ModPart>(*this, kind);
        const bool in_editor = kind != Kind::info && kind != Kind::page && kind != Kind::height;
        (in_editor ? static_cast<juce::Component&>(editor_) : *this).addChildComponent(*fixed_[k]);
    }
    // The editor (issue #121): the type squares, CLEAR, each type's controls.
    for (std::size_t i = 0; i < types_.size(); ++i) {
        const auto type = ui::mod_editor_types[i];
        auto b = std::make_unique<TapButton>(str(ui::mod_type_name(type)));
        b->set_colour(theme::lavender);
        b->on_tap = [this, type] {
            (void)ui::set_mod_type(model_, ui_.selected(), type);
            after_change();
        };
        editor_.addChildComponent(*b);
        types_[i] = std::move(b);
    }
    clear_ = std::make_unique<DeleteButton>();
    clear_->set_colour(theme::lavender);
    clear_->on_delete = [this] {
        (void)model_.clear_modulator(ui_.selected());
        after_change();
    };
    editor_.addChildComponent(*clear_);
    for (std::size_t c = 0; c < ui::mod_ctl_count; ++c) {
        const auto ctl = static_cast<ui::ModCtl>(c);
        const auto label = str(ui::mod_ctl_label(ctl));
        if (ui::mod_ctl_is_choice(ctl)) {
            juce::StringArray names;
            for (const auto& n : ui::mod_ctl_choices(ctl)) {
                names.add(str(n));
            }
            auto tile = std::make_unique<ChoiceTile>(label, names);
            tile->set_colour(theme::lavender);
            tile->on_change = [this, ctl](int index) {
                (void)ui::set_mod_choice(model_, ui_.selected(), ctl, index);
                after_change();
            };
            editor_.addChildComponent(*tile);
            choices_[c] = std::move(tile);
        } else {
            const auto spec = ui::mod_ctl_spec(ctl, ui::mod_type_settings(ui::mod_ctl_type(ctl), true));
            auto k = std::make_unique<TileKnob>(label, spec, spec.def);
            k->set_colour(theme::lavender);
            k->set_format([this, ctl](float v) { return str(ui::mod_ctl_text(ctl, selected_settings(), v)); });
            k->on_change = [this, ctl](float v) {
                (void)ui::set_mod_ctl(model_, ui_.selected(), ctl, v);
                after_change();
            };
            editor_.addChildComponent(*k);
            knobs_[c] = std::move(k);
        }
    }
    // STEP's tap grid (issue #123): a press sets a step, a drag paints.
    grid_ = std::make_unique<StepGrid>();
    grid_->on_press = [this](int x, int y) {
        (void)painter_.press(model_, ui_.selected(), grid_->grid(), x, y);
        step_touched(-1); // a press always makes its step the target
        after_change();
    };
    grid_->on_drag = [this](int x, int y) {
        const int before = painter_.touched();
        (void)painter_.drag(model_, ui_.selected(), grid_->grid(), x, y);
        step_touched(before);
        after_change();
    };
    grid_->on_release = [this] { painter_.release(); };
    editor_.addChildComponent(*grid_);
}

void ModulatorsComponent::step_touched(int before)
{
    const int now = painter_.touched();
    if (now >= 0 && now != before && on_knob_touch) {
        on_knob_touch(ui::mod_action_name({ui::ModAction::Kind::step, ui_.selected(), ui::ModCtl::count,
                                           static_cast<std::size_t>(now)})); // the free knob's target
    }
}

ModulatorsComponent::~ModulatorsComponent() = default;

ModPart& ModulatorsComponent::part(Kind kind) noexcept
{
    if (kind == Kind::tile) {
        return *tiles_[ui_.selected()];
    }
    return *fixed_[static_cast<std::size_t>(kind) - 1];
}

void ModulatorsComponent::set_mapping(const engine::Mapping* mapping)
{
    mapping_ = mapping;
    learn_key_.clear();
}

void ModulatorsComponent::set_height(ui::BottomHeight height)
{
    if (height != height_) {
        height_ = height;
        laid_key_.clear();
        if (isVisible()) {
            after_change();
        }
    }
}

void ModulatorsComponent::show_demo(const ui::ModulatorsDemo& demo)
{
    ui_.select(demo.selected);
    ui_.set_page(demo.page);
    after_change();
}

void ModulatorsComponent::visibilityChanged()
{
    if (isVisible()) {
        after_change();
    }
}

void ModulatorsComponent::resized()
{
    laid_key_.clear();
    if (isVisible()) {
        after_change();
    }
}

void ModulatorsComponent::tick(std::uint32_t, double)
{
    if (isVisible()) {
        after_change();
    }
}

void ModulatorsComponent::after_change()
{
    juce::String key;
    key << getWidth() << "x" << static_cast<int>(height_) << "|"
        << (height_ == ui::BottomHeight::normal ? static_cast<int>(ui_.page()) : 0);
    if (key != laid_key_) {
        laid_key_ = key;
        apply_layout();
    }
    // The editor's parts follow the selected modulator and its type.
    juce::String ed;
    ed << laid_key_ << "|" << static_cast<int>(ui_.selected()) << "|" << static_cast<int>(selected_settings().type);
    if (selected_settings().type == ModType::step) {
        ed << "|" << static_cast<int>(ui::step_count_of(selected_settings())); // the learn hits per step
    }
    if (ed != editor_key_) {
        editor_key_ = ed;
        place_editor();
    }
    refresh();
    const auto lk = learn_key();
    if (lk != learn_key_) {
        learn_key_ = lk;
        apply_learn_mode();
        repaint();
    }
}

void ModulatorsComponent::apply_layout()
{
    layout_ = ui::layout_modulators(getWidth(), height_, ui_.page());
    for (std::size_t m = 0; m < engine::modulator_count; ++m) {
        place(*tiles_[m], layout_.tile[m], true);
    }
    place(part(Kind::info), layout_.info, true);
    place(part(Kind::page), layout_.page, true);
    place(part(Kind::height), layout_.height_tile, true);
    editor_key_.clear(); // place_editor next
    repaint();
}

void ModulatorsComponent::place_editor()
{
    const bool shown = editor_shown();
    const auto m = ui_.selected();
    const auto& s = selected_settings();
    const bool typed = s.type != ModType::none;
    const bool controls = ui::mod_type_has_controls(s.type);
    // The type's columns (ENV: 5, issue #122; STEP: 2 and its grid, #123).
    const bool step = s.type == ModType::step;
    if (shown && (layout_.ed.columns != ui::mod_type_columns(s.type) || layout_.ed.grid.empty() == step)) {
        layout_.ed = ui::layout_mod_editor(layout_.editor, height_, s.type);
    }
    const auto& E = layout_.ed;
    // The parts in the editor's box (its own coordinates).
    place(editor_, layout_.editor, shown);
    const auto place_ed = [&](juce::Component& c, const ui::Rect& r, bool visible) {
        place(c, {r.x - layout_.editor.x, r.y - layout_.editor.y, r.w, r.h}, visible);
    };
    place_ed(part(Kind::ed_name), E.name, shown);
    place_ed(part(Kind::ed_summary), E.summary, shown);
    place_ed(part(Kind::scope), E.scope, shown);
    place_ed(part(Kind::ed_note), E.controls, shown && !controls);
    place_ed(part(Kind::targets), E.targets, shown);
    place_ed(*grid_, E.grid, shown && step);
    for (std::size_t i = 0; i < types_.size(); ++i) {
        place_ed(*types_[i], E.types[i], shown);
    }
    place_ed(*clear_, E.clear, shown && typed);
    if (m != shown_selected_) {
        clear_->reset(); // an armed CLEAR doesn't follow to another modulator
        painter_.reset(); // nor the touched step
        shown_selected_ = m;
    }
    for (std::size_t c = 0; c < ui::mod_ctl_count; ++c) {
        if (choices_[c] != nullptr) {
            choices_[c]->setVisible(false);
        }
        if (knobs_[c] != nullptr) {
            knobs_[c]->setVisible(false);
        }
    }
    if (shown && controls) {
        // Each row's controls in its places: choice tiles or tile knobs (ENV's
        // Track is a knob in the top row).
        const auto row = [&](std::span<const ui::ModCtl> ctls, const auto& rects) {
            for (std::size_t i = 0; i < ctls.size() && i < rects.size(); ++i) {
                const auto c = static_cast<std::size_t>(ctls[i]);
                if (knobs_[c] != nullptr) {
                    place_ed(*knobs_[c], rects[i], true);
                    knobs_[c]->set_knob_action(ui::mod_action_name({ui::ModAction::Kind::ctl, m, ctls[i]})); // issue #131
                } else {
                    place_ed(*choices_[c], rects[i], true);
                }
            }
        };
        const auto rows = ui::mod_type_rows(s.type);
        row(rows.top, E.choice);
        row(rows.bottom, E.knob);
    }
    refresh_editor(true);
    build_hits();
    apply_learn_mode();
}

void ModulatorsComponent::refresh_editor(bool force)
{
    if (!editor_shown()) {
        return;
    }
    const auto& s = selected_settings();
    for (std::size_t i = 0; i < types_.size(); ++i) {
        types_[i]->set_selected(s.type == ui::mod_editor_types[i]);
    }
    if (s.type == ModType::step && grid_->isVisible()) {
        // The grid: its values, count, the playing step (each frame; it
        // repaints only the columns that changed).
        std::array<float, engine::step_max_count> values{};
        for (std::size_t i = 0; i < values.size(); ++i) {
            values[i] = s.values[engine::step_value_setting(i)];
        }
        grid_->show(values, ui::step_count_of(s), view().step[ui_.selected()], s.on, painter_.touched());
    }
    const bool same = s.type == shown_.type && s.on == shown_.on && s.values == shown_.values;
    if (same && !force) {
        return;
    }
    shown_ = s;
    for (const auto ctl : ui::mod_type_choices(s.type)) {
        auto& tile = *choices_[static_cast<std::size_t>(ctl)];
        tile.set_dim(!s.on || ui::mod_ctl_dim(ctl, s));
        tile.set_index(ui::mod_ctl_index(ctl, s));
    }
    for (const auto ctl : ui::mod_type_knobs(s.type)) {
        auto& k = *knobs_[static_cast<std::size_t>(ctl)];
        k.set_dim(!s.on || ui::mod_ctl_dim(ctl, s));
        const auto spec = ui::mod_ctl_spec(ctl, s);
        if (spec.min != k.spec().min || spec.max != k.spec().max || spec.unit != k.spec().unit ||
            spec.decimals != k.spec().decimals || spec.def != k.spec().def) {
            k.set_spec(spec); // LFO Rate: synced steps or FREE Hz
        }
        if (!k.dragging()) {
            k.set_value(ui::mod_ctl_value(ctl, s));
        }
        k.repaint(); // the readout may follow other settings (Rate with Feel)
    }
}

juce::String ModulatorsComponent::look_of(const ModPart& part) const
{
    const auto& v = view();
    juce::String k;
    k << part.getWidth() << "x" << part.getHeight() << "|" << static_cast<int>(height_) << "|";
    switch (part.kind()) {
    case Kind::tile: {
        const auto m = static_cast<std::size_t>(part.index());
        const auto& s = v.settings[m];
        k << (ui_.selected() == m ? 1 : 0) << static_cast<int>(s.type);
        if (s.type == ModType::none) {
            break;
        }
        k << (s.on ? 1 : 0) << static_cast<int>(v.targets[m]) << "|" << str(ui::modulator_summary(s)) << "|";
        if (layout_.mini) {
            k << ui::output_bar_fill(v.output[m], part.getWidth() - 8);
        } else {
            k << static_cast<juce::int64>(v.traces[m].revision()) << ","
              << ui::output_bar_fill(v.output[m], part.getHeight() - ui::mods::zone - 26);
        }
        break;
    }
    case Kind::info: k << static_cast<int>(ui::mod_typed_count(v)) << "," << static_cast<int>(v.assignments); break;
    case Kind::page: k << static_cast<int>(ui_.page()); break;
    case Kind::height: break;
    case Kind::ed_name:
    case Kind::ed_summary:
    case Kind::ed_note:
    case Kind::targets: {
        const auto m = ui_.selected();
        const auto& s = v.settings[m];
        k << static_cast<int>(m) << static_cast<int>(s.type) << (s.on ? 1 : 0) << static_cast<int>(v.targets[m]);
        if (part.kind() == Kind::ed_summary) {
            k << "|" << str(ui::modulator_summary(s));
        }
        break;
    }
    case Kind::scope: {
        // Repainted at the trace's 30 Hz: its revision, the newest point.
        const auto m = ui_.selected();
        const auto& s = v.settings[m];
        k << static_cast<int>(m) << static_cast<int>(s.type) << (s.on ? 1 : 0) << "|"
          << static_cast<juce::int64>(v.traces[m].revision());
        break;
    }
    }
    return k;
}

void ModulatorsComponent::refresh()
{
    for (auto& t : tiles_) {
        if (t->isVisible()) {
            t->set_look(look_of(*t));
        }
    }
    for (auto& p : fixed_) {
        if (p->isVisible()) {
            p->set_look(look_of(*p));
        }
    }
    refresh_editor(false);
}

// ---------------------------------------------------------------------------
// Gestures

void ModulatorsComponent::part_released(const ModPart& part, ui::PressGesture::Release release, juce::Point<int> at)
{
    if (release != ui::PressGesture::Release::tap) {
        return;
    }
    switch (part.kind()) {
    case Kind::tile: {
        const auto m = static_cast<std::size_t>(part.index());
        const auto zone = ui::mod_tile_zone(part.getWidth(), part.getHeight(), layout_.mini, at.x, at.y);
        (void)ui::tap_modulator(model_, ui_, m, zone);
        if (layout_.mini && zone == ui::ModZone::body && on_unfold) {
            on_unfold(); // a tap on a mini tile opens the row at 220, on its page
        }
        break;
    }
    case Kind::page: ui_.next_page(); break;
    case Kind::height:
        if (on_height) {
            on_height();
        }
        break;
    default: break; // the editor's painted parts take no taps
    }
    after_change();
}

void ModulatorsComponent::perform(const ui::ModAction& action, const engine::AppAction& app)
{
    if (app.continuous) {
        (void)ui::perform_mod_value(model_, action, app.value); // an editor's knob (issue #121)
    } else if (app.pressed) {
        (void)ui::perform_mod_action(model_, ui_, action);
    }
    if (isVisible()) {
        after_change();
    }
}

std::optional<float> ModulatorsComponent::knob_normal(const ui::ModAction& action) const
{
    return ui::mod_knob_normal(model_, action);
}

// ---------------------------------------------------------------------------
// MIDI learn

void ModulatorsComponent::build_hits()
{
    hits_.clear();
    using K = ui::ModAction::Kind;
    const auto add = [&](const ui::Rect& r, const std::string& name) {
        if (!r.empty()) {
            hits_.push_back({r, name});
        }
    };
    for (std::size_t m = 0; m < engine::modulator_count; ++m) {
        const auto& t = layout_.tile[m];
        if (t.empty()) {
            continue;
        }
        const auto z = ui::mod_tile_zones(t.w, t.h, layout_.mini);
        const auto at = [&](const ui::Rect& r) { return ui::Rect{t.x + r.x, t.y + r.y, r.w, r.h}; };
        if (!layout_.mini) {
            add(at(z.on), action(K::on, m));
        }
        add(at(z.asn), action(K::asn, m));
        add(layout_.mini ? at(z.body) : t, action(K::select, m)); // after ON and ASN: the rest of the tile
    }
    add(layout_.page, ui::mod_action_name({K::page, 0}));
    // The editor's controls (issue #121), by the selected modulator.
    for (std::size_t c = 0; c < ui::mod_ctl_count; ++c) {
        const juce::Component* ctl = choices_[c] != nullptr ? static_cast<const juce::Component*>(choices_[c].get())
                                                            : knobs_[c].get();
        if (ctl != nullptr && ctl->isVisible()) {
            const auto b = ctl->getBounds() + editor_.getPosition(); // in the tab
            add({b.getX(), b.getY(), b.getWidth(), b.getHeight()},
                ui::mod_action_name({K::ctl, ui_.selected(), static_cast<ui::ModCtl>(c)}));
        }
    }
    // STEP's steps (issue #123): each shown step's column, a value action.
    if (grid_->isVisible()) {
        const auto g = ui::layout_step_grid({0, 0, grid_->getWidth(), grid_->getHeight()},
                                            ui::step_count_of(selected_settings()));
        const auto o = grid_->getPosition() + editor_.getPosition();
        for (std::size_t i = 0; i < g.count; ++i) {
            const auto& r = g.step[i];
            add({r.x + o.x, r.y + o.y, r.w, r.h}, ui::mod_action_name({K::step, ui_.selected(), ui::ModCtl::count, i}));
        }
    }
}

std::optional<juce::Rectangle<int>> ModulatorsComponent::knob_rect(const std::string& action) const
{
    const auto a = ui::parse_mod_action(action);
    if (!a || a->kind != ui::ModAction::Kind::step || a->modulator != ui_.selected() || !grid_->isVisible() ||
        !editor_.isVisible()) {
        return std::nullopt;
    }
    const auto& g = grid_->grid();
    if (a->step >= g.count) {
        return std::nullopt;
    }
    const auto& r = g.step[a->step];
    return getLocalArea(grid_.get(), juce::Rectangle<int>(r.x, r.y, r.w, r.h));
}

juce::String ModulatorsComponent::learn_tag(const std::string& name) const
{
    if (mapping_ != nullptr) {
        if (const auto tag = ui::learned_tag(*mapping_, name)) {
            return str(*tag);
        }
    }
    return {};
}

juce::String ModulatorsComponent::learn_key() const
{
    if (!learning()) {
        return "off";
    }
    juce::String k = "on|" + str(learn_->target()) + "|" +
                     juce::String::toHexString(reinterpret_cast<juce::pointer_sized_int>(mapping_));
    if (mapping_ != nullptr) {
        k << "|" << static_cast<int>(mapping_->bindings.size());
    }
    return k;
}

void ModulatorsComponent::apply_learn_mode()
{
    const bool learn = learning();
    // The tags, looked up once (not per paint: a scan of the mapping per hit).
    for (auto& h : hits_) {
        h.tag = learn ? learn_tag(h.action) : juce::String();
    }
    for (auto* c : getChildren()) {
        c->setInterceptsMouseClicks(!learn, !learn);
    }
    editor_.setInterceptsMouseClicks(false, !learn); // its parts take taps (not while learning)
    part(Kind::info).setInterceptsMouseClicks(false, false);
    for (const auto k : {Kind::ed_name, Kind::ed_summary, Kind::scope, Kind::ed_note, Kind::targets}) {
        part(k).setInterceptsMouseClicks(false, false);
    }
}

void ModulatorsComponent::mouseDown(const juce::MouseEvent& e)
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

void ModulatorsComponent::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
}

void ModulatorsComponent::paintOverChildren(juce::Graphics& g)
{
    if (!learning()) {
        return;
    }
    std::vector<LearnBox> boxes;
    boxes.reserve(hits_.size());
    for (const auto& h : hits_) {
        boxes.push_back(learn_box_of(to_juce(h.rect), h.tag, learn_->target() == h.action));
    }
    draw_learn_boxes(g, boxes);
}

void ModulatorsComponent::paint_tile(juce::Graphics& g, const ModPart& part) const
{
    const auto r = part.getLocalBounds();
    const auto& v = view();
    const auto m = static_cast<std::size_t>(part.index());
    const auto& s = v.settings[m];
    const bool selected = ui_.selected() == m;
    const bool mini = layout_.mini;
    const auto lav = theme::lavender;
    g.fillAll(theme::background);

    if (s.type == ModType::none) {
        // An empty slot: a dashed "+ M3"; a tap adds an LFO.
        const auto ink = selected ? lav : theme::dim(lav);
        g.setColour(ink);
        theme::dashed_frame(g, r.toFloat().reduced(0.5f), 4.0f, 3.0f, selected ? 2.0f : 1.0f);
        const auto name = "+ " + str(ui::mod_slot_name(m));
        if (mini) {
            g.setFont(theme::font(13.0f));
            text_cache::draw_fitted(g, name, r.reduced(3), juce::Justification::centred, 1, 0.6f, ink);
        } else {
            auto a = r.reduced(6, 0).withSizeKeepingCentre(r.getWidth() - 12, 40);
            g.setFont(theme::font(18.0f));
            text_cache::draw(g, name, a.removeFromTop(24), juce::Justification::centred, false, ink);
            g.setFont(theme::font(10.0f));
            text_cache::draw(g, "TAP TO ADD LFO", a, juce::Justification::centred, false, ink);
        }
        return;
    }

    // The selected tile is the only filled one (0064); off: 40%.
    const auto body = s.on ? lav : theme::dim(lav);
    juce::Colour ink = body;
    if (selected) {
        g.setColour(body);
        g.fillRect(r);
        ink = theme::background;
    } else {
        theme::draw_frame(g, r, body);
    }
    const auto faint = selected ? theme::background.withAlpha(0.45f) : theme::dim(body);
    const auto name = str(ui::mod_slot_name(m));
    const auto type = str(ui::mod_type_name(s.type));
    const auto targets = str(ui::mod_targets_text(v.targets[m]));

    if (mini) {
        // Number and type, the live bar, ASN with its count.
        auto a = r.reduced(4, 3);
        g.setFont(theme::font(12.0f));
        text_cache::draw_fitted(g, name + " " + type, a.removeFromTop(15), juce::Justification::centredLeft, 1, 0.6f, ink);
        a.removeFromTop(3);
        const auto bar = a.removeFromTop(8);
        g.setColour(faint);
        g.drawRect(bar, 1);
        g.setColour(ink);
        g.fillRect(bar.withWidth(ui::output_bar_fill(v.output[m], bar.getWidth())));
        const auto asn = r.withTop(r.getBottom() - ui::mods::mini_asn_h);
        g.setColour(faint);
        g.fillRect(asn.getX() + 3, asn.getY(), asn.getWidth() - 6, 1);
        g.setFont(theme::font(10.0f));
        text_cache::draw(g, "ASN " + targets, asn, juce::Justification::centred, false, ink);
        return;
    }

    // The shapes first, then the texts (issue #121: the renderer then
    // switches between fills and text images once per tile, not per line).
    // The ON square (its zone: the top left 44 px).
    const juce::Rectangle<int> square(12, 12, 20, 20);
    g.setColour(ink);
    if (s.on) {
        g.fillRect(square);
    } else {
        g.drawRect(square, 1);
    }
    // ASN's box (the top right 44 px).
    const int zone = ui::mods::zone;
    const juce::Rectangle<int> asn(r.getWidth() - zone + 4, 4, zone - 8, zone - 8);
    g.drawRect(asn, 1);
    // The trace and the output bar.
    const int top = zone + 20;
    const juce::Rectangle<int> bar(r.getWidth() - 14, top, 8, r.getHeight() - top - 6);
    const juce::Rectangle<int> box(6, top, bar.getX() - 6 - 6, bar.getHeight());
    g.setColour(faint);
    g.fillRect(box.getX(), box.getBottom() - 1, box.getWidth(), 1); // the 0 line
    g.drawRect(bar, 1);
    const int fill = ui::output_bar_fill(v.output[m], bar.getHeight());
    g.setColour(ink);
    g.fillRect(bar.withTop(bar.getBottom() - fill));
    draw_trace(g, v.traces[m], box, ink);
    // Number and type.
    g.setFont(theme::font(16.0f));
    text_cache::draw(g, name, juce::Rectangle<int>(zone, 5, r.getWidth() - 2 * zone, 19), juce::Justification::centredLeft,
                     false, ink);
    g.setFont(theme::font(11.0f));
    text_cache::draw_fitted(g, type, juce::Rectangle<int>(zone, 24, r.getWidth() - 2 * zone, 14),
                            juce::Justification::centredLeft, 1, 0.6f, ink);
    // ASN with its target count.
    g.setFont(theme::font(9.0f));
    text_cache::draw(g, "ASN", asn.withHeight(13).translated(0, 2), juce::Justification::centred, false, ink);
    g.setFont(theme::font(15.0f));
    text_cache::draw(g, targets, asn.withTrimmedTop(14), juce::Justification::centred, false, ink);
    // The key settings.
    g.setFont(theme::font(11.0f));
    text_cache::draw_fitted(g, str(ui::modulator_summary(s)), juce::Rectangle<int>(6, zone + 2, r.getWidth() - 12, 14),
                            juce::Justification::centredLeft, 1, 0.6f, ink);
}

void ModulatorsComponent::paint_part(juce::Graphics& g, const ModPart& part) const
{
    if (part.kind() == Kind::tile) {
        paint_tile(g, part);
        return;
    }
    g.fillAll(theme::background);
    const auto r = part.getLocalBounds();
    const auto& v = view();
    const auto lav = theme::lavender;
    const auto dimv = theme::dim(lav);
    switch (part.kind()) {
    case Kind::tile: break;
    case Kind::info: {
        auto a = r.reduced(2, 2);
        g.setFont(theme::font(10.0f));
        text_cache::draw(g, "BANK", a.removeFromTop(14), juce::Justification::centredLeft, false, dimv);
        g.setFont(theme::font(13.0f));
        text_cache::draw_fitted(g, str(ui::mod_bank_text(v)), a.removeFromTop(18), juce::Justification::centredLeft, 1,
                                0.6f, lav);
        g.setFont(theme::font(10.0f));
        text_cache::draw_fitted(g, juce::String(static_cast<int>(v.assignments)) + " TGT", a.removeFromTop(14),
                                juce::Justification::centredLeft, 1, 0.6f, dimv);
        break;
    }
    case Kind::page: {
        theme::draw_frame(g, r, lav);
        auto a = r.reduced(4, 4);
        g.setFont(theme::font(10.0f));
        text_cache::draw(g, "PAGE", a.removeFromTop(13), juce::Justification::centred, false, lav);
        g.setFont(theme::font(14.0f));
        text_cache::draw_fitted(g, ui_.page() == 0 ? "M1-8" : "M9-16", a.removeFromTop(20), juce::Justification::centred, 1,
                                0.6f, lav);
        const auto dots = a.withSizeKeepingCentre(22, 8);
        for (int p = 0; p < 2; ++p) {
            const juce::Rectangle<int> d(dots.getX() + p * 14, dots.getY(), 8, 8);
            g.setColour(lav);
            if (static_cast<std::size_t>(p) == ui_.page()) {
                g.fillRect(d);
            } else {
                g.drawRect(d, 1);
            }
        }
        break;
    }
    case Kind::height: {
        theme::draw_frame(g, r, lav);
        auto a = r.reduced(4, 3);
        g.setFont(theme::font(10.0f));
        text_cache::draw(g, "HEIGHT", a.removeFromTop(13), juce::Justification::centred, false, lav);
        g.setFont(theme::font(14.0f));
        text_cache::draw(g, juce::String(static_cast<int>(height_)), a, juce::Justification::centred, false, lav);
        break;
    }
    case Kind::ed_name: {
        // The number, the target count, OFF.
        const auto m = ui_.selected();
        const auto& s = v.settings[m];
        const bool typed = s.type != ModType::none;
        const auto ink = typed && s.on ? lav : dimv;
        auto a = r.reduced(2, 2);
        g.setFont(theme::font(22.0f));
        text_cache::draw_fitted(g, str(ui::mod_slot_name(m)), a.removeFromTop(24), juce::Justification::centredLeft, 1,
                                0.6f, ink);
        g.setFont(theme::font(10.0f));
        const juce::String line = !typed ? juce::String("EMPTY")
                                  : !s.on ? juce::String("OFF")
                                          : juce::String(static_cast<int>(v.targets[m])) + " TGT";
        text_cache::draw_fitted(g, line, a, juce::Justification::centredLeft, 1, 0.6f, ink);
        break;
    }
    case Kind::ed_summary: {
        const auto m = ui_.selected();
        const auto& s = v.settings[m];
        if (s.type == ModType::none) {
            break;
        }
        const auto ink = s.on ? lav : dimv;
        auto a = r.reduced(4, 4);
        g.setFont(theme::font(10.0f));
        text_cache::draw(g, "SETTINGS", a.removeFromTop(14), juce::Justification::centredLeft, false, dimv);
        g.setFont(theme::font(14.0f));
        text_cache::draw_fitted(g, str(ui::modulator_summary(s)) + (s.on ? juce::String() : dot_j() + "OFF"), a,
                                juce::Justification::centredLeft, 1, 0.6f, ink);
        break;
    }
    case Kind::scope: paint_scope(g, part); break;
    case Kind::ed_note: {
        // STEP (#123), or an empty slot.
        theme::draw_frame(g, r, dimv);
        const auto m = ui_.selected();
        const auto& s = v.settings[m];
        auto a = r.reduced(10, 8).withSizeKeepingCentre(r.getWidth() - 20, 44);
        g.setFont(theme::font(16.0f));
        const bool typed = s.type != ModType::none;
        text_cache::draw_fitted(g, typed ? str(ui::mod_type_name(s.type)) + " CONTROLS COME NEXT" : juce::String("PICK A TYPE"),
                                a.removeFromTop(24), juce::Justification::centred, 1, 0.6f, lav);
        g.setFont(theme::font(11.0f));
        text_cache::draw_fitted(g,
                                typed ? str(ui::modulator_summary(s))
                                      : "TAP LFO, ENV, NOTE, RANDOM, STEP OR MACRO TO ADD " + str(ui::mod_slot_name(m)),
                                a, juce::Justification::centred, 1, 0.6f, dimv);
        break;
    }
    case Kind::targets: {
        // The target list's place (#124): a plain dim frame (a dashed one this
        // size costs ~200 rectangles a repaint).
        theme::draw_frame(g, r, dimv);
        const auto m = ui_.selected();
        auto a = r.reduced(10, 8);
        g.setFont(theme::font(10.0f));
        text_cache::draw(g, "TARGETS", a.removeFromTop(14), juce::Justification::centredLeft, false, dimv);
        g.setFont(theme::font(14.0f));
        const auto n = static_cast<int>(v.targets[m]);
        text_cache::draw_fitted(g, n == 0 ? juce::String("NONE YET") : juce::String(n) + (n == 1 ? " TARGET" : " TARGETS"),
                                a.removeFromTop(20), juce::Justification::centredLeft, 1, 0.6f, lav);
        g.setFont(theme::font(10.0f));
        text_cache::draw_fitted(g, "THE LIST COMES NEXT", a.removeFromTop(14), juce::Justification::centredLeft, 1,
                                0.6f, dimv);
        break;
    }
    }
}

void ModulatorsComponent::paint_scope(juce::Graphics& g, const ModPart& part) const
{
    // The live scope (issue #121): the selected modulator's trace, larger
    // than a tile's, with a mid line for a BI type, the output bar and its
    // value (the newest point, so it repaints with the trace).
    const auto r = part.getLocalBounds();
    const auto& v = view();
    const auto m = ui_.selected();
    const auto& s = v.settings[m];
    const auto lav = theme::lavender;
    const auto ink = s.on ? lav : theme::dim(lav);
    const auto faint = theme::dim(ink);
    theme::draw_frame(g, r, faint);
    auto a = r.reduced(6, 4);
    auto head = a.removeFromTop(16);
    if (s.type == ModType::none) {
        g.setFont(theme::font(12.0f));
        text_cache::draw(g, "EMPTY", a, juce::Justification::centred, false, faint);
        g.setFont(theme::font(10.0f));
        text_cache::draw(g, "SCOPE", head, juce::Justification::centredLeft, false, faint);
        return;
    }
    const auto& trace = v.traces[m];
    const float last = trace.last();
    a.removeFromBottom(2);
    const auto bar = a.removeFromRight(10);
    a.removeFromRight(6);
    const auto box = a;
    g.setColour(faint);
    g.fillRect(box.getX(), box.getBottom() - 1, box.getWidth(), 1); // 0
    g.fillRect(box.getX(), box.getY(), box.getWidth(), 1);          // 1
    if (engine::default_polarity(s.type) == engine::ModPolarity::bi) {
        for (int x = box.getX(); x < box.getRight(); x += 8) {
            g.fillRect(x, box.getCentreY(), 4, 1); // BI swings around the middle
        }
    }
    g.drawRect(bar, 1);
    const int fill = ui::output_bar_fill(last, bar.getHeight());
    g.setColour(ink);
    g.fillRect(bar.withTop(bar.getBottom() - fill));
    draw_trace(g, trace, box, ink, 3);
    g.setFont(theme::font(10.0f)); // the texts after the shapes (see paint_tile)
    text_cache::draw(g, "SCOPE", head, juce::Justification::centredLeft, false, faint);
    g.setFont(theme::font(13.0f));
    text_cache::draw(g, juce::String(juce::roundToInt(last * 100.0f)) + "%", head, juce::Justification::centredRight,
                     false, ink);
}

} // namespace pun::app
