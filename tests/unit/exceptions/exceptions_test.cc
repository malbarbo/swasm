/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* An exception is known by its number, and its text is only to read */

#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "failing_allocator.h"
#include "linked_modules.h"
#include "loaded_module.h"
#include "gtest/gtest.h"

/* A text of the host that is the one of an exception of the runtime */
static const char TAKEN_TEXT[] = "uncaught wasm exception";

/* What the function of the host does */
static std::function<void(wasm_exec_env_t, wasm_module_inst_t)> on_host;

static void
host(wasm_exec_env_t exec_env)
{
    on_host(exec_env, wasm_runtime_get_module_inst(exec_env));
}

static std::string
name_of_exception(wasm_module_inst_t inst)
{
    return wasm_exception_name(wasm_runtime_get_exception_id(inst));
}

class ExceptionsTest : public testing::Test
{
  protected:
    void SetUp() override
    {
        static NativeSymbol natives[] = {
            { WASM_NAME("host"), (void *)host, "()", NULL },
        };

        on_host = [](wasm_exec_env_t, wasm_module_inst_t inst) {
            wasm_runtime_set_exception(inst, TAKEN_TEXT);
        };
        ASSERT_TRUE(
            wasm_runtime_register_natives(wasm_name_of("env"), natives, 1));
        linked = std::make_unique<LinkedModules>(std::map<std::string, Bytes>{
            { "traps", LoadedModule::read("traps") } });
    }

    WasmRuntimeRAII<4 * 1024 * 1024> runtime;
    std::unique_ptr<LinkedModules> linked;
};

/* Call each function, whose exception has the number of its name */
static void
expect_exceptions(const char *fixture, const std::vector<const char *> &names)
{
    LoadedModule module(fixture);

    ASSERT_TRUE(module.instantiate());
    for (const char *name : names) {
        SCOPED_TRACE(name);
        module.call(name);
        EXPECT_EQ(name_of_exception(module.inst), name) << module.exception();
    }
}

TEST_F(ExceptionsTest, TheNumberSaysWhatHappened)
{
    expect_exceptions("traps", {
                                   "WASM_EXCE_UNREACHABLE",
                                   "WASM_EXCE_MEMORY_OUT_OF_BOUNDS",
                                   "WASM_EXCE_TABLE_OUT_OF_BOUNDS",
                                   "WASM_EXCE_ARRAY_OUT_OF_BOUNDS",
                                   "WASM_EXCE_INTEGER_DIVIDE_BY_ZERO",
                                   "WASM_EXCE_INTEGER_OVERFLOW",
                                   "WASM_EXCE_INVALID_CONVERSION",
                                   "WASM_EXCE_UNDEFINED_ELEMENT",
                                   "WASM_EXCE_UNINITIALIZED_ELEMENT",
                                   "WASM_EXCE_CALL_TYPE_MISMATCH",
                                   "WASM_EXCE_CAST_FAILURE",
                                   "WASM_EXCE_NULL_FUNCTION",
                                   "WASM_EXCE_NULL_STRUCT",
                                   "WASM_EXCE_NULL_ARRAY",
                                   "WASM_EXCE_NULL_I31",
                                   "WASM_EXCE_NULL_REFERENCE",
                                   "WASM_EXCE_UNCAUGHT",
                                   "WASM_EXCE_OPERAND_STACK_OVERFLOW",
                                   "WASM_EXCE_UNLINKED_FUNCTION",
                                   "WASM_EXCE_HOST",
                               });
}

TEST_F(ExceptionsTest, ACallToAnotherInstanceGivesItsNumber)
{
    expect_exceptions("calls_traps", {
                                         "WASM_EXCE_UNREACHABLE",
                                         "WASM_EXCE_UNCAUGHT",
                                         "WASM_EXCE_HOST",
                                         "WASM_EXCE_UNLINKED_FUNCTION",
                                     });
}

TEST_F(ExceptionsTest, AFullHeapOfFunctionsHasItsNumber)
{
    LoadedModule module("functions");

    ASSERT_TRUE(module.instantiate());
    module.call("fill");
    EXPECT_EQ(wasm_runtime_get_exception_id(module.inst), WASM_EXCE_CREATE_FUNC)
        << module.exception();
}

TEST_F(ExceptionsTest, ATextOfTheHostIsNotOneOfTheRuntime)
{
    LoadedModule module("traps");

    ASSERT_TRUE(module.instantiate());
    wasm_runtime_set_exception(module.inst, TAKEN_TEXT);
    EXPECT_EQ(wasm_runtime_get_exception_id(module.inst), WASM_EXCE_HOST);
    EXPECT_EQ(module.exception(), std::string("Exception: ") + TAKEN_TEXT);

    wasm_runtime_set_exception_id(module.inst, WASM_EXCE_UNCAUGHT);
    EXPECT_EQ(wasm_runtime_get_exception_id(module.inst), WASM_EXCE_UNCAUGHT);
    EXPECT_EQ(module.exception(), std::string("Exception: ") + TAKEN_TEXT);

    wasm_runtime_set_exception(module.inst, nullptr);
    EXPECT_EQ(wasm_runtime_get_exception_id(module.inst), WASM_EXCE_NONE);
    EXPECT_EQ(module.exception(), "");
}

TEST_F(ExceptionsTest, AnEmptyTextIsAnException)
{
    LoadedModule module("traps");

    ASSERT_TRUE(module.instantiate());
    wasm_runtime_set_exception(module.inst, "");
    EXPECT_EQ(wasm_runtime_get_exception_id(module.inst), WASM_EXCE_HOST);
    wasm_runtime_clear_exception(module.inst);
    EXPECT_EQ(wasm_runtime_get_exception_id(module.inst), WASM_EXCE_NONE);
    module.call("nothing");
    EXPECT_EQ(wasm_runtime_get_exception_id(module.inst), WASM_EXCE_NONE);
}

TEST_F(ExceptionsTest, EachNumberHasANameAndATextOfItsOwn)
{
    LoadedModule module("traps");
    std::set<std::string> names, texts;

    ASSERT_TRUE(module.instantiate());
    for (int id = WASM_EXCE_NONE + 1; id < WASM_EXCE_COUNT; id++) {
        const char *name = wasm_exception_name((WASMExceptionId)id);

        ASSERT_NE(name, nullptr) << id;
        EXPECT_TRUE(names.insert(name).second) << name;
        wasm_runtime_set_exception_id(module.inst, (WASMExceptionId)id);
        EXPECT_EQ(wasm_runtime_get_exception_id(module.inst), id);
        EXPECT_TRUE(texts.insert(module.exception()).second) << name;
    }
    EXPECT_EQ(wasm_exception_name(WASM_EXCE_COUNT), nullptr);
}

/* Call the export throws, and clear its exception, which stays held */
static void
throw_and_clear(wasm_exec_env_t exec_env, wasm_module_inst_t inst)
{
    EXPECT_FALSE(wasm_runtime_call_wasm(
        exec_env, wasm_runtime_lookup_function(inst, wasm_name_of("throws")), 0,
        nullptr));
    EXPECT_EQ(wasm_runtime_get_exception_id(inst), WASM_EXCE_UNCAUGHT);
    wasm_runtime_clear_exception(inst);
}

TEST_F(ExceptionsTest, NoCatchTakesATextOfTheHost)
{
    LoadedModule module("traps");

    ASSERT_TRUE(module.instantiate());
    for (const char *text :
         { "uncaught wasm exception", "exception thrown by stdc++" }) {
        SCOPED_TRACE(text);
        on_host = [text](wasm_exec_env_t exec_env, wasm_module_inst_t inst) {
            throw_and_clear(exec_env, inst);
            wasm_runtime_set_exception(inst, text);
        };
        EXPECT_EQ(module.call("catches"), Values{});
        EXPECT_EQ(wasm_runtime_get_exception_id(module.inst), WASM_EXCE_HOST);
    }
}

TEST_F(ExceptionsTest, ACatchTakesTheNumberThatTheHostSets)
{
    LoadedModule module("traps");

    ASSERT_TRUE(module.instantiate());
    for (WASMExceptionId id : { WASM_EXCE_UNCAUGHT, WASM_EXCE_THROWN_BY_CXX }) {
        SCOPED_TRACE(wasm_exception_name(id));
        on_host = [id](wasm_exec_env_t exec_env, wasm_module_inst_t inst) {
            throw_and_clear(exec_env, inst);
            wasm_runtime_set_exception_id(inst, id);
        };
        EXPECT_EQ(module.call("catches"), Values{ i32(1) });
        EXPECT_EQ(module.exception(), "");
    }
}

/* Load the module and make an instance of it, and return the error of the one
   that fails */
static WASMError
error_of(Bytes bytes)
{
    WASMError error = {};
    wasm_module_t module =
        wasm_runtime_load(bytes.data(), (uint32_t)bytes.size(), &error);

    if (!module)
        return error;
    wasm_module_inst_t inst = wasm_runtime_instantiate(module, 8192, 0, &error);
    if (inst)
        wasm_runtime_deinstantiate(inst);
    wasm_runtime_unload_registered_module(module);
    return error;
}

static const Bytes HEADER = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 };

/* (module (type (func)) (func (type 0) body) (start 0)) */
static Bytes
module_that_starts(const Bytes &body)
{
    Bytes m = HEADER, code = { 0x01 };

    append(code, code_entry({ 0x00 }, body));
    append_section(m, 0x01, { 0x01, 0x60, 0x00, 0x00 });
    append_section(m, 0x03, { 0x01, 0x00 });
    append_section(m, 0x08, { 0x00 });
    append_section(m, 0x0a, code);
    return m;
}

/* A module with a table with no element, and a segment that writes one */
static Bytes
module_with_an_element_past_the_table()
{
    Bytes m = HEADER, code = { 0x01 };

    append(code, code_entry({ 0x00 }, {}));
    append_section(m, 0x01, { 0x01, 0x60, 0x00, 0x00 });
    append_section(m, 0x03, { 0x01, 0x00 });
    append_section(m, 0x04, { 0x01, 0x70, 0x00, 0x00 });
    append_section(m, 0x09, { 0x01, 0x00, 0x41, 0x00, 0x0b, 0x01, 0x00 });
    append_section(m, 0x0a, code);
    return m;
}

typedef FailingAllocTest ErrorsTest;

TEST_F(ErrorsTest, AnInvalidModuleIsNoTrap)
{
    for (const Bytes &bytes : { Bytes{ 0x00 }, HEADER, /* valid until here */
                                module_with({}, { 0x7f }, {}, {}) }) {
        WASMError error = error_of(bytes);

        EXPECT_EQ(error.kind, WASM_ERROR_INVALID) << error.text;
        EXPECT_EQ(error.exception, WASM_EXCE_NONE) << error.text;
        EXPECT_EQ(error.text[0] == 0, bytes == HEADER) << error.text;
    }
}

TEST_F(ErrorsTest, WhatStopsAnInstantiationHasItsNumber)
{
    const struct {
        Bytes bytes;
        WASMExceptionId exception;
    } cases[] = {
        { module_that_starts({ 0x00 }), WASM_EXCE_UNREACHABLE },
        /* (data (i32.const 65536) "a") */
        { data_module({ 0x01, 0x00, 0x41, 0x80, 0x80, 0x04, 0x0b, 0x01, 'a' }),
          WASM_EXCE_MEMORY_OUT_OF_BOUNDS },
        { module_with_an_element_past_the_table(),
          WASM_EXCE_TABLE_OUT_OF_BOUNDS },
    };

    for (const auto &it : cases) {
        WASMError error = error_of(it.bytes);

        SCOPED_TRACE(wasm_exception_name(it.exception));
        EXPECT_EQ(error.kind, WASM_ERROR_TRAP) << error.text;
        EXPECT_EQ(error.exception, it.exception) << error.text;
        EXPECT_EQ(std::string(error.text + error.reason).find("WASM module"),
                  std::string::npos)
            << error.text;
    }
}

/* Whichever allocation of the instantiation fails, the error says that there
   was no memory, and not that the module is wrong */
TEST_F(ErrorsTest, AnInstantiationWithNoMemorySaysSo)
{
    bool failed = true;
    uint32_t refused = 0;
    int64_t blocks = 0;

    for (int n = 0; failed; n++) {
        Bytes bytes = LoadedModule::read("constants");
        WASMError error = {};
        wasm_module_inst_t inst = nullptr;
        /* again each time, for a module keeps what its first instance makes */
        wasm_module_t module =
            wasm_runtime_load(bytes.data(), (uint32_t)bytes.size(), &error);

        ASSERT_NE(module, nullptr) << error.text;
        failed = fails_allocation(n, [&] {
            inst = wasm_runtime_instantiate(module, 8192, 0, &error);
        });
        if (inst)
            wasm_runtime_deinstantiate(inst);
        else {
            refused++;
            EXPECT_TRUE(error.kind == WASM_ERROR_NO_MEMORY
                        || error.exception == WASM_EXCE_CREATE_RTT_OBJECT)
                << n << ": " << error.text;
        }
        wasm_runtime_unload_registered_module(module);
        /* the runtime keeps the table of the types after the first load */
        if (n == 0)
            blocks = failing_alloc_live_blocks;
        EXPECT_EQ(failing_alloc_live_blocks, blocks) << n;
    }
    EXPECT_GT(refused, 0u);
}
