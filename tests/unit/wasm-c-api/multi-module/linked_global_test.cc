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

/* (import "lib" "g" (global (mut i32))) (export "g" (global 0)) */
static Bytes
user_bytes()
{
    Bytes m = { 0x00, 'a', 's', 'm', 0x01, 0x00, 0x00, 0x00 };
    Bytes import = name("lib"), exports = name("g");

    append(import, name("g"));
    append(import, { 0x03, 0x7f, 0x01 });
    append(exports, { 0x03, 0x00 });
    append_section(m, 0x02, vec(1, import));
    append_section(m, 0x07, vec(1, exports));
    return m;
}

typedef CApiTestBase WasmCApiLinkedGlobalTest;

/* The instance uses the global of the module, so one of the host would be
   left with no instance. The host gives a placeholder, which becomes it. */
TEST_F(WasmCApiLinkedGlobalTest, an_import_that_the_loader_has_linked)
{
    Bytes library_code = library_bytes();
    WASMError error = {};
    WASMModuleCommon *registered = wasm_runtime_load(
        library_code.data(), (uint32_t)library_code.size(), &error);
    ASSERT_NE(nullptr, registered) << error.text;
    ASSERT_TRUE(
        wasm_runtime_register_module(wasm_name_of("lib"), registered, &error))
        << error.text;

    FixtureModule user;
    user.init(store, user_bytes());
    ASSERT_NE(nullptr, user.get());

    wasm_globaltype_t *type =
        wasm_globaltype_new(wasm_valtype_new(WASM_I32), WASM_VAR);
    wasm_val_t value = val_i32(1), out = val_i32(-1);
    wasm_extern_t *of_host =
        wasm_global_as_extern(wasm_global_new(store, type, &value));
    wasm_extern_t *placeholder =
        wasm_extern_new_empty(store, WASM_EXTERN_GLOBAL);
    wasm_extern_vec_t imports = { 1, &of_host, 1, sizeof(of_host), nullptr };
    FixtureInstance instance;

    instance.init(store, user.get(), &imports);
    EXPECT_EQ(nullptr, instance.get());

    imports.data = &placeholder;
    instance.init(store, user.get(), &imports);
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

} // namespace
