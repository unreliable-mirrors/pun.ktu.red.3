/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 unreliable-mirrors */

/* libogg's config_types.h (issue #383, ADR 0409), in place of the one its
   configure script writes from config_types.h.in: the fixed-width types from
   <stdint.h>. Windows and macOS don't read it (os_types.h has their types). */

#ifndef __CONFIG_TYPES_H__
#define __CONFIG_TYPES_H__

#include <stdint.h>

typedef int16_t ogg_int16_t;
typedef uint16_t ogg_uint16_t;
typedef int32_t ogg_int32_t;
typedef uint32_t ogg_uint32_t;
typedef int64_t ogg_int64_t;
typedef uint64_t ogg_uint64_t;

#endif
