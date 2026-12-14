// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/file_types.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <shlobj.h>

#include <fstream>
#include <string>
#include <system_error>

#ifdef _MSC_VER
#pragma comment(lib, "advapi32") // the registry
#pragma comment(lib, "shell32")  // SHChangeNotify
#endif

namespace pun::platform {

std::optional<Install> find_install()
{
    HKEY key = nullptr;
    if (::RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\unreliable-mirrors\\pun.ktu.red.3", 0, KEY_READ, &key)
        != ERROR_SUCCESS) {
        return std::nullopt;
    }
    std::wstring folder(32768, L'\0');
    auto bytes = static_cast<DWORD>(folder.size() * sizeof(wchar_t));
    FILETIME written{};
    const bool ok = ::RegGetValueW(key, nullptr, L"InstallFolder", RRF_RT_REG_SZ, nullptr, folder.data(), &bytes) == ERROR_SUCCESS
                 && ::RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                                       nullptr, &written)
                        == ERROR_SUCCESS;
    (void)::RegCloseKey(key);
    if (!ok || folder.front() == L'\0') {
        return std::nullopt;
    }
    folder.resize(folder.find(L'\0'));
    return Install{folder, (static_cast<std::uint64_t>(written.dwHighDateTime) << 32) | written.dwLowDateTime};
}

void send_file_types_changed() { ::SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr); }

FileTypes tell_file_types(const std::optional<Install>& install, const std::filesystem::path& exe,
                          const std::filesystem::path& note, const std::function<void()>& send)
{
    std::error_code ec;
    if (!install || !std::filesystem::equivalent(install->folder, exe.parent_path(), ec)) {
        return FileTypes::not_installed;
    }
    if (std::uint64_t last = 0; (std::ifstream(note) >> last) && last == install->written) {
        return FileTypes::known;
    }
    send();
    std::ofstream(note, std::ios::trunc) << install->written << '\n';
    return FileTypes::told;
}

} // namespace pun::platform
