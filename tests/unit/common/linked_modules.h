/*
 * Copyright (C) 2026 Intel Corporation. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#pragma once

#include <cstring>
#include <map>
#include <string>

#include "module_bytes.h"
#include "name_text.h"
#include "wasm_export.h"

/* The modules that a test imports from, by name, in place of files */
class LinkedModules
{
  public:
    explicit LinkedModules(std::map<std::string, Bytes> modules)
    {
        served() = std::move(modules);
        wasm_runtime_set_module_reader(read, release);
    }

    ~LinkedModules()
    {
        wasm_runtime_set_module_reader(nullptr, nullptr);
        served().clear();
    }

    /* Load and instantiate a module that imports them. Return what refused it,
       or "linked". */
    std::string link(Bytes importer)
    {
        char error_buf[128] = { 0 };
        wasm_module_t module =
            wasm_runtime_load(importer.data(), (uint32_t)importer.size(),
                              error_buf, sizeof(error_buf));
        if (!module)
            return error_buf;

        wasm_module_inst_t inst = wasm_runtime_instantiate(
            module, 8192, 0, error_buf, sizeof(error_buf));
        std::string result = inst ? "linked" : error_buf;
        if (inst)
            wasm_runtime_deinstantiate(inst);
        wasm_runtime_unload(module);
        return result;
    }

  private:
    static std::map<std::string, Bytes> &served()
    {
        static std::map<std::string, Bytes> modules;
        return modules;
    }

    static bool read(package_type_t, WASMName name, uint8_t **p_buffer,
                     uint32_t *p_size)
    {
        auto module = served().find(text_of(name));

        if (module == served().end())
            return false;
        /* the loader writes in the bytes */
        *p_size = (uint32_t)module->second.size();
        if (!(*p_buffer = (uint8_t *)wasm_runtime_malloc(*p_size)))
            return false;
        memcpy(*p_buffer, module->second.data(), *p_size);
        return true;
    }

    static void release(uint8_t *buffer, uint32_t)
    {
        wasm_runtime_free(buffer);
    }
};

/* The kinds of an import and of an export */
enum { KIND_TABLE = 1, KIND_MEMORY = 2 };

/* A module that defines a table or a memory, with the section of its kind given
   without the count, and exports it as "x" */
static inline Bytes
exporter(uint8_t kind, const Bytes &definition)
{
    Bytes m = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 };

    append_section(m, kind == KIND_TABLE ? 0x04 : 0x05, vec(1, definition));
    append_section(m, 0x07, { 0x01, 0x01, 'x', kind, 0x00 });
    return m;
}

/* A module that imports the table or the memory "x" of `from`, with the type
   given, and exports it again */
static inline Bytes
importer(const char *from, uint8_t kind, const Bytes &type)
{
    Bytes m = { 0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00 };
    Bytes import = { 0x01 };

    append(import, name(from));
    append(import, { 0x01, 'x', kind });
    append(import, type);
    append_section(m, 0x02, import);
    append_section(m, 0x07, { 0x01, 0x01, 'x', kind, 0x00 });
    return m;
}
