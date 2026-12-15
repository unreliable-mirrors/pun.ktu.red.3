// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/app_folders.hpp>

#include <juce_core/juce_core.h>

namespace fs = std::filesystem;

namespace pun::platform {

namespace {

const char* leaf_of(AppFolder which) noexcept
{
    switch (which) {
    case AppFolder::settings: return "";
    case AppFolder::sets: return "sets";
    case AppFolder::sounds: return "sounds";
    case AppFolder::packs: return "packs";
    case AppFolder::exports: return "exports";
    case AppFolder::recent_sounds: return "recent-sounds";
    case AppFolder::recent_clips: return "recent-clips";
    case AppFolder::imports: return "imports";
    case AppFolder::voices: return "voices";
    }
    return "";
}

bool in_documents(AppFolder which) noexcept
{
    return which == AppFolder::sets || which == AppFolder::sounds || which == AppFolder::packs ||
           which == AppFolder::voices || which == AppFolder::exports;
}

fs::path path_of(const juce::File& f)
{
    return fs::path(f.getFullPathName().toWideCharPointer());
}

} // namespace

fs::path app_folder(AppFolder which, FolderLayout layout, const FolderRoots& roots)
{
    const fs::path leaf(leaf_of(which));
    if (layout == FolderLayout::android) {
        // The app's own storage is ours alone: no app-named level.
        return leaf.empty() ? roots.app_data : roots.app_data / leaf;
    }
    const fs::path base = (in_documents(which) ? roots.documents : roots.app_data) / "pun.ktu.red.3";
    return leaf.empty() ? base : base / leaf;
}

FolderLayout this_folder_layout() noexcept
{
#if JUCE_ANDROID
    return FolderLayout::android;
#else
    return FolderLayout::desktop;
#endif
}

FolderRoots this_folder_roots()
{
    FolderRoots r;
#if JUCE_ANDROID
    // JUCE's userApplicationDataDirectory is the app's data directory
    // (ApplicationInfo.dataDir); its "files" child is Context.getFilesDir().
    // userDocumentsDirectory is the shared Documents folder, which needs a
    // permission (and isn't writable at all from Android 10 on): not used.
    r.app_data = path_of(juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("files"));
    r.documents = r.app_data;
#else
    r.documents = path_of(juce::File::getSpecialLocation(juce::File::userDocumentsDirectory));
    r.app_data = path_of(juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory));
#if JUCE_MAC
    // JUCE's is ~/Library itself.
    r.app_data /= "Application Support";
#endif
#endif
    return r;
}

fs::path app_folder(AppFolder which)
{
    return app_folder(which, this_folder_layout(), this_folder_roots());
}

} // namespace pun::platform
