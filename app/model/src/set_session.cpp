// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/set_session.hpp>

#include <algorithm>
#include <cctype>

namespace pun::ui {

// ---------------------------------------------------------------------------
// Names and paths

namespace {

std::string upper(std::string s)
{
    for (char& c : s) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    return s;
}

bool ends_with(const std::string& name, std::string_view ext)
{
    if (name.size() < ext.size()) {
        return false;
    }
    return upper(name.substr(name.size() - ext.size())) == upper(std::string(ext));
}

// The length of the set extension `name` ends in (.punk3 or .punset, any
// case), or 0.
std::size_t extension_length(const std::string& name)
{
    if (ends_with(name, set_extension)) {
        return set_extension.size();
    }
    if (ends_with(name, old_set_extension)) {
        return old_set_extension.size();
    }
    return 0;
}

std::string filename_of(const std::filesystem::path& path)
{
    const auto name = path.filename().u8string();
    return std::string(name.begin(), name.end());
}

} // namespace

std::string set_display_name(const std::filesystem::path& path)
{
    if (path.empty()) {
        return std::string(untitled_set);
    }
    std::string s = filename_of(path);
    s.resize(s.size() - extension_length(s));
    return s.empty() ? std::string(untitled_set) : upper(std::move(s));
}

std::filesystem::path with_set_extension(std::filesystem::path path)
{
    if (path.empty()) {
        return path;
    }
    if (extension_length(filename_of(path)) == 0) {
        path += std::string(set_extension);
    }
    return path;
}

std::filesystem::path with_new_set_extension(std::filesystem::path path)
{
    std::string name = filename_of(path);
    if (!ends_with(name, old_set_extension)) {
        return path;
    }
    name.resize(name.size() - old_set_extension.size());
    name += set_extension;
    return path.replace_filename(std::filesystem::path(std::u8string(name.begin(), name.end())));
}

std::filesystem::path default_set_folder(const std::filesystem::path& documents)
{
    return documents / "pun.ktu.red.3" / "sets";
}

// ---------------------------------------------------------------------------
// Files dropped on the frame

bool is_set_file(const std::filesystem::path& path)
{
    const std::string name = filename_of(path);
    // A name that is only the extension (".punk3") is not a set's.
    const std::size_t ext = extension_length(name);
    return ext > 0 && name.size() > ext;
}

DropRoute route_drop(const std::vector<std::filesystem::path>& files)
{
    DropRoute route;
    const auto set = std::find_if(files.begin(), files.end(), [](const auto& p) { return is_set_file(p); });
    if (set != files.end()) {
        route.set = *set;
        route.ignored = files.size() - 1;
    }
    return route;
}

std::string drop_ignored_note(std::size_t ignored)
{
    if (ignored == 0) {
        return {};
    }
    return std::to_string(ignored) + (ignored == 1 ? " OTHER FILE IGNORED" : " OTHER FILES IGNORED");
}

// ---------------------------------------------------------------------------
// The set menu and its keys

std::optional<SetCommand> set_shortcut(int key, bool shortcut, bool shift, bool alt) noexcept
{
    if (!shortcut || alt) {
        return std::nullopt;
    }
    switch (key) {
    case 'N':
    case 'n': return shift ? std::nullopt : std::optional(SetCommand::new_set);
    case 'O':
    case 'o': return shift ? SetCommand::from_set : SetCommand::open; // issue #450
    case 'S':
    case 's': return shift ? SetCommand::save_as : SetCommand::save;
    default: return std::nullopt;
    }
}

std::array<SetMenuEntry, set_command_count> set_menu_entries(const SetMenuState& state, KeyPlatform platform) noexcept
{
    const bool enabled = !state.opening && !state.asking;
    const bool mac = platform == KeyPlatform::mac; // issue #269: "CMD+N" on a Mac
    return {{
        {SetCommand::new_set, "NEW", mac ? "CMD+N" : "CTRL+N", enabled},
        {SetCommand::open, "OPEN...", mac ? "CMD+O" : "CTRL+O", enabled},
        {SetCommand::save, "SAVE", mac ? "CMD+S" : "CTRL+S", enabled},
        {SetCommand::save_as, "SAVE AS...", mac ? "CMD+SHIFT+S" : "CTRL+SHIFT+S", enabled},
        {SetCommand::from_set, "FROM SET...", mac ? "CMD+SHIFT+O" : "CTRL+SHIFT+O", enabled},
    }};
}

std::array<SetMenuEntry, set_command_count> set_menu_entries(const SetMenuState& state) noexcept
{
    return set_menu_entries(state, key_platform());
}

// ---------------------------------------------------------------------------
// One save at a time

std::optional<SaveRequest> SaveQueue::request(SaveRequest r)
{
    if (!writing_) {
        writing_ = true;
        return r;
    }
    if (waiting_) {
        r.continues = r.continues || waiting_->continues;
    }
    waiting_ = std::move(r);
    return std::nullopt;
}

std::optional<SaveRequest> SaveQueue::finished()
{
    if (waiting_) {
        auto next = std::move(waiting_);
        waiting_.reset();
        return next; // still writing
    }
    writing_ = false;
    return std::nullopt;
}

// ---------------------------------------------------------------------------
// The unsaved box

UnsavedFlow::Result UnsavedFlow::done(Step step)
{
    const Result r{step, action_};
    phase_ = Phase::idle;
    action_ = SetAction::none;
    return r;
}

UnsavedFlow::Result UnsavedFlow::request(SetAction action, bool dirty)
{
    if (phase_ != Phase::idle || action == SetAction::none) {
        return {};
    }
    action_ = action;
    if (!dirty) {
        return done(Step::proceed);
    }
    phase_ = Phase::asking;
    return {Step::ask, action_};
}

UnsavedFlow::Result UnsavedFlow::choose(UnsavedChoice choice)
{
    if (phase_ != Phase::asking) {
        return {};
    }
    switch (choice) {
    case UnsavedChoice::save: phase_ = Phase::saving; return {Step::save, action_};
    case UnsavedChoice::dont_save: return done(Step::proceed);
    case UnsavedChoice::cancel: return done(Step::none);
    }
    return {};
}

UnsavedFlow::Result UnsavedFlow::saved(bool ok)
{
    if (phase_ != Phase::saving) {
        return {};
    }
    return done(ok ? Step::proceed : Step::none);
}

std::string unsaved_title(std::string_view name) { return "UNSAVED CHANGES IN " + std::string(name); }

std::string_view unsaved_detail(SetAction action) noexcept
{
    switch (action) {
    case SetAction::new_set: return "SAVE THEM BEFORE THE NEW SET?";
    case SetAction::open:
    case SetAction::open_recent: return "SAVE THEM BEFORE OPENING ANOTHER SET?";
    case SetAction::quit: return "SAVE THEM BEFORE QUITTING?";
    case SetAction::none: break;
    }
    return "SAVE THEM?";
}

// ---------------------------------------------------------------------------
// The TRACKS row in a set

engine::SetRow row_of(const TrackList& list)
{
    engine::SetRow row;
    row.present = true;
    for (std::size_t p = 0; p < list.count(); ++p) {
        const std::size_t t = list.engine_track(p);
        row.tracks.push_back({static_cast<std::uint32_t>(t), list.custom_name(t), list.colour(t)});
    }
    return row;
}

TrackList row_list(const engine::SetState& state, std::size_t engine_tracks)
{
    TrackList list(engine_tracks, 0);
    if (state.row.present) {
        for (const auto& t : state.row.tracks) {
            if (t.track >= list.capacity() || list.position_of(t.track)) {
                continue;
            }
            (void)list.enable(t.track);
            std::string name = t.name;
            if (name.size() > tracks::name_max) {
                std::size_t cut = tracks::name_max;
                while (cut > 0 && (static_cast<unsigned char>(name[cut]) & 0xC0u) == 0x80u) {
                    --cut;
                }
                name.resize(cut);
            }
            list.rename(t.track, std::move(name));
            list.set_colour(t.track, static_cast<std::uint8_t>(t.colour % tracks::colours));
        }
        if (list.count() == 0) {
            (void)list.enable(0);
        }
        return list;
    }
    // No row: the tracks up to the last that holds anything.
    std::size_t used = 1;
    const engine::SetTrack empty_track{};
    const engine::SetChannel default_channel{};
    for (std::size_t i = 0; i < state.tracks.size(); ++i) {
        if (!(state.tracks[i] == empty_track)) {
            used = std::max(used, i + 1);
        }
    }
    for (std::size_t i = 0; i < state.channels.size(); ++i) {
        if (!(state.channels[i] == default_channel)) {
            used = std::max(used, i + 1);
        }
    }
    for (const auto& scene : state.scenes) {
        for (std::size_t i = 0; i < scene.contents.slots.size(); ++i) {
            if (scene.contents.slots[i] != engine::no_clip) {
                used = std::max(used, i + 1);
            }
        }
    }
    used = std::min(used, list.capacity());
    for (std::size_t t = 0; t < used; ++t) {
        (void)list.enable(t);
    }
    return list;
}

} // namespace pun::ui
