// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The audio device adapter (ADR 0003, 0009; issue #5): runs an Engine from a
// JUCE AudioDeviceManager.
//
// - Driver types in preference order: ASIO (when built with the ASIO SDK),
//   WASAPI exclusive, WASAPI shared. Without saved settings the adapter
//   opens the first of these that has a device that opens.
// - Opening (issue #8, ADR 0023): on the message thread (JUCE's ASIO
//   driver objects and AudioDeviceManager are not safe to use from another
//   thread), one driver attempt per message-loop turn, so the window shows
//   and repaints between attempts. The saved device is tried first; a
//   device that failed to open is not tried again automatically in this
//   session (by the adapter or by JUCE's own fallback on device loss); the
//   player can still pick it.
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
// - CUE (issue #52, ADR 0053, 0066): the player picks a cue pair among the
//   device's outputs past the first pair (set_cue_pair); the adapter opens
//   its two channels and tells the engine where they are among the active
//   outputs the callback gets (Engine::set_cue_output). MAIN is the first
//   two active outputs. A device with fewer than 4 outputs can't cue
//   (DeviceStatus::cue_available). The pair is saved with the device
//   settings (attribute "cuePair" of state()) and restored by open().
// - CUE on a second device (issue #103, ADR 0128): instead of a pair, the
//   player can pick another output device (cue_choices / choose_cue). It is
//   opened output-only (its first two outputs) with the smallest buffer it
//   accepts, at the main rate if it has it (else the nearest; the cue is
//   converted linearly). The main callback hands the engine two extra
//   output channels (scratch buffers after the device's own) and writes
//   them into a CueRing; the cue device's callback plays it through a
//   CueReader (cue_ring.hpp: no clock sync, drops and underruns). While the
//   cue device is not open (not chosen, failed, lost, the main device
//   closed) the engine gets no cue channels and cued tracks play on MAIN.
//   A main device restart (rate, buffer, device) reopens the cue device; a
//   lost one reopens when it comes back. Saved as "cueDeviceType" /
//   "cueDeviceName" in state(), restored by open() when the device is there.
//   Issue #288 (ADR 0330): its life goes to on_log (each open attempt and
//   result, failures, loss, reopening, closing, and every 5 s while live a
//   line of its counters when they changed). poll() watches it: a cue
//   device whose callback has not run within Options::cue_watchdog_ms of
//   opening, or stopped for that long, while the main device runs, is not
//   running: opened at its smallest listed buffer and never called back, it
//   is tried once more at its default buffer (and opened at that for the
//   rest of the session once it runs); else it is closed like a lost one
//   ("CUE device not running: <name>", cued tracks on MAIN) and retried on
//   the next main restart or pick.
// - Real-time priority (issue #267, ADR 0311, 0315): on Linux the first
//   callback after each start reads the audio thread's scheduling and, when
//   it is not real-time, asks for SCHED_FIFO once (rt_priority.hpp); poll()
//   picks the result up and status().rt_priority says what it means.
//   Nothing is read or asked on Windows and macOS; on Android (issue #279)
//   the thread is read, never asked for.
//
// Threads: everything here is message-thread only, except callbacks(),
// prepares() and the JUCE callback overrides. Events are drained from the
// engine by the caller, on the message thread.

#include <pun/engine/engine.hpp>
#include <pun/platform/cue_ring.hpp>
#include <pun/platform/rt_priority.hpp>

#include <juce_audio_devices/juce_audio_devices.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace pun::platform {

// JUCE's names for the driver types the adapter offers.
inline constexpr const char* asio_type_name = "ASIO";
inline constexpr const char* wasapi_exclusive_type_name = "Windows Audio (Exclusive Mode)";
inline constexpr const char* wasapi_shared_type_name = "Windows Audio";
inline constexpr const char* directsound_type_name = "DirectSound";
inline constexpr const char* alsa_type_name = "ALSA";
inline constexpr const char* jack_type_name = "JACK";
inline constexpr const char* coreaudio_type_name = "CoreAudio";
inline constexpr const char* oboe_type_name = "Android Oboe";

// True when this build has ASIO (configured with the ASIO SDK, see README).
[[nodiscard]] bool asio_enabled() noexcept;

// Fills `types` with the driver types to offer, in preference order.
using DeviceTypeFactory = std::function<void(juce::OwnedArray<juce::AudioIODeviceType>& types)>;

// Windows: ASIO (if enabled), WASAPI exclusive, WASAPI shared. Linux: ALSA,
// then JACK (if built with it). macOS: CoreAudio. Android: Oboe.
void create_default_device_types(juce::OwnedArray<juce::AudioIODeviceType>& types);

// Issue #103: driver types only for a cue device, looked up when the main
// list lacks them: DirectSound.
void create_cue_fallback_device_types(juce::OwnedArray<juce::AudioIODeviceType>& types);

// Issue #103 (ADR 0128): one entry of the CUE OUT picker.
struct CueChoice {
    enum class Kind { none, pair, device };
    Kind kind = Kind::none;
    int pair = 0;        // Kind::pair: 1 for outs 3/4, ...
    juce::String type;   // Kind::device: the driver type and device name
    juce::String device;
    juce::String label;  // "None", "Out 3/4", "Headphones 1/2"
    bool operator==(const CueChoice& o) const
    {
        return kind == o.kind && pair == o.pair && type == o.type && device == o.device;
    }
};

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
    bool opening = false;    // open_async() is still trying devices
    juce::String trying;     // while opening: the device being tried ("ASIO: Name"); may be empty
    // CUE (issue #52): the device's outputs (all, active or not), whether it
    // can cue (4 or more), the chosen pair (0: none, 1: outs 3/4, ...) and
    // whether the engine has it now (its outputs are active).
    int device_outputs = 0;
    bool cue_available = false;
    int cue_pair = 0;
    bool cue_live = false;   // the pair, or the cue device, takes the cue now
    // CUE on a second device (issue #103): how many other output devices
    // the picker offers, the chosen one (empty: none), whether it is open
    // and running, its rate and buffer, why it is not (lost, failed, not
    // found; cued tracks are then on MAIN), and its ring's drops (the main
    // device ran ahead) and underruns (the cue device ran ahead).
    int cue_devices = 0;
    juce::String cue_device_type;
    juce::String cue_device_name;
    bool cue_device_open = false;
    double cue_device_rate = 0.0;
    int cue_device_buffer = 0;
    juce::String cue_problem;
    std::uint64_t cue_drops = 0;
    std::uint64_t cue_underruns = 0;
    // Issue #288: the open cue device's callbacks and frames since it opened.
    std::uint64_t cue_callbacks = 0;
    std::uint64_t cue_frames = 0;
    // Issue #267: the audio thread's real-time priority (Linux; empty elsewhere
    // and until the first callback after a start was checked).
    RtNotice rt_priority;

    // ADR 0128: CUE is possible with a pair on this device or another device
    // (cue_available alone is the pair: 4 or more outputs).
    [[nodiscard]] bool can_cue() const noexcept { return cue_available || cue_devices > 0; }

    [[nodiscard]] double to_ms(int samples) const noexcept
    {
        return sample_rate > 0.0 ? 1000.0 * samples / sample_rate : 0.0;
    }
};

// One attempt to open a device while opening (for the log and tests).
struct OpenAttempt {
    juce::String type;
    juce::String output;
    juce::String input;
    bool saved = false; // the saved setup
    bool opened = false;
    double ms = 0.0;    // how long the attempt blocked the message thread
    juce::String error;
};

class AudioDeviceAdapter final : private juce::AudioIODeviceCallback,
                                 private juce::AudioIODeviceType::Listener,
                                 private juce::ChangeListener,
                                 private juce::Timer,
                                 private juce::AsyncUpdater {
public:
    struct Options {
        int input_channels = 2;  // opened by default; the player can change them
        int output_channels = 2;
        // Issue #274: false opens devices without their inputs (Android
        // before RECORD_AUDIO is granted); see set_inputs_allowed.
        bool inputs_allowed = true;
        DeviceTypeFactory device_types = create_default_device_types;
        // Issue #103: types for a cue device that device_types lacks.
        DeviceTypeFactory cue_device_types = create_cue_fallback_device_types;
        double stall_timeout_ms = 1500.0;
        // open_async(): the pause before each attempt, during which the
        // message loop runs (paints the window, shows what is being tried).
        int step_delay_ms = 50;
        // Issue #267: the audio thread's real-time priority, checked when the
        // probe's os is Linux.
        RtPriorityProbe rt_probe;
        // Issue #288: a cue device with no callback for this long (from its
        // opening, or since its last), while the main device runs, is not
        // running; its counters are logged at most this often.
        double cue_watchdog_ms = 500.0;
        double cue_status_interval_ms = 5000.0;
    };

    // The engine must outlive the adapter.
    explicit AudioDeviceAdapter(engine::Engine& engine);
    AudioDeviceAdapter(engine::Engine& engine, Options options);
    ~AudioDeviceAdapter() override;

    AudioDeviceAdapter(const AudioDeviceAdapter&) = delete;
    AudioDeviceAdapter& operator=(const AudioDeviceAdapter&) = delete;

    // Opens the saved setup (from state()) if given; if that fails or there
    // is none, the first driver type in preference order whose default
    // device opens (the saved setup's driver type first; for drivers without
    // separate input and output devices, such as ASIO, each device in turn).
    // Devices that already failed in this session are skipped. Returns an
    // error message, or an empty string when a device is open. An automatic
    // choice is not saved as the player's setting; whatever the player picks
    // afterwards is.
    juce::String open(const juce::XmlElement* saved_state = nullptr);

    // The same, without blocking: returns at once, then makes one attempt
    // per message-loop turn (each after Options::step_delay_ms) and calls
    // on_open_finished. A device the player picks meanwhile ends it.
    void open_async(const juce::XmlElement* saved_state = nullptr);
    [[nodiscard]] bool opening() const noexcept { return opening_; }

    void close();

    // Issue #274 (Android's RECORD_AUDIO): whether devices open their inputs.
    // Without, a saved setup opens without its inputs (and is still saved
    // with them) and the default device without any. A change reopens an
    // open device the way open_async() does.
    void set_inputs_allowed(bool allowed);
    [[nodiscard]] bool inputs_allowed() const noexcept { return inputs_allowed_; }

    // For the device selector and tests.
    [[nodiscard]] juce::AudioDeviceManager& manager() noexcept { return manager_; }

    // The player's chosen setup to save, or nullptr if they have not chosen
    // one. A saved setup that did not open stays the player's choice until
    // they pick something else.
    [[nodiscard]] std::unique_ptr<juce::XmlElement> state() const;

    // True if opening this device failed in this session (it is then not
    // tried again automatically). `device`: the output name, or the input
    // name for an input-only device.
    [[nodiscard]] bool failed_this_session(const juce::String& type, const juce::String& device) const;

    // Every attempt made by open() / open_async() in this session.
    [[nodiscard]] const std::vector<OpenAttempt>& attempts() const noexcept { return attempts_; }

    [[nodiscard]] DeviceStatus status() const;
    // Message thread, cheap (issue #79): the open device's xrun count, or -1
    // when no device is open or its driver does not report them.
    [[nodiscard]] int xrun_count() const;

    // Call periodically (the UI timer). Picks up driver errors and detects
    // a stalled stream. `now_ms`: any monotonic clock in milliseconds.
    void poll(double now_ms);

    // CUE (issue #52): the cue pair, 0 for none, p >= 1 for the device's
    // outputs 2p + 1 / 2p + 2 (1: outs 3/4). With a device open that has
    // them, their channels are opened (the setup becomes the player's
    // choice, so it is saved) and the engine writes CUE there. Returns an
    // error message (the device refused the channels), else empty; a pair
    // the device doesn't have is kept, but not live.
    // A pair closes a chosen cue device; pair 0 chooses no cue at all.
    juce::String set_cue_pair(int pair);
    [[nodiscard]] int cue_pair() const noexcept { return cue_pair_.load(std::memory_order_relaxed); }

    // CUE on a second device (issue #103, ADR 0128). The picker's entries:
    // None, the open device's pairs past the first (Out 3/4, ...), then the
    // other output devices: of the main device's driver type unless it is
    // ASIO, else WASAPI shared, else (WASAPI listing none) DirectSound; the
    // main output device itself is left out.
    [[nodiscard]] std::vector<CueChoice> cue_choices();
    // The chosen entry (a device that is not there now is still chosen).
    [[nodiscard]] CueChoice cue_choice() const;
    // Picks an entry (a pair: set_cue_pair; a device: set_cue_device).
    juce::String choose_cue(const CueChoice& choice);
    // Chooses another output device for CUE (an empty name: none) and opens
    // it if a main device is open. Returns why it did not open, else empty;
    // the choice is kept either way (status().cue_problem says why it is
    // not live) and saved with the device settings.
    juce::String set_cue_device(const juce::String& type, const juce::String& name);
    // The open cue device, or nullptr (for tests).
    [[nodiscard]] juce::AudioIODevice* cue_device() const noexcept { return cue_device_.get(); }

    // Called (message thread) when the device opens, closes, changes or is
    // lost, and when poll() sees a new problem.
    std::function<void()> on_change;

    // Called (message thread) after each attempt while opening, and when
    // opening ends (`error` empty when a device is open).
    std::function<void(const OpenAttempt&)> on_attempt;
    std::function<void(const juce::String& error)> on_open_finished;

    // Issue #288: a line for the log (message thread), each starting "cue
    // device: " (the cue device's life).
    std::function<void(const juce::String& line)> on_log;

    // What the adapter remembers across attempts in a session; shared with
    // the device-type wrappers (message thread only).
    struct Session;

    // Any thread.
    [[nodiscard]] std::uint64_t callbacks() const noexcept { return callbacks_.load(std::memory_order_relaxed); }
    [[nodiscard]] std::uint64_t prepares() const noexcept { return prepares_.load(std::memory_order_relaxed); }

private:
    // Wraps each driver type from the factory so that device creation and
    // list changes go through the session (see audio_device_adapter.cpp).
    class Manager final : public juce::AudioDeviceManager {
    public:
        Manager(DeviceTypeFactory factory, Session& session) : factory_(std::move(factory)), session_(session) {}
        void createAudioDeviceTypes(juce::OwnedArray<juce::AudioIODeviceType>& types) override;

    private:
        DeviceTypeFactory factory_;
        Session& session_;
    };

    struct Identity {
        juce::String type, output, input;
        [[nodiscard]] bool empty() const { return type.isEmpty(); }
        bool operator==(const Identity&) const = default;
    };

    // One step of the opening plan.
    struct Candidate {
        enum class Kind { saved, type_default, device } kind = Kind::device;
        juce::String type;
        juce::String device; // Kind::device only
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

    static constexpr std::uint32_t max_render_channels = 64;
    // Issue #267 (audio thread): reads the scheduling, asks for SCHED_FIFO
    // when it is not real-time, stores the result for poll().
    void check_rt_priority(std::uint32_t start) noexcept;
    void render_chunked(const float* const* inputs, std::uint32_t num_inputs, float* const* outputs,
                        std::uint32_t num_outputs, std::uint32_t frames, CueRing* cue) noexcept;

    // Issue #103: the cue device's callback (its own thread).
    class CueOutput final : public juce::AudioIODeviceCallback {
    public:
        explicit CueOutput(const engine::AudioThreadGuard& guard) : guard_(guard) {}
        void audioDeviceIOCallbackWithContext(const float* const* inputs, int num_inputs, float* const* outputs,
                                              int num_outputs, int num_samples,
                                              const juce::AudioIODeviceCallbackContext& context) override;
        void audioDeviceAboutToStart(juce::AudioIODevice*) override {}
        void audioDeviceStopped() override {}
        void audioDeviceError(const juce::String&) override { error.store(true, std::memory_order_release); }

        CueReader reader; // reset on the message thread while the device is stopped
        std::atomic<bool> error{false};
        // Issue #288: since it opened (reset while the device is stopped).
        std::atomic<std::uint64_t> callbacks{0};
        std::atomic<std::uint64_t> frames_out{0};

    private:
        const engine::AudioThreadGuard& guard_;
    };

    // juce::AudioIODeviceType::Listener (the cue device's driver type)
    void audioDeviceListChanged() override;

    [[nodiscard]] juce::AudioIODeviceType* find_type(const juce::String& name);
    [[nodiscard]] juce::AudioIODeviceType* cue_list_type();
    // Opens the chosen cue device for the open main device (closing the old
    // one); sets cue_problem_ and returns it when it does not open.
    // `default_buffer`: at its default buffer, not the smallest listed
    // (issue #288: the retry when the smallest did not run).
    juce::String open_cue_device(bool default_buffer = false);
    // `why`: for the log line (an open device only).
    void close_cue_device(const char* why = nullptr) noexcept;
    // Issue #288 (poll): the watchdog and the counters' log line; true when
    // the cue device was closed or reopened.
    bool watch_cue_device(double now_ms, bool main_running);
    [[nodiscard]] juce::String cue_counters() const;
    void cue_log(const juce::String& line);
    // Opens, reopens or closes the cue device as the main device now is.
    void update_cue_device();
    void lose_cue_device(const juce::String& why);
    void listen_cue_type(juce::AudioIODeviceType* type);
    [[nodiscard]] Identity current_identity() const;
    [[nodiscard]] bool still_present(const Identity& id);
    // Issue #52: where the cue pair is among `device`'s active outputs, to
    // the engine (none without a device, a pair, or its channels active).
    void map_cue(juce::AudioIODevice* device) noexcept;
    // juce::Timer (open_async's steps)
    void timerCallback() override;
    // The next step's timer starts from a message posted after the step
    // (juce::AsyncUpdater), so whatever the step posted runs first. JUCE's
    // timer alone does not promise that: after a callback longer than
    // 300 ms it posts its message again, and a timer started then can fire
    // in that message, ahead of what the callback posted.
    void handleAsyncUpdate() override;
    void schedule_step();
    void stop_steps();

    void plan(const juce::XmlElement* saved_state);
    // The next candidate not known to fail, with the device it will open;
    // false when the plan is used up or a device is already open.
    [[nodiscard]] bool next_candidate(Candidate& candidate, Identity& target);
    [[nodiscard]] Identity target_of(const Candidate& candidate);
    void select_type(const juce::String& type); // without opening a device
    [[nodiscard]] bool type_has_whole_devices(const juce::String& type);
    // Makes one attempt; true when a device is open afterwards.
    bool attempt(const Candidate& candidate, const Identity& target);
    void finish_opening();
    void notify();

    engine::Engine& engine_;
    Options options_;
    std::unique_ptr<Session> session_; // before manager_: its device types use it
    Manager manager_;

    // Opening (message thread).
    std::vector<Candidate> plan_;
    std::size_t next_ = 0;
    std::unique_ptr<juce::XmlElement> saved_;
    // After a saved setup failed to open: JUCE's settings XML as it was
    // then, and the saved setup that stays the player's choice while the
    // manager's XML is unchanged from it.
    std::unique_ptr<juce::XmlElement> xml_after_saved_failed_;
    // Issue #274: JUCE's settings XML after the saved setup opened without
    // its inputs (no permission); null when it opened as saved.
    std::unique_ptr<juce::XmlElement> xml_after_stripped_;
    bool inputs_allowed_ = true;
    [[nodiscard]] int input_channels() const noexcept { return inputs_allowed_ ? options_.input_channels : 0; }
    bool opening_ = false;
    bool pending_ = false; // the next timer tick makes the attempt announced in trying_
    Candidate pending_candidate_;
    Identity pending_target_;
    juce::String trying_;
    juce::String open_error_;
    std::vector<OpenAttempt> attempts_;

    // Set in audioDeviceAboutToStart, read in the callback (JUCE serialises
    // the two with its callback lock).
    std::uint32_t max_block_ = 0;
    double sample_rate_ = 0.0;
    double seconds_per_tick_ = 0.0;

    std::atomic<std::uint64_t> callbacks_{0};
    std::atomic<std::uint64_t> prepares_{0};

    // Issue #267: the real-time priority check. rt_check_on_ is fixed at
    // construction (Linux, Android); rt_ask_priority_ (Linux only) is set in audioDeviceAboutToStart
    // (serialised with the callback); rt_checked_start_ is the callback's;
    // rt_result_ (pack_rt_check) goes to poll().
    bool rt_check_on_ = false;
    int rt_ask_priority_ = 0;
    std::uint32_t rt_checked_start_ = 0;
    std::atomic<std::uint64_t> rt_result_{0};
    std::uint64_t rt_seen_ = 0; // message thread
    RtNotice rt_notice_;        // message thread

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

    // The cue pair (issue #52): set on the message thread, read in
    // audioDeviceAboutToStart too.
    std::atomic<int> cue_pair_{0};

    // CUE on a second device (issue #103). Message thread, except where said.
    juce::OwnedArray<juce::AudioIODeviceType> cue_extra_types_;
    bool cue_extra_created_ = false;
    juce::String cue_type_;   // the chosen device; empty: none
    juce::String cue_name_;
    juce::String cue_problem_;
    CueOutput cue_output_;
    std::unique_ptr<CueRing> cue_ring_owned_;
    std::unique_ptr<juce::AudioIODevice> cue_device_;
    juce::AudioIODeviceType* cue_listened_ = nullptr;
    std::uint64_t cue_opened_for_ = 0; // prepares() when the cue device was last opened or tried
    bool cue_tried_ = false;           // an open was tried for that start
    // Issue #288: the watchdog (the callbacks last seen, and since when),
    // whether the open device is at its smallest listed buffer (a retry at
    // its default is left) or on that retry, the devices ("type\nname")
    // that ran only at their default buffer this session, and the counters'
    // log line (last time, last text).
    double cue_watch_ms_ = -1.0;
    std::uint64_t cue_watch_seen_ = 0;
    bool cue_at_smallest_ = false;
    bool cue_on_retry_ = false;
    juce::StringArray cue_needs_default_;
    double cue_status_ms_ = -1.0;
    juce::String cue_status_last_;
    // The ring as the main callback sees it, and whether that callback is
    // using it (the message thread waits for false before freeing it).
    std::atomic<CueRing*> cue_ring_{nullptr};
    std::atomic<bool> cue_in_use_{false};
    // Main callback scratch for the engine's cue channels (sized in
    // audioDeviceAboutToStart).
    std::vector<float> cue_left_;
    std::vector<float> cue_right_;
};

} // namespace pun::platform
