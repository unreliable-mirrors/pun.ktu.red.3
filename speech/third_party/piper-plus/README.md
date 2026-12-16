# piper-plus's front ends

From [piper-plus](https://github.com/ayutaz/piper-plus) (MIT, `LICENSE`
here), commit `a09704d166d20d3570ec3efd0a59f45b9afbbb8c` (2026-12-16), its
C++ runtime's `src/cpp/` (issue #395, ADR 0417):

- `openjtalk_api.c`, `openjtalk_api.h`: OpenJTalk's NJD pipeline with
  pyopenjtalk-plus's accent rules (`apply_original_rule_before_chaining`,
  `modify_acc_after_chaining`), text to full-context labels. Changed here,
  each change marked `pun.ktu.red.3`: the dictionary folder is a parameter of
  `openjtalk_initialize` (piper-plus finds or downloads it), `openjtalk_finalize`
  clears what a failed load left, and two accessors give the analysis behind
  the labels (`openjtalk_get_jpcommon`, `openjtalk_get_njd`).
- `openjtalk_phonemize_utils.cpp`, `openjtalk_phonemize_utils.hpp`: the
  phoneme-to-PUA map of piper-plus's phoneme inventory, the question markers
  (`?` `?!` `?.` `?~`) and the context-dependent N (`N_m` `N_n` `N_ng`
  `N_uvular`). Unchanged.

The tokens with their A1/A2/A3 (piper-plus's `openjtalk_phonemize.cpp`, which
needs its `piper.hpp` and spdlog) are built in `speech/src/japanese.cpp`,
following that file.

OpenJTalk itself is fetched by CMake (cmake/PunDependencies.cmake): the fork
pyopenjtalk-plus vendors, as piper-plus uses.

## English, Mandarin, Spanish, French, Portuguese

From the same commit (issue #398, ADR 0418), for piper-plus's voices speaking
those languages:

- `english_phonemize.cpp/.hpp`, `english_normalize.hpp`: English from the CMU
  dictionary (`cmudict_data.json`, which a VOICES ENGLISH pack installs as
  `voices/piper-plus-en`), with its out-of-vocabulary ladder. Changed here,
  marked `pun.ktu.red.3`: `loadCmuDict` opens its path as UTF-8.
- `chinese_phonemize.cpp/.hpp`: Mandarin from pypinyin's tables
  (`pinyin_single.json`, `pinyin_phrases.json`: `voices/piper-plus-zh`), tone
  sandhi, erhua. Changed here, marked `pun.ktu.red.3`: `loadPinyinDicts` opens
  its paths as UTF-8, and `phonemize_chinese` has an overload that also says
  which tokens each code point of the text gave (`ChineseSpan`: a syllable a
  character, for the syllable marks); the loop's body became a lambda for it.
  `chinese_loanword.hpp` comes with it (its English-in-Mandarin reading is
  compiled, not used: a voice here speaks one language).
- `spanish_phonemize.cpp/.hpp`, `french_phonemize.cpp/.hpp`,
  `portuguese_phonemize.cpp/.hpp`: rules alone, no data. Unchanged.
- `non_ja_prosody.cpp/.hpp`: `computeNonJaProsody` (and `ProsodyFeature`)
  taken out of `piper.cpp` / `piper.hpp`, unchanged but for `static`: the
  prosody features piper-plus's runtime gives these languages' tokens.
- `cjk_punctuation.cpp/.hpp`: `isCjkPunctuation`, `isLatinSegmentLanguage` and
  `normalizeCjkPunctuationForLatin` taken out of `language_detector.cpp/.hpp`,
  unchanged: CJK punctuation in Latin-script text rewritten before the
  English, Spanish, French or Portuguese front end reads it.
- `phoneme_parser.hpp`, `utf8_utils.hpp`, `text_sanitize.hpp`: the types and
  helpers they include. Unchanged.
- `json.hpp`: JSON for Modern C++ 3.11.2 (Niels Lohmann, MIT,
  `json.LICENSE.MIT` here); `utf8.h`, `utf8/`: UTF8-CPP (Nemanja Trifunovic,
  Boost Software License 1.0, at the top of each file). As piper-plus carries
  them, unchanged.

The tokens are laid out as ids in `speech/src/neural_config.cpp`
(`plus_ids`), following piper-plus's training data
(`prepare_multilingual_dataset.py`'s `_post_process_ids`). The tests check
the tokens against piper-plus's golden fixtures, copied to
`tests/data/piper-plus/` from the same commit.
