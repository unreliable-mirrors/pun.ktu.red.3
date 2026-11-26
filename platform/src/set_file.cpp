#include <pun/platform/set_file.hpp>

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <memory>
#include <stdexcept>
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

// ---- samples (issue #136) ------------------------------------------------------

// Each distinct sample of the state (by pointer), in the order the tracks
// use them (track 1's A, its B, track 2's A, ...), with its name.
struct NamedSample {
    std::shared_ptr<const engine::Sample> sample;
    juce::String name; // under samples/, e.g. "0001.wav"
};

std::vector<NamedSample> name_samples(const engine::SetState& state)
{
    std::vector<NamedSample> out;
    for (const auto& track : state.tracks) {
        for (const engine::SetSound* sound : {&track.a, &track.b}) {
            if (sound->audio == nullptr ||
                std::any_of(out.begin(), out.end(), [&](const NamedSample& n) { return n.sample == sound->audio; })) {
                continue;
            }
            out.push_back({sound->audio, juce::String(static_cast<int>(out.size()) + 1).paddedLeft('0', 4) + ".wav"});
        }
    }
    return out;
}

juce::String name_of(const std::vector<NamedSample>& names, const std::shared_ptr<const engine::Sample>& sample)
{
    for (const auto& n : names) {
        if (n.sample == sample) {
            return n.name;
        }
    }
    return {};
}

struct SampleEntry {
    juce::String name;
    juce::MemoryBlock data;
};

constexpr int wav_chunk_frames = 1 << 16;

// The sample as a 32-bit float WAV (JUCE's writer), at its own rate and channels.
juce::MemoryBlock wav_of(const engine::Sample& sample)
{
    juce::MemoryBlock block;
    {
        std::unique_ptr<juce::OutputStream> stream = std::make_unique<juce::MemoryOutputStream>(block, false);
        juce::WavAudioFormat wav;
        const auto options = juce::AudioFormatWriterOptions{}
                                 .withSampleRate(sample.sample_rate())
                                 .withNumChannels(static_cast<int>(sample.channel_count()))
                                 .withBitsPerSample(32)
                                 .withSampleFormat(juce::AudioFormatWriterOptions::SampleFormat::floatingPoint);
        auto writer = wav.createWriterFor(stream, options);
        if (writer == nullptr) {
            throw std::runtime_error("no WAV writer");
        }
        for (std::int64_t at = 0; at < sample.frames(); at += wav_chunk_frames) {
            const int n = static_cast<int>(std::min<std::int64_t>(wav_chunk_frames, sample.frames() - at));
            const float* channels[3] = {sample.channel(0) + at, sample.channel(1) + at, nullptr};
            if (!writer->writeFromFloatArrays(channels, static_cast<int>(sample.channel_count()), n)) {
                throw std::runtime_error("WAV write failed");
            }
        }
    } // the writer finishes the header and lets go of the stream
    return block;
}

// Each sound's audio as a WAV, once per sample.
std::vector<SampleEntry> collect_samples(const std::vector<NamedSample>& names)
{
    std::vector<SampleEntry> out;
    out.reserve(names.size());
    for (const auto& n : names) {
        out.push_back({n.name, wav_of(*n.sample)});
    }
    return out;
}

juce::var samples_to_json(const std::vector<NamedSample>& names)
{
    juce::Array<juce::var> list;
    for (const auto& n : names) {
        auto* o = new juce::DynamicObject();
        o->setProperty("name", n.name);
        o->setProperty("sample_rate", n.sample->sample_rate());
        o->setProperty("channels", static_cast<int>(n.sample->channel_count()));
        o->setProperty("frames", static_cast<juce::int64>(n.sample->frames()));
        list.add(juce::var(o));
    }
    return list;
}

// A sound's sample, by name, waiting to be read from the zip.
struct SampleRef {
    std::size_t track = 0;
    bool b = false;
    juce::String name;
};

// What set.json says of a sample (its "samples" entry), if anything.
struct SampleInfo {
    double sample_rate = 0.0;
    std::int64_t channels = 0;
    std::int64_t frames = -1;
};

SampleInfo sample_info(const juce::var& samples, const juce::String& name)
{
    SampleInfo info;
    if (const auto* list = samples.getArray()) {
        for (const auto& s : *list) {
            if (s.isObject() && s["name"].toString() == name) {
                info.sample_rate = number_or(s, "sample_rate", 0.0);
                info.channels = static_cast<std::int64_t>(number_or(s, "channels", 0.0));
                info.frames = static_cast<std::int64_t>(number_or(s, "frames", -1.0));
            }
        }
    }
    return info;
}

// Decodes one sample from the zip; nullptr if it isn't there (`missing`) or
// can't be decoded.
std::shared_ptr<const engine::Sample> decode_sample(juce::ZipFile& zip, const juce::String& name,
                                                    const SampleInfo& info, bool& missing)
{
    missing = false;
    const auto* entry = zip.getEntry(samples_folder + name);
    if (name.isEmpty() || entry == nullptr) {
        missing = true;
        return nullptr;
    }
    std::unique_ptr<juce::InputStream> zipped(zip.createStreamForEntry(*entry));
    if (zipped == nullptr) {
        return nullptr;
    }
    juce::MemoryBlock bytes;
    zipped->readIntoMemoryBlock(bytes);
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatReader> reader(
        wav.createReaderFor(new juce::MemoryInputStream(bytes, false), true));
    if (reader == nullptr) {
        return nullptr;
    }
    const auto channels = reader->numChannels;
    const auto frames = static_cast<std::int64_t>(reader->lengthInSamples);
    if (channels < 1 || channels > engine::Sample::max_channels || frames < 1 || !(reader->sampleRate > 0.0)) {
        return nullptr;
    }
    if ((info.channels != 0 && info.channels != static_cast<std::int64_t>(channels)) ||
        (info.frames >= 0 && info.frames != frames)) {
        return nullptr; // not the sample set.json describes
    }
    std::vector<float> data[2];
    for (unsigned c = 0; c < channels; ++c) {
        data[c].resize(static_cast<std::size_t>(frames));
    }
    for (std::int64_t at = 0; at < frames; at += wav_chunk_frames) {
        const int n = static_cast<int>(std::min<std::int64_t>(wav_chunk_frames, frames - at));
        float* dest[2] = {data[0].data() + at, channels == 2 ? data[1].data() + at : nullptr};
        if (!reader->read(dest, static_cast<int>(channels), at, n)) {
            return nullptr;
        }
    }
    // The rate set.json gives, exactly (a WAV holds a whole number).
    const double rate = std::isfinite(info.sample_rate) && info.sample_rate > 0.0 ? info.sample_rate
                                                                                  : reader->sampleRate;
    return channels == 2 ? engine::Sample::make_stereo(rate, data[0], data[1]) : engine::Sample::make_mono(rate, data[0]);
}

// Reads the samples set.json names into `state`; empty on success, else the
// reason. A sample named by several sounds is decoded once and shared.
std::string read_samples(juce::ZipFile& zip, const juce::var& samples, const std::vector<SampleRef>& refs,
                         engine::SetState& state)
{
    std::vector<NamedSample> decoded;
    for (const auto& ref : refs) {
        std::shared_ptr<const engine::Sample> sample;
        for (const auto& d : decoded) {
            if (d.name == ref.name) {
                sample = d.sample;
            }
        }
        if (sample == nullptr) {
            bool missing = false;
            sample = decode_sample(zip, ref.name, sample_info(samples, ref.name), missing);
            if (sample == nullptr) {
                return std::string(missing ? set_reason::missing_sample : set_reason::bad_sample);
            }
            decoded.push_back({sample, ref.name});
        }
        if (ref.track < state.tracks.size()) {
            (ref.b ? state.tracks[ref.track].b : state.tracks[ref.track].a).audio = sample;
        }
    }
    return {};
}

// ---- tracks (issue #136) ---------------------------------------------------------

template <typename E, std::size_t N>
const char* enum_name(E value, const std::array<const char*, N>& names)
{
    const auto i = static_cast<std::size_t>(value);
    return i < N ? names[i] : names[0];
}

template <typename E, std::size_t N>
E enum_or(const juce::var& object, const char* name, const std::array<const char*, N>& names, E fallback)
{
    const juce::var& v = object[name];
    if (!v.isString()) {
        return fallback;
    }
    const juce::String s = v.toString();
    for (std::size_t i = 0; i < N; ++i) {
        if (s == names[i]) {
            return static_cast<E>(i);
        }
    }
    return fallback;
}

bool bool_or(const juce::var& object, const char* name, bool fallback)
{
    const juce::var& v = object[name];
    return v.isBool() ? static_cast<bool>(v) : fallback;
}

std::int64_t int_or(const juce::var& object, const char* name, std::int64_t fallback)
{
    const juce::var& v = object[name];
    if (v.isInt() || v.isInt64()) {
        return static_cast<juce::int64>(v);
    }
    if (v.isDouble()) {
        const double d = static_cast<double>(v);
        return std::isfinite(d) ? static_cast<std::int64_t>(std::clamp(std::round(d), -9.0e15, 9.0e15)) : fallback;
    }
    return fallback;
}

// Indexed by the enums' values.
constexpr std::array<const char*, 3> time_modes{"speed", "bars", "seconds"};
constexpr std::array<const char*, 4> filter_types{"off", "low_pass", "high_pass", "band_pass"};
constexpr std::array<const char*, 2> resamplers{"linear", "sinc"};
constexpr std::array<const char*, 3> directions{"forward", "reverse", "ping_pong"};
constexpr std::array<const char*, 2> tape_modes{"restart", "resume"};
static_assert(static_cast<int>(engine::TimeMode::seconds) == 2 && static_cast<int>(engine::FilterType::band_pass) == 3 &&
              static_cast<int>(engine::ResamplerKind::sinc) == 1 &&
              static_cast<int>(engine::PlayDirection::ping_pong) == 2 &&
              static_cast<int>(engine::TapeMode::resume) == 1);

juce::DynamicObject* object() { return new juce::DynamicObject(); }

juce::var sound_to_json(const engine::SetSound& s, const std::vector<NamedSample>& names)
{
    auto* o = object();
    const juce::var keep(o);
    if (s.audio != nullptr) {
        o->setProperty("audio", name_of(names, s.audio));
    }
    o->setProperty("shaped", s.shaped);
    auto* shape = object();
    shape->setProperty("start", static_cast<juce::int64>(s.shape.start));
    shape->setProperty("end", static_cast<juce::int64>(s.shape.end));
    shape->setProperty("mode", enum_name(s.shape.mode, time_modes));
    shape->setProperty("speed", s.shape.speed);
    shape->setProperty("bars", s.shape.bars);
    shape->setProperty("seconds", s.shape.seconds);
    shape->setProperty("tempo_bpm", s.shape.tempo_bpm);
    shape->setProperty("beats_per_bar", static_cast<int>(s.shape.beats_per_bar));
    o->setProperty("shape", juce::var(shape));
    auto* loop = object();
    loop->setProperty("on", s.loop.on);
    loop->setProperty("start", static_cast<juce::int64>(s.loop.start));
    loop->setProperty("end", static_cast<juce::int64>(s.loop.end));
    loop->setProperty("crossfade_ms", s.loop.crossfade_ms);
    o->setProperty("loop", juce::var(loop));
    auto* root = object();
    root->setProperty("key", static_cast<int>(s.root_key));
    root->setProperty("fine_tune_cents", s.fine_tune_cents);
    root->setProperty("by_hand", s.root_by_hand);
    root->setProperty("hand_pitch", s.hand_pitch);
    root->setProperty("hand_semitones", s.hand_semitones);
    o->setProperty("root", juce::var(root));
    return keep;
}

void sound_from_json(const juce::var& o, engine::SetSound& s)
{
    if (!o.isObject()) {
        return;
    }
    s.shaped = bool_or(o, "shaped", s.shaped);
    if (const juce::var& shape = o["shape"]; shape.isObject()) {
        engine::SoundShape& sh = s.shape;
        sh.start = int_or(shape, "start", sh.start);
        sh.end = int_or(shape, "end", sh.end);
        sh.mode = enum_or(shape, "mode", time_modes, sh.mode);
        sh.speed = number_or(shape, "speed", sh.speed);
        sh.bars = number_or(shape, "bars", sh.bars);
        sh.seconds = number_or(shape, "seconds", sh.seconds);
        sh.tempo_bpm = number_or(shape, "tempo_bpm", sh.tempo_bpm);
        sh.beats_per_bar = count_or(shape, "beats_per_bar", sh.beats_per_bar);
    }
    if (const juce::var& loop = o["loop"]; loop.isObject()) {
        s.loop.on = bool_or(loop, "on", s.loop.on);
        s.loop.start = int_or(loop, "start", s.loop.start);
        s.loop.end = int_or(loop, "end", s.loop.end);
        s.loop.crossfade_ms = number_or(loop, "crossfade_ms", s.loop.crossfade_ms);
    }
    if (const juce::var& root = o["root"]; root.isObject()) {
        s.root_key = static_cast<std::uint8_t>(std::min<std::uint32_t>(count_or(root, "key", s.root_key), 127));
        s.fine_tune_cents = number_or(root, "fine_tune_cents", s.fine_tune_cents);
        s.root_by_hand = bool_or(root, "by_hand", s.root_by_hand);
        s.hand_pitch = number_or(root, "hand_pitch", s.hand_pitch);
        s.hand_semitones = number_or(root, "hand_semitones", s.hand_semitones);
    }
}

juce::var track_to_json(const engine::SetTrack& t, const std::vector<NamedSample>& names)
{
    auto* o = object();
    const juce::var keep(o);
    o->setProperty("a", sound_to_json(t.a, names));
    o->setProperty("b", sound_to_json(t.b, names));
    auto* amp = object();
    amp->setProperty("attack_seconds", t.amp.attack_seconds);
    amp->setProperty("decay_seconds", t.amp.decay_seconds);
    amp->setProperty("sustain_level", static_cast<double>(t.amp.sustain_level));
    amp->setProperty("release_seconds", t.amp.release_seconds);
    o->setProperty("amp", juce::var(amp));
    auto* filter = object();
    filter->setProperty("type", enum_name(t.filter.type, filter_types));
    filter->setProperty("cutoff_hz", t.filter.cutoff_hz);
    filter->setProperty("resonance", static_cast<double>(t.filter.resonance));
    filter->setProperty("env_octaves", t.filter.env_octaves);
    o->setProperty("filter", juce::var(filter));
    o->setProperty("resampler", enum_name(t.resampler, resamplers));
    o->setProperty("may_play_uncached", t.may_play_uncached);
    o->setProperty("direction", enum_name(t.direction, directions));
    auto* tape = object();
    tape->setProperty("on", t.tape.on);
    tape->setProperty("length_seconds", t.tape.length_seconds);
    tape->setProperty("rewind_seconds", t.tape.rewind_seconds);
    tape->setProperty("mode", enum_name(t.tape.mode, tape_modes));
    o->setProperty("tape", juce::var(tape));
    o->setProperty("b_offset_semitones", t.b_offset_semitones);
    o->setProperty("balance", static_cast<double>(t.balance));
    return keep;
}

void track_from_json(const juce::var& o, std::size_t index, engine::SetTrack& t, std::vector<SampleRef>* refs)
{
    if (!o.isObject()) {
        return;
    }
    for (const bool b : {false, true}) {
        const juce::var& sound = o[b ? "b" : "a"];
        sound_from_json(sound, b ? t.b : t.a);
        if (refs != nullptr && sound.isObject() && sound["audio"].isString()) {
            refs->push_back({index, b, sound["audio"].toString()});
        }
    }
    if (const juce::var& amp = o["amp"]; amp.isObject()) {
        t.amp.attack_seconds = number_or(amp, "attack_seconds", t.amp.attack_seconds);
        t.amp.decay_seconds = number_or(amp, "decay_seconds", t.amp.decay_seconds);
        t.amp.sustain_level = static_cast<float>(number_or(amp, "sustain_level", t.amp.sustain_level));
        t.amp.release_seconds = number_or(amp, "release_seconds", t.amp.release_seconds);
    }
    if (const juce::var& filter = o["filter"]; filter.isObject()) {
        t.filter.type = enum_or(filter, "type", filter_types, t.filter.type);
        t.filter.cutoff_hz = number_or(filter, "cutoff_hz", t.filter.cutoff_hz);
        t.filter.resonance = static_cast<float>(number_or(filter, "resonance", t.filter.resonance));
        t.filter.env_octaves = number_or(filter, "env_octaves", t.filter.env_octaves);
    }
    t.resampler = enum_or(o, "resampler", resamplers, t.resampler);
    t.may_play_uncached = bool_or(o, "may_play_uncached", t.may_play_uncached);
    t.direction = enum_or(o, "direction", directions, t.direction);
    if (const juce::var& tape = o["tape"]; tape.isObject()) {
        t.tape.on = bool_or(tape, "on", t.tape.on);
        t.tape.length_seconds = number_or(tape, "length_seconds", t.tape.length_seconds);
        t.tape.rewind_seconds = number_or(tape, "rewind_seconds", t.tape.rewind_seconds);
        t.tape.mode = enum_or(tape, "mode", tape_modes, t.tape.mode);
    }
    t.b_offset_semitones = static_cast<int>(
        std::clamp<std::int64_t>(int_or(o, "b_offset_semitones", t.b_offset_semitones), -1000, 1000));
    t.balance = static_cast<float>(number_or(o, "balance", t.balance));
}

juce::var tracks_to_json(const std::vector<engine::SetTrack>& tracks, const std::vector<NamedSample>& names)
{
    juce::Array<juce::var> list;
    for (const auto& t : tracks) {
        list.add(track_to_json(t, names));
    }
    return list;
}

void tracks_from_json(const juce::var& v, std::vector<engine::SetTrack>& tracks, std::vector<SampleRef>* refs)
{
    const auto* list = v.getArray();
    if (list == nullptr) {
        return;
    }
    const auto n = std::min<std::size_t>(static_cast<std::size_t>(list->size()), engine::set_tracks_max);
    tracks.assign(n, engine::SetTrack{});
    for (std::size_t i = 0; i < n; ++i) {
        track_from_json((*list)[static_cast<int>(i)], i, tracks[i], refs);
    }
}

// ---- set.json's text -------------------------------------------------------------
//
// Written here rather than with juce::JSON::toString so that every double
// reads back exactly: JUCE writes a fixed number of decimal places, and its
// reader keeps 18 digits counting the zeros after the point, so 0.0021 (as
// 0.00209999999999999987) came back one bit off. A number goes out in its
// shortest exact form (std::to_chars), or in scientific notation when JUCE's
// reader wouldn't get that back exactly.

std::string number_text(double d)
{
    if (!std::isfinite(d)) {
        return "null"; // as JUCE writes it; read back as the field's default
    }
    char buffer[64];
    const auto plain = std::to_chars(buffer, buffer + sizeof(buffer), d);
    std::string text(buffer, plain.ptr);
    if (juce::String(text).getDoubleValue() == d) {
        return text;
    }
    const auto sci = std::to_chars(buffer, buffer + sizeof(buffer), d, std::chars_format::scientific);
    return std::string(buffer, sci.ptr);
}

void write_json(std::string& out, const juce::var& v, int depth)
{
    const auto newline = [&](int d) {
        out += '\n';
        out.append(static_cast<std::size_t>(d) * 2, ' ');
    };
    if (v.isVoid() || v.isUndefined()) {
        out += "null";
    } else if (v.isBool()) {
        out += static_cast<bool>(v) ? "true" : "false";
    } else if (v.isInt() || v.isInt64()) {
        out += std::to_string(static_cast<juce::int64>(v));
    } else if (v.isDouble()) {
        out += number_text(static_cast<double>(v));
    } else if (v.isString()) {
        out += juce::JSON::toString(v).toStdString(); // quoted and escaped
    } else if (const auto* list = v.getArray()) {
        out += '[';
        for (int i = 0; i < list->size(); ++i) {
            out += i == 0 ? "" : ",";
            newline(depth + 1);
            write_json(out, (*list)[i], depth + 1);
        }
        if (!list->isEmpty()) {
            newline(depth);
        }
        out += ']';
    } else if (const auto* object = v.getDynamicObject()) {
        out += '{';
        const auto& properties = object->getProperties();
        for (int i = 0; i < properties.size(); ++i) {
            out += i == 0 ? "" : ",";
            newline(depth + 1);
            out += juce::JSON::toString(juce::var(properties.getName(i).toString())).toStdString();
            out += ": ";
            write_json(out, properties.getValueAt(i), depth + 1);
        }
        if (!properties.isEmpty()) {
            newline(depth);
        }
        out += '}';
    } else {
        out += "null";
    }
}

std::string json_text(const engine::SetState& state, const std::vector<NamedSample>& names)
{
    auto* root = new juce::DynamicObject();
    const juce::var keep(root);
    root->setProperty("format", engine::set_format);
    root->setProperty("app", "pun.ktu.red.3");
    root->setProperty("transport", transport_to_json(state.transport));
    root->setProperty("samples", samples_to_json(names));
    root->setProperty("tracks", tracks_to_json(state.tracks, names));
    std::string out;
    write_json(out, keep, 0);
    out += '\n';
    return out;
}

// set.json's state, unclamped and without samples (`refs` gets the sounds'
// sample names, `samples` the "samples" list).
SetReadResult parse_json(std::string_view json, std::vector<SampleRef>* refs, juce::var* samples)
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
        tracks_from_json(root["tracks"], state.tracks, refs);
        if (samples != nullptr) {
            *samples = root["samples"];
        }
        SetReadResult r;
        r.state = std::move(state);
        return r;
    } catch (...) {
        return failed_read(set_reason::broken_json);
    }
}

} // namespace

std::string SetFile::to_json(const engine::SetState& state) { return json_text(state, name_samples(state)); }

SetReadResult SetFile::from_json(std::string_view json)
{
    SetReadResult r = parse_json(json, nullptr, nullptr);
    if (r.state) {
        engine::clamp_set_state(*r.state);
    }
    return r;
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

        const auto names = name_samples(state);
        const std::string json = json_text(state, names);
        const auto samples = collect_samples(names);

        juce::ZipFile::Builder zip;
        const auto now = juce::Time::getCurrentTime();
        zip.addEntry(std::make_unique<juce::MemoryInputStream>(json.data(), json.size(), true), json_compression,
                     set_json_name, now);
        // The samples folder, there even when empty.
        zip.addEntry(std::make_unique<juce::MemoryInputStream>(nullptr, 0, false), 0, samples_folder, now);
        for (const auto& s : samples) {
            // Not copied: `samples` outlives the write.
            zip.addEntry(std::make_unique<juce::MemoryInputStream>(s.data, false), 0, samples_folder + s.name, now);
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
        std::vector<SampleRef> refs;
        juce::var samples;
        SetReadResult r = parse_json(std::string_view(static_cast<const char*>(bytes.getData()), bytes.getSize()),
                                     &refs, &samples);
        if (!r.state) {
            return r;
        }
        if (auto reason = read_samples(zip, samples, refs, *r.state); !reason.empty()) {
            return failed_read(reason);
        }
        engine::clamp_set_state(*r.state); // with the audio in place
        return r;
    } catch (...) {
        return failed_read(set_reason::not_a_zip);
    }
}

} // namespace pun::platform
