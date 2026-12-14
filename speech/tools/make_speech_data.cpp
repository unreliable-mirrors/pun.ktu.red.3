// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Build tool (issue #347): compiles eSpeak NG's phoneme tables and
// dictionaries from its sources and writes them, with the voice files, as one
// C file (pun_speech_files, espeak/embedded_files.h).
//
//   make_speech_data <espeak-ng source> <work folder> <out.c>
//                    --dictionaries en de ... --voices gmw/en gmw/de ...
//                    --variants name=file ...

#include <espeak-ng/espeak_ng.h>
#include <espeak-ng/speak_lib.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace {

void check(espeak_ng_STATUS status, const std::string& what)
{
    if (status == ENS_OK)
        return;
    char message[512] = "";
    espeak_ng_GetStatusCodeMessage(status, message, sizeof(message));
    throw std::runtime_error(what + ": " + message);
}

// eSpeak NG's compilers log every table and word count; kept in a file.
std::FILE* open_log(const fs::path& path)
{
#ifdef _MSC_VER
    std::FILE* file = nullptr;
    if (fopen_s(&file, path.string().c_str(), "a") != 0)
        file = nullptr;
#else
    std::FILE* file = std::fopen(path.string().c_str(), "a");
#endif
    if (file == nullptr)
        throw std::runtime_error("can't write " + path.string());
    return file;
}

// The library complains on stderr about each dictionary that isn't there yet.
void stderr_to(const fs::path& path)
{
#ifdef _MSC_VER
    std::FILE* file = nullptr;
    const bool done = freopen_s(&file, path.string().c_str(), "w", stderr) == 0;
#else
    const bool done = std::freopen(path.string().c_str(), "w", stderr) != nullptr;
#endif
    if (!done)
        throw std::runtime_error("can't write " + path.string());
}

// A voice by its file's name, or by its language ("no" is the file "nb").
void set_voice(const std::string& code)
{
    if (espeak_ng_SetVoiceByName(code.c_str()) == ENS_OK)
        return;
    espeak_VOICE voice{};
    voice.languages = code.c_str();
    check(espeak_ng_SetVoiceByProperties(&voice), "voice " + code);
}

std::string read_file(const fs::path& path)
{
    std::ifstream file(path, std::ios::binary);
    if (!file)
        throw std::runtime_error("can't read " + path.string());
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

// A voice variant (issue #362) without its echo: 130 ms later the voice has
// another pitch, and the two beat against each other in TUNE.
std::string without_echo(const std::string& text)
{
    std::istringstream lines(text);
    std::string out;
    for (std::string line; std::getline(lines, line);)
        if (!line.starts_with("echo"))
            out += line + '\n';
    return out;
}

struct Entry {
    std::string name;
    std::size_t offset;
    std::size_t size;
};

// One array of 64-bit words: compilers are much slower with one of bytes. All
// our targets are little-endian.
void write_c_file(const fs::path& out, const std::vector<std::pair<std::string, std::string>>& files)
{
    std::string blob;
    std::vector<Entry> entries;
    for (const auto& [name, bytes] : files) {
        entries.push_back({name, blob.size(), bytes.size()});
        blob += bytes;
        blob.resize((blob.size() + 8) / 8 * 8, '\0');
    }

    std::string text = "/* Made by make_speech_data from eSpeak NG's sources (GPL-3.0-or-later). */\n"
                       "#include <stddef.h>\n"
                       "static const unsigned long long blob[] = {\n";
    char word[32];
    for (std::size_t i = 0; i < blob.size(); i += 8) {
        std::uint64_t value = 0;
        std::memcpy(&value, blob.data() + i, 8);
        std::snprintf(word, sizeof(word), "0x%llxu,", static_cast<unsigned long long>(value));
        text += word;
        if (i / 8 % 8 == 7)
            text += '\n';
    }
    text += "0};\nconst struct pun_speech_file pun_speech_files[] = {\n";
    for (const Entry& entry : entries)
        text += "{\"" + entry.name + "\", (const unsigned char*)blob + " + std::to_string(entry.offset) + ", "
              + std::to_string(entry.size) + "},\n";
    text += "};\nconst size_t pun_speech_file_count = " + std::to_string(entries.size()) + ";\n";

    std::ofstream file(out, std::ios::binary | std::ios::trunc);
    file << text;
    file.close();
    if (!file)
        throw std::runtime_error("can't write " + out.string());
    std::cout << "eSpeak NG data: " << entries.size() << " files, " << blob.size() / 1024 << " KB\n";
}

void run(const std::vector<std::string>& args)
{
    if (args.size() < 4)
        throw std::runtime_error("usage: make_speech_data <espeak-ng> <work> <out.c> --dictionaries ... --voices ... --variants ...");
    const fs::path source = args[0];
    const fs::path work = args[1];
    std::vector<std::string> dictionaries;
    std::vector<std::string> voices;
    std::vector<std::string> variants;
    std::vector<std::string>* list = nullptr;
    for (std::size_t i = 3; i < args.size(); ++i) {
        if (args[i] == "--dictionaries")
            list = &dictionaries;
        else if (args[i] == "--voices")
            list = &voices;
        else if (args[i] == "--variants")
            list = &variants;
        else if (list != nullptr)
            list->push_back(args[i]);
    }

    // The folder eSpeak NG reads and writes, and the dictionaries' sources
    // without the emoji names.
    fs::remove_all(work);
    const fs::path data = work / "espeak-ng-data";
    const fs::path words = work / "dictsource";
    fs::create_directories(data / "voices");
    fs::create_directories(words);
    fs::copy(source / "espeak-ng-data" / "lang", data / "lang", fs::copy_options::recursive);
    for (const std::string& code : dictionaries)
        for (const char* part : {"_rules", "_list", "_listx"})
            if (fs::exists(source / "dictsource" / (code + part)))
                fs::copy_file(source / "dictsource" / (code + part), words / (code + part));

    const std::string phonemes = (source / "phsource").string();
    const std::string data_folder = data.string();
    const fs::path log = work / "dictionaries.txt";

    stderr_to(work / "stderr.txt");
    espeak_ng_InitializePath(work.string().c_str());
    // They close their logs (or leave them to the end of the program).
    check(espeak_ng_CompileIntonationPath(phonemes.c_str(), data_folder.c_str(), open_log(work / "intonations.txt"), nullptr),
          "intonations");
    check(espeak_ng_CompilePhonemeDataPath(22050, phonemes.c_str(), data_folder.c_str(), open_log(work / "phonemes.txt"), nullptr),
          "phonemes");

    check(espeak_ng_Initialize(nullptr), "initialize");
    const std::string prefix = words.string() + "/";
    std::FILE* dictionary_log = open_log(log);
    for (const std::string& code : dictionaries) {
        set_voice(code);
        check(espeak_ng_CompileDictionary(prefix.c_str(), code.c_str(), dictionary_log, 0, nullptr),
              "dictionary " + code + " (see " + log.string() + ")");
    }
    std::fclose(dictionary_log);
    espeak_ng_Terminate();

    std::vector<std::pair<std::string, std::string>> files;
    for (const char* name : {"phontab", "phonindex", "phondata", "intonations"})
        files.emplace_back(name, read_file(data / name));
    for (const std::string& code : dictionaries)
        files.emplace_back(code + "_dict", read_file(data / (code + "_dict")));
    for (const std::string& voice : voices)
        files.emplace_back("lang/" + voice, read_file(data / "lang" / voice));
    for (const std::string& variant : variants) {
        const std::size_t split = variant.find('=');
        if (split == std::string::npos)
            throw std::runtime_error("--variants takes name=file, not " + variant);
        files.emplace_back("voices/!v/" + variant.substr(0, split),
                           without_echo(read_file(source / "espeak-ng-data" / "voices" / "!v" / variant.substr(split + 1))));
    }
    write_c_file(args[2], files);
}

} // namespace

int main(int argc, char** argv)
{
    try {
        run({argv + 1, argv + argc});
        return 0;
    } catch (const std::exception& error) {
        std::cout << "make_speech_data: " << error.what() << "\n";
        return 1;
    }
}
