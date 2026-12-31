/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* With the GC, the C API has only funcref among the reference types: a module
   that exports another one is refused, with a message that names both */

#include "c_api_test_fixture.h"
#include "module_bytes.h"

namespace {

const Bytes FUNCREF = { 0x70 }, EXTERNREF = { 0x6f }, ANYREF = { 0x6e },
            /* (ref null $empty), of the module below */
    OF_A_TYPE = { 0x63, 0x00 };

enum Kind : uint8_t { FUNC = 0, TABLE = 1, GLOBAL = 3 };

/* (module
     (type $empty (func))
     (func $traps (export "first") (unreachable))
     (func $it (param type))
     (table $it 1 type)
     (global $it type (ref.null ...))
     (export "it" (kind $it))
     (start $traps)) */
Bytes
exporting(Kind kind, const Bytes &type, bool has_start = false)
{
    Bytes m = { 0x00, 'a', 's', 'm', 0x01, 0x00, 0x00, 0x00 };
    Bytes types = { 0x60, 0x00, 0x00, 0x60, 0x01 }, table = type, global = type,
          exports = name("first"), codes;

    append(types, type);
    append(types, { 0x00 });
    append(table, { 0x00, 0x01 });
    append(global, { 0x00, 0xd0, type.back(), 0x0b });
    append(exports, { FUNC, 0x00 });
    append(exports, name("it"));
    append(exports, { kind, (uint8_t)(kind == FUNC ? 1 : 0) });
    append(codes, code_entry({ 0x00 }, { 0x00 }));
    append(codes, code_entry({ 0x00 }, {}));
    append_section(m, 0x01, vec(2, types));
    append_section(m, 0x03, { 0x02, 0x00, 0x01 });
    append_section(m, 0x04, vec(1, table));
    append_section(m, 0x06, vec(1, global));
    append_section(m, 0x07, vec(2, exports));
    if (has_start)
        append_section(m, 0x08, { 0x00 });
    append_section(m, 0x0a, vec(2, codes));
    return m;
}

class WasmCApiGcTest : public CApiTestBase
{
  protected:
    void TearDown() override
    {
        wasm_module_delete(module);
        CApiTestBase::TearDown();
    }

    void load(const Bytes &bytes)
    {
        wasm_byte_vec_t binary;

        wasm_module_delete(module);
        wasm_byte_vec_new(&binary, bytes.size(), as_wasm_bytes(bytes.data()));
        module = wasm_module_new(store, &binary);
        wasm_byte_vec_delete(&binary);
        ASSERT_NE(nullptr, module);
    }

    /* The message of the instantiation, or an empty text if it works */
    std::string instantiate()
    {
        wasm_trap_t *trap = nullptr;
        wasm_instance_t *instance =
            wasm_instance_new(store, module, nullptr, &trap);

        EXPECT_EQ(instance == nullptr, trap != nullptr);
        if (instance)
            wasm_instance_delete(instance);
        return trap ? take_message(trap) : "";
    }

    size_t export_count()
    {
        wasm_exporttype_vec_t exports = WASM_EMPTY_VEC;

        wasm_module_exports(module, &exports);
        size_t count = exports.num_elems;
        wasm_exporttype_vec_delete(&exports);
        return count;
    }

    void expect_refused(const Bytes &bytes, const std::string &type)
    {
        const std::string why = "with the GC, the C API does not have the type "
                                + type + ", of the export \"it\"";

        ASSERT_NO_FATAL_FAILURE(load(bytes));
        EXPECT_NE(std::string::npos, instantiate().find(why)) << why;

        testing::internal::CaptureStdout();
        size_t count = export_count();
        EXPECT_NE(std::string::npos,
                  testing::internal::GetCapturedStdout().find(why))
            << why;
        EXPECT_EQ(0u, count);
    }

    wasm_module_t *module = nullptr;
};

TEST_F(WasmCApiGcTest, an_export_with_funcref_is_taken)
{
    for (Kind kind : { FUNC, TABLE, GLOBAL }) {
        ASSERT_NO_FATAL_FAILURE(load(exporting(kind, FUNCREF)));
        EXPECT_EQ(2u, export_count());
        EXPECT_EQ("", instantiate());
    }
}

TEST_F(WasmCApiGcTest, an_export_with_another_reference_is_refused)
{
    for (Kind kind : { FUNC, TABLE, GLOBAL }) {
        expect_refused(exporting(kind, EXTERNREF), "externref");
        expect_refused(exporting(kind, ANYREF), "anyref");
        expect_refused(exporting(kind, OF_A_TYPE), "(ref null ht)");
    }
}

TEST_F(WasmCApiGcTest, the_host_does_not_grow_a_table)
{
    ASSERT_NO_FATAL_FAILURE(load(exporting(TABLE, FUNCREF)));
    wasm_instance_t *instance =
        wasm_instance_new(store, module, nullptr, nullptr);
    ASSERT_NE(nullptr, instance);
    wasm_extern_vec_t exports = WASM_EMPTY_VEC;
    wasm_instance_exports(instance, &exports);
    ASSERT_EQ(2u, exports.num_elems);
    wasm_table_t *table = wasm_extern_as_table(exports.data[1]);

    testing::internal::CaptureStdout();
    bool has_grown = wasm_table_grow(table, 0, nullptr);
    EXPECT_NE(std::string::npos,
              testing::internal::GetCapturedStdout().find(
                  "wasm_table_grow is not supported with the GC"));
    EXPECT_FALSE(has_grown);
    EXPECT_EQ(1u, wasm_table_size(table));
    wasm_extern_vec_delete(&exports);
}

/* It is refused before its code runs */
TEST_F(WasmCApiGcTest, the_start_of_a_refused_module_does_not_run)
{
    ASSERT_NO_FATAL_FAILURE(load(exporting(TABLE, FUNCREF, true)));
    EXPECT_NE(std::string::npos, instantiate().find("unreachable"));
    expect_refused(exporting(TABLE, EXTERNREF, true), "externref");
}

} // namespace
