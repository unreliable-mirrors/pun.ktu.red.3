#include "SoundIn.h"

#include "TextCache.h"
#include "Theme.h"

#include <pun/ui/tracks_row.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

namespace pun::app {

namespace {

juce::String str(std::string_view s)
{
    return juce::String(juce::CharPointer_UTF8(s.data()), s.size());
}

const char* b(bool v)
{
    return v ? "1" : "0";
}

juce::Rectangle<int> to_juce(const ui::Rect& r)
{
    return {r.x, r.y, r.w, r.h};
}

// Shaping a line of text is most of a paint's cost, and the block's strings
// rarely change: each (string, size) is laid out once and kept. Painting
// happens under the message manager's lock (on the GL thread with OpenGL),
// one paint at a time. The cache is dropped whole when it grows past a few
// hundred lines (the meter numbers and "N MIN AGO" come and go).
struct Shaped {
    juce::GlyphArrangement glyphs; // on the baseline at x = 0
    float width = 0.0f;
    float ascent = 0.0f;
    float descent = 0.0f;
};

const Shaped& shaped(const juce::String& s, float size)
{
    static std::map<std::pair<juce::String, float>, Shaped> cache;
    const auto key = std::make_pair(s, size);
    if (const auto it = cache.find(key); it != cache.end()) {
        return it->second;
    }
    if (cache.size() > 512) {
        cache.clear();
    }
    Shaped out;
    const auto font = theme::font(size);
    out.glyphs.addLineOfText(font, s, 0.0f, 0.0f);
    out.width = out.glyphs.getBoundingBox(0, -1, true).getRight();
    out.ascent = font.getAscent();
    out.descent = font.getDescent();
    return cache.emplace(key, std::move(out)).first->second;
}

// One line in `r`, cut with ... when too long.
void text(juce::Graphics& g, const juce::String& s, juce::Rectangle<int> r, juce::Colour c, float size,
          juce::Justification just = juce::Justification::centredLeft)
{
    g.setColour(c);
    const Shaped& t = shaped(s, size);
    if (t.width > static_cast<float>(r.getWidth())) {
        g.setFont(theme::font(size));
        text_cache::draw(g, s, r, just, true, c);
        return;
    }
    const auto rf = r.toFloat();
    float x = rf.getX();
    if (just.testFlags(juce::Justification::horizontallyCentred)) {
        x = rf.getCentreX() - t.width * 0.5f;
    } else if (just.testFlags(juce::Justification::right)) {
        x = rf.getRight() - t.width;
    }
    float y = rf.getCentreY() + (t.ascent - t.descent) * 0.5f; // the baseline, centred
    if (just.testFlags(juce::Justification::top)) {
        y = rf.getY() + t.ascent;
    } else if (just.testFlags(juce::Justification::bottom)) {
        y = rf.getBottom() - t.descent;
    }
    if (text_cache::enabled()) {
        text_cache::draw_line(g, s, theme::font(size), {std::round(x), std::round(y)}, c);
    } else { // --no-text-cache: as before #93, from the laid-out line
        t.glyphs.draw(g, juce::AffineTransform::translation(std::round(x), std::round(y)));
    }
}

int text_width(const juce::String& s, float size)
{
    return juce::roundToInt(shaped(s, size).width);
}

void pattern_rect(juce::Graphics& g, juce::Rectangle<float> r, float on, float off, float thickness)
{
    const float dashes[] = {on, off};
    for (const auto& line : {juce::Line<float>(r.getTopLeft(), r.getTopRight()),
                             juce::Line<float>(r.getTopRight(), r.getBottomRight()),
                             juce::Line<float>(r.getBottomRight(), r.getBottomLeft()),
                             juce::Line<float>(r.getBottomLeft(), r.getTopLeft())}) {
        g.drawDashedLine(line, dashes, 2, thickness);
    }
}

// The learn tag box at a part's bottom right, and the 3 px frame of the part
// waiting for a control (as the row's, 0052).
void learn_box(juce::Graphics& g, juce::Rectangle<int> r, const juce::String& tag, bool target)
{
    if (target) {
        g.setColour(theme::lavender);
        g.drawRect(r, 3);
    }
    const juce::String label = tag.isNotEmpty() ? tag : juce::String("+ LEARN");
    const auto font = theme::font(10.0f);
    const int w = std::min(r.getWidth(), juce::roundToInt(juce::GlyphArrangement::getStringWidth(font, label)) + 6);
    const juce::Rectangle<int> box(r.getRight() - w - 4, r.getBottom() - 17, w, 13);
    g.setFont(font);
    if (tag.isNotEmpty()) {
        g.setColour(theme::lavender);
        g.fillRect(box);
        g.setColour(theme::background);
    } else {
        g.setColour(theme::background);
        g.fillRect(box);
        g.setColour(theme::lavender);
        pattern_rect(g, box.toFloat().reduced(0.5f), 2.0f, 2.0f, 1.0f);
    }
    text_cache::draw(g, label, box, juce::Justification::centred, false, tag.isNotEmpty() ? theme::background : theme::lavender);
}

} // namespace

// ---------------------------------------------------------------------------
// OwnedTile

OwnedTile::OwnedTile(int kind, int index, Painter painter) : kind_(kind), index_(index), painter_(std::move(painter)) {}

void OwnedTile::paint(juce::Graphics& g)
{
    if (painter_) {
        painter_(g, *this);
    }
}

void OwnedTile::set_look(const juce::String& look)
{
    if (look != look_) {
        look_ = look;
        repaint();
    }
}

void OwnedTile::pointer_down(const juce::MouseEvent& e)
{
    if (on_press) {
        on_press(*this, e);
    }
}

void OwnedTile::pointer_drag(const juce::MouseEvent& e)
{
    if (on_drag) {
        on_drag(*this, e);
    }
}

void OwnedTile::pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release)
{
    if (on_release) {
        on_release(*this, e, release);
    }
}

// ---------------------------------------------------------------------------
// SoundInComponent

SoundInComponent::SoundInComponent(ui::ViewModel& model) : model_(model), colour_(theme::track_colour(0))
{
    setOpaque(true);
    const auto make = [this](Part kind, int index) {
        auto t = std::make_unique<OwnedTile>(kind, index, [this](juce::Graphics& g, const OwnedTile& tile) {
            paint_part(g, tile);
        });
        t->on_press = [this](const OwnedTile& tile, const juce::MouseEvent&) { pressed(tile); };
        addAndMakeVisible(*t);
        return t;
    };
    source_ = make(source, 0);
    monitor_ = make(monitor, 0);
    for (int i = 0; i < 4; ++i) {
        takes_[static_cast<std::size_t>(i)] = make(take, i);
    }
    load_ = make(load, 0);
    stop_ = make(stop, 0);
}

SoundInComponent::~SoundInComponent() = default;

OwnedTile& SoundInComponent::part(Part p, int index) noexcept
{
    switch (p) {
    case source: return *source_;
    case monitor: return *monitor_;
    case take: return *takes_[static_cast<std::size_t>(std::clamp(index, 0, 3))];
    case load: return *load_;
    case stop: break;
    }
    return *stop_;
}

void SoundInComponent::set_mapping(const engine::Mapping* mapping)
{
    mapping_ = mapping;
    refresh();
}

void SoundInComponent::set_track_label(const juce::String& number, const juce::String& name, juce::Colour colour)
{
    if (number != number_ || name != name_ || colour != colour_) {
        number_ = number;
        name_ = name;
        colour_ = colour;
        repaint();
    }
}

void SoundInComponent::set_drop(bool over)
{
    if (over != drop_) {
        drop_ = over;
        repaint();
    }
}

std::size_t SoundInComponent::track() const noexcept
{
    return std::min(model_.state().selected, ui::max_tracks - 1);
}

const ui::TrackView& SoundInComponent::track_view() const noexcept
{
    return model_.state().tracks[track()];
}

bool SoundInComponent::blink_on() const noexcept
{
    // Hard on / off, locked to the beat (0021): on for the first half.
    const double beat_ms = 60000.0 / std::max(20.0, static_cast<double>(model_.state().transport.grid_tempo_bpm));
    return now_ms_ - beat_ms_ < beat_ms * 0.5;
}

juce::String SoundInComponent::learn_tag(const std::string& action) const
{
    if (mapping_ != nullptr) {
        if (const auto tag = ui::learned_tag(*mapping_, action)) {
            return str(*tag);
        }
    }
    return {};
}

void SoundInComponent::paint_learn(juce::Graphics& g, juce::Rectangle<int> r, const std::string& action) const
{
    learn_box(g, r, learn_tag(action), learn_ != nullptr && learn_->target() == action);
}

std::string SoundInComponent::action_of(const OwnedTile& tile) const
{
    switch (tile.kind()) {
    case source: return ui::sound_action_name({ui::SoundActionKind::source});
    case monitor: return ui::sound_action_name({ui::SoundActionKind::monitor});
    case take:
        return ui::sound_action_name(
            {ui::SoundActionKind::take_length,
             static_cast<int>(engine::take_lengths[static_cast<std::size_t>(tile.index())])});
    case load: return ui::sound_action_name({ui::SoundActionKind::load});
    default: return ui::sound_action_name({ui::SoundActionKind::stop});
    }
}

void SoundInComponent::resized()
{
    apply_layout();
}

void SoundInComponent::apply_layout()
{
    layout_ = ui::layout_sound_in(getWidth(), getHeight());
    const auto place = [this](OwnedTile& t, const ui::Rect& r) {
        t.setBounds(to_juce(r));
        t.setVisible(showing_sound_in_ && !r.empty());
    };
    place(*source_, layout_.source);
    place(*monitor_, layout_.monitor);
    for (std::size_t i = 0; i < takes_.size(); ++i) {
        // The four share one label ("Take Length", painted by the block): each
        // tile is its 44 px control only.
        auto r = layout_.take[i];
        r.y += ui::sound_in::label_h;
        r.h -= ui::sound_in::label_h;
        place(*takes_[i], r);
    }
    place(*load_, layout_.load);
    place(*stop_, layout_.stop);
    refresh();
    repaint();
}

void SoundInComponent::tick(std::uint32_t, double now)
{
    now_ms_ = now;
    const auto& s = model_.state();
    if (s.transport.bar != last_bar_ || s.transport.beat != last_beat_) {
        last_bar_ = s.transport.bar;
        last_beat_ = s.transport.beat;
        beat_ms_ = now;
    }
    (void)sound_in_.update(s, now);
    const bool showing = sound_in_.shows_sound_in(s, track());
    if (showing != showing_sound_in_) {
        showing_sound_in_ = showing;
        apply_layout();
        return;
    }
    refresh();
}

juce::String SoundInComponent::look_of(const OwnedTile& tile) const
{
    const auto& s = model_.state();
    const auto& t = track_view();
    const bool learn = learning();
    juce::String k;
    k << b(learn) << "|";
    if (learn) {
        k << str(learn_->target()) << "|" << learn_tag(action_of(tile)) << "|";
    }
    switch (tile.kind()) {
    case source:
        k << str(ui::source_text(t.source)) << b(ui::source_lost(t.source, s.input_channels));
        break;
    case monitor: k << b(t.monitor) << static_cast<int>(t.source.kind); break;
    case take: {
        const auto i = static_cast<std::size_t>(tile.index());
        k << b(s.take_length.fits[i]) << static_cast<int>(s.take_length.chosen) << "/"
          << static_cast<int>(s.take_length.effective);
        break;
    }
    case load: break;
    default:
        k << str(text_.stop_line) << b(text_.armed) << b(text_.armed && blink_on()) << text_.beats << "/"
          << text_.beats_lit << b(t.source.live()) << colour_.toString();
        break;
    }
    return k;
}

void SoundInComponent::refresh()
{
    const auto& s = model_.state();
    const auto& t = track_view();
    text_ = ui::sound_in_text(sound_in_.track(track()), t, s.take_length, s.input_channels, s.transport.beats_per_bar);
    if (showing_sound_in_) {
        for (auto* tile : {source_.get(), monitor_.get(), load_.get(), stop_.get(), takes_[0].get(), takes_[1].get(),
                           takes_[2].get(), takes_[3].get()}) {
            tile->set_look(look_of(*tile));
        }
    }

    // The parts the block paints itself, each repainted only on a change.
    juce::String header;
    header << number_ << name_ << colour_.toString() << b(showing_sound_in_);
    if (header != header_key_) {
        header_key_ = header;
        repaint(to_juce(layout_.header));
    }
    if (!showing_sound_in_) {
        juce::String shape;
        shape << str(ui::root_text(t)) << b(t.key_analyzing) << number_ << name_;
        if (shape != shape_key_) {
            shape_key_ = shape;
            repaint();
        }
        return;
    }
    juce::String level;
    level << str(ui::level_db_text(t.source_peak[0])) << str(ui::level_db_text(t.source_peak[1]))
          << juce::roundToInt(ui::level_fraction(t.source_peak[0]) * 400.0f)
          << juce::roundToInt(ui::level_fraction(t.source_peak[1]) * 400.0f) << b(t.source.live());
    if (level != level_key_) {
        level_key_ = level;
        repaint(to_juce(layout_.level));
    }
    juce::String lines;
    lines << str(text_.status) << b(text_.status_lavender) << "|" << str(text_.error) << "|";
    for (const auto& step : text_.steps) {
        lines << static_cast<int>(step.mark) << str(step.text) << ";";
    }
    for (std::size_t i = 0; i < 4; ++i) {
        lines << b(s.take_length.fits[i]) << str(s.take_length.reasons[i]);
    }
    lines << static_cast<int>(s.take_length.chosen) << static_cast<int>(s.take_length.effective);
    if (lines != lines_key_) {
        lines_key_ = lines;
        repaint(to_juce(layout_.reason));
        repaint(to_juce(layout_.status));
        repaint(to_juce(layout_.error));
    }
}

void SoundInComponent::perform(const ui::SoundAction& action, bool is_pressed)
{
    if (!is_pressed) {
        return;
    }
    const std::size_t e = track();
    const auto& t = track_view();
    const auto& s = model_.state();
    sound_in_.action(e); // the red line and NOTHING TO KEEP clear at the next action
    switch (action.kind) {
    case ui::SoundActionKind::stop: (void)model_.press_stop(e); break;
    case ui::SoundActionKind::take_length:
        // A length that does not fit does nothing (0021): it is crossed out.
        (void)model_.set_take_length(e, static_cast<std::uint32_t>(action.n));
        break;
    case ui::SoundActionKind::source:
        (void)model_.set_track_source(e, ui::next_source(t.source, s.input_channels));
        if (model_.state().tracks[e].source.kind == engine::SourceKind::master && t.monitor) {
            (void)model_.set_track_monitor(e, false); // MST never monitors (0035)
        }
        break;
    case ui::SoundActionKind::monitor:
        if (t.source.kind == engine::SourceKind::input) {
            (void)model_.set_track_monitor(e, !t.monitor);
        }
        break;
    case ui::SoundActionKind::load:
        if (on_load) {
            on_load();
        }
        break;
    default: break; // RECENT SOUNDS' own
    }
    refresh();
}

void SoundInComponent::pressed(const OwnedTile& tile)
{
    if (learning()) {
        learn_->select(action_of(tile)); // the part to learn; the next MIDI control binds
        refresh();
        return;
    }
    switch (tile.kind()) {
    case source: perform({ui::SoundActionKind::source}, true); break;
    case monitor: perform({ui::SoundActionKind::monitor}, true); break;
    case take:
        perform({ui::SoundActionKind::take_length,
                 static_cast<int>(engine::take_lengths[static_cast<std::size_t>(tile.index())])},
                true);
        break;
    case load: perform({ui::SoundActionKind::load}, true); break;
    default: perform({ui::SoundActionKind::stop}, true); break;
    }
}

// ---------------------------------------------------------------------------
// Painting

void SoundInComponent::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    theme::draw_frame(g, getLocalBounds(), theme::dim(theme::green));
    if (!showing_sound_in_) {
        paint_shape(g);
        return;
    }
    // The header: the block, then the track it acts on in its colour.
    auto h = to_juce(layout_.header);
    text(g, "SOUND IN", h.removeFromLeft(110), theme::green, 18.0f);
    g.setColour(colour_);
    g.fillRect(h.removeFromLeft(6).withSizeKeepingCentre(6, 18));
    h.removeFromLeft(8);
    text(g, number_ + "  " + name_, h.removeFromLeft(std::min(h.getWidth(), 320)), colour_, 16.0f);
    text(g, "EMPTY TRACK: ALWAYS LISTENING", h, theme::dim(theme::lavender), 13.0f, juce::Justification::centredRight);

    paint_level(g, to_juce(layout_.level));
    paint_lines(g);
}

void SoundInComponent::paint_shape(juce::Graphics& g) const
{
    // SHAPE (ADR 0025): its waveform is issue #82, its controls #83.
    auto r = getLocalBounds().reduced(10, 8);
    auto h = r.removeFromTop(24);
    text(g, "SHAPE", h.removeFromLeft(80), theme::green, 18.0f);
    g.setColour(colour_);
    g.fillRect(h.removeFromLeft(6).withSizeKeepingCentre(6, 18));
    h.removeFromLeft(8);
    text(g, number_ + "  " + name_, h.removeFromLeft(std::min(h.getWidth(), 320)), colour_, 16.0f);
    text(g, str(ui::root_text(track_view())), h, theme::lavender, 15.0f, juce::Justification::centredRight);
    r.removeFromTop(6);
    text(g, "THE WAVEFORM (ISSUE #82) AND THE SHAPE CONTROLS (#83) GO HERE", r.removeFromTop(20),
         theme::dim(theme::lavender), 14.0f);
}

void SoundInComponent::paint_level(juce::Graphics& g, juce::Rectangle<int> r) const
{
    const auto& t = track_view();
    g.setColour(theme::background);
    g.fillRect(r);
    text(g, "Level", r.removeFromTop(Control::label_height), theme::dim(theme::green), 13.0f);
    const bool live = t.source.live();
    const juce::Colour ink = live ? theme::green : theme::dim(theme::green);
    for (int side = 0; side < 2; ++side) {
        auto line = r.removeFromTop(r.getHeight() / (2 - side)).reduced(0, 3);
        const float peak = t.source_peak[static_cast<std::size_t>(side)];
        text(g, side == 0 ? "L" : "R", line.removeFromLeft(14), ink, 13.0f);
        const auto db = str(ui::level_db_text(peak));
        const bool over = peak >= 1.0f;
        text(g, live ? db : juce::String("--"), line.removeFromLeft(54), over ? theme::alarm : ink, 14.0f,
             juce::Justification::centredRight);
        line.removeFromLeft(8);
        // The flat bar: -60 to 0 dB; marks at -48, -24, -12, -6.
        const auto bar = line.reduced(0, 2);
        g.setColour(theme::dim(theme::green));
        g.drawRect(bar, 1);
        for (const float mark : {-48.0f, -24.0f, -12.0f, -6.0f}) {
            const int x = bar.getX() + juce::roundToInt((mark + 60.0f) / 60.0f * static_cast<float>(bar.getWidth()));
            g.drawVerticalLine(x, static_cast<float>(bar.getBottom() - 3), static_cast<float>(bar.getBottom()));
        }
        const int w = juce::roundToInt(ui::level_fraction(peak) * static_cast<float>(bar.getWidth() - 2));
        if (live && w > 0) {
            g.setColour(over ? theme::alarm : theme::green);
            g.fillRect(bar.reduced(1).withWidth(w));
        }
    }
}

void SoundInComponent::paint_lines(juce::Graphics& g) const
{
    const auto& s = model_.state();
    // "Take Length" over the four tiles.
    const auto first = to_juce(layout_.take[0]);
    text(g, "Take Length", {first.getX(), first.getY(), layout_.take[3].right() - first.getX(), Control::label_height},
         theme::dim(theme::green), 13.0f);

    // The reason a length is crossed out (0021): printed, dimmed.
    juce::String reason;
    for (std::size_t i = 0; i < 4; ++i) {
        if (!s.take_length.fits[i]) {
            reason = str(s.take_length.reasons[i]);
        }
    }
    if (s.take_length.chosen != s.take_length.effective) {
        reason = juce::String(static_cast<int>(s.take_length.chosen)) + " BARS CHOSEN, " +
                 juce::String(static_cast<int>(s.take_length.effective)) + " KEPT AT THIS TEMPO";
    }
    if (reason.isNotEmpty()) {
        text(g, reason, to_juce(layout_.reason), theme::dim(theme::lavender), 12.0f, juce::Justification::centredRight);
    }

    // The state line, or ANALYZING... / LOADED with the checklist.
    auto st = to_juce(layout_.status);
    const juce::Colour ink = text_.status_lavender ? theme::lavender : theme::green;
    const juce::String status = str(text_.status);
    const int sw = std::min(st.getWidth(), text_width(status, 17.0f) + 16);
    text(g, status, st.removeFromLeft(sw), ink, 17.0f);
    for (const auto& step : text_.steps) {
        const juce::String line = str(ui::mark_text(step.mark)) + " " + str(step.text);
        const int w = std::min(st.getWidth(), text_width(line, 14.0f) + 18);
        if (w <= 0) {
            break;
        }
        const juce::Colour c = step.mark == ui::StepMark::running ? theme::lavender
                               : step.mark == ui::StepMark::done  ? theme::green
                                                                   : theme::dim(theme::green);
        text(g, line, st.removeFromLeft(w), c, 14.0f);
    }

    // The red line: an error, until the next action.
    if (!text_.error.empty()) {
        const auto er = to_juce(layout_.error).reduced(0, 2);
        const juce::String e = str(text_.error);
        g.setColour(theme::alarm);
        g.fillRect(er.withWidth(std::min(er.getWidth(), text_width(e, 15.0f) + 16)));
        text(g, e, er.reduced(8, 0), theme::background, 15.0f);
    }

    // What is left: how else a sound gets in.
    const auto hint = to_juce(layout_.hint);
    if (hint.getHeight() >= 20) {
        text(g, "DROP A FILE ANYWHERE TO LOAD IT HERE  -  RECENT SOUNDS ARE BELOW (F1)", hint.withHeight(22),
             theme::dim(theme::lavender), 13.0f);
    }
}

void SoundInComponent::paint_part(juce::Graphics& g, const OwnedTile& tile) const
{
    const auto& s = model_.state();
    const auto& t = track_view();
    auto r = tile.getLocalBounds();
    g.setColour(theme::background);
    g.fillRect(r);
    const bool learn = learning();

    if (tile.kind() == stop) {
        // The big STOP (0021): KEEP LAST N BARS; armed, 40% fill on the
        // beat (hard on / off), ARMED and the squares steady.
        const bool live = t.source.live();
        const juce::Colour c = live ? theme::green : theme::dim(theme::green);
        if (text_.armed && blink_on()) {
            g.setColour(theme::green.withAlpha(0.4f));
            g.fillRect(r);
        }
        g.setColour(c);
        g.drawRect(r, text_.armed ? 3 : 2);
        auto in = r.reduced(18, 10);
        // Two sizes only: each size is its own set of cached glyphs.
        const bool big = r.getHeight() >= 160;
        const float title = big ? 56.0f : 40.0f;
        const int sq = juce::roundToInt(title * 0.72f);
        g.setColour(c);
        g.fillRect(in.removeFromLeft(sq).withSizeKeepingCentre(sq, sq));
        in.removeFromLeft(18);
        auto top = in.removeFromTop(in.getHeight() / 2 + juce::roundToInt(title * 0.2f));
        if (text_.armed) {
            // ARMED and the beat squares, steady, on the right.
            auto right = top.removeFromRight(std::min(top.getWidth() / 2, 260));
            const int bsq = juce::roundToInt(big ? 18.0f : 14.0f);
            auto squares = right.removeFromBottom(bsq + 6);
            text(g, "ARMED", right, theme::green, big ? 24.0f : 18.0f, juce::Justification::bottomRight);
            const int total = text_.beats * (bsq + 6);
            auto row = squares.removeFromRight(total);
            for (int i = 0; i < text_.beats; ++i) {
                const auto q = row.removeFromLeft(bsq + 6).withSizeKeepingCentre(bsq, bsq);
                g.setColour(theme::green);
                if (i < text_.beats_lit) {
                    g.fillRect(q);
                } else {
                    g.drawRect(q, 1);
                }
            }
        }
        text(g, str(text_.stop_title), top, c, title, juce::Justification::bottomLeft);
        text(g, live ? str(text_.stop_line) : juce::String("NO SOURCE: STOP KEEPS NOTHING"), in.withTrimmedTop(4), c,
             big ? 20.0f : 16.0f, juce::Justification::topLeft);
        if (learn) {
            paint_learn(g, r, action_of(tile));
        }
        return;
    }

    // The small parts: a label line, then the 44 px control (a take tile is
    // its control only).
    auto label = tile.kind() == take ? juce::Rectangle<int>() : r.removeFromTop(ui::sound_in::label_h);
    auto box = r;
    switch (tile.kind()) {
    case source: {
        text(g, "Source", label, theme::dim(theme::green), 13.0f);
        const bool lost = ui::source_lost(t.source, s.input_channels);
        const juce::Colour c = lost ? theme::lavender : theme::green;
        g.setColour(c);
        g.drawRect(box, 1);
        const auto v = str(ui::source_text(t.source));
        auto in = box.reduced(10, 0);
        text(g, "TAP: NEXT", in.removeFromRight(60), theme::dim(c), 10.0f, juce::Justification::centredRight);
        text(g, v.isEmpty() ? juce::String("NONE") : v + (lost ? " (NO SIGNAL)" : ""), in, c, 20.0f);
        break;
    }
    case monitor: {
        text(g, "Monitor", label, theme::dim(theme::green), 13.0f);
        const bool input = t.source.kind == engine::SourceKind::input;
        const juce::Colour c = input ? theme::green : theme::dim(theme::green);
        if (input) {
            g.setColour(c);
            g.drawRect(box, 1);
        } else {
            g.setColour(c);
            pattern_rect(g, box.toFloat().reduced(0.5f), 1.5f, 3.0f, 1.0f); // unavailable: dotted
        }
        auto in = box.reduced(8, 0);
        const auto sqr = in.removeFromLeft(28).withSizeKeepingCentre(28, 28);
        g.setColour(input && t.monitor ? c : theme::dim(c));
        if (input && t.monitor) {
            g.fillRect(sqr);
        } else {
            g.drawRect(sqr, 1);
        }
        in.removeFromLeft(8);
        const juce::String v = t.source.kind == engine::SourceKind::master ? "MST"
                               : !input                                     ? "--"
                               : t.monitor                                  ? "ON"
                                                                            : "OFF";
        text(g, v, in, c, 18.0f);
        break;
    }
    case take: {
        const auto i = static_cast<std::size_t>(tile.index());
        const auto bars = engine::take_lengths[i];
        const bool fits = s.take_length.fits[i];
        const bool effective = s.take_length.effective == bars;
        const bool chosen = s.take_length.chosen == bars;
        const juce::Colour c = fits ? theme::green : theme::dim(theme::green);
        if (effective) {
            g.setColour(theme::green);
            g.fillRect(box);
        } else if (chosen) {
            g.setColour(theme::green); // chosen, but it does not fit now: it comes back when the tempo allows
            pattern_rect(g, box.toFloat().reduced(1.0f), 4.0f, 3.0f, 2.0f);
        } else if (fits) {
            g.setColour(theme::dim(theme::green));
            g.drawRect(box, 1);
        } else {
            g.setColour(c);
            pattern_rect(g, box.toFloat().reduced(0.5f), 1.5f, 3.0f, 1.0f);
        }
        const juce::Colour ink = effective ? theme::background : c;
        auto in = box.reduced(6, 2);
        text(g, juce::String(static_cast<int>(bars)), in.removeFromLeft(in.getWidth() / 2), ink, 24.0f,
             juce::Justification::centred);
        text(g, bars == 1 ? "BAR" : "BARS", in, ink, 11.0f);
        if (!fits) {
            // Crossed out (0021), never hidden.
            g.setColour(c);
            g.drawLine(static_cast<float>(box.getX() + 4), static_cast<float>(box.getBottom() - 4),
                       static_cast<float>(box.getRight() - 4), static_cast<float>(box.getY() + 4), 1.5f);
        }
        break;
    }
    case load: {
        text(g, "Load", label, theme::dim(theme::green), 13.0f);
        g.setColour(theme::green);
        pattern_rect(g, box.toFloat().reduced(0.5f), 5.0f, 3.0f, 1.0f); // secondary: dashed
        auto in = box.reduced(8, 4);
        text(g, "LOAD", in.removeFromTop(in.getHeight() * 3 / 5), theme::green, 18.0f, juce::Justification::centred);
        text(g, "RECENT / FILE", in, theme::dim(theme::green), 10.0f, juce::Justification::centred);
        break;
    }
    default: break;
    }
    if (learn) {
        paint_learn(g, box, action_of(tile));
    }
}

void SoundInComponent::paintOverChildren(juce::Graphics& g)
{
    if (!drop_) {
        return;
    }
    // DROP TO LOAD (0021): the whole track inverts while a file is over it.
    const auto r = getLocalBounds();
    g.setColour(theme::green);
    g.fillRect(r);
    auto in = r.reduced(24);
    const float size = r.getHeight() >= 160 ? 56.0f : 40.0f;
    auto top = in.removeFromTop(in.getHeight() / 2);
    text(g, "DROP TO LOAD", top, theme::background, size, juce::Justification::centredBottom);
    text(g, "INTO " + number_ + "  " + name_ + "  (WAV, AIFF OR FLAC)", in.withTrimmedTop(8), theme::background,
         20.0f, juce::Justification::centredTop);
}

// ---------------------------------------------------------------------------
// RecentSoundsComponent

RecentSoundsComponent::RecentSoundsComponent()
{
    setOpaque(true);
    rows_ = std::make_unique<OwnedTile>(rows, 0, [this](juce::Graphics& g, const OwnedTile& tile) {
        paint_rows(g, tile.getLocalBounds());
    });
    up_ = std::make_unique<OwnedTile>(up, 0, [this](juce::Graphics& g, const OwnedTile& tile) {
        paint_arrow(g, tile.getLocalBounds(), true);
    });
    down_ = std::make_unique<OwnedTile>(down, 0, [this](juce::Graphics& g, const OwnedTile& tile) {
        paint_arrow(g, tile.getLocalBounds(), false);
    });
    rows_->on_press = [this](const OwnedTile&, const juce::MouseEvent&) {
        drag_offset_ = list_.offset();
        dragged_ = false;
    };
    rows_->on_drag = [this](const OwnedTile&, const juce::MouseEvent& e) {
        // A swipe scrolls by whole rows (as the TRACKS row by whole cells).
        dragged_ = true;
        const auto n = static_cast<long long>(
            std::lround(-static_cast<float>(e.getDistanceFromDragStartY()) / static_cast<float>(ui::recent::row_h)));
        const auto target = std::max(0LL, static_cast<long long>(drag_offset_) + n);
        if (static_cast<std::size_t>(target) != list_.offset()) {
            list_.set_offset(static_cast<std::size_t>(target), layout_.visible);
            refresh();
        }
    };
    rows_->on_release = [this](const OwnedTile&, const juce::MouseEvent& e, ui::PressGesture::Release release) {
        if (release != ui::PressGesture::Release::tap || dragged_) {
            return;
        }
        const auto item = list_.item_in_slot(e.getMouseDownY() / ui::recent::row_h);
        if (!item) {
            return;
        }
        if (learning()) {
            learn_->select(list_.is_open_file(*item) ? "recent_open_file" : "recent_load");
            refresh();
            return;
        }
        pick(*item); // a tap loads at once: no OK, no confirm (0021)
    };
    for (auto* arrow : {up_.get(), down_.get()}) {
        arrow->on_press = [this](const OwnedTile& tile, const juce::MouseEvent&) {
            const bool is_up = tile.kind() == up;
            if (learning()) {
                learn_->select(is_up ? "recent_prev" : "recent_next");
            } else {
                (void)list_.scroll(is_up ? -layout_.visible : layout_.visible, layout_.visible); // a page
            }
            refresh();
        };
    }
    for (auto* c : {rows_.get(), up_.get(), down_.get()}) {
        addAndMakeVisible(*c);
    }
}

RecentSoundsComponent::~RecentSoundsComponent() = default;

OwnedTile& RecentSoundsComponent::part(Part p) noexcept
{
    return p == rows ? *rows_ : p == up ? *up_ : *down_;
}

void RecentSoundsComponent::set_mapping(const engine::Mapping* mapping)
{
    mapping_ = mapping;
    refresh();
}

juce::String RecentSoundsComponent::learn_tag(const std::string& action) const
{
    if (mapping_ != nullptr) {
        if (const auto tag = ui::learned_tag(*mapping_, action)) {
            return str(*tag);
        }
    }
    return {};
}

void RecentSoundsComponent::set_rows(std::vector<ui::RecentRow> rows_in)
{
    list_.set_rows(std::move(rows_in));
    list_.set_offset(list_.offset(), layout_.visible);
    refresh();
    repaint(to_juce(layout_.header));
}

void RecentSoundsComponent::set_note(const juce::String& note)
{
    if (note != note_) {
        note_ = note;
        repaint(to_juce(layout_.header));
    }
}

void RecentSoundsComponent::resized()
{
    apply_layout();
}

void RecentSoundsComponent::apply_layout()
{
    layout_ = ui::layout_recent(getWidth(), getHeight());
    rows_->setBounds(to_juce(layout_.rows).withHeight(layout_.visible * ui::recent::row_h));
    up_->setBounds(to_juce(layout_.up));
    down_->setBounds(to_juce(layout_.down));
    list_.set_offset(list_.offset(), layout_.visible);
    refresh();
    repaint();
}

void RecentSoundsComponent::tick(double, std::int64_t now_unix_ms)
{
    // "3 MIN AGO" moves on: a repaint every 10 s at most.
    if (now_unix_ms / 10000 != now_unix_ms_ / 10000) {
        now_unix_ms_ = now_unix_ms;
        rows_->repaint();
    }
    now_unix_ms_ = now_unix_ms;
    refresh();
}

void RecentSoundsComponent::refresh()
{
    const bool learn = learning();
    juce::String base;
    base << b(learn) << "|" << (learn ? str(learn_->target()) : juce::String()) << "|";
    juce::String rk = base;
    rk << static_cast<juce::int64>(list_.serial()) << "|" << learn_tag("recent_load") << learn_tag("recent_open_file");
    rows_->set_look(rk);
    up_->set_look(base + learn_tag("recent_prev") + b(list_.offset() > 0));
    down_->set_look(base + learn_tag("recent_next") +
                    b(list_.offset() + static_cast<std::size_t>(layout_.visible) < list_.count()));
}

void RecentSoundsComponent::pick(std::size_t item)
{
    if (list_.is_open_file(item)) {
        if (on_open_file) {
            on_open_file();
        }
    } else if (on_pick) {
        on_pick(item);
    }
}

void RecentSoundsComponent::perform(const ui::SoundAction& action, bool pressed)
{
    if (!pressed) {
        return;
    }
    switch (action.kind) {
    case ui::SoundActionKind::recent_prev: list_.move_highlight(-1, layout_.visible); break;
    case ui::SoundActionKind::recent_next: list_.move_highlight(1, layout_.visible); break;
    case ui::SoundActionKind::recent_load: pick(list_.highlight().value_or(0)); break;
    case ui::SoundActionKind::open_file:
        if (on_open_file) {
            on_open_file();
        }
        break;
    default: break;
    }
    refresh();
}

void RecentSoundsComponent::mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails& wheel)
{
    wheel_ += -wheel.deltaY;
    int n = 0;
    while (wheel_ >= 0.1f) {
        wheel_ -= 0.1f;
        ++n;
    }
    while (wheel_ <= -0.1f) {
        wheel_ += 0.1f;
        --n;
    }
    if (n != 0 && list_.scroll(n, layout_.visible)) {
        refresh();
    }
}

void RecentSoundsComponent::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    theme::draw_frame(g, getLocalBounds(), theme::dim(theme::green));
    if (layout_.header.empty()) {
        return;
    }
    auto h = to_juce(layout_.header);
    const juce::String title = "RECENT SOUNDS (" + juce::String(static_cast<int>(list_.rows().size())) + ")";
    text(g, title, h.removeFromLeft(text_width(title, 16.0f) + 16), theme::green, 16.0f);
    const juce::String sub = list_.rows().empty() ? "NONE KEPT YET: STOP KEEPS ONE, OR OPEN FILE..."
                                                  : "NEWEST FIRST, ALL SESSIONS: A TAP LOADS IT";
    text(g, sub, h.removeFromLeft(std::min(h.getWidth(), text_width(sub, 12.0f) + 16)), theme::dim(theme::lavender),
         12.0f);
    if (note_.isNotEmpty()) {
        text(g, note_, h, theme::dim(theme::lavender), 12.0f, juce::Justification::centredRight);
    }
}

void RecentSoundsComponent::paint_rows(juce::Graphics& g, juce::Rectangle<int> area) const
{
    g.setColour(theme::background);
    g.fillRect(area);
    const int rh = ui::recent::row_h;
    for (int slot = 0; slot < layout_.visible; ++slot) {
        const auto item = list_.item_in_slot(slot);
        if (!item) {
            break;
        }
        const juce::Rectangle<int> r(0, slot * rh, area.getWidth(), rh - 4);
        const bool hl = list_.highlight() == item;
        if (list_.is_open_file(*item)) {
            g.setColour(theme::green);
            pattern_rect(g, r.toFloat().reduced(0.5f), 5.0f, 3.0f, hl ? 2.0f : 1.0f);
            auto in = r.reduced(12, 0);
            text(g, "OPEN FILE...", in.removeFromLeft(180), theme::green, 17.0f);
            text(g, "WAV, AIFF OR FLAC; OR DROP A FILE ANYWHERE", in, theme::dim(theme::lavender), 12.0f);
            if (learning()) {
                learn_box(g, r, learn_tag("recent_open_file"), learn_ != nullptr && learn_->target() == "recent_open_file");
            }
            continue;
        }
        const auto& row = list_.rows()[*item];
        g.setColour(hl ? theme::green : theme::dim(theme::green));
        g.drawRect(r, hl ? 2 : 1);
        const juce::Colour ink = row.audio_missing ? theme::alarm : theme::green;
        auto in = r.reduced(12, 0);
        text(g, str(row.name), in.withWidth(std::max(0, layout_.col_bars - 24)), ink, 16.0f);
        text(g, str(ui::bars_text(row.bars)), {layout_.col_bars, r.getY(), 120, r.getHeight()}, ink, 15.0f);
        text(g, row.audio_missing ? juce::String("AUDIO MISSING") : str(row.root.empty() ? "?" : row.root),
             {layout_.col_root, r.getY(), row.audio_missing ? 140 : 64, r.getHeight()}, ink, 15.0f);
        if (!row.audio_missing) {
            text(g, str(ui::when_text(row.kept_at_unix_ms, now_unix_ms_)),
                 {layout_.col_when, r.getY(), r.getWidth() - layout_.col_when - 10, r.getHeight()},
                 theme::lavender, 14.0f, juce::Justification::centredRight);
        }
    }
    if (learning() && list_.count() > 1) {
        const juce::Rectangle<int> first(0, 0, area.getWidth(), rh - 4);
        learn_box(g, first, learn_tag("recent_load"), learn_ != nullptr && learn_->target() == "recent_load");
    }
}

void RecentSoundsComponent::paint_arrow(juce::Graphics& g, juce::Rectangle<int> r, bool is_up) const
{
    g.setColour(theme::background);
    g.fillRect(r);
    const bool can = is_up ? list_.offset() > 0
                           : list_.offset() + static_cast<std::size_t>(layout_.visible) < list_.count();
    const juce::Colour c = can ? theme::green : theme::dim(theme::green);
    g.setColour(c);
    g.drawRect(r, 1);
    const auto t = r.toFloat().withSizeKeepingCentre(16.0f, 12.0f);
    juce::Path p;
    if (is_up) {
        p.addTriangle(t.getX(), t.getBottom(), t.getCentreX(), t.getY(), t.getRight(), t.getBottom());
    } else {
        p.addTriangle(t.getX(), t.getY(), t.getRight(), t.getY(), t.getCentreX(), t.getBottom());
    }
    g.fillPath(p);
    if (learning()) {
        const std::string action = is_up ? "recent_prev" : "recent_next";
        learn_box(g, r, learn_tag(action), learn_ != nullptr && learn_->target() == action);
    }
}

} // namespace pun::app
