// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Files through Android's picker (issue #274, ADR 0320), off the device: a
// picked document copied into the app's storage (by name, the same file
// reused, another one numbered), a picked folder copied in with the files a
// flow keeps, a local file copied out to a picked document and an export's
// files to a picked folder. The documents are local files, or an in-memory
// stand-in for Android's (a name without a path, bytes through streams).
// Platform test.

#include "support/temp_path.hpp"

#include <pun/platform/document_copy.hpp>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using pun::platform::copy_files_out;
using pun::platform::copy_in;
using pun::platform::copy_name;
using pun::platform::copy_out;
using pun::platform::copy_tree_in;
using pun::platform::Document;

namespace {

juce::File file_of(const fs::path& p)
{
    return juce::File(juce::String(p.wstring().c_str()));
}

void write(const fs::path& p, const std::string& bytes)
{
    const auto f = file_of(p);
    REQUIRE(f.getParentDirectory().createDirectory().wasOk());
    REQUIRE(f.replaceWithData(bytes.data(), bytes.size()));
}

std::string read(const fs::path& p)
{
    juce::MemoryBlock mb;
    REQUIRE(file_of(p).loadFileAsData(mb));
    return mb.toString().toStdString();
}

// A document as Android's picker gives one: a display name, no path, bytes
// through streams; a folder's children in memory. What is written to it
// lands in `written`.
class MemoryDocument final : public Document {
public:
    MemoryDocument(std::string name, std::string bytes) : name_(std::move(name)), bytes_(std::move(bytes)) {}
    MemoryDocument(std::string name, std::vector<std::shared_ptr<MemoryDocument>> children)
        : name_(std::move(name)), folder_(true), children_(std::move(children))
    {
    }

    [[nodiscard]] std::string name() const override { return name_; }
    [[nodiscard]] bool is_folder() const override { return folder_; }
    [[nodiscard]] std::vector<std::unique_ptr<Document>> children() const override
    {
        std::vector<std::unique_ptr<Document>> out;
        for (const auto& c : children_) {
            out.push_back(std::make_unique<Alias>(c));
        }
        return out;
    }
    [[nodiscard]] std::unique_ptr<juce::InputStream> read() const override
    {
        if (unreadable) {
            return nullptr;
        }
        return std::make_unique<juce::MemoryInputStream>(bytes_.data(), bytes_.size(), true);
    }
    [[nodiscard]] std::unique_ptr<juce::OutputStream> write() const override
    {
        written->reset();
        return std::make_unique<juce::MemoryOutputStream>(*written, false);
    }
    [[nodiscard]] std::unique_ptr<Document> create_file(const std::string& name) const override
    {
        auto child = std::make_shared<MemoryDocument>(name, std::string());
        children_.push_back(child);
        return std::make_unique<Alias>(child);
    }
    [[nodiscard]] std::unique_ptr<Document> create_folder(const std::string& name) const override
    {
        auto child = std::make_shared<MemoryDocument>(name, std::vector<std::shared_ptr<MemoryDocument>>{});
        children_.push_back(child);
        return std::make_unique<Alias>(child);
    }

    std::shared_ptr<juce::MemoryBlock> written = std::make_shared<juce::MemoryBlock>();
    bool unreadable = false;

    [[nodiscard]] const MemoryDocument* child(const std::string& name) const
    {
        for (const auto& c : children_) {
            if (c->name_ == name) {
                return c.get();
            }
        }
        return nullptr;
    }
    [[nodiscard]] std::size_t child_count() const { return children_.size(); }

private:
    // A child handed out (the tree keeps it).
    class Alias final : public Document {
    public:
        explicit Alias(std::shared_ptr<MemoryDocument> d) : d_(std::move(d)) {}
        [[nodiscard]] std::string name() const override { return d_->name(); }
        [[nodiscard]] bool is_folder() const override { return d_->is_folder(); }
        [[nodiscard]] std::vector<std::unique_ptr<Document>> children() const override { return d_->children(); }
        [[nodiscard]] std::unique_ptr<juce::InputStream> read() const override { return d_->read(); }
        [[nodiscard]] std::unique_ptr<juce::OutputStream> write() const override { return d_->write(); }
        [[nodiscard]] std::unique_ptr<Document> create_file(const std::string& n) const override { return d_->create_file(n); }
        [[nodiscard]] std::unique_ptr<Document> create_folder(const std::string& n) const override
        {
            return d_->create_folder(n);
        }

    private:
        std::shared_ptr<MemoryDocument> d_;
    };

    std::string name_;
    std::string bytes_;
    bool folder_ = false;
    mutable std::vector<std::shared_ptr<MemoryDocument>> children_; // create_* add to it
};

struct TempDir {
    fs::path path = pun::test::unique_temp_path("pun-docs");
    TempDir() { fs::create_directories(path); }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

} // namespace

TEST_CASE("a picked document is copied in under its name, the same file once", "[platform][picker]")
{
    TempDir dir;
    const fs::path imports = dir.path / "imports"; // made on first use
    const MemoryDocument kick("Kick 01.wav", "RIFF-kick");
    const auto a = copy_in(kick, imports);
    REQUIRE(a);
    CHECK(a.path == imports / "Kick 01.wav");
    CHECK(read(a.path) == "RIFF-kick");
    CHECK(a.bytes == 9);

    // The same file again: its copy, not a second one.
    const auto again = copy_in(kick, imports);
    REQUIRE(again);
    CHECK(again.path == a.path);

    // Another file of the same name: numbered; the first one stays.
    const MemoryDocument other("Kick 01.wav", "RIFF-other");
    const auto b = copy_in(other, imports);
    REQUIRE(b);
    CHECK(b.path == imports / "Kick 01 (2).wav");
    CHECK(read(b.path) == "RIFF-other");
    CHECK(read(a.path) == "RIFF-kick");

    // No temporary files left behind.
    std::size_t files = 0;
    for ([[maybe_unused]] const auto& e : fs::directory_iterator(imports)) {
        ++files;
    }
    CHECK(files == 2);
}

TEST_CASE("a local file is a document too (the desktop's chooser, file URLs)", "[platform][picker]")
{
    TempDir dir;
    write(dir.path / "src" / "pad.flac", "fLaC-pad");
    const auto doc = pun::platform::picked_document(juce::URL(file_of(dir.path / "src" / "pad.flac")));
    REQUIRE(doc != nullptr);
    CHECK(doc->name() == "pad.flac");
    CHECK_FALSE(doc->is_folder());
    const auto r = copy_in(*doc, dir.path / "imports");
    REQUIRE(r);
    CHECK(read(r.path) == "fLaC-pad");
    // Off Android, a URL that isn't a file's is no document.
    CHECK(pun::platform::picked_document(juce::URL("content://com.android.providers/document/1")) == nullptr);
    CHECK(pun::platform::picked_document(juce::URL()) == nullptr);
}

TEST_CASE("a document that can't be read is refused with its reason", "[platform][picker]")
{
    TempDir dir;
    MemoryDocument doc("gone.wav", "x");
    doc.unreadable = true;
    const auto r = copy_in(doc, dir.path);
    CHECK_FALSE(r);
    CHECK(r.reason == pun::platform::copy_reason::cant_read);
}

TEST_CASE("a copy's name: the last part, no characters a file can't have", "[platform][picker]")
{
    CHECK(copy_name("Grand Piano.sfz") == "Grand Piano.sfz");
    CHECK(copy_name("primary:Music/kits/snare.wav") == "snare.wav");
    CHECK(copy_name("a\\b\\c.wav") == "c.wav");
    CHECK(copy_name("what?<now>.wav") == "what__now_.wav");
    CHECK(copy_name("..hidden") == "hidden");
    CHECK(copy_name("trailing. ") == "trailing");
    CHECK(copy_name("") == "picked");
    CHECK(copy_name("...") == "picked");
    const std::string long_name = std::string(200, 'x') + ".wav";
    const std::string cut = copy_name(long_name);
    CHECK(cut.size() == 120);
    CHECK(cut.substr(cut.size() - 4) == ".wav");
    CHECK(copy_name("ü" + std::string(150, 'y')).size() <= 120);
}

TEST_CASE("a picked folder is copied in with the files the flow keeps", "[platform][picker]")
{
    TempDir dir;
    // An SFZ instrument: the preset, its samples in a subfolder, and things
    // an import doesn't need.
    std::vector<std::shared_ptr<MemoryDocument>> samples{
        std::make_shared<MemoryDocument>("C4.wav", "RIFF-c4"),
        std::make_shared<MemoryDocument>("D4.wav", "RIFF-d4"),
        std::make_shared<MemoryDocument>("notes.pdf", "%PDF"),
    };
    std::vector<std::shared_ptr<MemoryDocument>> top{
        std::make_shared<MemoryDocument>("Grand.sfz", "<region> sample=samples/C4.wav"),
        std::make_shared<MemoryDocument>("cover.png", "PNG"),
        std::make_shared<MemoryDocument>("samples", samples),
    };
    const MemoryDocument tree("Grand Piano", top);
    const auto keep = [](std::string_view name) {
        const auto ext = fs::path(std::string(name)).extension();
        return ext == ".sfz" || ext == ".wav";
    };
    const auto r = copy_tree_in(tree, dir.path / "imports", keep);
    REQUIRE(r);
    const fs::path root = dir.path / "imports" / "Grand Piano";
    CHECK(r.path == root);
    REQUIRE(r.files.size() == 3);
    CHECK(read(root / "Grand.sfz") == "<region> sample=samples/C4.wav");
    CHECK(read(root / "samples" / "C4.wav") == "RIFF-c4");
    CHECK(read(root / "samples" / "D4.wav") == "RIFF-d4");
    CHECK_FALSE(fs::exists(root / "cover.png"));
    CHECK_FALSE(fs::exists(root / "samples" / "notes.pdf"));

    // Copied again: the same files replaced, no numbered copies.
    const auto again = copy_tree_in(tree, dir.path / "imports", keep);
    REQUIRE(again);
    CHECK(again.path == root);
    CHECK(again.files == r.files);

    // A file isn't a folder; a folder with nothing kept is nothing to copy.
    const MemoryDocument file("x.sfz", "");
    CHECK(copy_tree_in(file, dir.path, keep).reason == pun::platform::copy_reason::not_a_folder);
    const MemoryDocument empty("Empty", std::vector<std::shared_ptr<MemoryDocument>>{
                                            std::make_shared<MemoryDocument>("readme.txt", "hi")});
    CHECK(copy_tree_in(empty, dir.path, keep).reason == pun::platform::copy_reason::nothing_to_copy);
}

TEST_CASE("a local folder is copied in through the same path", "[platform][picker]")
{
    TempDir dir;
    write(dir.path / "kit" / "a.wav", "A");
    write(dir.path / "kit" / "sub" / "b.wav", "B");
    const auto doc = pun::platform::local_document(file_of(dir.path / "kit"));
    const auto r = copy_tree_in(*doc, dir.path / "imports", [](std::string_view) { return true; });
    REQUIRE(r);
    CHECK(read(dir.path / "imports" / "kit" / "sub" / "b.wav") == "B");
    CHECK(r.files.size() == 2);
}

TEST_CASE("SAVE AS: the set written locally is copied out to the picked document", "[platform][picker]")
{
    TempDir dir;
    write(dir.path / "sets" / "live.punk3", "PK-set-v1");
    const MemoryDocument created("live.punk3", std::string());
    const auto r = copy_out(dir.path / "sets" / "live.punk3", created);
    REQUIRE(r);
    CHECK(created.written->toString() == "PK-set-v1");
    // A later SAVE replaces what was there.
    write(dir.path / "sets" / "live.punk3", "PK-v2");
    REQUIRE(copy_out(dir.path / "sets" / "live.punk3", created));
    CHECK(created.written->toString() == "PK-v2");
    // A local document's old contents go too.
    write(dir.path / "out" / "copy.punk3", "a much longer old content");
    const auto local = pun::platform::local_document(file_of(dir.path / "out" / "copy.punk3"));
    REQUIRE(copy_out(dir.path / "sets" / "live.punk3", *local));
    CHECK(read(dir.path / "out" / "copy.punk3") == "PK-v2");
    // Nothing to read: refused.
    CHECK(copy_out(dir.path / "missing.punk3", created).reason == pun::platform::copy_reason::cant_read);
}

TEST_CASE("EXPORT: the mix and its stems are copied out to the picked folder", "[platform][picker]")
{
    TempDir dir;
    const fs::path exports = dir.path / "exports";
    write(exports / "live 2026-12-03 2100.wav", "MIX");
    write(exports / "live 2026-12-03 2100 stems" / "01 KICK.wav", "KICK");
    write(exports / "live 2026-12-03 2100 stems" / "02 PAD.wav", "PAD");
    const std::vector<fs::path> files{exports / "live 2026-12-03 2100.wav",
                                      exports / "live 2026-12-03 2100 stems" / "01 KICK.wav",
                                      exports / "live 2026-12-03 2100 stems" / "02 PAD.wav"};
    SECTION("an Android folder")
    {
        const MemoryDocument picked("Music", std::vector<std::shared_ptr<MemoryDocument>>{});
        const auto r = copy_files_out(files, exports, picked);
        REQUIRE(r);
        CHECK(r.files.size() == 3);
        REQUIRE(picked.child("live 2026-12-03 2100.wav") != nullptr);
        CHECK(picked.child("live 2026-12-03 2100.wav")->written->toString() == "MIX");
        const auto* stems = picked.child("live 2026-12-03 2100 stems");
        REQUIRE(stems != nullptr);
        CHECK(stems->child_count() == 2); // one folder for both stems
        CHECK(stems->child("02 PAD.wav")->written->toString() == "PAD");
    }
    SECTION("a local folder")
    {
        const auto picked = pun::platform::local_document(file_of(dir.path / "picked"));
        REQUIRE(file_of(dir.path / "picked").createDirectory().wasOk());
        REQUIRE(copy_files_out(files, exports, *picked));
        CHECK(read(dir.path / "picked" / "live 2026-12-03 2100.wav") == "MIX");
        CHECK(read(dir.path / "picked" / "live 2026-12-03 2100 stems" / "01 KICK.wav") == "KICK");
        // Again: the stems folder is reused; the files get new names (as
        // Android's providers do), nothing is overwritten.
        REQUIRE(copy_files_out(files, exports, *picked));
        CHECK(read(dir.path / "picked" / "live 2026-12-03 2100 (2).wav") == "MIX");
        CHECK(read(dir.path / "picked" / "live 2026-12-03 2100 stems" / "01 KICK (2).wav") == "KICK");
        CHECK_FALSE(fs::exists(dir.path / "picked" / "live 2026-12-03 2100 stems (2)"));
    }
    CHECK(copy_files_out({}, exports, *pun::platform::local_document(file_of(dir.path))).reason ==
          pun::platform::copy_reason::nothing_to_copy);
}

TEST_CASE("new documents get the MIME type their providers keep the extension for", "[platform][picker]")
{
    CHECK(pun::platform::mime_type_for("01 KICK.wav") == "audio/x-wav");
    CHECK(pun::platform::mime_type_for("mix.FLAC") == "audio/flac");
    CHECK(pun::platform::mime_type_for("visuals.gif") == "image/gif");
    CHECK(pun::platform::mime_type_for("live.punk3") == "application/octet-stream");
    CHECK(pun::platform::mime_type_for("no-extension") == "application/octet-stream");
}
