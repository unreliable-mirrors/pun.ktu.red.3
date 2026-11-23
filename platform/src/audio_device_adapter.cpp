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

AudioDeviceAdapter::AudioDeviceAdapter(engine::Engine& engine) : AudioDeviceAdapter(engine, Options{}) {}

AudioDeviceAdapter::AudioDeviceAdapter(engine::Engine& engine, Options options)
    : engine_(engine), options_(std::move(options)), manager_(options_.device_types)
{
    manager_.addChangeListener(this);
    manager_.addAudioCallback(this);
}

AudioDeviceAdapter::~AudioDeviceAdapter()
{
    manager_.removeChangeListener(this);
    manager_.removeAudioCallback(this);
    manager_.closeAudioDevice();
}

juce::String AudioDeviceAdapter::open(const juce::XmlElement* saved_state)
{
    problem_.clear();
    juce::String error;

    if (saved_state != nullptr) {
        error = manager_.initialise(options_.input_channels, options_.output_channels, saved_state, true);
        if (manager_.getCurrentAudioDevice() != nullptr) {
            last_identity_ = current_identity();
            return {};
        }
    }

    // No saved setup (or it failed): the manager starts on the first type
    // with devices, which is the most preferred one (the factory's order).
    error = manager_.initialise(options_.input_channels, options_.output_channels, nullptr, false);
    if (manager_.getCurrentAudioDevice() == nullptr) {
        for (auto* type : manager_.getAvailableDeviceTypes()) {
            if (try_open_type(*type)) {
                break;
            }
        }
    }
    last_identity_ = current_identity();
    if (manager_.getCurrentAudioDevice() != nullptr) {
        return {};
    }
    return error.isNotEmpty() ? error : juce::String("No audio device could be opened");
}

bool AudioDeviceAdapter::try_open_type(juce::AudioIODeviceType& type)
{
    const juce::StringArray outputs = type.getDeviceNames(false);
    const juce::StringArray inputs = type.getDeviceNames(true);
    if (outputs.isEmpty()) {
        return false;
    }
    if (manager_.getCurrentAudioDeviceType() != type.getTypeName()) {
        manager_.setCurrentAudioDeviceType(type.getTypeName(), false); // opens its default device
        if (manager_.getCurrentAudioDevice() != nullptr) {
            return true;
        }
    }
    // Drivers whose devices are whole interfaces (ASIO): try each one, since
    // an installed driver need not have its hardware connected. WASAPI
    // endpoints are not tried one by one; the next mode is tried instead.
    if (type.hasSeparateInputsAndOutputs()) {
        return false;
    }
    for (const juce::String& name : outputs) {
        juce::AudioDeviceManager::AudioDeviceSetup setup = manager_.getAudioDeviceSetup();
        setup.outputDeviceName = name;
        setup.inputDeviceName = inputs.contains(name) ? name : juce::String();
        setup.useDefaultInputChannels = true;
        setup.useDefaultOutputChannels = true;
        (void)manager_.setAudioDeviceSetup(setup, false);
        if (manager_.getCurrentAudioDevice() != nullptr) {
            return true;
        }
    }
    return false;
}

void AudioDeviceAdapter::close()
{
    manager_.closeAudioDevice();
    last_identity_ = {};
}

DeviceStatus AudioDeviceAdapter::status() const
{
    DeviceStatus s;
    s.problem = problem_;
    s.stalled = stalled_;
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
