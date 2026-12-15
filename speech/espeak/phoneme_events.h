// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// One record per phoneme eSpeak NG plays, in order (phoneme_events.c). Its
// own phoneme event carries only a name of up to 8 bytes, which doesn't say
// whether the phoneme is a vowel. Here the name is the record's number
// instead, so the event gives the time and the record says what it was.

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

enum pun_phoneme_kind {
    pun_phoneme_pause = 0,
    pun_phoneme_vowel,     // a syllable's nucleus: a vowel or a syllabic consonant
    pun_phoneme_liquid,    // l, r and the glides
    pun_phoneme_obstruent, // stops and fricatives
    pun_phoneme_nasal,
    pun_phoneme_other,
};

struct pun_phoneme {
    int kind;
    int stressed;  // primary stress (vowels only)
    char ipa[40];  // UTF-8, may be empty
    // As espeak_TextToPhonemes writes it in IPA (issue #348): the stress mark,
    // the phoneme, a length mark, a syllabic mark and a tone. What a NEURAL
    // voice (Piper) reads.
    char full[48];
};

// Called for each phoneme; returns the record's number. Set by speech.cpp.
typedef int (*pun_phoneme_sink)(const struct pun_phoneme*);
extern pun_phoneme_sink pun_espeak_phoneme_sink;

#ifdef __cplusplus
}
#endif
