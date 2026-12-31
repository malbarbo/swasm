/*
 * Copyright (C) 2026 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include "failing_allocator.h"
#include "module_bytes.h"
#include "test_helper.h"
#include "gtest/gtest.h"

struct LoadCase {
    const char *name;
    Bytes bytes;
    /* what the loader says of the module, or NULL if it loads */
    const char *error;
};

static std::string
case_name(const testing::TestParamInfo<LoadCase> &info)
{
    return info.param.name;
}

static void
PrintTo(const LoadCase &load_case, std::ostream *os)
{
    *os << load_case.name;
}

class LoaderChecksTest : public testing::TestWithParam<LoadCase>
{
  protected:
    WasmRuntimeRAII<4 * 1024 * 1024> runtime;
};

/* Load the module of the case, and check what the loader says of it */
static void
check_load(const LoadCase &load_case)
{
    /* the loader writes to the bytes */
    Bytes bytes = load_case.bytes;
    char error_buf[128] = { 0 };
    wasm_module_t module = wasm_runtime_load(
        bytes.data(), (uint32_t)bytes.size(), error_buf, sizeof(error_buf));

    if (load_case.error) {
        EXPECT_EQ(module, nullptr);
        EXPECT_EQ(std::string(error_buf),
                  std::string("WASM module load failed: ") + load_case.error);
    }
    else {
        EXPECT_NE(module, nullptr) << error_buf;
    }
    if (module)
        wasm_runtime_unload(module);
}

TEST_P(LoaderChecksTest, Load)
{
    check_load(GetParam());
}

/* The same, in a runtime that counts the blocks it holds */
class LoaderLeaksTest
  : public FailingAllocTest
  , public testing::WithParamInterface<LoadCase>
{};

TEST_P(LoaderLeaksTest, Load)
{
    int64_t blocks = failing_alloc_live_blocks;

    check_load(GetParam());
    EXPECT_EQ(failing_alloc_live_blocks, blocks);
}

/* (func (export "run") (result i32) (i32.const 1) (i32.const 2)
     (i32.const 0) (select (result ...))), with the count of types of the
   select */
static Bytes
select_with_type_count(uint32_t count)
{
    Bytes body = { 0x41, 0x01, 0x41, 0x02, 0x41, 0x00, 0x1c };

    append_leb(body, count);
    append(body, { 0x7f });
    return module_with({}, { 0x7f }, {}, body);
}

INSTANTIATE_TEST_SUITE_P(
    SelectT, LoaderChecksTest,
    testing::Values(LoadCase{ "one_type", select_with_type_count(1), nullptr },
                    LoadCase{ "no_type", select_with_type_count(0),
                              "invalid result arity" }),
    case_name);

/* A function whose code uses the data segment 0 with an array of i8, type 0,
   in a module with the data count section */
static Bytes
array_with_data(const Bytes &body)
{
    Bytes m = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 };
    Bytes code = { 0x01 };

    append(code, code_entry({ 0x00 }, body));
    append_section(m, 0x01, { 0x02, 0x5e, 0x78, 0x01, 0x60, 0x00, 0x00 });
    append_section(m, 0x03, { 0x01, 0x01 });
    append_section(m, 0x0c, { 0x01 });
    append_section(m, 0x0a, code);
    append_section(m, 0x0b, { 0x01, 0x01, 0x01, 'a' });
    return m;
}

/* (drop (array.new_data 0 0 (i32.const 0) (i32.const 1))) */
static const Bytes array_new_data = { 0x41, 0x00, 0x41, 0x01, 0xfb,
                                      0x09, 0x00, 0x00, 0x1a };
/* (array.init_data 0 0 (array.new_default 0 (i32.const 1)) (i32.const 0)
     (i32.const 0) (i32.const 1)) */
static const Bytes array_init_data = { 0x41, 0x01, 0xfb, 0x07, 0x00,
                                       0x41, 0x00, 0x41, 0x00, 0x41,
                                       0x01, 0xfb, 0x12, 0x00, 0x00 };

INSTANTIATE_TEST_SUITE_P(
    DataCount, LoaderChecksTest,
    testing::Values(LoadCase{ "array_new_data", array_with_data(array_new_data),
                              nullptr },
                    LoadCase{ "array_init_data",
                              array_with_data(array_init_data), nullptr }),
    case_name);

/* A module with the types, given as a type section without its count, and with
   one global, given with its type and its expression */
static Bytes
types_and_global(uint8_t type_count, const Bytes &types, const Bytes &global)
{
    Bytes m = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 };

    append_section(m, 0x01, vec(type_count, types));
    append_section(m, 0x06, vec(1, global));
    return m;
}

/* A module with the types, of which the last is [] -> [i32], the type of its
   function run */
static Bytes
types_and_function(uint8_t type_count, const Bytes &types, uint8_t func_type,
                   const Bytes &body)
{
    Bytes m = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 };
    Bytes all_types = types;

    append(all_types, { 0x60, 0x00, 0x01, 0x7f });
    append_section(m, 0x01, vec(type_count + 1, all_types));
    append_section(m, 0x03, { 0x01, func_type });
    append_section(m, 0x07, { 0x01, 0x03, 'r', 'u', 'n', 0x00, 0x00 });
    append_section(m, 0x0a, vec(1, code_entry({ 0x00 }, body)));
    return m;
}

/* A module with the i32 global 0, 1, and the section that
   reads it with global.get */
static Bytes
reads_global_0(uint8_t section, const Bytes &contents)
{
    Bytes m = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 };
    Bytes global = { 0x7f, 0x00, 0x41, 0x01, 0x0b };

    if (section == 0x06) {
        append(global, contents);
        append_section(m, 0x06, vec(2, global));
        return m;
    }
    append_section(m, 0x04, { 0x01, 0x70, 0x00, 0x02 });
    append_section(m, 0x05, { 0x01, 0x00, 0x01 });
    append_section(m, 0x06, vec(1, global));
    append_section(m, section, vec(1, contents));
    return m;
}

/* (global i32 (global.get 0)), (elem (global.get 0) func) and
   (data (global.get 0) "") */
static const Bytes global_of_global = { 0x7f, 0x00, 0x23, 0x00, 0x0b };
static const Bytes elem_at_global = { 0x00, 0x23, 0x00, 0x0b, 0x00 };
static const Bytes data_at_global = { 0x00, 0x23, 0x00, 0x0b, 0x00 };

INSTANTIATE_TEST_SUITE_P(
    ConstantOfAGlobal, LoaderChecksTest,
    testing::Values(LoadCase{ "global_of_immutable",
                              reads_global_0(0x06, global_of_global), nullptr },
                    LoadCase{ "elem_at_immutable",
                              reads_global_0(0x09, elem_at_global), nullptr },
                    LoadCase{ "data_at_immutable",
                              reads_global_0(0x0b, data_at_global), nullptr }),
    case_name);

#if defined(WASM_ENABLE_SIMD) && WASM_ENABLE_SIMD != 0
/* (global v128 (v128.const i8x16 1 ...)) */
static Bytes
v128_global()
{
    Bytes global = { 0x7b, 0x00, 0xfd, 0x0c };

    append(global, { 0x01 }, 16);
    append(global, { 0x0b });
    return types_and_global(0, {}, global);
}

INSTANTIATE_TEST_SUITE_P(ConstantV128, LoaderChecksTest,
                         testing::Values(LoadCase{ "v128_const", v128_global(),
                                                   nullptr }),
                         case_name);
#endif

/* The type 0 is an empty struct, and the type 1 a struct with a field, or an
   array, of (ref null 0) */
static Bytes
with_ref(uint8_t type)
{
    return type == 0x5f ? Bytes{ 0x5f, 0x00, 0x5f, 0x01, 0x63, 0x00, 0x00 }
                        : Bytes{ 0x5f, 0x00, 0x5e, 0x63, 0x00, 0x00 };
}

/* struct.new_default, or array.new_default with the length 1, of the type 1,
   in a global and in a function */
static Bytes
default_in_global(uint8_t type)
{
    Bytes global = { 0x64, 0x01, 0x00 };

    append(global, type == 0x5f ? Bytes{ 0xfb, 0x01, 0x01, 0x0b }
                                : Bytes{ 0x41, 0x01, 0xfb, 0x07, 0x01, 0x0b });
    return types_and_global(2, with_ref(type), global);
}

static Bytes
default_in_function(uint8_t type)
{
    Bytes body = type == 0x5f ? Bytes{ 0xfb, 0x01, 0x01 }
                              : Bytes{ 0x41, 0x01, 0xfb, 0x07, 0x01 };

    append(body, { 0xd1 }); /* ref.is_null */
    return types_and_function(2, with_ref(type), 2, body);
}

INSTANTIATE_TEST_SUITE_P(
    Defaults, LoaderChecksTest,
    testing::Values(
        LoadCase{ "nullable_struct_global", default_in_global(0x5f), nullptr },
        LoadCase{ "nullable_array_global", default_in_global(0x5e), nullptr },
        LoadCase{ "nullable_struct_function", default_in_function(0x5f),
                  nullptr },
        LoadCase{ "nullable_array_function", default_in_function(0x5e),
                  nullptr }),
    case_name);

/* Two values are left: (i32.const 1), and a struct or an array, which owns
   memory */
INSTANTIATE_TEST_SUITE_P(
    ConstantWithTwoValues, LoaderLeaksTest,
    testing::Values(
        LoadCase{ "struct_new",
                  types_and_global(1, { 0x5f, 0x01, 0x7f, 0x00 },
                                   { 0x64, 0x00, 0x00, 0x41, 0x01, 0x41, 0x02,
                                     0xfb, 0x00, 0x00, 0x0b }),
                  "type mismatch: illegal constant opcode sequence" },
        LoadCase{ "array_new_fixed",
                  types_and_global(1, { 0x5e, 0x7f, 0x00 },
                                   { 0x64, 0x00, 0x00, 0x41, 0x01, 0x41, 0x02,
                                     0xfb, 0x08, 0x00, 0x01, 0x0b }),
                  "type mismatch: illegal constant opcode sequence" }),
    case_name);

/* A module with the sections that a case about tables needs: types, whose last
   one is [] -> [], two functions of the type `func_type`, tables, globals and
   element segments, each without its count, and the body of the second
   function. The first one is empty. */
struct TableModule {
    uint8_t type_count;
    Bytes types;
    uint8_t func_type;
    Bytes tables;
    Bytes global;
    Bytes elem;
    Bytes body;
};

static Bytes
table_module(const TableModule &parts, uint8_t table_count = 1)
{
    Bytes m = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 };
    Bytes codes = code_entry({ 0x00 }, {});

    append(codes, code_entry({ 0x00 }, parts.body));
    append_section(m, 0x01, vec(parts.type_count, parts.types));
    append_section(m, 0x03, { 0x02, parts.func_type, parts.func_type });
    if (!parts.tables.empty())
        append_section(m, 0x04, vec(table_count, parts.tables));
    if (!parts.global.empty())
        append_section(m, 0x06, vec(1, parts.global));
    if (!parts.elem.empty())
        append_section(m, 0x09, vec(1, parts.elem));
    append_section(m, 0x0a, vec(2, codes));
    return m;
}

static const Bytes func_type = { 0x60, 0x00, 0x00 };

/* (type (func)) (func) (table 1 <type>), and an active segment with the type
   of its elements and one element */
static Bytes
segment_of_table(const Bytes &table_type, const Bytes &elem_type,
                 const Bytes &elem)
{
    Bytes table = table_type, segment = { 0x06, 0x00, 0x41, 0x00, 0x0b };

    append(table, { 0x00, 0x01 });
    append(segment, elem_type);
    append(segment, { 0x01 });
    append(segment, elem);
    append(segment, { 0x0b });
    /* the type 0 is a struct, which has nothing to do with the function */
    return table_module(
        { 2, { 0x5f, 0x00, 0x60, 0x00, 0x00 }, 1, table, {}, segment, {} });
}

/* (elem (i32.const 0) func 0), in a table */
static Bytes
functions_of_table(const Bytes &table_type)
{
    Bytes table = table_type;

    append(table, { 0x00, 0x01 });
    return table_module({ 1,
                          func_type,
                          0,
                          table,
                          {},
                          { 0x00, 0x41, 0x00, 0x0b, 0x01, 0x00 },
                          {} });
}

/* The type of a segment is a subtype of the one of its table */
INSTANTIATE_TEST_SUITE_P(
    SegmentOfATable, LoaderChecksTest,
    testing::Values(LoadCase{ "typed_function_in_funcref",
                              segment_of_table({ 0x70 }, { 0x63, 0x01 },
                                               { 0xd2, 0x00 }),
                              nullptr },
                    LoadCase{ "i31_in_eqref",
                              segment_of_table({ 0x6d }, { 0x6c },
                                               { 0x41, 0x01, 0xfb, 0x1c }),
                              nullptr },
                    LoadCase{ "function_in_funcref",
                              functions_of_table({ 0x70 }), nullptr }),
    case_name);

/* The type of a segment of function indexes is (ref func), so it goes in a
   table, or in an array, that has no null */
static const Bytes tables_with_no_null = { 0x70, 0x00, 0x01, /* funcref */
                                           /* (ref func) (ref.func 0) */
                                           0x40, 0x00, 0x64, 0x70, 0x00, 0x01,
                                           0xd2, 0x00, 0x0b };

INSTANTIATE_TEST_SUITE_P(
    SegmentOfFunctions, LoaderChecksTest,
    testing::Values(
        LoadCase{
            "active_in_the_table_1",
            table_module({ 1,
                           func_type,
                           0,
                           tables_with_no_null,
                           {},
                           { 0x02, 0x01, 0x41, 0x00, 0x0b, 0x00, 0x01, 0x00 },
                           {} },
                         2),
            nullptr },
        /* (table.init 1 0 (i32.const 0) (i32.const 0) (i32.const 1)) */
        LoadCase{ "table_init",
                  table_module({ 1,
                                 func_type,
                                 0,
                                 tables_with_no_null,
                                 {},
                                 { 0x01, 0x00, 0x01, 0x00 },
                                 { 0x41, 0x00, 0x41, 0x00, 0x41, 0x01, 0xfc,
                                   0x0c, 0x00, 0x01 } },
                               2),
                  nullptr },
        /* (type (array (ref func)))
           (drop (array.new_elem 0 0 (i32.const 0) (i32.const 1))) */
        LoadCase{ "array_new_elem",
                  table_module({ 2,
                                 { 0x5e, 0x64, 0x70, 0x00, 0x60, 0x00, 0x00 },
                                 1,
                                 {},
                                 {},
                                 { 0x01, 0x00, 0x01, 0x00 },
                                 { 0x41, 0x00, 0x41, 0x01, 0xfb, 0x0a, 0x00,
                                   0x00, 0x1a } }),
                  nullptr }),
    case_name);

/* (drop (ref.func 0)) */
static const Bytes takes_function_0 = { 0xd2, 0x00, 0x1a };

/* (type (struct (field funcref))) (type (func)) */
static const Bytes struct_and_func = {
    0x5f, 0x01, 0x70, 0x00, 0x60, 0x00, 0x00
};

/* A ref.func outside the bodies, wherever it is, declares its function */
INSTANTIATE_TEST_SUITE_P(
    DeclaredFunction, LoaderChecksTest,
    testing::Values(
        LoadCase{ "global_of_a_defined_type",
                  table_module({ 1,
                                 func_type,
                                 0,
                                 {},
                                 { 0x64, 0x00, 0x00, 0xd2, 0x00, 0x0b },
                                 {},
                                 takes_function_0 }),
                  nullptr },
        LoadCase{ "segment_of_the_type_0",
                  table_module({ 1,
                                 func_type,
                                 0,
                                 {},
                                 {},
                                 { 0x07, 0x63, 0x00, 0x01, 0xd2, 0x00, 0x0b },
                                 takes_function_0 }),
                  nullptr },
        LoadCase{ "in_a_struct_of_a_global",
                  table_module({ 2,
                                 struct_and_func,
                                 1,
                                 {},
                                 { 0x64, 0x00, 0x00, 0xd2, 0x00, 0xfb, 0x00,
                                   0x00, 0x0b },
                                 {},
                                 takes_function_0 }),
                  nullptr },
        LoadCase{
            "initializer_of_a_table",
            table_module({ 1,
                           func_type,
                           0,
                           { 0x40, 0x00, 0x70, 0x00, 0x01, 0xd2, 0x00, 0x0b },
                           {},
                           {},
                           takes_function_0 }),
            nullptr },
        LoadCase{ "indexes_of_a_segment",
                  table_module({ 1,
                                 func_type,
                                 0,
                                 {},
                                 {},
                                 { 0x03, 0x00, 0x01, 0x00 },
                                 takes_function_0 }),
                  nullptr },
        LoadCase{ "of_another_function",
                  table_module({ 1,
                                 func_type,
                                 0,
                                 {},
                                 {},
                                 { 0x03, 0x00, 0x01, 0x01 },
                                 takes_function_0 }),
                  "undeclared function reference" }),
    case_name);

/* The offset of a segment is (i32.add (i32.const 1) (i32.const 2)), which owns
   memory, and the section ends after it */
INSTANTIATE_TEST_SUITE_P(SegmentOffset, LoaderLeaksTest,
                         testing::Values(LoadCase{
                             "without_the_length",
                             data_module({ 0x01, 0x00, 0x41, 0x01, 0x41, 0x02,
                                           0x6a, 0x0b }),
                             "unexpected end of section or function" }),
                         case_name);

/* The names are copied when the bytes of the module do not outlive the load */
TEST_F(FailingAllocTest, message_of_a_load_that_copies_the_names)
{
    bool failed = true;

    for (int n = 0; failed; n++) {
        Bytes bytes = module_with({}, {}, {}, {});
        char error_buf[128] = { 0 }, name[] = "";
        LoadArgs args = {};

        args.name = name;
        args.wasm_binary_freeable = true;
        failed = fails_allocation(n, [&] {
            wasm_module_t module =
                wasm_runtime_load_ex(bytes.data(), (uint32_t)bytes.size(),
                                     &args, error_buf, sizeof(error_buf));
            if (module)
                wasm_runtime_unload(module);
        });
        EXPECT_EQ(strstr(error_buf, "instantiate"), nullptr)
            << n << ": " << error_buf;
    }
}

/* 16 Mi elements, for which the runtime has no memory, in a few bytes */
static const Bytes too_many = { 0x80, 0x80, 0x80, 0x08 };

/* A module with the sections, each with its id and then its contents */
static Bytes
module_of_sections(const std::vector<Bytes> &sections)
{
    Bytes m = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 };

    for (const Bytes &section : sections)
        append_section(m, section[0],
                       Bytes(section.begin() + 1, section.end()));
    return m;
}

static Bytes
joined(Bytes bytes, const Bytes &others)
{
    append(bytes, others);
    return bytes;
}

static LoadCase
many_in_section(const char *name, uint8_t id)
{
    return { name, module_of_sections({ joined({ id }, too_many) }),
             "unexpected end of section or function" };
}

/* A count is checked before the room for its elements is allocated */
INSTANTIATE_TEST_SUITE_P(
    CountPastTheEnd, LoaderChecksTest,
    testing::Values(
        many_in_section("types", 0x01), many_in_section("imports", 0x02),
        many_in_section("tables", 0x04), many_in_section("memories", 0x05),
        many_in_section("globals", 0x06), many_in_section("exports", 0x07),
        many_in_section("segments", 0x09), many_in_section("data", 0x0b),
        many_in_section("tags", 0x0d),
        LoadCase{ "functions",
                  module_of_sections({ joined({ 0x03 }, too_many),
                                       joined({ 0x0a }, too_many) }),
                  "unexpected end of section or function" },
        LoadCase{ "indexes_of_a_segment",
                  module_of_sections({ joined({ 0x09, 0x01, 0x01, 0x00 },
                                              too_many) }),
                  "unexpected end of section or function" },
        LoadCase{ "expressions_of_a_segment",
                  module_of_sections({ joined({ 0x09, 0x01, 0x05, 0x70 },
                                              too_many) }),
                  "unexpected end of section or function" }),
    case_name);

/* The name is a byte that UTF-8 never has */
INSTANTIATE_TEST_SUITE_P(
    BadName, LoaderChecksTest,
    testing::Values(LoadCase{
        "of_an_export",
        module_of_sections({ { 0x07, 0x01, 0x01, 0xff, 0x00, 0x00 } }),
        "invalid UTF-8 encoding" }),
    case_name);

/* 16 Mi locals, of i32 */
INSTANTIATE_TEST_SUITE_P(
    LocalCount, LoaderChecksTest,
    testing::Values(LoadCase{
        "too_large",
        module_of_sections(
            { { 0x01, 0x01, 0x60, 0x00, 0x00 },
              { 0x03, 0x01, 0x00 },
              joined({ 0x0a },
                     vec(1, code_entry(joined(joined({ 0x01 }, too_many),
                                              { 0x7f }),
                                       {}))) }),
        "local count too large" }),
    case_name);

/* A module with the body in a function of the type 1, which is [] -> [] */
static Bytes
function_after_type(const Bytes &type_0, const Bytes &body)
{
    return table_module({ 2, joined(type_0, func_type), 1, {}, {}, {}, body });
}

/* (import "env" "f" (func)), which the sections in the middle may refer to,
   and (func (drop (ref.func 0))) */
static Bytes
refers_to_import(const std::vector<Bytes> &middle)
{
    std::vector<Bytes> sections = {
        joined({ 0x01 }, vec(1, func_type)),
        { 0x02, 0x01, 0x03, 'e', 'n', 'v', 0x01, 'f', 0x00, 0x00 },
        { 0x03, 0x01, 0x00 },
    };

    sections.insert(sections.end(), middle.begin(), middle.end());
    sections.push_back(
        joined({ 0x0a }, vec(1, code_entry({ 0x00 }, takes_function_0))));
    return module_of_sections(sections);
}

/* An import does not declare its function */
INSTANTIATE_TEST_SUITE_P(
    DeclaredImport, LoaderChecksTest,
    testing::Values(
        LoadCase{ "only_imported", refers_to_import({}),
                  "undeclared function reference" },
        LoadCase{ "exported",
                  refers_to_import({ { 0x07, 0x01, 0x01, 'f', 0x00, 0x00 } }),
                  nullptr },
        LoadCase{ "in_a_segment",
                  refers_to_import({ { 0x09, 0x01, 0x03, 0x00, 0x01, 0x00 } }),
                  nullptr }),
    case_name);

/* (import "env" "t" (table 0 (ref i31))), with no module that gives it */
INSTANTIATE_TEST_SUITE_P(ImportedTable, LoaderChecksTest,
                         testing::Values(LoadCase{
                             "of_no_nulls",
                             module_of_sections({ { 0x02, 0x01, 0x03, 'e', 'n',
                                                    'v', 0x01, 't', 0x01, 0x64,
                                                    0x6c, 0x00, 0x00 } }),
                             "unsupported import of a non-nullable table" }),
                         case_name);

/* A function with the body after an unreachable */
static LoadCase
in_dead_code(const char *name, const Bytes &body, const char *error)
{
    return { name, function_after_type({ 0x5f, 0x00 }, joined({ 0x00 }, body)),
             error };
}

/* (type (array i32)) and (drop (array.new_fixed 0 4294967295)), which with no
   operand to pop is not worth 4 Gi steps. The i64 is not one of its elements.
 */
INSTANTIATE_TEST_SUITE_P(
    LargeArrayInDeadCode, LoaderChecksTest,
    testing::Values(
        LoadCase{ "of_no_operand",
                  function_after_type({ 0x5e, 0x7f, 0x00 },
                                      { 0x00, 0xfb, 0x08, 0x00, 0xff, 0xff,
                                        0xff, 0xff, 0x0f, 0x1a }),
                  nullptr },
        LoadCase{
            "of_an_i64",
            function_after_type({ 0x5e, 0x7f, 0x00 },
                                { 0x00, 0x42, 0x00, 0x41, 0x00, 0xfb, 0x08,
                                  0x00, 0xff, 0xff, 0xff, 0xff, 0x0f, 0x1a }),
            "type mismatch: expect i32 but got other" }),
    case_name);

/* What br_on_null, br_on_non_null and ref.as_non_null leave, or hand over, in
   dead code is a reference, of any type */
INSTANTIATE_TEST_SUITE_P(
    ReferenceInDeadCode, LoaderChecksTest,
    testing::Values(
        in_dead_code("br_on_null_dropped", { 0xd5, 0x00, 0x1a }, nullptr),
        /* call_ref 1 */
        in_dead_code("br_on_null_called", { 0xd5, 0x00, 0x14, 0x01 }, nullptr),
        /* ref.is_null, drop */
        in_dead_code("as_non_null_tested", { 0xd4, 0xd1, 0x1a }, nullptr),
        /* ref.eq, drop */
        in_dead_code("as_non_null_compared", { 0xd4, 0xd4, 0xd3, 0x1a },
                     nullptr),
        /* i64.eqz, drop */
        in_dead_code("br_on_null_as_i64", { 0xd5, 0x00, 0x50, 0x1a },
                     "type mismatch: expect i64 but got other"),
        in_dead_code("as_non_null_as_i32", { 0xd4, 0x45, 0x1a },
                     "type mismatch: expect i32 but got other"),
        /* i32.const 0, select, drop */
        in_dead_code("as_non_null_selected", { 0xd4, 0x41, 0x00, 0x1b, 0x1a },
                     "type mismatch"),
        /* block (result i32), unreachable, br_on_non_null 0, i32.const 0,
           end, drop */
        in_dead_code("br_on_non_null_to_i32",
                     { 0x02, 0x7f, 0x00, 0xd6, 0x00, 0x41, 0x00, 0x0b, 0x1a },
                     "type mismatch: expect i32 but got other"),
        in_dead_code("br_on_non_null_to_funcref",
                     { 0x02, 0x70, 0x00, 0xd6, 0x00, 0xd0, 0x70, 0x0b, 0x1a },
                     nullptr)),
    case_name);

/* A get of a field, or of an element, of i32 */
static LoadCase
get_from_i32(const char *name, uint8_t opcode, const char *error)
{
    bool of_struct = opcode < 0x0b;

    return { name,
             of_struct ? function_after_type(
                             { 0x5f, 0x01, 0x7f, 0x00 },
                             { 0xd0, 0x00, 0xfb, opcode, 0x00, 0x00, 0x1a })
                       : function_after_type({ 0x5e, 0x7f, 0x00 },
                                             { 0xd0, 0x00, 0x41, 0x00, 0xfb,
                                               opcode, 0x00, 0x1a }),
             error };
}

/* Only a packed type has a get with a sign */
INSTANTIATE_TEST_SUITE_P(
    GetFromI32, LoaderChecksTest,
    testing::Values(get_from_i32("struct_get", 0x02, nullptr),
                    get_from_i32("struct_get_s", 0x03, "type mismatch"),
                    get_from_i32("struct_get_u", 0x04, "type mismatch"),
                    get_from_i32("array_get", 0x0b, nullptr),
                    get_from_i32("array_get_s", 0x0c, "type mismatch"),
                    get_from_i32("array_get_u", 0x0d, "type mismatch")),
    case_name);

/* A segment copied to the address 0 of a memory of 4 GiB: the bytes from there
   to the end of the memory do not fit in 32 bits */
class FourGiBTest : public testing::TestWithParam<bool>
{
  protected:
    WasmRuntimeRAII<4 * 1024 * 1024> runtime;
};

TEST_P(FourGiBTest, SegmentAtTheStart)
{
    const bool active = GetParam();
    Bytes m = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 };
    Bytes body, code = { 0x01 };
    char error_buf[128] = { 0 };

    if (!active)
        /* (memory.init 0 (i32.const 0) (i32.const 0) (i32.const 3)) */
        append(body,
               { 0x41, 0x00, 0x41, 0x00, 0x41, 0x03, 0xfc, 0x08, 0x00, 0x00 });
    /* (i32.load8_u (i32.const 0)) */
    append(body, { 0x41, 0x00, 0x2d, 0x00, 0x00 });
    append(code, code_entry({ 0x00 }, body));

    append_section(m, 0x01, { 0x01, 0x60, 0x00, 0x01, 0x7f });
    append_section(m, 0x03, { 0x01, 0x00 });
    append_section(m, 0x05, { 0x01, 0x00, 0x80, 0x80, 0x04 });
    append_section(m, 0x07, { 0x01, 0x03, 'r', 'u', 'n', 0x00, 0x00 });
    append_section(m, 0x0c, { 0x01 });
    append_section(m, 0x0a, code);
    append_section(
        m, 0x0b,
        active ? Bytes{ 0x01, 0x00, 0x41, 0x00, 0x0b, 0x03, 'a', 'b', 'c' }
               : Bytes{ 0x01, 0x01, 0x03, 'a', 'b', 'c' });

    wasm_module_t module = wasm_runtime_load(m.data(), (uint32_t)m.size(),
                                             error_buf, sizeof(error_buf));
    ASSERT_NE(module, nullptr) << error_buf;
    /* with an app heap, the memory would not have its 4 GiB */
    wasm_module_inst_t inst = wasm_runtime_instantiate(
        module, 16 * 1024, 0, error_buf, sizeof(error_buf));
    ASSERT_NE(inst, nullptr) << error_buf;
    wasm_exec_env_t exec_env = wasm_runtime_create_exec_env(inst, 16 * 1024);
    uint32_t argv[1] = { 0 };

    EXPECT_TRUE(wasm_runtime_call_wasm(
        exec_env, wasm_runtime_lookup_function(inst, wasm_name_of("run")), 0,
        argv))
        << wasm_runtime_get_exception(inst);
    EXPECT_EQ(argv[0], (uint32_t)'a');

    wasm_runtime_destroy_exec_env(exec_env);
    wasm_runtime_deinstantiate(inst);
    wasm_runtime_unload(module);
}

INSTANTIATE_TEST_SUITE_P(Segments, FourGiBTest, testing::Bool(),
                         [](const testing::TestParamInfo<bool> &info) {
                             return info.param ? "active" : "passive";
                         });

/* The runtime says whether the bytes of the sections are still in use */
TEST_F(LoaderChecksTest, DataOfALoadFromSections)
{
    /* one page of memory, whose first byte a segment sets to 42, and a
       function that reads it */
    Bytes contents[] = {
        { 0x01, 0x60, 0x00, 0x01, 0x7f },
        { 0x01, 0x00 },
        { 0x01, 0x00, 0x01 },
        { 0x01, 0x03, 'g', 'e', 't', 0x00, 0x00 },
        vec(1, code_entry({ 0x00 }, { 0x41, 0x00, 0x2d, 0x00, 0x00 })),
        { 0x01, 0x00, 0x41, 0x00, 0x0b, 0x01, 42 },
    };
    const int ids[] = { 1, 3, 5, 7, 10, 11 };
    wasm_section_t sections[6] = {};
    char error[128] = { 0 };

    for (int i = 0; i < 6; i++) {
        sections[i].next = i < 5 ? &sections[i + 1] : nullptr;
        sections[i].section_type = ids[i];
        sections[i].section_body = contents[i].data();
        sections[i].section_body_size = (uint32_t)contents[i].size();
    }
    wasm_module_t module =
        wasm_runtime_load_from_sections(sections, false, error, sizeof(error));
    ASSERT_NE(module, nullptr) << error;
    if (wasm_runtime_is_underlying_binary_freeable(module))
        for (Bytes &each : contents)
            std::fill(each.begin(), each.end(), 0xee);

    wasm_module_inst_t inst =
        wasm_runtime_instantiate(module, 8192, 0, error, sizeof(error));
    ASSERT_NE(inst, nullptr) << error;
    wasm_exec_env_t exec_env = wasm_runtime_create_exec_env(inst, 8192);
    uint32_t cells[1] = { 0 };
    EXPECT_TRUE(wasm_runtime_call_wasm(
        exec_env, wasm_runtime_lookup_function(inst, wasm_name_of("get")), 0,
        cells));
    EXPECT_EQ(cells[0], 42u);
    wasm_runtime_destroy_exec_env(exec_env);
    wasm_runtime_deinstantiate(inst);
    wasm_runtime_unload(module);
}
