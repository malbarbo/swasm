/*
 * Copyright (C) 2019 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include "failing_allocator.h"
#include "dynamic_cells.h"

typedef FailingAllocTest EagerTranslationTest;

/* Whichever allocation of the load fails, the module is refused and nothing
   leaks. */
TEST_F(EagerTranslationTest, any_allocation_of_a_load_may_fail)
{
    /* (func (param i32) (result i32) local.get 0 i32.eqz) */
    Bytes wasm = module_with({ 0x7f }, { 0x7f }, {}, { 0x20, 0x00, 0x45 });

    EXPECT_GT(load_failing_each_allocation(wasm), 0u);
}

TEST_F(EagerTranslationTest, first_dynamic_cell_is_reused)
{
    expect_first_dynamic_cell_reused();
}
