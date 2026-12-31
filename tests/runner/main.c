/*
 * Copyright (C) 2019 Intel Corporation.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 * Changed by the authors of swasm from the file of WAMR
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bh_platform.h"
#include "bh_read_file.h"
#include "wasm_export.h"

#if WASM_ENABLE_LIBC_WASI != 0
#include "libc_wasi.c"
#endif

#if BH_HAS_DLFCN
#include <dlfcn.h>
#endif

static int app_argc;
static char **app_argv;

/* clang-format off */
static int
print_help(void)
{
    printf("Usage: runner [-options] wasm_file [args...]\n");
    printf("options:\n");
    printf("  -f|--function name       Specify a function name of the module to run rather\n"
           "                           than main\n");
#if WASM_ENABLE_LOG != 0
    printf("  -v=n                     Set log verbose level (0 to 5, default is 2) larger\n"
           "                           level with more log\n");
#endif
    printf("  --stack-size=n           Set maximum stack size in bytes, default is 64 KB\n");
#if WASM_ENABLE_LIBC_WASI !=0
    printf("  --heap-size=n            Set maximum heap size in bytes, default is 0 KB when libc wasi is enabled\n");
#else
    printf("  --heap-size=n            Set maximum heap size in bytes, default is 16 KB when libc wasi is diabled\n");
#endif
#if WASM_ENABLE_LAZY_TRANSLATION != 0
    printf("  --lazy-validation        Validate a wasm function on its first call, not at load:\n");
    printf("                           a call to an invalid function throws an exception.\n");
    printf("                           On Linux the file is mapped, not read: don't change it\n");
    printf("                           while it runs\n");
#endif
#if WASM_ENABLE_GC != 0
    printf("  --gc-heap-size=n         Set maximum gc heap size in bytes: the heap\n");
    printf("                           grows up to it where it can, and has it from\n");
    printf("                           the start elsewhere. Default is %u MB, or\n",
           GC_HEAP_SIZE_MAX / (1024 * 1024));
    printf("                           %u KB where the heap can't grow\n",
           GC_HEAP_SIZE_DEFAULT / 1024);
#endif
    printf("  --repl                   Start a very simple REPL (read-eval-print-loop) mode\n"
           "                           that runs commands in the form of \"FUNC ARG...\"\n");
#if WASM_CONFIGURABLE_BOUNDS_CHECKS != 0
    printf("  --disable-bounds-checks  Disable bounds checks for memory accesses\n");
#endif
#if WASM_ENABLE_LIBC_WASI != 0
    libc_wasi_print_help();
#endif
#if BH_HAS_DLFCN
    printf("  --native-lib=<lib>       Register native libraries to the WASM module, which\n");
    printf("                           are shared object (.so) files, for example:\n");
    printf("                             --native-lib=test1.so --native-lib=test2.so\n");
#endif
#if WASM_ENABLE_MULTI_MODULE != 0
    printf("  --module-path=<path>     Indicate a module search path. default is current\n"
           "                           directory('./')\n");
#endif
#if WASM_ENABLE_LIB_PTHREAD != 0 || WASM_ENABLE_LIB_WASI_THREADS != 0
    printf("  --max-threads=n          Set maximum thread number per cluster, default is 4\n");
#endif
#if WASM_ENABLE_THREAD_MGR != 0
    printf("  --timeout=ms             Set the maximum execution time in ms.\n");
    printf("                           If it expires, the runtime aborts the execution\n");
    printf("                           with a trap.\n");
#endif
    return 1;
}
/* clang-format on */

static const void *
app_instance_main(wasm_module_inst_t module_inst)
{
    const char *exception;

    wasm_application_execute_main(module_inst, app_argc, app_argv);
    exception = wasm_runtime_get_exception(module_inst);
    return exception;
}

static const void *
app_instance_func(wasm_module_inst_t module_inst, const char *func_name)
{
    wasm_application_execute_func(module_inst, wasm_name_of(func_name),
                                  app_argc - 1, app_argv + 1);
    /* The result of wasm function or exception info was output inside
       wasm_application_execute_func(), here we don't output them again. */
    return wasm_runtime_get_exception(module_inst);
}

/* The name that a command has, in which a backslash and two hexadecimal digits
   are a byte. It takes the place of the text, which is never shorter. No name
   if a backslash has no digits after it. */
static WASMName
unescape_name(char *text)
{
    WASMName name = { text, 0 };
    char *to = text;

    while (*text) {
        if (*text == '\\') {
            char digits[3] = { 0 };

            if (!isxdigit((unsigned char)text[1])
                || !isxdigit((unsigned char)text[2]))
                return wasm_name_of(NULL);
            memcpy(digits, text + 1, 2);
            *to++ = (char)strtol(digits, NULL, 16);
            text += 3;
        }
        else {
            *to++ = *text++;
        }
    }
    name.size = (uint32)(to - name.bytes);
    return name;
}

/**
 * Split a string into an array of strings
 * Returns NULL on failure
 * Memory must be freed by caller
 * Based on: http://stackoverflow.com/a/11198630/471795
 */
static char **
split_string(char *str, int *count, const char *delimer)
{
    char **res = NULL, **res1;
    char *p, *rest;
    int idx = 0;

    /* The first field is kept even when it is empty, because a module may
       export a function under the empty name and the line calling it is
       nothing but the delimiter and the arguments.  strtok alone would skip
       past it and hand back the first argument as the name. */
    rest = strpbrk(str, delimer);
    if (rest)
        *rest++ = '\0';

    if (!(res = (char **)malloc(sizeof(char *))))
        return NULL;
    res[idx++] = str;

    /* split the rest and append the tokens to 'res' */
    for (p = rest ? strtok(rest, delimer) : NULL; p;
         p = strtok(NULL, delimer)) {
        res1 = res;
        res = (char **)realloc(res1, sizeof(char *) * (uint32)(idx + 1));
        if (res == NULL) {
            free(res1);
            return NULL;
        }
        res[idx++] = p;
    }

    /* a NULL closes the array, as it always did */
    res1 = res;
    res = (char **)realloc(res1, sizeof(char *) * (uint32)(idx + 1));
    if (res == NULL) {
        free(res1);
        return NULL;
    }
    res[idx] = NULL;

    if (count) {
        *count = idx;
    }
    return res;
}

/* read an exported global instead of calling an exported function */
#define GET_GLOBAL_CMD "__get_global__ "

static void *
app_instance_repl(wasm_module_inst_t module_inst)
{
    char *cmd = NULL;
    size_t len = 0;
    ssize_t n;

    while ((printf("webassembly> "), fflush(stdout),
            n = getline(&cmd, &len, stdin))
           != -1) {
        bh_assert(n > 0);
        if (cmd[n - 1] == '\n') {
            if (n == 1)
                continue;
            else
                cmd[n - 1] = '\0';
        }
        if (!strcmp(cmd, "__exit__")) {
            printf("exit repl mode\n");
            break;
        }
        if (!strncmp(cmd, GET_GLOBAL_CMD, strlen(GET_GLOBAL_CMD))) {
            const char *exception;
            WASMName name = unescape_name(cmd + strlen(GET_GLOBAL_CMD));

            if (!name.bytes) {
                LOG_ERROR("bad name in the command");
                break;
            }
            wasm_application_get_global(module_inst, name);
            if ((exception = wasm_runtime_get_exception(module_inst)))
                printf("%s\n", exception);
            continue;
        }
        app_argv = split_string(cmd, &app_argc, " ");
        if (app_argv == NULL) {
            LOG_ERROR("Wasm prepare param failed: split string failed.\n");
            break;
        }
        if (app_argc != 0) {
            const char *exception;
            WASMName name = unescape_name(app_argv[0]);

            if (!name.bytes) {
                LOG_ERROR("bad name in the command");
                free(app_argv);
                break;
            }
            wasm_application_execute_func(module_inst, name, app_argc - 1,
                                          app_argv + 1);
            if ((exception = wasm_runtime_get_exception(module_inst)))
                printf("%s\n", exception);
        }
        free(app_argv);
    }
    free(cmd);
    return NULL;
}

#if BH_HAS_DLFCN
struct native_lib {
    void *handle;

    uint32 (*get_native_lib)(char **p_module_name,
                             NativeSymbol **p_native_symbols);
    int (*init_native_lib)(void);
    void (*deinit_native_lib)(void);

    char *module_name;
    NativeSymbol *native_symbols;
    uint32 n_native_symbols;
};

struct native_lib *
load_native_lib(const char *name)
{
    struct native_lib *lib = wasm_runtime_malloc(sizeof(*lib));
    if (lib == NULL) {
        LOG_WARNING("warning: failed to load native library %s because of "
                    "allocation failure",
                    name);
        goto fail;
    }
    memset(lib, 0, sizeof(*lib));

    /* open the native library */
    if (!(lib->handle = dlopen(name, RTLD_NOW | RTLD_GLOBAL))
        && !(lib->handle = dlopen(name, RTLD_LAZY))) {
        LOG_WARNING("warning: failed to load native library %s. %s", name,
                    dlerror());
        goto fail;
    }

    lib->init_native_lib = dlsym(lib->handle, "init_native_lib");
    lib->get_native_lib = dlsym(lib->handle, "get_native_lib");
    lib->deinit_native_lib = dlsym(lib->handle, "deinit_native_lib");

    if (!lib->get_native_lib) {
        LOG_WARNING("warning: failed to lookup `get_native_lib` function "
                    "from native lib %s",
                    name);
        goto fail;
    }

    if (lib->init_native_lib) {
        int ret = lib->init_native_lib();
        if (ret != 0) {
            LOG_WARNING("warning: `init_native_lib` function from native "
                        "lib %s failed with %d",
                        name, ret);
            goto fail;
        }
    }

    lib->n_native_symbols =
        lib->get_native_lib(&lib->module_name, &lib->native_symbols);

    /* register native symbols */
    if (!(lib->n_native_symbols > 0 && lib->module_name && lib->native_symbols
          && wasm_runtime_register_natives(wasm_name_of(lib->module_name),
                                           lib->native_symbols,
                                           lib->n_native_symbols))) {
        LOG_WARNING("warning: failed to register native lib %s", name);
        if (lib->deinit_native_lib) {
            lib->deinit_native_lib();
        }
        goto fail;
    }
    return lib;
fail:
    if (lib != NULL) {
        if (lib->handle != NULL) {
            dlclose(lib->handle);
        }
        wasm_runtime_free(lib);
    }
    return NULL;
}

static uint32
load_and_register_native_libs(const char **native_lib_list,
                              uint32 native_lib_count,
                              struct native_lib **native_lib_loaded_list)
{
    uint32 i, native_lib_loaded_count = 0;

    for (i = 0; i < native_lib_count; i++) {
        struct native_lib *lib = load_native_lib(native_lib_list[i]);
        if (lib == NULL) {
            continue;
        }
        native_lib_loaded_list[native_lib_loaded_count++] = lib;
    }

    return native_lib_loaded_count;
}

static void
unregister_and_unload_native_libs(uint32 native_lib_count,
                                  struct native_lib **native_lib_loaded_list)
{
    uint32 i;

    for (i = 0; i < native_lib_count; i++) {
        struct native_lib *lib = native_lib_loaded_list[i];

        /* unregister native symbols */
        if (!wasm_runtime_unregister_natives(wasm_name_of(lib->module_name),
                                             lib->native_symbols)) {
            LOG_WARNING("warning: failed to unregister native lib %p",
                        lib->handle);
            continue;
        }

        if (lib->deinit_native_lib) {
            lib->deinit_native_lib();
        }

        dlclose(lib->handle);
        wasm_runtime_free(lib);
    }
}
#endif /* BH_HAS_DLFCN */

/* Whether a finished run leaves its memory to the process's exit. Not where
   something looks for leaks, where the process doesn't own its memory, or where
   the teardown also stops threads or devices. */
#if defined(__linux__) && defined(NDEBUG) && !defined(__SANITIZE_ADDRESS__) \
    && WASM_ENABLE_THREAD_MGR == 0
#define LEAVE_TEARDOWN_TO_EXIT
#endif
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#undef LEAVE_TEARDOWN_TO_EXIT
#endif
#endif

#if WASM_ENABLE_LAZY_TRANSLATION != 0 && defined(__linux__)
/* Map a wasm file instead of copying it to a buffer. The loader writes to
   it, so the mapping is private. Returns NULL for what has to be read instead:
   a pipe, an empty file, an AOT file. */
static uint8 *
map_wasm_file(const char *filename, uint32 *p_size)
{
    struct stat stat_buf;
    uint8 *buf = MAP_FAILED;
    int fd = open(filename, O_RDONLY);

    if (fd == -1)
        return NULL;

    if (fstat(fd, &stat_buf) == 0 && S_ISREG(stat_buf.st_mode)
        && stat_buf.st_size > 0 && (uint64)stat_buf.st_size <= UINT32_MAX)
        buf = mmap(NULL, (size_t)stat_buf.st_size, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE, fd, 0);
    close(fd);

    if (buf == MAP_FAILED)
        return NULL;

    *p_size = (uint32)stat_buf.st_size;
    if (get_package_type(buf, *p_size) != Wasm_Module_Bytecode) {
        os_munmap(buf, *p_size);
        return NULL;
    }
    return buf;
}
#endif

#if WASM_ENABLE_MULTI_MODULE != 0
static char *
handle_module_path(const char *module_path)
{
    /* next character after '=' */
    return (strchr(module_path, '=')) + 1;
}

static char *module_search_path = ".";

static bool
module_reader_callback(package_type_t module_type, WASMName module_name,
                       uint8 **p_buffer, uint32 *p_size)
{
    char *file_format = NULL;
    /* no file has such a name */
    if (memchr(module_name.bytes, 0, module_name.size))
        return false;
    if (module_type == Wasm_Module_Bytecode)
        file_format = ".wasm";
    bh_assert(file_format);
    const char *format = "%s/%.*s%s";
    int sz = strlen(module_search_path) + strlen("/") + module_name.size
             + strlen(file_format) + 1;
    char *wasm_file_name = wasm_runtime_malloc(sz);
    if (!wasm_file_name) {
        return false;
    }
    snprintf(wasm_file_name, sz, format, module_search_path,
             WASM_NAME_ARGS(module_name), file_format);
    *p_buffer = (uint8_t *)bh_read_file_to_buffer(wasm_file_name, p_size);

    wasm_runtime_free(wasm_file_name);
    return *p_buffer != NULL;
}

static void
module_destroyer_callback(uint8 *buffer, uint32 size)
{
    if (!buffer) {
        return;
    }

    wasm_runtime_free(buffer);
    buffer = NULL;
}
#endif /* WASM_ENABLE_MULTI_MODULE */

#if WASM_ENABLE_GLOBAL_HEAP_POOL != 0
static char global_heap_buf[WASM_GLOBAL_HEAP_SIZE] = { 0 };
#else
static void *
malloc_func(
#if WASM_MEM_ALLOC_WITH_USAGE != 0
    mem_alloc_usage_t usage,
#endif
#if WASM_MEM_ALLOC_WITH_USER_DATA != 0
    void *user_data,
#endif
    unsigned int size)
{
    return malloc(size);
}

static void *
realloc_func(
#if WASM_MEM_ALLOC_WITH_USAGE != 0
    mem_alloc_usage_t usage, bool full_size_mmaped,
#endif
#if WASM_MEM_ALLOC_WITH_USER_DATA != 0
    void *user_data,
#endif
    void *ptr, unsigned int size)
{
    return realloc(ptr, size);
}

static void
free_func(
#if WASM_MEM_ALLOC_WITH_USAGE != 0
    mem_alloc_usage_t usage,
#endif
#if WASM_MEM_ALLOC_WITH_USER_DATA != 0
    void *user_data,
#endif
    void *ptr)
{
    free(ptr);
}
#endif /* end of WASM_ENABLE_GLOBAL_HEAP_POOL */

#if WASM_ENABLE_THREAD_MGR != 0
struct timeout_arg {
    uint32 timeout_ms;
    wasm_module_inst_t inst;
#if defined(BH_HAS_STD_ATOMIC)
    _Atomic
#endif
        bool cancel;
};

void *
timeout_thread(void *vp)
{
    const struct timeout_arg *arg = vp;
    const uint64 end_time =
        os_time_get_boot_us() + (uint64)arg->timeout_ms * 1000;
    while (!arg->cancel) {
        const uint64 now = os_time_get_boot_us();
        if ((int64)(now - end_time) > 0) {
            wasm_runtime_terminate(arg->inst);
            break;
        }
        const uint64 left_us = end_time - now;
        uint32 us;
        if (left_us >= 100 * 1000) {
            us = 100 * 1000;
        }
        else {
            us = left_us;
        }
        os_usleep(us);
    }
    return NULL;
}
#endif

#if WASM_ENABLE_DUMP_CALL_STACK != 0
static void
ignore_failed_call(wasm_exec_env_t exec_env)
{
    (void)exec_env;
}
#endif

int
main(int argc, char *argv[])
{
    int32 ret = -1;
    char *wasm_file = NULL;
    const char *func_name = NULL;
    uint8 *wasm_file_buf = NULL;
    uint32 wasm_file_size;
    uint32 stack_size = 64 * 1024;
#if WASM_ENABLE_LIBC_WASI != 0
    uint32 heap_size = 0;
#else
    uint32 heap_size = 16 * 1024;
#endif
#if WASM_ENABLE_GC != 0
    /* 0: no size asked for */
    uint32 gc_heap_size = 0;
#endif
    wasm_module_t wasm_module = NULL;
    wasm_module_inst_t wasm_module_inst = NULL;
    RunningMode running_mode = 0;
    RuntimeInitArgs init_args;
    struct InstantiationArgs2 *inst_args;
    LoadArgs load_args = { 0 };
    char error_buf[128] = { 0 };
#if WASM_ENABLE_LOG != 0
    int log_verbose_level = 2;
#endif
    bool is_repl_mode = false;
    bool is_file_mapped = false;
#if WASM_CONFIGURABLE_BOUNDS_CHECKS != 0
    bool disable_bounds_checks = false;
#endif
#if WASM_ENABLE_LIBC_WASI != 0
    libc_wasi_parse_context_t wasi_parse_ctx;
#endif
#if BH_HAS_DLFCN
    const char *native_lib_list[8] = { NULL };
    uint32 native_lib_count = 0;
    struct native_lib *native_lib_loaded_list[8];
    uint32 native_lib_loaded_count = 0;
#endif
#if WASM_ENABLE_THREAD_MGR != 0
    int timeout_ms = -1;
#endif

#if WASM_ENABLE_LIBC_WASI != 0
    memset(&wasi_parse_ctx, 0, sizeof(wasi_parse_ctx));
#endif

    /* Process options. */
    for (argc--, argv++; argc > 0 && argv[0][0] == '-'; argc--, argv++) {
        if (!strcmp(argv[0], "-f") || !strcmp(argv[0], "--function")) {
            argc--, argv++;
            if (argc < 2) {
                return print_help();
            }
            func_name = argv[0];
        }
#if WASM_ENABLE_LOG != 0
        else if (!strncmp(argv[0], "-v=", 3)) {
            log_verbose_level = atoi(argv[0] + 3);
            if (log_verbose_level < 0 || log_verbose_level > 5)
                return print_help();
        }
#endif
        else if (!strcmp(argv[0], "--repl")) {
            is_repl_mode = true;
        }
#if WASM_CONFIGURABLE_BOUNDS_CHECKS != 0
        else if (!strcmp(argv[0], "--disable-bounds-checks")) {
            disable_bounds_checks = true;
        }
#endif
        else if (!strncmp(argv[0], "--stack-size=", 13)) {
            if (argv[0][13] == '\0')
                return print_help();
            stack_size = atoi(argv[0] + 13);
        }
        else if (!strncmp(argv[0], "--heap-size=", 12)) {
            if (argv[0][12] == '\0')
                return print_help();
            heap_size = atoi(argv[0] + 12);
        }
#if WASM_ENABLE_LAZY_TRANSLATION != 0
        else if (!strcmp(argv[0], "--lazy-validation")) {
            load_args.lazy_validation = true;
        }
#endif
#if WASM_ENABLE_GC != 0
        else if (!strncmp(argv[0], "--gc-heap-size=", 15)) {
            if (argv[0][15] == '\0')
                return print_help();
            gc_heap_size = atoi(argv[0] + 15);
        }
#endif
#if BH_HAS_DLFCN
        else if (!strncmp(argv[0], "--native-lib=", 13)) {
            if (argv[0][13] == '\0')
                return print_help();
            if (native_lib_count >= sizeof(native_lib_list) / sizeof(char *)) {
                printf("Only allow max native lib number %d\n",
                       (int)(sizeof(native_lib_list) / sizeof(char *)));
                return 1;
            }
            native_lib_list[native_lib_count++] = argv[0] + 13;
        }
#endif
#if WASM_ENABLE_MULTI_MODULE != 0
        else if (!strncmp(argv[0],
                          "--module-path=", strlen("--module-path="))) {
            module_search_path = handle_module_path(argv[0]);
            if (!strlen(module_search_path)) {
                return print_help();
            }
        }
#endif
#if WASM_ENABLE_LIB_PTHREAD != 0 || WASM_ENABLE_LIB_WASI_THREADS != 0
        else if (!strncmp(argv[0], "--max-threads=", 14)) {
            if (argv[0][14] == '\0')
                return print_help();
            wasm_runtime_set_max_thread_num(atoi(argv[0] + 14));
        }
#endif
#if WASM_ENABLE_THREAD_MGR != 0
        else if (!strncmp(argv[0], "--timeout=", 10)) {
            if (argv[0][10] == '\0')
                return print_help();
            timeout_ms = atoi(argv[0] + 10);
        }
#endif
        else {
#if WASM_ENABLE_LIBC_WASI != 0
            libc_wasi_parse_result_t result =
                libc_wasi_parse(argv[0], &wasi_parse_ctx);
            switch (result) {
                case LIBC_WASI_PARSE_RESULT_OK:
                    continue;
                case LIBC_WASI_PARSE_RESULT_NEED_HELP:
                    return print_help();
                case LIBC_WASI_PARSE_RESULT_BAD_PARAM:
                    return 1;
            }
#else
            return print_help();
#endif
        }
    }

    if (argc == 0)
        return print_help();

    wasm_file = argv[0];
    app_argc = argc;
    app_argv = argv;

    memset(&init_args, 0, sizeof(RuntimeInitArgs));

    init_args.running_mode = running_mode;
#if WASM_ENABLE_GLOBAL_HEAP_POOL != 0
    init_args.mem_alloc_type = Alloc_With_Pool;
    init_args.mem_alloc_option.pool.heap_buf = global_heap_buf;
    init_args.mem_alloc_option.pool.heap_size = sizeof(global_heap_buf);
#else
    init_args.mem_alloc_type = Alloc_With_Allocator;
#if WASM_MEM_ALLOC_WITH_USER_DATA != 0
    /* Set user data for the allocator is needed */
    /* init_args.mem_alloc_option.allocator.user_data = user_data; */
#endif
    init_args.mem_alloc_option.allocator.malloc_func = malloc_func;
    init_args.mem_alloc_option.allocator.realloc_func = realloc_func;
    init_args.mem_alloc_option.allocator.free_func = free_func;
#endif

#if WASM_ENABLE_GC != 0
    init_args.gc_heap_size = gc_heap_size;
#endif

    /* initialize runtime environment */
    if (!wasm_runtime_full_init(&init_args)) {
        printf("Init runtime environment failed.\n");
        return -1;
    }

#if WASM_ENABLE_LOG != 0
    bh_log_set_verbose_level(log_verbose_level);
#endif

#if WASM_ENABLE_DUMP_CALL_STACK != 0
    /* the tests compare stdout, where the frames would go */
    wasm_runtime_set_failed_call_callback(ignore_failed_call);
#endif

#if BH_HAS_DLFCN
    native_lib_loaded_count = load_and_register_native_libs(
        native_lib_list, native_lib_count, native_lib_loaded_list);
#endif

    /* load WASM byte buffer from WASM bin file */
#if WASM_ENABLE_LAZY_TRANSLATION != 0 && defined(__linux__)
    /* a load that validates reads all of the code anyway, and what it has
       validated must not change with the file */
    if (load_args.lazy_validation
        && (wasm_file_buf = map_wasm_file(wasm_file, &wasm_file_size)))
        is_file_mapped = true;
#endif
    if (!wasm_file_buf
        && !(wasm_file_buf =
                 (uint8 *)bh_read_file_to_buffer(wasm_file, &wasm_file_size)))
        goto fail1;

#if WASM_ENABLE_MULTI_MODULE != 0
    wasm_runtime_set_module_reader(module_reader_callback,
                                   module_destroyer_callback);
#endif

    /* load WASM module */
    load_args.name = "";
    if (!(wasm_module =
              wasm_runtime_load_ex(wasm_file_buf, wasm_file_size, &load_args,
                                   error_buf, sizeof(error_buf)))) {
        printf("%s\n", error_buf);
        goto fail2;
    }

    if (!wasm_runtime_instantiation_args_create(&inst_args)) {
        printf("failed to create instantiate args\n");
        goto fail3;
    }
    wasm_runtime_instantiation_args_set_default_stack_size(inst_args,
                                                           stack_size);
    wasm_runtime_instantiation_args_set_host_managed_heap_size(inst_args,
                                                               heap_size);
#if WASM_ENABLE_LIBC_WASI != 0
    libc_wasi_set_init_args(inst_args, argc, argv, &wasi_parse_ctx);
#endif

    /* instantiate the module */
    wasm_module_inst = wasm_runtime_instantiate_ex2(
        wasm_module, inst_args, error_buf, sizeof(error_buf));
    wasm_runtime_instantiation_args_destroy(inst_args);
    if (!wasm_module_inst) {
        printf("%s\n", error_buf);
        goto fail3;
    }

#if WASM_CONFIGURABLE_BOUNDS_CHECKS != 0
    if (disable_bounds_checks) {
        wasm_runtime_set_bounds_checks(wasm_module_inst, false);
    }
#endif

#if WASM_ENABLE_THREAD_MGR != 0
    struct timeout_arg timeout_arg;
    korp_tid timeout_tid;
    if (timeout_ms >= 0) {
        timeout_arg.timeout_ms = timeout_ms;
        timeout_arg.inst = wasm_module_inst;
        timeout_arg.cancel = false;
        ret = os_thread_create(&timeout_tid, timeout_thread, &timeout_arg,
                               APP_THREAD_STACK_SIZE_DEFAULT);
        if (ret != 0) {
            printf("Failed to start timeout\n");
            goto fail5;
        }
    }
#endif

    ret = 0;
    const char *exception = NULL;
    if (is_repl_mode) {
        app_instance_repl(wasm_module_inst);
    }
    else if (func_name) {
        exception = app_instance_func(wasm_module_inst, func_name);
        if (exception) {
            /* got an exception */
            ret = 1;
        }
    }
    else {
        exception = app_instance_main(wasm_module_inst);
        if (exception) {
            /* got an exception */
            ret = 1;
        }
    }

#if WASM_ENABLE_LIBC_WASI != 0
    if (ret == 0) {
        /* propagate wasi exit code. */
        ret = wasm_runtime_get_wasi_exit_code(wasm_module_inst);
    }
#endif

    if (exception) {
        /* the program's own output is on stdout, and this is not part of it:
           a run that traps still printed everything it printed before the
           trap, and anything comparing that against a reference would be
           comparing this line too.  Flush first, so the two stay in order
           when they end up in the same place. */
        fflush(stdout);
        fprintf(stderr, "%s\n", exception);
    }

#if WASM_ENABLE_THREAD_MGR != 0
    if (timeout_ms >= 0) {
        timeout_arg.cancel = true;
        os_thread_join(timeout_tid, NULL);
    }
#endif

#ifdef LEAVE_TEARDOWN_TO_EXIT
#if BH_HAS_DLFCN
    /* a native library may have work to do when it is unloaded */
    if (native_lib_loaded_count == 0)
#endif
        return ret;
#endif

#if WASM_ENABLE_THREAD_MGR != 0
fail5:
#endif
    /* destroy the module instance */
    wasm_runtime_deinstantiate(wasm_module_inst);

fail3:
    /* unload the module */
    wasm_runtime_unload(wasm_module);

fail2:
    /* free the file buffer */
    if (!is_file_mapped)
        wasm_runtime_free(wasm_file_buf);
    else
        os_munmap(wasm_file_buf, wasm_file_size);

fail1:
#if BH_HAS_DLFCN
    /* unload the native libraries */
    unregister_and_unload_native_libs(native_lib_loaded_count,
                                      native_lib_loaded_list);
#endif

    /* destroy runtime environment */
    wasm_runtime_destroy();

    return ret;
}
