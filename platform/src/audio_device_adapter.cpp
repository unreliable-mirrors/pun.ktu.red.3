#include <pun/platform/audio_device_adapter.hpp>

#include <algorithm>
#include <array>
#include <exception>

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
#if JUCE_ASIO
    add(juce::AudioIODeviceType::createAudioIODeviceType_ASIO());
#endif
    add(juce::AudioIODeviceType::createAudioIODeviceType_WASAPI(juce::WASAPIDeviceMode::exclusive));
    add(juce::AudioIODeviceType::createAudioIODeviceType_WASAPI(juce::WASAPIDeviceMode::shared));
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
      manager_(options_.device_types, *session_)
{
    manager_.addChangeListener(this);
    manager_.addAudioCallback(this);
}

AudioDeviceAdapter::~AudioDeviceAdapter()
{
    stop_steps();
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
    if (saved_ != nullptr) { // issue #52: the saved cue pair (its channels are in JUCE's part)
        cue_pair_.store(std::max(saved_->getIntAttribute("cuePair", 0), 0), std::memory_order_relaxed);
    }

    // Tell the manager how many channels to open, without opening anything
    // (and without JUCE loading every driver to choose a default).
    manager_.closeAudioDevice();
    ++session_->refuse_all;
    (void)manager_.initialise(options_.input_channels, options_.output_channels, nullptr, false);
    --session_->refuse_all;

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
        const bool inputs = options_.input_channels > 0;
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
        error = manager_.initialise(options_.input_channels, options_.output_channels, saved_.get(), false);
        break;
    case Candidate::Kind::type_default:
        select_type(candidate.type);
        if (type_has_whole_devices(candidate.type)) {
            open_named(); // only the default device, not every driver of the type
        } else {
            // JUCE's own default (input and output with a common rate).
            error = manager_.initialise(options_.input_channels, options_.output_channels, nullptr, false);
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
    if (xml != nullptr) { // issue #52: the cue pair, beside JUCE's own attributes (none: absent)
        if (cue_pair() > 0) {
            xml->setAttribute("cuePair", cue_pair());
        } else {
            xml->removeAttribute("cuePair");
        }
    }
    return xml;
}

juce::String AudioDeviceAdapter::set_cue_pair(int pair)
{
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
    if (device != nullptr && pair > 0) {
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
    auto* device = manager_.getCurrentAudioDevice();
    if (device == nullptr) {
        s.type_name = manager_.getCurrentAudioDeviceType();
        return s;
    }
    const auto setup = manager_.getAudioDeviceSetup();
    s.open = true;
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
    s.cue_live = engine_.cue_output() != engine::Engine::cue_output_none;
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
    map_cue(device); // issue #52: the active outputs may have changed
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
    if (num_samples <= 0) {
        return;
    }
    const auto frames = static_cast<std::uint32_t>(num_samples);
    const auto ins = static_cast<std::uint32_t>(std::max(num_inputs, 0));
    const auto outs = static_cast<std::uint32_t>(std::max(num_outputs, 0));

    const std::int64_t start = juce::Time::getHighResolutionTicks();
    const std::int64_t sample_time = engine_.sample_time();
    render_chunked(inputs, ins, outputs, outs, frames);
    const std::int64_t end = juce::Time::getHighResolutionTicks();

    if (sample_rate_ > 0.0) {
        const double budget = static_cast<double>(frames) / sample_rate_;
        const double used = static_cast<double>(end - start) * seconds_per_tick_;
        engine_.post_cpu_load(static_cast<float>(used / budget), sample_time);
    }
    callbacks_.fetch_add(1, std::memory_order_relaxed);
}

void AudioDeviceAdapter::render_chunked(const float* const* inputs, std::uint32_t num_inputs, float* const* outputs,
                                        std::uint32_t num_outputs, std::uint32_t frames) noexcept
{
    if (max_block_ == 0 || frames <= max_block_) {
        engine_.render(inputs, num_inputs, outputs, num_outputs, frames);
        return;
    }
    // A callback longer than the prepared block (JUCE normally prevents
    // this): render it in pieces through offset channel pointers.
    constexpr std::uint32_t max_channels = 64;
    std::array<const float*, max_channels> in{};
    std::array<float*, max_channels> out{};
    const std::uint32_t n_in = std::min(num_inputs, max_channels);
    const std::uint32_t n_out = std::min(num_outputs, max_channels);
    for (std::uint32_t c = max_channels; c < num_outputs; ++c) {
        if (outputs[c] != nullptr) {
            std::fill_n(outputs[c], frames, 0.0f);
        }
    }
    for (std::uint32_t done = 0; done < frames;) {
        const std::uint32_t n = std::min(max_block_, frames - done);
        for (std::uint32_t c = 0; c < n_in; ++c) {
            in[c] = inputs[c] != nullptr ? inputs[c] + done : nullptr;
        }
        for (std::uint32_t c = 0; c < n_out; ++c) {
            out[c] = outputs[c] != nullptr ? outputs[c] + done : nullptr;
        }
        engine_.render(in.data(), n_in, out.data(), n_out, n);
        done += n;
    }
}

} // namespace pun::platform
