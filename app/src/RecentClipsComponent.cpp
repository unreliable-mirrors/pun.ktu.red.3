// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "RecentClipsComponent.h"

namespace pun::app {

namespace {

juce::FontOptions mono_font(float size)
{
    return juce::FontOptions(juce::Font::getDefaultMonospacedFontName(), size, juce::Font::plain);
}

} // namespace

RecentClipsComponent::RecentClipsComponent(engine::Engine& engine, ui::SetHistory& history,
                                           platform::ClipLibrary* library, std::function<engine::ClipId()> clip,
                                           std::function<std::size_t()> track)
    : engine_(engine), history_(history), library_(library), clip_(std::move(clip)), track_(std::move(track))
{
    keep_.setEnabled(library_ != nullptr);
    keep_.onClick = [this] { keep(); };
    title_.setFont(mono_font(14.0f));
    title_.setText(library_ != nullptr ? "RECENT CLIPS: opening..." : "RECENT CLIPS: off", juce::dontSendNotification);
    status_.setFont(mono_font(13.0f));
    list_.setModel(this);
    list_.setRowHeight(22);
    list_.setColour(juce::ListBox::backgroundColourId, juce::Colours::black);
    for (auto* c : std::initializer_list<juce::Component*>{&keep_, &title_, &status_, &list_}) {
        addAndMakeVisible(*c);
    }
}

RecentClipsComponent::~RecentClipsComponent()
{
    list_.setModel(nullptr);
}

void RecentClipsComponent::resized()
{
    auto area = getLocalBounds();
    auto top = area.removeFromTop(26);
    keep_.setBounds(top.removeFromLeft(70).reduced(0, 2));
    top.removeFromLeft(6);
    title_.setBounds(top);
    status_.setBounds(area.removeFromBottom(20));
    list_.setBounds(area);
}

void RecentClipsComponent::update()
{
    if (library_ == nullptr || library_->revision() == revision_) {
        return; // an atomic read per tick: the disk is never polled
    }
    revision_ = library_->revision();
    rows_ = library_->entries();
    const auto open = library_->last_open();
    juce::String title = "RECENT CLIPS (" + juce::String(static_cast<int>(rows_.size())) + ")";
    if (open.done && open.rebuilt && !rows_.empty()) {
        title << "  rebuilt: " << juce::String(open.why);
    }
    title_.setText(title, juce::dontSendNotification);
    list_.updateContent();
    list_.repaint();
}

void RecentClipsComponent::set_status(const juce::String& text, bool error)
{
    status_.setColour(juce::Label::textColourId, error ? juce::Colours::red : juce::Colours::white);
    status_.setText(text, juce::dontSendNotification);
}

void RecentClipsComponent::keep()
{
    if (library_ == nullptr) {
        return;
    }
    const std::shared_ptr<const engine::Clip> clip = engine_.clip_store().get(clip_ ? clip_() : engine::no_clip);
    if (clip == nullptr) {
        set_status("NO CLIP TO KEEP", true);
        return;
    }
    set_status("KEEPING " + juce::String(clip->name()) + "...", false);
    // Written on the library's thread; the result comes back here.
    library_->keep(clip->contents(), [safe = juce::Component::SafePointer<RecentClipsComponent>(this)](
                                         const platform::ClipKeep& k) {
        juce::MessageManager::callAsync([safe, k] {
            if (safe != nullptr) {
                safe->set_status(juce::String(k.describe()), !k.ok);
            }
        });
    });
}

int RecentClipsComponent::getNumRows()
{
    return static_cast<int>(rows_.size());
}

void RecentClipsComponent::paintListBoxItem(int row, juce::Graphics& g, int width, int height, bool selected)
{
    if (row < 0 || row >= static_cast<int>(rows_.size())) {
        return;
    }
    const auto& r = rows_[static_cast<std::size_t>(row)];
    g.fillAll(selected ? juce::Colours::darkslategrey : juce::Colours::black);
    g.setFont(mono_font(14.0f));
    juce::String text;
    const auto bars = engine::bars_holding(r.beats, engine_.set_meter()); // bars of the set's meter (ADR 0323)
    text << juce::String(static_cast<int>(bars)).paddedLeft(' ', 2) << (bars == 1 ? " BAR  " : " BARS ")
         << juce::String(static_cast<int>(r.notes)).paddedLeft(' ', 4) << " NOTES  "
         << juce::Time(static_cast<juce::int64>(r.kept_at_unix_ms)).formatted("%Y-%m-%d %H:%M:%S") << "  "
         << juce::String::fromUTF8(r.name.c_str());
    g.setColour(juce::Colours::white);
    g.drawText(text, juce::Rectangle<int>(0, 0, width, height).reduced(6, 0), juce::Justification::centredLeft);
}

void RecentClipsComponent::listBoxItemClicked(int row, const juce::MouseEvent&)
{
    if (library_ == nullptr || row < 0 || row >= static_cast<int>(rows_.size())) {
        return;
    }
    const auto& entry = rows_[static_cast<std::size_t>(row)];
    const juce::String name = juce::String::fromUTF8(entry.name.c_str());
    set_status("LOADING " + name + "...", false);
    const std::uint64_t serial = ++load_serial_;
    library_->load(entry, [safe = juce::Component::SafePointer<RecentClipsComponent>(this), serial,
                           name](const platform::LoadedClip& l) {
        juce::MessageManager::callAsync([safe, l, serial, name] {
            if (safe != nullptr && safe->load_serial_ == serial) {
                safe->loaded(l, name);
            }
        });
    });
}

void RecentClipsComponent::loaded(const platform::LoadedClip& loaded, const juce::String& name)
{
    if (!loaded.ok) {
        set_status("LOAD FAILED: " + juce::String(loaded.error), true);
        return;
    }
    // Issue #465: one step (the clip and its launch), as the CLIP BAR's
    // RECENT CLIPS (issue #459).
    ui::SetHistory::Transaction step(history_, ("RECENT " + name.toUpperCase()).toStdString(),
                                     ui::UndoScope::of_clips());
    const engine::ClipId id = platform::add_kept_clip(engine_, loaded);
    const std::size_t track = track_ ? track_() : 0;
    // The selected track's current clip from its launch: at the quantize.
    if (id == engine::no_clip || !engine_.launch_clip(track, id)) {
        if (id != engine::no_clip) {
            (void)engine_.clip_store().remove(id);
        }
        set_status("LOAD FAILED: " + name + " NOT LAUNCHED", true);
        return;
    }
    set_status("LOADED " + name + " ON TRACK " + juce::String(static_cast<int>(track + 1)), false);
}

} // namespace pun::app
