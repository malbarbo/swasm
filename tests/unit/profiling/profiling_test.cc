/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include "loaded_module.h"
#include "wasm_runtime.h"
#include "gtest/gtest.h"

class ProfilingTest : public testing::Test
{
  protected:
    WasmRuntimeRAII<4 * 1024 * 1024> runtime;
};

static uint32_t
size_of_types(const Bytes &types)
{
    Bytes m = { 0x00, 'a', 's', 'm', 0x01, 0x00, 0x00, 0x00 };
    WASMModuleMemConsumption consumption;

    append_section(m, 0x01, types);
    LoadedModule loaded(m);
    if (!loaded.module)
        return 0;
    wasm_get_module_mem_consumption((WASMModule *)loaded.module, &consumption);
    return consumption.types_size;
}

TEST_F(ProfilingTest, each_kind_of_type_has_its_size)
{
    const uint32_t slot = sizeof(WASMType *);

    /* (func (param i32) (result i32)) */
    EXPECT_EQ(size_of_types({ 0x01, 0x60, 0x01, 0x7f, 0x01, 0x7f }),
              slot + offsetof(WASMFuncType, types) + 2);
    /* (struct (field i32) (field i64)), whose table of references has only
       their number */
    EXPECT_EQ(size_of_types({ 0x01, 0x5f, 0x02, 0x7f, 0x00, 0x7e, 0x00 }),
              slot + offsetof(WASMStructType, fields)
                  + 2 * sizeof(WASMStructFieldType) + sizeof(uint32_t));
    /* (array i8) */
    EXPECT_EQ(size_of_types({ 0x01, 0x5e, 0x78, 0x00 }),
              slot + sizeof(WASMArrayType));
}

TEST_F(ProfilingTest, the_time_of_the_collections_is_printed)
{
    /* a function that makes an array */
    Bytes m = { 0x00, 'a', 's', 'm', 0x01, 0x00, 0x00, 0x00 };

    append_section(m, 0x01, { 0x02, 0x5e, 0x78, 0x00, 0x60, 0x00, 0x00 });
    append_section(m, 0x03, { 0x01, 0x01 });
    append_section(m, 0x07, { 0x01, 0x03, 'r', 'u', 'n', 0x00, 0x00 });
    append_section(
        m, 0x0a,
        vec(1, code_entry({ 0x00 }, { 0x41, 0x08, 0xfb, 0x07, 0x00, 0x1a })));
    LoadedModule loaded(m);
    ASSERT_TRUE(loaded.instantiate());

    testing::internal::CaptureStdout();
    EXPECT_TRUE(wasm_application_execute_func(loaded.inst, wasm_name_of("run"),
                                              0, nullptr));
    std::string text = testing::internal::GetCapturedStdout();
    EXPECT_NE(text.find("GC performance summary"), std::string::npos) << text;
}
