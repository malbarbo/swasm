/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#pragma once

#include <string>

#include "wasm_name.h"

/* The name of a text, for as long as the text lives */
static inline WASMName
name_of(const std::string &text)
{
    return { text.data(), (uint32_t)text.size() };
}

static inline std::string
text_of(WASMName name)
{
    return std::string(name.bytes, name.size);
}
