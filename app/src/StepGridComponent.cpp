// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "StepGridComponent.h"

#include <algorithm>

namespace pun::app {

StepGridComponent::StepGridComponent(engine::Engine& engine, ui::SetHistory& history)
    : engine_(engine), history_(history)
{
    prev_.onClick = [this] {
        clear_armed_ = false;
        page_ = page_ > 0 ? page_ - 1 : 0;
        update_info();
        repaint();
    };
    next_.onClick = [this] {
        clear_armed_ = false;
        page_ = std::min(page_ + 1, pages() - 1);
        update_info();
        repaint();
    };
    double_.onClick = [this] { edit(engine::ClipEdit::times_two(), "X2"); };
    shift_left_.onClick = [this] { edit(engine::ClipEdit::shift_by(-1), "SHIFT"); };
    shift_right_.onClick = [this] { edit(engine::ClipEdit::shift_by(1), "SHIFT"); };
    trans_down_.onClick = [this] { edit(engine::ClipEdit::transpose_by(-1), "TRANSPOSE"); };
    trans_up_.onClick = [this] { edit(engine::ClipEdit::transpose_by(1), "TRANSPOSE"); };
    clear_.onClick = [this] {
        if (!clear_armed_) {
            clear_armed_ = true; // CLEAR ALL takes two presses (ADR 0056)
            update_info();
            return;
        }
        edit(engine::ClipEdit::clear(), "CLEAR");
    };
    link_.setClickingTogglesState(false);
    link_.onClick = [this] {
        if (shown_ != nullptr) {
            const bool linked = !engine_.clip_linked(clip_);
            // Issue #465: a step, as the CLIP BAR's SHARE (issue #459).
            ui::SetHistory::Transaction step(history_, step_label(linked ? "SHARE LINKED" : "SHARE COPY"),
                                             ui::UndoScope::of_clips());
            (void)engine_.set_clip_linked(clip_, linked); // issue #39
            update_info();
        }
    };
    for (auto* b : {&prev_, &next_, &double_, &shift_left_, &shift_right_, &trans_down_, &trans_up_, &clear_,
                    &link_}) {
        addAndMakeVisible(*b);
    }
    info_.setFont(juce::FontOptions(13.0f));
    addAndMakeVisible(info_);
    usage_.setFont(juce::FontOptions(13.0f));
    addAndMakeVisible(usage_);
}

void StepGridComponent::show(engine::ClipId clip, std::size_t track)
{
    track_ = track;
    if (follow_ != engine::no_clip) {
        if (clip == follow_from_ && engine_.clip_store().get(follow_) != nullptr) {
            clip = follow_; // the copy an edit made stays in the grid (issue #39)
        } else if (clip != follow_) {
            follow_from_ = follow_ = engine::no_clip;
        }
    }
    const std::shared_ptr<const engine::Clip> now = engine_.clip_store().get(clip);
    if (clip == clip_ && now == shown_) {
        update_info(); // the REC lock may have changed
        return;
    }
    if (clip != clip_) {
        clip_ = clip;
        page_ = 0;
        row_offset_ = 0;
        clear_armed_ = false;
        last_.clear();
    }
    reload();
}

void StepGridComponent::reload()
{
    shown_ = engine_.clip_store().get(clip_);
    rows_.clear();
    empty_row_ = false;
    if (shown_ != nullptr) {
        rows_ = engine::row_pitches(shown_->contents());
        const int top = rows_.empty() ? 59 : rows_.front();
        if (top < 127) {
            rows_.insert(rows_.begin(), static_cast<std::uint8_t>(top + 1)); // the empty row
            empty_row_ = true;
        }
    }
    page_ = std::min(page_, pages() - 1);
    row_offset_ = std::clamp(row_offset_, 0, std::max(0, static_cast<int>(rows_.size()) - visible_rows()));
    update_info();
    repaint();
}

std::uint32_t StepGridComponent::pages() const
{
    if (shown_ == nullptr) {
        return 1;
    }
    const std::uint32_t steps = engine::step_count(shown_->contents());
    return std::max<std::uint32_t>(1, (steps + steps_per_page - 1) / steps_per_page);
}

int StepGridComponent::visible_rows() const
{
    return std::max(1, grid_.getHeight() / row_height);
}

std::string StepGridComponent::step_label(std::string_view what) const
{
    std::string s(what);
    if (shown_ != nullptr) {
        s += ' ';
        s += shown_->name();
    }
    return s;
}

void StepGridComponent::edit(const engine::ClipEdit& e, std::string_view what)
{
    clear_armed_ = false;
    // Issue #465: a step of the set's UNDO, as the CLIP BAR's edits (#459).
    ui::SetHistory::Transaction step(history_, step_label(what), ui::UndoScope::of_clips());
    report(engine_.edit_clip(clip_, e, false, track_), "edit");
}

namespace {

juce::String track_list(const std::vector<std::uint32_t>& tracks)
{
    juce::String s;
    for (const std::uint32_t t : tracks) {
        s << (s.isEmpty() ? "" : " ") << "T" << juce::String(static_cast<int>(t + 1)).paddedLeft('0', 2);
    }
    return s;
}

} // namespace

void StepGridComponent::report(const engine::ClipEditResult& r, const juce::String& what)
{
    switch (r.status) {
    case engine::ClipEditStatus::done: last_ = what + " -> v" + juce::String(static_cast<juce::int64>(r.version)); break;
    case engine::ClipEditStatus::unchanged: last_ = what + ": no change"; break;
    case engine::ClipEditStatus::no_such_clip: last_ = "no clip"; break;
    case engine::ClipEditStatus::recording: last_ = "REC into this clip: locked"; break;
    case engine::ClipEditStatus::nothing: last_ = "nothing to " + what; break;
    case engine::ClipEditStatus::busy: last_ = "busy: try again"; break;
    }
    // Shared clips (issue #39): the grid follows the clip the gesture landed in.
    const auto* original = r.original != engine::no_clip ? engine_.clip_store().get(r.original).get() : nullptr;
    const juce::String name = original != nullptr ? juce::String(original->name()) : juce::String("original");
    if (r.copied) {
        follow_from_ = r.original;
        follow_ = r.clip;
        last_ = "copy; " + name + (r.kept_by.empty() ? juce::String(" kept") : " kept by " + track_list(r.kept_by));
    }
    if (r.clip != engine::no_clip && r.clip != clip_ && engine_.clip_store().get(r.clip) != nullptr) {
        clip_ = r.clip;
        page_ = std::min(page_, pages() - 1);
    }
    reload();
}

void StepGridComponent::update_info()
{
    clear_.setButtonText(clear_armed_ ? "SURE?" : "CLEAR");
    clear_.setToggleState(clear_armed_, juce::dontSendNotification);
    if (shown_ == nullptr) {
        info_.setText("STEP GRID: no clip", juce::dontSendNotification);
        usage_.setText({}, juce::dontSendNotification);
        return;
    }
    {
        // Who uses it (issue #39): "USED BY T01 T03 · COPY" or "· LINKED".
        const engine::ClipUsage u = engine_.clip_usage(clip_);
        juce::String line = u.tracks.empty() ? juce::String("NOT ON A TRACK") : "USED BY " + track_list(u.tracks);
        line << juce::String::fromUTF8(" \xc2\xb7 ") << (u.linked ? "LINKED" : "COPY");
        usage_.setText(line, juce::dontSendNotification);
        link_.setToggleState(u.linked, juce::dontSendNotification);
        link_.setButtonText(u.linked ? "LINKED" : "LINK");
    }
    juce::String text;
    text << juce::String(shown_->name()) << " v" << static_cast<juce::int64>(shown_->version()) << "  "
         << static_cast<int>(engine::bars_holding(shown_->beats(), engine_.set_meter())) // bars of the set's meter (ADR 0323)
         << (shown_->beats() <= engine_.set_meter() ? " bar" : " bars") << "  page "
         << static_cast<int>(page_ + 1) << "/" << static_cast<int>(pages());
    if (engine_.clip_recording(clip_)) {
        text << "  REC";
    }
    if (last_.isNotEmpty()) {
        text << "  | " << last_;
    }
    info_.setText(text, juce::dontSendNotification);
}

void StepGridComponent::resized()
{
    auto area = getLocalBounds();
    {
        auto row = area.removeFromTop(26);
        const int w = row.getWidth() / 8; // issue #465: UNDO / REDO gone, the rest wider
        for (auto* b : {&prev_, &next_, &double_, &shift_left_, &shift_right_, &trans_down_, &trans_up_, &clear_}) {
            b->setBounds(row.removeFromLeft(w).reduced(1, 0));
        }
    }
    info_.setBounds(area.removeFromBottom(20));
    {
        auto row = area.removeFromBottom(20); // issue #39
        link_.setBounds(row.removeFromRight(70).reduced(1, 0));
        usage_.setBounds(row);
    }
    area.removeFromTop(2);
    grid_ = area;
    reload();
}

void StepGridComponent::paint(juce::Graphics& g)
{
    g.setColour(juce::Colour(0xff15181c));
    g.fillRect(grid_);
    if (shown_ == nullptr) {
        return;
    }
    const engine::ClipContents& c = shown_->contents();
    const std::uint32_t steps = engine::step_count(c);
    const float cell_w = static_cast<float>(grid_.getWidth() - label_width) / static_cast<float>(steps_per_page);
    const int count = std::min(visible_rows(), static_cast<int>(rows_.size()) - row_offset_);
    for (int r = 0; r < count; ++r) {
        const std::uint8_t pitch = rows_[static_cast<std::size_t>(r + row_offset_)];
        const bool empty_row = empty_row_ && r + row_offset_ == 0;
        const int y = grid_.getY() + r * row_height;
        g.setColour(empty_row ? juce::Colours::grey : juce::Colours::white);
        g.setFont(juce::FontOptions(12.0f));
        g.drawText((empty_row ? "+" : "") + juce::MidiMessage::getMidiNoteName(pitch, true, true, 4),
                   grid_.getX(), y, label_width - 2, row_height, juce::Justification::centredLeft);
        const std::vector<engine::StepCell> cells = engine::row_steps(c, pitch);
        for (int s = 0; s < steps_per_page; ++s) {
            const std::uint32_t step = page_ * steps_per_page + static_cast<std::uint32_t>(s);
            const float x = static_cast<float>(grid_.getX() + label_width) + cell_w * static_cast<float>(s);
            const float gap = s % 4 == 0 ? 3.0f : 1.0f; // a wider gap between beats
            const juce::Rectangle<float> cell(x + gap, static_cast<float>(y) + 1.0f, cell_w - gap,
                                              static_cast<float>(row_height) - 2.0f);
            if (step >= steps) {
                continue;
            }
            g.setColour(juce::Colour(0xff2a2f36));
            g.fillRect(cell);
            const engine::StepCell& cell_state = cells[step];
            if (cell_state.kind == engine::StepCellKind::off) {
                continue;
            }
            const float level = cell_state.accent ? 1.0f : static_cast<float>(cell_state.velocity) / 127.0f;
            const juce::Rectangle<float> fill = cell.withTrimmedTop(cell.getHeight() * (1.0f - level));
            g.setColour(cell_state.kind == engine::StepCellKind::start ? juce::Colour(0xff35c46a)
                                                                       : juce::Colour(0xff1f7a43));
            g.fillRect(cell_state.kind == engine::StepCellKind::tie ? fill.withX(cell.getX() - gap)
                                                                       .withWidth(cell.getWidth() + gap)
                                                                 : fill);
            if (cell_state.accent && cell_state.kind == engine::StepCellKind::start) {
                g.setColour(juce::Colours::black);
                g.drawText(juce::String::fromUTF8("\xe2\x96\xb2"), cell, juce::Justification::centred);
            }
        }
    }
}

void StepGridComponent::mouseDown(const juce::MouseEvent& e)
{
    if (shown_ == nullptr || !grid_.contains(e.getPosition()) || e.x < grid_.getX() + label_width) {
        return;
    }
    const int r = (e.y - grid_.getY()) / row_height + row_offset_;
    if (r < 0 || r >= static_cast<int>(rows_.size())) {
        return;
    }
    const float cell_w = static_cast<float>(grid_.getWidth() - label_width) / static_cast<float>(steps_per_page);
    const int s = static_cast<int>(static_cast<float>(e.x - grid_.getX() - label_width) / cell_w);
    if (s < 0 || s >= steps_per_page) {
        return;
    }
    const std::uint8_t pitch = rows_[static_cast<std::size_t>(r)];
    const std::uint32_t step = page_ * steps_per_page + static_cast<std::uint32_t>(s);
    const juce::String what = "TAP " + juce::MidiMessage::getMidiNoteName(pitch, true, true, 4).toUpperCase() + " " +
                              juce::String(static_cast<int>(step + 1));
    edit(engine::ClipEdit::toggle(pitch, step), what.toStdString());
}

void StepGridComponent::mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails& wheel)
{
    const int max_offset = std::max(0, static_cast<int>(rows_.size()) - visible_rows());
    row_offset_ = std::clamp(row_offset_ + (wheel.deltaY < 0 ? 1 : -1), 0, max_offset);
    repaint();
}

} // namespace pun::app
