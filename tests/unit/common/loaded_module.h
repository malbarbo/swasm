/*
 * Copyright (C) 2026 Intel Corporation.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#pragma once

#include <cstring>
#include <fstream>
#include <iterator>
#include <ostream>
#include <string>
#include <vector>

#include "module_bytes.h"
#include "test_helper.h"
#include "wasm_export.h"
#include "gtest/gtest.h"

/* A value of a wasm function: its type, as the binary format encodes it, and
   its bits, so that two floats are equal only when they are the same */
struct Value {
    uint8_t type;
    uint64_t bits;

    bool operator==(const Value &other) const
    {
        return type == other.type && bits == other.bits;
    }
};

typedef std::vector<Value> Values;

static inline std::ostream &
operator<<(std::ostream &out, const Value &value)
{
    return out << "type 0x" << std::hex << (int)value.type << " bits 0x"
               << value.bits << std::dec;
}

static inline Value
i32(int32_t value)
{
    return { 0x7f, (uint32_t)value };
}

static inline Value
i64(int64_t value)
{
    return { 0x7e, (uint64_t)value };
}

static inline Value
f32(float value)
{
    uint32_t bits;

    memcpy(&bits, &value, sizeof(bits));
    return { 0x7d, bits };
}

static inline Value
f64(double value)
{
    uint64_t bits;

    memcpy(&bits, &value, sizeof(bits));
    return { 0x7c, bits };
}

/* The types of values, as the binary format encodes them */
static inline Bytes
types_of(const Values &values)
{
    Bytes types;

    for (const Value &value : values)
        types.push_back(value.type);
    return types;
}

/* A module that is loaded, and its instance */
class LoadedModule
{
  public:
    /* freeable says that the bytes are freed before the module is, so the
       loader copies what it keeps of them */
    explicit LoadedModule(const Bytes &wasm, bool freeable = false)
      : bytes(wasm)
    {
        LoadArgs args = {};

        args.name = (char *)"";
        args.wasm_binary_freeable = freeable;
        module = wasm_runtime_load_ex(bytes.data(), (uint32_t)bytes.size(),
                                      &args, error, sizeof(error));
        EXPECT_NE(module, nullptr) << error;
    }

    /* The fixture that the build makes from the .wat of this name */
    explicit LoadedModule(const char *fixture, bool freeable = false)
      : LoadedModule(read(fixture), freeable)
    {
    }

    ~LoadedModule()
    {
        if (exec_env)
            wasm_runtime_destroy_exec_env(exec_env);
        if (inst)
            wasm_runtime_deinstantiate(inst);
        if (module)
            wasm_runtime_unload(module);
    }

    LoadedModule(const LoadedModule &) = delete;
    LoadedModule &operator=(const LoadedModule &) = delete;

    bool instantiate(uint32_t stack_size = 64 * 1024)
    {
        if (!module)
            return false;
        inst = wasm_runtime_instantiate(module, stack_size, 0, error,
                                        sizeof(error));
        EXPECT_NE(inst, nullptr) << error;
        if (inst)
            exec_env = wasm_runtime_create_exec_env(inst, stack_size);
        return exec_env != nullptr;
    }

    /* Call an exported function; a trap gives no result, and leaves its
       message in exception() */
    Values call(const std::string &name, const Values &args = {})
    {
        wasm_function_inst_t func = wasm_runtime_lookup_function(
            inst, WASMName{ name.data(), (uint32_t)name.size() });
        std::vector<wasm_val_t> params(args.size()), results;
        Values values;

        EXPECT_NE(func, nullptr) << name;
        if (!func)
            return values;
        for (size_t i = 0; i < args.size(); i++) {
            params[i].kind = kind_of(args[i].type);
            memcpy(&params[i].of, &args[i].bits, sizeof(args[i].bits));
        }
        results.resize(wasm_func_get_result_count(func, inst));
        wasm_runtime_clear_exception(inst);
        if (!wasm_runtime_call_wasm_a(exec_env, func, (uint32_t)results.size(),
                                      results.data(), (uint32_t)params.size(),
                                      params.data()))
            return values;
        for (const wasm_val_t &result : results) {
            switch (result.kind) {
                case WASM_I32:
                    values.push_back(i32(result.of.i32));
                    break;
                case WASM_I64:
                    values.push_back(i64(result.of.i64));
                    break;
                case WASM_F32:
                    values.push_back(f32(result.of.f32));
                    break;
                case WASM_F64:
                    values.push_back(f64(result.of.f64));
                    break;
                default:
                    ADD_FAILURE() << name << ": a result of another type";
                    break;
            }
        }
        return values;
    }

    std::string exception() const
    {
        const char *message = wasm_runtime_get_exception(inst);

        return message ? message : "";
    }

    wasm_module_t module = nullptr;
    wasm_module_inst_t inst = nullptr;
    wasm_exec_env_t exec_env = nullptr;

    /* the loader may write into the bytes, and the module points into them */
    Bytes bytes;

    /* The bytes of a fixture */
    static Bytes read(const char *fixture)
    {
        std::string path = get_test_binary_dir() + "/" + fixture + ".wasm";
        std::ifstream file(path, std::ios::binary);

        EXPECT_TRUE(file) << path;
        return Bytes(std::istreambuf_iterator<char>(file), {});
    }

  private:
    static wasm_valkind_t kind_of(uint8_t type)
    {
        switch (type) {
            case 0x7f:
                return WASM_I32;
            case 0x7e:
                return WASM_I64;
            case 0x7d:
                return WASM_F32;
            default:
                return WASM_F64;
        }
    }

    char error[128] = { 0 };
};

/* A call of an exported function, and its results */
struct Call {
    const char *name;
    Values args;
    Values results;
};

static inline void
expect_calls(LoadedModule &module, const std::vector<Call> &calls)
{
    for (const Call &call : calls) {
        SCOPED_TRACE(testing::Message()
                     << call.name << testing::PrintToString(call.args));
        EXPECT_EQ(module.call(call.name, call.args), call.results);
        EXPECT_EQ(module.exception(), "");
    }
}

static inline void
expect_trap(LoadedModule &module, const char *name, const Values &args,
            const char *message)
{
    SCOPED_TRACE(testing::Message() << name << testing::PrintToString(args));
    module.call(name, args);
    EXPECT_EQ(module.exception(), std::string("Exception: ") + message);
}
