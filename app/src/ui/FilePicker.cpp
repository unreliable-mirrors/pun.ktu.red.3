// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "FilePicker.h"

#include <utility>

namespace pun::app::file_picker {

namespace {

juce::File to_file(const std::filesystem::path& p)
{
    return juce::File(juce::String(p.wstring().c_str()));
}

juce::String str(std::string_view s)
{
    return juce::String::fromUTF8(s.data(), static_cast<int>(s.size()));
}

// Android's chooser takes the start as its first folder's URI, which a
// file:// URI isn't: it starts where it last was instead.
juce::File start_of(const juce::File& start)
{
    return picks_documents() ? juce::File() : start;
}

} // namespace

bool picks_documents() noexcept
{
#if JUCE_ANDROID
    return true;
#else
    return false;
#endif
}

void open_file(std::unique_ptr<juce::FileChooser>& holder, const juce::String& title, const juce::File& start,
               const juce::String& patterns, const std::filesystem::path& copy_into, OpenDone done)
{
    // Android: an extension it has no MIME type for (.punk3, .sfz,
    // .punk3pack) makes the filter "any file"; the flow checks what it got.
    holder = std::make_unique<juce::FileChooser>(title, start_of(start), patterns);
    holder->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                        [copy_into, done = std::move(done)](const juce::FileChooser& c) {
                            const juce::URL url = c.getURLResult();
                            if (url.isEmpty()) {
                                done({}, {}); // cancelled
                                return;
                            }
                            if (url.getScheme() == "file") {
                                done(url.getLocalFile(), {});
                                return;
                            }
                            const auto doc = platform::picked_document(url, false);
                            if (doc == nullptr) {
                                done({}, str(platform::copy_reason::cant_read));
                                return;
                            }
                            const auto copied = platform::copy_in(*doc, copy_into);
                            done(copied ? to_file(copied.path) : juce::File(), copied ? juce::String() : str(copied.reason));
                        });
}

void open_folder(std::unique_ptr<juce::FileChooser>& holder, const juce::String& title,
                 const std::filesystem::path& copy_into, std::function<bool(std::string_view)> keep, OpenDone done)
{
    holder = std::make_unique<juce::FileChooser>(title, juce::File());
    holder->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                        [copy_into, keep = std::move(keep), done = std::move(done)](const juce::FileChooser& c) {
                            const juce::URL url = c.getURLResult();
                            if (url.isEmpty()) {
                                done({}, {});
                                return;
                            }
                            if (url.getScheme() == "file") {
                                done(url.getLocalFile(), {});
                                return;
                            }
                            const auto doc = platform::picked_document(url, true);
                            if (doc == nullptr) {
                                done({}, str(platform::copy_reason::cant_read));
                                return;
                            }
                            const auto copied = platform::copy_tree_in(*doc, copy_into, keep);
                            done(copied ? to_file(copied.path) : juce::File(), copied ? juce::String() : str(copied.reason));
                        });
}

void save_file(std::unique_ptr<juce::FileChooser>& holder, const juce::String& title, const juce::File& suggested,
               const juce::String& patterns, const std::filesystem::path& local_folder,
               std::function<void(const SaveTarget&)> done)
{
    // Android: the suggested file's name is the new document's (its folder
    // is ignored, as start_of says).
    holder = std::make_unique<juce::FileChooser>(title, suggested, patterns);
    const int flags = juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles |
                      juce::FileBrowserComponent::warnAboutOverwriting;
    holder->launchAsync(flags, [local_folder, done = std::move(done)](const juce::FileChooser& c) {
        const juce::URL url = c.getURLResult();
        SaveTarget t;
        if (url.isEmpty()) {
            done(t);
            return;
        }
        if (url.getScheme() == "file") {
            t.local = url.getLocalFile();
            done(t);
            return;
        }
        std::shared_ptr<platform::Document> doc = platform::picked_document(url, false);
        if (doc != nullptr) {
            t.local = to_file(local_folder).getChildFile(str(platform::copy_name(doc->name())));
            t.document = std::move(doc);
        }
        done(t);
    });
}

void choose_folder(std::unique_ptr<juce::FileChooser>& holder, const juce::String& title, const juce::File& start,
                   std::function<void(const FolderTarget&)> done)
{
    holder = std::make_unique<juce::FileChooser>(title, start_of(start));
    holder->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                        [done = std::move(done)](const juce::FileChooser& c) {
                            const juce::URL url = c.getURLResult();
                            FolderTarget t;
                            if (url.isEmpty()) {
                                done(t);
                                return;
                            }
                            if (url.getScheme() == "file") {
                                t.folder = url.getLocalFile();
                                t.name = t.folder.getFileName();
                                done(t);
                                return;
                            }
                            std::shared_ptr<platform::Document> doc = platform::picked_document(url, true);
                            if (doc != nullptr) {
                                t.name = str(doc->name());
                                t.document = std::move(doc);
                            }
                            done(t);
                        });
}

} // namespace pun::app::file_picker
