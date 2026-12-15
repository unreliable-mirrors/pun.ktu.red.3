// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/home_path.hpp>

#include <utility>

namespace pun::platform {

namespace {

bool is_separator(char c, PathStyle style) noexcept
{
    return c == '/' || (style == PathStyle::windows && c == '\\');
}

// A character that continues a folder name: with the home `C:\Users\ann`,
// `C:\Users\anna` and `C:\Users\ann-b` are other folders. Bytes of a UTF-8
// sequence count too (`C:\Users\annä`).
bool is_name_char(char c) noexcept
{
    const auto u = static_cast<unsigned char>(c);
    return (u >= '0' && u <= '9') || (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || u == '_' || u == '-' ||
           u >= 0x80;
}

char lower(char c) noexcept
{
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

bool same_char(char a, char b, PathStyle style) noexcept
{
    if (style == PathStyle::posix)
        return a == b;
    if (is_separator(a, style) && is_separator(b, style))
        return true;
    return lower(a) == lower(b);
}

// Whether the home ends at `end`: the text ends, a separator follows, or
// something that can't continue a folder name (a space, a quote, `)`, a
// full stop at the end of a sentence).
bool ends_folder(std::string_view text, std::size_t end, PathStyle style) noexcept
{
    if (end >= text.size() || is_separator(text[end], style))
        return true;
    if (is_name_char(text[end]) || text[end] == '\\') // a POSIX name may hold a backslash
        return false;
    if (text[end] == '.') // `ann.b` is another folder; `ann.` ends a sentence
        return end + 1 >= text.size() || !(is_name_char(text[end + 1]) || text[end + 1] == '.');
    return true;
}

} // namespace

std::string home_as_tilde(std::string_view text, std::string_view home, PathStyle style)
{
    while (!home.empty() && is_separator(home.back(), style))
        home.remove_suffix(1);
    // Empty, `/`, `C:` or `C:\`: no folder to hide, and `~` would mean
    // the wrong thing.
    if (home.empty() || (style == PathStyle::windows && home.size() <= 2 && home.back() == ':'))
        return std::string(text);

    std::string out;
    out.reserve(text.size());
    std::size_t i = 0;
    while (i < text.size()) {
        bool match = i + home.size() <= text.size() && (i == 0 || !(is_name_char(text[i - 1]) || text[i - 1] == '.'));
        for (std::size_t k = 0; match && k < home.size(); ++k)
            match = same_char(text[i + k], home[k], style);
        if (match && ends_folder(text, i + home.size(), style)) {
            out += '~';
            i += home.size();
        } else {
            out += text[i];
            ++i;
        }
    }
    return out;
}

std::string this_home_folder()
{
#if JUCE_WINDOWS
    const char* variable = "USERPROFILE";
#else
    const char* variable = "HOME";
#endif
    juce::String home = juce::SystemStats::getEnvironmentVariable(variable, {});
    if (home.isEmpty())
        home = juce::File::getSpecialLocation(juce::File::userHomeDirectory).getFullPathName();
    return home.toStdString();
}

PathStyle this_path_style() noexcept
{
#if JUCE_WINDOWS
    return PathStyle::windows;
#else
    return PathStyle::posix;
#endif
}

std::string home_as_tilde(std::string_view text)
{
    return home_as_tilde(text, this_home_folder(), this_path_style());
}

HomeTildeFileLogger::HomeTildeFileLogger(const juce::File& file, const juce::String& welcome,
                                         juce::int64 max_initial_size, std::string home, PathStyle style)
    : home_(std::move(home)),
      style_(style),
      inner_(std::make_unique<juce::FileLogger>(
          file, juce::String::fromUTF8(home_as_tilde(welcome.toStdString(), home_, style_).c_str()), max_initial_size))
{
}

void HomeTildeFileLogger::logMessage(const juce::String& message)
{
    inner_->logMessage(juce::String::fromUTF8(home_as_tilde(message.toStdString(), home_, style_).c_str()));
}

} // namespace pun::platform
