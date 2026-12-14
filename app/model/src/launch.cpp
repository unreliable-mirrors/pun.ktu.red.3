// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/launch.hpp>

#include <algorithm>
#include <iterator>
#include <system_error>

namespace pun::ui {

namespace {

bool is_space(char c) noexcept { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

std::filesystem::path from_utf8(std::string_view s)
{
    return std::filesystem::path(std::u8string(s.begin(), s.end()));
}

std::string to_utf8(const std::filesystem::path& p)
{
    const auto u = p.u8string();
    return std::string(u.begin(), u.end());
}

// "--name=value" or "--name": the name.
std::string_view flag_name(std::string_view arg)
{
    return arg.substr(0, std::min(arg.find('='), arg.size()));
}

} // namespace

std::vector<std::string> split_command_line(std::string_view line)
{
    std::vector<std::string> args;
    std::string current;
    bool in_arg = false;
    bool quoted = false;
    for (const char c : line) {
        if (c == '"') {
            quoted = !quoted;
            in_arg = true; // "" is an argument, empty
        } else if (is_space(c) && !quoted) {
            if (in_arg) {
                args.push_back(std::move(current));
                current.clear();
                in_arg = false;
            }
        } else {
            current.push_back(c);
            in_arg = true;
        }
    }
    if (in_arg) {
        args.push_back(std::move(current));
    }
    return args;
}

std::string Launch::group() const
{
    std::string g(instance_group);
    if (!instance_id.empty()) {
        g += "-" + instance_id;
    }
    return g;
}

Launch parse_launch(const std::vector<std::string>& args, const std::filesystem::path& cwd, const FileExists& exists)
{
    Launch launch;
    bool named = false;
    for (const auto& arg : args) {
        if (arg.empty()) {
            continue;
        }
        if (arg.front() == '-') {
            const auto name = flag_name(arg);
            if (std::find(std::begin(independent_flags), std::end(independent_flags), name)
                != std::end(independent_flags)) {
                launch.independent = true;
            }
            if (name == "--instance-id" && arg.size() > name.size() + 1) {
                launch.instance_id = arg.substr(name.size() + 1);
            }
            continue;
        }
        if (named) {
            continue; // the first set named is the one
        }
        named = true;
        std::filesystem::path p = from_utf8(arg);
        if (p.is_relative()) {
            p = cwd / p;
        }
        launch.set_file = p.lexically_normal();
        if (exists) {
            launch.set_file_missing = !exists(launch.set_file);
        } else {
            std::error_code ec;
            launch.set_file_missing = !std::filesystem::is_regular_file(launch.set_file, ec);
        }
    }
    return launch;
}

Launch parse_launch(std::string_view command_line, const std::filesystem::path& cwd, const FileExists& exists)
{
    return parse_launch(split_command_line(command_line), cwd, exists);
}

std::string hand_over_line(const Launch& launch)
{
    if (launch.set_file.empty()) {
        return {};
    }
    return "\"" + to_utf8(launch.set_file) + "\"";
}

} // namespace pun::ui
