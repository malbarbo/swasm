/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* Each limit of the loader, with a module that gets to it and loads, and one
   that passes it by one */

#include <ostream>
#include <string>

#include "module_bytes.h"
#include "test_helper.h"
#include "gtest/gtest.h"

static const uint32_t MAX_16 = UINT16_MAX;

/* (func) */
static const Bytes FUNC = { 0x60, 0x00, 0x00 };

static Bytes
repeated(const Bytes &bytes, uint32_t times)
{
    Bytes result;

    append(result, bytes, times);
    return result;
}

static Bytes
joined(std::initializer_list<Bytes> parts)
{
    Bytes result;

    for (const Bytes &part : parts)
        append(result, part);
    return result;
}

/* A module with only the types */
static Bytes
types(uint32_t count, const Bytes &items)
{
    Bytes m = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 };

    append_section(m, 0x01, vec(count, items));
    return m;
}

static Bytes
with_parameters(uint32_t count)
{
    return types(
        1, joined({ { 0x60 }, vec(count, repeated({ 0x7f }, count)), { 0 } }));
}

static Bytes
with_results(uint32_t count)
{
    return types(
        1, joined({ { 0x60, 0 }, vec(count, repeated({ 0x7f }, count)) }));
}

static Bytes
with_equal_types(uint32_t count)
{
    return types(count, repeated(FUNC, count));
}

/* One i32, and the others, which are i32 too, in one entry */
static Bytes
with_locals(uint32_t count)
{
    Bytes m = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 }, others;

    append_leb(others, count - 1);
    append_section(m, 0x01, { 0x01, 0x60, 0x01, 0x7f, 0x00 });
    append_section(m, 0x03, { 0x01, 0x00 });
    append_section(
        m, 0x0a,
        vec(1, code_entry(joined({ { 0x01 }, others, { 0x7f } }), {})));
    return m;
}

/* The fast interpreter gives no cell to a constant */
static Bytes
with_operands(uint32_t count)
{
    return module_with(
        {}, {}, {},
        joined({ repeated({ 0x41, 0x00 }, count), repeated({ 0x1a }, count) }));
}

/* The function is a block too */
static Bytes
with_blocks(uint32_t count)
{
    return module_with({}, {}, {},
                       joined({ repeated({ 0x02, 0x40 }, count - 1),
                                repeated({ 0x0b }, count - 1) }));
}

#if WASM_ENABLE_GC != 0
static Bytes
with_fields(uint32_t count)
{
    /* of i8 */
    return types(
        1, joined({ { 0x5f }, vec(count, repeated({ 0x78, 0x00 }, count)) }));
}

static Bytes
with_group_types(uint32_t count)
{
    return types(1, joined({ { 0x4e }, vec(count, repeated(FUNC, count)) }));
}

/* (sub (func)), and types that each have the one before it as its parent */
static Bytes
with_types_over_one(uint32_t count)
{
    Bytes items = { 0x50, 0x00 };

    append(items, FUNC);
    for (uint32_t i = 0; i < count; i++) {
        append(items, { 0x50, 0x01 });
        append_leb(items, i);
        append(items, FUNC);
    }
    return types(count + 1, items);
}

/* The parameters are (ref null 0), and so are as many results */
static Bytes
with_type_references(uint32_t count)
{
    uint32_t results = count / 2, params = count - results;

    return types(2,
                 joined({ FUNC,
                          { 0x60 },
                          vec(params, repeated({ 0x63, 0x00 }, params)),
                          vec(results, repeated({ 0x63, 0x00 }, results)) }));
}
#endif

/* The limit that refuses the module, or none if it loads */
static WASMLimit
limit_of(Bytes bytes)
{
    WASMError error = {};
    wasm_module_t module =
        wasm_runtime_load(bytes.data(), (uint32_t)bytes.size(), &error);

    if (module) {
        wasm_runtime_unload(module);
        return WASM_LIMIT_NONE;
    }
    EXPECT_EQ(error.kind, WASM_ERROR_LIMIT) << error.text;
    return error.limit;
}

struct LimitCase {
    const char *name;
    Bytes (*module)(uint32_t count);
    uint32_t max;
    WASMLimit limit;
};

static void
PrintTo(const LimitCase &limit_case, std::ostream *os)
{
    *os << limit_case.name;
}

class LimitsTest : public testing::TestWithParam<LimitCase>
{
  protected:
    WasmRuntimeRAII<64 * 1024 * 1024> runtime;
};

TEST_P(LimitsTest, TheModuleLoadsUntilTheLimit)
{
    const LimitCase &it = GetParam();

    EXPECT_EQ(limit_of(it.module(it.max)), WASM_LIMIT_NONE);
    EXPECT_EQ(limit_of(it.module(it.max + 1)), it.limit);
}

INSTANTIATE_TEST_SUITE_P(
    Limits, LimitsTest,
    testing::Values(
        LimitCase{ "parameters", with_parameters, MAX_16,
                   WASM_LIMIT_PARAMETERS },
        LimitCase{ "results", with_results, MAX_16, WASM_LIMIT_RESULTS },
        LimitCase{ "equal_types", with_equal_types, MAX_16,
                   WASM_LIMIT_EQUAL_TYPES },
#if WASM_ENABLE_GC != 0
        LimitCase{ "fields", with_fields, MAX_16, WASM_LIMIT_FIELDS },
        LimitCase{ "group_types", with_group_types, MAX_16,
                   WASM_LIMIT_GROUP_TYPES },
        LimitCase{ "type_depth", with_types_over_one, MAX_16,
                   WASM_LIMIT_TYPE_DEPTH },
#endif
#if WASM_ENABLE_FAST_INTERP != 0
        LimitCase{ "function_size", with_locals, INT16_MAX - 1,
                   WASM_LIMIT_FUNCTION_SIZE },
#else
        LimitCase{ "locals", with_locals, MAX_16, WASM_LIMIT_LOCALS },
#endif
        LimitCase{ "operand_stack", with_operands, MAX_16,
                   WASM_LIMIT_OPERAND_STACK },
        LimitCase{ "blocks", with_blocks, MAX_16, WASM_LIMIT_BLOCKS }),
    [](const testing::TestParamInfo<LimitCase> &info) {
        return std::string(info.param.name);
    });

#if WASM_ENABLE_FAST_INTERP != 0
/* No module gets to this limit in the fast interpreter, whose cells of a
   function are half as many */
TEST_F(LimitsTest, LocalsPastWhatAnyInterpreterHas)
{
    EXPECT_EQ(limit_of(with_locals(MAX_16)), WASM_LIMIT_FUNCTION_SIZE);
    EXPECT_EQ(limit_of(with_locals(MAX_16 + 1)), WASM_LIMIT_LOCALS);
}
#endif

#if WASM_ENABLE_GC != 0
/* A reference takes two cells where a pointer has 64 bits, so there the cells
   of the parameters end before the references */
TEST_F(LimitsTest, ReferencesToTypes)
{
    EXPECT_EQ(limit_of(with_type_references(MAX_16)),
              sizeof(void *) == 8 ? WASM_LIMIT_PARAMETERS : WASM_LIMIT_NONE);
    EXPECT_EQ(limit_of(with_type_references(MAX_16 + 1)),
              WASM_LIMIT_TYPE_REFERENCES);
}
#endif
