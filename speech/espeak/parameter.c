// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The one function eSpeak NG's own sources use from its older API
// (espeak_api.c, left out: it pulls the data compilers into the library).

#include <espeak-ng/espeak_ng.h>
#include <espeak-ng/speak_lib.h>

espeak_ERROR espeak_SetParameter(espeak_PARAMETER parameter, int value, int relative)
{
    return espeak_ng_SetParameter(parameter, value, relative) == ENS_OK ? EE_OK : EE_INTERNAL_ERROR;
}
