/*
 * Copyright (C) 2019 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#pragma once

#include <initializer_list>

#include "gtest/gtest.h"
#include "module_bytes.h"
#include "wasm.h"
#include "wasm_export.h"

/* The cells that the operand stack of the only function of wasm needs in the
   fast interpreter, which must translate it at load */
static inline uint32_t
max_stack_cells(const Bytes &wasm)
{
    char error_buf[128];
    Bytes bytes = wasm;
    wasm_module_t module = wasm_runtime_load(
        bytes.data(), (uint32_t)bytes.size(), error_buf, sizeof(error_buf));

    EXPECT_NE(module, nullptr) << error_buf;
    if (!module)
        return 0;
    uint32_t cells = ((WASMModule *)module)->functions[0]->max_stack_cell_num;
    wasm_runtime_unload(module);
    return cells;
}

/* The body of (func (param i32)): each pair of instructions in turn, the
   result of local.get 0 i32.eqz, then how the pair takes it off the stack */
static inline Bytes
eqz_then(std::initializer_list<Bytes> takes)
{
    Bytes body;

    for (const Bytes &take : takes) {
        append(body, { 0x20, 0x00, 0x45 });
        append(body, take);
    }
    return module_with({ 0x7f }, {}, {}, body);
}

/* An operand in the first dynamic cell gives it back when it is taken off
   the stack, whether it is dropped or consumed, so the next one reuses it */
static inline void
expect_first_dynamic_cell_reused()
{
    Bytes drop = { 0x1a }, eqz_drop = { 0x45, 0x1a };
    uint32_t one = max_stack_cells(eqz_then({ drop }));

    EXPECT_EQ(max_stack_cells(eqz_then({ drop, drop })), one);
    /* the second i32.eqz takes the first cell and puts its result there */
    EXPECT_EQ(max_stack_cells(eqz_then({ eqz_drop })), one);
}
