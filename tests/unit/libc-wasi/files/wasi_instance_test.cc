/*
 * Copyright (C) 2026 Intel Corporation.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* What the host gives to an instance, its exit code, and the functions of
   WASI that have no descriptor */

#include <time.h>

#include <filesystem>
#include <functional>

#include "failing_allocator.h"
#include "wasi_test_fixture.h"

class WasiInstanceTest : public WasiTest
{
  protected:
    /* The strings of args_get or of environ_get */
    std::vector<std::string> strings(const std::string &name)
    {
        std::vector<std::string> result;
        EXPECT_EQ(__WASI_ESUCCESS,
                  call((name + "_sizes_get").c_str(), OUT, OUT + 4));
        uint32_t count = get<uint32_t>(OUT), size = get<uint32_t>(OUT + 4);

        /* a mark past the buffer, which must stay there */
        put<uint8_t>(DATA + size, 0x5a);
        EXPECT_EQ(__WASI_ESUCCESS, call((name + "_get").c_str(), PATH, DATA));
        EXPECT_EQ(0x5a, get<uint8_t>(DATA + size));

        std::string bytes = get_bytes(DATA, size);
        uint32_t used = 0;
        for (uint32_t i = 0; i < count; i++) {
            uint32_t offset = get<uint32_t>(PATH + 4 * i) - DATA;
            EXPECT_GT(size, offset);
            result.push_back(bytes.c_str() + offset);
            used += (uint32_t)result.back().size() + 1;
        }
        EXPECT_EQ(used, size);
        return result;
    }

    void expect_no_instance(const InstanceOptions &options,
                            const std::string &reason)
    {
        error = {};
        ASSERT_NO_FATAL_FAILURE(try_instantiate(options));
        EXPECT_EQ(nullptr, inst);
        EXPECT_NE(std::string::npos, std::string(error.text).find(reason))
            << error.text;
    }
};

TEST_F(WasiInstanceTest, ArgumentsAndEnvironmentReachTheModule)
{
    InstanceOptions options;
    options.args = { "program", "", "two words" };
    options.env = { "HOME=/", "EMPTY=" };
    ASSERT_NO_FATAL_FAILURE(start(options));

    EXPECT_EQ(options.args, strings("args"));
    EXPECT_EQ(options.env, strings("environ"));
}

TEST_F(WasiInstanceTest, ThereMayBeNoArgumentsNorEnvironment)
{
    ASSERT_NO_FATAL_FAILURE(start(InstanceOptions()));

    EXPECT_TRUE(strings("args").empty());
    EXPECT_TRUE(strings("environ").empty());
}

TEST_F(WasiInstanceTest, ArgumentsThatDoNotFitInTheMemoryTrap)
{
    InstanceOptions options;
    options.args = { "program" };
    options.env = { "HOME=/" };
    ASSERT_NO_FATAL_FAILURE(start(options));

    const uint32_t end = MEMORY_SIZE - 3;
    for (const char *name :
         { "args_get", "args_sizes_get", "environ_get", "environ_sizes_get" }) {
        expect_out_of_bounds(name, call(name, end, DATA));
        expect_out_of_bounds(name, call(name, OUT, end));
    }
}

/* A module gives room for as many pointers as the count, and no more */
TEST_F(WasiInstanceTest, TheListOfArgumentsMayEndWithTheMemory)
{
    InstanceOptions options;
    options.args = { "program", "argument" };
    options.env = { "HOME=/", "EMPTY=" };
    ASSERT_NO_FATAL_FAILURE(start(options));

    for (const char *name : { "args_get", "environ_get" }) {
        const uint32_t list = MEMORY_SIZE - 2 * 4;
        trap.clear();
        EXPECT_EQ(__WASI_ESUCCESS, call(name, list, DATA)) << trap;
        EXPECT_EQ(DATA, get<uint32_t>(list)) << name;
        EXPECT_LT(DATA, get<uint32_t>(list + 4)) << name;
        expect_out_of_bounds(name, call(name, list + 1, DATA));
    }
}

TEST_F(WasiInstanceTest, ClocksAreTheOnesOfTheHost)
{
    ASSERT_NO_FATAL_FAILURE(start(InstanceOptions()));
    const struct {
        uint32_t wasi;
        clockid_t host;
    } clocks[] = {
        { __WASI_CLOCK_REALTIME, CLOCK_REALTIME },
        { __WASI_CLOCK_MONOTONIC, CLOCK_MONOTONIC },
        { __WASI_CLOCK_PROCESS_CPUTIME_ID, CLOCK_PROCESS_CPUTIME_ID },
        { __WASI_CLOCK_THREAD_CPUTIME_ID, CLOCK_THREAD_CPUTIME_ID }
    };

    for (const auto &clock : clocks) {
        struct timespec resolution;
        ASSERT_EQ(0, clock_getres(clock.host, &resolution));
        EXPECT_EQ(__WASI_ESUCCESS, call("clock_res_get", clock.wasi, OUT));
        EXPECT_EQ(nanoseconds(resolution), get<uint64_t>(OUT)) << clock.wasi;

        uint64_t before = host_clock(clock.host);
        EXPECT_EQ(__WASI_ESUCCESS,
                  call("clock_time_get", clock.wasi, UINT64_C(1), OUT));
        EXPECT_LE(before, get<uint64_t>(OUT)) << clock.wasi;
        EXPECT_GE(host_clock(clock.host), get<uint64_t>(OUT)) << clock.wasi;
    }

    EXPECT_EQ(__WASI_EINVAL, call("clock_res_get", 4u, OUT));
    EXPECT_EQ(__WASI_EINVAL, call("clock_time_get", 4u, UINT64_C(1), OUT));
    expect_out_of_bounds("resolution",
                         call("clock_res_get", 0u, MEMORY_SIZE - 7));
    expect_out_of_bounds(
        "time", call("clock_time_get", 0u, UINT64_C(1), MEMORY_SIZE - 7));
}

TEST_F(WasiInstanceTest, RandomFillsTheBufferAndNoMore)
{
    ASSERT_NO_FATAL_FAILURE(start(InstanceOptions()));
    const std::string zeros(64, '\0');

    EXPECT_EQ(__WASI_ESUCCESS, call("random_get", DATA, 32u));
    std::string first = get_bytes(DATA, 32);
    EXPECT_NE(zeros.substr(0, 32), first);
    EXPECT_EQ(zeros, get_bytes(DATA + 32, 64));
    EXPECT_EQ(__WASI_ESUCCESS, call("random_get", DATA, 32u));
    EXPECT_NE(first, get_bytes(DATA, 32));

    EXPECT_EQ(__WASI_ESUCCESS, call("random_get", DATA, 0u));
    expect_out_of_bounds("buffer", call("random_get", MEMORY_SIZE - 8, 9u));
    EXPECT_EQ(__WASI_ESUCCESS, call("sched_yield"));
}

TEST_F(WasiInstanceTest, ExitEndsTheProgramWithItsCode)
{
    ASSERT_NO_FATAL_FAILURE(start(InstanceOptions(), "exit.wasm"));
    EXPECT_TRUE(wasm_runtime_is_wasi_mode(inst));
    wasm_function_inst_t start_func =
        wasm_runtime_lookup_wasi_start_function(inst);
    ASSERT_NE(nullptr, start_func);
    EXPECT_EQ(wasm_runtime_lookup_function(inst, wasm_name_of("_start")),
              start_func);

    EXPECT_TRUE(wasm_application_execute_main(inst, 0, nullptr));
    EXPECT_EQ(nullptr, wasm_runtime_get_exception(inst));
    EXPECT_EQ(42u, wasm_runtime_get_wasi_exit_code(inst));

    wasm_global_inst_t global;
    ASSERT_TRUE(wasm_runtime_get_export_global_inst(
        inst, wasm_name_of("after_exit"), &global));
    EXPECT_EQ(0, *(int32_t *)global.global_data);
}

/* An exception of the host is no exit, whatever it says */
TEST_F(WasiInstanceTest, TheTextOfTheHostIsNoExit)
{
    static NativeSymbol symbols[] = {
        { WASM_NAME("host"),
          (void *)+[](wasm_exec_env_t exec_env) {
              wasm_runtime_set_exception(wasm_runtime_get_module_inst(exec_env),
                                         "wasi proc exit");
          },
          "()", nullptr },
    };
    ASSERT_TRUE(wasm_runtime_register_natives(wasm_name_of("env"), symbols, 1));
    ASSERT_NO_FATAL_FAILURE(start(InstanceOptions(), "host_start.wasm"));

    EXPECT_FALSE(wasm_application_execute_main(inst, 0, nullptr));
    EXPECT_EQ(WASM_EXCE_HOST, wasm_runtime_get_exception_id(inst));
}

TEST_F(WasiInstanceTest, RaiseEndsTheProgramWithTheSignal)
{
    ASSERT_NO_FATAL_FAILURE(start(InstanceOptions(), "exit.wasm"));

    EXPECT_EQ(TRAPPED, call("raise", 6u));
    EXPECT_NE(std::string::npos, trap.find("wasi proc raise 6")) << trap;
}

TEST_F(WasiInstanceTest, OnlyACommandHasAStartFunction)
{
    ASSERT_NO_FATAL_FAILURE(start(InstanceOptions()));
    EXPECT_TRUE(wasm_runtime_is_wasi_mode(inst));
    EXPECT_EQ(nullptr, wasm_runtime_lookup_wasi_start_function(inst));
}

/* Without imports of WASI, _start and _initialize may be any function */
TEST_F(WasiInstanceTest, AModuleWithoutWasiRunsWithoutMemory)
{
    for (const char *name : { "no_wasi.wasm", "no_wasi_param.wasm" }) {
        ASSERT_NO_FATAL_FAILURE(start(InstanceOptions(), name));
        EXPECT_FALSE(wasm_runtime_is_wasi_mode(inst));

        EXPECT_TRUE(wasm_application_execute_main(inst, 0, nullptr)) << name;
        wasm_global_inst_t global;
        ASSERT_TRUE(wasm_runtime_get_export_global_inst(
            inst, wasm_name_of("ran"), &global));
        EXPECT_EQ(1, *(int32_t *)global.global_data) << name;
        unload();
    }
}

static uint32_t started_count;

static void
started(wasm_exec_env_t exec_env)
{
    started_count++;
}

TEST_F(WasiInstanceTest, StartMayBeAnImportWithoutWasi)
{
    static NativeSymbol symbols[] = { { WASM_NAME("started"), (void *)started,
                                        "()", nullptr } };
    ASSERT_TRUE(wasm_runtime_register_natives(wasm_name_of("env"), symbols, 1));
    started_count = 0;
    ASSERT_NO_FATAL_FAILURE(start(InstanceOptions(), "no_wasi_import.wasm"));

    EXPECT_TRUE(wasm_application_execute_main(inst, 0, nullptr));
    EXPECT_EQ(1u, started_count);
}

TEST_F(WasiInstanceTest, ACommandOfWasiMustExportItsMemory)
{
    std::string path = get_test_binary_dir() + "/no_memory.wasm";
    uint32_t size = 0;

    file_buf = (uint8_t *)bh_read_file_to_buffer(path.c_str(), &size);
    ASSERT_NE(nullptr, file_buf) << path;
    module = wasm_runtime_load(file_buf, size, &error);
    EXPECT_EQ(nullptr, module);
    EXPECT_NE(std::string::npos,
              std::string(error.text).find("must export memory"))
        << error.text;
}

TEST_F(WasiInstanceTest, StdioIsWhatTheHostGives)
{
    uint32_t written = 0;
    std::string bytes;
    __wasi_fdstat_t stat;
    host_write("in", "input");
    int in = open(host("in").c_str(), O_RDONLY),
        out = open(host("out").c_str(), O_WRONLY | O_CREAT, 0666),
        err = open(host("err").c_str(), O_WRONLY | O_CREAT, 0666);
    ASSERT_TRUE(in >= 0 && out >= 0 && err >= 0);
    InstanceOptions options;
    options.stdio[0] = in;
    options.stdio[1] = out;
    options.stdio[2] = err;
    ASSERT_NO_FATAL_FAILURE(start(options));

    EXPECT_EQ(__WASI_ESUCCESS, fd_read(0, { 16 }, &bytes));
    EXPECT_EQ("input", bytes);
    EXPECT_EQ(__WASI_ESUCCESS, fd_write(1, { "to out" }, &written));
    EXPECT_EQ(__WASI_ESUCCESS, fd_write(2, { "to err" }, &written));
    EXPECT_EQ("to out", host_read("out"));
    EXPECT_EQ("to err", host_read("err"));

    /* each has only the rights of how the host opened it */
    EXPECT_EQ(__WASI_ENOTCAPABLE, fd_write(0, { "x" }, &written));
    EXPECT_EQ(__WASI_ENOTCAPABLE, fd_read(1, { 1 }, &bytes));
    EXPECT_EQ(__WASI_ESUCCESS, fd_fdstat_get(0, &stat));
    EXPECT_EQ(__WASI_FILETYPE_REGULAR_FILE, stat.fs_filetype);

    /* they belong to the host, which still has them after the module closes
       its own and goes away */
    EXPECT_EQ(__WASI_ESUCCESS, fd_close(1));
    EXPECT_EQ(__WASI_EBADF, fd_write(1, { "x" }, &written));
    unload();
    for (int fd : { in, out, err })
        EXPECT_EQ(0, close(fd));
}

/* The descriptors that the host gives for the stdio of the module have the
   type that they have in the host */
TEST_F(WasiInstanceTest, FilestatOfSocketsHasTheTypeOfTheSocket)
{
    __wasi_filestat_t stat;
    int stream[2], dgram[2], packet[2];
    ASSERT_EQ(0, socketpair(AF_UNIX, SOCK_STREAM, 0, stream));
    ASSERT_EQ(0, socketpair(AF_UNIX, SOCK_DGRAM, 0, dgram));
    ASSERT_EQ(0, socketpair(AF_UNIX, SOCK_SEQPACKET, 0, packet));

    InstanceOptions options;
    options.stdio[0] = stream[0];
    options.stdio[1] = dgram[0];
    options.stdio[2] = packet[0];
    ASSERT_NO_FATAL_FAILURE(start(options));

    EXPECT_EQ(__WASI_ESUCCESS, fd_filestat_get(0, &stat));
    EXPECT_EQ(__WASI_FILETYPE_SOCKET_STREAM, stat.st_filetype);
    EXPECT_EQ(__WASI_ESUCCESS, fd_filestat_get(1, &stat));
    EXPECT_EQ(__WASI_FILETYPE_SOCKET_DGRAM, stat.st_filetype);
    /* WASI has no type for this one */
    EXPECT_EQ(__WASI_ESUCCESS, fd_filestat_get(2, &stat));
    EXPECT_EQ(__WASI_FILETYPE_UNKNOWN, stat.st_filetype);

    for (int fd :
         { stream[0], stream[1], dgram[0], dgram[1], packet[0], packet[1] })
        EXPECT_EQ(0, close(fd));
}

TEST_F(WasiInstanceTest, APreopenedDirectoryHasTheNameGiven)
{
    std::string name;
    host_mkdir("other");
    InstanceOptions options;
    options.dirs = { { box, box }, { host("other"), "a::b" } };
    ASSERT_NO_FATAL_FAILURE(start(options));

    EXPECT_EQ(__WASI_ESUCCESS, preopen_name(BOX, &name));
    EXPECT_EQ(box, name);
    EXPECT_EQ(__WASI_ESUCCESS, preopen_name(BOX + 1, &name));
    EXPECT_EQ("a::b", name);
    for (uint32_t fd : { 0u, BOX + 2, UINT32_MAX })
        EXPECT_EQ(__WASI_EBADF, preopen_name(fd, &name)) << fd;
    EXPECT_EQ(__WASI_EBADF, call("fd_prestat_dir_name", BOX + 2, DATA, 64u));

    /* nothing is written in a buffer too small for the name */
    put_bytes(DATA, "____");
    EXPECT_NE(__WASI_ESUCCESS, call("fd_prestat_dir_name", BOX, DATA, 4u));
    EXPECT_EQ("____", get_bytes(DATA, 4));
}

TEST_F(WasiInstanceTest, EachPreopenIsTheDirectoryOfItsName)
{
    std::string name, bytes;
    /* a name may be long */
    const std::string long_name = "/" + std::string(300, 'n');
    host_mkdir("other");
    host_write("box/file", "in the box");
    host_write("other/file", "in the other");
    InstanceOptions options;
    options.dirs = { { box, box },
                     { host("other"), "/data" },
                     { box, long_name } };
    ASSERT_NO_FATAL_FAILURE(start(options));

    EXPECT_EQ(__WASI_ESUCCESS, preopen_name(BOX + 1, &name));
    EXPECT_EQ("/data", name);
    EXPECT_EQ(__WASI_ESUCCESS, preopen_name(BOX + 2, &name));
    EXPECT_EQ(long_name, name);

    const char *const contents[] = { "in the box", "in the other",
                                     "in the box" };
    for (uint32_t i = 0; i < 3; i++) {
        uint32_t fd = 0;
        EXPECT_EQ(__WASI_ESUCCESS,
                  path_open(BOX + i, 0, "file", 0, READ_RIGHTS, 0, 0, &fd));
        EXPECT_EQ(__WASI_ESUCCESS, fd_read(fd, { 64 }, &bytes));
        EXPECT_EQ(contents[i], bytes);
    }
}

TEST_F(WasiInstanceTest, APreopenMovesOverAnother)
{
    std::string name;
    uint32_t fd = 0;
    host_mkdir("other");
    host_write("other/file", "data");
    InstanceOptions options;
    options.dirs = { { box, box }, { host("other"), "/data" } };
    ASSERT_NO_FATAL_FAILURE(start(options));

    EXPECT_EQ(__WASI_ESUCCESS, fd_renumber(BOX + 1, BOX));
    EXPECT_EQ(__WASI_ESUCCESS, preopen_name(BOX, &name));
    EXPECT_EQ("/data", name);
    EXPECT_EQ(__WASI_EBADF, preopen_name(BOX + 1, &name));
    EXPECT_EQ(__WASI_ESUCCESS,
              path_open(BOX, 0, "file", 0, READ_RIGHTS, 0, 0, &fd));

    /* a file over a directory that was preopened leaves no preopen */
    EXPECT_EQ(__WASI_ESUCCESS, fd_renumber(fd, BOX));
    EXPECT_EQ(__WASI_EBADF, preopen_name(BOX, &name));
}

TEST_F(WasiInstanceTest, ADirectoryThatCannotBeOpenedStopsTheInstance)
{
    ASSERT_NO_FATAL_FAILURE(load("api.wasm"));
    host_write("file", "");
    InstanceOptions options;

    ASSERT_EQ(0, symlink("loop", host("loop").c_str()));
    const struct {
        std::string name;
        std::string reason;
    } cases[] = { { "missing", "no such file or directory" },
                  { "file", "not a directory" },
                  { "file/x", "not a directory" },
                  { "loop", "too many symbolic links" },
                  { std::string(300, 'n'), "the name is too long" } };
    for (const auto &it : cases) {
        options.dirs = { { box, "/box" }, { host(it.name), "/data" } };
        std::string message =
            "cannot open a directory: " + it.reason + ": " + host(it.name);
        expect_no_instance(options, message.substr(0, sizeof(error.text) - 1));
    }
}

TEST_F(WasiInstanceTest, AStdioThatIsNotOpenStopsTheInstance)
{
    ASSERT_NO_FATAL_FAILURE(load("api.wasm"));
    int fd = open(box.c_str(), O_RDONLY);
    ASSERT_GE(fd, 0);
    ASSERT_EQ(0, close(fd));

    InstanceOptions options;
    options.args = { "program" };
    options.env = { "HOME=/" };
    const char *const names[] = { "stdin", "stdout", "stderr" };
    for (int i = 0; i < 3; i++) {
        options.stdio[i] = fd;
        expect_no_instance(options, std::string("cannot use the ") + names[i]);
        options.stdio[i] = -1;
    }
}

/* How many descriptors the process has open */
static size_t
open_descriptors()
{
    std::filesystem::directory_iterator all("/proc/self/fd");

    return (size_t)std::distance(begin(all), end(all));
}

/* Whichever allocation of the instance and of its WASI fails, until its code
   starts, the error says that there was no memory, and no directory stays open.
   The error of a directory does not say so. */
TEST_F(WasiInstanceTest, AnInstanceOfWasiWithNoMemorySaysSo)
{
    wasm_runtime_destroy();
    ASSERT_TRUE(failing_alloc_runtime_init());
    ASSERT_NO_FATAL_FAILURE(load("api.wasm"));
    InstanceOptions options;
    options.args = { "program" };
    options.env = { "HOME=/" };
    options.dirs = { { box, "/box" } };
    bool failed = true;
    uint32_t refused = 0;
    size_t descriptors = open_descriptors();

    /* the first allocation is of the arguments */
    for (int n = 1; failed && error.kind != WASM_ERROR_TRAP; n++) {
        error = {};
        failed = fails_allocation(
            n, [&] { ASSERT_NO_FATAL_FAILURE(try_instantiate(options)); });
        if (inst) {
            wasm_runtime_deinstantiate(inst);
            inst = nullptr;
        }
        else if (error.kind != WASM_ERROR_TRAP) {
            refused++;
            EXPECT_EQ(WASM_ERROR_NO_MEMORY, error.kind)
                << n << ": " << error.text;
        }
        EXPECT_EQ(descriptors, open_descriptors()) << n;
    }
    EXPECT_LT(0u, refused);

    options.dirs = { { host("missing"), "/data" } };
    ASSERT_NO_FATAL_FAILURE(try_instantiate(options));
    EXPECT_EQ(WASM_ERROR_INVALID, error.kind) << error.text;
}

/* and so does each function that has a path, or that gives a descriptor */
TEST_F(WasiInstanceTest, AFunctionWithNoMemorySaysSo)
{
    wasm_runtime_destroy();
    ASSERT_TRUE(failing_alloc_runtime_init());
    InstanceOptions options;
    options.dirs = { { box, "/box" } };
    ASSERT_NO_FATAL_FAILURE(start(options));
    host_write("box/file", "data");
    host_mkdir("box/dir");
    host_symlink("dir", "box/link");

    __wasi_filestat_t stat;
    std::string target;
    uint32_t fd = 0;
    const struct {
        const char *name;
        std::function<uint32_t()> call;
    } functions[] = {
        { "path_create_directory",
          [&] { return path_create_directory(BOX, "link/new"); } },
        { "path_remove_directory",
          [&] { return path_remove_directory(BOX, "dir/new"); } },
        { "path_filestat_get",
          [&] {
              return path_filestat_get(BOX, __WASI_LOOKUP_SYMLINK_FOLLOW,
                                       "link", &stat);
          } },
        { "path_symlink", [&] { return path_symlink("file", BOX, "other"); } },
        { "path_readlink",
          [&] { return path_readlink(BOX, "other", 16, &target); } },
        { "path_unlink_file", [&] { return path_unlink_file(BOX, "other"); } },
        { "path_link",
          [&] { return path_link(BOX, 0, "file", BOX, "dir/file"); } },
        { "path_rename",
          [&] { return path_rename(BOX, "dir/file", BOX, "moved"); } },
        /* some of them make the table of the descriptors grow */
        { "path_open",
          [&] {
              return path_open(BOX, 0, "file", 0, READ_RIGHTS, 0, 0, &fd);
          } },
    };

    for (const auto &function : functions) {
        int calls = strcmp(function.name, "path_open") == 0 ? 20 : 1;

        for (int i = 0; i < calls; i++) {
            bool failed = true;

            for (int n = 0; failed; n++) {
                int64_t blocks = failing_alloc_live_blocks;
                uint32_t result = TRAPPED;

                failed = fails_allocation(n, [&] {
                    /* what an older failure of the host left */
                    errno = ERANGE;
                    result = function.call();
                });
                EXPECT_EQ(failed ? __WASI_ENOMEM : __WASI_ESUCCESS, result)
                    << function.name << " " << n << " " << trap;
                if (failed) {
                    EXPECT_EQ(blocks, failing_alloc_live_blocks)
                        << function.name << " " << n;
                }
            }
        }
    }
}
