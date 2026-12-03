// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/document_copy.hpp>

#include <algorithm>
#include <cctype>
#include <map>
#include <system_error>

namespace fs = std::filesystem;

namespace pun::platform {

namespace {

juce::File to_file(const fs::path& p)
{
    return juce::File(juce::String(p.wstring().c_str()));
}

fs::path to_path(const juce::File& f)
{
    return fs::path(f.getFullPathName().toWideCharPointer());
}

// `dir`'s child `name`, or when taken "<stem> (2)<ext>", "(3)", ... (as
// Android's providers number a taken name).
juce::File free_child(const juce::File& dir, const juce::String& name, bool folder)
{
    juce::File f = dir.getChildFile(name);
    const juce::String stem = folder ? name : f.getFileNameWithoutExtension();
    const juce::String ext = folder ? juce::String() : f.getFileExtension();
    for (int n = 2; f.exists(); ++n) {
        f = dir.getChildFile(stem + " (" + juce::String(n) + ")" + ext);
    }
    return f;
}

std::string utf8(const juce::String& s)
{
    return s.toStdString();
}

juce::String jstr(std::string_view s)
{
    return juce::String::fromUTF8(s.data(), static_cast<int>(s.size()));
}

// A local file or folder.
class LocalDocument final : public Document {
public:
    explicit LocalDocument(juce::File file) : file_(std::move(file)) {}

    [[nodiscard]] std::string name() const override { return utf8(file_.getFileName()); }
    [[nodiscard]] bool is_folder() const override { return file_.isDirectory(); }

    [[nodiscard]] std::vector<std::unique_ptr<Document>> children() const override
    {
        std::vector<std::unique_ptr<Document>> out;
        if (!file_.isDirectory()) {
            return out;
        }
        auto found = file_.findChildFiles(juce::File::findFilesAndDirectories, false, "*",
                                          juce::File::FollowSymlinks::no);
        found.sort();
        for (const auto& f : found) {
            out.push_back(std::make_unique<LocalDocument>(f));
        }
        return out;
    }

    [[nodiscard]] std::unique_ptr<juce::InputStream> read() const override
    {
        if (!file_.existsAsFile()) {
            return nullptr;
        }
        auto in = std::make_unique<juce::FileInputStream>(file_);
        return in->openedOk() ? std::move(in) : nullptr;
    }

    [[nodiscard]] std::unique_ptr<juce::OutputStream> write() const override
    {
        auto out = std::make_unique<juce::FileOutputStream>(file_);
        if (out->failedToOpen() || !out->setPosition(0) || out->truncate().failed()) {
            return nullptr;
        }
        return out;
    }

    [[nodiscard]] std::unique_ptr<Document> create_file(const std::string& name) const override
    {
        const juce::File target = free_child(file_, jstr(name), false);
        return target.create().wasOk() ? std::make_unique<LocalDocument>(target) : nullptr;
    }

    [[nodiscard]] std::unique_ptr<Document> create_folder(const std::string& name) const override
    {
        const juce::File target = free_child(file_, jstr(name), true);
        return target.createDirectory().wasOk() ? std::make_unique<LocalDocument>(target) : nullptr;
    }

private:
    juce::File file_;
};

#if JUCE_ANDROID
// A document (or a folder: a tree) from Android's picker.
class AndroidDocumentAdapter final : public Document {
public:
    explicit AndroidDocumentAdapter(juce::AndroidDocument doc) : doc_(std::move(doc)) {}

    [[nodiscard]] std::string name() const override { return utf8(doc_.getInfo().getName()); }
    [[nodiscard]] bool is_folder() const override { return doc_.getInfo().isDirectory(); }

    [[nodiscard]] std::vector<std::unique_ptr<Document>> children() const override
    {
        std::vector<std::unique_ptr<Document>> out;
        if (!is_folder()) {
            return out;
        }
        for (auto it = juce::AndroidDocumentIterator::makeNonRecursive(doc_); it != juce::AndroidDocumentIterator(); ++it) {
            out.push_back(std::make_unique<AndroidDocumentAdapter>(*it));
        }
        std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a->name() < b->name(); });
        return out;
    }

    [[nodiscard]] std::unique_ptr<juce::InputStream> read() const override { return doc_.createInputStream(); }
    [[nodiscard]] std::unique_ptr<juce::OutputStream> write() const override { return doc_.createOutputStream(); }

    [[nodiscard]] std::unique_ptr<Document> create_file(const std::string& name) const override
    {
        auto child = doc_.createChildDocumentWithTypeAndName(jstr(mime_type_for(name)), jstr(name));
        return child.hasValue() ? std::make_unique<AndroidDocumentAdapter>(std::move(child)) : nullptr;
    }

    [[nodiscard]] std::unique_ptr<Document> create_folder(const std::string& name) const override
    {
        auto child = doc_.createChildDirectory(jstr(name));
        return child.hasValue() ? std::make_unique<AndroidDocumentAdapter>(std::move(child)) : nullptr;
    }

private:
    juce::AndroidDocument doc_;
};
#endif

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

// Copies every byte of `in` to `out`; false on a short write.
bool pump(juce::InputStream& in, juce::OutputStream& out, std::uint64_t& bytes)
{
    juce::HeapBlock<char> buffer(64 * 1024);
    for (;;) {
        const int n = in.read(buffer.get(), 64 * 1024);
        if (n <= 0) {
            break;
        }
        if (!out.write(buffer.get(), static_cast<std::size_t>(n))) {
            return false;
        }
        bytes += static_cast<std::uint64_t>(n);
    }
    out.flush();
    return true;
}

// `doc`'s bytes into the new local file `target` (replaced if there).
bool read_into(const Document& doc, const juce::File& target, std::uint64_t& bytes, bool& unreadable)
{
    unreadable = false;
    auto in = doc.read();
    if (in == nullptr) {
        unreadable = true;
        return false;
    }
    if (target.exists() && !target.deleteFile()) {
        return false;
    }
    juce::FileOutputStream out(target);
    if (out.failedToOpen()) {
        return false;
    }
    const bool ok = pump(*in, out, bytes) && out.getStatus().wasOk();
    return ok;
}

CopyResult fail(std::string_view reason)
{
    CopyResult r;
    r.reason = std::string(reason);
    return r;
}

void copy_folder(const Document& from, const juce::File& to, const std::function<bool(std::string_view)>& keep,
                 int depth, CopyResult& r, bool& write_failed)
{
    for (const auto& child : from.children()) {
        const std::string name = copy_name(child->name());
        if (child->is_folder()) {
            if (depth < 8) {
                copy_folder(*child, to.getChildFile(jstr(name)), keep, depth + 1, r, write_failed);
            }
            continue;
        }
        if (!keep(child->name())) {
            continue;
        }
        const juce::File target = to.getChildFile(jstr(name));
        if (!to.createDirectory().wasOk()) {
            write_failed = true;
            continue;
        }
        bool unreadable = false;
        if (read_into(*child, target, r.bytes, unreadable)) {
            r.files.push_back(to_path(target));
        } else if (!unreadable) {
            write_failed = true;
            (void)target.deleteFile();
        }
    }
}

} // namespace

std::unique_ptr<Document> local_document(const juce::File& file)
{
    return std::make_unique<LocalDocument>(file);
}

std::unique_ptr<Document> picked_document(const juce::URL& url, [[maybe_unused]] bool tree)
{
    if (url.isEmpty()) {
        return nullptr;
    }
    // The scheme, not URL::isLocalFile(): on Android that also turns content
    // URLs into the shared storage's paths, which the app may not read.
    if (url.getScheme() == "file") {
        return local_document(url.getLocalFile());
    }
#if JUCE_ANDROID
    auto doc = tree ? juce::AndroidDocument::fromTree(url) : juce::AndroidDocument::fromDocument(url);
    if (doc.hasValue()) {
        return std::make_unique<AndroidDocumentAdapter>(std::move(doc));
    }
#endif
    return nullptr;
}

std::string mime_type_for(std::string_view file_name)
{
    const auto dot = file_name.find_last_of('.');
    const std::string ext = dot == std::string_view::npos ? std::string() : lower(std::string(file_name.substr(dot + 1)));
    static const std::map<std::string, std::string> types{
        {"wav", "audio/x-wav"},  {"wave", "audio/x-wav"},   {"flac", "audio/flac"}, {"aif", "audio/x-aiff"},
        {"aiff", "audio/x-aiff"}, {"aifc", "audio/x-aiff"}, {"mp3", "audio/mpeg"},  {"ogg", "audio/ogg"},
        {"gif", "image/gif"},    {"json", "application/json"}, {"txt", "text/plain"},
    };
    const auto it = types.find(ext);
    return it != types.end() ? it->second : std::string("application/octet-stream");
}

std::string copy_name(std::string_view name)
{
    // The last path part (a provider's name shouldn't have one, but a file
    // URL's might).
    const auto slash = name.find_last_of("/\\");
    if (slash != std::string_view::npos) {
        name = name.substr(slash + 1);
    }
    std::string out;
    for (const char ch : name) {
        const auto c = static_cast<unsigned char>(ch);
        if (c < 0x20 || std::string_view("<>:\"|?*").find(ch) != std::string_view::npos) {
            out += '_';
        } else {
            out += ch;
        }
    }
    // No leading dots or spaces (hidden files, "..") and no trailing dots or
    // spaces (Windows drops them).
    const auto first = out.find_first_not_of(". ");
    out = first == std::string::npos ? std::string() : out.substr(first);
    while (!out.empty() && (out.back() == '.' || out.back() == ' ')) {
        out.pop_back();
    }
    if (out.size() > 120) {
        // Keep the extension; cut the rest at a character boundary.
        const auto dot = out.find_last_of('.');
        const std::string ext = dot != std::string::npos && out.size() - dot <= 12 ? out.substr(dot) : std::string();
        std::size_t cut = 120 - ext.size();
        while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80) {
            --cut;
        }
        out = out.substr(0, cut) + ext;
    }
    return out.empty() ? std::string("picked") : out;
}

CopyResult copy_in(const Document& file, const fs::path& folder)
{
    const juce::File dir = to_file(folder);
    if (!dir.createDirectory().wasOk()) {
        return fail(copy_reason::cant_write);
    }
    const std::string name = copy_name(file.name());
    const juce::File part = dir.getNonexistentChildFile(".copying", ".part", false);
    CopyResult r;
    bool unreadable = false;
    if (!read_into(file, part, r.bytes, unreadable)) {
        (void)part.deleteFile();
        return fail(unreadable ? copy_reason::cant_read : copy_reason::cant_write);
    }
    juce::File target = dir.getChildFile(jstr(name));
    if (target.existsAsFile() && target.hasIdenticalContentTo(part)) {
        (void)part.deleteFile(); // the same file again: its earlier copy
    } else {
        if (target.exists()) {
            target = free_child(dir, target.getFileName(), false);
        }
        if (!part.moveFileTo(target)) {
            (void)part.deleteFile();
            return fail(copy_reason::cant_write);
        }
    }
    r.ok = true;
    r.path = to_path(target);
    return r;
}

CopyResult copy_tree_in(const Document& tree, const fs::path& folder,
                        const std::function<bool(std::string_view name)>& keep)
{
    if (!tree.is_folder()) {
        return fail(copy_reason::not_a_folder);
    }
    const juce::File root = to_file(folder).getChildFile(jstr(copy_name(tree.name())));
    if (!root.createDirectory().wasOk()) {
        return fail(copy_reason::cant_write);
    }
    CopyResult r;
    bool write_failed = false;
    copy_folder(tree, root, keep, 0, r, write_failed);
    std::sort(r.files.begin(), r.files.end());
    r.path = to_path(root);
    if (write_failed) {
        r.reason = std::string(copy_reason::cant_write);
        return r;
    }
    if (r.files.empty()) {
        r.reason = std::string(copy_reason::nothing_to_copy);
        return r;
    }
    r.ok = true;
    return r;
}

CopyResult copy_out(const fs::path& from, const Document& to)
{
    juce::FileInputStream in(to_file(from));
    if (!in.openedOk()) {
        return fail(copy_reason::cant_read);
    }
    auto out = to.write();
    if (out == nullptr) {
        return fail(copy_reason::cant_write_out);
    }
    CopyResult r;
    if (!pump(in, *out, r.bytes)) {
        return fail(copy_reason::cant_write_out);
    }
    r.ok = true;
    r.path = from;
    return r;
}

CopyResult copy_files_out(const std::vector<fs::path>& files, const fs::path& base, const Document& to)
{
    if (files.empty()) {
        return fail(copy_reason::nothing_to_copy);
    }
    // The picked folder's subfolders made or found so far, by their path.
    std::map<fs::path, std::unique_ptr<Document>> folders;
    const auto folder_for = [&](const fs::path& rel_dir) -> const Document* {
        const Document* parent = &to;
        fs::path so_far;
        for (const auto& part : rel_dir) {
            so_far /= part;
            if (auto it = folders.find(so_far); it != folders.end()) {
                parent = it->second.get();
                continue;
            }
            const std::string name = utf8(juce::String(part.wstring().c_str()));
            std::unique_ptr<Document> found;
            for (auto& child : parent->children()) {
                if (child->is_folder() && child->name() == name) {
                    found = std::move(child);
                    break;
                }
            }
            if (found == nullptr) {
                found = parent->create_folder(name);
            }
            if (found == nullptr) {
                return nullptr;
            }
            parent = found.get();
            folders.emplace(so_far, std::move(found));
        }
        return parent;
    };
    CopyResult r;
    for (const auto& file : files) {
        fs::path rel = file.lexically_relative(base);
        if (rel.empty() || *rel.begin() == "..") {
            rel = file.filename();
        }
        const Document* dir = folder_for(rel.parent_path());
        if (dir == nullptr) {
            return fail(copy_reason::cant_write_out);
        }
        auto target = dir->create_file(utf8(juce::String(rel.filename().wstring().c_str())));
        if (target == nullptr) {
            return fail(copy_reason::cant_write_out);
        }
        const CopyResult one = copy_out(file, *target);
        if (!one) {
            return one;
        }
        r.bytes += one.bytes;
        r.files.push_back(file);
    }
    r.ok = true;
    return r;
}

} // namespace pun::platform
