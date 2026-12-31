/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#include <string>
#include <vector>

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

INSTANTIATE_TEST_SUITE_P(Bytes, NamesTest, testing::Bool(),
                         [](const testing::TestParamInfo<bool> &info) {
                             return info.param ? "Freeable" : "Kept";
                         });
