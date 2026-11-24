// pun.ktu.red.3 desktop app. For now (issues #5, #6) a device setup and
// diagnostics window around the engine, the audio device adapter and the
// input sources (computer keyboard, MIDI) that play the test sample across
// the keyboard; the product UI comes later. The window shows first; the
// audio device opens after it, one driver per message-loop turn (issue #8),
// and the log records the startup timings (window shown / painted, each
// open attempt, device opened) in ms after process start.
//
// Command line (for diagnostics and automated smoke runs):
//   --settings=<file>    device settings file (default %APPDATA%/pun.ktu.red.3/audio-device.xml);
//                        the log goes next to it (pun.ktu.red.3.log)
//   --driver=<type>      offer only this driver type, e.g. "Windows Audio", and ignore saved settings
//   --mapping=<file>     input mapping (default input-mapping.json next to the settings; the
//                        built-in default mapping when that file does not exist)
//   --write-default-mapping=<file>  write the built-in mapping as JSON (a starting point to edit)
//   --play-test-note     press key H (A4 in the default mapping) through the keyboard source
//                        from 0.5 s to 1.5 s after start
//   --quit-after=<s>     quit after s seconds, logging a summary
//   --take-library=<dir> where kept takes are written and RECENT SOUNDS lists them
//                        (default %APPDATA%/pun.ktu.red.3/recent-sounds)
//   --clip-library=<dir> where KEEP writes clips and RECENT CLIPS lists them
//                        (default %APPDATA%/pun.ktu.red.3/recent-clips)

#include "DeviceSetupComponent.h"

#include <pun/engine/engine.hpp>
#include <pun/platform/audio_device_adapter.hpp>
#include <pun/platform/clip_library.hpp>
#include <pun/platform/computer_keyboard_source.hpp>
#include <pun/platform/input_manager.hpp>
#include <pun/platform/mapping_file.hpp>
#include <pun/platform/midi_input_source.hpp>
#include <pun/platform/platform.hpp>
#include <pun/platform/settings_file.hpp>
#include <pun/platform/recent_sounds.hpp>
#include <pun/platform/take_library.hpp>
#include <pun/platform/test_tone.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <memory>

namespace pun::app {
namespace {

void log(const juce::String& line)
{
    juce::Logger::writeToLog(juce::Time::getCurrentTime().toString(false, true, true, true) + "  " + line);
}

// Milliseconds since this process was created (for the startup timings).
double ms_since_process_start()
{
    FILETIME created{}, exited{}, kernel{}, user{}, now{};
    if (GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user) == 0) {
        return -1.0;
    }
    GetSystemTimePreciseAsFileTime(&now);
    const auto ticks = [](const FILETIME& t) {
        return (static_cast<unsigned long long>(t.dwHighDateTime) << 32) | t.dwLowDateTime;
    };
    return static_cast<double>(ticks(now) - ticks(created)) / 10000.0; // 100 ns units
}

juce::String since_start()
{
    return juce::String(ms_since_process_start(), 0) + " ms after process start";
}

juce::String describe(const platform::DeviceStatus& s)
{
    if (!s.open && s.opening) {
        return "opening a device" + (s.trying.isNotEmpty() ? " (trying " + s.trying + ")" : juce::String());
    }
    if (!s.open) {
        return "no device open (" + s.type_name + ")" + (s.problem.isNotEmpty() ? ": " + s.problem : juce::String());
    }
    juce::String text;
    text << "device open: type=\"" << s.type_name << "\" output=\"" << s.output_device << "\" input=\""
         << s.input_device << "\" rate=" << juce::String(s.sample_rate, 0) << " buffer=" << s.buffer_size << " ("
         << juce::String(s.to_ms(s.buffer_size), 2) << " ms) input_latency=" << s.input_latency << " ("
         << juce::String(s.to_ms(s.input_latency), 2) << " ms) output_latency=" << s.output_latency << " ("
         << juce::String(s.to_ms(s.output_latency), 2) << " ms) channels=" << s.input_channels << " in/"
         << s.output_channels << " out";
    if (s.problem.isNotEmpty()) {
        text << " problem=\"" << s.problem << "\"";
    }
    return text;
}

class MainWindow final : public juce::DocumentWindow {
public:
    MainWindow(const juce::String& name, engine::Engine& engine, platform::AudioDeviceAdapter& adapter,
               platform::InputManager& inputs, platform::TakeLibrary* library,
               platform::RecentSounds* recent, platform::ClipLibrary* clips, std::function<void()> on_first_paint)
        : juce::DocumentWindow(name,
                               juce::Desktop::getInstance().getDefaultLookAndFeel().findColour(
                                   juce::ResizableWindow::backgroundColourId),
                               juce::DocumentWindow::allButtons)
    {
        setUsingNativeTitleBar(true);
        content_ = new DeviceSetupComponent(engine, adapter, inputs, library, recent, clips);
        content_->on_first_paint = std::move(on_first_paint);
        setContentOwned(content_, false);
        setResizable(true, true);
        centreWithSize(1180, 1290);
        setVisible(true);
        content_->grabKeyboardFocus();
    }

    void closeButtonPressed() override { juce::JUCEApplication::getInstance()->systemRequestedQuit(); }

    [[nodiscard]] DeviceSetupComponent& content() noexcept { return *content_; }

private:
    DeviceSetupComponent* content_ = nullptr; // owned by the window

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MainWindow)
};

class Application final : public juce::JUCEApplication {
public:
    const juce::String getApplicationName() override { return JUCE_APPLICATION_NAME_STRING; }
    const juce::String getApplicationVersion() override { return JUCE_APPLICATION_VERSION_STRING; }
    bool moreThanOneInstanceAllowed() override { return true; }

    void initialise(const juce::String& command_line) override
    {
        const juce::ArgumentList args(getApplicationName(), command_line);

        // Long options take their value as --name=value (juce::ArgumentList).
        const juce::String settings_arg = args.getValueForOption("--settings");
        settings_ = std::make_unique<platform::SettingsFile>(
            settings_arg.isNotEmpty() ? juce::File::getCurrentWorkingDirectory().getChildFile(settings_arg)
                                      : platform::SettingsFile::default_location());
        (void)settings_->file().getParentDirectory().createDirectory();
        logger_ = std::make_unique<juce::FileLogger>(
            settings_->file().getSiblingFile(getApplicationName() + ".log"),
            getApplicationName() + " " + getApplicationVersion() + " (" + platform::describe() + ")", 256 * 1024);
        juce::Logger::setCurrentLogger(logger_.get());
        log("initialise at " + since_start());

        // The test sound: built here, off the audio thread, and published
        // before the device starts. Nothing plays until a snapshot with a
        // sample is published.
        engine_ = std::make_unique<engine::Engine>();
        engine_->publish(platform::make_test_tone_snapshot());

        // Kept takes are written to the library folder (issue #15), on the
        // library's own thread.
        const juce::String library_arg = args.getValueForOption("--take-library");
        platform::TakeLibrarySettings library_settings;
        library_settings.folder =
            library_arg.isNotEmpty()
                ? std::filesystem::path(
                      juce::File::getCurrentWorkingDirectory().getChildFile(library_arg).getFullPathName().toWideCharPointer())
                : platform::TakeLibrary::default_location();
        library_ = std::make_unique<platform::TakeLibrary>(std::move(library_settings));
        engine_->set_take_sink(library_.get());
        log("kept takes go to " + juce::String(library_->folder().wstring().c_str()));

        // RECENT SOUNDS (issue #20): the index over the library, opened on its
        // own thread; the library tells it about every write.
        platform::RecentSoundsSettings recent_settings;
        recent_settings.folder = library_->folder();
        recent_ = std::make_unique<platform::RecentSounds>(std::move(recent_settings));
        library_->set_listener([recent = recent_.get()](const platform::TakeWrite& w) { recent->take_written(w); });

        // KEEP and RECENT CLIPS (issue #38): the clip library, on its own thread.
        const juce::String clips_arg = args.getValueForOption("--clip-library");
        platform::ClipLibrarySettings clip_settings;
        clip_settings.folder =
            clips_arg.isNotEmpty()
                ? std::filesystem::path(
                      juce::File::getCurrentWorkingDirectory().getChildFile(clips_arg).getFullPathName().toWideCharPointer())
                : platform::ClipLibrary::default_location();
        clips_ = std::make_unique<platform::ClipLibrary>(std::move(clip_settings));
        log("kept clips go to " + juce::String(clips_->folder().wstring().c_str()));

        platform::AudioDeviceAdapter::Options options;
        const juce::String only_driver = args.getValueForOption("--driver");
        if (only_driver.isNotEmpty()) {
            options.device_types = [only_driver](juce::OwnedArray<juce::AudioIODeviceType>& types) {
                platform::create_default_device_types(types);
                for (int i = types.size(); --i >= 0;) {
                    if (types[i]->getTypeName() != only_driver) {
                        types.remove(i);
                    }
                }
            };
        }
        adapter_ = std::make_unique<platform::AudioDeviceAdapter>(*engine_, options);
        adapter_->on_change = [this] { device_changed(); };

        // The device opens after the window is shown (issue #8, ADR 0023):
        // one attempt per message-loop turn, each timed and logged.
        const std::unique_ptr<juce::XmlElement> saved = only_driver.isEmpty() ? settings_->load() : nullptr;
        adapter_->on_attempt = [this](const platform::OpenAttempt& a) {
            log(juce::String("open attempt: ") + (a.saved ? "saved " : "") + "\"" + a.type + "\" \""
                + (a.output.isNotEmpty() ? a.output : a.input) + "\": " + (a.opened ? "opened" : "failed") + " in "
                + juce::String(a.ms, 1) + " ms"
                + (a.opened ? juce::String() : " (" + a.error.replace("\n", " ") + ")"));
        };
        adapter_->on_open_finished = [this](const juce::String& error) { device_opened(error); };

        // Inputs (issue #6): the input manager is the engine's only command
        // producer, on this (the message) thread.
        const juce::String write_mapping = args.getValueForOption("--write-default-mapping");
        if (write_mapping.isNotEmpty()) {
            const auto file = juce::File::getCurrentWorkingDirectory().getChildFile(write_mapping);
            log((platform::save_mapping_file(engine::default_mapping(), file) ? "wrote the default mapping to "
                                                                              : "could not write the default mapping to ")
                + file.getFullPathName());
        }
        const juce::String mapping_arg = args.getValueForOption("--mapping");
        const juce::File mapping_file = mapping_arg.isNotEmpty()
                                            ? juce::File::getCurrentWorkingDirectory().getChildFile(mapping_arg)
                                            : settings_->file().getSiblingFile("input-mapping.json");
        inputs_ = std::make_unique<platform::InputManager>(
            [engine = engine_.get()](const engine::Command& c) { return engine->push_command(c); },
            load_mapping(mapping_file));

        main_window_ = std::make_unique<MainWindow>(getApplicationName(), *engine_, *adapter_, *inputs_, library_.get(),
                                                    recent_.get(), clips_.get(),
                                                    [] { log("window painted at " + since_start()); });
        log("window shown at " + since_start());

        inputs_->register_factory("keyboard", [this] {
            return std::make_unique<platform::ComputerKeyboardSource>(main_window_.get());
        });
        inputs_->register_factory("midi", [this] {
            return std::make_unique<platform::MidiInputSource>(
                std::make_unique<platform::DeviceManagerMidi>(adapter_->manager()));
        });
        keyboard_ = inputs_->add_source("keyboard");
        (void)inputs_->add_source("midi");
        log(saved != nullptr
                ? "opening saved device settings from " + settings_->file().getFullPathName()
                : juce::String("no saved device settings: trying ASIO, WASAPI exclusive, WASAPI shared"));
        for (auto* type : adapter_->manager().getAvailableDeviceTypes()) {
            log("driver type \"" + type->getTypeName() + "\": " + type->getDeviceNames(false).joinIntoString(", "));
        }
        adapter_->open_async(saved.get());

        if (args.containsOption("--play-test-note")) {
            juce::Timer::callAfterDelay(500, [this] { press_test_key(true); });
            juce::Timer::callAfterDelay(1500, [this] { press_test_key(false); });
        }
        const double quit_after = args.getValueForOption("--quit-after").getDoubleValue();
        if (quit_after > 0.0) {
            juce::Timer::callAfterDelay(juce::roundToInt(quit_after * 1000.0), [this] {
                log_summary();
                systemRequestedQuit();
            });
        }
    }

    void shutdown() override
    {
        save_settings();
        inputs_.reset();      // stops the sources (key listener, MIDI callback) and releases held notes
        keyboard_ = nullptr;
        main_window_.reset(); // stops draining events
        adapter_.reset();     // closes the device: no more callbacks
        engine_.reset();
        if (library_ != nullptr) {
            if (const auto w = library_->last_write()) {
                log("last take write: " + juce::String(w->describe()));
            }
            library_.reset(); // writes what is still queued
        }
        if (recent_ != nullptr) {
            const auto open = recent_->last_open();
            log("recent sounds: " + juce::String(static_cast<int>(recent_->size())) + " entries; opened in "
                + juce::String(open.milliseconds, 1) + " ms" + (open.rebuilt ? " (rebuilt: " + juce::String(open.why) + ")" : juce::String()));
            recent_.reset(); // after the library, whose last writes it hears
        }
        if (clips_ != nullptr) {
            const auto open = clips_->last_open();
            log("recent clips: " + juce::String(static_cast<int>(clips_->size())) + " entries; opened in "
                + juce::String(open.milliseconds, 1) + " ms" + (open.rebuilt ? " (rebuilt: " + juce::String(open.why) + ")" : juce::String()));
            clips_.reset(); // writes what is still queued
        }
        juce::Logger::setCurrentLogger(nullptr);
        logger_.reset();
    }

    void systemRequestedQuit() override { quit(); }

private:
    static engine::Mapping load_mapping(const juce::File& file)
    {
        if (!file.existsAsFile()) {
            log("input mapping: built-in default (" + file.getFullPathName() + " does not exist)");
            return engine::default_mapping();
        }
        auto result = platform::load_mapping_file(file);
        for (const auto& problem : result.problems) {
            log("input mapping " + file.getFullPathName() + ": " + problem);
        }
        if (!result.mapping) {
            log("input mapping: built-in default (could not read " + file.getFullPathName() + ")");
            return engine::default_mapping();
        }
        log("input mapping: " + file.getFullPathName() + " (" + juce::String(result.mapping->bindings.size())
            + " bindings)");
        return std::move(*result.mapping);
    }

    // A synthetic press of key H through the keyboard source's own path
    // (mapping included), for smoke runs.
    void press_test_key(bool down)
    {
        if (inputs_ == nullptr || keyboard_ == nullptr) {
            return;
        }
        const double now = platform::input_clock_seconds();
        inputs_->post(*keyboard_, down ? engine::ControlEvent::press("key:H", 1.0f, now)
                                       : engine::ControlEvent::release("key:H", now));
    }

    // The automatic choice (or the saved device) is open, or nothing opened.
    void device_opened(const juce::String& error)
    {
        if (error.isNotEmpty()) {
            log("open failed: " + error);
        }
        log((adapter_->status().open ? "device opened at " : "opening ended at ") + since_start());
        juce::StringArray midi_inputs;
        for (const auto& info : juce::MidiInput::getAvailableDevices()) {
            midi_inputs.add(info.name
                            + (adapter_->manager().isMidiInputDeviceEnabled(info.identifier) ? " (on)" : " (off)"));
        }
        log("MIDI inputs: " + (midi_inputs.isEmpty() ? juce::String("none") : midi_inputs.joinIntoString(", ")));
    }

    void device_changed()
    {
        const juce::String now = describe(adapter_->status());
        if (now != last_logged_status_) {
            log(now);
            last_logged_status_ = now;
        }
        if (main_window_ != nullptr) {
            main_window_->content().refresh_status();
            // While opening, the next attempt may block the message thread for
            // seconds (an absent ASIO driver): show what it is trying first.
            if (auto* peer = main_window_->getPeer(); peer != nullptr && adapter_->opening()) {
                peer->performAnyPendingRepaintsNow();
            }
        }
        save_settings();
    }

    // Only what the player chose is saved; an automatic choice is not.
    void save_settings()
    {
        if (adapter_ == nullptr || settings_ == nullptr) {
            return;
        }
        if (auto state = adapter_->state()) {
            if (!settings_->save(*state)) {
                log("could not save device settings to " + settings_->file().getFullPathName());
            }
        }
    }

    void log_summary()
    {
        const auto& r = main_window_->content().readout();
        juce::String levels;
        for (std::size_t c = 0; c < 4; ++c) {
            levels << (c > 0 ? ", " : "") << juce::String(r.input_max[c], 4);
        }
        log("summary: callbacks=" + juce::String(static_cast<juce::int64>(adapter_->callbacks()))
            + " prepares=" + juce::String(static_cast<juce::int64>(adapter_->prepares()))
            + " cpu_events=" + juce::String(static_cast<juce::int64>(r.cpu_events))
            + " cpu_last=" + juce::String(100.0 * r.cpu_last, 2) + "% cpu_peak=" + juce::String(100.0 * r.cpu_peak_ever, 2)
            + "% input_events=" + juce::String(static_cast<juce::int64>(r.input_events))
            + " input_peak_max[0..3]=" + levels + " voices_max=" + juce::String(static_cast<int>(r.voices_max))
            + " dropped_events=" + juce::String(static_cast<juce::int64>(engine_->dropped_events())));
        const auto in = inputs_->stats();
        juce::String input_line;
        input_line << "inputs: events=" << static_cast<juce::int64>(in.events)
                   << " commands=" << static_cast<juce::int64>(in.commands)
                   << " dropped_commands=" << static_cast<juce::int64>(in.dropped_commands)
                   << " dropped_events=" << static_cast<juce::int64>(in.dropped_events)
                   << " held=" << static_cast<int>(inputs_->mapper().held_count());
        for (auto* source : inputs_->sources()) {
            const auto l = inputs_->latency(*source);
            input_line << " | " << source->name() << ": n=" << static_cast<juce::int64>(l.count)
                       << " event->command mean=" << juce::String(l.mean_ms(), 4)
                       << " ms max=" << juce::String(l.max_ms, 4) << " ms";
        }
        for (const auto& d : inputs_->devices()) {
            input_line << " | device: " << d.source << " \"" << d.name << "\"";
        }
        log(input_line);
        log(describe(adapter_->status()));
    }

    std::unique_ptr<platform::SettingsFile> settings_;
    std::unique_ptr<juce::FileLogger> logger_;
    std::unique_ptr<platform::ClipLibrary> clips_;   // KEEP and RECENT CLIPS (issue #38)
    std::unique_ptr<platform::RecentSounds> recent_; // outlives the library (its listener)
    std::unique_ptr<platform::TakeLibrary> library_; // outlives the engine (its take sink)
    std::unique_ptr<engine::Engine> engine_;
    std::unique_ptr<platform::AudioDeviceAdapter> adapter_;
    std::unique_ptr<MainWindow> main_window_;
    std::unique_ptr<platform::InputManager> inputs_; // destroyed first (see shutdown)
    platform::InputSource* keyboard_ = nullptr;      // owned by inputs_
    juce::String last_logged_status_;
};

} // namespace
} // namespace pun::app

START_JUCE_APPLICATION(pun::app::Application)
