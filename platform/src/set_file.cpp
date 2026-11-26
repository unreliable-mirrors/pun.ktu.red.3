#include <pun/platform/set_file.hpp>

#include <juce_core/juce_core.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <system_error>
#include <utility>
#include <vector>

namespace pun::platform {

namespace fs = std::filesystem;

namespace {

constexpr const char* set_json_name = "set.json";
constexpr const char* samples_folder = "samples/";
constexpr int json_compression = 6; // set.json is deflated; the WAVs are stored (0)

juce::File to_juce(const fs::path& path) { return juce::File(juce::String(path.wstring().c_str())); }

SetReadResult failed_read(std::string_view reason)
{
    SetReadResult r;
    r.reason = std::string(reason);
    return r;
}

SetWriteResult failed_write(std::string_view reason)
{
    SetWriteResult r;
    r.reason = std::string(reason);
    return r;
}

bool is_number(const juce::var& v) { return v.isInt() || v.isInt64() || v.isDouble(); }

// A field of `object`, or `fallback` when missing or not a number.
double number_or(const juce::var& object, const char* name, double fallback)
{
    const juce::var& v = object[name];
    if (!is_number(v)) {
        return fallback;
    }
    const double d = static_cast<double>(v);
    return std::isnan(d) ? fallback : d;
}

// A whole number field, pulled into [0, 1e6] before the domain clamps it.
std::uint32_t count_or(const juce::var& object, const char* name, std::uint32_t fallback)
{
    const double d = number_or(object, name, static_cast<double>(fallback));
    return static_cast<std::uint32_t>(std::clamp(std::round(d), 0.0, 1.0e6));
}

// A section: the object under `name`, or a void var (every field defaults).
juce::var section(const juce::var& root, const char* name)
{
    const juce::var& v = root[name];
    return v.isObject() ? v : juce::var();
}

// ---- transport -------------------------------------------------------------

juce::var transport_to_json(const engine::SetTransport& t)
{
    auto* o = new juce::DynamicObject();
    o->setProperty("tempo_bpm", t.tempo_bpm);
    o->setProperty("beats_per_bar", static_cast<int>(t.beats_per_bar));
    o->setProperty("beat_unit", static_cast<int>(t.beat_unit));
    return juce::var(o);
}

void transport_from_json(const juce::var& o, engine::SetTransport& t)
{
    if (!o.isObject()) {
        return;
    }
    t.tempo_bpm = number_or(o, "tempo_bpm", t.tempo_bpm);
    t.beats_per_bar = count_or(o, "beats_per_bar", t.beats_per_bar);
    t.beat_unit = count_or(o, "beat_unit", t.beat_unit);
}

// ---- samples (issue #136 fills these) ----------------------------------------

struct SampleEntry {
    juce::String name; // under samples/, e.g. "0001.wav"
    juce::MemoryBlock data;
};

// Each sound's audio as a WAV, once per sample. None yet.
std::vector<SampleEntry> collect_samples(const engine::SetState& /*state*/) { return {}; }

// Reads the samples set.json names into `state`. Nothing to read yet; a
// failure (a missing sample) will come back as a reason.
std::string read_samples(juce::ZipFile& /*zip*/, engine::SetState& /*state*/) { return {}; }

} // namespace

std::string SetFile::to_json(const engine::SetState& state)
{
    auto* root = new juce::DynamicObject();
    const juce::var keep(root);
    root->setProperty("format", engine::set_format);
    root->setProperty("app", "pun.ktu.red.3");
    root->setProperty("transport", transport_to_json(state.transport));
    return juce::JSON::toString(keep, false, 17).toStdString();
}

SetReadResult SetFile::from_json(std::string_view json)
{
    try {
        juce::var root;
        const auto text = juce::String::fromUTF8(json.data(), static_cast<int>(json.size()));
        if (juce::JSON::parse(text, root).failed() || !root.isObject()) {
            return failed_read(set_reason::broken_json);
        }
        const juce::var& format = root["format"];
        if (!is_number(format)) {
            return failed_read(set_reason::broken_json);
        }
        const double f = static_cast<double>(format);
        if (f > static_cast<double>(engine::set_format)) {
            return failed_read(set_reason::newer_version);
        }
        if (!(f >= 1.0)) {
            return failed_read(set_reason::broken_json);
        }
        // Format 1 is the only one so far: older formats migrate here later.
        engine::SetState state;
        transport_from_json(section(root, "transport"), state.transport);
        engine::clamp_set_state(state);
        SetReadResult r;
        r.state = state;
        return r;
    } catch (...) {
        return failed_read(set_reason::broken_json);
    }
}

SetWriteResult SetFile::write(const fs::path& path, const engine::SetState& state)
{
    fs::path tmp = path;
    tmp += ".tmp";
    std::error_code ec;
    const auto drop_tmp = [&] {
        std::error_code ignored;
        if (fs::is_regular_file(tmp, ignored)) {
            fs::remove(tmp, ignored);
        }
    };
    try {
        if (path.has_parent_path()) {
            fs::create_directories(path.parent_path(), ec);
            if (ec) {
                return failed_write(set_reason::cant_make_folder);
            }
        }
        drop_tmp(); // a stale one from a crash (FileOutputStream would append)

        const std::string json = to_json(state);
        const auto samples = collect_samples(state);

        juce::ZipFile::Builder zip;
        const auto now = juce::Time::getCurrentTime();
        zip.addEntry(std::make_unique<juce::MemoryInputStream>(json.data(), json.size(), true), json_compression,
                     set_json_name, now);
        // The samples folder, there even when empty.
        zip.addEntry(std::make_unique<juce::MemoryInputStream>(nullptr, 0, false), 0, samples_folder, now);
        for (const auto& s : samples) {
            zip.addEntry(std::make_unique<juce::MemoryInputStream>(s.data, true), 0, samples_folder + s.name, now);
        }

        {
            juce::FileOutputStream out(to_juce(tmp));
            if (!out.openedOk() || !zip.writeToStream(out, nullptr)) {
                drop_tmp();
                return failed_write(set_reason::cant_write);
            }
            out.flush();
            if (out.getStatus().failed()) {
                drop_tmp();
                return failed_write(set_reason::cant_write);
            }
        }

        fs::rename(tmp, path, ec);
        if (ec) {
            drop_tmp();
            return failed_write(set_reason::cant_replace);
        }
        SetWriteResult r;
        r.ok = true;
        return r;
    } catch (...) {
        drop_tmp();
        return failed_write(set_reason::cant_write);
    }
}

SetReadResult SetFile::read(const fs::path& path)
{
    try {
        std::error_code ec;
        if (!fs::is_regular_file(path, ec)) {
            return failed_read(set_reason::not_found);
        }
        const juce::File file = to_juce(path);
        {
            // A zip starts "PK" (a local entry, or the end record of an empty one).
            juce::FileInputStream in(file);
            char magic[2] = {};
            if (!in.openedOk() || in.read(magic, 2) != 2 || magic[0] != 'P' || magic[1] != 'K') {
                return failed_read(set_reason::not_a_zip);
            }
        }
        juce::ZipFile zip(file);
        if (zip.getNumEntries() == 0) {
            return failed_read(set_reason::not_a_zip);
        }
        const auto* entry = zip.getEntry(set_json_name);
        if (entry == nullptr) {
            return failed_read(set_reason::no_set_json);
        }
        std::unique_ptr<juce::InputStream> stream(zip.createStreamForEntry(*entry));
        if (stream == nullptr) {
            return failed_read(set_reason::broken_json);
        }
        juce::MemoryBlock bytes;
        stream->readIntoMemoryBlock(bytes);
        SetReadResult r = from_json(std::string_view(static_cast<const char*>(bytes.getData()), bytes.getSize()));
        if (!r.state) {
            return r;
        }
        if (auto reason = read_samples(zip, *r.state); !reason.empty()) {
            return failed_read(reason);
        }
        return r;
    } catch (...) {
        return failed_read(set_reason::not_a_zip);
    }
}

} // namespace pun::platform
