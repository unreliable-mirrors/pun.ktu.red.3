// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "ClipBar.h"

#include "Shortcut.h"
#include "SpeechKit.h"
#include "TextCache.h"
#include "Theme.h"
#include "UiClock.h"

#include <pun/engine/add_last.hpp>
#include <pun/ui/note_name.hpp>
#include <pun/ui/scenes_view.hpp>

#include <algorithm>
#include <cmath>

namespace pun::app {

namespace {

using Kind = ClipPart::Kind;
using ui::ClipBarAction;
using ui::ClipHeaderTile;

juce::String str(std::string_view s)
{
    return juce::String(juce::CharPointer_UTF8(s.data()), s.size());
}

juce::String utf8(const char* s)
{
    return juce::String(juce::CharPointer_UTF8(s));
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

// A 1 px dashed frame, drawn as pixel runs (drawDashedLine strokes paths:
// too slow for a grid of cells).
void dashed_rect(juce::Graphics& g, juce::Rectangle<int> r, int on, int off)
{
    const int step = on + off;
    for (int x = r.getX(); x < r.getRight(); x += step) {
        const int w = std::min(on, r.getRight() - x);
        g.fillRect(x, r.getY(), w, 1);
        g.fillRect(x, r.getBottom() - 1, w, 1);
    }
    for (int y = r.getY(); y < r.getBottom(); y += step) {
        const int h = std::min(on, r.getBottom() - y);
        g.fillRect(r.getX(), y, 1, h);
        g.fillRect(r.getRight() - 1, y, 1, h);
    }
}

// The learn tag at a part's bottom right, and the 3 px frame of the one
// waiting for a MIDI control (as the other blocks', 0052).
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

// A small filled triangle (the fallback font may not have the arrows).
void arrow(juce::Graphics& g, juce::Rectangle<float> r, int direction /* 0 up, 1 down, 2 left, 3 right */)
{
    juce::Path p;
    const float s = std::min(r.getWidth(), r.getHeight());
    const auto c = r.getCentre();
    const float h = s * 0.5f;
    switch (direction) {
    case 0: p.addTriangle(c.x - h, c.y + h * 0.8f, c.x + h, c.y + h * 0.8f, c.x, c.y - h * 0.8f); break;
    case 1: p.addTriangle(c.x - h, c.y - h * 0.8f, c.x + h, c.y - h * 0.8f, c.x, c.y + h * 0.8f); break;
    case 2: p.addTriangle(c.x + h * 0.8f, c.y - h, c.x + h * 0.8f, c.y + h, c.x - h * 0.8f, c.y); break;
    default: p.addTriangle(c.x - h * 0.8f, c.y - h, c.x - h * 0.8f, c.y + h, c.x + h * 0.8f, c.y); break;
    }
    g.fillPath(p);
}

// A tile's face: its Title Case label line and its value (0102's look).
struct Face {
    juce::String label;
    juce::String value;
    bool on = false;     // filled
    bool dim = false;    // 40%: not available now
    bool dashed = false;
    int glyph = -1;      // an arrow drawn after the value (0 up, 1 down, 2 left, 3 right)
};

juce::String look_of_face(const Face& f, juce::Colour c)
{
    return f.label + "|" + f.value + "|" + juce::String(static_cast<int>(f.on)) + juce::String(static_cast<int>(f.dim)) +
           juce::String(static_cast<int>(f.dashed)) + juce::String(f.glyph) + "|" + c.toString();
}

void draw_face(juce::Graphics& g, juce::Rectangle<int> r, const Face& f, juce::Colour colour, float value_size = 15.0f)
{
    const juce::Colour ink = f.dim ? theme::dim(colour) : colour;
    if (f.on) {
        g.setColour(ink);
        g.fillRect(r);
    } else if (f.dashed) {
        g.setColour(ink);
        dashed_rect(g, r, 4, 3);
    } else {
        theme::draw_frame(g, r, ink);
    }
    const juce::Colour text = f.on ? theme::background : ink;
    const juce::Colour label = f.on ? theme::background : (f.dim ? theme::dim(theme::lavender) : theme::lavender);
    auto area = r.reduced(6, 3);
    if (f.label.isNotEmpty()) {
        g.setFont(theme::font(10.0f));
        text_cache::draw_fitted(g, f.label, area.removeFromTop(12), juce::Justification::topLeft, 1, 0.6f, label);
    }
    g.setFont(theme::font(value_size));
    // The value's width only where an arrow follows it (laying text out costs).
    const int tw = f.value.isEmpty() || f.glyph < 0 ? 0
                                     : std::min(area.getWidth(), juce::roundToInt(text_cache::width(
                                                                    theme::font(value_size), f.value)) + 2);
    if (f.value.isNotEmpty()) {
        text_cache::draw_fitted(g, f.value, area,
                                f.label.isNotEmpty() ? juce::Justification::bottomLeft : juce::Justification::centredLeft, 1,
                                0.6f, text);
    }
    if (f.glyph >= 0) {
        g.setColour(text);
        const float s = 12.0f;
        const float x = static_cast<float>(area.getX() + tw + (tw > 0 ? 4 : 0));
        const float y = f.label.isNotEmpty() ? static_cast<float>(area.getBottom()) - s - 2.0f
                                             : static_cast<float>(area.getCentreY()) - s * 0.5f;
        arrow(g, {x, y, s, s}, f.glyph);
    }
}

// A value the face will show next, made ahead as draw_face draws it (issue
// #150).
void prepare_face_value(juce::Graphics& g, juce::Rectangle<int> r, const Face& f, juce::Colour colour,
                        const juce::String& value, float value_size = 15.0f)
{
    if (value.isEmpty()) {
        return;
    }
    const juce::Colour ink = f.dim ? theme::dim(colour) : colour;
    auto area = r.reduced(6, 3);
    if (f.label.isNotEmpty()) {
        area.removeFromTop(12);
    }
    g.setFont(theme::font(value_size));
    text_cache::prepare_fitted(g, value, area,
                               f.label.isNotEmpty() ? juce::Justification::bottomLeft : juce::Justification::centredLeft,
                               1, 0.6f, f.on ? theme::background : ink);
}

juce::String names(const std::vector<std::uint32_t>& tracks, const std::function<juce::String(std::size_t)>& label)
{
    juce::String s;
    for (const auto t : tracks) {
        s << (s.isEmpty() ? "" : " ") << (label ? label(t) : "T" + juce::String(static_cast<int>(t) + 1).paddedLeft('0', 2));
    }
    return s;
}

} // namespace

// ---------------------------------------------------------------------------
// ClipPart

ClipPart::ClipPart(ClipBarComponent& owner, Kind kind, int index, int row)
    : owner_(owner), kind_(kind), index_(index), row_(row)
{
    setOpaque(true);
    const bool passive = kind == Kind::info || kind == Kind::ruler || kind == Kind::lane_label || kind == Kind::hint ||
                         kind == Kind::undo_line || kind == Kind::text_line;
    setInterceptsMouseClicks(!passive, false);
}

void ClipPart::paint(juce::Graphics& g)
{
    owner_.paint_part(g, *this);
}

void ClipPart::set_look(const juce::String& look)
{
    if (look != look_) {
        look_ = look;
        repaint();
    }
}

void ClipPart::pointer_down(const juce::MouseEvent& e)
{
    owner_.part_down(*this, e);
}

void ClipPart::pointer_drag(const juce::MouseEvent& e)
{
    owner_.part_drag(*this, e);
}

void ClipPart::pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release)
{
    owner_.part_up(*this, e, release);
}

// ---------------------------------------------------------------------------
// RECENT CLIPS

RecentClipsOverlay::RecentClipsOverlay() : colour_(theme::green)
{
    no_focus(*this);
    setOpaque(true);
}

void RecentClipsOverlay::set_rows(std::vector<ui::RecentClipRow> rows)
{
    rows_ = std::move(rows);
    highlight_ = std::min(highlight_, rows_.empty() ? 0 : rows_.size() - 1);
    resized();
    repaint();
}

void RecentClipsOverlay::set_highlight(std::size_t row)
{
    if (!rows_.empty()) {
        highlight_ = std::min(row, rows_.size() - 1);
        resized();
        repaint();
    }
}

void RecentClipsOverlay::set_colour(juce::Colour colour)
{
    if (colour != colour_) {
        colour_ = colour;
        repaint();
    }
}

void RecentClipsOverlay::set_status(const juce::String& status, bool error)
{
    status_ = status;
    error_ = error;
    repaint();
}

void RecentClipsOverlay::resized()
{
    layout_ = ui::layout_recent_clips({0, 0, getWidth(), getHeight()}, rows_.size(), highlight_);
}

void RecentClipsOverlay::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    g.setColour(theme::green);
    g.drawRect(getLocalBounds(), 1);
    {
        auto t = to_juce(layout_.title);
        g.setFont(theme::font(22.0f));
        const juce::String title = "RECENT CLIPS (" + juce::String(static_cast<int>(rows_.size())) + ")";
        text_cache::draw(g, title, t.removeFromLeft(320), juce::Justification::centredLeft, true, theme::green);
        g.setFont(theme::font(12.0f));
        const juce::String note = status_.isNotEmpty() ? status_
                                                       : utf8("NEWEST FIRST \xc2\xb7 ACROSS PROJECTS \xc2\xb7 A TAP LOADS IT ON THIS TRACK");
        text_cache::draw(g, note, t, juce::Justification::centredLeft, true, error_ ? theme::alarm : theme::lavender);
        Face close{"Esc", "CLOSE", false, false, false, 1};
        draw_face(g, to_juce(layout_.close), close, theme::green);
    }
    g.setColour(theme::dim(theme::green));
    g.drawHorizontalLine(ui::recent_clip_row_height - 1, 0.0f, static_cast<float>(getWidth()));
    const std::int64_t now = juce::Time::currentTimeMillis();
    if (rows_.empty()) {
        g.setFont(theme::font(16.0f));
        text_cache::draw(g, "NO KEPT CLIPS YET: KEEP SAVES THE CLIP HERE",
                         getLocalBounds().withTrimmedTop(ui::recent_clip_row_height).reduced(12, 8),
                         juce::Justification::topLeft, true, theme::lavender);
        return;
    }
    for (std::size_t i = 0; i < layout_.rows.size(); ++i) {
        const std::size_t e = layout_.first + i;
        const auto& row = rows_[e];
        auto r = to_juce(layout_.rows[i]);
        const bool hi = e == highlight_;
        if (hi) {
            g.setColour(theme::green);
            g.fillRect(r.reduced(1, 0));
        }
        const juce::Colour ink = hi ? theme::background : theme::green;
        const juce::Colour sub = hi ? theme::background : theme::lavender;
        r = r.reduced(12, 0);
        g.setFont(theme::font(18.0f));
        text_cache::draw(g, str(row.name), r.removeFromLeft(240), juce::Justification::centredLeft, true, ink);
        g.setFont(theme::font(14.0f));
        text_cache::draw(g, juce::String(static_cast<int>(row.bars)) + (row.bars == 1 ? " BAR" : " BARS"),
                         r.removeFromLeft(110), juce::Justification::centredLeft, true, ink);
        text_cache::draw(g, juce::String(static_cast<int>(row.notes)) + (row.notes == 1 ? " NOTE" : " NOTES"),
                         r.removeFromLeft(120), juce::Justification::centredLeft, true, ink);
        g.setFont(theme::font(12.0f));
        text_cache::draw(g, str(ui::kept_when(row.kept_at_unix_ms, now)), r, juce::Justification::centredLeft, true, sub);
        g.setColour(theme::dim(theme::green));
        g.drawHorizontalLine(layout_.rows[i].bottom() - 1, 0.0f, static_cast<float>(getWidth()));
    }
}

void RecentClipsOverlay::mouseUp(const juce::MouseEvent& e)
{
    const auto p = e.getPosition();
    if (to_juce(layout_.close).contains(p)) {
        if (on_close) {
            on_close();
        }
        return;
    }
    for (std::size_t i = 0; i < layout_.rows.size(); ++i) {
        if (to_juce(layout_.rows[i]).contains(p)) {
            highlight_ = layout_.first + i;
            repaint();
            if (on_pick) {
                on_pick(highlight_);
            }
            return;
        }
    }
}

void RecentClipsOverlay::mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails& wheel)
{
    if (rows_.empty()) {
        return;
    }
    if (wheel.deltaY < 0) {
        set_highlight(highlight_ + 1);
    } else if (highlight_ > 0) {
        set_highlight(highlight_ - 1);
    }
}

// ---------------------------------------------------------------------------
// The clip's TEXT (issue #354)

namespace {

juce::Colour line_ink(const ui::SpeechLine& line)
{
    using LineKind = ui::SpeechLine::Kind;
    return line.kind == LineKind::error  ? theme::alarm
           : line.kind == LineKind::info ? theme::dim(theme::lavender)
                                         : theme::lavender;
}

} // namespace

ClipTextStrip::ClipTextStrip()
{
    no_focus(*this);
    setOpaque(true);
    addAndMakeVisible(field_);
    done_.set_colour(theme::green);
    done_.set_detail("ENTER");
    addAndMakeVisible(done_);
}

void ClipTextStrip::place(const ui::ClipBarLayout& layout)
{
    setBounds(to_juce(layout.text_field).getUnion(to_juce(layout.text_done)));
    field_.setBounds(to_juce(layout.text_field) - getPosition());
    done_.setBounds(to_juce(layout.text_done) - getPosition());
    line_area_ = to_juce(layout.text_field_line) - getPosition();
}

void ClipTextStrip::show(const ui::SpeechLine& line)
{
    if (!(line == line_)) {
        line_ = line;
        repaint(line_area_);
    }
}

void ClipTextStrip::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    g.setFont(theme::font(14.0f));
    text_cache::draw_fitted(g, str(line_.text), line_area_.reduced(4, 0), juce::Justification::centredLeft, 2, 0.7f,
                            line_ink(line_));
}

// ---------------------------------------------------------------------------
// The bar

ClipBarComponent::ClipBarComponent(ui::ViewModel& model) : model_(model), colour_(theme::track_colour(0))
{
    no_focus(*this);
    setOpaque(true);
    const auto add = [this](Kind kind, int index = 0, int row = 0) {
        parts_.push_back(std::make_unique<ClipPart>(*this, kind, index, row));
        addChildComponent(*parts_.back());
        return parts_.back().get();
    };
    for (const Kind k : {Kind::name, Kind::info, Kind::share, Kind::launch_q, Kind::hum, Kind::new_clip, Kind::keep, Kind::recent,
                         Kind::ruler, Kind::rec, Kind::add_last, Kind::undo_line,
                         Kind::mode, Kind::input_q, Kind::undo, Kind::redo, Kind::lane_toggle, Kind::height,
                         Kind::overview, Kind::text, Kind::text_line}) {
        (void)add(k);
    }
    for (std::size_t i = 0; i < ui::clip_header_tiles; ++i) {
        header_[i] = add(Kind::header, static_cast<int>(i));
    }
    // The rows (labels, cells, the hint) and the lane are one part each: a
    // full repaint is one paint, a change repaints only its element (frame
    // cost: a part per cell cost about 0.3 ms of a full repaint).
    grid_ = add(Kind::grid);
    lane_part_ = add(Kind::lane);
    add_last_len_ = add(Kind::add_last_len); // over REC and + ADD LAST when open (issue #372)
    recent_.on_pick = [this](std::size_t row) { load_recent(row); };
    recent_.on_close = [this] { open_recent(false); };
    addChildComponent(text_strip_);
    auto& field = text_strip_.field();
    field.on_typed = [this] { typed_text(); };
    field.on_leave = [this] { close_text(); };
    field.on_left = [this] {
        typed_text();
        publish_text();
        // Elsewhere in the window; not when the window itself lost it: it
        // gives it back to the field.
        if (juce::Component::getCurrentlyFocusedComponent() != nullptr) {
            close_text();
        }
    };
    text_strip_.done().on_tap = [this] { close_text(); };
    outside_ = std::make_unique<OutsidePress>(*this);
}

// Issue #370 (ADR 0404): a press anywhere (in the bar or not) but on the
// armed label disarms CLEAR ROW?.
struct ClipBarComponent::OutsidePress final : juce::MouseListener {
    explicit OutsidePress(ClipBarComponent& o) : owner(o) { juce::Desktop::getInstance().addGlobalMouseListener(this); }
    ~OutsidePress() override { juce::Desktop::getInstance().removeGlobalMouseListener(this); }
    OutsidePress(const OutsidePress&) = delete;
    OutsidePress& operator=(const OutsidePress&) = delete;
    void mouseDown(const juce::MouseEvent& e) override { owner.press_anywhere(e); }
    ClipBarComponent& owner;
};

void ClipBarComponent::press_anywhere(const juce::MouseEvent& e)
{
    // Issue #372: + ADD LAST's open length picker closes on a press off it.
    if (ui_.add_last_picker_open() && e.eventComponent != add_last_len_) {
        ui_.close_add_last_picker();
        sync_add_last_picker();
    }
    const auto armed = ui_.row_clear_armed();
    if (!armed) {
        return;
    }
    if (e.eventComponent == grid_) {
        const auto el = element_at(*grid_, e.getEventRelativeTo(grid_).getPosition());
        const auto r = el ? ui_.row_offset() + static_cast<std::size_t>(el->row) : rows_.size();
        if (el && el->kind == Kind::label && r < rows_.size() && !rows_[r].plus && rows_[r].pitch == *armed) {
            return; // the armed label: its tap clears
        }
    }
    ui_.disarm_row();
    refresh(now_ms_);
}

ClipBarComponent::~ClipBarComponent() = default;

void ClipBarComponent::set_mapping(const engine::Mapping* mapping)
{
    mapping_ = mapping;
    learn_key_.clear();
}

void ClipBarComponent::set_library(platform::ClipLibrary* library)
{
    library_ = library;
    library_revision_ = ~0ull;
    poll_library();
}

void ClipBarComponent::set_colour(juce::Colour colour)
{
    if (colour != colour_) {
        colour_ = colour;
        recent_.set_colour(colour);
        for (auto& p : parts_) {
            p->set_colour(colour);
        }
    }
}

void ClipBarComponent::set_height(ui::BottomHeight height)
{
    if (height != height_) {
        height_ = height;
        apply_layout();
    }
}

void ClipBarComponent::set_hum_open(bool open)
{
    if (open != hum_open_) {
        hum_open_ = open;
        refresh(now_ms_);
    }
}

void ClipBarComponent::set_keys(std::vector<std::uint8_t> held)
{
    // + ROW armed: the next key held becomes a row (0056).
    if (ui_.plus_row_armed() && !held.empty()) {
        const auto fresh = std::find_if(held.begin(), held.end(), [this](std::uint8_t n) {
            return std::find(keys_.begin(), keys_.end(), n) == keys_.end();
        });
        if (fresh != held.end()) {
            ui_.arm_plus_row(false);
            edit(engine::ClipEdit::row_add(*fresh));
        }
    }
    keys_ = std::move(held);
}

ClipPart* ClipBarComponent::part(Kind kind, int index, int row) noexcept
{
    for (auto& p : parts_) {
        if (p->kind() == kind && p->index() == index && p->row() == row) {
            return p.get();
        }
    }
    return nullptr;
}

const engine::ClipContents* ClipBarComponent::contents() const noexcept
{
    const auto& v = view();
    return v.shown ? &v.shown->contents() : nullptr;
}

const std::vector<engine::ClipNote>& ClipBarComponent::heard() const noexcept
{
    static const std::vector<engine::ClipNote> demo = ui::demo_heard_notes();
    if (demo_ && demo_->heard) {
        return demo;
    }
    return view().heard;
}

void ClipBarComponent::resized()
{
    apply_layout();
}

void ClipBarComponent::apply_layout()
{
    const auto* c = contents();
    const std::size_t cells = c != nullptr ? ui::cells_per_page(c->step) : 16;
    layout_ = ui::layout_clip_bar(getWidth(), height_, cells, ui_.lane(), text_.on);
    laid_text_ = text_.on;
    laid_cells_ = cells;
    laid_lane_ = ui_.lane();
    const bool folded = height_ == ui::BottomHeight::folded;
    const auto place = [](ClipPart* p, const ui::Rect& r, bool show) {
        p->setBounds(to_juce(r));
        p->setVisible(show && !r.empty());
    };
    for (auto& p : parts_) {
        switch (p->kind()) {
        case Kind::name: place(p.get(), layout_.name, true); break;
        case Kind::info: place(p.get(), layout_.info, !folded); break;
        case Kind::share: place(p.get(), layout_.share, !folded); break;
        case Kind::launch_q: place(p.get(), layout_.launch_q, !folded); break;
        case Kind::hum: place(p.get(), layout_.hum, true); break;
        case Kind::new_clip: place(p.get(), layout_.new_clip, !folded); break;
        case Kind::keep: place(p.get(), layout_.keep, !folded); break;
        case Kind::recent: place(p.get(), layout_.recent, !folded); break;
        case Kind::header: place(p.get(), layout_.header[static_cast<std::size_t>(p->index())], !folded); break;
        case Kind::ruler: place(p.get(), layout_.ruler, !folded); break;
        case Kind::grid:
            place(p.get(),
                  {layout_.label_x, layout_.row_y, layout_.grid.right() - layout_.label_x,
                   static_cast<int>(layout_.rows) * (ui::clip_bar::row_height + ui::clip_bar::row_gap) - ui::clip_bar::row_gap},
                  !folded && layout_.rows > 0);
            break;
        case Kind::lane:
            place(p.get(), {layout_.label_x, layout_.lane.y, layout_.grid.right() - layout_.label_x, layout_.lane.h},
                  !folded && !layout_.lane.empty());
            break;
        case Kind::label:
        case Kind::cell:
        case Kind::lane_label:
        case Kind::lane_cell:
        case Kind::hint: break; // elements of the grid and the lane
        case Kind::rec: place(p.get(), layout_.rec, true); break;
        case Kind::add_last: place(p.get(), layout_.add_last, true); break;
        case Kind::undo_line: place(p.get(), layout_.undo_line, !folded); break;
        case Kind::mode: place(p.get(), layout_.mode, !folded); break;
        case Kind::input_q: place(p.get(), layout_.input_q, !folded); break;
        case Kind::undo: place(p.get(), layout_.undo, !folded); break;
        case Kind::redo: place(p.get(), layout_.redo, !folded); break;
        case Kind::lane_toggle: place(p.get(), layout_.lane_toggle, !folded); break;
        case Kind::height: place(p.get(), layout_.height_tile, folded); break;
        case Kind::overview: place(p.get(), layout_.overview, folded); break;
        case Kind::text: place(p.get(), layout_.text, !folded); break;
        case Kind::text_line: place(p.get(), layout_.text_line, !folded); break;
        case Kind::add_last_len: place(p.get(), layout_.add_last_len, ui_.add_last_picker_open()); break;
        }
    }
    if (layout_.text_field.empty()) {
        close_text(); // folded, or no SPEECH any more
    } else {
        text_strip_.place(layout_);
    }
    // Laid out again: the parts repaint whole; their elements' looks start over.
    for (auto& row : cell_looks_) {
        row.fill({});
    }
    label_looks_.fill({});
    lane_looks_.fill({});
    lane_label_look_.clear();
    hint_look_.clear();
    apply_learn_mode();
    refresh(now_ms_);
    update_tag(); // a drag's tag follows its cell
    repaint();
}

// ---------------------------------------------------------------------------
// The frame's tick

std::optional<std::uint32_t> ClipBarComponent::playhead() const
{
    const auto& s = model_.state();
    const auto& v = view();
    if (s.selected >= ui::max_tracks || v.clip == engine::no_clip) {
        return std::nullopt;
    }
    const auto& t = s.tracks[s.selected];
    if (!t.clip_playing || t.clip != v.clip) {
        return std::nullopt;
    }
    return t.step;
}

bool ClipBarComponent::row_sounding(std::uint8_t pitch) const
{
    const auto& s = model_.state();
    return s.selected < ui::max_tracks && playhead().has_value() && s.tracks[s.selected].clip_pitch_on(pitch);
}

namespace {

// The gap after cell i (0 after the page's last): a cell paints into it when
// its note runs on (ADR 0153), so its repaint and clip area include it.
int gap_after(const ui::ClipBarLayout& l, std::size_t i) noexcept
{
    return i + 1 < l.cells ? l.cell_x(i + 1) - l.cell_x(i) - l.cell_w : 0;
}

} // namespace

void ClipBarComponent::tick(std::uint32_t dirty, double now_ms)
{
    now_ms_ = now_ms;
    const auto row_armed = ui_.row_clear_armed();
    // A row label held arms CLEAR ROW? (issue #370); + ADD LAST held opens
    // its length picker (issue #372).
    ui_.update(now_ms);
    const bool row_arm_changed = ui_.row_clear_armed() != row_armed;
    sync_add_last_picker(); // shown as the model has it (a set opened closes it too)
    poll_library();
    // A length drag held at the grid's edge (ADR 0190): timed here, as the
    // pointer may not move.
    if (length_drag_) {
        drag_length(false, now_ms);
    }
    // A REC pass that changed its clip is one undo step (0069, 0072).
    for (const auto& r : model_.finished_passes()) {
        if (!r.changed || r.clip == engine::no_clip) {
            continue;
        }
        const std::string what = "REC PASS " + std::to_string(r.pass) +
                                 (r.mode == engine::RecordMode::replace ? " REPL" : " ODUB");
        if (r.copied_from != engine::no_clip) {
            std::vector<std::string> kept;
            for (const auto t : r.kept_by) {
                kept.push_back(track_label ? track_label(t).toStdString() : "T" + std::to_string(t + 1));
            }
            const auto original = model_.clip(r.copied_from);
            ui_.copied(r.clip, what, original ? original->name() : std::string("THE ORIGINAL"), kept);
        } else {
            ui_.pushed(r.clip, what);
        }
    }
    tick_text();
    const bool text_changed = update_text(); // after the edits it published
    const auto* c = contents();
    const std::size_t cells = c != nullptr ? ui::cells_per_page(c->step) : 16;
    if (cells != laid_cells_ || ui_.lane() != laid_lane_ || text_.on != laid_text_) {
        apply_layout();
        return;
    }
    // What the bar shows changed, or a blink turned (250 ms: the armed look,
    // a pending launch, + ROW armed, the flash and the clear's timeout).
    // Looks are compared: a part repaints only when its own changed.
    const std::uint32_t mine = ui::dirty_clip_bar | ui::dirty_tracks | ui::dirty_transport | ui::dirty_selection;
    // MIDI learn on or off, or another part picked: the parts stop taking
    // the mouse and the tags show.
    const auto learn_key = learning() ? juce::String("on|") + str(learn_->marked()) : juce::String("off");
    if (learn_key != learn_key_) {
        learn_key_ = learn_key;
        apply_learn_mode();
        repaint();
    }
    // Something blinks or times out: the REC tile armed, a pending launch,
    // + ROW armed, CLEAR ALL armed, + ADD LAST's flash.
    const auto& s = model_.state();
    const auto& t = s.tracks[std::min(s.selected, ui::max_tracks - 1)];
    const bool timed = t.rec_armed || t.launch_pending || ui_.plus_row_armed() || ui_.clear_armed() ||
                       now_ms < added_until_ms_ + 300.0;
    const auto phase = static_cast<std::int64_t>(now_ms / 250.0);
    if ((dirty & mine) != 0 || (timed && phase != blink_phase_) || timed != was_timed_ || text_changed ||
        row_arm_changed) {
        blink_phase_ = phase;
        was_timed_ = timed;
        refresh(now_ms);
    }
}

void ClipBarComponent::refresh(double now_ms)
{
    ui_.clip_changed(view().clip);
    const auto* c = contents();
    const auto& s = model_.state();
    const std::uint8_t root = s.selected < ui::max_tracks ? s.tracks[s.selected].root_note : 60;
    static const engine::ClipContents empty;
    const engine::ClipContents& contents_now = c != nullptr ? *c : empty;
    rows_ = c != nullptr ? ui::clip_rows(contents_now, ui_.rows_mode(), root, heard()) : std::vector<ui::ClipRow>{};
    if (!ui_.row_offset_set() && !rows_.empty()) {
        ui_.set_row_offset(ui::initial_row_offset(rows_, ui_.rows_mode(), root));
    }
    const std::size_t visible = layout_.rows;
    const std::size_t offset = ui_.clamp_offset(rows_.size(), visible);
    const auto ph = playhead();
    ui_.update_view(contents_now, ph);
    cells_.clear();
    for (std::size_t r = 0; r < visible && offset + r < rows_.size(); ++r) {
        const auto& row = rows_[offset + r];
        cells_.push_back(ui::row_cells(contents_now, row, ui_.first_step(contents_now.step), layout_.cells, heard(), ph,
                                       !row.plus && row_sounding(row.pitch)));
    }
    // What the notes sing (issue #354).
    cell_syllables_.assign(cells_.size(), {});
    if (c != nullptr && text_clip_ == view().clip && text_track_ == s.selected) {
        for (std::size_t r = 0; r < cells_.size(); ++r) {
            const auto& row = rows_[offset + r];
            if (!row.plus && !row.heard) {
                cell_syllables_[r] = ui::row_syllables(contents_now, row.pitch, ui_.first_step(contents_now.step),
                                                       layout_.cells, labels_.size());
            }
        }
    }
    if (height_ == ui::BottomHeight::folded) {
        overview_ = c != nullptr ? ui::overview_lane(contents_now) : std::vector<std::uint8_t>{};
    }
    // The lane's row: the row last touched, else the first shown with notes.
    lane_has_row_ = false;
    if (const auto p = ui_.lane_pitch()) {
        lane_pitch_ = *p;
        lane_has_row_ = true;
    } else {
        for (std::size_t r = offset; r < rows_.size(); ++r) {
            if (!rows_[r].plus && !rows_[r].heard) {
                lane_pitch_ = rows_[r].pitch;
                lane_has_row_ = true;
                break;
            }
        }
    }
    lane_.assign(layout_.cells, 0);
    if (lane_has_row_ && c != nullptr) {
        for (std::size_t i = 0; i < layout_.cells; ++i) {
            lane_[i] = ui::step_velocity(contents_now, lane_pitch_,
                                         view_first() + static_cast<std::uint32_t>(i));
        }
    }
    // The hint under the rows of an empty clip (or no clip), in the grid.
    {
        const std::size_t shown = c == nullptr ? 0 : cells_.size();
        hint_rect_ = {};
        if (height_ != ui::BottomHeight::folded && shown < visible && layout_.rows > 0) {
            const int y = static_cast<int>(shown) * (ui::clip_bar::row_height + ui::clip_bar::row_gap);
            hint_rect_ = grid_->getLocalBounds().withTop(y);
        }
    }
    for (auto& p : parts_) {
        if (p->isVisible() && p->kind() != Kind::grid && p->kind() != Kind::lane) {
            p->set_look(look_of(*p, now_ms));
        }
    }
    // The grid's and the lane's elements: only what changed repaints.
    const auto update = [&](juce::String& cached, ClipPart* part, Kind kind, int index, int row) {
        auto look = element_look(kind, index, row, now_ms);
        if (look != cached) {
            cached = std::move(look);
            auto area = element_rect(kind, index, row);
            if (kind == Kind::cell) {
                area.setWidth(area.getWidth() + gap_after(layout_, static_cast<std::size_t>(index)));
            }
            part->repaint(area);
        }
    };
    if (grid_->isVisible()) {
        for (std::size_t r = 0; r < layout_.rows && r < ui::clip_bar::max_rows; ++r) {
            update(label_looks_[r], grid_, Kind::label, 0, static_cast<int>(r));
            for (std::size_t i = 0; i < layout_.cells; ++i) {
                update(cell_looks_[r][i], grid_, Kind::cell, static_cast<int>(i), static_cast<int>(r));
            }
        }
        update(hint_look_, grid_, Kind::hint, 0, 0);
    }
    if (lane_part_->isVisible()) {
        update(lane_label_look_, lane_part_, Kind::lane_label, 0, 0);
        for (std::size_t i = 0; i < layout_.cells; ++i) {
            update(lane_looks_[i], lane_part_, Kind::lane_cell, static_cast<int>(i), 0);
        }
    }
}

// ---------------------------------------------------------------------------
// Looks

namespace {

Face header_face(ClipHeaderTile t, const engine::ClipContents* c, const ui::ClipBarUi& ui, bool locked, std::uint32_t meter,
                 std::size_t rows, std::size_t visible, ui::BottomHeight height)
{
    const bool none = c == nullptr;
    const bool edits = !none && !locked;
    Face f;
    switch (t) {
    case ClipHeaderTile::rows: f = {"Rows", str(ui::rows_mode_name(ui.rows_mode())), false, none}; break;
    case ClipHeaderTile::rows_up: f = {"Rows", {}, false, none || ui.row_offset() == 0, false, 0}; break;
    case ClipHeaderTile::rows_down: f = {{}, {}, false, none || ui.row_offset() + visible >= rows, false, 1}; break;
    case ClipHeaderTile::page_prev: f = {"Bar", {}, false, none || (c != nullptr && ui::view_count(*c) < 2), false, 2}; break;
    case ClipHeaderTile::page:
        // The bars in view (ADR 0190).
        f = {ui.follow() ? "Follow" : "View", none ? juce::String("-") : str(ui::view_bars(*c, ui.view(), meter)),
             ui.follow() && !none, none};
        break;
    case ClipHeaderTile::page_next: f = {{}, {}, false, none || (c != nullptr && ui::view_count(*c) < 2), false, 3}; break;
    case ClipHeaderTile::step: f = {"Step", none ? "-" : str(ui::step_name(c->step)), false, !edits}; break;
    case ClipHeaderTile::length:
        f = {"Length", none ? "-" : str(ui::length_text(c->beats, meter)), false, !edits}; // "1 1/3 BARS" in 3/4 (ADR 0323)
        break;
    case ClipHeaderTile::double_len:
        f = {"Double", utf8("\xc3\x97" "2"), false, !edits || (c != nullptr && c->beats * 2 > engine::ClipContents::max_beats)};
        break;
    case ClipHeaderTile::shift_left: f = {"Shift", {}, false, !edits, false, 2}; break;
    case ClipHeaderTile::shift_right: f = {{}, {}, false, !edits, false, 3}; break;
    case ClipHeaderTile::trans_down: f = {"Trans", "-1", false, !edits}; break;
    case ClipHeaderTile::trans_up: f = {{}, "+1", false, !edits}; break;
    case ClipHeaderTile::clear_all:
        f = {"Clear All", ui.clear_armed() ? utf8("SURE \xe2\x9c\x93") : juce::String("CLEAR"), ui.clear_armed(), !edits};
        break;
    case ClipHeaderTile::height: f = {"Height", juce::String(static_cast<int>(height)), false, false}; break;
    }
    return f;
}

} // namespace

juce::String ClipBarComponent::tracks_line() const
{
    const auto& v = view();
    juce::String line;
    if (v.clip == engine::no_clip) {
        return line;
    }
    if (!v.usage.tracks.empty()) {
        line << "ON " << names(v.usage.tracks, track_label);
    } else {
        line << "NOT ON A TRACK";
    }
    if (!v.usage.scenes.empty()) {
        juce::String sc;
        for (const auto& tag : ui::scene_tags(model_.scenes(), v.usage.scenes)) { // as SCENES numbers them (#368)
            sc << (sc.isEmpty() ? "" : " ") << str(tag);
        }
        line << utf8(" \xc2\xb7 ") << sc;
    }
    return line;
}

juce::String ClipBarComponent::element_look(Kind kind, int index, int row_index_, double now_ms) const
{
    const auto& v = view();
    const auto* c = contents();
    const auto& s = model_.state();
    const auto colour = colour_.toString();
    const bool blink = static_cast<std::int64_t>(now_ms / 250.0) % 2 == 0;
    switch (kind) {
    case Kind::name: {
        const auto& t = s.tracks[std::min(s.selected, ui::max_tracks - 1)];
        const bool pending = t.launch_pending && (t.pending_clip == v.clip || t.stop_pending);
        return colour + "|" + juce::String(static_cast<int>(v.clip)) + "|" + (c != nullptr ? str(v.shown->name()) : "") + "|" +
               (c != nullptr ? str(ui::clip_info(*c, meter())) : "") + "|" + juce::String(static_cast<int>(pending && blink)) +
               juce::String(static_cast<int>(playhead().has_value())) + "|" + juce::String(static_cast<int>(height_));
    }
    case Kind::info:
        return colour + "|" + tracks_line() + "|" + str(ui_.copy_line(v.clip)) + "|" +
               juce::String(static_cast<int>(v.locked)) + "|" +
               juce::String(static_cast<int>(v.usage.linked)) + "|" +
               juce::String(static_cast<int>(s.tracks[std::min(s.selected, ui::max_tracks - 1)].launch_pending)) +
               juce::String(static_cast<int>(s.tracks[std::min(s.selected, ui::max_tracks - 1)].stop_pending)) + "|" +
               (track_label ? track_label(s.selected) : juce::String());
    case Kind::share:
    case Kind::launch_q:
    case Kind::hum:
    case Kind::new_clip:
    case Kind::keep:
    case Kind::recent:
    case Kind::mode:
    case Kind::input_q:
    case Kind::undo:
    case Kind::redo:
    case Kind::lane_toggle:
    case Kind::height:
    case Kind::header: {
        Face f;
        const bool none = c == nullptr;
        switch (kind) {
        case Kind::share: f = {"Share", v.usage.linked ? "LINKED" : "COPY", v.usage.linked, none}; break;
        case Kind::launch_q: f = {"Launch Q", none ? "-" : str(ui::quantize_name(c->quantize)), false, none || v.locked}; break;
        case Kind::hum: f = {"Melody", "HUM", hum_open_, false}; break;
        case Kind::new_clip: f = {"Clip", "NEW", false, false}; break;
        case Kind::keep: f = {"Clip", "KEEP", false, none || library_ == nullptr}; break;
        case Kind::recent: f = {"Library", "RECENT", recent_open_, false, false, recent_open_ ? 1 : 0}; break;
        case Kind::mode:
            f = {"Rec Mode", ui_.rec_mode() == engine::RecordMode::replace ? "REPL" : "ODUB",
                 ui_.rec_mode() == engine::RecordMode::replace, false};
            break;
        case Kind::input_q:
            f = {"Input Q", ui_.input_quantize() ? (none ? juce::String("STEP") : str(ui::step_name(c->step))) : juce::String("OFF"),
                 false, false};
            break;
        case Kind::undo: f = {shortcut_title_label("Z"), "UNDO", false, v.undo == 0 || v.locked}; break;
        case Kind::redo: f = {shortcut_title_label("Y"), "REDO", false, v.redo == 0 || v.locked}; break;
        case Kind::lane_toggle: f = {"Velocity Lane", ui_.lane() ? "ON" : "OFF", ui_.lane(), false}; break;
        case Kind::height: f = {"Height", juce::String(static_cast<int>(height_)), false, false, false, 0}; break;
        default:
            f = header_face(static_cast<ClipHeaderTile>(index), c, ui_, v.locked, meter(), rows_.size(), layout_.rows, height_);
            break;
        }
        return look_of_face(f, colour_);
    }
    case Kind::ruler: {
        juce::String l = colour + "|" + juce::String(static_cast<int>(view_first())) + "|" +
                         juce::String(static_cast<int>(layout_.cells)) + "|" + juce::String(static_cast<int>(meter())) + "|";
        if (c != nullptr) {
            l << static_cast<int>(c->step) << "|" << static_cast<int>(engine::step_count(*c));
        }
        if (const auto ph = playhead()) {
            l << "|p" << static_cast<int>(*ph);
        }
        return l;
    }
    case Kind::label: {
        const auto r = static_cast<std::size_t>(row_index_);
        const std::size_t i = ui_.row_offset() + r;
        if (i >= rows_.size() || r >= cells_.size()) {
            return "none";
        }
        const auto& row = rows_[i];
        return colour + "|" + juce::String(static_cast<int>(row.pitch)) + juce::String(static_cast<int>(row.plus)) +
               juce::String(static_cast<int>(row.heard)) + "|" + juce::String(static_cast<int>(row_sounding(row.pitch))) +
               juce::String(static_cast<int>(row.plus && ui_.plus_row_armed() && blink)) +
               juce::String(static_cast<int>(row.plus && ui_.plus_row_armed())) +
               juce::String(static_cast<int>(lane_has_row_ && height_ == ui::BottomHeight::grown && ui_.lane() &&
                                             lane_pitch_ == row.pitch)) +
               juce::String(static_cast<int>(!row.plus && ui_.row_clear_armed() == row.pitch));
    }
    case Kind::cell: {
        const auto r = static_cast<std::size_t>(row_index_);
        const auto i = static_cast<std::size_t>(index);
        if (r >= cells_.size() || i >= cells_[r].size()) {
            return "none";
        }
        const auto& cl = cells_[r][i];
        const auto syllable = cell_syllable(r, i);
        return colour + "|" + juce::String(static_cast<int>(cl.kind)) + "," + juce::String(static_cast<int>(cl.velocity)) +
               "," + juce::String(static_cast<int>(cl.accent)) + juce::String(static_cast<int>(cl.on_grid)) +
               juce::String(static_cast<int>(cl.playhead)) + juce::String(static_cast<int>(cl.sounding)) +
               juce::String(static_cast<int>(cl.dashed_row)) + juce::String(static_cast<int>(cl.run)) +
               juce::String(static_cast<int>(cl.open_left)) + juce::String(static_cast<int>(cl.open_right)) + "|" +
               (cl.sounding ? juce::String(static_cast<int>(rows_[ui_.row_offset() + r].pitch)) : juce::String()) + "|" +
               syllable.text + (text_.old ? "~" : "") + juce::String(syllable.area.getWidth());
    }
    case Kind::text:
        return colour + "|" + str(text_.words) + "|" + str(text_.line.line.text) + "|" +
               juce::String(static_cast<int>(text_.own)) + juce::String(static_cast<int>(text_open_)) +
               juce::String(static_cast<int>(c == nullptr));
    case Kind::text_line: return c == nullptr ? juce::String() : str(text_.line.line.text);
    case Kind::lane_label: return colour + "|" + juce::String(static_cast<int>(lane_has_row_)) + juce::String(static_cast<int>(lane_pitch_));
    case Kind::lane_cell: {
        const auto i = static_cast<std::size_t>(index);
        const auto ph = playhead();
        const bool here = ph && *ph == view_first() + static_cast<std::uint32_t>(i);
        return colour + "|" + juce::String(i < lane_.size() ? static_cast<int>(lane_[i]) : 0) + juce::String(static_cast<int>(here));
    }
    case Kind::hint:
        return hint_rect_.isEmpty() ? juce::String("none")
                                    : colour + "|" + juce::String(static_cast<int>(c == nullptr)) + "|" + hint_rect_.toString();
    case Kind::rec: {
        const auto& t = s.tracks[std::min(s.selected, ui::max_tracks - 1)];
        return colour + "|" + juce::String(static_cast<int>(t.rec_armed)) + juce::String(static_cast<int>(t.recording)) +
               juce::String(static_cast<int>(t.rec_stopping)) + "|" + juce::String(static_cast<int>(t.rec_beats_left)) + "|" +
               juce::String(static_cast<int>(ui_.rec_mode())) + "|" + juce::String(static_cast<int>(t.rec_armed && blink)) +
               "|" + juce::String(static_cast<int>(height_));
    }
    case Kind::add_last:
        return colour + "|" + juce::String(static_cast<int>(heard().size())) + "|" +
               (now_ms < added_until_ms_ ? added_text_ : juce::String()) + "|" + juce::String(static_cast<int>(height_)) +
               juce::String(static_cast<int>(s.tracks[std::min(s.selected, ui::max_tracks - 1)].recording)) + "|" +
               juce::String(static_cast<int>(v.on_track.current() != engine::no_clip)) + // issue #372: NEW n BARS
               juce::String(static_cast<int>(model_.add_last_bars()));
    case Kind::add_last_len: return colour + "|" + juce::String(static_cast<int>(model_.add_last_bars()));
    case Kind::undo_line: return str(ui_.undo_line(v.clip, v.undo));
    case Kind::overview: {
        juce::String l = colour + "|" + juce::String(static_cast<int>(v.clip)) + "|" +
                         juce::String(v.shown ? static_cast<juce::int64>(v.shown->version()) : 0) + "|" +
                         juce::String(static_cast<int>(meter())) + "|";
        if (const auto ph = playhead()) {
            l << static_cast<int>(*ph);
        }
        return l;
    }
    case Kind::grid:
    case Kind::lane: break; // parts of their own, not elements
    }
    return {};
}

// ---------------------------------------------------------------------------
// Painting

void ClipBarComponent::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
}

void ClipBarComponent::paint_element(juce::Graphics& g, Kind kind, int index, int row_index_, juce::Rectangle<int> r) const
{
    g.setColour(theme::background);
    g.fillRect(r);
    const auto& v = view();
    const auto* c = contents();
    const auto& s = model_.state();
    const auto& track = s.tracks[std::min(s.selected, ui::max_tracks - 1)];
    const juce::Colour tc = colour_;
    const bool blink = static_cast<std::int64_t>(now_ms_ / 250.0) % 2 == 0;
    switch (kind) {
    case Kind::name: {
        const bool pending = track.launch_pending && (track.pending_clip == v.clip || track.stop_pending);
        if (pending && blink) {
            g.setColour(theme::dim(theme::green));
            g.fillRect(r);
        }
        theme::draw_frame(g, r, theme::green);
        auto a = r.reduced(8, 4);
        const bool folded = height_ == ui::BottomHeight::folded;
        g.setFont(theme::font(10.0f));
        juce::String label = "CLIP";
        if (c != nullptr) {
            label << (playhead() ? utf8(" \xc2\xb7 PLAYING") : pending ? utf8(" \xc2\xb7 LAUNCHING") : utf8(" \xc2\xb7 TAP TO LAUNCH"));
        }
        text_cache::draw(g, label, a.removeFromTop(12), juce::Justification::topLeft, true, theme::lavender);
        g.setFont(theme::font(folded ? 18.0f : 22.0f));
        text_cache::draw(g, c != nullptr ? str(v.shown->name()) : juce::String("NO CLIP"), a.removeFromTop(folded ? 20 : 24),
                         juce::Justification::centredLeft, true, c != nullptr ? theme::green : theme::dim(theme::green));
        g.setFont(theme::font(11.0f));
        text_cache::draw_fitted(g, c != nullptr ? str(ui::clip_info(*c, meter())) : juce::String("NEW, + ADD LAST OR REC"), a,
                                juce::Justification::topLeft, 1, 0.7f, theme::lavender);
        break;
    }
    case Kind::info: {
        auto a = r.reduced(2, 2);
        if (r.getHeight() < 30 && v.clip != engine::no_clip) {
            // Issue #354: one line, over the clip's TEXT: what matters most.
            juce::String text = tracks_line() + utf8(" \xc2\xb7 ") + (v.usage.linked ? "LINKED" : "COPY");
            juce::Colour ink = theme::lavender;
            if (v.locked) {
                text = "REC PASS INTO IT: EDITS WAIT";
            } else if (track.launch_pending && track.stop_pending) {
                text = "STOPS AT THE QUANTIZE";
            } else if (track.launch_pending && track.pending_clip == v.clip) {
                text = s.transport.playing ? "LAUNCHES AT THE QUANTIZE" : "STARTS WITH PLAY";
            } else if (const auto copy = ui_.copy_line(v.clip); !copy.empty()) {
                text = str(copy);
            } else {
                ink = tc;
            }
            g.setFont(theme::font(12.0f));
            text_cache::draw_fitted(g, text, r.reduced(2, 0), juce::Justification::centredLeft, 1, 0.7f, ink);
            break;
        }
        const auto line = [&](const juce::String& text, juce::Colour ink) {
            if (text.isEmpty() || a.getHeight() < 14) {
                return;
            }
            g.setFont(theme::font(12.0f));
            text_cache::draw_fitted(g, text, a.removeFromTop(30), juce::Justification::topLeft, 2, 0.85f, ink);
        };
        if (v.clip == engine::no_clip) {
            line("NOTHING ON " + (track_label ? track_label(s.selected) : juce::String("THIS TRACK")), theme::lavender);
            break;
        }
        line(tracks_line() + utf8(" \xc2\xb7 ") + (v.usage.linked ? "LINKED" : "COPY"), tc);
        if (const auto copy = ui_.copy_line(v.clip); !copy.empty()) {
            line(str(copy), theme::lavender);
        }
        if (v.locked) {
            line("REC PASS INTO IT: EDITS WAIT", theme::lavender);
        } else if (track.launch_pending && track.stop_pending) {
            line("STOPS AT THE QUANTIZE", theme::lavender);
        } else if (track.launch_pending && track.pending_clip == v.clip) {
            line(s.transport.playing ? "LAUNCHES AT THE QUANTIZE" : "STARTS WITH PLAY", theme::lavender);
        }
        break;
    }
    case Kind::share:
    case Kind::launch_q:
    case Kind::hum:
    case Kind::new_clip:
    case Kind::keep:
    case Kind::recent:
    case Kind::mode:
    case Kind::input_q:
    case Kind::undo:
    case Kind::redo:
    case Kind::lane_toggle:
    case Kind::height:
    case Kind::header: {
        Face f;
        const bool none = c == nullptr;
        switch (kind) {
        case Kind::share: f = {"Share", v.usage.linked ? "LINKED" : "COPY", v.usage.linked, none}; break;
        case Kind::launch_q: f = {"Launch Q", none ? "-" : str(ui::quantize_name(c->quantize)), false, none || v.locked}; break;
        case Kind::hum: f = {"Melody", "HUM", hum_open_, false}; break;
        case Kind::new_clip: f = {"Clip", "NEW", false, false}; break;
        case Kind::keep: f = {"Clip", "KEEP", false, none || library_ == nullptr}; break;
        case Kind::recent: f = {"Library", "RECENT", recent_open_, false, false, recent_open_ ? 1 : 0}; break;
        case Kind::mode:
            f = {"Rec Mode", ui_.rec_mode() == engine::RecordMode::replace ? "REPL" : "ODUB",
                 ui_.rec_mode() == engine::RecordMode::replace, false};
            break;
        case Kind::input_q:
            f = {"Input Q", ui_.input_quantize() ? (none ? juce::String("STEP") : str(ui::step_name(c->step))) : juce::String("OFF"),
                 false, false};
            break;
        case Kind::undo: f = {shortcut_title_label("Z"), "UNDO", false, v.undo == 0 || v.locked}; break;
        case Kind::redo: f = {shortcut_title_label("Y"), "REDO", false, v.redo == 0 || v.locked}; break;
        case Kind::lane_toggle: f = {"Velocity Lane", ui_.lane() ? "ON" : "OFF", ui_.lane(), false}; break;
        case Kind::height: f = {"Height", juce::String(static_cast<int>(height_)), false, false, false, 0}; break;
        default:
            f = header_face(static_cast<ClipHeaderTile>(index), c, ui_, v.locked, meter(), rows_.size(), layout_.rows, height_);
            break;
        }
        draw_face(g, r, f, theme::green);
        if (kind == Kind::header && static_cast<ClipHeaderTile>(index) == ClipHeaderTile::page && c != nullptr) {
            // The readouts next (ADR 0190), made ahead: ◀ ▶, and the view
            // FOLLOW turns to when the playhead leaves this one.
            const std::uint32_t views = ui::view_count(*c);
            const std::uint32_t at = ui_.view();
            const std::uint32_t after = ui::view_of_step(
                *c, (ui_.first_step(c->step) + static_cast<std::uint32_t>(ui::cells_per_page(c->step))) %
                        std::max<std::uint32_t>(1, engine::step_count(*c)));
            for (const std::uint32_t next : {(at + 1) % views, (at + views - 1) % views, after}) {
                if (next != at) {
                    prepare_face_value(g, r, f, theme::green, str(ui::view_bars(*c, next, meter())));
                }
            }
        }
        break;
    }
    case Kind::ruler: {
        if (c == nullptr) {
            break;
        }
        const auto ph = playhead();
        const std::uint32_t count = engine::step_count(*c);
        const engine::ClipTick t = engine::ticks_per_step(c->step);
        g.setFont(theme::font(10.0f));
        for (std::size_t i = 0; i < layout_.cells; ++i) {
            const std::uint32_t step = view_first() + static_cast<std::uint32_t>(i);
            if (step >= count) {
                break;
            }
            const juce::Rectangle<int> cell(layout_.cell_x(i) - layout_.ruler.x, 0, layout_.cell_w, r.getHeight());
            const bool on_beat = (step * t) % engine::ticks_per_beat == 0;
            const bool here = ph && *ph == step;
            if (here) {
                g.setColour(theme::green);
                g.fillRect(cell);
            }
            const juce::String text = on_beat ? str(ui::step_position(c->step, step, meter())).upToLastOccurrenceOf(".", false, false)
                                              : utf8("\xc2\xb7");
            const juce::String shown = (t >= engine::ticks_per_beat) ? str(ui::step_position(c->step, step, meter())) : text;
            text_cache::draw(g, shown, cell.reduced(3, 0), juce::Justification::centredLeft, false,
                             here ? theme::background : (on_beat ? theme::green : theme::lavender));
        }
        break;
    }
    case Kind::label: {
        const auto row_index = ui_.row_offset() + static_cast<std::size_t>(row_index_);
        if (row_index >= rows_.size()) {
            break;
        }
        const auto& row = rows_[row_index];
        if (!row.plus && ui_.row_clear_armed() == row.pitch) {
            // Issue #370 (ADR 0404): CLEAR ROW? armed. Red, the alarm colour,
            // filled like a confirm: a tap on it clears the row.
            g.setColour(theme::alarm);
            g.fillRect(r);
            g.setFont(theme::font(layout_.label_w >= 80 ? 15.0f : 13.0f));
            text_cache::draw_fitted(g, "CLEAR ROW?", r.reduced(4, 2), juce::Justification::centredLeft, 2, 0.8f,
                                    theme::background);
            break;
        }
        const bool sounding = !row.plus && row_sounding(row.pitch);
        const bool armed = row.plus && ui_.plus_row_armed();
        const bool lane_row = lane_has_row_ && height_ == ui::BottomHeight::grown && ui_.lane() && lane_pitch_ == row.pitch && !row.plus;
        if (sounding || (armed && blink)) {
            g.setColour(tc);
            g.fillRect(r);
        }
        if (row.plus || row.heard) {
            g.setColour(tc);
            dashed_rect(g, r, 4, 3);
        } else {
            theme::draw_frame(g, r, tc);
        }
        const juce::Colour ink = sounding || (armed && blink) ? theme::background : tc;
        if (row.plus) {
            g.setFont(theme::font(armed ? 10.0f : 13.0f));
            text_cache::draw_fitted(g, armed ? "PLAY A KEY" : "+ ROW", r.reduced(4, 2), juce::Justification::centredLeft, 2, 0.8f, ink);
        } else {
            g.setFont(theme::font(layout_.label_w >= 80 ? 18.0f : 14.0f));
            text_cache::draw(g, str(ui::note_name(row.pitch)), r.reduced(6, 0), juce::Justification::centredLeft, false, ink);
        }
        if (lane_row) {
            g.setColour(theme::lavender);
            g.fillRect(r.getRight() - 4, r.getY() + 4, 2, r.getHeight() - 8); // the lane shows this row
        }
        break;
    }
    case Kind::cell: {
        const auto row = static_cast<std::size_t>(row_index_);
        const auto i = static_cast<std::size_t>(index);
        if (row >= cells_.size() || i >= cells_[row].size()) {
            break;
        }
        const auto& cl = cells_[row][i];
        const auto box = r.reduced(3); // integer geometry: no anti-aliased edges (frame cost)
        switch (cl.kind) {
        case ui::StepKind::past_end:
            g.setColour(theme::dim(tc));
            for (int x = box.getX(); x < box.getRight(); x += 4) {
                g.fillRect(x, box.getY(), 1, 1);
                g.fillRect(x, box.getBottom() - 1, 1, 1);
            }
            break;
        case ui::StepKind::off:
            g.setColour(theme::dim(tc));
            if (cl.dashed_row) {
                dashed_rect(g, box, 3, 3);
            } else {
                g.drawRect(box, 1);
            }
            break;
        case ui::StepKind::heard: {
            g.setColour(tc);
            dashed_rect(g, box, 4, 3);
            g.drawRect(juce::Rectangle<int>(box.getX() + 4, box.getY() + 4, 8, 8), 1); // □
            break;
        }
        case ui::StepKind::start:
        case ui::StepKind::tie: {
            // A note is one bar from its start through its last tie (ADR 0153):
            // a joined side runs to the cell's edge (left) or across the gap
            // to the next cell (right), with no edge of its own.
            const bool jl = ui::joined_left(cl.run);
            const bool jr = ui::joined_right(cl.run);
            const int left = jl ? r.getX() : box.getX();
            const int right = jr ? r.getRight() + (cl.open_right ? 0 : gap_after(layout_, i)) : box.getRight();
            const juce::Rectangle<int> bar(left, box.getY(), right - left, box.getHeight());
            g.setColour(tc);
            if (cl.sounding) {
                g.fillRect(bar);
                if (!jl || i == 0) { // the name in the run's first cell on the page
                    g.setFont(theme::font(12.0f));
                    const auto row_index = ui_.row_offset() + row;
                    if (row_index < rows_.size()) {
                        text_cache::draw(g, str(ui::note_name(rows_[row_index].pitch)), box.reduced(4, 2),
                                         juce::Justification::topLeft, false, theme::background);
                    }
                }
            } else {
                g.fillRect(bar.getX(), bar.getY(), bar.getWidth(), 1); // one outline round the note
                g.fillRect(bar.getX(), bar.getBottom() - 1, bar.getWidth(), 1);
                if (!jl) {
                    g.fillRect(bar.getX(), bar.getY(), 1, bar.getHeight());
                }
                if (!jr) {
                    g.fillRect(bar.getRight() - 1, bar.getY(), 1, bar.getHeight());
                }
                const float level = cl.accent ? 1.0f : static_cast<float>(cl.velocity) / 127.0f;
                const int h = std::max(1, static_cast<int>(std::lround(static_cast<float>(box.getHeight()) * level)));
                g.fillRect(bar.withTop(bar.getBottom() - h));
                if (cl.kind == ui::StepKind::start) {
                    g.setColour(theme::lavender);
                    g.fillRect(box.getX(), box.getY(), 3, box.getHeight()); // where the note begins
                }
                if (cl.accent && cl.kind == ui::StepKind::start) {
                    g.setColour(theme::background);
                    arrow(g, {static_cast<float>(box.getX()) + 6.0f, static_cast<float>(box.getY()) + 4.0f, 10.0f, 10.0f}, 0); // ▲
                }
                if (!cl.on_grid && cl.kind == ui::StepKind::start) {
                    g.setColour(theme::background);
                    g.fillRect(box.getRight() - 9, box.getY() + 4, 5, 2); // the off-grid notch
                    g.fillRect(box.getRight() - 6, box.getY() + 4, 2, 6);
                }
            }
            break;
        }
        }
        // What the note sings (issue #354), on its own ground over the
        // velocity; lit with the note while it sounds.
        if (const auto syllable = cell_syllable(row, i); syllable.text.isNotEmpty()) {
            // Kana, kanji and hangul look small beside Latin letters of their size.
            const auto font = theme::font(syllable.text[0] < 0x2e80 ? 16.0f : 20.0f);
            g.setFont(font);
            const int w = juce::roundToInt(text_cache::width(font, syllable.text)) + 6;
            const auto plate = syllable.area.withWidth(std::min(w, syllable.area.getWidth()));
            if (!cl.sounding) {
                g.setColour(theme::background);
                g.fillRect(plate);
            }
            text_cache::draw_fitted(g, syllable.text, plate.reduced(1, 0), juce::Justification::centred, 1, 0.6f,
                                    cl.sounding ? theme::background : text_.old ? theme::dim(theme::lavender) : theme::lavender);
        }
        if (cl.playhead) {
            g.setColour(theme::green);
            g.drawRect(r, 2);
        }
        break;
    }
    case Kind::text: {
        const bool none = c == nullptr;
        const auto ink = none ? theme::dim(theme::green) : theme::green;
        if (text_open_) {
            g.setColour(ink);
            g.fillRect(r);
        } else {
            theme::draw_frame(g, r, ink);
        }
        auto a = r.reduced(6, 3);
        auto top = a.removeFromTop(13);
        g.setFont(theme::font(10.0f));
        const auto ground = [&](juce::Colour colour) { return text_open_ ? theme::background : colour; };
        text_cache::draw(g, "Text", top.removeFromLeft(30), juce::Justification::centredLeft, false, ground(theme::lavender));
        if (!none) {
            const auto whole = str(text_.line.line.text);
            const bool fits = layout_.text_line.empty() && // at 400 it stands over the tile
                              text_cache::width(theme::font(10.0f), whole) <= static_cast<float>(top.getWidth());
            text_cache::draw_fitted(g, fits ? whole : str(text_.line.brief), top, juce::Justification::centredRight, 1, 0.75f,
                                    ground(line_ink(text_.line.line)));
        }
        g.setFont(theme::font(17.0f));
        const auto words = none ? juce::String("NO CLIP") : text_.words.empty() ? juce::String("TAP AND TYPE") : str(text_.words);
        text_cache::draw(g, words, a, juce::Justification::centredLeft, true,
                         ground(text_.own && !none ? theme::lavender : theme::dim(theme::lavender)));
        break;
    }
    case Kind::text_line:
        if (c != nullptr) {
            g.setFont(theme::font(14.0f));
            text_cache::draw_fitted(g, str(text_.line.line.text), r.reduced(2, 0), juce::Justification::bottomLeft, 3, 0.8f,
                                    line_ink(text_.line.line));
        }
        break;
    case Kind::lane_label: {
        theme::draw_frame(g, r, theme::dim(tc));
        auto a = r.reduced(6, 4);
        g.setFont(theme::font(10.0f));
        text_cache::draw(g, r.getWidth() >= 80 ? "VELOCITY" : "VEL", a.removeFromTop(12), juce::Justification::topLeft, true, theme::lavender);
        g.setFont(theme::font(14.0f));
        text_cache::draw(g, lane_has_row_ ? str(ui::note_name(lane_pitch_)) : juce::String("-"), a,
                         juce::Justification::topLeft, true, tc);
        break;
    }
    case Kind::lane_cell: {
        const auto i = static_cast<std::size_t>(index);
        const int vel = i < lane_.size() ? lane_[i] : 0;
        const auto box = r.reduced(3, 1);
        g.setColour(vel > 0 ? tc : theme::dim(tc));
        g.drawRect(box, 1);
        if (vel > 0) {
            const int h = std::max(2, box.getHeight() * vel / 127);
            g.setColour(theme::dim(tc));
            g.fillRect(box.withTop(box.getBottom() - h));
            g.setColour(tc);
            g.fillRect(box.getX(), box.getBottom() - h, box.getWidth(), 2);
        }
        const auto ph = playhead();
        if (ph && *ph == view_first() + static_cast<std::uint32_t>(i)) {
            g.setColour(theme::green);
            g.drawRect(r, 2);
        }
        break;
    }
    case Kind::hint: {
        g.setFont(theme::font(14.0f));
        juce::String text;
        if (c == nullptr) {
            text = "NO CLIP ON " + (track_label ? track_label(s.selected) : juce::String("THIS TRACK")) +
                   utf8(": PLAY, THEN + ADD LAST \xc2\xb7 OR REC A PASS \xc2\xb7 OR NEW");
        } else {
            text = utf8("PLAY, THEN + ADD LAST KEEPS IT \xc2\xb7 TAP + ROW AND A KEY FOR A ROW \xc2\xb7 TAP A STEP");
        }
        text_cache::draw_fitted(g, text, r.reduced(8, 4), juce::Justification::topLeft, 2, 0.8f, theme::lavender);
        break;
    }
    case Kind::rec: {
        const bool armed = track.rec_armed && !track.rec_stopping;
        const bool recording = track.recording;
        if (armed && blink) {
            g.setColour(theme::dim(tc));
            g.fillRect(r.withTrimmedTop(r.getHeight() * 6 / 10)); // 40% fill, blinking
        }
        if (recording) {
            g.setColour(tc);
            g.drawRect(r, 1);
            g.drawRect(r.reduced(4), 1); // the double frame (0052)
        } else {
            theme::draw_frame(g, r, tc);
        }
        auto a = r.reduced(recording ? 8 : 6, recording ? 6 : 4);
        g.setFont(theme::font(10.0f));
        text_cache::draw_fitted(g, "Clip Record", a.removeFromTop(12), juce::Justification::topLeft, 1, 0.6f, theme::lavender);
        const bool folded = height_ == ui::BottomHeight::folded;
        const float big = folded || r.getWidth() < 100 ? 15.0f : (r.getHeight() > 120 ? 24.0f : 20.0f);
        auto line = a.removeFromTop(static_cast<int>(big) + 6);
        g.setColour(tc);
        g.fillEllipse(juce::Rectangle<float>(static_cast<float>(line.getX()), static_cast<float>(line.getCentreY()) - big * 0.3f, big * 0.6f, big * 0.6f));
        g.setFont(theme::font(big));
        text_cache::draw(g, "REC", line.withTrimmedLeft(static_cast<int>(big * 0.8f)), juce::Justification::centredLeft, false, tc);
        if (!folded) {
            g.setFont(theme::font(11.0f));
            text_cache::draw_fitted(g,
                                    str(ui::rec_state_text(track.rec_armed, track.recording, track.rec_stopping,
                                                           track.rec_beats_left, ui_.rec_mode())),
                                    a.removeFromTop(28), juce::Justification::topLeft, 2, 0.8f, theme::lavender);
            if (track.rec_armed) {
                // Beat squares counting down (the armed look, 0021).
                for (std::uint32_t b = 0; b < 4; ++b) {
                    const juce::Rectangle<int> sq(a.getX() + static_cast<int>(b) * 14, a.getY() + 2, 10, 10);
                    g.setColour(tc);
                    if (b < track.rec_beats_left) {
                        g.fillRect(sq);
                    } else {
                        g.drawRect(sq, 1);
                    }
                }
            }
        }
        break;
    }
    case Kind::add_last: {
        const auto n = heard().size();
        const bool dim = track.recording;
        const juce::Colour ink = dim ? theme::dim(tc) : tc;
        g.setColour(ink);
        dashed_rect(g, r, 5, 3);
        auto a = r.reduced(6, 4);
        g.setFont(theme::font(10.0f));
        const bool flash = now_ms_ < added_until_ms_;
        // With no clip on the track: the new clip's length (issue #372).
        const juce::String label =
            flash ? added_text_
                  : str(ui::add_last_line(v.on_track.current() != engine::no_clip, model_.add_last_bars(), n));
        text_cache::draw_fitted(g, label, a.removeFromTop(height_ == ui::BottomHeight::folded ? 12 : 24),
                                juce::Justification::topLeft, 2, 0.8f, theme::lavender);
        g.setFont(theme::font(height_ == ui::BottomHeight::folded ? 15.0f : (r.getWidth() >= 100 ? 18.0f : 14.0f)));
        text_cache::draw_fitted(g, "+ ADD LAST", a, juce::Justification::centredLeft, 2, 0.8f, ink);
        break;
    }
    case Kind::add_last_len: {
        // Issue #372 (ADR 0404): + ADD LAST's length for a new clip, over REC
        // and + ADD LAST. The length now filled in the track's colour, the
        // others outlined; a tap picks.
        const auto now = model_.add_last_bars();
        const ui::Rect area{0, 0, r.getWidth(), r.getHeight()};
        const bool folded = height_ == ui::BottomHeight::folded;
        for (std::size_t i = 0; i < engine::add_last_lengths.size(); ++i) {
            const auto bars = engine::add_last_lengths[i];
            const auto cell = to_juce(ui::add_last_length_cell(area, i)) + r.getPosition();
            const bool on = bars == now;
            g.setColour(tc);
            if (on) {
                g.fillRect(cell);
            } else {
                g.drawRect(cell, 2);
            }
            const juce::Colour ink = on ? theme::background : tc;
            auto a = cell.reduced(4, 4);
            if (!folded) {
                g.setFont(theme::font(11.0f));
                text_cache::draw_fitted(g, bars == 1 ? "BAR" : "BARS", a.removeFromBottom(14),
                                        juce::Justification::centred, 1, 0.8f, ink);
            }
            g.setFont(theme::font(folded ? 20.0f : 30.0f));
            text_cache::draw_fitted(g, juce::String(static_cast<int>(bars)), a, juce::Justification::centred, 1, 0.8f, ink);
        }
        break;
    }
    case Kind::undo_line: {
        g.setFont(theme::font(11.0f));
        text_cache::draw(g, str(ui_.undo_line(v.clip, v.undo)), r, juce::Justification::centredLeft, true, theme::lavender);
        break;
    }
    case Kind::overview: {
        g.setColour(theme::dim(tc));
        g.drawRect(r, 1);
        if (overview_.empty()) {
            g.setFont(theme::font(12.0f));
            text_cache::draw(g, c == nullptr ? juce::String("NO CLIP") : juce::String("EMPTY CLIP: TAP TO UNFOLD"),
                             r.reduced(8, 0), juce::Justification::centredLeft, true, theme::lavender);
            break;
        }
        const auto ph = playhead();
        const auto inner = r.reduced(3).toFloat();
        const float n = static_cast<float>(overview_.size());
        const float w = inner.getWidth() / n;
        // The bar lines every 3 or 4 beats: the set's meter (ADR 0323).
        const auto bar_end = [&](std::size_t i) {
            return c != nullptr ? ui::step_ends_bar(c->step, static_cast<std::uint32_t>(i), meter()) : i % 16 == 15;
        };
        for (std::size_t i = 0; i < overview_.size(); ++i) {
            const float x = inner.getX() + w * static_cast<float>(i);
            const float bw = std::max(1.0f, w - (bar_end(i) ? 3.0f : 1.0f));
            const std::uint8_t vel = overview_[i];
            if (vel > 0) {
                const float h = vel == 1 ? 3.0f : inner.getHeight() * static_cast<float>(vel) / 127.0f;
                g.setColour(vel == 1 ? theme::dim(tc) : tc);
                g.fillRect(juce::Rectangle<float>(x, inner.getBottom() - h, bw, h));
                if (i + 1 < overview_.size() && overview_[i + 1] == 1) {
                    // A tie run is one stub, across the gap (ADR 0153).
                    g.setColour(theme::dim(tc));
                    g.fillRect(juce::Rectangle<float>(x + bw, inner.getBottom() - 3.0f, w - bw, 3.0f));
                }
            } else {
                g.setColour(theme::dim(tc));
                g.fillRect(juce::Rectangle<float>(x, inner.getBottom() - 2.0f, bw, 2.0f));
            }
            if (ph && *ph == i) {
                g.setColour(theme::green);
                g.drawRect(juce::Rectangle<float>(x - 1.0f, inner.getY() - 1.0f, bw + 2.0f, inner.getHeight() + 2.0f), 2.0f);
            }
        }
        break;
    }
    case Kind::grid:
    case Kind::lane: break; // parts of their own, not elements
    }
}

void ClipBarComponent::paintOverChildren(juce::Graphics& g)
{
    // ADR 0365: a velocity drag's VEL tag, over the neighbouring cells, in
    // the track's colour inverted (a background edge parts it from cells
    // of the same colour).
    if (!tag_rect_.isEmpty() && g.clipRegionIntersects(tag_rect_)) {
        g.setColour(theme::background);
        g.fillRect(tag_rect_);
        g.setColour(colour_);
        g.fillRect(tag_rect_.reduced(2));
        g.setFont(theme::font(ui::clip_bar::tag_text_px));
        text_cache::draw(g, tag_text_, tag_rect_.reduced(4, 0), juce::Justification::centred, false, theme::background);
    }
    if (!learning()) {
        return;
    }
    for (auto& p : parts_) {
        if (!p->isVisible()) {
            continue;
        }
        if (const auto a = action_of(*p)) {
            const auto name = ui::clip_bar_action_name(*a);
            learn_box(g, p->getBounds(), learn_tag(name), learn_->marked() == name);
        }
    }
}

// ---------------------------------------------------------------------------
// Gestures

std::optional<ClipBarAction> ClipBarComponent::action_of(const ClipPart& p) const
{
    switch (p.kind()) {
    case Kind::name: return ClipBarAction::launch;
    case Kind::share: return ClipBarAction::share;
    case Kind::launch_q: return ClipBarAction::launch_q;
    case Kind::hum: return ClipBarAction::hum;
    case Kind::new_clip: return ClipBarAction::new_clip;
    case Kind::keep: return ClipBarAction::keep;
    case Kind::recent: return ClipBarAction::recent;
    case Kind::header: return ui::header_action(static_cast<ClipHeaderTile>(p.index()));
    case Kind::rec: return ClipBarAction::rec;
    case Kind::add_last: return ClipBarAction::add_last;
    case Kind::mode: return ClipBarAction::mode;
    case Kind::input_q: return ClipBarAction::input_q;
    case Kind::undo: return ClipBarAction::undo;
    case Kind::redo: return ClipBarAction::redo;
    case Kind::lane_toggle: return ClipBarAction::lane;
    case Kind::height: return ClipBarAction::height;
    case Kind::text: return ClipBarAction::text;
    default: return std::nullopt;
    }
}

juce::String ClipBarComponent::learn_tag(std::string_view action) const
{
    if (mapping_ != nullptr) {
        if (const auto tag = ui::learned_tag(*mapping_, action)) {
            return str(*tag);
        }
    }
    return {};
}

void ClipBarComponent::apply_learn_mode()
{
    const bool learn = learning();
    if (learn && ui_.add_last_picker_open()) {
        ui_.close_add_last_picker(); // LEARN maps + ADD LAST itself (issue #372)
        sync_add_last_picker();
    }
    for (auto& p : parts_) {
        const bool passive = p->kind() == Kind::info || p->kind() == Kind::ruler || p->kind() == Kind::lane_label ||
                             p->kind() == Kind::hint || p->kind() == Kind::undo_line || p->kind() == Kind::text_line;
        p->setInterceptsMouseClicks(!learn && !passive, false);
    }
}

void ClipBarComponent::mouseDown(const juce::MouseEvent& e)
{
    if (!learning()) {
        return;
    }
    for (auto& p : parts_) {
        if (p->isVisible() && p->getBounds().contains(e.getPosition())) {
            if (const auto a = action_of(*p)) {
                learn_->select(ui::clip_bar_action_name(*a));
                learn_key_.clear();
                repaint();
            }
            return;
        }
    }
}

void ClipBarComponent::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel)
{
    if (layout_.grid.empty() || !to_juce(layout_.grid).contains(e.getEventRelativeTo(this).getPosition())) {
        return;
    }
    ui_.scroll_rows(wheel.deltaY < 0 ? 1 : -1, rows_.size(), layout_.rows);
    refresh(now_ms_);
}

std::optional<ClipBarComponent::Element> ClipBarComponent::element_at(const ClipPart& part, juce::Point<int> at) const
{
    const auto p = at + part.getPosition(); // in the bar
    if (part.kind() == Kind::grid) {
        if (const auto hit = layout_.cell_at(p.x, p.y)) {
            return Element{Kind::cell, static_cast<int>(hit->second), static_cast<int>(hit->first)};
        }
        for (std::size_t r = 0; r < layout_.rows; ++r) {
            if (to_juce(layout_.label(r)).contains(p)) {
                return Element{Kind::label, 0, static_cast<int>(r)};
            }
        }
    } else if (part.kind() == Kind::lane) {
        for (std::size_t i = 0; i < layout_.cells; ++i) {
            if (to_juce(layout_.lane_cell(i)).contains(p)) {
                return Element{Kind::lane_cell, static_cast<int>(i), 0};
            }
        }
    }
    return std::nullopt;
}

juce::Rectangle<int> ClipBarComponent::element_rect(Kind kind, int index, int row) const
{
    const auto r = static_cast<std::size_t>(row);
    const auto i = static_cast<std::size_t>(index);
    switch (kind) {
    case Kind::label: return to_juce(layout_.label(r)) - grid_->getPosition();
    case Kind::cell: return to_juce(layout_.cell(r, i)) - grid_->getPosition();
    case Kind::hint: return hint_rect_.isEmpty() ? grid_->getLocalBounds() : hint_rect_;
    case Kind::lane_label:
        return juce::Rectangle<int>(layout_.label_x, layout_.lane.y, layout_.label_w, layout_.lane.h) - lane_part_->getPosition();
    case Kind::lane_cell: return to_juce(layout_.lane_cell(i)) - lane_part_->getPosition();
    default: return {};
    }
}

void ClipBarComponent::part_down(const ClipPart& p, const juce::MouseEvent& e)
{
    pressed_.reset();
    if (p.kind() == Kind::grid || p.kind() == Kind::lane) {
        pressed_ = element_at(p, e.getPosition());
        if (pressed_) {
            element_down(*pressed_);
        }
    } else if (p.kind() == Kind::add_last) {
        ui_.add_last_down(now_ms_); // held: the length picker (issue #372; tick times it)
    }
}

void ClipBarComponent::part_drag(const ClipPart& p, const juce::MouseEvent& e)
{
    if ((p.kind() == Kind::grid || p.kind() == Kind::lane) && pressed_) {
        element_drag(*pressed_, e);
    } else if (p.kind() == Kind::add_last) {
        ui_.add_last_moved(); // moved: no hold
    }
}

void ClipBarComponent::part_up(const ClipPart& p, const juce::MouseEvent& e, ui::PressGesture::Release release)
{
    if (p.kind() == Kind::grid || p.kind() == Kind::lane) {
        if (pressed_) {
            element_up(*pressed_, e, release);
        }
        pressed_.reset();
        return;
    }
    const bool tap = release == ui::PressGesture::Release::tap;
    if (p.kind() == Kind::add_last) {
        // Issue #372: the press that opened the length picker does nothing
        // more; a plain tap adds, as before.
        if (ui_.add_last_up(tap) == ui::ClipBarUi::AddLastTap::add) {
            act(ClipBarAction::add_last);
        }
        return;
    }
    if (p.kind() == Kind::add_last_len) {
        const auto at = e.getPosition();
        const ui::Rect area{0, 0, p.getWidth(), p.getHeight()};
        if (const auto bars = ui_.add_last_pick(tap, ui::add_last_length_at(area, at.x, at.y))) {
            model_.set_add_last_bars(*bars); // the set's, saved with it
            sync_add_last_picker();
            refresh(now_ms_);
        }
        return;
    }
    if (!tap) {
        return;
    }
    if (p.kind() == Kind::overview) {
        if (on_unfold) {
            on_unfold();
        }
        return;
    }
    if (const auto a = action_of(p)) {
        act(*a);
    }
}

void ClipBarComponent::element_down(const Element& el)
{
    if (el.kind == Kind::label) {
        // Issue #370 (ADR 0404): a row's label held arms CLEAR ROW? (tick
        // times it); + ROW has no hold.
        const auto r = ui_.row_offset() + static_cast<std::size_t>(el.row);
        if (r < rows_.size()) {
            const auto before = ui_.row_clear_armed();
            ui_.label_down(rows_[r].pitch, rows_[r].plus, now_ms_);
            if (ui_.row_clear_armed() != before) {
                refresh(now_ms_);
            }
        }
        return;
    }
    if (el.kind != Kind::cell && el.kind != Kind::lane_cell) {
        return;
    }
    drag_.end();
    drag_el_ = el;
    update_tag();
    drag_column_ = el.index;
    length_drag_ = false;
    edge_hold_.reset();
    const auto* c = contents();
    if (c == nullptr) {
        return;
    }
    const std::uint32_t step = view_first() + static_cast<std::uint32_t>(el.index);
    drag_.grab_step = step;
    std::uint8_t pitch = lane_pitch_;
    if (el.kind == Kind::cell) {
        const auto r = ui_.row_offset() + static_cast<std::size_t>(el.row);
        if (r >= rows_.size() || rows_[r].plus) {
            return;
        }
        pitch = rows_[r].pitch;
    } else if (!lane_has_row_) {
        return;
    }
    drag_.pitch = pitch;
    if (const auto start = ui::note_start_step(*c, pitch, step)) {
        drag_.start_step = *start;
        drag_.first_velocity = std::max<std::uint8_t>(1, ui::step_velocity(*c, pitch, *start));
        // The note's length in steps now (from its start's step line).
        const auto cells = engine::row_steps(*c, pitch);
        std::uint32_t len = 1;
        while (*start + len < cells.size() && cells[*start + len].kind == engine::StepCellKind::tie) {
            ++len;
        }
        drag_.first_length = len; // a drag right of where it was grabbed adds steps to it
    } else {
        drag_.start_step = step;
        drag_.first_velocity = 0; // no note: a drag does nothing
    }
    if (el.kind == Kind::lane_cell) {
        drag_.axis = ui::CellDrag::Axis::velocity;
    }
}

void ClipBarComponent::element_drag(const Element& el, const juce::MouseEvent& e)
{
    if (el.kind == Kind::label) {
        ui_.label_moved(); // moved: no hold
        return;
    }
    if ((el.kind != Kind::cell && el.kind != Kind::lane_cell) || drag_.first_velocity == 0 || view().locked) {
        return;
    }
    const float dx = static_cast<float>(e.getDistanceFromDragStartX());
    const float dy = static_cast<float>(e.getDistanceFromDragStartY());
    const auto axis = drag_.decide(dx, dy);
    if (axis == ui::CellDrag::Axis::length) {
        const auto at = e.getEventRelativeTo(this).getPosition();
        int column = drag_column_;
        for (std::size_t i = 0; i < layout_.cells; ++i) {
            if (at.x >= layout_.cell_x(i)) {
                column = static_cast<int>(i);
            }
        }
        length_drag_ = el.kind == Kind::cell;
        length_column_ = column;
        drag_length(true, now_ms_);
    } else if (axis == ui::CellDrag::Axis::velocity) {
        drag_velocity(dy);
    }
}

void ClipBarComponent::drag_velocity(float dy)
{
    const std::uint8_t vel = drag_.move_velocity(dy);
    drag_.sent = edit(engine::ClipEdit::velocity_of(drag_.pitch, drag_.start_step, vel), drag_.sent) || drag_.sent;
    ui_.touch_row(drag_.pitch);
    update_tag();
}

std::optional<ui::VelocityTag> ClipBarComponent::velocity_tag() const
{
    const auto vel = drag_.tag_velocity();
    if (!vel || !drag_el_ || height_ == ui::BottomHeight::folded) {
        return std::nullopt;
    }
    const auto i = static_cast<std::size_t>(drag_el_->index);
    if (drag_el_->kind == Kind::cell) {
        return ui::velocity_tag(layout_, layout_.cell(static_cast<std::size_t>(drag_el_->row), i), *vel);
    }
    if (drag_el_->kind == Kind::lane_cell && !layout_.lane.empty()) {
        return ui::velocity_tag(layout_, layout_.lane_cell(i), *vel);
    }
    return std::nullopt;
}

void ClipBarComponent::update_tag()
{
    const auto t = velocity_tag();
    const auto rect = t ? to_juce(t->box) : juce::Rectangle<int>();
    const auto text = t ? juce::String(t->text) : juce::String();
    if (rect == tag_rect_ && text == tag_text_) {
        return;
    }
    // The bar repaints the old and the new tag's area: the parts under it,
    // then the tag over them (paintOverChildren).
    if (!tag_rect_.isEmpty()) {
        repaint(tag_rect_);
    }
    tag_rect_ = rect;
    tag_text_ = text;
    if (!tag_rect_.isEmpty()) {
        repaint(tag_rect_);
    }
}

std::uint32_t ClipBarComponent::view_first() const noexcept
{
    const auto* c = contents();
    return ui_.first_step(c != nullptr ? c->step : engine::StepLength::sixteenth);
}

void ClipBarComponent::drag_length(bool moved, double now_ms)
{
    const auto* c = contents();
    if (!length_drag_ || c == nullptr || drag_.first_velocity == 0 || view().locked) {
        return;
    }
    const std::uint32_t steps = engine::step_count(*c);
    const auto send = [&] {
        const std::uint32_t at = view_first() + static_cast<std::uint32_t>(length_column_);
        const std::uint32_t len = drag_.length_at(at, steps);
        // Only an edit that changed the clip starts the gesture (an unchanged
        // one is no step to fold into).
        drag_.sent = edit(engine::ClipEdit::length(drag_.pitch, drag_.start_step, len), drag_.sent) || drag_.sent;
    };
    if (moved) {
        send();
    }
    // ADR 0190: held at the grid's edge, the view moves on by half a page:
    // right while a view follows, left while the note starts before the view.
    const std::uint32_t views = ui::view_count(*c);
    const auto last = static_cast<int>(layout_.cells) - 1;
    const int edge = length_column_ >= last && ui_.view() + 1 < views          ? 1
                     : length_column_ == 0 && view_first() > drag_.start_step ? -1
                                                                               : 0;
    const int move = edge_hold_.update(edge, now_ms);
    if (move != 0 && ui_.move_view(move, views)) {
        send();
        refresh(now_ms);
    }
}

void ClipBarComponent::element_up(const Element& el, const juce::MouseEvent& e, ui::PressGesture::Release release)
{
    length_drag_ = false;
    edge_hold_.reset();
    // The drag ends: its VEL tag goes (ADR 0365).
    drag_.end();
    drag_el_.reset();
    update_tag();
    // A label's release (issue #370): the press that armed CLEAR ROW? does
    // nothing more; a tap on the armed label clears its row.
    const auto label_tap = el.kind == Kind::label ? ui_.label_up(release == ui::PressGesture::Release::tap)
                                                  : ui::ClipBarUi::LabelTap::none;
    if (release != ui::PressGesture::Release::tap) {
        return;
    }
    switch (el.kind) {
    case Kind::cell: {
        const auto r = ui_.row_offset() + static_cast<std::size_t>(el.row);
        if (r >= rows_.size() || rows_[r].plus || contents() == nullptr) {
            return;
        }
        const std::uint32_t step = view_first() + static_cast<std::uint32_t>(el.index);
        if (step >= engine::step_count(*contents())) {
            return;
        }
        ui_.touch_row(rows_[r].pitch);
        // Shift+tap writes an accent (0056).
        const bool accent = e.mods.isShiftDown();
        edit(engine::ClipEdit::toggle(rows_[r].pitch, step, accent ? std::uint8_t{127} : std::uint8_t{100}, accent));
        return;
    }
    case Kind::label: {
        const auto r = ui_.row_offset() + static_cast<std::size_t>(el.row);
        if (r >= rows_.size() || label_tap == ui::ClipBarUi::LabelTap::none) {
            refresh(now_ms_);
            return;
        }
        if (label_tap == ui::ClipBarUi::LabelTap::clear) {
            // One UNDO step, "CLEAR ROW C3" (ADR 0404). In SCALE and KEYS the
            // row stays shown, empty.
            (void)edit(engine::ClipEdit::row_clear(rows_[r].pitch));
            refresh(now_ms_);
            return;
        }
        if (rows_[r].plus) {
            // + ROW: a key held now, else the next one (0056).
            if (!keys_.empty()) {
                edit(engine::ClipEdit::row_add(keys_.front()));
            } else {
                ui_.arm_plus_row(!ui_.plus_row_armed());
                refresh(now_ms_);
            }
        } else {
            ui_.touch_row(rows_[r].pitch);
            refresh(now_ms_);
        }
        return;
    }
    default: return;
    }
}

juce::String ClipBarComponent::look_of(const ClipPart& p, double now_ms) const
{
    return element_look(p.kind(), p.index(), p.row(), now_ms);
}

void ClipBarComponent::paint_part(juce::Graphics& g, const ClipPart& p) const
{
    if (p.kind() != Kind::grid && p.kind() != Kind::lane) {
        paint_element(g, p.kind(), p.index(), p.row(), p.getLocalBounds());
        return;
    }
    // The grid and the lane: only the elements in the area being painted.
    g.fillAll(theme::background);
    const auto one = [&](Kind kind, int index, int row) {
        const auto r = element_rect(kind, index, row);
        auto area = r;
        if (kind == Kind::cell) {
            area.setWidth(area.getWidth() + gap_after(layout_, static_cast<std::size_t>(index)));
        }
        if (g.clipRegionIntersects(area)) {
            juce::Graphics::ScopedSaveState save(g);
            g.reduceClipRegion(area);
            paint_element(g, kind, index, row, r);
        }
    };
    if (p.kind() == Kind::grid) {
        for (std::size_t r = 0; r < layout_.rows && r < ui::clip_bar::max_rows; ++r) {
            one(Kind::label, 0, static_cast<int>(r));
            for (std::size_t i = 0; i < layout_.cells; ++i) {
                one(Kind::cell, static_cast<int>(i), static_cast<int>(r));
            }
        }
        if (!hint_rect_.isEmpty()) {
            one(Kind::hint, 0, 0);
        }
    } else {
        one(Kind::lane_label, 0, 0);
        for (std::size_t i = 0; i < layout_.cells; ++i) {
            one(Kind::lane_cell, static_cast<int>(i), 0);
        }
    }
}

void ClipBarComponent::perform(ClipBarAction action, bool pressed)
{
    if (pressed) {
        act(action);
    }
}

bool ClipBarComponent::key_pressed(const juce::KeyPress& key)
{
    // Esc disarms CLEAR ROW? (issue #370).
    if (key.getKeyCode() == juce::KeyPress::escapeKey && ui_.row_clear_armed() && !learning()) {
        ui_.disarm_row();
        refresh(now_ms_);
        return true;
    }
    // Esc closes + ADD LAST's length picker (issue #372).
    if (key.getKeyCode() == juce::KeyPress::escapeKey && ui_.add_last_picker_open() && !learning()) {
        ui_.close_add_last_picker();
        sync_add_last_picker();
        return true;
    }
    const auto mods = key.getModifiers();
    if (!shortcut_down(mods) || mods.isAltDown()) { // Cmd on a Mac (issue #269)
        return false;
    }
    const int code = juce::CharacterFunctions::toUpperCase(static_cast<juce::juce_wchar>(key.getKeyCode()));
    if (code == 'Z' && !mods.isShiftDown()) {
        act(ClipBarAction::undo);
        return true;
    }
    if (code == 'Y' || (code == 'Z' && mods.isShiftDown())) {
        act(ClipBarAction::redo);
        return true;
    }
    return false;
}

void ClipBarComponent::set_opened()
{
    if (recent_open_) {
        open_recent(false);
    }
    ui_.forget_set();
    text_next_ = false;
    close_text(false); // the old set's words
    (void)typed_.flush(); // a REC pass held them back
    repaint();
}

// ---------------------------------------------------------------------------
// TEXT (issue #354)

void ClipBarComponent::visibilityChanged()
{
    if (!isVisible()) {
        text_next_ = false;
        close_text();
    }
}

void ClipBarComponent::open_text()
{
    if (!text_.on || contents() == nullptr || text_open_ || !isVisible()) {
        return;
    }
    if (layout_.text_field.empty()) { // 64: the notes first
        text_next_ = true;
        if (on_unfold) {
            on_unfold();
        }
        return;
    }
    publish_text(); // a REC pass held it back, or it would be another clip's
    const auto& text = contents()->text;
    visit_ = {model_.state().selected, view().clip, 0, text};
    auto& field = text_strip_.field();
    const auto own = ui::clip_words(model_.shape().zone, {}); // what is sung without any
    field.set_hint(own.text.empty() ? juce::String("TYPE THE WORDS TO SING") : str(own.text));
    field.show(str(text));
    field.moveCaretToEnd();
    text_open_ = true;
    text_strip_.setVisible(true);
    text_strip_.toFront(false);
    if (field.isShowing()) {
        field.grabKeyboardFocus();
    }
    refresh(now_ms_);
}

void ClipBarComponent::close_text(bool keep)
{
    if (!text_open_) {
        return;
    }
    if (keep) {
        typed_text();
        publish_text();
    } else {
        (void)typed_.flush();
    }
    text_open_ = false;
    if (text_strip_.field().hasKeyboardFocus(true) && return_focus) {
        return_focus();
    }
    text_strip_.setVisible(false);
    refresh(now_ms_);
}

void ClipBarComponent::typed_text()
{
    if (!text_open_) {
        return;
    }
    std::string text = text_strip_.field().getText().toStdString();
    if (text != (typed_.pending() ? typed_.value()->text : visit_.text)) {
        typed_.set({visit_.track, visit_.clip, std::move(text)}, ui_clock::now_ms());
    }
}

void ClipBarComponent::publish_text()
{
    if (auto t = typed_.flush()) {
        publish_text(std::move(*t));
    }
}

void ClipBarComponent::publish_text(TypedText typed)
{
    const auto now = model_.clip(typed.clip);
    if (!now) {
        return;
    }
    const bool of_visit = typed.clip == visit_.clip && typed.track == visit_.track;
    const bool continues = of_visit && visit_.version != 0 && now->version() == visit_.version;
    const bool shown = typed.clip == view().clip && typed.track == model_.state().selected;
    const auto r = model_.set_clip_text(typed.track, typed.clip, typed.text, continues);
    if (r.status == engine::ClipEditStatus::recording || r.status == engine::ClipEditStatus::busy) {
        typed_.set(std::move(typed), ui_clock::now_ms()); // after the pass
        return;
    }
    if (of_visit) {
        visit_.clip = r.clip;
        if (const auto after = model_.clip(r.clip)) {
            visit_.text = after->contents().text;
        }
    }
    if (!r) {
        return; // as it was
    }
    if (of_visit) {
        visit_.version = r.version;
    }
    if (shown) {
        report(r, "TEXT", continues);
    } else if (!continues && !r.copied) {
        ui_.pushed(r.clip, "TEXT");
    }
}

void ClipBarComponent::tick_text()
{
    auto& field = text_strip_.field();
    if (text_open_ && (model_.state().selected != visit_.track || view().clip != visit_.clip || learning())) {
        close_text(); // another track or clip: the words go to theirs
    }
    typed_.hold(text_open_ && field.composing());
    if (auto t = typed_.take(ui_clock::now_ms())) {
        publish_text(std::move(*t));
    }
    // UNDO, REDO or a REC pass changed it under the field.
    if (const auto* c = contents(); text_open_ && c != nullptr && !typed_.pending() && !field.composing() && c->text != visit_.text) {
        visit_.text = c->text;
        field.show(str(c->text));
    }
    if (text_next_ && !layout_.text_field.empty()) {
        text_next_ = false;
        open_text();
    }
}

bool ClipBarComponent::update_text()
{
    const auto& v = view();
    const auto* c = contents();
    const auto& shape = model_.shape();
    const std::size_t track = model_.state().selected;
    const bool here = shape.has_zone && shape.track == track;
    TextView next;
    const auto words = here ? ui::clip_words(shape.zone, c != nullptr ? std::string_view(c->text) : std::string_view())
                            : ui::ClipWords{};
    next.on = words.sound != nullptr;
    if (next.on && c != nullptr) {
        const bool waits = typed_.pending() && typed_.value()->clip == v.clip;
        const auto sung = waits ? ui::clip_words(shape.zone, typed_.value()->text) : words;
        const auto& settings = words.sound->settings();
        next.own = sung.own;
        next.words = sung.text;
        const auto* render = waits ? nullptr : words.sound->render_of(sung.text);
        const bool sings = engine::speech_text_id(sung.text) != 0;
        ui::SpeechLineInput in;
        in.settings = &settings;
        in.text = sung.text;
        std::string error;
        if (sings && render == nullptr) {
            const auto request = engine::speech_request(settings, sung.text);
            in.wait = work_ != nullptr ? work_->wait_of(request) : ui::SpeechWait::cannot;
            in.behind = work_ != nullptr ? work_->behind() : 0;
            if (in.wait == ui::SpeechWait::failed) {
                error = work_->error_of(request);
            }
        }
        in.error = error;
        in.syllables = render != nullptr ? render->speech->syllables().size() : 0;
        in.japanese_dictionary = japanese_dictionary_installed(); // issue #397: CLASSIC reads kanji
        const std::pair of(v.clip, v.shown->version());
        if (of != places_of_) {
            places_of_ = of;
            places_ = ui::sung_places(c->notes);
        }
        next.line = ui::clip_text_line(in, places_, v.locked && waits);
        const bool same = text_clip_ == v.clip && text_track_ == track;
        if (settings.words == engine::SpeechWords::syllables) {
            next.speech = render != nullptr ? render->speech : sings && (same || v.clip == visit_.clip) ? text_.speech : nullptr;
            next.old = render == nullptr;
        }
        if (next.speech != text_.speech || settings.language != labels_language_) {
            labels_.clear();
            labels_language_ = settings.language;
            if (next.speech != nullptr) {
                for (const auto& label : ui::syllable_labels(next.speech->syllables(), settings.language)) {
                    labels_.push_back(str(label));
                }
            }
        }
        text_clip_ = v.clip;
        text_track_ = track;
        text_strip_.show(next.line.line);
    } else {
        labels_.clear();
    }
    if (next == text_) {
        return false;
    }
    text_ = std::move(next);
    return true;
}

ClipBarComponent::CellSyllable ClipBarComponent::cell_syllable(std::size_t row, std::size_t cell) const
{
    if (labels_.empty() || row >= cells_.size() || row >= cell_syllables_.size() || cell >= cells_[row].size()) {
        return {};
    }
    const auto& looks = cells_[row];
    // The note's first and last cell in view.
    std::size_t first = cell;
    while (first > 0 && ui::joined_left(looks[first].run)) {
        --first;
    }
    std::size_t last = cell;
    while (last + 1 < looks.size() && ui::joined_right(looks[last].run)) {
        ++last;
    }
    const int i = first < cell_syllables_[row].size() ? cell_syllables_[row][first] : -1;
    if (i < 0 || static_cast<std::size_t>(i) >= labels_.size()) {
        return {};
    }
    const auto from = to_juce(layout_.cell(row, first));
    const auto to = to_juce(layout_.cell(row, last));
    const int h = ui::clip_bar::text_syllable_h;
    const int x = from.getX() + 6; // after the mark where it begins
    return {labels_[static_cast<std::size_t>(i)],
            juce::Rectangle<int>(x, from.getBottom() - 5 - h, to.getRight() - 4 - x, h) - grid_->getPosition()};
}

void ClipBarComponent::open_recent(bool open)
{
    if (open == recent_open_) {
        return;
    }
    recent_open_ = open;
    if (open) {
        library_revision_ = ~0ull;
        poll_library();
        recent_.set_status({}, false);
    }
    if (on_recent_changed) {
        on_recent_changed();
    }
    refresh(now_ms_);
}

void ClipBarComponent::act(ClipBarAction a)
{
    const auto* c = contents();
    const auto& v = view();
    using A = ClipBarAction;
    if (a != A::clear_all) {
        ui_.disarm_clear();
    }
    if (a == A::undo || a == A::redo) {
        publish_text(); // what is typed is the last step
    }
    switch (a) {
    case A::rec: rec_press(); break;
    case A::add_last: add_last_press(); break;
    case A::undo: {
        if (v.clip == engine::no_clip) {
            break;
        }
        const auto clip = v.clip;
        const auto r = model_.undo_clip();
        if (r) {
            ui_.undone(clip);
            if (r.relinked) {
                // The copy step undone (0075): back to the shared clip.
                ui_.forget_copy(clip);
                ui_.continue_with(r.clip);
                const auto original = model_.clip(r.clip);
                message("UNDO: BACK TO " + (original ? str(original->name()) : juce::String("THE ORIGINAL")));
            }
        } else {
            report(r, "UNDO", false);
        }
        break;
    }
    case A::redo: {
        if (v.clip == engine::no_clip) {
            break;
        }
        const auto clip = v.clip;
        const auto r = model_.redo_clip();
        if (r) {
            ui_.redone(clip);
        } else {
            report(r, "REDO", false);
        }
        break;
    }
    case A::launch: {
        if (v.clip == engine::no_clip) {
            break;
        }
        const auto& t = model_.state().tracks[std::min(model_.state().selected, ui::max_tracks - 1)];
        if (t.clip_playing && t.clip == v.clip && !t.launch_pending) {
            (void)model_.stop_clip();
            message("STOPS AT THE QUANTIZE");
        } else {
            (void)model_.launch_clip();
            message(str(v.shown->name()) + " LAUNCHES ON " + (track_label ? track_label(model_.state().selected) : juce::String()));
        }
        break;
    }
    case A::new_clip: {
        const auto id = model_.new_clip();
        if (id != engine::no_clip) {
            message("NEW " + str(model_.clip_bar().shown ? model_.clip_bar().shown->name() : std::string()) +
                    utf8(" \xc2\xb7 1 BAR AT 1/16, LAUNCHED"));
        }
        break;
    }
    case A::keep: keep_clip(); break;
    case A::recent: open_recent(!recent_open_); break;
    case A::share:
        if (c != nullptr) {
            (void)model_.set_clip_linked(!v.usage.linked);
            message(v.usage.linked ? utf8("LINKED: EDITS CHANGE EVERY USE") : utf8("COPY: AN EDIT FROM HERE MAKES A COPY"));
        }
        break;
    case A::launch_q:
        if (c != nullptr) {
            auto next = *c;
            next.quantize = ui::next_quantize(c->quantize);
            edit_contents(std::move(next), "LAUNCH Q " + std::string(ui::quantize_name(ui::next_quantize(c->quantize))));
        }
        break;
    case A::rows: ui_.next_rows_mode(); break;
    case A::rows_up: ui_.scroll_rows(-1, rows_.size(), layout_.rows); break;
    case A::rows_down: ui_.scroll_rows(1, rows_.size(), layout_.rows); break;
    case A::page_prev: ui_.view_by(-1, c != nullptr ? ui::view_count(*c) : 1); break;
    case A::page_next: ui_.view_by(1, c != nullptr ? ui::view_count(*c) : 1); break;
    case A::follow: ui_.toggle_follow(); break;
    case A::step:
        if (c != nullptr) {
            auto next = *c;
            next.step = ui::next_step(c->step);
            edit_contents(std::move(next), "STEP " + std::string(ui::step_name(next.step)));
        }
        break;
    case A::length:
        if (c != nullptr) {
            // Whole bars of the set's meter (ADR 0323); a shorter clip keeps
            // the notes past its end hidden (issue #438).
            auto next = engine::resized(*c, ui::next_length(c->beats, meter()));
            edit_contents(std::move(next), "LENGTH " + std::to_string(ui::clip_bars(next, meter())));
        }
        break;
    case A::double_len: edit(engine::ClipEdit::times_two()); break;
    case A::shift_left: edit(engine::ClipEdit::shift_by(-1)); break;
    case A::shift_right: edit(engine::ClipEdit::shift_by(1)); break;
    case A::trans_down: edit(engine::ClipEdit::transpose_by(-1)); break;
    case A::trans_up: edit(engine::ClipEdit::transpose_by(1)); break;
    case A::clear_all:
        if (c != nullptr && ui_.tap_clear(now_ms_)) {
            edit(engine::ClipEdit::clear());
        }
        break;
    case A::mode: ui_.toggle_rec_mode(); break;
    case A::input_q: ui_.toggle_input_quantize(); break;
    case A::height:
        if (on_height) {
            on_height();
        }
        break;
    case A::hum:
        if (on_hum) {
            on_hum();
        }
        break;
    case A::text:
        if (text_open_) {
            close_text();
        } else {
            open_text();
        }
        break;
    case A::lane: ui_.toggle_lane(); apply_layout(); break;
    case A::recent_prev:
        if (!recent_open_) {
            open_recent(true);
        } else if (recent_.highlight() > 0) {
            recent_.set_highlight(recent_.highlight() - 1);
        }
        break;
    case A::recent_next:
        if (!recent_open_) {
            open_recent(true);
        } else {
            recent_.set_highlight(recent_.highlight() + 1);
        }
        break;
    case A::recent_load:
        if (recent_open_) {
            load_recent(recent_.highlight());
        }
        break;
    }
    refresh(now_ms_);
}

bool ClipBarComponent::edit(const engine::ClipEdit& e, bool continues)
{
    const auto* c = contents();
    if (c == nullptr) {
        return false;
    }
    const auto label = ui::edit_label(e, c->step, meter());
    const auto r = model_.edit_clip(e, continues);
    report(r, label, continues);
    return static_cast<bool>(r);
}

void ClipBarComponent::edit_contents(engine::ClipContents next, const std::string& label)
{
    report(model_.edit_clip_contents(std::move(next)), label, false);
}

void ClipBarComponent::report(const engine::ClipEditResult& r, const std::string& label, bool continues)
{
    switch (r.status) {
    case engine::ClipEditStatus::done: break;
    case engine::ClipEditStatus::recording: message("REC PASS INTO THIS CLIP: EDITS WAIT", true); return;
    case engine::ClipEditStatus::busy: message("BUSY: TRY AGAIN", true); return;
    case engine::ClipEditStatus::nothing: message(label == "UNDO" ? "NOTHING TO UNDO" : "NOTHING TO REDO"); return;
    case engine::ClipEditStatus::no_such_clip:
    case engine::ClipEditStatus::unchanged: return;
    }
    if (r.copied) {
        // 0056, 0075: a copy for this track, no prompt; who keeps the original.
        const auto original = model_.clip(r.original);
        const std::string original_name = original ? original->name() : std::string("THE ORIGINAL");
        std::vector<std::string> kept;
        for (const auto t : r.kept_by) {
            kept.push_back(track_label ? track_label(t).toStdString() : "T" + std::to_string(t + 1));
        }
        for (auto& tag : ui::scene_tags(model_.scenes(), r.kept_in)) { // as SCENES numbers them (#368)
            kept.push_back(std::move(tag));
        }
        ui_.copied(r.clip, label, original_name, kept);
        ui_.continue_with(r.clip); // the drag goes on in the copy, on the same page
        message("COPY: " + str(model_.clip_bar().shown ? model_.clip_bar().shown->name() : std::string()) + " " +
                str(ui_.copy_line(r.clip)));
        return;
    }
    if (!continues) {
        ui_.pushed(r.clip != engine::no_clip ? r.clip : model_.clip_bar().clip, label);
    }
}

void ClipBarComponent::message(const juce::String& text, bool error)
{
    if (post_message) {
        post_message(text, error ? ui::MessageKind::failure : ui::MessageKind::info);
    }
}

void ClipBarComponent::rec_press()
{
    engine::RecordOptions o;
    o.mode = ui_.rec_mode();
    o.quantize = ui_.input_quantize();
    if (!model_.press_rec(o)) {
        message("REC: NOT NOW", true);
    }
}

void ClipBarComponent::sync_add_last_picker()
{
    const bool open = ui_.add_last_picker_open() && !layout_.add_last_len.empty();
    if (add_last_len_ != nullptr && add_last_len_->isVisible() != open) {
        add_last_len_->setVisible(open);
        if (open) {
            add_last_len_->repaint();
        }
    }
}

void ClipBarComponent::add_last_press()
{
    const auto r = model_.add_last();
    if (r.clip == engine::no_clip) {
        message("+ ADD LAST: NOTHING PLAYED IN THE LAST CLIP LENGTH");
        return;
    }
    const juce::String what = "+ ADD LAST (" + juce::String(static_cast<int>(r.added)) + ")";
    if (r.copied_from != engine::no_clip) {
        std::vector<std::string> kept;
        for (const auto t : r.kept_by) {
            kept.push_back(track_label ? track_label(t).toStdString() : "T" + std::to_string(t + 1));
        }
        std::string original = r.previous ? r.previous->name() : std::string("THE ORIGINAL");
        ui_.copied(r.clip, what.toStdString(), original, kept);
        ui_.continue_with(r.clip);
        message("COPY: " + str(ui_.copy_line(r.clip)));
    } else if (!r.created) {
        ui_.pushed(r.clip, what.toStdString());
    }
    added_text_ = r.created ? "NEW CLIP: " + juce::String(static_cast<int>(r.added)) + " NOTES" : utf8("ADDED \xc2\xb7 UNDO TAKES IT BACK");
    added_until_ms_ = now_ms_ + 1500.0;
}

// ---------------------------------------------------------------------------
// KEEP and RECENT CLIPS (0073)

void ClipBarComponent::poll_library()
{
    if (demo_ && demo_->recent) {
        if (library_revision_ != 0) {
            library_revision_ = 0;
            recent_.set_rows(ui::demo_recent_clip_rows(juce::Time::currentTimeMillis()));
        }
        return;
    }
    if (library_ == nullptr || library_->revision() == library_revision_) {
        return;
    }
    library_revision_ = library_->revision();
    library_entries_ = library_->entries();
    std::vector<ui::RecentClipRow> rows;
    rows.reserve(library_entries_.size());
    for (const auto& e : library_entries_) {
        rows.push_back({e.name, engine::bars_holding(e.beats, meter()), e.notes, e.kept_at_unix_ms});
    }
    recent_.set_rows(std::move(rows));
}

void ClipBarComponent::keep_clip()
{
    const auto& v = view();
    if (library_ == nullptr || !v.shown) {
        message(library_ == nullptr ? "KEEP: NO CLIP LIBRARY" : "KEEP: NO CLIP", true);
        return;
    }
    message("KEEPING " + str(v.shown->name()) + "...");
    library_->keep(v.shown->contents(), [safe = juce::Component::SafePointer<ClipBarComponent>(this)](const platform::ClipKeep& k) {
        juce::MessageManager::callAsync([safe, k] {
            if (safe != nullptr) {
                safe->message(str(k.describe()), !k.ok);
            }
        });
    });
}

void ClipBarComponent::load_recent(std::size_t row)
{
    if (library_ == nullptr || row >= library_entries_.size()) {
        if (demo_ && demo_->recent) {
            recent_.set_status("DEMO ROWS: NOTHING TO LOAD", true);
        }
        return;
    }
    const auto entry = library_entries_[row];
    recent_.set_status("LOADING " + str(entry.name) + "...", false);
    const std::uint64_t serial = ++load_serial_;
    library_->load(entry, [safe = juce::Component::SafePointer<ClipBarComponent>(this), serial,
                           name = entry.name](const platform::LoadedClip& l) {
        juce::MessageManager::callAsync([safe, l, serial, name] {
            if (safe == nullptr || safe->load_serial_ != serial) {
                return;
            }
            if (!l.ok) {
                safe->recent_.set_status("LOAD FAILED: " + str(l.error), true);
                return;
            }
            // A new clip (new id), launched on the selected track at its quantize.
            if (safe->model_.add_clip(l.contents) == engine::no_clip) {
                safe->recent_.set_status("LOAD FAILED: " + str(name) + " NOT LAUNCHED", true);
                return;
            }
            safe->message("LOADED " + str(name) + " ON " +
                          (safe->track_label ? safe->track_label(safe->model_.state().selected) : juce::String()) +
                          utf8(" \xc2\xb7 LAUNCHES AT THE QUANTIZE"));
            safe->open_recent(false);
        });
    });
}

// ---------------------------------------------------------------------------
// Demo

void ClipBarComponent::show_demo(const ui::ClipBarDemo& demo)
{
    demo_ = demo;
    library_revision_ = ~0ull;
    poll_library();
    if (demo.undo) {
        // A few gestures to undo, through the bar (the undo line names them).
        (void)model_.update(now_ms_);
        refresh(now_ms_);
        edit(engine::ClipEdit::toggle(67, 6));
        edit(engine::ClipEdit::toggle(63, 9));
        edit(engine::ClipEdit::shift_by(1));
        edit(engine::ClipEdit::toggle(70, 3));
    }
    if (demo.copy) {
        // CLIP_012 2: the copy an edit from this track made of CLIP_012,
        // which the next track keeps (0075); its first undo step goes back.
        (void)model_.update(now_ms_);
        refresh(now_ms_);
        const auto e = engine::ClipEdit::toggle(70, 5);
        edit(e);
        const auto sel = model_.state().selected;
        ui_.copied(view().clip, ui::edit_label(e, engine::StepLength::sixteenth, meter()), "CLIP_012",
                   {track_label ? track_label(sel + 1).toStdString() : std::string("T02")});
    }
    if (demo.recent) {
        open_recent(true);
    }
    if (demo.typing) {
        open_text(); // issue #354
    }
    if (demo.vel_drag) {
        // ADR 0365: a velocity drag held down on a note mid-grid (the second
        // row's first start from the 5th step), or on the lane's.
        (void)model_.update(now_ms_);
        refresh(now_ms_);
        std::optional<Element> el;
        for (std::size_t r = cells_.size() > 1 ? 1 : 0; r < cells_.size() && !el; ++r) {
            for (std::size_t i = 4; i < cells_[r].size() && !el; ++i) {
                if (cells_[r][i].kind == ui::StepKind::start) {
                    el = Element{Kind::cell, static_cast<int>(i), static_cast<int>(r)};
                }
            }
        }
        const auto row = el ? ui_.row_offset() + static_cast<std::size_t>(el->row) : rows_.size();
        if (demo.vel_drag_lane && lane_part_->isVisible() && row < rows_.size()) {
            // The lane shows that note's row; the drag on its lane cell.
            ui_.touch_row(rows_[row].pitch);
            refresh(now_ms_);
            el = Element{Kind::lane_cell, el->index, 0};
        }
        if (el) {
            element_down(*el);
            const float dy = 30.0f; // down: softer
            (void)drag_.decide(0.0f, dy);
            drag_velocity(dy);
        }
    }
    if (demo.add_last_len) {
        // Issue #372 (ADR 0404): + ADD LAST held past the hold time, on a
        // track with no clip: its length picker open.
        ui_.add_last_down(now_ms_);
        ui_.update(now_ms_ + ui::ClipBarUi::add_last_hold_ms);
        (void)ui_.add_last_up(true); // the press that opened it: nothing
        sync_add_last_picker();
    }
    if (demo.clear_row) {
        // Issue #370 (ADR 0404): the second row's label held past the hold
        // time: CLEAR ROW?.
        (void)model_.update(now_ms_);
        refresh(now_ms_);
        const auto row = ui_.row_offset() + (layout_.rows > 1 ? 1 : 0);
        if (row < rows_.size() && !rows_[row].plus) {
            ui_.label_down(rows_[row].pitch, false, now_ms_);
            ui_.update(now_ms_ + ui::ClipBarUi::row_hold_ms);
            (void)ui_.label_up(true); // the press that armed: nothing
        }
    }
    refresh(now_ms_);
}

} // namespace pun::app
