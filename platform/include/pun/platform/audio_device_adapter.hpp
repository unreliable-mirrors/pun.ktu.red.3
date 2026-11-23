#pragma once

// The audio device adapter (ADR 0003, 0009; issue #5): runs an Engine from a
// JUCE AudioDeviceManager.
//
// - Driver types in preference order: ASIO (when built with the ASIO SDK),
//   WASAPI exclusive, WASAPI shared. Without saved settings the adapter
//   opens the first of these that has a device that opens.
// - Inputs open with the outputs (2 + 2 by default; the player picks mono
//   channels or stereo pairs per device). The device callback hands both to
//   Engine::render; the engine posts an input level per channel and block.
//   No monitoring, no recording yet (Phase 2).
// - Engine::prepare(rate, buffer size) runs in audioDeviceAboutToStart,
//   which JUCE calls before the stream starts (and again after every rate,
//   buffer or device change), under the same lock as the audio callback:
//   never concurrently with render.
// - The callback marks itself as the engine's audio thread, renders in
//   blocks of at most the prepared size, times itself and posts the load
//   (render time / block duration) as a cpu_load event.
// - Device loss: JUCE closes a device that disappears from its driver's
//   list (and tries the saved or default device); the adapter reports it in
//   DeviceStatus::problem. A device that stops calling back while open
//   (some ASIO drivers on unplug) shows as DeviceStatus::stalled.
//
// Threads: everything here is message-thread only, except callbacks(),
// prepares() and the JUCE callback overrides. Events are drained from the
// engine by the caller, on the message thread.

#include <pun/engine/engine.hpp>

#include <juce_audio_devices/juce_audio_devices.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>

namespace pun::platform {

// JUCE's names for the driver types the adapter offers.
inline constexpr const char* asio_type_name = "ASIO";
inline constexpr const char* wasapi_exclusive_type_name = "Windows Audio (Exclusive Mode)";
inline constexpr const char* wasapi_shared_type_name = "Windows Audio";

// True when this build has ASIO (configured with the ASIO SDK, see README).
[[nodiscard]] bool asio_enabled() noexcept;

// Fills `types` with the driver types to offer, in preference order.
using DeviceTypeFactory = std::function<void(juce::OwnedArray<juce::AudioIODeviceType>& types)>;

// ASIO (if enabled), WASAPI exclusive, WASAPI shared.
void create_default_device_types(juce::OwnedArray<juce::AudioIODeviceType>& types);

struct DeviceStatus {
    bool open = false;
    juce::String type_name;
    juce::String output_device;
    juce::String input_device;
    double sample_rate = 0.0;
    int buffer_size = 0;     // frames per callback
    int input_latency = 0;   // samples, as reported by the driver
    int output_latency = 0;  // samples, as reported by the driver
    int input_channels = 0;  // active
    int output_channels = 0; // active
    int xruns = -1;          // -1: the driver doesn't report them
    bool stalled = false;    // open, but no callbacks for a while
    juce::String problem;    // the last device loss or driver error; empty if none

    [[nodiscard]] double to_ms(int samples) const noexcept
    {
        return sample_rate > 0.0 ? 1000.0 * samples / sample_rate : 0.0;
    }
};

class AudioDeviceAdapter final : private juce::AudioIODeviceCallback, private juce::ChangeListener {
public:
    struct Options {
        int input_channels = 2;  // opened by default; the player can change them
        int output_channels = 2;
        DeviceTypeFactory device_types = create_default_device_types;
        double stall_timeout_ms = 1500.0;
    };

    // The engine must outlive the adapter.
    explicit AudioDeviceAdapter(engine::Engine& engine);
    AudioDeviceAdapter(engine::Engine& engine, Options options);
    ~AudioDeviceAdapter() override;

    AudioDeviceAdapter(const AudioDeviceAdapter&) = delete;
    AudioDeviceAdapter& operator=(const AudioDeviceAdapter&) = delete;

    // Opens the saved setup (from state()) if given; if that fails or there
    // is none, the first driver type in preference order whose default
    // device opens (for drivers without separate input and output devices,
    // such as ASIO, each device in turn). Returns an error message, or an
    // empty string when a device is open. An automatic choice is not saved
    // as the player's setting; whatever the player picks afterwards is.
    juce::String open(const juce::XmlElement* saved_state = nullptr);
    void close();

    // For the device selector and tests.
    [[nodiscard]] juce::AudioDeviceManager& manager() noexcept { return manager_; }

    // The player's chosen setup to save, or nullptr if they have not chosen one.
    [[nodiscard]] std::unique_ptr<juce::XmlElement> state() const { return manager_.createStateXml(); }

    [[nodiscard]] DeviceStatus status() const;

    // Call periodically (the UI timer). Picks up driver errors and detects
    // a stalled stream. `now_ms`: any monotonic clock in milliseconds.
    void poll(double now_ms);

    // Called (message thread) when the device opens, closes, changes or is
    // lost, and when poll() sees a new problem.
    std::function<void()> on_change;

    // Any thread.
    [[nodiscard]] std::uint64_t callbacks() const noexcept { return callbacks_.load(std::memory_order_relaxed); }
    [[nodiscard]] std::uint64_t prepares() const noexcept { return prepares_.load(std::memory_order_relaxed); }

private:
    class Manager final : public juce::AudioDeviceManager {
    public:
        explicit Manager(DeviceTypeFactory factory) : factory_(std::move(factory)) {}
        void createAudioDeviceTypes(juce::OwnedArray<juce::AudioIODeviceType>& types) override { factory_(types); }

    private:
        DeviceTypeFactory factory_;
    };

    struct Identity {
        juce::String type, output, input;
        [[nodiscard]] bool empty() const { return type.isEmpty(); }
        bool operator==(const Identity&) const = default;
    };

    // juce::AudioIODeviceCallback
    void audioDeviceIOCallbackWithContext(const float* const* inputs, int num_inputs, float* const* outputs,
                                          int num_outputs, int num_samples,
                                          const juce::AudioIODeviceCallbackContext& context) override;
    void audioDeviceAboutToStart(juce::AudioIODevice* device) override;
    void audioDeviceStopped() override;
    void audioDeviceError(const juce::String& message) override;

    // juce::ChangeListener (the device manager's change messages)
    void changeListenerCallback(juce::ChangeBroadcaster* source) override;

    void render_chunked(const float* const* inputs, std::uint32_t num_inputs, float* const* outputs,
                        std::uint32_t num_outputs, std::uint32_t frames) noexcept;
    [[nodiscard]] Identity current_identity() const;
    [[nodiscard]] bool still_present(const Identity& id);
    [[nodiscard]] bool try_open_type(juce::AudioIODeviceType& type);
    void notify();

    engine::Engine& engine_;
    Options options_;
    Manager manager_;

    // Set in audioDeviceAboutToStart, read in the callback (JUCE serialises
    // the two with its callback lock).
    std::uint32_t max_block_ = 0;
    double sample_rate_ = 0.0;
    double seconds_per_tick_ = 0.0;

    std::atomic<std::uint64_t> callbacks_{0};
    std::atomic<std::uint64_t> prepares_{0};

    // Driver errors arrive on the device thread; poll() reports them.
    juce::CriticalSection error_lock_;
    juce::String pending_error_;
    std::atomic<bool> error_pending_{false};

    // Message thread.
    Identity last_identity_;
    juce::String problem_;
    std::uint64_t last_seen_callbacks_ = 0;
    double last_progress_ms_ = -1.0;
    bool stalled_ = false;
};

} // namespace pun::platform
