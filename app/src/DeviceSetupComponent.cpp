// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "DeviceSetupComponent.h"

#include <pun/engine/input_mapping.hpp>
#include <pun/engine/sound_shape.hpp>
#include <pun/ui/note_name.hpp>
#include <pun/platform/test_tone.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace pun::app {

namespace {

juce::String ms(double value)
{
    return juce::String(value, 2) + " ms";
}

juce::String percent(float load)
{
    return juce::String(100.0 * load, 1) + "%";
}

// Names of the active input channels, in the order the callback gets them.
juce::StringArray active_input_names(juce::AudioDeviceManager& manager)
{
    juce::StringArray names;
    if (auto* device = manager.getCurrentAudioDevice()) {
        const auto all = device->getInputChannelNames();
        const auto active = device->getActiveInputChannels();
        for (int i = 0; i < all.size(); ++i) {
            if (active[i]) {
                names.add(all[i]);
            }
        }
    }
    return names;
}

// Note names with C3 = 60 (ADR 0021): ui::note_name, the one convention on
// screen (issue #94); "-" for no note.
juce::String note_name(int note)
{
    if (note < 0 || note > 127) {
        return "-";
    }
    return juce::String(ui::note_name(note));
}

juce::String describe(const engine::ControlEvent& e)
{
    juce::String text(e.control.view().data(), e.control.view().size());
    switch (e.type) {
    case engine::ControlEventType::press: text << " press " << juce::String(e.value, 2); break;
    case engine::ControlEventType::release: text << " release"; break;
    case engine::ControlEventType::axis: text << " axis " << juce::String(e.value, 2); break;
    case engine::ControlEventType::pitch: text << " pitch " << juce::String(e.value, 2); break;
    case engine::ControlEventType::aftertouch: text << " aftertouch " << juce::String(e.value, 2); break;
    }
    return text;
}

} // namespace

void InputMeter::set_levels(const std::array<float, EngineReadout::max_meter_channels>& levels,
                            juce::StringArray names)
{
    levels_ = levels;
    names_ = std::move(names);
    repaint();
}

void InputMeter::paint(juce::Graphics& g)
{
    g.fillAll(juce::Colours::black);
    const int count = std::min(names_.size(), static_cast<int>(levels_.size()));
    if (count == 0) {
        g.setColour(juce::Colours::grey);
        g.drawText("No input channels open", getLocalBounds(), juce::Justification::centred);
        return;
    }
    const int row = getHeight() / count;
    for (int c = 0; c < count; ++c) {
        auto bar = juce::Rectangle<int>(0, c * row, getWidth(), row).reduced(2);
        const auto label = bar.removeFromLeft(160);
        const float level = levels_[static_cast<std::size_t>(c)];
        // dBFS scale, -60 .. 0
        const float db = level > 0.0f ? 20.0f * std::log10(level) : -100.0f;
        const float fraction = juce::jlimit(0.0f, 1.0f, (db + 60.0f) / 60.0f);
        g.setColour(juce::Colours::darkgrey);
        g.fillRect(bar);
        g.setColour(level >= 0.99f ? juce::Colours::red : juce::Colours::limegreen);
        g.fillRect(bar.withWidth(juce::roundToInt(static_cast<float>(bar.getWidth()) * fraction)));
        g.setColour(juce::Colours::white);
        g.drawText(names_[c] + "  " + (level > 0.0f ? juce::String(db, 1) + " dB" : juce::String("-inf")), label,
                   juce::Justification::centredLeft);
    }
}

DeviceSetupComponent::DeviceSetupComponent(engine::Engine& engine, platform::AudioDeviceAdapter& adapter,
                                           platform::InputManager& inputs, platform::TakeLibrary* library,
                                           platform::RecentSounds* recent, platform::ClipLibrary* clips)
    : engine_(engine),
      adapter_(adapter),
      inputs_(inputs),
      library_(library),
      recent_(recent),
      selector_(adapter.manager(),
                0, 256,  // inputs: none to all
                1, 256,  // outputs
                true,    // MIDI inputs (issue #6; saved with the device settings)
                false,   // MIDI output
                true,    // channels as stereo pairs (mono when the device has an odd one)
                false),  // advanced options always shown
      recent_clips_(engine, clips, [this] { return shown_clip(); }, [this] { return instrument_; })
{
    addAndMakeVisible(selector_);

    const auto mono = juce::FontOptions(juce::Font::getDefaultMonospacedFontName(), 14.0f, juce::Font::plain);
    status_.setJustificationType(juce::Justification::topLeft);
    status_.setFont(mono);
    addAndMakeVisible(status_);

    addAndMakeVisible(meter_);

    play_.setJustificationType(juce::Justification::topLeft);
    play_.setFont(mono);
    addAndMakeVisible(play_);

    // Shape (issue #11): the test sound the app published, kept here whole;
    // a change republishes it with source + shape (the engine renders).
    sounds_[0] = *platform::make_test_tone_snapshot();
    sound_->zone.source = sound_->zone.sample;
    const auto source_frames = sound_->zone.source->frames();
    shape_title_.setText("Shape (test sound): S, E (frames), time", juce::dontSendNotification);
    shape_title_.setFont(mono);
    addAndMakeVisible(shape_title_);
    start_.setText("0", false);
    end_.setText(juce::String(static_cast<juce::int64>(source_frames)), false);
    time_mode_.addItem("Bars", 1);
    time_mode_.addItem("Seconds", 2);
    time_mode_.addItem("Speed x", 3);
    time_mode_.setSelectedId(1, juce::dontSendNotification); // the test tone: bars (ADR 0026)
    const double length_seconds = static_cast<double>(source_frames) / sound_->zone.source->sample_rate();
    time_value_.setText(
        juce::String(length_seconds * engine_.tempo_bpm() / 60.0 / static_cast<double>(engine_.beats_per_bar()), 3),
        false);
    for (auto* editor : {&start_, &end_, &time_value_}) {
        editor->setFont(mono);
        editor->onReturnKey = [this] { apply_shape(); };
        editor->onFocusLost = [this] { apply_shape(); };
        addAndMakeVisible(*editor);
    }
    time_mode_.onChange = [this] { apply_shape(); };
    addAndMakeVisible(time_mode_);
    shape_readout_.setFont(mono);
    shape_readout_.setJustificationType(juce::Justification::topLeft);
    addAndMakeVisible(shape_readout_);

    // Root (issue #12): detected after each shape change; by hand with
    // - / +, the fine cents, or SET ROOT (the next key played).
    root_readout_.setFont(mono);
    addAndMakeVisible(root_readout_);
    root_down_.onClick = [this] { (void)engine_.nudge_root(-1); };
    root_up_.onClick = [this] { (void)engine_.nudge_root(+1); };
    fine_label_.setText("Fine ct", juce::dontSendNotification);
    fine_label_.setFont(mono);
    fine_.setFont(mono);
    fine_.setText("0", false);
    fine_.onReturnKey = [this] { (void)engine_.set_root_cents(fine_.getText().getDoubleValue()); };
    fine_.onFocusLost = fine_.onReturnKey;
    set_root_.onClick = [this] { engine_.arm_set_root(!engine_.key_status().set_root_armed); };
    for (auto* c : std::initializer_list<juce::Component*>{&root_down_, &root_up_, &fine_label_, &fine_, &set_root_}) {
        addAndMakeVisible(*c);
    }
    // Track (issue #13): pick one, set its source and monitor switch.
    for (std::size_t t = 0; t < std::min(engine_.track_count(), EngineReadout::max_tracks); ++t) {
        track_.addItem("Track " + juce::String(static_cast<int>(t) + 1), static_cast<int>(t) + 1);
    }
    track_.setSelectedId(1, juce::dontSendNotification);
    track_.onChange = [this] {
        select_instrument(static_cast<std::size_t>(track_.getSelectedId() - 1)); // issue #29
        update_track_controls();
        take_refused_.clear();
        update_take_controls();
    };
    source_.onChange = [this] { apply_track_source(); };
    monitor_.onClick = [this] {
        (void)engine_.set_track_monitor(static_cast<std::size_t>(track_.getSelectedId() - 1),
                                        monitor_.getToggleState());
    };
    track_readout_.setFont(mono);
    for (auto* c : std::initializer_list<juce::Component*>{&track_, &source_, &monitor_, &track_readout_}) {
        addAndMakeVisible(*c);
    }
    // Track channel (issue #41): Level (-60 is -inf), Pan, MUTE of the
    // selected track; double-click goes back to 0 dB / centre.
    level_label_.setText("Level", juce::dontSendNotification);
    level_label_.setFont(mono);
    level_.setRange(-60.0, 6.0, 0.1);
    level_.setDoubleClickReturnValue(true, 0.0);
    level_.setTextBoxStyle(juce::Slider::TextBoxRight, false, 64, 22);
    level_.textFromValueFunction = [](double v) {
        return v <= -60.0 ? juce::String("-inf dB") : juce::String(v, 1) + " dB";
    };
    level_.valueFromTextFunction = [](const juce::String& text) {
        return text.trim().startsWithIgnoreCase("-inf") ? -60.0 : text.getDoubleValue();
    };
    level_.onValueChange = [this] {
        const double v = level_.getValue();
        (void)engine_.set_track_level(static_cast<std::size_t>(track_.getSelectedId() - 1),
                                      v <= -60.0 ? -std::numeric_limits<float>::infinity() : static_cast<float>(v));
    };
    pan_label_.setText("Pan", juce::dontSendNotification);
    pan_label_.setFont(mono);
    pan_.setRange(-1.0, 1.0, 0.01);
    pan_.setDoubleClickReturnValue(true, 0.0);
    pan_.setTextBoxStyle(juce::Slider::TextBoxRight, false, 52, 22);
    pan_.textFromValueFunction = [](double v) {
        if (std::abs(v) < 0.005) {
            return juce::String("C");
        }
        return (v < 0.0 ? juce::String("L") : juce::String("R")) + juce::String(juce::roundToInt(std::abs(v) * 100.0));
    };
    pan_.valueFromTextFunction = [](const juce::String& text) {
        const auto t = text.trim().toUpperCase();
        const double amount = t.substring(1).getDoubleValue() / 100.0;
        return t.startsWith("L") ? -amount : t.startsWith("R") ? amount : 0.0;
    };
    pan_.onValueChange = [this] {
        (void)engine_.set_track_pan(static_cast<std::size_t>(track_.getSelectedId() - 1),
                                    static_cast<float>(pan_.getValue()));
    };
    mute_.onClick = [this] {
        (void)engine_.set_track_mute(static_cast<std::size_t>(track_.getSelectedId() - 1), mute_.getToggleState());
    };
    channel_readout_.onClick = [this] {
        readout_.main_clip = false;
        engine_.clear_master_clip(); // issue #51
    };
    for (auto* c : std::initializer_list<juce::Component*>{&level_label_, &level_, &pan_label_, &pan_, &mute_,
                                                          &channel_readout_}) {
        addAndMakeVisible(*c);
    }
    // TRACK FX (issue #42): the selected track's slots and BYPASS.
    fx_label_.setText("FX", juce::dontSendNotification);
    fx_label_.setFont(mono);
    addAndMakeVisible(fx_label_);
    for (std::size_t s = 0; s < 4; ++s) {
        fx_slots_[s].onClick = [this, s] {
            const auto track = static_cast<std::size_t>(track_.getSelectedId() - 1);
            const auto status = engine_.track_fx(track);
            fx_edit_slot_ = s;
            if (juce::ModifierKeys::currentModifiers.isPopupMenu()) {
                (void)engine_.remove_track_fx(track, s);
            } else if (status.slots[s].type == engine::EffectType::none) {
                // + ADD: which effect (issue #43).
                juce::PopupMenu menu;
                menu.addItem(static_cast<int>(engine::EffectType::tremolo), "TREMOLO");
                menu.addItem(static_cast<int>(engine::EffectType::distortion), "DISTORTION");
                menu.addItem(static_cast<int>(engine::EffectType::bitcrusher), "BITCRUSHER");
                menu.addItem(static_cast<int>(engine::EffectType::filter), "FILTER");
                menu.addItem(static_cast<int>(engine::EffectType::pass_through), "TEST");
                menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&fx_slots_[s]),
                                   [this, track, s](int chosen) {
                                       if (chosen > 0) {
                                           (void)engine_.set_track_fx(track, s,
                                                                      static_cast<engine::EffectType>(chosen));
                                       }
                                       update_fx_controls();
                                   });
            } else {
                (void)engine_.set_track_fx_on(track, s, !status.slots[s].on);
            }
            update_fx_controls();
        };
        addAndMakeVisible(fx_slots_[s]);
    }
    fx_bypass_.onClick = [this] {
        (void)engine_.set_track_fx_bypass(static_cast<std::size_t>(track_.getSelectedId() - 1),
                                          fx_bypass_.getToggleState());
    };
    addAndMakeVisible(fx_bypass_);
    // MIDI FX (issue #54): the selected track's MIDI FX slots and BYPASS.
    midi_fx_label_.setText("MIDI", juce::dontSendNotification);
    midi_fx_label_.setFont(mono);
    addAndMakeVisible(midi_fx_label_);
    for (std::size_t s = 0; s < 4; ++s) {
        midi_fx_slots_[s].onClick = [this, s] {
            const auto track = static_cast<std::size_t>(track_.getSelectedId() - 1);
            const auto status = engine_.track_midi_fx(track);
            midi_fx_edit_slot_ = s;
            if (juce::ModifierKeys::currentModifiers.isPopupMenu()) {
                (void)engine_.remove_track_midi_fx(track, s);
            } else if (status.slots[s].type == engine::MidiFxType::none) {
                // + ADD: which effect (issue #55).
                juce::PopupMenu menu;
                menu.addItem(static_cast<int>(engine::MidiFxType::arp), "ARP");
                menu.addItem(static_cast<int>(engine::MidiFxType::chord), "CHORD");
                menu.addItem(static_cast<int>(engine::MidiFxType::offset), "OFFSET");
                menu.addItem(static_cast<int>(engine::MidiFxType::glide), "GLIDE");
                menu.addItem(static_cast<int>(engine::MidiFxType::pass_through), "TEST");
                menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&midi_fx_slots_[s]),
                                   [this, track, s](int chosen) {
                                       if (chosen > 0) {
                                           (void)engine_.set_track_midi_fx(track, s,
                                                                           static_cast<engine::MidiFxType>(chosen));
                                       }
                                       update_midi_fx_controls();
                                   });
            } else {
                (void)engine_.set_track_midi_fx_on(track, s, !status.slots[s].on);
            }
            update_midi_fx_controls();
        };
        addAndMakeVisible(midi_fx_slots_[s]);
    }
    midi_fx_bypass_.onClick = [this] {
        (void)engine_.set_track_midi_fx_bypass(static_cast<std::size_t>(track_.getSelectedId() - 1),
                                               midi_fx_bypass_.getToggleState());
    };
    addAndMakeVisible(midi_fx_bypass_);
    // ARP (issue #55): the edited MIDI FX slot's parameters.
    {
        using A = engine::ArpMidiEffect;
        arp_label_.setFont(mono);
        arp_step_.setFont(mono);
        for (int m = 0; m < A::mode_count; ++m) {
            arp_mode_.addItem(A::mode_name(m), 1 + m);
        }
        arp_mode_.onChange = [this] {
            if (arp_mode_.getSelectedId() > 0) {
                set_edited_midi_fx_param(A::mode, static_cast<float>(arp_mode_.getSelectedId() - 1));
            }
        };
        for (int d = 0; d < A::division_count; ++d) {
            for (int f = 0; f < A::feel_count; ++f) {
                arp_rate_.addItem(A::division_name(d, f), 1 + d * A::feel_count + f);
            }
        }
        arp_rate_.onChange = [this] {
            const int id = arp_rate_.getSelectedId();
            if (id > 0) {
                set_edited_midi_fx_param(A::division, static_cast<float>((id - 1) / A::feel_count));
                set_edited_midi_fx_param(A::feel, static_cast<float>((id - 1) % A::feel_count));
            }
        };
        for (int o = 1; o <= A::max_octaves; ++o) {
            arp_octaves_.addItem(juce::String(o) + " OCT", o);
        }
        arp_octaves_.onChange = [this] {
            if (arp_octaves_.getSelectedId() > 0) {
                set_edited_midi_fx_param(A::octaves, static_cast<float>(arp_octaves_.getSelectedId()));
            }
        };
        arp_gate_.setRange(static_cast<double>(A::min_gate) * 100.0, 100.0, 1.0);
        arp_gate_.setTextValueSuffix("% gate");
        arp_gate_.onValueChange = [this] {
            set_edited_midi_fx_param(A::gate, static_cast<float>(arp_gate_.getValue() / 100.0));
        };
        arp_swing_.setRange(static_cast<double>(A::min_swing) * 100.0, static_cast<double>(A::max_swing) * 100.0, 1.0);
        arp_swing_.setTextValueSuffix("% swing");
        arp_swing_.onValueChange = [this] {
            set_edited_midi_fx_param(A::swing, static_cast<float>(arp_swing_.getValue() / 100.0));
        };
        arp_latch_.onClick = [this] {
            set_edited_midi_fx_param(A::latch, arp_latch_.getToggleState() ? 1.0f : 0.0f);
        };
        for (auto* s : {&arp_gate_, &arp_swing_}) {
            s->setTextBoxStyle(juce::Slider::TextBoxRight, false, 84, 22);
        }
        for (auto* c : std::initializer_list<juce::Component*>{&arp_label_, &arp_mode_, &arp_rate_, &arp_octaves_,
                                                              &arp_gate_, &arp_swing_, &arp_latch_, &arp_step_}) {
            addAndMakeVisible(*c);
        }
    }
    // CHORD (issue #56): the edited MIDI FX slot's chorder.
    {
        using C = engine::ChorderMidiEffect;
        chord_label_.setFont(mono);
        for (int s = 0; s < C::shape_count; ++s) {
            chord_shape_.addItem(C::shape_name(s), 1 + s);
        }
        chord_shape_.onChange = [this] {
            if (chord_shape_.getSelectedId() > 0) {
                set_edited_midi_fx_param(C::shape, static_cast<float>(chord_shape_.getSelectedId() - 1));
            }
        };
        for (int i = 0; i < 4; ++i) {
            chord_inversion_.addItem(i == 0 ? juce::String("ROOT") : "INV " + juce::String(i), 1 + i);
        }
        chord_inversion_.onChange = [this] {
            if (chord_inversion_.getSelectedId() > 0) {
                set_edited_midi_fx_param(C::inversion, static_cast<float>(chord_inversion_.getSelectedId() - 1));
            }
        };
        for (int v = 0; v < C::voicing_count; ++v) {
            chord_voicing_.addItem(C::voicing_name(v), 1 + v);
        }
        chord_voicing_.onChange = [this] {
            if (chord_voicing_.getSelectedId() > 0) {
                set_edited_midi_fx_param(C::voicing, static_cast<float>(chord_voicing_.getSelectedId() - 1));
            }
        };
        chord_strum_.setRange(0.0, static_cast<double>(C::max_strum_ms), 1.0);
        chord_strum_.setTextValueSuffix(" ms strum");
        chord_strum_.onValueChange = [this] {
            set_edited_midi_fx_param(C::strum, static_cast<float>(chord_strum_.getValue()));
        };
        for (int s = 0; s < C::sync_count; ++s) {
            chord_sync_.addItem(C::sync_name(s), 1 + s);
        }
        chord_sync_.onChange = [this] {
            if (chord_sync_.getSelectedId() > 0) {
                set_edited_midi_fx_param(C::strum_sync, static_cast<float>(chord_sync_.getSelectedId() - 1));
            }
        };
        chord_down_.onClick = [this] {
            set_edited_midi_fx_param(C::strum_dir, chord_down_.getToggleState() ? 1.0f : 0.0f);
        };
        chord_tilt_.setRange(-100.0, 100.0, 1.0);
        chord_tilt_.setTextValueSuffix("% tilt");
        chord_tilt_.onValueChange = [this] {
            set_edited_midi_fx_param(C::vel_tilt, static_cast<float>(chord_tilt_.getValue() / 100.0));
        };
        chord_capture_.onClick = [this] {
            set_edited_midi_fx_param(C::capture, chord_capture_.getToggleState() ? 1.0f : 0.0f);
        };
        for (auto* s : {&chord_strum_, &chord_tilt_}) {
            s->setTextBoxStyle(juce::Slider::TextBoxRight, false, 84, 22);
        }
        for (auto* c : std::initializer_list<juce::Component*>{&chord_label_, &chord_shape_, &chord_inversion_,
                                                              &chord_voicing_, &chord_strum_, &chord_sync_,
                                                              &chord_down_, &chord_tilt_, &chord_capture_}) {
            addAndMakeVisible(*c);
        }
    }
    // OFFSET (issue #57): the edited MIDI FX slot's offset.
    {
        using O = engine::OffsetMidiEffect;
        offset_label_.setFont(mono);
        offset_amount_.setRange(-O::max_offset, O::max_offset, 1.0);
        offset_amount_.setTextValueSuffix(" st");
        offset_amount_.setTextBoxStyle(juce::Slider::TextBoxRight, false, 64, 22);
        offset_amount_.onValueChange = [this] {
            set_edited_midi_fx_param(O::offset, static_cast<float>(offset_amount_.getValue()));
        };
        offset_mode_.addItem(O::mode_name(O::semitones), 1);
        offset_mode_.addItem(O::mode_name(O::octaves), 2);
        offset_mode_.onChange = [this] {
            if (offset_mode_.getSelectedId() > 0) {
                set_edited_midi_fx_param(O::mode, static_cast<float>(offset_mode_.getSelectedId() - 1));
                update_offset_controls(); // the value snaps to octaves
            }
        };
        offset_down_.onClick = [this] { nudge_offset(-1); };
        offset_up_.onClick = [this] { nudge_offset(1); };
        offset_zero_.onClick = [this] { nudge_offset(0); };
        for (auto* c : std::initializer_list<juce::Component*>{&offset_label_, &offset_amount_, &offset_mode_,
                                                              &offset_down_, &offset_up_, &offset_zero_}) {
            addAndMakeVisible(*c);
        }
    }
    for (auto& m : fx_meters_) { // issue #62
        m.setFont(mono);
        m.setJustificationType(juce::Justification::centredLeft);
        addAndMakeVisible(m);
    }
    // TREMOLO (issue #43): the edited slot's parameters.
    {
        using T = engine::TremoloEffect;
        trem_label_.setFont(mono);
        for (int d = 0; d < T::division_count; ++d) {
            for (int f = 0; f < T::feel_count; ++f) {
                trem_rate_.addItem(T::division_name(d, f), 1 + d * T::feel_count + f);
            }
        }
        const int free_id = 1 + T::division_count * T::feel_count;
        trem_rate_.addItem("FREE", free_id);
        trem_rate_.onChange = [this, free_id] {
            const int id = trem_rate_.getSelectedId();
            if (id <= 0) {
                return;
            }
            if (id == free_id) {
                set_edited_fx_param(T::rate_mode, 1.0f);
            } else {
                set_edited_fx_param(T::rate_mode, 0.0f);
                set_edited_fx_param(T::division, static_cast<float>((id - 1) / T::feel_count));
                set_edited_fx_param(T::feel, static_cast<float>((id - 1) % T::feel_count));
            }
            update_tremolo_controls();
        };
        trem_hz_.setRange(T::min_hz, T::max_hz, 0.01);
        trem_hz_.setSkewFactorFromMidPoint(2.0);
        trem_hz_.setTextValueSuffix(" Hz");
        trem_hz_.onValueChange = [this] { set_edited_fx_param(T::free_hz, static_cast<float>(trem_hz_.getValue())); };
        trem_depth_.setRange(0.0, 100.0, 1.0);
        trem_depth_.setTextValueSuffix("% depth");
        trem_depth_.onValueChange = [this] {
            set_edited_fx_param(T::depth, static_cast<float>(trem_depth_.getValue() / 100.0));
        };
        trem_shape_.addItem("SINE", 1 + T::sine);
        trem_shape_.addItem("TRIANGLE", 1 + T::triangle);
        trem_shape_.addItem("SQUARE", 1 + T::square);
        trem_shape_.addItem("SAW UP", 1 + T::saw_up);
        trem_shape_.addItem("SAW DOWN", 1 + T::saw_down);
        trem_shape_.onChange = [this] {
            if (trem_shape_.getSelectedId() > 0) {
                set_edited_fx_param(T::shape, static_cast<float>(trem_shape_.getSelectedId() - 1));
            }
        };
        trem_stereo_.setRange(0.0, T::max_stereo_degrees, 1.0);
        trem_stereo_.setTextValueSuffix(" deg st");
        trem_stereo_.onValueChange = [this] {
            set_edited_fx_param(T::stereo_phase, static_cast<float>(trem_stereo_.getValue()));
        };
        trem_mix_.setRange(0.0, 100.0, 1.0);
        trem_mix_.setTextValueSuffix("% mix");
        trem_mix_.onValueChange = [this] {
            (void)engine_.set_track_fx_mix(static_cast<std::size_t>(track_.getSelectedId() - 1), fx_edit_slot_,
                                           static_cast<float>(trem_mix_.getValue() / 100.0));
        };
        trem_launch_.onClick = [this] {
            set_edited_fx_param(T::on_scene_launch, trem_launch_.getToggleState() ? 1.0f : 0.0f);
        };
        trem_restart_.onClick = [this] {
            (void)engine_.restart_track_fx(static_cast<std::size_t>(track_.getSelectedId() - 1));
        };
        for (auto* s : {&trem_hz_, &trem_depth_, &trem_stereo_, &trem_mix_}) {
            s->setTextBoxStyle(juce::Slider::TextBoxRight, false, 84, 22);
        }
        for (auto* c : std::initializer_list<juce::Component*>{&trem_label_, &trem_rate_, &trem_hz_, &trem_depth_,
                                                              &trem_shape_, &trem_stereo_, &trem_mix_,
                                                              &trem_launch_, &trem_restart_}) {
            addAndMakeVisible(*c);
        }
    }
    // DISTORTION (issue #44): the edited slot's parameters.
    {
        using D = engine::DistortionEffect;
        dist_label_.setFont(mono);
        dist_drive_.setRange(0.0, D::max_drive_db, 0.1);
        dist_drive_.setTextValueSuffix(" dB drv");
        dist_drive_.onValueChange = [this] {
            set_edited_fx_param(D::drive, static_cast<float>(dist_drive_.getValue()));
        };
        dist_tone_.setRange(0.0, 100.0, 1.0);
        dist_tone_.setTextValueSuffix("% tone");
        dist_tone_.onValueChange = [this] {
            set_edited_fx_param(D::tone, static_cast<float>(dist_tone_.getValue() / 100.0));
        };
        for (int t = 0; t < D::type_count; ++t) {
            dist_type_.addItem(D::type_name(t), 1 + t);
        }
        dist_type_.onChange = [this] {
            if (dist_type_.getSelectedId() > 0) {
                set_edited_fx_param(D::type, static_cast<float>(dist_type_.getSelectedId() - 1));
            }
        };
        dist_auto_.onClick = [this] {
            set_edited_fx_param(D::auto_gain, dist_auto_.getToggleState() ? 1.0f : 0.0f);
        };
        dist_output_.setRange(D::min_output_db, D::max_output_db, 0.1);
        dist_output_.setTextValueSuffix(" dB out");
        dist_output_.onValueChange = [this] {
            set_edited_fx_param(D::output, static_cast<float>(dist_output_.getValue()));
        };
        dist_mix_.setRange(0.0, 100.0, 1.0);
        dist_mix_.setTextValueSuffix("% mix");
        dist_mix_.onValueChange = [this] {
            (void)engine_.set_track_fx_mix(static_cast<std::size_t>(track_.getSelectedId() - 1), fx_edit_slot_,
                                           static_cast<float>(dist_mix_.getValue() / 100.0));
        };
        for (auto* s : {&dist_drive_, &dist_tone_, &dist_output_, &dist_mix_}) {
            s->setTextBoxStyle(juce::Slider::TextBoxRight, false, 84, 22);
        }
        for (auto* c : std::initializer_list<juce::Component*>{&dist_label_, &dist_drive_, &dist_tone_, &dist_type_,
                                                              &dist_auto_, &dist_output_, &dist_mix_}) {
            addAndMakeVisible(*c);
        }
    }
    // BITCRUSHER (issue #45): the edited slot's parameters.
    {
        using C = engine::BitcrusherEffect;
        crush_label_.setFont(mono);
        crush_bits_.setRange(C::min_bits, C::max_bits, 1.0);
        crush_bits_.setTextValueSuffix(" bits");
        crush_bits_.onValueChange = [this] {
            set_edited_fx_param(C::bits, static_cast<float>(crush_bits_.getValue()));
        };
        crush_down_.setRange(C::min_downsample, C::max_downsample, 0.1);
        crush_down_.setSkewFactorFromMidPoint(8.0);
        crush_down_.setTextValueSuffix(" x hold");
        crush_down_.onValueChange = [this] {
            set_edited_fx_param(C::downsample, static_cast<float>(crush_down_.getValue()));
        };
        crush_dither_.onClick = [this] {
            set_edited_fx_param(C::dither, crush_dither_.getToggleState() ? 1.0f : 0.0f);
        };
        crush_mix_.setRange(0.0, 100.0, 1.0);
        crush_mix_.setTextValueSuffix("% mix");
        crush_mix_.onValueChange = [this] {
            (void)engine_.set_track_fx_mix(static_cast<std::size_t>(track_.getSelectedId() - 1), fx_edit_slot_,
                                           static_cast<float>(crush_mix_.getValue() / 100.0));
        };
        for (auto* s : {&crush_bits_, &crush_down_, &crush_mix_}) {
            s->setTextBoxStyle(juce::Slider::TextBoxRight, false, 84, 22);
        }
        for (auto* c : std::initializer_list<juce::Component*>{&crush_label_, &crush_bits_, &crush_down_,
                                                              &crush_dither_, &crush_mix_}) {
            addAndMakeVisible(*c);
        }
    }
    // FILTER (issue #46): the edited slot's parameters.
    {
        using F = engine::FilterEffect;
        filt_label_.setFont(mono);
        for (int m = 0; m < F::mode_count; ++m) {
            filt_mode_.addItem(F::mode_name(m), 1 + m);
        }
        filt_mode_.onChange = [this] {
            if (filt_mode_.getSelectedId() > 0) {
                set_edited_fx_param(F::mode, static_cast<float>(filt_mode_.getSelectedId() - 1));
            }
        };
        filt_cutoff_.setRange(F::min_cutoff_hz, F::max_cutoff_hz, 1.0);
        filt_cutoff_.setSkewFactorFromMidPoint(632.0); // about the middle octave of 20 Hz..20 kHz
        filt_cutoff_.setTextValueSuffix(" Hz");
        filt_cutoff_.onValueChange = [this] {
            set_edited_fx_param(F::cutoff, static_cast<float>(filt_cutoff_.getValue()));
        };
        filt_reso_.setRange(0.0, 100.0, 1.0);
        filt_reso_.setTextValueSuffix("% reso");
        filt_reso_.onValueChange = [this] {
            set_edited_fx_param(F::reso, static_cast<float>(filt_reso_.getValue() / 100.0));
        };
        filt_slope_.addItem("12 dB", 1 + F::db12);
        filt_slope_.addItem("24 dB", 1 + F::db24);
        filt_slope_.onChange = [this] {
            if (filt_slope_.getSelectedId() > 0) {
                set_edited_fx_param(F::slope, static_cast<float>(filt_slope_.getSelectedId() - 1));
            }
        };
        filt_mix_.setRange(0.0, 100.0, 1.0);
        filt_mix_.setTextValueSuffix("% mix");
        filt_mix_.onValueChange = [this] {
            (void)engine_.set_track_fx_mix(static_cast<std::size_t>(track_.getSelectedId() - 1), fx_edit_slot_,
                                           static_cast<float>(filt_mix_.getValue() / 100.0));
        };
        for (auto* s : {&filt_cutoff_, &filt_reso_, &filt_mix_}) {
            s->setTextBoxStyle(juce::Slider::TextBoxRight, false, 84, 22);
        }
        for (auto* c : std::initializer_list<juce::Component*>{&filt_label_, &filt_mode_, &filt_cutoff_, &filt_reso_,
                                                              &filt_slope_, &filt_mix_}) {
            addAndMakeVisible(*c);
        }
    }
    // COMP (issue #47): the selected track's compressor.
    {
        const auto selected = [this] { return static_cast<std::size_t>(track_.getSelectedId() - 1); };
        comp_on_.onClick = [this, selected] { (void)engine_.set_track_comp_on(selected(), comp_on_.getToggleState()); };
        comp_auto_.onClick = [this, selected] {
            (void)engine_.set_track_comp_auto_makeup(selected(), comp_auto_.getToggleState());
            update_comp_controls();
        };
        for (std::size_t i = 0; i < engine::comp_param_count; ++i) {
            const auto p = static_cast<engine::CompParam>(i);
            const auto& info = engine::comp_param_info(p);
            auto& s = comp_params_[i];
            s.setSliderStyle(juce::Slider::LinearHorizontal);
            s.setTextBoxStyle(juce::Slider::TextBoxRight, false, 64, 22);
            s.setRange(info.min, info.max, p == engine::CompParam::release ? 1.0 : 0.1);
            if (p == engine::CompParam::attack || p == engine::CompParam::release) {
                s.setSkewFactorFromMidPoint(p == engine::CompParam::attack ? 5.0 : 150.0);
            } else if (p == engine::CompParam::ratio) {
                s.setSkewFactorFromMidPoint(4.0);
            }
            s.setTextValueSuffix(juce::String(" ") + info.unit);
            s.setTooltip(info.name);
            s.setValue(info.def, juce::dontSendNotification);
            s.setDoubleClickReturnValue(true, info.def);
            s.onValueChange = [this, selected, p, &s] {
                (void)engine_.set_track_comp_param(selected(), p, static_cast<float>(s.getValue()));
                if (p == engine::CompParam::threshold || p == engine::CompParam::ratio) {
                    update_comp_controls(); // AUTO's makeup follows
                }
            };
            addAndMakeVisible(s);
        }
        comp_gr_.setFont(mono);
        comp_gr_.setColour(juce::Label::textColourId, juce::Colours::lightgrey); // grey, never red (ADR 0067)
        for (auto* c : std::initializer_list<juce::Component*>{&comp_on_, &comp_auto_, &comp_gr_}) {
            addAndMakeVisible(*c);
        }
    }
    // SENDS (issue #48): the selected track's sends A and B, PRE / POST, and
    // the two Return levels. -60 dB on a slider is -inf (a send's default).
    {
        const auto selected = [this] { return static_cast<std::size_t>(track_.getSelectedId() - 1); };
        const auto db_slider = [](juce::Slider& s, const juce::String& name, double def) {
            s.setSliderStyle(juce::Slider::LinearHorizontal);
            s.setTextBoxStyle(juce::Slider::TextBoxRight, false, 64, 22);
            s.setRange(-60.0, 6.0, 0.1);
            s.setDoubleClickReturnValue(true, 0.0);
            s.textFromValueFunction = [](double v) {
                return v <= -60.0 ? juce::String("-inf dB") : juce::String(v, 1) + " dB";
            };
            s.valueFromTextFunction = [](const juce::String& text) {
                return text.trim().startsWithIgnoreCase("-inf") ? -60.0 : text.getDoubleValue();
            };
            s.setTooltip(name);
            s.setValue(def, juce::dontSendNotification);
        };
        const auto to_db = [](double v) {
            return v <= -60.0 ? -std::numeric_limits<float>::infinity() : static_cast<float>(v);
        };
        send_label_.setText("SENDS", juce::dontSendNotification);
        send_label_.setFont(mono);
        addAndMakeVisible(send_label_);
        static const char* const send_names[2] = {"A DELAY", "B REVERB"};
        for (std::size_t i = 0; i < 2; ++i) {
            db_slider(send_amount_[i], juce::String("Send ") + send_names[i], -60.0);
            send_amount_[i].onValueChange = [this, selected, to_db, i] {
                (void)engine_.set_track_send(selected(), i, to_db(send_amount_[i].getValue()));
            };
            send_pre_[i].setButtonText(i == 0 ? "A PRE" : "B PRE");
            send_pre_[i].setTooltip("PRE: after the compressor, before Level and Pan; off: POST");
            send_pre_[i].onClick = [this, selected, i] {
                (void)engine_.set_track_send_tap(selected(), i,
                                                 send_pre_[i].getToggleState() ? engine::SendTap::pre
                                                                               : engine::SendTap::post);
            };
            db_slider(return_level_[i], juce::String("Return ") + send_names[i], 0.0);
            return_level_[i].onValueChange = [this, to_db, i] {
                (void)engine_.set_return_level(i, to_db(return_level_[i].getValue()));
            };
            for (auto* c : std::initializer_list<juce::Component*>{&send_amount_[i], &send_pre_[i], &return_level_[i]}) {
                addAndMakeVisible(*c);
            }
        }
        return_readout_.setFont(mono);
        addAndMakeVisible(return_readout_);
    }
    // DELAY (issue #49): return A's delay (engine-wide, not per track).
    {
        const auto set = [this](engine::DelayParam p, float v) { (void)engine_.set_return_delay_param(p, v); };
        delay_on_.onClick = [this] { engine_.set_return_delay_on(delay_on_.getToggleState()); };
        delay_free_.setTooltip("FREE: the time in ms; off: synced to the tempo");
        delay_free_.onClick = [this, set] {
            set(engine::DelayParam::time_mode, delay_free_.getToggleState() ? 1.0f : 0.0f);
            update_delay_controls();
        };
        for (int d = 0; d < engine::TremoloEffect::division_count; ++d) {
            for (int f = 0; f < engine::TremoloEffect::feel_count; ++f) {
                delay_division_.addItem(engine::TremoloEffect::division_name(d, f), 1 + d * 3 + f);
            }
        }
        delay_division_.setTooltip("Synced time");
        delay_division_.onChange = [this, set] {
            const int id = delay_division_.getSelectedId() - 1;
            if (id >= 0) {
                set(engine::DelayParam::division, static_cast<float>(id / 3));
                set(engine::DelayParam::feel, static_cast<float>(id % 3));
            }
        };
        static constexpr engine::DelayParam knobs[5] = {engine::DelayParam::free_ms, engine::DelayParam::feedback,
                                                       engine::DelayParam::hp_hz, engine::DelayParam::lp_hz,
                                                       engine::DelayParam::mix};
        for (std::size_t i = 0; i < 5; ++i) {
            const auto p = knobs[i];
            const auto& info = engine::delay_param_info(p);
            auto& s = delay_params_[i];
            s.setSliderStyle(juce::Slider::LinearHorizontal);
            s.setTextBoxStyle(juce::Slider::TextBoxRight, false, 64, 22);
            const bool hz = p == engine::DelayParam::hp_hz || p == engine::DelayParam::lp_hz;
            s.setRange(info.min, info.max, hz || p == engine::DelayParam::free_ms ? 1.0 : 0.01);
            if (hz) {
                s.setSkewFactorFromMidPoint(p == engine::DelayParam::hp_hz ? 300.0 : 2000.0);
            } else if (p == engine::DelayParam::free_ms) {
                s.setSkewFactorFromMidPoint(300.0);
            }
            s.setTextValueSuffix(juce::String(" ") + info.unit);
            s.setTooltip(juce::String("Delay ") + info.name);
            s.setValue(info.def, juce::dontSendNotification);
            s.setDoubleClickReturnValue(true, info.def);
            s.onValueChange = [set, p, &s] { set(p, static_cast<float>(s.getValue())); };
            addAndMakeVisible(s);
        }
        delay_ping_.setTooltip("PING: ping-pong; off: ST (stereo)");
        delay_ping_.onClick = [this, set] { set(engine::DelayParam::ping_pong, delay_ping_.getToggleState() ? 1.0f : 0.0f); };
        delay_tail_.setTooltip("Tail on Stop: the repeats ring on when the transport stops");
        delay_tail_.onClick = [this, set] {
            set(engine::DelayParam::tail_on_stop, delay_tail_.getToggleState() ? 1.0f : 0.0f);
        };
        for (auto* c : std::initializer_list<juce::Component*>{&delay_on_, &delay_free_, &delay_division_, &delay_ping_,
                                                              &delay_tail_}) {
            addAndMakeVisible(*c);
        }
        update_delay_controls();
    }
    // REVERB (issue #50): return B's reverb (engine-wide, not per track).
    {
        const auto set = [this](engine::ReverbParam p, float v) { (void)engine_.set_return_reverb_param(p, v); };
        reverb_on_.onClick = [this] { engine_.set_return_reverb_on(reverb_on_.getToggleState()); };
        static constexpr engine::ReverbParam knobs[5] = {engine::ReverbParam::size, engine::ReverbParam::decay,
                                                        engine::ReverbParam::pre_delay, engine::ReverbParam::damp,
                                                        engine::ReverbParam::width};
        for (std::size_t i = 0; i < 5; ++i) {
            const auto p = knobs[i];
            const auto& info = engine::reverb_param_info(p);
            auto& s = reverb_params_[i];
            s.setSliderStyle(juce::Slider::LinearHorizontal);
            s.setTextBoxStyle(juce::Slider::TextBoxRight, false, 64, 22);
            s.setRange(info.min, info.max, p == engine::ReverbParam::pre_delay ? 1.0 : 0.01);
            if (p == engine::ReverbParam::decay) {
                s.setSkewFactorFromMidPoint(2.0);
            }
            s.setTextValueSuffix(juce::String(" ") + info.unit);
            s.setTooltip(juce::String("Reverb ") + info.name);
            s.setValue(info.def, juce::dontSendNotification);
            s.setDoubleClickReturnValue(true, info.def);
            s.onValueChange = [set, p, &s] { set(p, static_cast<float>(s.getValue())); };
            addAndMakeVisible(s);
        }
        reverb_freeze_.setTooltip("FREEZE: the tail holds, the input is muted");
        reverb_freeze_.onClick = [this, set] {
            set(engine::ReverbParam::freeze, reverb_freeze_.getToggleState() ? 1.0f : 0.0f);
        };
        reverb_tail_.setTooltip("Tail on Stop: the tail rings on when the transport stops");
        reverb_tail_.onClick = [this, set] {
            set(engine::ReverbParam::tail_on_stop, reverb_tail_.getToggleState() ? 1.0f : 0.0f);
        };
        for (auto* c : std::initializer_list<juce::Component*>{&reverb_on_, &reverb_freeze_, &reverb_tail_}) {
            addAndMakeVisible(*c);
        }
        update_reverb_controls();
    }
    // MASTER (issue #51): COMP ▸ LIMIT on MAIN, the master fader, CLIP.
    {
        mcomp_on_.setTooltip("Master compressor (before the limiter)");
        mcomp_on_.onClick = [this] { engine_.set_master_comp_on(mcomp_on_.getToggleState()); };
        mcomp_auto_.onClick = [this] {
            engine_.set_master_comp_auto_makeup(mcomp_auto_.getToggleState());
            update_master_controls();
        };
        for (std::size_t i = 0; i < engine::comp_param_count; ++i) {
            const auto p = static_cast<engine::CompParam>(i);
            const auto& info = engine::comp_param_info(p);
            auto& s = mcomp_params_[i];
            s.setSliderStyle(juce::Slider::LinearHorizontal);
            s.setTextBoxStyle(juce::Slider::TextBoxRight, false, 64, 22);
            s.setRange(info.min, info.max, p == engine::CompParam::release ? 1.0 : 0.1);
            if (p == engine::CompParam::attack || p == engine::CompParam::release) {
                s.setSkewFactorFromMidPoint(p == engine::CompParam::attack ? 5.0 : 150.0);
            } else if (p == engine::CompParam::ratio) {
                s.setSkewFactorFromMidPoint(4.0);
            }
            s.setTextValueSuffix(juce::String(" ") + info.unit);
            s.setTooltip(juce::String("Master comp ") + info.name);
            s.setValue(info.def, juce::dontSendNotification);
            s.setDoubleClickReturnValue(true, info.def);
            s.onValueChange = [this, p, &s] {
                (void)engine_.set_master_comp_param(p, static_cast<float>(s.getValue()));
                if (p == engine::CompParam::threshold || p == engine::CompParam::ratio) {
                    update_master_controls(); // AUTO's makeup follows
                }
            };
            addAndMakeVisible(s);
        }
        mcomp_gr_.setFont(mono);
        mcomp_gr_.setColour(juce::Label::textColourId, juce::Colours::lightgrey); // grey, never red (ADR 0066)

        limit_on_.setTooltip("Master limiter: always last; ON / OFF changes the output latency");
        limit_on_.onClick = [this] { engine_.set_master_limit_on(limit_on_.getToggleState()); };
        limit_tp_.setTooltip("True Peak: inter-sample peaks too (adds 16 frames of latency)");
        limit_tp_.onClick = [this] { engine_.set_master_limit_true_peak(limit_tp_.getToggleState()); };
        for (std::size_t i = 0; i < engine::limit_param_count; ++i) {
            const auto p = static_cast<engine::LimitParam>(i);
            const auto& info = engine::limit_param_info(p);
            auto& s = limit_params_[i];
            s.setSliderStyle(juce::Slider::LinearHorizontal);
            s.setTextBoxStyle(juce::Slider::TextBoxRight, false, 64, 22);
            s.setRange(info.min, info.max, p == engine::LimitParam::release ? 1.0 : 0.1);
            if (p == engine::LimitParam::release) {
                s.setSkewFactorFromMidPoint(100.0);
            }
            s.setTextValueSuffix(juce::String(" ") + info.unit);
            s.setTooltip(juce::String("Limiter ") + info.name);
            s.setValue(info.def, juce::dontSendNotification);
            s.setDoubleClickReturnValue(true, info.def);
            s.onValueChange = [this, p, &s] { (void)engine_.set_master_limit_param(p, static_cast<float>(s.getValue())); };
            addAndMakeVisible(s);
        }
        master_level_.setSliderStyle(juce::Slider::LinearHorizontal);
        master_level_.setTextBoxStyle(juce::Slider::TextBoxRight, false, 64, 22);
        master_level_.setRange(-60.0, 0.0, 0.1); // cut only; -60 is -inf
        master_level_.setSkewFactorFromMidPoint(-12.0);
        master_level_.setTextValueSuffix(" dB");
        master_level_.setTooltip("Master fader (after the limiter, cut only); -60 is -inf");
        master_level_.setValue(0.0, juce::dontSendNotification);
        master_level_.setDoubleClickReturnValue(true, 0.0);
        master_level_.onValueChange = [this] {
            const double v = master_level_.getValue();
            (void)engine_.set_master_level_db(v <= -60.0 ? -std::numeric_limits<float>::infinity()
                                                         : static_cast<float>(v));
        };
        limit_readout_.setFont(mono);
        limit_readout_.setColour(juce::Label::textColourId, juce::Colours::lightgrey);
        clip_.setTooltip("Lit when MAIN went above 0 dBFS; tap to clear");
        clip_.onClick = [this] {
            engine_.clear_master_clip();
            readout_.main_clip = false;
            update_master_text();
        };
        for (auto* c : std::initializer_list<juce::Component*>{&mcomp_on_, &mcomp_auto_, &mcomp_gr_, &limit_on_, &limit_tp_,
                                                              &master_level_, &limit_readout_, &clip_}) {
            addAndMakeVisible(*c);
        }
        update_master_controls();
    }
    // CUE (issue #52): the pair among the device's outputs, CUE MIX, the
    // CUE level; the selected track's CUE toggle.
    {
        cue_pair_.setTooltip("CUE output pair (needs a device with 4 or more outputs)");
        cue_pair_.onChange = [this] {
            const int id = cue_pair_.getSelectedId();
            if (id <= 0) {
                return; // NEEDS 4 OUTS
            }
            const juce::String error = adapter_.set_cue_pair(id - 1); // id 1: none
            if (error.isNotEmpty()) {
                cue_readout_.setText("CUE: " + error, juce::dontSendNotification);
            }
        };
        cue_mix_.setSliderStyle(juce::Slider::LinearHorizontal);
        cue_mix_.setTextBoxStyle(juce::Slider::TextBoxRight, false, 84, 22);
        cue_mix_.setRange(0.0, 100.0, 1.0);
        cue_mix_.textFromValueFunction = [](double v) {
            const int m = juce::roundToInt(v);
            return "M" + juce::String(m) + "/C" + juce::String(100 - m);
        };
        cue_mix_.valueFromTextFunction = [](const juce::String& text) {
            return text.trim().trimCharactersAtStart("Mm").getDoubleValue();
        };
        cue_mix_.setTooltip("CUE MIX: MAIN's share in the cue output (30/70 by default)");
        cue_mix_.setValue(static_cast<double>(engine_.cue_mix()) * 100.0, juce::dontSendNotification);
        cue_mix_.setDoubleClickReturnValue(true, 30.0);
        cue_mix_.onValueChange = [this] { (void)engine_.set_cue_mix(static_cast<float>(cue_mix_.getValue() / 100.0)); };
        cue_level_.setSliderStyle(juce::Slider::LinearHorizontal);
        cue_level_.setTextBoxStyle(juce::Slider::TextBoxRight, false, 64, 22);
        cue_level_.setRange(-60.0, 6.0, 0.1); // -60 is -inf
        cue_level_.setSkewFactorFromMidPoint(-12.0);
        cue_level_.setTextValueSuffix(" dB");
        cue_level_.setTooltip("CUE level; -60 is -inf");
        cue_level_.setValue(0.0, juce::dontSendNotification);
        cue_level_.setDoubleClickReturnValue(true, 0.0);
        cue_level_.onValueChange = [this] {
            const double v = cue_level_.getValue();
            (void)engine_.set_cue_level_db(v <= -60.0 ? -std::numeric_limits<float>::infinity() : static_cast<float>(v));
        };
        cue_readout_.setFont(mono);
        cue_readout_.setColour(juce::Label::textColourId, juce::Colours::lightgrey);
        cue_.setTooltip("The selected track to CUE instead of MAIN (its sends held)");
        cue_.onClick = [this] {
            (void)engine_.set_track_cue(static_cast<std::size_t>(track_.getSelectedId() - 1), cue_.getToggleState());
        };
        for (auto* c : std::initializer_list<juce::Component*>{&cue_pair_, &cue_mix_, &cue_level_, &cue_readout_, &cue_}) {
            addAndMakeVisible(*c);
        }
    }
    // CLICK (issue #78, ADR 0066, 0070): the top bar's on/off and MASTER's
    // level, route and count-in.
    {
        click_.setTooltip("CLICK: a click on each beat while the transport plays (accent on the bar)");
        click_.setToggleState(engine_.click_on(), juce::dontSendNotification);
        click_.onClick = [this] { engine_.set_click_on(click_.getToggleState()); };
        click_level_.setSliderStyle(juce::Slider::LinearHorizontal);
        click_level_.setTextBoxStyle(juce::Slider::TextBoxRight, false, 64, 22);
        click_level_.setRange(-60.0, 0.0, 0.1); // -60 is -inf
        click_level_.setTextValueSuffix(" dB");
        click_level_.setTooltip("Click level; -60 is -inf");
        click_level_.setValue(static_cast<double>(engine_.click_level_db()), juce::dontSendNotification);
        click_level_.setDoubleClickReturnValue(true, -6.0);
        click_level_.onValueChange = [this] {
            const double v = click_level_.getValue();
            (void)engine_.set_click_level_db(v <= -60.0 ? -std::numeric_limits<float>::infinity() : static_cast<float>(v));
        };
        click_route_.addItem("CLK>CUE", 1);
        click_route_.addItem("CLK>MAIN", 2);
        click_route_.setSelectedId(engine_.click_route() == engine::Engine::ClickRoute::main ? 2 : 1,
                                   juce::dontSendNotification);
        click_route_.setTooltip("Click route: CUE (MAIN while there is no cue pair) or MAIN");
        click_route_.onChange = [this] {
            engine_.set_click_route(click_route_.getSelectedId() == 2 ? engine::Engine::ClickRoute::main
                                                                       : engine::Engine::ClickRoute::cue);
        };
        count_in_.addItem("NO COUNT", 1);
        count_in_.addItem("COUNT 1", 2);
        count_in_.addItem("COUNT 2", 3);
        count_in_.setSelectedId(static_cast<int>(engine_.count_in_bars()) + 1, juce::dontSendNotification);
        count_in_.setTooltip("Count-in: bars of click before PLAY starts the transport");
        count_in_.onChange = [this] {
            (void)engine_.set_count_in_bars(static_cast<std::uint32_t>(std::max(1, count_in_.getSelectedId()) - 1));
        };
        for (auto* c : std::initializer_list<juce::Component*>{&click_, &click_level_, &click_route_, &count_in_}) {
            addAndMakeVisible(*c);
        }
    }
    // PANIC (issue #53, ADR 0066): on the press, every note off; held for
    // 1 s it becomes a HOLD (timerCallback). HOLD at once: the tails too.
    {
        const auto red = juce::Colour(0xffb01818);
        panic_.setColour(juce::TextButton::buttonColourId, red);
        panic_.setColour(juce::TextButton::buttonOnColourId, red.brighter(0.4f));
        panic_.setTriggeredOnMouseDown(true);
        panic_.setTooltip("PANIC: every note off (Esc Esc). Hold 1 s: also clear the delay and reverb tails");
        panic_.onClick = [this] {
            (void)engine_.panic(false);
            panic_down_ms_ = juce::Time::getMillisecondCounterHiRes();
            panic_held_sent_ = false;
        };
        panic_hold_.setColour(juce::TextButton::buttonColourId, red.darker(0.3f));
        panic_hold_.setTooltip("PANIC HOLD: every note off, the delay and reverb tails and the FX state cleared");
        panic_hold_.onClick = [this] { (void)engine_.panic(true); };
        addAndMakeVisible(panic_);
        addAndMakeVisible(panic_hold_);
    }
    update_track_controls();

    // Tempo (issue #19): a set_tempo command; the grid moves from its next beat.
    tempo_label_.setText("Tempo BPM", juce::dontSendNotification);
    tempo_label_.setFont(mono);
    tempo_.setFont(mono);
    tempo_.setText(juce::String(engine_.tempo_bpm(), 2), false);
    tempo_.onReturnKey = [this] { apply_tempo(); };
    tempo_.onFocusLost = [this] { apply_tempo(); };
    grid_readout_.setFont(mono);
    // Transport (issue #30): PLAY starts on the grid's next bar line, STOP at once.
    transport_play_.onClick = [this] {
        (void)engine_.push_command(engine::Command::make_transport(engine::TransportAction::start));
    };
    transport_stop_.onClick = [this] {
        (void)engine_.push_command(engine::Command::make_transport(engine::TransportAction::stop));
    };
    // Clips (issue #32): a hard-coded 2-bar test clip (1/16 steps) on the
    // selected track: a C minor arpeggio on the beats and a C3 pulse between
    // them. It loops in phase with the transport; idle while it is stopped.
    {
        engine::ClipContents c;
        c.name = "TEST CLIP";
        c.bars = 2;
        const int arp[] = {60, 63, 67, 72, 67, 63, 60, 55};
        for (int beat = 0; beat < 8; ++beat) {
            engine::ClipNote n;
            n.pitch = static_cast<std::uint8_t>(arp[beat]);
            n.start = static_cast<engine::ClipTick>(beat) * engine::ticks_per_beat;
            n.length = 480;
            n.velocity = beat % 4 == 0 ? 120 : 90;
            c.notes.push_back(n);
            engine::ClipNote off = n;
            off.pitch = 48;
            off.start += 720; // the last 1/16 of the beat
            off.length = 120;
            off.velocity = 70;
            c.notes.push_back(off);
        }
        test_clip_ = engine_.clip_store().create(std::move(c));
    }
    clip_play_.onClick = [this] { (void)engine_.launch_clip(instrument_, test_clip_); };
    clip_stop_.onClick = [this] { (void)engine_.launch_stop(instrument_); };
    launch_quantize_.addItem("Q: BAR", static_cast<int>(engine::LaunchQuantize::bar));
    launch_quantize_.addItem("Q: BEAT", static_cast<int>(engine::LaunchQuantize::beat));
    launch_quantize_.addItem("Q: NOW", static_cast<int>(engine::LaunchQuantize::immediate));
    launch_quantize_.setSelectedId(static_cast<int>(engine_.launch_quantize()), juce::dontSendNotification);
    launch_quantize_.onChange = [this] {
        engine_.set_launch_quantize(static_cast<engine::LaunchQuantize>(launch_quantize_.getSelectedId()));
    };
    // + ADD LAST (issue #35): into the selected track's current clip; with none,
    // a new clip of the chosen length, launched on the track.
    for (const int bars : {1, 2, 4, 8}) {
        add_last_bars_.addItem("NEW: " + juce::String(bars) + (bars == 1 ? " BAR" : " BARS"), bars);
    }
    add_last_bars_.setSelectedId(2, juce::dontSendNotification);
    add_last_.onClick = [this] {
        engine::AddLastOptions options;
        options.new_bars = static_cast<std::uint32_t>(std::max(1, add_last_bars_.getSelectedId()));
        const engine::AddLastResult r = engine_.add_last(instrument_, options);
        if (r.clip == engine::no_clip) {
            add_last_last_ = "nothing played";
            return;
        }
        if (r.created) {
            (void)engine_.launch_clip(instrument_, r.clip);
        }
        const auto clip = engine_.clip_store().get(r.clip);
        add_last_last_ = "+" + juce::String(static_cast<int>(r.added)) + " into " +
                         juce::String(clip ? clip->name() : std::string()) + " v" +
                         juce::String(static_cast<juce::int64>(r.version)) + (r.created ? " (new)" : "");
    };
    for (auto* c : std::initializer_list<juce::Component*>{&tempo_label_, &tempo_, &grid_readout_, &transport_play_,
                                                          &transport_stop_, &clip_play_, &clip_stop_,
                                                          &launch_quantize_, &add_last_, &add_last_bars_}) {
        addAndMakeVisible(*c);
    }

    // ● REC (issue #36): arms the selected track; the pass starts on the bar
    // line (the transport too, if stopped) and REC again stops on the bar line,
    // twice at once. With no clip the pass makes one of the ADD LAST length.
    rec_.setButtonText(juce::String::fromUTF8("\xe2\x97\x8f REC"));
    rec_mode_.addItem("ODUB", 1);
    rec_mode_.addItem("REPL", 2);
    rec_mode_.setSelectedId(1, juce::dontSendNotification);
    rec_quantize_.setToggleState(true, juce::dontSendNotification);
    rec_.onClick = [this] {
        engine::RecordOptions options;
        options.mode = rec_mode_.getSelectedId() == 2 ? engine::RecordMode::replace : engine::RecordMode::overdub;
        options.quantize = rec_quantize_.getToggleState();
        options.new_bars = static_cast<std::uint32_t>(std::max(1, add_last_bars_.getSelectedId()));
        (void)engine_.press_rec(instrument_, options);
    };
    addAndMakeVisible(step_grid_); // issue #37
    addAndMakeVisible(recent_clips_); // issue #38
    for (auto* c : std::initializer_list<juce::Component*>{&rec_, &rec_mode_, &rec_quantize_, &rec_readout_}) {
        addAndMakeVisible(*c);
    }

    // STOP (issue #14): arms; at the bar line the selected track keeps its
    // last N bars. A length that does not fit at the tempo is disabled, with
    // its reason.
    stop_.onClick = [this] { (void)engine_.press_stop(static_cast<std::size_t>(track_.getSelectedId() - 1)); };
    for (const std::uint32_t bars : engine::take_lengths) {
        take_length_.addItem("Keep last " + juce::String(static_cast<int>(bars)), static_cast<int>(bars));
    }
    take_length_.onChange = [this] {
        const auto c = engine_.set_take_length(static_cast<std::size_t>(track_.getSelectedId() - 1),
                                               static_cast<std::uint32_t>(take_length_.getSelectedId()));
        take_refused_ = c.fits ? juce::String() : juce::String(c.reason());
        update_take_controls();
    };
    take_readout_.setFont(mono);
    library_readout_.setFont(mono);
    for (auto* c : std::initializer_list<juce::Component*>{&stop_, &take_length_, &take_readout_, &library_readout_}) {
        addAndMakeVisible(*c);
    }
    update_take_controls();

    // A/B (issue #17): STOP INTO B keeps the take into B (A stays); with
    // "Load into B" ticked, the next RECENT SOUNDS pick, file or drop goes
    // into B. Balance 0 = A only .. 1 = B only; B offset in semitones.
    stop_b_.onClick = [this] {
        (void)engine_.press_stop(static_cast<std::size_t>(track_.getSelectedId() - 1), engine::SoundSlot::b);
    };
    balance_label_.setText("A/B bal", juce::dontSendNotification);
    balance_.setText(juce::String(sound_->zone.balance, 2), false);
    b_offset_label_.setText("B ST", juce::dontSendNotification);
    b_offset_.setText(juce::String(sound_->zone.b_offset_semitones), false);
    b_trim_label_.setText("B S, E", juce::dontSendNotification);
    b_readout_.setFont(mono);
    for (auto* e : {&balance_, &b_offset_, &b_start_, &b_end_}) {
        e->setFont(mono);
        e->onReturnKey = [this] { apply_b(); };
        e->onFocusLost = [this] { apply_b(); };
    }
    for (auto* c : std::initializer_list<juce::Component*>{&stop_b_, &load_into_b_, &balance_label_, &balance_,
                                                            &b_offset_label_, &b_offset_, &b_trim_label_, &b_start_,
                                                            &b_end_, &b_readout_}) {
        addAndMakeVisible(*c);
    }

    // RECENT SOUNDS (issue #20): the take library's index, newest first.
    recent_title_.setFont(mono);
    recent_title_.setText(recent_ != nullptr ? "RECENT SOUNDS: opening..." : "RECENT SOUNDS: off", juce::dontSendNotification);
    recent_status_.setFont(mono);
    recent_list_.setModel(this);
    recent_list_.setRowHeight(24);
    recent_list_.setColour(juce::ListBox::backgroundColourId, juce::Colours::black);
    for (auto* c : std::initializer_list<juce::Component*>{&recent_title_, &recent_status_, &recent_list_}) {
        addAndMakeVisible(*c);
    }

    // OPEN FILE... (issue #21): LOAD ends with it; a dropped file does the same.
    open_file_.setEnabled(recent_ != nullptr);
    open_file_.onClick = [this] { open_file(); };
    addAndMakeVisible(open_file_);
    // S and E snap (ADR 0025); the test tone is free.
    free_snap_.onClick = [this] { apply_shape(); };
    addAndMakeVisible(free_snap_);

    // FWD / REV / P-P (issues #16, #22): the zone's direction, a click steps
    // to the next; sounding notes turn around. P-P without the loop is
    // refused with its reason (ADR 0025).
    direction_.onClick = [this] {
        using engine::PlayDirection;
        const PlayDirection d = sound_->zone.direction;
        set_direction(d == PlayDirection::forward   ? PlayDirection::reverse
                      : d == PlayDirection::reverse ? PlayDirection::ping_pong
                                                    : PlayDirection::forward);
    };
    addAndMakeVisible(direction_);

    // Loop (issue #22): on places it on the last bar of S..E, snapped; the
    // points and the X-Fade are live while notes sound.
    loop_.onClick = [this] {
        engine::ZoneLoop loop = sound_->zone.loop;
        if (loop_.getToggleState() && sound_->zone.source == nullptr) {
            loop_.setToggleState(false, juce::dontSendNotification); // the track has no sound to loop
            return;
        }
        if (loop_.getToggleState()) {
            const auto& source = *sound_->zone.source;
            const engine::SoundShape& shape = sound_->zone.shape;
            const engine::TrimSnap snap = free_snap_.getToggleState() ? engine::TrimSnap::free : snap_;
            loop = engine::default_loop(source, engine::read_shape(source, shape), snap, shape.tempo_bpm,
                                        shape.beats_per_bar);
            loop.crossfade_ms = std::clamp(crossfade_.getText().getDoubleValue(), 0.0, engine::ZoneLoop::max_crossfade_ms);
        } else {
            loop.on = false;
        }
        sound_->zone.loop = loop;
        if (!loop.on && sound_->zone.direction == engine::PlayDirection::ping_pong) {
            sound_->zone.direction = engine::PlayDirection::forward; // P-P needs the loop
        }
        direction_refused_.clear();
        update_loop_controls();
        engine_.publish(instrument_, std::make_unique<engine::ProjectSnapshot>(*sound_));
    };
    crossfade_label_.setText("X-Fade ms", juce::dontSendNotification);
    crossfade_.setText(juce::String(engine::ZoneLoop::default_crossfade_ms, 1), false);
    loop_readout_.setFont(mono);
    for (auto* e : {&loop_start_, &loop_end_, &crossfade_}) {
        e->onReturnKey = [this] { apply_loop(); };
        e->onFocusLost = [this] { apply_loop(); };
    }
    for (auto* c : std::initializer_list<juce::Component*>{&loop_, &loop_start_, &loop_end_, &crossfade_label_,
                                                            &crossfade_, &loop_readout_}) {
        addAndMakeVisible(*c);
    }
    update_loop_controls();

    // Tape length (issue #23): off by default; on: 8 s, no rewind (ADR 0010).
    // Taken at each note on.
    tape_.onClick = [this] { apply_tape(); };
    // RESTART / RESUME (issue #26): a click flips it.
    tape_mode_.onClick = [this] {
        const bool resume = sound_->zone.tape.mode == engine::TapeMode::resume;
        tape_mode_.setButtonText(resume ? "RESTART" : "RESUME");
        apply_tape();
    };
    tape_length_label_.setText("Length s", juce::dontSendNotification);
    tape_length_.setText(juce::String(engine::TapeLength::default_length_seconds, 2), false);
    tape_rewind_label_.setText("Rewind s", juce::dontSendNotification);
    tape_rewind_.setText(juce::String(0.0, 2), false);
    tape_readout_.setFont(mono);
    for (auto* e : {&tape_length_, &tape_rewind_}) {
        e->onReturnKey = [this] { apply_tape(); };
        e->onFocusLost = [this] { apply_tape(); };
    }
    for (auto* c : std::initializer_list<juce::Component*>{&tape_, &tape_mode_, &tape_length_label_, &tape_length_,
                                                            &tape_rewind_label_, &tape_rewind_, &tape_readout_}) {
        addAndMakeVisible(*c);
    }
    update_tape_text();

    // Amp ADSR (issue #18): A, D, R in ms and S 0-1, for the zone (A and B
    // together). Sounding notes follow a change (the sustain glides).
    amp_label_.setText("AMP A D S R", juce::dontSendNotification);
    amp_readout_.setFont(mono);
    for (auto* e : {&amp_attack_, &amp_decay_, &amp_sustain_, &amp_release_}) {
        e->setFont(mono);
        e->onReturnKey = [this] { apply_amp(); };
        e->onFocusLost = [this] { apply_amp(); };
    }
    for (auto* c : std::initializer_list<juce::Component*>{&amp_label_, &amp_attack_, &amp_decay_, &amp_sustain_,
                                                            &amp_release_, &amp_readout_}) {
        addAndMakeVisible(*c);
    }
    {
        const engine::AmpEnvelopeSettings& amp = sound_->zone.amp;
        amp_attack_.setText(juce::String(amp.attack_seconds * 1000.0, 1), false);
        amp_decay_.setText(juce::String(amp.decay_seconds * 1000.0, 1), false);
        amp_sustain_.setText(juce::String(amp.sustain_level, 2), false);
        amp_release_.setText(juce::String(amp.release_seconds * 1000.0, 1), false);
    }
    apply_amp();

    // Filter (issue #24): one per note, on A + B, following the amp envelope.
    // The type button cycles OFF, LP, HP, BP; every change is live.
    filter_label_.setText("FILTER", juce::dontSendNotification);
    filter_readout_.setFont(mono);
    filter_type_.onClick = [this] {
        const juce::String t = filter_type_.getButtonText();
        filter_type_.setButtonText(t == "OFF" ? "LP" : t == "LP" ? "HP" : t == "HP" ? "BP" : "OFF");
        apply_filter();
    };
    for (auto* e : {&filter_cutoff_, &filter_reso_, &filter_env_}) {
        e->setFont(mono);
        e->onReturnKey = [this] { apply_filter(); };
        e->onFocusLost = [this] { apply_filter(); };
    }
    for (auto* c : std::initializer_list<juce::Component*>{&filter_label_, &filter_type_, &filter_cutoff_,
                                                            &filter_reso_, &filter_env_, &filter_readout_}) {
        addAndMakeVisible(*c);
    }
    {
        const engine::FilterSettings& f = sound_->zone.filter;
        filter_cutoff_.setText(juce::String(f.cutoff_hz, 0), false);
        filter_reso_.setText(juce::String(f.resonance, 2), false);
        filter_env_.setText(juce::String(f.env_octaves, 1), false);
    }
    apply_filter();

    // The test sound with its source, as is, so its key is detected now.
    engine_.publish(instrument_, std::make_unique<engine::ProjectSnapshot>(*sound_));

    // Clicking the window's background takes keyboard focus back from the
    // selector's lists, so the arrow keys shift the octave again.
    setWantsKeyboardFocus(true);

    window_start_ms_ = juce::Time::getMillisecondCounterHiRes();
    startTimerHz(30);
    update_status();
}

DeviceSetupComponent::~DeviceSetupComponent()
{
    stopTimer();
    recent_list_.setModel(nullptr);
}

void DeviceSetupComponent::paint(juce::Graphics&)
{
    if (!painted_) {
        painted_ = true;
        if (on_first_paint) {
            on_first_paint();
        }
    }
}

void DeviceSetupComponent::resized()
{
    auto area = getLocalBounds().reduced(8);
    play_.setBounds(area.removeFromBottom(80));
    area.removeFromBottom(8);
    {
        auto row = area.removeFromBottom(26);
        root_down_.setBounds(row.removeFromLeft(40).reduced(2, 0));
        root_up_.setBounds(row.removeFromLeft(40).reduced(2, 0));
        fine_label_.setBounds(row.removeFromLeft(70));
        fine_.setBounds(row.removeFromLeft(60).reduced(2, 0));
        set_root_.setBounds(row.removeFromLeft(160).reduced(2, 0));
        root_readout_.setBounds(row.reduced(4, 0));
    }
    {
        auto row = area.removeFromBottom(26);
        track_.setBounds(row.removeFromLeft(100).reduced(2, 0));
        source_.setBounds(row.removeFromLeft(240).reduced(2, 0));
        monitor_.setBounds(row.removeFromLeft(90).reduced(2, 0));
        track_readout_.setBounds(row.reduced(4, 0));
    }
    {
        auto row = area.removeFromBottom(26); // the selected track's channel (issue #41)
        level_label_.setBounds(row.removeFromLeft(48));
        level_.setBounds(row.removeFromLeft(260).reduced(2, 0));
        pan_label_.setBounds(row.removeFromLeft(36));
        pan_.setBounds(row.removeFromLeft(200).reduced(2, 0));
        mute_.setBounds(row.removeFromLeft(80).reduced(2, 0));
        cue_.setBounds(row.removeFromLeft(64).reduced(2, 0)); // issue #52
        channel_readout_.setBounds(row.reduced(4, 0));
    }
    {
        auto row = area.removeFromBottom(26); // the selected track's FX chain (issue #42)
        fx_label_.setBounds(row.removeFromLeft(48));
        for (auto& slot : fx_slots_) {
            slot.setBounds(row.removeFromLeft(110).reduced(2, 0));
        }
        fx_bypass_.setBounds(row.removeFromLeft(100).reduced(2, 0));
        for (auto& m : fx_meters_) {
            m.setBounds(row.removeFromLeft(72));
        }
    }
    {
        auto row = area.removeFromBottom(26); // the selected track's MIDI FX chain (issue #54)
        midi_fx_label_.setBounds(row.removeFromLeft(48));
        for (auto& slot : midi_fx_slots_) {
            slot.setBounds(row.removeFromLeft(110).reduced(2, 0));
        }
        midi_fx_bypass_.setBounds(row.removeFromLeft(100).reduced(2, 0));
    }
    {
        auto row = area.removeFromBottom(26); // the edited MIDI FX slot's arp (issue #55)
        arp_label_.setBounds(row.removeFromLeft(80));
        arp_mode_.setBounds(row.removeFromLeft(110).reduced(2, 0));
        arp_rate_.setBounds(row.removeFromLeft(80).reduced(2, 0));
        arp_octaves_.setBounds(row.removeFromLeft(80).reduced(2, 0));
        arp_gate_.setBounds(row.removeFromLeft(170).reduced(2, 0));
        arp_swing_.setBounds(row.removeFromLeft(180).reduced(2, 0));
        arp_latch_.setBounds(row.removeFromLeft(80).reduced(2, 0));
        arp_step_.setBounds(row.reduced(4, 0));
    }
    {
        auto row = area.removeFromBottom(26); // the edited MIDI FX slot's chorder (issue #56)
        chord_label_.setBounds(row.removeFromLeft(80));
        chord_shape_.setBounds(row.removeFromLeft(90).reduced(2, 0));
        chord_inversion_.setBounds(row.removeFromLeft(80).reduced(2, 0));
        chord_voicing_.setBounds(row.removeFromLeft(90).reduced(2, 0));
        chord_strum_.setBounds(row.removeFromLeft(180).reduced(2, 0));
        chord_sync_.setBounds(row.removeFromLeft(70).reduced(2, 0));
        chord_down_.setBounds(row.removeFromLeft(70).reduced(2, 0));
        chord_tilt_.setBounds(row.removeFromLeft(170).reduced(2, 0));
        chord_capture_.setBounds(row.removeFromLeft(100).reduced(2, 0));
    }
    {
        auto row = area.removeFromBottom(26); // the edited MIDI FX slot's offset (issue #57)
        offset_label_.setBounds(row.removeFromLeft(80));
        offset_amount_.setBounds(row.removeFromLeft(220).reduced(2, 0));
        offset_mode_.setBounds(row.removeFromLeft(110).reduced(2, 0));
        offset_down_.setBounds(row.removeFromLeft(44).reduced(2, 0));
        offset_up_.setBounds(row.removeFromLeft(44).reduced(2, 0));
        offset_zero_.setBounds(row.removeFromLeft(44).reduced(2, 0));
    }
    {
        auto row = area.removeFromBottom(26); // the edited slot's tremolo (issue #43)
        trem_label_.setBounds(row.removeFromLeft(80));
        trem_rate_.setBounds(row.removeFromLeft(80).reduced(2, 0));
        trem_hz_.setBounds(row.removeFromLeft(170).reduced(2, 0));
        trem_depth_.setBounds(row.removeFromLeft(160).reduced(2, 0));
        trem_shape_.setBounds(row.removeFromLeft(100).reduced(2, 0));
        trem_stereo_.setBounds(row.removeFromLeft(170).reduced(2, 0));
        trem_mix_.setBounds(row.removeFromLeft(160).reduced(2, 0));
        trem_launch_.setBounds(row.removeFromLeft(100).reduced(2, 0));
        trem_restart_.setBounds(row.removeFromLeft(80).reduced(2, 0));
    }
    {
        auto row = area.removeFromBottom(26); // the edited slot's distortion (issue #44)
        dist_label_.setBounds(row.removeFromLeft(80));
        dist_drive_.setBounds(row.removeFromLeft(180).reduced(2, 0));
        dist_tone_.setBounds(row.removeFromLeft(170).reduced(2, 0));
        dist_type_.setBounds(row.removeFromLeft(90).reduced(2, 0));
        dist_auto_.setBounds(row.removeFromLeft(100).reduced(2, 0));
        dist_output_.setBounds(row.removeFromLeft(180).reduced(2, 0));
        dist_mix_.setBounds(row.removeFromLeft(160).reduced(2, 0));
    }
    {
        auto row = area.removeFromBottom(26); // the edited slot's bitcrusher (issue #45)
        crush_label_.setBounds(row.removeFromLeft(80));
        crush_bits_.setBounds(row.removeFromLeft(180).reduced(2, 0));
        crush_down_.setBounds(row.removeFromLeft(200).reduced(2, 0));
        crush_dither_.setBounds(row.removeFromLeft(90).reduced(2, 0));
        crush_mix_.setBounds(row.removeFromLeft(160).reduced(2, 0));
    }
    {
        auto row = area.removeFromBottom(26); // the edited slot's filter (issue #46)
        filt_label_.setBounds(row.removeFromLeft(80));
        filt_mode_.setBounds(row.removeFromLeft(90).reduced(2, 0));
        filt_cutoff_.setBounds(row.removeFromLeft(260).reduced(2, 0));
        filt_reso_.setBounds(row.removeFromLeft(170).reduced(2, 0));
        filt_slope_.setBounds(row.removeFromLeft(90).reduced(2, 0));
        filt_mix_.setBounds(row.removeFromLeft(160).reduced(2, 0));
    }
    {
        auto row = area.removeFromBottom(26); // the selected track's compressor (issue #47)
        comp_on_.setBounds(row.removeFromLeft(72).reduced(2, 0));
        comp_auto_.setBounds(row.removeFromLeft(62).reduced(2, 0));
        static constexpr int widths[engine::comp_param_count] = {150, 130, 140, 150, 140, 130};
        for (std::size_t i = 0; i < engine::comp_param_count; ++i) {
            comp_params_[i].setBounds(row.removeFromLeft(widths[i]).reduced(2, 0));
        }
        comp_gr_.setBounds(row.removeFromLeft(110));
    }
    {
        auto row = area.removeFromBottom(26); // the selected track's sends, the Return levels (issue #48)
        send_label_.setBounds(row.removeFromLeft(56));
        for (std::size_t i = 0; i < 2; ++i) {
            send_amount_[i].setBounds(row.removeFromLeft(190).reduced(2, 0));
            send_pre_[i].setBounds(row.removeFromLeft(76).reduced(2, 0));
        }
        for (auto& r : return_level_) {
            r.setBounds(row.removeFromLeft(180).reduced(2, 0));
        }
        return_readout_.setBounds(row.reduced(4, 0));
    }
    {
        auto row = area.removeFromBottom(26); // return A's delay (issue #49)
        delay_on_.setBounds(row.removeFromLeft(72).reduced(2, 0));
        delay_free_.setBounds(row.removeFromLeft(62).reduced(2, 0));
        delay_division_.setBounds(row.removeFromLeft(80).reduced(2, 0));
        static constexpr int widths[5] = {160, 130, 150, 150, 120};
        for (std::size_t i = 0; i < 5; ++i) {
            delay_params_[i].setBounds(row.removeFromLeft(widths[i]).reduced(2, 0));
        }
        delay_ping_.setBounds(row.removeFromLeft(64).reduced(2, 0));
        delay_tail_.setBounds(row.removeFromLeft(64).reduced(2, 0));
    }
    {
        auto row = area.removeFromBottom(26); // return B's reverb (issue #50)
        reverb_on_.setBounds(row.removeFromLeft(88).reduced(2, 0));
        for (auto& s : reverb_params_) {
            s.setBounds(row.removeFromLeft(150).reduced(2, 0));
        }
        reverb_freeze_.setBounds(row.removeFromLeft(84).reduced(2, 0));
        reverb_tail_.setBounds(row.removeFromLeft(64).reduced(2, 0));
    }
    {
        auto row = area.removeFromBottom(26); // the master compressor (issue #51)
        mcomp_on_.setBounds(row.removeFromLeft(88).reduced(2, 0));
        mcomp_auto_.setBounds(row.removeFromLeft(62).reduced(2, 0));
        static constexpr int widths[engine::comp_param_count] = {150, 130, 140, 150, 140, 130};
        for (std::size_t i = 0; i < engine::comp_param_count; ++i) {
            mcomp_params_[i].setBounds(row.removeFromLeft(widths[i]).reduced(2, 0));
        }
        mcomp_gr_.setBounds(row.removeFromLeft(110));
    }
    {
        auto row = area.removeFromBottom(26); // the limiter, the master fader, CLIP (issue #51)
        limit_on_.setBounds(row.removeFromLeft(72).reduced(2, 0));
        static constexpr int widths[engine::limit_param_count] = {150, 150, 140};
        for (std::size_t i = 0; i < engine::limit_param_count; ++i) {
            limit_params_[i].setBounds(row.removeFromLeft(widths[i]).reduced(2, 0));
        }
        limit_tp_.setBounds(row.removeFromLeft(52).reduced(2, 0));
        master_level_.setBounds(row.removeFromLeft(190).reduced(2, 0));
        clip_.setBounds(row.removeFromRight(64).reduced(2, 0));
        limit_readout_.setBounds(row.reduced(4, 0));
    }
    {
        auto row = area.removeFromBottom(26); // CUE (issue #52)
        cue_pair_.setBounds(row.removeFromLeft(180).reduced(2, 0));
        cue_mix_.setBounds(row.removeFromLeft(240).reduced(2, 0));
        cue_level_.setBounds(row.removeFromLeft(200).reduced(2, 0));
        click_.setBounds(row.removeFromLeft(72).reduced(2, 0)); // issue #78
        click_level_.setBounds(row.removeFromLeft(170).reduced(2, 0));
        click_route_.setBounds(row.removeFromLeft(96).reduced(2, 0));
        count_in_.setBounds(row.removeFromLeft(96).reduced(2, 0));
        panic_hold_.setBounds(row.removeFromRight(64).reduced(2, 0)); // issue #53, far right
        panic_.setBounds(row.removeFromRight(80).reduced(2, 0));
        cue_readout_.setBounds(row.reduced(4, 0));
    }
    library_readout_.setBounds(area.removeFromBottom(22).reduced(4, 0));
    {
        auto row = area.removeFromBottom(26);
        stop_b_.setBounds(row.removeFromLeft(110).reduced(2, 0));
        load_into_b_.setBounds(row.removeFromLeft(110).reduced(2, 0));
        balance_label_.setBounds(row.removeFromLeft(64));
        balance_.setBounds(row.removeFromLeft(50).reduced(2, 0));
        b_offset_label_.setBounds(row.removeFromLeft(40));
        b_offset_.setBounds(row.removeFromLeft(44).reduced(2, 0));
        b_trim_label_.setBounds(row.removeFromLeft(56));
        b_start_.setBounds(row.removeFromLeft(80).reduced(2, 0));
        b_end_.setBounds(row.removeFromLeft(80).reduced(2, 0));
        b_readout_.setBounds(row.reduced(4, 0));
    }
    {
        auto row = area.removeFromBottom(26); // ● REC (issue #36)
        rec_.setBounds(row.removeFromLeft(100).reduced(2, 0));
        rec_mode_.setBounds(row.removeFromLeft(90).reduced(2, 0));
        rec_quantize_.setBounds(row.removeFromLeft(100).reduced(2, 0));
        rec_readout_.setBounds(row.reduced(4, 0));
    }
    {
        auto row = area.removeFromBottom(26);
        stop_.setBounds(row.removeFromLeft(100).reduced(2, 0));
        take_length_.setBounds(row.removeFromLeft(240).reduced(2, 0));
        take_readout_.setBounds(row.reduced(4, 0));
    }
    {
        auto row = area.removeFromBottom(26);
        tempo_label_.setBounds(row.removeFromLeft(100));
        tempo_.setBounds(row.removeFromLeft(80).reduced(2, 0));
        transport_play_.setBounds(row.removeFromLeft(70).reduced(2, 0));
        transport_stop_.setBounds(row.removeFromLeft(70).reduced(2, 0));
        clip_play_.setBounds(row.removeFromLeft(90).reduced(2, 0));
        clip_stop_.setBounds(row.removeFromLeft(90).reduced(2, 0));
        launch_quantize_.setBounds(row.removeFromLeft(90).reduced(2, 0));
        add_last_.setBounds(row.removeFromLeft(100).reduced(2, 0));
        add_last_bars_.setBounds(row.removeFromLeft(110).reduced(2, 0));
        grid_readout_.setBounds(row.reduced(4, 0));
    }
    area.removeFromBottom(4);
    shape_readout_.setBounds(area.removeFromBottom(22));
    {
        auto row = area.removeFromBottom(26);
        tape_.setBounds(row.removeFromLeft(70).reduced(2, 0));
        tape_mode_.setBounds(row.removeFromLeft(80).reduced(2, 0));
        tape_length_label_.setBounds(row.removeFromLeft(70));
        tape_length_.setBounds(row.removeFromLeft(60).reduced(2, 0));
        tape_rewind_label_.setBounds(row.removeFromLeft(70));
        tape_rewind_.setBounds(row.removeFromLeft(60).reduced(2, 0));
        tape_readout_.setBounds(row.reduced(4, 0));
    }
    {
        auto row = area.removeFromBottom(26);
        filter_label_.setBounds(row.removeFromLeft(100));
        filter_type_.setBounds(row.removeFromLeft(70).reduced(2, 0));
        for (auto* e : {&filter_cutoff_, &filter_reso_, &filter_env_}) {
            e->setBounds(row.removeFromLeft(70).reduced(2, 0));
        }
        filter_readout_.setBounds(row.reduced(4, 0));
    }
    {
        auto row = area.removeFromBottom(26);
        amp_label_.setBounds(row.removeFromLeft(100));
        for (auto* e : {&amp_attack_, &amp_decay_, &amp_sustain_, &amp_release_}) {
            e->setBounds(row.removeFromLeft(70).reduced(2, 0));
        }
        amp_readout_.setBounds(row.reduced(4, 0));
    }
    {
        auto row = area.removeFromBottom(26);
        loop_.setBounds(row.removeFromLeft(70).reduced(2, 0));
        loop_start_.setBounds(row.removeFromLeft(80).reduced(2, 0));
        loop_end_.setBounds(row.removeFromLeft(80).reduced(2, 0));
        crossfade_label_.setBounds(row.removeFromLeft(80));
        crossfade_.setBounds(row.removeFromLeft(60).reduced(2, 0));
        loop_readout_.setBounds(row.reduced(4, 0));
    }
    {
        auto row = area.removeFromBottom(26);
        shape_title_.setBounds(row.removeFromLeft(340));
        start_.setBounds(row.removeFromLeft(80).reduced(2, 0));
        end_.setBounds(row.removeFromLeft(80).reduced(2, 0));
        time_mode_.setBounds(row.removeFromLeft(100).reduced(2, 0));
        time_value_.setBounds(row.removeFromLeft(80).reduced(2, 0));
        free_snap_.setBounds(row.removeFromLeft(70).reduced(2, 0));
        direction_.setBounds(row.removeFromLeft(60).reduced(2, 0));
    }
    area.removeFromBottom(8);
    meter_.setBounds(area.removeFromBottom(64));
    area.removeFromBottom(8);
    {
        auto column = area.removeFromRight(std::min(440, area.getWidth() / 2));
        area.removeFromRight(8);
        step_grid_.setBounds(column.removeFromTop(230)); // issue #37
        column.removeFromTop(6);
        recent_clips_.setBounds(column.removeFromTop(std::min(200, column.getHeight() / 2))); // issue #38
        column.removeFromTop(6);
        recent_title_.setBounds(column.removeFromTop(22));
        recent_status_.setBounds(column.removeFromBottom(22));
        open_file_.setBounds(column.removeFromBottom(30).reduced(0, 2));
        recent_list_.setBounds(column);
    }
    status_.setBounds(area.removeFromBottom(130));
    selector_.setBounds(area);
}

// One engine event, in order: the app's view model drains the engine's queue
// (its single consumer) and passes each event here (issue #76).
void DeviceSetupComponent::handle_event(const engine::Event& e)
{
    switch (e.type) {
    case engine::EventType::input_level: {
        const auto c = e.payload.input_level.channel;
        if (c < EngineReadout::max_meter_channels) {
            const float peak = e.payload.input_level.peak;
            readout_.input_peak[c] = std::max(readout_.input_peak[c], peak);
            readout_.input_max[c] = std::max(readout_.input_max[c], peak);
        }
        ++readout_.input_events;
        break;
    }
    case engine::EventType::cpu_load: {
        const float load = e.payload.cpu_load.load;
        readout_.cpu_last = load;
        readout_.cpu_peak_window = std::max(readout_.cpu_peak_window, load);
        readout_.cpu_peak_ever = std::max(readout_.cpu_peak_ever, load);
        ++readout_.cpu_events;
        break;
    }
    case engine::EventType::voice_count:
        readout_.voices = e.payload.voice_count.active_voices;
        readout_.voices_max = std::max(readout_.voices_max, readout_.voices);
        break;
    case engine::EventType::track_level: {
        const auto t = e.payload.track_level.track;
        if (t < EngineReadout::max_tracks) {
            auto& peak = readout_.track_peak[t];
            peak[0] = std::max(peak[0], e.payload.track_level.left);
            peak[1] = std::max(peak[1], e.payload.track_level.right);
        }
        break;
    }
    case engine::EventType::meter: { // issue #41
        const auto& m = e.payload.meter;
        if (m.is_main() && (m.is_compressor_gr() || m.is_limiter_gr() || m.is_clip())) { // issue #51
            if (m.is_compressor_gr()) {
                readout_.master_comp_gr = m.left;
            } else if (m.is_limiter_gr()) {
                readout_.limit_gr = m.left;
            } else {
                readout_.main_clip = true;
            }
        } else if (m.is_compressor_gr()) { // issue #47: dB of gain reduction, not a peak
            if (m.channel < EngineReadout::max_tracks) {
                readout_.comp_gr[m.channel] = m.left;
            }
        } else if (m.is_fx_slot()) { // issue #62: an FX slot's output
            if (m.channel < EngineReadout::max_tracks && m.slot < 4) {
                auto& peak = readout_.fx_peak[m.channel][m.slot];
                peak[0] = std::max(peak[0], m.left);
                peak[1] = std::max(peak[1], m.right);
            }
        } else if (m.is_return()) { // issue #48: after the Return level
            auto& peak = readout_.return_peak[m.return_index()];
            peak[0] = std::max(peak[0], m.left);
            peak[1] = std::max(peak[1], m.right);
        } else if (m.is_cue()) { // issue #52: the CUE output
            readout_.cue_peak[0] = std::max(readout_.cue_peak[0], m.left);
            readout_.cue_peak[1] = std::max(readout_.cue_peak[1], m.right);
        } else if (m.is_main()) {
            readout_.main_peak[0] = std::max(readout_.main_peak[0], m.left);
            readout_.main_peak[1] = std::max(readout_.main_peak[1], m.right);
            readout_.main_clip = readout_.main_clip || m.left > 1.0f || m.right > 1.0f;
        } else if (m.channel < EngineReadout::max_tracks) {
            auto& peak = readout_.out_peak[m.channel];
            peak[0] = std::max(peak[0], m.left);
            peak[1] = std::max(peak[1], m.right);
        }
        break;
    }
    case engine::EventType::take_armed: {
        const auto t = e.payload.take_armed.track;
        if (t < EngineReadout::max_tracks) {
            auto& take = readout_.take[t];
            take.armed = e.payload.take_armed.armed;
            take.beats_left = e.payload.take_armed.beats_left;
            take.bars = e.payload.take_armed.bars;
        }
        break;
    }
    case engine::EventType::take: {
        const auto& r = e.payload.take;
        if (r.track < EngineReadout::max_tracks) {
            auto& take = readout_.take[r.track];
            switch (r.result) {
            case engine::TakeResult::kept:
                take.last = "KEPT " + juce::String(static_cast<int>(r.bars)) + " BARS";
                if (r.padded_frames > 0) {
                    take.last << " (padded " << juce::String(static_cast<double>(r.padded_frames) / engine_.sample_rate(), 2)
                              << " s)";
                }
                if (r.sound == 1) {
                    take_kept_into_b(r.track, engine_.last_take(r.track)); // STOP INTO B (issue #17)
                } else {
                    take_kept(r.track);
                }
                break;
            case engine::TakeResult::nothing_to_keep: take.last = "NOTHING TO KEEP"; break;
            case engine::TakeResult::lost: take.last = "TAKE LOST"; break;
            }
        }
        break;
    }
    case engine::EventType::midi_fx_step: { // issue #55: the edited arp's step, as it plays
        const auto& s = e.payload.midi_fx_step;
        if (s.track == static_cast<std::uint8_t>(track_.getSelectedId() - 1) && s.slot == midi_fx_edit_slot_) {
            arp_step_.setText(s.playing ? "STEP " + juce::String(s.step + 1) + "/" + juce::String(s.steps) + "  " +
                                              note_name(s.pitch)
                                        : juce::String("STOPPED"),
                              juce::dontSendNotification);
        }
        break;
    }
    case engine::EventType::clip_step: {
        const auto& s = e.payload.clip_step;
        if (s.track < EngineReadout::max_tracks) {
            auto& clip = readout_.clip[s.track];
            clip.playing = s.playing;
            clip.step = s.step;
            clip.steps = s.steps;
        }
        break;
    }
    case engine::EventType::clip_launch: {
        const auto& l = e.payload.clip_launch;
        if (l.track < EngineReadout::max_tracks) {
            auto& clip = readout_.clip[l.track];
            if (l.kind == engine::ClipLaunchKind::pending) {
                clip.pending = true;
                clip.pending_stop = l.clip == engine::no_clip;
            } else if (l.kind != engine::ClipLaunchKind::stopped || clip.pending_stop) {
                clip.pending = false; // started, cancelled, or the pending stop happened
            }
        }
        break;
    }
    case engine::EventType::clip_note: {
        const auto& n = e.payload.clip_note;
        if (n.track < EngineReadout::max_tracks) {
            readout_.clip[n.track].sounding[n.pitch & 127] = n.on;
        }
        break;
    }
    case engine::EventType::rec_armed:
        if (e.payload.rec.track < EngineReadout::max_tracks) {
            rec_beats_left_[e.payload.rec.track] = e.payload.rec.beats_left;
        }
        break;
    case engine::EventType::rec_started: // the readout polls rec_status()
    case engine::EventType::rec_stopped:
    case engine::EventType::playhead:
    case engine::EventType::transport:
    case engine::EventType::key_not_cached:
    case engine::EventType::key:      // the readout polls key_status()
    case engine::EventType::root_set: // ditto
    case engine::EventType::beat:     // the readout polls grid_beat_position()
        break;
    case engine::EventType::voice_position: {
        // Tape left (issue #23): collect a round, show it when complete.
        const auto& p = e.payload.voice_position;
        if (p.index == 0) {
            tape_round_count_ = 0;
        }
        if (p.count > 0 && !p.is_b() && p.track() == instrument_ && // the selected track's notes (issue #29)
            p.tape_left_ms != engine::VoicePositionEvent::no_tape && p.keymap_zone() < 0 &&
            tape_round_count_ < tape_round_.size()) {
            tape_round_[tape_round_count_++] = TapeLeft{p.note, p.tape_left_ms};
        }
        if (p.count == 0 || p.index + 1 == p.count) {
            juce::String text;
            for (std::size_t i = 0; i < tape_round_count_ && i < 8; ++i) {
                text << note_name(tape_round_[i].note) << " "
                     << juce::String(tape_round_[i].ms / 1000.0, 2) << " s  ";
            }
            if (tape_round_count_ > 8) {
                text << "+" << static_cast<int>(tape_round_count_ - 8);
            }
            tape_text_ = text;
            update_tape_text();
        }
        break;
    }
    }
}

void DeviceSetupComponent::timerCallback()
{
    const double now = juce::Time::getMillisecondCounterHiRes();
    // PANIC held for 1 s: HOLD (issue #53).
    if (panic_.isDown() && !panic_held_sent_ && now - panic_down_ms_ >= 1000.0) {
        panic_held_sent_ = true;
        (void)engine_.panic(true);
    }
    panic_.setToggleState(engine_.panic_holding(), juce::dontSendNotification);
    if (chord_capture_.getToggleState()) { // issue #56: armed until a chord is taken (shape turns CUSTOM)
        update_chord_controls();
    }
    if (now - window_start_ms_ >= 1000.0) {
        readout_.cpu_peak_shown = readout_.cpu_peak_window;
        readout_.cpu_peak_window = 0.0f;
        window_start_ms_ = now;
    }
    meter_.set_levels(readout_.input_peak, active_input_names(adapter_.manager()));
    for (float& level : readout_.input_peak) {
        level *= 0.85f; // meter fall-back, ~25 dB per second at 30 Hz
    }
    update_grid_text();
    update_track_text(); // before the fall-back below
    update_channel_text();
    update_fx_meter_text();
    update_comp_gr_text();
    update_return_text();
    update_master_text();
    update_rec_text();
    step_grid_.show(shown_clip(), instrument_); // edits come from the selected track (issue #39)
    recent_clips_.update();
    update_take_controls(); // the tempo may have moved a length in or out of the buffer
    update_take_text();
    update_b_text();
    update_recent();
    check_rate();
    for (auto& peak : readout_.track_peak) {
        peak[0] *= 0.85f;
        peak[1] *= 0.85f;
    }
    for (auto& peak : readout_.out_peak) {
        peak[0] *= 0.85f;
        peak[1] *= 0.85f;
    }
    for (auto& track_slots : readout_.fx_peak) {
        for (auto& peak : track_slots) {
            peak[0] *= 0.85f;
            peak[1] *= 0.85f;
        }
    }
    readout_.main_peak[0] *= 0.85f;
    readout_.main_peak[1] *= 0.85f;
    readout_.cue_peak[0] *= 0.85f;
    readout_.cue_peak[1] *= 0.85f;
    for (auto& peak : readout_.return_peak) {
        peak[0] *= 0.85f;
        peak[1] *= 0.85f;
    }
    if (active_input_names(adapter_.manager()) != source_inputs_) {
        update_track_controls(); // the device's inputs changed: rebuild the source list
    }
    update_status();
    if (on_tick) {
        on_tick();
    }
}

// CUE (issue #52, ADR 0066): the pair list follows the device's outputs; on
// a device with fewer than 4 the controls stay, dimmed, and say NEEDS 4 OUTS.
void DeviceSetupComponent::update_cue(const platform::DeviceStatus& s)
{
    const int outputs = s.open ? s.device_outputs : 0;
    if (outputs != cue_outputs_seen_) {
        cue_outputs_seen_ = outputs;
        cue_pair_.clear(juce::dontSendNotification);
        if (s.cue_available) {
            cue_pair_.addItem("CUE: none", 1);
            for (int p = 1; 2 * p + 2 <= outputs; ++p) {
                cue_pair_.addItem("CUE: Out " + juce::String(2 * p + 1) + "/" + juce::String(2 * p + 2), p + 1);
            }
        } else {
            cue_pair_.setTextWhenNothingSelected("NEEDS 4 OUTS");
        }
    }
    if (s.cue_available && cue_pair_.getSelectedId() != s.cue_pair + 1) {
        cue_pair_.setSelectedId(s.cue_pair + 1, juce::dontSendNotification);
    }
    const bool live = s.cue_available && s.cue_live;
    cue_pair_.setEnabled(s.cue_available);
    for (auto* c : std::initializer_list<juce::Component*>{&cue_mix_, &cue_level_, &cue_}) {
        c->setAlpha(live ? 1.0f : 0.4f); // dimmed, still settable (ADR 0066)
    }
    juce::String text;
    if (!s.cue_available) {
        text << "CUE needs 4 outs";
    } else if (!live) {
        text << "CUE off";
    } else {
        int cued = 0;
        int first = -1;
        for (std::size_t t = 0; t < engine_.track_count(); ++t) {
            if (engine_.track_cue(t)) {
                first = first < 0 ? static_cast<int>(t) : first;
                ++cued;
            }
        }
        const auto db = [](float v) {
            return v > 0.0f ? juce::String(20.0f * std::log10(v), 1) : juce::String("-inf");
        };
        text << (cued == 0 ? juce::String("CUE: no track")
                           : "CUE: T" + juce::String(first + 1) + (cued > 1 ? " +" + juce::String(cued - 1) : ""))
             << "  L " << db(readout_.cue_peak[0]) << " R " << db(readout_.cue_peak[1]) << " dB";
    }
    if (engine_.click_on() || engine_.count_in_beats_left() > 0) { // issue #78
        text << "  CLICK>" << (engine_.click_on_cue() ? "CUE" : "MAIN");
    }
    if (engine_.count_in_beats_left() > 0) {
        text << "  COUNT " << static_cast<int>(engine_.count_in_beats_left());
    }
    cue_readout_.setText(text, juce::dontSendNotification);
}

void DeviceSetupComponent::update_status()
{
    const auto s = adapter_.status();
    // Takes from inputs are shifted by the reported input latency (issue
    // #14); a driver that reports none counts as unknown (0 is used).
    engine_.set_input_latency(s.input_latency > 0 ? static_cast<std::int64_t>(s.input_latency) : -1);
    update_cue(s); // issue #52
    juce::String text;
    if (s.open) {
        text << "Driver: " << s.type_name << "    Output: " << s.output_device;
        if (s.input_device.isNotEmpty() && s.input_device != s.output_device) {
            text << "    Input: " << s.input_device;
        }
        text << "\n";
        text << "Rate: " << juce::String(s.sample_rate, 0) << " Hz    Buffer: " << s.buffer_size << " samples ("
             << ms(s.to_ms(s.buffer_size)) << ")\n";
        text << "Reported latency: input " << s.input_latency << " samples (" << ms(s.to_ms(s.input_latency))
             << "), output " << s.output_latency << " samples (" << ms(s.to_ms(s.output_latency)) << ")\n";
        text << "Channels: " << s.input_channels << " in, " << s.output_channels << " out    Xruns: "
             << (s.xruns >= 0 ? juce::String(s.xruns) : juce::String("n/a")) << "\n";
    } else if (s.opening) {
        // The device opens after the window is shown (issue #8). A driver
        // whose hardware is absent can hold the window for its own attempt.
        text << juce::String(juce::CharPointer_UTF8("Opening audio device\xe2\x80\xa6"));
        if (s.trying.isNotEmpty()) {
            text << " trying " << s.trying;
        }
        text << "\n\n\n\n";
    } else {
        text << "No audio device open" << (s.type_name.isNotEmpty() ? " (" + s.type_name + ")" : juce::String())
             << ". Pick a driver type and device above.\n\n\n\n";
    }
    text << "Engine CPU: " << percent(readout_.cpu_last) << "    peak (last second): "
         << percent(readout_.cpu_peak_shown) << "    Voices: " << static_cast<int>(readout_.voices)
         << "    Dropped events: " << static_cast<juce::int64>(engine_.dropped_events()) << "\n";
    if (s.stalled) {
        text << "Problem: the device stopped calling back (unplugged?). Pick another device.\n";
    }
    if (s.problem.isNotEmpty()) {
        text << "Problem: " << s.problem << "\n";
    }
    status_.setText(text, juce::dontSendNotification);
    update_play_text();
    update_shape_text();
    update_root_text();
}

void DeviceSetupComponent::update_root_text()
{
    const auto k = engine_.key_status();
    set_root_.setButtonText(k.set_root_armed ? "PLAY A KEY..." : "SET ROOT");
    set_root_.setToggleState(k.set_root_armed, juce::dontSendNotification);
    juce::String text;
    if (!k.keyed) {
        text << "Root: -";
    } else {
        const int cents = static_cast<int>(std::lround(k.root_cents));
        text << "ROOT " << note_name(k.root_note) << " " << (cents >= 0 ? "+" : "-")
             << juce::String(std::abs(cents)).paddedLeft('0', 2) << " CT    ";
        switch (k.origin) {
        case engine::RootOrigin::given: text << "(given)"; break;
        case engine::RootOrigin::detected:
            text << "(detected, " << juce::String(juce::roundToInt(100.0 * k.detection.confidence)) << "%)";
            break;
        case engine::RootOrigin::unknown: text << "(unknown: C3 = original pitch; SET ROOT?)"; break;
        case engine::RootOrigin::by_hand:
            text << "(by hand";
            if (k.detected && k.detection.known) {
                text << "; detected " << note_name(k.detection.note); // detection still runs (issue #25)
            }
            text << ")";
            break;
        }
        if (k.analyzing) {
            text << "    ANALYZING...";
        } else if (k.detected) {
            text << "    last analysis " << juce::String(1000.0 * k.analyses.last_seconds, 1) << " ms";
        }
        if (!fine_.hasKeyboardFocus(true)) {
            fine_.setText(juce::String(k.root_cents, 1), false);
        }
    }
    root_readout_.setText(text, juce::dontSendNotification);
}

// Source list ids: 1 none, 2 master, 100 + c input c (mono), 1000 + c inputs
// c and c + 1 (stereo pair).
void DeviceSetupComponent::update_track_controls()
{
    const auto track = static_cast<std::size_t>(track_.getSelectedId() - 1);
    const auto s = engine_.track_status(track);
    source_inputs_ = active_input_names(adapter_.manager());
    source_.clear(juce::dontSendNotification);
    source_.addItem("Source: none", 1);
    source_.addItem("Master (resample)", 2);
    for (int c = 0; c < source_inputs_.size(); ++c) {
        source_.addItem("In " + source_inputs_[c], 100 + c);
    }
    for (int c = 0; c + 1 < source_inputs_.size(); ++c) {
        source_.addItem("In " + source_inputs_[c] + " + " + source_inputs_[c + 1], 1000 + c);
    }
    int id = 1;
    switch (s.source.kind) {
    case engine::SourceKind::none: break;
    case engine::SourceKind::master: id = 2; break;
    case engine::SourceKind::input:
        id = static_cast<int>(s.source.first_channel) + (s.source.channels == 2 ? 1000 : 100);
        if (source_.indexOfItemId(id) < 0) { // a channel the device no longer has
            source_.addItem("In #" + juce::String(static_cast<int>(s.source.first_channel) + 1)
                                + (s.source.channels == 2 ? " (stereo, not open)" : " (not open)"),
                            id);
        }
        break;
    }
    source_.setSelectedId(id, juce::dontSendNotification);
    monitor_.setToggleState(s.monitor, juce::dontSendNotification);
    const auto channel = engine_.track_channel(track); // issue #41
    level_.setValue(std::isfinite(channel.level_db) ? static_cast<double>(channel.level_db) : -60.0,
                    juce::dontSendNotification);
    pan_.setValue(static_cast<double>(channel.pan), juce::dontSendNotification);
    mute_.setToggleState(channel.mute, juce::dontSendNotification);
    cue_.setToggleState(engine_.track_cue(track), juce::dontSendNotification); // issue #52
    update_fx_controls();
}

void DeviceSetupComponent::update_midi_fx_controls()
{
    const auto midi = engine_.track_midi_fx(static_cast<std::size_t>(track_.getSelectedId() - 1)); // issue #54
    for (std::size_t s = 0; s < 4; ++s) {
        const auto& slot = midi.slots[s];
        midi_fx_slots_[s].setButtonText(slot.type == engine::MidiFxType::none
                                            ? juce::String("+ ADD")
                                            : juce::String(engine::midi_fx_type_name(slot.type)) +
                                                  (slot.on ? " ON" : " OFF"));
    }
    midi_fx_bypass_.setToggleState(midi.bypass, juce::dontSendNotification);
    update_arp_controls();
    update_chord_controls();
    update_offset_controls();
}

void DeviceSetupComponent::nudge_offset(int direction)
{
    using O = engine::OffsetMidiEffect;
    const auto midi = engine_.track_midi_fx(static_cast<std::size_t>(track_.getSelectedId() - 1));
    const auto& slot = midi.slots[std::min<std::size_t>(midi_fx_edit_slot_, midi.slots.size() - 1)];
    if (slot.type != engine::MidiFxType::offset) {
        return;
    }
    const int mode = slot.params.values[O::mode] >= 0.5f ? O::octaves : O::semitones;
    const int shift = O::shift_of(slot.params.values[O::offset], mode);
    const int next = direction == 0 ? 0 : std::clamp(shift + direction * (mode == O::octaves ? 12 : 1), -O::max_offset, O::max_offset);
    set_edited_midi_fx_param(O::offset, static_cast<float>(next));
    update_offset_controls();
}

void DeviceSetupComponent::update_offset_controls()
{
    using O = engine::OffsetMidiEffect;
    const auto midi = engine_.track_midi_fx(static_cast<std::size_t>(track_.getSelectedId() - 1));
    const auto& slot = midi.slots[std::min<std::size_t>(midi_fx_edit_slot_, midi.slots.size() - 1)];
    const bool offset = slot.type == engine::MidiFxType::offset;
    offset_label_.setText(offset ? "OFFSET " + juce::String(static_cast<int>(midi_fx_edit_slot_) + 1)
                                 : juce::String("OFFSET -"),
                          juce::dontSendNotification);
    for (auto* c : std::initializer_list<juce::Component*>{&offset_amount_, &offset_mode_, &offset_down_, &offset_up_,
                                                          &offset_zero_}) {
        c->setEnabled(offset);
    }
    if (!offset) {
        return;
    }
    const int mode = slot.params.values[O::mode] >= 0.5f ? O::octaves : O::semitones;
    offset_mode_.setSelectedId(1 + mode, juce::dontSendNotification);
    // The offset as it plays (snapped to octaves in OCTAVES).
    offset_amount_.setValue(O::shift_of(slot.params.values[O::offset], mode), juce::dontSendNotification);
}

void DeviceSetupComponent::update_chord_controls()
{
    using C = engine::ChorderMidiEffect;
    const auto midi = engine_.track_midi_fx(static_cast<std::size_t>(track_.getSelectedId() - 1));
    const auto& slot = midi.slots[std::min<std::size_t>(midi_fx_edit_slot_, midi.slots.size() - 1)];
    const bool chord = slot.type == engine::MidiFxType::chord;
    chord_label_.setText(chord ? "CHORD " + juce::String(static_cast<int>(midi_fx_edit_slot_) + 1)
                               : juce::String("CHORD -"),
                         juce::dontSendNotification);
    for (auto* c : std::initializer_list<juce::Component*>{&chord_shape_, &chord_inversion_, &chord_voicing_,
                                                          &chord_strum_, &chord_sync_, &chord_down_, &chord_tilt_,
                                                          &chord_capture_}) {
        c->setEnabled(chord);
    }
    if (!chord) {
        chord_capture_.setToggleState(false, juce::dontSendNotification);
        return;
    }
    const auto& v = slot.params.values;
    const auto index = [&](std::size_t i, int lo, int hi) {
        return std::clamp(static_cast<int>(std::lround(v[i])), lo, hi);
    };
    chord_shape_.setSelectedId(1 + index(C::shape, 0, C::shape_count - 1), juce::dontSendNotification);
    chord_inversion_.setSelectedId(1 + index(C::inversion, 0, 3), juce::dontSendNotification);
    chord_voicing_.setSelectedId(1 + index(C::voicing, 0, C::voicing_count - 1), juce::dontSendNotification);
    chord_strum_.setValue(static_cast<double>(v[C::strum]), juce::dontSendNotification);
    chord_sync_.setSelectedId(1 + index(C::strum_sync, 0, C::sync_count - 1), juce::dontSendNotification);
    chord_down_.setToggleState(v[C::strum_dir] >= 0.5f, juce::dontSendNotification);
    chord_tilt_.setValue(static_cast<double>(v[C::vel_tilt]) * 100.0, juce::dontSendNotification);
    chord_capture_.setToggleState(v[C::capture] >= 0.5f, juce::dontSendNotification); // armed until taken
}

void DeviceSetupComponent::set_edited_midi_fx_param(std::size_t index, float value)
{
    (void)engine_.set_track_midi_fx_param(static_cast<std::size_t>(track_.getSelectedId() - 1), midi_fx_edit_slot_,
                                          index, value); // issue #55
}

void DeviceSetupComponent::update_arp_controls()
{
    using A = engine::ArpMidiEffect;
    const auto midi = engine_.track_midi_fx(static_cast<std::size_t>(track_.getSelectedId() - 1));
    const auto& slot = midi.slots[std::min<std::size_t>(midi_fx_edit_slot_, midi.slots.size() - 1)];
    const bool arp = slot.type == engine::MidiFxType::arp;
    arp_label_.setText(arp ? "ARP " + juce::String(static_cast<int>(midi_fx_edit_slot_) + 1) : juce::String("ARP -"),
                       juce::dontSendNotification);
    for (auto* c : std::initializer_list<juce::Component*>{&arp_mode_, &arp_rate_, &arp_octaves_, &arp_gate_,
                                                          &arp_swing_, &arp_latch_}) {
        c->setEnabled(arp);
    }
    if (!arp) {
        arp_step_.setText({}, juce::dontSendNotification);
        return;
    }
    const auto& v = slot.params.values;
    const auto index = [&](std::size_t i, int lo, int hi) {
        return std::clamp(static_cast<int>(std::lround(v[i])), lo, hi);
    };
    arp_mode_.setSelectedId(1 + index(A::mode, 0, A::mode_count - 1), juce::dontSendNotification);
    arp_rate_.setSelectedId(1 + index(A::division, 0, A::division_count - 1) * A::feel_count +
                                index(A::feel, 0, A::feel_count - 1),
                            juce::dontSendNotification);
    arp_octaves_.setSelectedId(index(A::octaves, 1, A::max_octaves), juce::dontSendNotification);
    arp_gate_.setValue(static_cast<double>(v[A::gate]) * 100.0, juce::dontSendNotification);
    arp_swing_.setValue(static_cast<double>(v[A::swing]) * 100.0, juce::dontSendNotification);
    arp_latch_.setToggleState(v[A::latch] >= 0.5f, juce::dontSendNotification);
}

void DeviceSetupComponent::update_fx_controls()
{
    const auto fx = engine_.track_fx(static_cast<std::size_t>(track_.getSelectedId() - 1)); // issue #42
    for (std::size_t s = 0; s < 4; ++s) {
        const auto& slot = fx.slots[s];
        fx_slots_[s].setButtonText(slot.type == engine::EffectType::none
                                       ? juce::String("+ ADD")
                                       : juce::String(engine::effect_type_name(slot.type)) + (slot.on ? " ON" : " OFF"));
    }
    fx_bypass_.setToggleState(fx.bypass, juce::dontSendNotification);
    update_midi_fx_controls();
    update_tremolo_controls();
    update_distortion_controls();
    update_bitcrusher_controls();
    update_filter_controls();
    update_comp_controls();
    update_send_controls();
}

// SENDS (issue #48): the selected track's amounts and taps; the Return
// levels are the engine's, shown as they are.
void DeviceSetupComponent::update_send_controls()
{
    const auto s = engine_.track_sends(static_cast<std::size_t>(track_.getSelectedId() - 1));
    const auto shown = [](float db) { return std::isfinite(db) ? static_cast<double>(db) : -60.0; };
    for (std::size_t i = 0; i < 2; ++i) {
        send_amount_[i].setValue(shown(s.amount_db[i]), juce::dontSendNotification);
        send_pre_[i].setToggleState(s.tap[i] == engine::SendTap::pre, juce::dontSendNotification);
        return_level_[i].setValue(shown(engine_.return_level(i)), juce::dontSendNotification);
    }
}

// DELAY (issue #49): the engine's settings; FREE shows the Time slider,
// synced the division.
void DeviceSetupComponent::update_delay_controls()
{
    const auto d = engine_.return_delay_status();
    const auto at = [&d](engine::DelayParam p) { return d.params[static_cast<std::size_t>(p)]; };
    const bool free = at(engine::DelayParam::time_mode) >= 0.5f;
    delay_on_.setToggleState(d.on, juce::dontSendNotification);
    delay_free_.setToggleState(free, juce::dontSendNotification);
    delay_division_.setSelectedId(1 + static_cast<int>(at(engine::DelayParam::division)) * 3 +
                                      static_cast<int>(at(engine::DelayParam::feel)),
                                  juce::dontSendNotification);
    delay_division_.setEnabled(!free);
    static constexpr engine::DelayParam knobs[5] = {engine::DelayParam::free_ms, engine::DelayParam::feedback,
                                                   engine::DelayParam::hp_hz, engine::DelayParam::lp_hz,
                                                   engine::DelayParam::mix};
    for (std::size_t i = 0; i < 5; ++i) {
        delay_params_[i].setValue(at(knobs[i]), juce::dontSendNotification);
    }
    delay_params_[0].setEnabled(free);
    delay_ping_.setToggleState(at(engine::DelayParam::ping_pong) >= 0.5f, juce::dontSendNotification);
    delay_tail_.setToggleState(at(engine::DelayParam::tail_on_stop) >= 0.5f, juce::dontSendNotification);
}

// REVERB (issue #50): the engine's settings.
void DeviceSetupComponent::update_reverb_controls()
{
    const auto r = engine_.return_reverb_status();
    const auto at = [&r](engine::ReverbParam p) { return r.params[static_cast<std::size_t>(p)]; };
    reverb_on_.setToggleState(r.on, juce::dontSendNotification);
    static constexpr engine::ReverbParam knobs[5] = {engine::ReverbParam::size, engine::ReverbParam::decay,
                                                    engine::ReverbParam::pre_delay, engine::ReverbParam::damp,
                                                    engine::ReverbParam::width};
    for (std::size_t i = 0; i < 5; ++i) {
        reverb_params_[i].setValue(at(knobs[i]), juce::dontSendNotification);
    }
    reverb_freeze_.setToggleState(at(engine::ReverbParam::freeze) >= 0.5f, juce::dontSendNotification);
    reverb_tail_.setToggleState(at(engine::ReverbParam::tail_on_stop) >= 0.5f, juce::dontSendNotification);
}

// The returns' output peaks in dB (the louder side), after their levels.
void DeviceSetupComponent::update_return_text()
{
    const auto db = [](const std::array<float, 2>& p) {
        const float v = std::max(p[0], p[1]);
        return v > 0.0f ? juce::String(20.0f * std::log10(v), 1) : juce::String("-inf");
    };
    return_readout_.setText("RET A " + db(readout_.return_peak[0]) + "  B " + db(readout_.return_peak[1]) + " dB",
                            juce::dontSendNotification);
}

// COMP (issue #47): the selected track's settings; while AUTO is on the
// Makeup slider shows AUTO's value and is disabled.
void DeviceSetupComponent::update_comp_controls()
{
    const auto c = engine_.track_comp(static_cast<std::size_t>(track_.getSelectedId() - 1));
    comp_on_.setToggleState(c.on, juce::dontSendNotification);
    comp_auto_.setToggleState(c.auto_makeup, juce::dontSendNotification);
    for (std::size_t i = 0; i < engine::comp_param_count; ++i) {
        const bool makeup = static_cast<engine::CompParam>(i) == engine::CompParam::makeup;
        comp_params_[i].setValue(makeup ? c.makeup_applied_db : c.params[i], juce::dontSendNotification);
        comp_params_[i].setEnabled(!(makeup && c.auto_makeup));
    }
}

// The selected track's gain reduction in dB (grey; nothing while it does
// not reduce).
void DeviceSetupComponent::update_comp_gr_text()
{
    const auto track = std::min(static_cast<std::size_t>(track_.getSelectedId() - 1), EngineReadout::max_tracks - 1);
    const float gr = readout_.comp_gr[track];
    comp_gr_.setText(gr > 0.0f ? "GR -" + juce::String(gr, 1) + " dB" : juce::String("GR -"),
                     juce::dontSendNotification);
}

// MASTER (issue #51): the controls from the engine's settings.
void DeviceSetupComponent::update_master_controls()
{
    const auto c = engine_.master_comp();
    mcomp_on_.setToggleState(c.on, juce::dontSendNotification);
    mcomp_auto_.setToggleState(c.auto_makeup, juce::dontSendNotification);
    for (std::size_t i = 0; i < engine::comp_param_count; ++i) {
        const bool makeup = static_cast<engine::CompParam>(i) == engine::CompParam::makeup;
        mcomp_params_[i].setValue(makeup ? c.makeup_applied_db : c.params[i], juce::dontSendNotification);
        mcomp_params_[i].setEnabled(!(makeup && c.auto_makeup));
    }
    const auto l = engine_.master_limit();
    limit_on_.setToggleState(l.on, juce::dontSendNotification);
    limit_tp_.setToggleState(l.true_peak, juce::dontSendNotification);
    for (std::size_t i = 0; i < engine::limit_param_count; ++i) {
        limit_params_[i].setValue(l.params[i], juce::dontSendNotification);
    }
    const float level = engine_.master_level_db();
    master_level_.setValue(level < -60.0f ? -60.0 : static_cast<double>(level), juce::dontSendNotification);
}

// MASTER (issue #51): both gain reductions (grey), the output latency,
// CLIP (red while latched in the engine or seen in a meter event).
void DeviceSetupComponent::update_master_text()
{
    const auto gr = [](float v) { return v > 0.0f ? "-" + juce::String(v, 1) : juce::String("-"); };
    mcomp_gr_.setText("GR " + gr(readout_.master_comp_gr) + " dB", juce::dontSendNotification);
    const std::uint32_t latency = engine_.output_latency();
    const double rate = adapter_.manager().getCurrentAudioDevice() != nullptr
                            ? adapter_.manager().getCurrentAudioDevice()->getCurrentSampleRate()
                            : 0.0;
    juce::String text = "LIM GR " + gr(readout_.limit_gr) + " dB  LAT " + juce::String(latency) + " fr";
    if (rate > 0.0) {
        text << " (" << juce::String(1000.0 * latency / rate, 2) << " ms)";
    }
    limit_readout_.setText(text, juce::dontSendNotification);
    const bool clip = engine_.master_clip() || readout_.main_clip;
    clip_.setColour(juce::TextButton::buttonColourId, clip ? juce::Colours::red : juce::Colours::transparentBlack);
}

void DeviceSetupComponent::update_filter_controls()
{
    using F = engine::FilterEffect; // issue #46
    const auto fx = engine_.track_fx(static_cast<std::size_t>(track_.getSelectedId() - 1));
    const auto& slot = fx.slots[std::min<std::size_t>(fx_edit_slot_, fx.slots.size() - 1)];
    const bool filter = slot.type == engine::EffectType::filter;
    filt_label_.setText(filter ? "FILT " + juce::String(static_cast<int>(fx_edit_slot_) + 1) : juce::String("FILT -"),
                        juce::dontSendNotification);
    for (auto* c : std::initializer_list<juce::Component*>{&filt_mode_, &filt_cutoff_, &filt_reso_, &filt_slope_,
                                                          &filt_mix_}) {
        c->setEnabled(filter);
    }
    if (!filter) {
        return;
    }
    const auto& v = slot.params.values;
    filt_mode_.setSelectedId(1 + std::clamp(static_cast<int>(std::lround(v[F::mode])), 0, F::mode_count - 1),
                             juce::dontSendNotification);
    filt_cutoff_.setValue(static_cast<double>(v[F::cutoff]), juce::dontSendNotification);
    filt_reso_.setValue(static_cast<double>(v[F::reso]) * 100.0, juce::dontSendNotification);
    filt_slope_.setSelectedId(1 + std::clamp(static_cast<int>(std::lround(v[F::slope])), 0, F::slope_count - 1),
                              juce::dontSendNotification);
    filt_mix_.setValue(static_cast<double>(slot.mix) * 100.0, juce::dontSendNotification);
}

void DeviceSetupComponent::update_bitcrusher_controls()
{
    using C = engine::BitcrusherEffect; // issue #45
    const auto fx = engine_.track_fx(static_cast<std::size_t>(track_.getSelectedId() - 1));
    const auto& slot = fx.slots[std::min<std::size_t>(fx_edit_slot_, fx.slots.size() - 1)];
    const bool crusher = slot.type == engine::EffectType::bitcrusher;
    crush_label_.setText(crusher ? "CRUSH " + juce::String(static_cast<int>(fx_edit_slot_) + 1)
                                 : juce::String("CRUSH -"),
                         juce::dontSendNotification);
    for (auto* c : std::initializer_list<juce::Component*>{&crush_bits_, &crush_down_, &crush_dither_, &crush_mix_}) {
        c->setEnabled(crusher);
    }
    if (!crusher) {
        return;
    }
    const auto& v = slot.params.values;
    crush_bits_.setValue(static_cast<double>(v[C::bits]), juce::dontSendNotification);
    crush_down_.setValue(static_cast<double>(v[C::downsample]), juce::dontSendNotification);
    crush_dither_.setToggleState(v[C::dither] >= 0.5f, juce::dontSendNotification);
    crush_mix_.setValue(static_cast<double>(slot.mix) * 100.0, juce::dontSendNotification);
}

void DeviceSetupComponent::update_distortion_controls()
{
    using D = engine::DistortionEffect; // issue #44
    const auto fx = engine_.track_fx(static_cast<std::size_t>(track_.getSelectedId() - 1));
    const auto& slot = fx.slots[std::min<std::size_t>(fx_edit_slot_, fx.slots.size() - 1)];
    const bool distortion = slot.type == engine::EffectType::distortion;
    dist_label_.setText(distortion ? "DIST " + juce::String(static_cast<int>(fx_edit_slot_) + 1)
                                   : juce::String("DIST -"),
                        juce::dontSendNotification);
    for (auto* c : std::initializer_list<juce::Component*>{&dist_drive_, &dist_tone_, &dist_type_, &dist_auto_,
                                                          &dist_output_, &dist_mix_}) {
        c->setEnabled(distortion);
    }
    if (!distortion) {
        return;
    }
    const auto& v = slot.params.values;
    dist_drive_.setValue(static_cast<double>(v[D::drive]), juce::dontSendNotification);
    dist_tone_.setValue(static_cast<double>(v[D::tone]) * 100.0, juce::dontSendNotification);
    dist_type_.setSelectedId(1 + std::clamp(static_cast<int>(std::lround(v[D::type])), 0, D::type_count - 1),
                             juce::dontSendNotification);
    dist_auto_.setToggleState(v[D::auto_gain] >= 0.5f, juce::dontSendNotification);
    dist_output_.setValue(static_cast<double>(v[D::output]), juce::dontSendNotification);
    dist_mix_.setValue(static_cast<double>(slot.mix) * 100.0, juce::dontSendNotification);
}

void DeviceSetupComponent::set_edited_fx_param(std::size_t index, float value)
{
    (void)engine_.set_track_fx_param(static_cast<std::size_t>(track_.getSelectedId() - 1), fx_edit_slot_, index,
                                     value); // issue #43
}

void DeviceSetupComponent::update_tremolo_controls()
{
    using T = engine::TremoloEffect;
    const auto fx = engine_.track_fx(static_cast<std::size_t>(track_.getSelectedId() - 1));
    const auto& slot = fx.slots[std::min<std::size_t>(fx_edit_slot_, fx.slots.size() - 1)];
    const bool tremolo = slot.type == engine::EffectType::tremolo;
    trem_label_.setText(tremolo ? "TREM " + juce::String(static_cast<int>(fx_edit_slot_) + 1) : juce::String("TREM -"),
                        juce::dontSendNotification);
    for (auto* c : std::initializer_list<juce::Component*>{&trem_rate_, &trem_hz_, &trem_depth_, &trem_shape_,
                                                          &trem_stereo_, &trem_mix_, &trem_launch_, &trem_restart_}) {
        c->setEnabled(tremolo);
    }
    if (!tremolo) {
        return;
    }
    const auto& v = slot.params.values;
    const bool free = v[T::rate_mode] >= 0.5f;
    const int division = std::clamp(static_cast<int>(std::lround(v[T::division])), 0, T::division_count - 1);
    const int feel = std::clamp(static_cast<int>(std::lround(v[T::feel])), 0, T::feel_count - 1);
    trem_rate_.setSelectedId(free ? 1 + T::division_count * T::feel_count : 1 + division * T::feel_count + feel,
                             juce::dontSendNotification);
    trem_hz_.setValue(static_cast<double>(v[T::free_hz]), juce::dontSendNotification);
    trem_hz_.setEnabled(free);
    trem_depth_.setValue(static_cast<double>(v[T::depth]) * 100.0, juce::dontSendNotification);
    trem_shape_.setSelectedId(1 + std::clamp(static_cast<int>(std::lround(v[T::shape])), 0, T::shape_count - 1),
                              juce::dontSendNotification);
    trem_stereo_.setValue(static_cast<double>(v[T::stereo_phase]), juce::dontSendNotification);
    trem_mix_.setValue(static_cast<double>(slot.mix) * 100.0, juce::dontSendNotification);
    trem_launch_.setToggleState(v[T::on_scene_launch] >= 0.5f, juce::dontSendNotification);
}

void DeviceSetupComponent::update_channel_text()
{
    const auto track = std::min(static_cast<std::size_t>(track_.getSelectedId() - 1), EngineReadout::max_tracks - 1);
    const auto db = [](float v) {
        return v > 0.0f ? juce::String(20.0f * std::log10(v), 1) : juce::String("-inf");
    };
    const auto& out = readout_.out_peak[track];
    juce::String text;
    text << "OUT L " << db(out[0]) << " R " << db(out[1]) << "   MAIN L " << db(readout_.main_peak[0]) << " R "
         << db(readout_.main_peak[1]) << " dB";
    if (readout_.main_clip) {
        text << "  CLIP";
    }
    channel_readout_.setButtonText(text);
    channel_readout_.setColour(juce::TextButton::buttonColourId,
                               readout_.main_clip ? juce::Colours::darkred : juce::Colours::transparentBlack);
}

// Per FX slot of the selected track (issue #62): the louder side's peak in
// dB after its Mix; red only above 0 dB.
void DeviceSetupComponent::update_fx_meter_text()
{
    const auto track = std::min(static_cast<std::size_t>(track_.getSelectedId() - 1), EngineReadout::max_tracks - 1);
    for (std::size_t s = 0; s < 4; ++s) {
        const auto& peak = readout_.fx_peak[track][s];
        const float v = std::max(peak[0], peak[1]);
        const juce::String db = v > 0.001f ? juce::String(20.0f * std::log10(v), 1) : juce::String("-inf");
        fx_meters_[s].setText(juce::String(static_cast<int>(s) + 1) + " " + db, juce::dontSendNotification);
        fx_meters_[s].setColour(juce::Label::textColourId, v > 1.0f ? juce::Colours::red : juce::Colours::white);
    }
}

void DeviceSetupComponent::apply_track_source()
{
    const auto track = static_cast<std::size_t>(track_.getSelectedId() - 1);
    const int id = source_.getSelectedId();
    engine::TrackSource source;
    if (id == 2) {
        source = engine::TrackSource::master();
    } else if (id >= 1000) {
        source = engine::TrackSource::stereo(static_cast<std::uint32_t>(id - 1000));
    } else if (id >= 100) {
        source = engine::TrackSource::mono(static_cast<std::uint32_t>(id - 100));
    }
    (void)engine_.set_track_source(track, source);
}

void DeviceSetupComponent::update_track_text()
{
    const auto track = static_cast<std::size_t>(track_.getSelectedId() - 1);
    const auto s = engine_.track_status(track);
    juce::String text;
    if (!s.source.live()) {
        text << "no live source: not listening";
    } else {
        const auto& peak = readout_.track_peak[std::min(track, EngineReadout::max_tracks - 1)];
        const auto db = [](float v) {
            return v > 0.0f ? juce::String(20.0f * std::log10(v), 1) : juce::String("-inf");
        };
        text << "L " << db(peak[0]) << "  R " << db(peak[1]) << " dB";
        if (s.buffer != nullptr) {
            const double rate = s.buffer->sample_rate();
            const auto held = std::min<std::int64_t>(s.buffer->available(), static_cast<std::int64_t>(engine_.listen_frames()));
            text << "    buffer " << juce::String(static_cast<double>(held) / rate, 1) << " / "
                 << juce::String(static_cast<double>(engine_.listen_frames()) / rate, 1) << " s";
        } else {
            text << "    (listens once the device runs)";
        }
        if (s.monitor && s.source.kind == engine::SourceKind::master) {
            text << "    (master is not monitored)";
        }
    }
    track_readout_.setText(text, juce::dontSendNotification);
}

void DeviceSetupComponent::apply_tempo()
{
    const double bpm = tempo_.getText().getDoubleValue();
    if (!(bpm >= engine::InternalClock::min_tempo_bpm && bpm <= engine::InternalClock::max_tempo_bpm)) {
        tempo_.setText(juce::String(engine_.tempo_bpm(), 2), false); // out of range: show the tempo in effect
        return;
    }
    if (bpm != engine_.tempo_bpm()) {
        (void)engine_.push_command(engine::Command::make_set_tempo(bpm));
    }
}

void DeviceSetupComponent::update_rec_text()
{
    // ● REC (issue #36): the pass's notes go into the clip as it loops. The
    // view model runs update_recording() (issue #85); the last pass is read here.
    if (const engine::RecordResult r = engine_.last_record(instrument_); r.pass != 0 && r.pass != rec_last_pass_) {
        rec_last_pass_ = r.pass;
        const auto clip = engine_.clip_store().get(r.clip);
        const juce::String name = clip ? juce::String(clip->name()) : juce::String("no clip");
        if (!r.started) {
            rec_last_ = "cancelled";
        } else if (!r.changed) {
            rec_last_ = "nothing recorded into " + name;
        } else {
            rec_last_ = juce::String(r.mode == engine::RecordMode::replace ? "REPL " : "ODUB ") + "+" +
                        juce::String(static_cast<int>(r.added)) +
                        (r.cleared > 0 ? " -" + juce::String(static_cast<int>(r.cleared)) : juce::String()) +
                        " into " + name + " v" + juce::String(static_cast<juce::int64>(r.version)) +
                        " (undo: v" + juce::String(static_cast<juce::int64>(r.previous_version)) + ")" +
                        (r.created ? " (new)" : "");
        }
    }
    const engine::RecStatus s = engine_.rec_status(instrument_);
    const std::uint32_t beats = rec_beats_left_[std::min(instrument_, EngineReadout::max_tracks - 1)];
    const bool blink = (juce::Time::getMillisecondCounter() / 250u) % 2u == 0u;
    juce::String text;
    switch (s.phase) {
    case engine::RecPhase::idle: text << "REC off"; break;
    case engine::RecPhase::armed:
        text << "ARMED " << juce::String::repeatedString(juce::String::fromUTF8("\xe2\x96\xa0"), static_cast<int>(beats));
        break;
    case engine::RecPhase::recording: text << juce::String::fromUTF8("\xe2\x97\x8f RECORDING"); break;
    case engine::RecPhase::stopping:
        text << juce::String::fromUTF8("\xe2\x97\x8f STOPPING ")
             << juce::String::repeatedString(juce::String::fromUTF8("\xe2\x96\xa0"), static_cast<int>(beats));
        break;
    }
    if (rec_last_.isNotEmpty()) {
        text << "    last: " << rec_last_;
    }
    rec_.setToggleState(s.phase == engine::RecPhase::armed ? blink : s.phase != engine::RecPhase::idle,
                        juce::dontSendNotification);
    rec_readout_.setText(text, juce::dontSendNotification);
}

void DeviceSetupComponent::update_grid_text()
{
    // 1-based bar.beat of the bar grid, which runs whether or not the
    // transport plays (issue #19).
    const double beat = std::max(0.0, engine_.grid_beat_position());
    const auto per_bar = static_cast<juce::int64>(std::max<std::uint32_t>(1, engine_.beats_per_bar()));
    const auto whole = static_cast<juce::int64>(std::floor(beat));
    juce::String text;
    text << "Grid " << (whole / per_bar + 1) << "." << (whole % per_bar + 1) << "    "
         << juce::String(engine_.tempo_bpm(), 2) << " BPM " << per_bar << "/4";
    // Song position (issue #30): 1-based bar.beat since PLAY, held after STOP.
    const auto song = static_cast<juce::int64>(std::floor(std::max(0.0, engine_.transport_beat_position())));
    const auto mode = engine_.transport_mode();
    text << "    Song " << (song / per_bar + 1) << "." << (song % per_bar + 1) << " "
         << (mode == engine::Engine::transport_playing ? "PLAYING"
             : mode == engine::Engine::transport_armed ? "ARMED (next bar)"
                                                         : "STOPPED");
    // The selected track's clip (issue #32): its step and the notes it sounds.
    const auto& clip = readout_.clip[std::min(instrument_, EngineReadout::max_tracks - 1)];
    if (clip.playing) {
        text << "    Clip " << static_cast<int>(clip.step + 1) << "/" << static_cast<int>(clip.steps);
        for (int n = 127; n >= 0; --n) {
            if (clip.sounding[static_cast<std::size_t>(n)]) {
                text << " " << note_name(n);
            }
        }
    }
    // A pending launch or stop (issue #33) blinks its button until its quantize point.
    const bool blink = (juce::Time::getMillisecondCounter() / 200u) % 2u == 0u;
    if (clip.pending) {
        text << (clip.pending_stop ? "    Clip stopping..." : "    Clip launching...");
    }
    if (add_last_last_.isNotEmpty()) {
        text << "    ADD LAST: " << add_last_last_;
    }
    clip_play_.setToggleState(clip.pending && !clip.pending_stop ? blink : clip.playing, juce::dontSendNotification);
    clip_stop_.setToggleState(clip.pending && clip.pending_stop && blink, juce::dontSendNotification);
    transport_play_.setToggleState(mode != engine::Engine::transport_stopped, juce::dontSendNotification);
    grid_readout_.setText(text, juce::dontSendNotification);
}

void DeviceSetupComponent::apply_shape()
{
    if (sound_->zone.source == nullptr) {
        return; // the track has no sound yet (issue #29)
    }
    engine::SoundShape shape = sound_->zone.shape;
    shape.start = start_.getText().getLargeIntValue();
    shape.end = end_.getText().getLargeIntValue();
    // S and E land on the sound's snap (BAR for takes, ZERO-X for files),
    // unless Free is on; the boxes show where they landed.
    const engine::TrimSnap snap = free_snap_.getToggleState() ? engine::TrimSnap::free : snap_;
    if (snap != engine::TrimSnap::free) {
        const auto& source = *sound_->zone.source;
        shape.start = engine::snap_trim_point(source, shape.start, snap, shape.tempo_bpm, shape.beats_per_bar);
        if (shape.end >= 0) {
            shape.end = engine::snap_trim_point(source, shape.end, snap, shape.tempo_bpm, shape.beats_per_bar);
        }
        start_.setText(juce::String(static_cast<juce::int64>(shape.start)), false);
        end_.setText(juce::String(static_cast<juce::int64>(shape.end)), false);
    }
    const double value = time_value_.getText().getDoubleValue();
    const int mode = time_mode_.getSelectedId();
    shape.mode = mode == 1 ? engine::TimeMode::bars : mode == 2 ? engine::TimeMode::seconds : engine::TimeMode::speed;
    (mode == 1 ? shape.bars : mode == 2 ? shape.seconds : shape.speed) = value;
    // A duration in bars is taken at the tempo now (ADR 0026).
    shape.tempo_bpm = engine_.tempo_bpm();
    shape.beats_per_bar = engine_.beats_per_bar();
    if (shape == sound_->zone.shape) {
        return;
    }
    sound_->zone.shape = shape;
    engine_.publish(instrument_, std::make_unique<engine::ProjectSnapshot>(*sound_));
}

void DeviceSetupComponent::update_shape_text()
{
    const auto s = engine_.shape_status(instrument_, engine::SoundSlot::a);
    if (!s.shaping && sound_->zone.source == nullptr) {
        shape_readout_.setText("Track " + juce::String(static_cast<int>(instrument_) + 1) + ": no sound yet",
                               juce::dontSendNotification);
        return;
    }
    const engine::ShapeReadout r = s.shaping ? s.requested : engine::read_shape(*sound_->zone.source, sound_->zone.shape);
    juce::String text;
    text << "Speed " << juce::String(r.speed, 3) << "x    Duration " << juce::String(r.bars, 2) << " bars, "
         << juce::String(r.seconds, 2) << " s    Pitch " << (r.semitones >= 0.0 ? "+" : "")
         << juce::String(r.semitones, 2) << " ST    ";
    if (s.shaping) {
        text << (s.up_to_date ? "ready" : "rendering") << " (last render "
             << juce::String(1000.0 * s.renders.last_render_seconds, 1) << " ms, "
             << static_cast<juce::int64>(s.renders.renders) << " renders, "
             << static_cast<juce::int64>(s.renders.coalesced) << " coalesced)";
    }
    shape_readout_.setText(text, juce::dontSendNotification);
}

void DeviceSetupComponent::set_direction(engine::PlayDirection direction)
{
    sound_->zone.direction = direction;
    direction_refused_.clear();
    if (const char* why = engine::direction_refusal(sound_->zone)) {
        sound_->zone.direction = engine::PlayDirection::forward; // P-P without the loop: refused
        direction_refused_ = why;
    }
    update_loop_controls();
    engine_.publish(instrument_, std::make_unique<engine::ProjectSnapshot>(*sound_));
}

void DeviceSetupComponent::apply_loop()
{
    if (!sound_->zone.loop.on) {
        return;
    }
    // Inside S..E, on the sound's snap (as S and E) unless Free is on.
    const auto& source = *sound_->zone.source;
    const engine::ShapeReadout r = engine::read_shape(source, sound_->zone.shape);
    const engine::TrimSnap snap = free_snap_.getToggleState() ? engine::TrimSnap::free : snap_;
    const auto& shape = sound_->zone.shape;
    auto point = [&](const juce::TextEditor& box) {
        const std::int64_t f = std::clamp<std::int64_t>(box.getText().getLargeIntValue(), r.start, r.end);
        return std::clamp<std::int64_t>(engine::snap_trim_point(source, f, snap, shape.tempo_bpm, shape.beats_per_bar),
                                        r.start, r.end);
    };
    engine::ZoneLoop loop = sound_->zone.loop;
    loop.start = point(loop_start_);
    loop.end = point(loop_end_);
    if (loop.end < loop.start) {
        std::swap(loop.start, loop.end);
    }
    loop.crossfade_ms = std::clamp(crossfade_.getText().getDoubleValue(), 0.0, engine::ZoneLoop::max_crossfade_ms);
    const bool changed = !(loop == sound_->zone.loop);
    sound_->zone.loop = loop;
    update_loop_controls();
    if (changed) {
        engine_.publish(instrument_, std::make_unique<engine::ProjectSnapshot>(*sound_));
    }
}

void DeviceSetupComponent::reset_loop()
{
    sound_->zone.loop = engine::ZoneLoop{}; // a loop is frames of one sound
    if (sound_->zone.direction == engine::PlayDirection::ping_pong) {
        sound_->zone.direction = engine::PlayDirection::forward;
    }
    direction_refused_.clear();
    update_loop_controls();
}

void DeviceSetupComponent::apply_tape()
{
    engine::TapeLength tape;
    tape.on = tape_.getToggleState();
    tape.length_seconds =
        std::clamp(tape_length_.getText().getDoubleValue(), 0.01, engine::TapeLength::max_length_seconds);
    tape.rewind_seconds = std::clamp(tape_rewind_.getText().getDoubleValue(), 0.0, engine::TapeLength::max_rewind_seconds);
    tape.mode = tape_mode_.getButtonText() == "RESUME" ? engine::TapeMode::resume : engine::TapeMode::restart;
    tape_length_.setText(juce::String(tape.length_seconds, 2), false);
    tape_rewind_.setText(juce::String(tape.rewind_seconds, 2), false);
    const engine::TapeLength& old = sound_->zone.tape;
    const bool changed = tape.on != old.on || tape.length_seconds != old.length_seconds ||
                         tape.rewind_seconds != old.rewind_seconds || tape.mode != old.mode;
    sound_->zone.tape = tape;
    update_tape_text();
    if (changed) {
        engine_.publish(instrument_, std::make_unique<engine::ProjectSnapshot>(*sound_));
    }
}

void DeviceSetupComponent::apply_amp()
{
    const double max_ms = engine::AmpEnvelopeSettings::max_seconds * 1000.0;
    const auto ms = [max_ms](juce::TextEditor& e) { return std::clamp(e.getText().getDoubleValue(), 0.0, max_ms); };
    engine::AmpEnvelopeSettings amp;
    amp.attack_seconds = ms(amp_attack_) / 1000.0;
    amp.decay_seconds = ms(amp_decay_) / 1000.0;
    amp.sustain_level = static_cast<float>(std::clamp(amp_sustain_.getText().getDoubleValue(), 0.0, 1.0));
    amp.release_seconds = ms(amp_release_) / 1000.0;
    amp_attack_.setText(juce::String(amp.attack_seconds * 1000.0, 1), false);
    amp_decay_.setText(juce::String(amp.decay_seconds * 1000.0, 1), false);
    amp_sustain_.setText(juce::String(amp.sustain_level, 2), false);
    amp_release_.setText(juce::String(amp.release_seconds * 1000.0, 1), false);
    // The curves (ADR 0055): linear attack, exponential decay and release.
    juce::String text = "ms, S 0-1; lin A, exp D/R";
    if (amp.sustain_level == 0.0f) {
        text << "; S 0: one-shot";
    }
    amp_readout_.setText(text, juce::dontSendNotification);
    if (!(amp == sound_->zone.amp)) {
        sound_->zone.amp = amp;
        engine_.publish(instrument_, std::make_unique<engine::ProjectSnapshot>(*sound_));
    }
}

void DeviceSetupComponent::apply_filter()
{
    using engine::FilterSettings;
    using engine::FilterType;
    FilterSettings f;
    const juce::String t = filter_type_.getButtonText();
    f.type = t == "LP"   ? FilterType::low_pass
             : t == "HP" ? FilterType::high_pass
             : t == "BP" ? FilterType::band_pass
                         : FilterType::off;
    f.cutoff_hz = std::clamp(filter_cutoff_.getText().getDoubleValue(), FilterSettings::min_cutoff_hz,
                             FilterSettings::max_cutoff_hz);
    f.resonance = static_cast<float>(std::clamp(filter_reso_.getText().getDoubleValue(), 0.0, 1.0));
    f.env_octaves = std::clamp(filter_env_.getText().getDoubleValue(), -FilterSettings::max_env_octaves,
                               FilterSettings::max_env_octaves);
    filter_cutoff_.setText(juce::String(f.cutoff_hz, 0), false);
    filter_reso_.setText(juce::String(f.resonance, 2), false);
    filter_env_.setText(juce::String(f.env_octaves, 1), false);
    // What the fields mean (ADR 0057): Q 0.71-25 over reso 0-1; env in
    // octaves at full amp envelope.
    const double q = 1.0 / engine::VoiceFilter::k_of(f.resonance);
    filter_readout_.setText("Hz, reso 0-1 (Q " + juce::String(q, 2) + "), env oct x amp env",
                            juce::dontSendNotification);
    if (!(f == sound_->zone.filter)) {
        sound_->zone.filter = f;
        engine_.publish(instrument_, std::make_unique<engine::ProjectSnapshot>(*sound_));
    }
}

void DeviceSetupComponent::update_tape_text()
{
    const engine::TapeLength& tape = sound_->zone.tape;
    tape_.setToggleState(tape.on, juce::dontSendNotification);
    tape_mode_.setButtonText(tape.mode == engine::TapeMode::resume ? "RESUME" : "RESTART");
    juce::String text = tape.on ? "Tape left: " + (tape_text_.isEmpty() ? juce::String("-") : tape_text_)
                                : juce::String("Tape off");
    tape_readout_.setText(text, juce::dontSendNotification);
}

void DeviceSetupComponent::update_loop_controls()
{
    using engine::PlayDirection;
    const engine::SamplerZone& zone = sound_->zone;
    direction_.setButtonText(zone.direction == PlayDirection::reverse     ? "REV"
                             : zone.direction == PlayDirection::ping_pong ? "P-P"
                                                                          : "FWD");
    loop_.setToggleState(zone.loop.on, juce::dontSendNotification);
    for (auto* e : {&loop_start_, &loop_end_}) {
        e->setEnabled(zone.loop.on);
    }
    juce::String text;
    if (zone.loop.on && zone.source != nullptr) {
        const engine::ShapeReadout r = engine::read_shape(*zone.source, zone.shape);
        const std::int64_t end = zone.loop.end < 0 ? r.end : zone.loop.end;
        loop_start_.setText(juce::String(static_cast<juce::int64>(zone.loop.start)), false);
        loop_end_.setText(juce::String(static_cast<juce::int64>(end)), false);
        crossfade_.setText(juce::String(zone.loop.crossfade_ms, 1), false);
        // What plays: the X-Fade fits before the start and in half the loop.
        const double rate = zone.source->sample_rate();
        const double before = static_cast<double>(std::max<std::int64_t>(0, zone.loop.start - r.start)) / r.speed;
        const double half = 0.5 * static_cast<double>(std::max<std::int64_t>(0, end - zone.loop.start)) / r.speed;
        const double xfade = std::min(zone.loop.crossfade_ms, 1000.0 * std::min(before, half) / rate);
        text << "Loop " << juce::String(static_cast<double>(end - zone.loop.start) / r.speed / rate, 3) << " s, X-Fade "
             << juce::String(xfade, 1) << " ms" << (xfade < zone.loop.crossfade_ms ? " (fits)" : "");
    } else {
        text << "Loop off: P-P NEEDS LOOP";
    }
    if (direction_refused_.isNotEmpty()) {
        text << "    X " << direction_refused_; // shown with its reason (ADR 0025)
    }
    loop_readout_.setColour(juce::Label::textColourId,
                            direction_refused_.isNotEmpty() ? juce::Colours::red : juce::Colours::white);
    loop_readout_.setText(text, juce::dontSendNotification);
}

void DeviceSetupComponent::update_take_controls()
{
    const auto track = static_cast<std::size_t>(track_.getSelectedId() - 1);
    for (const std::uint32_t bars : engine::take_lengths) {
        const auto c = engine_.check_take_length(bars);
        const int id = static_cast<int>(bars);
        juce::String text = "Keep last " + juce::String(id) + (bars == 1 ? " bar" : " bars");
        if (!c.fits) {
            text << "  X " << c.reason(); // shown, disabled, with its reason (ADR 0021)
        }
        take_length_.changeItemText(id, text);
        take_length_.setItemEnabled(id, c.fits);
    }
    take_length_.setSelectedId(static_cast<int>(engine_.take_length(track)), juce::dontSendNotification);
}

void DeviceSetupComponent::update_take_text()
{
    const auto track = static_cast<std::size_t>(track_.getSelectedId() - 1);
    const auto& take = readout_.take[std::min(track, EngineReadout::max_tracks - 1)];
    juce::String text;
    if (take.armed) {
        text << "ARMED ";
        for (std::uint32_t b = 0; b < std::max<std::uint32_t>(engine_.beats_per_bar(), take.beats_left); ++b) {
            text << (b < take.beats_left ? "#" : ".");
        }
    } else {
        text << "listening";
    }
    const auto chosen = engine_.take_length(track);
    const auto effective = engine_.effective_take_length(track);
    text << "    keeps " << static_cast<int>(effective) << (effective == 1 ? " bar" : " bars");
    if (effective != chosen) {
        text << " (" << static_cast<int>(chosen) << " does not fit now)";
    }
    if (take.last.isNotEmpty()) {
        text << "    last: " << take.last;
    }
    const auto latency = engine_.input_latency();
    text << "    in latency " << (latency >= 0 ? juce::String(latency) : juce::String("unknown: 0"));
    if (take_refused_.isNotEmpty()) {
        text << "    refused: " << take_refused_;
    }
    take_readout_.setText(text, juce::dontSendNotification);

    // Kept takes on disk (issue #15): the last write, or where they go.
    juce::String disk = "Takes to disk: ";
    if (library_ == nullptr) {
        disk << "off";
    } else if (const auto w = library_->last_write()) {
        disk << juce::String(w->describe());
    } else {
        disk << juce::String(library_->folder().wstring().c_str());
    }
    if (library_readout_.getText() != disk) {
        library_readout_.setText(disk, juce::dontSendNotification);
        library_readout_.setColour(juce::Label::textColourId,
                                   disk.contains("NOT SAVED") ? juce::Colours::red : juce::Colours::white);
    }
}

void DeviceSetupComponent::select_instrument(std::size_t track)
{
    // Issue #29: the keys play this track's instrument and the controls edit
    // it; they show what it was last given.
    if (track >= sounds_.size() || !engine_.select_track(track)) {
        return;
    }
    instrument_ = track;
    sound_ = &sounds_[track];
    const engine::SamplerZone& zone = sound_->zone;
    if (zone.source != nullptr) {
        start_.setText(juce::String(static_cast<juce::int64>(zone.shape.start)), false);
        const std::int64_t end = zone.shape.end >= 0 ? zone.shape.end : zone.source->frames();
        end_.setText(juce::String(static_cast<juce::int64>(end)), false);
        const int mode = zone.shape.mode == engine::TimeMode::bars ? 1 : zone.shape.mode == engine::TimeMode::seconds ? 2 : 3;
        time_mode_.setSelectedId(mode, juce::dontSendNotification);
        time_value_.setText(juce::String(mode == 1 ? zone.shape.bars : mode == 2 ? zone.shape.seconds : zone.shape.speed, 3),
                            false);
    }
    tape_.setToggleState(zone.tape.on, juce::dontSendNotification);
    tape_mode_.setButtonText(zone.tape.mode == engine::TapeMode::resume ? "RESUME" : "RESTART");
    tape_length_.setText(juce::String(zone.tape.length_seconds, 2), false);
    tape_rewind_.setText(juce::String(zone.tape.rewind_seconds, 2), false);
    amp_attack_.setText(juce::String(zone.amp.attack_seconds * 1000.0, 1), false);
    amp_decay_.setText(juce::String(zone.amp.decay_seconds * 1000.0, 1), false);
    amp_sustain_.setText(juce::String(zone.amp.sustain_level, 2), false);
    amp_release_.setText(juce::String(zone.amp.release_seconds * 1000.0, 1), false);
    using engine::FilterType;
    filter_type_.setButtonText(zone.filter.type == FilterType::low_pass    ? "LP"
                               : zone.filter.type == FilterType::high_pass ? "HP"
                               : zone.filter.type == FilterType::band_pass ? "BP"
                                                                           : "OFF");
    filter_cutoff_.setText(juce::String(zone.filter.cutoff_hz, 0), false);
    filter_reso_.setText(juce::String(zone.filter.resonance, 2), false);
    filter_env_.setText(juce::String(zone.filter.env_octaves, 1), false);
    balance_.setText(juce::String(zone.balance, 2), false);
    b_offset_.setText(juce::String(zone.b_offset_semitones), false);
    direction_refused_.clear();
    update_loop_controls();
    update_tape_text();
    update_b_text();
}

void DeviceSetupComponent::take_kept(std::size_t track)
{
    // The engine made the take the zone's sound; the shape controls now edit it.
    const auto info = engine_.last_take(track);
    if (info.sound == nullptr || track >= sounds_.size()) {
        return;
    }
    if (track != instrument_) { // another track's instrument (issue #29): its copy only
        engine::SamplerZone& zone = sounds_[track].zone;
        zone.source = info.sound;
        zone.sample = info.sound;
        zone.shape = info.shape;
        zone.root_key = 60;
        zone.fine_tune_cents = 0.0;
        zone.loop = engine::ZoneLoop{};
        if (zone.direction == engine::PlayDirection::ping_pong) {
            zone.direction = engine::PlayDirection::forward;
        }
        loaded_slot(track, engine::SoundSlot::a) = LoadedSlot{};
        return;
    }
    sound_->zone.source = info.sound;
    sound_->zone.sample = info.sound;
    sound_->zone.shape = info.shape;
    sound_->zone.root_key = 60;
    sound_->zone.fine_tune_cents = 0.0;
    reset_loop(); // the engine published the take with the loop off
    replace_loaded(engine::SoundSlot::a, platform::LoadedSound{}, 0); // a fresh take is at the engine's rate
    ++load_serial_;
    snap_ = engine::TrimSnap::sixteenth;
    start_.setText("0", false);
    end_.setText(juce::String(static_cast<juce::int64>(info.sound->frames())), false);
    time_mode_.setSelectedId(3, juce::dontSendNotification); // SPEED 1x (ADR 0148)
    time_value_.setText(juce::String(info.shape.speed, 3), false);
    shape_title_.setText("Shape (take, track " + juce::String(static_cast<int>(track) + 1) + ", snap 1/16): S, E, time",
                         juce::dontSendNotification);
}

void DeviceSetupComponent::update_play_text()
{
    const auto& mapper = inputs_.mapper();
    const int low = engine::default_keyboard_base_note + 12 * mapper.octave();
    juce::String text;
    text << "Play (mapping \"" << juce::String(mapper.mapping().name) << "\"): keys A W S E D F T G Y H U J = "
         << note_name(low) << ".." << note_name(low + 11) << ", Up/Down = octave (" << (mapper.octave() >= 0 ? "+" : "")
         << mapper.octave() << ")\n";
    juce::StringArray midi;
    for (const auto& d : inputs_.devices()) {
        midi.add(d.name);
    }
    text << "MIDI inputs on: " << (midi.isEmpty() ? juce::String("none (tick them above)") : midi.joinIntoString(", "))
         << "\n";
    text << "Held notes: " << static_cast<int>(mapper.held_count());
    if (const auto e = inputs_.last_event()) {
        text << "    Last: " << describe(*e) << " (" << inputs_.source_name(e->source) << ")";
    }
    text << "\n";
    for (auto* source : inputs_.sources()) {
        const auto l = inputs_.latency(*source);
        if (l.count > 0) {
            text << source->name() << " event->command: " << juce::String(l.mean_ms(), 3) << " ms mean, "
                 << juce::String(l.max_ms, 3) << " ms max    ";
        }
    }
    const auto stats = inputs_.stats();
    if (stats.dropped_commands + stats.dropped_events > 0) {
        text << "Dropped input: " << static_cast<juce::int64>(stats.dropped_events) << " events, "
             << static_cast<juce::int64>(stats.dropped_commands) << " commands";
    }
    play_.setText(text, juce::dontSendNotification);
}

engine::ClipId DeviceSetupComponent::shown_clip() const
{
    // With repoints in flight (issue #39). A track with no clip keeps the
    // last clip shown (the CLIP BAR keeps its clip when you change track).
    const engine::ClipId current = engine_.current_track_clip(instrument_).current();
    if (current != engine::no_clip) {
        last_shown_ = current;
        return current;
    }
    if (last_shown_ != engine::no_clip && engine_.clip_store().get(last_shown_) != nullptr) {
        return last_shown_;
    }
    return test_clip_;
}

// ---- RECENT SOUNDS (issue #20) ------------------------------------------------

void DeviceSetupComponent::update_recent()
{
    if (recent_ == nullptr || recent_->revision() == recent_revision_) {
        return; // an atomic read per tick: the disk is never polled
    }
    recent_revision_ = recent_->revision();
    recent_rows_ = recent_->entries();
    const auto open = recent_->last_open();
    juce::String title = "RECENT SOUNDS (" + juce::String(static_cast<int>(recent_rows_.size())) + ")";
    if (open.done && open.rebuilt && !recent_rows_.empty()) {
        title << "  rebuilt: " << juce::String(open.why);
    }
    recent_title_.setText(title, juce::dontSendNotification);
    recent_list_.updateContent();
    recent_list_.repaint();
}

int DeviceSetupComponent::getNumRows()
{
    return static_cast<int>(recent_rows_.size());
}

void DeviceSetupComponent::paintListBoxItem(int row, juce::Graphics& g, int width, int height, bool selected)
{
    if (row < 0 || row >= static_cast<int>(recent_rows_.size())) {
        return;
    }
    const auto& r = recent_rows_[static_cast<std::size_t>(row)];
    g.fillAll(selected ? juce::Colours::darkslategrey : juce::Colours::black);
    g.setFont(juce::FontOptions(juce::Font::getDefaultMonospacedFontName(), 14.0f, juce::Font::plain));
    juce::String text;
    text << juce::String(r.take.bars, 2) << " BARS  " << juce::String(r.take.root_name).paddedRight(' ', 4) << " "
         << juce::Time(static_cast<juce::int64>(r.take.kept_at_unix_ms)).formatted("%Y-%m-%d %H:%M:%S") << "  "
         << juce::String(r.name);
    if (r.audio_missing) {
        text << "  AUDIO MISSING";
    }
    g.setColour(r.audio_missing ? juce::Colours::red : juce::Colours::white);
    g.drawText(text, juce::Rectangle<int>(0, 0, width, height).reduced(6, 0), juce::Justification::centredLeft);
}

void DeviceSetupComponent::listBoxItemClicked(int row, const juce::MouseEvent&)
{
    if (recent_ == nullptr || row < 0 || row >= static_cast<int>(recent_rows_.size())) {
        return;
    }
    const auto& entry = recent_rows_[static_cast<std::size_t>(row)];
    recent_status_.setColour(juce::Label::textColourId, juce::Colours::white); // an error clears at the next pick
    recent_status_.setText("LOADING " + juce::String(entry.name) + "...", juce::dontSendNotification);
    // Read and converted on the index's thread; made the sound here.
    const std::uint64_t serial = ++load_serial_;
    recent_->load(entry, engine_.sample_rate(),
                  [safe = juce::Component::SafePointer<DeviceSetupComponent>(this), serial](const platform::LoadedSound& s) {
                      juce::MessageManager::callAsync([safe, s, serial] {
                          if (safe != nullptr && safe->load_serial_ == serial) {
                              safe->sound_loaded(s);
                          }
                      });
                  });
}

void DeviceSetupComponent::open_file()
{
    if (recent_ == nullptr) {
        return;
    }
    // Asynchronous: the message thread is never blocked by the dialog.
    chooser_ = std::make_unique<juce::FileChooser>("Open a sound file",
                                                   juce::File::getSpecialLocation(juce::File::userMusicDirectory),
                                                   "*.wav;*.wave;*.bwf;*.aif;*.aiff;*.aifc;*.flac");
    chooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                          [safe = juce::Component::SafePointer<DeviceSetupComponent>(this)](const juce::FileChooser& c) {
                              if (safe == nullptr) {
                                  return;
                              }
                              const juce::File file = c.getResult();
                              if (file != juce::File()) {
                                  safe->load_file(file);
                              }
                          });
}

bool DeviceSetupComponent::isInterestedInFileDrag(const juce::StringArray& files)
{
    // Any file is taken: one we cannot read is refused with its reason.
    return recent_ != nullptr && !files.isEmpty();
}

void DeviceSetupComponent::fileDragEnter(const juce::StringArray&, int, int)
{
    dragging_file_ = true;
    repaint();
}

void DeviceSetupComponent::fileDragExit(const juce::StringArray&)
{
    dragging_file_ = false;
    repaint();
}

void DeviceSetupComponent::filesDropped(const juce::StringArray& files, int, int)
{
    dragging_file_ = false;
    repaint();
    if (!files.isEmpty()) {
        load_file(juce::File(files[0])); // one track, one sound: the first file
    }
}

void DeviceSetupComponent::paintOverChildren(juce::Graphics& g)
{
    if (dragging_file_) {
        g.setColour(juce::Colours::yellow);
        g.drawRect(getLocalBounds(), 4);
    }
}

void DeviceSetupComponent::load_file(const juce::File& file)
{
    if (recent_ == nullptr) {
        return;
    }
    recent_status_.setColour(juce::Label::textColourId, juce::Colours::white);
    recent_status_.setText("LOADING " + file.getFileName() + "...", juce::dontSendNotification);
    // Decoded and converted on the RECENT SOUNDS thread, never here or on the
    // audio thread; made the sound here.
    const std::uint64_t serial = ++load_serial_;
    recent_->load_file(std::filesystem::path(file.getFullPathName().toWideCharPointer()), engine_.sample_rate(),
                       engine_.tempo_bpm(), engine_.beats_per_bar(),
                       [safe = juce::Component::SafePointer<DeviceSetupComponent>(this), serial](const platform::LoadedSound& s) {
                           juce::MessageManager::callAsync([safe, s, serial] {
                               if (safe != nullptr && safe->load_serial_ == serial) {
                                   safe->sound_loaded(s);
                               }
                           });
                       });
}

void DeviceSetupComponent::sound_loaded(const platform::LoadedSound& loaded)
{
    if (!loaded.ok) {
        // The track keeps its sound.
        recent_status_.setColour(juce::Label::textColourId, juce::Colours::red);
        recent_status_.setText("LOAD FAILED: " + juce::String(loaded.error), juce::dontSendNotification);
        return;
    }
    if (load_into_b_.getToggleState()) {
        sound_loaded_into_b(loaded); // issue #17
        return;
    }
    // The zone's source, with its shape and root as the given one; the engine
    // shapes it and detects its key, as for a fresh take. A take keeps a root
    // set by hand and stays linked to its sidecar (issue #25).
    const std::uint64_t take_id = platform::expect_reloaded_take(engine_, library_, loaded);
    loaded.apply_to(sound_->zone);
    reset_loop();
    engine_.publish(instrument_, std::make_unique<engine::ProjectSnapshot>(*sound_));
    replace_loaded(engine::SoundSlot::a, loaded, take_id);
    snap_ = loaded.snap;
    const bool file = loaded.origin == platform::SoundOrigin::file;
    start_.setText("0", false);
    end_.setText(juce::String(static_cast<juce::int64>(loaded.sound->frames())), false);
    // Takes and files alike start at SPEED 1x (ADR 0148, 0149).
    time_mode_.setSelectedId(3, juce::dontSendNotification);
    time_value_.setText(juce::String(loaded.shape.speed, 3), false);
    shape_title_.setText(juce::String(file ? "Shape (file" : "Shape (recent sound") + ", snap " +
                             engine::trim_snap_name(loaded.snap) + "): S, E, time",
                         juce::dontSendNotification);
    juce::String text = "LOADED " + juce::String(loaded.name) + " (";
    if (file) {
        text << juce::String(loaded.format) << " " << static_cast<int>(loaded.bits) << "-bit, "
             << juce::String(loaded.shape.seconds, 2) << " s, ";
    } else {
        text << juce::String(loaded.shape.bars, 2) << " BARS, ";
    }
    text << juce::String(loaded.milliseconds, 0) << " ms";
    if (loaded.resampled) {
        text << ", " << juce::String(loaded.file_rate, 0) << " Hz converted";
    }
    text << ")";
    recent_status_.setText(text, juce::dontSendNotification);
}

void DeviceSetupComponent::replace_loaded(engine::SoundSlot slot, const platform::LoadedSound& loaded,
                                          std::uint64_t take_id)
{
    LoadedSlot& s = loaded_slot(slot);
    s.loaded = loaded;
    s.take_id = take_id;
    ++s.generation; // a conversion of the sound it held is stale
    s.reconverting = false;
}

void DeviceSetupComponent::check_rate()
{
    check_rate(engine::SoundSlot::a);
    check_rate(engine::SoundSlot::b); // issue #27
}

void DeviceSetupComponent::check_rate(engine::SoundSlot slot)
{
    const double rate = engine_.sample_rate();
    LoadedSlot& s = loaded_slot(slot);
    const engine::SamplerSound sound = engine::sound_of(sound_->zone, slot);
    if (recent_ == nullptr || s.reconverting || !s.loaded.ok || s.loaded.original == nullptr || !(rate > 0.0) ||
        sound.source != s.loaded.sound || std::abs(s.loaded.sound->sample_rate() - rate) <= 1e-6) {
        return;
    }
    // The device rate changed under a loaded sound: convert it again from
    // its original, off this thread, keeping the shape as set.
    s.reconverting = true;
    const juce::String name = juce::String(slot == engine::SoundSlot::b ? "B: " : "") + juce::String(s.loaded.name);
    recent_status_.setColour(juce::Label::textColourId, juce::Colours::white);
    recent_status_.setText("CONVERTING " + name + " TO " + juce::String(rate, 0) + " Hz...", juce::dontSendNotification);
    const std::uint64_t generation = s.generation;
    recent_->reconvert(s.loaded, sound.shape, rate,
                       [safe = juce::Component::SafePointer<DeviceSetupComponent>(this), slot,
                        generation](const platform::LoadedSound& converted) {
                           juce::MessageManager::callAsync([safe, slot, generation, converted] {
                               if (safe != nullptr && safe->loaded_slot(slot).generation == generation) {
                                   safe->sound_reconverted(slot, converted);
                               }
                           });
                       });
}

void DeviceSetupComponent::sound_reconverted(engine::SoundSlot slot, const platform::LoadedSound& converted)
{
    LoadedSlot& s = loaded_slot(slot);
    s.reconverting = false;
    const bool b = slot == engine::SoundSlot::b;
    if (!converted.ok) {
        s.loaded = platform::LoadedSound{}; // not tried again
        recent_status_.setColour(juce::Label::textColourId, juce::Colours::red);
        recent_status_.setText(juce::String(b ? "B: " : "") + juce::String(converted.error), juce::dontSendNotification);
        return;
    }
    // The same sound and shape, at the new rate, S/E and loop scaled; the
    // root as it stands (a root by hand kept). A reloaded take stays linked.
    s.take_id = platform::publish_reconverted(engine_, library_, *sound_, slot, converted, s.take_id);
    s.loaded = converted;
    const std::int64_t end = converted.shape.end >= 0 ? converted.shape.end : converted.sound->frames();
    if (b) {
        b_start_.setText(juce::String(static_cast<juce::int64>(converted.shape.start)), false);
        b_end_.setText(juce::String(static_cast<juce::int64>(end)), false);
        update_b_text();
    } else {
        update_loop_controls();
        start_.setText(juce::String(static_cast<juce::int64>(converted.shape.start)), false);
        end_.setText(juce::String(static_cast<juce::int64>(end)), false);
    }
    recent_status_.setText("CONVERTED " + juce::String(b ? "B: " : "") + juce::String(converted.name) + " TO " +
                               juce::String(converted.sound->sample_rate(), 0) + " Hz (" +
                               juce::String(converted.milliseconds, 0) + " ms)",
                           juce::dontSendNotification);
}

// ---- A/B dual sample (issue #17) ----------------------------------------------

void DeviceSetupComponent::apply_b()
{
    engine::SamplerZone& zone = sound_->zone;
    const float balance = static_cast<float>(std::clamp(balance_.getText().getDoubleValue(), 0.0, 1.0));
    const int offset = std::clamp(b_offset_.getText().getIntValue(), -engine::SamplerZone::max_b_offset,
                                  engine::SamplerZone::max_b_offset);
    balance_.setText(juce::String(balance, 2), false);
    b_offset_.setText(juce::String(offset), false);
    bool changed = balance != zone.balance || offset != zone.b_offset_semitones;
    zone.balance = balance;
    zone.b_offset_semitones = offset;
    if (zone.b.source != nullptr) {
        // B's S and E, on B's snap unless Free (as A's).
        engine::SoundShape shape = zone.b.shape;
        const auto& source = *zone.b.source;
        const engine::TrimSnap snap = free_snap_.getToggleState() ? engine::TrimSnap::free : b_snap_;
        shape.start = engine::snap_trim_point(source, b_start_.getText().getLargeIntValue(), snap, shape.tempo_bpm,
                                              shape.beats_per_bar);
        const std::int64_t end = b_end_.getText().getLargeIntValue();
        shape.end = end >= 0 ? engine::snap_trim_point(source, end, snap, shape.tempo_bpm, shape.beats_per_bar) : -1;
        b_start_.setText(juce::String(static_cast<juce::int64>(shape.start)), false);
        b_end_.setText(juce::String(static_cast<juce::int64>(shape.end >= 0 ? shape.end : source.frames())), false);
        if (!(shape == zone.b.shape)) {
            zone.b.shape = shape;
            zone.b.loop = engine::ZoneLoop{}; // B's loop is off here (not editable in this window)
            changed = true;
        }
    }
    if (changed) {
        engine_.publish(instrument_, std::make_unique<engine::ProjectSnapshot>(*sound_));
    }
    update_b_text();
}

void DeviceSetupComponent::update_b_text()
{
    juce::String text;
    if (sound_->zone.b.sample == nullptr) {
        text << "B: empty (A only)";
    } else {
        const auto k = engine_.key_status(engine::SoundSlot::b);
        const auto s = engine_.shape_status(engine::SoundSlot::b);
        text << "B: ";
        if (k.keyed) {
            const int cents = static_cast<int>(std::lround(k.root_cents));
            text << "ROOT " << note_name(k.root_note) << " " << (cents >= 0 ? "+" : "-")
                 << juce::String(std::abs(cents)).paddedLeft('0', 2) << " CT" << (k.analyzing ? " (analyzing)" : "");
        }
        if (s.shaping) {
            text << "  " << juce::String(s.requested.seconds, 2) << " s, " << juce::String(s.requested.bars, 2)
                 << " bars  " << (s.up_to_date ? "ready" : "rendering");
        }
        const auto cache = engine_.pitch_cache(engine::SoundSlot::b).stats();
        text << "  cache " << static_cast<int>(cache.cached_keys) << " keys, "
             << juce::String(static_cast<double>(cache.cached_bytes) / 1e6, 1) << " MB";
    }
    if (b_readout_.getText() != text) {
        b_readout_.setText(text, juce::dontSendNotification);
    }
}

void DeviceSetupComponent::take_kept_into_b(std::size_t track, const engine::TakeInfo& info)
{
    // The engine made the take sound B (A untouched); B's S and E now edit it.
    if (info.sound == nullptr || track >= sounds_.size()) {
        return;
    }
    engine::SamplerSound b;
    b.source = info.sound;
    b.sample = info.sound;
    b.shape = info.shape;
    sounds_[track].zone.b = b;
    if (track != instrument_) { // another track's instrument (issue #29): its copy only
        loaded_slot(track, engine::SoundSlot::b) = LoadedSlot{};
        return;
    }
    replace_loaded(engine::SoundSlot::b, platform::LoadedSound{}, 0); // a fresh take is at the engine's rate
    b_snap_ = engine::TrimSnap::sixteenth;
    b_start_.setText("0", false);
    b_end_.setText(juce::String(static_cast<juce::int64>(info.sound->frames())), false);
    update_b_text();
}

void DeviceSetupComponent::sound_loaded_into_b(const platform::LoadedSound& loaded)
{
    // B's source, shaped and analysed on its own; a reloaded take stays
    // linked to its sidecar (the engine matches it in either sound).
    const std::uint64_t take_id = platform::expect_reloaded_take(engine_, library_, loaded);
    loaded.apply_to(sound_->zone, engine::SoundSlot::b);
    engine_.publish(instrument_, std::make_unique<engine::ProjectSnapshot>(*sound_));
    replace_loaded(engine::SoundSlot::b, loaded, take_id); // converted again at a rate change (issue #27)
    b_snap_ = loaded.snap;
    b_start_.setText("0", false);
    b_end_.setText(juce::String(static_cast<juce::int64>(loaded.sound->frames())), false);
    recent_status_.setColour(juce::Label::textColourId, juce::Colours::white);
    recent_status_.setText("LOADED INTO B: " + juce::String(loaded.name), juce::dontSendNotification);
    update_b_text();
}

} // namespace pun::app
