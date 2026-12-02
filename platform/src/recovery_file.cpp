// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/recovery_file.hpp>

#include <juce_core/juce_core.h>

#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>

namespace pun::platform {

namespace {

juce::String str(const std::string& s) { return juce::String::fromUTF8(s.data(), static_cast<int>(s.size())); }

} // namespace

std::string RecoveryFiles::info_json(const RecoveryInfo& info)
{
    auto* o = new juce::DynamicObject();
    o->setProperty("format", 1);
    o->setProperty("path", juce::String(info.set_path.wstring().c_str()));
    o->setProperty("name", str(info.name));
    o->setProperty("written", static_cast<juce::int64>(info.written_ms));
    const juce::var root(o);
    return juce::JSON::toString(root, false).toStdString();
}

std::optional<RecoveryInfo> RecoveryFiles::parse_info(const std::string& json)
{
    juce::var root;
    if (!juce::JSON::parse(str(json), root).wasOk() || !root.isObject()) {
        return std::nullopt;
    }
    const juce::var& path = root["path"];
    const juce::var& name = root["name"];
    const juce::var& written = root["written"];
    if (!path.isString() || !name.isString() || !(written.isInt() || written.isInt64() || written.isDouble())) {
        return std::nullopt;
    }
    RecoveryInfo info;
    const juce::String p = path.toString();
    if (p.isNotEmpty()) {
        info.set_path = std::filesystem::path(p.toWideCharPointer());
    }
    info.name = name.toString().toStdString();
    info.written_ms = static_cast<std::int64_t>(static_cast<juce::int64>(written)); // int64_t is long on Linux: no var operator
    return info;
}

SetWriteResult RecoveryFiles::write(const std::filesystem::path& folder, const engine::SetState& state,
                                    RecoveryInfo info, SetWriteCache* cache)
{
    // The set first; the info only once the set is written, so an info
    // never describes a set file that failed.
    SetWriteResult r = SetFile::write(set_file(folder), state, cache);
    if (!r.ok) {
        return r;
    }
    if (info.written_ms == 0) {
        info.written_ms = juce::Time::currentTimeMillis();
    }
    const auto target = info_file(folder);
    auto tmp = target;
    tmp += ".tmp";
    std::error_code ec;
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (out) {
            out << info_json(info);
            out.flush();
        }
        if (!out) {
            out.close();
            std::filesystem::remove(tmp, ec);
            return {false, "CAN'T WRITE RECOVERY.JSON"};
        }
    }
    std::filesystem::rename(tmp, target, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        return {false, "CAN'T WRITE RECOVERY.JSON"};
    }
    std::filesystem::remove(old_set_file(folder), ec); // replaced (ADR 0189); missing is fine
    return {true, {}};
}

SetWriteResult RecoveryFiles::remove(const std::filesystem::path& folder)
{
    // The info first: a set file without one is still offered (as UNTITLED),
    // an info without a set file is not.
    std::error_code ec;
    std::filesystem::remove(info_file(folder), ec);
    const bool info_ok = !ec;
    std::filesystem::remove(set_file(folder), ec);
    const bool set_ok = !ec;
    std::filesystem::remove(old_set_file(folder), ec);
    if (ec || !info_ok || !set_ok) {
        return {false, "CAN'T DELETE THE RECOVERY FILE"};
    }
    return {true, {}};
}

bool RecoveryFiles::exists(const std::filesystem::path& folder)
{
    std::error_code ec;
    return std::filesystem::is_regular_file(set_file(folder), ec) ||
           std::filesystem::is_regular_file(old_set_file(folder), ec);
}

std::filesystem::path RecoveryFiles::found_set_file(const std::filesystem::path& folder)
{
    std::error_code ec;
    if (!std::filesystem::is_regular_file(set_file(folder), ec) &&
        std::filesystem::is_regular_file(old_set_file(folder), ec)) {
        return old_set_file(folder);
    }
    return set_file(folder);
}

std::optional<RecoveryInfo> RecoveryFiles::read_info(const std::filesystem::path& folder)
{
    std::ifstream in(info_file(folder), std::ios::binary);
    if (!in) {
        return std::nullopt;
    }
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return parse_info(text);
}

} // namespace pun::platform
