// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// GET VOICES... through a window (issue #394, ADR 0416), with VOICES packs
// made here and an index in a temp folder (never the network): the list read
// off the message thread, STARTER first, the disclaimer; GET downloads and
// installs on a thread of its own (the key shows it, the voices are listed
// again at once, the message slot says it), the row then INSTALLED; a damaged
// download refused and said; CANCEL stops one and leaves nothing; one
// download at a time; pages; an unreachable index says so in one line. The
// INSTRUMENTS tab's GET VOICES... and the VOICE list's open it.

#include "GetVoices.h"
#include "SoundPicker.h"
#include "FactorySounds.h"

#include "support/headless_window.hpp"
#include "support/pump_messages.hpp"
#include "support/temp_path.hpp"

#include <pun/engine/engine.hpp>
#include <pun/platform/voice_downloads.hpp>
#include <pun/platform/voice_pack.hpp>
#include <pun/ui/get_voices.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
namespace pf = pun::platform;
namespace u = pun::ui;
using pun::app::GetVoicesPanel;

namespace {

struct TempDir {
    fs::path dir = pun::test::unique_temp_path("get-voices-ui");
    TempDir() { fs::create_directories(dir); }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

void write_file(const fs::path& file, const std::string& bytes)
{
    std::ofstream out(file, std::ios::binary);
    out << bytes;
}

std::string read_file(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::string utf8(const fs::path& p)
{
    const auto s = p.u8string();
    return std::string(s.begin(), s.end());
}

const std::string tiny_model("\x08\x08\x3a\x02\x0a\x00", 6);
const std::string tiny_config = R"({
  "audio": {"sample_rate": 16000, "quality": "low"},
  "espeak": {"voice": "en-us"},
  "inference": {"noise_scale": 0.5, "length_scale": 1.0, "noise_w": 0.7},
  "phoneme_type": "espeak",
  "phoneme_id_map": {"_": [0], "^": [1], "$": [2], " ": [3], "a": [14]},
  "num_symbols": 256,
  "num_speakers": 1,
  "speaker_id_map": {},
  "dataset": "tiny_test"
})";

// A VOICES pack of two tiny voices, its bytes.
std::string make_pack(const fs::path& dir, const std::string& name)
{
    const fs::path src = dir / ("src-" + std::to_string(std::hash<std::string>{}(name)));
    fs::create_directories(src);
    pf::VoicePackInfo info;
    info.name = name;
    info.version = "1.0.0";
    std::vector<fs::path> models;
    for (const char* stem_c : {"en_US-one-medium", "en_US-two-medium"}) {
        const std::string stem = stem_c;
        write_file(src / (stem + ".onnx"), tiny_model);
        write_file(src / (stem + ".onnx.json"), tiny_config);
        models.push_back(src / (stem + ".onnx"));
        pf::PackVoice v;
        v.model = stem + ".onnx";
        v.licence = "public-domain";
        v.source = "https://example.org/" + stem;
        info.voices.push_back(v);
    }
    const fs::path pack = dir / (name + ".punk3pack");
    REQUIRE(pf::VoicePack::write(pack, info, models, {}).ok);
    return read_file(pack);
}

std::string sha256_of(const std::string& bytes)
{
    pf::Sha256 h;
    h.update(bytes.data(), bytes.size());
    return h.hex();
}

struct Entry {
    std::string name;
    std::string bytes;
    bool damaged = false;
};

// index.json in `dir`, the packs beside it (relative URLs).
fs::path write_index(const fs::path& dir, const std::vector<Entry>& entries)
{
    std::string json = R"({"format":1,"packs":[)";
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const auto& e = entries[i];
        const std::string file = "pack" + std::to_string(i) + ".punk3pack";
        write_file(dir / file, e.bytes);
        json += (i > 0 ? "," : "") + std::string(R"({"id":"p)") + std::to_string(i) + R"(","name":")" + e.name +
                R"(","version":"1.0.0","size":)" + std::to_string(e.bytes.size()) + R"(,"sha256":")" +
                (e.damaged ? std::string(64, '0') : sha256_of(e.bytes)) + R"(","url":")" + file +
                R"(","voices":[{"name":"ONE","speakers":1,"status":"FREE","licence":"public-domain"},
                              {"name":"TWO","speakers":1,"status":"NC","licence":"CC-BY-NC-4.0"}]})";
    }
    json += "]}";
    write_file(dir / "index.json", json);
    return dir / "index.json";
}

struct Rig {
    juce::ScopedJuceInitialiser_GUI juce_init;
    TempDir t;
    pun::test::HeadlessWindow window;
    // Issue #445: a download or removal is held at its end (in list_voices,
    // on its thread) until finish_download / finish_removal let it go, so a
    // click's tick can't take it first: the test sees DOWNLOADING / REMOVING
    // however fast the thread is. Declared before the panel, which waits for
    // its jobs when destroyed.
    std::atomic<bool> held{true};
    GetVoicesPanel panel;
    juce::ComponentPeer* peer = nullptr;
    juce::int64 time = juce::Time::currentTimeMillis();
    std::vector<std::pair<juce::String, u::MessageKind>> messages;
    std::vector<std::vector<u::PickItem>> listed;
    std::atomic<int> list_calls{0};

    explicit Rig(int w = 960, int h = 372)
    {
        window.setSize(w, h);
        panel.setBounds(0, 0, w, h);
        window.addChildComponent(panel);
        window.show();
        peer = window.getPeer();
        REQUIRE(peer != nullptr);
        panel.set_voices_folder(t.dir / "voices");
        panel.post_message = [this](const juce::String& text, u::MessageKind kind) { messages.emplace_back(text, kind); };
        panel.list_voices = [this] {
            ++list_calls; // on the download's (or the removal's) thread
            for (int i = 0; i < 20000 && held.load(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return std::vector<u::PickItem>{{"neural/one", "ONE", ""}};
        };
        panel.on_voices_installed = [this](std::vector<u::PickItem> v) { listed.push_back(std::move(v)); };
    }
    ~Rig() { held = false; }
    Rig(const Rig&) = delete;
    Rig& operator=(const Rig&) = delete;

    // The held job let go and taken; the next one held again.
    void finish_download()
    {
        held = false;
        panel.finish_download();
        held = true;
    }
    void finish_removal()
    {
        held = false;
        panel.finish_removal();
        held = true;
    }

    void click(juce::Component& c) { click_at(c, c.getLocalBounds().getCentre()); }
    // Issue #428: a point in it (the bin's halves: cancel left, confirm right).
    void click_at(juce::Component& c, juce::Point<int> point)
    {
        REQUIRE(c.isShowing());
        const auto at = window.getLocalPoint(&c, point).toFloat();
        time += 1000;
        peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, at,
                               juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
                               juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
        peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, at, juce::ModifierKeys(),
                               juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                               time + 30);
        panel.tick();
    }
    bool parts_left() const
    {
        std::error_code ec;
        if (!fs::is_directory(t.dir / "voices", ec)) {
            return false;
        }
        for (const auto& e : fs::directory_iterator(t.dir / "voices")) {
            if (e.path().extension() == ".part") {
                return true;
            }
        }
        return false;
    }
};

// A stream that gives its first piece, then waits for `gate` (a download held
// in the middle).
class HeldStream final : public juce::InputStream {
public:
    HeldStream(std::string bytes, std::shared_ptr<std::atomic<bool>> gate) : bytes_(std::move(bytes)), gate_(std::move(gate)) {}
    juce::int64 getTotalLength() override { return static_cast<juce::int64>(bytes_.size()); }
    bool isExhausted() override { return at_ >= bytes_.size(); }
    int read(void* dest, int n) override
    {
        if (at_ > 0) {
            for (int i = 0; i < 5000 && !gate_->load(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        const std::size_t k = std::min<std::size_t>(at_ == 0 ? 100 : static_cast<std::size_t>(n), bytes_.size() - at_);
        std::memcpy(dest, bytes_.data() + at_, k);
        at_ += k;
        return static_cast<int>(k);
    }
    juce::int64 getPosition() override { return static_cast<juce::int64>(at_); }
    bool setPosition(juce::int64) override { return false; }

private:
    std::string bytes_;
    std::shared_ptr<std::atomic<bool>> gate_;
    std::size_t at_ = 0;
};

} // namespace

TEST_CASE("get voices ui: the list read, STARTER first; GET downloads and installs, the voices listed at once",
          "[ui][voices]")
{
    Rig rig;
    const fs::path server = rig.t.dir / "server";
    fs::create_directories(server);
    const auto index = write_index(server, {{"VOICES ENGLISH", make_pack(rig.t.dir, "VOICES ENGLISH")},
                                            {"VOICES STARTER", make_pack(rig.t.dir, "VOICES STARTER")},
                                            {"VOICES SPANISH", make_pack(rig.t.dir, "VOICES SPANISH"), true}});
    rig.panel.set_index(utf8(index));
    rig.panel.open();
    CHECK(rig.panel.is_open());
    CHECK(rig.panel.isShowing());
    CHECK(rig.panel.listing());
    rig.panel.finish_listing();
    CHECK_FALSE(rig.panel.offline());
    REQUIRE(rig.panel.rows().size() == 3);
    CHECK(rig.panel.rows()[0].name == "VOICES STARTER");
    CHECK(rig.panel.rows()[1].name == "VOICES ENGLISH");
    CHECK(rig.panel.rows()[0].voices == 2);
    CHECK(rig.panel.rows()[0].nc == 1);
    REQUIRE(rig.panel.row_key(0) != nullptr);
    CHECK(rig.panel.row_key(0)->text() == "GET");
    CHECK(rig.panel.row_key(3) == nullptr);
    CHECK_FALSE(rig.panel.cancel_button().isVisible());
    (void)rig.panel.createComponentSnapshot(rig.panel.getLocalBounds()); // it paints

    rig.click(*rig.panel.row_key(0));
    CHECK(rig.panel.downloading());
    CHECK(rig.panel.downloading_pack() == std::optional<std::size_t>(0));
    CHECK(rig.panel.cancel_button().isVisible());
    // A second one waits its turn.
    CHECK_FALSE(rig.panel.get(1));
    CHECK(rig.panel.line() == juce::String(u::get_voices_busy.data()));
    (void)rig.panel.createComponentSnapshot(rig.panel.getLocalBounds());
    rig.finish_download();
    CHECK_FALSE(rig.panel.downloading());
    CHECK(rig.list_calls == 1);
    REQUIRE(rig.listed.size() == 1);
    CHECK(rig.listed[0].front().id == "neural/one");
    REQUIRE_FALSE(rig.messages.empty());
    CHECK(rig.messages.back().first.startsWith("VOICES STARTER"));
    CHECK(rig.messages.back().first.contains("INSTALLED"));
    CHECK(rig.messages.back().second == u::MessageKind::info);
    CHECK(rig.panel.rows()[0].state == u::VoicePackRowState::installed);
    CHECK(rig.panel.row_key(0)->text() == "INSTALLED");
    CHECK(fs::is_directory(rig.t.dir / "voices" / "voices-starter"));
    CHECK_FALSE(rig.parts_left());
    // INSTALLED does nothing more.
    rig.click(*rig.panel.row_key(0));
    CHECK_FALSE(rig.panel.downloading());

    // A damaged download: refused and said, nothing installed.
    rig.click(*rig.panel.row_key(2));
    rig.finish_download();
    CHECK(rig.messages.back().first == "VOICES SPANISH NOT DOWNLOADED: THE DOWNLOAD IS DAMAGED \xc2\xb7 SHA-256");
    CHECK(rig.messages.back().second == u::MessageKind::failure);
    CHECK(rig.panel.line_warns());
    CHECK(rig.panel.rows()[2].state == u::VoicePackRowState::get);
    CHECK_FALSE(rig.parts_left());
    CHECK(rig.listed.size() == 1);

    // Reopened: read again; the installed one stays INSTALLED.
    rig.click(rig.panel.close_button());
    CHECK_FALSE(rig.panel.is_open());
    CHECK_FALSE(rig.panel.isVisible());
    rig.panel.open();
    rig.panel.finish_listing();
    CHECK(rig.panel.rows()[0].state == u::VoicePackRowState::installed);
    CHECK(rig.panel.rows()[1].state == u::VoicePackRowState::get);
}

TEST_CASE("get voices ui: CANCEL stops a download and leaves nothing; it goes on with the panel closed",
          "[ui][voices]")
{
    Rig rig;
    const std::string bytes = make_pack(rig.t.dir, "VOICES STARTER");
    const std::string index = R"({"format":1,"packs":[{"id":"starter","name":"VOICES STARTER","version":"1.0.0","size":)" +
                              std::to_string(bytes.size()) + R"(,"sha256":")" + sha256_of(bytes) +
                              R"(","url":"https://dl.example.org/voices/starter.punk3pack","voices":[]}]})";
    auto gate = std::make_shared<std::atomic<bool>>(false);
    rig.panel.opener = [&, gate](const std::string& where, std::string& error) -> std::unique_ptr<juce::InputStream> {
        if (where.ends_with("index.json")) {
            return std::make_unique<juce::MemoryInputStream>(index.data(), index.size(), true);
        }
        if (where.ends_with("starter.punk3pack")) {
            return std::make_unique<HeldStream>(bytes, gate);
        }
        error = "HTTP 404";
        return nullptr;
    };
    rig.panel.set_index("https://dl.example.org/voices/index.json");
    rig.panel.open();
    rig.panel.finish_listing();
    REQUIRE(rig.panel.rows().size() == 1);
    REQUIRE(rig.panel.get(0));
    // Its first piece came: the key and the line say how far.
    REQUIRE(pun::test::pump_messages_until(
        [&] {
            rig.panel.tick();
            return rig.panel.line().startsWith("DOWNLOADING VOICES STARTER") && rig.panel.line().contains(" 100 BYTES OF");
        },
        std::chrono::seconds(5)));
    CHECK(rig.panel.row_key(0)->text().endsWith("%"));
    CHECK(rig.panel.row_key(0)->selected());
    rig.click(rig.panel.cancel_button());
    gate->store(true);
    rig.finish_download();
    CHECK(rig.messages.back().first == "VOICES STARTER: DOWNLOAD CANCELLED");
    CHECK(rig.messages.back().second == u::MessageKind::info);
    CHECK_FALSE(rig.parts_left());
    CHECK(pf::installed_voice_packs(rig.t.dir / "voices").empty());
    CHECK(rig.listed.empty());

    // Closed while it downloads: it goes on, and its end is said.
    gate->store(true);
    rig.held = false; // its end taken by a tick, as in the app
    REQUIRE(rig.panel.get(0));
    rig.panel.close();
    REQUIRE(pun::test::pump_messages_until(
        [&] {
            rig.panel.tick(false);
            return !rig.panel.downloading();
        },
        std::chrono::seconds(10)));
    CHECK(rig.messages.back().first.contains("INSTALLED"));
    CHECK(rig.listed.size() == 1);
}

TEST_CASE("get voices ui: an unreachable index says so in one line; many packs page", "[ui][voices]")
{
    {
        Rig rig;
        rig.panel.set_index(utf8(rig.t.dir / "nowhere" / "index.json"));
        rig.panel.open();
        rig.panel.finish_listing();
        CHECK(rig.panel.offline());
        CHECK(rig.panel.rows().empty());
        CHECK(rig.panel.row_key(0) == nullptr);
        (void)rig.panel.createComponentSnapshot(rig.panel.getLocalBounds());
        rig.panel.tick(false); // the SOUND block gone: it closes
        CHECK_FALSE(rig.panel.is_open());
    }
    {
        Rig rig;
        const std::string bytes = make_pack(rig.t.dir, "VOICES X");
        std::vector<Entry> entries;
        for (const char* lang : {"ARABIC", "CATALAN", "CZECH", "DANISH", "DUTCH", "ENGLISH", "FINNISH", "FRENCH",
                                 "GERMAN", "GREEK"}) {
            entries.push_back({std::string("VOICES ") + lang, bytes});
        }
        const fs::path server = rig.t.dir / "server";
        fs::create_directories(server);
        rig.panel.set_index(utf8(write_index(server, entries)));
        rig.panel.open();
        rig.panel.finish_listing();
        REQUIRE(rig.panel.rows().size() == 10);
        CHECK(rig.panel.pages() == 3);
        CHECK(rig.panel.up_button().isVisible());
        CHECK(rig.panel.up_button().unavailable());
        rig.click(rig.panel.down_button());
        CHECK(rig.panel.page() == 1);
        REQUIRE(rig.panel.row_key(0) != nullptr);
        rig.click(rig.panel.down_button());
        rig.click(rig.panel.down_button());
        CHECK(rig.panel.page() == 2);
        CHECK(rig.panel.row_key(1) != nullptr);
        CHECK(rig.panel.row_key(2) == nullptr);
        // GET on the second page downloads the pack shown there.
        rig.click(*rig.panel.row_key(0));
        CHECK(rig.panel.downloading_pack() == std::optional<std::size_t>(8));
        rig.finish_download();
    }
}

TEST_CASE("get voices ui: the INSTRUMENTS tab's GET VOICES... asks for the list", "[ui][voices][instruments]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    TempDir t;
    pun::engine::Engine engine;
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    (void)model.update(0.0);
    pun::test::HeadlessWindow window;
    pun::app::SoundPickerPanel picker(model);
    picker.set_library(&pun::app::factory_sounds());
    picker.set_packs_folder(t.dir);
    int asked = 0;
    picker.on_get_voices = [&] { ++asked; };
    window.setSize(960, 372);
    picker.setBounds(0, 0, 960, 372);
    window.addChildComponent(picker);
    window.show();
    auto* peer = window.getPeer();
    REQUIRE(peer != nullptr);
    juce::int64 time = juce::Time::currentTimeMillis();
    const auto tap_at = [&](juce::Point<int> local) {
        const auto p = window.getLocalPoint(&picker, local).toFloat();
        time += 1000;
        peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, p,
                               juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
                               juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation, time);
        peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, p, juce::ModifierKeys(),
                               juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                               time + 30);
    };
    picker.open(0, "", "TRACK 01");
    picker.finish_pack_listing();
    CHECK(picker.button_bounds(pun::app::SoundPickerPanel::Button::get_voices).isEmpty()); // not on this tab
    picker.show_instruments();
    const auto r = picker.button_bounds(pun::app::SoundPickerPanel::Button::get_voices);
    REQUIRE_FALSE(r.isEmpty());
    CHECK(r.getRight() < picker.button_bounds(pun::app::SoundPickerPanel::Button::install_pack).getX());
    (void)picker.createComponentSnapshot(picker.getLocalBounds()); // it paints
    tap_at(r.getCentre());
    CHECK(asked == 1);
    // Learning: the next control binds to it.
    u::LearnSession learn;
    picker.set_learn(&learn);
    learn.start();
    tap_at(r.getCentre());
    CHECK(learn.target() == "sound_sounds_get_voices");
    CHECK(asked == 1);
    learn.stop();
}

TEST_CASE("get voices ui: REMOVE is the bin right of INSTALLED: the line asks, confirm to the trash; the voices listed "
          "again",
          "[ui][voices]")
{
    // Issue #426 (ADR 0451); the bin, issue #428 (ADR 0453).
    Rig rig;
    const fs::path server = rig.t.dir / "server";
    fs::create_directories(server);
    const auto index = write_index(server, {{"VOICES STARTER", make_pack(rig.t.dir, "VOICES STARTER")},
                                            {"VOICES ENGLISH", make_pack(rig.t.dir, "VOICES ENGLISH")}});
    std::vector<fs::path> trashed;
    const fs::path trash_can = rig.t.dir / "trash"; // never the system's recycle bin in a test
    rig.panel.trash = [&trashed, trash_can](const fs::path& folder) {
        trashed.push_back(folder); // on the removal's thread; read after it is taken
        fs::create_directories(trash_can);
        std::error_code ec;
        fs::rename(folder, trash_can / folder.filename(), ec);
        return !ec;
    };
    std::vector<fs::path> released;
    rig.panel.release_voices = [&released](const fs::path& folder) { released.push_back(folder); };
    rig.panel.set_index(utf8(index));
    rig.panel.open();
    rig.panel.finish_listing();
    REQUIRE(rig.panel.rows().size() == 2);
    // Nothing installed: no bin.
    CHECK(rig.panel.remove_bin(0) == nullptr);
    CHECK(rig.panel.remove_bin(1) == nullptr);
    REQUIRE(rig.panel.get(0));
    // Not offered on the row downloading or installing.
    CHECK(rig.panel.remove_bin(0) == nullptr);
    CHECK_FALSE(rig.panel.ask_remove(0));
    CHECK_FALSE(rig.panel.remove(0));
    rig.finish_download();
    REQUIRE(rig.panel.rows()[0].state == u::VoicePackRowState::installed);
    REQUIRE(rig.listed.size() == 1);
    const fs::path folder = rig.t.dir / "voices" / "voices-starter";
    REQUIRE(fs::is_directory(folder));

    // The bin right of INSTALLED, at the row's right; the row to GET has none,
    // its key in the same column.
    auto* bin = rig.panel.remove_bin(0);
    REQUIRE(bin != nullptr);
    CHECK(bin->state() == pun::ui::TwoStepDelete::State::bin);
    CHECK(rig.panel.row_key(0)->getRight() < bin->getX());
    CHECK(bin->getRight() == rig.panel.row_bounds(0).getRight());
    CHECK(bin->getWidth() == u::get_voices::bin_w);
    CHECK_FALSE(bin->dim());
    CHECK(rig.panel.remove_bin(1) == nullptr);
    CHECK(rig.panel.row_key(1)->getX() == rig.panel.row_key(0)->getX());
    (void)rig.panel.createComponentSnapshot(rig.panel.getLocalBounds()); // it paints

    const auto left_half = [](juce::Component& c) { return juce::Point<int>(c.getWidth() / 4, c.getHeight() / 2); };
    const auto right_half = [](juce::Component& c) {
        return juce::Point<int>(c.getWidth() * 3 / 4, c.getHeight() / 2);
    };
    const juce::String question =
        "REMOVE VOICES STARTER: 2 VOICES, " + juce::String(u::download_size_text(rig.panel.rows()[0].size)) + "?";

    // The first tap arms it and the line asks; cancel: the bin again, the
    // line clear, nothing removed.
    rig.click_at(*bin, left_half(*bin));
    CHECK(bin->state() == pun::ui::TwoStepDelete::State::armed);
    CHECK(rig.panel.asking_pack() == std::optional<std::size_t>(0));
    CHECK(rig.panel.line() == question);
    (void)rig.panel.createComponentSnapshot(rig.panel.getLocalBounds()); // armed, it paints
    rig.click_at(*bin, left_half(*bin));
    CHECK(bin->state() == pun::ui::TwoStepDelete::State::bin);
    CHECK_FALSE(rig.panel.asking_pack().has_value());
    CHECK(rig.panel.line().isEmpty());
    CHECK_FALSE(rig.panel.removing());
    CHECK(fs::is_directory(folder));

    // While a download runs the bin is dim and stays the bin: one thing at a time.
    REQUIRE(rig.panel.get(1));
    CHECK(rig.panel.remove_bin(1) == nullptr);
    REQUIRE(rig.panel.remove_bin(0) == bin);
    CHECK(bin->dim());
    rig.click_at(*bin, left_half(*bin));
    CHECK(bin->state() == pun::ui::TwoStepDelete::State::bin);
    CHECK_FALSE(rig.panel.asking_pack().has_value());
    CHECK_FALSE(rig.panel.ask_remove(0)); // the line says why (the click's tick shows the progress again)
    CHECK(rig.panel.line() == juce::String(u::get_voices_wait.data()));
    CHECK(rig.panel.line_warns());
    CHECK_FALSE(rig.panel.remove(0));
    rig.finish_download();
    REQUIRE(rig.listed.size() == 2);
    REQUIRE(rig.panel.rows()[1].state == u::VoicePackRowState::installed);
    CHECK_FALSE(bin->dim());

    // Armed on one row, a tap on the other's bin asks about that one; the
    // first goes back to the bin.
    auto* bin1 = rig.panel.remove_bin(1);
    REQUIRE(bin1 != nullptr);
    rig.click_at(*bin, left_half(*bin));
    rig.click_at(*bin1, left_half(*bin1));
    CHECK(rig.panel.asking_pack() == std::optional<std::size_t>(1));
    CHECK(bin->state() == pun::ui::TwoStepDelete::State::bin);
    CHECK(bin1->state() == pun::ui::TwoStepDelete::State::armed);
    rig.click_at(*bin1, left_half(*bin1)); // cancelled
    CHECK(rig.panel.line().isEmpty());

    // Armed, then confirmed: removed, to the trash, on its own thread; the
    // row says REMOVING, its bin hidden.
    rig.click_at(*bin, left_half(*bin));
    REQUIRE(bin->state() == pun::ui::TwoStepDelete::State::armed);
    rig.click_at(*bin, right_half(*bin));
    CHECK(rig.panel.removing());
    CHECK(rig.panel.removing_pack() == std::optional<std::size_t>(0));
    CHECK_FALSE(rig.panel.asking_pack().has_value());
    CHECK(rig.panel.row_key(0)->text() == "REMOVING");
    CHECK(rig.panel.line() == "REMOVING VOICES STARTER");
    CHECK(rig.panel.remove_bin(0) == nullptr);
    REQUIRE(rig.panel.remove_bin(1) != nullptr);
    CHECK(rig.panel.remove_bin(1)->dim());
    CHECK_FALSE(rig.panel.get(1)); // one thing at a time
    rig.finish_removal();
    CHECK_FALSE(rig.panel.removing());
    CHECK(trashed == std::vector<fs::path>{folder});
    CHECK(released == std::vector<fs::path>{folder}); // a voice of it kept in memory let go of
    CHECK_FALSE(fs::exists(folder));
    CHECK(fs::is_directory(trash_can / "voices-starter"));
    REQUIRE_FALSE(rig.messages.empty());
    CHECK(rig.messages.back().first == "VOICES STARTER REMOVED");
    CHECK(rig.messages.back().second == u::MessageKind::info);
    CHECK(rig.panel.line() == "VOICES STARTER REMOVED");
    // The VOICE list listed again at once; the row is GET again, no bin.
    CHECK(rig.listed.size() == 3);
    CHECK(rig.list_calls == 3);
    CHECK(rig.panel.rows()[0].state == u::VoicePackRowState::get);
    CHECK(rig.panel.row_key(0)->text() == "GET");
    CHECK(rig.panel.remove_bin(0) == nullptr);
    // The other pack as it was.
    CHECK(rig.panel.rows()[1].state == u::VoicePackRowState::installed);
    CHECK(fs::is_directory(rig.t.dir / "voices" / "voices-english"));
    const auto left = pf::installed_voice_packs(rig.t.dir / "voices");
    REQUIRE(left.size() == 1);
    CHECK(left[0].info.name == "VOICES ENGLISH");

    // No trash: deleted.
    rig.panel.trash = [](const fs::path&) { return false; };
    REQUIRE(rig.panel.ask_remove(1));
    REQUIRE(rig.panel.remove(1));
    rig.finish_removal();
    CHECK(rig.messages.back().first == "VOICES ENGLISH REMOVED");
    CHECK_FALSE(fs::exists(rig.t.dir / "voices" / "voices-english"));
    CHECK(pf::installed_voice_packs(rig.t.dir / "voices").empty());
    CHECK(rig.listed.size() == 4);
}
