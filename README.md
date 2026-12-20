# pun.ktu.red.3

pun.ktu.red.3 is a sampler and musical instrument built to be played live, written in C++20 with CMake and JUCE 8 (the real-time engine itself stays JUCE-free). Design, decisions (ADRs) and the working procedure live in the docs repo, [unreliable-mirrors/pun.ktu.red.3-docs](https://github.com/unreliable-mirrors/pun.ktu.red.3-docs). The planned layout, per [ADR 0001](https://github.com/unreliable-mirrors/pun.ktu.red.3-docs/blob/main/decisions/0001-workspace-and-module-layout.md), is `engine/` (portable real-time core, no JUCE), `platform/` (audio device, MIDI, file and input adapters), `speech/` (text to speech, beside platform; ADR 0374), `app/` (the Windows desktop application) and `tests/` (headless tests and benchmarks), with dependencies pointing `app → platform → engine`.

## Building (Windows, MSVC)

Needs Visual Studio 2022+ or the Build Tools with the C++ workload (MSVC, Windows SDK, the bundled CMake and Ninja). JUCE 8, Catch2 v3, eSpeak NG, OpenJTalk, LAME and Opus (libopus, libopusenc, libogg) are downloaded by CMake on the first configure (and, for the tests, the OpenJTalk dictionary). From a plain PowerShell in the repo root:

```powershell
. .\scripts\dev-env.ps1             # loads the MSVC x64 environment (vcvars64) into this shell
cmake --preset debug                # configure (also: release, debug-asan)
cmake --build --preset debug        # build engine, platform, app, tests
cmake --preset release              # the fast suite runs in release:
cmake --build --preset release      #   configure and build that too
ctest --preset release -L fast      # fast suite, every test; -L slow for the slow suite
ctest --preset debug -L rt-guard    # audio-thread guard tests, which need the debug build
.\build\debug\app\app_artefacts\Debug\pun.ktu.red.3.exe
```

To hear the engine without a device, render it offline to a WAV file: `.\build\release\tests\offline_render.exe --seconds 10 --out demo.wav` (options: `--rate`, `--block`, `--random-blocks`, `--channels`, `--pcm16`).

The `debug-asan` preset builds the engine and tests only (no JUCE) with AddressSanitizer. Configuring fails if the `engine` target links JUCE or anything from `platform/`/`speech/`/`app/`, or sees their include paths.

The Windows installer, `pun.ktu.red.3-<version>-windows.msi`, is made by `scripts/make-msi.ps1` (ADR 0352) with what Windows has, the Windows Installer API and makecab: `powershell -NoProfile -ExecutionPolicy Bypass -File scripts/make-msi.ps1 -Version 3.0.1 -Files <folder with the exe, the licence files and SOURCE.txt> -Out <file.msi>`; a `punk-render.exe` in the folder is installed beside the app (PATH isn't changed). It installs for the current user, without an admin prompt, into a folder you can choose (silently: `msiexec /i <file.msi> /qn APPDIR="D:\Music"`; ADR 0353), and never closes a running app. With the MSI installed, a double click on a set (`.punk3`) opens it in the app, unless you chose another program for them in Windows (ADR 0371); the zip leaves Windows as it is: open sets in the app, or drop them on it. `scripts/test-msi.ps1` installs, upgrades and uninstalls the MSI, on GitHub's runners only (CI's Windows job); with `-TablesOnly [-Msi <file.msi>]` it only reads what's in one and installs nothing, anywhere.

## Building (Linux, GCC)

The Linux build (ADR 0311) uses GCC, CMake 3.25+ and Ninja, and the system libraries JUCE builds against. On Ubuntu 24.04 (also under WSL2) or Debian:

```sh
sudo apt install build-essential cmake ninja-build pkg-config \
    libasound2-dev libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxext-dev \
    libfreetype-dev libfontconfig1-dev libgl-dev libcurl4-openssl-dev
sudo apt install libjack-jackd2-dev   # optional: JACK
sudo apt install xvfb                 # optional: runs the window tests without a display
```

Then, from the repo root:

```sh
. ./scripts/dev-env.sh                    # checks the tools and packages (nothing to load on Linux)
cmake --preset linux-debug                # configure (also: linux-release, linux-dist)
cmake --build --preset linux-debug
cmake --preset linux-release
cmake --build --preset linux-release
xvfb-run -a ctest --preset linux-release -L fast   # fast suite; its window tests need a display (Xvfb or a desktop)
ctest --preset linux-debug -L rt-guard    # audio-thread guard tests (debug build)
./scripts/bench.sh t16-dist,c+8           # render benchmark, quick mode (no families: the full run)
./build/linux-debug/app/app_artefacts/Debug/pun.ktu.red.3
```

Our targets build with GCC's warnings as errors (`-Wmissing-field-initializers` is off, ADR 0313). JACK is built in when its headers are installed (the configure says which); otherwise ALSA only. The presets build into `build/linux-debug`, `build/linux-release` and `build/linux-dist` (the shipping build, with link-time optimisation). `scripts/make-instruments-pack.sh` takes the same arguments as the PowerShell version. Under WSL2, keep the checkout in the Linux file system (e.g. `~/src`), not under `/mnt/c`: builds there are much slower.

The Linux download, `pun.ktu.red.3-<version>-x86_64.AppImage`, is built by the `AppImage` workflow (`.github/workflows/appimage.yml`, ADR 0317) on Ubuntu 22.04, so it runs on any 64-bit Linux with glibc 2.35 or newer; the site's release script starts it and fetches the result. `scripts/make-appimage.sh` is its packaging step: the AppDir (the app and `punk-render`, which the AppImage runs when its first argument is `punk-render`: `pun.ktu.red.3-<version>-x86_64.AppImage punk-render song.punk3`; the app's desktop entry, the MIME type of a set, the icon, the notices) and appimagetool; it ends with `scripts/check-appimage.sh`, which checks the file association in a temporary home.

On Linux a double click on a set (`.punk3`) opens it in the app once the AppImage is integrated (ADR 0371): by AppImageLauncher or a similar tool, or by the AppImage itself, only when you ask: `./pun.ktu.red.3-<version>-x86_64.AppImage --register-files` writes its menu entry, the MIME type and the icon into `~/.local/share` (again after you move the file), and `--unregister-files` removes them. Without that, name the set on the command line or drop it on the app. A set opened from outside goes to the app that is already running.

## Building (macOS, Apple Clang)

The macOS build (ADR 0311, 0316) uses Apple Clang (Xcode or its Command Line Tools), CMake 3.25+ and Ninja (`brew install cmake ninja`), and runs on macOS 13.3 and later (the set files' numbers need its `std::to_chars`). It is built and tested in the cloud (GitHub Actions, Apple silicon) and hasn't been played on a real Mac yet. From the repo root:

```sh
. ./scripts/dev-env.sh                    # checks the tools
cmake --preset macos-debug                # configure (also: macos-release, macos-dist)
cmake --build --preset macos-debug
cmake --preset macos-release
cmake --build --preset macos-release
ctest --preset macos-release -L fast      # fast suite (its window tests open real windows)
ctest --preset macos-debug -L rt-guard    # audio-thread guard tests (debug build)
open build/macos-debug/app/app_artefacts/Debug/pun.ktu.red.3.app
```

`macos-debug` and `macos-release` build for the Mac's own architecture; `macos-dist`, the shipping build (link-time optimisation), is a universal binary (arm64 + x86_64). The app is a bundle whose Info.plist asks for the microphone. Audio goes through CoreAudio.

The macOS download, `pun.ktu.red.3-<version>-macos.zip`, is built by the `macOS zip` workflow (`.github/workflows/macos.yml`, ADR 0357): the universal `macos-dist` app, with `punk-render` inside it (`pun.ktu.red.3.app/Contents/MacOS/punk-render`), the licence files and SOURCE.txt. `scripts/make-macos-zip.sh` is its packaging step. The app is signed ad hoc only, not notarized (that needs an Apple Developer account), so macOS blocks the first start of a downloaded copy: try to open it once, then allow it in System Settings, Privacy & Security, Open Anyway.

On a Mac a double click on a set (`.punk3`) opens it in the app, which starts if it isn't running and asks about unsaved changes first if it is (ADR 0371). macOS learns this from the app itself, once it has seen it: keep it in Applications, or start it once. Of several sets opened together the first one opens. `scripts/check-macos-open.sh` checks it on GitHub's runners (it starts the app and registers it with macOS).

## Building (Android, tablets)

The Android build (ADR 0318) is a Gradle project in `android/`: its app module runs the top-level CMake with `PUN_ANDROID=ON` for arm64-v8a and x86_64, which builds the app as `libjuce_jni.so` (no tests or tools); JUCE's Java glue is compiled in beside it. It needs the Android SDK with NDK 29.0.14206865 and CMake 3.31.5, and a JDK 17. It is built in the cloud: the `android` job of the CI workflow builds the debug and release APKs (one per ABI and a universal one) and keeps the debug APKs as the run's artifact. To build it elsewhere:

```sh
cd android && ./gradlew assembleDebug     # or assembleRelease; APKs in app/build/outputs/apk/
```

Android 9 (API 28) or later, large screens in landscape, OpenGL ES 3.0 or later; the frame runs immersive (full screen, the system bars a swipe away). The release APK is signed with the debug key for now. JUCE is built with our patch in `cmake/patches/juce/` (issue #279: textures on OpenGL ES 3.0), applied by CMake on the desktop and by Gradle to its own JUCE download.

CI also runs it (issue #275): the `android-emulator` job installs the x86_64 debug APK on a tablet emulator (API 34, 2560x1600, KVM), starts it, takes a screenshot once it has drawn, checks that the top bar has text and the frame is full screen (issue #279), and that it keeps running without a crash or a JUCE OpenGL assertion (`scripts/android-smoke.sh`; the screenshots and the log are the run's artifact). The `android-tests` job builds `tests_fast` for x86_64 with the NDK (the engine has no OS code, so it is a plain executable) and runs it on the emulator through adb: the fast suite in release, the guard tests in debug (`scripts/android-engine-tests.sh`). With a device or emulator on `adb`, the scripts run the same way elsewhere.

## Audio devices and ASIO

The app opens on the screen frame (ADR 0048, drawn through OpenGL; its blocks are placeholders for now). Start it with `--utility` to also open the device setup and diagnostics window (driver type, devices, rate, buffer size, input and output channels, reported latency, engine CPU load, an input meter, MIDI inputs and what the keyboard plays). Without saved settings it tries ASIO, then WASAPI exclusive, then WASAPI shared; what you pick is saved in `%APPDATA%\pun.ktu.red.3\audio-device.xml`, with a log next to it (`pun.ktu.red.3.log`). Diagnostic options: `--settings=<file>`, `--driver=<type>` (e.g. `"--driver=Windows Audio"`), `--mapping=<file>`, `--write-default-mapping=<file>`, `--play-test-note`, `--quit-after=<seconds>`, and for the frame `--size=<w>x<h>`, `--view=scenes`, `--bottom=64|220|400`, `--no-visuals`, `--no-opengl`, `--snapshot=<png>`, `--measure-frames=<seconds>` (ADR 0101).

## Playing

The computer keyboard and MIDI play the test sample across the keyboard (repitched). Computer keys A W S E D F T G Y H U J are C to B (C4 to B4 at first), Up and Down shift the octave (-4 to +4), number keys are reserved for scenes; while a text field has focus the keys type instead. MIDI: tick the inputs under "Active MIDI inputs" in the window (saved with the device settings); devices plugged in while running show up there, and an enabled device that is unplugged releases its notes and is reopened when it comes back. What controls do is a mapping file, `%APPDATA%\pun.ktu.red.3\input-mapping.json` (JSON; the built-in default when it doesn't exist; `--write-default-mapping=<file>` writes the default as a starting point).

ASIO needs the Steinberg ASIO SDK, which is **not** in this repo (it is dual-licensed, Steinberg's proprietary licence or GPLv3, and the choice is the project owner's). Without it the build is WASAPI only. To enable ASIO:

1. Download the SDK from Steinberg: <https://www.steinberg.net/asiosdk> (a direct zip download, e.g. `ASIO-SDK_2.3.4_2025-10-15.zip`; developer page: <https://www.steinberg.net/developers/>).
2. Unzip it so that `external/ASIOSDK/common/iasiodrv.h` exists in the repo root (`external/` is gitignored), or anywhere else and pass `-DPUN_ASIO_SDK_DIR=<folder containing common/>`.
3. Re-run `cmake --preset debug` (and `release`): the configure prints `ASIO: enabled`. `-DPUN_ENABLE_ASIO=OFF` turns it off again.

## Licence

The code is free software under the GNU Affero General Public License, version 3 only (`AGPL-3.0-only`; [LICENSE](LICENSE)), copyright (C) 2026 unreliable-mirrors ([ADR 0241](https://github.com/unreliable-mirrors/pun.ktu.red.3-docs/blob/main/decisions/0241-licensing-agplv3-and-cla.md)). Every source file starts with its SPDX line; a fast test checks it. Contributions are accepted under the contributor licence agreement ([CONTRIBUTING.md](CONTRIBUTING.md)). The bundled sounds and visuals are not AGPLv3: they are under [CONTENT-LICENSE](CONTENT-LICENSE). Third-party code is listed in [THIRD-PARTY-NOTICES](THIRD-PARTY-NOTICES). The name and logo are trademarks of unreliable-mirrors ([TRADEMARKS.md](TRADEMARKS.md)).

## Questions, ideas, bugs

Ask, suggest and report in [Discussions](https://github.com/unreliable-mirrors/pun.ktu.red.3/discussions): Q&A, Ideas and Bug reports each have a short form (in the app, the logo menu's ASK A QUESTION, SUGGEST AN IDEA and REPORT A BUG open them). Issues are opened by the maintainers, from a discussion once a bug is confirmed or an idea taken on ([ADR 0408](https://github.com/unreliable-mirrors/pun.ktu.red.3-docs/blob/main/decisions/0408-feedback-github-discussions.md)). Security problems and anything involving personal files: privately, see [SECURITY.md](SECURITY.md).

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md); contributions need the [CLA](CLA.md). Setting up CLA Assistant (the owner's step, once): sign in at <https://cla-assistant.io> with GitHub, install its GitHub app for this repo, and link the repo to `CLA.md` (as a gist with its text, which CLA Assistant needs); it then asks each first-time contributor to sign on their pull request.

Third-party notices (shipped with the app) are in [THIRD-PARTY-NOTICES](THIRD-PARTY-NOTICES), the terms of the bundled factory sounds and default visuals in [CONTENT-LICENSE](CONTENT-LICENSE) (not AGPLv3), and the rules for the name and logo in [TRADEMARKS.md](TRADEMARKS.md).
