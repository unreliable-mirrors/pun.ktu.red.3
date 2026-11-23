// pun.ktu.red.3 desktop app. For now (issue #5) a device setup and
// diagnostics window around the engine and the audio device adapter; the
// product UI comes later.
//
// Command line (for diagnostics and automated smoke runs):
//   --settings=<file>    device settings file (default %APPDATA%/pun.ktu.red.3/audio-device.xml);
//                        the log goes next to it (pun.ktu.red.3.log)
//   --driver=<type>      offer only this driver type, e.g. "Windows Audio", and ignore saved settings
//   --play-test-note     hold the test note from 0.5 s to 1.5 s after start
//   --quit-after=<s>     quit after s seconds, logging a summary

#include "DeviceSetupComponent.h"

#include <pun/engine/engine.hpp>
#include <pun/platform/audio_device_adapter.hpp>
#include <pun/platform/platform.hpp>
#include <pun/platform/settings_file.hpp>
#include <pun/platform/test_tone.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <memory>

namespace pun::app {
namespace {

void log(const juce::String& line)
{
    juce::Logger::writeToLog(juce::Time::getCurrentTime().toString(false, true, true, true) + "  " + line);
}

juce::String describe(const platform::DeviceStatus& s)
{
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
    MainWindow(const juce::String& name, engine::Engine& engine, platform::AudioDeviceAdapter& adapter)
        : juce::DocumentWindow(name,
                               juce::Desktop::getInstance().getDefaultLookAndFeel().findColour(
                                   juce::ResizableWindow::backgroundColourId),
                               juce::DocumentWindow::allButtons)
    {
        setUsingNativeTitleBar(true);
        content_ = new DeviceSetupComponent(engine, adapter);
        setContentOwned(content_, false);
        setResizable(true, true);
        centreWithSize(720, 760);
        setVisible(true);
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

        // The test sound: built here, off the audio thread, and published
        // before the device starts. Nothing plays until a snapshot with a
        // sample is published.
        engine_ = std::make_unique<engine::Engine>();
        engine_->publish(platform::make_test_tone_snapshot());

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

        std::unique_ptr<juce::XmlElement> saved = only_driver.isEmpty() ? settings_->load() : nullptr;
        log(saved != nullptr ? "opening saved device settings from " + settings_->file().getFullPathName()
                             : juce::String("no saved device settings: trying ASIO, WASAPI exclusive, WASAPI shared"));
        for (auto* type : adapter_->manager().getAvailableDeviceTypes()) {
            log("driver type \"" + type->getTypeName() + "\": " + type->getDeviceNames(false).joinIntoString(", "));
        }
        const juce::String error = adapter_->open(saved.get());
        if (error.isNotEmpty()) {
            log("open failed: " + error);
        }
        log(describe(adapter_->status()));

        main_window_ = std::make_unique<MainWindow>(getApplicationName(), *engine_, *adapter_);

        if (args.containsOption("--play-test-note")) {
            juce::Timer::callAfterDelay(500, [this] {
                if (main_window_ != nullptr) {
                    main_window_->content().play_test_note(true);
                }
            });
            juce::Timer::callAfterDelay(1500, [this] {
                if (main_window_ != nullptr) {
                    main_window_->content().play_test_note(false);
                }
            });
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
        main_window_.reset(); // stops draining events
        adapter_.reset();     // closes the device: no more callbacks
        engine_.reset();
        juce::Logger::setCurrentLogger(nullptr);
        logger_.reset();
    }

    void systemRequestedQuit() override { quit(); }

private:
    void device_changed()
    {
        log(describe(adapter_->status()));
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
        log(describe(adapter_->status()));
    }

    std::unique_ptr<platform::SettingsFile> settings_;
    std::unique_ptr<juce::FileLogger> logger_;
    std::unique_ptr<engine::Engine> engine_;
    std::unique_ptr<platform::AudioDeviceAdapter> adapter_;
    std::unique_ptr<MainWindow> main_window_;
};

} // namespace
} // namespace pun::app

START_JUCE_APPLICATION(pun::app::Application)
