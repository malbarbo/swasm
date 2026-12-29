/*
 * Copyright (C) 2026 The authors of swasm.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include "platform/win_console.h"

/* How many bytes a character that starts with this byte has, or 1 if none does
 */
static uint32
character_size(uint8 first)
{
    if (first >= 0xC2 && first <= 0xDF)
        return 2;
    if (first >= 0xE0 && first <= 0xEF)
        return 3;
    if (first >= 0xF0 && first <= 0xF4)
        return 4;
    return 1;
}

/* How many bytes at the end are the start of a character that is cut */
static uint32
cut_at_end(const char *bytes, size_t size)
{
    for (uint32 back = 1; back <= 3 && back <= size; back++) {
        uint8 byte = (uint8)bytes[size - back];
        if ((byte & 0xC0) != 0x80)
            return character_size(byte) > back ? back : 0;
    }
    return 0;
}

/* Bytes that are not UTF-8 come out as U+FFFD */
static DWORD
write_text(HANDLE handle, const char *bytes, size_t size)
{
    WCHAR units[1024];

    while (size > 0) {
        /* no more units than bytes */
        size_t part = size;
        if (part > sizeof(units) / sizeof(*units)) {
            part = sizeof(units) / sizeof(*units);
            part -= cut_at_end(bytes, part);
        }
        int count = MultiByteToWideChar(CP_UTF8, 0, bytes, (int)part, units,
                                        sizeof(units) / sizeof(*units));
        if (count == 0)
            return GetLastError();
        for (DWORD at = 0, written; at < (DWORD)count; at += written) {
            if (!WriteConsoleW(handle, units + at, (DWORD)count - at, &written,
                               NULL))
                return GetLastError();
        }
        bytes += part;
        size -= part;
    }
    return ERROR_SUCCESS;
}

DWORD
console_write(HANDLE handle, struct console *console, const char *bytes,
              size_t size)
{
    DWORD error;

    /* the rest of the character that the last write cut */
    while (console->written_size > 0 && size > 0) {
        if (((uint8)*bytes & 0xC0) == 0x80) {
            console->written[console->written_size++] = *bytes++;
            size--;
            if (console->written_size
                < character_size((uint8)console->written[0]))
                continue;
        }
        uint32 whole = console->written_size;
        console->written_size = 0;
        if ((error = write_text(handle, console->written, whole))
            != ERROR_SUCCESS)
            return error;
    }

    uint32 cut = cut_at_end(bytes, size);
    if ((error = write_text(handle, bytes, size - cut)) != ERROR_SUCCESS)
        return error;
    if (cut > 0) {
        memcpy(console->written, bytes + size - cut, cut);
        console->written_size = cut;
    }
    return ERROR_SUCCESS;
}

/* Fill the buffer of the console, which is empty */
static DWORD
read_text(HANDLE handle, struct console *console)
{
    const WCHAR END = 0x1A; /* Ctrl-Z */
    /* It ends the read, as Enter does */
    CONSOLE_READCONSOLE_CONTROL control = { .nLength = sizeof(control),
                                            .dwCtrlWakeupMask = 1 << 0x1A };
    WCHAR units[CONSOLE_UNITS];
    DWORD start = 0, count;

    if (console->read_half != 0) {
        units[start++] = console->read_half;
        console->read_half = 0;
    }
    do {
        /* Ctrl-C ends the read with no unit and this error */
        SetLastError(ERROR_SUCCESS);
        if (!ReadConsoleW(handle, units + start, CONSOLE_UNITS - start, &count,
                          &control))
            return GetLastError();
    } while (count == 0 && GetLastError() == ERROR_OPERATION_ABORTED);

    count += start;
    if (count > 0 && units[count - 1] == END)
        count--;
    if (count > 1 && IS_HIGH_SURROGATE(units[count - 1]))
        console->read_half = units[--count];
    console->read_start = 0;
    console->read_end = 0;
    if (count > 0) {
        int size =
            WideCharToMultiByte(CP_UTF8, 0, units, (int)count, console->read,
                                CONSOLE_BYTES, NULL, NULL);
        if (size == 0)
            return GetLastError();
        console->read_end = (uint32)size;
    }
    return ERROR_SUCCESS;
}

DWORD
console_read(HANDLE handle, struct console *console, char *bytes, size_t size,
             size_t *nread)
{
    *nread = 0;
    if (size == 0)
        return ERROR_SUCCESS;
    if (console->read_start == console->read_end) {
        DWORD error = read_text(handle, console);
        if (error != ERROR_SUCCESS)
            return error;
    }
    size_t left = console->read_end - console->read_start;
    if (size > left)
        size = left;
    memcpy(bytes, console->read + console->read_start, size);
    console->read_start += (uint32)size;
    *nread = size;
    return ERROR_SUCCESS;
}
