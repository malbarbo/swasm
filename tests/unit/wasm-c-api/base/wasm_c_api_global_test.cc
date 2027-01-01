/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* The globals of the host, and those that an instance exports, given to the
   instances that import them. */

#include "c_api_test_fixture.h"
#include "module_bytes.h"

namespace {

/* A module with types [] -> [t], [t] -> [] and [] -> [], that imports the
   mutable global `env.g` of type t */
static Bytes
importer_bytes(uint8_t type)
{
    Bytes m = { 0x00, 'a', 's', 'm', 0x01, 0x00, 0x00, 0x00 };
    Bytes import = name("env");

    append(import, name("g"));
    append(import, { 0x03, type, 0x01 });
    append_section(m, 0x01,
                   { 3, 0x60, 0, 1, type, 0x60, 1, type, 0, 0x60, 0, 0 });
    append_section(m, 0x02, vec(1, import));
    return m;
}

class WasmCApiGlobalTest : public CApiTestBase
{
  protected:
    wasm_global_t *make(wasm_val_t value, wasm_mutability_t mutability)
    {
        return make(value.kind, value, mutability);
    }

    wasm_global_t *make(wasm_valkind_t kind, wasm_val_t value,
                        wasm_mutability_t mutability)
    {
        wasm_globaltype_t *type =
            wasm_globaltype_new(wasm_valtype_new(kind), mutability);
        wasm_global_t *global = wasm_global_new(store, type, &value);

        wasm_globaltype_delete(type);
        return global;
    }

    static void instantiate(FixtureInstance &instance, wasm_store_t *store,
                            const FixtureModule &module,
                            std::vector<wasm_extern_t *> imports)
    {
        wasm_extern_vec_t given = { imports.size(), imports.data(),
                                    imports.size(), sizeof(wasm_extern_t *),
                                    nullptr };

        instance.init(store, module.get(), &given);
    }
};

TEST_F(WasmCApiGlobalTest, an_import_of_another_mutability_is_refused)
{
    FixtureModule constant, variable;
    constant.init(store, "global_import");
    variable.init(store, importer_bytes(0x7f));
    ASSERT_NE(nullptr, constant.get());
    ASSERT_NE(nullptr, variable.get());

    for (wasm_mutability_t mutability : { WASM_CONST, WASM_VAR }) {
        wasm_global_t *global = make(val_i32(1), mutability);
        FixtureInstance of_constant, of_variable;

        instantiate(of_constant, store, constant,
                    { wasm_global_as_extern(global) });
        EXPECT_EQ(mutability == WASM_CONST, of_constant.get() != nullptr);
        instantiate(of_variable, store, variable,
                    { wasm_global_as_extern(global) });
        EXPECT_EQ(mutability == WASM_VAR, of_variable.get() != nullptr);
        wasm_global_delete(global);
    }
}

TEST_F(WasmCApiGlobalTest, a_first_value_of_another_kind_is_refused)
{
    EXPECT_EQ(nullptr, make(WASM_I64, val_i32(1), WASM_VAR));
    EXPECT_EQ(nullptr, make(WASM_F32, val_i32(1), WASM_CONST));
}

} // namespace
