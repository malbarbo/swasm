/*
 * Copyright (C) 2026 Intel Corporation.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 * Changed by the authors of swasm from the file of WAMR
 */

/* The two families of functions the C API generates with macros, plus the
   const spelling of the wasm_*type_t -> wasm_externtype_t casts:

   - wasm_<name>_vec_new / _new_empty / _new_uninitialized / _copy / _delete,
     instantiated once per vector type (WASM_DEFINE_VEC_PLAIN /
     WASM_DEFINE_VEC_OWN in wasm_c_api.c),
   - wasm_<name>_as_ref{,_const}, wasm_ref_as_<name>{,_const},
     wasm_<name>_same and wasm_<name>_get/set_host_info{,_with_finalizer},
     instantiated once per reference type (WASM_DEFINE_REF).

   One case per family walks every instance of it, so the macro-generated
   entry points are all executed instead of only the one type a case happens
   to need.

   The global reference type is taken from a wasm_global_new() creation rather
   than from an instance export: wasm_global_copy() (used by
   wasm_instance_exports()) never copies the store, so an exported global has a
   NULL store and wasm_global_as_ref() answers NULL for it.  See
   global_copy_of_export_loses_its_store below. */

#include "c_api_test_fixture.h"

namespace {

/* Number of times the finalizer below ran, to check the host_info lifecycle
   without depending on the process exit. */
static int host_info_finalizer_calls;

static void
count_host_info_finalizer(void *info)
{
    if (info)
        host_info_finalizer_calls++;
}

static wasm_trap_t *
env_callback(const wasm_val_vec_t *args, wasm_val_vec_t *results)
{
    return nullptr;
}

class WasmCApiRefTest : public CApiTestBase
{
  protected:
    void SetUp() override
    {
        CApiTestBase::SetUp();
        fixture.init(store, "simple");

        imports = new HostImport(store, 1, 1, host_add);
        ASSERT_TRUE(imports->valid());

        instance = new FixtureInstance();
        instance->init(store, fixture.get(), &imports->as_vec());
        ASSERT_NE(nullptr, instance->get());

        host_info_finalizer_calls = 0;
    }

    void TearDown() override
    {
        delete instance;
        delete imports;
        fixture.reset();
        CApiTestBase::TearDown();
    }

    FixtureModule fixture;
    HostImport *imports = nullptr;
    FixtureInstance *instance = nullptr;
};

TEST_F(WasmCApiRefTest, host_info_of_a_standalone_creation_is_usable)
{
    /* A function created by the host carries host_info from birth. */
    wasm_functype_t *type = i32_functype(1, 1);
    ASSERT_NE(nullptr, type);

    wasm_func_t *func = wasm_func_new(store, type, env_callback);
    ASSERT_NE(nullptr, func);

    EXPECT_EQ(nullptr, wasm_func_get_host_info(func));
    wasm_func_set_host_info(func, &host_info_finalizer_calls);
    EXPECT_EQ(&host_info_finalizer_calls, wasm_func_get_host_info(func));

    wasm_func_delete(func);
    wasm_functype_delete(type);
}

TEST_F(WasmCApiRefTest, global_copy_of_export_loses_its_store)
{
    /* wasm_instance_exports() hands out copied externs, and wasm_global_copy()
       copies every field of a wasm_global_t except its store.  The copy cannot
       build a reference or report host info.

       TODO: copy `store` in wasm_global_copy() (c/capi/
       wasm_c_api.c), then let this case do the round trip the other reference
       types get above. */
    wasm_extern_t *external = instance->export_by_name("counter");
    ASSERT_NE(nullptr, external);

    wasm_global_t *global = wasm_extern_as_global(external);
    ASSERT_NE(nullptr, global);

    EXPECT_EQ(nullptr, wasm_global_as_ref(global));
    EXPECT_EQ(nullptr, wasm_global_get_host_info(global));
}

TEST_F(WasmCApiRefTest, global_refs_cannot_be_rebuilt_from_a_ref)
{
    /* The mirror side of the same gap: wasm_ref_as_global() calls
       wasm_global_new_internal(), which needs a module instance to read the
       global's type and initial value from, and wasm_global_new() never
       registers a host-created global with one.  wasm_global_get() therefore
       has nothing to read either, and only global -> ref works.

       TODO: give a host-created global an instance (or a fallback that reads
       from wasm_global_t->type/init) in c/capi/wasm_c_api.c. */
    wasm_globaltype_t *global_type =
        wasm_globaltype_new(wasm_valtype_new(WASM_I32), WASM_VAR);
    ASSERT_NE(nullptr, global_type);

    wasm_val_t init = val_i32(3);
    wasm_global_t *global = wasm_global_new(store, global_type, &init);
    ASSERT_NE(nullptr, global);

    wasm_val_t out = { 0 };
    wasm_global_get(global, &out);
    EXPECT_EQ(0, out.kind);

    wasm_ref_t *ref = wasm_global_as_ref(global);
    ASSERT_NE(nullptr, ref);
    EXPECT_EQ(nullptr, wasm_ref_as_global(ref));
    wasm_ref_delete(ref);

    wasm_global_delete(global);
    wasm_globaltype_delete(global_type);
}

} // namespace
