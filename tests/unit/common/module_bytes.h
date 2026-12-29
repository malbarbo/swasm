/*
 * Copyright (C) 2019 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#pragma once

#include <cstdint>
#include <vector>

/* The bytes of a module that a test builds by hand */
typedef std::vector<uint8_t> Bytes;

/* Append bytes to `to`, `times` times */
static inline void
append(Bytes &to, const Bytes &bytes, uint32_t times = 1)
{
    while (times-- > 0)
        to.insert(to.end(), bytes.begin(), bytes.end());
}

/* Append the unsigned LEB128 of value */
static inline void
append_leb(Bytes &to, uint32_t value)
{
    do {
        uint8_t byte = value & 0x7f;

        value >>= 7;
        to.push_back(byte | (value ? 0x80 : 0));
    } while (value);
}

/* Append the signed LEB128 of value */
static inline void
append_sleb(Bytes &to, int32_t value)
{
    bool more;

    do {
        uint8_t byte = value & 0x7f;
        value >>= 7;
        more =
            !((value == 0 && !(byte & 0x40)) || (value == -1 && (byte & 0x40)));
        to.push_back(byte | (more ? 0x80 : 0));
    } while (more);
}

/* A vector: its length, then the items */
static inline Bytes
vec(uint32_t count, const Bytes &items)
{
    Bytes v;

    append_leb(v, count);
    append(v, items);
    return v;
}

/* The bytes of a name */
static inline Bytes
name(const char *s)
{
    size_t length = 0;

    while (s[length])
        length++;
    return vec((uint32_t)length, Bytes(s, s + length));
}

/* Bytes of the code entry of a function: its locals and its body, before
   the end */
static inline Bytes
code_entry(const Bytes &locals, const Bytes &body)
{
    Bytes code = locals, entry;

    append(code, body);
    code.push_back(0x0b); /* end */
    append_leb(entry, (uint32_t)code.size());
    append(entry, code);
    return entry;
}

/* Append a section: its id, its size and its contents */
static inline void
append_section(Bytes &to, uint8_t id, const Bytes &contents)
{
    to.push_back(id);
    append_leb(to, (uint32_t)contents.size());
    append(to, contents);
}

/* A module that exports `run`, its only function, with the types of its
   params, results and locals; body is its code before the end, and memory
   the contents of its memory section, if it has one */
static inline Bytes
module_with(const Bytes &params, const Bytes &results, const Bytes &locals,
            const Bytes &body, const Bytes &memory = {})
{
    Bytes m = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 };
    Bytes type = { 0x01, 0x60 }, local_decls, entry = { 0x01 };

    append_leb(type, (uint32_t)params.size());
    append(type, params);
    append_leb(type, (uint32_t)results.size());
    append(type, results);
    append_leb(local_decls, (uint32_t)locals.size());
    for (uint8_t local : locals)
        append(local_decls, { 0x01, local });
    append(entry, code_entry(local_decls, body));

    append_section(m, 0x01, type);
    append_section(m, 0x03, { 0x01, 0x00 });
    if (!memory.empty())
        append_section(m, 0x05, memory);
    append_section(m, 0x07, { 0x01, 0x03, 'r', 'u', 'n', 0x00, 0x00 });
    append_section(m, 0x0a, entry);
    return m;
}

/* The code of a function whose locals 0 and 1 are i32 with 0: it pushes count
   pairs of an i32 1 and an i64 0, computed so that each has cells of its own,
   and then leaves their sum, count. A pair takes 3 cells, and 4 with one left
   empty to align the i64. */
static inline Bytes
pairs_of_operands(uint32_t count)
{
    Bytes body;

    /* local.get 0, i32.eqz, local.get 0, i64.extend_i32_s */
    append(body, { 0x20, 0x00, 0x45, 0x20, 0x00, 0xac }, count);
    /* i32.wrap_i64, i32.add, local.get 1, i32.add, local.set 1 */
    append(body, { 0xa7, 0x6a, 0x20, 0x01, 0x6a, 0x21, 0x01 }, count);
    append(body, { 0x20, 0x01 });
    return body;
}

/* A module with one memory and the contents of a data section */
static inline Bytes
data_module(const Bytes &data)
{
    Bytes m = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 };

    append_section(m, 0x05, { 0x01, 0x00, 0x01 });
    append_section(m, 0x0b, data);
    return m;
}
