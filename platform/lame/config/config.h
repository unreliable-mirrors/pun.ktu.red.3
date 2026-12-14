/* SPDX-License-Identifier: AGPL-3.0-only */
/* Copyright (C) 2026 unreliable-mirrors */

/* LAME's config.h (issue #361, ADR 0386), in place of the one its configure
   script writes: the same on every platform. Undefined on purpose: HAVE_MPGLIB
   and DECODE_ON_THE_FLY (the decoder), HAVE_NASM, HAVE_XMMINTRIN_H and
   MMX_choose_table (assembly and SSE). */

#ifndef PUN_LAME_CONFIG_H
#define PUN_LAME_CONFIG_H

#define STDC_HEADERS 1
#define HAVE_ERRNO_H 1
#define HAVE_FCNTL_H 1
#define HAVE_LIMITS_H 1
#define HAVE_STDINT_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_STRCHR 1
#define HAVE_MEMCPY 1

#define PACKAGE "lame"
#define PROTOTYPES 1
#define LAME_LIBRARY_BUILD 1

/* The table logarithm, as LAME's configure turns on. */
#define USE_FAST_LOG 1

typedef float ieee754_float32_t;
typedef double ieee754_float64_t;
typedef long double ieee854_float80_t;

#endif
