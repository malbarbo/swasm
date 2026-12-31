/*
 * Copyright (C) 2026 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* The tests of the context of WASI that linked instances share, for the suites
   to include after linked_tests.h */

#include <fcntl.h>
#include <unistd.h>

/* `first` is an instance of linked_wasi_first.wat, which sees a directory with
   a file whose only byte is 7 */
class LinkedWasiTest : public LinkingTest
{
  protected:
    void SetUp() override
    {
        std::string name = testing::TempDir() + "/linked-wasi-XXXXXX";

        ASSERT_NE(mkdtemp(&name[0]), nullptr);
        dir = name;
        int fd = open((dir + "/file").c_str(), O_CREAT | O_WRONLY, 0600);
        ASSERT_GE(fd, 0);
        ASSERT_EQ(write(fd, "\x07", 1), 1);
        close(fd);

        /* the runtime starts with an instance, which these tests do not use */
        start("linked_first");
        configure = [this](wasm_module_t, struct InstantiationArgs2 *args) {
            /* the arguments keep the pointer */
            dirs[0] = dir.c_str();
            wasm_runtime_instantiation_args_set_wasi_dir(args, dirs, 1, nullptr,
                                                         0);
        };
        first = link("linked_wasi_first");
        ASSERT_NE(first, nullptr) << error_buf;
        configure = nullptr;
        ASSERT_EQ(result_of(first, "open"), 0u);
    }

    void TearDown() override
    {
        if (first)
            wasm_runtime_deinstantiate(first);
        LinkingTest::TearDown();
        if (!dir.empty()) {
            unlink((dir + "/file").c_str());
            rmdir(dir.c_str());
        }
    }

    std::string dir;
    const char *dirs[1];
};

TEST_F(LinkedWasiTest, file_opened_by_another)
{
    wasm_module_inst_t reader = link("linked_wasi_reader");
    ASSERT_NE(reader, nullptr) << error_buf;
    EXPECT_EQ(result_of(reader, "read"), 7u);
}

TEST_F(LinkedWasiTest, file_read_by_an_instance_made_by_the_runtime)
{
    wasm_module_inst_t user = link("linked_wasi_user");
    ASSERT_NE(user, nullptr) << error_buf;
    EXPECT_EQ(result_of(user, "read"), 7u);
}

/* The file stays open for the others */
TEST_F(LinkedWasiTest, the_host_frees_an_instance)
{
    wasm_module_inst_t reader = link("linked_wasi_reader");
    ASSERT_NE(reader, nullptr) << error_buf;
    wasm_runtime_deinstantiate(reader);
    wasm_module_inst_t user = link("linked_wasi_user");
    ASSERT_NE(user, nullptr) << error_buf;
    EXPECT_EQ(result_of(user, "read"), 7u);
}

TEST_F(LinkedWasiTest, exit_code)
{
    wasm_module_inst_t reader = link("linked_wasi_reader");
    ASSERT_NE(reader, nullptr) << error_buf;
    wasm_exec_env_t env = wasm_runtime_create_exec_env(reader, 8192);
    uint32_t argv[1];

    EXPECT_FALSE(wasm_runtime_call_wasm(
        env, wasm_runtime_lookup_function(reader, wasm_name_of("exit")), 0,
        argv));
    EXPECT_NE(strstr(wasm_runtime_get_exception(reader), "wasi proc exit"),
              nullptr);
    wasm_runtime_destroy_exec_env(env);
    EXPECT_EQ(wasm_runtime_get_wasi_exit_code(first), 9u);
}

/* Its function has the context though its start function exited */
TEST_F(LinkedWasiTest, function_of_an_instance_that_exited)
{
    EXPECT_EQ(link("linked_wasi_exit"), nullptr);
    EXPECT_NE(strstr(error_buf, "wasi proc exit"), nullptr) << error_buf;
    EXPECT_EQ(result_of(first, "call0"), 7u);
    EXPECT_EQ(wasm_runtime_get_wasi_exit_code(first), 9u);
}

/* The context is the one of the first instance, so there is none to configure
 */
TEST_F(LinkedWasiTest, arguments_of_a_later_instance)
{
    const char *why = "WASI configuration was given to an instance linked to "
                      "another";
    static char *argv[] = { (char *)"program" };

    configure = [](wasm_module_t, struct InstantiationArgs2 *args) {
        wasm_runtime_instantiation_args_set_wasi_arg(args, argv, 1);
    };
    EXPECT_EQ(link("linked_wasi_reader"), nullptr);
    EXPECT_NE(strstr(error_buf, why), nullptr) << error_buf;

    configure = [](wasm_module_t module, struct InstantiationArgs2 *) {
        wasm_runtime_set_wasi_args(module, nullptr, 0, nullptr, 0, nullptr, 0,
                                   argv, 1);
    };
    EXPECT_EQ(link("linked_wasi_user"), nullptr);
    EXPECT_NE(strstr(error_buf, why), nullptr) << error_buf;
}

/* The first instance has its context before the start function of a sub module
   needs it */
TEST_F(LinkedWasiTest, start_function_of_a_sub_module)
{
    int out[2];
    char text[8] = { 0 };

    ASSERT_EQ(pipe(out), 0);
    wasm_runtime_deinstantiate(first);
    first = nullptr;
    configure = [&out](wasm_module_t, struct InstantiationArgs2 *args) {
        wasm_runtime_instantiation_args_set_wasi_stdio(args, -1, out[1], -1);
    };
    first = link("linked_wasi_main");
    ASSERT_NE(first, nullptr) << error_buf;
    EXPECT_EQ(result_of(first, "error"), 0u);
    EXPECT_EQ(read(out[0], text, 7), 7);
    EXPECT_STREQ(text, "started");
    close(out[0]);
    /* the runtime closes the other end only if it has a copy of it */
    wasm_runtime_deinstantiate(first);
    first = nullptr;
    close(out[1]);
}

/* A sub module that the host configured has a context of its own */
TEST_F(LinkedWasiTest, sub_module_with_a_configuration)
{
    int out[2];
    char text[8] = { 0 };

    ASSERT_EQ(pipe(out), 0);
    wasm_runtime_deinstantiate(first);
    first = nullptr;
    wasm_module_t writer = load("linked_wasi_writer");
    ASSERT_NE(writer, nullptr) << error_buf;
    wasm_runtime_set_wasi_args_ex(writer, nullptr, 0, nullptr, 0, nullptr, 0,
                                  nullptr, 0, -1, out[1], -1);
    first = link("linked_wasi_main");
    ASSERT_NE(first, nullptr) << error_buf;
    EXPECT_EQ(read(out[0], text, 7), 7);
    EXPECT_STREQ(text, "started");
    wasm_runtime_deinstantiate(first);
    first = nullptr;
    close(out[0]);
    close(out[1]);
}
