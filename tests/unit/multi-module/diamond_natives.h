/*
 * Copyright (C) 2026 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#pragma once

static int start_count;

/* The start function of counter.wat */
static void
started(wasm_exec_env_t exec_env)
{
    start_count++;
}
