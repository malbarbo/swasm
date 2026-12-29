/*
 * Copyright (C) 2026 The authors of swasm.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* A console takes and gives UTF-16, and a module has UTF-8 */

#ifndef _WIN_CONSOLE_H
#define _WIN_CONSOLE_H

#include "platform/platform_common.h"

/* The characters that one call of the console gives, and the bytes of UTF-8
   that they can take */
#define CONSOLE_UNITS 256
#define CONSOLE_BYTES (CONSOLE_UNITS * 3)

/* What is left from a call to the next. One with only zeros is a new console.
 */
struct console {
    /* the start of a character that a write cut */
    char written[4];
    uint32 written_size;
    /* the first half of a character outside of the first 65536 */
    WCHAR read_half;
    /* what was read from the console, and not by the module yet */
    char read[CONSOLE_BYTES];
    uint32 read_start, read_end;
};

/* Write `size` bytes, and give the error of the system */
DWORD
console_write(HANDLE handle, struct console *console, const char *bytes,
              size_t size);

/* Read at most `size` bytes, and give the error of the system. 0 bytes are the
   end of the input. */
DWORD
console_read(HANDLE handle, struct console *console, char *bytes, size_t size,
             size_t *nread);

#endif /* end of _WIN_CONSOLE_H */
