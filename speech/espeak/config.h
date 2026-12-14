// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// eSpeak NG's build configuration (its config.h.in, filled in): the formant
// synthesiser only. No audio output, no threads, no other engines.

#pragma once

#ifdef _WIN32
#define HAVE_MKSTEMP 0
#else
#define HAVE_MKSTEMP 1
#endif
#define USE_ASYNC 0
#define USE_KLATT 0
#define USE_LIBPCAUDIO 0
#define USE_LIBSONIC 0
#define USE_MBROLA 0
#define USE_SPEECHPLAYER 0
#define PACKAGE_VERSION "1.52.0"
#define PATH_ESPEAK_DATA "pun/espeak-ng-data"
