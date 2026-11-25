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

// The learn tag at a part's bottom right, and the 3 px frame of the one
// waiting for a MIDI control (as MASTER's, 0052).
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
        theme::dashed_frame(g, box.toFloat(), 2.0f, 2.0f);
    }
    text_cache::draw(g, label, box, juce::Justification::centred, false,
                     tag.isNotEmpty() ? theme::background : theme::lavender);
}

// The trace: a 2 px polyline of filled rectangles (integer geometry, no
// path), each spanning from the point before to this one.
void draw_trace(juce::Graphics& g, const ui::ModTrace& trace, juce::Rectangle<int> box, juce::Colour c)
{
    const auto pts = ui::trace_points(trace, box.getWidth(), box.getHeight() - 1);
    g.setColour(c);
    for (std::size_t i = 0; i < pts.size(); ++i) {
        const auto& p = pts[i];
        const auto& q = i == 0 ? p : pts[i - 1];
        const int x0 = i == 0 ? p.x : q.x;
        const int x1 = std::max(p.x, x0 + 1);
        const int y0 = std::min(p.y, q.y);
        const int y1 = std::max(p.y, q.y) + 2;
        g.fillRect(box.getX() + x0, box.getY() + y0, x1 - x0 + 1, y1 - y0);
    }
}

std::string action(ui::ModAction::Kind kind, std::size_t m)
{
    return ui::mod_action_name({kind, m});
}

} // namespace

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
    for (int k = 0; k < 4; ++k) {
        fixed_[static_cast<std::size_t>(k)] = std::make_unique<ModPart>(*this, static_cast<Kind>(k + 1));
        addChildComponent(*fixed_[static_cast<std::size_t>(k)]);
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
    place(part(Kind::editor), layout_.editor, true);
    build_hits();
    apply_learn_mode();
    repaint();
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
    case Kind::editor: {
        const auto m = ui_.selected();
        const auto& s = v.settings[m];
        k << static_cast<int>(m) << static_cast<int>(s.type) << (s.on ? 1 : 0) << static_cast<int>(v.targets[m]) << "|"
          << str(ui::modulator_summary(s));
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
    case Kind::info:
    case Kind::editor: break;
    }
    after_change();
}

void ModulatorsComponent::perform(const ui::ModAction& action, const engine::AppAction& app)
{
    if (app.pressed && !app.continuous) {
        (void)ui::perform_mod_action(model_, ui_, action);
    }
    if (isVisible()) {
        after_change();
    }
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
    for (auto* c : getChildren()) {
        c->setInterceptsMouseClicks(!learn, !learn);
    }
    part(Kind::info).setInterceptsMouseClicks(false, false);
    part(Kind::editor).setInterceptsMouseClicks(false, false);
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
    for (const auto& h : hits_) {
        learn_box(g, to_juce(h.rect), learn_tag(h.action), learn_->target() == h.action);
    }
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

    // The ON square (its zone: the top left 44 px).
    const juce::Rectangle<int> square(12, 12, 20, 20);
    g.setColour(ink);
    if (s.on) {
        g.fillRect(square);
    } else {
        g.drawRect(square, 1);
    }
    // Number and type.
    const int zone = ui::mods::zone;
    g.setFont(theme::font(16.0f));
    text_cache::draw(g, name, juce::Rectangle<int>(zone, 5, r.getWidth() - 2 * zone, 19), juce::Justification::centredLeft,
                     false, ink);
    g.setFont(theme::font(11.0f));
    text_cache::draw_fitted(g, type, juce::Rectangle<int>(zone, 24, r.getWidth() - 2 * zone, 14),
                            juce::Justification::centredLeft, 1, 0.6f, ink);
    // ASN with its target count (the top right 44 px).
    {
        const juce::Rectangle<int> asn(r.getWidth() - zone + 4, 4, zone - 8, zone - 8);
        g.setColour(ink);
        g.drawRect(asn, 1);
        g.setFont(theme::font(9.0f));
        text_cache::draw(g, "ASN", asn.withHeight(13).translated(0, 2), juce::Justification::centred, false, ink);
        g.setFont(theme::font(15.0f));
        text_cache::draw(g, targets, asn.withTrimmedTop(14), juce::Justification::centred, false, ink);
    }
    // The key settings.
    g.setFont(theme::font(11.0f));
    text_cache::draw_fitted(g, str(ui::modulator_summary(s)), juce::Rectangle<int>(6, zone + 2, r.getWidth() - 12, 14),
                            juce::Justification::centredLeft, 1, 0.6f, ink);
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
    case Kind::editor: {
        // The editor's place (#121): the selected modulator's head.
        theme::draw_frame(g, r, dimv);
        auto a = r.reduced(10, 8);
        const auto m = ui_.selected();
        const auto& s = v.settings[m];
        const bool typed = s.type != ModType::none;
        g.setFont(theme::font(18.0f));
        text_cache::draw_fitted(g, str(ui::mod_slot_name(m)) + dot_j() + (typed ? str(ui::mod_type_name(s.type)) : "EMPTY"),
                                a.removeFromTop(24), juce::Justification::centredLeft, 1, 0.6f, typed && s.on ? lav : dimv);
        g.setFont(theme::font(12.0f));
        const juce::String line = typed ? str(ui::modulator_summary(s)) + dot_j() +
                                              (v.targets[m] == 1 ? juce::String("1 TARGET")
                                                                 : juce::String(static_cast<int>(v.targets[m])) + " TARGETS") +
                                              (s.on ? juce::String() : dot_j() + "OFF")
                                        : "TAP + " + str(ui::mod_slot_name(m)) + " TO ADD AN LFO";
        text_cache::draw_fitted(g, line, a.removeFromTop(18), juce::Justification::centredLeft, 1, 0.6f, lav);
        g.setFont(theme::font(10.0f));
        text_cache::draw_fitted(g, "THE EDITOR IS NOT BUILT YET" + dot_j() + "ITS CONTROLS AND TARGETS COME HERE",
                                a.removeFromBottom(14), juce::Justification::centredLeft, 1, 0.6f, dimv);
        break;
    }
    }
}

} // namespace pun::app
