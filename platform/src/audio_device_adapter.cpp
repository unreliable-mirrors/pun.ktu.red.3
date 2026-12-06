// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/audio_device_adapter.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <exception>
#include <thread>

namespace pun::platform {

bool asio_enabled() noexcept
{
#if JUCE_ASIO
    return true;
#else
    return false;
#endif
}

void create_default_device_types(juce::OwnedArray<juce::AudioIODeviceType>& types)
{
    auto add = [&types](juce::AudioIODeviceType* type) {
        if (type != nullptr) {
            types.add(type);
        }
    };
#if JUCE_WINDOWS
#if JUCE_ASIO
    add(juce::AudioIODeviceType::createAudioIODeviceType_ASIO());
#endif
    add(juce::AudioIODeviceType::createAudioIODeviceType_WASAPI(juce::WASAPIDeviceMode::exclusive));
    add(juce::AudioIODeviceType::createAudioIODeviceType_WASAPI(juce::WASAPIDeviceMode::shared));
#elif JUCE_LINUX
    add(juce::AudioIODeviceType::createAudioIODeviceType_ALSA());
    add(juce::AudioIODeviceType::createAudioIODeviceType_JACK()); // nullptr when built without JACK
#elif JUCE_MAC
    add(juce::AudioIODeviceType::createAudioIODeviceType_CoreAudio());
#elif JUCE_ANDROID
    // Issue #274 (ADR 0320): Oboe alone. It opens AAudio (Android 8.1 and
    // later, so every device we run on) and falls back to OpenSL ES by itself
    // where AAudio is known to misbehave; JUCE's OpenSL ES and Java
    // AudioTrack types would add nothing but higher latency.
    add(juce::AudioIODeviceType::createAudioIODeviceType_Oboe());
#endif
}

void create_cue_fallback_device_types(juce::OwnedArray<juce::AudioIODeviceType>& types)
{
    if (auto* type = juce::AudioIODeviceType::createAudioIODeviceType_DirectSound()) {
        types.add(type);
    }
}

// ---------------------------------------------------------------------------
// The session: devices that failed to open, and whether device creation is
// automatic (the adapter's own opening, or JUCE's fallback after a device
// list change) or the player's.

struct AudioDeviceAdapter::Session {
    std::vector<Identity> failed;
    int automatic = 0;     // > 0 while device creation is automatic
    int refuse_all = 0;    // > 0 while the adapter only selects a driver type (no device may open)
    Identity last_request; // the last device a driver type was asked to create

    [[nodiscard]] static juce::String name_of(const Identity& id)
    {
        return id.output.isNotEmpty() ? id.output : id.input;
    }

    // `whole`: the type's devices are whole interfaces (ASIO), so a device
    // failed whichever direction it was asked for; otherwise (WASAPI) the
    // output and input pair failed.
    [[nodiscard]] bool is_failed(const Identity& id, bool whole) const
    {
        return std::any_of(failed.begin(), failed.end(), [&](const Identity& f) {
            return whole ? f.type == id.type && name_of(f) == name_of(id) : f == id;
        });
    }
    void mark_failed(const Identity& id)
    {
        if (!id.empty() && !is_failed(id, false)) {
            failed.push_back(id);
        }
    }
    void clear_failed(const Identity& id)
    {
        // A device that opens is no longer failed, with any input pairing.
        failed.erase(std::remove_if(failed.begin(), failed.end(),
                                    [&](const Identity& f) { return f.type == id.type && name_of(f) == name_of(id); }),
                     failed.end());
    }

    // For the driver-type wrappers.
    [[nodiscard]] bool refuses(const juce::String& type, const juce::String& output, const juce::String& input,
                               bool whole) const
    {
        return automatic > 0 && is_failed({type, output, input}, whole);
    }
    void requested(const juce::String& type, const juce::String& output, const juce::String& input, bool created)
    {
        last_request = {type, output, input};
        if (!created) {
            mark_failed(last_request);
        }
    }
};

namespace {

// A driver type from the factory, wrapped: it forwards everything, but in
// automatic mode refuses at once to create a device that already failed in
// this session (an absent ASIO driver can take seconds to give up), and it
// records devices that fail to be created. The driver's list-change
// notifications are forwarded in automatic mode, because JUCE's
// AudioDeviceManager reacts to them by reopening the saved or default
// device. The player's own picks (through the selector) always reach the
// driver. While the adapter only selects a driver type it refuses every
// device: JUCE 8.0.15 picks a type's default device by creating a temporary
// device for each of the type's outputs and inputs (to match sample rates;
// AudioDeviceManager::insertDefaultDeviceNames), which for ASIO means
// loading every installed driver.
class SessionDeviceType final : public juce::AudioIODeviceType, private juce::AudioIODeviceType::Listener {
public:
    SessionDeviceType(std::unique_ptr<juce::AudioIODeviceType> inner, AudioDeviceAdapter::Session& session)
        : juce::AudioIODeviceType(inner->getTypeName()), inner_(std::move(inner)), session_(session)
    {
        inner_->addListener(this);
    }
    ~SessionDeviceType() override { inner_->removeListener(this); }

    SessionDeviceType(const SessionDeviceType&) = delete;
    SessionDeviceType& operator=(const SessionDeviceType&) = delete;

    void scanForDevices() override { inner_->scanForDevices(); }
    juce::StringArray getDeviceNames(bool inputs) const override { return inner_->getDeviceNames(inputs); }
    int getDefaultDeviceIndex(bool input) const override { return inner_->getDefaultDeviceIndex(input); }
    int getIndexOfDevice(juce::AudioIODevice* device, bool input) const override
    {
        return inner_->getIndexOfDevice(device, input);
    }
    bool hasSeparateInputsAndOutputs() const override { return inner_->hasSeparateInputsAndOutputs(); }

    juce::AudioIODevice* createDevice(const juce::String& output, const juce::String& input) override
    {
        if (session_.refuse_all > 0) {
            return nullptr;
        }
        if (session_.refuses(getTypeName(), output, input, !inner_->hasSeparateInputsAndOutputs())) {
            session_.requested(getTypeName(), output, input, false);
            return nullptr;
        }
        juce::AudioIODevice* device = inner_->createDevice(output, input);
        // ASIO devices open the driver in their constructor and report a
        // failure through getLastError().
        session_.requested(getTypeName(), output, input, device != nullptr && device->getLastError().isEmpty());
        return device;
    }

private:
    void audioDeviceListChanged() override
    {
        ++session_.automatic;
        callDeviceChangeListeners();
        --session_.automatic;
    }

    std::unique_ptr<juce::AudioIODeviceType> inner_;
    AudioDeviceAdapter::Session& session_;
};

juce::String default_name(const juce::AudioIODeviceType& type, bool input)
{
    const juce::StringArray names = type.getDeviceNames(input);
    if (names.isEmpty()) {
        return {};
    }
    const int index = type.getDefaultDeviceIndex(input);
    return names[index >= 0 && index < names.size() ? index : 0];
}

double elapsed_ms(std::int64_t start_ticks)
{
    return juce::Time::highResolutionTicksToSeconds(juce::Time::getHighResolutionTicks() - start_ticks) * 1000.0;
}

} // namespace

void AudioDeviceAdapter::Manager::createAudioDeviceTypes(juce::OwnedArray<juce::AudioIODeviceType>& types)
{
    juce::OwnedArray<juce::AudioIODeviceType> raw;
    factory_(raw);
    while (!raw.isEmpty()) {
        types.add(new SessionDeviceType(std::unique_ptr<juce::AudioIODeviceType>(raw.removeAndReturn(0)), session_));
    }
}

AudioDeviceAdapter::AudioDeviceAdapter(engine::Engine& engine) : AudioDeviceAdapter(engine, Options{}) {}

AudioDeviceAdapter::AudioDeviceAdapter(engine::Engine& engine, Options options)
    : engine_(engine),
      options_(std::move(options)),
      session_(std::make_unique<Session>()),
      manager_(options_.device_types, *session_),
      cue_output_(engine.audio_thread_guard())
{
    // Issue #267; Android reads the thread too, never asks (issue #279).
    rt_check_on_ = options_.rt_probe.os == Os::gnu_linux || options_.rt_probe.os == Os::android;
    inputs_allowed_ = options_.inputs_allowed; // issue #274
    manager_.addChangeListener(this);
    manager_.addAudioCallback(this);
}

AudioDeviceAdapter::~AudioDeviceAdapter()
{
    stop_steps();
    on_log = nullptr; // the app's log may be going
    close_cue_device();
    listen_cue_type(nullptr);
    manager_.removeChangeListener(this);
    manager_.removeAudioCallback(this);
    manager_.closeAudioDevice();
}

// ---------------------------------------------------------------------------
// Opening

void AudioDeviceAdapter::plan(const juce::XmlElement* saved_state)
{
    stop_steps();
    plan_.clear();
    next_ = 0;
    pending_ = false;
    trying_.clear();
    open_error_.clear();
    problem_.clear();
    saved_ = saved_state != nullptr ? std::make_unique<juce::XmlElement>(*saved_state) : nullptr;
    xml_after_saved_failed_.reset();
    xml_after_stripped_.reset();
    if (saved_ != nullptr) { // issue #52: the saved cue pair (its channels are in JUCE's part)
        cue_pair_.store(std::max(saved_->getIntAttribute("cuePair", 0), 0), std::memory_order_relaxed);
    }

    // Tell the manager how many channels to open, without opening anything
    // (and without JUCE loading every driver to choose a default).
    close_cue_device("the main device is opening again");
    manager_.closeAudioDevice();
    ++session_->refuse_all;
    (void)manager_.initialise(input_channels(), options_.output_channels, nullptr, false);
    --session_->refuse_all;
    if (saved_ != nullptr) { // issue #103: the saved cue device, opened once a main device is
        cue_type_ = saved_->getStringAttribute("cueDeviceType");
        cue_name_ = saved_->getStringAttribute("cueDeviceName");
        if (cue_name_.isEmpty()) {
            cue_type_.clear();
        }
        cue_problem_.clear();
        cue_tried_ = false;
        listen_cue_type(cue_name_.isNotEmpty() ? find_type(cue_type_) : nullptr);
    }

    juce::String saved_type;
    if (saved_ != nullptr) {
        plan_.push_back({Candidate::Kind::saved, {}, {}});
        saved_type = saved_->getStringAttribute("deviceType");
    }
    // The saved setup's driver type first (a saved device that is gone falls
    // back to that driver's default device), then the preference order.
    std::vector<juce::AudioIODeviceType*> order;
    for (auto* type : manager_.getAvailableDeviceTypes()) {
        if (type->getTypeName() == saved_type) {
            order.insert(order.begin(), type);
        } else {
            order.push_back(type);
        }
    }
    for (auto* type : order) {
        const juce::StringArray outputs = type->getDeviceNames(false);
        if (outputs.isEmpty()) {
            continue;
        }
        plan_.push_back({Candidate::Kind::type_default, type->getTypeName(), {}});
        // Drivers whose devices are whole interfaces (ASIO): each device in
        // turn, since an installed driver need not have its hardware
        // connected. WASAPI endpoints are not tried one by one; the next
        // mode is tried instead.
        if (!type->hasSeparateInputsAndOutputs()) {
            const juce::String first = default_name(*type, false);
            for (const juce::String& name : outputs) {
                if (name != first) {
                    plan_.push_back({Candidate::Kind::device, type->getTypeName(), name});
                }
            }
        }
    }
}

AudioDeviceAdapter::Identity AudioDeviceAdapter::target_of(const Candidate& candidate)
{
    if (candidate.kind == Candidate::Kind::saved) {
        const juce::String whole = saved_->getStringAttribute("audioDeviceName");
        return {saved_->getStringAttribute("deviceType"),
                whole.isNotEmpty() ? whole : saved_->getStringAttribute("audioOutputDeviceName"),
                whole.isNotEmpty() ? whole : saved_->getStringAttribute("audioInputDeviceName")};
    }
    for (auto* type : manager_.getAvailableDeviceTypes()) {
        if (type->getTypeName() != candidate.type) {
            continue;
        }
        const bool inputs = input_channels() > 0;
        if (candidate.kind == Candidate::Kind::type_default) {
            return {candidate.type, default_name(*type, false), inputs ? default_name(*type, true) : juce::String()};
        }
        const bool has_input = inputs && type->getDeviceNames(true).contains(candidate.device);
        return {candidate.type, candidate.device, has_input ? candidate.device : juce::String()};
    }
    return {};
}

bool AudioDeviceAdapter::next_candidate(Candidate& candidate, Identity& target)
{
    if (manager_.getCurrentAudioDevice() != nullptr) {
        return false; // opened, or the player picked a device meanwhile
    }
    while (next_ < plan_.size()) {
        candidate = plan_[next_++];
        target = target_of(candidate);
        if (target.empty() || session_->is_failed(target, type_has_whole_devices(target.type))) {
            continue; // gone, or failed earlier in this session: not retried
        }
        return true;
    }
    return false;
}

void AudioDeviceAdapter::select_type(const juce::String& type)
{
    if (manager_.getCurrentAudioDeviceType() == type) {
        return;
    }
    // Nothing is open while opening, so JUCE doesn't wait 1.5 s for the old
    // device here; the device it would open is refused.
    ++session_->refuse_all;
    manager_.setCurrentAudioDeviceType(type, false);
    --session_->refuse_all;
}

bool AudioDeviceAdapter::type_has_whole_devices(const juce::String& type)
{
    for (auto* t : manager_.getAvailableDeviceTypes()) {
        if (t->getTypeName() == type) {
            return !t->hasSeparateInputsAndOutputs();
        }
    }
    return false;
}

bool AudioDeviceAdapter::attempt(const Candidate& candidate, const Identity& target)
{
    const std::int64_t start = juce::Time::getHighResolutionTicks();
    ++session_->automatic;
    session_->last_request = {};
    juce::String error;
    auto open_named = [&] {
        juce::AudioDeviceManager::AudioDeviceSetup setup = manager_.getAudioDeviceSetup();
        setup.outputDeviceName = target.output;
        setup.inputDeviceName = target.input;
        setup.useDefaultInputChannels = true;
        setup.useDefaultOutputChannels = true;
        error = manager_.setAudioDeviceSetup(setup, false);
    };
    switch (candidate.kind) {
    case Candidate::Kind::saved:
        // No fallback inside JUCE: the plan has it, one attempt per step.
        // Issue #274: without the input permission, the saved setup without
        // its inputs (state() still gives the saved one).
        if (!inputs_allowed_) {
            juce::XmlElement stripped(*saved_);
            stripped.removeAttribute("audioInputDeviceName");
            stripped.removeAttribute("audioDeviceInChans");
            if (stripped.getStringAttribute("audioDeviceName").isNotEmpty()) {
                stripped.setAttribute("audioDeviceInChans", "0"); // a whole device: no inputs
            }
            error = manager_.initialise(input_channels(), options_.output_channels, &stripped, false);
            if (manager_.getCurrentAudioDevice() != nullptr) {
                xml_after_stripped_ = manager_.createStateXml();
            }
        } else {
            error = manager_.initialise(input_channels(), options_.output_channels, saved_.get(), false);
        }
        break;
    case Candidate::Kind::type_default:
        select_type(candidate.type);
        if (type_has_whole_devices(candidate.type)) {
            open_named(); // only the default device, not every driver of the type
        } else {
            // JUCE's own default (input and output with a common rate).
            error = manager_.initialise(input_channels(), options_.output_channels, nullptr, false);
        }
        break;
    case Candidate::Kind::device:
        select_type(candidate.type);
        open_named();
        break;
    }
    --session_->automatic;

    OpenAttempt a;
    a.type = target.type;
    a.output = target.output;
    a.input = target.input;
    a.saved = candidate.kind == Candidate::Kind::saved;
    a.opened = manager_.getCurrentAudioDevice() != nullptr;
    a.ms = elapsed_ms(start);
    if (a.opened) {
        session_->clear_failed(current_identity());
    } else {
        a.error = error.isNotEmpty() ? error : juce::String("the device did not open");
        session_->mark_failed(target);
        session_->mark_failed(session_->last_request);
        open_error_ = a.error;
        if (a.saved) {
            xml_after_saved_failed_ = manager_.createStateXml();
        }
    }
    attempts_.push_back(a);
    if (on_attempt) {
        on_attempt(a);
    }
    return a.opened;
}

void AudioDeviceAdapter::finish_opening()
{
    stop_steps();
    opening_ = false;
    pending_ = false;
    trying_.clear();
    last_identity_ = current_identity();
    juce::String error;
    if (manager_.getCurrentAudioDevice() == nullptr) {
        error = open_error_.isNotEmpty() ? open_error_ : juce::String("No audio device could be opened");
    }
    open_error_ = error;
    update_cue_device();
    notify();
    if (on_open_finished) {
        on_open_finished(error);
    }
}

juce::String AudioDeviceAdapter::open(const juce::XmlElement* saved_state)
{
    plan(saved_state);
    opening_ = true;
    Candidate candidate;
    Identity target;
    while (next_candidate(candidate, target)) {
        if (attempt(candidate, target)) {
            break;
        }
    }
    finish_opening();
    return open_error_;
}

void AudioDeviceAdapter::open_async(const juce::XmlElement* saved_state)
{
    plan(saved_state);
    opening_ = true;
    notify();
    schedule_step();
}

// Two ticks per attempt: the first names the device about to be tried (the
// window shows it during the pause), the second tries it. A failing ASIO
// driver blocks the message thread for its own attempt only.
void AudioDeviceAdapter::timerCallback()
{
    stopTimer();
    if (!opening_) {
        return;
    }
    if (pending_) {
        pending_ = false;
        if (manager_.getCurrentAudioDevice() != nullptr || attempt(pending_candidate_, pending_target_)) {
            finish_opening();
            return;
        }
    }
    if (!next_candidate(pending_candidate_, pending_target_)) {
        finish_opening();
        return;
    }
    pending_ = true;
    trying_ = pending_target_.type + ": "
            + (pending_target_.output.isNotEmpty() ? pending_target_.output : pending_target_.input);
    notify();
    schedule_step();
}

void AudioDeviceAdapter::schedule_step()
{
    stopTimer();
    triggerAsyncUpdate(); // the timer starts behind the messages posted so far
}

void AudioDeviceAdapter::handleAsyncUpdate()
{
    if (opening_) {
        startTimer(std::max(options_.step_delay_ms, 1));
    }
}

void AudioDeviceAdapter::stop_steps()
{
    stopTimer();
    cancelPendingUpdate();
}

std::unique_ptr<juce::XmlElement> AudioDeviceAdapter::state() const
{
    auto xml = manager_.createStateXml();
    // A saved setup that did not open: JUCE may have rewritten its XML (it
    // does when it re-enables saved MIDI inputs) with no device in it.
    // Until the player changes something, the saved setup stays their choice.
    if (saved_ != nullptr && xml_after_saved_failed_ != nullptr
        && (xml == nullptr || xml->isEquivalentTo(xml_after_saved_failed_.get(), false))) {
        xml = std::make_unique<juce::XmlElement>(*saved_);
    }
    // Issue #274: the saved setup opened without its inputs (no permission):
    // JUCE's XML unchanged since, it is still the saved one, inputs and all.
    if (saved_ != nullptr && xml_after_stripped_ != nullptr && xml != nullptr
        && xml->isEquivalentTo(xml_after_stripped_.get(), false)) {
        xml = std::make_unique<juce::XmlElement>(*saved_);
    }
    auto* device = manager_.getCurrentAudioDevice();
    if (xml == nullptr && cue_name_.isNotEmpty() && device != nullptr) {
        // Issue #103: choosing a cue device makes the open setup the
        // player's (as picking a pair does), in JUCE's own format.
        const auto setup = manager_.getAudioDeviceSetup();
        xml = std::make_unique<juce::XmlElement>("DEVICESETUP");
        xml->setAttribute("deviceType", manager_.getCurrentAudioDeviceType());
        xml->setAttribute("audioOutputDeviceName", setup.outputDeviceName);
        xml->setAttribute("audioInputDeviceName", setup.inputDeviceName);
        xml->setAttribute("audioDeviceRate", device->getCurrentSampleRate());
        xml->setAttribute("audioDeviceBufferSize", device->getCurrentBufferSizeSamples());
        if (!setup.useDefaultInputChannels) {
            xml->setAttribute("audioDeviceInChans", setup.inputChannels.toString(2));
        }
        if (!setup.useDefaultOutputChannels) {
            xml->setAttribute("audioDeviceOutChans", setup.outputChannels.toString(2));
        }
    }
    if (xml != nullptr) { // issue #52: the cue pair, beside JUCE's own attributes (none: absent)
        if (cue_pair() > 0) {
            xml->setAttribute("cuePair", cue_pair());
        } else {
            xml->removeAttribute("cuePair");
        }
        if (cue_name_.isNotEmpty()) { // issue #103: the cue device
            xml->setAttribute("cueDeviceType", cue_type_);
            xml->setAttribute("cueDeviceName", cue_name_);
        } else {
            xml->removeAttribute("cueDeviceType");
            xml->removeAttribute("cueDeviceName");
        }
    }
    return xml;
}

// ---------------------------------------------------------------------------
// CUE on a second device (issue #103, ADR 0128)

juce::AudioIODeviceType* AudioDeviceAdapter::find_type(const juce::String& name)
{
    if (name.isEmpty()) {
        return nullptr;
    }
    for (auto* type : manager_.getAvailableDeviceTypes()) {
        if (type->getTypeName() == name) {
            return type;
        }
    }
    if (!cue_extra_created_) {
        cue_extra_created_ = true;
        if (options_.cue_device_types) {
            juce::OwnedArray<juce::AudioIODeviceType> extra;
            options_.cue_device_types(extra);
            while (!extra.isEmpty()) {
                std::unique_ptr<juce::AudioIODeviceType> type(extra.removeAndReturn(0));
                bool known = false;
                for (auto* t : manager_.getAvailableDeviceTypes()) {
                    known = known || t->getTypeName() == type->getTypeName();
                }
                if (!known) {
                    type->scanForDevices();
                    cue_extra_types_.add(type.release());
                }
            }
        }
    }
    for (auto* type : cue_extra_types_) {
        if (type->getTypeName() == name) {
            return type;
        }
    }
    return nullptr;
}

juce::AudioIODeviceType* AudioDeviceAdapter::cue_list_type()
{
    const juce::String main = manager_.getCurrentAudioDeviceType();
    const juce::String main_output =
        manager_.getCurrentAudioDevice() != nullptr ? manager_.getAudioDeviceSetup().outputDeviceName : juce::String();
    if (main.isNotEmpty() && main != asio_type_name) {
        if (auto* type = find_type(main)) {
            return type;
        }
    }
    auto* wasapi = find_type(wasapi_shared_type_name);
    if (wasapi != nullptr) {
        for (const auto& name : wasapi->getDeviceNames(false)) {
            if (!(main == wasapi_shared_type_name && name == main_output)) {
                return wasapi;
            }
        }
    }
    if (auto* ds = find_type(directsound_type_name)) {
        return ds;
    }
    return wasapi;
}

std::vector<CueChoice> AudioDeviceAdapter::cue_choices()
{
    std::vector<CueChoice> choices;
    choices.push_back({CueChoice::Kind::none, 0, {}, {}, "None"});
    auto* device = manager_.getCurrentAudioDevice();
    if (device != nullptr) {
        const int outputs = device->getOutputChannelNames().size();
        for (int p = 1; 2 * p + 2 <= outputs; ++p) {
            choices.push_back({CueChoice::Kind::pair, p, {}, {},
                               "Out " + juce::String(2 * p + 1) + "/" + juce::String(2 * p + 2)});
        }
    }
    if (auto* type = cue_list_type()) {
        const juce::String main = manager_.getCurrentAudioDeviceType();
        const juce::String main_output = device != nullptr ? manager_.getAudioDeviceSetup().outputDeviceName
                                                           : juce::String();
        for (const auto& name : type->getDeviceNames(false)) {
            if (type->getTypeName() == main && name == main_output) {
                continue; // the main device itself
            }
            choices.push_back({CueChoice::Kind::device, 0, type->getTypeName(), name, name + " 1/2"});
        }
    }
    return choices;
}

CueChoice AudioDeviceAdapter::cue_choice() const
{
    if (cue_name_.isNotEmpty()) {
        return {CueChoice::Kind::device, 0, cue_type_, cue_name_, cue_name_ + " 1/2"};
    }
    const int p = cue_pair();
    if (p > 0) {
        return {CueChoice::Kind::pair, p, {}, {}, "Out " + juce::String(2 * p + 1) + "/" + juce::String(2 * p + 2)};
    }
    return {CueChoice::Kind::none, 0, {}, {}, "None"};
}

juce::String AudioDeviceAdapter::choose_cue(const CueChoice& choice)
{
    switch (choice.kind) {
    case CueChoice::Kind::pair:
        return set_cue_pair(std::max(choice.pair, 1));
    case CueChoice::Kind::device:
        return set_cue_device(choice.type, choice.device);
    case CueChoice::Kind::none:
        break;
    }
    return set_cue_pair(0);
}

juce::String AudioDeviceAdapter::set_cue_device(const juce::String& type, const juce::String& name)
{
    close_cue_device("another CUE choice");
    cue_problem_.clear();
    cue_tried_ = false;
    cue_log(name.isEmpty() ? juce::String("chosen: none")
                           : "chosen: \"" + type + "\" \"" + name + "\"");
    if (name.isEmpty()) {
        cue_type_.clear();
        cue_name_.clear();
        listen_cue_type(nullptr);
        map_cue(manager_.getCurrentAudioDevice());
        notify();
        return {};
    }
    cue_pair_.store(0, std::memory_order_relaxed); // a device replaces a pair
    cue_type_ = type;
    cue_name_ = name;
    listen_cue_type(find_type(type));
    juce::String error;
    if (manager_.getCurrentAudioDevice() != nullptr) {
        error = open_cue_device();
    }
    map_cue(manager_.getCurrentAudioDevice());
    notify();
    return error;
}

void AudioDeviceAdapter::listen_cue_type(juce::AudioIODeviceType* type)
{
    if (cue_listened_ == type) {
        return;
    }
    if (cue_listened_ != nullptr) {
        cue_listened_->removeListener(this);
    }
    cue_listened_ = type;
    if (cue_listened_ != nullptr) {
        cue_listened_->addListener(this);
    }
}

namespace {

juce::String hz(double rate)
{
    return juce::String(rate, rate == std::floor(rate) ? 0 : 1) + " Hz";
}

juce::String one_line(const juce::String& text)
{
    return text.replace("\r", "").replace("\n", " ").trim();
}

} // namespace

void AudioDeviceAdapter::cue_log(const juce::String& line)
{
    if (on_log) {
        on_log("cue device: " + line);
    }
}

juce::String AudioDeviceAdapter::cue_counters() const
{
    juce::String text;
    text << juce::String(static_cast<juce::int64>(cue_output_.callbacks.load(std::memory_order_relaxed)))
         << " callbacks, "
         << juce::String(static_cast<juce::int64>(cue_output_.frames_out.load(std::memory_order_relaxed))) << " frames, "
         << juce::String(static_cast<juce::int64>(cue_output_.reader.drops())) << " drops, "
         << juce::String(static_cast<juce::int64>(cue_output_.reader.underruns())) << " underruns";
    if (cue_ring_owned_ != nullptr) {
        text << ", " << juce::String(static_cast<juce::int64>(cue_ring_owned_->overflows()))
             << " blocks lost to a full ring";
    }
    return text;
}

juce::String AudioDeviceAdapter::open_cue_device(bool default_buffer)
{
    close_cue_device("opening it again");
    cue_tried_ = true;
    cue_opened_for_ = prepares();
    cue_watch_ms_ = -1.0;
    cue_watch_seen_ = 0;
    cue_at_smallest_ = false;
    cue_on_retry_ = default_buffer;
    cue_status_ms_ = -1.0;
    cue_status_last_.clear();
    auto* main = manager_.getCurrentAudioDevice();
    if (main == nullptr || cue_name_.isEmpty()) {
        return {};
    }
    auto fail = [this](const juce::String& why) {
        cue_problem_ = why + ". Cued tracks are on MAIN.";
        cue_log("not open: " + cue_problem_);
        return cue_problem_;
    };
    auto* type = find_type(cue_type_);
    listen_cue_type(type);
    if (type == nullptr || !type->getDeviceNames(false).contains(cue_name_)) {
        return fail("CUE device not found: " + cue_name_);
    }
    if (cue_type_ == manager_.getCurrentAudioDeviceType() && cue_name_ == manager_.getAudioDeviceSetup().outputDeviceName) {
        return fail("CUE device is the main device: " + cue_name_);
    }
    std::unique_ptr<juce::AudioIODevice> device(type->createDevice(cue_name_, {}));
    if (device == nullptr || device->getLastError().isNotEmpty()) {
        const juce::String why = device != nullptr ? one_line(device->getLastError()) : juce::String();
        return fail("CUE device did not open: " + cue_name_ + (why.isNotEmpty() ? " (" + why + ")" : juce::String()));
    }
    const int outputs = device->getOutputChannelNames().size();
    if (outputs <= 0) {
        return fail("CUE device has no outputs: " + cue_name_);
    }
    // The main rate if the device has it, else the nearest it has.
    const double main_rate = main->getCurrentSampleRate() > 0.0 ? main->getCurrentSampleRate() : 48000.0;
    double rate = main_rate;
    const auto rates = device->getAvailableSampleRates();
    if (!rates.isEmpty()) {
        rate = rates[0];
        for (double r : rates) {
            if (std::abs(r - main_rate) < std::abs(rate - main_rate)) {
                rate = r;
            }
        }
    }
    // The smallest buffer it lists; its default if that does not open
    // (issue #288: or does not run, or did not run before this session).
    const int default_size = device->getDefaultBufferSize();
    int smallest = default_size;
    for (int b : device->getAvailableBufferSizes()) {
        if (b > 0 && (smallest <= 0 || b < smallest)) {
            smallest = b;
        }
    }
    const bool needs_default = cue_needs_default_.contains(cue_type_ + "\n" + cue_name_);
    int buffer = default_buffer || needs_default ? default_size : smallest;
    const juce::String which = buffer == smallest && buffer != default_size ? "the smallest listed"
                             : default_buffer                               ? "its default, the retry"
                             : needs_default                                ? "its default: it ran only at that"
                                                                            : "its default";
    juce::BigInteger channels;
    channels.setRange(0, std::min(outputs, 2), true);
    const int open_outputs = std::min(outputs, 2);
    cue_log("opening \"" + cue_type_ + "\" \"" + cue_name_ + "\": " + hz(rate) + " (main " + hz(main_rate)
            + "), buffer " + juce::String(buffer) + " (" + which + "; default " + juce::String(default_size)
            + "), " + juce::String(open_outputs) + " of " + juce::String(outputs) + " outputs");
    juce::String error = one_line(device->open({}, channels, rate, buffer));
    if (error.isNotEmpty() && buffer != default_size) {
        cue_log("open failed at buffer " + juce::String(buffer) + " (" + error + "); trying its default, "
                + juce::String(default_size));
        device->close();
        buffer = default_size;
        error = one_line(device->open({}, channels, rate, buffer));
    }
    if (error.isNotEmpty()) {
        device->close();
        return fail("CUE device did not open: " + cue_name_ + " (" + error + ")");
    }
    const double cue_rate = device->getCurrentSampleRate() > 0.0 ? device->getCurrentSampleRate() : rate;
    const int cue_block = std::max(device->getCurrentBufferSizeSamples(), 1);
    const int main_block = std::max(main->getCurrentBufferSizeSamples(), 1);
    const double ratio = main_rate / cue_rate;
    const CueFill fill = CueFill::for_blocks(static_cast<std::uint32_t>(cue_block), ratio,
                                             static_cast<std::uint32_t>(main_block));
    cue_ring_owned_ = std::make_unique<CueRing>(fill.ring_frames);
    cue_output_.reader.reset(cue_ring_owned_.get(), ratio, fill);
    cue_output_.error.store(false, std::memory_order_relaxed);
    cue_output_.callbacks.store(0, std::memory_order_relaxed);
    cue_output_.frames_out.store(0, std::memory_order_relaxed);
    cue_at_smallest_ = buffer != default_size;
    cue_log("opened \"" + cue_name_ + "\": " + hz(cue_rate) + ", buffer " + juce::String(cue_block) + " (asked "
            + juce::String(buffer) + "), " + juce::String(device->getActiveOutputChannels().countNumberOfSetBits())
            + " outputs, output latency " + juce::String(device->getOutputLatencyInSamples()) + "; ring "
            + juce::String(static_cast<int>(cue_ring_owned_->capacity())) + " frames, target "
            + juce::String(static_cast<int>(fill.target)) + "; main " + hz(main_rate) + " / "
            + juce::String(main_block));
    device->start(&cue_output_);
    cue_device_ = std::move(device);
    cue_ring_.store(cue_ring_owned_.get(), std::memory_order_seq_cst);
    cue_problem_.clear();
    map_cue(main);
    return {};
}

void AudioDeviceAdapter::close_cue_device(const char* why) noexcept
{
    if (cue_device_ != nullptr && on_log) {
        try {
            cue_log("closed \"" + cue_name_ + "\"" + (why != nullptr ? " (" + juce::String(why) + ")" : juce::String())
                    + " after " + cue_counters());
        } catch (...) { // the log is not worth a terminate
        }
    }
    if (cue_ring_.load(std::memory_order_seq_cst) != nullptr) {
        // The main callback stops using the ring before it is freed.
        cue_ring_.store(nullptr, std::memory_order_seq_cst);
        while (cue_in_use_.load(std::memory_order_seq_cst)) {
            std::this_thread::yield();
        }
        map_cue(manager_.getCurrentAudioDevice());
    }
    if (cue_device_ != nullptr) {
        cue_device_->stop();
        cue_device_->close();
        cue_device_.reset();
    }
    cue_output_.reader.reset(nullptr, 1.0, {});
    cue_ring_owned_.reset();
}

void AudioDeviceAdapter::lose_cue_device(const juce::String& why)
{
    close_cue_device(why.toRawUTF8());
    cue_problem_ = why + ". Cued tracks are on MAIN.";
    cue_log(cue_problem_ + " Retried when the main device restarts or it is picked again.");
    cue_tried_ = true;
    cue_opened_for_ = prepares(); // retried when it comes back or the main device restarts
}

void AudioDeviceAdapter::update_cue_device()
{
    if (cue_name_.isEmpty()) {
        return;
    }
    if (manager_.getCurrentAudioDevice() == nullptr) {
        close_cue_device("the main device closed"); // reopened with the next main device
        cue_tried_ = false;
        return;
    }
    if (cue_tried_ && prepares() == cue_opened_for_) {
        return; // open (or tried) for this start of the main device
    }
    if (cue_tried_) {
        auto* main = manager_.getCurrentAudioDevice();
        cue_log("the main device started again (" + hz(main->getCurrentSampleRate()) + ", buffer "
                + juce::String(main->getCurrentBufferSizeSamples()) + "): opening \"" + cue_name_ + "\" again");
    }
    (void)open_cue_device();
}

bool AudioDeviceAdapter::watch_cue_device(double now_ms, bool main_running)
{
    if (cue_device_ == nullptr) {
        return false;
    }
    const std::uint64_t seen = cue_output_.callbacks.load(std::memory_order_relaxed);
    // Its counters, every few seconds when they changed.
    if (cue_status_ms_ < 0.0) {
        cue_status_ms_ = now_ms;
    } else if (now_ms - cue_status_ms_ >= options_.cue_status_interval_ms) {
        cue_status_ms_ = now_ms;
        const juce::String counters = cue_counters();
        if (counters != cue_status_last_) {
            cue_status_last_ = counters;
            const auto* ring = cue_ring_owned_.get();
            cue_log("\"" + cue_name_ + "\": " + counters + "; ring "
                    + juce::String(ring != nullptr ? static_cast<int>(ring->available()) : 0) + " frames (target "
                    + juce::String(static_cast<int>(cue_output_.reader.fill().target)) + ")");
        }
    }
    // Ran on the retry at its default buffer: opened at that from now on.
    if (seen > 0 && cue_on_retry_) {
        cue_on_retry_ = false;
        cue_needs_default_.addIfNotAlreadyThere(cue_type_ + "\n" + cue_name_);
        cue_log("\"" + cue_name_ + "\" runs at its default buffer, "
                + juce::String(cue_device_->getCurrentBufferSizeSamples())
                + "; opened at that for the rest of the session");
    }
    // The watchdog: no callback for a while, while the main device runs.
    if (cue_watch_ms_ < 0.0 || seen != cue_watch_seen_ || !main_running) {
        cue_watch_seen_ = seen;
        cue_watch_ms_ = now_ms;
        return false;
    }
    const double quiet_ms = now_ms - cue_watch_ms_;
    if (quiet_ms <= options_.cue_watchdog_ms) {
        return false;
    }
    const juce::String quiet = juce::String(juce::roundToInt(quiet_ms)) + " ms";
    if (seen == 0 && cue_at_smallest_) {
        cue_log("not running: no callback in " + quiet + " at buffer "
                + juce::String(cue_device_->getCurrentBufferSizeSamples()) + "; trying its default buffer");
        (void)open_cue_device(true);
        return true;
    }
    cue_log(seen == 0 ? "not running: no callback in " + quiet + " since it opened"
                      : "not running: no callback for " + quiet + " after "
                            + juce::String(static_cast<juce::int64>(seen)) + " callbacks");
    lose_cue_device("CUE device not running: " + cue_name_);
    return true;
}

void AudioDeviceAdapter::audioDeviceListChanged()
{
    if (cue_name_.isEmpty() || cue_listened_ == nullptr) {
        return;
    }
    const bool present = cue_listened_->getDeviceNames(false).contains(cue_name_);
    if (cue_device_ != nullptr && !present) {
        lose_cue_device("CUE device lost: " + cue_name_);
    } else if (cue_device_ == nullptr && present) {
        cue_log("\"" + cue_name_ + "\" is listed again: opening it");
        cue_tried_ = false; // back: open it again
        update_cue_device();
    } else {
        return;
    }
    notify();
}

void AudioDeviceAdapter::CueOutput::audioDeviceIOCallbackWithContext(const float* const*, int, float* const* outputs,
                                                                     int num_outputs, int num_samples,
                                                                     const juce::AudioIODeviceCallbackContext&)
{
    engine::AudioThreadScope scope(guard_);
    if (num_samples <= 0) {
        return;
    }
    const auto frames = static_cast<std::uint32_t>(num_samples);
    float* left = nullptr;
    float* right = nullptr;
    for (int c = 0; c < num_outputs; ++c) {
        float* out = outputs[c];
        if (out == nullptr) {
            continue;
        }
        if (left == nullptr) {
            left = out;
        } else if (right == nullptr) {
            right = out;
        } else {
            std::fill_n(out, frames, 0.0f);
        }
    }
    if (left != nullptr) {
        reader.read(left, right, frames);
    }
    frames_out.fetch_add(frames, std::memory_order_relaxed); // issue #288: atomics only
    callbacks.fetch_add(1, std::memory_order_relaxed);
}

void AudioDeviceAdapter::set_inputs_allowed(bool allowed)
{
    if (allowed == inputs_allowed_) {
        return;
    }
    inputs_allowed_ = allowed;
    // Open again, the same way (the saved setup, else the defaults), now
    // with or without the inputs.
    if (opening_ || manager_.getCurrentAudioDevice() != nullptr) {
        const auto state_now = state();
        open_async(state_now.get());
    }
}

juce::String AudioDeviceAdapter::set_cue_pair(int pair)
{
    if (cue_name_.isNotEmpty()) { // issue #103: a pair (or none) replaces a cue device
        close_cue_device("a pair or none chosen");
        cue_log(pair > 0 ? "chosen: out pair " + juce::String(pair) : juce::String("chosen: none"));
        cue_type_.clear();
        cue_name_.clear();
        cue_problem_.clear();
        listen_cue_type(nullptr);
    }
    pair = std::max(pair, 0);
    cue_pair_.store(pair, std::memory_order_relaxed);
    auto* device = manager_.getCurrentAudioDevice();
    juce::String error;
    if (device != nullptr && pair > 0 && device->getOutputChannelNames().size() >= 2 * pair + 2) {
        const juce::BigInteger active = device->getActiveOutputChannels();
        if (!active[2 * pair] || !active[2 * pair + 1]) {
            // Open the pair's channels (keeping the others): JUCE restarts
            // the device, and audioDeviceAboutToStart maps the pair.
            auto setup = manager_.getAudioDeviceSetup();
            setup.outputChannels = active;
            setup.outputChannels.setBit(2 * pair);
            setup.outputChannels.setBit(2 * pair + 1);
            setup.useDefaultOutputChannels = false;
            error = manager_.setAudioDeviceSetup(setup, true);
            device = manager_.getCurrentAudioDevice();
        }
    }
    map_cue(device);
    return error;
}

void AudioDeviceAdapter::map_cue(juce::AudioIODevice* device) noexcept
{
    const int pair = cue_pair();
    std::uint32_t first = engine::Engine::cue_output_none;
    if (cue_ring_.load(std::memory_order_seq_cst) != nullptr) {
        // Issue #103: a cue device; the callback adds two channels after the
        // device's active outputs (MAIN needs two of its own).
        const int active = device != nullptr ? device->getActiveOutputChannels().countNumberOfSetBits() : 0;
        if (active >= 2) {
            first = static_cast<std::uint32_t>(active);
        }
    } else if (device != nullptr && pair > 0) {
        const juce::BigInteger active = device->getActiveOutputChannels();
        if (active[2 * pair] && active[2 * pair + 1]) {
            // The callback gets the active outputs only, in order.
            int index = 0;
            for (int c = 0; c < 2 * pair; ++c) {
                index += active[c] ? 1 : 0;
            }
            first = static_cast<std::uint32_t>(index);
        }
    }
    engine_.set_cue_output(first);
}

bool AudioDeviceAdapter::failed_this_session(const juce::String& type, const juce::String& device) const
{
    return std::any_of(session_->failed.begin(), session_->failed.end(), [&](const Identity& f) {
        return f.type == type && (f.output.isNotEmpty() ? f.output : f.input) == device;
    });
}

void AudioDeviceAdapter::close()
{
    stop_steps();
    opening_ = false;
    pending_ = false;
    trying_.clear();
    close_cue_device("the main device closed");
    cue_tried_ = false;
    manager_.closeAudioDevice();
    last_identity_ = {};
}

int AudioDeviceAdapter::xrun_count() const
{
    auto* device = manager_.getCurrentAudioDevice();
    return device != nullptr ? device->getXRunCount() : -1;
}

DeviceStatus AudioDeviceAdapter::status() const
{
    DeviceStatus s;
    s.problem = problem_;
    s.stalled = stalled_;
    s.opening = opening_;
    s.trying = trying_;
    // Issue #103: the cue device. Listing devices goes through the driver
    // types' (cached) lists, which JUCE's API offers non-const only.
    auto& self = const_cast<AudioDeviceAdapter&>(*this);
    for (const auto& choice : self.cue_choices()) {
        s.cue_devices += choice.kind == CueChoice::Kind::device ? 1 : 0;
    }
    s.cue_device_type = cue_type_;
    s.cue_device_name = cue_name_;
    s.cue_problem = cue_problem_;
    if (cue_device_ != nullptr) {
        s.cue_device_open = true;
        s.cue_device_rate = cue_device_->getCurrentSampleRate();
        s.cue_device_buffer = cue_device_->getCurrentBufferSizeSamples();
        s.cue_drops = cue_output_.reader.drops();
        s.cue_underruns = cue_output_.reader.underruns();
        s.cue_callbacks = cue_output_.callbacks.load(std::memory_order_relaxed);
        s.cue_frames = cue_output_.frames_out.load(std::memory_order_relaxed);
    }
    auto* device = manager_.getCurrentAudioDevice();
    if (device == nullptr) {
        s.type_name = manager_.getCurrentAudioDeviceType();
        return s;
    }
    const auto setup = manager_.getAudioDeviceSetup();
    s.open = true;
    s.rt_priority = rt_notice_; // issue #267
    s.type_name = device->getTypeName();
    s.output_device = setup.outputDeviceName;
    s.input_device = setup.inputDeviceName;
    s.sample_rate = device->getCurrentSampleRate();
    s.buffer_size = device->getCurrentBufferSizeSamples();
    s.input_latency = device->getInputLatencyInSamples();
    s.output_latency = device->getOutputLatencyInSamples();
    s.input_channels = device->getActiveInputChannels().countNumberOfSetBits();
    s.output_channels = device->getActiveOutputChannels().countNumberOfSetBits();
    s.xruns = device->getXRunCount();
    s.device_outputs = device->getOutputChannelNames().size(); // issue #52
    s.cue_available = s.device_outputs >= 4;
    s.cue_pair = cue_pair();
    s.cue_live = engine_.cue_output() != engine::Engine::cue_output_none
              && (cue_name_.isEmpty() || cue_device_ != nullptr);
    return s;
}

void AudioDeviceAdapter::poll(double now_ms)
{
    bool changed = false;
    if (error_pending_.exchange(false, std::memory_order_acquire)) {
        const juce::ScopedLock lock(error_lock_);
        problem_ = "Driver error: " + pending_error_;
        changed = true;
    }

    auto* device = manager_.getCurrentAudioDevice();
    const bool running = device != nullptr && device->isPlaying();
    const std::uint64_t seen = callbacks();
    bool stalled = false;
    if (!running || seen != last_seen_callbacks_ || last_progress_ms_ < 0.0) {
        last_seen_callbacks_ = seen;
        last_progress_ms_ = now_ms;
    } else {
        stalled = now_ms - last_progress_ms_ > options_.stall_timeout_ms;
    }
    if (stalled != stalled_) {
        stalled_ = stalled;
        changed = true;
    }
    // Issue #267: a start's priority check, once.
    if (const auto rt = rt_result_.load(std::memory_order_acquire); rt != rt_seen_) {
        rt_seen_ = rt;
        const auto& limit = options_.rt_probe.limit;
        const bool limits = options_.rt_probe.os == Os::gnu_linux; // Android: no limits to name (issue #279)
        rt_notice_ = rt_notice(options_.rt_probe.os, unpack_rt_check(rt),
                               limits && limit ? limit() : std::optional<int>{},
                               device != nullptr ? device->getTypeName() : juce::String());
        changed = true;
    }
    // Issue #103: a cue device driver error closes it (cued tracks to MAIN);
    // a main device restart that sent no change message reopens it.
    if (cue_device_ != nullptr && cue_output_.error.exchange(false, std::memory_order_acquire)) {
        lose_cue_device("CUE device error: " + cue_name_);
        changed = true;
    }
    // Issue #288: one that opened but does not run.
    // The main device runs: it called back within the watchdog's time.
    const bool main_running = running && now_ms - last_progress_ms_ <= options_.cue_watchdog_ms;
    changed = watch_cue_device(now_ms, main_running) || changed;
    const bool cue_was_open = cue_device_ != nullptr;
    update_cue_device();
    changed = changed || cue_was_open != (cue_device_ != nullptr);
    if (changed) {
        notify();
    }
}

AudioDeviceAdapter::Identity AudioDeviceAdapter::current_identity() const
{
    if (manager_.getCurrentAudioDevice() == nullptr) {
        return {};
    }
    const auto setup = manager_.getAudioDeviceSetup();
    return {manager_.getCurrentAudioDeviceType(), setup.outputDeviceName, setup.inputDeviceName};
}

bool AudioDeviceAdapter::still_present(const Identity& id)
{
    for (auto* type : manager_.getAvailableDeviceTypes()) {
        if (type->getTypeName() != id.type) {
            continue;
        }
        const bool output_ok = id.output.isEmpty() || type->getDeviceNames(false).contains(id.output);
        const bool input_ok = id.input.isEmpty() || type->getDeviceNames(true).contains(id.input);
        return output_ok && input_ok;
    }
    return false;
}

void AudioDeviceAdapter::changeListenerCallback(juce::ChangeBroadcaster*)
{
    const Identity now = current_identity();
    if (!now.empty()) {
        session_->clear_failed(now); // e.g. the player picked it again once its hardware was back
    }
    if (!last_identity_.empty() && now != last_identity_ && !still_present(last_identity_)) {
        const juce::String lost = last_identity_.output.isNotEmpty() ? last_identity_.output : last_identity_.input;
        problem_ = "Device lost: " + lost + " (" + last_identity_.type + "). ";
        problem_ += now.empty() ? juce::String("No device open: pick another.")
                                : "Now using " + (now.output.isNotEmpty() ? now.output : now.input) + ".";
    } else if (!now.empty() && now != last_identity_) {
        problem_.clear(); // the player (or the adapter) picked a working device
    }
    last_identity_ = now;
    update_cue_device(); // issue #103: reopened for a restarted main device
    notify();
}

void AudioDeviceAdapter::notify()
{
    if (on_change) {
        on_change();
    }
}

void AudioDeviceAdapter::audioDeviceAboutToStart(juce::AudioIODevice* device)
{
    const double rate = device->getCurrentSampleRate();
    const int buffer = device->getCurrentBufferSizeSamples();
    const auto block = static_cast<std::uint32_t>(buffer > 0 ? buffer : 512);
    try {
        engine_.prepare(rate > 0.0 ? rate : 48000.0, block);
        max_block_ = block;
        sample_rate_ = engine_.sample_rate();
    } catch (const std::exception& e) {
        // The engine stays unprepared and renders silence.
        max_block_ = 0;
        const juce::ScopedLock lock(error_lock_);
        pending_error_ = juce::String("engine prepare failed: ") + e.what();
        error_pending_.store(true, std::memory_order_release);
    }
    seconds_per_tick_ = 1.0 / static_cast<double>(juce::Time::getHighResolutionTicksPerSecond());
    // Issue #103: the engine's cue channels for a cue device (not the audio
    // callback: allocating here is fine).
    cue_left_.assign(std::max<std::size_t>(max_block_, 1), 0.0f);
    cue_right_.assign(std::max<std::size_t>(max_block_, 1), 0.0f);
    map_cue(device); // issue #52: the active outputs may have changed
    if (rt_check_on_ && options_.rt_probe.os == Os::gnu_linux) { // issue #267: what the first callback asks for
        const auto& limit = options_.rt_probe.limit;
        rt_ask_priority_ = realtime_request_priority(limit ? limit() : std::optional<int>{});
    }
    prepares_.fetch_add(1, std::memory_order_relaxed);
}

void AudioDeviceAdapter::audioDeviceStopped() {}

// Note: JUCE 8.0.15's AudioDeviceManager wraps the device callback in a
// block-size enforcer that does not forward audioDeviceError, so drivers'
// errors rarely arrive here; the stall check in poll() is what catches a
// device that dies without leaving its driver's device list.
void AudioDeviceAdapter::audioDeviceError(const juce::String& message)
{
    const juce::ScopedLock lock(error_lock_);
    pending_error_ = message;
    error_pending_.store(true, std::memory_order_release);
}

void AudioDeviceAdapter::audioDeviceIOCallbackWithContext(const float* const* inputs, int num_inputs,
                                                          float* const* outputs, int num_outputs, int num_samples,
                                                          const juce::AudioIODeviceCallbackContext&)
{
    engine::AudioThreadScope scope(engine_.audio_thread_guard());
    if (rt_check_on_) { // issue #267: once per start, on this (new) thread
        const auto start = static_cast<std::uint32_t>(prepares_.load(std::memory_order_relaxed));
        if (start != rt_checked_start_) {
            rt_checked_start_ = start;
            check_rt_priority(start);
        }
    }
    if (num_samples <= 0) {
        return;
    }
    const auto frames = static_cast<std::uint32_t>(num_samples);
    const auto ins = static_cast<std::uint32_t>(std::max(num_inputs, 0));
    const auto outs = static_cast<std::uint32_t>(std::max(num_outputs, 0));

    const std::int64_t start = juce::Time::getHighResolutionTicks();
    const std::int64_t sample_time = engine_.sample_time();
    // Issue #103: with a cue device the engine gets two more channels after
    // the device's, written into the cue ring (the message thread waits for
    // cue_in_use_ to clear before it frees the ring).
    cue_in_use_.store(true, std::memory_order_seq_cst);
    CueRing* cue = cue_ring_.load(std::memory_order_seq_cst);
    if (cue != nullptr && (outs < 2 || outs + 2 > max_render_channels || max_block_ == 0)) {
        cue = nullptr;
    }
    if (cue != nullptr && engine_.cue_output() != outs) {
        engine_.set_cue_output(outs); // the active outputs the callback gets
    }
    render_chunked(inputs, ins, outputs, outs, frames, cue);
    cue_in_use_.store(false, std::memory_order_release);
    const std::int64_t end = juce::Time::getHighResolutionTicks();

    if (sample_rate_ > 0.0) {
        const double budget = static_cast<double>(frames) / sample_rate_;
        const double used = static_cast<double>(end - start) * seconds_per_tick_;
        engine_.post_cpu_load(static_cast<float>(used / budget), sample_time);
    }
    callbacks_.fetch_add(1, std::memory_order_relaxed);
}

// Issue #267: system calls through the probe (no allocation, no lock). The
// kernel's answer to the request is checked by reading again.
void AudioDeviceAdapter::check_rt_priority(std::uint32_t start) noexcept
{
    const auto& probe = options_.rt_probe;
    RtCheck check;
    if (probe.read) {
        check.schedule = probe.read();
    }
    if (check.schedule.known && !check.schedule.realtime() && rt_ask_priority_ > 0 && probe.request) {
        check.asked = true;
        check.asked_priority = rt_ask_priority_;
        check.granted = probe.request(rt_ask_priority_);
        if (check.granted && probe.read) {
            check.schedule = probe.read();
        }
    }
    rt_result_.store(pack_rt_check(start, check), std::memory_order_release);
}

void AudioDeviceAdapter::render_chunked(const float* const* inputs, std::uint32_t num_inputs, float* const* outputs,
                                        std::uint32_t num_outputs, std::uint32_t frames, CueRing* cue) noexcept
{
    if (cue == nullptr && (max_block_ == 0 || frames <= max_block_)) {
        engine_.render(inputs, num_inputs, outputs, num_outputs, frames);
        return;
    }
    // A callback longer than the prepared block (JUCE normally prevents
    // this), or one with a cue device (issue #103: the cue channels are the
    // block-sized scratch buffers, so blocks of at most max_block_): render
    // it in pieces through offset channel pointers.
    std::array<const float*, max_render_channels> in{};
    std::array<float*, max_render_channels> out{};
    const std::uint32_t n_in = std::min(num_inputs, max_render_channels);
    const std::uint32_t n_out = std::min(num_outputs, max_render_channels);
    for (std::uint32_t c = max_render_channels; c < num_outputs; ++c) {
        if (outputs[c] != nullptr) {
            std::fill_n(outputs[c], frames, 0.0f);
        }
    }
    const std::uint32_t chunk = max_block_ > 0 ? max_block_ : frames;
    for (std::uint32_t done = 0; done < frames;) {
        const std::uint32_t n = std::min(chunk, frames - done);
        for (std::uint32_t c = 0; c < n_in; ++c) {
            in[c] = inputs[c] != nullptr ? inputs[c] + done : nullptr;
        }
        for (std::uint32_t c = 0; c < n_out; ++c) {
            out[c] = outputs[c] != nullptr ? outputs[c] + done : nullptr;
        }
        if (cue != nullptr) { // the caller checked n_out + 2 <= max_render_channels
            out[n_out] = cue_left_.data();
            out[n_out + 1] = cue_right_.data();
            engine_.render(in.data(), n_in, out.data(), n_out + 2, n);
            (void)cue->write(cue_left_.data(), cue_right_.data(), n); // full: dropped (counted)
        } else {
            engine_.render(in.data(), n_in, out.data(), n_out, n);
        }
        done += n;
    }
}

} // namespace pun::platform
