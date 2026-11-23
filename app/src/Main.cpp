// pun.ktu.red.3 desktop app: an empty window for now (issue #1).

#include <pun/platform/platform.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <memory>

namespace pun::app {
namespace {

class MainWindow final : public juce::DocumentWindow
{
public:
    explicit MainWindow(const juce::String& name)
        : juce::DocumentWindow(name,
                               juce::Desktop::getInstance().getDefaultLookAndFeel().findColour(
                                   juce::ResizableWindow::backgroundColourId),
                               juce::DocumentWindow::allButtons)
    {
        setUsingNativeTitleBar(true);
        setContentOwned(new juce::Component(), false);
        setResizable(true, true);
        centreWithSize(960, 600);
        setVisible(true);
    }

    void closeButtonPressed() override
    {
        juce::JUCEApplication::getInstance()->systemRequestedQuit();
    }

private:
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MainWindow)
};

class Application final : public juce::JUCEApplication
{
public:
    const juce::String getApplicationName() override { return JUCE_APPLICATION_NAME_STRING; }
    const juce::String getApplicationVersion() override { return JUCE_APPLICATION_VERSION_STRING; }
    bool moreThanOneInstanceAllowed() override { return true; }

    void initialise(const juce::String&) override
    {
        main_window_ = std::make_unique<MainWindow>(getApplicationName());
        DBG(getApplicationName() << " (" << pun::platform::describe() << ")");
    }

    void shutdown() override { main_window_.reset(); }

    void systemRequestedQuit() override { quit(); }

private:
    std::unique_ptr<MainWindow> main_window_;
};

} // namespace
} // namespace pun::app

START_JUCE_APPLICATION(pun::app::Application)
