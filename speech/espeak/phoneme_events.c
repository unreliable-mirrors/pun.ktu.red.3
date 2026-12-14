// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "config.h"

#include <string.h>

#include "phoneme.h"
#include "synthesize.h"
#include "translate.h"
#include "dictionary.h"

#include "phoneme_events.h"

pun_phoneme_sink pun_espeak_phoneme_sink = NULL;

static int kind_of(const PHONEME_TAB* ph, const PHONEME_LIST* item)
{
    switch (item->type) {
    case phPAUSE: return pun_phoneme_pause;
    case phVOWEL: return (ph->phflags & phNONSYLLABIC) ? pun_phoneme_liquid : pun_phoneme_vowel;
    default: break;
    }
    if (item->synthflags & SFLAG_SYLLABLE)
        return pun_phoneme_vowel;
    switch (item->type) {
    case phLIQUID: return pun_phoneme_liquid;
    case phSTOP:
    case phVSTOP:
    case phFRICATIVE:
    case phVFRICATIVE: return pun_phoneme_obstruent;
    case phNASAL: return pun_phoneme_nasal;
    default: return pun_phoneme_other;
    }
}

// In synthesize.c every call of WritePhMnemonicWithStress is this one
// (CMakeLists.txt): it names the phoneme about to play, for its event.
char* pun_espeak_phoneme_event(char* out, PHONEME_TAB* ph, PHONEME_LIST* item, int use_ipa, int* flags)
{
    struct pun_phoneme record;
    char ipa[128];
    int number = -1;
    (void)use_ipa;

    memset(&record, 0, sizeof(record));
    memset(ipa, 0, sizeof(ipa));
    record.kind = kind_of(ph, item);
    record.stressed = record.kind == pun_phoneme_vowel && (item->stresslevel & 0xf) >= STRESS_IS_PRIMARY;
    if (ph->code != phonSWITCH && record.kind != pun_phoneme_pause)
        WritePhMnemonic(ipa, ph, item, 1, flags);
    if (strlen(ipa) < sizeof(record.ipa))
        strcpy(record.ipa, ipa);

    if (pun_espeak_phoneme_sink != NULL)
        number = pun_espeak_phoneme_sink(&record);
    memset(out, 0, 8); // the event copies 8 bytes
    memcpy(out, &number, sizeof(number));
    return out;
}
