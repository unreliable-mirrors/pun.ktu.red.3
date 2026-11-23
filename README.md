# pun.ktu.red.3

pun.ktu.red.3 is a sampler and musical instrument built to be played live, written in C++20 with CMake and JUCE 8 (the real-time engine itself stays JUCE-free). Design, decisions (ADRs) and the working procedure live in the docs repo, [unreliable-mirrors/pun.ktu.red.3-docs](https://github.com/unreliable-mirrors/pun.ktu.red.3-docs). The planned layout, per [ADR 0001](https://github.com/unreliable-mirrors/pun.ktu.red.3-docs/blob/main/decisions/0001-workspace-and-module-layout.md), is `engine/` (portable real-time core, no JUCE), `platform/` (audio device, MIDI, file and input adapters), `app/` (the Windows desktop application) and `tests/` (headless tests and benchmarks), with dependencies pointing `app → platform → engine`.

## Building (Windows, MSVC)

Needs Visual Studio 2022+ or the Build Tools with the C++ workload (MSVC, Windows SDK, the bundled CMake and Ninja). JUCE 8 and Catch2 v3 are downloaded by CMake on the first configure. From a plain PowerShell in the repo root:

```powershell
. .\scripts\dev-env.ps1             # loads the MSVC x64 environment (vcvars64) into this shell
cmake --preset debug                # configure (also: release, debug-asan)
cmake --build --preset debug        # build engine, platform, app, tests
ctest --preset debug -L fast        # fast suite; -L slow for the slow suite
.\build\debug\app\app_artefacts\Debug\pun.ktu.red.3.exe
```

To hear the engine without a device, render it offline to a WAV file: `.\build\release\tests\offline_render.exe --seconds 10 --out demo.wav` (options: `--rate`, `--block`, `--random-blocks`, `--channels`, `--pcm16`).

The `debug-asan` preset builds the engine and tests only (no JUCE) with AddressSanitizer. Configuring fails if the `engine` target links JUCE or anything from `platform/`/`app/`, or sees their include paths.
