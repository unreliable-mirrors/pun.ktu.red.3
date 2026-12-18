// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "SpeechPanel.h"

#include "ShapeControls.h"
#include "SpeechKit.h"
#include "TextCache.h"
#include "Theme.h"
#include "UiClock.h"

#include <algorithm>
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

constexpr float syllable_font = 18.0f;

} // namespace

// ---------------------------------------------------------------------------
// PitchLineView (issue #421, ADR 0434)

PitchLineView::PitchLineView()
{
    setOpaque(true);
    setInterceptsMouseClicks(false, false);
}

void PitchLineView::show(const ui::PitchLine& line)
{
    if (!(line == line_)) {
        line_ = line;
        repaint();
    }
}

void PitchLineView::paint(juce::Graphics& g)
{
    using namespace ui::pitch_line;
    g.fillAll(theme::background);
    const auto r = getLocalBounds();
    // ROBOT (issue #430, ADR 0434): the whole line dimmed, as the dimmed
    // groups, and no consonant box (EARLY does nothing there).
    const bool flat = line_.flat;
    const auto green = flat ? theme::dim(theme::green) : theme::green;
    const auto beat = flat ? theme::dim(theme::lavender) : theme::lavender;
    // Its frame: a line over and under; the note dashed across the middle
    // (in ROBOT the flat line is the note: no dashes under it).
    g.setColour(theme::dim(theme::green));
    g.fillRect(r.getX(), r.getY(), r.getWidth(), 1);
    g.fillRect(r.getX(), r.getBottom() - 1, r.getWidth(), 1);
    const float mid = static_cast<float>(r.getCentreY());
    for (int x = r.getX(); x < r.getRight() && !flat; x += 12) {
        g.fillRect(x, juce::roundToInt(mid), 6, 1);
    }
    const double span = before_seconds + after_seconds;
    const auto x_of = [&](double t) {
        return static_cast<float>(r.getX()) + static_cast<float>((t + before_seconds) / span) * static_cast<float>(r.getWidth());
    };
    // Clear of the labels over it and the consonant's band under it.
    const float half = std::max(8.0f, static_cast<float>(r.getHeight()) * 0.5f - 26.0f);
    const auto y_of = [&](float cents) {
        return mid - std::clamp(cents / static_cast<float>(range_cents), -1.0f, 1.0f) * half;
    };
    // EARLY's onset consonant, in a band at the foot: ahead of the note on
    // when EARLY is up, from it (dim) when not.
    if (ui::pitch_line_has_consonant(line_)) {
        const auto [c0, c1] = ui::pitch_line_consonant(line_);
        const auto box_ink = line_.early > 0.0 ? theme::lavender : theme::dim(theme::lavender);
        const juce::Rectangle<float> box(x_of(c0), static_cast<float>(r.getBottom()) - 24.0f, x_of(c1) - x_of(c0),
                                         18.0f);
        g.setColour(box_ink);
        g.drawRect(box, 1.5f);
        g.setFont(theme::font(11.0f));
        text_cache::draw_fitted(g, "CONSONANT", box.toNearestInt().reduced(3, 0), juce::Justification::centred, 1,
                                0.6f, box_ink);
    }
    // The note on: the beat.
    const float on = x_of(0.0);
    g.setColour(beat);
    g.fillRect(juce::Rectangle<float>(on - 1.0f, static_cast<float>(r.getY()) + 4.0f, 2.0f,
                                      static_cast<float>(r.getHeight()) - 8.0f));
    // The pitch from the note on.
    if (!line_.cents.empty()) {
        juce::Path p;
        for (std::size_t i = 0; i < line_.cents.size(); ++i) {
            const float x = x_of(static_cast<double>(i) * step_seconds);
            const float y = y_of(line_.cents[i]);
            if (i == 0) {
                p.startNewSubPath(x, y);
            } else {
                p.lineTo(x, y);
            }
        }
        g.setColour(green);
        g.strokePath(p, juce::PathStrokeType(flat ? 1.5f : 2.5f));
    }
    // What it is, and what MODE makes of it.
    g.setFont(theme::font(12.0f));
    const auto labels = r.reduced(6, 4);
    text_cache::draw(g, "PITCH LINE  ONE HELD NOTE", labels.withHeight(14), juce::Justification::topLeft, true,
                     theme::dim(theme::lavender));
    text_cache::draw(g, flat ? "ROBOT: THE CARRIER SETS THE PITCH"
                         : line_.world ? "WORLD: THE VOICE IS MADE AGAIN ON THIS LINE" // issue #420
                                       : "TUNE: THE VOICE IS SHIFTED ONTO THIS LINE",
                     labels.withHeight(14), juce::Justification::topRight, true, theme::dim(theme::lavender));
    text_cache::draw(g, "NOTE ON", labels.withTrimmedLeft(juce::roundToInt(on) - labels.getX() + 6).withTrimmedTop(16).withHeight(14),
                     juce::Justification::topLeft, true, beat);
}

// ---------------------------------------------------------------------------
// SyllablesView

SyllablesView::SyllablesView()
{
    setInterceptsMouseClicks(false, false);
}

void SyllablesView::show(std::shared_ptr<const engine::SpeechAudio> speech, std::vector<std::size_t> sounding, bool old,
                         std::string_view language)
{
    const bool other = speech != speech_;
    if (!other && sounding == sounding_ && old == old_) {
        return;
    }
    if (other) {
        speech_ = std::move(speech);
        texts_.clear();
        widths_.clear();
        words_.clear();
        show_ = 0;
        if (speech_ != nullptr) {
            const auto font = theme::font(syllable_font);
            for (const auto& label : ui::syllable_labels(speech_->syllables(), language)) {
                texts_.push_back(str(label));
                widths_.push_back(juce::roundToInt(text_cache::width(font, texts_.back())) + 14);
                words_.push_back(speech_->syllables()[words_.size()].word);
            }
        }
    }
    sounding_ = std::move(sounding);
    old_ = old;
    const std::size_t show = sounding_.empty() ? show_ : sounding_.back();
    if (other || show != show_) {
        show_ = show;
        arrange();
    }
    repaint();
}

void SyllablesView::arrange()
{
    row_ = ui::layout_syllables({0, 0, getWidth() - 44, getHeight()}, widths_, words_, show_); // the page's number at the right
}

void SyllablesView::resized()
{
    arrange();
}

void SyllablesView::paint(juce::Graphics& g)
{
    g.setFont(theme::font(syllable_font));
    for (std::size_t k = 0; k < row_.boxes.size(); ++k) {
        const std::size_t i = row_.first + k;
        const auto r = to_juce(row_.boxes[k]);
        const bool on = !old_ && std::binary_search(sounding_.begin(), sounding_.end(), i);
        const auto ink = old_ ? theme::dim(theme::green) : on ? theme::lavender : theme::green;
        g.setColour(ink);
        if (on) {
            g.fillRect(r);
        } else {
            g.drawRect(r.withTrimmedRight(-1), 1); // a word's boxes share their lines
        }
        text_cache::draw_fitted(g, texts_[i], r.reduced(3, 0), juce::Justification::centred, 1, 0.6f,
                                on ? theme::background : ink);
    }
    if (row_.pages > 1) {
        g.setFont(theme::font(13.0f));
        text_cache::draw(g, juce::String(row_.page + 1) + "/" + juce::String(row_.pages),
                         getLocalBounds().removeFromRight(40).withHeight(ui::speech_panel::syllable_h),
                         juce::Justification::centredRight, false, theme::dim(theme::lavender));
    }
}

// ---------------------------------------------------------------------------
// PickListView

PickListView::PickListView()
{
    setOpaque(true);
    for (auto* b : {&up_, &down_, &close_}) {
        b->set_colour(theme::green);
        addAndMakeVisible(*b);
    }
    up_.on_tap = [this] {
        list_.turn(-1);
        refresh();
    };
    down_.on_tap = [this] {
        list_.turn(1);
        refresh();
    };
    const auto leave = [this] {
        if (on_close) {
            on_close();
        }
    };
    close_.on_tap = leave;
    extra_.set_colour(theme::green);
    extra_.on_tap = [this] {
        if (on_extra) {
            on_extra();
        }
    };
    addChildComponent(extra_);
    search_.on_leave = leave;
    search_.set_hint("TYPE TO SEARCH");
    search_.on_typed = [this] {
        list_.search(search_.getText().toStdString());
        refresh();
    };
    addAndMakeVisible(search_);
}

void PickListView::open(const juce::String& title, std::vector<ui::PickItem> items, const std::string& chosen,
                        const juce::String& empty, const juce::String& extra)
{
    title_ = title;
    if (extra != extra_.text() || extra.isNotEmpty() != extra_.isVisible()) {
        extra_.set_text(extra);
        extra_.setVisible(extra.isNotEmpty());
        resized(); // the search field's width
    }
    empty_ = items.empty() ? empty : juce::String();
    search_.show({});
    search_.setVisible(items.size() > 12);
    list_.open(std::move(items), chosen);
    list_.set_cells(layout_.cells.size());
    refresh();
    setVisible(true);
    toFront(false);
}

void PickListView::close()
{
    setVisible(false);
}

void PickListView::refresh()
{
    for (std::size_t i = 0; i < cells_.size(); ++i) {
        const auto* item = list_.at(i);
        auto& c = *cells_[i];
        c.setVisible(item != nullptr);
        if (item != nullptr) {
            c.set_text(str(item->name));
            c.set_detail(str(ui::pick_detail(*item))); // issue #407: and its pitch range
            c.set_selected(item->id == list_.chosen());
            c.set_unavailable(str(item->unavailable)); // issue #396: listed, can't be chosen
        }
    }
    const bool pages = list_.pages() > 1;
    up_.setVisible(pages);
    down_.setVisible(pages);
    up_.set_unavailable(list_.page() > 0 ? "" : "FIRST");
    down_.set_unavailable(list_.page() + 1 < list_.pages() ? "" : "LAST");
    repaint();
}

void PickListView::resized()
{
    const int pad = ui::shape::pad;
    layout_ = ui::layout_pick_list({pad, pad, std::max(0, getWidth() - 2 * pad), std::max(0, getHeight() - 2 * pad)},
                                   extra_.text().isNotEmpty());
    extra_.setBounds(to_juce(layout_.extra));
    search_.setBounds(to_juce(layout_.search));
    up_.setBounds(to_juce(layout_.up));
    down_.setBounds(to_juce(layout_.down));
    close_.setBounds(to_juce(layout_.close));
    while (cells_.size() > layout_.cells.size()) {
        cells_.pop_back();
    }
    while (cells_.size() < layout_.cells.size()) {
        const std::size_t i = cells_.size();
        auto c = std::make_unique<TapButton>("");
        c->set_colour(theme::green);
        c->on_tap = [this, i] {
            if (const auto* item = list_.at(i); item != nullptr && on_pick) {
                on_pick(std::string(item->id)); // a copy: the list may close
            }
        };
        addChildComponent(*c);
        cells_.push_back(std::move(c));
    }
    for (std::size_t i = 0; i < cells_.size(); ++i) {
        cells_[i]->setBounds(to_juce(layout_.cells[i]));
    }
    list_.set_cells(layout_.cells.size());
    refresh();
}

void PickListView::mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails& wheel)
{
    if (wheel.deltaY != 0.0f) {
        list_.turn(wheel.deltaY > 0.0f ? -1 : 1);
        refresh();
    }
}

void PickListView::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    g.setFont(theme::font(18.0f));
    text_cache::draw(g, title_, to_juce(layout_.title), juce::Justification::centredLeft, true, theme::lavender);
    const juce::String none = empty_.isNotEmpty() ? empty_ : list_.found() == 0 ? juce::String("NOTHING LIKE THAT") : juce::String();
    if (none.isNotEmpty() && !layout_.cells.empty()) {
        text_cache::draw(g, none, to_juce(layout_.cells.front()).withWidth(getWidth()), juce::Justification::centredLeft,
                         true, theme::dim(theme::lavender));
    }
}

// ---------------------------------------------------------------------------
// SpeechPanel

SpeechPanel::SpeechPanel()
{
    setOpaque(true);
    text_.set_hint("TAP AND TYPE THE WORDS");
    addAndMakeVisible(text_);
    for (auto* b : {&voice_, &language_, &undo_}) {
        b->set_colour(theme::green);
        addAndMakeVisible(*b);
    }
    voice_.set_detail("VOICE");
    language_.set_detail("LANGUAGE");
    undo_.set_detail("THE SOUND BEFORE");
    addAndMakeVisible(syllables_);
    addChildComponent(pitch_); // over the syllables' place, under the boxes (issue #421)
}

void SpeechPanel::place_pitch_line()
{
    // Under the boxes in use (at least one row's room kept for them).
    int used = layout_.syllables.y + ui::speech_panel::syllable_h;
    for (const auto& b : syllables_.row().boxes) {
        used = std::max(used, layout_.syllables.y + b.bottom());
    }
    const auto r = to_juce(ui::layout_pitch_line(layout_.syllables, used));
    if (r != pitch_.getBounds()) {
        pitch_.setBounds(r);
    }
    pitch_.setVisible(!r.isEmpty());
}

void SpeechPanel::set_keys_host(juce::Component* host)
{
    if (host == keys_host_) {
        return;
    }
    keys_host_ = host;
    for (auto* b : {&voice_, &language_, &undo_}) {
        if (host != nullptr) {
            host->addChildComponent(*b);
        } else {
            addAndMakeVisible(*b);
        }
        // Outside, a tap while learning picks it (SpeechEditor's on_tap).
        b->setInterceptsMouseClicks(host != nullptr || !learning_, host != nullptr || !learning_);
    }
    resized();
}

void SpeechPanel::set_learn(ui::LearnSession* learn, const engine::Mapping* mapping)
{
    const bool on = learn != nullptr && learn->on();
    learn_ = learn;
    mapping_ = mapping;
    if (on != learning_) {
        learning_ = on;
        text_.setInterceptsMouseClicks(!on, !on);
        if (keys_host_ == nullptr) {
            for (auto* b : {&voice_, &language_, &undo_}) {
                b->setInterceptsMouseClicks(!on, !on);
            }
        }
    }
    juce::String key;
    if (on) {
        key << str(learn->marked()) << "|" << (mapping != nullptr ? static_cast<int>(mapping->bindings.size()) : 0);
    }
    if (key != learn_key_) {
        learn_key_ = key;
        repaint();
    }
}

void SpeechPanel::show(const View& view, double now_ms)
{
    voice_.set_text(view.voice);
    language_.set_text(view.language);
    if (view.undo != view_.undo) {
        view_.undo = view.undo;
        resized();
    }
    const int step = view.line.kind == ui::SpeechLine::Kind::busy ? static_cast<int>(now_ms / 150.0) % 4 : 0;
    if (!(view.line == view_.line) || step != busy_step_ || view.name != view_.name) {
        repaint(to_juce(layout_.line));
    }
    busy_step_ = step;
    view_ = view;
    pitch_.show(view.pitch);
    place_pitch_line();
}

void SpeechPanel::resized()
{
    layout_ = ui::layout_speech_panel({0, 0, getWidth(), getHeight()}, view_.undo, keys_host_ == nullptr);
    text_.setBounds(to_juce(layout_.text));
    if (keys_host_ == nullptr) {
        voice_.setBounds(to_juce(layout_.voice));
        language_.setBounds(to_juce(layout_.language));
        undo_.setBounds(to_juce(layout_.undo));
        undo_.setVisible(!layout_.undo.empty());
    }
    syllables_.setBounds(to_juce(layout_.syllables));
    place_pitch_line();
}

void SpeechPanel::paint(juce::Graphics& g)
{
    using Kind = ui::SpeechLine::Kind;
    g.fillAll(theme::background);
    auto r = to_juce(layout_.line);
    g.setFont(theme::font(15.0f));
    if (view_.name.isNotEmpty()) {
        text_cache::draw(g, view_.name, r.removeFromLeft(20), juce::Justification::centredLeft, false, theme::green);
    }
    if (view_.line.kind == Kind::busy) {
        // The mark that it goes on: four blocks, one lit after the other.
        for (int i = 0; i < 4; ++i) {
            g.setColour(i == busy_step_ ? theme::lavender : theme::dim(theme::lavender));
            g.fillRect(r.getX() + i * 12, r.getCentreY() - 4, 8, 8);
        }
        r.removeFromLeft(56);
    }
    const auto ink = view_.line.kind == Kind::error  ? theme::alarm
                     : view_.line.kind == Kind::info ? theme::dim(theme::lavender)
                                                     : theme::lavender;
    text_cache::draw(g, str(view_.line.text), r, juce::Justification::centredLeft, true, ink);
}

namespace {

struct LearnPart {
    ui::Rect ui::SpeechPanelLayout::* rect;
    std::string_view action;
};
constexpr LearnPart learn_parts[] = {
    {&ui::SpeechPanelLayout::voice, ui::shape_speech_voice_action},
    {&ui::SpeechPanelLayout::language, ui::shape_speech_language_action},
    {&ui::SpeechPanelLayout::undo, ui::shape_speech_undo_action},
};

} // namespace

void SpeechPanel::paintOverChildren(juce::Graphics& g)
{
    if (!learning_) {
        return;
    }
    for (const auto& part : learn_parts) {
        const auto& r = layout_.*part.rect;
        if (!r.empty()) {
            const std::string action(part.action);
            const auto tag = mapping_ != nullptr ? ui::learned_tag(*mapping_, action) : std::nullopt;
            ShapeControls::learn_box(g, to_juce(r), tag ? str(*tag) : juce::String(), learn_->marked() == action);
        }
    }
}

void SpeechPanel::mouseDown(const juce::MouseEvent& e)
{
    if (!learning_) {
        return;
    }
    for (const auto& part : learn_parts) {
        if (to_juce(layout_.*part.rect).contains(e.getPosition())) {
            learn_->select(part.action);
        }
    }
}

// ---------------------------------------------------------------------------
// SpeechEditor

SpeechEditor::SpeechEditor(ui::ViewModel& model) : model_(model)
{
    setInterceptsMouseClicks(false, true);
    for (std::size_t i = 0; i < panels_.size(); ++i) {
        const auto slot = i == 1 ? engine::SoundSlot::b : engine::SoundSlot::a;
        auto& p = panels_[i];
        addChildComponent(p);
        p.text().on_typed = [this, i] { typed(i); };
        p.text().on_leave = [this] { give_focus_back(); };
        p.text().on_left = [this, i] {
            typed(i);
            publish_text();
        };
        // Issue #444: in SOURCE's cells, a tap while learning picks the key.
        const auto learnt = [this](std::string_view action) {
            if (learn_ == nullptr || !learn_->on()) {
                return false;
            }
            learn_->select(action);
            repaint();
            return true;
        };
        p.voice().on_tap = [this, slot, learnt] {
            if (!learnt(ui::shape_speech_voice_action)) {
                open_list(Picking::voice, slot);
            }
        };
        p.language().on_tap = [this, slot, learnt] {
            if (!learnt(ui::shape_speech_language_action)) {
                open_list(Picking::language, slot);
            }
        };
        p.undo().on_tap = [this, slot, learnt] {
            if (!learnt(ui::shape_speech_undo_action)) {
                undo(slot);
            }
        };
        p.set_keys_host(this);
    }
    list_.on_close = [this] { close_list(); };
    list_.on_extra = [this] { // issue #394: GET VOICES...
        close_list();
        if (on_get_voices) {
            on_get_voices();
        }
    };
    list_.on_pick = [this](const std::string& id) {
        const auto slot = picking_for_;
        if (picking_ == Picking::voice) {
            set_voice(slot, id);
        } else {
            (void)model_.edit_speech(track_, slot, [&](engine::SpeechSettings& s) { s.language = id; });
        }
        close_list();
    };
    addChildComponent(list_);
}

SpeechEditor::~SpeechEditor() = default;

void SpeechEditor::set_speech(const ui::SpeechWork* work, std::vector<ui::PickItem> voices,
                              std::vector<ui::PickItem> languages)
{
    work_ = work;
    voices_ = std::move(voices);
    languages_ = std::move(languages);
}

void SpeechEditor::place(const std::array<ui::Rect, 2>& areas, const Keys& keys)
{
    for (std::size_t i = 0; i < panels_.size(); ++i) {
        auto& p = panels_[i];
        const bool show = !areas[i].empty();
        if (!show && p.text().hasKeyboardFocus(true)) {
            give_focus_back(); // the sound is another now
        }
        p.setBounds(to_juce(areas[i]));
        p.setVisible(show);
    }
    if (!(keys.voice == keys_.voice && keys.language == keys_.language && keys.undo == keys_.undo &&
          keys.slot == keys_.slot)) {
        repaint(to_juce(keys_.voice).getUnion(to_juce(keys_.language)).getUnion(to_juce(keys_.undo)));
        keys_ = keys;
        repaint(to_juce(keys_.voice).getUnion(to_juce(keys_.language)).getUnion(to_juce(keys_.undo)));
    }
    show_keys();
}

void SpeechEditor::show_keys()
{
    // Issue #444 (ADR 0466): the edited SPEECH sound's keys, under their
    // label lines in SOURCE; the other sound's hidden.
    const auto under_label = [](const ui::Rect& r) { return to_juce(r).withTrimmedTop(ui::shape_ctl::label_h); };
    for (std::size_t i = 0; i < panels_.size(); ++i) {
        auto& p = panels_[i];
        const bool mine = (i == 1) == (keys_.slot == engine::SoundSlot::b) && p.isVisible();
        p.voice().setBounds(under_label(keys_.voice));
        p.language().setBounds(under_label(keys_.language));
        p.undo().setBounds(under_label(keys_.undo));
        p.voice().setVisible(mine && !keys_.voice.empty());
        p.language().setVisible(mine && !keys_.language.empty());
        p.undo().setVisible(mine && !keys_.undo.empty() && p.view().undo);
    }
}

void SpeechEditor::paint(juce::Graphics& g)
{
    // The keys' label lines (they stand in SHAPE's SOURCE zone).
    if (keys_.voice.empty() || !panels_[keys_.slot == engine::SoundSlot::b ? 1 : 0].isVisible()) {
        return;
    }
    g.setFont(theme::font(14.0f));
    const auto label = [&](const ui::Rect& r, const char* text) {
        text_cache::draw(g, text, to_juce(r).withHeight(ui::shape_ctl::label_h), juce::Justification::centredLeft, true,
                         theme::green);
    };
    label(keys_.voice, "Voice");
    label(keys_.language, "Language");
    if (panels_[keys_.slot == engine::SoundSlot::b ? 1 : 0].view().undo) {
        label(keys_.undo, "Words");
    }
}

void SpeechEditor::paintOverChildren(juce::Graphics& g)
{
    if (learn_ == nullptr || !learn_->on()) {
        return;
    }
    auto& p = panels_[keys_.slot == engine::SoundSlot::b ? 1 : 0];
    const std::array<std::pair<const TapButton*, std::string_view>, 3> keys{
        {{&p.voice(), ui::shape_speech_voice_action},
         {&p.language(), ui::shape_speech_language_action},
         {&p.undo(), ui::shape_speech_undo_action}}};
    for (const auto& [b, action] : keys) {
        if (!b->isVisible()) {
            continue;
        }
        const std::string name(action);
        const auto tag = mapping_ != nullptr ? ui::learned_tag(*mapping_, name) : std::nullopt;
        ShapeControls::learn_box(g, b->getBounds(), tag ? str(*tag) : juce::String(), learn_->marked() == name);
    }
}

void SpeechEditor::resized()
{
    list_.setBounds(getLocalBounds());
}

void SpeechEditor::give_focus_back()
{
    if (return_focus) {
        return_focus();
    }
}

void SpeechEditor::typed(std::size_t i)
{
    // What the field says against what is published (or waits to be).
    const auto slot = i == 1 ? engine::SoundSlot::b : engine::SoundSlot::a;
    const auto* speech = engine::speech_of(zone_, slot);
    if (speech == nullptr || !panels_[i].isVisible()) {
        return;
    }
    std::string text = panels_[i].text().getText().toStdString();
    const bool waiting = typed_.pending() && typed_.value()->track == track_ && typed_.value()->slot == slot;
    if (text != (waiting ? typed_.value()->text : speech->settings().text)) {
        typed_.set({track_, slot, std::move(text)}, ui_clock::now_ms());
    }
}

void SpeechEditor::publish_text()
{
    if (auto t = typed_.flush()) {
        (void)model_.edit_speech(t->track, t->slot, [&](engine::SpeechSettings& s) { s.text = t->text; });
    }
}

void SpeechEditor::set_voice(engine::SoundSlot slot, const std::string& id)
{
    // A NEURAL voice speaks its own language only (issue #348): LANGUAGE says it.
    const auto voice = std::ranges::find(voices_, id, &ui::PickItem::id);
    const std::string language = voice != voices_.end() ? voice->language : std::string();
    (void)model_.edit_speech(track_, slot, [&](engine::SpeechSettings& s) {
        s.voice = id;
        if (!language.empty()) {
            s.language = language;
        }
    });
}

void SpeechEditor::next_voice(engine::SoundSlot slot)
{
    const auto* speech = engine::speech_of(zone_, slot);
    if (const auto* v = speech != nullptr ? ui::next_item(voices_, speech->settings().voice) : nullptr) {
        set_voice(slot, v->id);
    }
}

void SpeechEditor::toggle_languages(engine::SoundSlot slot)
{
    if (picking_ == Picking::language) {
        close_list();
    } else {
        open_list(Picking::language, slot);
    }
}

void SpeechEditor::open_list(Picking what, engine::SoundSlot slot)
{
    const auto* speech = engine::speech_of(zone_, slot);
    if (speech == nullptr) {
        return;
    }
    if (panels_[0].text().hasKeyboardFocus(true) || panels_[1].text().hasKeyboardFocus(true)) {
        give_focus_back(); // not typing into what the list hides
    }
    picking_ = what;
    picking_for_ = slot;
    const bool voice = what == Picking::voice;
    const auto& s = speech->settings();
    list_.open(voice ? "VOICE" : "LANGUAGE", voice ? voices_ : languages_, voice ? s.voice : s.language,
               "NEW WORDS CAN'T BE MADE ON THIS DEVICE",
               voice && on_get_voices ? juce::String("GET VOICES...") : juce::String());
}

void SpeechEditor::close_list()
{
    const bool typing = list_.search().hasKeyboardFocus(true);
    picking_ = Picking::none;
    list_.close();
    if (typing) {
        give_focus_back();
    }
}

engine::SamplerZone SpeechEditor::choose(const engine::SamplerZone& zone, std::size_t track, engine::SoundSlot slot)
{
    if (engine::speech_of(zone, slot) == nullptr) {
        before_.keep(track, slot, engine::sound_of(zone, slot));
    }
    return ui::with_speech(zone, slot);
}

void SpeechEditor::undo(engine::SoundSlot slot)
{
    if (engine::speech_of(zone_, slot) == nullptr) {
        return;
    }
    if (const auto before = before_.take(track_, slot)) {
        (void)typed_.flush(); // the words go with the sound
        auto z = zone_;
        engine::set_sound(z, slot, *before);
        (void)model_.publish_zone(track_, z);
    }
}

void SpeechEditor::set_opened()
{
    (void)typed_.flush();
    before_.clear();
    close_list();
    type_next_.reset();
    shown_ = {};
    for (auto& p : panels_) {
        if (p.text().hasKeyboardFocus(true)) {
            zone_ = {}; // what the field says is the old set's
            give_focus_back();
        }
    }
}

void SpeechEditor::tick(const engine::SamplerZone& zone, bool has_zone, std::size_t track,
                        const std::array<std::vector<ui::Playhead>, 2>& heads, bool busy, double now_ms)
{
    const bool typing = panels_[0].text().hasKeyboardFocus(true) || panels_[1].text().hasKeyboardFocus(true);
    if (track != track_) {
        // Another track: the words typed go to theirs.
        if (typing) {
            give_focus_back();
        }
        publish_text();
        track_ = track;
        shown_ = {};
        if (picking_ != Picking::none) {
            close_list();
        }
    }
    zone_ = has_zone ? zone : engine::SamplerZone{};
    typed_.hold(busy || panels_[0].text().composing() || panels_[1].text().composing());
    if (auto t = typed_.take(ui_clock::now_ms())) {
        (void)model_.edit_speech(t->track, t->slot, [&](engine::SpeechSettings& s) { s.text = t->text; });
        if (const auto& shape = model_.shape(); shape.track == track_ && shape.has_zone) {
            zone_ = shape.zone;
        }
    }
    const std::string clip = model_.clip_speech(track_);
    for (std::size_t i = 0; i < panels_.size(); ++i) {
        const auto slot = i == 1 ? engine::SoundSlot::b : engine::SoundSlot::a;
        auto& p = panels_[i];
        const auto* speech = engine::speech_of(zone_, slot);
        if (speech == nullptr) {
            before_.drop(track_, slot); // a load, a take: that has its own way back
            shown_[i] = nullptr;
            if (picking_ != Picking::none && picking_for_ == slot) {
                close_list();
            }
            continue;
        }
        p.set_learn(learn_, mapping_);
        const auto& s = speech->settings();
        const bool waiting = typed_.pending() && typed_.value()->track == track_ && typed_.value()->slot == slot;
        if (!waiting && !p.text().hasKeyboardFocus(true)) {
            p.text().show(str(s.text));
        }
        const std::string& text = waiting ? typed_.value()->text : s.text;
        const auto* render = waiting ? nullptr : speech->render_of(text);
        const bool sings = engine::speech_text_id(text) != 0;
        ui::SpeechLineInput in;
        in.settings = &s;
        in.text = text;
        if (sings && render == nullptr) {
            const auto request = engine::speech_request(s, text);
            in.wait = work_ != nullptr ? work_->wait_of(request) : ui::SpeechWait::cannot;
            in.behind = work_ != nullptr ? work_->behind() : 0;
        }
        const std::string error =
            in.wait == ui::SpeechWait::failed ? work_->error_of(engine::speech_request(s, text)) : std::string();
        in.error = error;
        if (render != nullptr || !sings) {
            shown_[i] = render != nullptr ? render->speech : nullptr;
        }
        in.syllables = render != nullptr ? render->speech->syllables().size() : 0;
        // The clip's own words: what sounds isn't in these boxes.
        in.clip_text = !clip.empty() && clip != text;
        in.japanese_dictionary = japanese_dictionary_installed(); // issue #397: CLASSIC reads kanji
        // A set from elsewhere: its NEURAL voice isn't installed here (issue #348).
        in.voice_missing =
            !voices_.empty() && std::ranges::find(voices_, s.voice, &ui::PickItem::id) == voices_.end();
        // Issue #427: a language a VOICES pack brought, the pack removed.
        in.language_missing =
            !languages_.empty() && std::ranges::find(languages_, s.language, &ui::PickItem::id) == languages_.end();
        p.syllables().show(shown_[i],
                           render != nullptr && !in.clip_text
                               ? ui::sounding_syllables(render->speech->syllables(), heads[i])
                               : std::vector<std::size_t>(),
                           render == nullptr, s.language);
        SpeechPanel::View v;
        v.name = engine::has_sound(zone_, engine::SoundSlot::b) ? (i == 0 ? "A" : "B") : "";
        v.voice = str(ui::voice_button_text(voices_, s.voice)); // issue #407: and its pitch range
        v.language = str(ui::item_name(languages_, s.language));
        v.undo = before_.has(track_, slot);
        v.line = ui::speech_line(in);
        // Issue #421: the pitch line from this sound's settings.
        v.pitch = ui::pitch_line_of(slot == engine::SoundSlot::b ? zone_.b.speech_controls : zone_.speech_controls,
                                    s.mode);
        p.show(v, now_ms);
        if (list_next_ != Picking::none) {
            const auto what = list_next_;
            list_next_ = Picking::none;
            open_list(what, slot);
        }
        if (type_next_ == slot && p.isShowing()) {
            type_next_.reset();
            p.text().grabKeyboardFocus();
        }
    }
    show_keys(); // UNDO came or went
    // Issue #444: the keys' learn tags, on a change.
    juce::String learn;
    if (learn_ != nullptr && learn_->on()) {
        learn << str(learn_->marked()) << "|" << (mapping_ != nullptr ? static_cast<int>(mapping_->bindings.size()) : 0);
    }
    if (learn != keys_learn_) {
        keys_learn_ = learn;
        repaint(to_juce(keys_.voice).getUnion(to_juce(keys_.language)).getUnion(to_juce(keys_.undo)));
    }
}

} // namespace pun::app
