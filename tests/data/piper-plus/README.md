# piper-plus's golden fixtures

From [piper-plus](https://github.com/ayutaz/piper-plus) (MIT: Copyright (c)
2022 Michael Hansen, Copyright (c) 2025 ayutaz; the licence is in
`speech/third_party/piper-plus/LICENSE`), commit
`a09704d166d20d3570ec3efd0a59f45b9afbbb8c`, unchanged, for
`tests/fast/speech_plus_languages_test.cpp` (issue #398):

- `phoneme_test_cases_golden.json`, `known_divergences.json`,
  `es_golden.json`, `fr_golden.json`, `pt_golden.json`,
  `encode_training_layout.json`: from `tests/fixtures/g2p/`;
- `pua.json`: from `src/python/g2p/piper_plus_g2p/data/`;
- `multilingual-test-medium.onnx.json`: from `test/models/` (the id map
  `encode_training_layout.json` names).
