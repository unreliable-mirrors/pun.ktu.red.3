// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "config.h"

#include <string.h>

#include "common.h"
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

// The phoneme as GetTranslatedPhonemeString (dictionary.c) writes it with IPA,
// which is what Piper's voices were trained on: a stress mark before a
// syllable's nucleus, then the phoneme, then its length, syllabic and tone
// marks. Left empty if it doesn't fit.
static void write_full(char* out, size_t size, const char* ipa, PHONEME_LIST* item)
{
    char buf[160];
    char* end = buf;
    memset(buf, 0, sizeof(buf));
    if ((item->synthflags & SFLAG_SYLLABLE) && item->stresslevel > 1) {
        const int stress = item->stresslevel > STRESS_IS_PRIORITY ? STRESS_IS_PRIORITY : item->stresslevel;
        end += utf8_out(stress > STRESS_IS_SECONDARY ? 0x2c8 : 0x2cc, end);
    }
    strcpy(end, ipa);
    end += strlen(ipa);
    if (item->ph->code != phonSWITCH) {
        if (item->synthflags & SFLAG_LENGTHEN)
            end = WritePhMnemonic(end, phoneme_tab[phonLENGTHEN], item, 1, NULL);
        if ((item->synthflags & SFLAG_SYLLABLE) && item->type != phVOWEL)
            end = WritePhMnemonic(end, phoneme_tab[phonSYLLABIC], item, 1, NULL);
        if (item->tone_ph > 0)
            end = WritePhMnemonic(end, phoneme_tab[item->tone_ph], item, 1, NULL);
    }
    if ((size_t)(end - buf) < size)
        memcpy(out, buf, (size_t)(end - buf) + 1);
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
    if (record.kind != pun_phoneme_pause)
        write_full(record.full, sizeof(record.full), ipa, item);

    if (pun_espeak_phoneme_sink != NULL)
        number = pun_espeak_phoneme_sink(&record);
    memset(out, 0, 8); // the event copies 8 bytes
    memcpy(out, &number, sizeof(number));
    return out;
}
