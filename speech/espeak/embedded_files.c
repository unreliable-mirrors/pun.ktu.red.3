// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// eSpeak NG's files, read from the data compiled into the program
// (embedded_files.h). Paths start at PATH_ESPEAK_DATA; anything else doesn't
// exist. Names match without case: eSpeak NG lowercases voice names.

#undef stat
#undef fopen
#undef fclose
#undef fread
#undef fgets
#undef fgetc
#undef fseek

#include "config.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

struct open_file {
    const struct pun_speech_file* file;
    size_t position;
};

static int same_char(char a, char b)
{
    if (a >= 'A' && a <= 'Z')
        a = (char)(a - 'A' + 'a');
    if (b >= 'A' && b <= 'Z')
        b = (char)(b - 'A' + 'a');
    if (a == '\\')
        a = '/';
    return a == b;
}

// The path inside the data folder ("" for the folder itself), or NULL.
static const char* inside_data(const char* path)
{
    const char* root = PATH_ESPEAK_DATA;
    while (*root != 0) {
        if (!same_char(*path, *root))
            return NULL;
        ++path;
        ++root;
    }
    if (*path == 0)
        return path;
    return (*path == '/' || *path == '\\') ? path + 1 : NULL;
}

const struct pun_speech_file* pun_speech_pack_files = NULL;
size_t pun_speech_pack_file_count = 0;

static const struct pun_speech_file* find_in(const char* name, const struct pun_speech_file* files, size_t count)
{
    size_t i;
    for (i = 0; i < count; ++i) {
        const char* a = name;
        const char* b = files[i].name;
        while (*a != 0 && *b != 0 && same_char(*a, *b)) {
            ++a;
            ++b;
        }
        if (*a == 0 && *b == 0)
            return &files[i];
    }
    return NULL;
}

// The embedded files, then the ones from VOICES packs (issue #427).
static const struct pun_speech_file* find_file(const char* path)
{
    const char* name = inside_data(path);
    const struct pun_speech_file* found;
    if (name == NULL || *name == 0)
        return NULL;
    found = find_in(name, pun_speech_files, pun_speech_file_count);
    return found != NULL ? found : find_in(name, pun_speech_pack_files, pun_speech_pack_file_count);
}

FILE* pun_espeak_fopen(const char* path, const char* mode)
{
    const struct pun_speech_file* file = find_file(path);
    struct open_file* open;
    if (file == NULL || mode[0] != 'r') {
        errno = ENOENT;
        return NULL;
    }
    open = (struct open_file*)malloc(sizeof(struct open_file));
    if (open == NULL)
        return NULL;
    open->file = file;
    open->position = 0;
    return (FILE*)open; // only ever handed back to the functions here
}

int pun_espeak_fclose(FILE* file)
{
    free(file);
    return 0;
}

size_t pun_espeak_fread(void* out, size_t size, size_t count, FILE* file)
{
    struct open_file* open = (struct open_file*)file;
    const size_t left = open->file->size - open->position;
    if (size == 0)
        return 0;
    if (count > left / size)
        count = left / size;
    memcpy(out, open->file->data + open->position, count * size);
    open->position += count * size;
    return count;
}

int pun_espeak_fgetc(FILE* file)
{
    struct open_file* open = (struct open_file*)file;
    return open->position < open->file->size ? open->file->data[open->position++] : EOF;
}

char* pun_espeak_fgets(char* out, int size, FILE* file)
{
    int n = 0;
    while (n < size - 1) {
        const int c = pun_espeak_fgetc(file);
        if (c == EOF)
            break;
        out[n++] = (char)c;
        if (c == '\n')
            break;
    }
    if (n == 0)
        return NULL;
    out[n] = 0;
    return out;
}

int pun_espeak_fseek(FILE* file, long offset, int origin)
{
    struct open_file* open = (struct open_file*)file;
    if (origin != SEEK_SET || offset < 0 || (size_t)offset > open->file->size)
        return -1;
    open->position = (size_t)offset;
    return 0;
}

int pun_espeak_stat(const char* path, struct stat* out)
{
    const char* name = inside_data(path);
    const struct pun_speech_file* file;
    memset(out, 0, sizeof(*out));
    if (name != NULL && *name == 0) {
        out->st_mode = S_IFDIR;
        return 0;
    }
    file = find_file(path);
    if (file == NULL) {
        errno = ENOENT;
        return -1;
    }
    out->st_mode = S_IFREG;
    out->st_size = (long)file->size;
    return 0;
}
