// SPDX-License-Identifier: GPL-3.0-or-later
// ctrhle: the one compiler specific the service library needs (the printf format check of GCC and Clang).
#pragma once

#if defined(__GNUC__) || defined(__clang__)
#define CTRHLE_PRINTF_LIKE(fmt, first) __attribute__((format(printf, fmt, first)))
#else
#define CTRHLE_PRINTF_LIKE(fmt, first)
#endif
