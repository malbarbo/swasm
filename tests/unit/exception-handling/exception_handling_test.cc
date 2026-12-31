/*
 * Copyright (C) 2024 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 * Changed by the authors of swasm from the file of WAMR
 */

#include "gtest/gtest.h"
#include "wasm_runtime_common.h"
#include "bh_platform.h"
#include "bh_read_file.h"

class ExceptionHandlingTest : public testing::Test
{
  protected:
    virtual void SetUp()
    {
        memset(&init_args, 0, sizeof(RuntimeInitArgs));
        init_args.mem_alloc_type = Alloc_With_Pool;
        init_args.mem_alloc_option.pool.heap_buf = global_heap_buf;
        init_args.mem_alloc_option.pool.heap_size = sizeof(global_heap_buf);
        ASSERT_EQ(wasm_runtime_full_init(&init_args), true);
    }

    virtual void TearDown() { wasm_runtime_destroy(); }

  public:
    char global_heap_buf[512 * 1024];
    RuntimeInitArgs init_args;
    char error_buf[256];
};

/*
 * try_table of the standardized exception handling proposal: a block whose
 * catch clauses sit between its block type and its body, and whose clause
 * labels are resolved outside the block. Its binary opcode 0x1f is the one
 * the loader also uses internally for WASM_OP_SET_GLOBAL_AUX_STACK, so the
 * loader rewrites it; what this checks is that a throw inside the block
 * reaches the handler with the tag's parameter on the stack.
 */
TEST_F(ExceptionHandlingTest, try_table_catches_a_throw)
{
    /*
     * (module
     *   (tag $e (param i32))
     *   (func (export "f") (param i32) (result i32)
     *     (block $handler (result i32)
     *       (try_table (result i32) (catch $e $handler)
     *         (if (local.get 0) (then (throw $e (i32.const 7))))
     *         (i32.const 100)))))
     */
    uint8_t wasm_try_table[] = {
        0x00,
        0x61,
        0x73,
        0x6D,
        0x01,
        0x00,
        0x00,
        0x00,
        /* Type section: (i32)->() and (i32)->(i32) */
        0x01,
        0x0A,
        0x02,
        0x60,
        0x01,
        0x7F,
        0x00,
        0x60,
        0x01,
        0x7F,
        0x01,
        0x7F,
        /* Function section: 1 func, type 1 */
        0x03,
        0x02,
        0x01,
        0x01,
        /* Tag section: 1 tag, attribute=0, type 0 */
        0x0D,
        0x03,
        0x01,
        0x00,
        0x00,
        /* Export: "f" = func 0 */
        0x07,
        0x05,
        0x01,
        0x01,
        0x66,
        0x00,
        0x00,
        /* Code section */
        0x0A,
        0x1A,
        0x01,
        0x18,
        0x00, /* body size=24, 0 locals */
        0x02,
        0x7F, /* block (result i32) */
        0x1F,
        0x7F, /* try_table (result i32) */
        0x01,
        0x00,
        0x00,
        0x00, /* 1 clause: catch tag 0 -> label 0 */
        0x20,
        0x00, /* local.get 0 */
        0x04,
        0x40, /* if */
        0x41,
        0x07, /* i32.const 7 */
        0x08,
        0x00, /* throw tag 0 */
        0x0B, /* end if */
        0x41,
        0xE4,
        0x00, /* i32.const 100 */
        0x0B, /* end try_table */
        0x0B, /* end block */
        0x0B, /* end func */
    };

    memset(error_buf, 0, sizeof(error_buf));
    wasm_module_t module = wasm_runtime_load(
        wasm_try_table, sizeof(wasm_try_table), error_buf, sizeof(error_buf));
    ASSERT_NE(module, nullptr) << "Module load failed: " << error_buf;

    wasm_module_inst_t inst = wasm_runtime_instantiate(
        module, 8192, 8192, error_buf, sizeof(error_buf));
    ASSERT_NE(inst, nullptr) << "Instantiation failed: " << error_buf;

    wasm_function_inst_t func =
        wasm_runtime_lookup_function(inst, wasm_name_of("f"));
    ASSERT_NE(func, nullptr) << "Function 'f' should be found";

    wasm_exec_env_t exec_env = wasm_runtime_create_exec_env(inst, 8192);
    ASSERT_NE(exec_env, nullptr) << "Failed to create exec env";

    /* nothing thrown: the block's own value comes out */
    uint32_t argv[1] = { 0 };
    ASSERT_TRUE(wasm_runtime_call_wasm(exec_env, func, 1, argv))
        << wasm_runtime_get_exception(inst);
    EXPECT_EQ(argv[0], 100u);

    /* thrown: the handler gets the tag's parameter */
    argv[0] = 1;
    ASSERT_TRUE(wasm_runtime_call_wasm(exec_env, func, 1, argv))
        << wasm_runtime_get_exception(inst);
    EXPECT_EQ(argv[0], 7u);

    wasm_runtime_destroy_exec_env(exec_env);
    wasm_runtime_deinstantiate(inst);
    wasm_runtime_unload(module);
}

/*
 * Test that a WASM module with exception handling (try/catch/throw)
 * can load and instantiate correctly when exception handling is enabled.
 */
TEST_F(ExceptionHandlingTest, load_module_with_exception_handling)
{
    /*
     * Minimal WASM module with exception handling:
     *   - Tag section (id=13): 1 tag, type 0 (no params)
     *   - Function with try/catch_all/end that does nothing
     */
    uint8_t wasm_eh[] = {
        0x00,
        0x61,
        0x73,
        0x6D,
        0x01,
        0x00,
        0x00,
        0x00,
        /* Type section: 1 type, () -> () */
        0x01,
        0x04,
        0x01,
        0x60,
        0x00,
        0x00,
        /* Function section: 1 func, type 0 */
        0x03,
        0x02,
        0x01,
        0x00,
        /* Tag section (id=13): 1 tag, attribute=0, type=0 */
        0x0D,
        0x03,
        0x01,
        0x00,
        0x00,
        /* Export: "f" = func 0 */
        0x07,
        0x05,
        0x01,
        0x01,
        0x66,
        0x00,
        0x00,
        /* Code section */
        0x0A,
        0x08,
        0x01,
        0x06,
        0x00, /* body size=6, 0 locals */
        0x06,
        0x40, /* try (void) */
        0x19, /* catch_all */
        0x0B, /* end try */
        0x0B, /* end func */
    };

    memset(error_buf, 0, sizeof(error_buf));
    wasm_module_t module = wasm_runtime_load(wasm_eh, sizeof(wasm_eh),
                                             error_buf, sizeof(error_buf));

#if WASM_ENABLE_FAST_INTERP != 0
    /* fast-interp runs try_table only: it refuses the legacy instructions
       when it loads them, rather than failing when it reaches them */
    ASSERT_EQ(module, nullptr) << "fast-interp should refuse legacy try";
    EXPECT_NE(strstr(error_buf, "legacy exception handling"), nullptr)
        << error_buf;
    return;
#endif
    ASSERT_NE(module, nullptr) << "Module load failed: " << error_buf;

    wasm_module_inst_t inst = wasm_runtime_instantiate(
        module, 8192, 8192, error_buf, sizeof(error_buf));
    ASSERT_NE(inst, nullptr) << "Instantiation failed: " << error_buf;

    wasm_function_inst_t func =
        wasm_runtime_lookup_function(inst, wasm_name_of("f"));
    ASSERT_NE(func, nullptr) << "Function 'f' should be found";

    wasm_exec_env_t exec_env = wasm_runtime_create_exec_env(inst, 8192);
    ASSERT_NE(exec_env, nullptr) << "Failed to create exec env";

    bool ok = wasm_runtime_call_wasm(exec_env, func, 0, NULL);
    ASSERT_TRUE(ok) << "wasm_runtime_call_wasm failed: "
                    << wasm_runtime_get_exception(inst);

    wasm_runtime_destroy_exec_env(exec_env);
    wasm_runtime_deinstantiate(inst);
    wasm_runtime_unload(module);
}

/* the two instances call_in_other goes between */
static wasm_module_inst_t insts[2];

/* A module of wasm-apps/, loaded and instantiated with an exec env, all
   freed when the test ends, even if an assertion stops it early */
struct LoadedModule {
    uint8 *buf = nullptr;
    wasm_module_t module = nullptr;
    wasm_module_inst_t inst = nullptr;
    /* a second instance of the module, if the test asks for one */
    wasm_module_inst_t other = nullptr;
    wasm_exec_env_t exec_env = nullptr;
    char error_buf[128] = { 0 };

    explicit LoadedModule(const char *file)
    {
        uint32 size;

        if (!(buf = (uint8 *)bh_read_file_to_buffer(file, &size)))
            snprintf(error_buf, sizeof(error_buf), "cannot read %s", file);
        else if ((module = wasm_runtime_load(buf, size, error_buf,
                                             sizeof(error_buf)))
                 && (inst = wasm_runtime_instantiate(
                         module, 8192, 8192, error_buf, sizeof(error_buf))))
            exec_env = wasm_runtime_create_exec_env(inst, 8192);
    }

    ~LoadedModule()
    {
        if (exec_env)
            wasm_runtime_destroy_exec_env(exec_env);
        if (other)
            wasm_runtime_deinstantiate(other);
        if (inst)
            wasm_runtime_deinstantiate(inst);
        if (module)
            wasm_runtime_unload(module);
        if (buf)
            wasm_runtime_free(buf);
    }

    bool instantiate_other()
    {
        other = wasm_runtime_instantiate(module, 8192, 8192, error_buf,
                                         sizeof(error_buf));
        insts[0] = inst;
        insts[1] = other;
        return other != nullptr;
    }

    /* call the export func, which takes nothing and returns an i32 */
    bool call(const char *func, uint32 *result)
    {
        uint32 argv[1] = { 0 };
        bool ok = wasm_runtime_call_wasm(
            exec_env, wasm_runtime_lookup_function(inst, wasm_name_of(func)), 0,
            argv);

        *result = argv[0];
        return ok;
    }
};

/* Set on inst an exception got from wasm_runtime_get_exception, which
   starts with "Exception: " */
static void
set_exception_again(wasm_module_inst_t inst, const char *exception)
{
    wasm_runtime_set_exception(inst, exception + strlen("Exception: "));
}

/* the function reenter calls after throw_inner */
static const char *reenter_calls;

/* The native function of pending_exception_gc.wat: a call into wasm that
   ends with an uncaught exception, a call to reenter_calls, and a return with
   the exception still set, for the wasm function that called this one */
static void
reenter(wasm_exec_env_t exec_env)
{
    wasm_module_inst_t inst = wasm_runtime_get_module_inst(exec_env);
    wasm_function_inst_t throw_inner =
        wasm_runtime_lookup_function(inst, wasm_name_of("throw_inner"));
    wasm_function_inst_t churn =
        wasm_runtime_lookup_function(inst, wasm_name_of(reenter_calls));
    char exception[128];

    if (wasm_runtime_call_wasm(exec_env, throw_inner, 0, NULL))
        return;
    snprintf(exception, sizeof(exception), "%s",
             wasm_runtime_get_exception(inst));
    wasm_runtime_clear_exception(inst);
    if (!wasm_runtime_call_wasm(exec_env, churn, 0, NULL))
        return;
    set_exception_again(inst, exception);
}

/* Call outer of pending_exception_gc.wat, where reenter calls inner after
   throw_inner, and return the value it caught */
static uint32
outer_after(const char *inner)
{
    static NativeSymbol natives[] = {
        { WASM_NAME("reenter"), (void *)reenter, "()", NULL },
    };
    uint32 result = 0;

    EXPECT_TRUE(wasm_runtime_register_natives(wasm_name_of("env"), natives, 1));
    LoadedModule m("pending_exception_gc.wasm");
    EXPECT_NE(m.exec_env, nullptr) << m.error_buf;
    reenter_calls = inner;
    if (m.exec_env) {
        EXPECT_TRUE(m.call("outer", &result))
            << wasm_runtime_get_exception(m.inst);
    }
    return result;
}

/*
 * An exception's values are not on any frame while it is pending: a native
 * function can hold one, and call into wasm, which can collect, before it
 * passes the exception on. A reference among its values is a root then.
 */
TEST_F(ExceptionHandlingTest, pending_exception_keeps_its_references)
{
    EXPECT_EQ(outer_after("churn"), 12345u);
}

/* Nor does a throw that wasm catches while the native function holds it */
TEST_F(ExceptionHandlingTest, pending_exception_outlives_another_throw)
{
    EXPECT_EQ(outer_after("throw_and_catch"), 12345u);
}

/* The natives of held_after_trap.wat. hold passes on the exception of
   throw1 after a call to trap_via_native, where convert turns the exception
   of throw2 into a trap. */
static void
convert(wasm_exec_env_t exec_env)
{
    wasm_module_inst_t inst = wasm_runtime_get_module_inst(exec_env);

    wasm_runtime_call_wasm(
        exec_env, wasm_runtime_lookup_function(inst, wasm_name_of("throw2")), 0,
        NULL);
    wasm_runtime_set_exception(inst, "converted");
}

static void
hold(wasm_exec_env_t exec_env)
{
    wasm_module_inst_t inst = wasm_runtime_get_module_inst(exec_env);
    char exception[128];

    if (wasm_runtime_call_wasm(
            exec_env,
            wasm_runtime_lookup_function(inst, wasm_name_of("throw1")), 0,
            NULL))
        return;
    snprintf(exception, sizeof(exception), "%s",
             wasm_runtime_get_exception(inst));
    wasm_runtime_clear_exception(inst);
    wasm_runtime_call_wasm(
        exec_env,
        wasm_runtime_lookup_function(inst, wasm_name_of("trap_via_native")), 0,
        NULL);
    wasm_runtime_clear_exception(inst);
    set_exception_again(inst, exception);
}

/* A call that ends with a trap has no exception of its own, even if one was
   raised in it */
TEST_F(ExceptionHandlingTest, pending_exception_outlives_a_trap)
{
    static NativeSymbol natives[] = {
        { WASM_NAME("hold"), (void *)hold, "()", NULL },
        { WASM_NAME("convert"), (void *)convert, "()", NULL },
    };
    ASSERT_TRUE(wasm_runtime_register_natives(wasm_name_of("env"), natives, 2));

    LoadedModule m("held_after_trap.wasm");
    ASSERT_NE(m.exec_env, nullptr) << m.error_buf;
    uint32 result;
    ASSERT_TRUE(m.call("outer", &result)) << wasm_runtime_get_exception(m.inst);
    EXPECT_EQ(result, 1u);
}

/* Call func of the instance that isn't exec_env's, and pass the exception it
   ends with on to the wasm function that called the native one */
static void
call_in_other(wasm_exec_env_t exec_env, const char *func)
{
    wasm_module_inst_t inst = wasm_runtime_get_module_inst(exec_env);
    wasm_module_inst_t other = insts[inst == insts[0]];
    char exception[128];
    bool ok;

    wasm_runtime_set_module_inst(exec_env, other);
    ok = wasm_runtime_call_wasm(
        exec_env, wasm_runtime_lookup_function(other, wasm_name_of(func)), 0,
        NULL);
    wasm_runtime_set_module_inst(exec_env, inst);
    if (ok)
        return;
    snprintf(exception, sizeof(exception), "%s",
             wasm_runtime_get_exception(other));
    wasm_runtime_clear_exception(other);
    set_exception_again(inst, exception);
}

/* The native function of tag_per_instance.wat */
static void
throw_in_other(wasm_exec_env_t exec_env)
{
    call_in_other(exec_env, "throw_inner");
}

/*
 * Two instances of one module have distinct tags: a catch of a tag of one
 * does not take an exception of the other's.
 */
TEST_F(ExceptionHandlingTest, tags_of_another_instance_differ)
{
    static NativeSymbol natives[] = {
        { WASM_NAME("throw_in_other"), (void *)throw_in_other, "()", NULL },
    };
    ASSERT_TRUE(wasm_runtime_register_natives(wasm_name_of("env"), natives, 1));

    LoadedModule m("tag_per_instance.wasm");
    ASSERT_NE(m.exec_env, nullptr) << m.error_buf;
    ASSERT_TRUE(m.instantiate_other()) << m.error_buf;
    uint32 result;
    ASSERT_TRUE(m.call("catch_from_other", &result))
        << wasm_runtime_get_exception(m.inst);
    EXPECT_EQ(result, 99u);
}

/*
 * The tag and the objects of an exception of another GC heap may be gone
 * before an exnref is, so there is no exnref of it.
 */
TEST_F(ExceptionHandlingTest, no_exnref_of_another_heap)
{
    static NativeSymbol natives[] = {
        { WASM_NAME("throw_in_other"), (void *)throw_in_other, "()", NULL },
    };
    ASSERT_TRUE(wasm_runtime_register_natives(wasm_name_of("env"), natives, 1));

    LoadedModule m("exnref_other_heap.wasm");
    ASSERT_NE(m.exec_env, nullptr) << m.error_buf;
    ASSERT_TRUE(m.instantiate_other()) << m.error_buf;
    uint32 result;
    EXPECT_FALSE(m.call("keep_from_other", &result));
    const char *exception = wasm_runtime_get_exception(m.inst);
    ASSERT_NE(exception, nullptr);
    EXPECT_NE(strstr(exception, "exception of another GC heap"), nullptr)
        << exception;
    wasm_runtime_clear_exception(m.inst);

    ASSERT_TRUE(m.call("catch_from_other", &result))
        << wasm_runtime_get_exception(m.inst);
    EXPECT_EQ(result, 1u);
    ASSERT_TRUE(m.call("keep_own", &result))
        << wasm_runtime_get_exception(m.inst);
    EXPECT_EQ(result, 9u);
}

/*
 * A catch clause whose label takes no values, as a catch_all's often does,
 * has none to copy.
 */
TEST_F(ExceptionHandlingTest, catch_all_with_no_values)
{
    LoadedModule m("catch_all_no_values.wasm");
    ASSERT_NE(m.exec_env, nullptr) << m.error_buf;
    uint32 result;
    ASSERT_TRUE(m.call("f", &result)) << wasm_runtime_get_exception(m.inst);
    EXPECT_EQ(result, 42u);
}

/*
 * The values of a tag, of 4 and 8 bytes, arrive in the block of the clause
 * wherever its cells start: the counts are those of wasmtime.
 */
TEST_F(ExceptionHandlingTest, catch_values_of_mixed_sizes)
{
    LoadedModule m("catch_mixed_values.wasm");
    ASSERT_NE(m.exec_env, nullptr) << m.error_buf;
    uint32 result;
    ASSERT_TRUE(m.call("narrow_first", &result));
    EXPECT_EQ(result, 4u);
    ASSERT_TRUE(m.call("narrow_first_over_i32", &result));
    EXPECT_EQ(result, 5u);
    ASSERT_TRUE(m.call("wide_first", &result));
    EXPECT_EQ(result, 3u);
    ASSERT_TRUE(m.call("wide_first_over_i32", &result));
    EXPECT_EQ(result, 4u);
}

/*
 * The label of a clause takes the results of a block, or the params of a
 * loop, and the types of the references of the two are in one list: the
 * values are those of wasmtime, which refuses the last module too.
 */
TEST_F(ExceptionHandlingTest, catch_references_of_defined_types)
{
    LoadedModule m("catch_typed_refs.wasm");
    ASSERT_NE(m.exec_env, nullptr) << m.error_buf;
    uint32 result;
    ASSERT_TRUE(m.call("to_block", &result));
    EXPECT_EQ(result, 4321u);
    ASSERT_TRUE(m.call("to_loop", &result));
    EXPECT_EQ(result, 5432u);
    ASSERT_TRUE(m.call("to_exnref", &result));
    EXPECT_EQ(result, 42u);

    LoadedModule mistyped("catch_typed_refs_mistyped.wasm");
    EXPECT_EQ(mistyped.module, nullptr);
    EXPECT_NE(strstr(mistyped.error_buf, "catch clause label does not accept"),
              nullptr)
        << mistyped.error_buf;
}

#if WASM_ENABLE_FAST_INTERP == 0
/* The native function of legacy_rethrow_other.wat */
static void
call_other(wasm_exec_env_t exec_env, int32_t pass)
{
    call_in_other(exec_env, pass ? "pass" : "throw");
}

/* rethrow keeps the tag and the values of an exception whose tag the module
   doesn't have */
TEST_F(ExceptionHandlingTest, legacy_rethrow_of_another_instance)
{
    static NativeSymbol natives[] = {
        { WASM_NAME("call_other"), (void *)call_other, "(i)", NULL },
    };
    ASSERT_TRUE(wasm_runtime_register_natives(wasm_name_of("env"), natives, 1));

    LoadedModule m("legacy_rethrow_other.wasm");
    ASSERT_NE(m.exec_env, nullptr) << m.error_buf;
    ASSERT_TRUE(m.instantiate_other()) << m.error_buf;
    for (const char *func : { "f", "collect", "collect_other" }) {
        uint32 result;
        EXPECT_TRUE(m.call(func, &result))
            << func << ": " << wasm_runtime_get_exception(m.inst);
        EXPECT_EQ(result, 107u) << func;
    }
}

/* The exceptions that the open handlers keep for rethrow are limited, as the
   operand stack is */
TEST_F(ExceptionHandlingTest, legacy_deep_handlers)
{
    LoadedModule m("legacy_deep_handlers.wasm");
    ASSERT_NE(m.exec_env, nullptr) << m.error_buf;
    wasm_function_inst_t deep =
        wasm_runtime_lookup_function(m.inst, wasm_name_of("deep"));
    uint32 argv[1] = { 5 };
    ASSERT_TRUE(wasm_runtime_call_wasm(m.exec_env, deep, 1, argv))
        << wasm_runtime_get_exception(m.inst);
    EXPECT_EQ(argv[0], 107u);
    argv[0] = 12;
    EXPECT_FALSE(wasm_runtime_call_wasm(m.exec_env, deep, 1, argv));
    EXPECT_STREQ(wasm_runtime_get_exception(m.inst),
                 "Exception: wasm operand stack overflow");
}

#endif

/* A tag that a module imports, and one that it has, each exported */
TEST_F(ExceptionHandlingTest, descriptors_of_tags)
{
    /*
     * (module
     *   (import "m" "e" (tag (param i32)))
     *   (tag (param i64 i64))
     *   (export "a" (tag 0))
     *   (export "b" (tag 1)))
     */
    uint8_t wasm[] = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,
                       /* Type section */
                       0x01, 0x0a, 0x02, 0x60, 0x01, 0x7f, 0x00, 0x60, 0x02,
                       0x7e, 0x7e, 0x00,
                       /* Import section */
                       0x02, 0x08, 0x01, 0x01, 'm', 0x01, 'e', 0x04, 0x00, 0x00,
                       /* Tag section */
                       0x0d, 0x03, 0x01, 0x00, 0x01,
                       /* Export section */
                       0x07, 0x09, 0x02, 0x01, 'a', 0x04, 0x00, 0x01, 'b', 0x04,
                       0x01 };
    wasm_module_t module =
        wasm_runtime_load(wasm, sizeof(wasm), error_buf, sizeof(error_buf));
    ASSERT_NE(module, nullptr) << error_buf;

    wasm_import_t import;
    wasm_runtime_get_import_type(module, 0, &import);
    EXPECT_EQ(import.kind, WASM_IMPORT_EXPORT_KIND_TAG);
    EXPECT_FALSE(import.linked);
    EXPECT_EQ(wasm_func_type_get_param_count(import.u.tag_type), 1u);

    for (uint32_t i = 0; i < 2; i++) {
        wasm_export_t exported;
        wasm_runtime_get_export_type(module, i, &exported);
        EXPECT_EQ(exported.kind, WASM_IMPORT_EXPORT_KIND_TAG);
        EXPECT_EQ(wasm_func_type_get_param_count(exported.u.tag_type), i + 1);
    }
    wasm_runtime_unload(module);
}
