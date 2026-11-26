#include "Chain.h"

#include "TextCache.h"
#include "Theme.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace pun::app {

namespace {

using Kind = ChainPart::Kind;

juce::String str(const std::string& s)
{
    return juce::String::fromUTF8(s.data(), static_cast<int>(s.size()));
}

void text(juce::Graphics& g, const juce::String& s, juce::Rectangle<int> r, juce::Colour c, float size,
          juce::Justification just = juce::Justification::centredLeft)
{
    g.setFont(theme::font(size));
    text_cache::draw_fitted(g, s, r, just, 1, 0.75f, c);
}

void play_triangle(juce::Graphics& g, juce::Rectangle<float> r, juce::Colour c)
{
    juce::Path p;
    p.addTriangle(r.getX(), r.getY(), r.getRight(), r.getCentreY(), r.getX(), r.getBottom());
    g.setColour(c);
    g.fillPath(p);
}

// ◆ (the font may not have it).
void diamond(juce::Graphics& g, juce::Rectangle<float> r, juce::Colour c)
{
    juce::Path p;
    p.startNewSubPath(r.getCentreX(), r.getY());
    p.lineTo(r.getRight(), r.getCentreY());
    p.lineTo(r.getCentreX(), r.getBottom());
    p.lineTo(r.getX(), r.getCentreY());
    p.closeSubPath();
    g.setColour(c);
    g.fillPath(p);
}

// ↻ (the font may not have it): three quarters of a circle and an arrow head.
void loop_glyph(juce::Graphics& g, juce::Rectangle<float> r, juce::Colour c)
{
    const auto s = std::min(r.getWidth(), r.getHeight());
    const auto b = juce::Rectangle<float>(s, s).withCentre(r.getCentre()).reduced(1.5f);
    juce::Path arc;
    arc.addCentredArc(b.getCentreX(), b.getCentreY(), b.getWidth() / 2, b.getHeight() / 2, 0.0f, 0.5f,
                      juce::MathConstants<float>::twoPi - 0.2f, true);
    g.setColour(c);
    g.strokePath(arc, juce::PathStrokeType(2.0f));
    juce::Path head;
    const float x = b.getCentreX() + b.getWidth() / 2 * std::sin(0.5f);
    const float y = b.getCentreY() - b.getHeight() / 2 * std::cos(0.5f);
    head.addTriangle(x - 4.0f, y - 3.0f, x + 3.0f, y - 4.0f, x + 1.0f, y + 3.0f);
    g.fillPath(head);
}

} // namespace

// ---------------------------------------------------------------------------
// ChainPart

ChainPart::ChainPart(ChainComponent& owner, Kind kind) : owner_(owner), kind_(kind)
{
    setOpaque(true);
}

void ChainPart::paint(juce::Graphics& g)
{
    owner_.paint_part(g, *this);
}

void ChainPart::set_look(const juce::String& look)
{
    if (look != look_) {
        look_ = look;
        repaint();
    }
}

void ChainPart::pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release)
{
    if (release == ui::PressGesture::Release::tap) {
        owner_.part_tapped(*this, e.getPosition());
    }
}

// ---------------------------------------------------------------------------
// ChainStrip

ChainStrip::ChainStrip(ChainComponent& owner) : owner_(owner)
{
    setOpaque(true);
}

juce::Rectangle<int> ChainStrip::tile_bounds(std::size_t index) const
{
    if (index >= tiles_.size()) {
        return {};
    }
    const auto& t = tiles_[index];
    return {t.x - offset_, 0, t.w, getHeight()};
}

void ChainStrip::set(std::vector<ui::ChainSpan> tiles, std::vector<ui::ChainTileLook> looks, int offset, bool empty)
{
    if (tiles != tiles_ || offset != offset_ || empty != empty_ || looks.size() != looks_.size()) {
        tiles_ = std::move(tiles);
        looks_ = std::move(looks);
        offset_ = offset;
        empty_ = empty;
        ++full_repaints_;
        repaint();
        return;
    }
    const auto view = getLocalBounds();
    for (std::size_t i = 0; i < looks.size(); ++i) {
        if (looks[i] == looks_[i]) {
            continue;
        }
        looks_[i] = std::move(looks[i]);
        const auto r = tile_bounds(i);
        if (r.intersects(view)) {
            ++tile_repaints_;
            repaint(r.getIntersection(view));
        }
    }
}

void ChainStrip::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    const auto r = getLocalBounds();
    if (empty_) {
        g.setColour(theme::dim(theme::green));
        theme::dashed_frame(g, r.reduced(1).toFloat(), 6.0f, 4.0f);
        text(g, chain_hint(), r, theme::green, 22.0f, juce::Justification::centred);
        return;
    }
    const auto clip = g.getClipBounds();
    // The tiles in view: the first one at or after the scroll, by x.
    const auto first = std::lower_bound(tiles_.begin(), tiles_.end(), offset_ + clip.getX(),
                                        [](const ui::ChainSpan& t, int x) { return t.right() < x; });
    for (auto it = first; it != tiles_.end(); ++it) {
        if (it->x - offset_ >= clip.getRight()) {
            break;
        }
        paint_tile(g, static_cast<std::size_t>(std::distance(tiles_.begin(), it)));
    }
}

juce::String ChainStrip::chain_hint()
{
    return ui::chain::empty_hint;
}

void ChainStrip::paint_tile(juce::Graphics& g, std::size_t index) const
{
    const auto r = tile_bounds(index);
    const auto& l = looks_[index];
    const auto green = theme::green;
    const bool playing = l.state == ui::ChainTileState::playing;
    const bool filled = playing && !l.held;
    const juce::Colour ink = filled ? theme::background : green;
    if (filled) {
        g.setColour(green);
        g.fillRect(r);
    } else if (playing) { // HELD: the 40% fill and a 3 px frame
        g.setColour(theme::dim(green));
        g.fillRect(r);
        g.setColour(green);
        g.drawRect(r, 3);
    } else if (l.state == ui::ChainTileState::cued) {
        g.setColour(theme::dim(green));
        g.fillRect(r);
        g.setColour(green);
        theme::dashed_frame(g, r.toFloat(), 6.0f, 4.0f, 2.0f);
    } else if (l.state == ui::ChainTileState::next) {
        g.setColour(green);
        theme::dashed_frame(g, r.toFloat(), 6.0f, 4.0f);
    } else {
        theme::draw_frame(g, r, theme::dim(green));
    }
    auto a = r.reduced(6, 4);
    if (a.getWidth() < 8) {
        return;
    }
    // Number and name; the length and ◆; the status; the bar cells.
    text(g, str(l.number), a.removeFromTop(16), ink, 12.0f);
    text(g, str(l.name), a.removeFromTop(22), ink, 17.0f);
    {
        auto line = a.removeFromTop(18);
        const auto font = theme::font(12.0f);
        const auto meta = str(l.meta);
        if (l.diamond) {
            const float w = std::min(text_cache::width(font, meta), static_cast<float>(line.getWidth() - 14));
            text(g, meta, line.withWidth(static_cast<int>(w) + 2), ink, 12.0f);
            diamond(g, juce::Rectangle<float>(static_cast<float>(line.getX()) + w + 5.0f,
                                              static_cast<float>(line.getCentreY()) - 5.0f, 10.0f, 10.0f),
                    filled ? ink : theme::lavender);
        } else {
            text(g, meta, line, ink, 12.0f);
        }
    }
    if (!l.status.empty()) {
        text(g, str(l.status), a.removeFromTop(18), filled ? ink : (l.held ? theme::lavender : green), 12.0f);
    }
    if (playing && l.cells > 0) {
        const int y = r.getBottom() - 4 - ui::chain::cells_h;
        const ui::ChainSpan tile{r.getX() + 4, r.getWidth() - 6};
        // Only the cells in view.
        const auto clip = g.getClipBounds();
        for (std::uint32_t c = 0; c < l.cells; ++c) {
            const auto cell = ui::chain_bar_cell(tile, l.cells, c);
            if (cell.right() < clip.getX()) {
                continue;
            }
            if (cell.x > clip.getRight()) {
                break;
            }
            const juce::Rectangle<int> cr(cell.x, y, cell.w, ui::chain::cells_h);
            const auto cell_ink = filled ? theme::background : green;
            if (static_cast<int>(c) < l.bar) {
                g.setColour(cell_ink.withAlpha(theme::dim_alpha));
                g.fillRect(cr);
            } else if (static_cast<int>(c) == l.bar) {
                g.setColour(cell_ink);
                g.fillRect(cr);
            } else {
                theme::draw_frame(g, cr, cell_ink);
            }
        }
    }
}

void ChainStrip::pointer_down(const juce::MouseEvent&)
{
    drag_from_ = offset_;
}

void ChainStrip::pointer_drag(const juce::MouseEvent& e)
{
    owner_.hand_scroll(drag_from_ - e.getDistanceFromDragStartX());
}

void ChainStrip::pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release)
{
    if (release != ui::PressGesture::Release::tap) {
        return;
    }
    if (const auto i = ui::chain_tile_at(tiles_, e.x + offset_)) {
        owner_.step_tapped(*i);
    }
}

void ChainStrip::mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails& wheel)
{
    // Either wheel scrolls along the strip: 4 bars a notch.
    wheel_ += std::abs(wheel.deltaX) > std::abs(wheel.deltaY) ? wheel.deltaX : wheel.deltaY;
    const float step = 0.25f;
    int moved = 0;
    while (std::abs(wheel_) >= step) {
        const int dir = wheel_ > 0.0f ? -1 : 1;
        wheel_ += static_cast<float>(dir) * step;
        moved += dir * 4 * ui::chain::bar_px;
    }
    if (moved != 0) {
        owner_.hand_scroll(offset_ + moved);
    }
}

// ---------------------------------------------------------------------------
// ChainComponent

ChainComponent::ChainComponent(ui::ViewModel& model) : model_(model)
{
    setOpaque(true);
    setWantsKeyboardFocus(false);
    setMouseClickGrabsKeyboardFocus(false);
    for (std::size_t k = 0; k < parts_.size(); ++k) {
        parts_[k] = std::make_unique<ChainPart>(*this, static_cast<Kind>(k));
        parts_[k]->set_colour(theme::green);
        addChildComponent(*parts_[k]);
    }
    strip_ = std::make_unique<ChainStrip>(*this);
    strip_->set_colour(theme::green);
    addChildComponent(*strip_);
}

ChainComponent::~ChainComponent() = default;

void ChainComponent::set_height(ui::BottomHeight height)
{
    if (height != height_) {
        height_ = height;
        apply_layout();
    }
}

void ChainComponent::resized()
{
    apply_layout();
}

void ChainComponent::place(juce::Component& c, const ui::Rect& r)
{
    c.setVisible(!r.empty());
    c.setBounds(r.x, r.y, r.w, r.h);
}

void ChainComponent::apply_layout()
{
    laid_held_ = head_.held;
    layout_ = ui::layout_chain(getWidth(), height_, laid_held_);
    const auto& L = layout_.line;
    place(part(Kind::play), L.play);
    place(part(Kind::now), L.now);
    place(part(Kind::map), L.map);
    place(part(Kind::time), L.time);
    place(part(Kind::loop), L.loop);
    place(part(Kind::resume), L.resume);
    place(part(Kind::height), L.height);
    place(*strip_, layout_.strip);
    refresh(true);
}

void ChainComponent::show_demo(const ui::ChainDemo& demo)
{
    if (demo.scroll >= 0) {
        hand_scroll(demo.scroll);
    }
}

void ChainComponent::tick(std::uint32_t, double)
{
    refresh(false);
}

void ChainComponent::refresh(bool force)
{
    const auto& c = chain();
    const auto& p = position();
    const auto& tr = model_.state().transport;
    // The looks are made from the chain, the position, the scenes (names)
    // and the tempo; nothing else moves them.
    const bool moved = std::memcmp(&p, &last_position_, sizeof p) != 0;
    if (!force && !moved && c.version == last_version_ && tr.tempo_bpm == last_tempo_ &&
        tr.beats_per_bar == last_bpb_ && scenes_generation_ == model_.scenes().generation) {
        return;
    }
    last_position_ = p;
    last_version_ = c.version;
    last_tempo_ = tr.tempo_bpm;
    last_bpb_ = tr.beats_per_bar;
    scenes_generation_ = model_.scenes().generation;

    head_ = ui::chain_head_look(c, p);
    if (head_.held != laid_held_) {
        apply_layout(); // RESUME comes or goes: the line is laid out again
        return;
    }
    const auto& scenes = model_.scenes();
    spans_ = ui::chain_spans(c, p);
    now_next_ = ui::chain_now_next(c, scenes, p);
    const auto total = ui::chain_total_bars(spans_, p);
    const auto elapsed = ui::chain_elapsed_bars(p);
    time_ = ui::chain_time_text(elapsed, total, tr.tempo_bpm, tr.beats_per_bar);
    const auto playing = ui::chain_playing_index(c, p);
    const auto cued = ui::chain_cued_index(c, p);

    // The line.
    {
        juce::String k;
        k << (head_.playing ? 1 : 0) << (head_.empty ? 1 : 0);
        part(Kind::play).set_look(k);
    }
    {
        juce::String k;
        k << str(now_next_.now) << "|" << str(now_next_.next) << "|" << static_cast<int>(now_next_.glyph)
          << (now_next_.held ? 1 : 0) << (now_next_.empty ? 1 : 0) << static_cast<int>(height_);
        part(Kind::now).set_look(k);
    }
    {
        const auto& m = layout_.line.map;
        map_ = ui::layout_chain_map(spans_, std::max(0, m.w - 8));
        playhead_ = ui::chain_map_playhead(elapsed, total, std::max(0, m.w - 8));
        juce::String k;
        k << m.w << "|" << playhead_ << "|" << (playing ? static_cast<int>(*playing) : -1) << "|"
          << (cued ? static_cast<int>(*cued) : -1) << "|" << (head_.held ? 1 : 0) << "|";
        for (const auto& b : map_) {
            k << b.x << "," << b.w << ";";
        }
        part(Kind::map).set_look(k);
    }
    part(Kind::time).set_look(str(time_.bars) + "|" + str(time_.clock));
    part(Kind::loop).set_look(juce::String(head_.loop ? 1 : 0));
    part(Kind::resume).set_look(juce::String(head_.held ? 1 : 0));
    part(Kind::height).set_look(juce::String(static_cast<int>(height_)));

    // The tiles (220, 400).
    if (layout_.strip.empty()) {
        return;
    }
    tiles_ = ui::layout_chain_tiles(spans_);
    const int content = ui::chain_content_width(tiles_);
    const int viewport = layout_.strip.w;
    if (playing && follow_.update(p)) {
        const auto& tile = tiles_[*playing];
        const auto& l = ui::chain_tile_look(c, scenes, p, *playing);
        std::optional<ui::ChainSpan> focus;
        if (l.cells > 0 && l.bar >= 0) {
            focus = ui::chain_bar_cell(ui::ChainSpan{tile.x + 4, tile.w - 6}, l.cells, static_cast<std::uint32_t>(l.bar));
        }
        offset_ = ui::follow_chain_scroll(offset_, tile, focus, content, viewport);
    }
    offset_ = ui::clamp_chain_scroll(offset_, content, viewport);
    std::vector<ui::ChainTileLook> looks;
    looks.reserve(c.steps.size());
    for (std::size_t i = 0; i < c.steps.size(); ++i) {
        looks.push_back(ui::chain_tile_look(c, scenes, p, i));
    }
    strip_->set(tiles_, std::move(looks), offset_, c.empty());
}

void ChainComponent::hand_scroll(int offset)
{
    follow_.hand_scrolled();
    offset_ = ui::clamp_chain_scroll(offset, ui::chain_content_width(tiles_), layout_.strip.w);
    refresh(true);
}

void ChainComponent::step_tapped(std::size_t index)
{
    // While the chain plays: on the next bar line. Stopped: the chain plays
    // from that step (0074: "it plays from that step at the next bar").
    if (position().is_playing()) {
        (void)model_.chain_jump(index);
    } else {
        (void)model_.play_chain(index);
    }
}

void ChainComponent::part_tapped(const ChainPart& part, juce::Point<int> at)
{
    switch (part.kind()) {
    case Kind::play:
        if (head_.playing) {
            (void)model_.stop(); // ■: the transport's STOP stops the chain
        } else if (!head_.empty) {
            (void)model_.play_chain(0);
        }
        break;
    case Kind::map:
        if (const auto i = ui::chain_map_step_at(map_, at.x - 4)) {
            step_tapped(*i);
        }
        break;
    case Kind::loop: (void)model_.set_chain_loop(!head_.loop); break;
    case Kind::resume: (void)model_.chain_resume(); break;
    case Kind::height:
        if (on_height) {
            on_height();
        }
        break;
    case Kind::now:
    case Kind::time: break;
    }
    refresh(true);
}

void ChainComponent::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
}

void ChainComponent::paint_part(juce::Graphics& g, const ChainPart& part) const
{
    const auto r = part.getLocalBounds();
    g.fillAll(theme::background);
    const auto green = theme::green;
    switch (part.kind()) {
    case Kind::play: {
        // ▶ CHAIN, ■ CHAIN while it plays (filled); greyed for the empty chain.
        const auto ink = head_.empty ? theme::dim(green) : green;
        if (head_.playing) {
            g.setColour(green);
            g.fillRect(r);
        } else if (head_.empty) {
            g.setColour(ink);
            theme::dashed_frame(g, r.toFloat(), 2.0f, 3.0f);
        } else {
            theme::draw_frame(g, r, green);
        }
        const auto fg = head_.playing ? theme::background : ink;
        const juce::Rectangle<float> glyph(12.0f, static_cast<float>(r.getCentreY()) - 8.0f, 16.0f, 16.0f);
        if (head_.playing) {
            g.setColour(fg);
            g.fillRect(glyph.reduced(1.0f));
        } else {
            play_triangle(g, glyph, fg);
        }
        text(g, "CHAIN", r.withTrimmedLeft(36), fg, 18.0f);
        break;
    }
    case Kind::now: {
        auto a = r.reduced(6, 2);
        if (now_next_.empty) {
            const auto hint = height_ == ui::BottomHeight::folded ? juce::String(ui::chain::empty_hint)
                                                                   : juce::String::fromUTF8("SONG CHAIN \xc2\xb7 NO STEPS");
            text(g, hint, a, height_ == ui::BottomHeight::folded ? green : theme::dim(green),
                 16.0f);
            break;
        }
        text(g, str(now_next_.now), a.removeFromTop(a.getHeight() / 2), now_next_.held ? theme::lavender : green, 16.0f);
        const auto next = str(now_next_.next);
        const auto ink = theme::dim(green).brighter(0.6f);
        if (now_next_.glyph == ui::ChainNextGlyph::loop) {
            const float w = std::min(text_cache::width(theme::font(14.0f), next), static_cast<float>(a.getWidth() - 20));
            text(g, next, a.withWidth(static_cast<int>(w) + 2), ink, 14.0f);
            loop_glyph(g, juce::Rectangle<float>(static_cast<float>(a.getX()) + w + 6.0f,
                                                 static_cast<float>(a.getCentreY()) - 7.0f, 14.0f, 14.0f),
                       ink);
        } else {
            text(g, next, a, ink, 14.0f);
        }
        break;
    }
    case Kind::map: {
        // Every step as a block in proportion, the playing one solid, the
        // cued one framed in lavender, the playhead a lavender line.
        const auto a = r.reduced(4, 0);
        const int y = a.getY() + 10;
        const int h = a.getHeight() - 20;
        const auto playing = ui::chain_playing_index(chain(), position());
        const auto cued = ui::chain_cued_index(chain(), position());
        g.setColour(theme::dim(green));
        for (std::size_t i = 0; i < map_.size(); ++i) {
            const auto& b = map_[i];
            const juce::Rectangle<int> br(a.getX() + b.x, y, b.w, h);
            if (playing && *playing == i) {
                g.setColour(green);
                g.fillRect(br.expanded(0, 4));
                g.setColour(theme::dim(green));
            } else if (cued && *cued == i) {
                g.setColour(theme::lavender);
                g.drawRect(br.expanded(0, 4), 2);
                g.setColour(theme::dim(green));
            } else {
                g.fillRect(br);
            }
        }
        if (!map_.empty()) {
            g.setColour(theme::lavender);
            g.fillRect(a.getX() + std::min(playhead_, a.getWidth() - 2), r.getY() + 2, 2, r.getHeight() - 4);
        }
        break;
    }
    case Kind::time: {
        auto a = r.reduced(6, 2);
        const auto ink = head_.empty ? theme::dim(green) : green;
        text(g, str(time_.bars), a.removeFromTop(a.getHeight() / 2), ink, 14.0f, juce::Justification::centredRight);
        text(g, str(time_.clock), a, ink, 14.0f, juce::Justification::centredRight);
        break;
    }
    case Kind::loop: {
        if (head_.loop) {
            g.setColour(green);
            g.fillRect(r);
        } else {
            theme::draw_frame(g, r, green);
        }
        const auto fg = head_.loop ? theme::background : green;
        loop_glyph(g, juce::Rectangle<float>(10.0f, static_cast<float>(r.getCentreY()) - 8.0f, 16.0f, 16.0f), fg);
        text(g, "LOOP", r.withTrimmedLeft(32), fg, 16.0f);
        break;
    }
    case Kind::resume: {
        // HELD clearly marked: lavender, inverted, over RESUME.
        g.setColour(theme::lavender);
        g.fillRect(r);
        auto a = r.reduced(6, 2);
        text(g, "HELD", a.removeFromTop(16), theme::background, 12.0f);
        play_triangle(g, juce::Rectangle<float>(static_cast<float>(a.getX()), static_cast<float>(a.getCentreY()) - 6.0f,
                                                12.0f, 12.0f),
                      theme::background);
        text(g, "RESUME", a.withTrimmedLeft(18), theme::background, 16.0f);
        break;
    }
    case Kind::height: {
        theme::draw_frame(g, r, green);
        auto a = r.reduced(4, 3);
        g.setFont(theme::font(10.0f));
        text_cache::draw(g, "HEIGHT", a.removeFromTop(13), juce::Justification::centred, false, green);
        g.setFont(theme::font(14.0f));
        text_cache::draw(g, juce::String(static_cast<int>(height_)), a, juce::Justification::centred, false, green);
        break;
    }
    }
}

} // namespace pun::app
