/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* One of the two interpreters, in a library of its own. FUZZ_RUN is the name of
   its function: run_fast or run_classic. */

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "include/gc_export.h"
#include "include/wasm_export.h"
#include "gc/gc_object.h"
#include "interp/wasm.h"
#include "interp/wasm_runtime.h"
#include "engine.h"
#include "runtime.h"

/* The generator has functions with over 100 locals, so that the frames of 1,000
   calls take a few megabytes */
#define STACK_SIZE (8 << 20)
#define GC_HEAP_SIZE (16 << 20)

/* The elements of an array and of a table that are written */
#define MAX_ELEMENTS 16

/* A function type of the generator has up to 1,000 values */
#define MAX_CELLS 4096

struct Record {
    char *text;
    size_t length;
};

__attribute__((format(printf, 2, 3))) static void
write_text(struct Record *record, const char *format, ...)
{
    size_t room = RECORD_SIZE - record->length;
    va_list args;
    int length;

    va_start(args, format);
    length = vsnprintf(record->text + record->length, room, format, args);
    va_end(args);
    if (length < 0 || (size_t)length >= room)
        finding("a record that is too long");
    record->length += (size_t)length;
}

/* One word for each cause, as the interpreters and wasmtime have their own
   messages. The message is for a cause that has none. */
static const char *
trap_of(WASMExceptionId exception, const char *message)
{
    switch (exception) {
        case WASM_EXCE_UNREACHABLE:
            return "unreachable";
        case WASM_EXCE_INTEGER_DIVIDE_BY_ZERO:
            return "divide by zero";
        case WASM_EXCE_INTEGER_OVERFLOW:
            return "integer overflow";
        case WASM_EXCE_INVALID_CONVERSION:
            return "invalid conversion";
        case WASM_EXCE_MEMORY_OUT_OF_BOUNDS:
            return "out of memory bounds";
        case WASM_EXCE_TABLE_OUT_OF_BOUNDS:
        /* call_indirect past the end of the table */
        case WASM_EXCE_UNDEFINED_ELEMENT:
            return "out of table bounds";
        case WASM_EXCE_UNINITIALIZED_ELEMENT:
            return "uninitialized element";
        case WASM_EXCE_CALL_TYPE_MISMATCH:
            return "type of an indirect call";
        case WASM_EXCE_ARRAY_OUT_OF_BOUNDS:
            return "out of array bounds";
        case WASM_EXCE_CAST_FAILURE:
            return "cast";
        case WASM_EXCE_UNCAUGHT:
            return "exception";
        case WASM_EXCE_OPERAND_STACK_OVERFLOW:
        case WASM_EXCE_NATIVE_STACK_OVERFLOW:
            return NO_STACK;
        case WASM_EXCE_CREATE_RTT_OBJECT:
        case WASM_EXCE_CREATE_STRUCT:
        case WASM_EXCE_CREATE_ARRAY:
        case WASM_EXCE_CREATE_FUNC:
        case WASM_EXCE_CREATE_EXTERNREF:
        case WASM_EXCE_CREATE_EXTERN:
        case WASM_EXCE_CREATE_ANYREF:
        case WASM_EXCE_CREATE_EXCEPTION:
            return NO_MEMORY;
        case WASM_EXCE_NULL_FUNCTION:
        case WASM_EXCE_NULL_STRUCT:
        case WASM_EXCE_NULL_ARRAY:
        case WASM_EXCE_NULL_I31:
        case WASM_EXCE_NULL_EXCEPTION:
        case WASM_EXCE_NULL_REFERENCE:
            return "null";
        default:
            fprintf(stderr, "%s\n", message);
            finding("a trap that has no word");
            return NULL;
    }
}

/* What is inside another object is not opened: there may be a cycle */
static void
write_ref(struct Record *record, wasm_obj_t obj, bool open);

static void
write_value(struct Record *record, const wasm_value_t *value, uint8 type,
            bool open)
{
    switch (type) {
        /* read with their sign */
        case PACKED_TYPE_I8:
        case PACKED_TYPE_I16:
        case VALUE_TYPE_I32:
            write_text(record, " %d", value->i32);
            break;
        case VALUE_TYPE_I64:
            write_text(record, " %lld", (long long)value->i64);
            break;
        /* their bits, but a NaN of an operation may have any */
        case VALUE_TYPE_F32:
            if (isnan(value->f32))
                write_text(record, " nan");
            else
                write_text(record, " f32:%x", value->u32);
            break;
        case VALUE_TYPE_F64:
            if (isnan(value->f64))
                write_text(record, " nan");
            else
                write_text(record, " f64:%llx", (unsigned long long)value->u64);
            break;
        default:
            write_ref(record, value->gc_obj, open);
            break;
    }
}

static void
write_struct(struct Record *record, wasm_struct_obj_t obj)
{
    wasm_struct_type_t type =
        (wasm_struct_type_t)wasm_obj_get_defined_type((wasm_obj_t)obj);
    uint32 count = wasm_struct_type_get_field_count(type), i;
    wasm_value_t value;
    bool is_mutable;

    write_text(record, " struct(");
    for (i = 0; i < count; i++) {
        wasm_struct_obj_get_field(obj, i, true, &value);
        write_value(
            record, &value,
            wasm_struct_type_get_field_type(type, i, &is_mutable).value_type,
            false);
    }
    write_text(record, " )");
}

static void
write_array(struct Record *record, wasm_array_obj_t obj)
{
    wasm_array_type_t type =
        (wasm_array_type_t)wasm_obj_get_defined_type((wasm_obj_t)obj);
    uint32 length = wasm_array_obj_length(obj), i;
    wasm_value_t value;
    bool is_mutable;
    uint8 elem_type =
        wasm_array_type_get_elem_type(type, &is_mutable).value_type;

    write_text(record, " array:%u(", length);
    for (i = 0; i < length && i < MAX_ELEMENTS; i++) {
        wasm_array_obj_get_elem(obj, i, true, &value);
        write_value(record, &value, elem_type, false);
    }
    write_text(record, " )");
}

static void
write_ref(struct Record *record, wasm_obj_t obj, bool open)
{
    if (!obj)
        write_text(record, " null");
    else if (wasm_obj_is_i31_obj(obj))
        write_text(record, " i31:%d",
                   (int32)wasm_i31_obj_get_value((wasm_i31_obj_t)obj, true));
    else if (wasm_obj_is_exn_obj((WASMObjectRef)obj))
        write_text(record, " exn");
    else if (wasm_obj_is_externref_obj(obj))
        write_text(record, " extern");
    else if (wasm_obj_is_func_obj(obj))
        write_text(record, " func");
    else if (wasm_obj_is_struct_obj(obj)) {
        if (open)
            write_struct(record, (wasm_struct_obj_t)obj);
        else
            write_text(record, " struct");
    }
    else if (wasm_obj_is_array_obj(obj)) {
        if (open)
            write_array(record, (wasm_array_obj_t)obj);
        else
            write_text(record, " array");
    }
    else
        finding("a reference of no known kind");
}

/* Writes the value of the cells, and returns how many it takes */
static uint32
write_cells(struct Record *record, const uint32 *cells, uint8 type)
{
    wasm_value_t value = { 0 };

    memcpy(&value, cells, wasm_value_type_size(type));
    write_value(record, &value, type, true);
    return wasm_value_type_cell_num(type);
}

/* The arguments come from the position of each parameter. Returns false if one
   can not be null, and so has no value here. */
static bool
make_arguments(const WASMFuncType *type, uint32 *cells)
{
    uint32 cell = 0, i;

    if (type->param_cell_num > MAX_CELLS || type->ret_cell_num > MAX_CELLS)
        finding("a function with too many cells");
    memset(cells, 0, MAX_CELLS * sizeof(uint32));
    for (i = 0; i < type->param_count; i++) {
        uint8 param = type->types[i];
        wasm_value_t value = { 0 };

        switch (param) {
            case VALUE_TYPE_I32:
                value.i32 = (int32)i * 7 - 3;
                break;
            case VALUE_TYPE_I64:
                value.i64 = (int64)i * 1000000007 - 5;
                break;
            case VALUE_TYPE_F32:
                value.f32 = (float32)i * 1.5f - 1;
                break;
            case VALUE_TYPE_F64:
                value.f64 = (float64)i * 2.25 - 1;
                break;
            default:
                if (wasm_is_reftype_htref_non_nullable(param))
                    return false;
                break;
        }
        memcpy(cells + cell, &value, wasm_value_type_size(param));
        cell += wasm_value_type_cell_num(param);
    }
    return true;
}

static void
call(struct Record *record, wasm_exec_env_t exec_env,
     WASMModuleInstance *instance, WASMFunctionInstance *function,
     struct Counts *counts)
{
    const WASMFuncType *type = function->u.func->func_type;
    uint32 cells[MAX_CELLS], cell = 0, i;

    if (!make_arguments(type, cells)) {
        write_text(record, " not called");
        return;
    }
    counts->calls++;
    if (!wasm_runtime_call_wasm(exec_env, function, type->param_cell_num,
                                cells)) {
        write_text(
            record, " trap: %s",
            trap_of(instance->cur_exception.id, wasm_get_exception(instance)));
        wasm_runtime_clear_exception((wasm_module_inst_t)instance);
        return;
    }
    counts->ended++;
    for (i = 0; i < type->result_count; i++)
        cell += write_cells(record, cells + cell,
                            type->types[type->param_count + i]);
}

static void
write_memory(struct Record *record, const WASMMemoryInstance *memory)
{
    uint64 hash = 0xcbf29ce484222325, word, i;

    for (i = 0; i < memory->memory_data_size; i += sizeof(word)) {
        memcpy(&word, memory->memory_data + i, sizeof(word));
        /* Most of a memory is 0 */
        if (word != 0)
            hash = (hash ^ word ^ i) * 0x100000001b3;
    }
    write_text(record, " %u pages, %llx", memory->cur_page_count,
               (unsigned long long)hash);
}

static void
write_table(struct Record *record, const WASMTableInstance *table)
{
    uint32 i;

    write_text(record, " %u elements", table->cur_size);
    for (i = 0; i < table->cur_size && i < MAX_ELEMENTS; i++)
        write_ref(record, (wasm_obj_t)table->elems[i], true);
}

/* Nothing: a call that fails prints its frames if no one takes them */
static void
ignore_frames(wasm_exec_env_t exec_env)
{
    (void)exec_env;
}

/* The fuel of a module of the generator is its last export. A module of --case
   may have none. */
static uint32 *
find_fuel(const WASMModuleInstance *instance)
{
    const WASMModule *module = instance->module;
    const WASMExport *last = module->exports + module->export_count - 1;
    const WASMGlobalInstance *global;

    if (module->export_count == 0 || last->kind != EXPORT_KIND_GLOBAL)
        return NULL;
    global = &instance->e->globals[last->index];
    if (global->type != VALUE_TYPE_I32 || !global->is_mutable)
        return NULL;
    return (uint32 *)(instance->global_data + global->data_offset);
}

static void
run_instance(struct Record *record, WASMModuleInstance *instance,
             struct Counts *counts)
{
    const WASMModule *module = instance->module;
    uint32 count = module->export_count, i;
    wasm_exec_env_t exec_env =
        wasm_runtime_get_exec_env_singleton((wasm_module_inst_t)instance);
    uint32 *fuel = find_fuel(instance);

    if (!exec_env)
        finding("no environment to run");
    if (fuel)
        count--;

    for (i = 0; i < count; i++) {
        const WASMExport *export = &module->exports[i];

        if (export->kind != EXPORT_KIND_FUNC)
            continue;
        if (fuel)
            *fuel = FUEL;
        write_text(record, "function %u:", i);
        call(record, exec_env, instance, &instance->e->functions[export->index],
             counts);
        write_text(record, "\n");
    }
    /* What the calls left */
    for (i = 0; i < count; i++) {
        const WASMExport *export = &module->exports[i];

        switch (export->kind) {
            case EXPORT_KIND_GLOBAL:
            {
                const WASMGlobalInstance *global =
                    &instance->e->globals[export->index];

                write_text(record, "global %u:", i);
                write_cells(
                    record,
                    (uint32 *)(instance->global_data + global->data_offset),
                    global->type);
                break;
            }
            case EXPORT_KIND_MEMORY:
                write_text(record, "memory %u:", i);
                write_memory(record, instance->memories[export->index]);
                break;
            case EXPORT_KIND_TABLE:
                write_text(record, "table %u:", i);
                write_table(record, instance->tables[export->index]);
                break;
            default:
                continue;
        }
        write_text(record, "\n");
    }
}

__attribute__((visibility("default"))) void
FUZZ_RUN(const uint8_t *bytes, uint32_t size, char *text, struct Counts *counts)
{
    struct Record record = { text, 0 };
    LoadArgs args = { .name = "" };
    WASMError error = { 0 };
    /* The loader writes to it, and the module uses it */
    uint8 *copy = malloc(size);
    wasm_module_t module;
    wasm_module_inst_t instance;

    text[0] = '\0';
    memcpy(copy, bytes, size);
    start_runtime(GC_HEAP_SIZE);
    wasm_runtime_set_failed_call_callback(ignore_frames);
    if (!(module = wasm_runtime_load_ex(copy, size, &args, &error)))
        write_text(&record, "load: %s\n", error.text);
    else {
        if (!(instance =
                  wasm_runtime_instantiate(module, STACK_SIZE, 0, &error)))
            write_text(&record, "instantiation: %s\n",
                       trap_of(error.exception, error.text));
        else {
            run_instance(&record, (WASMModuleInstance *)instance, counts);
            wasm_runtime_deinstantiate(instance);
        }
        if (!wasm_runtime_unload_registered_module(module))
            finding("a module that does not unload");
    }
    end_runtime();
    free(copy);
}
