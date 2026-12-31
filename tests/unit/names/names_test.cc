/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include <string>
#include <vector>

#include "linked_modules.h"
#include "loaded_module.h"
#include "wasm.h"
#include "gtest/gtest.h"

/* Each test has a module whose bytes stay, and one that copies its names */
class NamesTest : public testing::TestWithParam<bool>
{
  protected:
    bool freeable() const { return GetParam(); }

    WasmRuntimeRAII<4 * 1024 * 1024> runtime;
};

using std::string_literals::operator""s;

static WASMName
name_of(const std::string &text)
{
    return { text.data(), (uint32_t)text.size() };
}

static std::string
text_of(WASMName name)
{
    return std::string(name.bytes, name.size);
}

/* A module of functions that return 1, 2 and so on, each exported by a name,
   with more sections at the end */
static Bytes
exporting(const std::vector<std::string> &names, const Bytes &custom = {})
{
    Bytes m = { 0x00, 'a', 's', 'm', 0x01, 0x00, 0x00, 0x00 };
    Bytes functions, exports, codes;
    uint8_t count = 0;

    for (const std::string &each : names) {
        functions.push_back(0x00);
        append(exports, name(each));
        append(exports, { 0x00, count });
        append(codes, code_entry({ 0x00 }, { 0x41, ++count }));
    }
    append_section(m, 0x01, { 0x01, 0x60, 0x00, 0x01, 0x7f });
    append_section(m, 0x03, vec(count, functions));
    append_section(m, 0x07, vec(count, exports));
    append_section(m, 0x0a, vec(count, codes));
    append(m, custom);
    return m;
}

/* A name section with the names of the first functions */
static Bytes
name_section(const std::vector<std::string> &names)
{
    Bytes section, functions, contents = name("name");
    uint8_t count = 0;

    for (const std::string &each : names) {
        functions.push_back(count++);
        append(functions, name(each));
    }
    functions = vec(count, functions);
    append(contents, { 0x01 });
    append(contents, vec((uint32_t)functions.size(), functions));
    append_section(section, 0x00, contents);
    return section;
}

/* A module that imports a function and exports it as "run", through a function
   of its own */
static Bytes
importing(const std::string &module, const std::string &field)
{
    Bytes m = { 0x00, 'a', 's', 'm', 0x01, 0x00, 0x00, 0x00 };
    Bytes import = name(module);

    append(import, name(field));
    append(import, { 0x00, 0x00 });
    append_section(m, 0x01, { 0x01, 0x60, 0x00, 0x01, 0x7f });
    append_section(m, 0x02, vec(1, import));
    append_section(m, 0x03, { 0x01, 0x00 });
    append_section(m, 0x07, { 0x01, 0x03, 'r', 'u', 'n', 0x00, 0x01 });
    append_section(m, 0x0a, vec(1, code_entry({ 0x00 }, { 0x10, 0x00 })));
    return m;
}

/* A custom section of one byte */
static Bytes
custom_section(const std::string &section_name, uint8_t content)
{
    Bytes section, contents = name(section_name);

    contents.push_back(content);
    append_section(section, 0x00, contents);
    return section;
}

/* What refuses the module, or "loaded" */
static std::string
load(Bytes wasm, bool freeable)
{
    char error[128] = { 0 };
    LoadArgs args = {};

    args.name = (char *)"";
    args.wasm_binary_freeable = freeable;
    wasm_module_t module = wasm_runtime_load_ex(
        wasm.data(), (uint32_t)wasm.size(), &args, error, sizeof(error));
    if (!module)
        return error;
    wasm_runtime_unload(module);
    return "loaded";
}

/* Write over the bytes, if the runtime says that it does not need them */
static void
forget_bytes(LoadedModule &loaded)
{
    if (wasm_runtime_is_underlying_binary_freeable(loaded.module))
        memset(loaded.bytes.data(), 0xee, loaded.bytes.size());
}

static std::string
function_name(const LoadedModule &loaded, uint32_t index)
{
    return text_of(((WASMModule *)loaded.module)->functions[index]->field_name);
}

TEST_P(NamesTest, a_load_leaves_the_bytes_as_they_are)
{
    Bytes wasm = exporting({ "one", "two" }, name_section({ "f", "second" }));
    LoadedModule loaded(wasm, freeable());

    EXPECT_EQ(loaded.bytes, wasm);
    ASSERT_TRUE(loaded.instantiate());
    EXPECT_EQ(loaded.call("one"), Values{ i32(1) });
    EXPECT_EQ(loaded.call("two"), Values{ i32(2) });
    EXPECT_EQ(function_name(loaded, 0), "f");
    EXPECT_EQ(function_name(loaded, 1), "second");
}

TEST_P(NamesTest, exports_that_differ_in_or_after_a_nul_are_apart)
{
    const std::vector<std::string> names = { "a\0b"s, "a\0c"s, "a",    "ab",
                                             "",      "\0"s,   "\0\0"s };
    LoadedModule loaded(exporting(names), freeable());

    ASSERT_NE(loaded.module, nullptr);
    forget_bytes(loaded);
    ASSERT_TRUE(loaded.instantiate());
    for (size_t i = 0; i < names.size(); i++)
        EXPECT_EQ(loaded.call(names[i]), Values{ i32((int32_t)i + 1) }) << i;
    for (const std::string &other : { "a\0"s, "a\0bc"s, "\0\0\0"s, "b"s })
        EXPECT_EQ(wasm_runtime_lookup_function(loaded.inst, name_of(other)),
                  nullptr)
            << testing::PrintToString(other);
}

TEST_P(NamesTest, two_equal_exports_with_a_nul_are_refused)
{
    EXPECT_NE(load(exporting({ "a\0b"s, "a\0b"s }), freeable())
                  .find("duplicate export name"),
              std::string::npos);
}

TEST_P(NamesTest, a_nul_as_two_bytes_is_refused)
{
    EXPECT_NE(load(exporting({ "a\xC0\x80" }), freeable())
                  .find("invalid UTF-8 encoding"),
              std::string::npos);
}

static int32_t
seven(wasm_exec_env_t)
{
    return 7;
}

static int32_t
eight(wasm_exec_env_t)
{
    return 8;
}

TEST_P(NamesTest, a_native_function_has_a_nul_in_its_names)
{
    const std::string host = "host\0one"s;
    NativeSymbol symbols[] = {
        { WASM_NAME("f"), (void *)seven, "()i", nullptr },
        { WASM_NAME("f\0g"), (void *)eight, "()i", nullptr }
    };

    ASSERT_TRUE(wasm_runtime_register_natives(name_of(host), symbols, 2));
    {
        LoadedModule loaded(importing(host, "f\0g"s), freeable());

        ASSERT_NE(loaded.module, nullptr);
        forget_bytes(loaded);
        ASSERT_TRUE(loaded.instantiate());
        EXPECT_EQ(loaded.call("run"), Values{ i32(8) });
    }
    EXPECT_TRUE(
        wasm_runtime_is_import_func_linked(name_of(host), name_of("f")));
    EXPECT_FALSE(
        wasm_runtime_is_import_func_linked(name_of("host"), name_of("f")));
    EXPECT_FALSE(
        wasm_runtime_is_import_func_linked(name_of(host), name_of("f\0h"s)));
    EXPECT_TRUE(wasm_runtime_unregister_natives(name_of(host), symbols));
}

TEST_P(NamesTest, a_module_that_the_reader_gives_has_a_nul_in_its_names)
{
    const std::string lib = "lib\0two"s;
    LinkedModules linked({ { lib, exporting({ "f", "f\0g"s }) } });
    LoadedModule loaded(importing(lib, "f\0g"s), freeable());

    ASSERT_NE(loaded.module, nullptr);
    forget_bytes(loaded);
    ASSERT_TRUE(loaded.instantiate());
    EXPECT_EQ(loaded.call("run"), Values{ i32(2) });

    wasm_module_t found = wasm_runtime_find_module_registered(name_of(lib));
    ASSERT_NE(found, nullptr);
    EXPECT_EQ(text_of(wasm_runtime_get_module_name(found)), lib);
    EXPECT_EQ(wasm_runtime_find_module_registered(name_of("lib")), nullptr);
}

TEST_P(NamesTest, the_name_of_a_module_is_utf8_and_has_any_character)
{
    LoadedModule loaded(exporting({ "f" }), freeable());
    char error[128] = { 0 };

    ASSERT_NE(loaded.module, nullptr);
    for (const std::string &good : { "a"s, "\0"s, ""s, "a\0\xC3\xA9"s }) {
        EXPECT_TRUE(wasm_runtime_set_module_name(loaded.module, name_of(good),
                                                 error, sizeof(error)));
        EXPECT_EQ(text_of(wasm_runtime_get_module_name(loaded.module)), good);
    }
    for (const std::string &bad : { "\xff"s, "a\0\xff"s, "\xC0\x80"s }) {
        EXPECT_FALSE(wasm_runtime_set_module_name(loaded.module, name_of(bad),
                                                  error, sizeof(error)));
        /* the last good one */
        EXPECT_EQ(text_of(wasm_runtime_get_module_name(loaded.module)),
                  "a\0\xC3\xA9"s);
    }
}

TEST_P(NamesTest, a_custom_section_is_found_by_its_whole_name)
{
    Bytes sections = custom_section("a\0b"s, 1);
    uint32_t size = 0;

    append(sections, custom_section("a", 2));
    LoadedModule loaded(exporting({ "f" }, sections), freeable());
    ASSERT_NE(loaded.module, nullptr);

    const uint8_t *found =
        wasm_runtime_get_custom_section(loaded.module, name_of("a\0b"s), &size);
    ASSERT_NE(found, nullptr);
    EXPECT_EQ(size, 1u);
    EXPECT_EQ(*found, 1);
    found = wasm_runtime_get_custom_section(loaded.module, name_of("a"), &size);
    ASSERT_NE(found, nullptr);
    EXPECT_EQ(size, 1u);
    EXPECT_EQ(*found, 2);
    for (const std::string &other : { "a\0"s, "a\0c"s, "ab"s, ""s })
        EXPECT_EQ(wasm_runtime_get_custom_section(loaded.module, name_of(other),
                                                  &size),
                  nullptr)
            << testing::PrintToString(other);
}

TEST_P(NamesTest, a_function_with_a_nul_in_its_name_does_not_hide_the_next)
{
    LoadedModule loaded(
        exporting({ "one", "two" }, name_section({ "f\0g"s, "second" })),
        freeable());

    ASSERT_NE(loaded.module, nullptr);
    forget_bytes(loaded);
    EXPECT_EQ(function_name(loaded, 0), "f\0g"s);
    EXPECT_EQ(function_name(loaded, 1), "second");
}

INSTANTIATE_TEST_SUITE_P(Bytes, NamesTest, testing::Bool(),
                         [](const testing::TestParamInfo<bool> &info) {
                             return info.param ? "Freeable" : "Kept";
                         });
