# piper-plus's Japanese front end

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
