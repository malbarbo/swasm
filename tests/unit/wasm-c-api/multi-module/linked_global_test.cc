/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include "c_api_test_fixture.h"
#include "module_bytes.h"

namespace {

/* (global (export "g") (mut i32) (i32.const 40)) */
static Bytes
library_bytes()
{
    Bytes m = { 0x00, 'a', 's', 'm', 0x01, 0x00, 0x00, 0x00 };
    Bytes exports = name("g");

    append(exports, { 0x03, 0x00 });
    append_section(m, 0x06, { 0x01, 0x7f, 0x01, 0x41, 0x28, 0x0b });
    append_section(m, 0x07, vec(1, exports));
    return m;
}

/* (import "<module>" "g" (global (mut i32))) (export "g" (global 0)) */
static Bytes
user_bytes(const char *module)
{
    Bytes m = { 0x00, 'a', 's', 'm', 0x01, 0x00, 0x00, 0x00 };
    Bytes import = name(module), exports = name("g");

    append(import, name("g"));
    append(import, { 0x03, 0x7f, 0x01 });
    append(exports, { 0x03, 0x00 });
    append_section(m, 0x02, vec(1, import));
    append_section(m, 0x07, vec(1, exports));
    return m;
}

class WasmCApiLinkedGlobalTest : public CApiTestBase
{
  protected:
    void SetUp() override
    {
        CApiTestBase::SetUp();

        WASMError error = {};
        WASMModuleCommon *registered =
            wasm_runtime_load(library.data(), (uint32_t)library.size(), &error);
        ASSERT_NE(nullptr, registered) << error.text;
        ASSERT_TRUE(wasm_runtime_register_module(wasm_name_of("lib"),
                                                 registered, &error))
            << error.text;
    }

    static void instantiate(FixtureInstance &instance, wasm_store_t *store,
                            const FixtureModule &module, wasm_extern_t *import)
    {
        wasm_extern_vec_t imports = { 1, &import, 1, sizeof(import), nullptr };

        instance.init(store, module.get(), &imports);
    }

    Bytes library = library_bytes();
};

/* The instance uses the global of the module, so one of the host would be
   left with no instance. The host gives a placeholder, which becomes it. */
TEST_F(WasmCApiLinkedGlobalTest, an_import_that_the_loader_has_linked)
{
    FixtureModule user;
    user.init(store, user_bytes("lib"));
    ASSERT_NE(nullptr, user.get());

    wasm_globaltype_t *type =
        wasm_globaltype_new(wasm_valtype_new(WASM_I32), WASM_VAR);
    wasm_val_t value = val_i32(1), out = val_i32(-1);
    wasm_extern_t *of_host =
        wasm_global_as_extern(wasm_global_new(store, type, &value));
    wasm_extern_t *placeholder =
        wasm_extern_new_empty(store, WASM_EXTERN_GLOBAL);
    FixtureInstance instance;

    instantiate(instance, store, user, of_host);
    EXPECT_EQ(nullptr, instance.get());

    instantiate(instance, store, user, placeholder);
    ASSERT_NE(nullptr, instance.get());
    wasm_global_t *global = wasm_extern_as_global(placeholder);
    wasm_global_get(global, &out);
    EXPECT_EQ(40, out.of.i32);
    EXPECT_TRUE(wasm_global_same(
        global, wasm_extern_as_global(instance.export_by_name("g"))));

    wasm_globaltype_delete(type);
    wasm_extern_delete(of_host);
    wasm_extern_delete(placeholder);
}

/* A placeholder becomes a global of the store of the instance, which has its
   value, and not of the store it was made in */
TEST_F(WasmCApiLinkedGlobalTest, a_placeholder_of_another_store)
{
    wasm_store_t *other = wasm_store_new(engine);
    ASSERT_NE(nullptr, other);
    FixtureModule user, importer, importer_of_other;
    user.init(store, user_bytes("lib"));
    importer.init(store, user_bytes("env"));
    importer_of_other.init(other, user_bytes("env"));
    wasm_extern_t *placeholder =
        wasm_extern_new_empty(other, WASM_EXTERN_GLOBAL);
    FixtureInstance instance, same_store, other_store;

    instantiate(instance, store, user, placeholder);
    ASSERT_NE(nullptr, instance.get());
    wasm_ref_t *ref = wasm_global_as_ref(wasm_extern_as_global(placeholder));
    wasm_global_t *global = wasm_ref_as_global(ref);
    ASSERT_NE(nullptr, global);

    instantiate(same_store, store, importer, wasm_global_as_extern(global));
    EXPECT_NE(nullptr, same_store.get());
    instantiate(other_store, other, importer_of_other,
                wasm_global_as_extern(global));
    EXPECT_EQ(nullptr, other_store.get());

    wasm_global_delete(global);
    wasm_ref_delete(ref);
    wasm_extern_delete(placeholder);
    other_store.reset();
    importer_of_other.reset();
    wasm_store_delete(other);
}

} // namespace
