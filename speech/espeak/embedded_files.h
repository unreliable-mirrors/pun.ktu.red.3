// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Force-included into every eSpeak NG source, instead of patching each:
//
// - No setlocale: eSpeak NG would change the whole program's LC_CTYPE. It
//   doesn't need it, its wide character functions are its own (ucd).
// - isspace and friends take the bytes of UTF-8 text, where the debug C
//   library of MSVC stops on a negative char: ASCII only, as in the C locale.
// - With PUN_SPEECH_EMBEDDED, its file reads come from the data compiled into
//   the program (speech_data.c), never the disk, and what it prints about
//   missing dictionaries goes nowhere.

#pragma once

// eSpeak NG's compat headers ask `#if __has_include_next(...)`. MSVC has no such
// macro: 19.50 reads that as false, 19.52 stops with C7780 and C1017.
#if defined(_MSC_VER) && !defined(__clang__) && !defined(__has_include_next)
#    define __has_include_next(header) 0
#endif

#include <ctype.h>
#include <locale.h>
#include <stddef.h>
#include <stdio.h>
#include <sys/stat.h>

#ifdef __cplusplus
extern "C" {
#endif

struct pun_speech_file {
    const char* name; // "en_dict", "phontab", "lang/gmw/en-US"
    const unsigned char* data;
    size_t size;
};
extern const struct pun_speech_file pun_speech_files[];
extern const size_t pun_speech_file_count;
// Files added at run time (issue #427, ADR 0453): the dictionaries and voice
// files of the languages installed VOICES packs bring, read after the
// embedded ones (embedded_files.c). speech.cpp changes them only while no
// eSpeak NG call runs (its engine_mutex held).
extern const struct pun_speech_file* pun_speech_pack_files;
extern size_t pun_speech_pack_file_count;

#ifdef PUN_SPEECH_EMBEDDED
FILE* pun_espeak_fopen(const char* path, const char* mode);
int pun_espeak_fclose(FILE* file);
size_t pun_espeak_fread(void* out, size_t size, size_t count, FILE* file);
char* pun_espeak_fgets(char* out, int size, FILE* file);
int pun_espeak_fgetc(FILE* file);
int pun_espeak_fseek(FILE* file, long offset, int origin);
int pun_espeak_stat(const char* path, struct stat* out);
#endif

#ifdef __cplusplus
}
#else

static __inline int pun_espeak_isspace(int c) { return c == ' ' || (c >= '\t' && c <= '\r'); }
static __inline int pun_espeak_isdigit(int c) { return c >= '0' && c <= '9'; }
static __inline int pun_espeak_isupper(int c) { return c >= 'A' && c <= 'Z'; }
static __inline int pun_espeak_isalpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
#undef isspace
#undef isdigit
#undef isupper
#undef isalpha
#define isspace(c) pun_espeak_isspace(c)
#define isdigit(c) pun_espeak_isdigit(c)
#define isupper(c) pun_espeak_isupper(c)
#define isalpha(c) pun_espeak_isalpha(c)

#undef setlocale
#define setlocale(category, name) ((char*)"C")

#if defined(PUN_SPEECH_EMBEDDED) && !defined(PUN_SPEECH_EMBEDDED_IMPLEMENTATION)
#undef fprintf
#undef fopen
#undef fclose
#undef fread
#undef fgets
#undef fgetc
#undef fseek
#undef stat
#define fprintf(...) ((void)0)
#define fopen(path, mode) pun_espeak_fopen(path, mode)
#define fclose(file) pun_espeak_fclose(file)
#define fread(out, size, count, file) pun_espeak_fread(out, size, count, file)
#define fgets(out, size, file) pun_espeak_fgets(out, size, file)
#define fgetc(file) pun_espeak_fgetc(file)
#define fseek(file, offset, origin) pun_espeak_fseek(file, offset, origin)
#define stat(path, out) pun_espeak_stat(path, out)
#endif

#endif // __cplusplus
