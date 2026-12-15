// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Where the app keeps its files (issue #274, ADR 0320): each platform's
// layout from injected roots, and the defaults that go through it.
// Platform test.

#include <pun/platform/app_folders.hpp>
#include <pun/platform/clip_library.hpp>
#include <pun/platform/export_writer.hpp>
#include <pun/platform/mapping_file.hpp>
#include <pun/platform/pack_file.hpp>
#include <pun/platform/settings_file.hpp>
#include <pun/platform/take_library.hpp>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>

namespace fs = std::filesystem;
using pun::platform::app_folder;
using pun::platform::AppFolder;
using pun::platform::FolderLayout;
using pun::platform::FolderRoots;

namespace {
fs::path path_of(const juce::File& f)
{
    return fs::path(f.getFullPathName().toWideCharPointer());
}
} // namespace

TEST_CASE("app folders on the desktop: the player's files in Documents, the rest in app data", "[platform][folders]")
{
    const FolderRoots roots{fs::path("C:/Users/someone/Documents"), fs::path("C:/Users/someone/AppData/Roaming")};
    const fs::path docs = roots.documents / "pun.ktu.red.3";
    const fs::path data = roots.app_data / "pun.ktu.red.3";
    const auto at = [&](AppFolder f) { return app_folder(f, FolderLayout::desktop, roots); };
    CHECK(at(AppFolder::sets) == docs / "sets");
    CHECK(at(AppFolder::sounds) == docs / "sounds");
    CHECK(at(AppFolder::packs) == docs / "packs");
    CHECK(at(AppFolder::voices) == docs / "voices"); // issue #348
    CHECK(at(AppFolder::exports) == docs / "exports");
    CHECK(at(AppFolder::settings) == data);
    CHECK(at(AppFolder::recent_sounds) == data / "recent-sounds");
    CHECK(at(AppFolder::recent_clips) == data / "recent-clips");
    CHECK(at(AppFolder::imports) == data / "imports");
}

TEST_CASE("app folders on Android: everything in the app's own storage", "[platform][folders]")
{
    const fs::path files("/data/user/0/red.ktu.pun3/files");
    // Documents isn't used there (it needs a permission): the same root.
    const FolderRoots roots{files, files};
    const auto at = [&](AppFolder f) { return app_folder(f, FolderLayout::android, roots); };
    CHECK(at(AppFolder::settings) == files);
    CHECK(at(AppFolder::sets) == files / "sets");
    CHECK(at(AppFolder::sounds) == files / "sounds");
    CHECK(at(AppFolder::packs) == files / "packs");
    CHECK(at(AppFolder::voices) == files / "voices");
    CHECK(at(AppFolder::exports) == files / "exports");
    CHECK(at(AppFolder::recent_sounds) == files / "recent-sounds");
    CHECK(at(AppFolder::recent_clips) == files / "recent-clips");
    CHECK(at(AppFolder::imports) == files / "imports");
    // A different app-data root moves everything, documents or not.
    const FolderRoots other{fs::path("/elsewhere/docs"), fs::path("/elsewhere/files")};
    CHECK(app_folder(AppFolder::sets, FolderLayout::android, other) == fs::path("/elsewhere/files/sets"));
}

TEST_CASE("the defaults go through the app folders of this platform", "[platform][folders]")
{
    REQUIRE(pun::platform::this_folder_layout() == FolderLayout::desktop); // the tests run on desktops
    const FolderRoots roots = pun::platform::this_folder_roots();
    // Unchanged from before the helper: Documents and the app-data folder.
    CHECK(roots.documents == path_of(juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)));
#if JUCE_MAC
    CHECK(roots.app_data == path_of(juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)) /
                                "Application Support");
#else
    CHECK(roots.app_data == path_of(juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)));
#endif
    CHECK(pun::platform::default_packs_folder() == app_folder(AppFolder::packs));
    CHECK(pun::platform::default_export_folder({}) == app_folder(AppFolder::exports));
    CHECK(pun::platform::default_export_folder(fs::path("D:/sets/live.punk3")) == fs::path("D:/sets/exports"));
    CHECK(pun::platform::TakeLibrary::default_location() == app_folder(AppFolder::recent_sounds));
    CHECK(pun::platform::ClipLibrary::default_location() == app_folder(AppFolder::recent_clips));
    CHECK(path_of(pun::platform::SettingsFile::default_location()) ==
          app_folder(AppFolder::settings) / "audio-device.xml");
    CHECK(path_of(pun::platform::default_mapping_location()) == app_folder(AppFolder::settings) / "input-mapping.json");
}
