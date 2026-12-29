/*
 * Copyright (C) 2019 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#pragma once

#include <string.h>

#include "module_bytes.h"
#include "wasm_export.h"

/* (module (func unreachable) (start 0)) */
static inline Bytes
module_with_trapping_start()
{
    Bytes m = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 };
    Bytes entry = { 0x01 };

    append(entry, code_entry({ 0x00 }, { 0x00 }));
    append_section(m, 0x01, { 0x01, 0x60, 0x00, 0x00 });
    append_section(m, 0x03, { 0x01, 0x00 });
    append_section(m, 0x08, { 0x00 });
    append_section(m, 0x0a, entry);
    return m;
}

/* A native function, ()i: instantiate module_with_trapping_start and return
   7 if the instantiation failed with the trap */
static int32_t
instantiate_trapping_start(wasm_exec_env_t exec_env)
{
    Bytes bytes = module_with_trapping_start();
    char error_buf[128] = { 0 };
    wasm_module_t module = wasm_runtime_load(
        bytes.data(), (uint32_t)bytes.size(), error_buf, sizeof(error_buf));

    (void)exec_env;
    if (!module)
        return 1;
    wasm_module_inst_t inst =
        wasm_runtime_instantiate(module, 8192, 0, error_buf, sizeof(error_buf));
    if (inst)
        wasm_runtime_deinstantiate(inst);
    wasm_runtime_unload(module);
    return inst ? 2 : strstr(error_buf, "unreachable") ? 7 : 3;
}
