/*
 * Copyright (C) 2019 Intel Corporation.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* env.wasm_try, which sgleam's failure.isolate imports from its host, and the
   functions of the module sgleam, which draw images and show worlds. These
   ones, and the arguments, the clock and the random numbers of WASI, give
   again what they gave to the same program in sgleam, whose calls
   sgleam_keep_wasm.patch kept in the file that SGLEAM_CALLS names. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gc_export.h"

/* Call f with x. 1 if a stack overflow ended the call; any other trap and an
   exit stay pending, and go on when this returns. */
static int32_t
wasm_try(wasm_exec_env_t exec_env, void *f, void *x)
{
    wasm_module_inst_t inst = wasm_runtime_get_module_inst(exec_env);
    uint32_t argv[sizeof(void *) / sizeof(uint32_t)];
    WASMExceptionId exception;

    if (!f) {
        wasm_runtime_set_exception(inst, "null function reference");
        return 0;
    }

    memcpy(argv, &x, sizeof(x));
    if (wasm_runtime_call_func_ref(exec_env, (wasm_func_obj_t)f,
                                   sizeof(argv) / sizeof(argv[0]), argv))
        return 0;

    exception = wasm_runtime_get_exception_id(inst);
    if (exception != WASM_EXCE_OPERAND_STACK_OVERFLOW
        && exception != WASM_EXCE_NATIVE_STACK_OVERFLOW)
        return 0;
    wasm_runtime_clear_exception(inst);
    return 1;
}

/* The calls that sgleam kept */
static FILE *calls;

/* The program did not do what it did in sgleam: say it on stdout, which
   accept.py compares, and end the program. */
static void
differ(wasm_exec_env_t exec_env, const char *name, const char *what)
{
    printf("%s: %s not the one in sgleam\n", name, what);
    wasm_runtime_set_exception(wasm_runtime_get_module_inst(exec_env),
                               "another call in sgleam");
}

static bool
read_calls(void *buffer, size_t size)
{
    return fread(buffer, 1, size, calls) == size;
}

/* FNV-1a over the words of the memory */
static uint64_t
hash_memory(const uint8_t *memory, uint64_t size)
{
    uint64_t hash = 0xcbf29ce484222325, word, i;

    for (i = 0; i + sizeof(word) <= size; i += sizeof(word)) {
        memcpy(&word, memory + i, sizeof(word));
        hash = (hash ^ word) * 0x100000001b3;
    }
    return hash;
}

/* Any function of the list below: check that the program calls the function
   that it called in sgleam, with the same arguments and the same memory, and
   write what the function wrote. The attachment is its NativeSymbol. */
static void
replay(wasm_exec_env_t exec_env, uint64_t *args)
{
    const NativeSymbol *symbol = wasm_runtime_get_function_attachment(exec_env);
    const char *name = symbol->symbol.bytes, *types = symbol->signature + 1;
    wasm_memory_inst_t memory =
        wasm_runtime_get_default_memory(wasm_runtime_get_module_inst(exec_env));
    uint8_t *base = wasm_memory_get_base_address(memory);
    uint64_t memory_size = wasm_memory_get_cur_page_count(memory)
                           * wasm_memory_get_bytes_per_page(memory);
    char kept_name[32];
    uint64_t kept, hash;
    uint32_t i, size, address, status;

    if (!read_calls(kept_name, strlen(name) + 1)
        || memcmp(kept_name, name, strlen(name) + 1) != 0) {
        differ(exec_env, name, "the function is");
        return;
    }
    for (i = 0; types[i] != ')'; i++) {
        uint64_t arg = types[i] == 'i' ? *(uint32_t *)&args[i] : args[i];
        if (!read_calls(&kept, sizeof(kept)) || kept != arg) {
            differ(exec_env, name, "an argument is");
            return;
        }
    }
    if (!read_calls(&kept, sizeof(kept)) || !read_calls(&hash, sizeof(hash))
        || kept != memory_size || hash != hash_memory(base, memory_size)) {
        differ(exec_env, name, "the memory is");
        return;
    }
    if (read_calls(&status, sizeof(status))) {
        /* the runs of bytes that the call changed, and an empty one */
        while (read_calls(&size, sizeof(size))) {
            if (size == 0) {
                *(uint32_t *)args = status;
                return;
            }
            if (!read_calls(&address, sizeof(address))
                || (uint64_t)address + size > memory_size
                || !read_calls(base + address, size))
                break;
        }
    }
    differ(exec_env, name, "the end of the calls is");
}

static NativeSymbol symbols[] = { { WASM_NAME("wasm_try"), wasm_try, "(rr)i",
                                    NULL } };

/* The functions of the module sgleam in sgleam's
   engine/src/webassembly/imports.rs, and the ones of WASI that may give
   something else in another host or at another run */
static struct function {
    const char *module;
    NativeSymbol symbol;
} functions[] = {
    { "wasi_snapshot_preview1",
      { WASM_NAME("args_sizes_get"), replay, "(ii)i", NULL } },
    { "wasi_snapshot_preview1",
      { WASM_NAME("args_get"), replay, "(ii)i", NULL } },
    { "wasi_snapshot_preview1",
      { WASM_NAME("random_get"), replay, "(ii)i", NULL } },
    { "wasi_snapshot_preview1",
      { WASM_NAME("clock_time_get"), replay, "(iIi)i", NULL } },
    { "sgleam", { WASM_NAME("stack_overflow"), replay, "(iii)i", NULL } },
    { "sgleam", { WASM_NAME("answer_size"), replay, "()i", NULL } },
    { "sgleam", { WASM_NAME("answer"), replay, "(i)i", NULL } },
    { "sgleam", { WASM_NAME("repl_place"), replay, "(iiIi)i", NULL } },
    { "sgleam", { WASM_NAME("path_box"), replay, "(iii)i", NULL } },
    { "sgleam", { WASM_NAME("text_metrics"), replay, "(iii)i", NULL } },
    { "sgleam", { WASM_NAME("load_image"), replay, "(iii)i", NULL } },
    { "sgleam", { WASM_NAME("same_pixels"), replay, "(iiiiFFi)i", NULL } },
    { "sgleam", { WASM_NAME("print_image"), replay, "(iiFFi)i", NULL } },
    { "sgleam", { WASM_NAME("prints_images"), replay, "()i", NULL } },
    { "sgleam", { WASM_NAME("show_image"), replay, "(iiFFi)i", NULL } },
    { "sgleam", { WASM_NAME("show_player_image"), replay, "(iiiFFi)i", NULL } },
    { "sgleam", { WASM_NAME("open_mworld"), replay, "(ii)i", NULL } },
    { "sgleam", { WASM_NAME("close_display"), replay, "()i", NULL } },
    { "sgleam", { WASM_NAME("wait_event"), replay, "(I)i", NULL } },
    { "sgleam", { WASM_NAME("sleep"), replay, "(I)i", NULL } },
    { "sgleam", { WASM_NAME("image_to_svg"), replay, "(iiFF)i", NULL } },
};

uint32_t
get_native_lib(char **p_module_name, NativeSymbol **p_native_symbols)
{
    const char *path = getenv("SGLEAM_CALLS");
    uint32_t i;

    if (!path || !(calls = fopen(path, "rb"))) {
        fprintf(stderr, "SGLEAM_CALLS does not name a file\n");
        return 0;
    }
    /* the runner registers one module per library: the other ones go here */
    for (i = 0; i < sizeof(functions) / sizeof(functions[0]); i++) {
        NativeSymbol *symbol = &functions[i].symbol;
        symbol->attachment = symbol;
        if (!wasm_runtime_register_natives_raw(
                wasm_name_of(functions[i].module), symbol, 1))
            return 0;
    }
    *p_module_name = "env";
    *p_native_symbols = symbols;
    return sizeof(symbols) / sizeof(symbols[0]);
}

void
deinit_native_lib(void)
{
    /* on stdout, as in differ */
    if (calls && fgetc(calls) != EOF)
        printf("sgleam made more calls\n");
}
