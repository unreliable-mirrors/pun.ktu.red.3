#include "Shape.h"

#include "TextCache.h"
#include "Theme.h"

#include <pun/ui/sound_in.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

namespace pun::app {

namespace {

juce::String str(const std::string& s)
{
    return juce::String(juce::CharPointer_UTF8(s.data()), s.size());
}

juce::Rectangle<int> to_juce(const ui::Rect& r)
{
    return {r.x, r.y, r.w, r.h};
}

// One line of text through the image cache (ADR 0110).
void text(juce::Graphics& g, const juce::String& s, juce::Rectangle<int> r, juce::Colour c, float size,
          juce::Justification just = juce::Justification::centredLeft)
{
    g.setFont(theme::font(size));
    text_cache::draw(g, s, r, just, true, c);
}

// Widths are measured once per (string, size): measuring in paint is a cost
// of its own (0110).
int text_width(const juce::String& s, float size)
{
    static std::map<std::pair<juce::String, float>, int> widths;
    const auto key = std::make_pair(s, size);
    if (const auto it = widths.find(key); it != widths.end()) {
        return it->second;
    }
    if (widths.size() > 256) {
        widths.clear();
    }
    const int w = juce::roundToInt(juce::GlyphArrangement::getStringWidth(theme::font(size), s));
    widths.emplace(key, w);
    return w;
}

float display_scale(const juce::Component& c)
{
    if (const auto* d = juce::Desktop::getInstance().getDisplays().getDisplayForRect(c.getScreenBounds())) {
        return static_cast<float>(d->scale);
    }
    return 1.0f;
}

bool is_tab(ui::Handle h) noexcept
{
    return h == ui::Handle::start || h == ui::Handle::end || h == ui::Handle::loop_start || h == ui::Handle::loop_end;
}

} // namespace

ShapeComponent::ShapeComponent(ui::ViewModel& model)
    : model_(model), controls_(std::make_unique<ShapeControls>(model)), colour_(theme::track_colour(0))
{
    setOpaque(true);
    controls_->on_edit = [this](const engine::SamplerZone& zone) { edit_zone(zone); };
    controls_->on_load_into_b = [this] {
        if (on_load_into_b) {
            on_load_into_b();
        }
    };
    addAndMakeVisible(*controls_);
}

ShapeComponent::~ShapeComponent() = default;

void ShapeComponent::set_track_label(const juce::String& number, const juce::String& name, juce::Colour colour)
{
    if (number != number_ || name != name_ || colour != colour_) {
        number_ = number;
        name_ = name;
        colour_ = colour;
        repaint(to_juce(layout_.header));
    }
}

void ShapeComponent::set_demo_drag(ui::Handle handle)
{
    demo_drag_ = handle != ui::Handle::none;
    drag_ = {handle, engine::SoundSlot::a};
    repaint();
}

bool ShapeComponent::wave_ready(std::size_t strip) const noexcept
{
    return strip < waves_.size() && waves_[strip].image.isValid();
}

ui::Rect ShapeComponent::bounds_rect() const
{
    return {ui::shape::pad, 0, getWidth() - 2 * ui::shape::pad, getHeight()};
}

bool ShapeComponent::free_snap() const
{
    return drag_free_;
}

juce::Rectangle<int> ShapeComponent::strips_area() const
{
    const auto& first = layout_.strips[0];
    const auto& last = layout_.strips[layout_.strip_count - 1];
    return juce::Rectangle<int>(0, first.top_tabs.y, getWidth(), last.bottom_tabs.bottom() - first.top_tabs.y);
}

void ShapeComponent::resized()
{
    layout_ = ui::layout_shape(getWidth(), getHeight(), sounds_[1].present);
    controls_->setBounds(to_juce(layout_.controls));
    update_waves();
    repaint();
}

void ShapeComponent::set_zone(const engine::SamplerZone& zone, bool has_zone)
{
    zone_ = zone;
    has_zone_ = has_zone;
    sounds_[0] = ui::shape_sound(zone, engine::SoundSlot::a);
    sounds_[1] = ui::shape_sound(zone, engine::SoundSlot::b);
    const auto layout = ui::layout_shape(getWidth(), getHeight(), sounds_[1].present);
    if (!(layout == layout_)) {
        layout_ = layout;
        controls_->setBounds(to_juce(layout_.controls)); // B came or went
    }
    update_waves();
}

void ShapeComponent::update_waves()
{
    const float scale = display_scale(*this);
    for (std::size_t i = 0; i < waves_.size(); ++i) {
        auto& w = waves_[i];
        const auto& s = sounds_[i];
        if (!s.present || i >= layout_.strip_count) {
            w = {};
            continue;
        }
        const auto& rect = layout_.strips[i].wave;
        const int columns = std::max(1, juce::roundToInt(static_cast<float>(rect.w) * scale));
        const int rows = std::max(1, juce::roundToInt(static_cast<float>(rect.h) * scale));
        if (w.sound == s.wave.get() && w.columns == columns && w.image.isValid() && w.image.getHeight() == rows) {
            continue;
        }
        auto peaks = peaks_.get(s.wave, columns);
        if (peaks == nullptr) {
            if (w.sound != s.wave.get()) {
                w = {}; // another sound: nothing until its peaks come (a resize keeps the old image)
            }
            continue;
        }
        // Drawn once into an image (never from samples in paint): one column
        // a pixel, the min / max as a bar around the middle.
        juce::Image image(juce::Image::ARGB, columns, rows, true, juce::SoftwareImageType());
        {
            juce::Graphics ig(image);
            ig.setColour(theme::green);
            const float mid = static_cast<float>(rows) * 0.5f;
            const float amp = std::max(1.0f, mid - 1.0f);
            for (int x = 0; x < columns && x < static_cast<int>(peaks->peaks.size()); ++x) {
                const auto& p = peaks->peaks[static_cast<std::size_t>(x)];
                float y0 = mid - std::clamp(p.hi, -1.0f, 1.0f) * amp;
                float y1 = mid - std::clamp(p.lo, -1.0f, 1.0f) * amp;
                if (y1 - y0 < 1.0f) {
                    const float c = (y0 + y1) * 0.5f;
                    y0 = c - 0.5f;
                    y1 = c + 0.5f;
                }
                ig.fillRect(juce::Rectangle<float>(static_cast<float>(x), y0, 1.0f, y1 - y0));
            }
        }
        w.peaks = std::move(peaks);
        w.sound = s.wave.get();
        w.columns = columns;
        w.image = image;
        repaint(to_juce(layout_.strips[i].wave));
    }
}

void ShapeComponent::tick(std::uint32_t dirty, double)
{
    const auto& shape = model_.shape();
    const auto& state = model_.state();
    const bool dragging = drag_.handle != ui::Handle::none && !demo_drag_;
    // The zone: from the engine unless a drag is moving it here.
    if (!dragging && (shape.serial != serial_ || shape.track != track_)) {
        serial_ = shape.serial;
        track_ = shape.track;
        set_zone(shape.zone, shape.has_zone);
        repaint();
    } else if (!waves_[0].image.isValid() || (sounds_[1].present && !waves_[1].image.isValid())) {
        update_waves(); // the peaks may have come
    }
    // A drag's zone goes to the engine once per frame (it shapes the newest).
    if (pending_) {
        (void)model_.publish_zone(track_, *pending_);
        serial_ = model_.shape().serial;
        pending_.reset();
    }
    // Playheads (100 rounds a second while voices sound).
    if ((dirty & ui::dirty_playheads) != 0 || (dirty & ui::dirty_selection) != 0 || demo_drag_ ||
        state.playheads.count > 0 || !heads_[0].empty() || !heads_[1].empty()) {
        bool changed = false;
        for (std::size_t i = 0; i < heads_.size(); ++i) {
            auto heads = ui::playheads_of(state.playheads, state.selected,
                                          i == 0 ? engine::SoundSlot::a : engine::SoundSlot::b);
            if (heads != heads_[i]) {
                heads_[i] = std::move(heads);
                changed = true;
            }
        }
        if (changed) {
            repaint(strips_area());
        }
    }
    // The controls under the wave (issue #83): the zone as shown here, the
    // tape left of the notes sounding.
    controls_->update(zone_, has_zone_, track_ < ui::max_tracks ? track_ : state.selected, heads_[0]);
    // The header (the root of the sound the controls edit, the snap) and the
    // readout, on a change.
    const auto target = controls_->target();
    const auto& key = shape.keys[target == engine::SoundSlot::b ? 1 : 0];
    const auto snap_sound = drag_.slot == engine::SoundSlot::b && sounds_[1].present ? sounds_[1] : sounds_[0];
    juce::String header;
    header << number_ << name_ << colour_.toString() << str(ui::shape_root_text(zone_, shape.keys, target))
           << (key.analyzing ? "1" : "0") << str(ui::snap_text(snap_sound.snap, free_snap()))
           << (drag_.handle != ui::Handle::none ? "1" : "0");
    if (header != header_key_) {
        header_key_ = header;
        repaint(to_juce(layout_.header));
    }
    const auto readout = str(ui::shape_readout(zone_, sounds_, drag_, free_snap()));
    if (readout != readout_key_) {
        readout_key_ = readout;
        repaint(to_juce(layout_.readout));
    }
    // MIDI learn: the handles' tags.
    juce::String learn = learning() ? juce::String(learn_->target()) + "|" + juce::String(mapping_ != nullptr ? static_cast<int>(mapping_->bindings.size()) : 0) : juce::String();
    if (learn != learn_key_) {
        learn_key_ = learn;
        repaint(strips_area());
    }
}

void ShapeComponent::edit_zone(const engine::SamplerZone& zone)
{
    set_zone(zone, has_zone_);
    pending_ = zone; // published at the next tick (once per frame)
    repaint();
}

void ShapeComponent::set_learn(ui::LearnSession* learn) noexcept
{
    learn_ = learn;
    controls_->set_learn(learn);
}

void ShapeComponent::set_mapping(const engine::Mapping* mapping)
{
    mapping_ = mapping;
    controls_->set_mapping(mapping);
    learn_key_ = "?";
}

void ShapeComponent::perform(const engine::AppAction& action)
{
    const auto a = ui::parse_shape_action(action.name);
    if (!a || !has_zone_) {
        return;
    }
    if (a->handle != ui::Handle::none) {
        // A wave handle follows a CC across the whole sound, on its snap.
        if (action.continuous) {
            edit_zone(ui::set_shape_handle(zone_, a->handle, a->slot, action.value));
        }
        return;
    }
    controls_->perform(*a, action);
}

// ---------------------------------------------------------------------------
// Dragging

void ShapeComponent::pointer_down(const juce::MouseEvent& e)
{
    if (demo_drag_) {
        demo_drag_ = false;
        drag_ = {};
    }
    const auto hit = ui::hit_handle(layout_, sounds_, zone_.amp, e.x, e.y, bounds_rect());
    if (hit.handle == ui::Handle::none) {
        return;
    }
    if (learning()) {
        // MIDI learn (issue #83): a tap picks the handle; a CC then moves it.
        learn_->select(ui::shape_handle_action_name(hit.handle, hit.slot));
        learn_key_ = "?";
        return;
    }
    drag_ = hit;
    drag_free_ = e.mods.isShiftDown();
    const auto i = hit.slot == engine::SoundSlot::b ? 1u : 0u;
    const auto& s = sounds_[i];
    const auto& strip = layout_.strips[i];
    double hx = 0.0;
    double hy = static_cast<double>(e.y);
    switch (hit.handle) {
    case ui::Handle::start: hx = static_cast<double>(s.start); break;
    case ui::Handle::end: hx = static_cast<double>(s.end); break;
    case ui::Handle::loop_start: hx = static_cast<double>(s.loop_start); break;
    case ui::Handle::loop_end: hx = static_cast<double>(s.loop_end); break;
    default: {
        const auto g = ui::envelope_geometry(zone_.amp, sounds_[0], 2);
        const auto& p = hit.handle == ui::Handle::attack ? g.a : hit.handle == ui::Handle::decay ? g.d : g.r;
        // From the point itself (not the handle, which may be kept inside
        // the block), so the value moves from where it is.
        hx = p[0];
        hy = ui::level_y(strip.wave, p[1]);
        break;
    }
    }
    grab_dx_ = static_cast<double>(e.x) - ui::frame_x(strip.wave, s.frames, hx);
    grab_dy_ = static_cast<double>(e.y) - hy;
    repaint();
}

void ShapeComponent::drag_to(const juce::MouseEvent& e)
{
    if (drag_.handle == ui::Handle::none) {
        return;
    }
    const auto i = drag_.slot == engine::SoundSlot::b ? 1u : 0u;
    const auto& strip = layout_.strips[i];
    drag_free_ = e.mods.isShiftDown();
    const double frame = ui::x_frame(strip.wave, sounds_[i].frames, static_cast<double>(e.x) - grab_dx_);
    const double level = ui::y_level(layout_.strips[0].wave, static_cast<double>(e.y) - grab_dy_);
    auto zone = ui::drag_handle(zone_, drag_.slot, drag_.handle, frame, level, drag_free_);
    set_zone(zone, has_zone_);
    pending_ = std::move(zone);
    repaint();
}

void ShapeComponent::pointer_drag(const juce::MouseEvent& e)
{
    drag_to(e);
}

void ShapeComponent::pointer_up(const juce::MouseEvent& e, ui::PressGesture::Release release)
{
    if (drag_.handle == ui::Handle::none) {
        return;
    }
    if (release != ui::PressGesture::Release::tap) {
        drag_to(e);
    }
    if (pending_) {
        (void)model_.publish_zone(track_, *pending_);
        serial_ = model_.shape().serial;
        pending_.reset();
    }
    drag_ = {};
    drag_free_ = false;
    repaint();
}

// ---------------------------------------------------------------------------
// Painting

void ShapeComponent::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    theme::draw_frame(g, getLocalBounds(), theme::dim(theme::green));
    paint_header(g);
    for (std::size_t i = 0; i < layout_.strip_count; ++i) {
        paint_strip(g, i);
    }
    text(g, readout_key_, to_juce(layout_.readout), theme::green, 15.0f);
}

void ShapeComponent::paint_header(juce::Graphics& g) const
{
    auto h = to_juce(layout_.header);
    text(g, "SHAPE", h.removeFromLeft(80), theme::green, 18.0f);
    g.setColour(colour_);
    g.fillRect(h.removeFromLeft(6).withSizeKeepingCentre(6, 18));
    h.removeFromLeft(8);
    text(g, number_ + "  " + name_, h.removeFromLeft(std::min(h.getWidth(), 260)), colour_, 16.0f);
    // The snap, in a lavender box (0025); filled while dragging.
    const auto& s = drag_.slot == engine::SoundSlot::b && sounds_[1].present ? sounds_[1] : sounds_[0];
    if (s.present && s.shapeable) {
        const auto label = str(ui::snap_text(s.snap, free_snap()));
        const int w = text_width(label, 13.0f) + 14;
        const auto box = h.removeFromLeft(w).withSizeKeepingCentre(w, 22);
        const bool active = drag_.handle != ui::Handle::none && is_tab(drag_.handle);
        g.setColour(theme::lavender);
        if (active) {
            g.fillRect(box);
        } else {
            g.drawRect(box, 1);
        }
        text(g, label, box, active ? theme::background : theme::lavender, 13.0f, juce::Justification::centred);
    }
    // The root of the sound the controls edit: the engine's key, or the
    // zone's own for a sound without a source (issue #83).
    const auto target = controls_->target();
    const auto& keys = model_.shape().keys;
    const bool analyzing = keys[target == engine::SoundSlot::b ? 1 : 0].analyzing;
    juce::String root = str(ui::shape_root_text(zone_, keys, target));
    if (analyzing) {
        root << "  ANALYZING...";
    }
    text(g, root, h, analyzing ? theme::dim(theme::lavender) : theme::lavender, 15.0f,
         juce::Justification::centredRight);
}

void ShapeComponent::paint_strip(juce::Graphics& g, std::size_t i) const
{
    const auto& strip = layout_.strips[i];
    const auto& s = sounds_[i];
    const auto wave = to_juce(strip.wave);
    const auto bounds = bounds_rect();
    // The wave's frame: thin lines above and below (40%).
    g.setColour(theme::dim(theme::green));
    g.fillRect(wave.getX(), wave.getY(), wave.getWidth(), 1);
    g.fillRect(wave.getX(), wave.getBottom() - 1, wave.getWidth(), 1);
    if (!s.present) {
        text(g, i == 1 ? "B: EMPTY" : "NO SOUND", wave.reduced(8, 0), theme::dim(theme::lavender), 14.0f);
        return;
    }
    const auto xf = [&](double frame) { return static_cast<float>(ui::frame_x(strip.wave, s.frames, frame)); };
    const auto& w = waves_[i];
    if (w.image.isValid()) {
        g.setOpacity(1.0f);
        g.drawImage(w.image, wave.getX(), wave.getY(), wave.getWidth(), wave.getHeight(), 0, 0, w.image.getWidth(),
                    w.image.getHeight());
    } else {
        g.setColour(theme::dim(theme::green));
        g.fillRect(wave.getX(), wave.getCentreY(), wave.getWidth(), 1);
    }
    // Outside S..E at 40% (0025): the background at 60% over the wave.
    {
        g.setColour(theme::background.withAlpha(1.0f - theme::dim_alpha));
        const float xs = xf(static_cast<double>(s.start));
        const float xe = xf(static_cast<double>(s.end));
        const auto wf = wave.toFloat();
        if (xs > wf.getX()) {
            g.fillRect(juce::Rectangle<float>(wf.getX(), wf.getY(), xs - wf.getX(), wf.getHeight()));
        }
        if (xe < wf.getRight()) {
            g.fillRect(juce::Rectangle<float>(xe, wf.getY(), wf.getRight() - xe, wf.getHeight()));
        }
    }
    const bool dragging_here = drag_.handle != ui::Handle::none && (drag_.slot == engine::SoundSlot::b) == (i == 1);
    // Bar lines, only while dragging a tab with BAR snap.
    if (dragging_here && is_tab(drag_.handle) && s.snap == engine::TrimSnap::bar && !free_snap()) {
        g.setColour(theme::dim(theme::lavender));
        for (const double f : ui::bar_lines(s)) {
            g.fillRect(juce::Rectangle<float>(xf(f), static_cast<float>(wave.getY()), 1.0f,
                                              static_cast<float>(wave.getHeight())));
        }
    }
    // The loop: a solid bar under the wave.
    if (s.loop_on) {
        const float a = xf(static_cast<double>(s.loop_start));
        const float b = xf(static_cast<double>(s.loop_end));
        g.setColour(theme::green);
        g.fillRect(juce::Rectangle<float>(a, static_cast<float>(wave.getBottom() - ui::shape::loop_bar_h),
                                          std::max(1.0f, b - a), static_cast<float>(ui::shape::loop_bar_h)));
    }
    // A / B names, when both are there: under the wave, left, with the
    // sound's S and E (the readout line is A's).
    if (layout_.strip_count > 1) {
        juce::String name = i == 0 ? "A" : "B";
        name << "  S " << str(ui::time_text(static_cast<double>(s.start) / s.rate)) << "  E "
             << str(ui::time_text(static_cast<double>(s.end) / s.rate));
        text(g, name, to_juce(strip.bottom_tabs).withTrimmedLeft(4).withWidth(320), theme::lavender, 14.0f);
    }
    if (i == 0) {
        paint_envelope(g, strip);
    }
    // Playheads: a lavender line per sounding voice, its note tag and arrow.
    {
        const auto& heads = heads_[i];
        const int rows = std::max(1, (wave.getHeight() - 8) / (ui::shape::tag_h + 2));
        for (std::size_t k = 0; k < heads.size(); ++k) {
            const auto& h = heads[k];
            const float x = xf(ui::playhead_frame(s, h.position));
            if (x < static_cast<float>(wave.getX()) || x > static_cast<float>(wave.getRight())) {
                continue; // a live voice before its sound begins
            }
            g.setColour(theme::lavender);
            g.fillRect(juce::Rectangle<float>(x - 1.0f, static_cast<float>(wave.getY()), 2.0f,
                                              static_cast<float>(wave.getHeight())));
            const auto label = str(ui::playhead_tag(h));
            const int tw = text_width(label, 13.0f) + 10;
            const int ty = wave.getY() + 4 + static_cast<int>(k % static_cast<std::size_t>(rows)) * (ui::shape::tag_h + 2);
            int tx = juce::roundToInt(x) + 3;
            if (h.reverse || tx + tw > wave.getRight()) {
                tx = juce::roundToInt(x) - 3 - tw; // the tag on the side it heads to
            }
            const juce::Rectangle<int> tag(tx, ty, tw, ui::shape::tag_h);
            g.fillRect(tag);
            text(g, label, tag, theme::background, 13.0f, juce::Justification::centred);
        }
    }
    // Tabs: S and E above, L below; a line from the tab across the wave.
    const auto tab = [&](ui::Handle handle, double frame, bool top, const juce::String& letter) {
        const auto r = to_juce(ui::tab_rect(strip, s.frames, frame, top, bounds));
        const float x = xf(frame);
        const bool active = dragging_here && drag_.handle == handle;
        const auto ink = s.shapeable ? theme::green : theme::dim(theme::green);
        g.setColour(ink);
        const float y0 = top ? static_cast<float>(strip.top_tabs.bottom()) : static_cast<float>(wave.getY());
        const float y1 = top ? static_cast<float>(wave.getBottom()) : static_cast<float>(strip.bottom_tabs.y);
        g.fillRect(juce::Rectangle<float>(x - 1.0f, y0, 2.0f, y1 - y0));
        if (active) {
            g.fillRect(r);
        } else {
            g.setColour(theme::background);
            g.fillRect(r);
            g.setColour(ink);
            g.drawRect(r, 1);
        }
        text(g, letter, r, active ? theme::background : ink, 18.0f, juce::Justification::centred);
        if (learning()) {
            paint_learn_tag(g, r, ui::shape_handle_action_name(handle, i == 1 ? engine::SoundSlot::b : engine::SoundSlot::a));
        }
    };
    tab(ui::Handle::start, static_cast<double>(s.start), true, "S");
    tab(ui::Handle::end, static_cast<double>(s.end), true, "E");
    if (s.loop_on) {
        tab(ui::Handle::loop_start, static_cast<double>(s.loop_start), false, "L");
        tab(ui::Handle::loop_end, static_cast<double>(s.loop_end), false, "L");
    }
}

void ShapeComponent::paint_envelope(juce::Graphics& g, const ui::WaveStripLayout& strip) const
{
    const auto& s = sounds_[0];
    const auto geo = ui::envelope_geometry(zone_.amp, s);
    const auto pt = [&](const std::array<double, 2>& p) {
        return juce::Point<float>(static_cast<float>(ui::frame_x(strip.wave, s.frames, p[0])),
                                  static_cast<float>(ui::level_y(strip.wave, p[1])));
    };
    {
        juce::Graphics::ScopedSaveState save(g);
        g.reduceClipRegion(to_juce(strip.wave));
        juce::Path path;
        for (std::size_t k = 0; k < geo.points.size(); ++k) {
            const auto p = pt(geo.points[k]);
            if (k == 0) {
                path.startNewSubPath(p);
            } else {
                path.lineTo(p);
            }
        }
        g.setColour(theme::lavender);
        g.strokePath(path, juce::PathStrokeType(2.0f));
    }
    const auto handle = [&](const std::array<double, 2>& p, ui::Handle h, const char* letter) {
        const auto c = ui::envelope_handle_centre(strip.wave, s.frames, p, bounds_rect());
        const int r = ui::shape::env_handle / 2;
        const juce::Rectangle<int> box(c[0] - r, c[1] - r, ui::shape::env_handle, ui::shape::env_handle);
        const bool active = drag_.handle == h;
        if (active) {
            g.setColour(theme::lavender);
            g.fillRect(box);
        } else {
            g.setColour(theme::background);
            g.fillRect(box);
            g.setColour(theme::lavender);
            g.drawRect(box, 1);
        }
        text(g, letter, box, active ? theme::background : theme::lavender, 14.0f, juce::Justification::centred);
        if (learning()) {
            paint_learn_tag(g, box, ui::shape_handle_action_name(h, engine::SoundSlot::a), true);
        }
    };
    // A last, on top: where handles meet (a short attack, no decay) a press
    // grabs A first.
    handle(geo.r, ui::Handle::release, "R");
    handle(geo.d, ui::Handle::decay, "D");
    handle(geo.a, ui::Handle::attack, "A");
}

} // namespace pun::app

namespace pun::app {

void ShapeComponent::paint_learn_tag(juce::Graphics& g, juce::Rectangle<int> r, const std::string& action,
                                     bool below) const
{
    // While learning (issue #83): a lavender frame on the handle waiting for a
    // MIDI control, and its tag (or "+") in a box under it.
    juce::String tag;
    if (mapping_ != nullptr) {
        if (const auto t = ui::learned_tag(*mapping_, action)) {
            tag = str(*t);
        }
    }
    g.setColour(theme::lavender);
    if (learn_->target() == action) {
        g.drawRect(r, 3);
    }
    const juce::String label = tag.isNotEmpty() ? tag : juce::String("+");
    // Inside a tab at its bottom; under an envelope handle (its letter stays readable).
    const juce::Rectangle<int> box(r.getX(), below ? r.getBottom() + 1 : r.getBottom() - 13,
                                   std::max(r.getWidth(), 7 * label.length() + 6), 13);
    if (tag.isNotEmpty()) {
        g.fillRect(box);
    } else {
        g.setColour(theme::background);
        g.fillRect(box);
        g.setColour(theme::lavender);
        g.drawRect(box, 1);
    }
    g.setFont(theme::font(10.0f));
    text_cache::draw(g, label, box, juce::Justification::centred, false,
                     tag.isNotEmpty() ? theme::background : theme::lavender);
}

} // namespace pun::app
