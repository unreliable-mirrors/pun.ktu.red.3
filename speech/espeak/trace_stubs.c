// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// eSpeak NG prints how it translates a word with two functions of its
// dictionary compiler, which the library leaves out. That trace is never on.

#include "config.h"

#include <stddef.h>

#include "dictionary.h"
#include "compiledict.h"

void print_dictionary_flags(unsigned int* flags, char* buf, int buf_len)
{
    (void)flags;
    if (buf_len > 0)
        buf[0] = 0;
}

char* DecodeRule(const char* group_chars, int group_length, char* rule, int control, char* output)
{
    (void)group_chars;
    (void)group_length;
    (void)rule;
    (void)control;
    output[0] = 0;
    return output;
}
