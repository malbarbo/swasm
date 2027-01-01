/*
 * Copyright (C) 2026 Intel Corporation.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/*
 * A module that exports the functions of WASI, one method here for each, and
 * a directory of the host, new for each test, that the module sees as fd 3.
 * The tests compare what WASI answers with what POSIX says of the same files.
 */

#ifndef WASI_TEST_FIXTURE_H
#define WASI_TEST_FIXTURE_H

#include <fcntl.h>
#include <ftw.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <string>
#include <vector>

#include "bh_read_file.h"
#include "platform_wasi_types.h"
#include "test_helper.h"

/* What a method returns when the call raises an exception, kept in `trap` */
static const uint32_t TRAPPED = 0x10000;

static const uint32_t MEMORY_SIZE = 65536;

/* Where the methods put the arguments of a call in the linear memory */
static const uint32_t OUT = 0x100;
static const uint32_t IOVS = 0x200;
static const uint32_t PATH = 0x1000;
static const uint32_t PATH2 = 0x3000;
static const uint32_t DATA = 0x5000;

/* The first directory opened for the module */
static const uint32_t BOX = 3;

static const uint64_t READ_RIGHTS =
    __WASI_RIGHT_FD_READ | __WASI_RIGHT_FD_SEEK | __WASI_RIGHT_FD_TELL
    | __WASI_RIGHT_FD_FILESTAT_GET | __WASI_RIGHT_FD_ADVISE
    | __WASI_RIGHT_FD_FDSTAT_SET_FLAGS | __WASI_RIGHT_POLL_FD_READWRITE;
static const uint64_t WRITE_RIGHTS =
    __WASI_RIGHT_FD_WRITE | __WASI_RIGHT_FD_SEEK | __WASI_RIGHT_FD_TELL
    | __WASI_RIGHT_FD_DATASYNC | __WASI_RIGHT_FD_SYNC | __WASI_RIGHT_FD_ALLOCATE
    | __WASI_RIGHT_FD_FILESTAT_GET | __WASI_RIGHT_FD_FILESTAT_SET_SIZE
    | __WASI_RIGHT_FD_FILESTAT_SET_TIMES | __WASI_RIGHT_FD_FDSTAT_SET_FLAGS
    | __WASI_RIGHT_POLL_FD_READWRITE;
static const uint64_t READ_WRITE = READ_RIGHTS | WRITE_RIGHTS;
static const uint64_t DIR_RIGHTS =
    __WASI_RIGHT_FD_READDIR | __WASI_RIGHT_PATH_OPEN
    | __WASI_RIGHT_PATH_CREATE_FILE | __WASI_RIGHT_PATH_FILESTAT_GET
    | __WASI_RIGHT_FD_FILESTAT_GET;

struct Directory {
    std::string host;
    std::string guest;
};

/* The options of an instance, each as the embedding API takes it */
struct InstanceOptions {
    std::vector<std::string> args;
    std::vector<std::string> env;
    std::vector<Directory> dirs;
    /* -1 for the one of the host */
    int stdio[3] = { -1, -1, -1 };
};

class WasiTest : public ::testing::Test
{
  protected:
    static constexpr uint32_t STACK_SIZE = 32768;

    WasmRuntimeRAII<512 * 1024> runtime;

    /* A new directory of the host, which holds `box`, the one that the
       module sees, and what it must not reach */
    std::string root;
    std::string box;

    uint8_t *file_buf = nullptr;
    wasm_module_t module = nullptr;
    wasm_module_inst_t inst = nullptr;
    wasm_exec_env_t exec_env = nullptr;
    char error[256] = { 0 };
    std::string trap;

    void SetUp() override
    {
        std::string name = ::testing::TempDir() + "/wasi-files-XXXXXX";
        ASSERT_NE(nullptr, mkdtemp(&name[0])) << strerror(errno);
        root = name;
        box = root + "/box";
        ASSERT_EQ(0, mkdir(box.c_str(), 0777));
    }

    void TearDown() override
    {
        unload();
        if (!root.empty()) {
            EXPECT_EQ(0, nftw(
                             root.c_str(),
                             [](const char *path, const struct stat *, int,
                                struct FTW *) { return remove(path); },
                             16, FTW_DEPTH | FTW_PHYS));
        }
    }

    void load(const char *name)
    {
        std::string path = get_test_binary_dir() + "/" + name;
        uint32_t size = 0;

        file_buf = (uint8_t *)bh_read_file_to_buffer(path.c_str(), &size);
        ASSERT_NE(nullptr, file_buf) << path;
        module = wasm_runtime_load(file_buf, size, error, sizeof(error));
        ASSERT_NE(nullptr, module) << error;
    }

    /* Leave `inst` null and the reason in `error` when it cannot */
    void try_instantiate(const InstanceOptions &options)
    {
        std::vector<const char *> args = pointers(options.args),
                                  env = pointers(options.env);
        std::vector<WASIDir> dirs;
        for (const Directory &dir : options.dirs)
            dirs.push_back({ dir.host.c_str(), dir.guest.c_str() });
        struct InstantiationArgs2 *inst_args = nullptr;

        ASSERT_TRUE(wasm_runtime_instantiation_args_create(&inst_args));
        wasm_runtime_instantiation_args_set_default_stack_size(inst_args,
                                                               STACK_SIZE);
        wasm_runtime_instantiation_args_set_wasi_arg(
            inst_args, (char **)args.data(), (int)args.size());
        wasm_runtime_instantiation_args_set_wasi_env(inst_args, env.data(),
                                                     (uint32_t)env.size());
        wasm_runtime_instantiation_args_set_wasi_dir(inst_args, dirs.data(),
                                                     (uint32_t)dirs.size());
        wasm_runtime_instantiation_args_set_wasi_stdio(
            inst_args, options.stdio[0], options.stdio[1], options.stdio[2]);
        inst = wasm_runtime_instantiate_ex2(module, inst_args, error,
                                            sizeof(error));
        wasm_runtime_instantiation_args_destroy(inst_args);
    }

    void start(const InstanceOptions &options, const char *name = "api.wasm")
    {
        ASSERT_NO_FATAL_FAILURE(load(name));
        ASSERT_NO_FATAL_FAILURE(try_instantiate(options));
        ASSERT_NE(nullptr, inst) << error;
        exec_env = wasm_runtime_create_exec_env(inst, STACK_SIZE);
        ASSERT_NE(nullptr, exec_env);
    }

    /* The module with `box` as its only directory */
    void start_in_box()
    {
        InstanceOptions options;
        options.dirs = { { box, box } };
        ASSERT_NO_FATAL_FAILURE(start(options));
    }

    void unload()
    {
        if (exec_env)
            wasm_runtime_destroy_exec_env(exec_env);
        if (inst)
            wasm_runtime_deinstantiate(inst);
        if (module)
            wasm_runtime_unload(module);
        if (file_buf)
            BH_FREE(file_buf);
        exec_env = nullptr;
        inst = nullptr;
        module = nullptr;
        file_buf = nullptr;
    }

    static std::vector<const char *> pointers(
        const std::vector<std::string> &strings)
    {
        std::vector<const char *> result;
        for (const std::string &string : strings)
            result.push_back(string.c_str());
        return result;
    }

    /* The linear memory */

    template<typename T>
    T get(uint32_t offset)
    {
        T value;
        memcpy(&value, wasm_runtime_addr_app_to_native(inst, offset),
               sizeof(value));
        return value;
    }

    template<typename T>
    void put(uint32_t offset, const T &value)
    {
        memcpy(wasm_runtime_addr_app_to_native(inst, offset), &value,
               sizeof(value));
    }

    std::string get_bytes(uint32_t offset, uint32_t size)
    {
        return std::string(
            (char *)wasm_runtime_addr_app_to_native(inst, offset), size);
    }

    uint32_t put_bytes(uint32_t offset, const std::string &bytes)
    {
        memcpy(wasm_runtime_addr_app_to_native(inst, offset), bytes.data(),
               bytes.size());
        return (uint32_t)bytes.size();
    }

    /* The functions of WASI */

    static void push(std::vector<uint32_t> &cells, uint32_t value)
    {
        cells.push_back(value);
    }

    static void push(std::vector<uint32_t> &cells, uint64_t value)
    {
        uint32_t parts[2];
        memcpy(parts, &value, sizeof(value));
        cells.insert(cells.end(), parts, parts + 2);
    }

    /* The type of each argument, uint32_t or uint64_t, is the one it has in
       the import */
    template<typename... Args>
    uint32_t call(const char *name, Args... args)
    {
        std::vector<uint32_t> cells;
        (push(cells, args), ...);
        uint32_t size = (uint32_t)cells.size();
        /* room for the result */
        cells.push_back(0);

        wasm_function_inst_t func =
            wasm_runtime_lookup_function(inst, wasm_name_of(name));
        if (!func) {
            ADD_FAILURE() << "no function " << name;
            return TRAPPED;
        }
        if (!wasm_runtime_call_wasm(exec_env, func, size, cells.data())) {
            trap = wasm_runtime_get_exception(inst);
            wasm_runtime_clear_exception(inst);
            return TRAPPED;
        }
        return cells[0];
    }

    void expect_out_of_bounds(const char *what, uint32_t result)
    {
        EXPECT_EQ(TRAPPED, result) << what;
        EXPECT_NE(std::string::npos, trap.find("out of bounds memory access"))
            << what << ": " << trap;
        trap.clear();
    }

    uint32_t fd_advise(uint32_t fd, uint64_t offset, uint64_t size,
                       uint32_t advice)
    {
        return call("fd_advise", fd, offset, size, advice);
    }

    uint32_t fd_allocate(uint32_t fd, uint64_t offset, uint64_t size)
    {
        return call("fd_allocate", fd, offset, size);
    }

    uint32_t fd_close(uint32_t fd) { return call("fd_close", fd); }

    uint32_t fd_fdstat_get(uint32_t fd, __wasi_fdstat_t *stat)
    {
        uint32_t err = call("fd_fdstat_get", fd, OUT);
        *stat = get<__wasi_fdstat_t>(OUT);
        return err;
    }

    uint32_t fd_fdstat_set_flags(uint32_t fd, uint32_t flags)
    {
        return call("fd_fdstat_set_flags", fd, flags);
    }

    uint32_t fd_fdstat_set_rights(uint32_t fd, uint64_t base,
                                  uint64_t inheriting)
    {
        return call("fd_fdstat_set_rights", fd, base, inheriting);
    }

    uint32_t fd_filestat_get(uint32_t fd, __wasi_filestat_t *stat)
    {
        uint32_t err = call("fd_filestat_get", fd, OUT);
        *stat = get<__wasi_filestat_t>(OUT);
        return err;
    }

    uint32_t fd_filestat_set_size(uint32_t fd, uint64_t size)
    {
        return call("fd_filestat_set_size", fd, size);
    }

    uint32_t fd_filestat_set_times(uint32_t fd, uint64_t atim, uint64_t mtim,
                                   uint32_t flags)
    {
        return call("fd_filestat_set_times", fd, atim, mtim, flags);
    }

    /* Put one iovec for each size, with the buffers in a row from DATA */
    uint32_t put_iovs(const std::vector<uint32_t> &sizes)
    {
        uint32_t offset = DATA, i = 0;
        for (uint32_t size : sizes) {
            put<uint32_t>(IOVS + 8 * i, offset);
            put<uint32_t>(IOVS + 8 * i + 4, size);
            offset += size;
            i++;
        }
        return i;
    }

    uint32_t fd_read(uint32_t fd, const std::vector<uint32_t> &sizes,
                     std::string *bytes)
    {
        uint32_t count = put_iovs(sizes);
        put<uint32_t>(OUT, 0);
        uint32_t err = call("fd_read", fd, IOVS, count, OUT);
        *bytes = get_bytes(DATA, get<uint32_t>(OUT));
        return err;
    }

    uint32_t fd_pread(uint32_t fd, const std::vector<uint32_t> &sizes,
                      uint64_t offset, std::string *bytes)
    {
        uint32_t count = put_iovs(sizes);
        put<uint32_t>(OUT, 0);
        uint32_t err = call("fd_pread", fd, IOVS, count, offset, OUT);
        *bytes = get_bytes(DATA, get<uint32_t>(OUT));
        return err;
    }

    uint32_t put_ciovs(const std::vector<std::string> &parts)
    {
        std::vector<uint32_t> sizes;
        uint32_t offset = DATA;
        for (const std::string &part : parts) {
            offset += put_bytes(offset, part);
            sizes.push_back((uint32_t)part.size());
        }
        return put_iovs(sizes);
    }

    uint32_t fd_write(uint32_t fd, const std::vector<std::string> &parts,
                      uint32_t *written)
    {
        uint32_t count = put_ciovs(parts);
        uint32_t err = call("fd_write", fd, IOVS, count, OUT);
        *written = get<uint32_t>(OUT);
        return err;
    }

    uint32_t fd_pwrite(uint32_t fd, const std::vector<std::string> &parts,
                       uint64_t offset, uint32_t *written)
    {
        uint32_t count = put_ciovs(parts);
        uint32_t err = call("fd_pwrite", fd, IOVS, count, offset, OUT);
        *written = get<uint32_t>(OUT);
        return err;
    }

    /* The bytes of the buffer that were used, which may end in the middle
       of an entry */
    uint32_t fd_readdir(uint32_t fd, uint32_t size, uint64_t cookie,
                        std::string *bytes)
    {
        put<uint32_t>(OUT, 0);
        uint32_t err = call("fd_readdir", fd, DATA, size, cookie, OUT);
        *bytes = get_bytes(DATA, get<uint32_t>(OUT));
        return err;
    }

    uint32_t fd_renumber(uint32_t from, uint32_t to)
    {
        return call("fd_renumber", from, to);
    }

    uint32_t fd_seek(uint32_t fd, int64_t delta, uint32_t whence,
                     uint64_t *offset)
    {
        uint32_t err = call("fd_seek", fd, (uint64_t)delta, whence, OUT);
        *offset = get<uint64_t>(OUT);
        return err;
    }

    uint32_t fd_tell(uint32_t fd, uint64_t *offset)
    {
        uint32_t err = call("fd_tell", fd, OUT);
        *offset = get<uint64_t>(OUT);
        return err;
    }

    uint32_t path_create_directory(uint32_t fd, const std::string &path)
    {
        return call("path_create_directory", fd, PATH, put_bytes(PATH, path));
    }

    uint32_t path_filestat_get(uint32_t fd, uint32_t lookup,
                               const std::string &path, __wasi_filestat_t *stat)
    {
        uint32_t err = call("path_filestat_get", fd, lookup, PATH,
                            put_bytes(PATH, path), OUT);
        *stat = get<__wasi_filestat_t>(OUT);
        return err;
    }

    uint32_t path_filestat_set_times(uint32_t fd, uint32_t lookup,
                                     const std::string &path, uint64_t atim,
                                     uint64_t mtim, uint32_t flags)
    {
        return call("path_filestat_set_times", fd, lookup, PATH,
                    put_bytes(PATH, path), atim, mtim, flags);
    }

    uint32_t path_link(uint32_t old_fd, uint32_t lookup,
                       const std::string &old_path, uint32_t new_fd,
                       const std::string &new_path)
    {
        return call("path_link", old_fd, lookup, PATH,
                    put_bytes(PATH, old_path), new_fd, PATH2,
                    put_bytes(PATH2, new_path));
    }

    uint32_t path_open(uint32_t dir, uint32_t lookup, const std::string &path,
                       uint32_t oflags, uint64_t base, uint64_t inheriting,
                       uint32_t fdflags, uint32_t *fd)
    {
        uint32_t err =
            call("path_open", dir, lookup, PATH, put_bytes(PATH, path), oflags,
                 base, inheriting, fdflags, OUT);
        *fd = get<uint32_t>(OUT);
        return err;
    }

    uint32_t path_readlink(uint32_t fd, const std::string &path, uint32_t size,
                           std::string *target)
    {
        put<uint32_t>(OUT, 0);
        uint32_t err = call("path_readlink", fd, PATH, put_bytes(PATH, path),
                            DATA, size, OUT);
        *target = get_bytes(DATA, get<uint32_t>(OUT));
        return err;
    }

    uint32_t path_remove_directory(uint32_t fd, const std::string &path)
    {
        return call("path_remove_directory", fd, PATH, put_bytes(PATH, path));
    }

    uint32_t path_rename(uint32_t old_fd, const std::string &old_path,
                         uint32_t new_fd, const std::string &new_path)
    {
        return call("path_rename", old_fd, PATH, put_bytes(PATH, old_path),
                    new_fd, PATH2, put_bytes(PATH2, new_path));
    }

    uint32_t path_symlink(const std::string &target, uint32_t fd,
                          const std::string &path)
    {
        return call("path_symlink", PATH, put_bytes(PATH, target), fd, PATH2,
                    put_bytes(PATH2, path));
    }

    uint32_t path_unlink_file(uint32_t fd, const std::string &path)
    {
        return call("path_unlink_file", fd, PATH, put_bytes(PATH, path));
    }

    /* The name that the module has for a preopened directory */
    uint32_t preopen_name(uint32_t fd, std::string *name)
    {
        uint32_t err = call("fd_prestat_get", fd, OUT);
        if (err != __WASI_ESUCCESS)
            return err;
        EXPECT_EQ(__WASI_PREOPENTYPE_DIR, get<uint8_t>(OUT));
        uint32_t size = get<uint32_t>(OUT + 4);
        err = call("fd_prestat_dir_name", fd, DATA, size);
        *name = get_bytes(DATA, size);
        return err;
    }

    /* Open a file of the box, which must work */
    uint32_t open_file(const std::string &path, uint64_t rights = READ_WRITE,
                       uint32_t oflags = 0, uint32_t fdflags = 0)
    {
        uint32_t fd = 0;
        EXPECT_EQ(__WASI_ESUCCESS,
                  path_open(BOX, 0, path, oflags, rights, 0, fdflags, &fd))
            << path;
        return fd;
    }

    uint32_t open_dir(const std::string &path, uint64_t rights = DIR_RIGHTS)
    {
        uint32_t fd = 0;
        EXPECT_EQ(__WASI_ESUCCESS, path_open(BOX, 0, path, __WASI_O_DIRECTORY,
                                             rights, READ_WRITE, 0, &fd))
            << path;
        return fd;
    }

    /* The files of the host. A path is relative to the root of the test. */

    std::string host(const std::string &path) { return root + "/" + path; }

    void host_write(const std::string &path, const std::string &contents)
    {
        int fd = open(host(path).c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
        ASSERT_GE(fd, 0) << path << ": " << strerror(errno);
        EXPECT_EQ((ssize_t)contents.size(),
                  write(fd, contents.data(), contents.size()));
        close(fd);
    }

    std::string host_read(const std::string &path)
    {
        char buf[4096];
        int fd = open(host(path).c_str(), O_RDONLY);
        if (fd < 0)
            return "cannot open " + path + ": " + strerror(errno);
        ssize_t size = read(fd, buf, sizeof(buf));
        close(fd);
        return std::string(buf, size < 0 ? 0 : (size_t)size);
    }

    void host_mkdir(const std::string &path)
    {
        ASSERT_EQ(0, mkdir(host(path).c_str(), 0777)) << path;
    }

    void host_symlink(const std::string &target, const std::string &path)
    {
        ASSERT_EQ(0, symlink(target.c_str(), host(path).c_str())) << path;
    }

    /* What lstat says of a path, all zero when there is nothing there */
    struct stat host_stat(const std::string &path)
    {
        struct stat stat;
        if (lstat(host(path).c_str(), &stat) != 0)
            memset(&stat, 0, sizeof(stat));
        return stat;
    }

    bool host_exists(const std::string &path)
    {
        return host_stat(path).st_mode != 0;
    }

    static uint64_t nanoseconds(const struct timespec &time)
    {
        return (uint64_t)time.tv_sec * 1000000000 + (uint64_t)time.tv_nsec;
    }

    static uint64_t host_clock(clockid_t clock)
    {
        struct timespec time;
        EXPECT_EQ(0, clock_gettime(clock, &time));
        return nanoseconds(time);
    }

    /* All but the type, which WASI writes in its own way */
    static void expect_same_stat(const struct stat &expected,
                                 const __wasi_filestat_t &stat)
    {
        EXPECT_EQ(expected.st_dev, stat.st_dev);
        EXPECT_EQ(expected.st_ino, stat.st_ino);
        EXPECT_EQ(expected.st_nlink, stat.st_nlink);
        EXPECT_EQ((uint64_t)expected.st_size, stat.st_size);
        EXPECT_EQ(nanoseconds(expected.st_atim), stat.st_atim);
        EXPECT_EQ(nanoseconds(expected.st_mtim), stat.st_mtim);
        EXPECT_EQ(nanoseconds(expected.st_ctim), stat.st_ctim);
    }
};

#endif /* WASI_TEST_FIXTURE_H */
