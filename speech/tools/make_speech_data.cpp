// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Build tool (issue #347): compiles eSpeak NG's phoneme tables and
// dictionaries from its sources and writes them, with the voice files, as one
// C file (pun_speech_files, espeak/embedded_files.h).
//
//   make_speech_data <espeak-ng source> <work folder> <out.c>
//                    --dictionaries en de ... --voices gmw/en gmw/de ...
//                    --variants name=file ...
//
// Issue #427 (ADR 0453): a language's dictionary for a VOICES pack, as the
// data folder `espeak-<code>` (data_stamp.hpp), one per code, in <out>:
//
//   make_speech_data --folders <espeak-ng source> <work folder> <out> hy bn cmn ...

#include "data_stamp.hpp"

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
#include <string_view>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
namespace espeak_data = pun::speech::espeak_data;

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

// Compiles eSpeak NG's phoneme tables, and the dictionaries, into
// <work>/espeak-ng-data; returns that folder. `extended`: with each
// language's extra word lists (dictsource/<code>_extra and
// dictsource/extra/<code>_listx: Mandarin's characters), as a pack's
// dictionary has them (issue #427).
fs::path compile(const fs::path& source, const fs::path& work, const std::vector<std::string>& dictionaries, bool extended)
{
    // The folder eSpeak NG reads and writes, and the dictionaries' sources
    // without the emoji names.
    fs::remove_all(work);
    const fs::path data = work / "espeak-ng-data";
    const fs::path words = work / "dictsource";
    fs::create_directories(data / "voices");
    fs::create_directories(words);
    fs::copy(source / "espeak-ng-data" / "lang", data / "lang", fs::copy_options::recursive);
    for (const std::string& code : dictionaries) {
        for (const char* part : {"_rules", "_list", "_listx", "_extra"}) {
            if (!extended && std::string_view(part) == "_extra")
                continue;
            if (fs::exists(source / "dictsource" / (code + part)))
                fs::copy_file(source / "dictsource" / (code + part), words / (code + part));
        }
        if (extended && fs::exists(source / "dictsource" / "extra" / (code + "_listx")))
            fs::copy_file(source / "dictsource" / "extra" / (code + "_listx"), words / (code + "_listx"),
                          fs::copy_options::overwrite_existing);
    }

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
    return data;
}

void run_builtin(const std::vector<std::string>& args)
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

    const fs::path data = compile(source, work, dictionaries, false);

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

void write_file(const fs::path& path, const std::string& bytes)
{
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file << bytes;
    file.close();
    if (!file)
        throw std::runtime_error("can't write " + path.string());
}

// The language's voice file: lang/<group>/<code> (or lang/<code>), just one.
fs::path language_file(const fs::path& lang, const std::string& code)
{
    std::vector<fs::path> found;
    for (const auto& entry : fs::recursive_directory_iterator(lang))
        if (entry.is_regular_file() && entry.path().filename() == code)
            found.push_back(entry.path());
    if (found.size() != 1)
        throw std::runtime_error("no single voice file lang/.../" + code + " (" + std::to_string(found.size()) + " found)");
    return found.front();
}

// What a pack's folder says about itself. Mandarin's word list holds
// CC-CEDICT's compounds (CC BY-SA) and the Unihan database's readings.
std::string notice(const std::string& code, const fs::path& voice_file, const fs::path& source)
{
    const std::string voice = fs::relative(voice_file, source).generic_string();
    std::string text =
        "eSpeak NG's dictionary for the language \"" + code + "\", for pun.ktu.red.3's SPEECH (issue #427, ADR 0453).\n"
        "\n"
        "  " + code + "_dict   compiled by make_speech_data (pun.ktu.red.3, speech/tools/) from eSpeak NG 1.52.0's\n"
        "              dictsource/" + code + "_rules, " + code + "_list and the other lists of the language,\n"
        "              as patched by pun.ktu.red.3 (cmake/patches/espeak-ng/)\n"
        "  " + code + "_lang   eSpeak NG's " + voice + "\n"
        "  stamp       the phoneme tables it was compiled against: a program with other tables ignores it\n"
        "\n"
        "eSpeak NG: Copyright (C) 2005 to 2014 Jonathan Duddington, (C) 2015 on Reece H. Dunn and its contributors.\n"
        "Licensed under the GNU General Public License, version 3 or later (GPL-3.0-or-later): LICENCE.txt.\n"
        "Sources: https://github.com/espeak-ng/espeak-ng/archive/refs/tags/1.52.0.tar.gz\n"
        "         https://github.com/unreliable-mirrors/pun.ktu.red.3 (speech/, cmake/patches/espeak-ng/)\n";
    if (code == "cmn")
        text +=
            "\n"
            "Mandarin's word lists (dictsource/cmn_list and dictsource/extra/cmn_listx) hold:\n"
            "- compounds from CC-CEDICT (https://cc-cedict.org/, MDBG), licensed under the Creative Commons\n"
            "  Attribution-ShareAlike 4.0 International licence (CC BY-SA 4.0):\n"
            "  https://creativecommons.org/licenses/by-sa/4.0/. This compiled dictionary, as a work adapted\n"
            "  from it, is shared under the same licence, with eSpeak NG's GPL-3.0-or-later for the rest.\n"
            "- readings from the Unicode Unihan database (kMandarin), under the Unicode License:\n"
            "  https://www.unicode.org/license.txt.\n";
    return text;
}

void run_folders(const std::vector<std::string>& args)
{
    if (args.size() < 4)
        throw std::runtime_error("usage: make_speech_data --folders <espeak-ng> <work> <out> <code> ...");
    const fs::path source = args[0];
    const fs::path work = args[1];
    const fs::path out = args[2];
    const std::vector<std::string> codes(args.begin() + 3, args.end());

    const fs::path data = compile(source, work, codes, true);
    const std::string stamp = espeak_data::stamp(read_file(data / "phontab"), read_file(data / "phonindex"),
                                                 read_file(data / "phondata"));
    const std::string licence = read_file(source / "COPYING");
    for (const std::string& code : codes) {
        const fs::path folder = out / (std::string(espeak_data::folder_prefix) + code);
        fs::remove_all(folder);
        fs::create_directories(folder);
        const fs::path voice = language_file(source / "espeak-ng-data" / "lang", code);
        const std::string dictionary = read_file(data / (code + std::string(espeak_data::dictionary_suffix)));
        write_file(folder / (code + std::string(espeak_data::dictionary_suffix)), dictionary);
        write_file(folder / (code + std::string(espeak_data::language_suffix)), read_file(voice));
        write_file(folder / espeak_data::stamp_file, stamp + "\n");
        write_file(folder / "NOTICE.txt", notice(code, voice, source));
        write_file(folder / "LICENCE.txt", licence);
        std::cout << folder.filename().string() << ": " << code << "_dict " << dictionary.size() << " bytes\n";
    }
    std::cout << stamp << "\n";
}

void run(const std::vector<std::string>& args)
{
    if (!args.empty() && args[0] == "--folders")
        run_folders({args.begin() + 1, args.end()});
    else
        run_builtin(args);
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
