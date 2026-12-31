/*
 * Copyright (C) 2019 Intel Corporation.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 * Changed by the authors of swasm from the file of WAMR
 */

#include "interp/wasm_loader.h"
#include "util/bh_platform.h"
#include "interp/wasm.h"
#include "interp/wasm_opcode.h"
#include "interp/wasm_runtime.h"
#include "runtime/wasm_loader_common.h"
#include "runtime/wasm_native.h"
#include "runtime/wasm_memory.h"
#if WASM_ENABLE_GC != 0
#include "gc/gc_type.h"
#include "gc/gc_canon_type.h"
#include "gc/gc_object.h"
#endif

#ifndef TRACE_WASM_LOADER
#define TRACE_WASM_LOADER 0
#endif

/* Whether the load records GC stack maps: the fast interpreter when it
   translates, the classic one for each function */
#if WASM_ENABLE_GC != 0
#define GC_STACK_MAPS 1
#else
#define GC_STACK_MAPS 0
#endif

/* Read a value of given type from the address pointed to by the given
   pointer and increase the pointer to the position just after the
   value being read.  */
#define TEMPLATE_READ_VALUE(Type, p) \
    (p += sizeof(Type), *(Type *)(p - sizeof(Type)))

#if WASM_ENABLE_MEMORY64 != 0
static bool
is_table_64bit(WASMModule *module, uint32 table_idx)
{
    if (table_idx < module->import_table_count)
        return !!(module->import_tables[table_idx].u.table.table_type.flags
                  & TABLE64_FLAG);
    else
        return !!(module->tables[table_idx - module->import_table_count]
                      .table_type.flags
                  & TABLE64_FLAG);

    return false;
}
#endif

static void
set_error_buf(char *error_buf, uint32 error_buf_size, const char *string)
{
    wasm_loader_set_error_buf(error_buf, error_buf_size, string, false);
}

#if WASM_ENABLE_MEMORY64 != 0
static void
set_error_buf_mem_offset_out_of_range(char *error_buf, uint32 error_buf_size)
{
    wasm_loader_set_error_buf(error_buf, error_buf_size, "offset out of range",
                              false);
}
#endif

__attribute__((format(printf, 3, 4))) static void
set_error_buf_v(char *error_buf, uint32 error_buf_size, const char *format, ...)
{
    va_list args;
    char buf[128];

    if (error_buf != NULL) {
        va_start(args, format);
        vsnprintf(buf, sizeof(buf), format, args);
        va_end(args);
        snprintf(error_buf, error_buf_size, "WASM module load failed: %s", buf);
    }
}

static bool
check_buf(const uint8 *buf, const uint8 *buf_end, uint32 length,
          char *error_buf, uint32 error_buf_size)
{
    if ((uintptr_t)buf + length < (uintptr_t)buf
        || (uintptr_t)buf + length > (uintptr_t)buf_end) {
        set_error_buf(error_buf, error_buf_size,
                      "unexpected end of section or function");
        return false;
    }
    return true;
}

static bool
check_buf1(const uint8 *buf, const uint8 *buf_end, uint32 length,
           char *error_buf, uint32 error_buf_size)
{
    if ((uintptr_t)buf + length < (uintptr_t)buf
        || (uintptr_t)buf + length > (uintptr_t)buf_end) {
        set_error_buf(error_buf, error_buf_size, "unexpected end");
        return false;
    }
    return true;
}

#define CHECK_BUF(buf, buf_end, length)                                    \
    do {                                                                   \
        if (!check_buf(buf, buf_end, length, error_buf, error_buf_size)) { \
            goto fail;                                                     \
        }                                                                  \
    } while (0)

#define CHECK_BUF1(buf, buf_end, length)                                    \
    do {                                                                    \
        if (!check_buf1(buf, buf_end, length, error_buf, error_buf_size)) { \
            goto fail;                                                      \
        }                                                                   \
    } while (0)

/* Each element of a vector takes a byte or more. Checked before the room for
   the elements is allocated, or a few bytes would ask for all the memory. */
#define CHECK_COUNT(buf, buf_end, count) CHECK_BUF(buf, buf_end, count)

#define skip_leb(p) while (*p++ & 0x80)
#define skip_leb_int64(p, p_end) skip_leb(p)
#define skip_leb_uint32(p, p_end) skip_leb(p)
#define skip_leb_int32(p, p_end) skip_leb(p)
#define skip_leb_mem_offset(p, p_end) skip_leb(p)
#if WASM_ENABLE_MULTI_MEMORY == 0
/* not an index but a reserved byte, and a byte is all it may be */
#define skip_leb_memidx(p, p_end) ((void)(p)++)
#define skip_leb_align(p, p_end) skip_leb(p)
#else
#define skip_leb_memidx(p, p_end) skip_leb(p)
/* Skip the following memidx if applicable */
#define skip_leb_align(p, p_end)       \
    do {                               \
        if (*p++ & OPT_MEMIDX_FLAG)    \
            skip_leb_uint32(p, p_end); \
    } while (0)
#endif

#define read_uint8(p) TEMPLATE_READ_VALUE(uint8, p)
#define read_uint32(p) TEMPLATE_READ_VALUE(uint32, p)

#define read_leb_int64(p, p_end, res)                                   \
    do {                                                                \
        uint64 res64;                                                   \
        if (!read_leb_in_section((uint8 **)&p, p_end, 64, true, &res64, \
                                 error_buf, error_buf_size))            \
            goto fail;                                                  \
        res = (int64)res64;                                             \
    } while (0)

#if WASM_ENABLE_MEMORY64 != 0
/*
 * A memarg offset is a u64 in the format whatever the memory it addresses is,
 * so read it as one and let the reader name what is wrong with the encoding.
 * Only then is it a question of the memory: an offset that does not fit the
 * index type is a well formed number in the wrong range, and the spec has a
 * name of its own for that.
 */
#define read_leb_mem_offset(p, p_end, res)                                    \
    do {                                                                      \
        uint64 res64;                                                         \
        if (!read_leb_in_section((uint8 **)&p, p_end, 64, false, &res64,      \
                                 error_buf, error_buf_size))                  \
            goto fail;                                                        \
        if (!is_memory64 && res64 > UINT32_MAX) {                             \
            set_error_buf_mem_offset_out_of_range(error_buf, error_buf_size); \
            goto fail;                                                        \
        }                                                                     \
        res = (mem_offset_t)res64;                                            \
    } while (0)
#else
#define read_leb_mem_offset(p, p_end, res) read_leb_uint32(p, p_end, res)
#endif

#define read_leb_uint32(p, p_end, res)                                   \
    do {                                                                 \
        uint64 res64;                                                    \
        if (!read_leb_in_section((uint8 **)&p, p_end, 32, false, &res64, \
                                 error_buf, error_buf_size))             \
            goto fail;                                                   \
        res = (uint32)res64;                                             \
    } while (0)

#define read_leb_int32(p, p_end, res)                                   \
    do {                                                                \
        uint64 res64;                                                   \
        if (!read_leb_in_section((uint8 **)&p, p_end, 32, true, &res64, \
                                 error_buf, error_buf_size))            \
            goto fail;                                                  \
        res = (int32)res64;                                             \
    } while (0)

/* memidx names one of the module's memories */
#define check_memidx_in_range(module, memidx)                               \
    do {                                                                    \
        if (memidx >= module->import_memory_count + module->memory_count) { \
            set_error_buf_v(error_buf, error_buf_size, "unknown memory %d", \
                            memidx);                                        \
            goto fail;                                                      \
        }                                                                   \
    } while (0)

#if WASM_ENABLE_MULTI_MEMORY != 0
#define check_memidx(module, memidx) check_memidx_in_range(module, memidx)
/* Bit 6(0x40) indicating the optional memidx, and reset bit 6 for
 * alignment check */
#define read_leb_memarg(p, p_end, res)                      \
    do {                                                    \
        read_leb_uint32(p, p_end, res);                     \
        memidx = 0;                                         \
        if (res & OPT_MEMIDX_FLAG) {                        \
            res &= ~OPT_MEMIDX_FLAG;                        \
            read_leb_uint32(p, p_end, memidx); /* memidx */ \
            check_memidx(module, memidx);                   \
        }                                                   \
    } while (0)
#define read_leb_memidx(p, p_end, res)     \
    do {                                   \
        pb_read_leb_uint32(p, p_end, res); \
        check_memidx(module, res);         \
    } while (0)
#else
/* reserved byte 0x00 */
#define check_memidx(module, memidx)                                        \
    do {                                                                    \
        (void)module;                                                       \
        if (memidx != 0) {                                                  \
            set_error_buf(error_buf, error_buf_size, "zero byte expected"); \
            goto fail;                                                      \
        }                                                                   \
    } while (0)
/* Without multi memory the memory index of memory.size, memory.grow and the
   bulk operations is a reserved byte: one byte holding zero.  Reading it as a
   LEB128 index lets a zero written in more bytes than it needs pass, which is
   malformed. */
#define read_leb_memidx(p, p_end, res)                                      \
    do {                                                                    \
        CHECK_BUF(p, p_end, 1);                                             \
        res = read_uint8(p);                                                \
        if (res != 0) {                                                     \
            set_error_buf(error_buf, error_buf_size, "zero byte expected"); \
            goto fail;                                                      \
        }                                                                   \
    } while (0)
#define read_leb_memarg(p, p_end, res) read_leb_uint32(p, p_end, res)
#endif

const char *
wasm_loader_type_name(uint8 type)
{
    char *type_str[] = { "v128", "f64", "f32", "i64", "i32" };
#if WASM_ENABLE_GC != 0
    char *type_str_ref[] = { "stringview_iter",
                             "stringview_wtf16",
                             "(ref null ht)",
                             "(ref ht)",
                             "", /* reserved */
                             "stringview_wtf8",
                             "stringref",
                             "", /* reserved */
                             "exnref",
                             "arrayref",
                             "structref",
                             "i31ref",
                             "eqref",
                             "anyref",
                             "externref",
                             "funcref",
                             "nullref",
                             "nullexternref",
                             "nullfuncref",
                             "nullexnref" };
#endif

    if (type >= VALUE_TYPE_V128 && type <= VALUE_TYPE_I32)
        return type_str[type - VALUE_TYPE_V128];
#if WASM_ENABLE_GC != 0
    else if (wasm_is_type_reftype(type))
        return type_str_ref[type - REF_TYPE_STRINGVIEWITER];
#endif
    else if (type == VALUE_TYPE_FUNCREF)
        return "funcref";
    else if (type == VALUE_TYPE_EXTERNREF)
        return "externref";
    else
        return "unknown type";
}

/* Whether it is the type of an operand of dead code, which takes one cell
   whatever the type it is popped as */
static bool
is_any_type(uint8 type)
{
    return type == VALUE_TYPE_ANY || type == VALUE_TYPE_ANY_REF;
}

static bool
is_32bit_type(uint8 type)
{
    if (type == VALUE_TYPE_I32
        || type == VALUE_TYPE_F32
        /* the operand stack is in polymorphic state */
        || is_any_type(type)
#if WASM_ENABLE_GC != 0
        || (sizeof(uintptr_t) == 4 && wasm_is_type_reftype(type))
#elif WASM_ENABLE_REF_TYPES != 0
        /* For reference types, we use uint32 index to represent
           the funcref and externref */
        || type == VALUE_TYPE_FUNCREF || type == VALUE_TYPE_EXTERNREF
#endif
    )
        return true;
    return false;
}

static bool
is_64bit_type(uint8 type)
{
    if (type == VALUE_TYPE_I64 || type == VALUE_TYPE_F64
#if WASM_ENABLE_GC != 0
        || (sizeof(uintptr_t) == 8 && wasm_is_type_reftype(type))
#endif
    )
        return true;
    return false;
}

#if WASM_ENABLE_GC != 0
static bool
is_packed_type(uint8 type)
{
    return (type == PACKED_TYPE_I8 || type == PACKED_TYPE_I16) ? true : false;
}
#endif

static bool
is_byte_a_type(uint8 type)
{
    return (is_valid_value_type_for_interpreter(type)
            || (type == VALUE_TYPE_VOID))
               ? true
               : false;
}

#if WASM_ENABLE_SIMD != 0
#if WASM_ENABLE_FAST_INTERP != 0
static V128
read_i8x16(uint8 *p_buf, char *error_buf, uint32 error_buf_size)
{
    V128 result;
    uint8 i;

    for (i = 0; i != 16; ++i) {
        result.i8x16[i] = read_uint8(p_buf);
    }

    return result;
}
#endif
#endif /* end of WASM_ENABLE_SIMD */

static void *
loader_malloc(uint64 size, char *error_buf, uint32 error_buf_size)
{
    void *mem;

    if (size >= UINT32_MAX || !(mem = wasm_runtime_malloc((uint32)size))) {
        set_error_buf(error_buf, error_buf_size, "allocate memory failed");
        return NULL;
    }

    memset(mem, 0, (uint32)size);
    return mem;
}

bool
wasm_check_utf8_str(const uint8 *str, uint32 len)
{
    /* The valid ranges are taken from page 125, below link
       https://www.unicode.org/versions/Unicode9.0.0/ch03.pdf */
    const uint8 *p = str, *p_end = str + len;
    uint8 chr;

    while (p < p_end) {
        chr = *p;

        if (chr < 0x80) {
            p++;
        }
        else if (chr >= 0xC2 && chr <= 0xDF && p + 1 < p_end) {
            if (p[1] < 0x80 || p[1] > 0xBF) {
                return false;
            }
            p += 2;
        }
        else if (chr >= 0xE0 && chr <= 0xEF && p + 2 < p_end) {
            if (chr == 0xE0) {
                if (p[1] < 0xA0 || p[1] > 0xBF || p[2] < 0x80 || p[2] > 0xBF) {
                    return false;
                }
            }
            else if (chr == 0xED) {
                if (p[1] < 0x80 || p[1] > 0x9F || p[2] < 0x80 || p[2] > 0xBF) {
                    return false;
                }
            }
            else { /* chr >= 0xE1 && chr <= 0xEF */
                if (p[1] < 0x80 || p[1] > 0xBF || p[2] < 0x80 || p[2] > 0xBF) {
                    return false;
                }
            }
            p += 3;
        }
        else if (chr >= 0xF0 && chr <= 0xF4 && p + 3 < p_end) {
            if (chr == 0xF0) {
                if (p[1] < 0x90 || p[1] > 0xBF || p[2] < 0x80 || p[2] > 0xBF
                    || p[3] < 0x80 || p[3] > 0xBF) {
                    return false;
                }
            }
            else if (chr <= 0xF3) { /* and also chr >= 0xF1 */
                if (p[1] < 0x80 || p[1] > 0xBF || p[2] < 0x80 || p[2] > 0xBF
                    || p[3] < 0x80 || p[3] > 0xBF) {
                    return false;
                }
            }
            else { /* chr == 0xF4 */
                if (p[1] < 0x80 || p[1] > 0x8F || p[2] < 0x80 || p[2] > 0xBF
                    || p[3] < 0x80 || p[3] > 0xBF) {
                    return false;
                }
            }
            p += 4;
        }
        else {
            return false;
        }
    }
    return (p == p_end);
}

/* Give a name a copy of the bytes, which the module owns, at the head of its
   list. A 0 ends the copy, for wasm_module_get_name. */
static bool
add_const_name(const uint8 *bytes, uint32 size, WASMModule *module,
               WASMName *name, char *error_buf, uint32 error_buf_size)
{
    StringNode *node;
    char *copy;

    if (!(node = loader_malloc(sizeof(StringNode) + (uint64)size + 1, error_buf,
                               error_buf_size))) {
        return false;
    }

    copy = (char *)(node + 1);
    bh_memcpy_s(copy, size + 1, bytes, size);
    copy[size] = '\0';

    node->str.bytes = copy;
    node->str.size = size;
    node->next = module->const_str_list;
    module->const_str_list = node;

    *name = node->str;
    return true;
}

/* Give a name the bytes, in the file buffer if that stays, or else in a new
   copy */
static bool
read_new_name(const uint8 *bytes, uint32 size, WASMModule *module,
              bool is_load_from_file_buf, WASMName *name, char *error_buf,
              uint32 error_buf_size)
{
    if (!wasm_check_utf8_str(bytes, size)) {
        set_error_buf(error_buf, error_buf_size, "invalid UTF-8 encoding");
        return false;
    }

    if (size == 0) {
        *name = wasm_name_of("");
        return true;
    }

    if (is_load_from_file_buf) {
        name->bytes = (const char *)bytes;
        name->size = size;
        return true;
    }

    return add_const_name(bytes, size, module, name, error_buf, error_buf_size);
}

/* The same, with one copy for the names that are equal */
static bool
read_name(const uint8 *bytes, uint32 size, WASMModule *module,
          bool is_load_from_file_buf, WASMName *name, char *error_buf,
          uint32 error_buf_size)
{
    WASMName read = { (const char *)bytes, size };
    StringNode *node;

    if (!is_load_from_file_buf) {
        for (node = module->const_str_list; node; node = node->next) {
            if (wasm_name_equal(node->str, read)) {
                *name = node->str;
                return true;
            }
        }
    }

    return read_new_name(bytes, size, module, is_load_from_file_buf, name,
                         error_buf, error_buf_size);
}

bool
wasm_set_module_name(WASMModule *module, WASMName name, char *error_buf,
                     uint32_t error_buf_size)
{
    return name.bytes
           && read_name((const uint8 *)name.bytes, name.size, module, false,
                        &module->name, error_buf, error_buf_size);
}

WASMName
wasm_get_module_name(WASMModule *module)
{
    return module->name;
}

static void *
memory_realloc(void *mem_old, uint32 size_old, uint32 size_new, char *error_buf,
               uint32 error_buf_size)
{
    uint8 *mem_new;
    bh_assert(size_new > size_old);

    if ((mem_new = wasm_runtime_realloc(mem_old, size_new))) {
        memset(mem_new + size_old, 0, size_new - size_old);
        return mem_new;
    }

    if ((mem_new = loader_malloc(size_new, error_buf, error_buf_size))
        && mem_old) {
        bh_memcpy_s(mem_new, size_new, mem_old, size_old);
        wasm_runtime_free(mem_old);
    }
    return mem_new;
}

#define MEM_REALLOC(mem, size_old, size_new)                               \
    do {                                                                   \
        void *mem_new = memory_realloc(mem, size_old, size_new, error_buf, \
                                       error_buf_size);                    \
        if (!mem_new)                                                      \
            goto fail;                                                     \
        mem = mem_new;                                                     \
    } while (0)

/* Make room in an array for one more element past count, if it is full */
#define GROW_ARRAY(array, count, max, initial)                    \
    do {                                                          \
        if (count >= max) {                                       \
            uint32 max_new = max ? max * 2 : initial;             \
            if ((uint64)sizeof(*array) * max_new >= UINT32_MAX) { \
                set_error_buf(error_buf, error_buf_size,          \
                              "allocate memory failed");          \
                goto fail;                                        \
            }                                                     \
            MEM_REALLOC(array, (uint32)sizeof(*array) * max,      \
                        (uint32)sizeof(*array) * max_new);        \
            max = max_new;                                        \
        }                                                         \
    } while (0)

static bool
check_type_index(const WASMModule *module, uint32 type_count, uint32 type_index,
                 char *error_buf, uint32 error_buf_size)
{
    if (type_index >= type_count) {
        set_error_buf_v(error_buf, error_buf_size, "unknown type %d",
                        type_index);
        return false;
    }
    return true;
}

#if WASM_ENABLE_GC != 0
static bool
check_array_type(const WASMModule *module, uint32 type_index, char *error_buf,
                 uint32 error_buf_size)
{
    if (!check_type_index(module, module->type_count, type_index, error_buf,
                          error_buf_size)) {
        return false;
    }
    if (module->types[type_index]->type_flag != WASM_TYPE_ARRAY) {
        set_error_buf(error_buf, error_buf_size, "unknown array type");
        return false;
    }

    return true;
}
#endif

/*
 * if no GC is enabled, an valid type is always a function type.
 * but if GC is enabled, we need to check the type flag
 */
static bool
check_function_type(const WASMModule *module, uint32 type_index,
                    char *error_buf, uint32 error_buf_size)
{
    if (!check_type_index(module, module->type_count, type_index, error_buf,
                          error_buf_size)) {
        return false;
    }

#if WASM_ENABLE_GC != 0
    if (module->types[type_index]->type_flag != WASM_TYPE_FUNC) {
        set_error_buf(error_buf, error_buf_size, "unknown function type");
        return false;
    }
#endif

    return true;
}

static bool
check_function_index(const WASMModule *module, uint32 function_index,
                     char *error_buf, uint32 error_buf_size)
{
    if (function_index
        >= module->import_function_count + module->function_count) {
        set_error_buf_v(error_buf, error_buf_size, "unknown function %u",
                        function_index);
        return false;
    }
    return true;
}

typedef struct InitValue {
    uint8 type;
    uint8 flag;
#if WASM_ENABLE_GC != 0
    uint8 gc_opcode;
    WASMRefType ref_type;
#endif
    WASMValue value;
#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
    InitializerExpression *expr;
#endif
} InitValue;

typedef struct ConstExprContext {
    uint32 sp;
    uint32 size;
    WASMModule *module;
    InitValue *stack;
    InitValue data[WASM_CONST_EXPR_STACK_SIZE];
} ConstExprContext;

static void
init_const_expr_stack(ConstExprContext *ctx, WASMModule *module)
{
    ctx->sp = 0;
    ctx->module = module;
    ctx->stack = ctx->data;
    ctx->size = WASM_CONST_EXPR_STACK_SIZE;
}

static bool
push_const_expr_stack(ConstExprContext *ctx, uint8 flag, uint8 type,
#if WASM_ENABLE_GC != 0
                      WASMRefType *ref_type, uint8 gc_opcode,
#endif
                      WASMValue *value,
#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
                      InitializerExpression *expr,
#endif
                      char *error_buf, uint32 error_buf_size)
{
    InitValue *cur_value;

    if (ctx->sp >= ctx->size) {
        /* doubled, so that a long array.new_fixed isn't copied once for
           every few elements */
        uint32 size_new = ctx->size * 2;

        if ((uint64)sizeof(InitValue) * size_new >= UINT32_MAX) {
            set_error_buf(error_buf, error_buf_size, "allocate memory failed");
            goto fail;
        }
        if (ctx->stack != ctx->data) {
            MEM_REALLOC(ctx->stack, ctx->size * (uint32)sizeof(InitValue),
                        size_new * (uint32)sizeof(InitValue));
        }
        else {
            /* ctx->stack stays on data until the copy is made, so that a
               failure leaves the operands where the caller frees them */
            InitValue *stack =
                loader_malloc(size_new * (uint64)sizeof(InitValue), error_buf,
                              error_buf_size);
            if (!stack) {
                goto fail;
            }
            bh_memcpy_s(stack, size_new * (uint32)sizeof(InitValue), ctx->data,
                        ctx->size * (uint32)sizeof(InitValue));
            ctx->stack = stack;
        }
        ctx->size = size_new;
    }

    cur_value = &ctx->stack[ctx->sp++];
    cur_value->type = type;
    cur_value->flag = flag;
    cur_value->value = *value;

#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
    cur_value->expr = expr;
#endif

#if WASM_ENABLE_GC != 0
    cur_value->gc_opcode = gc_opcode;
    if (wasm_is_type_multi_byte_type(type)) {
        bh_memcpy_s(&cur_value->ref_type, wasm_reftype_struct_size(ref_type),
                    ref_type, wasm_reftype_struct_size(ref_type));
    }
#endif

    return true;
fail:
    return false;
}

#if WASM_ENABLE_GC != 0
/**
 * The kind of constant expression an operand came from, as one of the
 * INIT_EXPR_TYPE_XXX values. `flag` is the opcode byte the operand was
 * pushed with and `gc_opcode` the 0xFB sub-opcode where that byte is
 * WASM_OP_GC_PREFIX.
 */
static uint8
init_expr_type_of_operand(uint8 flag, uint8 gc_opcode)
{
    if (flag != WASM_OP_GC_PREFIX)
        return flag;

    switch (gc_opcode) {
        case WASM_OP_STRUCT_NEW:
            return INIT_EXPR_TYPE_STRUCT_NEW;
        case WASM_OP_STRUCT_NEW_DEFAULT:
            return INIT_EXPR_TYPE_STRUCT_NEW_DEFAULT;
        case WASM_OP_ARRAY_NEW:
            return INIT_EXPR_TYPE_ARRAY_NEW;
        case WASM_OP_ARRAY_NEW_DEFAULT:
            return INIT_EXPR_TYPE_ARRAY_NEW_DEFAULT;
        case WASM_OP_ARRAY_NEW_FIXED:
            return INIT_EXPR_TYPE_ARRAY_NEW_FIXED;
        case WASM_OP_REF_I31:
            return INIT_EXPR_TYPE_I31_NEW;
        case WASM_OP_ANY_CONVERT_EXTERN:
            return INIT_EXPR_TYPE_ANY_CONVERT_EXTERN;
        case WASM_OP_EXTERN_CONVERT_ANY:
            return INIT_EXPR_TYPE_EXTERN_CONVERT_ANY;
        default:
            bh_assert(0);
            return INIT_EXPR_NONE;
    }
}
#endif /* end of WASM_ENABLE_GC != 0 */

static bool
pop_const_expr_stack(ConstExprContext *ctx, uint8 *p_flag, uint8 type,
#if WASM_ENABLE_GC != 0
                     WASMRefType *ref_type, uint8 *p_gc_opcode,
#endif
                     WASMValue *p_value,
#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
                     InitializerExpression **p_expr,
#endif
                     char *error_buf, uint32 error_buf_size)
{
    InitValue *cur_value;

    if (ctx->sp == 0) {
        set_error_buf(error_buf, error_buf_size,
                      "type mismatch: const expr stack underflow");
        return false;
    }

    cur_value = &ctx->stack[--ctx->sp];

#if WASM_ENABLE_GC == 0
    if (cur_value->type != type) {
        set_error_buf(error_buf, error_buf_size, "type mismatch");
        return false;
    }
#else
    if (!wasm_reftype_is_subtype_of(cur_value->type, &cur_value->ref_type, type,
                                    ref_type, ctx->module->types,
                                    ctx->module->type_count)) {
        set_error_buf_v(error_buf, error_buf_size, "%s%s%s",
                        "type mismatch: expect ", wasm_loader_type_name(type),
                        " but got other");
        return false;
    }
#endif

    if (p_flag)
        *p_flag = cur_value->flag;
    if (p_value)
        *p_value = cur_value->value;
#if WASM_ENABLE_GC != 0
    if (p_gc_opcode)
        *p_gc_opcode = cur_value->gc_opcode;
#endif
#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
    if (p_expr)
        *p_expr = cur_value->expr;
#endif
    return true;
}

#if WASM_ENABLE_GC != 0
/* Pop the operand of an instruction that keeps it for the instantiation: its
   value, and in *p_init_expr_type the kind of expression that it is. A binary
   operation has no value yet, so its value is the expression it built. */
static bool
pop_const_expr_operand(ConstExprContext *ctx, uint8 type, WASMRefType *ref_type,
                       uint8 *p_init_expr_type, WASMValue *p_value,
                       char *error_buf, uint32 error_buf_size)
{
    uint8 flag = 0, gc_opcode = 0;
#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
    InitializerExpression *expr = NULL;
#endif

    if (!pop_const_expr_stack(ctx, &flag, type, ref_type, &gc_opcode, p_value,
#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
                              &expr,
#endif
                              error_buf, error_buf_size))
        return false;

    *p_init_expr_type = init_expr_type_of_operand(flag, gc_opcode);
#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
    if (is_expr_binary_op(flag)) {
        memset(p_value, 0, sizeof(*p_value));
        p_value->data = expr;
    }
#endif
    return true;
}
#endif /* end of WASM_ENABLE_GC != 0 */

static void
destroy_const_expr_stack(ConstExprContext *ctx)
{
    if (ctx->stack != ctx->data) {
        wasm_runtime_free(ctx->stack);
    }
}

#if WASM_ENABLE_GC != 0
/* Check that struct.new_default can make a value of the struct type: a field
   whose type has no null has no default value */
static bool
check_struct_defaultable(const WASMStructType *struct_type, char *error_buf,
                         uint32 error_buf_size)
{
    uint32 i;

    for (i = 0; i < struct_type->field_count; i++) {
        if (wasm_is_reftype_htref_non_nullable(
                struct_type->fields[i].field_type)) {
            set_error_buf(error_buf, error_buf_size,
                          "type mismatch: non-defaultable type");
            return false;
        }
    }
    return true;
}

/* The same for the elements of array.new_default */
static bool
check_array_defaultable(const WASMArrayType *array_type, char *error_buf,
                        uint32 error_buf_size)
{
    if (wasm_is_reftype_htref_non_nullable(array_type->elem_type)) {
        set_error_buf(error_buf, error_buf_size,
                      "type mismatch: non-defaultable type");
        return false;
    }
    return true;
}

/*
 * Take the length of an `array.new` or an `array.new_default` off the
 * constant expression stack.  The length is an operand, so it is an
 * expression: keep the number when that expression is an `i32.const` and the
 * operand itself otherwise, since what a `global.get` or an arithmetic
 * operation is worth is not known until instantiation.  The allocation the
 * length sizes cannot depend on it either way -- `array.new` repeats one
 * operand however long the array is.
 */
static bool
take_const_expr_array_length(ConstExprContext *const_expr_ctx, uint32 *p_length,
                             uint8 *p_length_flag, WASMValue *p_length_value,
                             char *error_buf, uint32 error_buf_size)
{
    if (!pop_const_expr_operand(const_expr_ctx, VALUE_TYPE_I32, NULL,
                                p_length_flag, p_length_value, error_buf,
                                error_buf_size))
        return false;

    *p_length = 0;
    if (*p_length_flag == INIT_EXPR_TYPE_I32_CONST) {
        *p_length = (uint32)p_length_value->i32;
        *p_length_flag = INIT_EXPR_NONE;
        memset(p_length_value, 0, sizeof(*p_length_value));
    }
    return true;
}
#endif /* end of WASM_ENABLE_GC != 0 */

/* Whether something outside the bodies refers to the function */
static bool *
declared_ref_of(WASMModule *module, uint32 func_idx)
{
    if (func_idx < module->import_function_count)
        return &module->import_functions[func_idx].u.function.is_declared_ref;
    return &module->functions[func_idx - module->import_function_count]
                ->is_declared_ref;
}

/* Note that the global, the table, the element segment or the export being
   loaded refers to the function */
static void
declare_func_ref(WASMModule *module, uint32 func_idx)
{
    *declared_ref_of(module, func_idx) = true;
}

/* for init expr
 *    (data (i32.add (i32.const 0) (i32.sub (i32.const 1) (i32.const 2)))),
 *   the binary format is
 *       0x11: 41 00 ; i32.const 0
 *       0x13: 41 01 ; i32.const 1
 *       0x15: 41 02 ; i32.const 2
 *       0x17: 6b    ; i32.sub
 *       0x18: 6a    ; i32.add
 *   for traversal: read opcodes and push them onto the stack. When encountering
 *   a binary opcode, pop two values from the stack which become the left and
 *  right child nodes of this binary operation node.
 */
static bool
load_init_expr(WASMModule *module, const uint8 **p_buf, const uint8 *buf_end,
               InitializerExpression *init_expr, uint8 type, void *ref_type,
               char *error_buf, uint32 error_buf_size)
{
    const uint8 *p = *p_buf, *p_end = buf_end;
    uint8 flag, *p_float;
    uint32 i;
    ConstExprContext const_expr_ctx = { 0 };
    WASMValue cur_value = { 0 };
#if WASM_ENABLE_GC != 0
    uint32 opcode1, type_idx;
    uint8 opcode;
    WASMRefType cur_ref_type = { 0 };
#endif
#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
    InitializerExpression *cur_expr = NULL;
#endif

    init_const_expr_stack(&const_expr_ctx, module);

    CHECK_BUF(p, p_end, 1);
    flag = read_uint8(p);

    while (flag != WASM_OP_END) {
        switch (flag) {
            /* i32.const */
            case INIT_EXPR_TYPE_I32_CONST:
                read_leb_int32(p, p_end, cur_value.i32);

                if (!push_const_expr_stack(&const_expr_ctx, flag,
                                           VALUE_TYPE_I32,
#if WASM_ENABLE_GC != 0
                                           NULL, 0,
#endif
                                           &cur_value,
#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
                                           NULL,
#endif
                                           error_buf, error_buf_size))
                    goto fail;
                break;
            /* i64.const */
            case INIT_EXPR_TYPE_I64_CONST:
                read_leb_int64(p, p_end, cur_value.i64);

                if (!push_const_expr_stack(&const_expr_ctx, flag,
                                           VALUE_TYPE_I64,
#if WASM_ENABLE_GC != 0
                                           NULL, 0,
#endif
                                           &cur_value,
#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
                                           NULL,
#endif
                                           error_buf, error_buf_size))
                    goto fail;
                break;
            /* f32.const */
            case INIT_EXPR_TYPE_F32_CONST:
                CHECK_BUF(p, p_end, 4);
                p_float = (uint8 *)&cur_value.f32;
                for (i = 0; i < sizeof(float32); i++)
                    *p_float++ = *p++;

                if (!push_const_expr_stack(&const_expr_ctx, flag,
                                           VALUE_TYPE_F32,
#if WASM_ENABLE_GC != 0
                                           NULL, 0,
#endif
                                           &cur_value,
#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
                                           NULL,
#endif
                                           error_buf, error_buf_size))
                    goto fail;
                break;
            /* f64.const */
            case INIT_EXPR_TYPE_F64_CONST:
                CHECK_BUF(p, p_end, 8);
                p_float = (uint8 *)&cur_value.f64;
                for (i = 0; i < sizeof(float64); i++)
                    *p_float++ = *p++;

                if (!push_const_expr_stack(&const_expr_ctx, flag,
                                           VALUE_TYPE_F64,
#if WASM_ENABLE_GC != 0
                                           NULL, 0,
#endif
                                           &cur_value,
#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
                                           NULL,
#endif
                                           error_buf, error_buf_size))
                    goto fail;
                break;
#if WASM_ENABLE_SIMD != 0
#if WASM_ENABLE_FAST_INTERP != 0
            /* v128.const */
            case INIT_EXPR_TYPE_V128_CONST:
            {
                uint64 high, low;
                uint32 simd_opcode;

                /* the opcode of all the SIMD instructions is the same, and the
                   one after it tells which it is */
                read_leb_uint32(p, p_end, simd_opcode);
                if (simd_opcode != SIMD_v128_const) {
                    set_error_buf(error_buf, error_buf_size,
                                  "illegal opcode "
                                  "or constant expression required "
                                  "or type mismatch");
                    goto fail;
                }

                CHECK_BUF(p, p_end, 16);
                wasm_runtime_read_v128(p, &high, &low);
                p += 16;

                cur_value.v128.i64x2[0] = high;
                cur_value.v128.i64x2[1] = low;

                if (!push_const_expr_stack(&const_expr_ctx, flag,
                                           VALUE_TYPE_V128,
#if WASM_ENABLE_GC != 0
                                           NULL, 0,
#endif
                                           &cur_value,
#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
                                           NULL,
#endif
                                           error_buf, error_buf_size))
                    goto fail;
                break;
            }
#endif
#endif /* end of WASM_ENABLE_SIMD */
#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
            case INIT_EXPR_TYPE_I32_ADD:
            case INIT_EXPR_TYPE_I32_SUB:
            case INIT_EXPR_TYPE_I32_MUL:
            case INIT_EXPR_TYPE_I64_ADD:
            case INIT_EXPR_TYPE_I64_SUB:
            case INIT_EXPR_TYPE_I64_MUL:
            {

                InitializerExpression *l_expr, *r_expr;
                WASMValue l_value = { 0 };
                WASMValue r_value = { 0 };
                uint8 l_flag, r_flag;
                uint8 value_type;

                if (flag == INIT_EXPR_TYPE_I32_ADD
                    || flag == INIT_EXPR_TYPE_I32_SUB
                    || flag == INIT_EXPR_TYPE_I32_MUL) {
                    value_type = VALUE_TYPE_I32;
                }
                else {
                    value_type = VALUE_TYPE_I64;
                }

                /* If right flag indicates a binary operation, right expr will
                 * be popped from stack. Otherwise, allocate a new expr for
                 * right expr. Same for left expr.
                 */
                if (!(pop_const_expr_stack(&const_expr_ctx, &r_flag, value_type,
#if WASM_ENABLE_GC != 0
                                           NULL, NULL,
#endif
                                           &r_value, &r_expr, error_buf,
                                           error_buf_size))) {
                    goto fail;
                }
                if (!is_expr_binary_op(r_flag)) {
                    if (!(r_expr = wasm_loader_const_expr_malloc(
                              module, sizeof(InitializerExpression), error_buf,
                              error_buf_size))) {
                        goto fail;
                    }
                    r_expr->init_expr_type = r_flag;
                    r_expr->u.unary.v = r_value;
                }

                if (!(pop_const_expr_stack(&const_expr_ctx, &l_flag, value_type,
#if WASM_ENABLE_GC != 0
                                           NULL, NULL,
#endif
                                           &l_value, &l_expr, error_buf,
                                           error_buf_size))) {
                    goto fail;
                }
                if (!is_expr_binary_op(l_flag)) {
                    if (!(l_expr = wasm_loader_const_expr_malloc(
                              module, sizeof(InitializerExpression), error_buf,
                              error_buf_size))) {
                        goto fail;
                    }
                    l_expr->init_expr_type = l_flag;
                    l_expr->u.unary.v = l_value;
                }

                if (!(cur_expr = wasm_loader_const_expr_malloc(
                          module, sizeof(InitializerExpression), error_buf,
                          error_buf_size))) {
                    goto fail;
                }
                cur_expr->init_expr_type = flag;
                cur_expr->u.binary.l_expr = l_expr;
                cur_expr->u.binary.r_expr = r_expr;

                if (!push_const_expr_stack(&const_expr_ctx, flag, value_type,
#if WASM_ENABLE_GC != 0
                                           NULL, 0,
#endif
                                           &cur_value, cur_expr, error_buf,
                                           error_buf_size)) {
                    goto fail;
                }

                break;
            }
#endif /* end of WASM_ENABLE_EXTENDED_CONST_EXPR */
#if WASM_ENABLE_REF_TYPES != 0 || WASM_ENABLE_GC != 0
            /* ref.func */
            case INIT_EXPR_TYPE_FUNCREF_CONST:
            {
                uint32 func_idx;
                read_leb_uint32(p, p_end, func_idx);
                cur_value.ref_index = func_idx;
                if (!check_function_index(module, func_idx, error_buf,
                                          error_buf_size)) {
                    goto fail;
                }
                declare_func_ref(module, func_idx);

#if WASM_ENABLE_GC == 0
                if (!push_const_expr_stack(&const_expr_ctx, flag,
                                           VALUE_TYPE_FUNCREF, &cur_value,
#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
                                           NULL,
#endif
                                           error_buf, error_buf_size))
                    goto fail;
#else
                if (func_idx < module->import_function_count) {
                    type_idx =
                        module->import_functions[func_idx].u.function.type_idx;
                }
                else {
                    type_idx = module
                                   ->functions[func_idx
                                               - module->import_function_count]
                                   ->type_idx;
                }
                wasm_set_refheaptype_typeidx(&cur_ref_type.ref_ht_typeidx,
                                             false, type_idx);
                if (!push_const_expr_stack(&const_expr_ctx, flag,
                                           cur_ref_type.ref_type, &cur_ref_type,
                                           0, &cur_value,
#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
                                           NULL,
#endif
                                           error_buf, error_buf_size))
                    goto fail;
#endif
                break;
            }

            /* ref.null */
            case INIT_EXPR_TYPE_REFNULL_CONST:
            {
#if WASM_ENABLE_GC == 0
                uint8 type1;
                CHECK_BUF(p, p_end, 1);
                type1 = read_uint8(p);
                if (type1 != VALUE_TYPE_FUNCREF
                    && type1 != VALUE_TYPE_EXTERNREF) {
                    set_error_buf(error_buf, error_buf_size,
                                  "invalid reference type");
                    goto fail;
                }
                cur_value.ref_index = NULL_REF;
                if (!push_const_expr_stack(&const_expr_ctx, flag, type1,
                                           &cur_value,
#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
                                           NULL,
#endif
                                           error_buf, error_buf_size))
                    goto fail;
#else
                /*
                 * According to the current GC SPEC rules, the heap_type must be
                 * validated when ref.null is used. It can be an absheaptype,
                 * or the type C.types[type_idx] must be defined in the context.
                 */
                int32 heap_type;
                read_leb_int32(p, p_end, heap_type);
                cur_value.gc_obj = NULL_REF;

                /*
                 * The current check of heap_type can deterministically infer
                 * the result of the previous condition
                 * `(!is_byte_a_type(type1) ||
                 * wasm_is_type_multi_byte_type(type1))`. Therefore, the
                 * original condition is redundant and has been removed.
                 *
                 * This logic is consistent with the implementation of the
                 * `WASM_OP_REF_NULL` case in the `wasm_loader_prepare_bytecode`
                 * function.
                 */

                if (heap_type >= 0) {
                    if (!check_type_index(module, module->type_count, heap_type,
                                          error_buf, error_buf_size)) {
                        goto fail;
                    }
                    wasm_set_refheaptype_typeidx(&cur_ref_type.ref_ht_typeidx,
                                                 true, heap_type);
                    if (!push_const_expr_stack(&const_expr_ctx, flag,
                                               cur_ref_type.ref_type,
                                               &cur_ref_type, 0, &cur_value,
#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
                                               NULL,
#endif
                                               error_buf, error_buf_size))
                        goto fail;
                }
                else {
                    if (!wasm_is_valid_heap_type(heap_type)) {
                        set_error_buf_v(error_buf, error_buf_size,
                                        "unknown type %d", heap_type);
                        goto fail;
                    }
                    cur_ref_type.ref_ht_common.ref_type =
                        (uint8)((int32)0x80 + heap_type);
                    if (!push_const_expr_stack(&const_expr_ctx, flag,
                                               cur_ref_type.ref_type, NULL, 0,
                                               &cur_value,
#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
                                               NULL,
#endif
                                               error_buf, error_buf_size))
                        goto fail;
                }
#endif
                break;
            }
#endif /* end of WASM_ENABLE_REF_TYPES != 0 || WASM_ENABLE_GC != 0 */

            /* get_global */
            case INIT_EXPR_TYPE_GET_GLOBAL:
            {
                uint32 global_idx;
                uint8 global_type;

                read_leb_uint32(p, p_end, cur_value.global_index);
                global_idx = cur_value.global_index;

                /*
                 * Currently, constant expressions occurring as initializers
                 * of globals are further constrained in that contained
                 * global.get instructions are
                 * only allowed to refer to imported globals.
                 *
                 * https://webassembly.github.io/spec/core/valid/instructions.html#constant-expressions
                 */
                if (global_idx >= module->import_global_count
                /* make spec test happy */
#if WASM_ENABLE_GC != 0
                                      + module->global_count
#endif
                ) {
                    set_error_buf_v(error_buf, error_buf_size,
                                    "unknown global %u", global_idx);
                    goto fail;
                }
                if (global_idx < module->import_global_count
                        ? module->import_globals[global_idx]
                              .u.global.type.is_mutable
                        : module
                              ->globals[global_idx
                                        - module->import_global_count]
                              .type.is_mutable) {
                    set_error_buf_v(error_buf, error_buf_size,
                                    "constant expression required");
                    goto fail;
                }

                if (global_idx < module->import_global_count) {
                    global_type = module->import_globals[global_idx]
                                      .u.global.type.val_type;
#if WASM_ENABLE_GC != 0
                    if (wasm_is_type_multi_byte_type(global_type)) {
                        WASMRefType *global_ref_type =
                            module->import_globals[global_idx]
                                .u.global.ref_type;
                        bh_memcpy_s(&cur_ref_type,
                                    wasm_reftype_struct_size(global_ref_type),
                                    global_ref_type,
                                    wasm_reftype_struct_size(global_ref_type));
                    }
#endif
                }
                else {
                    global_type =
                        module
                            ->globals[global_idx - module->import_global_count]
                            .type.val_type;
#if WASM_ENABLE_GC != 0
                    if (wasm_is_type_multi_byte_type(global_type)) {
                        WASMRefType *global_ref_type =
                            module
                                ->globals[global_idx
                                          - module->import_global_count]
                                .ref_type;
                        bh_memcpy_s(&cur_ref_type,
                                    wasm_reftype_struct_size(global_ref_type),
                                    global_ref_type,
                                    wasm_reftype_struct_size(global_ref_type));
                    }
#endif
                }

                if (!push_const_expr_stack(&const_expr_ctx, flag, global_type,
#if WASM_ENABLE_GC != 0
                                           &cur_ref_type, 0,
#endif
                                           &cur_value,
#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
                                           NULL,
#endif
                                           error_buf, error_buf_size))
                    goto fail;

                break;
            }

#if WASM_ENABLE_GC != 0
            /* struct.new and array.new */
            case WASM_OP_GC_PREFIX:
            {
                read_leb_uint32(p, p_end, opcode1);

                switch (opcode1) {
                    case WASM_OP_STRUCT_NEW:
                    {
                        WASMStructType *struct_type;
                        WASMStructNewInitValues *struct_init_values = NULL;
                        uint32 field_count;
                        read_leb_uint32(p, p_end, type_idx);

                        if (!check_type_index(module, module->type_count,
                                              type_idx, error_buf,
                                              error_buf_size)) {
                            goto fail;
                        }

                        struct_type = (WASMStructType *)module->types[type_idx];
                        if (struct_type->base_type.type_flag
                            != WASM_TYPE_STRUCT) {
                            set_error_buf(error_buf, error_buf_size,
                                          "unknown struct type");
                            goto fail;
                        }
                        field_count = struct_type->field_count;

                        /* The operand kinds are stored right after the
                           values, in the same allocation */
                        if (!(struct_init_values =
                                  wasm_loader_const_expr_malloc(
                                      module,
                                      offsetof(WASMStructNewInitValues, fields)
                                          + (uint64)field_count
                                                * sizeof(WASMValue)
                                          + (uint64)field_count + 1,
                                      error_buf, error_buf_size))) {
                            goto fail;
                        }
                        struct_init_values->type_idx = type_idx;
                        struct_init_values->count = field_count;
                        struct_init_values->field_flags =
                            (uint8 *)&struct_init_values->fields[field_count];

                        for (i = field_count; i > 0; i--) {
                            WASMRefType *field_ref_type = NULL;
                            uint32 field_idx = i - 1;
                            uint8 field_type =
                                struct_type->fields[field_idx].field_type;
                            if (wasm_is_type_multi_byte_type(field_type)) {
                                field_ref_type = wasm_reftype_map_find(
                                    struct_type->ref_type_maps,
                                    struct_type->ref_type_map_count, field_idx);
                            }

                            if (is_packed_type(field_type)) {
                                field_type = VALUE_TYPE_I32;
                            }

                            if (!pop_const_expr_operand(
                                    &const_expr_ctx, field_type, field_ref_type,
                                    &struct_init_values->field_flags[field_idx],
                                    &struct_init_values->fields[field_idx],
                                    error_buf, error_buf_size)) {
                                goto fail;
                            }
                        }

                        cur_value.data = struct_init_values;
                        wasm_set_refheaptype_typeidx(
                            &cur_ref_type.ref_ht_typeidx, false, type_idx);
                        if (!push_const_expr_stack(
                                &const_expr_ctx, flag, cur_ref_type.ref_type,
                                &cur_ref_type, (uint8)opcode1, &cur_value,
#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
                                NULL,
#endif
                                error_buf, error_buf_size)) {
                            goto fail;
                        }
                        break;
                    }
                    case WASM_OP_STRUCT_NEW_DEFAULT:
                    {
                        read_leb_uint32(p, p_end, cur_value.type_index);
                        type_idx = cur_value.type_index;

                        if (!check_type_index(module, module->type_count,
                                              type_idx, error_buf,
                                              error_buf_size)) {
                            goto fail;
                        }
                        if (module->types[type_idx]->type_flag
                            != WASM_TYPE_STRUCT) {
                            set_error_buf(error_buf, error_buf_size,
                                          "unknown struct type");
                            goto fail;
                        }
                        if (!check_struct_defaultable(
                                (WASMStructType *)module->types[type_idx],
                                error_buf, error_buf_size)) {
                            goto fail;
                        }

                        /* `data` and `type_index` alias in WASMValue: clear
                           first, then set the index */
                        cur_value.data = NULL;
                        cur_value.type_index = type_idx;
                        wasm_set_refheaptype_typeidx(
                            &cur_ref_type.ref_ht_typeidx, false, type_idx);
                        if (!push_const_expr_stack(
                                &const_expr_ctx, flag, cur_ref_type.ref_type,
                                &cur_ref_type, (uint8)opcode1, &cur_value,
#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
                                NULL,
#endif
                                error_buf, error_buf_size)) {
                            goto fail;
                        }
                        break;
                    }
                    case WASM_OP_ARRAY_NEW:
                    case WASM_OP_ARRAY_NEW_DEFAULT:
                    case WASM_OP_ARRAY_NEW_FIXED:
                    {
                        WASMArrayNewInitValues *array_init_values = NULL;
                        WASMArrayType *array_type = NULL;
                        WASMRefType *elem_ref_type = NULL;
                        uint64 total_size;
                        uint8 elem_type;

                        read_leb_uint32(p, p_end, cur_value.type_index);
                        type_idx = cur_value.type_index;

                        if (!check_type_index(module, module->type_count,
                                              type_idx, error_buf,
                                              error_buf_size)) {
                            goto fail;
                        }

                        array_type = (WASMArrayType *)module->types[type_idx];
                        if (array_type->base_type.type_flag
                            != WASM_TYPE_ARRAY) {
                            set_error_buf(error_buf, error_buf_size,
                                          "unknown array type");
                            goto fail;
                        }

                        if (opcode1 != WASM_OP_ARRAY_NEW_DEFAULT) {
                            elem_type = array_type->elem_type;
                            if (wasm_is_type_multi_byte_type(elem_type)) {
                                elem_ref_type = array_type->elem_ref_type;
                            }

                            if (is_packed_type(elem_type)) {
                                elem_type = VALUE_TYPE_I32;
                            }

                            if (opcode1 == WASM_OP_ARRAY_NEW) {
                                uint32 len = 0;
                                uint8 len_flag = INIT_EXPR_NONE;
                                WASMValue len_value = { 0 };

                                if (!take_const_expr_array_length(
                                        &const_expr_ctx, &len, &len_flag,
                                        &len_value, error_buf,
                                        error_buf_size)) {
                                    goto fail;
                                }

                                /* one element however long the array is:
                                   array.new repeats its single operand, and
                                   the length is not always a number here */
                                if (!(array_init_values =
                                          wasm_loader_const_expr_malloc(
                                              module,
                                              sizeof(WASMArrayNewInitValues)
                                                  + 1,
                                              error_buf, error_buf_size))) {
                                    goto fail;
                                }

                                array_init_values->type_idx = type_idx;
                                array_init_values->length = len;
                                array_init_values->length_flag = len_flag;
                                array_init_values->length_value = len_value;
                                array_init_values->elem_count = 1;
                                array_init_values->elem_flags =
                                    (uint8 *)&array_init_values->elem_data[1];

                                if (!pop_const_expr_operand(
                                        &const_expr_ctx, elem_type,
                                        elem_ref_type,
                                        &array_init_values->elem_flags[0],
                                        &array_init_values->elem_data[0],
                                        error_buf, error_buf_size)) {
                                    goto fail;
                                }

                                cur_value.data = array_init_values;
                            }
                            else {
                                /* WASM_OP_ARRAY_NEW_FIXED */
                                uint32 len;
                                read_leb_uint32(p, p_end, len);

                                /* before the room for them is allocated */
                                if (len > const_expr_ctx.sp) {
                                    set_error_buf(error_buf, error_buf_size,
                                                  "type mismatch: const expr "
                                                  "stack underflow");
                                    goto fail;
                                }

                                total_size =
                                    (uint64)offsetof(WASMArrayNewInitValues,
                                                     elem_data)
                                    + (uint64)sizeof(WASMValue) * len
                                    + (uint64)len + 1;
                                if (!(array_init_values =
                                          wasm_loader_const_expr_malloc(
                                              module, total_size, error_buf,
                                              error_buf_size))) {
                                    goto fail;
                                }

                                array_init_values->type_idx = type_idx;
                                array_init_values->length = len;
                                array_init_values->length_flag = INIT_EXPR_NONE;
                                array_init_values->elem_count = len;
                                array_init_values->elem_flags =
                                    (uint8 *)&array_init_values->elem_data[len];

                                for (i = len; i > 0; i--) {
                                    if (!pop_const_expr_operand(
                                            &const_expr_ctx, elem_type,
                                            elem_ref_type,
                                            &array_init_values
                                                 ->elem_flags[i - 1],
                                            &array_init_values
                                                 ->elem_data[i - 1],
                                            error_buf, error_buf_size)) {
                                        goto fail;
                                    }
                                }

                                cur_value.data = array_init_values;
                            }
                        }
                        else {
                            /* WASM_OP_ARRAY_NEW_DEFAULT */
                            uint32 len = 0;
                            uint8 len_flag = INIT_EXPR_NONE;
                            WASMValue len_value = { 0 };

                            if (!check_array_defaultable(array_type, error_buf,
                                                         error_buf_size)) {
                                goto fail;
                            }

                            if (!take_const_expr_array_length(
                                    &const_expr_ctx, &len, &len_flag,
                                    &len_value, error_buf, error_buf_size)) {
                                goto fail;
                            }

                            /* no elements: the length is all there is to keep,
                               and it is kept the way the other two keep theirs
                               so that one evaluator serves all three */
                            if (!(array_init_values =
                                      wasm_loader_const_expr_malloc(
                                          module,
                                          offsetof(WASMArrayNewInitValues,
                                                   elem_data),
                                          error_buf, error_buf_size))) {
                                goto fail;
                            }

                            array_init_values->type_idx = type_idx;
                            array_init_values->length = len;
                            array_init_values->length_flag = len_flag;
                            array_init_values->length_value = len_value;
                            array_init_values->elem_count = 0;
                            array_init_values->elem_flags = NULL;

                            cur_value.data = array_init_values;
                        }

                        wasm_set_refheaptype_typeidx(
                            &cur_ref_type.ref_ht_typeidx, false, type_idx);
                        if (!push_const_expr_stack(
                                &const_expr_ctx, flag, cur_ref_type.ref_type,
                                &cur_ref_type, (uint8)opcode1, &cur_value,
#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
                                NULL,
#endif
                                error_buf, error_buf_size)) {
                            goto fail;
                        }
                        break;
                    }
                    case WASM_OP_ANY_CONVERT_EXTERN:
                    case WASM_OP_EXTERN_CONVERT_ANY:
                    {
                        bool to_extern =
                            (opcode1 == WASM_OP_EXTERN_CONVERT_ANY);
                        /* the two are exact inverses, so each takes what the
                           other produces */
                        uint8 operand_type =
                            to_extern ? REF_TYPE_ANYREF : REF_TYPE_EXTERNREF;
                        int32 result_heap_type =
                            to_extern ? HEAP_TYPE_EXTERN : HEAP_TYPE_ANY;
                        uint8 result_type;
                        InitializerExpression *operand;
                        uint8 operand_kind = 0;
                        WASMValue operand_value = { 0 };
                        /* nullability passes through the conversion, so a
                           non-null operand keeps a module that declares
                           `(ref extern)` rather than `externref` loadable */
                        bool nullable = true;

                        if (const_expr_ctx.sp > 0
                            && const_expr_ctx.stack[const_expr_ctx.sp - 1].type
                                   == REF_TYPE_HT_NON_NULLABLE) {
                            nullable = false;
                        }

                        /* POP(anyref) for extern.externalize,
                           POP(externref) for extern.internalize */
                        if (!pop_const_expr_operand(
                                &const_expr_ctx, operand_type, NULL,
                                &operand_kind, &operand_value, error_buf,
                                error_buf_size)) {
                            goto fail;
                        }

                        /* The operand is a constant expression in its own
                           right -- it may be a struct.new, or the opposite
                           conversion -- so it has to be kept whole, not
                           flattened to the bare WASMValue it left behind. */
                        if (!(operand = wasm_loader_const_expr_malloc(
                                  module, sizeof(InitializerExpression),
                                  error_buf, error_buf_size))) {
                            goto fail;
                        }
                        operand->init_expr_type = operand_kind;
                        operand->u.unary.v = operand_value;
                        cur_value.data = operand;

                        /* a nullable abstract heap type has to go on as the
                           one-byte shorthand: the subtype check asserts that
                           `(ref null extern)` was folded to `externref` at
                           load time, and only the non-null form stays spelled
                           out */
                        result_type =
                            to_extern ? REF_TYPE_EXTERNREF : REF_TYPE_ANYREF;
                        if (!nullable) {
                            wasm_set_refheaptype_common(
                                &cur_ref_type.ref_ht_common, false,
                                result_heap_type);
                            result_type = cur_ref_type.ref_type;
                        }

                        if (!push_const_expr_stack(&const_expr_ctx, flag,
                                                   result_type, &cur_ref_type,
                                                   (uint8)opcode1, &cur_value,
#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
                                                   NULL,
#endif
                                                   error_buf, error_buf_size)) {
                            goto fail;
                        }
                        break;
                    }
                    case WASM_OP_REF_I31:
                    {
                        uint8 operand_type = 0, push_flag;
                        uint8 push_gc_opcode = (uint8)opcode1;
                        WASMValue operand_value = { 0 };
                        InitializerExpression *operand = NULL;

                        /* POP(i32) */
                        if (!pop_const_expr_operand(
                                &const_expr_ctx, VALUE_TYPE_I32, NULL,
                                &operand_type, &operand_value, error_buf,
                                error_buf_size)) {
                            goto fail;
                        }

                        push_flag = flag;
                        if (operand_type == INIT_EXPR_TYPE_I32_CONST) {
                            cur_value = operand_value;
                        }
                        else {
                            /* A `global.get`, or arithmetic: the number is not
                               known until instantiation, so the operand is
                               kept as an expression of its own, the way a
                               conversion keeps its operand.  The kind it is
                               pushed under says which of the two the value
                               holds, since the value alone cannot. */
                            if (!(operand = wasm_loader_const_expr_malloc(
                                      module, sizeof(InitializerExpression),
                                      error_buf, error_buf_size))) {
                                goto fail;
                            }
                            operand->init_expr_type = operand_type;
                            operand->u.unary.v = operand_value;

                            memset(&cur_value, 0, sizeof(cur_value));
                            cur_value.data = operand;
                            push_flag = INIT_EXPR_TYPE_I31_NEW_EXPR;
                            push_gc_opcode = 0;
                        }

                        wasm_set_refheaptype_common(&cur_ref_type.ref_ht_common,
                                                    false, HEAP_TYPE_I31);
                        if (!push_const_expr_stack(&const_expr_ctx, push_flag,
                                                   cur_ref_type.ref_type,
                                                   &cur_ref_type,
                                                   push_gc_opcode, &cur_value,
#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
                                                   NULL,
#endif
                                                   error_buf, error_buf_size)) {
                            goto fail;
                        }
                        break;
                    }
                    default:
                        set_error_buf(
                            error_buf, error_buf_size,
                            "type mismatch or constant expression required");
                        goto fail;
                }

                break;
            }
#endif /* end of WASM_ENABLE_GC != 0 */
            default:
            {
                set_error_buf(error_buf, error_buf_size,
                              "illegal opcode "
                              "or constant expression required "
                              "or type mismatch");
                goto fail;
            }
        }

        CHECK_BUF(p, p_end, 1);
        flag = read_uint8(p);
    }

    /* There should be only one value left on the init value stack */
    if (const_expr_ctx.sp > 1) {
        set_error_buf(error_buf, error_buf_size,
                      "type mismatch: illegal constant opcode sequence");
        goto fail;
    }

    if (!pop_const_expr_stack(&const_expr_ctx, &flag, type,
#if WASM_ENABLE_GC != 0
                              ref_type, &opcode,
#endif
                              &cur_value,
#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
                              &cur_expr,
#endif
                              error_buf, error_buf_size)) {
        goto fail;
    }

#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
    if (cur_expr != NULL) {
        bh_memcpy_s(init_expr, sizeof(InitializerExpression), cur_expr,
                    sizeof(InitializerExpression));
    }
    else {
        init_expr->init_expr_type = flag;
        init_expr->u.unary.v = cur_value;
    }

#else
    init_expr->init_expr_type = flag;
    init_expr->u.unary.v = cur_value;
#endif /* end of WASM_ENABLE_EXTENDED_CONST_EXPR != 0 */

#if WASM_ENABLE_GC != 0
    init_expr->init_expr_type =
        init_expr_type_of_operand(init_expr->init_expr_type, opcode);
#endif /* end of WASM_ENABLE_GC != 0 */

    *p_buf = p;
    destroy_const_expr_stack(&const_expr_ctx);
    return true;

fail:
    destroy_const_expr_stack(&const_expr_ctx);
    return false;
}

static bool
check_mutability(uint8 mutable, char *error_buf, uint32 error_buf_size)
{
    if (mutable >= 2) {
        set_error_buf(error_buf, error_buf_size, "invalid mutability");
        return false;
    }
    return true;
}

#if WASM_ENABLE_GC != 0
static void
destroy_func_type(WASMFuncType *type)
{
    /* Destroy the reference type hash set */
    if (type->ref_type_maps)
        wasm_runtime_free(type->ref_type_maps);

    /* Free the type */
    wasm_runtime_free(type);
}

static void
destroy_struct_type(WASMStructType *type)
{
    if (type->ref_type_maps)
        wasm_runtime_free(type->ref_type_maps);

    wasm_runtime_free(type);
}

static void
destroy_array_type(WASMArrayType *type)
{
    wasm_runtime_free(type);
}

static void
destroy_wasm_type(WASMType *type)
{
    if (type->ref_count > 1) {
        /* The type is referenced by other types
           of current wasm module */
        type->ref_count--;
        return;
    }

    if (type->type_flag == WASM_TYPE_FUNC)
        destroy_func_type((WASMFuncType *)type);
    else if (type->type_flag == WASM_TYPE_STRUCT)
        destroy_struct_type((WASMStructType *)type);
    else if (type->type_flag == WASM_TYPE_ARRAY)
        destroy_array_type((WASMArrayType *)type);
    else {
        bh_assert(0);
    }
}

/* Resolve (ref null ht) or (ref ht) */
static bool
resolve_reftype_htref(const uint8 **p_buf, const uint8 *buf_end,
                      WASMModule *module, uint32 type_count, bool nullable,
                      WASMRefType *ref_type, char *error_buf,
                      uint32 error_buf_size)
{
    const uint8 *p = *p_buf, *p_end = buf_end;

    ref_type->ref_type =
        nullable ? REF_TYPE_HT_NULLABLE : REF_TYPE_HT_NON_NULLABLE;
    ref_type->ref_ht_common.nullable = nullable;
    read_leb_int32(p, p_end, ref_type->ref_ht_common.heap_type);

    if (wasm_is_refheaptype_typeidx(&ref_type->ref_ht_common)) {
        /* heap type is (type i), i : typeidx, >= 0 */
        if (!check_type_index(module, type_count,
                              ref_type->ref_ht_typeidx.type_idx, error_buf,
                              error_buf_size)) {
            return false;
        }
    }
    else if (!wasm_is_refheaptype_common(&ref_type->ref_ht_common)) {
        /* heap type is func, extern, any, eq, i31 or data */
        set_error_buf(error_buf, error_buf_size, "unknown heap type");
        return false;
    }

    *p_buf = p;
    return true;
fail:
    return false;
}

static bool
resolve_value_type(const uint8 **p_buf, const uint8 *buf_end,
                   WASMModule *module, uint32 type_count,
                   bool *p_need_ref_type_map, WASMRefType *ref_type,
                   bool allow_packed_type, char *error_buf,
                   uint32 error_buf_size)
{
    const uint8 *p = *p_buf, *p_end = buf_end;
    uint8 type;

    memset(ref_type, 0, sizeof(WASMRefType));

    CHECK_BUF(p, p_end, 1);
    type = read_uint8(p);

    if (wasm_is_reftype_htref_nullable(type)) {
        /* (ref null ht) */
        if (!resolve_reftype_htref(&p, p_end, module, type_count, true,
                                   ref_type, error_buf, error_buf_size))
            return false;
        if (!wasm_is_refheaptype_common(&ref_type->ref_ht_common))
            *p_need_ref_type_map = true;
        else {
            /* For (ref null func/extern/any/eq/i31/data), they are same as
               funcref/externref/anyref/eqref/i31ref/dataref, we convert the
               multi-byte type to one-byte type to reduce the footprint and
               the complexity of type equal/subtype checking */
            ref_type->ref_type =
                (uint8)((int32)0x80 + ref_type->ref_ht_common.heap_type);
            *p_need_ref_type_map = false;
        }
    }
    else if (wasm_is_reftype_htref_non_nullable(type)) {
        /* (ref ht) */
        if (!resolve_reftype_htref(&p, p_end, module, type_count, false,
                                   ref_type, error_buf, error_buf_size))
            return false;
        *p_need_ref_type_map = true;
#if WASM_ENABLE_STRINGREF != 0
        /* covert (ref string) to stringref */
        if (wasm_is_refheaptype_stringrefs(&ref_type->ref_ht_common)) {
            ref_type->ref_type =
                (uint8)((int32)0x80 + ref_type->ref_ht_common.heap_type);
            *p_need_ref_type_map = false;
        }
#endif
    }
    else {
        /* type which can be represented by one byte */
        if (!is_valid_value_type_for_interpreter(type)
            && !(allow_packed_type && is_packed_type(type))) {
            set_error_buf(error_buf, error_buf_size, "type mismatch");
            return false;
        }
        ref_type->ref_type = type;
        *p_need_ref_type_map = false;
    }

    *p_buf = p;
    return true;
fail:
    return false;
}

/* The common heap types are from -REF_TYPE_SLOT_COMMON on */
#define REF_TYPE_SLOT_COMMON 32

/* The slot of module->ref_type_slots for a (ref null ht) or (ref ht), or
   NULL for a heap type out of its range */
static inline WASMRefType **
ref_type_slot(const WASMModule *module, const WASMRefType *ref_type)
{
    int32 heap_type = ref_type->ref_ht_common.heap_type;

    if (heap_type < -REF_TYPE_SLOT_COMMON
        || heap_type >= (int32)module->ref_type_slot_types)
        return NULL;
    /* the two are told apart by ref_type, not by nullable */
    return module->ref_type_slots
           + (uint32)(heap_type + REF_TYPE_SLOT_COMMON) * 2
           + (ref_type->ref_type == (uint8)REF_TYPE_HT_NULLABLE);
}

/* The module's own copy of ref_type, made the first time */
static WASMRefType *
reftype_set_insert(WASMModule *module, const WASMRefType *ref_type,
                   char *error_buf, uint32 error_buf_size)
{
    WASMRefType **slot = ref_type_slot(module, ref_type);

    if (!slot) {
        set_error_buf(error_buf, error_buf_size, "unknown type");
        return NULL;
    }
    if (!*slot && !(*slot = wasm_reftype_dup(ref_type)))
        set_error_buf(error_buf, error_buf_size, "allocate memory failed");
    return *slot;
}

static bool
resolve_func_type(const uint8 **p_buf, const uint8 *buf_end, WASMModule *module,
                  uint32 type_count, uint32 type_idx, char *error_buf,
                  uint32 error_buf_size)
{
    const uint8 *p = *p_buf, *p_end = buf_end, *p_org;
    uint32 param_count, result_count, i, j = 0;
    uint32 param_cell_num, ret_cell_num;
    uint32 ref_type_map_count = 0, result_ref_type_map_count = 0;
    uint64 total_size;
    bool need_ref_type_map;
    WASMRefType ref_type;
    WASMFuncType *type = NULL;

    /* Parse first time to resolve param count, result count and
       ref type map count */
    read_leb_uint32(p, p_end, param_count);
    p_org = p;
    for (i = 0; i < param_count; i++) {
        if (!resolve_value_type(&p, p_end, module, type_count,
                                &need_ref_type_map, &ref_type, false, error_buf,
                                error_buf_size)) {
            return false;
        }
        if (need_ref_type_map)
            ref_type_map_count++;
    }

    read_leb_uint32(p, p_end, result_count);
    for (i = 0; i < result_count; i++) {
        if (!resolve_value_type(&p, p_end, module, type_count,
                                &need_ref_type_map, &ref_type, false, error_buf,
                                error_buf_size)) {
            return false;
        }
        if (need_ref_type_map) {
            ref_type_map_count++;
            result_ref_type_map_count++;
        }
    }

    LOG_VERBOSE("type %u: func, param count: %d, result count: %d, "
                "ref type map count: %d",
                type_idx, param_count, result_count, ref_type_map_count);

    /* Parse second time to resolve param types, result types and
       ref type map info */
    p = p_org;

    total_size = offsetof(WASMFuncType, types)
                 + sizeof(uint8) * (uint64)(param_count + result_count);
    if (!(type = loader_malloc(total_size, error_buf, error_buf_size))) {
        return false;
    }
    if (ref_type_map_count > 0) {
        if (ref_type_map_count > UINT16_MAX) {
            set_error_buf(error_buf, error_buf_size,
                          "ref type count too large");
            goto fail;
        }
        total_size = sizeof(WASMRefTypeMap) * (uint64)ref_type_map_count;
        if (!(type->ref_type_maps =
                  loader_malloc(total_size, error_buf, error_buf_size))) {
            goto fail;
        }
    }

    type->base_type.type_flag = WASM_TYPE_FUNC;
    type->param_count = param_count;
    type->result_count = result_count;
    type->ref_type_map_count = ref_type_map_count;
    if (ref_type_map_count > 0) {
        type->result_ref_type_maps = type->ref_type_maps + ref_type_map_count
                                     - result_ref_type_map_count;
    }

    for (i = 0; i < param_count; i++) {
        if (!resolve_value_type(&p, p_end, module, type_count,
                                &need_ref_type_map, &ref_type, false, error_buf,
                                error_buf_size)) {
            goto fail;
        }
        type->types[i] = ref_type.ref_type;
        if (need_ref_type_map) {
            type->ref_type_maps[j].index = i;
            if (!(type->ref_type_maps[j++].ref_type = reftype_set_insert(
                      module, &ref_type, error_buf, error_buf_size))) {
                goto fail;
            }
        }
    }

    read_leb_uint32(p, p_end, result_count);
    for (i = 0; i < result_count; i++) {
        if (!resolve_value_type(&p, p_end, module, type_count,
                                &need_ref_type_map, &ref_type, false, error_buf,
                                error_buf_size)) {
            goto fail;
        }
        type->types[param_count + i] = ref_type.ref_type;
        if (need_ref_type_map) {
            type->ref_type_maps[j].index = param_count + i;
            if (!(type->ref_type_maps[j++].ref_type = reftype_set_insert(
                      module, &ref_type, error_buf, error_buf_size))) {
                goto fail;
            }
        }
    }

    bh_assert(j == type->ref_type_map_count);
#if TRACE_WASM_LOADER != 0
    os_printf("type %d = ", type_idx);
    wasm_dump_func_type(type);
#endif

    param_cell_num = wasm_get_cell_num(type->types, param_count);
    ret_cell_num = wasm_get_cell_num(type->types + param_count, result_count);
    if (param_cell_num > UINT16_MAX || ret_cell_num > UINT16_MAX) {
        set_error_buf(error_buf, error_buf_size,
                      "param count or result count too large");
        goto fail;
    }
    type->param_cell_num = (uint16)param_cell_num;
    type->ret_cell_num = (uint16)ret_cell_num;

    *p_buf = p;

    module->types[type_idx] = (WASMType *)type;
    return true;

fail:
    if (type)
        destroy_func_type(type);
    return false;
}

static bool
resolve_struct_type(const uint8 **p_buf, const uint8 *buf_end,
                    WASMModule *module, uint32 type_count, uint32 type_idx,
                    char *error_buf, uint32 error_buf_size)
{
    const uint8 *p = *p_buf, *p_end = buf_end, *p_org;
    uint32 field_count, ref_type_map_count = 0, ref_field_count = 0;
    uint32 i, j = 0, offset;
    uint32 *reference_table;
    uint64 total_size;
    uint8 mutable;
    bool need_ref_type_map;
    WASMRefType ref_type;
    WASMStructType *type = NULL;

    /* Parse first time to resolve field count and ref type map count */
    read_leb_uint32(p, p_end, field_count);
    /* WASMStructType counts its fields, and those with a reference type, in 16
       bits */
    if (field_count > UINT16_MAX) {
        set_error_buf(error_buf, error_buf_size,
                      "struct field count too large");
        return false;
    }
    p_org = p;
    for (i = 0; i < field_count; i++) {
        if (!resolve_value_type(&p, p_end, module, type_count,
                                &need_ref_type_map, &ref_type, true, error_buf,
                                error_buf_size)) {
            return false;
        }
        if (need_ref_type_map)
            ref_type_map_count++;

        if (wasm_is_type_reftype(ref_type.ref_type))
            ref_field_count++;

        CHECK_BUF(p, p_end, 1);
        mutable = read_uint8(p);
        if (!check_mutability(mutable, error_buf, error_buf_size)) {
            return false;
        }
    }

    LOG_VERBOSE("type %u: struct, field count: %d, ref type map count: %d",
                type_idx, field_count, ref_type_map_count);

    /* Parse second time to resolve field types and ref type map info */
    p = p_org;

    total_size = offsetof(WASMStructType, fields)
                 + sizeof(WASMStructFieldType) * (uint64)field_count
                 + sizeof(uint32) * (uint64)(ref_field_count + 1);
    if (!(type = loader_malloc(total_size, error_buf, error_buf_size))) {
        return false;
    }
    if (ref_type_map_count > 0) {
        total_size = sizeof(WASMRefTypeMap) * (uint64)ref_type_map_count;
        if (!(type->ref_type_maps =
                  loader_malloc(total_size, error_buf, error_buf_size))) {
            goto fail;
        }
    }

    type->reference_table = reference_table =
        (uint32 *)((uint8 *)type + offsetof(WASMStructType, fields)
                   + sizeof(WASMStructFieldType) * field_count);
    *reference_table++ = ref_field_count;

    type->base_type.type_flag = WASM_TYPE_STRUCT;
    type->field_count = field_count;
    type->ref_type_map_count = ref_type_map_count;

    offset = (uint32)offsetof(WASMStructObject, field_data);
    for (i = 0; i < field_count; i++) {
        if (!resolve_value_type(&p, p_end, module, type_count,
                                &need_ref_type_map, &ref_type, true, error_buf,
                                error_buf_size)) {
            goto fail;
        }
        if (!is_valid_field_type(ref_type.ref_type)) {
            set_error_buf(error_buf, error_buf_size, "invalid field type");
            goto fail;
        }
        type->fields[i].field_type = ref_type.ref_type;
        if (need_ref_type_map) {
            type->ref_type_maps[j].index = i;
            if (!(type->ref_type_maps[j++].ref_type = reftype_set_insert(
                      module, &ref_type, error_buf, error_buf_size))) {
                goto fail;
            }
        }

        CHECK_BUF(p, p_end, 1);
        type->fields[i].field_flags = read_uint8(p);
        type->fields[i].field_size =
            (uint8)wasm_reftype_size(ref_type.ref_type);
#if !(defined(BUILD_TARGET_X86_64) || defined(BUILD_TARGET_AMD_64) \
      || defined(BUILD_TARGET_X86_32))
        if (type->fields[i].field_size == 2)
            offset = align_uint(offset, 2);
        else if (type->fields[i].field_size >= 4) /* field size is 4 or 8 */
            offset = align_uint(offset, 4);
#endif
        type->fields[i].field_offset = offset;
        if (wasm_is_type_reftype(ref_type.ref_type))
            *reference_table++ = offset;
        offset += type->fields[i].field_size;

        LOG_VERBOSE("                field: %d, flags: %d, type: %d", i,
                    type->fields[i].field_flags, type->fields[i].field_type);
    }
    type->total_size = offset;

    bh_assert(j == type->ref_type_map_count);
#if TRACE_WASM_LOADER != 0
    os_printf("type %d = ", type_idx);
    wasm_dump_struct_type(type);
#endif

    *p_buf = p;

    module->types[type_idx] = (WASMType *)type;
    return true;

fail:
    if (type)
        destroy_struct_type(type);
    return false;
}

static bool
resolve_array_type(const uint8 **p_buf, const uint8 *buf_end,
                   WASMModule *module, uint32 type_count, uint32 type_idx,
                   char *error_buf, uint32 error_buf_size)
{
    const uint8 *p = *p_buf, *p_end = buf_end;
    uint8 mutable;
    bool need_ref_type_map;
    WASMRefType ref_type;
    WASMArrayType *type = NULL;

    if (!resolve_value_type(&p, p_end, module, type_count, &need_ref_type_map,
                            &ref_type, true, error_buf, error_buf_size)) {
        return false;
    }

    CHECK_BUF(p, p_end, 1);
    mutable = read_uint8(p);
    if (!check_mutability(mutable, error_buf, error_buf_size)) {
        return false;
    }

    LOG_VERBOSE("type %u: array", type_idx);

    if (!(type = loader_malloc(sizeof(WASMArrayType), error_buf,
                               error_buf_size))) {
        return false;
    }

    type->base_type.type_flag = WASM_TYPE_ARRAY;
    type->elem_flags = mutable;
    type->elem_type = ref_type.ref_type;
    if (need_ref_type_map) {
        if (!(type->elem_ref_type = reftype_set_insert(
                  module, &ref_type, error_buf, error_buf_size))) {
            goto fail;
        }
    }

#if TRACE_WASM_LOADER != 0
    os_printf("type %d = ", type_idx);
    wasm_dump_array_type(type);
#endif

    *p_buf = p;

    module->types[type_idx] = (WASMType *)type;
    return true;

fail:
    if (type)
        destroy_array_type(type);
    return false;
}

static bool
init_ref_type(WASMModule *module, WASMRefType *ref_type, bool nullable,
              int32 heap_type, char *error_buf, uint32 error_buf_size)
{
    if (heap_type >= 0) {
        if (!check_type_index(module, module->type_count, heap_type, error_buf,
                              error_buf_size)) {
            return false;
        }
        wasm_set_refheaptype_typeidx(&ref_type->ref_ht_typeidx, nullable,
                                     heap_type);
    }
    else {
        if (!wasm_is_valid_heap_type(heap_type)) {
            set_error_buf(error_buf, error_buf_size, "unknown type");
            return false;
        }
        wasm_set_refheaptype_common(&ref_type->ref_ht_common, nullable,
                                    heap_type);
        if (nullable) {
            /* For (ref null func/extern/any/eq/i31/data),
               they are same as
                funcref/externref/anyref/eqref/i31ref/dataref,
               we convert the multi-byte type to one-byte
               type to reduce the footprint and the
               complexity of type equal/subtype checking */
            ref_type->ref_type =
                (uint8)((int32)0x80 + ref_type->ref_ht_common.heap_type);
        }
    }
    return true;
}

/* The heap type at the top of the hierarchy that heap_type is in */
static int32
get_top_heap_type(const WASMModule *module, int32 heap_type)
{
    if (heap_type >= 0)
        return module->types[heap_type]->type_flag == WASM_TYPE_FUNC
                   ? HEAP_TYPE_FUNC
                   : HEAP_TYPE_ANY;

    switch (heap_type) {
        case HEAP_TYPE_FUNC:
        case HEAP_TYPE_NOFUNC:
            return HEAP_TYPE_FUNC;
        case HEAP_TYPE_EXTERN:
        case HEAP_TYPE_NOEXTERN:
            return HEAP_TYPE_EXTERN;
        case HEAP_TYPE_EXN:
        case HEAP_TYPE_NOEXN:
            return HEAP_TYPE_EXN;
        case HEAP_TYPE_STRINGVIEWWTF8:
        case HEAP_TYPE_STRINGVIEWWTF16:
        case HEAP_TYPE_STRINGVIEWITER:
            return heap_type;
        default:
            return HEAP_TYPE_ANY;
    }
}

static void
calculate_reftype_diff(WASMRefType *ref_type_diff, WASMRefType *ref_type1,
                       WASMRefType *ref_type2)
{
    /**
     * The difference rt1 ∖ rt2 between two reference types is defined as
     * follows:
     *  (ref null?1 ht1) ∖ (ref null ht2) = (ref ht1) (ref null?1 ht1) ∖
     *  (ref ht2) = (ref null?1 ht1)
     */
    if (wasm_is_type_multi_byte_type(ref_type1->ref_type)) {
        bh_memcpy_s(ref_type_diff, wasm_reftype_struct_size(ref_type1),
                    ref_type1, wasm_reftype_struct_size(ref_type1));
    }
    else {
        ref_type_diff->ref_type = ref_type1->ref_type;
    }

    if (ref_type2->ref_ht_common.nullable) {
        if (wasm_is_type_reftype(ref_type_diff->ref_type)
            && !(wasm_is_type_multi_byte_type(ref_type_diff->ref_type))) {
            wasm_set_refheaptype_typeidx(&ref_type_diff->ref_ht_typeidx, false,
                                         (int32)ref_type_diff->ref_type - 0x80);
        }
        else {
            ref_type_diff->ref_type = REF_TYPE_HT_NON_NULLABLE;
            ref_type_diff->ref_ht_typeidx.nullable = false;
        }
    }
}
#else  /* else of WASM_ENABLE_GC != 0 */
static void
destroy_wasm_type(WASMType *type)
{
    if (type->ref_count > 1) {
        /* The type is referenced by other types
           of current wasm module */
        type->ref_count--;
        return;
    }

    wasm_runtime_free(type);
}
#endif /* end of WASM_ENABLE_GC != 0 */

#if WASM_ENABLE_GC != 0
/* The rec groups already canonicalized while loading the type section,
   bucketed by a structural hash, so that a new group is not compared with
   every earlier one */
typedef struct TypeGroupTable {
    uint32 bucket_mask;
    /* first slot of each bucket, or UINT32_MAX */
    uint32 *buckets;
    /* per slot: next slot of the same bucket, hash, and first type index */
    uint32 *next;
    uint32 *hash;
    uint32 *start;
    uint32 count;
    uint32 capacity;
} TypeGroupTable;

static bool
type_group_table_init(TypeGroupTable *table, uint32 group_count,
                      char *error_buf, uint32 error_buf_size)
{
    uint32 bucket_count = 16, i;

    while (bucket_count < group_count * 2 && bucket_count < (1u << 30))
        bucket_count <<= 1;

    if (!(table->buckets = loader_malloc(
              sizeof(uint32) * ((uint64)bucket_count + 3 * (uint64)group_count),
              error_buf, error_buf_size)))
        return false;

    for (i = 0; i < bucket_count; i++)
        table->buckets[i] = UINT32_MAX;
    table->next = table->buckets + bucket_count;
    table->hash = table->next + group_count;
    table->start = table->hash + group_count;
    table->bucket_mask = bucket_count - 1;
    table->count = 0;
    table->capacity = group_count;
    return true;
}

/* The constants of FNV-1a, here over words of 32 bits */
#define TYPE_HASH_INIT 0x811c9dc5u
#define TYPE_HASH_PRIME 0x01000193u

static inline uint32
type_hash_mix(uint32 h, uint64 v)
{
    h = (h ^ (uint32)v) * TYPE_HASH_PRIME;
    h = (h ^ (uint32)(v >> 32)) * TYPE_HASH_PRIME;
    return h;
}

/* Hashes a reference to type `type_idx` the way wasm_type_equal compares it:
   by position inside the current rec group, else by the canonical type the
   index already resolves to. */
static uint32
type_hash_type_idx(uint32 h, uint32 type_idx, const WASMType *type,
                   WASMType *const *types)
{
    uint32 rec_begin = type->rec_begin_type_idx;

    if (type_idx >= rec_begin && type_idx < rec_begin + type->rec_count)
        return type_hash_mix(type_hash_mix(h, 1), type_idx - rec_begin);
    return type_hash_mix(type_hash_mix(h, 2), (uintptr_t)types[type_idx]);
}

static uint32
type_hash_ref_type(uint32 h, const WASMRefType *ref_type, const WASMType *type,
                   WASMType *const *types)
{
    if (wasm_is_refheaptype_typeidx(&ref_type->ref_ht_common))
        return type_hash_type_idx(h, ref_type->ref_ht_typeidx.type_idx, type,
                                  types);
    return type_hash_mix(h, (uint32)ref_type->ref_ht_common.heap_type);
}

static uint32
type_hash(const WASMType *type, WASMType *const *types)
{
    uint32 h = TYPE_HASH_INIT, i;

    h = type_hash_mix(h, type->type_flag);
    h = type_hash_mix(h, type->is_sub_final);
    h = type_hash_mix(h, type->rec_count);
    h = type_hash_mix(h, type->rec_idx);
    if (type->parent_type_idx == (uint32)-1)
        h = type_hash_mix(h, 0);
    else
        h = type_hash_type_idx(h, type->parent_type_idx, type, types);

    if (wasm_type_is_func_type(type)) {
        const WASMFuncType *func_type = (const WASMFuncType *)type;

        h = type_hash_mix(h, func_type->param_count);
        h = type_hash_mix(h, func_type->result_count);
        for (i = 0;
             i < (uint32)(func_type->param_count + func_type->result_count);
             i++)
            h = type_hash_mix(h, func_type->types[i]);
        for (i = 0; i < func_type->ref_type_map_count; i++)
            h = type_hash_ref_type(h, func_type->ref_type_maps[i].ref_type,
                                   type, types);
    }
    else if (wasm_type_is_struct_type(type)) {
        const WASMStructType *struct_type = (const WASMStructType *)type;

        h = type_hash_mix(h, struct_type->field_count);
        for (i = 0; i < struct_type->field_count; i++) {
            h = type_hash_mix(h, struct_type->fields[i].field_type);
            h = type_hash_mix(h, struct_type->fields[i].field_flags);
        }
        for (i = 0; i < struct_type->ref_type_map_count; i++)
            h = type_hash_ref_type(h, struct_type->ref_type_maps[i].ref_type,
                                   type, types);
    }
    else if (wasm_type_is_array_type(type)) {
        const WASMArrayType *array_type = (const WASMArrayType *)type;

        h = type_hash_mix(h, array_type->elem_flags);
        h = type_hash_mix(h, array_type->elem_type);
        if (wasm_is_type_multi_byte_type(array_type->elem_type))
            h = type_hash_ref_type(h, array_type->elem_ref_type, type, types);
    }
    return h;
}

/* Look for a rec group equal to the one of rec_count types at begin, whose
   types are then the ones of that group, or add this one to the table */
static bool
canonicalize_type_group(WASMModule *module, TypeGroupTable *table, uint32 begin,
                        uint32 rec_count, char *error_buf,
                        uint32 error_buf_size)
{
    uint32 group_hash = TYPE_HASH_INIT, slot, k;
    uint32 *p_bucket;

    for (k = 0; k < rec_count; k++)
        group_hash = type_hash_mix(
            group_hash, type_hash(module->types[begin + k], module->types));
    p_bucket = &table->buckets[group_hash & table->bucket_mask];

    for (slot = *p_bucket; slot != UINT32_MAX; slot = table->next[slot]) {
        uint32 src_begin = table->start[slot];

        if (table->hash[slot] != group_hash
            || module->types[src_begin]->rec_count != rec_count)
            continue;

        for (k = 0; k < rec_count; k++) {
            if (!wasm_type_equal(module->types[src_begin + k],
                                 module->types[begin + k], module->types,
                                 module->type_count))
                break;
        }
        if (k == rec_count)
            break;
    }

    if (slot != UINT32_MAX) {
        /* type equivalence */
        uint32 src_begin = table->start[slot];

        for (k = 0; k < rec_count; k++) {
            if (module->types[src_begin + k]->ref_count == UINT16_MAX) {
                set_error_buf(error_buf, error_buf_size,
                              "wasm type's ref count too large");
                return false;
            }
            destroy_wasm_type(module->types[begin + k]);
            module->types[begin + k] = module->types[src_begin + k];
            module->types[src_begin + k]->ref_count++;
        }
    }
    else {
        /* a new canonical group */
#if WASM_ENABLE_MULTI_MODULE != 0
        if (!wasm_canon_types_add_group(module->types, begin, error_buf,
                                        error_buf_size))
            return false;
#endif
        bh_assert(table->count < table->capacity);
        slot = table->count++;
        table->hash[slot] = group_hash;
        table->start[slot] = begin;
        table->next[slot] = *p_bucket;
        *p_bucket = slot;
    }
    return true;
}

/* The size of ref_type_slots for the heap types of type_count types */
#define REF_TYPE_SLOTS_SIZE(type_count) \
    (sizeof(WASMRefType *) * 2 * ((uint64)(type_count) + REF_TYPE_SLOT_COMMON))

/* Make room in module->ref_type_slots for the heap types of type_count
   types, keeping what it has */
static bool
grow_ref_type_slots(WASMModule *module, uint32 type_count, char *error_buf,
                    uint32 error_buf_size)
{
    uint64 old_size = module->ref_type_slots
                          ? REF_TYPE_SLOTS_SIZE(module->ref_type_slot_types)
                          : 0;
    uint64 new_size = REF_TYPE_SLOTS_SIZE(type_count);
    WASMRefType **slots;

    if (new_size <= old_size)
        return true;
    if (new_size > UINT32_MAX) {
        set_error_buf(error_buf, error_buf_size, "allocate memory failed");
        return false;
    }
    if (!(slots = memory_realloc(module->ref_type_slots, (uint32)old_size,
                                 (uint32)new_size, error_buf, error_buf_size)))
        return false;
    module->ref_type_slots = slots;
    module->ref_type_slot_types = type_count;
    return true;
}
#endif /* end of WASM_ENABLE_GC != 0 */

static bool
load_types(const uint8 *buf, const uint8 *buf_end, WASMModule *module,
#if WASM_ENABLE_GC != 0
           TypeGroupTable *group_table,
#endif
           char *error_buf, uint32 error_buf_size)
{
    const uint8 *p = buf, *p_end = buf_end;
    uint32 type_count, i;
    uint64 total_size;
    uint8 flag;
#if WASM_ENABLE_GC != 0
    uint32 processed_type_count = 0;
#endif

    read_leb_uint32(p, p_end, type_count);
    CHECK_COUNT(p, p_end, type_count);

    if (type_count) {
        module->type_count = type_count;
        total_size = sizeof(WASMType *) * (uint64)type_count;
        if (!(module->types =
                  loader_malloc(total_size, error_buf, error_buf_size))) {
            return false;
        }

#if WASM_ENABLE_GC != 0
        /* Each entry of the section is one rec group at most */
        if (!type_group_table_init(group_table, type_count, error_buf,
                                   error_buf_size)) {
            return false;
        }
        if (!grow_ref_type_slots(module, type_count, error_buf,
                                 error_buf_size)) {
            return false;
        }
#endif

#if WASM_ENABLE_GC == 0
        for (i = 0; i < type_count; i++) {
            WASMFuncType *type;
            const uint8 *p_org;
            uint32 param_count, result_count, j;
            uint32 param_cell_num, ret_cell_num;

            CHECK_BUF(p, p_end, 1);
            flag = read_uint8(p);
            if (flag != 0x60) {
                set_error_buf(error_buf, error_buf_size, "invalid type flag");
                return false;
            }

            read_leb_uint32(p, p_end, param_count);

            /* Resolve param count and result count firstly */
            p_org = p;
            CHECK_BUF(p, p_end, param_count);
            p += param_count;
            read_leb_uint32(p, p_end, result_count);
            CHECK_BUF(p, p_end, result_count);
            p = p_org;

            if (param_count > UINT16_MAX || result_count > UINT16_MAX) {
                set_error_buf(error_buf, error_buf_size,
                              "param count or result count too large");
                return false;
            }

            total_size = offsetof(WASMFuncType, types)
                         + sizeof(uint8) * (uint64)(param_count + result_count);
            if (!(type = module->types[i] =
                      loader_malloc(total_size, error_buf, error_buf_size))) {
                return false;
            }

            /* Resolve param types and result types */
            type->ref_count = 1;
            type->param_count = (uint16)param_count;
            type->result_count = (uint16)result_count;
            for (j = 0; j < param_count; j++) {
                CHECK_BUF(p, p_end, 1);
                type->types[j] = read_uint8(p);
            }
            read_leb_uint32(p, p_end, result_count);
            for (j = 0; j < result_count; j++) {
                CHECK_BUF(p, p_end, 1);
                type->types[param_count + j] = read_uint8(p);
            }
            for (j = 0; j < param_count + result_count; j++) {
                if (!is_valid_value_type_for_interpreter(type->types[j])) {
                    set_error_buf(error_buf, error_buf_size,
                                  "unknown value type");
                    return false;
                }
            }

            param_cell_num = wasm_get_cell_num(type->types, param_count);
            ret_cell_num =
                wasm_get_cell_num(type->types + param_count, result_count);
            if (param_cell_num > UINT16_MAX || ret_cell_num > UINT16_MAX) {
                set_error_buf(error_buf, error_buf_size,
                              "param count or result count too large");
                return false;
            }
            type->param_cell_num = (uint16)param_cell_num;
            type->ret_cell_num = (uint16)ret_cell_num;

            /* If there is already a same type created, use it instead */
            for (j = 0; j < i; j++) {
                if (wasm_type_equal(type, module->types[j], module->types, i)) {
                    if (module->types[j]->ref_count == UINT16_MAX) {
                        set_error_buf(error_buf, error_buf_size,
                                      "wasm type's ref count too large");
                        return false;
                    }
                    destroy_wasm_type(type);
                    module->types[i] = module->types[j];
                    module->types[j]->ref_count++;
                    break;
                }
            }
        }
#else  /* else of WASM_ENABLE_GC == 0 */
        for (i = 0; i < type_count; i++) {
            uint32 super_type_count = 0, parent_type_idx = (uint32)-1;
            uint32 rec_count = 1, j;

            CHECK_BUF(p, p_end, 1);
            flag = read_uint8(p);

            if (flag == DEFINED_TYPE_REC) {
                read_leb_uint32(p, p_end, rec_count);

                if (rec_count > 1) {
                    uint64 new_total_size;

                    /* WASMType has the count in 16 bits, and the count of the
                       types has 32 */
                    if (rec_count > UINT16_MAX
                        || rec_count - 1 > UINT32_MAX - module->type_count) {
                        set_error_buf(error_buf, error_buf_size,
                                      "recursive type count too large");
                        return false;
                    }
                    new_total_size =
                        sizeof(WASMFuncType *)
                        * (uint64)(module->type_count + rec_count - 1);
                    if (new_total_size > UINT32_MAX) {
                        set_error_buf(error_buf, error_buf_size,
                                      "allocate memory failed");
                        return false;
                    }
                    MEM_REALLOC(module->types, (uint32)total_size,
                                (uint32)new_total_size);
                    module->type_count += rec_count - 1;
                    if (!grow_ref_type_slots(module, module->type_count,
                                             error_buf, error_buf_size))
                        return false;
                    total_size = new_total_size;
                }

                if (rec_count < 1) {
                    LOG_VERBOSE("Processing 0-entry rec group");
                }
                else {
                    LOG_VERBOSE("Processing rec group [%d-%d]",
                                processed_type_count,
                                processed_type_count + rec_count - 1);
                }
            }
            else {
                p--;
            }

            for (j = 0; j < rec_count; j++) {
                WASMType *cur_type = NULL;
                bool is_sub_final = true;

                CHECK_BUF(p, p_end, 1);
                flag = read_uint8(p);

                parent_type_idx = -1;

                if (flag == DEFINED_TYPE_SUB
                    || flag == DEFINED_TYPE_SUB_FINAL) {
                    read_leb_uint32(p, p_end, super_type_count);
                    if (super_type_count > 1) {
                        set_error_buf(error_buf, error_buf_size,
                                      "super type count too large");
                        return false;
                    }

                    if (super_type_count > 0) {
                        read_leb_uint32(p, p_end, parent_type_idx);
                        if (parent_type_idx >= processed_type_count + j) {
                            set_error_buf_v(error_buf, error_buf_size,
                                            "unknown type %d", parent_type_idx);
                            return false;
                        }
                        if (module->types[parent_type_idx]->is_sub_final) {
                            set_error_buf(error_buf, error_buf_size,
                                          "sub type can not inherit from "
                                          "a final super type");
                            return false;
                        }
                    }

                    if (flag == DEFINED_TYPE_SUB)
                        is_sub_final = false;

                    CHECK_BUF(p, p_end, 1);
                    flag = read_uint8(p);
                }

                if (flag == DEFINED_TYPE_FUNC) {
                    if (!resolve_func_type(&p, buf_end, module,
                                           processed_type_count + rec_count,
                                           processed_type_count + j, error_buf,
                                           error_buf_size)) {
                        return false;
                    }
                }
                else if (flag == DEFINED_TYPE_STRUCT) {
                    if (!resolve_struct_type(&p, buf_end, module,
                                             processed_type_count + rec_count,
                                             processed_type_count + j,
                                             error_buf, error_buf_size)) {
                        return false;
                    }
                }
                else if (flag == DEFINED_TYPE_ARRAY) {
                    if (!resolve_array_type(&p, buf_end, module,
                                            processed_type_count + rec_count,
                                            processed_type_count + j, error_buf,
                                            error_buf_size)) {
                        return false;
                    }
                }
                else {
                    set_error_buf(error_buf, error_buf_size,
                                  "invalid type flag");
                    return false;
                }

                cur_type = module->types[processed_type_count + j];

                cur_type->ref_count = 1;
                cur_type->parent_type_idx = parent_type_idx;
                cur_type->is_sub_final = is_sub_final;

                cur_type->rec_count = rec_count;
                cur_type->rec_idx = j;
                cur_type->rec_begin_type_idx = processed_type_count;
            }

            /* resolve subtyping relationship in current rec group */
            for (j = 0; j < rec_count; j++) {
                WASMType *cur_type = module->types[processed_type_count + j];

                if (cur_type->parent_type_idx != (uint32)-1) { /* has parent */
                    WASMType *parent_type =
                        module->types[cur_type->parent_type_idx];
                    cur_type->parent_type = parent_type;
                    cur_type->root_type = parent_type->root_type;
                    if (parent_type->inherit_depth == UINT16_MAX) {
                        set_error_buf(error_buf, error_buf_size,
                                      "parent type's inherit depth too large");
                        return false;
                    }
                    cur_type->inherit_depth = parent_type->inherit_depth + 1;
                }
                else {
                    cur_type->parent_type = NULL;
                    cur_type->root_type = cur_type;
                    cur_type->inherit_depth = 0;
                }
            }

            for (j = 0; j < rec_count; j++) {
                WASMType *cur_type = module->types[processed_type_count + j];

                if (cur_type->parent_type_idx != (uint32)-1) { /* has parent */
                    WASMType *parent_type =
                        module->types[cur_type->parent_type_idx];
                    if (!wasm_type_is_subtype_of(cur_type, parent_type,
                                                 module->types,
                                                 module->type_count)) {
                        set_error_buf_v(error_buf, error_buf_size,
                                        "sub type %u does not match super type",
                                        processed_type_count + j);
                        return false;
                    }
                }
            }

            /* If there is already an equivalence type or a group of equivalence
               recursive types created, use it or them instead */
            if (rec_count > 0
                && !canonicalize_type_group(module, group_table,
                                            processed_type_count, rec_count,
                                            error_buf, error_buf_size))
                return false;

            if (rec_count > 1) {
                LOG_VERBOSE("Finished processing rec group [%d-%d]",
                            processed_type_count,
                            processed_type_count + rec_count - 1);
            }

            processed_type_count += rec_count;
        }

        /* The section's count is a count of recursive-type entries, and an
           empty rec group is one entry that defines no type at all. So the
           number of types is only known once they have all been read: leaving
           `type_count` at the entry count leaves trailing NULL slots, which
           the check below reports as an unknown type. */
        bh_assert(processed_type_count <= module->type_count);
        module->type_count = processed_type_count;

        if (module->type_count) {
            if (!(module->rtt_types = loader_malloc(
                      (uint64)sizeof(WASMRttType *) * module->type_count,
                      error_buf, error_buf_size))) {
                return false;
            }
        }
#endif /* end of WASM_ENABLE_GC == 0 */
    }

    for (i = 0; i < module->type_count; i++) {
        if (module->types[i] == NULL) {
            set_error_buf_v(error_buf, error_buf_size, "unknown type %d", i);
            return false;
        }
    }

    if (p != p_end) {
        set_error_buf(error_buf, error_buf_size, "section size mismatch");
        return false;
    }

    LOG_VERBOSE("Load type section success.\n");
    return true;
fail:
    return false;
}

static bool
load_type_section(const uint8 *buf, const uint8 *buf_end, WASMModule *module,
                  char *error_buf, uint32 error_buf_size)
{
#if WASM_ENABLE_GC != 0
    TypeGroupTable group_table = { 0 };
    bool ret = load_types(buf, buf_end, module, &group_table, error_buf,
                          error_buf_size);

    if (group_table.buckets)
        wasm_runtime_free(group_table.buckets);
    return ret;
#else
    return load_types(buf, buf_end, module, error_buf, error_buf_size);
#endif
}

static void
adjust_table_max_size(bool is_table64, uint32 init_size, uint32 max_size_flag,
                      uint32 *max_size)
{
    uint32 default_max_size;

    /* TODO: current still use UINT32_MAX as upper limit for table size to keep
     * ABI unchanged */
    (void)is_table64;
    if (UINT32_MAX / 2 > init_size)
        default_max_size = init_size * 2;
    else
        default_max_size = UINT32_MAX;

    if (default_max_size < WASM_TABLE_MAX_SIZE)
        default_max_size = WASM_TABLE_MAX_SIZE;

    if (max_size_flag) {
        /* module defines the table limitation */
        bh_assert(init_size <= *max_size);

        if (init_size < *max_size) {
            *max_size =
                *max_size < default_max_size ? *max_size : default_max_size;
        }
    }
    else {
        /* partial defined table limitation, gives a default value */
        *max_size = default_max_size;
    }
}

#if WASM_ENABLE_LIBC_WASI != 0 || WASM_ENABLE_MULTI_MODULE != 0
/**
 * Find export item of a module with export info:
 *  module name, field name and export kind
 */
static WASMExport *
wasm_loader_find_export(const WASMModule *module, WASMName module_name,
                        WASMName field_name, uint8 export_kind, char *error_buf,
                        uint32 error_buf_size)
{
    WASMExport *export =
        loader_find_export((WASMModuleCommon *)module, module_name, field_name,
                           export_kind, error_buf, error_buf_size);
    return export;
}
#endif

#if WASM_ENABLE_MULTI_MODULE != 0
static WASMTable *
wasm_loader_resolve_table(const WASMModule *parent_module, WASMName module_name,
                          WASMName table_name, uint8 elem_type,
#if WASM_ENABLE_GC != 0
                          const WASMRefType *elem_ref_type,
#endif
                          uint32 table_flag, uint32 init_size, uint32 max_size,
                          char *error_buf, uint32 error_buf_size)
{
    WASMModuleCommon *module_reg;
    WASMTable *table = NULL;
    WASMExport *export = NULL;
    WASMModule *module = NULL;

    module_reg = wasm_runtime_find_module_registered(module_name);
    if (!module_reg || module_reg->module_type != Wasm_Module_Bytecode) {
        LOG_DEBUG("can not find a module named %.*s for table",
                  WASM_NAME_ARGS(module_name));
        set_error_buf(error_buf, error_buf_size, "unknown import");
        return NULL;
    }

    module = (WASMModule *)module_reg;
    export =
        wasm_loader_find_export(module, module_name, table_name,
                                EXPORT_KIND_TABLE, error_buf, error_buf_size);
    if (!export) {
        return NULL;
    }

    /* A table the module imports and exports again is checked with the
       type and in the module it is defined with */
    while (export->index < module->import_table_count) {
        const WASMTableImport *import =
            &module->import_tables[export->index].u.table;

        if (!import->import_module) {
            set_error_buf(error_buf, error_buf_size, "unknown import");
            return NULL;
        }
        module = import->import_module;
        export = wasm_loader_find_export(module, import->module_name,
                                         import->field_name, EXPORT_KIND_TABLE,
                                         error_buf, error_buf_size);
        if (!export) {
            return NULL;
        }
    }

    /* resolve table and check the init/max size and the element type, which
       is the very type imported */
    table = &(module->tables[export->index - module->import_table_count]);
    if (table->table_type.init_size < init_size
        || ((table_flag & MAX_TABLE_SIZE_FLAG)
            && (!(table->table_type.flags & MAX_TABLE_SIZE_FLAG)
                || table->declared_max_size > max_size))
        || ((table_flag ^ table->table_type.flags) & TABLE64_FLAG)
#if WASM_ENABLE_GC != 0
        || !wasm_reftype_equal_across_modules(
            table->table_type.elem_type, table->table_type.elem_ref_type,
            module->types, module->type_count, elem_type, elem_ref_type,
            parent_module->types, parent_module->type_count)
#else
        || table->table_type.elem_type != elem_type
#endif
    ) {
        LOG_DEBUG("%.*s,%.*s failed type check(%d-%d), expected(%d-%d)",
                  WASM_NAME_ARGS(module_name), WASM_NAME_ARGS(table_name),
                  table->table_type.init_size, table->declared_max_size,
                  init_size, max_size);
        set_error_buf(error_buf, error_buf_size, "incompatible import type");
        return NULL;
    }

    return table;
}

static WASMMemory *
wasm_loader_resolve_memory(WASMName module_name, WASMName memory_name,
                           uint32 mem_flag, uint32 init_page_count,
                           uint32 max_page_count, char *error_buf,
                           uint32 error_buf_size)
{
    WASMModuleCommon *module_reg;
    WASMMemory *memory = NULL;
    WASMExport *export = NULL;
    WASMModule *module = NULL;

    module_reg = wasm_runtime_find_module_registered(module_name);
    if (!module_reg || module_reg->module_type != Wasm_Module_Bytecode) {
        LOG_DEBUG("can not find a module named %.*s for memory",
                  WASM_NAME_ARGS(module_name));
        set_error_buf(error_buf, error_buf_size, "unknown import");
        return NULL;
    }

    module = (WASMModule *)module_reg;
    export =
        wasm_loader_find_export(module, module_name, memory_name,
                                EXPORT_KIND_MEMORY, error_buf, error_buf_size);
    if (!export) {
        return NULL;
    }

    /* resolve memory and check the init/max page count */
    if (export->index < module->import_memory_count) {
        memory = module->import_memories[export->index]
                     .u.memory.import_memory_linked;
        if (!memory) {
            set_error_buf(error_buf, error_buf_size, "unknown import");
            return NULL;
        }
    }
    else {
        memory =
            &(module->memories[export->index - module->import_memory_count]);
    }
    if (memory->init_page_count < init_page_count
        || memory->max_page_count > max_page_count
        || ((mem_flag ^ memory->flags)
            & (SHARED_MEMORY_FLAG | MEMORY64_FLAG))) {
        LOG_DEBUG("%.*s,%.*s failed type check(%d-%d), expected(%d-%d)",
                  WASM_NAME_ARGS(module_name), WASM_NAME_ARGS(memory_name),
                  memory->init_page_count, memory->max_page_count,
                  init_page_count, max_page_count);
        set_error_buf(error_buf, error_buf_size, "incompatible import type");
        return NULL;
    }
    return memory;
}

static WASMGlobal *
wasm_loader_resolve_global(const WASMModule *parent_module,
                           WASMName module_name, WASMName global_name,
                           uint8 type,
#if WASM_ENABLE_GC != 0
                           const WASMRefType *ref_type,
#endif
                           bool is_mutable, char *error_buf,
                           uint32 error_buf_size)
{
    WASMModuleCommon *module_reg;
    WASMGlobal *global = NULL;
    WASMExport *export = NULL;
    WASMModule *module = NULL;

    module_reg = wasm_runtime_find_module_registered(module_name);
    if (!module_reg || module_reg->module_type != Wasm_Module_Bytecode) {
        LOG_DEBUG("can not find a module named %.*s for global",
                  WASM_NAME_ARGS(module_name));
        set_error_buf(error_buf, error_buf_size, "unknown import");
        return NULL;
    }

    module = (WASMModule *)module_reg;
    export =
        wasm_loader_find_export(module, module_name, global_name,
                                EXPORT_KIND_GLOBAL, error_buf, error_buf_size);
    if (!export) {
        return NULL;
    }

    /* A global the module imports and exports again is checked with the
       type and in the module it is defined with */
    while (export->index < module->import_global_count) {
        const WASMGlobalImport *import =
            &module->import_globals[export->index].u.global;

        if (!import->import_module) {
            set_error_buf(error_buf, error_buf_size, "unknown import");
            return NULL;
        }
        module = import->import_module;
        export = wasm_loader_find_export(module, import->module_name,
                                         import->field_name, EXPORT_KIND_GLOBAL,
                                         error_buf, error_buf_size);
        if (!export) {
            return NULL;
        }
    }

    /* resolve and check the global */
    global = &(module->globals[export->index - module->import_global_count]);
#if WASM_ENABLE_GC != 0
    /* A mutable global has the very type imported, an immutable one a
       subtype of it */
    if (global->type.is_mutable != is_mutable
        || !(is_mutable
                 ? wasm_reftype_equal_across_modules(
                       global->type.val_type, global->ref_type, module->types,
                       module->type_count, type, ref_type, parent_module->types,
                       parent_module->type_count)
                 : wasm_reftype_is_subtype_of_across_modules(
                       global->type.val_type, global->ref_type, module->types,
                       module->type_count, type, ref_type, parent_module->types,
                       parent_module->type_count))) {
#else
    (void)parent_module;
    if (global->type.val_type != type
        || global->type.is_mutable != is_mutable) {
#endif
        LOG_DEBUG("%.*s,%.*s failed type check(%d, %d), expected(%d, %d)",
                  WASM_NAME_ARGS(module_name), WASM_NAME_ARGS(global_name),
                  global->type.val_type, global->type.is_mutable, type,
                  is_mutable);
        set_error_buf(error_buf, error_buf_size, "incompatible import type");
        return NULL;
    }
    return global;
}

#if WASM_ENABLE_TAGS != 0
static WASMTag *
wasm_loader_resolve_tag(const WASMModule *parent_module, WASMName module_name,
                        WASMName tag_name,
                        const WASMFuncType *expected_tag_type, char *error_buf,
                        uint32 error_buf_size)
{
    WASMModuleCommon *module_reg;
    WASMTag *tag = NULL;
    const WASMFuncType *tag_type;
    WASMExport *export = NULL;
    WASMModule *module = NULL;

    module_reg = wasm_runtime_find_module_registered(module_name);
    if (!module_reg || module_reg->module_type != Wasm_Module_Bytecode) {
        LOG_DEBUG("can not find a module named %.*s for tag %.*s",
                  WASM_NAME_ARGS(module_name), WASM_NAME_ARGS(tag_name));
        set_error_buf(error_buf, error_buf_size, "unknown import");
        return NULL;
    }

    module = (WASMModule *)module_reg;
    export =
        wasm_loader_find_export(module, module_name, tag_name, EXPORT_KIND_TAG,
                                error_buf, error_buf_size);
    if (!export) {
        return NULL;
    }

    /* resolve tag type and tag */
    if (export->index < module->import_tag_count) {
        /* importing an imported tag from the submodule, whose type was
           found equal to the type of the tag it links to */
        tag = module->import_tags[export->index].u.tag.import_tag_linked;
        tag_type = module->import_tags[export->index].u.tag.tag_type;
        if (!tag) {
            set_error_buf(error_buf, error_buf_size, "unknown import");
            return NULL;
        }
    }
    else {
        /* importing an section tag from the submodule */
        tag = module->tags[export->index - module->import_tag_count];
        tag_type = tag->tag_type;
    }

    /* check function type */
#if WASM_ENABLE_GC != 0
    if (!wasm_type_equal_across_modules(
            (const WASMType *)tag_type, module->types, module->type_count,
            (const WASMType *)expected_tag_type, parent_module->types,
            parent_module->type_count)) {
#else
    (void)parent_module;
    if (!wasm_type_equal((const WASMType *)expected_tag_type,
                         (const WASMType *)tag_type, module->types,
                         module->type_count)) {
#endif
        LOG_DEBUG("%.*s.%.*s failed the type check",
                  WASM_NAME_ARGS(module_name), WASM_NAME_ARGS(tag_name));
        set_error_buf(error_buf, error_buf_size, "incompatible import type");
        return NULL;
    }

    return tag;
}
#endif /* end of WASM_ENABLE_TAGS != 0 */
#endif /* end of WASM_ENABLE_MULTI_MODULE */

static bool
load_function_import(const uint8 **p_buf, const uint8 *buf_end,
                     const WASMModule *parent_module, WASMName sub_module_name,
                     WASMName function_name, WASMFunctionImport *function,
                     bool no_resolve, char *error_buf, uint32 error_buf_size)
{
    const uint8 *p = *p_buf, *p_end = buf_end;
    uint32 declare_type_index = 0;

    read_leb_uint32(p, p_end, declare_type_index);
    *p_buf = p;

    if (!check_function_type(parent_module, declare_type_index, error_buf,
                             error_buf_size)) {
        return false;
    }

#if WASM_ENABLE_GC != 0
    function->type_idx = declare_type_index;
#endif

    function->func_type =
        (WASMFuncType *)parent_module->types[declare_type_index];
#if WASM_ENABLE_GC != 0
    function->linked_func_type = function->func_type;
    function->linked_type_idx = function->type_idx;
    function->linked_type_module = parent_module;
#endif

    function->module_name = sub_module_name;
    function->field_name = function_name;
    function->attachment = NULL;
    function->signature = NULL;
    function->call_conv_raw = false;

    /* lookup registered native symbols first */
    if (!no_resolve) {
        wasm_resolve_import_func(parent_module, function);
    }
    return true;
fail:
    return false;
}

static bool
check_table_max_size(uint32 init_size, uint32 max_size, char *error_buf,
                     uint32 error_buf_size)
{
    if (max_size < init_size) {
        set_error_buf(error_buf, error_buf_size,
                      "size minimum must not be greater than maximum");
        return false;
    }
    return true;
}

static bool
load_table_import(const uint8 **p_buf, const uint8 *buf_end,
                  WASMModule *parent_module, WASMName sub_module_name,
                  WASMName table_name, WASMTableImport *table, char *error_buf,
                  uint32 error_buf_size)
{
    const uint8 *p = *p_buf, *p_end = buf_end, *p_org;
    uint32 declare_elem_type = 0, table_flag = 0, declare_init_size = 0,
           declare_max_size = 0;
#if WASM_ENABLE_MULTI_MODULE != 0
    WASMModule *sub_module = NULL;
    WASMTable *linked_table = NULL;
#endif
#if WASM_ENABLE_GC != 0
    WASMRefType ref_type;
    bool need_ref_type_map;
#endif
    bool is_table64 = false;

#if WASM_ENABLE_GC == 0
    CHECK_BUF(p, p_end, 1);
    /* 0x70 or 0x6F */
    declare_elem_type = read_uint8(p);
    if (VALUE_TYPE_FUNCREF != declare_elem_type
#if WASM_ENABLE_REF_TYPES != 0
        && VALUE_TYPE_EXTERNREF != declare_elem_type
#endif
    ) {
        set_error_buf(error_buf, error_buf_size, "incompatible import type");
        return false;
    }
#else /* else of WASM_ENABLE_GC == 0 */
    if (!resolve_value_type(&p, p_end, parent_module, parent_module->type_count,
                            &need_ref_type_map, &ref_type, false, error_buf,
                            error_buf_size)) {
        return false;
    }
    if (!wasm_is_type_reftype(ref_type.ref_type)) {
        set_error_buf(error_buf, error_buf_size, "type mismatch");
        return false;
    }
    declare_elem_type = ref_type.ref_type;
    if (need_ref_type_map) {
        if (!(table->table_type.elem_ref_type = reftype_set_insert(
                  parent_module, &ref_type, error_buf, error_buf_size))) {
            return false;
        }
    }
#if TRACE_WASM_LOADER != 0
    os_printf("import table type: ");
    wasm_dump_value_type(declare_elem_type, table->table_type.elem_ref_type);
    os_printf("\n");
#endif
#endif /* end of WASM_ENABLE_GC == 0 */

    p_org = p;
    read_leb_uint32(p, p_end, table_flag);
    is_table64 = table_flag & TABLE64_FLAG;
    if (p - p_org > 1) {
        LOG_VERBOSE("integer representation too long(import table)");
        set_error_buf(error_buf, error_buf_size, "invalid limits flags");
        return false;
    }

    if (!wasm_table_check_flags(table_flag, error_buf, error_buf_size, false)) {
        return false;
    }

    read_leb_uint32(p, p_end, declare_init_size);
    if (table_flag & MAX_TABLE_SIZE_FLAG) {
        read_leb_uint32(p, p_end, declare_max_size);
        if (!check_table_max_size(declare_init_size, declare_max_size,
                                  error_buf, error_buf_size))
            return false;
    }

    *p_buf = p;

#if WASM_ENABLE_MULTI_MODULE != 0
    if (!wasm_runtime_is_built_in_module(sub_module_name)) {
        sub_module = (WASMModule *)wasm_runtime_load_depended_module(
            (WASMModuleCommon *)parent_module, sub_module_name, error_buf,
            error_buf_size);
        if (sub_module) {
            linked_table = wasm_loader_resolve_table(
                parent_module, sub_module_name, table_name,
                (uint8)declare_elem_type,
#if WASM_ENABLE_GC != 0
                table->table_type.elem_ref_type,
#endif
                table_flag, declare_init_size, declare_max_size, error_buf,
                error_buf_size);
            if (linked_table) {
                /* reset with linked table limit */
                declare_init_size = linked_table->table_type.init_size;
                declare_max_size = linked_table->table_type.max_size;
                table_flag = linked_table->table_type.flags;
                table->import_module = sub_module;
            }
        }
    }
#endif /* WASM_ENABLE_MULTI_MODULE != 0 */

    adjust_table_max_size(is_table64, declare_init_size,
                          table_flag & MAX_TABLE_SIZE_FLAG, &declare_max_size);

#if WASM_ENABLE_GC != 0
    /* the runtime makes the table of an import with no module, full of nulls */
    if (wasm_is_reftype_htref_non_nullable((uint8)declare_elem_type)
#if WASM_ENABLE_MULTI_MODULE != 0
        && !table->import_module
#endif
    ) {
        set_error_buf(error_buf, error_buf_size,
                      "unsupported import of a non-nullable table");
        return false;
    }
#endif

    /* (table (export "table") 10 20 funcref) */
    /* (table (export "table64") 10 20 funcref) */
    if (wasm_name_is(sub_module_name, "spectest")) {
        const uint32 spectest_table_init_size = 10;
        const uint32 spectest_table_max_size = 20;

        if (!wasm_name_is(table_name, "table")
#if WASM_ENABLE_MEMORY64 != 0
            && !wasm_name_is(table_name, "table64")
#endif
        ) {
            set_error_buf(error_buf, error_buf_size,
                          "incompatible import type or unknown import");
            return false;
        }

        if (declare_init_size > spectest_table_init_size
            || declare_max_size < spectest_table_max_size) {
            set_error_buf(error_buf, error_buf_size,
                          "incompatible import type");
            return false;
        }

        declare_init_size = spectest_table_init_size;
        declare_max_size = spectest_table_max_size;
    }

    /* now we believe all declaration are ok */
    table->table_type.elem_type = declare_elem_type;
    table->table_type.init_size = declare_init_size;
    table->table_type.flags = table_flag;
    table->table_type.max_size = declare_max_size;

    (void)parent_module;
    return true;
fail:
    return false;
}

static bool
check_memory_init_size(bool is_memory64, uint32 init_size, char *error_buf,
                       uint32 error_buf_size)
{
    uint32 default_max_size =
        is_memory64 ? DEFAULT_MEM64_MAX_PAGES : DEFAULT_MAX_PAGES;

    if (!is_memory64 && init_size > default_max_size) {
        set_error_buf(error_buf, error_buf_size,
                      "memory size must be at most 65536 pages (4GiB)");
        return false;
    }
#if WASM_ENABLE_MEMORY64 != 0
    else if (is_memory64 && init_size > default_max_size) {
        set_error_buf(
            error_buf, error_buf_size,
            "memory size must be at most 4,294,967,295 pages (274 Terabyte)");
        return false;
    }
#endif
    return true;
}

static bool
check_memory_max_size(bool is_memory64, uint32 init_size, uint32 max_size,
                      char *error_buf, uint32 error_buf_size)
{
    uint32 default_max_size =
        is_memory64 ? DEFAULT_MEM64_MAX_PAGES : DEFAULT_MAX_PAGES;

    if (max_size < init_size) {
        set_error_buf(error_buf, error_buf_size,
                      "size minimum must not be greater than maximum");
        return false;
    }

    if (!is_memory64 && max_size > default_max_size) {
        set_error_buf(error_buf, error_buf_size,
                      "memory size must be at most 65536 pages (4GiB)");
        return false;
    }
#if WASM_ENABLE_MEMORY64 != 0
    else if (is_memory64 && max_size > default_max_size) {
        set_error_buf(
            error_buf, error_buf_size,
            "memory size must be at most 4,294,967,295 pages (274 Terabyte)");
        return false;
    }
#endif

    return true;
}

static bool
load_memory_import(const uint8 **p_buf, const uint8 *buf_end,
                   WASMModule *parent_module, WASMName sub_module_name,
                   WASMName memory_name, WASMMemoryImport *memory,
                   char *error_buf, uint32 error_buf_size)
{
    const uint8 *p = *p_buf, *p_end = buf_end, *p_org;
    uint32 max_page_count;
    uint32 mem_flag = 0;
    bool is_memory64 = false;
    uint32 declare_init_page_count = 0;
    uint32 declare_max_page_count = 0;
#if WASM_ENABLE_MULTI_MODULE != 0
    WASMModule *sub_module = NULL;
    WASMMemory *linked_memory = NULL;
#endif

    p_org = p;
    read_leb_uint32(p, p_end, mem_flag);
    is_memory64 = mem_flag & MEMORY64_FLAG;
    if (p - p_org > 1) {
        LOG_VERBOSE("integer representation too long(import memory)");
        set_error_buf(error_buf, error_buf_size, "invalid limits flags");
        return false;
    }

    if (!wasm_memory_check_flags(mem_flag, error_buf, error_buf_size, false)) {
        return false;
    }

    read_leb_uint32(p, p_end, declare_init_page_count);
    if (!check_memory_init_size(is_memory64, declare_init_page_count, error_buf,
                                error_buf_size)) {
        return false;
    }

    max_page_count = is_memory64 ? DEFAULT_MEM64_MAX_PAGES : DEFAULT_MAX_PAGES;
    if (mem_flag & MAX_PAGE_COUNT_FLAG) {
        read_leb_uint32(p, p_end, declare_max_page_count);
        if (!check_memory_max_size(is_memory64, declare_init_page_count,
                                   declare_max_page_count, error_buf,
                                   error_buf_size)) {
            return false;
        }
        if (declare_max_page_count > max_page_count) {
            declare_max_page_count = max_page_count;
        }
    }
    else {
        /* Limit the maximum memory size to max_page_count */
        declare_max_page_count = max_page_count;
    }

#if WASM_ENABLE_MULTI_MODULE != 0
    if (!wasm_runtime_is_built_in_module(sub_module_name)) {
        sub_module = (WASMModule *)wasm_runtime_load_depended_module(
            (WASMModuleCommon *)parent_module, sub_module_name, error_buf,
            error_buf_size);
        if (sub_module) {
            linked_memory = wasm_loader_resolve_memory(
                sub_module_name, memory_name, mem_flag, declare_init_page_count,
                declare_max_page_count, error_buf, error_buf_size);
            if (linked_memory) {
                /**
                 * reset with linked memory limit
                 */
                memory->import_module = sub_module;
                memory->import_memory_linked = linked_memory;
                declare_init_page_count = linked_memory->init_page_count;
                declare_max_page_count = linked_memory->max_page_count;
            }
        }
    }
#endif

    /* (memory (export "memory") 1 2) */
    if (wasm_name_is(sub_module_name, "spectest")) {
        uint32 spectest_memory_init_page = 1;
        uint32 spectest_memory_max_page = 2;

        if (!wasm_name_is(memory_name, "memory")) {
            set_error_buf(error_buf, error_buf_size,
                          "incompatible import type or unknown import");
            return false;
        }

        if (declare_init_page_count > spectest_memory_init_page
            || declare_max_page_count < spectest_memory_max_page) {
            set_error_buf(error_buf, error_buf_size,
                          "incompatible import type");
            return false;
        }

        declare_init_page_count = spectest_memory_init_page;
        declare_max_page_count = spectest_memory_max_page;
    }
#if WASM_ENABLE_WASI_TEST != 0
    /* a case in wasi-testsuite which imports ("foo" "bar") */
    else if (wasm_name_is(sub_module_name, "foo")) {
        uint32 spectest_memory_init_page = 1;
        uint32 spectest_memory_max_page = 1;

        if (!wasm_name_is(memory_name, "bar")) {
            set_error_buf(error_buf, error_buf_size,
                          "incompatible import type or unknown import");
            return false;
        }

        if (declare_init_page_count > spectest_memory_init_page
            || declare_max_page_count < spectest_memory_max_page) {
            set_error_buf(error_buf, error_buf_size,
                          "incompatible import type");
            return false;
        }

        declare_init_page_count = spectest_memory_init_page;
        declare_max_page_count = spectest_memory_max_page;
    }
#endif

    /* now we believe all declaration are ok */
    memory->mem_type.flags = mem_flag;
    memory->mem_type.init_page_count = declare_init_page_count;
    memory->mem_type.max_page_count = declare_max_page_count;
    memory->mem_type.num_bytes_per_page = DEFAULT_NUM_BYTES_PER_PAGE;

    *p_buf = p;

    (void)parent_module;
    return true;
fail:
    return false;
}

#if WASM_ENABLE_TAGS != 0
static bool
load_tag_import(const uint8 **p_buf, const uint8 *buf_end,
                const WASMModule *parent_module, /* this module ! */
                WASMName sub_module_name, WASMName tag_name,
                WASMTagImport *tag, /* structure to fill */
                char *error_buf, uint32 error_buf_size)
{
    /* attribute and type of the import statement */
    uint8 declare_tag_attribute;
    uint32 declare_type_index;
    const uint8 *p = *p_buf, *p_end = buf_end;
#if WASM_ENABLE_MULTI_MODULE != 0
    WASMModule *sub_module = NULL;
#endif

    /* get the one byte attribute */
    CHECK_BUF(p, p_end, 1);
    declare_tag_attribute = read_uint8(p);
    if (declare_tag_attribute != 0) {
        set_error_buf(error_buf, error_buf_size, "unknown tag attribute");
        goto fail;
    }

    /* get type */
    read_leb_uint32(p, p_end, declare_type_index);
    /* compare against module->types */
    if (!check_function_type(parent_module, declare_type_index, error_buf,
                             error_buf_size)) {
        goto fail;
    }

    WASMFuncType *declare_tag_type =
        (WASMFuncType *)parent_module->types[declare_type_index];

    /* check, that the type of the declared tag returns void */
    if (declare_tag_type->result_count != 0) {
        set_error_buf(error_buf, error_buf_size,
                      "tag type signature does not return void");

        goto fail;
    }

#if WASM_ENABLE_MULTI_MODULE != 0
    if (!wasm_runtime_is_built_in_module(sub_module_name)) {
        sub_module = (WASMModule *)wasm_runtime_load_depended_module(
            (WASMModuleCommon *)parent_module, sub_module_name, error_buf,
            error_buf_size);
        if (sub_module) {
            /* wasm_loader_resolve_tag checks, that the imported tag
             * and the declared tag have the same type
             */
            WASMTag *linked_tag = wasm_loader_resolve_tag(
                parent_module, sub_module_name, tag_name, declare_tag_type,
                error_buf, error_buf_size);
            if (linked_tag) {
                tag->import_module = sub_module;
                tag->import_tag_linked = linked_tag;
            }
        }
    }
#endif
    /* store to module tag declarations */
    tag->attribute = declare_tag_attribute;
    tag->type = declare_type_index;

    tag->module_name = sub_module_name;
    tag->field_name = tag_name;
    tag->tag_type = declare_tag_type;

    *p_buf = p;
    (void)parent_module;

    LOG_VERBOSE("Load tag import success\n");

    return true;
fail:
    return false;
}
#endif /* end of WASM_ENABLE_TAGS != 0 */

static bool
load_global_import(const uint8 **p_buf, const uint8 *buf_end,
                   WASMModule *parent_module, WASMName sub_module_name,
                   WASMName global_name, WASMGlobalImport *global,
                   char *error_buf, uint32 error_buf_size)
{
    const uint8 *p = *p_buf, *p_end = buf_end;
    uint8 declare_type = 0;
    uint8 declare_mutable = 0;
#if WASM_ENABLE_MULTI_MODULE != 0
    WASMModule *sub_module = NULL;
    WASMGlobal *linked_global = NULL;
#endif
#if WASM_ENABLE_GC != 0
    WASMRefType ref_type;
    bool need_ref_type_map;
#endif
    bool ret = false;

#if WASM_ENABLE_GC == 0
    CHECK_BUF(p, p_end, 2);
    /* global type */
    declare_type = read_uint8(p);
    if (!is_valid_value_type_for_interpreter(declare_type)) {
        set_error_buf(error_buf, error_buf_size, "type mismatch");
        return false;
    }
    declare_mutable = read_uint8(p);
#else
    if (!resolve_value_type(&p, p_end, parent_module, parent_module->type_count,
                            &need_ref_type_map, &ref_type, false, error_buf,
                            error_buf_size)) {
        return false;
    }
    declare_type = ref_type.ref_type;
    if (need_ref_type_map) {
        if (!(global->ref_type = reftype_set_insert(
                  parent_module, &ref_type, error_buf, error_buf_size))) {
            return false;
        }
    }
#if TRACE_WASM_LOADER != 0
    os_printf("import global type: ");
    wasm_dump_value_type(declare_type, global->ref_type);
    os_printf("\n");
#endif
    CHECK_BUF(p, p_end, 1);
    declare_mutable = read_uint8(p);
#endif /* end of WASM_ENABLE_GC == 0 */

    *p_buf = p;

    if (!check_mutability(declare_mutable, error_buf, error_buf_size)) {
        return false;
    }

#if WASM_ENABLE_LIBC_BUILTIN != 0
    ret = wasm_native_lookup_libc_builtin_global(sub_module_name, global_name,
                                                 global);
    if (ret) {
        if (global->type.val_type != declare_type
            || global->type.is_mutable != declare_mutable) {
            set_error_buf(error_buf, error_buf_size,
                          "incompatible import type");
            return false;
        }
        global->is_linked = true;
    }
#endif
#if WASM_ENABLE_MULTI_MODULE != 0
    if (!global->is_linked
        && !wasm_runtime_is_built_in_module(sub_module_name)) {
        sub_module = (WASMModule *)wasm_runtime_load_depended_module(
            (WASMModuleCommon *)parent_module, sub_module_name, error_buf,
            error_buf_size);
        if (sub_module) {
            /* check sub modules */
            linked_global = wasm_loader_resolve_global(
                parent_module, sub_module_name, global_name, declare_type,
#if WASM_ENABLE_GC != 0
                global->ref_type,
#endif
                declare_mutable, error_buf, error_buf_size);
            if (linked_global) {
                global->import_module = sub_module;
                global->is_linked = true;
            }
        }
    }
#endif

    global->module_name = sub_module_name;
    global->field_name = global_name;
    global->type.val_type = declare_type;
    global->type.is_mutable = (declare_mutable == 1);

    (void)parent_module;
    (void)ret;
    return true;
fail:
    return false;
}

static bool
load_table(const uint8 **p_buf, const uint8 *buf_end, WASMModule *module,
           WASMTable *table, char *error_buf, uint32 error_buf_size)
{
    const uint8 *p = *p_buf, *p_end = buf_end, *p_org;
#if WASM_ENABLE_GC != 0
    WASMRefType ref_type;
    bool need_ref_type_map;
#endif
    bool is_table64 = false;

#if WASM_ENABLE_GC == 0
    CHECK_BUF(p, p_end, 1);
    /* 0x70 or 0x6F */
    table->table_type.elem_type = read_uint8(p);
    if (VALUE_TYPE_FUNCREF != table->table_type.elem_type
#if WASM_ENABLE_REF_TYPES != 0
        && VALUE_TYPE_EXTERNREF != table->table_type.elem_type
#endif
    ) {
        set_error_buf(error_buf, error_buf_size, "incompatible import type");
        return false;
    }
#else /* else of WASM_ENABLE_GC == 0 */
    if (!resolve_value_type(&p, p_end, module, module->type_count,
                            &need_ref_type_map, &ref_type, false, error_buf,
                            error_buf_size)) {
        return false;
    }
    /*
     * TODO: add this validator
     *   `wasm_is_reftype_htref_non_nullable(ref_type.ref_type)`
     * after sync up with the latest GC spec
     */
    if (!wasm_is_type_reftype(ref_type.ref_type)) {
        set_error_buf(error_buf, error_buf_size, "type mismatch");
        return false;
    }
    table->table_type.elem_type = ref_type.ref_type;
    if (need_ref_type_map) {
        if (!(table->table_type.elem_ref_type = reftype_set_insert(
                  module, &ref_type, error_buf, error_buf_size))) {
            return false;
        }
    }
#if TRACE_WASM_LOADER != 0
    os_printf("table type: ");
    wasm_dump_value_type(table->table_type.elem_type,
                         table->table_type.elem_ref_type);
    os_printf("\n");
#endif
#endif /* end of WASM_ENABLE_GC == 0 */

    p_org = p;
    read_leb_uint32(p, p_end, table->table_type.flags);
    is_table64 = table->table_type.flags & TABLE64_FLAG;
    if (p - p_org > 1) {
        LOG_VERBOSE("integer representation too long(table)");
        set_error_buf(error_buf, error_buf_size, "invalid limits flags");
        return false;
    }

    if (!wasm_table_check_flags(table->table_type.flags, error_buf,
                                error_buf_size, false)) {
        return false;
    }

    read_leb_uint32(p, p_end, table->table_type.init_size);
    if (table->table_type.flags & MAX_TABLE_SIZE_FLAG) {
        read_leb_uint32(p, p_end, table->table_type.max_size);
        if (!check_table_max_size(table->table_type.init_size,
                                  table->table_type.max_size, error_buf,
                                  error_buf_size))
            return false;
    }

#if WASM_ENABLE_MULTI_MODULE != 0
    table->declared_max_size = table->table_type.max_size;
#endif
    adjust_table_max_size(is_table64, table->table_type.init_size,
                          table->table_type.flags & MAX_TABLE_SIZE_FLAG,
                          &table->table_type.max_size);

    *p_buf = p;
    return true;
fail:
    return false;
}

static bool
load_memory(const uint8 **p_buf, const uint8 *buf_end, WASMMemory *memory,
            char *error_buf, uint32 error_buf_size)
{
    const uint8 *p = *p_buf, *p_end = buf_end, *p_org;
    uint32 max_page_count;
    bool is_memory64 = false;

    p_org = p;
    read_leb_uint32(p, p_end, memory->flags);
    is_memory64 = memory->flags & MEMORY64_FLAG;
    if (p - p_org > 1) {
        LOG_VERBOSE("integer representation too long(memory)");
        set_error_buf(error_buf, error_buf_size, "invalid limits flags");
        return false;
    }

    if (!wasm_memory_check_flags(memory->flags, error_buf, error_buf_size,
                                 false)) {
        return false;
    }

    read_leb_uint32(p, p_end, memory->init_page_count);
    if (!check_memory_init_size(is_memory64, memory->init_page_count, error_buf,
                                error_buf_size))
        return false;

    max_page_count = is_memory64 ? DEFAULT_MEM64_MAX_PAGES : DEFAULT_MAX_PAGES;
    if (memory->flags & 1) {
        read_leb_uint32(p, p_end, memory->max_page_count);
        if (!check_memory_max_size(is_memory64, memory->init_page_count,
                                   memory->max_page_count, error_buf,
                                   error_buf_size))
            return false;
        if (memory->max_page_count > max_page_count)
            memory->max_page_count = max_page_count;
    }
    else {
        /* Limit the maximum memory size to max_page_count */
        memory->max_page_count = max_page_count;
    }

    memory->num_bytes_per_page = DEFAULT_NUM_BYTES_PER_PAGE;

    *p_buf = p;
    return true;
fail:
    return false;
}

static int
cmp_export_name(const void *a, const void *b)
{
    return wasm_name_cmp(*(const WASMName *)a, *(const WASMName *)b);
}

static bool
load_import_section(const uint8 *buf, const uint8 *buf_end, WASMModule *module,
                    bool is_load_from_file_buf, bool no_resolve,
                    char *error_buf, uint32 error_buf_size)
{
    const uint8 *p = buf, *p_end = buf_end, *p_old;
    uint32 import_count, name_len, type_index, i, u32, flags;
    uint64 total_size;
    WASMImport *import;
    WASMImport *import_functions = NULL, *import_tables = NULL;
    WASMImport *import_memories = NULL, *import_globals = NULL;
#if WASM_ENABLE_TAGS != 0
    WASMImport *import_tags = NULL;
#endif
    WASMName sub_module_name, field_name;
    uint8 u8, kind, global_type;

    read_leb_uint32(p, p_end, import_count);
    CHECK_COUNT(p, p_end, import_count);

    if (import_count) {
        module->import_count = import_count;
        total_size = sizeof(WASMImport) * (uint64)import_count;
        if (!(module->imports =
                  loader_malloc(total_size, error_buf, error_buf_size))) {
            return false;
        }

        p_old = p;

        /* Scan firstly to get import count of each type */
        for (i = 0; i < import_count; i++) {
            /* module name */
            read_leb_uint32(p, p_end, name_len);
            CHECK_BUF(p, p_end, name_len);
            p += name_len;

            /* field name */
            read_leb_uint32(p, p_end, name_len);
            CHECK_BUF(p, p_end, name_len);
            p += name_len;

            CHECK_BUF(p, p_end, 1);
            /* 0x00/0x01/0x02/0x03/0x04 */
            kind = read_uint8(p);

            switch (kind) {
                case IMPORT_KIND_FUNC: /* import function */
                    read_leb_uint32(p, p_end, type_index);
                    module->import_function_count++;
                    break;

                case IMPORT_KIND_TABLE: /* import table */
                    CHECK_BUF(p, p_end, 1);
                    /* 0x70 */
                    u8 = read_uint8(p);
#if WASM_ENABLE_GC != 0
                    if (wasm_is_reftype_htref_nullable(u8)
                        || wasm_is_reftype_htref_non_nullable(u8)) {
                        int32 heap_type;
                        read_leb_int32(p, p_end, heap_type);
                        (void)heap_type;
                    }
#endif
                    read_leb_uint32(p, p_end, flags);
                    read_leb_uint32(p, p_end, u32);
                    if (flags & 1)
                        read_leb_uint32(p, p_end, u32);
                    module->import_table_count++;

                    if (module->import_table_count > 1) {
#if WASM_ENABLE_REF_TYPES == 0 && WASM_ENABLE_GC == 0
                        set_error_buf(error_buf, error_buf_size,
                                      "multiple tables");
                        return false;
#endif
                    }
                    break;

                case IMPORT_KIND_MEMORY: /* import memory */
                    read_leb_uint32(p, p_end, flags);
                    read_leb_uint32(p, p_end, u32);
                    if (flags & 1)
                        read_leb_uint32(p, p_end, u32);
                    module->import_memory_count++;
#if WASM_ENABLE_MULTI_MEMORY == 0
                    if (module->import_memory_count > 1) {
                        set_error_buf(error_buf, error_buf_size,
                                      "multiple memories");
                        return false;
                    }
#endif
                    break;

#if WASM_ENABLE_TAGS != 0
                case IMPORT_KIND_TAG: /* import tags */
                    /* it only counts the number of tags to import */
                    module->import_tag_count++;
                    CHECK_BUF(p, p_end, 1);
                    u8 = read_uint8(p);
                    read_leb_uint32(p, p_end, type_index);
                    break;
#endif

                case IMPORT_KIND_GLOBAL: /* import global */
#if WASM_ENABLE_GC != 0
                    /* valtype */
                    CHECK_BUF(p, p_end, 1);
                    global_type = read_uint8(p);
                    if (wasm_is_reftype_htref_nullable(global_type)
                        || wasm_is_reftype_htref_non_nullable(global_type)) {
                        int32 heap_type;
                        read_leb_int32(p, p_end, heap_type);
                        (void)heap_type;
                    }

                    /* mutability */
                    CHECK_BUF(p, p_end, 1);
                    p += 1;
#else
                    CHECK_BUF(p, p_end, 2);
                    p += 2;
#endif

                    (void)global_type;
                    module->import_global_count++;
                    break;

                default:
                    set_error_buf(error_buf, error_buf_size,
                                  "invalid import kind");
                    return false;
            }
        }

        if (module->import_function_count)
            import_functions = module->import_functions = module->imports;
        if (module->import_table_count)
            import_tables = module->import_tables =
                module->imports + module->import_function_count;
        if (module->import_memory_count)
            import_memories = module->import_memories =
                module->imports + module->import_function_count
                + module->import_table_count;

#if WASM_ENABLE_TAGS != 0
        if (module->import_tag_count)
            import_tags = module->import_tags =
                module->imports + module->import_function_count
                + module->import_table_count + module->import_memory_count;
        if (module->import_global_count)
            import_globals = module->import_globals =
                module->imports + module->import_function_count
                + module->import_table_count + module->import_memory_count
                + module->import_tag_count;
#else
        if (module->import_global_count)
            import_globals = module->import_globals =
                module->imports + module->import_function_count
                + module->import_table_count + module->import_memory_count;
#endif

        p = p_old;

        /* Scan again to resolve the data */
        for (i = 0; i < import_count; i++) {
            /* load module name */
            read_leb_uint32(p, p_end, name_len);
            CHECK_BUF(p, p_end, name_len);
            if (!read_name(p, name_len, module, is_load_from_file_buf,
                           &sub_module_name, error_buf, error_buf_size)) {
                return false;
            }
            p += name_len;

            /* load field name */
            read_leb_uint32(p, p_end, name_len);
            CHECK_BUF(p, p_end, name_len);
            if (!read_name(p, name_len, module, is_load_from_file_buf,
                           &field_name, error_buf, error_buf_size)) {
                return false;
            }
            p += name_len;

            CHECK_BUF(p, p_end, 1);
            /* 0x00/0x01/0x02/0x03/0x4 */
            kind = read_uint8(p);

            switch (kind) {
                case IMPORT_KIND_FUNC: /* import function */
                    bh_assert(import_functions);
                    import = import_functions++;
                    if (!load_function_import(&p, p_end, module,
                                              sub_module_name, field_name,
                                              &import->u.function, no_resolve,
                                              error_buf, error_buf_size)) {
                        return false;
                    }
                    break;

                case IMPORT_KIND_TABLE: /* import table */
                    bh_assert(import_tables);
                    import = import_tables++;
                    if (!load_table_import(&p, p_end, module, sub_module_name,
                                           field_name, &import->u.table,
                                           error_buf, error_buf_size)) {
                        LOG_DEBUG("can not import such a table (%.*s,%.*s)",
                                  WASM_NAME_ARGS(sub_module_name),
                                  WASM_NAME_ARGS(field_name));
                        return false;
                    }
                    break;

                case IMPORT_KIND_MEMORY: /* import memory */
                    bh_assert(import_memories);
                    import = import_memories++;
                    if (!load_memory_import(&p, p_end, module, sub_module_name,
                                            field_name, &import->u.memory,
                                            error_buf, error_buf_size)) {
                        return false;
                    }
                    break;

#if WASM_ENABLE_TAGS != 0
                case IMPORT_KIND_TAG:
                    bh_assert(import_tags);
                    import = import_tags++;
                    if (!load_tag_import(&p, p_end, module, sub_module_name,
                                         field_name, &import->u.tag, error_buf,
                                         error_buf_size)) {
                        return false;
                    }
                    break;
#endif

                case IMPORT_KIND_GLOBAL: /* import global */
                    bh_assert(import_globals);
                    import = import_globals++;
                    if (!load_global_import(&p, p_end, module, sub_module_name,
                                            field_name, &import->u.global,
                                            error_buf, error_buf_size)) {
                        return false;
                    }
                    break;

                default:
                    set_error_buf(error_buf, error_buf_size,
                                  "invalid import kind");
                    return false;
            }
            import->kind = kind;
            import->u.names.module_name = sub_module_name;
            import->u.names.field_name = field_name;
        }

#if WASM_ENABLE_LIBC_WASI != 0
        import = module->import_functions;
        for (i = 0; i < module->import_function_count; i++, import++) {
            if (wasm_name_is(import->u.names.module_name, "wasi_unstable")
                || wasm_name_is(import->u.names.module_name,
                                "wasi_snapshot_preview1")) {
                module->import_wasi_api = true;
                break;
            }
        }
#endif
    }

    if (p != p_end) {
        set_error_buf(error_buf, error_buf_size, "section size mismatch");
        return false;
    }

    LOG_VERBOSE("Load import section success.\n");
    (void)u8;
    (void)u32;
    (void)type_index;
    return true;
fail:
    return false;
}

#if WASM_ENABLE_GC != 0
/* Whether a value of the type is an object the GC must follow */
static bool
is_gc_traced_type(uint8 type)
{
    return wasm_is_type_reftype(type) && !wasm_is_reftype_i31ref(type);
}

/* Make func->local_ref_marks: one mark per cell of the params and locals, or
   NULL when none of them holds a reference */
static bool
create_local_ref_marks(WASMFunction *func, char *error_buf,
                       uint32 error_buf_size)
{
    WASMFuncType *func_type = func->func_type;
    uint32 count = func_type->param_count + func->local_count;
    uint32 i, cell;
    uint8 *marks = NULL, type;

    for (i = 0; i < count; i++) {
        type = i < func_type->param_count
                   ? func_type->types[i]
                   : func->local_types[i - func_type->param_count];
        if (!is_gc_traced_type(type))
            continue;
        if (!marks
            && !(marks = loader_malloc((uint64)func->param_cell_num
                                           + func->local_cell_num,
                                       error_buf, error_buf_size)))
            return false;
        cell = func->local_offsets[i];
        marks[cell] = 1;
#if UINTPTR_MAX == UINT64_MAX
        marks[cell + 1] = 1;
#endif
    }
    func->local_ref_marks = marks;
    return true;
}
#endif

static bool
init_function_local_offsets(WASMFunction *func, char *error_buf,
                            uint32 error_buf_size)
{
    uint64 total_size =
        sizeof(uint16)
        * ((uint64)func->func_type->param_count + func->local_count);

    /*
     * Only allocate memory when total_size is not 0,
     * or the return value of malloc(0) might be NULL on some platforms,
     * which causes wasm loader return false.
     */
    if (total_size > 0
        && !(func->local_offsets =
                 loader_malloc(total_size, error_buf, error_buf_size))) {
        return false;
    }

    wasm_loader_place_locals(func, true);
    return true;
}

static bool
load_function_section(const uint8 *buf, const uint8 *buf_end,
                      const uint8 *buf_code, const uint8 *buf_code_end,
                      WASMModule *module, char *error_buf,
                      uint32 error_buf_size)
{
    const uint8 *p = buf, *p_end = buf_end;
    const uint8 *p_code = buf_code, *p_code_end, *p_code_save;
    uint32 func_count;
    uint64 total_size;
    uint32 code_count = 0, code_size, type_index, i, j, k, local_type_index;
    uint32 local_count, local_set_count, sub_local_count, local_cell_num;
    uint8 type;
    WASMFunction *func;
#if WASM_ENABLE_GC != 0
    bool need_ref_type_map;
    WASMRefType ref_type;
    uint32 ref_type_map_count = 0, t = 0, type_index_org;
#endif

    read_leb_uint32(p, p_end, func_count);

    if (buf_code)
        read_leb_uint32(p_code, buf_code_end, code_count);

    if (func_count != code_count) {
        set_error_buf(error_buf, error_buf_size,
                      "function and code section have inconsistent lengths or "
                      "unexpected end");
        return false;
    }

    CHECK_COUNT(p, p_end, func_count);

    if (is_indices_overflow(module->import_function_count, func_count,
                            error_buf, error_buf_size))
        return false;

    if (func_count) {
        module->function_count = func_count;
        total_size = sizeof(WASMFunction *) * (uint64)func_count;
        if (!(module->functions =
                  loader_malloc(total_size, error_buf, error_buf_size))) {
            return false;
        }

        for (i = 0; i < func_count; i++) {
            /* Resolve function type */
            read_leb_uint32(p, p_end, type_index);

            if (!check_function_type(module, type_index, error_buf,
                                     error_buf_size)) {
                return false;
            }

#if WASM_ENABLE_GC != 0
            type_index_org = type_index;
#endif

            read_leb_uint32(p_code, buf_code_end, code_size);
            if (code_size == 0 || p_code + code_size > buf_code_end) {
                set_error_buf(error_buf, error_buf_size,
                              "invalid function code size");
                return false;
            }

            /* Resolve local set count */
            p_code_end = p_code + code_size;
#if WASM_ENABLE_BRANCH_HINTS != 0
            uint8 *p_body_start = (uint8 *)p_code;
#endif
            local_count = 0;
            read_leb_uint32(p_code, buf_code_end, local_set_count);
            p_code_save = p_code;

#if WASM_ENABLE_GC != 0
            ref_type_map_count = 0;
#endif

            /* Calculate total local count */
            for (j = 0; j < local_set_count; j++) {
                read_leb_uint32(p_code, buf_code_end, sub_local_count);
                if (sub_local_count > UINT32_MAX - local_count) {
                    set_error_buf(error_buf, error_buf_size, "too many locals");
                    return false;
                }
#if WASM_ENABLE_GC == 0
                CHECK_BUF(p_code, buf_code_end, 1);
                /* 0x7F/0x7E/0x7D/0x7C */
                type = read_uint8(p_code);
                local_count += sub_local_count;
#else
                if (!resolve_value_type(&p_code, buf_code_end, module,
                                        module->type_count, &need_ref_type_map,
                                        &ref_type, false, error_buf,
                                        error_buf_size)) {
                    return false;
                }
                local_count += sub_local_count;
                if (need_ref_type_map)
                    ref_type_map_count += sub_local_count;
#endif
            }

            /* Each local takes a cell or more. Checked before the room for them
               is allocated, as their count is not bound by the bytes. */
            if (local_count > UINT16_MAX) {
                set_error_buf(error_buf, error_buf_size,
                              "local count too large");
                return false;
            }

            /* Code size in code entry can't be smaller than size of vec(locals)
             * + expr(at least 1 for opcode end). And expressions are encoded by
             * their instruction sequence terminated with an explicit 0x0B
             * opcode for end. */
            if (p_code_end <= p_code || *(p_code_end - 1) != WASM_OP_END) {
                set_error_buf(
                    error_buf, error_buf_size,
                    "section size mismatch: function body END opcode expected");
                return false;
            }

            /* Alloc memory, layout: function structure + local types */
            code_size = (uint32)(p_code_end - p_code);

            total_size = sizeof(WASMFunction) + (uint64)local_count;
            if (!(func = module->functions[i] =
                      loader_malloc(total_size, error_buf, error_buf_size))) {
                return false;
            }
#if WASM_ENABLE_GC != 0
            if (ref_type_map_count > 0) {
                total_size =
                    sizeof(WASMRefTypeMap) * (uint64)ref_type_map_count;
                if (!(func->local_ref_type_maps = loader_malloc(
                          total_size, error_buf, error_buf_size))) {
                    return false;
                }
                func->local_ref_type_map_count = ref_type_map_count;
            }
#endif

            /* Set function type, local count, code size and code body */
            func->func_type = (WASMFuncType *)module->types[type_index];
            func->local_count = local_count;
            if (local_count > 0)
                func->local_types = (uint8 *)func + sizeof(WASMFunction);
            func->code_size = code_size;
#if WASM_ENABLE_BRANCH_HINTS != 0
            func->code_body_begin = p_body_start;
#endif
            /*
             * we shall make a copy of code body [p_code, p_code + code_size]
             * when we are worrying about inappropriate releasing behaviour.
             * all code bodies are actually in a buffer which user allocates in
             * their embedding environment and we don't have power over them.
             * it will be like:
             * code_body_cp = malloc(code_size);
             * memcpy(code_body_cp, p_code, code_size);
             * func->code = code_body_cp;
             */
            func->code = (uint8 *)p_code;
#if WASM_ENABLE_GC != 0
            func->type_idx = type_index_org;
#endif

#if WASM_ENABLE_GC != 0
            t = 0;
#endif

            /* Load each local type */
            p_code = p_code_save;
            local_type_index = 0;
            for (j = 0; j < local_set_count; j++) {
                read_leb_uint32(p_code, buf_code_end, sub_local_count);
                /* Note: sub_local_count is allowed to be 0 */
                if (local_type_index > UINT32_MAX - sub_local_count
                    || local_type_index + sub_local_count > local_count) {
                    set_error_buf(error_buf, error_buf_size,
                                  "invalid local count");
                    return false;
                }
#if WASM_ENABLE_GC == 0
                CHECK_BUF(p_code, buf_code_end, 1);
                /* 0x7F/0x7E/0x7D/0x7C */
                type = read_uint8(p_code);
                if (!is_valid_value_type_for_interpreter(type)) {
                    if (type == VALUE_TYPE_V128)
                        set_error_buf(error_buf, error_buf_size,
                                      "v128 value type requires simd feature");
                    else if (type == VALUE_TYPE_FUNCREF
                             || type == VALUE_TYPE_EXTERNREF)
                        set_error_buf(error_buf, error_buf_size,
                                      "ref value type requires "
                                      "reference types feature");
                    else
                        set_error_buf_v(error_buf, error_buf_size,
                                        "invalid local type 0x%02X", type);
                    return false;
                }
#else
                if (!resolve_value_type(&p_code, buf_code_end, module,
                                        module->type_count, &need_ref_type_map,
                                        &ref_type, false, error_buf,
                                        error_buf_size)) {
                    return false;
                }
                if (need_ref_type_map) {
                    WASMRefType *ref_type_tmp;
                    if (!(ref_type_tmp = reftype_set_insert(
                              module, &ref_type, error_buf, error_buf_size))) {
                        return false;
                    }
                    for (k = 0; k < sub_local_count; k++) {
                        func->local_ref_type_maps[t + k].ref_type =
                            ref_type_tmp;
                        func->local_ref_type_maps[t + k].index =
                            local_type_index + k;
                    }
                    t += sub_local_count;
                }
                type = ref_type.ref_type;
#endif
                for (k = 0; k < sub_local_count; k++) {
                    func->local_types[local_type_index++] = type;
                }
            }

            bh_assert(local_type_index == func->local_count);
#if WASM_ENABLE_GC != 0
            bh_assert(t == func->local_ref_type_map_count);
#if TRACE_WASM_LOADER != 0
            os_printf("func %u, local types: [", i);
            k = 0;
            for (j = 0; j < func->local_count; j++) {
                WASMRefType *ref_type_tmp = NULL;
                if (wasm_is_type_multi_byte_type(func->local_types[j])) {
                    bh_assert(j == func->local_ref_type_maps[k].index);
                    ref_type_tmp = func->local_ref_type_maps[k++].ref_type;
                }
                wasm_dump_value_type(func->local_types[j], ref_type_tmp);
                if (j < func->local_count - 1)
                    os_printf(" ");
            }
            os_printf("]\n");
#endif
#endif

            func->param_cell_num = func->func_type->param_cell_num;
            func->ret_cell_num = func->func_type->ret_cell_num;
#if WASM_ENABLE_FAST_INTERP != 0
            func->param_shape = wasm_get_param_shape(
                func->func_type->types, func->func_type->param_count);
#endif
            local_cell_num =
                wasm_get_cell_num(func->local_types, func->local_count);

            /* the offsets of the locals, after the params, have 16 bits */
            if (local_cell_num > UINT16_MAX
                || func->param_cell_num + local_cell_num > UINT16_MAX) {
                set_error_buf(error_buf, error_buf_size,
                              "local count too large");
                return false;
            }

            func->local_cell_num = (uint16)local_cell_num;

            if (!init_function_local_offsets(func, error_buf, error_buf_size))
                return false;

#if WASM_ENABLE_GC != 0 && WASM_ENABLE_FAST_INTERP == 0
            /* the fast interpreter makes them when it translates the code */
            if (!create_local_ref_marks(func, error_buf, error_buf_size))
                return false;
#endif

            p_code = p_code_end;
        }
    }

    if (p != p_end) {
        set_error_buf(error_buf, error_buf_size, "section size mismatch");
        return false;
    }

    LOG_VERBOSE("Load function section success.\n");
    return true;
fail:
    return false;
}

static bool
load_table_section(const uint8 *buf, const uint8 *buf_end, WASMModule *module,
                   char *error_buf, uint32 error_buf_size)
{
    const uint8 *p = buf, *p_end = buf_end;
    uint32 table_count, i;
    uint64 total_size;
    WASMTable *table;

    read_leb_uint32(p, p_end, table_count);
    CHECK_COUNT(p, p_end, table_count);
    if (module->import_table_count + table_count > 1) {
#if WASM_ENABLE_REF_TYPES == 0 && WASM_ENABLE_GC == 0
        /* a total of one table is allowed */
        set_error_buf(error_buf, error_buf_size, "multiple tables");
        return false;
#endif
    }

    if (table_count) {
        module->table_count = table_count;
        total_size = sizeof(WASMTable) * (uint64)table_count;
        if (!(module->tables =
                  loader_malloc(total_size, error_buf, error_buf_size))) {
            return false;
        }

        /* load each table */
        table = module->tables;
        for (i = 0; i < table_count; i++, table++) {
#if WASM_ENABLE_GC != 0
            uint8 flag;
            bool has_init = false;

            CHECK_BUF(p, p_end, 1);
            flag = read_uint8(p);

            if (flag == TABLE_INIT_EXPR_FLAG) {
                CHECK_BUF(p, p_end, 1);
                flag = read_uint8(p);

                if (flag != 0x00) {
                    set_error_buf(error_buf, error_buf_size,
                                  "invalid leading bytes for table");
                    return false;
                }
                has_init = true;
            }
            else {
                p--;
            }
#endif /* end of WASM_ENABLE_GC != 0 */

            if (!load_table(&p, p_end, module, table, error_buf,
                            error_buf_size))
                return false;

#if WASM_ENABLE_GC != 0
            if (has_init) {
                if (!load_init_expr(module, &p, p_end, &table->init_expr,
                                    table->table_type.elem_type,
                                    table->table_type.elem_ref_type, error_buf,
                                    error_buf_size))
                    return false;
            }
            else {
                if (wasm_is_reftype_htref_non_nullable(
                        table->table_type.elem_type)) {
                    set_error_buf(
                        error_buf, error_buf_size,
                        "type mismatch: non-nullable table without init expr");
                    return false;
                }
            }
#endif /* end of WASM_ENABLE_GC != 0 */
        }
    }

    if (p != p_end) {
        set_error_buf(error_buf, error_buf_size, "section size mismatch");
        return false;
    }

    LOG_VERBOSE("Load table section success.\n");
    return true;
fail:
    return false;
}

static bool
load_memory_section(const uint8 *buf, const uint8 *buf_end, WASMModule *module,
                    char *error_buf, uint32 error_buf_size)
{
    const uint8 *p = buf, *p_end = buf_end;
    uint32 memory_count, i;
    uint64 total_size;
    WASMMemory *memory;

    read_leb_uint32(p, p_end, memory_count);
    CHECK_COUNT(p, p_end, memory_count);

#if WASM_ENABLE_MULTI_MEMORY == 0
    /* a total of one memory is allowed */
    if (module->import_memory_count + memory_count > 1) {
        set_error_buf(error_buf, error_buf_size, "multiple memories");
        return false;
    }
#endif

    if (memory_count) {
        module->memory_count = memory_count;
        total_size = sizeof(WASMMemory) * (uint64)memory_count;
        if (!(module->memories =
                  loader_malloc(total_size, error_buf, error_buf_size))) {
            return false;
        }

        /* load each memory */
        memory = module->memories;
        for (i = 0; i < memory_count; i++, memory++)
            if (!load_memory(&p, p_end, memory, error_buf, error_buf_size))
                return false;
    }

    if (p != p_end) {
        set_error_buf(error_buf, error_buf_size, "section size mismatch");
        return false;
    }

    LOG_VERBOSE("Load memory section success.\n");
    return true;
fail:
    return false;
}

static bool
load_global_section(const uint8 *buf, const uint8 *buf_end, WASMModule *module,
                    char *error_buf, uint32 error_buf_size)
{
    const uint8 *p = buf, *p_end = buf_end;
    uint32 global_count, i;
    uint64 total_size;
    WASMGlobal *global;
    uint8 mutable;
#if WASM_ENABLE_GC != 0
    bool need_ref_type_map;
    WASMRefType ref_type;
#endif

    read_leb_uint32(p, p_end, global_count);
    CHECK_COUNT(p, p_end, global_count);
    if (is_indices_overflow(module->import_global_count, global_count,
                            error_buf, error_buf_size))
        return false;

    module->global_count = 0;
    if (global_count) {
        total_size = sizeof(WASMGlobal) * (uint64)global_count;
        if (!(module->globals =
                  loader_malloc(total_size, error_buf, error_buf_size))) {
            return false;
        }

        global = module->globals;

        for (i = 0; i < global_count; i++, global++) {
#if WASM_ENABLE_GC == 0
            CHECK_BUF(p, p_end, 2);
            /* global type */
            global->type.val_type = read_uint8(p);
            if (!is_valid_value_type_for_interpreter(global->type.val_type)) {
                set_error_buf(error_buf, error_buf_size, "type mismatch");
                return false;
            }
            mutable = read_uint8(p);
#else
            if (!resolve_value_type(&p, p_end, module, module->type_count,
                                    &need_ref_type_map, &ref_type, false,
                                    error_buf, error_buf_size)) {
                return false;
            }
            global->type.val_type = ref_type.ref_type;
            CHECK_BUF(p, p_end, 1);
            mutable = read_uint8(p);
#endif /* end of WASM_ENABLE_GC */

            if (!check_mutability(mutable, error_buf, error_buf_size)) {
                return false;
            }
            global->type.is_mutable = mutable ? true : false;

            /* initialize expression */
            if (!load_init_expr(module, &p, p_end, &(global->init_expr),
                                global->type.val_type,
#if WASM_ENABLE_GC == 0
                                NULL,
#else
                                &ref_type,
#endif
                                error_buf, error_buf_size))
                return false;
            /* Count the global now: a load that fails below frees the data
               of its expression with the module */
            module->global_count++;

#if WASM_ENABLE_GC != 0
            /* The subtype check below reads global->ref_type */
            if (need_ref_type_map) {
                if (!(global->ref_type = reftype_set_insert(
                          module, &ref_type, error_buf, error_buf_size))) {
                    return false;
                }
            }

            if (global->init_expr.init_expr_type == INIT_EXPR_TYPE_GET_GLOBAL) {
                uint8 global_type;
                WASMRefType *global_ref_type;
                uint32 global_idx = global->init_expr.u.unary.v.global_index;

                if (global->init_expr.u.unary.v.global_index
                    >= module->import_global_count + i) {
                    set_error_buf(error_buf, error_buf_size, "unknown global");
                    return false;
                }

                if (global_idx < module->import_global_count) {
                    global_type = module->import_globals[global_idx]
                                      .u.global.type.val_type;
                    global_ref_type =
                        module->import_globals[global_idx].u.global.ref_type;
                }
                else {
                    global_type =
                        module
                            ->globals[global_idx - module->import_global_count]
                            .type.val_type;
                    global_ref_type =
                        module
                            ->globals[global_idx - module->import_global_count]
                            .ref_type;
                }
                if (!wasm_reftype_is_subtype_of(
                        global_type, global_ref_type, global->type.val_type,
                        global->ref_type, module->types, module->type_count)) {
                    set_error_buf(error_buf, error_buf_size, "type mismatch");
                    return false;
                }
            }
#if TRACE_WASM_LOADER != 0
            os_printf("global type: ");
            wasm_dump_value_type(global->type, global->ref_type);
            os_printf("\n");
#endif
#endif
        }
        bh_assert(module->global_count == global_count);
    }

    if (p != p_end) {
        set_error_buf(error_buf, error_buf_size, "section size mismatch");
        return false;
    }

    LOG_VERBOSE("Load global section success.\n");
    return true;
fail:
    return false;
}

static bool
check_duplicate_exports(WASMModule *module, char *error_buf,
                        uint32 error_buf_size)
{
    uint32 i;
    bool result = false;
    WASMName names_buf[32], *names = names_buf;

    if (module->export_count > 32) {
        names = loader_malloc(module->export_count * sizeof(WASMName),
                              error_buf, error_buf_size);
        if (!names) {
            return result;
        }
    }

    for (i = 0; i < module->export_count; i++) {
        names[i] = module->exports[i].name;
    }

    qsort(names, module->export_count, sizeof(WASMName), cmp_export_name);

    for (i = 1; i < module->export_count; i++) {
        if (wasm_name_equal(names[i], names[i - 1])) {
            set_error_buf(error_buf, error_buf_size, "duplicate export name");
            goto cleanup;
        }
    }

    result = true;
cleanup:
    if (module->export_count > 32) {
        wasm_runtime_free(names);
    }
    return result;
}

static bool
load_export_section(const uint8 *buf, const uint8 *buf_end, WASMModule *module,
                    bool is_load_from_file_buf, char *error_buf,
                    uint32 error_buf_size)
{
    const uint8 *p = buf, *p_end = buf_end;
    uint32 export_count, i, index;
    uint64 total_size;
    uint32 str_len;
    WASMExport *export;

    read_leb_uint32(p, p_end, export_count);
    CHECK_COUNT(p, p_end, export_count);

    if (export_count) {
        module->export_count = export_count;
        total_size = sizeof(WASMExport) * (uint64)export_count;
        if (!(module->exports =
                  loader_malloc(total_size, error_buf, error_buf_size))) {
            return false;
        }

        export = module->exports;
        for (i = 0; i < export_count; i++, export ++) {
            if (p == p_end) {
                /* export section with inconsistent count:
                   n export declared, but less than n given */
                set_error_buf(error_buf, error_buf_size,
                              "length out of bounds");
                return false;
            }
            read_leb_uint32(p, p_end, str_len);
            CHECK_BUF(p, p_end, str_len);

            if (!read_name(p, str_len, module, is_load_from_file_buf,
                           &export->name, error_buf, error_buf_size)) {
                return false;
            }

            p += str_len;
            CHECK_BUF(p, p_end, 1);
            export->kind = read_uint8(p);
            read_leb_uint32(p, p_end, index);
            export->index = index;

            switch (export->kind) {
                /* function index */
                case EXPORT_KIND_FUNC:
                    if (index >= module->function_count
                                     + module->import_function_count) {
                        set_error_buf(error_buf, error_buf_size,
                                      "unknown function");
                        return false;
                    }
                    declare_func_ref(module, index);
#if WASM_ENABLE_SIMD != 0
#if WASM_ENABLE_FAST_INTERP != 0
                    /* TODO: check func type, if it has v128 param or result,
                             report error */
#endif
#endif
                    break;
                /* table index */
                case EXPORT_KIND_TABLE:
                    if (index
                        >= module->table_count + module->import_table_count) {
                        set_error_buf(error_buf, error_buf_size,
                                      "unknown table");
                        return false;
                    }
                    break;
                /* memory index */
                case EXPORT_KIND_MEMORY:
                    if (index
                        >= module->memory_count + module->import_memory_count) {
                        set_error_buf(error_buf, error_buf_size,
                                      "unknown memory");
                        return false;
                    }
#if WASM_ENABLE_MULTI_MEMORY != 0
                    if (wasm_name_is(export->name, "memory"))
                        module->default_memory_index = index;
#endif
                    break;
#if WASM_ENABLE_TAGS != 0
                /* export tag */
                case EXPORT_KIND_TAG:
                    if (index >= module->tag_count + module->import_tag_count) {
                        set_error_buf(error_buf, error_buf_size, "unknown tag");
                        return false;
                    }
                    break;
#endif

                /* global index */
                case EXPORT_KIND_GLOBAL:
                    if (index
                        >= module->global_count + module->import_global_count) {
                        set_error_buf(error_buf, error_buf_size,
                                      "unknown global");
                        return false;
                    }
                    break;

                default:
                    set_error_buf(error_buf, error_buf_size,
                                  "invalid export kind");
                    return false;
            }
        }

        if (!check_duplicate_exports(module, error_buf, error_buf_size)) {
            return false;
        }
    }

    if (p != p_end) {
        set_error_buf(error_buf, error_buf_size, "section size mismatch");
        return false;
    }

    LOG_VERBOSE("Load export section success.\n");
    return true;
fail:
    return false;
}

static bool
check_table_index(const WASMModule *module, uint32 table_index, char *error_buf,
                  uint32 error_buf_size)
{
#if WASM_ENABLE_REF_TYPES == 0 && WASM_ENABLE_GC == 0
    if (table_index != 0) {
        set_error_buf(
            error_buf, error_buf_size,
            "zero byte expected. The module uses reference types feature "
            "which is disabled in the runtime.");
        return false;
    }
#endif

    if (table_index >= module->import_table_count + module->table_count) {
        set_error_buf_v(error_buf, error_buf_size, "unknown table %d",
                        table_index);
        return false;
    }
    return true;
}

static bool
load_table_index(const uint8 **p_buf, const uint8 *buf_end, WASMModule *module,
                 uint32 *p_table_index, char *error_buf, uint32 error_buf_size)
{
    const uint8 *p = *p_buf, *p_end = buf_end;
    uint32 table_index;

    read_leb_uint32(p, p_end, table_index);
    if (!check_table_index(module, table_index, error_buf, error_buf_size)) {
        return false;
    }

    *p_table_index = table_index;
    *p_buf = p;
    return true;
fail:
    return false;
}

/* The elements of the segment must go in its table */
static bool
check_table_elem_type(WASMModule *module, const WASMTableSeg *table_segment,
                      char *error_buf, uint32 error_buf_size)
{
    uint32 table_index = table_segment->table_index;
    const WASMTableType *table_type =
        table_index < module->import_table_count
            ? &module->import_tables[table_index].u.table.table_type
            : &module->tables[table_index - module->import_table_count]
                   .table_type;

#if WASM_ENABLE_GC != 0
    if (wasm_reftype_is_subtype_of(
            (uint8)table_segment->elem_type, table_segment->elem_ref_type,
            table_type->elem_type, table_type->elem_ref_type, module->types,
            module->type_count))
        return true;
#else
    if (table_type->elem_type == table_segment->elem_type)
        return true;
#endif

    set_error_buf(error_buf, error_buf_size, "type mismatch");
    return false;
}

#if WASM_ENABLE_GC != 0
/* Set the type (ref func), which is the one of a segment of function indexes */
static bool
set_elem_type_ref_func(WASMModule *module, uint32 *p_elem_type,
                       WASMRefType **p_elem_ref_type, char *error_buf,
                       uint32 error_buf_size)
{
    WASMRefType elem_ref_type = { 0 };

    *p_elem_type = REF_TYPE_HT_NON_NULLABLE;
    wasm_set_refheaptype_common(&elem_ref_type.ref_ht_common, false,
                                HEAP_TYPE_FUNC);
    *p_elem_ref_type =
        reftype_set_insert(module, &elem_ref_type, error_buf, error_buf_size);
    return *p_elem_ref_type != NULL;
}
#endif

#if WASM_ENABLE_REF_TYPES != 0 || WASM_ENABLE_GC != 0
static bool
load_elem_type(WASMModule *module, const uint8 **p_buf, const uint8 *buf_end,
               uint32 *p_elem_type,
#if WASM_ENABLE_GC != 0
               WASMRefType **p_elem_ref_type,
#endif
               bool elemkind_zero, char *error_buf, uint32 error_buf_size)
{
    const uint8 *p = *p_buf, *p_end = buf_end;
    uint8 elem_type;
#if WASM_ENABLE_GC != 0
    WASMRefType elem_ref_type;
    bool need_ref_type_map;
#endif

    CHECK_BUF(p, p_end, 1);
    elem_type = read_uint8(p);
    if (elemkind_zero) {
        if (elem_type != 0) {
            set_error_buf(error_buf, error_buf_size,
                          "invalid reference type or unknown type");
            return false;
        }
        else {
            *p_buf = p;
#if WASM_ENABLE_GC != 0
            return set_elem_type_ref_func(module, p_elem_type, p_elem_ref_type,
                                          error_buf, error_buf_size);
#else
            *p_elem_type = VALUE_TYPE_FUNCREF;
            return true;
#endif
        }
    }

#if WASM_ENABLE_GC == 0
    if (elem_type != VALUE_TYPE_FUNCREF && elem_type != VALUE_TYPE_EXTERNREF) {
        set_error_buf(error_buf, error_buf_size,
                      "invalid reference type or unknown type");
        return false;
    }
    *p_elem_type = elem_type;
#else
    p--;
    if (!resolve_value_type((const uint8 **)&p, p_end, module,
                            module->type_count, &need_ref_type_map,
                            &elem_ref_type, false, error_buf, error_buf_size)) {
        return false;
    }
    if (!wasm_is_type_reftype(elem_ref_type.ref_type)) {
        set_error_buf(error_buf, error_buf_size,
                      "invalid reference type or unknown type");
        return false;
    }
    *p_elem_type = elem_ref_type.ref_type;
    if (need_ref_type_map) {
        if (!(*p_elem_ref_type = reftype_set_insert(
                  module, &elem_ref_type, error_buf, error_buf_size))) {
            return false;
        }
    }
#endif

    *p_buf = p;
    return true;
fail:
    return false;
}
#endif /* end of WASM_ENABLE_REF_TYPES != 0 || WASM_ENABLE_GC != 0 */

static bool
load_func_index_vec(const uint8 **p_buf, const uint8 *buf_end,
                    WASMModule *module, WASMTableSeg *table_segment,
                    char *error_buf, uint32 error_buf_size)
{
    const uint8 *p = *p_buf, *p_end = buf_end;
    uint32 function_count, function_index = 0, i;
    uint64 total_size;

    read_leb_uint32(p, p_end, function_count);
    CHECK_COUNT(p, p_end, function_count);
    table_segment->value_count = function_count;
    total_size = sizeof(InitializerExpression) * (uint64)function_count;
    if (total_size > 0
        && !(table_segment->init_values =
                 (InitializerExpression *)loader_malloc(total_size, error_buf,
                                                        error_buf_size))) {
        return false;
    }

    for (i = 0; i < function_count; i++) {
        InitializerExpression *init_expr = &table_segment->init_values[i];

        read_leb_uint32(p, p_end, function_index);
        if (!check_function_index(module, function_index, error_buf,
                                  error_buf_size)) {
            return false;
        }

        declare_func_ref(module, function_index);

        init_expr->init_expr_type = INIT_EXPR_TYPE_FUNCREF_CONST;
        init_expr->u.unary.v.ref_index = function_index;
    }

    *p_buf = p;
    return true;
fail:
    return false;
}

#if (WASM_ENABLE_GC != 0) || (WASM_ENABLE_REF_TYPES != 0)
static bool
load_init_expr_vec(const uint8 **p_buf, const uint8 *buf_end,
                   WASMModule *module, WASMTableSeg *table_segment,
                   char *error_buf, uint32 error_buf_size)
{
    const uint8 *p = *p_buf, *p_end = buf_end;
    uint32 ref_count, i;
    uint64 total_size;

    read_leb_uint32(p, p_end, ref_count);
    CHECK_COUNT(p, p_end, ref_count);
    table_segment->value_count = ref_count;
    total_size = sizeof(InitializerExpression) * (uint64)ref_count;
    if (total_size > 0
        && !(table_segment->init_values =
                 (InitializerExpression *)loader_malloc(total_size, error_buf,
                                                        error_buf_size))) {
        return false;
    }

    for (i = 0; i < ref_count; i++) {
        InitializerExpression *init_expr = &table_segment->init_values[i];

        if (!load_init_expr(module, &p, p_end, init_expr,
                            table_segment->elem_type,
#if WASM_ENABLE_GC == 0
                            NULL,
#else
                            table_segment->elem_ref_type,
#endif
                            error_buf, error_buf_size))
            return false;

        /* an item is a global.get, a ref.null, or one of the instructions that
           make or convert a reference, FUNCREF_CONST to I31_NEW_EXPR */
        bh_assert(
            (init_expr->init_expr_type == INIT_EXPR_TYPE_GET_GLOBAL)
            || (init_expr->init_expr_type == INIT_EXPR_TYPE_REFNULL_CONST)
            || (init_expr->init_expr_type >= INIT_EXPR_TYPE_FUNCREF_CONST
                && init_expr->init_expr_type <= INIT_EXPR_TYPE_I31_NEW_EXPR));
    }

    *p_buf = p;
    return true;
fail:
    return false;
}
#endif /* end of (WASM_ENABLE_GC != 0) || (WASM_ENABLE_REF_TYPES != 0) */

static bool
load_table_segment_section(const uint8 *buf, const uint8 *buf_end,
                           WASMModule *module, char *error_buf,
                           uint32 error_buf_size)
{
    const uint8 *p = buf, *p_end = buf_end;
    uint8 table_elem_idx_type;
    uint32 table_segment_count, i;
    uint64 total_size;
    WASMTableSeg *table_segment;

    read_leb_uint32(p, p_end, table_segment_count);
    CHECK_COUNT(p, p_end, table_segment_count);

    if (table_segment_count) {
        module->table_seg_count = table_segment_count;
        total_size = sizeof(WASMTableSeg) * (uint64)table_segment_count;
        if (!(module->table_segments =
                  loader_malloc(total_size, error_buf, error_buf_size))) {
            return false;
        }

        table_segment = module->table_segments;
        for (i = 0; i < table_segment_count; i++, table_segment++) {
            if (p >= p_end) {
                set_error_buf(error_buf, error_buf_size,
                              "invalid value type or "
                              "invalid elements segment kind");
                return false;
            }
            table_elem_idx_type = VALUE_TYPE_I32;

#if WASM_ENABLE_REF_TYPES != 0 || WASM_ENABLE_GC != 0
            read_leb_uint32(p, p_end, table_segment->mode);
            switch (table_segment->mode) {
                /* elemkind/elemtype + active */
                case 0:
                case 4:
                {
#if WASM_ENABLE_GC != 0
                    if (table_segment->mode == 0) {
                        /* vec(funcidx) */
                        if (!set_elem_type_ref_func(
                                module, &table_segment->elem_type,
                                &table_segment->elem_ref_type, error_buf,
                                error_buf_size))
                            return false;
                    }
                    else {
                        /* vec(expr), set elem type to funcref */
                        table_segment->elem_type = VALUE_TYPE_FUNCREF;
                    }
#else
                    table_segment->elem_type = VALUE_TYPE_FUNCREF;
#endif
                    table_segment->table_index = 0;

                    if (!check_table_index(module, table_segment->table_index,
                                           error_buf, error_buf_size))
                        return false;

#if WASM_ENABLE_MEMORY64 != 0
                    table_elem_idx_type =
                        is_table_64bit(module, table_segment->table_index)
                            ? VALUE_TYPE_I64
                            : VALUE_TYPE_I32;
#endif
                    if (!load_init_expr(module, &p, p_end,
                                        &table_segment->base_offset,
                                        table_elem_idx_type, NULL, error_buf,
                                        error_buf_size))
                        return false;

                    if (table_segment->mode == 0) {
                        /* vec(funcidx) */
                        if (!load_func_index_vec(&p, p_end, module,
                                                 table_segment, error_buf,
                                                 error_buf_size))
                            return false;
                    }
                    else {
                        /* vec(expr) */
                        if (!load_init_expr_vec(&p, p_end, module,
                                                table_segment, error_buf,
                                                error_buf_size))
                            return false;
                    }

                    if (!check_table_elem_type(module, table_segment, error_buf,
                                               error_buf_size))
                        return false;

                    break;
                }
                /* elemkind + passive/declarative */
                case 1:
                case 3:
                    if (!load_elem_type(module, &p, p_end,
                                        &table_segment->elem_type,
#if WASM_ENABLE_GC != 0
                                        &table_segment->elem_ref_type,
#endif
                                        true, error_buf, error_buf_size))
                        return false;
                    /* vec(funcidx) */
                    if (!load_func_index_vec(&p, p_end, module, table_segment,
                                             error_buf, error_buf_size))
                        return false;
                    break;
                /* elemkind/elemtype + table_idx + active */
                case 2:
                case 6:
                    if (!load_table_index(&p, p_end, module,
                                          &table_segment->table_index,
                                          error_buf, error_buf_size))
                        return false;
#if WASM_ENABLE_MEMORY64 != 0
                    table_elem_idx_type =
                        is_table_64bit(module, table_segment->table_index)
                            ? VALUE_TYPE_I64
                            : VALUE_TYPE_I32;
#endif
                    if (!load_init_expr(module, &p, p_end,
                                        &table_segment->base_offset,
                                        table_elem_idx_type, NULL, error_buf,
                                        error_buf_size))
                        return false;
                    if (!load_elem_type(module, &p, p_end,
                                        &table_segment->elem_type,
#if WASM_ENABLE_GC != 0
                                        &table_segment->elem_ref_type,
#endif
                                        table_segment->mode == 2 ? true : false,
                                        error_buf, error_buf_size))
                        return false;

                    if (table_segment->mode == 2) {
                        /* vec(funcidx) */
                        if (!load_func_index_vec(&p, p_end, module,
                                                 table_segment, error_buf,
                                                 error_buf_size))
                            return false;
                    }
                    else {
                        /* vec(expr) */
                        if (!load_init_expr_vec(&p, p_end, module,
                                                table_segment, error_buf,
                                                error_buf_size))
                            return false;
                    }

                    if (!check_table_elem_type(module, table_segment, error_buf,
                                               error_buf_size))
                        return false;

                    break;
                case 5:
                case 7:
                    if (!load_elem_type(module, &p, p_end,
                                        &table_segment->elem_type,
#if WASM_ENABLE_GC != 0
                                        &table_segment->elem_ref_type,
#endif
                                        false, error_buf, error_buf_size))
                        return false;
                    /* vec(expr) */
                    if (!load_init_expr_vec(&p, p_end, module, table_segment,
                                            error_buf, error_buf_size))
                        return false;
                    break;
                default:
                    set_error_buf(error_buf, error_buf_size,
                                  "unknown element segment kind");
                    return false;
            }
#else /* else of WASM_ENABLE_REF_TYPES != 0 || WASM_ENABLE_GC != 0 */
            /*
             * like:      00  41 05 0b               04 00 01 00 01
             * for: (elem 0   (offset (i32.const 5)) $f1 $f2 $f1 $f2)
             */
            if (!load_table_index(&p, p_end, module,
                                  &table_segment->table_index, error_buf,
                                  error_buf_size))
                return false;
#if WASM_ENABLE_MEMORY64 != 0
            table_elem_idx_type =
                is_table_64bit(module, table_segment->table_index)
                    ? VALUE_TYPE_I64
                    : VALUE_TYPE_I32;
#endif
            if (!load_init_expr(module, &p, p_end, &table_segment->base_offset,
                                table_elem_idx_type, NULL, error_buf,
                                error_buf_size))
                return false;
            if (!load_func_index_vec(&p, p_end, module, table_segment,
                                     error_buf, error_buf_size))
                return false;

            table_segment->elem_type = VALUE_TYPE_FUNCREF;

            if (!check_table_elem_type(module, table_segment, error_buf,
                                       error_buf_size))
                return false;
#endif /* end of WASM_ENABLE_REF_TYPES != 0 || WASM_ENABLE_GC != 0 */

#if WASM_ENABLE_MEMORY64 != 0
            if (table_elem_idx_type == VALUE_TYPE_I64
                && table_segment->base_offset.u.unary.v.u64 > UINT32_MAX) {
                set_error_buf(error_buf, error_buf_size,
                              "In table64, table base offset can't be "
                              "larger than UINT32_MAX");
                return false;
            }
#endif
        }
    }

    if (p != p_end) {
        set_error_buf(error_buf, error_buf_size, "section size mismatch");
        return false;
    }

    LOG_VERBOSE("Load table segment section success.\n");
    return true;
fail:
    return false;
}

#if WASM_ENABLE_BULK_MEMORY != 0
static bool
check_data_count_consistency(bool has_datacount_section, int datacount_len,
                             int data_seg_len, char *error_buf,
                             uint32 error_buf_size)
{
    if (has_datacount_section && datacount_len != data_seg_len) {
        set_error_buf(error_buf, error_buf_size,
                      "data count and data section have inconsistent lengths");
        return false;
    }
    return true;
}
#endif

static bool
load_data_segment_section(const uint8 *buf, const uint8 *buf_end,
                          WASMModule *module,
#if WASM_ENABLE_BULK_MEMORY != 0
                          bool has_datacount_section,
#endif
                          bool clone_data_seg, char *error_buf,
                          uint32 error_buf_size)
{
    const uint8 *p = buf, *p_end = buf_end;
    uint32 data_seg_count, i, mem_index, data_seg_len;
    uint64 total_size;
    WASMDataSeg *dataseg;
#if WASM_ENABLE_BULK_MEMORY != 0
    bool is_passive = false;
#endif

    read_leb_uint32(p, p_end, data_seg_count);
    CHECK_COUNT(p, p_end, data_seg_count);

#if WASM_ENABLE_BULK_MEMORY != 0
    if (!check_data_count_consistency(has_datacount_section,
                                      module->data_seg_count1, data_seg_count,
                                      error_buf, error_buf_size)) {
        return false;
    }
#endif

    if (data_seg_count) {
        module->data_seg_count = data_seg_count;
        total_size = sizeof(WASMDataSeg *) * (uint64)data_seg_count;
        if (!(module->data_segments =
                  loader_malloc(total_size, error_buf, error_buf_size))) {
            return false;
        }

        for (i = 0; i < data_seg_count; i++) {
            read_leb_uint32(p, p_end, mem_index);
#if WASM_ENABLE_BULK_MEMORY != 0
            is_passive = false;
            switch (mem_index) {
                case 0x01:
                    is_passive = true;
                    break;
                case 0x00:
                    /* no memory index: the memory is 0 */
                    goto check_mem_index;
                case 0x02:
                    /* read following memory index */
                    read_leb_uint32(p, p_end, mem_index);
                check_mem_index:
                    if (mem_index
                        >= module->import_memory_count + module->memory_count) {
                        set_error_buf_v(error_buf, error_buf_size,
                                        "unknown memory %d", mem_index);
                        return false;
                    }
                    break;
                default:
                    set_error_buf(error_buf, error_buf_size, "unknown memory");
                    return false;
            }
#else
            if (mem_index
                >= module->import_memory_count + module->memory_count) {
                set_error_buf_v(error_buf, error_buf_size, "unknown memory %d",
                                mem_index);
                return false;
            }
#endif /* WASM_ENABLE_BULK_MEMORY */

            /* the segment is in the module before its offset is read, so the
               unload frees the offset whatever fails after it */
            if (!(dataseg = module->data_segments[i] = loader_malloc(
                      sizeof(WASMDataSeg), error_buf, error_buf_size))) {
                return false;
            }

#if WASM_ENABLE_BULK_MEMORY != 0
            dataseg->is_passive = is_passive;
            if (!is_passive)
#endif
            {
                uint8 mem_offset_type = VALUE_TYPE_I32;
#if WASM_ENABLE_MEMORY64 != 0
                /* This memory_flag is from memory instead of data segment */
                uint8 memory_flag;
                if (mem_index < module->import_memory_count) {
                    memory_flag = module->import_memories[mem_index]
                                      .u.memory.mem_type.flags;
                }
                else {
                    memory_flag =
                        module
                            ->memories[mem_index - module->import_memory_count]
                            .flags;
                }
                mem_offset_type = memory_flag & MEMORY64_FLAG ? VALUE_TYPE_I64
                                                              : VALUE_TYPE_I32;
#endif

                dataseg->memory_index = mem_index;
                if (!load_init_expr(module, &p, p_end, &dataseg->base_offset,
                                    mem_offset_type, NULL, error_buf,
                                    error_buf_size))
                    return false;
            }

            read_leb_uint32(p, p_end, data_seg_len);

            dataseg->data_length = data_seg_len;
            CHECK_BUF(p, p_end, data_seg_len);
            if (clone_data_seg) {
                if (!(dataseg->data = loader_malloc(
                          dataseg->data_length, error_buf, error_buf_size))) {
                    return false;
                }

                bh_memcpy_s(dataseg->data, dataseg->data_length, p,
                            data_seg_len);
            }
            else {
                dataseg->data = (uint8 *)p;
            }
            dataseg->is_data_cloned = clone_data_seg;
            p += data_seg_len;
        }
    }

    if (p != p_end) {
        set_error_buf(error_buf, error_buf_size, "section size mismatch");
        return false;
    }

    LOG_VERBOSE("Load data segment section success.\n");
    return true;
fail:
    return false;
}

#if WASM_ENABLE_BULK_MEMORY != 0
static bool
load_datacount_section(const uint8 *buf, const uint8 *buf_end,
                       WASMModule *module, char *error_buf,
                       uint32 error_buf_size)
{
    const uint8 *p = buf, *p_end = buf_end;
    uint32 data_seg_count1 = 0;

    read_leb_uint32(p, p_end, data_seg_count1);
    module->data_seg_count1 = data_seg_count1;

    if (p != p_end) {
        set_error_buf(error_buf, error_buf_size, "section size mismatch");
        return false;
    }

    LOG_VERBOSE("Load datacount section success.\n");
    return true;
fail:
    return false;
}
#endif

#if WASM_ENABLE_TAGS != 0
static bool
load_tag_section(const uint8 *buf, const uint8 *buf_end, const uint8 *buf_code,
                 const uint8 *buf_code_end, WASMModule *module, char *error_buf,
                 uint32 error_buf_size)
{
    (void)buf_code;
    (void)buf_code_end;

    const uint8 *p = buf, *p_end = buf_end;
    size_t total_size = 0;
    /* number of tags defined in the section */
    uint32 section_tag_count = 0;
    uint8 tag_attribute;
    uint32 tag_type;
    WASMTag *tag = NULL;

    /* get tag count */
    read_leb_uint32(p, p_end, section_tag_count);
    CHECK_COUNT(p, p_end, section_tag_count);
    if (is_indices_overflow(module->import_tag_count, section_tag_count,
                            error_buf, error_buf_size))
        return false;

    module->tag_count = section_tag_count;

    if (section_tag_count) {
        total_size = sizeof(WASMTag *) * module->tag_count;
        if (!(module->tags =
                  loader_malloc(total_size, error_buf, error_buf_size))) {
            return false;
        }
        /* load each tag, imported tags precede the tags */
        uint32 tag_index;
        for (tag_index = 0; tag_index < section_tag_count; tag_index++) {

            /* get the one byte attribute */
            CHECK_BUF(p, p_end, 1);
            tag_attribute = read_uint8(p);
            if (tag_attribute != 0) {
                set_error_buf(error_buf, error_buf_size,
                              "unknown tag attribute");
                goto fail;
            }

            /* get type */
            read_leb_uint32(p, p_end, tag_type);
            /* compare against module->types */
            if (!check_function_type(module, tag_type, error_buf,
                                     error_buf_size)) {
                return false;
            }

            /* get return type (must be 0) */
            /* check, that the type of the referred tag returns void */
            WASMFuncType *func_type = (WASMFuncType *)module->types[tag_type];
            if (func_type->result_count != 0) {
                set_error_buf(error_buf, error_buf_size,
                              "non-empty tag result type");

                goto fail;
            }

            if (!(tag = module->tags[tag_index] = loader_malloc(
                      sizeof(WASMTag), error_buf, error_buf_size))) {
                return false;
            }

            /* store to module tag declarations */
            tag->attribute = tag_attribute;
            tag->type = tag_type;
            tag->tag_type = func_type;
        }
    }

    if (p != p_end) {
        set_error_buf(error_buf, error_buf_size, "section size mismatch");
        return false;
    }

    LOG_VERBOSE("Load tag section success.\n");
    return true;
fail:
    return false;
}
#endif /* end of WASM_ENABLE_TAGS != 0 */

static bool
load_code_section(const uint8 *buf, const uint8 *buf_end, const uint8 *buf_func,
                  const uint8 *buf_func_end, WASMModule *module,
                  char *error_buf, uint32 error_buf_size)
{
    const uint8 *p = buf, *p_end = buf_end;
    const uint8 *p_func = buf_func;
    uint32 func_count = 0, code_count;

    /* code has been loaded in function section, so pass it here, just check
     * whether function and code section have inconsistent lengths */
    read_leb_uint32(p, p_end, code_count);

    if (buf_func)
        read_leb_uint32(p_func, buf_func_end, func_count);

    if (func_count != code_count) {
        set_error_buf(error_buf, error_buf_size,
                      "function and code section have inconsistent lengths");
        return false;
    }

    /* the end of load_from_sections checks the bytes after the last body */
    if (code_count == 0 && p != p_end) {
        set_error_buf(error_buf, error_buf_size, "section size mismatch");
        return false;
    }

    LOG_VERBOSE("Load code segment section success.\n");
    (void)module;
    return true;
fail:
    return false;
}

static bool
load_start_section(const uint8 *buf, const uint8 *buf_end, WASMModule *module,
                   char *error_buf, uint32 error_buf_size)
{
    const uint8 *p = buf, *p_end = buf_end;
    WASMFuncType *type;
    uint32 start_function;

    read_leb_uint32(p, p_end, start_function);

    if (start_function
        >= module->function_count + module->import_function_count) {
        set_error_buf(error_buf, error_buf_size, "unknown function");
        return false;
    }

    if (start_function < module->import_function_count)
        type = module->import_functions[start_function].u.function.func_type;
    else
        type = module->functions[start_function - module->import_function_count]
                   ->func_type;
    if (type->param_count != 0 || type->result_count != 0) {
        set_error_buf(error_buf, error_buf_size, "invalid start function");
        return false;
    }

    module->start_function = start_function;

    if (p != p_end) {
        set_error_buf(error_buf, error_buf_size, "section size mismatch");
        return false;
    }

    LOG_VERBOSE("Load start section success.\n");
    return true;
fail:
    return false;
}

#if WASM_ENABLE_STRINGREF != 0
static bool
load_stringref_section(const uint8 *buf, const uint8 *buf_end,
                       WASMModule *module, bool is_load_from_file_buf,
                       char *error_buf, uint32 error_buf_size)
{
    const uint8 *p = buf, *p_end = buf_end;
    uint32 deferred_count, immediate_count, string_length, i;
    uint64 total_size;

    read_leb_uint32(p, p_end, deferred_count);
    read_leb_uint32(p, p_end, immediate_count);

    /* proposal set deferred_count for future extension */
    if (deferred_count != 0) {
        set_error_buf(error_buf, error_buf_size,
                      "deferred string literals are not supported");
        goto fail;
    }

    CHECK_COUNT(p, p_end, immediate_count);

    if (immediate_count > 0) {
        total_size = sizeof(char *) * (uint64)immediate_count;
        if (!(module->string_literal_ptrs =
                  loader_malloc(total_size, error_buf, error_buf_size))) {
            goto fail;
        }
        module->string_literal_count = immediate_count;

        total_size = sizeof(uint32) * (uint64)immediate_count;
        if (!(module->string_literal_lengths =
                  loader_malloc(total_size, error_buf, error_buf_size))) {
            goto fail;
        }

        for (i = 0; i < immediate_count; i++) {
            read_leb_uint32(p, p_end, string_length);

            CHECK_BUF(p, p_end, string_length);
            module->string_literal_ptrs[i] = p;
            module->string_literal_lengths[i] = string_length;
            p += string_length;
        }
    }

    if (p != p_end) {
        set_error_buf(error_buf, error_buf_size, "section size mismatch");
        goto fail;
    }

    LOG_VERBOSE("Load stringref section success.\n");
    return true;

fail:
    return false;
}
#endif /* end of WASM_ENABLE_STRINGREF != 0 */

#if WASM_ENABLE_CUSTOM_NAME_SECTION != 0
static bool
handle_name_section(const uint8 *buf, const uint8 *buf_end, WASMModule *module,
                    bool is_load_from_file_buf, char *error_buf,
                    uint32 error_buf_size)
{
    const uint8 *p = buf, *p_end = buf_end;
    uint32 name_type, subsection_size;
    uint32 previous_name_type = 0;
    uint32 num_func_name;
    uint32 func_index;
    uint32 previous_func_index = ~0U;
    uint32 func_name_len;
    uint32 name_index;
    int i = 0;

    if (p >= p_end) {
        set_error_buf(error_buf, error_buf_size, "unexpected end");
        return false;
    }

    while (p < p_end) {
        read_leb_uint32(p, p_end, name_type);
        if (i != 0) {
            if (name_type == previous_name_type) {
                set_error_buf(error_buf, error_buf_size,
                              "duplicate sub-section");
                return false;
            }
            if (name_type < previous_name_type) {
                set_error_buf(error_buf, error_buf_size,
                              "out-of-order sub-section");
                return false;
            }
        }
        previous_name_type = name_type;
        read_leb_uint32(p, p_end, subsection_size);
        CHECK_BUF(p, p_end, subsection_size);
        switch (name_type) {
            case SUB_SECTION_TYPE_FUNC:
                if (subsection_size) {
                    read_leb_uint32(p, p_end, num_func_name);
                    for (name_index = 0; name_index < num_func_name;
                         name_index++) {
                        read_leb_uint32(p, p_end, func_index);
                        if (func_index == previous_func_index) {
                            set_error_buf(error_buf, error_buf_size,
                                          "duplicate function name");
                            return false;
                        }
                        if (func_index < previous_func_index
                            && previous_func_index != ~0U) {
                            set_error_buf(error_buf, error_buf_size,
                                          "out-of-order function index ");
                            return false;
                        }
                        previous_func_index = func_index;
                        read_leb_uint32(p, p_end, func_name_len);
                        CHECK_BUF(p, p_end, func_name_len);
                        /* Skip the import functions */
                        if (func_index >= module->import_function_count) {
                            func_index -= module->import_function_count;
                            if (func_index >= module->function_count) {
                                set_error_buf(error_buf, error_buf_size,
                                              "out-of-range function index");
                                return false;
                            }
                            WASMName *name =
                                &module->functions[func_index]->field_name;
                            /* most of these names are different */
                            if (!read_new_name(p, func_name_len, module,
                                               is_load_from_file_buf, name,
                                               error_buf, error_buf_size)) {
                                return false;
                            }
                        }
                        p += func_name_len;
                    }
                }
                break;
            case SUB_SECTION_TYPE_MODULE: /* TODO: Parse for module subsection
                                           */
            case SUB_SECTION_TYPE_LOCAL:  /* TODO: Parse for local subsection */
            default:
                p = p + subsection_size;
                break;
        }
        i++;
    }

    return true;
fail:
    return false;
}
#endif

#if WASM_ENABLE_BRANCH_HINTS != 0
/**
 * Count the number of branch instructions for the specified function.
 */
static uint32
calculate_num_branch_instructions(const WASMFunction *func)
{
    const uint8 *code = func->code;
    const uint8 *code_end = code + func->code_size;
    uint32 max_hints = 0;

    while (code < code_end) {
        uint8 opcode = *code++;

        if (opcode == WASM_OP_IF || opcode == WASM_OP_BR_IF) {
            max_hints++;
        }
    }

    return max_hints;
}

static bool
handle_branch_hint_section(const uint8 *buf, const uint8 *buf_end,
                           WASMModule *module, char *error_buf,
                           uint32 error_buf_size)
{
    if (module->function_hints == NULL) {
        module->function_hints = loader_malloc(
            sizeof(struct WASMCompilationHint) * module->function_count,
            error_buf, error_buf_size);
    }
    uint32 numFunctionHints = 0;
    read_leb_uint32(buf, buf_end, numFunctionHints);
    for (uint32 i = 0; i < numFunctionHints; ++i) {
        uint32 func_idx;
        read_leb_uint32(buf, buf_end, func_idx);
        if (!check_function_index(module, func_idx, error_buf,
                                  error_buf_size)) {
            goto fail;
        }
        if (func_idx < module->import_function_count) {
            set_error_buf(error_buf, error_buf_size,
                          "branch hint for imported function is not allowed");
            goto fail;
        }

        struct WASMCompilationHint *current_hint =
            (struct WASMCompilationHint *)&module
                ->function_hints[func_idx - module->import_function_count];
        while (current_hint->next != NULL) {
            current_hint = current_hint->next;
        }

        uint32 num_hints;
        read_leb_uint32(buf, buf_end, num_hints);

        /* Ensure that num_hints doesn't exceed the actual number of branch
         * instructions */
        WASMFunction *func =
            module->functions[func_idx - module->import_function_count];
        uint32 max_branch_instructions =
            calculate_num_branch_instructions(func);
        if (num_hints > max_branch_instructions) {
            set_error_buf_v(
                error_buf, error_buf_size,
                "invalid number of branch hints: expected at most %u, got %u",
                max_branch_instructions, num_hints);
            goto fail;
        }

        struct WASMCompilationHintBranchHint *new_hints = loader_malloc(
            sizeof(struct WASMCompilationHintBranchHint) * num_hints, error_buf,
            error_buf_size);
        if (!new_hints) {
            goto fail;
        }
        for (uint32 j = 0; j < num_hints; ++j) {
            struct WASMCompilationHintBranchHint *new_hint = &new_hints[j];
            new_hint->next = NULL;
            new_hint->type = WASM_COMPILATION_BRANCH_HINT;
            read_leb_uint32(buf, buf_end, new_hint->offset);

            /* Validate offset is within the function's code bounds */
            if (new_hint->offset >= func->code_size) {
                set_error_buf_v(
                    error_buf, error_buf_size,
                    "invalid branch hint offset: %u exceeds function "
                    "code size %u",
                    new_hint->offset, func->code_size);
                goto fail;
            }

            uint32 size;
            read_leb_uint32(buf, buf_end, size);
            if (size != 1) {
                set_error_buf_v(error_buf, error_buf_size,
                                "invalid branch hint size, expected 1, got %d.",
                                size);
                /* Do not free new_hints here - any hints already linked into
                 * the module structure will be freed during module cleanup.
                 * Freeing here would cause a double-free. */
                goto fail;
            }

            CHECK_BUF(buf, buf_end, 1);
            uint8 data = *buf++;
            if (data == 0x00)
                new_hint->is_likely = false;
            else if (data == 0x01)
                new_hint->is_likely = true;
            else {
                set_error_buf_v(error_buf, error_buf_size,
                                "invalid branch hint, expected 0 or 1, got %d",
                                data);
                /* Do not free new_hints here - any hints already linked into
                 * the module structure will be freed during module cleanup.
                 * Freeing here would cause a double-free. */
                goto fail;
            }

            current_hint->next = (struct WASMCompilationHint *)new_hint;
            current_hint = (struct WASMCompilationHint *)new_hint;
        }
    }
    if (buf != buf_end) {
        set_error_buf(error_buf, error_buf_size,
                      "invalid branch hint section, not filled until end");
        goto fail;
    }
    return true;
fail:
    return false;
}
#endif

static bool
load_user_section(const uint8 *buf, const uint8 *buf_end, WASMModule *module,
                  bool is_load_from_file_buf, char *error_buf,
                  uint32 error_buf_size)
{
    const uint8 *p = buf, *p_end = buf_end;
    char section_name[32];
    uint32 name_len, buffer_len;

    if (p >= p_end) {
        set_error_buf(error_buf, error_buf_size, "unexpected end");
        return false;
    }

    read_leb_uint32(p, p_end, name_len);

    CHECK_BUF1(p, p_end, name_len);

    if (!wasm_check_utf8_str(p, name_len)) {
        set_error_buf(error_buf, error_buf_size, "invalid UTF-8 encoding");
        return false;
    }

    buffer_len = sizeof(section_name);
    memset(section_name, 0, buffer_len);
    if (name_len < buffer_len) {
        bh_memcpy_s(section_name, buffer_len, p, name_len);
    }
    else {
        bh_memcpy_s(section_name, buffer_len, p, buffer_len - 4);
        memset(section_name + buffer_len - 4, '.', 3);
    }

#if WASM_ENABLE_CUSTOM_NAME_SECTION != 0
    if (name_len == 4 && memcmp(p, "name", 4) == 0) {
        char reason[128] = { 0 };

        /* an error in a custom section is not one of the module */
        if (!handle_name_section(p + name_len, p_end, module,
                                 is_load_from_file_buf, reason,
                                 sizeof(reason))) {
            LOG_WARNING("warning: the rest of the name section is ignored: %s",
                        reason);
        }
        else {
            module->name_section_buf = buf;
            module->name_section_buf_end = buf_end;
            LOG_VERBOSE("Load custom name section success.");
        }
    }
#endif

#if WASM_ENABLE_BRANCH_HINTS != 0
    if (name_len == 25
        && memcmp((const char *)p, "metadata.code.branch_hint", 25) == 0) {
        if (!handle_branch_hint_section(p + name_len, p_end, module, error_buf,
                                        error_buf_size)) {
            return false;
        }
        LOG_VERBOSE("Load branch hint section success.");
    }
#else
    if (name_len == 25
        && memcmp((const char *)p, "metadata.code.branch_hint", 25) == 0) {
        LOG_WARNING("Found branch hint section, but branch hints are disabled "
                    "in this build, skipping.");
    }
#endif

#if WASM_ENABLE_LOAD_CUSTOM_SECTION != 0
    {
        WASMCustomSection *section =
            loader_malloc(sizeof(WASMCustomSection), error_buf, error_buf_size);

        if (!section) {
            return false;
        }

        section->name.bytes = (const char *)p;
        section->name.size = name_len;
        section->content_addr = (uint8 *)(p + name_len);
        section->content_len = (uint32)(p_end - p - name_len);

        section->next = module->custom_section_list;
        module->custom_section_list = section;
        LOG_VERBOSE("Load custom section [%s] success.", section_name);
        return true;
    }
#endif

    LOG_VERBOSE("Ignore custom section [%s].", section_name);

    (void)is_load_from_file_buf;
    (void)module;
    return true;
fail:
    return false;
}

static void
calculate_global_data_offset(WASMModule *module)
{
    uint32 i, data_offset;

    data_offset = 0;
    for (i = 0; i < module->import_global_count; i++) {
        WASMGlobalImport *import_global =
            &((module->import_globals + i)->u.global);
        data_offset += wasm_value_type_size(import_global->type.val_type);
    }

    for (i = 0; i < module->global_count; i++) {
        WASMGlobal *global = module->globals + i;
        data_offset += wasm_value_type_size(global->type.val_type);
    }

    /* The tables come after the globals, and hold pointers. The LLVM JIT
       computes their place itself, without this padding, as AOT does. */
    data_offset = align_uint(data_offset, 8);
    module->global_data_size = data_offset;
}

/* What wasm_loader_prepare_bytecode does with a function. Only fast-interp
   translates, and only it leaves the translation for later. */
typedef enum PrepareMode {
    /* validate the function and translate it, at load, in one traverse if it
       can: with several memories, it expects memory 0 to be the hot one */
    PREPARE_VALIDATE_AND_TRANSLATE,
    /* validate it at load, and set what the instantiation reads; in fast-interp
       its translation waits for its first call */
    PREPARE_VALIDATE,
    /* translate a function on its first call, in one traverse if it can. The
       load has validated it, unless it left that for now too (see
       LoadArgs.lazy_validation): its hot memory is then memory 0. */
    PREPARE_TRANSLATE,
    /* the same in two traverses, which take less memory, and with no cell left
       empty to align the locals and operands of 8 bytes, when one of the modes
       above failed: it may have run out of memory or of the cells that an
       int16 offset reaches, or the function is invalid. Its hot memory stays
       as it is, memory 0 if the load hasn't found another. */
    PREPARE_TRANSLATE_MEASURED,
} PrepareMode;

typedef struct WASMLoaderContext WASMLoaderContext;

static WASMLoaderContext *
wasm_loader_ctx_create(char *error_buf, uint32 error_buf_size);

static void
wasm_loader_ctx_destroy(WASMLoaderContext *ctx);

/* reused_ctx is the context the load shares among the functions it only
   validates, so they don't allocate one each; with NULL the function makes its
   own */
static bool
wasm_loader_prepare_bytecode(WASMModule *module, WASMFunction *func,
                             uint32 cur_func_idx, PrepareMode mode,
                             WASMLoaderContext *reused_ctx, char *error_buf,
                             uint32 error_buf_size);

#if WASM_ENABLE_FAST_INTERP != 0 && WASM_ENABLE_LABELS_AS_VALUES != 0
void **
wasm_interp_get_handle_table(void);

static void **handle_table;
#endif

#if WASM_ENABLE_LAZY_TRANSLATION != 0
#define START_CALLEES_END UINT32_MAX

/* Add the function to module->start_callees, unless it was there already */
static inline void
add_start_callee(WASMModule *module, uint32 func_idx)
{
    if (func_idx >= module->import_function_count) {
        uint32 i = func_idx - module->import_function_count;

        if (module->start_callees[i] == 0) {
            module->start_callees[i] = module->start_callees_head;
            module->start_callees_head = i + 1;
        }
    }
}

/* Validate and translate in one traverse the start function and those it is
   sure to call, unless something traps: a compiler may put megabytes of
   initializers there, which a validation and then a translation on the first
   call would traverse twice. A failure leaves the rest to be validated as the
   other functions: the memory may not be enough for code that never runs, and
   an invalid function is refused then. */
static void
prepare_start_callees(WASMModule *module)
{
    uint32 i;

    if (module->start_function == (uint32)-1
        || module->start_function < module->import_function_count)
        return;
    if (!(module->start_callees = loader_malloc(
              (uint64)sizeof(uint32) * module->function_count, NULL, 0)))
        return;

    module->start_callees_head = START_CALLEES_END;
    add_start_callee(module, module->start_function);
    while (module->start_callees_head != START_CALLEES_END) {
        i = module->start_callees_head - 1;
        module->start_callees_head = module->start_callees[i];
        if (!wasm_loader_prepare_bytecode(module, module->functions[i], i,
                                          PREPARE_VALIDATE_AND_TRANSLATE, NULL,
                                          NULL, 0))
            break;
    }

    wasm_runtime_free(module->start_callees);
    module->start_callees = NULL;
}
#endif

#if WASM_ENABLE_GC == 0
/* An instance keeps no room for a table that its code does not grow, and the
   host may grow the ones that it reaches */
static void
let_reachable_tables_grow(WASMModule *module)
{
    uint32 i;

    for (i = 0; i < module->import_table_count; i++)
        module->import_tables[i].u.table.table_type.possible_grow = true;

    for (i = 0; i < module->export_count; i++) {
        const WASMExport *export = module->exports + i;

        if (export->kind == EXPORT_KIND_TABLE
            && export->index >= module->import_table_count)
            module->tables[export->index - module->import_table_count]
                .table_type.possible_grow = true;
    }
}
#endif

static bool
load_from_sections(WASMModule *module, WASMSection *sections,
                   const LoadArgs *args, char *error_buf, uint32 error_buf_size)
{
    WASMExport *export;
    WASMSection *section = sections;
    const uint8 *buf, *buf_end, *buf_code = NULL, *buf_code_end = NULL,
                                *buf_func = NULL, *buf_func_end = NULL;
    WASMGlobal *aux_data_end_global = NULL, *aux_heap_base_global = NULL;
    WASMGlobal *aux_stack_top_global = NULL, *global;
    uint64 aux_data_end = (uint64)-1LL, aux_heap_base = (uint64)-1LL,
           aux_stack_top = (uint64)-1LL;
    uint32 global_index, i;
    uint32 aux_data_end_global_index = (uint32)-1;
    uint32 aux_heap_base_global_index = (uint32)-1;
    bool reuse_const_strings = !args->wasm_binary_freeable;
    bool clone_data_seg = args->wasm_binary_freeable;
#if WASM_ENABLE_LAZY_TRANSLATION != 0
    /* a function is translated from the binary, which must outlive the
       module to be translated later, and a call must be able to read whether
       it is without the lock */
    PrepareMode prepare_mode = reuse_const_strings && BH_ATOMIC_PTR_IS_ATOMIC
                                   ? PREPARE_VALIDATE
                                   : PREPARE_VALIDATE_AND_TRANSLATE;
    /* the translation validates the function too */
    bool validate_functions =
        !args->lazy_validation || prepare_mode != PREPARE_VALIDATE;
#else
    PrepareMode prepare_mode = WASM_ENABLE_FAST_INTERP != 0
                                   ? PREPARE_VALIDATE_AND_TRANSLATE
                                   : PREPARE_VALIDATE;
    bool validate_functions = true;
#endif
#if WASM_ENABLE_BULK_MEMORY != 0
    bool has_datacount_section = false;
#endif

    /* Find code and function sections if have */
    while (section) {
        if (section->section_type == SECTION_TYPE_CODE) {
            buf_code = section->section_body;
            buf_code_end = buf_code + section->section_body_size;
        }
        else if (section->section_type == SECTION_TYPE_FUNC) {
            buf_func = section->section_body;
            buf_func_end = buf_func + section->section_body_size;
        }
        section = section->next;
    }

    section = sections;
    while (section) {
        buf = section->section_body;
        buf_end = buf + section->section_body_size;
        switch (section->section_type) {
            case SECTION_TYPE_USER:
                /* unsupported user section, ignore it. */
                if (!load_user_section(buf, buf_end, module,
                                       reuse_const_strings, error_buf,
                                       error_buf_size))
                    return false;
                break;
            case SECTION_TYPE_TYPE:
                if (!load_type_section(buf, buf_end, module, error_buf,
                                       error_buf_size))
                    return false;
                break;
            case SECTION_TYPE_IMPORT:
                if (!load_import_section(buf, buf_end, module,
                                         reuse_const_strings, args->no_resolve,
                                         error_buf, error_buf_size))
                    return false;
                break;
            case SECTION_TYPE_FUNC:
                if (!load_function_section(buf, buf_end, buf_code, buf_code_end,
                                           module, error_buf, error_buf_size))
                    return false;
                break;
            case SECTION_TYPE_TABLE:
                if (!load_table_section(buf, buf_end, module, error_buf,
                                        error_buf_size))
                    return false;
                break;
            case SECTION_TYPE_MEMORY:
                if (!load_memory_section(buf, buf_end, module, error_buf,
                                         error_buf_size))
                    return false;
                break;
#if WASM_ENABLE_TAGS != 0
            case SECTION_TYPE_TAG:
                /* load tag declaration section */
                if (!load_tag_section(buf, buf_end, buf_code, buf_code_end,
                                      module, error_buf, error_buf_size))
                    return false;
                break;
#endif
            case SECTION_TYPE_GLOBAL:
                if (!load_global_section(buf, buf_end, module, error_buf,
                                         error_buf_size))
                    return false;
                break;
            case SECTION_TYPE_EXPORT:
                if (!load_export_section(buf, buf_end, module,
                                         reuse_const_strings, error_buf,
                                         error_buf_size))
                    return false;
                break;
            case SECTION_TYPE_START:
                if (!load_start_section(buf, buf_end, module, error_buf,
                                        error_buf_size))
                    return false;
                break;
            case SECTION_TYPE_ELEM:
                if (!load_table_segment_section(buf, buf_end, module, error_buf,
                                                error_buf_size))
                    return false;
                break;
            case SECTION_TYPE_CODE:
                if (!load_code_section(buf, buf_end, buf_func, buf_func_end,
                                       module, error_buf, error_buf_size))
                    return false;
                break;
            case SECTION_TYPE_DATA:
                if (!load_data_segment_section(buf, buf_end, module,
#if WASM_ENABLE_BULK_MEMORY != 0
                                               has_datacount_section,
#endif
                                               clone_data_seg, error_buf,
                                               error_buf_size))
                    return false;
                break;
#if WASM_ENABLE_BULK_MEMORY != 0
            case SECTION_TYPE_DATACOUNT:
                if (!load_datacount_section(buf, buf_end, module, error_buf,
                                            error_buf_size))
                    return false;
                has_datacount_section = true;
                break;
#endif
#if WASM_ENABLE_STRINGREF != 0
            case SECTION_TYPE_STRINGREF:
                if (!load_stringref_section(buf, buf_end, module,
                                            reuse_const_strings, error_buf,
                                            error_buf_size))
                    return false;
                break;
#endif
            default:
                set_error_buf(error_buf, error_buf_size, "invalid section id");
                return false;
        }

        section = section->next;
    }

#if WASM_ENABLE_BULK_MEMORY != 0
    if (!check_data_count_consistency(
            has_datacount_section, module->data_seg_count1,
            module->data_seg_count, error_buf, error_buf_size)) {
        return false;
    }
#endif

    module->aux_data_end_global_index = (uint32)-1;
    module->aux_heap_base_global_index = (uint32)-1;
    module->aux_stack_top_global_index = (uint32)-1;

    /* Resolve auxiliary data/stack/heap info and reset memory info */
    export = module->exports;
    for (i = 0; i < module->export_count; i++, export ++) {
        if (export->kind == EXPORT_KIND_GLOBAL) {
            if (wasm_name_is(export->name, "__heap_base")) {
                if (export->index < module->import_global_count) {
                    LOG_DEBUG("Skip the process if __heap_base is imported "
                              "instead of being a local global");
                    continue;
                }

                /* only process linker-generated symbols */
                global_index = export->index - module->import_global_count;
                global = module->globals + global_index;
                if (global->type.val_type == VALUE_TYPE_I32
                    && !global->type.is_mutable
                    && global->init_expr.init_expr_type
                           == INIT_EXPR_TYPE_I32_CONST) {
                    aux_heap_base_global = global;
                    aux_heap_base =
                        (uint64)(uint32)global->init_expr.u.unary.v.i32;
                    aux_heap_base_global_index = export->index;
                    LOG_VERBOSE("Found aux __heap_base global, value: %" PRIu64,
                                aux_heap_base);
                }
            }
            else if (wasm_name_is(export->name, "__data_end")) {
                if (export->index < module->import_global_count) {
                    LOG_DEBUG("Skip the process if __data_end is imported "
                              "instead of being a local global");
                    continue;
                }

                /* only process linker-generated symbols */
                global_index = export->index - module->import_global_count;
                global = module->globals + global_index;
                if (global->type.val_type == VALUE_TYPE_I32
                    && !global->type.is_mutable
                    && global->init_expr.init_expr_type
                           == INIT_EXPR_TYPE_I32_CONST) {
                    aux_data_end_global = global;
                    aux_data_end =
                        (uint64)(uint32)global->init_expr.u.unary.v.i32;
                    aux_data_end_global_index = export->index;
                    LOG_VERBOSE("Found aux __data_end global, value: %" PRIu64,
                                aux_data_end);

                    aux_data_end = align_uint64(aux_data_end, 16);
                }
            }

            /* For module compiled with -pthread option, the global is:
                [0] stack_top       <-- 0
                [1] tls_pointer
                [2] tls_size
                [3] data_end        <-- 3
                [4] global_base
                [5] heap_base       <-- 5
                [6] dso_handle

                For module compiled without -pthread option:
                [0] stack_top       <-- 0
                [1] data_end        <-- 1
                [2] global_base
                [3] heap_base       <-- 3
                [4] dso_handle
            */
            if (aux_data_end_global && aux_heap_base_global
                && aux_data_end <= aux_heap_base) {
                module->aux_data_end_global_index = aux_data_end_global_index;
                module->aux_data_end = aux_data_end;
                module->aux_heap_base_global_index = aux_heap_base_global_index;
                module->aux_heap_base = aux_heap_base;

                /* Resolve aux stack top global */
                for (global_index = 0; global_index < module->global_count;
                     global_index++) {
                    global = module->globals + global_index;
                    if (global->type.is_mutable /* heap_base and data_end is
                                              not mutable */
                        && global->type.val_type == VALUE_TYPE_I32
                        && global->init_expr.init_expr_type
                               == INIT_EXPR_TYPE_I32_CONST
                        && (uint64)(uint32)global->init_expr.u.unary.v.i32
                               <= aux_heap_base) {
                        aux_stack_top_global = global;
                        aux_stack_top =
                            (uint64)(uint32)global->init_expr.u.unary.v.i32;
                        module->aux_stack_top_global_index =
                            module->import_global_count + global_index;
                        module->aux_stack_bottom = aux_stack_top;
                        module->aux_stack_size =
                            aux_stack_top > aux_data_end
                                ? (uint32)(aux_stack_top - aux_data_end)
                                : (uint32)aux_stack_top;
                        LOG_VERBOSE(
                            "Found aux stack top global, value: %" PRIu64 ", "
                            "global index: %d, stack size: %d",
                            aux_stack_top, global_index,
                            module->aux_stack_size);
                        break;
                    }
                }
                if (!aux_stack_top_global) {
                    /* Auxiliary stack global isn't found, it must be unused
                       in the wasm app, as if it is used, the global must be
                       defined. Here we set it to __heap_base global and set
                       its size to 0. */
                    aux_stack_top_global = aux_heap_base_global;
                    aux_stack_top = aux_heap_base;
                    module->aux_stack_top_global_index =
                        module->aux_heap_base_global_index;
                    module->aux_stack_bottom = aux_stack_top;
                    module->aux_stack_size = 0;
                }
                break;
            }
        }
    }

    wasm_loader_resolve_malloc_free(module);

#if WASM_ENABLE_FAST_INTERP != 0 && WASM_ENABLE_LABELS_AS_VALUES != 0
    handle_table = wasm_interp_get_handle_table();
#endif

    if (validate_functions) {
        WASMLoaderContext *loader_ctx = NULL;
        bool valid = true;

#if WASM_ENABLE_LAZY_TRANSLATION != 0
        if (prepare_mode == PREPARE_VALIDATE)
            prepare_start_callees(module);
#endif
        /* a translation hands parts of its context to the function */
        if (prepare_mode == PREPARE_VALIDATE && module->function_count > 0
            && !(loader_ctx =
                     wasm_loader_ctx_create(error_buf, error_buf_size)))
            return false;
        for (i = 0; valid && i < module->function_count; i++) {
#if WASM_ENABLE_LAZY_TRANSLATION != 0
            /* prepare_start_callees did it */
            if (module->functions[i]->code_compiled)
                continue;
#endif
            valid = wasm_loader_prepare_bytecode(module, module->functions[i],
                                                 i, prepare_mode, loader_ctx,
                                                 error_buf, error_buf_size);
        }
        wasm_loader_ctx_destroy(loader_ctx);
        if (!valid)
            return false;
    }

    if (module->function_count > 0) {
        WASMFunction *func = module->functions[module->function_count - 1];

        if (func->code + func->code_size != buf_code_end) {
            set_error_buf(error_buf, error_buf_size,
                          "code section size mismatch");
            return false;
        }
    }

    /* nothing has looked for a memory.grow, or the host may grow it */
    if (!validate_functions || args->host_may_grow)
        module->possible_memory_grow = true;

#if WASM_ENABLE_GC == 0
    if (args->host_may_grow)
        let_reachable_tables_grow(module);
#endif

    if (!module->possible_memory_grow) {
#if WASM_ENABLE_SHRUNK_MEMORY != 0
        /* With several memories, __heap_base may be of any of them */
        if (aux_data_end_global && aux_heap_base_global && aux_stack_top_global
            && module->import_memory_count + module->memory_count == 1) {
            uint64 init_memory_size;
            uint64 shrunk_memory_size = align_uint64(aux_heap_base, 8);

            /* Only resize(shrunk) the memory size if num_bytes_per_page is in
             * valid range of uint32 */
            if (shrunk_memory_size <= UINT32_MAX) {
                if (module->import_memory_count) {
                    WASMMemoryImport *memory_import =
                        &module->import_memories[0].u.memory;
                    init_memory_size =
                        (uint64)memory_import->mem_type.num_bytes_per_page
                        * memory_import->mem_type.init_page_count;
                    if (shrunk_memory_size <= init_memory_size) {
                        /* Reset memory info to decrease memory usage */
                        memory_import->mem_type.num_bytes_per_page =
                            (uint32)shrunk_memory_size;
                        memory_import->mem_type.init_page_count = 1;
                        LOG_VERBOSE("Shrink import memory size to %" PRIu64,
                                    shrunk_memory_size);
                    }
                }

                if (module->memory_count) {
                    WASMMemory *memory = &module->memories[0];
                    init_memory_size = (uint64)memory->num_bytes_per_page
                                       * memory->init_page_count;
                    if (shrunk_memory_size <= init_memory_size) {
                        /* Reset memory info to decrease memory usage */
                        memory->num_bytes_per_page = (uint32)shrunk_memory_size;
                        memory->init_page_count = 1;
                        LOG_VERBOSE("Shrink memory size to %" PRIu64,
                                    shrunk_memory_size);
                    }
                }
            }
        }
#endif /* WASM_ENABLE_SHRUNK_MEMORY != 0 */

#if WASM_ENABLE_MULTI_MODULE == 0
        if (module->import_memory_count) {
            WASMMemoryImport *memory_import =
                &module->import_memories[0].u.memory;
            /* Only resize the memory to one big page if num_bytes_per_page is
             * in valid range of uint32 */
            if (memory_import->mem_type.init_page_count < DEFAULT_MAX_PAGES) {
                memory_import->mem_type.num_bytes_per_page *=
                    memory_import->mem_type.init_page_count;

                if (memory_import->mem_type.init_page_count > 0)
                    memory_import->mem_type.init_page_count =
                        memory_import->mem_type.max_page_count = 1;
                else
                    memory_import->mem_type.init_page_count =
                        memory_import->mem_type.max_page_count = 0;
            }
        }
        if (module->memory_count) {
            WASMMemory *memory = &module->memories[0];
            /* Only resize(shrunk) the memory size if num_bytes_per_page is in
             * valid range of uint32 */
            if (memory->init_page_count < DEFAULT_MAX_PAGES) {
                memory->num_bytes_per_page *= memory->init_page_count;
                if (memory->init_page_count > 0)
                    memory->init_page_count = memory->max_page_count = 1;
                else
                    memory->init_page_count = memory->max_page_count = 0;
            }
        }
#endif
    }

#if WASM_ENABLE_MEMORY64 != 0
    if (!check_memory64_flags_consistency(module, error_buf, error_buf_size,
                                          false))
        return false;
#endif

    calculate_global_data_offset(module);

#if WASM_ENABLE_MEMORY_TRACING != 0
    wasm_runtime_dump_module_mem_consumption((WASMModuleCommon *)module);
#endif
    return true;
}

static WASMModule *
create_module(WASMName name, char *error_buf, uint32 error_buf_size)
{
    WASMModule *module =
        loader_malloc(sizeof(WASMModule), error_buf, error_buf_size);
    bh_list_status ret;

    if (!module) {
        return NULL;
    }

    module->module_type = Wasm_Module_Bytecode;

    /* Set start_function to -1, means no start function */
    module->start_function = (uint32)-1;

    module->name = name;
    module->is_binary_freeable = false;

#if WASM_ENABLE_FAST_INTERP == 0
    module->br_table_cache_list = &module->br_table_cache_list_head;
    ret = bh_list_init(module->br_table_cache_list);
    bh_assert(ret == BH_LIST_SUCCESS);
#endif

#if WASM_ENABLE_MULTI_MODULE != 0
    module->import_module_list = &module->import_module_list_head;
    ret = bh_list_init(module->import_module_list);
    bh_assert(ret == BH_LIST_SUCCESS);
#endif

#if WASM_ENABLE_GC != 0
    /* for the common heap types */
    if (!grow_ref_type_slots(module, 0, error_buf, error_buf_size))
        goto fail1;

    if (os_mutex_init(&module->rtt_type_lock)) {
        set_error_buf(error_buf, error_buf_size, "init rtt type lock failed");
        goto fail2;
    }
#endif

#if WASM_ENABLE_LAZY_TRANSLATION != 0
    if (os_mutex_init(&module->translate_lock) != 0) {
        set_error_buf(error_buf, error_buf_size, "init translate lock failed");
        goto fail_translate_lock;
    }
#endif

#if WASM_ENABLE_LIBC_WASI != 0
    wasi_args_set_defaults(&module->wasi_args);
#endif /* WASM_ENABLE_LIBC_WASI != 0 */

    (void)ret;
    return module;

#if WASM_ENABLE_LAZY_TRANSLATION != 0
    os_mutex_destroy(&module->translate_lock);
fail_translate_lock:
#endif
#if WASM_ENABLE_GC != 0
    os_mutex_destroy(&module->rtt_type_lock);
fail2:
    wasm_runtime_free(module->ref_type_slots);
fail1:
#endif
    wasm_runtime_free(module);
    return NULL;
}

WASMModule *
wasm_loader_load_from_sections(WASMSection *section_list, char *error_buf,
                               uint32 error_buf_size)
{
    LoadArgs args = { 0 };
    WASMModule *module =
        create_module(wasm_name_of(""), error_buf, error_buf_size);
    if (!module)
        return NULL;

    args.wasm_binary_freeable = true;
    if (!load_from_sections(module, section_list, &args, error_buf,
                            error_buf_size)) {
        wasm_loader_unload(module);
        return NULL;
    }

    LOG_VERBOSE("Load module from sections success.\n");
    return module;
}

static void
destroy_sections(WASMSection *section_list)
{
    WASMSection *section = section_list, *next;
    while (section) {
        next = section->next;
        wasm_runtime_free(section);
        section = next;
    }
}

/* clang-format off */
static uint8 section_ids[] = {
    SECTION_TYPE_USER,
    SECTION_TYPE_TYPE,
    SECTION_TYPE_IMPORT,
    SECTION_TYPE_FUNC,
    SECTION_TYPE_TABLE,
    SECTION_TYPE_MEMORY,
#if WASM_ENABLE_TAGS != 0
    SECTION_TYPE_TAG,
#endif
#if WASM_ENABLE_STRINGREF != 0
    /* must immediately precede the global section,
       or where the global section would be */
    SECTION_TYPE_STRINGREF,
#endif
    SECTION_TYPE_GLOBAL,
    SECTION_TYPE_EXPORT,
    SECTION_TYPE_START,
    SECTION_TYPE_ELEM,
#if WASM_ENABLE_BULK_MEMORY != 0
    SECTION_TYPE_DATACOUNT,
#endif
    SECTION_TYPE_CODE,
    SECTION_TYPE_DATA
};
/* clang-format on */

static uint8
get_section_index(uint8 section_type)
{
    uint8 max_id = sizeof(section_ids) / sizeof(uint8);

    for (uint8 i = 0; i < max_id; i++) {
        if (section_type == section_ids[i])
            return i;
    }

    return (uint8)-1;
}

static bool
create_sections(const uint8 *buf, uint32 size, WASMSection **p_section_list,
                char *error_buf, uint32 error_buf_size)
{
    WASMSection *section_list_end = NULL, *section;
    const uint8 *p = buf, *p_end = buf + size;
    uint8 section_type, section_index, last_section_index = (uint8)-1;
    uint32 section_size;

    bh_assert(!*p_section_list);

    p += 8;
    while (p < p_end) {
        CHECK_BUF(p, p_end, 1);
        section_type = read_uint8(p);
        section_index = get_section_index(section_type);
        if (section_index != (uint8)-1) {
            if (section_type != SECTION_TYPE_USER) {
                /* Custom sections may be inserted at any place,
                   while other sections must occur at most once
                   and in prescribed order. */
                if (last_section_index != (uint8)-1
                    && (section_index <= last_section_index)) {
                    set_error_buf(error_buf, error_buf_size,
                                  "unexpected content after last section or "
                                  "junk after last section");
                    return false;
                }
                last_section_index = section_index;
            }
            /* read_leb and not read_leb_uint32, whose message is that of a read
               inside a section; the spec has its own for a size past the end
               of the module */
            {
                uint64 size64;
                if (!read_leb((uint8 **)&p, p_end, 32, false, &size64,
                              error_buf, error_buf_size))
                    return false;
                section_size = (uint32)size64;
            }
            if (section_size > (uintptr_t)(p_end - p)) {
                set_error_buf(error_buf, error_buf_size,
                              "length out of bounds");
                return false;
            }

            if (!(section = loader_malloc(sizeof(WASMSection), error_buf,
                                          error_buf_size))) {
                return false;
            }

            section->section_type = section_type;
            section->section_body = (uint8 *)p;
            section->section_body_size = section_size;

            if (!section_list_end)
                *p_section_list = section_list_end = section;
            else {
                section_list_end->next = section;
                section_list_end = section;
            }

            p += section_size;
        }
        else {
            set_error_buf(error_buf, error_buf_size, "invalid section id");
            return false;
        }
    }

    return true;
fail:
    return false;
}

static void
exchange32(uint8 *p_data)
{
    uint8 value = *p_data;
    *p_data = *(p_data + 3);
    *(p_data + 3) = value;

    value = *(p_data + 1);
    *(p_data + 1) = *(p_data + 2);
    *(p_data + 2) = value;
}

static union {
    int a;
    char b;
} __ue = { .a = 1 };

#define is_little_endian() (__ue.b == 1)

static bool
load(const uint8 *buf, uint32 size, WASMModule *module, const LoadArgs *args,
     char *error_buf, uint32 error_buf_size)
{
    const uint8 *buf_end = buf + size;
    const uint8 *p = buf, *p_end = buf_end;
    uint32 magic_number, version;
    WASMSection *section_list = NULL;

    CHECK_BUF1(p, p_end, sizeof(uint32));
    magic_number = read_uint32(p);
    if (!is_little_endian())
        exchange32((uint8 *)&magic_number);

    if (magic_number != WASM_MAGIC_NUMBER) {
        set_error_buf(error_buf, error_buf_size, "magic header not detected");
        return false;
    }

    CHECK_BUF1(p, p_end, sizeof(uint32));
    version = read_uint32(p);
    if (!is_little_endian())
        exchange32((uint8 *)&version);

    if (version != WASM_CURRENT_VERSION) {
        set_error_buf(error_buf, error_buf_size, "unknown binary version");
        return false;
    }

    module->package_version = version;

    if (!create_sections(buf, size, &section_list, error_buf, error_buf_size)
        || !load_from_sections(module, section_list, args, error_buf,
                               error_buf_size)) {
        destroy_sections(section_list);
        return false;
    }

    destroy_sections(section_list);
    return true;
fail:
    return false;
}

#if WASM_ENABLE_LIBC_WASI != 0
/**
 * refer to
 * https://github.com/WebAssembly/WASI/blob/main/design/application-abi.md
 */
static bool
check_wasi_abi_compatibility(const WASMModule *module,
#if WASM_ENABLE_MULTI_MODULE != 0
                             bool main_module,
#endif
                             char *error_buf, uint32 error_buf_size)
{
    /**
     * The ABI is only of the modules that import wasi APIs. In the others,
     * `_start` and `_initialize` can be any function, and whoever calls
     * them checks their types.
     *
     * observations:
     * - clang always injects `_start` into a command
     * - clang always injects `_initialize` into a reactor
     * - a host may call any function in the reactor
     *
     * strong assumptions, in a module that imports wasi APIs:
     * - `_start` should always be `void _start(void)`
     * - `_initialize` should always be `void _initialize(void)`
     *
     */

    /* clang-format off */
    /**
     *
     * |             | \_initialize() Y | \_initialize() N |
     * | ----------- | ---------------- | ---------------- |
     * | \_start() Y | N                | COMMANDER        |
     * | \_start() N | REACTOR          | N                |
     */
    /* clang-format on */

    WASMExport *initialize = NULL, *memory = NULL, *start = NULL;
    uint32 import_function_count = module->import_function_count;
    WASMFuncType *func_type;

    /* (func (export "_start") (...) */
    start = wasm_loader_find_export(module, wasm_name_of(""),
                                    wasm_name_of("_start"), EXPORT_KIND_FUNC,
                                    error_buf, error_buf_size);

#if WASM_ENABLE_MULTI_MODULE != 0
    /* filter out commands (with `_start`) cases, with wasi APIs or not */
    if (start && !main_module) {
        set_error_buf(
            error_buf, error_buf_size,
            "a command (with _start function) can not be a sub-module");
        return false;
    }
#endif

    if (!module->import_wasi_api)
        return true;

    if (start) {
        if (start->index < import_function_count) {
            set_error_buf(
                error_buf, error_buf_size,
                "the builtin _start function can not be an import function");
            return false;
        }

        func_type =
            module->functions[start->index - import_function_count]->func_type;
        if (func_type->param_count || func_type->result_count) {
            set_error_buf(error_buf, error_buf_size,
                          "the signature of builtin _start function is wrong");
            return false;
        }
    }
    else {
        /* (func (export "_initialize") (...) */
        initialize = wasm_loader_find_export(
            module, wasm_name_of(""), wasm_name_of("_initialize"),
            EXPORT_KIND_FUNC, error_buf, error_buf_size);

        if (initialize) {
            if (initialize->index < import_function_count) {
                set_error_buf(error_buf, error_buf_size,
                              "the builtin _initialize function can not be an "
                              "import function");
                return false;
            }

            func_type =
                module->functions[initialize->index - import_function_count]
                    ->func_type;
            if (func_type->param_count || func_type->result_count) {
                set_error_buf(
                    error_buf, error_buf_size,
                    "the signature of builtin _initialize function is wrong");
                return false;
            }
        }
    }

    /* should have one at least */
    if (!start && !initialize) {
        LOG_WARNING("warning: a module with WASI apis should be either "
                    "a command or a reactor");
    }

    /*
     * it is ok a reactor acts as a main module,
     * so skip the check about (with `_initialize`)
     */

    memory = wasm_loader_find_export(module, wasm_name_of(""),
                                     wasm_name_of("memory"), EXPORT_KIND_MEMORY,
                                     error_buf, error_buf_size);
    if (!memory
#if WASM_ENABLE_LIB_WASI_THREADS != 0
        /*
         * with wasi-threads, it's still an open question if a memory
         * should be exported.
         *
         * https://github.com/WebAssembly/wasi-threads/issues/22
         * https://github.com/WebAssembly/WASI/issues/502
         *
         * Note: this code assumes the number of memories is at most 1.
         */
        && module->import_memory_count == 0
#endif
    ) {
        set_error_buf(error_buf, error_buf_size,
                      "a module with WASI apis must export memory by default");
        return false;
    }

    return true;
}
#endif

WASMModule *
wasm_loader_load(uint8 *buf, uint32 size,
#if WASM_ENABLE_MULTI_MODULE != 0
                 bool main_module,
#endif
                 const LoadArgs *args, char *error_buf, uint32 error_buf_size)
{
    WASMModule *module =
        create_module(wasm_name_of(args->name), error_buf, error_buf_size);
    if (!module) {
        return NULL;
    }

#if WASM_ENABLE_DUMP_CALL_STACK != 0
    module->load_addr = (uint8 *)buf;
    module->load_size = size;
#endif

    if (!load(buf, size, module, args, error_buf, error_buf_size)) {
        goto fail;
    }

#if WASM_ENABLE_LIBC_WASI != 0
    /* Check the WASI application ABI */
    if (!check_wasi_abi_compatibility(module,
#if WASM_ENABLE_MULTI_MODULE != 0
                                      main_module,
#endif
                                      error_buf, error_buf_size)) {
        goto fail;
    }
#endif

    LOG_VERBOSE("Load module success.\n");
    return module;

fail:
    wasm_loader_unload(module);
    return NULL;
}

void
wasm_loader_unload(WASMModule *module)
{
    uint32 i;

    if (!module)
        return;

    if (module->imports)
        wasm_runtime_free(module->imports);

    if (module->functions) {
        for (i = 0; i < module->function_count; i++) {
            if (module->functions[i]) {
                if (module->functions[i]->local_offsets)
                    wasm_runtime_free(module->functions[i]->local_offsets);
#if WASM_ENABLE_GC != 0
                if (module->functions[i]->local_ref_marks)
                    wasm_runtime_free(module->functions[i]->local_ref_marks);
                if (module->functions[i]->gc_stack_maps)
                    wasm_runtime_free(module->functions[i]->gc_stack_maps);
                if (module->functions[i]->gc_stack_map_cells)
                    wasm_runtime_free(module->functions[i]->gc_stack_map_cells);
#endif
#if WASM_HAS_BLOCK_ENDS != 0
                if (module->functions[i]->block_ends)
                    wasm_runtime_free(module->functions[i]->block_ends);
#endif
#if WASM_ENABLE_FAST_INTERP != 0
                if (module->functions[i]->code_compiled)
                    wasm_runtime_free(module->functions[i]->code_compiled
                                      - module->functions[i]->code_padding);
                if (module->functions[i]->consts)
                    wasm_runtime_free(module->functions[i]->consts);
#if WASM_ENABLE_EXCE_HANDLING != 0
                if (module->functions[i]->eh_handlers)
                    wasm_runtime_free(module->functions[i]->eh_handlers);
                if (module->functions[i]->eh_clauses)
                    wasm_runtime_free(module->functions[i]->eh_clauses);
#endif
#endif
#if WASM_ENABLE_GC != 0
                if (module->functions[i]->local_ref_type_maps) {
                    wasm_runtime_free(
                        module->functions[i]->local_ref_type_maps);
                }
#endif
                wasm_runtime_free(module->functions[i]);
            }
        }
        wasm_runtime_free(module->functions);
    }

    if (module->tables) {
        wasm_runtime_free(module->tables);
    }

    if (module->memories)
        wasm_runtime_free(module->memories);

    if (module->globals) {
        wasm_runtime_free(module->globals);
    }

#if WASM_ENABLE_TAGS != 0
    if (module->tags) {
        for (i = 0; i < module->tag_count; i++) {
            if (module->tags[i])
                wasm_runtime_free(module->tags[i]);
        }
        wasm_runtime_free(module->tags);
    }
#endif

    if (module->exports)
        wasm_runtime_free(module->exports);

    if (module->table_segments) {
        for (i = 0; i < module->table_seg_count; i++) {
            if (module->table_segments[i].init_values)
                wasm_runtime_free(module->table_segments[i].init_values);
        }
        wasm_runtime_free(module->table_segments);
    }

    if (module->data_segments) {
        for (i = 0; i < module->data_seg_count; i++) {
            if (module->data_segments[i]) {
                if (module->data_segments[i]->is_data_cloned)
                    wasm_runtime_free(module->data_segments[i]->data);
                wasm_runtime_free(module->data_segments[i]);
            }
        }
        wasm_runtime_free(module->data_segments);
    }

    if (module->types) {
#if WASM_ENABLE_GC != 0 && WASM_ENABLE_MULTI_MODULE != 0
        for (i = 0; i < module->type_count; i++) {
            /* a repeated group is the types of the first one */
            if (module->types[i] && module->types[i]->canon_id
                && module->types[i]->rec_begin_type_idx == i)
                wasm_canon_types_remove_group(module->types[i]);
        }
#endif
        for (i = 0; i < module->type_count; i++) {
            if (module->types[i])
                destroy_wasm_type(module->types[i]);
        }
        wasm_runtime_free(module->types);
    }

    wasm_loader_free_const_exprs(module);

    if (module->const_str_list) {
        StringNode *node = module->const_str_list, *node_next;
        while (node) {
            node_next = node->next;
            wasm_runtime_free(node);
            node = node_next;
        }
    }

#if WASM_ENABLE_STRINGREF != 0
    if (module->string_literal_ptrs) {
        wasm_runtime_free((void *)module->string_literal_ptrs);
    }
    if (module->string_literal_lengths) {
        wasm_runtime_free(module->string_literal_lengths);
    }
#endif

#if WASM_ENABLE_FAST_INTERP == 0
    if (module->br_table_cache_list) {
        BrTableCache *node = bh_list_first_elem(module->br_table_cache_list);
        BrTableCache *node_next;
        while (node) {
            node_next = bh_list_elem_next(node);
            wasm_runtime_free(node);
            node = node_next;
        }
    }
#endif

#if WASM_ENABLE_MULTI_MODULE != 0
    /* just release the sub module list */
    if (module->import_module_list) {
        WASMRegisteredModule *node =
            bh_list_first_elem(module->import_module_list);
        while (node) {
            WASMRegisteredModule *next = bh_list_elem_next(node);
            bh_list_remove(module->import_module_list, node);
            /*
             * unload(sub_module) will be triggered during runtime_destroy().
             * every module in the global module list will be unloaded one by
             * one. so don't worry.
             */
            wasm_runtime_free(node);
            /*
             * the module file reading buffer will be released
             * in runtime_destroy()
             */
            node = next;
        }
    }
#endif

#if WASM_ENABLE_LAZY_TRANSLATION != 0
    os_mutex_destroy(&module->translate_lock);
#endif

#if WASM_ENABLE_LOAD_CUSTOM_SECTION != 0
    wasm_runtime_destroy_custom_sections(module->custom_section_list);
#endif

#if WASM_ENABLE_GC != 0
    os_mutex_destroy(&module->rtt_type_lock);
    if (module->ref_type_slots) {
        for (i = 0;
             i < 2 * (module->ref_type_slot_types + REF_TYPE_SLOT_COMMON);
             i++) {
            if (module->ref_type_slots[i])
                wasm_runtime_free(module->ref_type_slots[i]);
        }
        wasm_runtime_free(module->ref_type_slots);
    }
    if (module->rtt_types) {
        for (i = 0; i < module->type_count; i++) {
            if (module->rtt_types[i])
                wasm_runtime_free(module->rtt_types[i]);
        }
        wasm_runtime_free(module->rtt_types);
    }
#if WASM_ENABLE_STRINGREF != 0
    for (i = 0; i < WASM_TYPE_STRINGVIEWITER - WASM_TYPE_STRINGREF + 1; i++) {
        if (module->stringref_rtts[i])
            wasm_runtime_free(module->stringref_rtts[i]);
    }
#endif
#endif
#if WASM_ENABLE_BRANCH_HINTS != 0
    for (i = 0; i < module->function_count; i++) {
        // be carefull when adding more hints. This only works as long as
        // the hint structs have been allocated all at once as an array.
        // With only branch-hints at the moment, this is the case.
        if (module->function_hints != NULL && module->function_hints[i] != NULL)
            wasm_runtime_free(module->function_hints[i]);
    }
    if (module->function_hints != NULL)
        wasm_runtime_free(module->function_hints);
#endif
    wasm_runtime_free(module);
}

bool
wasm_loader_find_block_addr(WASMExecEnv *exec_env, BlockAddr *block_addr_cache,
                            const WASMFunction *func, const uint8 *start_addr,
                            const uint8 *code_end_addr, uint8 label_type,
                            uint8 **p_else_addr, uint8 **p_end_addr)
{
    const uint8 *p = start_addr, *p_end = code_end_addr;
    uint8 *else_addr = NULL;
    char error_buf[128];
    uint32 block_nested_depth = 1, count, i, j, t;
    uint32 error_buf_size = sizeof(error_buf);
    uint8 opcode, u8;
    /* zeroed only before the code is read: a hit of the cache, or of
       block_ends, is most of the calls */
    BlockAddr block_stack[16], *block;

    i = ((uintptr_t)start_addr) & (uintptr_t)(BLOCK_ADDR_CACHE_SIZE - 1);
    block = block_addr_cache + BLOCK_ADDR_CONFLICT_SIZE * i;

    for (j = 0; j < BLOCK_ADDR_CONFLICT_SIZE; j++) {
        if (block[j].start_addr == start_addr) {
            /* Cache hit */
            *p_else_addr = block[j].else_addr;
            *p_end_addr = block[j].end_addr;
            return true;
        }
    }

    /* Cache unhit */
#if WASM_HAS_BLOCK_ENDS != 0
    /* a legacy try looks for its handlers too, which have no entry */
    if (func
#if WASM_ENABLE_EXCE_HANDLING != 0
        && label_type != LABEL_TYPE_TRY
#endif
    ) {
        if (wasm_loader_lookup_block_end(block_addr_cache, func, start_addr,
                                         p_else_addr, p_end_addr))
            return true;
    }
#else
    (void)func;
#endif
    memset(block_stack, 0, sizeof(block_stack));
    block_stack[0].start_addr = start_addr;

    while (p < code_end_addr) {
        opcode = *p++;
        switch (opcode) {
            case WASM_OP_UNREACHABLE:
            case WASM_OP_NOP:
                break;

#if WASM_ENABLE_EXCE_HANDLING != 0
            case WASM_OP_TRY:
                u8 = read_uint8(p);
                if (block_nested_depth
                    < sizeof(block_stack) / sizeof(BlockAddr)) {
                    block_stack[block_nested_depth].start_addr = p;
                    block_stack[block_nested_depth].else_addr = NULL;
                }
                block_nested_depth++;
                break;
            case EXT_OP_TRY:
                skip_leb_uint32(p, p_end);
                if (block_nested_depth
                    < sizeof(block_stack) / sizeof(BlockAddr)) {
                    block_stack[block_nested_depth].start_addr = p;
                    block_stack[block_nested_depth].else_addr = NULL;
                }
                block_nested_depth++;
                break;
            case WASM_OP_CATCH:
                if (block_nested_depth == 1) {
                    *p_end_addr = (uint8 *)(p - 1);
                    /* stop search and return the address of the catch block */
                    return true;
                }
                break;
            case WASM_OP_CATCH_ALL:
                if (block_nested_depth == 1) {
                    *p_end_addr = (uint8 *)(p - 1);
                    /* stop search and return the address of the catch_all block
                     */
                    return true;
                }
                break;
            case WASM_OP_THROW:
                /* skip tag_index */
                skip_leb(p);
                break;
            case WASM_OP_RETHROW:
                /* skip depth */
                skip_leb(p);
                break;
            case WASM_OP_THROW_REF:
                break;
            case EXT_OP_TRY_TABLE:
            {
                uint32 clause_count, c;

                /* block type; unlike a plain block, the bytes of a multi-byte
                   one were not turned into NOPs, because the catch clauses
                   follow them */
                u8 = read_uint8(p);
                if (is_byte_a_type(u8)) {
#if WASM_ENABLE_GC != 0
                    if (wasm_is_type_multi_byte_type(u8)) {
                        /* heap type of (ref null ht) / (ref ht) */
                        skip_leb_int32(p, p_end);
                    }
#endif
                }
                else {
                    p--;
                    skip_leb_int32(p, p_end);
                }

                /* catch clauses */
                read_leb_uint32(p, p_end, clause_count);
                for (c = 0; c < clause_count; c++) {
                    uint8 clause_kind = read_uint8(p);
                    if (CATCH_KIND_HAS_TAG(clause_kind))
                        skip_leb_uint32(p, p_end); /* tag index */
                    skip_leb_uint32(p, p_end);     /* label index */
                }

                if (block_nested_depth
                    < sizeof(block_stack) / sizeof(BlockAddr)) {
                    block_stack[block_nested_depth].start_addr = p;
                    block_stack[block_nested_depth].else_addr = NULL;
                }
                block_nested_depth++;
                break;
            }
            case WASM_OP_DELEGATE:
                if (block_nested_depth == 1) {
                    *p_end_addr = (uint8 *)(p - 1);
                    return true;
                }
                else {
                    skip_leb(p);
                    /* the DELEGATE opcode ends the tryblock, */
                    block_nested_depth--;
                    if (block_nested_depth
                        < sizeof(block_stack) / sizeof(BlockAddr))
                        block_stack[block_nested_depth].end_addr =
                            (uint8 *)(p - 1);
                }
                break;
#endif /* end of WASM_ENABLE_EXCE_HANDLING != 0 */

            case WASM_OP_BLOCK:
            case WASM_OP_LOOP:
            case WASM_OP_IF:
            {
                /* block result type: 0x40/0x7F/0x7E/0x7D/0x7C */
                u8 = read_uint8(p);
                if (is_byte_a_type(u8)) {
#if WASM_ENABLE_GC != 0
                    if (wasm_is_type_multi_byte_type(u8)) {
                        /* the possible extra bytes of GC ref type have been
                           modified to OP_NOP, no need to resolve them again */
                    }
#endif
                }
                else {
                    p--;
                    /* block type */
                    skip_leb_int32(p, p_end);
                }
                if (block_nested_depth
                    < sizeof(block_stack) / sizeof(BlockAddr)) {
                    block_stack[block_nested_depth].start_addr = p;
                    block_stack[block_nested_depth].else_addr = NULL;
                }
                block_nested_depth++;
                break;
            }

            case EXT_OP_BLOCK:
            case EXT_OP_LOOP:
            case EXT_OP_IF:
                /* block type */
                skip_leb_int32(p, p_end);
                if (block_nested_depth
                    < sizeof(block_stack) / sizeof(BlockAddr)) {
                    block_stack[block_nested_depth].start_addr = p;
                    block_stack[block_nested_depth].else_addr = NULL;
                }
                block_nested_depth++;
                break;

            case WASM_OP_ELSE:
                if (label_type == LABEL_TYPE_IF && block_nested_depth == 1)
                    else_addr = (uint8 *)(p - 1);
                if (block_nested_depth - 1
                    < sizeof(block_stack) / sizeof(BlockAddr))
                    block_stack[block_nested_depth - 1].else_addr =
                        (uint8 *)(p - 1);
                break;

            case WASM_OP_END:
                if (block_nested_depth == 1) {
                    if (label_type == LABEL_TYPE_IF)
                        *p_else_addr = else_addr;
                    *p_end_addr = (uint8 *)(p - 1);

                    block_stack[0].end_addr = (uint8 *)(p - 1);
                    for (t = 0; t < sizeof(block_stack) / sizeof(BlockAddr)
                                && block_stack[t].start_addr;
                         t++)
                        wasm_loader_cache_block_addr(block_addr_cache,
                                                     block_stack + t);
                    return true;
                }
                else {
                    block_nested_depth--;
                    if (block_nested_depth
                        < sizeof(block_stack) / sizeof(BlockAddr))
                        block_stack[block_nested_depth].end_addr =
                            (uint8 *)(p - 1);
                }
                break;

            case WASM_OP_BR:
            case WASM_OP_BR_IF:
                skip_leb_uint32(p, p_end); /* labelidx */
                break;

            case WASM_OP_BR_TABLE:
                read_leb_uint32(p, p_end, count); /* label num */
#if WASM_ENABLE_FAST_INTERP != 0
                for (i = 0; i <= count; i++) /* labelidxs */
                    skip_leb_uint32(p, p_end);
#else
                p += count + 1;
                while (*p == WASM_OP_NOP)
                    p++;
#endif
                break;

#if WASM_ENABLE_FAST_INTERP == 0
            case EXT_OP_BR_TABLE_CACHE:
                read_leb_uint32(p, p_end, count); /* label num */
                while (*p == WASM_OP_NOP)
                    p++;
                break;
#endif

            case WASM_OP_RETURN:
                break;

            case WASM_OP_CALL:
#if WASM_ENABLE_TAIL_CALL != 0
            case WASM_OP_RETURN_CALL:
#endif
                skip_leb_uint32(p, p_end); /* funcidx */
                break;

            case WASM_OP_CALL_INDIRECT:
#if WASM_ENABLE_TAIL_CALL != 0
            case WASM_OP_RETURN_CALL_INDIRECT:
#endif
                skip_leb_uint32(p, p_end); /* typeidx */
#if WASM_ENABLE_CALL_INDIRECT_OVERLONG != 0 || WASM_ENABLE_GC != 0
                skip_leb_uint32(p, p_end); /* tableidx */
#else
                u8 = read_uint8(p); /* 0x00 */
#endif
                break;

#if WASM_ENABLE_GC != 0
            case WASM_OP_CALL_REF:
            case WASM_OP_RETURN_CALL_REF:
                skip_leb_uint32(p, p_end); /* typeidx */
                break;
#endif

            case WASM_OP_DROP:
            case WASM_OP_SELECT:
            case WASM_OP_DROP_64:
            case WASM_OP_SELECT_64:
#if WASM_ENABLE_SIMDE != 0
            case WASM_OP_SELECT_128:
#endif
                break;

#if WASM_ENABLE_REF_TYPES != 0 || WASM_ENABLE_GC != 0
            case WASM_OP_SELECT_T:
            {
                skip_leb_uint32(p, p_end); /* vec length */
                u8 = read_uint8(p);        /* typeidx */
                /* the possible extra bytes of GC ref type have been
                   modified to OP_NOP, no need to resolve them again */
                break;
            }

            case WASM_OP_TABLE_GET:
            case WASM_OP_TABLE_SET:
                skip_leb_uint32(p, p_end); /* table index */
                break;
            case WASM_OP_REF_NULL:
            {
                u8 = read_uint8(p); /* type */
                if (is_byte_a_type(u8)) {
#if WASM_ENABLE_GC != 0
                    if (wasm_is_type_multi_byte_type(u8)) {
                        /* the possible extra bytes of GC ref type have been
                           modified to OP_NOP, no need to resolve them again */
                    }
#endif
                }
                else {
                    p--;
                    skip_leb_uint32(p, p_end);
                }
                break;
            }
            case WASM_OP_REF_IS_NULL:
                break;
            case WASM_OP_REF_FUNC:
                skip_leb_uint32(p, p_end); /* func index */
                break;
#endif /* end of WASM_ENABLE_REF_TYPES != 0 || WASM_ENABLE_GC != 0 */

#if WASM_ENABLE_GC != 0
            case WASM_OP_REF_AS_NON_NULL:
            case WASM_OP_REF_EQ:
                break;
            case WASM_OP_BR_ON_NULL:
            case WASM_OP_BR_ON_NON_NULL:
                skip_leb_uint32(p, p_end); /* label index */
                break;
#endif /* end of WASM_ENABLE_GC != 0 */

            case WASM_OP_GET_LOCAL:
            case WASM_OP_SET_LOCAL:
            case WASM_OP_TEE_LOCAL:
            case WASM_OP_GET_GLOBAL:
            case WASM_OP_SET_GLOBAL:
            case WASM_OP_GET_GLOBAL_64:
            case WASM_OP_SET_GLOBAL_64:
#if WASM_ENABLE_SIMDE != 0
            case WASM_OP_GET_GLOBAL_V128:
            case WASM_OP_SET_GLOBAL_V128:
#endif
            case WASM_OP_SET_GLOBAL_AUX_STACK:
                skip_leb_uint32(p, p_end); /* local index */
                break;

            case EXT_OP_GET_LOCAL_FAST:
            case EXT_OP_SET_LOCAL_FAST:
            case EXT_OP_TEE_LOCAL_FAST:
#if WASM_ENABLE_GC != 0 && WASM_ENABLE_FAST_INTERP == 0
            case EXT_OP_GET_LOCAL_FAST_REF:
            case EXT_OP_SET_LOCAL_FAST_REF:
            case EXT_OP_TEE_LOCAL_FAST_REF:
#endif
                CHECK_BUF(p, p_end, 1);
                p++;
                break;

            case WASM_OP_I32_LOAD:
            case WASM_OP_I64_LOAD:
            case WASM_OP_F32_LOAD:
            case WASM_OP_F64_LOAD:
            case WASM_OP_I32_LOAD8_S:
            case WASM_OP_I32_LOAD8_U:
            case WASM_OP_I32_LOAD16_S:
            case WASM_OP_I32_LOAD16_U:
            case WASM_OP_I64_LOAD8_S:
            case WASM_OP_I64_LOAD8_U:
            case WASM_OP_I64_LOAD16_S:
            case WASM_OP_I64_LOAD16_U:
            case WASM_OP_I64_LOAD32_S:
            case WASM_OP_I64_LOAD32_U:
            case WASM_OP_I32_STORE:
            case WASM_OP_I64_STORE:
            case WASM_OP_F32_STORE:
            case WASM_OP_F64_STORE:
            case WASM_OP_I32_STORE8:
            case WASM_OP_I32_STORE16:
            case WASM_OP_I64_STORE8:
            case WASM_OP_I64_STORE16:
            case WASM_OP_I64_STORE32:
                skip_leb_align(p, p_end);      /* align */
                skip_leb_mem_offset(p, p_end); /* offset */
                break;

            case WASM_OP_MEMORY_SIZE:
            case WASM_OP_MEMORY_GROW:
                skip_leb_memidx(p, p_end); /* memidx */
                break;

            case WASM_OP_I32_CONST:
                skip_leb_int32(p, p_end);
                break;
            case WASM_OP_I64_CONST:
                skip_leb_int64(p, p_end);
                break;
            case WASM_OP_F32_CONST:
                p += sizeof(float32);
                break;
            case WASM_OP_F64_CONST:
                p += sizeof(float64);
                break;

            case WASM_OP_I32_EQZ:
            case WASM_OP_I32_EQ:
            case WASM_OP_I32_NE:
            case WASM_OP_I32_LT_S:
            case WASM_OP_I32_LT_U:
            case WASM_OP_I32_GT_S:
            case WASM_OP_I32_GT_U:
            case WASM_OP_I32_LE_S:
            case WASM_OP_I32_LE_U:
            case WASM_OP_I32_GE_S:
            case WASM_OP_I32_GE_U:
            case WASM_OP_I64_EQZ:
            case WASM_OP_I64_EQ:
            case WASM_OP_I64_NE:
            case WASM_OP_I64_LT_S:
            case WASM_OP_I64_LT_U:
            case WASM_OP_I64_GT_S:
            case WASM_OP_I64_GT_U:
            case WASM_OP_I64_LE_S:
            case WASM_OP_I64_LE_U:
            case WASM_OP_I64_GE_S:
            case WASM_OP_I64_GE_U:
            case WASM_OP_F32_EQ:
            case WASM_OP_F32_NE:
            case WASM_OP_F32_LT:
            case WASM_OP_F32_GT:
            case WASM_OP_F32_LE:
            case WASM_OP_F32_GE:
            case WASM_OP_F64_EQ:
            case WASM_OP_F64_NE:
            case WASM_OP_F64_LT:
            case WASM_OP_F64_GT:
            case WASM_OP_F64_LE:
            case WASM_OP_F64_GE:
            case WASM_OP_I32_CLZ:
            case WASM_OP_I32_CTZ:
            case WASM_OP_I32_POPCNT:
            case WASM_OP_I32_ADD:
            case WASM_OP_I32_SUB:
            case WASM_OP_I32_MUL:
            case WASM_OP_I32_DIV_S:
            case WASM_OP_I32_DIV_U:
            case WASM_OP_I32_REM_S:
            case WASM_OP_I32_REM_U:
            case WASM_OP_I32_AND:
            case WASM_OP_I32_OR:
            case WASM_OP_I32_XOR:
            case WASM_OP_I32_SHL:
            case WASM_OP_I32_SHR_S:
            case WASM_OP_I32_SHR_U:
            case WASM_OP_I32_ROTL:
            case WASM_OP_I32_ROTR:
            case WASM_OP_I64_CLZ:
            case WASM_OP_I64_CTZ:
            case WASM_OP_I64_POPCNT:
            case WASM_OP_I64_ADD:
            case WASM_OP_I64_SUB:
            case WASM_OP_I64_MUL:
            case WASM_OP_I64_DIV_S:
            case WASM_OP_I64_DIV_U:
            case WASM_OP_I64_REM_S:
            case WASM_OP_I64_REM_U:
            case WASM_OP_I64_AND:
            case WASM_OP_I64_OR:
            case WASM_OP_I64_XOR:
            case WASM_OP_I64_SHL:
            case WASM_OP_I64_SHR_S:
            case WASM_OP_I64_SHR_U:
            case WASM_OP_I64_ROTL:
            case WASM_OP_I64_ROTR:
            case WASM_OP_F32_ABS:
            case WASM_OP_F32_NEG:
            case WASM_OP_F32_CEIL:
            case WASM_OP_F32_FLOOR:
            case WASM_OP_F32_TRUNC:
            case WASM_OP_F32_NEAREST:
            case WASM_OP_F32_SQRT:
            case WASM_OP_F32_ADD:
            case WASM_OP_F32_SUB:
            case WASM_OP_F32_MUL:
            case WASM_OP_F32_DIV:
            case WASM_OP_F32_MIN:
            case WASM_OP_F32_MAX:
            case WASM_OP_F32_COPYSIGN:
            case WASM_OP_F64_ABS:
            case WASM_OP_F64_NEG:
            case WASM_OP_F64_CEIL:
            case WASM_OP_F64_FLOOR:
            case WASM_OP_F64_TRUNC:
            case WASM_OP_F64_NEAREST:
            case WASM_OP_F64_SQRT:
            case WASM_OP_F64_ADD:
            case WASM_OP_F64_SUB:
            case WASM_OP_F64_MUL:
            case WASM_OP_F64_DIV:
            case WASM_OP_F64_MIN:
            case WASM_OP_F64_MAX:
            case WASM_OP_F64_COPYSIGN:
            case WASM_OP_I32_WRAP_I64:
            case WASM_OP_I32_TRUNC_S_F32:
            case WASM_OP_I32_TRUNC_U_F32:
            case WASM_OP_I32_TRUNC_S_F64:
            case WASM_OP_I32_TRUNC_U_F64:
            case WASM_OP_I64_EXTEND_S_I32:
            case WASM_OP_I64_EXTEND_U_I32:
            case WASM_OP_I64_TRUNC_S_F32:
            case WASM_OP_I64_TRUNC_U_F32:
            case WASM_OP_I64_TRUNC_S_F64:
            case WASM_OP_I64_TRUNC_U_F64:
            case WASM_OP_F32_CONVERT_S_I32:
            case WASM_OP_F32_CONVERT_U_I32:
            case WASM_OP_F32_CONVERT_S_I64:
            case WASM_OP_F32_CONVERT_U_I64:
            case WASM_OP_F32_DEMOTE_F64:
            case WASM_OP_F64_CONVERT_S_I32:
            case WASM_OP_F64_CONVERT_U_I32:
            case WASM_OP_F64_CONVERT_S_I64:
            case WASM_OP_F64_CONVERT_U_I64:
            case WASM_OP_F64_PROMOTE_F32:
            case WASM_OP_I32_REINTERPRET_F32:
            case WASM_OP_I64_REINTERPRET_F64:
            case WASM_OP_F32_REINTERPRET_I32:
            case WASM_OP_F64_REINTERPRET_I64:
            case WASM_OP_I32_EXTEND8_S:
            case WASM_OP_I32_EXTEND16_S:
            case WASM_OP_I64_EXTEND8_S:
            case WASM_OP_I64_EXTEND16_S:
            case WASM_OP_I64_EXTEND32_S:
                break;

#if WASM_ENABLE_GC != 0
            case WASM_OP_GC_PREFIX:
            {
                uint32 opcode1;

                read_leb_uint32(p, p_end, opcode1);
                /* opcode1 was checked in wasm_loader_prepare_bytecode and
                   is no larger than UINT8_MAX */
                opcode = (uint8)opcode1;

                switch (opcode) {
                    case WASM_OP_STRUCT_NEW:
                    case WASM_OP_STRUCT_NEW_DEFAULT:
                        skip_leb_uint32(p, p_end); /* typeidx */
                        break;
                    case WASM_OP_STRUCT_GET:
                    case WASM_OP_STRUCT_GET_S:
                    case WASM_OP_STRUCT_GET_U:
                    case WASM_OP_STRUCT_SET:
                        skip_leb_uint32(p, p_end); /* typeidx */
                        skip_leb_uint32(p, p_end); /* fieldidx */
                        break;

                    case WASM_OP_ARRAY_NEW:
                    case WASM_OP_ARRAY_NEW_DEFAULT:
                    case WASM_OP_ARRAY_GET:
                    case WASM_OP_ARRAY_GET_S:
                    case WASM_OP_ARRAY_GET_U:
                    case WASM_OP_ARRAY_SET:
                    case WASM_OP_ARRAY_FILL:
                        skip_leb_uint32(p, p_end); /* typeidx */
                        break;
                    case WASM_OP_ARRAY_COPY:
                        skip_leb_uint32(p, p_end); /* typeidx1 */
                        skip_leb_uint32(p, p_end); /* typeidx2 */
                        break;
                    case WASM_OP_ARRAY_LEN:
                        break;
                    case WASM_OP_ARRAY_NEW_FIXED:
                    case WASM_OP_ARRAY_NEW_DATA:
                    case WASM_OP_ARRAY_NEW_ELEM:
                    case WASM_OP_ARRAY_INIT_DATA:
                    case WASM_OP_ARRAY_INIT_ELEM:
                        skip_leb_uint32(p, p_end); /* typeidx */
                        skip_leb_uint32(p, p_end); /* N/dataidx/elemidx */
                        break;

                    case WASM_OP_REF_I31:
                    case WASM_OP_I31_GET_S:
                    case WASM_OP_I31_GET_U:
                        break;

                    case WASM_OP_REF_TEST:
                    case WASM_OP_REF_CAST:
                    case WASM_OP_REF_TEST_NULLABLE:
                    case WASM_OP_REF_CAST_NULLABLE:
                        skip_leb_int32(p, p_end); /* heaptype */
                        break;
                    case WASM_OP_BR_ON_CAST:
                    case WASM_OP_BR_ON_CAST_FAIL:
                        p += sizeof(uint8);        /* castflag */
                        skip_leb_uint32(p, p_end); /* labelidx */
                        skip_leb_int32(p, p_end);  /* heaptype */
                        skip_leb_int32(p, p_end);  /* heaptype2 */
                        break;

                    case WASM_OP_ANY_CONVERT_EXTERN:
                    case WASM_OP_EXTERN_CONVERT_ANY:
                        break;

#if WASM_ENABLE_STRINGREF != 0
                    case WASM_OP_STRING_NEW_UTF8:
                    case WASM_OP_STRING_NEW_WTF16:
                    case WASM_OP_STRING_NEW_LOSSY_UTF8:
                    case WASM_OP_STRING_NEW_WTF8:
                        skip_leb_uint32(p, p_end); /* memory index 0x00 */
                        break;
                    case WASM_OP_STRING_CONST:
                        skip_leb_int32(p, p_end); /* contents */
                        break;
                    case WASM_OP_STRING_MEASURE_UTF8:
                    case WASM_OP_STRING_MEASURE_WTF8:
                    case WASM_OP_STRING_MEASURE_WTF16:
                        break;
                    case WASM_OP_STRING_ENCODE_UTF8:
                    case WASM_OP_STRING_ENCODE_WTF16:
                    case WASM_OP_STRING_ENCODE_LOSSY_UTF8:
                    case WASM_OP_STRING_ENCODE_WTF8:
                        skip_leb_uint32(p, p_end); /* memory index 0x00 */
                        break;
                    case WASM_OP_STRING_CONCAT:
                    case WASM_OP_STRING_EQ:
                    case WASM_OP_STRING_IS_USV_SEQUENCE:
                    case WASM_OP_STRING_AS_WTF8:
                    case WASM_OP_STRINGVIEW_WTF8_ADVANCE:
                        break;
                    case WASM_OP_STRINGVIEW_WTF8_ENCODE_UTF8:
                    case WASM_OP_STRINGVIEW_WTF8_ENCODE_LOSSY_UTF8:
                    case WASM_OP_STRINGVIEW_WTF8_ENCODE_WTF8:
                        skip_leb_uint32(p, p_end); /* memory index 0x00 */
                        break;
                    case WASM_OP_STRINGVIEW_WTF8_SLICE:
                    case WASM_OP_STRING_AS_WTF16:
                    case WASM_OP_STRINGVIEW_WTF16_LENGTH:
                    case WASM_OP_STRINGVIEW_WTF16_GET_CODEUNIT:
                        break;
                    case WASM_OP_STRINGVIEW_WTF16_ENCODE:
                        skip_leb_uint32(p, p_end); /* memory index 0x00 */
                        break;
                    case WASM_OP_STRINGVIEW_WTF16_SLICE:
                    case WASM_OP_STRING_AS_ITER:
                    case WASM_OP_STRINGVIEW_ITER_NEXT:
                    case WASM_OP_STRINGVIEW_ITER_ADVANCE:
                    case WASM_OP_STRINGVIEW_ITER_REWIND:
                    case WASM_OP_STRINGVIEW_ITER_SLICE:
                    case WASM_OP_STRING_NEW_UTF8_ARRAY:
                    case WASM_OP_STRING_NEW_WTF16_ARRAY:
                    case WASM_OP_STRING_NEW_LOSSY_UTF8_ARRAY:
                    case WASM_OP_STRING_NEW_WTF8_ARRAY:
                    case WASM_OP_STRING_ENCODE_UTF8_ARRAY:
                    case WASM_OP_STRING_ENCODE_WTF16_ARRAY:
                    case WASM_OP_STRING_ENCODE_LOSSY_UTF8_ARRAY:
                    case WASM_OP_STRING_ENCODE_WTF8_ARRAY:
                        break;
#endif /* end of WASM_ENABLE_STRINGREF != 0 */
                    default:
                        return false;
                }
                break;
            }
#endif /* end of WASM_ENABLE_GC != 0 */

            case WASM_OP_MISC_PREFIX:
            {
                uint32 opcode1;

                read_leb_uint32(p, p_end, opcode1);
                /* opcode1 was checked in wasm_loader_prepare_bytecode and
                   is no larger than UINT8_MAX */
                opcode = (uint8)opcode1;

                switch (opcode) {
                    case WASM_OP_I32_TRUNC_SAT_S_F32:
                    case WASM_OP_I32_TRUNC_SAT_U_F32:
                    case WASM_OP_I32_TRUNC_SAT_S_F64:
                    case WASM_OP_I32_TRUNC_SAT_U_F64:
                    case WASM_OP_I64_TRUNC_SAT_S_F32:
                    case WASM_OP_I64_TRUNC_SAT_U_F32:
                    case WASM_OP_I64_TRUNC_SAT_S_F64:
                    case WASM_OP_I64_TRUNC_SAT_U_F64:
                        break;
#if WASM_ENABLE_BULK_MEMORY != 0
                    case WASM_OP_MEMORY_INIT:
                        skip_leb_uint32(p, p_end);
                        skip_leb_memidx(p, p_end);
                        break;
                    case WASM_OP_DATA_DROP:
                        skip_leb_uint32(p, p_end);
                        break;
#endif /* WASM_ENABLE_BULK_MEMORY */
#if WASM_ENABLE_BULK_MEMORY_OPT != 0
                    case WASM_OP_MEMORY_COPY:
                        skip_leb_memidx(p, p_end);
                        skip_leb_memidx(p, p_end);
                        break;
                    case WASM_OP_MEMORY_FILL:
                        skip_leb_memidx(p, p_end);
                        break;
#endif /* WASM_ENABLE_BULK_MEMORY_OPT */
#if WASM_ENABLE_REF_TYPES != 0
                    case WASM_OP_TABLE_INIT:
                    case WASM_OP_TABLE_COPY:
                        /* tableidx */
                        skip_leb_uint32(p, p_end);
                        /* elemidx */
                        skip_leb_uint32(p, p_end);
                        break;
                    case WASM_OP_ELEM_DROP:
                        /* elemidx */
                        skip_leb_uint32(p, p_end);
                        break;
                    case WASM_OP_TABLE_SIZE:
                    case WASM_OP_TABLE_GROW:
                    case WASM_OP_TABLE_FILL:
                        skip_leb_uint32(p, p_end); /* table idx */
                        break;
#endif /* WASM_ENABLE_REF_TYPES */
                    default:
                        return false;
                }
                break;
            }

#if WASM_ENABLE_SIMD != 0
#if WASM_ENABLE_FAST_INTERP != 0
            case WASM_OP_SIMD_PREFIX:
            {
                uint32 opcode1;

                read_leb_uint32(p, p_end, opcode1);
                /* opcode1 was checked in wasm_loader_prepare_bytecode and
                   is no larger than UINT8_MAX */
                opcode = (uint8)opcode1;

                /* follow the order of enum WASMSimdEXTOpcode in wasm_opcode.h
                 */
                switch (opcode) {
                    case SIMD_v128_load:
                    case SIMD_v128_load8x8_s:
                    case SIMD_v128_load8x8_u:
                    case SIMD_v128_load16x4_s:
                    case SIMD_v128_load16x4_u:
                    case SIMD_v128_load32x2_s:
                    case SIMD_v128_load32x2_u:
                    case SIMD_v128_load8_splat:
                    case SIMD_v128_load16_splat:
                    case SIMD_v128_load32_splat:
                    case SIMD_v128_load64_splat:
                    case SIMD_v128_store:
                        /* memarg align */
                        skip_leb_uint32(p, p_end);
                        /* memarg offset */
                        skip_leb_mem_offset(p, p_end);
                        break;

                    case SIMD_v128_const:
                    case SIMD_v8x16_shuffle:
                        /* immByte[16] immLaneId[16] */
                        CHECK_BUF1(p, p_end, 16);
                        p += 16;
                        break;

                    case SIMD_i8x16_extract_lane_s:
                    case SIMD_i8x16_extract_lane_u:
                    case SIMD_i8x16_replace_lane:
                    case SIMD_i16x8_extract_lane_s:
                    case SIMD_i16x8_extract_lane_u:
                    case SIMD_i16x8_replace_lane:
                    case SIMD_i32x4_extract_lane:
                    case SIMD_i32x4_replace_lane:
                    case SIMD_i64x2_extract_lane:
                    case SIMD_i64x2_replace_lane:
                    case SIMD_f32x4_extract_lane:
                    case SIMD_f32x4_replace_lane:
                    case SIMD_f64x2_extract_lane:
                    case SIMD_f64x2_replace_lane:
                        /* ImmLaneId */
                        CHECK_BUF(p, p_end, 1);
                        p++;
                        break;

                    case SIMD_v128_load8_lane:
                    case SIMD_v128_load16_lane:
                    case SIMD_v128_load32_lane:
                    case SIMD_v128_load64_lane:
                    case SIMD_v128_store8_lane:
                    case SIMD_v128_store16_lane:
                    case SIMD_v128_store32_lane:
                    case SIMD_v128_store64_lane:
                        /* memarg align */
                        skip_leb_uint32(p, p_end);
                        /* memarg offset */
                        skip_leb_mem_offset(p, p_end);
                        /* ImmLaneId */
                        CHECK_BUF(p, p_end, 1);
                        p++;
                        break;

                    case SIMD_v128_load32_zero:
                    case SIMD_v128_load64_zero:
                        /* memarg align */
                        skip_leb_uint32(p, p_end);
                        /* memarg offset */
                        skip_leb_mem_offset(p, p_end);
                        break;

                    default:
                        /*
                         * since latest SIMD specific used almost every value
                         * from 0x00 to 0xff, the default branch will present
                         * all opcodes without imm
                         * https://github.com/WebAssembly/simd/blob/main/proposals/simd/NewOpcodes.md
                         */
                        break;
                }
                break;
            }
#endif
#endif /* end of WASM_ENABLE_SIMD */

#if WASM_ENABLE_SHARED_MEMORY != 0
            case WASM_OP_ATOMIC_PREFIX:
            {
                uint32 opcode1;

                /* atomic_op (u32_leb) + memarg (2 u32_leb) */
                read_leb_uint32(p, p_end, opcode1);
                /* opcode1 was checked in wasm_loader_prepare_bytecode and
                   is no larger than UINT8_MAX */
                opcode = (uint8)opcode1;

                if (opcode != WASM_OP_ATOMIC_FENCE) {
                    skip_leb_uint32(p, p_end);     /* align */
                    skip_leb_mem_offset(p, p_end); /* offset */
                }
                else {
                    /* atomic.fence doesn't have memarg */
                    p++;
                }
                break;
            }
#endif

            default:
                return false;
        }
    }

    (void)u8;
    (void)exec_env;
    return false;
fail:
    return false;
}

#if WASM_ENABLE_FAST_INTERP != 0

#if WASM_DEBUG_PREPROCESSOR != 0
#define LOG_OP(...) os_printf(__VA_ARGS__)
#else
#define LOG_OP(...) (void)0
#endif

/* Maximum number of entries in the const table for which a full
 * scan is performed. This is to avoid an O(n^2) behavior for large
 * tables. Entries beyond this limit are appended without scanning.
 */
#define FAST_INTERP_CONST_DEDUP_SCAN_MAX 32

#define PATCH_ELSE 0
#define PATCH_END 1

/* An instruction that copies a value from src to dst, then jumps, or only
   does one of them. A return may take its place, see return_at_exits. */
typedef struct LoaderJump {
    /* where its label ends, or 0 if it has to stay as it is */
    uint32 label_end;
    int16 src;
    int16 dst;
    /* it doesn't jump, and the code goes on after it */
    bool falls_through;
} LoaderJump;

typedef struct BranchBlockPatch {
    struct BranchBlockPatch *next;
    uint8 patch_type;
    uint8 *code_compiled;
    LoaderJump jump;
} BranchBlockPatch;
#endif

typedef struct BranchBlock {
    uint8 label_type;
    BlockType block_type;
    uint8 *start_addr;
    uint8 *else_addr;
    uint8 *end_addr;
    uint32 stack_cell_num;
#if WASM_ENABLE_GC != 0
    uint32 reftype_map_num;
    /* Indicate which local is used inside current block, used to validate
     * local.get with non-nullable ref types */
    uint8 *local_use_mask;
    uint32 local_use_mask_size;
#endif
#if WASM_ENABLE_FAST_INTERP != 0
    uint16 dynamic_offset;
    /* the next cell once the block ends, without its params and results */
    uint16 outer_dynamic_offset;
    /* where the body of a loop, or of a try_table, starts in the compiled
       code */
    uint8 *code_compiled;
    BranchBlockPatch *patch_list;
    /* This is used to save params frame_offset of of if block */
    int16 *param_frame_offsets;
    /* This is used to recover the dynamic offset for else branch,
     * and also to remember the start offset of dynamic space which
     * stores the block arguments for loop block, so we can use it
     * to copy the stack operands to the loop block's arguments in
     * wasm_loader_emit_br_info for opcode br. */
    uint16 start_dynamic_offset;
#if WASM_ENABLE_EXCE_HANDLING != 0
    /* for a try_table: its clauses in ctx->eh_clauses */
    uint32 eh_first_clause;
    uint32 eh_clause_count;
    /* The last catch clause that goes to the end of the block, its index in
       ctx->eh_clauses plus 1, or 0; prev_catch of each one is the one before
       until the block ends (see set_catch_targets) */
    uint32 eh_last_catch;
#endif
#endif

    /* Indicate the operand stack is in polymorphic state.
     * If the opcode is one of unreachable/br/br_table/return, stack is marked
     * to polymorphic state until the block's 'end' opcode is processed.
     * If stack is in polymorphic state and stack is empty, instruction can
     * pop any type of value directly without decreasing stack top pointer
     * and stack cell num. */
    bool is_stack_polymorphic;
#if WASM_HAS_BLOCK_ENDS != 0
    /* a block, if or try_table: its entry in ctx->block_ends plus 1; 0 for
       the others */
    uint32 block_end_idx;
#endif
} BranchBlock;

#if WASM_ENABLE_FAST_INTERP != 0
/* A constant of the function: its value, the raw bytes of a float, and the
   offset of its cells from the frame's lp, which is negative; 0 in a free
   slot of the table */
typedef struct LoaderConst {
    uint64 value;
    int16 offset;
    bool is_64_bit;
} LoaderConst;

#if WASM_HAS_ACC != 0
typedef struct AccValue {
    /* the cell that has the value too, or NO_ACC_CELL */
    int16 cell;
    /* whether it is an f32 or f64, which have registers of their own */
    bool is_float;
} AccValue;
#endif

/* What an instruction left in the compiled code, for the next one to change.
   The positions are offsets from the start of the code, and hold in the
   traverse that only measures too. label and label_end are those the
   instruction starts with: replace_gc_prefix and emit_plain_br_if update
   label, join_instr updates both, and what emits the label again further on,
   such as a switch of memory or a copy of a local, or gives it a form that
   reads acc, updates neither. */
typedef struct LoaderInstr {
    uint8 opcode;
#if WASM_HAS_ACC != 0
    /* what is in acc before it */
    AccValue acc;
#endif
    /* the opcode after a GC prefix */
    uint32 opcode1;
    /* the opcode of its label, not the prefix if it goes without one */
    uint32 label;
    /* where its label ends and the operands start */
    uint32 label_end;
    /* how many results took new cells, and where the offset of the last is */
    uint32 result_count;
    uint32 result_pos;
} LoaderInstr;
#endif

#if WASM_ENABLE_FAST_INTERP != 0
#if WASM_HAS_WIDE_OPCODES != 0 && UINTPTR_MAX == UINT64_MAX \
    && WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS != 0
#define ALIGN_CODE_ADDRESSES 1
#else
#define ALIGN_CODE_ADDRESSES 0
#endif
/* All that follows a jump or a call waits for the load of its target, the
   address in the code. One that crosses a cache line made a short loop up to
   20% slower, so the code starts where the fewest cross: some steps into its
   block, if need be. A step is the alignment of a block. */
#define CODE_STEP 8
#define CODE_STEPS_PER_LINE 8
#endif

struct WASMLoaderContext {
    /* frame ref stack */
    uint8 *frame_ref;
    uint32 stack_cell_num;
    uint32 max_stack_cell_num;
#if WASM_ENABLE_GC != 0
    /* frame reftype map stack */
    WASMRefTypeMap *frame_reftype_map;
    uint32 reftype_map_num;
    /* Current module */
    WASMModule *module;
    /* Always point to local variable ref_type of
       wasm_loader_prepare_bytecode */
    WASMRefType *ref_type_tmp;
    /* The module's own copy of ref_type_tmp, when the code that filled it
       already had that pointer: the next push takes it */
    WASMRefType *ref_type_canon;
#endif

    /* frame csp stack */
    BranchBlock *frame_csp;
    uint32 csp_num;
    uint32 max_csp_num;

#if WASM_ENABLE_FAST_INTERP != 0
    /* frame offset stack */
    int16 *frame_offset;
    int16 *frame_offset_bottom;
    int16 *frame_offset_boundary;
    uint32 frame_offset_size;
    int16 dynamic_offset;
    int16 start_dynamic_offset;
    int16 max_dynamic_offset;
    /* An operand of 8 bytes or more starts at an even cell, so that it doesn't
       cross the end of a page, unless it has to follow another one. It may
       leave a cell empty for each one. */
    bool align_operands;

    /* The copies of locals, or preserved locals, take the cells from
       preserved_local_offset up to preserved_end, the last one first. They
       come after the cells of the operands, whose number is known only at
       the end: until then they are the last an int16 can address, and
       relocate_code moves them. */
    int16 preserved_local_offset;
    int16 preserved_end;
    /* A flag for each cell of the params and locals: whether a block sets the
       local while an operand from before the block reads it, so the operand
       needs a copy. NULL until a traverse finds one. */
    uint8 *locals_set_in_blocks;
    /* the traverse found some, or that the hot memory isn't the one its code
       expects, so it has to be done again */
    bool redo_traverse;
    /* No operand is a local: a local.get copies the local to the cells of
       the operand, so no local needs a copy. A traverse whose copies don't
       fit in what an int16 addresses sets copy_local_gets_next, and the
       traverse done again takes it at wasm_loader_ctx_reinit: a traverse
       never changes mode halfway. */
    bool copy_local_gets;
    bool copy_local_gets_next;

    /* The load only validates the function: there is no offset stack, and no
       constant is collected */
    bool validate_only;

    /* The constants of the function, a hash table of 1 << const_table_bits
       slots. Each one takes the cells below those found before it, so its
       offset doesn't depend on how many there are in the end. */
    LoaderConst *consts;
    uint32 const_table_bits;
    uint32 const_num;
    uint32 const_cell_num;
    /* the offset of the free half of the last pair of cells, or 0 */
    int16 free_const_offset;

    /* processed code, from code_compiled on, which the context owns until
       the function gets it */
    uint8 *code_compiled;
    uint8 *p_code_compiled;
    uint8 *p_code_compiled_end;
    uint32 code_compiled_size;
    /* If the last opcode will be dropped, the peak memory usage will be larger
     * than the final code_compiled_size, we record the peak size to ensure
     * there will not be invalid memory access during second traverse */
    uint32 code_compiled_peak_size;
    /* the bytes of the block of code_compiled before it */
    uint8 code_padding;
#if ALIGN_CODE_ADDRESSES != 0
    /* What the addresses in calls add to get_code_start_costs */
    uint32 call_costs[CODE_STEPS_PER_LINE];
#endif

    /* the instruction being loaded, and the one before it */
    LoaderInstr instr;
    LoaderInstr last_instr;

#if WASM_HAS_WIDE_OPCODES != 0
    /* Where the code of the last copy of one or two cells ends, for a copy
       right after it to join it, or 0 if none can, and how many cells it
       copies. None can past the start or the end of a block, where a jump may
       go; none goes to the start of a try_table. */
    uint32 copy_end;
    uint32 copy_cell_num;
    /* The last i32.shr_u, for an i32.and to join it, and the cell of its
       result. result_count is 0 if none can, as with copy_end. */
    LoaderInstr shift;
    int16 shift_result;
#endif
#if WASM_HAS_ACC != 0
    /* Where the last instruction that left its result in acc ends, or 0 if
       there is none or a jump may go there, and where the offset of the result
       is: a local.set may still change it */
    uint32 acc_end;
    uint32 acc_result_pos;
    bool acc_is_float;
#endif

    /* The first traverse emits the code, into a buffer whose size is a guess.
       If nothing stops it (see stop_emitting), no other has to measure, and
       the code moves to a block of its size: code_ptrs lists where it holds an
       address of itself, and preserved_uses the offset of a preserved
       local. */
    bool one_traverse;
    uint32 *code_ptrs;
    uint32 code_ptr_count;
    uint32 code_ptr_max;
    uint32 *preserved_uses;
    uint32 preserved_use_count;
    uint32 preserved_use_max;

    /* the jumps to the code at exit_target, and the copies that lead there */
    LoaderJump *exits;
    uint32 exit_count;
    uint32 exit_max;
    uint32 exit_target;

#if WASM_ENABLE_EXCE_HANDLING != 0
    /* The try_tables and catch clauses of the traverse that emits, handed to
       the function at its end */
    WASMFastEHHandler *eh_handlers;
    uint32 eh_handler_count;
    uint32 eh_handler_max;
    WASMFastEHClause *eh_clauses;
    uint32 eh_clause_count;
    uint32 eh_clause_max;
#endif
#endif

#if WASM_HAS_BLOCK_ENDS != 0
    uint32 block_end_count;
#endif
#if WASM_ENABLE_GC != 0
    /* The stack maps of the function, of the traverse that emits in the fast
       interpreter, handed to the function at its end; the last one's code_end
       stays open until the next instruction. Their memory is kept below. */
    uint32 gc_stack_map_count;
    uint32 gc_stack_map_cell_count;
    /* Where the cells written last start: a map whose cells begin with
       them shares them, so a stack that grows or shrinks one reference at
       a time costs one cell per map, not its whole depth */
    uint32 gc_stack_map_run;
#endif

    /* From here on is what wasm_loader_ctx_reset keeps, the memory of the
       context. frame_ref_bottom is the first. */
    uint8 *frame_ref_bottom;
    uint8 *frame_ref_boundary;
    uint32 frame_ref_size;

    uint32 frame_csp_size;
    BranchBlock *frame_csp_bottom;
    BranchBlock *frame_csp_boundary;

#if WASM_ENABLE_GC != 0
    WASMRefTypeMap *frame_reftype_map_bottom;
    WASMRefTypeMap *frame_reftype_map_boundary;
    uint32 frame_reftype_map_size;

    /* The reference type of each parameter and local, by its index, NULL for
       the others: only multi-byte types have one. The array has room for
       local_ref_type_max. */
    uint32 local_ref_type_max;
    WASMRefType **local_ref_types;

    WASMGCStackMap *gc_stack_maps;
    uint32 gc_stack_map_max;
    uint16 *gc_stack_map_cells;
    uint32 gc_stack_map_cell_max;
#endif
#if WASM_ENABLE_FAST_INTERP != 0 && WASM_ENABLE_MULTI_MEMORY != 0
    /* The accesses to each memory the traverses count, to pick the
       function's hot memory; NULL when the module has a single memory */
    uint32 *memory_access_counts;
#endif
#if WASM_HAS_BLOCK_ENDS != 0
    /* the blocks of the function that are large or still open, in the order
       they start, for func->block_ends */
    WASMBlockEnd *block_ends;
    uint32 block_end_max;
#endif
};

#define CHECK_CSP_PUSH()                                                  \
    do {                                                                  \
        if (ctx->frame_csp >= ctx->frame_csp_boundary) {                  \
            MEM_REALLOC(                                                  \
                ctx->frame_csp_bottom, ctx->frame_csp_size,               \
                (uint32)(ctx->frame_csp_size + 8 * sizeof(BranchBlock))); \
            ctx->frame_csp_size += (uint32)(8 * sizeof(BranchBlock));     \
            ctx->frame_csp_boundary =                                     \
                ctx->frame_csp_bottom                                     \
                + ctx->frame_csp_size / sizeof(BranchBlock);              \
            ctx->frame_csp = ctx->frame_csp_bottom + ctx->csp_num;        \
        }                                                                 \
    } while (0)

#define CHECK_CSP_POP()                                             \
    do {                                                            \
        if (ctx->csp_num < 1) {                                     \
            set_error_buf(error_buf, error_buf_size,                \
                          "type mismatch: "                         \
                          "expect data but block stack was empty"); \
            goto fail;                                              \
        }                                                           \
    } while (0)

#if defined(__GNUC__) || defined(__clang__)
#define LOADER_ALWAYS_INLINE inline __attribute__((always_inline))
#else
#define LOADER_ALWAYS_INLINE inline
#endif

#if WASM_ENABLE_FAST_INTERP != 0
/* Whether a traverse only validates, and so emits nothing. The body of
   wasm_loader_prepare_bytecode has it as a constant (PREPARE_SPECIALIZED),
   so that the copy that only validates leaves out what emits. */
#define VALIDATE_ONLY(ctx) ((ctx)->validate_only)
/* Only the lazy translation validates without translating. The copy costs
   some 40 KB of code, which a build for size (-Os) goes without */
#if WASM_ENABLE_LAZY_TRANSLATION != 0 && !defined(__OPTIMIZE_SIZE__)
#define PREPARE_SPECIALIZED 1
#endif
#endif

#if WASM_ENABLE_FAST_INTERP != 0
/* The rare path of a small function is WASM_NOINLINE: inlined, it would make
   every call save the registers that only it needs */

/* Make room for needed more cells, which the stack doesn't have */
static WASM_NOINLINE bool
grow_frame_offset(WASMLoaderContext *ctx, uint32 needed, char *error_buf,
                  uint32 error_buf_size)
{
    uint32 cell_num = (uint32)(ctx->frame_offset - ctx->frame_offset_bottom);
    uint32 size = align_uint((cell_num + needed) * (uint32)sizeof(int16), 16);

    MEM_REALLOC(ctx->frame_offset_bottom, ctx->frame_offset_size, size);
    ctx->frame_offset_size = size;
    ctx->frame_offset_boundary =
        ctx->frame_offset_bottom + ctx->frame_offset_size / sizeof(int16);
    ctx->frame_offset = ctx->frame_offset_bottom + cell_num;
    return true;
fail:
    return false;
}

static bool
check_offset_pop(WASMLoaderContext *ctx, uint32 cells)
{
    if (ctx->frame_offset - cells < ctx->frame_offset_bottom)
        return false;
    return true;
}

/* Where the next operand, of the type, starts: at the next cell, or past it if
   that is an odd one and the operand should not start there */
static inline int16
next_operand_offset(const WASMLoaderContext *ctx, uint8 type)
{
    /* past INT16_MAX no operand fits, and pushing one fails */
    if (ctx->align_operands && ctx->dynamic_offset % 2 != 0
        && ctx->dynamic_offset < INT16_MAX
        && wasm_value_type_cell_num(type) > 1)
        return ctx->dynamic_offset + 1;
    return ctx->dynamic_offset;
}

/* Whether a value at offset sits in a dynamic cell, one that the operand
   gives back when it leaves the stack */
static inline bool
is_dynamic_offset(const WASMLoaderContext *ctx, int16 offset)
{
    return offset >= ctx->start_dynamic_offset
           && offset < ctx->max_dynamic_offset;
}

static void
free_label_patch_list(BranchBlock *frame_csp)
{
    BranchBlockPatch *label_patch = frame_csp->patch_list;
    BranchBlockPatch *next;
    while (label_patch != NULL) {
        next = label_patch->next;
        wasm_runtime_free(label_patch);
        label_patch = next;
    }
    frame_csp->patch_list = NULL;
}

static void
free_all_label_patch_lists(BranchBlock *frame_csp, uint32 csp_num)
{
    BranchBlock *tmp_csp = frame_csp;
    uint32 i;

    for (i = 0; i < csp_num; i++) {
        free_label_patch_list(tmp_csp);
        tmp_csp++;
    }
}

static void
free_all_label_param_frame_offsets(BranchBlock *frame_csp, uint32 csp_num)
{
    BranchBlock *tmp_csp = frame_csp;
    uint32 i;

    for (i = 0; i < csp_num; i++) {
        if (tmp_csp->param_frame_offsets)
            wasm_runtime_free(tmp_csp->param_frame_offsets);
        tmp_csp++;
    }
}
#endif /* end of WASM_ENABLE_FAST_INTERP */

#if WASM_ENABLE_GC != 0
static bool
wasm_loader_init_local_use_masks(WASMLoaderContext *ctx, uint32 local_count,
                                 char *error_buf, uint32 error_buf_size)
{
    BranchBlock *current_csp = ctx->frame_csp - 1;
    uint32 local_mask_size;

    bh_assert(local_count > 0);

    /* if current_csp->local_use_mask is not NULL, then it is re-init masks for
     * else or catch, we don't need to allocate memory again */
    if (!current_csp->local_use_mask) {
        local_mask_size = (local_count + 7) / 8;
        if (!(current_csp->local_use_mask =
                  loader_malloc(local_mask_size, error_buf, error_buf_size))) {
            return false;
        }
        current_csp->local_use_mask_size = local_mask_size;
    }
    else {
        local_mask_size = current_csp->local_use_mask_size;
    }

    if (current_csp->label_type != LABEL_TYPE_FUNCTION) {
        /* For non-function blocks, inherit the use status from parent block */
        BranchBlock *parent_csp = current_csp - 1;

        bh_assert(parent_csp >= ctx->frame_csp_bottom);
        bh_assert(parent_csp->local_use_mask);

        bh_memcpy_s(current_csp->local_use_mask, local_mask_size,
                    parent_csp->local_use_mask, local_mask_size);
    }

    return true;
}

static void
wasm_loader_destroy_curr_local_use_masks(WASMLoaderContext *ctx)
{
    BranchBlock *current_csp = ctx->frame_csp - 1;

    bh_assert(current_csp->local_use_mask
              || current_csp->local_use_mask_size == 0);

    if (current_csp->local_use_mask) {
        wasm_runtime_free(current_csp->local_use_mask);
    }

    current_csp->local_use_mask = NULL;
    current_csp->local_use_mask_size = 0;
}

static void
wasm_loader_clean_all_local_use_masks(WASMLoaderContext *ctx)
{
    BranchBlock *tmp_csp = ctx->frame_csp_bottom;
    uint32 i;

    for (i = 0; i < ctx->csp_num; i++) {
        if (tmp_csp->local_use_mask) {
            wasm_runtime_free(tmp_csp->local_use_mask);
            tmp_csp->local_use_mask = NULL;
            tmp_csp->local_use_mask_size = 0;
        }
        tmp_csp++;
    }
}

static void
wasm_loader_mask_local(WASMLoaderContext *ctx, uint32 index)
{
    BranchBlock *current_csp = ctx->frame_csp - 1;
    uint32 byte_offset = index / 8;
    uint32 bit_offset = index % 8;

    bh_assert(byte_offset < current_csp->local_use_mask_size);
    bh_assert(current_csp->local_use_mask);

    current_csp->local_use_mask[byte_offset] |= (1 << bit_offset);
}

static bool
wasm_loader_get_local_status(WASMLoaderContext *ctx, uint32 index)
{
    BranchBlock *current_csp = ctx->frame_csp - 1;
    uint32 byte_offset = index / 8;
    uint32 bit_offset = index % 8;

    bh_assert(byte_offset < current_csp->local_use_mask_size);
    bh_assert(current_csp->local_use_mask);

    return (current_csp->local_use_mask[byte_offset] & (1 << bit_offset))
               ? true
               : false;
}
#endif /* end of WASM_ENABLE_GC != 0 */

/* Free what the blocks still open own: there are some when the function is
   invalid */
static void
free_open_blocks(WASMLoaderContext *ctx)
{
#if WASM_ENABLE_FAST_INTERP != 0
    free_all_label_patch_lists(ctx->frame_csp_bottom, ctx->csp_num);
    free_all_label_param_frame_offsets(ctx->frame_csp_bottom, ctx->csp_num);
#endif
#if WASM_ENABLE_GC != 0
    wasm_loader_clean_all_local_use_masks(ctx);
#endif
    (void)ctx;
}

static void
wasm_loader_ctx_destroy(WASMLoaderContext *ctx)
{
    if (ctx) {
        if (ctx->frame_ref_bottom)
            wasm_runtime_free(ctx->frame_ref_bottom);
#if WASM_ENABLE_GC != 0
        if (ctx->frame_reftype_map_bottom)
            wasm_runtime_free(ctx->frame_reftype_map_bottom);
        if (ctx->local_ref_types)
            wasm_runtime_free(ctx->local_ref_types);
        if (ctx->gc_stack_maps)
            wasm_runtime_free(ctx->gc_stack_maps);
        if (ctx->gc_stack_map_cells)
            wasm_runtime_free(ctx->gc_stack_map_cells);
#endif
        if (ctx->frame_csp_bottom) {
            free_open_blocks(ctx);
            wasm_runtime_free(ctx->frame_csp_bottom);
        }
#if WASM_HAS_BLOCK_ENDS != 0
        if (ctx->block_ends)
            wasm_runtime_free(ctx->block_ends);
#endif
#if WASM_ENABLE_FAST_INTERP != 0
        if (ctx->code_compiled)
            wasm_runtime_free(ctx->code_compiled - ctx->code_padding);
        if (ctx->frame_offset_bottom)
            wasm_runtime_free(ctx->frame_offset_bottom);
        if (ctx->consts)
            wasm_runtime_free(ctx->consts);
        if (ctx->code_ptrs)
            wasm_runtime_free(ctx->code_ptrs);
        if (ctx->preserved_uses)
            wasm_runtime_free(ctx->preserved_uses);
        if (ctx->exits)
            wasm_runtime_free(ctx->exits);
        if (ctx->locals_set_in_blocks)
            wasm_runtime_free(ctx->locals_set_in_blocks);
#if WASM_ENABLE_EXCE_HANDLING != 0
        if (ctx->eh_handlers)
            wasm_runtime_free(ctx->eh_handlers);
        if (ctx->eh_clauses)
            wasm_runtime_free(ctx->eh_clauses);
#endif
#if WASM_ENABLE_MULTI_MEMORY != 0
        if (ctx->memory_access_counts)
            wasm_runtime_free(ctx->memory_access_counts);
#endif
#endif
        wasm_runtime_free(ctx);
    }
}

static WASMLoaderContext *
wasm_loader_ctx_create(char *error_buf, uint32 error_buf_size)
{
    WASMLoaderContext *loader_ctx =
        loader_malloc(sizeof(WASMLoaderContext), error_buf, error_buf_size);
    if (!loader_ctx)
        return NULL;

    loader_ctx->frame_ref_size = 32;
    if (!(loader_ctx->frame_ref_bottom = loader_ctx->frame_ref = loader_malloc(
              loader_ctx->frame_ref_size, error_buf, error_buf_size)))
        goto fail;
    loader_ctx->frame_ref_boundary = loader_ctx->frame_ref_bottom + 32;

#if WASM_ENABLE_GC != 0
    loader_ctx->frame_reftype_map_size = sizeof(WASMRefTypeMap) * 16;
    if (!(loader_ctx->frame_reftype_map_bottom = loader_ctx->frame_reftype_map =
              loader_malloc(loader_ctx->frame_reftype_map_size, error_buf,
                            error_buf_size)))
        goto fail;
    loader_ctx->frame_reftype_map_boundary =
        loader_ctx->frame_reftype_map_bottom + 16;
#endif

    loader_ctx->frame_csp_size = sizeof(BranchBlock) * 8;
    if (!(loader_ctx->frame_csp_bottom = loader_ctx->frame_csp = loader_malloc(
              loader_ctx->frame_csp_size, error_buf, error_buf_size)))
        goto fail;
    loader_ctx->frame_csp_boundary = loader_ctx->frame_csp_bottom + 8;
    return loader_ctx;

fail:
    wasm_loader_ctx_destroy(loader_ctx);
    return NULL;
}

/* Make the context that validated a function as a new one, but with the
   memory it has */
static void
wasm_loader_ctx_reset(WASMLoaderContext *ctx)
{
    free_open_blocks(ctx);
#if WASM_ENABLE_FAST_INTERP != 0
    /* the validation makes nothing else */
    bh_assert(!ctx->frame_offset_bottom && !ctx->consts && !ctx->code_compiled);
#endif

    memset(ctx, 0, offsetof(WASMLoaderContext, frame_ref_bottom));
    ctx->frame_ref = ctx->frame_ref_bottom;
    ctx->frame_csp = ctx->frame_csp_bottom;
#if WASM_ENABLE_GC != 0
    ctx->frame_reftype_map = ctx->frame_reftype_map_bottom;
#endif
}

/* Set the context, a new one or one that was reset, to load the function */
static bool
wasm_loader_ctx_init(WASMLoaderContext *loader_ctx, WASMFunction *func,
                     PrepareMode mode, char *error_buf, uint32 error_buf_size)
{
#if WASM_ENABLE_FAST_INTERP != 0
    loader_ctx->validate_only = mode == PREPARE_VALIDATE;
    loader_ctx->align_operands = mode != PREPARE_TRANSLATE_MEASURED;
    /* the load placed the locals */
    if (mode == PREPARE_TRANSLATE_MEASURED)
        wasm_loader_place_locals(func, false);
    if (!loader_ctx->validate_only) {
        loader_ctx->frame_offset_size = sizeof(int16) * 32;
        if (!(loader_ctx->frame_offset_bottom = loader_ctx->frame_offset =
                  loader_malloc(loader_ctx->frame_offset_size, error_buf,
                                error_buf_size)))
            return false;
        loader_ctx->frame_offset_boundary =
            loader_ctx->frame_offset_bottom + 32;

        loader_ctx->const_table_bits = 4;
        if (!(loader_ctx->consts = loader_malloc(
                  sizeof(LoaderConst) << loader_ctx->const_table_bits,
                  error_buf, error_buf_size)))
            return false;
    }

    if (func->param_cell_num >= (int32)INT16_MAX - func->local_cell_num) {
        set_error_buf(error_buf, error_buf_size,
                      "fast interpreter offset overflow");
        return false;
    }

    loader_ctx->start_dynamic_offset = loader_ctx->dynamic_offset =
        loader_ctx->max_dynamic_offset =
            func->param_cell_num + func->local_cell_num;
#endif
    (void)loader_ctx;
    (void)func;
    (void)mode;
    return true;
}

#if WASM_ENABLE_GC != 0
/* Set the reference types of the params and locals, if any has one that a byte
   can't describe. *p_mask_count gets the count of locals if one of them is non
   nullable. */
static bool
init_local_ref_types(WASMLoaderContext *ctx, const WASMFunction *func,
                     uint32 *p_mask_count, char *error_buf,
                     uint32 error_buf_size)
{
    const WASMFuncType *type = func->func_type;
    const WASMRefTypeMap *map;
    uint64 count = (uint64)type->param_count + func->local_count;
    uint32 i;

    /* the function type's maps go on with its results */
    if (type->result_ref_type_maps <= type->ref_type_maps
        && func->local_ref_type_map_count == 0)
        return true;

    if (count > ctx->local_ref_type_max) {
        if (ctx->local_ref_types)
            wasm_runtime_free(ctx->local_ref_types);
        ctx->local_ref_type_max = 0;
        if (!(ctx->local_ref_types = loader_malloc(
                  sizeof(WASMRefType *) * count, error_buf, error_buf_size)))
            return false;
        ctx->local_ref_type_max = (uint32)count;
    }
    else
        memset(ctx->local_ref_types, 0, sizeof(WASMRefType *) * (uint32)count);

    for (map = type->ref_type_maps; map < type->result_ref_type_maps; map++)
        ctx->local_ref_types[map->index] = map->ref_type;
    for (i = 0; i < func->local_ref_type_map_count; i++) {
        map = func->local_ref_type_maps + i;
        ctx->local_ref_types[type->param_count + map->index] = map->ref_type;
        if (wasm_is_reftype_htref_non_nullable(map->ref_type->ref_type))
            *p_mask_count = func->local_count;
    }
    return true;
}
#endif

#if WASM_ENABLE_FAST_INTERP != 0 && WASM_ENABLE_MULTI_MEMORY != 0
/* Zero the counts of the accesses to each memory, if there are several */
static bool
init_memory_access_counts(WASMLoaderContext *ctx, const WASMModule *module,
                          char *error_buf, uint32 error_buf_size)
{
    uint32 count = module->import_memory_count + module->memory_count;

    if (ctx->memory_access_counts)
        memset(ctx->memory_access_counts, 0, sizeof(uint32) * count);
    else if (count > 1
             && !(ctx->memory_access_counts =
                      loader_malloc(sizeof(uint32) * (uint64)count, error_buf,
                                    error_buf_size)))
        return false;
    return true;
}
#endif

/* The cells of a number, 0 for any other type: most operands are numbers,
   which wasm_loader_push_frame_ref and wasm_loader_pop_frame_ref handle
   first, without the checks of the reference types */
static inline uint32
number_cell_num(uint8 type)
{
    if (type == VALUE_TYPE_I32 || type == VALUE_TYPE_F32)
        return 1;
    if (type == VALUE_TYPE_I64 || type == VALUE_TYPE_F64)
        return 2;
    return 0;
}

static bool
check_stack_push(WASMLoaderContext *ctx, uint8 type, char *error_buf,
                 uint32 error_buf_size)
{
    uint32 cell_num_needed = wasm_value_type_cell_num(type);

    if (ctx->frame_ref + cell_num_needed > ctx->frame_ref_boundary) {
        /* Increase the frame ref stack */
        MEM_REALLOC(ctx->frame_ref_bottom, ctx->frame_ref_size,
                    ctx->frame_ref_size + 16);
        ctx->frame_ref_size += 16;
        ctx->frame_ref_boundary = ctx->frame_ref_bottom + ctx->frame_ref_size;
        ctx->frame_ref = ctx->frame_ref_bottom + ctx->stack_cell_num;
    }

#if WASM_ENABLE_GC != 0
    if (wasm_is_type_multi_byte_type(type)
        && ctx->frame_reftype_map >= ctx->frame_reftype_map_boundary) {
        /* Increase the frame reftype map stack */
        bh_assert(
            (uint32)((ctx->frame_reftype_map - ctx->frame_reftype_map_bottom)
                     * sizeof(WASMRefTypeMap))
            == ctx->frame_reftype_map_size);
        MEM_REALLOC(ctx->frame_reftype_map_bottom, ctx->frame_reftype_map_size,
                    ctx->frame_reftype_map_size
                        + (uint32)sizeof(WASMRefTypeMap) * 8);
        ctx->frame_reftype_map =
            ctx->frame_reftype_map_bottom
            + ctx->frame_reftype_map_size / ((uint32)sizeof(WASMRefTypeMap));
        ctx->frame_reftype_map_size += (uint32)sizeof(WASMRefTypeMap) * 8;
        ctx->frame_reftype_map_boundary =
            ctx->frame_reftype_map_bottom
            + ctx->frame_reftype_map_size / ((uint32)sizeof(WASMRefTypeMap));
    }
#endif
    return true;
fail:
    return false;
}

#if WASM_ENABLE_GC != 0
/* The module's own copy of ref_type_tmp, or NULL if the loader has not met
   it yet */
static inline WASMRefType *
known_ref_type(WASMLoaderContext *ctx)
{
    WASMRefType **slot = ref_type_slot(ctx->module, ctx->ref_type_tmp);

    return slot ? *slot : NULL;
}
#endif

/* What wasm_loader_push_frame_ref leaves: a stack that has to grow, or a
   reference type to look up */
static WASM_NOINLINE bool
push_frame_ref_slow(WASMLoaderContext *ctx, uint8 type,
#if WASM_ENABLE_GC != 0
                    WASMRefType *ref_type_canon,
#endif
                    char *error_buf, uint32 error_buf_size)
{
    uint32 type_cell_num = wasm_value_type_cell_num(type);
    uint32 i;

    if (!check_stack_push(ctx, type, error_buf, error_buf_size))
        return false;

#if WASM_ENABLE_GC != 0
    bh_assert(!ref_type_canon || wasm_is_type_multi_byte_type(type));
    if (wasm_is_type_multi_byte_type(type)) {
        WASMRefType *ref_type = ref_type_canon;

        bh_assert(!ref_type || known_ref_type(ctx) == ref_type);
        if (!ref_type
            && !(ref_type = reftype_set_insert(ctx->module, ctx->ref_type_tmp,
                                               error_buf, error_buf_size)))
            return false;

        ctx->frame_reftype_map->index = ctx->stack_cell_num;
        ctx->frame_reftype_map->ref_type = ref_type;
        ctx->frame_reftype_map++;
        ctx->reftype_map_num++;
    }
#endif

    for (i = 0; i < type_cell_num; i++)
        *ctx->frame_ref++ = type;
    ctx->stack_cell_num += type_cell_num;

    if (ctx->stack_cell_num > ctx->max_stack_cell_num) {
        ctx->max_stack_cell_num = ctx->stack_cell_num;
        if (ctx->max_stack_cell_num > UINT16_MAX) {
            set_error_buf(error_buf, error_buf_size,
                          "operand stack depth limit exceeded");
            return false;
        }
    }
    return true;
}

static bool
wasm_loader_push_frame_ref(WASMLoaderContext *ctx, uint8 type, char *error_buf,
                           uint32 error_buf_size)
{
    uint32 type_cell_num = number_cell_num(type);
#if WASM_ENABLE_GC != 0
    WASMRefType *ref_type_canon = ctx->ref_type_canon;

    ctx->ref_type_canon = NULL;
    if (!ref_type_canon && wasm_is_type_multi_byte_type(type))
        ref_type_canon = known_ref_type(ctx);
    if (type_cell_num == 0 && wasm_is_type_reftype(type)
        && (!wasm_is_type_multi_byte_type(type)
            || (ref_type_canon
                && ctx->frame_reftype_map < ctx->frame_reftype_map_boundary)))
        type_cell_num = REF_CELL_NUM;
#endif

    if (type_cell_num > 0
        && ctx->frame_ref + type_cell_num <= ctx->frame_ref_boundary
        && ctx->stack_cell_num + type_cell_num <= UINT16_MAX) {
#if WASM_ENABLE_GC != 0
        if (ref_type_canon) {
            bh_assert(wasm_is_type_multi_byte_type(type));
            bh_assert(known_ref_type(ctx) == ref_type_canon);
            ctx->frame_reftype_map->index = ctx->stack_cell_num;
            ctx->frame_reftype_map->ref_type = ref_type_canon;
            ctx->frame_reftype_map++;
            ctx->reftype_map_num++;
        }
#endif
        ctx->frame_ref[0] = type;
        ctx->frame_ref[type_cell_num - 1] = type;
        ctx->frame_ref += type_cell_num;
        ctx->stack_cell_num += type_cell_num;
        if (ctx->stack_cell_num > ctx->max_stack_cell_num)
            ctx->max_stack_cell_num = ctx->stack_cell_num;
        return true;
    }

    return push_frame_ref_slow(ctx, type,
#if WASM_ENABLE_GC != 0
                               ref_type_canon,
#endif
                               error_buf, error_buf_size);
}

static bool
check_stack_top_values(WASMLoaderContext *ctx, uint8 *frame_ref,
                       int32 stack_cell_num,
#if WASM_ENABLE_GC != 0
                       WASMRefTypeMap *frame_reftype_map, int32 reftype_map_num,
#endif
                       uint8 type,
#if WASM_ENABLE_GC != 0
                       WASMRefType *ref_type,
#endif
                       char *error_buf, uint32 error_buf_size)
{
    int32 type_cell_num = (int32)wasm_value_type_cell_num(type), i;
#if WASM_ENABLE_GC != 0
    WASMRefType *frame_reftype = NULL;
#endif

    if (stack_cell_num < type_cell_num) {
        set_error_buf(error_buf, error_buf_size,
                      "type mismatch: expect data but stack was empty");
        return false;
    }

#if WASM_ENABLE_GC == 0
    for (i = 0; i < type_cell_num; i++) {
        if (*(frame_ref - 1 - i) != type) {
            set_error_buf_v(error_buf, error_buf_size, "%s%s%s",
                            "type mismatch: expect ",
                            wasm_loader_type_name(type), " but got other");
            return false;
        }
    }
#else
    if (wasm_is_type_multi_byte_type(*(frame_ref - 1))) {
        bh_assert(reftype_map_num > 0);
        frame_reftype = (frame_reftype_map - 1)->ref_type;
    }
    if (!wasm_reftype_is_subtype_of(*(frame_ref - 1), frame_reftype, type,
                                    ref_type, ctx->module->types,
                                    ctx->module->type_count)) {
        set_error_buf_v(error_buf, error_buf_size, "%s%s%s",
                        "type mismatch: expect ", wasm_loader_type_name(type),
                        " but got other");
        return false;
    }
    for (i = 0; i < type_cell_num - 1; i++) {
        if (*(frame_ref - 2 - i) != *(frame_ref - 1)) {
            set_error_buf_v(error_buf, error_buf_size, "%s%s%s",
                            "type mismatch: expect ",
                            wasm_loader_type_name(type), " but got other");
            return false;
        }
    }
#endif

    return true;
}

static bool
check_stack_pop(WASMLoaderContext *ctx, uint8 type, char *error_buf,
                uint32 error_buf_size)
{
    int32 block_stack_cell_num =
        (int32)(ctx->stack_cell_num - (ctx->frame_csp - 1)->stack_cell_num);
#if WASM_ENABLE_GC != 0
    int32 reftype_map_num =
        (int32)(ctx->reftype_map_num - (ctx->frame_csp - 1)->reftype_map_num);
#endif

    if (block_stack_cell_num > 0) {
        uint8 top_type = *(ctx->frame_ref - 1);

        if (top_type == VALUE_TYPE_ANY)
            /* the stack top is a value of any type, return success */
            return true;
#if WASM_ENABLE_GC != 0
        if (top_type == VALUE_TYPE_ANY_REF) {
            if (type == VALUE_TYPE_ANY_REF || wasm_is_type_reftype(type))
                return true;
            set_error_buf_v(error_buf, error_buf_size, "%s%s%s",
                            "type mismatch: expect ",
                            wasm_loader_type_name(type), " but got other");
            return false;
        }
#endif
    }

#if WASM_ENABLE_GC != 0
    if (wasm_is_type_reftype(type) && block_stack_cell_num > 0) {
        uint8 stack_top_type = *(ctx->frame_ref - 1);
        WASMRefType *stack_top_ref_type = NULL;

        if (wasm_is_type_multi_byte_type(stack_top_type)) {
            bh_assert(reftype_map_num > 0);
            stack_top_ref_type = (*(ctx->frame_reftype_map - 1)).ref_type;
        }

        if (wasm_reftype_is_subtype_of(stack_top_type, stack_top_ref_type, type,
                                       ctx->ref_type_tmp, ctx->module->types,
                                       ctx->module->type_count)) {
            if (wasm_is_type_multi_byte_type(stack_top_type)) {
                *ctx->ref_type_tmp = *stack_top_ref_type;
            }
            return true;
        }
    }
#endif

    if (!check_stack_top_values(ctx, ctx->frame_ref, block_stack_cell_num,
#if WASM_ENABLE_GC != 0
                                ctx->frame_reftype_map, reftype_map_num,
#endif
                                type,
#if WASM_ENABLE_GC != 0
                                ctx->ref_type_tmp,
#endif
                                error_buf, error_buf_size)) {
        return false;
    }

    return true;
}

/* What wasm_loader_pop_frame_ref leaves: a subtype, a polymorphic stack or an
   error */
static WASM_NOINLINE bool
pop_frame_ref_slow(WASMLoaderContext *ctx, uint8 type, char *error_buf,
                   uint32 error_buf_size)
{
    BranchBlock *cur_block = ctx->frame_csp - 1;
    int32 available_stack_cell =
        (int32)(ctx->stack_cell_num - cur_block->stack_cell_num);
    uint32 cell_num_to_pop = wasm_value_type_cell_num(type);

    /* Directly return success if current block is in stack
       polymorphic state while stack is empty. */
    if (available_stack_cell <= 0 && cur_block->is_stack_polymorphic)
        return true;

    if (type == VALUE_TYPE_VOID)
        return true;

    if (!check_stack_pop(ctx, type, error_buf, error_buf_size))
        return false;

    bh_assert(available_stack_cell > 0);
    if (is_any_type(*(ctx->frame_ref - 1)))
        cell_num_to_pop = 1;

    ctx->frame_ref -= cell_num_to_pop;
    ctx->stack_cell_num -= cell_num_to_pop;
#if WASM_ENABLE_GC != 0
    if (wasm_is_type_multi_byte_type(*ctx->frame_ref)) {
        ctx->frame_reftype_map--;
        ctx->reftype_map_num--;
    }
#endif

    return true;
}

static bool
wasm_loader_pop_frame_ref(WASMLoaderContext *ctx, uint8 type, char *error_buf,
                          uint32 error_buf_size)
{
    BranchBlock *cur_block = ctx->frame_csp - 1;
    int32 available_stack_cell =
        (int32)(ctx->stack_cell_num - cur_block->stack_cell_num);
    uint32 cell_num_to_pop = number_cell_num(type);

    if (cell_num_to_pop > 0 && available_stack_cell >= (int32)cell_num_to_pop
        && *(ctx->frame_ref - 1) == type
        && *(ctx->frame_ref - cell_num_to_pop) == type) {
        ctx->frame_ref -= cell_num_to_pop;
        ctx->stack_cell_num -= cell_num_to_pop;
        return true;
    }

#if WASM_ENABLE_GC != 0
    /* Most references are popped as the heap type they were pushed as */
    if (available_stack_cell > 0 && wasm_is_type_reftype(type)) {
        uint8 top_type = *(ctx->frame_ref - 1);
        bool is_same = top_type == type;

        if (wasm_is_type_multi_byte_type(type)) {
            if (is_same
                || (wasm_is_reftype_htref_non_nullable(top_type)
                    && wasm_is_reftype_htref_nullable(type))) {
                WASMRefType *ref_type = (ctx->frame_reftype_map - 1)->ref_type;

                is_same = ref_type->ref_ht_common.heap_type
                          == ctx->ref_type_tmp->ref_ht_common.heap_type;
                if (is_same) {
                    /* the caller gets the type that was on the stack */
                    *ctx->ref_type_tmp = *ref_type;
                    ctx->frame_reftype_map--;
                    ctx->reftype_map_num--;
                }
            }
        }
        if (is_same) {
            ctx->frame_ref -= REF_CELL_NUM;
            ctx->stack_cell_num -= REF_CELL_NUM;
            return true;
        }
    }
#endif

    return pop_frame_ref_slow(ctx, type, error_buf, error_buf_size);
}

#if WASM_ENABLE_GC != 0
/* Get the stack top element of current block */
static bool
wasm_loader_get_frame_ref_top(WASMLoaderContext *ctx, uint8 *p_type,
                              WASMRefType **p_ref_type, char *error_buf,
                              uint32 error_buf_size)
{
    BranchBlock *cur_block = ctx->frame_csp - 1;
    int32 available_stack_cell =
        (int32)(ctx->stack_cell_num - cur_block->stack_cell_num);

    if (available_stack_cell <= 0) {
        /* Directly return success if current block is in stack
           polymorphic state while stack is empty. */
        if (cur_block->is_stack_polymorphic) {
            *p_type = VALUE_TYPE_ANY;
            return true;
        }
        else {
            set_error_buf(
                error_buf, error_buf_size,
                "type mismatch: expect data but block stack was empty");
            return false;
        }
    }

    *p_type = *(ctx->frame_ref - 1);
    if (wasm_is_type_multi_byte_type(*p_type)) {
        int32 available_reftype_map =
            (int32)(ctx->reftype_map_num
                    - (ctx->frame_csp - 1)->reftype_map_num);
        bh_assert(available_reftype_map > 0);
        (void)available_reftype_map;
        *p_ref_type = (ctx->frame_reftype_map - 1)->ref_type;
    }

    return true;
}

#if WASM_ENABLE_FAST_INTERP != 0
static bool
wasm_loader_pop_frame_ref_offset(WASMLoaderContext *ctx, uint8 type,
                                 char *error_buf, uint32 error_buf_size);
#endif

/* Check whether the stack top elem is a heap object, and if yes,
   pop and return it. Its type in dead code may be VALUE_TYPE_ANY_REF. */
static bool
wasm_loader_pop_heap_obj(WASMLoaderContext *ctx, uint8 *p_type,
                         WASMRefType *ref_ht_ret, char *error_buf,
                         uint32 error_buf_size)
{
    uint8 type = 0;
    WASMRefType *ref_type = NULL;

    /* Get stack top element */
    if (!wasm_loader_get_frame_ref_top(ctx, &type, &ref_type, error_buf,
                                       error_buf_size)) {
        return false;
    }

    if (!is_any_type(type) /* block isn't in stack polymorphic state */
        /* stack top isn't a ref type */
        && !wasm_is_type_reftype(type)) {
        set_error_buf(error_buf, error_buf_size,
                      "type mismatch: expect heap object but got others");
        return false;
    }

    /* POP stack top */
    if (wasm_is_type_multi_byte_type(type)) {
        bh_assert(ref_type);
        *ctx->ref_type_tmp = *ref_type;
    }

#if WASM_ENABLE_FAST_INTERP != 0
    if (!wasm_loader_pop_frame_ref_offset(ctx, type, error_buf,
                                          error_buf_size)) {
        return false;
    }
#else
    if (!wasm_loader_pop_frame_ref(ctx, type, error_buf, error_buf_size)) {
        return false;
    }
#endif

    if (p_type)
        *p_type = is_any_type(type) ? VALUE_TYPE_ANY_REF : type;
    if (wasm_is_type_multi_byte_type(type) && ref_ht_ret) {
        bh_memcpy_s(ref_ht_ret, sizeof(WASMRefType), ref_type,
                    wasm_reftype_struct_size(ref_type));
    }
    return true;
}

/* Check whether the stack top elem is subtype of (ref null ht),
   and if yes, pop it and return the converted (ref ht) */
static bool
wasm_loader_pop_nullable_ht(WASMLoaderContext *ctx, uint8 *p_type,
                            WASMRefType *ref_ht_ret, char *error_buf,
                            uint32 error_buf_size)
{
    uint8 type = 0;
    WASMRefType ref_type = { 0 };

    if (!wasm_loader_pop_heap_obj(ctx, &type, &ref_type, error_buf,
                                  error_buf_size)) {
        return false;
    }

    /* Convert to related (ref ht) and return */
    if (type >= REF_TYPE_FIRST && type <= REF_TYPE_LAST) {
        /* Return (ref array/struct/i31/eq/any/extern/func/none/noextern/nofunc)
         */
        wasm_set_refheaptype_common(&ref_ht_ret->ref_ht_common, false,
                                    HEAP_TYPE_FIRST + (type - REF_TYPE_FIRST));
        type = ref_ht_ret->ref_type;
    }
    else if (wasm_is_reftype_htref_nullable(type)
             || wasm_is_reftype_htref_non_nullable(type)) {
        bh_memcpy_s(ref_ht_ret, (uint32)sizeof(WASMRefType), &ref_type,
                    wasm_reftype_struct_size(&ref_type));
        /* Convert to (ref ht) */
        ref_ht_ret->ref_ht_common.ref_type = REF_TYPE_HT_NON_NULLABLE;
        ref_ht_ret->ref_ht_common.nullable = false;
        type = ref_ht_ret->ref_type;
    }
    *p_type = type;

    return true;
}

#endif /* WASM_ENABLE_GC != 0 */

static bool
wasm_loader_push_pop_frame_ref(WASMLoaderContext *ctx, uint8 pop_cnt,
                               uint8 type_push, uint8 type_pop, char *error_buf,
                               uint32 error_buf_size)
{
    for (int i = 0; i < pop_cnt; i++) {
        if (!wasm_loader_pop_frame_ref(ctx, type_pop, error_buf,
                                       error_buf_size))
            return false;
    }
    if (!wasm_loader_push_frame_ref(ctx, type_push, error_buf, error_buf_size))
        return false;
    return true;
}

static bool
wasm_loader_push_frame_csp(WASMLoaderContext *ctx, uint8 label_type,
                           BlockType block_type, uint8 *start_addr,
                           char *error_buf, uint32 error_buf_size)
{
    CHECK_CSP_PUSH();
    memset(ctx->frame_csp, 0, sizeof(BranchBlock));
    ctx->frame_csp->label_type = label_type;
    ctx->frame_csp->block_type = block_type;
    ctx->frame_csp->start_addr = start_addr;
    ctx->frame_csp->stack_cell_num = ctx->stack_cell_num;
#if WASM_ENABLE_GC != 0
    ctx->frame_csp->reftype_map_num = ctx->reftype_map_num;
#endif
#if WASM_ENABLE_FAST_INTERP != 0
    ctx->frame_csp->outer_dynamic_offset = ctx->dynamic_offset;
    /* the results go where the first one is pushed if nothing is over the
       operands from before the block */
    ctx->frame_csp->dynamic_offset = ctx->dynamic_offset;
    if (block_type.is_value_type)
        ctx->frame_csp->dynamic_offset =
            next_operand_offset(ctx, block_type.u.value_type.type);
    else if (block_type.u.type->result_count > 0)
        ctx->frame_csp->dynamic_offset = next_operand_offset(
            ctx, block_type.u.type->types[block_type.u.type->param_count]);
    ctx->frame_csp->patch_list = NULL;
#endif
    ctx->frame_csp++;
    ctx->csp_num++;
    if (ctx->csp_num > ctx->max_csp_num) {
        ctx->max_csp_num = ctx->csp_num;
        if (ctx->max_csp_num > UINT16_MAX) {
            set_error_buf(error_buf, error_buf_size,
                          "label stack depth limit exceeded");
            return false;
        }
    }
    return true;
fail:
    return false;
}

static bool
wasm_loader_pop_frame_csp(WASMLoaderContext *ctx, char *error_buf,
                          uint32 error_buf_size)
{
    CHECK_CSP_POP();
#if WASM_ENABLE_FAST_INTERP != 0
    if ((ctx->frame_csp - 1)->param_frame_offsets)
        wasm_runtime_free((ctx->frame_csp - 1)->param_frame_offsets);
#endif
    ctx->frame_csp--;
    ctx->csp_num--;

    return true;
fail:
    return false;
}

#if WASM_HAS_BLOCK_ENDS != 0
/* add_block_end and set_block_end have a copy in wasm_mini_loader.c, on its own
   loader context: a change to one goes to the other */

/* Give the block just pushed an entry, with start, the key of the
   interpreter's cache, an offset in code */
static bool
add_block_end(WASMLoaderContext *ctx, uint32 start, char *error_buf,
              uint32 error_buf_size)
{
    WASMBlockEnd entry = { start, 0, 0 };

    GROW_ARRAY(ctx->block_ends, ctx->block_end_count, ctx->block_end_max, 16);
    ctx->block_ends[ctx->block_end_count++] = entry;
    (ctx->frame_csp - 1)->block_end_idx = ctx->block_end_count;
    return true;
fail:
    return false;
}

/* The block, which has just been popped, ends at offset end: keep its entry
   only if it is large. A small block has no large one inside, so its entry
   is the last. */
static void
set_block_end(WASMLoaderContext *ctx, const BranchBlock *block, uint32 end)
{
    WASMBlockEnd *entry = ctx->block_ends + block->block_end_idx - 1;

    entry->end = end;
    if (end - entry->start < BLOCK_END_MIN_SIZE) {
        bh_assert(block->block_end_idx == ctx->block_end_count);
        ctx->block_end_count--;
    }
}
#endif

#if GC_STACK_MAPS != 0
/* Whether the instruction opcode starts, its immediates at p, can run the
   GC: a call, or anything that allocates a GC object */
static bool
is_gc_safepoint(uint8 opcode, const uint8 *p, const uint8 *p_end)
{
    uint32 opcode1 = 0, shift = 0;
    uint8 byte;

    /* the load asks this of every opcode: most of them, from local.get to
       the numeric ones, lie between the calls and ref.func */
    if (opcode > WASM_OP_RETURN_CALL_REF && opcode < WASM_OP_REF_FUNC)
        return false;

    switch (opcode) {
        case WASM_OP_CALL:
        case WASM_OP_CALL_INDIRECT:
        case WASM_OP_RETURN_CALL:
        case WASM_OP_RETURN_CALL_INDIRECT:
        case WASM_OP_CALL_REF:
        case WASM_OP_RETURN_CALL_REF:
        case WASM_OP_REF_FUNC:
#if WASM_ENABLE_EXCE_HANDLING != 0
        /* a catch_ref of the function allocates */
        case WASM_OP_THROW:
        case WASM_OP_THROW_REF:
        /* only the classic interpreter takes a legacy try, whose rethrow
           may land in a catch_ref too */
        case WASM_OP_RETHROW:
#endif
            return true;
        case WASM_OP_GC_PREFIX:
            /* nothing may have checked the leb yet; the traverse refuses a
               malformed one right after this */
            while (p < p_end && shift < 35) {
                byte = *p++;
                opcode1 |= (uint32)(byte & 0x7f) << shift;
                shift += 7;
                if (!(byte & 0x80))
                    break;
            }
            return opcode1 == WASM_OP_STRUCT_NEW
                   || opcode1 == WASM_OP_STRUCT_NEW_DEFAULT
                   || (opcode1 >= WASM_OP_ARRAY_NEW
                       && opcode1 <= WASM_OP_ARRAY_NEW_ELEM)
                   || opcode1 == WASM_OP_EXTERN_CONVERT_ANY
                   || opcode1 >= WASM_OP_STRING_NEW_UTF8;
        default:
            return false;
    }
}

/* Record where the references are on the operand stack, before the
   instruction that starts at code_start pops anything. In the fast
   interpreter, the cells of those above the locals, for a constant or a local
   is never the GC's to find; in the classic one, where they are on the
   operand stack. */
static bool
gc_stack_map_begin(WASMLoaderContext *ctx, uint32 code_start, char *error_buf,
                   uint32 error_buf_size)
{
    WASMGCStackMap *map;
    uint16 *run, *cells;
    uint32 i, cell_num, count = 0, run_count, max;
    uint8 type;
#if WASM_ENABLE_FAST_INTERP != 0
    int16 offset;

    bh_assert((uint32)(ctx->frame_offset - ctx->frame_offset_bottom)
              == ctx->stack_cell_num);
#endif

    /* room for one cell per stack cell, past those written */
    if (ctx->gc_stack_map_cell_count + ctx->stack_cell_num
        > ctx->gc_stack_map_cell_max) {
        max = ctx->gc_stack_map_cell_max * 2;
        if (max < ctx->gc_stack_map_cell_count + ctx->stack_cell_num)
            max = ctx->gc_stack_map_cell_count + ctx->stack_cell_num;
        MEM_REALLOC(ctx->gc_stack_map_cells,
                    (uint32)sizeof(uint16) * ctx->gc_stack_map_cell_max,
                    (uint32)sizeof(uint16) * max);
        ctx->gc_stack_map_cell_max = max;
    }

    cells = ctx->gc_stack_map_cells + ctx->gc_stack_map_cell_count;
    for (i = 0; i < ctx->stack_cell_num; i += cell_num) {
        type = ctx->frame_ref_bottom[i];
        cell_num = wasm_value_type_cell_num(type);
        if (!is_gc_traced_type(type))
            continue;
#if WASM_ENABLE_FAST_INTERP != 0
        offset = ctx->frame_offset_bottom[i];
        if (offset >= ctx->start_dynamic_offset)
            cells[count++] = (uint16)offset;
#else
        /* the loader refuses a stack deeper than UINT16_MAX cells */
        cells[count++] = (uint16)i;
#endif
    }

#if WASM_CHECK_GC_STACK_MAPS == 0
    if (count == 0)
        return true;
#endif

    GROW_ARRAY(ctx->gc_stack_maps, ctx->gc_stack_map_count,
               ctx->gc_stack_map_max, 16);
    map = ctx->gc_stack_maps + ctx->gc_stack_map_count++;
    map->code_start = code_start;
    map->code_end = code_start;
    map->count = count;

    run = ctx->gc_stack_map_cells + ctx->gc_stack_map_run;
    run_count = ctx->gc_stack_map_cell_count - ctx->gc_stack_map_run;
    if (run_count > 0
        && memcmp(cells, run,
                  sizeof(uint16) * (count < run_count ? count : run_count))
               == 0) {
        /* share the run, and extend it with the cells past it */
        map->first = ctx->gc_stack_map_run;
        if (count > run_count) {
            memmove(cells, cells + run_count,
                    sizeof(uint16) * (count - run_count));
            ctx->gc_stack_map_cell_count += count - run_count;
        }
    }
    else {
        map->first = ctx->gc_stack_map_run = ctx->gc_stack_map_cell_count;
        ctx->gc_stack_map_cell_count += count;
    }
    return true;
fail:
    return false;
}

/* The last map's instruction ends where the next one starts: until then
   its span is empty, since every instruction emits its opcode */
static void
gc_stack_map_end(WASMLoaderContext *ctx, uint32 code_end)
{
    WASMGCStackMap *map;

    if (ctx->gc_stack_map_count > 0) {
        map = ctx->gc_stack_maps + ctx->gc_stack_map_count - 1;
        if (map->code_end == map->code_start)
            map->code_end = code_end;
    }
}
#endif /* end of the GC stack maps */

#if WASM_ENABLE_FAST_INTERP != 0

#if WASM_ENABLE_LABELS_AS_VALUES != 0
#if WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS != 0
#define LABEL_SIZE sizeof(void *)
#define emit_label(opcode)                                      \
    do {                                                        \
        wasm_loader_emit_ptr(loader_ctx, handle_table[opcode]); \
        LOG_OP("\nemit_op [%02x]\t", opcode);                   \
    } while (0)
#define skip_label()                                            \
    do {                                                        \
        wasm_loader_emit_backspace(loader_ctx, sizeof(void *)); \
        LOG_OP("\ndelete last op\n");                           \
    } while (0)
#else /* else of WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS */
#define LABEL_SIZE sizeof(int32)
#if UINTPTR_MAX == UINT64_MAX
#define emit_label(opcode)                                                     \
    do {                                                                       \
        int32 offset =                                                         \
            (int32)((uint8 *)handle_table[opcode] - (uint8 *)handle_table[0]); \
        /* emit int32 relative offset in 64-bit target */                      \
        wasm_loader_emit_uint32(loader_ctx, offset);                           \
        LOG_OP("\nemit_op [%02x]\t", opcode);                                  \
    } while (0)
#else
#define emit_label(opcode)                                           \
    do {                                                             \
        uint32 label_addr = (uint32)(uintptr_t)handle_table[opcode]; \
        /* emit uint32 label address in 32-bit target */             \
        wasm_loader_emit_uint32(loader_ctx, label_addr);             \
        LOG_OP("\nemit_op [%02x]\t", opcode);                        \
    } while (0)
#endif
#define skip_label()                                           \
    do {                                                       \
        wasm_loader_emit_backspace(loader_ctx, sizeof(int32)); \
        LOG_OP("\ndelete last op\n");                          \
    } while (0)
#endif /* end of WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS */
#else  /* else of WASM_ENABLE_LABELS_AS_VALUES */
/* a byte takes two where the code must stay aligned */
#define LABEL_SIZE (WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS != 0 ? 1 : 2)
#define emit_label(opcode)                          \
    do {                                            \
        wasm_loader_emit_uint8(loader_ctx, opcode); \
        LOG_OP("\nemit_op [%02x]\t", opcode);       \
    } while (0)
#define skip_label()                                           \
    do {                                                       \
        wasm_loader_emit_backspace(loader_ctx, sizeof(uint8)); \
        LOG_OP("\ndelete last op\n");                          \
    } while (0)
#endif /* end of WASM_ENABLE_LABELS_AS_VALUES */

#define emit_empty_label_addr_and_frame_ip(type)                            \
    do {                                                                    \
        if (!emit_target(loader_ctx, loader_ctx->frame_csp - 1, type, NULL, \
                         error_buf, error_buf_size))                        \
            goto fail;                                                      \
    } while (0)

#define emit_br_info(frame_csp, is_br)                                         \
    do {                                                                       \
        if (!wasm_loader_emit_br_info(loader_ctx, frame_csp, is_br, error_buf, \
                                      error_buf_size))                         \
            goto fail;                                                         \
    } while (0)

/* Whether the handler of an instruction writes its result after it reads the
   operands, so that a local.set or local.tee that follows can make it write
   the local */
static bool
writes_result_last(const LoaderInstr *instr)
{
    uint32 opcode = instr->opcode, opcode1 = instr->opcode1;

    switch (opcode) {
        case WASM_OP_CALL:
        case WASM_OP_CALL_INDIRECT:
        case WASM_OP_CALL_REF:
        case WASM_OP_SELECT:
        case WASM_OP_GET_GLOBAL:
        case WASM_OP_SELECT_T:
        case WASM_OP_REF_IS_NULL:
        case WASM_OP_REF_EQ:
        case WASM_OP_REF_AS_NON_NULL:
            return true;
        case WASM_OP_GC_PREFIX:
            return opcode1 <= WASM_OP_STRUCT_GET_U
                   || (opcode1 >= WASM_OP_ARRAY_NEW
                       && opcode1 <= WASM_OP_ARRAY_GET_U)
                   || opcode1 == WASM_OP_ARRAY_LEN
                   || (opcode1 >= WASM_OP_REF_TEST
                       && opcode1 <= WASM_OP_REF_CAST_NULLABLE)
                   || (opcode1 >= WASM_OP_REF_I31
                       && opcode1 <= WASM_OP_I31_GET_U);
        default:
            /* the loads, but not the stores, then the numeric ones */
            return (opcode >= WASM_OP_I32_LOAD
                    && opcode <= WASM_OP_I64_LOAD32_U)
                   || (opcode >= WASM_OP_I32_EQZ
                       && opcode <= WASM_OP_I64_EXTEND32_S);
    }
}

/* Whether the local.set or local.tee being loaded can have the last
   instruction write the local itself. Code past a branch may have less on the
   stack than the types say, and so may code whose operand is narrower than the
   local, which the pop of its type refuses later. Both traverses have to decide
   the same, for it changes the cells of the operands. */
#define CAN_RETARGET_LAST_RESULT()                                         \
    (!preserve_local && !(loader_ctx->frame_csp - 1)->is_stack_polymorphic \
     && loader_ctx->last_instr.result_count == 1                           \
     && check_offset_pop(loader_ctx, wasm_value_type_cell_num(local_type)) \
     && writes_result_last(&loader_ctx->last_instr))

/* Have the last instruction write its result to the local, and give back the
   cells it took */
#define RETARGET_LAST_RESULT()                                                \
    do {                                                                      \
        skip_label();                                                         \
        if (loader_ctx->p_code_compiled)                                      \
            STORE_U16(loader_ctx->code_compiled                               \
                          + loader_ctx->last_instr.result_pos,                \
                      local_offset);                                          \
        loader_ctx->dynamic_offset = *(                                       \
            loader_ctx->frame_offset - wasm_value_type_cell_num(local_type)); \
    } while (0)

#define GET_CONST_OFFSET(type, val)                                         \
    do {                                                                    \
        if (VALIDATE_ONLY(loader_ctx))                                      \
            /* any offset but 0, which would emit the constant */           \
            operand_offset = -1;                                            \
        else if (!(wasm_loader_get_const_offset(loader_ctx, type, &val,     \
                                                &operand_offset, error_buf, \
                                                error_buf_size)))           \
            goto fail;                                                      \
    } while (0)

#define emit_operand(ctx, offset)            \
    do {                                     \
        wasm_loader_emit_int16(ctx, offset); \
        LOG_OP("%d\t", offset);              \
    } while (0)

#define emit_byte(ctx, byte)               \
    do {                                   \
        wasm_loader_emit_uint8(ctx, byte); \
        LOG_OP("%d\t", byte);              \
    } while (0)

#define emit_uint32(ctx, value)              \
    do {                                     \
        wasm_loader_emit_uint32(ctx, value); \
        LOG_OP("%d\t", value);               \
    } while (0)

#define emit_uint64(ctx, value)                     \
    do {                                            \
        wasm_loader_emit_const(ctx, &value, false); \
        LOG_OP("%lld\t", value);                    \
    } while (0)

#define emit_float32(ctx, value)                   \
    do {                                           \
        wasm_loader_emit_const(ctx, &value, true); \
        LOG_OP("%f\t", value);                     \
    } while (0)

#define emit_float64(ctx, value)                    \
    do {                                            \
        wasm_loader_emit_const(ctx, &value, false); \
        LOG_OP("%f\t", value);                      \
    } while (0)

/* Where the cells of the operands, then the preserved locals, end */
static int32
get_operand_end(const WASMLoaderContext *ctx)
{
    return ctx->max_dynamic_offset
           + (ctx->preserved_end - ctx->preserved_local_offset);
}

#if WASM_HAS_WIDE_OPCODES != 0
/* A jump may go to the end of the code: no instruction joins what is before
   it, or finds its result in acc */
static void
forget_last_code(WASMLoaderContext *ctx)
{
    ctx->copy_end = 0;
    ctx->shift.result_count = 0;
#if WASM_HAS_ACC != 0
    ctx->acc_end = 0;
#endif
}
#endif

static bool
wasm_loader_ctx_reinit(WASMLoaderContext *ctx)
{
    if (ctx->redo_traverse) {
        /* measure the code again, or emit it over the last one, with the
           copies the marked locals need or for another hot memory */
        ctx->redo_traverse = false;
        bh_assert(ctx->one_traverse || !ctx->code_compiled);
        ctx->p_code_compiled = ctx->code_compiled;
        ctx->code_compiled_size = ctx->code_compiled_peak_size = 0;
        ctx->preserved_local_offset = ctx->preserved_end = INT16_MAX;
        ctx->copy_local_gets = ctx->copy_local_gets_next;
    }
    else {
        if (!(ctx->code_compiled = ctx->p_code_compiled =
                  loader_malloc(ctx->code_compiled_peak_size, NULL, 0)))
            return false;
        ctx->p_code_compiled_end =
            ctx->p_code_compiled + ctx->code_compiled_peak_size;
        /* this one copies as many locals as the last */
        ctx->preserved_local_offset = ctx->preserved_end =
            (int16)get_operand_end(ctx);
    }
    ctx->code_ptr_count = 0;
    ctx->preserved_use_count = 0;
    ctx->exit_count = 0;
#if WASM_HAS_WIDE_OPCODES != 0
    forget_last_code(ctx);
#endif
#if WASM_HAS_ACC != 0
    /* no instruction to finish */
    ctx->instr.label = ctx->instr.label_end = 0;
#endif
#if ALIGN_CODE_ADDRESSES != 0
    memset(ctx->call_costs, 0, sizeof(ctx->call_costs));
#endif

    /* clean up frame ref */
    memset(ctx->frame_ref_bottom, 0, ctx->frame_ref_size);
    ctx->frame_ref = ctx->frame_ref_bottom;
    ctx->stack_cell_num = 0;

#if WASM_ENABLE_GC != 0
    /* clean up reftype map */
    memset(ctx->frame_reftype_map_bottom, 0, ctx->frame_reftype_map_size);
    ctx->frame_reftype_map = ctx->frame_reftype_map_bottom;
    ctx->reftype_map_num = 0;
#endif

    /* clean up frame csp */
    memset(ctx->frame_csp_bottom, 0, ctx->frame_csp_size);
    ctx->frame_csp = ctx->frame_csp_bottom;
    ctx->csp_num = 0;
    ctx->max_csp_num = 0;

    /* clean up frame offset */
    memset(ctx->frame_offset_bottom, 0, ctx->frame_offset_size);
    ctx->frame_offset = ctx->frame_offset_bottom;
    ctx->dynamic_offset = ctx->start_dynamic_offset;

#if WASM_ENABLE_GC != 0
    /* drop the maps of the last traverse, if it emitted any code */
    ctx->gc_stack_map_count = 0;
    ctx->gc_stack_map_cell_count = 0;
    ctx->gc_stack_map_run = 0;
#endif
#if WASM_ENABLE_EXCE_HANDLING != 0
    /* and its EH tables */
    ctx->eh_handler_count = 0;
    ctx->eh_clause_count = 0;
#endif

    /* the constants keep their offsets */
    return true;
}

/* The bytes of compiled code a byte of wasm is expected to take at most: a
   label is a pointer and an operand an int16. A call without operands, two
   bytes, takes a label, a pointer, an index
   and a size. */
#define ONE_TRAVERSE_CODE_RATIO 11
/* More than an instruction takes back of the code it emits */
#define CODE_BACKSPACE_MAX 64

/* Set the context to emit the code in the first traverse, which may find the
   function invalid midway, or have to be done again (see redo_traverse).
   Without memory for the buffer, the first traverse only measures. */
static void
start_one_traverse(WASMLoaderContext *ctx, const WASMFunction *func)
{
    uint64 size = (uint64)func->code_size * ONE_TRAVERSE_CODE_RATIO + 256;

    /* not loader_malloc, which clears the memory */
    if (size > UINT32_MAX
        || !(ctx->code_compiled = wasm_runtime_malloc((uint32)size)))
        return;
    ctx->one_traverse = true;
    ctx->p_code_compiled = ctx->code_compiled;
    ctx->p_code_compiled_end = ctx->code_compiled + size;
}

/* Go on with the traverse as the first of two, which measures the code from
   here on: the buffer is full */
static void
stop_emitting(WASMLoaderContext *ctx)
{
    bh_assert(ctx->one_traverse);
    ctx->code_compiled_size =
        (uint32)(ctx->p_code_compiled - ctx->code_compiled);
    /* it may have been larger before an instruction took some back */
    ctx->code_compiled_peak_size = ctx->code_compiled_size + CODE_BACKSPACE_MAX;
    wasm_runtime_free(ctx->code_compiled);
    ctx->code_compiled = ctx->p_code_compiled = NULL;
    ctx->one_traverse = false;
}

/* Whether the traverse emits the code, and not only measures it. If it does,
   size bytes fit. */
static inline bool
is_emitting(WASMLoaderContext *ctx, uint32 size)
{
    if (!ctx->p_code_compiled)
        return false;
    if ((uintptr_t)(ctx->p_code_compiled_end - ctx->p_code_compiled) < size) {
        stop_emitting(ctx);
        return false;
    }
    return true;
}

static inline uint32
get_code_offset(const WASMLoaderContext *ctx)
{
    return ctx->p_code_compiled
               ? (uint32)(ctx->p_code_compiled - ctx->code_compiled)
               : ctx->code_compiled_size;
}

#if ALIGN_CODE_ADDRESSES != 0
/* Add to costs (see get_code_start_costs) the one of an address at offset: it
   crosses a line if the code starts at one of the steps, or never if it's
   aligned */
static inline void
add_code_start_cost(uint32 *costs, uint32 offset, uint32 cost)
{
    if (offset % CODE_STEP + sizeof(uint8 *) > CODE_STEP)
        costs[CODE_STEPS_PER_LINE - 1
              - offset / CODE_STEP % CODE_STEPS_PER_LINE] += cost;
}
#endif

/* Record that the code holds an address of the code at p_code_compiled */
static bool
add_code_ptr(WASMLoaderContext *ctx, char *error_buf, uint32 error_buf_size)
{
    if (!ctx->one_traverse)
        return true;

    GROW_ARRAY(ctx->code_ptrs, ctx->code_ptr_count, ctx->code_ptr_max, 32);
    ctx->code_ptrs[ctx->code_ptr_count++] =
        (uint32)(ctx->p_code_compiled - ctx->code_compiled);
    return true;
fail:
    return false;
}

#if WASM_ENABLE_GC != 0 || WASM_ENABLE_EXCE_HANDLING != 0
/* Shrink a block to size bytes; if that fails, it stays as it is */
static void *
trim_block(void *block, uint32 size)
{
    /* a realloc to 0 may free the block */
    void *trimmed = size > 0 ? wasm_runtime_realloc(block, size) : NULL;
    return trimmed ? trimmed : block;
}
#endif

#if ALIGN_CODE_ADDRESSES != 0
/* Set costs[n] to the cost of the addresses that cross a line if the code
   starts n steps into one */
static void
get_code_start_costs(const WASMLoaderContext *ctx, uint32 *costs)
{
    const uint8 *code = ctx->code_compiled;
    uint32 i, offset;
    uint8 *target;

    for (i = 0; i < CODE_STEPS_PER_LINE; i++)
        costs[i] = ctx->call_costs[i];
    for (i = 0; i < ctx->code_ptr_count; i++) {
        offset = ctx->code_ptrs[i];
        bh_memcpy_s(&target, sizeof(target), code + offset, sizeof(target));
        /* a jump back runs in every iteration of a loop */
        add_code_start_cost(costs, offset, target < code + offset ? 8 : 1);
    }
}

static inline uint32
get_code_start(const uint8 *block)
{
    return (uint32)((uintptr_t)block / CODE_STEP % CODE_STEPS_PER_LINE);
}
#endif

/* Allocate a block for size bytes of code, and set ctx->code_padding to where
   in it they go */
static uint8 *
alloc_code(WASMLoaderContext *ctx, uint32 size)
{
    uint8 *block = wasm_runtime_malloc(size);
#if ALIGN_CODE_ADDRESSES != 0
    const uint32 max_padding = CODE_STEP * (CODE_STEPS_PER_LINE - 1);
    uint32 costs[CODE_STEPS_PER_LINE], start, i, best = 0;

    /* the padding takes memory, so only if the first block needs it */
    get_code_start_costs(ctx, costs);
    if (!block || costs[get_code_start(block)] == 0
        || size > UINT32_MAX - max_padding)
        return block;
    wasm_runtime_free(block);
    if (!(block = wasm_runtime_malloc(size + max_padding)))
        return wasm_runtime_malloc(size);
    start = get_code_start(block);
    for (i = 1; i < CODE_STEPS_PER_LINE; i++) {
        if (costs[(start + i) % CODE_STEPS_PER_LINE]
            < costs[(start + best) % CODE_STEPS_PER_LINE])
            best = i;
    }
    ctx->code_padding = (uint8)(best * CODE_STEP);
#endif
    return block;
}

/* Move the code of the only traverse to a block of its size, and the preserved
   locals to the cells after those of the operands */
static bool
relocate_code(WASMLoaderContext *ctx, uint32 size, char *error_buf,
              uint32 error_buf_size)
{
    uint8 *code_old = ctx->code_compiled, *code, *ptr;
    int32 distance = ctx->preserved_local_offset - ctx->max_dynamic_offset;
    uint32 i;

#define RELOCATE(ptr) (code + ((uint8 *)(ptr) - code_old))
    if (!(code = alloc_code(ctx, size))) {
        set_error_buf(error_buf, error_buf_size, "allocate memory failed");
        return false;
    }
    code += ctx->code_padding;
    bh_memcpy_s(code, size, code_old, size);

    for (i = 0; i < ctx->code_ptr_count; i++) {
        bh_memcpy_s(&ptr, sizeof(ptr), code + ctx->code_ptrs[i], sizeof(ptr));
        bh_assert(ptr >= code_old && ptr <= code_old + size);
        STORE_PTR((code + ctx->code_ptrs[i]), RELOCATE(ptr));
    }
#if WASM_ENABLE_EXCE_HANDLING != 0
    for (i = 0; i < ctx->eh_handler_count; i++) {
        ctx->eh_handlers[i].start = RELOCATE(ctx->eh_handlers[i].start);
        ctx->eh_handlers[i].end = RELOCATE(ctx->eh_handlers[i].end);
    }
    for (i = 0; i < ctx->eh_clause_count; i++)
        ctx->eh_clauses[i].u.target = RELOCATE(ctx->eh_clauses[i].u.target);
#endif
#undef RELOCATE

    for (i = 0; i < ctx->preserved_use_count; i++) {
        uint8 *use = code + ctx->preserved_uses[i];
        int16 offset = LOAD_I16(use);

        bh_assert(offset >= ctx->preserved_local_offset);
        STORE_U16(use, (uint16)(offset - distance));
    }
#if WASM_ENABLE_GC != 0
    if (ctx->preserved_local_offset < ctx->preserved_end) {
        for (i = 0; i < ctx->gc_stack_map_cell_count; i++) {
            if (ctx->gc_stack_map_cells[i] >= ctx->preserved_local_offset)
                ctx->gc_stack_map_cells[i] -= (uint16)distance;
        }
    }
#endif

    wasm_runtime_free(code_old);
    ctx->code_compiled = code;
    return true;
}

/* The cells of the constants in *p_consts, in the order of their offsets, or
   NULL without any */
static bool
create_consts(const WASMLoaderContext *ctx, uint8 **p_consts, char *error_buf,
              uint32 error_buf_size)
{
    uint8 *consts;
    uint32 i;

    *p_consts = NULL;
    if (ctx->const_cell_num == 0)
        return true;
    if (!(consts = loader_malloc((uint64)sizeof(uint32) * ctx->const_cell_num,
                                 error_buf, error_buf_size)))
        return false;
    for (i = 0; i < 1u << ctx->const_table_bits; i++) {
        const LoaderConst *c = ctx->consts + i;
        uint32 value = (uint32)c->value;
        uint8 *cell;

        if (c->offset == 0)
            continue;
        cell = consts + sizeof(uint32) * (ctx->const_cell_num + c->offset);
        if (c->is_64_bit)
            bh_memcpy_s(cell, sizeof(uint64), &c->value, sizeof(uint64));
        else
            bh_memcpy_s(cell, sizeof(uint32), &value, sizeof(uint32));
    }
    *p_consts = consts;
    return true;
}

/* Hand the code of the last traverse to the function, with its constants, its
   stack maps and its EH tables */
static bool
finish_translation(WASMLoaderContext *loader_ctx, WASMFunction *func,
                   char *error_buf, uint32 error_buf_size)
{
    /* The second traverse may emit less than the first measured */
    uint32 code_compiled_size =
        (uint32)(loader_ctx->p_code_compiled - loader_ctx->code_compiled);
    uint8 *consts;

    /* what can fail comes first, so a failure leaves the function as
       it was, and its next call translates it again */
    if (loader_ctx->one_traverse
        && !relocate_code(loader_ctx, code_compiled_size, error_buf,
                          error_buf_size))
        return false;
    if (!create_consts(loader_ctx, &consts, error_buf, error_buf_size))
        return false;

#if WASM_ENABLE_GC != 0
    if (!create_local_ref_marks(func, error_buf, error_buf_size)) {
        if (consts)
            wasm_runtime_free(consts);
        return false;
    }

    gc_stack_map_end(loader_ctx, code_compiled_size);
    /* hand the maps to the function, trimmed to their size */
    if (loader_ctx->gc_stack_map_count > 0) {
        func->gc_stack_maps = trim_block(loader_ctx->gc_stack_maps,
                                         (uint32)sizeof(WASMGCStackMap)
                                             * loader_ctx->gc_stack_map_count);
        func->gc_stack_map_count = loader_ctx->gc_stack_map_count;
        func->gc_stack_map_cells = trim_block(
            loader_ctx->gc_stack_map_cells,
            (uint32)sizeof(uint16) * loader_ctx->gc_stack_map_cell_count);
        loader_ctx->gc_stack_maps = NULL;
        loader_ctx->gc_stack_map_cells = NULL;
    }
#endif
#if WASM_ENABLE_EXCE_HANDLING != 0
    /* and the EH tables */
    if (loader_ctx->eh_handler_count > 0) {
        func->eh_handlers = trim_block(loader_ctx->eh_handlers,
                                       (uint32)sizeof(WASMFastEHHandler)
                                           * loader_ctx->eh_handler_count);
        func->eh_handler_count = loader_ctx->eh_handler_count;
        loader_ctx->eh_handlers = NULL;
    }
    if (loader_ctx->eh_clause_count > 0) {
        func->eh_clauses = trim_block(loader_ctx->eh_clauses,
                                      (uint32)sizeof(WASMFastEHClause)
                                          * loader_ctx->eh_clause_count);
        loader_ctx->eh_clauses = NULL;
    }
#endif

    func->code_compiled_size = code_compiled_size;
    func->code_padding = loader_ctx->code_padding;
    func->consts = consts;
    func->const_cell_num = loader_ctx->const_cell_num;
    func->max_stack_cell_num =
        get_operand_end(loader_ctx) - loader_ctx->start_dynamic_offset + 1;
    func->frame_cell_num = func->const_cell_num + func->param_cell_num
                           + func->local_cell_num + func->max_stack_cell_num;
    func->max_block_num = loader_ctx->max_csp_num;
    /* last: another thread that reads it set reads the fields above */
    BH_ATOMIC_PTR_STORE_RELEASE(func->code_compiled, loader_ctx->code_compiled);
    loader_ctx->code_compiled = NULL;
    return true;
}

static void
increase_compiled_code_space(WASMLoaderContext *ctx, int32 size)
{
    if (ctx->validate_only)
        return;
    ctx->code_compiled_size += size;
    if (ctx->code_compiled_size >= ctx->code_compiled_peak_size) {
        ctx->code_compiled_peak_size = ctx->code_compiled_size;
    }
}

static void
wasm_loader_emit_const(WASMLoaderContext *ctx, void *value, bool is_32_bit)
{
    uint32 size = is_32_bit ? sizeof(uint32) : sizeof(uint64);

    if (is_emitting(ctx, size)) {
#if WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS == 0
        bh_assert(((uintptr_t)ctx->p_code_compiled & 1) == 0);
#endif
        bh_memcpy_s(ctx->p_code_compiled,
                    (uint32)(ctx->p_code_compiled_end - ctx->p_code_compiled),
                    value, size);
        ctx->p_code_compiled += size;
    }
    else {
#if WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS == 0
        bh_assert((ctx->code_compiled_size & 1) == 0);
#endif
        increase_compiled_code_space(ctx, size);
    }
}

static void
wasm_loader_emit_uint32(WASMLoaderContext *ctx, uint32 value)
{
    if (is_emitting(ctx, sizeof(uint32))) {
#if WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS == 0
        bh_assert(((uintptr_t)ctx->p_code_compiled & 1) == 0);
#endif
        STORE_U32(ctx->p_code_compiled, value);
        ctx->p_code_compiled += sizeof(uint32);
    }
    else {
#if WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS == 0
        bh_assert((ctx->code_compiled_size & 1) == 0);
#endif
        increase_compiled_code_space(ctx, sizeof(uint32));
    }
}

/* Record that the code ends with the offset of a preserved local. Without
   memory for it, the code is measured first. */
static WASM_NOINLINE void
add_preserved_use(WASMLoaderContext *ctx)
{
    char *error_buf = NULL;
    uint32 error_buf_size = 0;

    GROW_ARRAY(ctx->preserved_uses, ctx->preserved_use_count,
               ctx->preserved_use_max, 32);
    ctx->preserved_uses[ctx->preserved_use_count++] =
        get_code_offset(ctx) - (uint32)sizeof(int16);
    return;
fail:
    stop_emitting(ctx);
}

/* Emit the offset of an operand */
static void
wasm_loader_emit_int16(WASMLoaderContext *ctx, int16 value)
{
    if (is_emitting(ctx, sizeof(int16))) {
#if WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS == 0
        bh_assert(((uintptr_t)ctx->p_code_compiled & 1) == 0);
#endif
        STORE_U16(ctx->p_code_compiled, (uint16)value);
        ctx->p_code_compiled += sizeof(int16);
        if (value >= ctx->preserved_local_offset && ctx->one_traverse)
            add_preserved_use(ctx);
    }
    else {
#if WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS == 0
        bh_assert((ctx->code_compiled_size & 1) == 0);
#endif
        increase_compiled_code_space(ctx, sizeof(uint16));
    }
}

static void
wasm_loader_emit_uint8(WASMLoaderContext *ctx, uint8 value)
{
    /* a byte takes two where the code must stay aligned */
    if (is_emitting(ctx,
                    WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS != 0 ? 1 : 2)) {
        *(ctx->p_code_compiled) = value;
        ctx->p_code_compiled += sizeof(uint8);
#if WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS == 0
        ctx->p_code_compiled++;
        bh_assert(((uintptr_t)ctx->p_code_compiled & 1) == 0);
#endif
    }
    else {
        increase_compiled_code_space(ctx, sizeof(uint8));
#if WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS == 0
        increase_compiled_code_space(ctx, sizeof(uint8));
        bh_assert((ctx->code_compiled_size & 1) == 0);
#endif
    }
}

static void
wasm_loader_emit_ptr(WASMLoaderContext *ctx, void *value)
{
    if (is_emitting(ctx, sizeof(void *))) {
#if WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS == 0
        bh_assert(((uintptr_t)ctx->p_code_compiled & 1) == 0);
#endif
        STORE_PTR(ctx->p_code_compiled, value);
        ctx->p_code_compiled += sizeof(void *);
    }
    else {
#if WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS == 0
        bh_assert((ctx->code_compiled_size & 1) == 0);
#endif
        increase_compiled_code_space(ctx, sizeof(void *));
    }
}

static void
wasm_loader_emit_backspace(WASMLoaderContext *ctx, uint32 size)
{
    if (ctx->p_code_compiled) {
        ctx->p_code_compiled -= size;
#if WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS == 0
        if (size == sizeof(uint8)) {
            ctx->p_code_compiled--;
            bh_assert(((uintptr_t)ctx->p_code_compiled & 1) == 0);
        }
#endif
        /* past a branch it may take back only a part of one */
        while (ctx->preserved_use_count > 0
               && ctx->preserved_uses[ctx->preserved_use_count - 1]
                          + sizeof(int16)
                      > get_code_offset(ctx))
            ctx->preserved_use_count--;
#if WASM_HAS_ACC != 0
        if (ctx->acc_end > get_code_offset(ctx))
            ctx->acc_end = 0;
#endif
    }
    else if (!ctx->validate_only) {
        ctx->code_compiled_size -= size;
#if WASM_CPU_SUPPORTS_UNALIGNED_ADDR_ACCESS == 0
        if (size == sizeof(uint8)) {
            ctx->code_compiled_size--;
            bh_assert((ctx->code_compiled_size & 1) == 0);
        }
#endif
    }
}

#if WASM_ENABLE_MULTI_MEMORY != 0
/* Count an access to memory memidx, and return whether it is wrapped in
   EXT_OP_SET_MEMORY to that memory and back to the hot one. The hot memory is
   known only after the first traverse: each one counts all the accesses, which
   doesn't change the most accessed memory. If the first only measures, it
   leaves room to wrap each one; the second wraps only those to another memory,
   so it never emits more than the first measured. */
static bool
wasm_loader_count_memory_access(WASMLoaderContext *ctx,
                                const WASMFunction *func, uint32 memidx)
{
    if (!ctx->memory_access_counts)
        return false;
    ctx->memory_access_counts[memidx]++;
    return !ctx->p_code_compiled || memidx != func->hot_memidx;
}

static void
wasm_loader_emit_set_memory(WASMLoaderContext *loader_ctx, uint32 memidx)
{
    emit_label(EXT_OP_SET_MEMORY);
    emit_uint32(loader_ctx, memidx);
}

/* The most accessed memory, the lowest index on a tie */
static uint32
wasm_loader_hot_memidx(const WASMLoaderContext *ctx, uint32 memory_count)
{
    uint32 i, hot = 0;

    for (i = 1; i < memory_count; i++) {
        if (ctx->memory_access_counts[i] > ctx->memory_access_counts[hot])
            hot = i;
    }
    return hot;
}

/* Wrap the access to memory memidx, whose label was emitted last, if it is
   not to the hot memory; SET_MEMORY_AFTER closes the wrap */
#define SET_MEMORY_BEFORE(memidx, label)                               \
    do {                                                               \
        switch_memory =                                                \
            wasm_loader_count_memory_access(loader_ctx, func, memidx); \
        if (switch_memory) {                                           \
            skip_label();                                              \
            wasm_loader_emit_set_memory(loader_ctx, memidx);           \
            emit_label(label);                                         \
        }                                                              \
    } while (0)
/* The same for an instruction with a prefix, whose sub-opcode byte was
   emitted last */
#define SET_MEMORY_BEFORE_PREFIXED(memidx, prefix, opcode1)            \
    do {                                                               \
        switch_memory =                                                \
            wasm_loader_count_memory_access(loader_ctx, func, memidx); \
        if (switch_memory) {                                           \
            wasm_loader_emit_backspace(loader_ctx, sizeof(uint8));     \
            skip_label();                                              \
            wasm_loader_emit_set_memory(loader_ctx, memidx);           \
            emit_label(prefix);                                        \
            emit_byte(loader_ctx, (uint8)(opcode1));                   \
        }                                                              \
    } while (0)
/* Back to the hot memory, if SET_MEMORY_BEFORE* of this instruction left
   it */
#define SET_MEMORY_AFTER()                                             \
    do {                                                               \
        if (switch_memory) {                                           \
            wasm_loader_emit_set_memory(loader_ctx, func->hot_memidx); \
            switch_memory = false;                                     \
        }                                                              \
    } while (0)
/* memory.grow and memory.copy carry their memory indices instead */
#define EMIT_MEMIDX(memidx) emit_uint32(loader_ctx, memidx)
#endif /* end of WASM_ENABLE_MULTI_MEMORY != 0 */

/* Note that a block sets a local an operand from before it reads: a copy made
   here would be skipped if this code doesn't run, so the next traverse makes
   one before each block that starts with such an operand */
static bool
mark_local_set_in_block(WASMLoaderContext *ctx, uint32 local_offset,
                        char *error_buf, uint32 error_buf_size)
{
    if (!ctx->locals_set_in_blocks
        && !(ctx->locals_set_in_blocks = loader_malloc(
                 ctx->start_dynamic_offset, error_buf, error_buf_size)))
        return false;
    if (!ctx->locals_set_in_blocks[local_offset]) {
        /* a traverse after one that measured finds none */
        bh_assert(!ctx->p_code_compiled || ctx->one_traverse);
        ctx->locals_set_in_blocks[local_offset] = 1;
        ctx->redo_traverse = true;
    }
    return true;
}

/* The opcode that copies a value of cell_num cells */
static uint8
copy_opcode(uint32 cell_num)
{
#if WASM_ENABLE_SIMDE != 0
    if (cell_num == 4)
        return EXT_OP_COPY_STACK_TOP_V128;
#endif
    return cell_num == 1 ? EXT_OP_COPY_STACK_TOP : EXT_OP_COPY_STACK_TOP_I64;
}

static void
replace_label(WASMLoaderContext *loader_ctx, uint32 label_end, uint32 opcode);

/* Emit the label of a copy to a local, or of a local to its preserved cells.
   The caller emits the offsets of the source and the target next. Right after
   another copy it needs no label: the two become one instruction. */
static void
emit_copy_label(WASMLoaderContext *loader_ctx, uint32 cell_num)
{
#if WASM_HAS_WIDE_OPCODES != 0
    const uint32 operands_size = 2 * sizeof(int16);

    if (cell_num <= 2 && loader_ctx->copy_end > 0
        && loader_ctx->copy_end == get_code_offset(loader_ctx)) {
        replace_label(loader_ctx, loader_ctx->copy_end - operands_size,
                      EXT_OP_COPY_I32_I32 + (loader_ctx->copy_cell_num - 1) * 2
                          + (cell_num - 1));
        loader_ctx->copy_end = 0;
        return;
    }
#endif
    emit_label(copy_opcode(cell_num));
#if WASM_HAS_WIDE_OPCODES != 0
    loader_ctx->copy_end =
        cell_num <= 2 ? get_code_offset(loader_ctx) + operands_size : 0;
    loader_ctx->copy_cell_num = cell_num;
#endif
}

/* The copies of the locals don't fit in what an int16 addresses: the code of
   this traverse is thrown away, and the next one copies every local.get
   instead, so that no local needs a copy */
static void
redo_copying_local_gets(WASMLoaderContext *ctx)
{
    ctx->copy_local_gets_next = true;
    ctx->redo_traverse = true;
}

/* The offset of a value that the validation pushes in code that never runs,
   after a branch: no cell has it, so a local.set doesn't take it for its local
   and copy it, and no operand cell is given back for it */
#define DEAD_OPERAND_OFFSET INT16_MIN

static bool
preserve_referenced_local(WASMLoaderContext *loader_ctx, uint8 opcode,
                          uint32 local_index, uint32 local_type,
                          bool *preserved, char *error_buf,
                          uint32 error_buf_size)
{

    uint32 i = 0;
    int16 preserved_offset = (int16)local_index, cell_num;

    bool is_set = opcode == WASM_OP_SET_LOCAL || opcode == WASM_OP_TEE_LOCAL;

    bh_assert(!loader_ctx->validate_only);
    *preserved = false;
    /* no operand is a local then: skip the search */
    if (loader_ctx->copy_local_gets)
        return true;
    while (i < loader_ctx->stack_cell_num) {
        uint8 cur_type = loader_ctx->frame_ref_bottom[i];

        /* move previous local into dynamic space before a set/tee_local opcode
         */
        if (loader_ctx->frame_offset_bottom[i] == (int16)local_index) {
            if (!(*preserved)) {
                cell_num = (int16)wasm_value_type_cell_num((uint8)local_type);

                if (loader_ctx->preserved_local_offset - cell_num
                    < loader_ctx->max_dynamic_offset) {
                    redo_copying_local_gets(loader_ctx);
                    return true;
                }
                *preserved = true;
                skip_label();
                emit_copy_label(loader_ctx, cell_num);
                preserved_offset = loader_ctx->preserved_local_offset -=
                    cell_num;

                emit_operand(loader_ctx, local_index);
                emit_operand(loader_ctx, preserved_offset);
                emit_label(opcode);
            }
            if (is_set && i < (loader_ctx->frame_csp - 1)->stack_cell_num
                && !mark_local_set_in_block(loader_ctx, local_index, error_buf,
                                            error_buf_size))
                return false;
            loader_ctx->frame_offset_bottom[i] = preserved_offset;
        }

        if (cur_type == VALUE_TYPE_V128) {
            i += 4;
        }
        else if (is_32bit_type(cur_type)) {
            i++;
        }
        else {
            i += 2;
        }
    }

    (void)error_buf;
    (void)error_buf_size;
    return true;
}

static bool
preserve_local_for_block(WASMLoaderContext *loader_ctx, uint8 opcode,
                         bool skip_top, char *error_buf, uint32 error_buf_size)
{
    uint32 i = 0, cell_num = loader_ctx->stack_cell_num;
    bool preserve_local;

    bh_assert(!loader_ctx->validate_only);

    /* preserve locals before blocks to ensure that "tee/set_local" inside
        blocks will not influence the value of these locals */
    if (!loader_ctx->locals_set_in_blocks)
        return true;

    uint32 frame_offset_cell =
        (uint32)(loader_ctx->frame_offset - loader_ctx->frame_offset_bottom);
    uint32 frame_ref_cell =
        (uint32)(loader_ctx->frame_ref - loader_ctx->frame_ref_bottom);
    if (frame_offset_cell < loader_ctx->stack_cell_num
        || frame_ref_cell < loader_ctx->stack_cell_num) {
        set_error_buf(error_buf, error_buf_size, "stack cell num error");
        return false;
    }

    /* the condition of an if is read before the block starts */
    if (skip_top && cell_num > 0)
        cell_num--;

    while (i < cell_num) {
        int16 cur_offset = loader_ctx->frame_offset_bottom[i];
        uint8 cur_type = loader_ctx->frame_ref_bottom[i];

        if ((cur_offset < loader_ctx->start_dynamic_offset) && (cur_offset >= 0)
            && loader_ctx->locals_set_in_blocks[cur_offset]) {
            if (!(preserve_referenced_local(loader_ctx, opcode, cur_offset,
                                            cur_type, &preserve_local,
                                            error_buf, error_buf_size)))
                return false;
        }

        if (cur_type == VALUE_TYPE_V128) {
            i += 4;
        }
        else if (is_32bit_type(cur_type)) {
            i++;
        }
        else {
            i += 2;
        }
    }

    return true;
}

static bool
add_label_patch_to_list(WASMLoaderContext *ctx, BranchBlock *frame_csp,
                        uint8 patch_type, const LoaderJump *jump,
                        char *error_buf, uint32 error_buf_size)
{
    BranchBlockPatch *patch;

    /* the traverse only measures the code, so there is nothing to patch */
    if (!ctx->p_code_compiled)
        return true;

    if (!(patch = loader_malloc(sizeof(BranchBlockPatch), error_buf,
                                error_buf_size))) {
        return false;
    }
    patch->patch_type = patch_type;
    patch->code_compiled = ctx->p_code_compiled;
    if (jump)
        patch->jump = *jump;
    if (!frame_csp->patch_list) {
        frame_csp->patch_list = patch;
        patch->next = NULL;
    }
    else {
        patch->next = frame_csp->patch_list;
        frame_csp->patch_list = patch;
    }
    return true;
}

/* Emit the address a branch to the block goes to. jump is the instruction it
   ends, if a return may take its place, or NULL. */
static bool
emit_target(WASMLoaderContext *ctx, BranchBlock *block, uint8 patch_type,
            const LoaderJump *jump, char *error_buf, uint32 error_buf_size)
{
    uint8 *target = NULL;

    if (!add_code_ptr(ctx, error_buf, error_buf_size))
        return false;
    if (block->label_type == LABEL_TYPE_LOOP)
        target = block->code_compiled;
    else if (!add_label_patch_to_list(ctx, block, patch_type, jump, error_buf,
                                      error_buf_size))
        return false;
    /* to be patched, unless it is a loop's */
    wasm_loader_emit_ptr(ctx, target);
    return true;
}

/* Add an instruction to the exits: what leads to from goes on with it, and it
   goes on at to. The exits that lead elsewhere are dropped. */
static bool
add_exit(WASMLoaderContext *ctx, const LoaderJump *jump, uint32 from, uint32 to,
         char *error_buf, uint32 error_buf_size)
{
    if (ctx->exit_target != from)
        ctx->exit_count = 0;
    GROW_ARRAY(ctx->exits, ctx->exit_count, ctx->exit_max, 8);
    ctx->exits[ctx->exit_count++] = *jump;
    ctx->exit_target = to;
    return true;
fail:
    return false;
}

static bool
apply_label_patch(WASMLoaderContext *ctx, uint8 depth, uint8 patch_type,
                  char *error_buf, uint32 error_buf_size)
{
    BranchBlock *frame_csp = ctx->frame_csp - depth;
    BranchBlockPatch *node = frame_csp->patch_list;
    BranchBlockPatch *node_prev = NULL, *node_next;

    bh_assert(ctx->p_code_compiled);

    while (node) {
        node_next = node->next;
        if (node->patch_type == patch_type) {
            STORE_PTR(node->code_compiled, ctx->p_code_compiled);
            if (node->jump.label_end > 0
                && !add_exit(ctx, &node->jump, get_code_offset(ctx),
                             get_code_offset(ctx), error_buf, error_buf_size))
                return false;
            if (node_prev == NULL) {
                frame_csp->patch_list = node_next;
            }
            else {
                node_prev->next = node_next;
            }
            wasm_runtime_free(node);
        }
        else {
            node_prev = node;
        }
        node = node_next;
    }
    return true;
}

#if WASM_ENABLE_EXCE_HANDLING != 0
static WASMFastEHClause *
add_eh_clause(WASMLoaderContext *ctx, char *error_buf, uint32 error_buf_size)
{
    GROW_ARRAY(ctx->eh_clauses, ctx->eh_clause_count, ctx->eh_clause_max, 4);
    return ctx->eh_clauses + ctx->eh_clause_count++;
fail:
    return NULL;
}

/* Add the handler of a block that ends here, if it is a try_table */
static bool
end_try_table(WASMLoaderContext *ctx, const BranchBlock *block, char *error_buf,
              uint32 error_buf_size)
{
    WASMFastEHHandler *handler;

    if (block->label_type != LABEL_TYPE_TRY_TABLE || !ctx->p_code_compiled)
        return true;

    GROW_ARRAY(ctx->eh_handlers, ctx->eh_handler_count, ctx->eh_handler_max, 4);
    handler = ctx->eh_handlers + ctx->eh_handler_count++;
    handler->start = block->code_compiled;
    handler->end = ctx->p_code_compiled;
    handler->first_clause = block->eh_first_clause;
    handler->clause_count = block->eh_clause_count;
    return true;
fail:
    return false;
}

/* The block ends here: so do the catch clauses that go to its end */
static void
set_catch_targets(WASMLoaderContext *ctx, const BranchBlock *block)
{
    uint32 last = block->eh_last_catch;

    if (!ctx->p_code_compiled)
        return;

    while (last > 0) {
        WASMFastEHClause *clause = ctx->eh_clauses + last - 1;
        last = clause->u.prev_catch;
        clause->u.target = ctx->p_code_compiled;
    }
}
#endif /* end of WASM_ENABLE_EXCE_HANDLING != 0 */

/* Keep the cells before end for the operands: a branch, or a catch clause,
   writes the values of its label there, and it may be the only one to */
static bool
reserve_dynamic_cells(WASMLoaderContext *ctx, uint32 end, char *error_buf,
                      uint32 error_buf_size)
{
    if (end > (uint32)ctx->max_dynamic_offset) {
        if (end >= (uint32)ctx->preserved_local_offset
            && ctx->preserved_local_offset < ctx->preserved_end) {
            bh_assert(!ctx->copy_local_gets);
            redo_copying_local_gets(ctx);
            ctx->preserved_local_offset = ctx->preserved_end;
        }
        /* they may not reach the preserved locals */
        if (end >= (uint32)ctx->preserved_local_offset) {
            set_error_buf(error_buf, error_buf_size,
                          "fast interpreter offset overflow");
            return false;
        }
        ctx->max_dynamic_offset = (int16)end;
    }
    return true;
}

/* Whether the function returns one value of cell_num cells, one or two, or no
   value if it is 0: a return can take the place of an instruction that copies
   it */
static bool
returns_cells(const WASMLoaderContext *ctx, uint32 cell_num)
{
    const WASMFuncType *type = ctx->frame_csp_bottom->block_type.u.type;

    return cell_num <= 2 && type->ret_cell_num == cell_num
           && type->result_count == (cell_num > 0 ? 1 : 0);
}

/* The first cell of the values a branch to the block carries */
static uint16
label_offset(const BranchBlock *block)
{
    return block->label_type == LABEL_TYPE_LOOP ? block->start_dynamic_offset
                                                : block->dynamic_offset;
}

/* Change the label that ends at label_end, whatever was emitted since */
static void
replace_label(WASMLoaderContext *loader_ctx, uint32 label_end, uint32 opcode)
{
    uint8 *p_code_compiled = loader_ctx->p_code_compiled;

    if (p_code_compiled) {
        loader_ctx->p_code_compiled =
            loader_ctx->code_compiled + label_end - LABEL_SIZE;
        emit_label(opcode);
        loader_ctx->p_code_compiled = p_code_compiled;
    }
}

#if WASM_HAS_ACC != 0
/* no result has it: it is of a constant */
#define NO_ACC_CELL (-1)

/* An instruction that can leave its result in acc, or take an operand from it.
   The positions are in bytes after the label. */
typedef struct AccForm {
    /* the form that takes an operand from acc, or 0, and where the offset of
       that operand is */
    uint16 opcode;
    /* the one that does the same with the operands at 0 and 2 exchanged, or
       0 */
    uint16 exchanged;
    uint8 operand_pos;
    /* where the offset of the result is, or 0 */
    uint8 result_pos;
    /* what its operands and result take */
    uint8 size;
    /* whether the operand and the result are f32 or f64 */
    bool float_operand;
    bool float_result;
} AccForm;

/* What comes after the positions sets float_operand or float_result */
#define ACC_RESULT(opcode, result_pos, ...) \
    [opcode] = { 0, 0, 0, result_pos, result_pos + 2, __VA_ARGS__ }
/* with an operand and a result, which comes last */
#define ACC_UNARY(prefix, name, operand_pos, result_pos, ...)                  \
    [prefix##name] = { EXT_OP_ACC_##name, 0,          operand_pos, result_pos, \
                       result_pos + 2,    __VA_ARGS__ }
#define ACC_COMMUTATIVE(prefix, name, result_pos, ...)          \
    [prefix##name] = { EXT_OP_ACC_##name, EXT_OP_ACC_##name, 2, \
                       result_pos,        result_pos + 2,    __VA_ARGS__ }
#define ACC_BINARY_OF(type)                       \
    ACC_COMMUTATIVE(WASM_OP_, type##_ADD, 4),     \
        ACC_UNARY(WASM_OP_, type##_SUB, 2, 4),    \
        ACC_COMMUTATIVE(WASM_OP_, type##_MUL, 4), \
        ACC_COMMUTATIVE(WASM_OP_, type##_AND, 4), \
        ACC_COMMUTATIVE(WASM_OP_, type##_OR, 4),  \
        ACC_COMMUTATIVE(WASM_OP_, type##_XOR, 4), \
        ACC_UNARY(WASM_OP_, type##_SHL, 2, 4),    \
        ACC_UNARY(WASM_OP_, type##_SHR_S, 2, 4),  \
        ACC_UNARY(WASM_OP_, type##_SHR_U, 2, 4)
#define ACC_FLOAT_BINARY(name, exchanged) \
    [WASM_OP_##name] = { EXT_OP_ACC_##name, exchanged, 2, 4, 6, true, true }
#define ACC_FLOAT_BINARY_OF(type)                                   \
    ACC_FLOAT_BINARY(type##_ADD, EXT_OP_ACC_##type##_ADD),          \
        ACC_FLOAT_BINARY(type##_SUB, EXT_OP_ACC_##type##_SUB_FROM), \
        ACC_FLOAT_BINARY(type##_MUL, EXT_OP_ACC_##type##_MUL),      \
        ACC_FLOAT_BINARY(type##_DIV, EXT_OP_ACC_##type##_DIV_FROM)
/* an if or br_if whose operands take size bytes */
#define ACC_BRANCH(prefix, name, exchanged, operand_pos, size)        \
    [prefix##name] = { prefix##ACC_##name, exchanged, operand_pos, 0, \
                       size + sizeof(uint8 *) }
#define ACC_COMPARE(prefix, name, exchanged) \
    ACC_BRANCH(prefix, name, prefix##ACC_##exchanged, 2, 4)
#define ACC_BRANCHES_OF(prefix, type)                  \
    ACC_BRANCH(prefix, type##_EQZ, 0, 0, 2),           \
        ACC_COMPARE(prefix, type##_EQ, type##_EQ),     \
        ACC_COMPARE(prefix, type##_NE, type##_NE),     \
        ACC_COMPARE(prefix, type##_LT_S, type##_GT_S), \
        ACC_COMPARE(prefix, type##_LT_U, type##_GT_U), \
        ACC_COMPARE(prefix, type##_GT_S, type##_LT_S), \
        ACC_COMPARE(prefix, type##_GT_U, type##_LT_U), \
        ACC_COMPARE(prefix, type##_LE_S, type##_GE_S), \
        ACC_COMPARE(prefix, type##_LE_U, type##_GE_U), \
        ACC_COMPARE(prefix, type##_GE_S, type##_LE_S), \
        ACC_COMPARE(prefix, type##_GE_U, type##_LE_U)

/* By the opcode of the label, which is none of those that read acc: they come
   last */
static const AccForm acc_forms[EXT_OP_ACC_I32_ADD] = {
    ACC_BINARY_OF(I32),
    ACC_BINARY_OF(I64),
    ACC_FLOAT_BINARY_OF(F32),
    ACC_FLOAT_BINARY_OF(F64),
    ACC_RESULT(WASM_OP_F32_ABS, 2, .float_result = true),
    ACC_RESULT(WASM_OP_F64_ABS, 2, .float_result = true),
    ACC_RESULT(WASM_OP_F32_SQRT, 2, .float_result = true),
    ACC_RESULT(WASM_OP_F64_SQRT, 2, .float_result = true),
    /* the conversions to f32 and f64 */
    ACC_RESULT(WASM_OP_F32_CONVERT_S_I32... WASM_OP_F64_PROMOTE_F32, 2,
               .float_result = true),
    ACC_UNARY(WASM_OP_, I32_WRAP_I64, 0, 2),
    ACC_UNARY(WASM_OP_, I64_EXTEND_S_I32, 0, 2),
    ACC_UNARY(WASM_OP_, I64_EXTEND_U_I32, 0, 2),
    ACC_UNARY(EXT_OP_, I32_SHR_U_AND, 2, 6),
    ACC_UNARY(WASM_OP_, SELECT, 0, 6),
    ACC_UNARY(EXT_OP_, COPY_STACK_TOP, 0, 2),
    ACC_UNARY(EXT_OP_, COPY_STACK_TOP_I64, 0, 2),
    ACC_RESULT(WASM_OP_I32_EQZ, 2),
    ACC_RESULT(WASM_OP_I32_EXTEND8_S... WASM_OP_I64_EXTEND32_S, 2),
    ACC_RESULT(WASM_OP_I32_EQ... WASM_OP_I32_GE_U, 4),
    ACC_RESULT(WASM_OP_I64_EQZ, 2),
    /* the comparisons of i64, f32 and f64 */
    ACC_RESULT(WASM_OP_I64_EQ... WASM_OP_F64_GE, 4),
    ACC_UNARY(WASM_OP_, I32_LOAD, 4, 6),
    ACC_UNARY(WASM_OP_, I64_LOAD, 4, 6),
    ACC_UNARY(WASM_OP_, F32_LOAD, 4, 6, .float_result = true),
    ACC_UNARY(WASM_OP_, F64_LOAD, 4, 6, .float_result = true),
    ACC_UNARY(WASM_OP_, I32_LOAD8_S, 4, 6),
    ACC_UNARY(WASM_OP_, I32_LOAD8_U, 4, 6),
    ACC_UNARY(WASM_OP_, I32_LOAD16_S, 4, 6),
    ACC_UNARY(WASM_OP_, I32_LOAD16_U, 4, 6),
    ACC_COMMUTATIVE(EXT_OP_, ADD_AND_LOAD_I32, 8),
    ACC_COMMUTATIVE(EXT_OP_, ADD_AND_LOAD_I64, 8),
    ACC_COMMUTATIVE(EXT_OP_, ADD_AND_LOAD_F32, 8, .float_result = true),
    ACC_COMMUTATIVE(EXT_OP_, ADD_AND_LOAD_F64, 8, .float_result = true),
    ACC_COMMUTATIVE(EXT_OP_, ADD_AND_LOAD_S8, 8),
    ACC_COMMUTATIVE(EXT_OP_, ADD_AND_LOAD_U8, 8),
    ACC_COMMUTATIVE(EXT_OP_, ADD_AND_LOAD_S16, 8),
    ACC_COMMUTATIVE(EXT_OP_, ADD_AND_LOAD_U16, 8),
    /* the value */
    [WASM_OP_I32_STORE] = { EXT_OP_ACC_I32_STORE, 0, 4, 0, 8 },
    [WASM_OP_F32_STORE] = { EXT_OP_ACC_F32_STORE, 0, 4, 0, 8,
                            .float_operand = true },
    [WASM_OP_F64_STORE] = { EXT_OP_ACC_F64_STORE, 0, 4, 0, 8,
                            .float_operand = true },
    [WASM_OP_IF] = { EXT_OP_IF_ACC_I32_NEZ, 0, 0, 0, 2 + sizeof(uint8 *) },
    ACC_BRANCH(EXT_OP_BR_IF_, I32_NEZ, 0, 0, 2),
    ACC_BRANCHES_OF(EXT_OP_IF_, I32),
    ACC_BRANCHES_OF(EXT_OP_IF_, I64),
    ACC_BRANCHES_OF(EXT_OP_BR_IF_, I32),
    ACC_BRANCHES_OF(EXT_OP_BR_IF_, I64),
#if WASM_ENABLE_GC != 0
    ACC_UNARY(EXT_OP_, STRUCT_GET_I32, 4, 6),
    ACC_UNARY(EXT_OP_, STRUCT_GET_I64, 4, 6),
    ACC_UNARY(EXT_OP_, STRUCT_GET_F32, 4, 6, .float_result = true),
    ACC_UNARY(EXT_OP_, STRUCT_GET_F64, 4, 6, .float_result = true),
    ACC_UNARY(EXT_OP_, STRUCT_GET_REF, 4, 6),
    ACC_UNARY(EXT_OP_, STRUCT_GET_S8, 4, 6),
    ACC_UNARY(EXT_OP_, STRUCT_GET_U8, 4, 6),
    ACC_UNARY(EXT_OP_, STRUCT_GET_S16, 4, 6),
    ACC_UNARY(EXT_OP_, STRUCT_GET_U16, 4, 6),
    ACC_UNARY(EXT_OP_, ARRAY_LEN, 0, 2),
    /* the index */
    ACC_UNARY(EXT_OP_, ARRAY_GET_S8, 0, 4),
    ACC_UNARY(EXT_OP_, ARRAY_GET_U8, 0, 4),
    ACC_UNARY(EXT_OP_, ARRAY_GET_S16, 0, 4),
    ACC_UNARY(EXT_OP_, ARRAY_GET_U16, 0, 4),
    ACC_UNARY(EXT_OP_, ARRAY_GET_I32, 0, 4),
    ACC_UNARY(EXT_OP_, ARRAY_GET_I64, 0, 4),
    ACC_UNARY(EXT_OP_, ARRAY_GET_F32, 0, 4, .float_result = true),
    ACC_UNARY(EXT_OP_, ARRAY_GET_F64, 0, 4, .float_result = true),
    ACC_UNARY(EXT_OP_, REF_CAST, sizeof(void *), sizeof(void *) + 2),
    ACC_UNARY(EXT_OP_, REF_CAST_NULL, sizeof(void *), sizeof(void *) + 2),
    ACC_UNARY(EXT_OP_, REF_CAST_I31, 0, 2),
    ACC_UNARY(EXT_OP_, I31_GET_S, 0, 2),
    ACC_UNARY(EXT_OP_, I31_GET_U, 0, 2),
    ACC_BRANCH(EXT_OP_IF_, REF_IS_NULL, 0, 0, 2),
    ACC_BRANCH(EXT_OP_BR_IF_, REF_IS_NULL, 0, 0, 2),
    ACC_BRANCH(EXT_OP_IF_, REF_TEST, 0, sizeof(void *), sizeof(void *) + 2),
    ACC_BRANCH(EXT_OP_BR_IF_, REF_TEST, 0, sizeof(void *), sizeof(void *) + 2),
    ACC_BRANCH(EXT_OP_IF_, REF_TEST_I31, 0, 0, 2),
    ACC_BRANCH(EXT_OP_BR_IF_, REF_TEST_I31, 0, 0, 2),
    /* the array */
    ACC_BRANCH(EXT_OP_IF_, LT_U_ARRAY_LEN, 0, 0, 4),
    ACC_BRANCH(EXT_OP_BR_IF_, LT_U_ARRAY_LEN, 0, 0, 4),
#endif
};

/* What is in acc for an instruction whose label starts at the offset */
static AccValue
get_acc(const WASMLoaderContext *ctx, uint32 code_offset)
{
    AccValue acc = { NO_ACC_CELL, false };

    if (ctx->p_code_compiled && ctx->acc_end != 0
        && ctx->acc_end == code_offset) {
        acc.cell = LOAD_I16(ctx->code_compiled + ctx->acc_result_pos);
        acc.is_float = ctx->acc_is_float;
    }
    return acc;
}

/* Exchange the offsets of the operands at pos and after it. One of a preserved
   local stays in preserved_uses, at its new place. */
static void
exchange_operands(WASMLoaderContext *ctx, uint32 pos)
{
    uint8 *operands = ctx->code_compiled + pos;
    uint16 first = LOAD_U16(operands);
    uint32 i = ctx->preserved_use_count, *use = NULL;

    STORE_U16(operands, LOAD_U16(operands + sizeof(int16)));
    STORE_U16(operands + sizeof(int16), first);

    for (; i > 0 && ctx->preserved_uses[i - 1] >= pos; i--) {
        if (ctx->preserved_uses[i - 1] <= pos + sizeof(int16)) {
            if (use)
                /* both are there */
                return;
            use = ctx->preserved_uses + i - 1;
        }
    }
    if (use)
        *use = *use == pos ? pos + (uint32)sizeof(int16) : pos;
}

/* The last instruction is loaded. Make it take an operand from acc, if that is
   what the one before it left there, and note its own result. The next one may
   still join it, which gives it another label and brings it here again. */
static void
finish_instr(WASMLoaderContext *loader_ctx)
{
    uint32 label = loader_ctx->instr.label;
    uint32 label_end = loader_ctx->instr.label_end;
    AccValue acc = loader_ctx->instr.acc;
    uint32 end = get_code_offset(loader_ctx);
    const AccForm *form;
    const uint8 *operands;

    if (!loader_ctx->p_code_compiled)
        return;

    if (loader_ctx->copy_end > 0 && loader_ctx->copy_end == end) {
        /* the code ends with a copy that no other joined */
        label = copy_opcode(loader_ctx->copy_cell_num);
        label_end = end - 2 * (uint32)sizeof(int16);
        acc = get_acc(loader_ctx, label_end - LABEL_SIZE);
    }

    bh_assert(label < EXT_OP_ACC_I32_ADD);
    form = acc_forms + label;
    if (form->size == 0 || end != label_end + form->size)
        return;
    operands = loader_ctx->code_compiled + label_end;
    /* not if it got another label, or has it further on */
    if (*(void *const *)(operands - LABEL_SIZE) != handle_table[label])
        return;

    if (form->opcode != 0 && acc.cell != NO_ACC_CELL
        && form->float_operand == acc.is_float) {
        if (LOAD_I16(operands + form->operand_pos) == acc.cell)
            replace_label(loader_ctx, label_end, form->opcode);
        else if (form->exchanged != 0 && LOAD_I16(operands) == acc.cell) {
            exchange_operands(loader_ctx, label_end);
            replace_label(loader_ctx, label_end, form->exchanged);
        }
    }
    if (form->result_pos > 0) {
        loader_ctx->acc_end = end;
        loader_ctx->acc_result_pos = label_end + form->result_pos;
        loader_ctx->acc_is_float = form->float_result;
    }
}
#endif /* end of WASM_HAS_ACC != 0 */

#if WASM_HAS_WIDE_OPCODES != 0
/* Which test an instruction is, as the opcode of an if that does it too, or
   0 */
static uint32
get_branch_test(const LoaderInstr *instr)
{
    if (instr->label >= WASM_OP_I32_EQZ && instr->label <= WASM_OP_I64_GE_U)
        return EXT_OP_IF_I32_EQZ + (instr->label - WASM_OP_I32_EQZ);
    if (instr->label == WASM_OP_I32_AND)
        return EXT_OP_IF_I32_AND;
    if (instr->label == EXT_OP_I32_AND_EQZ)
        return EXT_OP_IF_I32_AND_EQZ;
#if WASM_ENABLE_GC != 0
    if (instr->label == WASM_OP_REF_IS_NULL)
        return EXT_OP_IF_REF_IS_NULL;
    if (instr->label == EXT_OP_REF_TEST)
        return EXT_OP_IF_REF_TEST;
    if (instr->label == EXT_OP_REF_TEST_NULL)
        return EXT_OP_IF_REF_TEST_NULL;
    if (instr->label == EXT_OP_REF_TEST_I31)
        return EXT_OP_IF_REF_TEST_I31;
    if (instr->label == EXT_OP_LT_U_ARRAY_LEN)
        return EXT_OP_IF_LT_U_ARRAY_LEN;
#endif
    return 0;
}

/* Make the instruction being loaded and prev a single one, with the opcode: the
   operands of prev stay, the offset of its result goes, and what this one
   emitted so far too */
static void
join_instr(WASMLoaderContext *loader_ctx, const LoaderInstr *prev,
           uint32 opcode)
{
    replace_label(loader_ctx, prev->label_end, opcode);
    wasm_loader_emit_backspace(loader_ctx,
                               get_code_offset(loader_ctx) - prev->result_pos);
    loader_ctx->instr.label = opcode;
    loader_ctx->instr.label_end = prev->label_end;
#if WASM_HAS_ACC != 0
    loader_ctx->instr.acc = prev->acc;
#endif
}

/* Whether prev is the opcode, and the instruction being loaded, of which only
   the label was emitted, can join it: no code came between them */
static bool
is_right_after(const WASMLoaderContext *loader_ctx, const LoaderInstr *prev,
               uint32 opcode)
{
    /* the validation emits no result */
    return prev->label == opcode && prev->result_count == 1
           && !(loader_ctx->frame_csp - 1)->is_stack_polymorphic
           && get_code_offset(loader_ctx)
                  == prev->result_pos + sizeof(int16) + LABEL_SIZE;
}

/* Make one instruction of the i32.and being loaded and the i32.shr_u that gives
   one of its operands, if no code came between them: the other operand may be
   a constant or a local. Put the offset of the other operand in p_other, and
   return whether it did. */
static bool
fuse_shift_and_and(WASMLoaderContext *loader_ctx, int16 *p_other)
{
    const int16 *operands;

    if (!is_right_after(loader_ctx, &loader_ctx->shift, WASM_OP_I32_SHR_U)
        || loader_ctx->stack_cell_num
               < (loader_ctx->frame_csp - 1)->stack_cell_num + 2)
        return false;

    operands = loader_ctx->frame_offset - 2;
    if (operands[0] == loader_ctx->shift_result)
        *p_other = operands[1];
    else if (operands[1] == loader_ctx->shift_result)
        *p_other = operands[0];
    else
        /* a local.set or local.tee took the result */
        return false;

    join_instr(loader_ctx, &loader_ctx->shift, EXT_OP_I32_SHR_U_AND);
    return true;
}

/* Make one instruction of the if or br_if being loaded, emitted up to the
   offset of its condition, and the test before it, if there is one and no
   copy of a local came between them. first is the opcode the branch has with
   the first test. */
static bool
fuse_test_and_branch(WASMLoaderContext *loader_ctx, uint32 first)
{
    const LoaderInstr *last = &loader_ctx->last_instr;
    uint32 test = get_branch_test(last);
    uint32 code_offset = get_code_offset(loader_ctx);

    /* the validation emits no result */
    if (test == 0 || last->result_count != 1
        || code_offset != loader_ctx->instr.label_end + sizeof(int16))
        return false;

    join_instr(loader_ctx, &loader_ctx->last_instr,
               first + (test - EXT_OP_IF_I32_EQZ));
    return true;
}

/* Make one instruction of the load being loaded, of which only the label was
   emitted, and the i32.add right before it, if there is one. Return whether it
   did. */
static bool
fuse_add_and_load(WASMLoaderContext *loader_ctx, uint8 load)
{
    uint32 opcode;

    if (!is_right_after(loader_ctx, &loader_ctx->last_instr, WASM_OP_I32_ADD))
        return false;

    if (load >= WASM_OP_I32_LOAD && load <= WASM_OP_F64_LOAD)
        opcode = EXT_OP_ADD_AND_LOAD_I32 + (load - WASM_OP_I32_LOAD);
    else if (load >= WASM_OP_I32_LOAD8_S && load <= WASM_OP_I32_LOAD16_U)
        opcode = EXT_OP_ADD_AND_LOAD_S8 + (load - WASM_OP_I32_LOAD8_S);
    else
        return false;

    join_instr(loader_ctx, &loader_ctx->last_instr, opcode);
    return true;
}

/* Make one instruction of a br_if without values and the test before it, as
   above, or without a test give it an opcode that takes the condition: both
   have only the target after the operands. Return false if past a branch there
   is no condition. */
static bool
emit_plain_br_if(WASMLoaderContext *loader_ctx)
{
    if (fuse_test_and_branch(loader_ctx, EXT_OP_BR_IF_I32_EQZ))
        return true;
    if (get_code_offset(loader_ctx)
        != loader_ctx->instr.label_end + sizeof(int16))
        return false;
    replace_label(loader_ctx, loader_ctx->instr.label_end,
                  EXT_OP_BR_IF_I32_NEZ);
    loader_ctx->instr.label = EXT_OP_BR_IF_I32_NEZ;
    return true;
}
#endif

/* Put a jump to the block in place of the last label. It takes the value on
   the top of the stack, of cell_num cells, or none if that is 0. */
static bool
emit_jump(WASMLoaderContext *loader_ctx, BranchBlock *block, uint32 cell_num,
          char *error_buf, uint32 error_buf_size)
{
    LoaderJump jump = { 0 };
    bool copies, jumps_too = false;

    if (cell_num > 0)
        jump.src = *(loader_ctx->frame_offset - cell_num);
    jump.dst = (int16)label_offset(block);
    copies = cell_num > 0 && jump.src != jump.dst;

    skip_label();
    if (copies) {
        uint32 opcode = copy_opcode(cell_num);

#if WASM_HAS_WIDE_OPCODES != 0
        if (cell_num <= 2) {
            opcode =
                cell_num == 1 ? EXT_OP_COPY_AND_BR : EXT_OP_COPY_AND_BR_I64;
            jumps_too = true;
        }
#endif
        emit_label(opcode);
        if (returns_cells(loader_ctx, cell_num))
            jump.label_end = get_code_offset(loader_ctx);
        emit_operand(loader_ctx, jump.src);
        emit_operand(loader_ctx, jump.dst);
    }
    if (!jumps_too) {
        /* all it does is jump */
        emit_label(WASM_OP_ELSE);
        /* a return with an operand doesn't fit here, as relocate_code writes
           the target */
        if (cell_num == 0 && returns_cells(loader_ctx, 0))
            jump.label_end = get_code_offset(loader_ctx);
    }
    return emit_target(loader_ctx, block, PATCH_END, &jump, error_buf,
                       error_buf_size);
}

static bool
wasm_loader_emit_br_info(WASMLoaderContext *ctx, BranchBlock *frame_csp,
                         bool is_br, char *error_buf, uint32 error_buf_size)
{
    /* br info layout:
     *  a) arity of target block
     *  b) total cell num of arity values
     *  c) each arity value's cell num
     *  d) each arity value's src frame offset
     *  e) each arity values's dst dynamic offset
     *  f) branch target address
     *
     *  Note: b-e are omitted when arity is 0 so that
     *  interpreter can recover the br info quickly.
     */
    BlockType *block_type = &frame_csp->block_type;
    uint8 *types = NULL, cell;
#if WASM_ENABLE_GC != 0
    WASMRefTypeMap *reftype_maps;
    uint32 reftype_map_count;
#endif
    uint32 arity = 0, cell_num, dynamic_offset;
    int32 i;
    int16 *frame_offset = ctx->frame_offset;

    if (ctx->validate_only)
        return true;

    /* Note: loop's arity is different from if and block. loop's arity is
     * its parameter count while if and block arity is result count.
     */
#if WASM_ENABLE_GC == 0
    if (frame_csp->label_type == LABEL_TYPE_LOOP)
        arity = block_type_get_param_types(block_type, &types);
    else
        arity = block_type_get_result_types(block_type, &types);
#else
    if (frame_csp->label_type == LABEL_TYPE_LOOP)
        arity = block_type_get_param_types(block_type, &types, &reftype_maps,
                                           &reftype_map_count);
    else
        arity = block_type_get_result_types(block_type, &types, &reftype_maps,
                                            &reftype_map_count);
#endif

    cell_num = wasm_get_cell_num(types, arity);
    dynamic_offset = label_offset(frame_csp) + cell_num;
    if (arity > 0) {
        if (!reserve_dynamic_cells(ctx, dynamic_offset, error_buf,
                                   error_buf_size))
            return false;
        if (is_br)
            ctx->dynamic_offset = dynamic_offset;
    }

    /* A br of one value at most has only the jump. With a stop, one to a loop
       checks whether to stop. The label of one past a branch may not be the
       last thing emitted. */
    if (is_br && arity <= 1
        && (WASM_ENABLE_STOP == 0 || frame_csp->label_type != LABEL_TYPE_LOOP)
        && !(ctx->frame_csp - 1)->is_stack_polymorphic)
        return emit_jump(ctx, frame_csp, cell_num, error_buf, error_buf_size);

#if WASM_HAS_WIDE_OPCODES != 0
    if (ctx->instr.opcode == WASM_OP_BR_IF) {
        if (arity > 0)
            fuse_test_and_branch(ctx, EXT_OP_BR_IF_WITH_VALUES_I32_EQZ);
        else if (emit_plain_br_if(ctx))
            return emit_target(ctx, frame_csp, PATCH_END, NULL, error_buf,
                               error_buf_size);
    }
#endif

    /* Part a */
    emit_uint32(ctx, arity);

    if (arity) {
        /* Part b */
        emit_uint32(ctx, cell_num);
        /* Part c */
        for (i = (int32)arity - 1; i >= 0; i--) {
            cell = (uint8)wasm_value_type_cell_num(types[i]);
            emit_byte(ctx, cell);
        }
        /* Part d */
        for (i = (int32)arity - 1; i >= 0; i--) {
            cell = (uint8)wasm_value_type_cell_num(types[i]);
            frame_offset -= cell;
            emit_operand(ctx, *(int16 *)(frame_offset));
        }
        /* Part e */
        for (i = (int32)arity - 1; i >= 0; i--) {
            cell = (uint8)wasm_value_type_cell_num(types[i]);
            dynamic_offset -= cell;
            emit_operand(ctx, dynamic_offset);
        }
    }

    /* Part f */
    return emit_target(ctx, frame_csp, PATCH_END, NULL, error_buf,
                       error_buf_size);
}

/* Push the offset of an operand: operand_offset if disable_emit is set, and
   else the next cell, right after the operand before it */
static bool
push_following_frame_offset(WASMLoaderContext *ctx, uint8 type,
                            bool disable_emit, int16 operand_offset,
                            char *error_buf, uint32 error_buf_size)
{
    uint32 cell_num = number_cell_num(type);
    int32 dynamic_offset;

    if (cell_num == 0 && (cell_num = wasm_value_type_cell_num(type)) == 0)
        return true;

    bh_assert(!ctx->validate_only);

    if (ctx->frame_offset + cell_num > ctx->frame_offset_boundary
        && !grow_frame_offset(ctx, cell_num, error_buf, error_buf_size))
        return false;

    if (disable_emit)
        *ctx->frame_offset = operand_offset;
    else {
        ctx->instr.result_count++;
        ctx->instr.result_pos = get_code_offset(ctx);
        emit_operand(ctx, ctx->dynamic_offset);
        *ctx->frame_offset = ctx->dynamic_offset;
        dynamic_offset = ctx->dynamic_offset + (int32)cell_num;
        if (dynamic_offset > ctx->max_dynamic_offset
            && !reserve_dynamic_cells(ctx, (uint32)dynamic_offset, error_buf,
                                      error_buf_size))
            return false;
        ctx->dynamic_offset = (int16)dynamic_offset;
    }
    ctx->frame_offset += cell_num;
    return true;
}

static inline bool
wasm_loader_push_frame_offset(WASMLoaderContext *ctx, uint8 type,
                              bool disable_emit, int16 operand_offset,
                              char *error_buf, uint32 error_buf_size)
{
    if (!disable_emit)
        ctx->dynamic_offset = next_operand_offset(ctx, type);
    return push_following_frame_offset(ctx, type, disable_emit, operand_offset,
                                       error_buf, error_buf_size);
}

/* Give back the cells of the value just taken off the stack, if they are
   dynamic ones. The next cell is then the first one of the value, as no operand
   left is past it: that also gives back the cells that nothing has between the
   value and the one that was above it. With no operand left in the block, those
   under the value come back too, such as the params under the result of a
   block.

   The next cell never goes up: the operands may have reached the preserved
   locals, when the traverse is done again, and the value may be one of these.
 */
static inline void
give_back_cells(WASMLoaderContext *ctx)
{
    const BranchBlock *block =
        ctx->frame_csp - (ctx->frame_csp > ctx->frame_csp_bottom ? 1 : 0);
    int16 offset = *ctx->frame_offset;

    if (!is_dynamic_offset(ctx, offset) || offset >= ctx->dynamic_offset)
        return;
    if ((uint32)(ctx->frame_offset - ctx->frame_offset_bottom)
            == block->stack_cell_num
        && (int16)block->outer_dynamic_offset < offset)
        offset = (int16)block->outer_dynamic_offset;
    ctx->dynamic_offset = offset;
}

/* Take the offset of a value off the stack, give back its cells and emit it */
static inline void
take_frame_offset(WASMLoaderContext *ctx, uint32 cell_num)
{
    bh_assert(!ctx->validate_only);
    ctx->frame_offset -= cell_num;
    give_back_cells(ctx);
    emit_operand(ctx, *ctx->frame_offset);
}

/* This function should be in front of wasm_loader_pop_frame_ref
    as they both use ctx->stack_cell_num, and ctx->stack_cell_num
    will be modified by wasm_loader_pop_frame_ref */
static bool
wasm_loader_pop_frame_offset(WASMLoaderContext *ctx, uint8 type,
                             char *error_buf, uint32 error_buf_size)
{
    /* if ctx->frame_csp equals ctx->frame_csp_bottom,
       then current block is the function block */
    uint32 depth = ctx->frame_csp > ctx->frame_csp_bottom ? 1 : 0;
    BranchBlock *cur_block = ctx->frame_csp - depth;
    int32 available_stack_cell =
        (int32)(ctx->stack_cell_num - cur_block->stack_cell_num);
    uint32 cell_num_to_pop;

    /* Directly return success if current block is in stack
       polymorphic state while stack is empty. */
    if (available_stack_cell <= 0 && cur_block->is_stack_polymorphic)
        return true;

    if (type == VALUE_TYPE_VOID)
        return true;

    /* Change type to ANY when the stack top is of any type, so as to
       avoid popping unneeded offsets, e.g. if type is I64/F64, we may pop
       two offsets */
    if (available_stack_cell > 0 && is_any_type(*(ctx->frame_ref - 1)))
        type = VALUE_TYPE_ANY;

    cell_num_to_pop = wasm_value_type_cell_num(type);

    /* Check the offset stack bottom to ensure the frame offset
       stack will not go underflow. But we don't thrown error
       and return true here, because the error msg should be
       given in wasm_loader_pop_frame_ref */
    if (!check_offset_pop(ctx, cell_num_to_pop))
        return true;

    take_frame_offset(ctx, cell_num_to_pop);

    (void)error_buf;
    (void)error_buf_size;
    return true;
}

/* Takes a dropped operand off the offset stack, emitting nothing */
static void
drop_frame_offset(WASMLoaderContext *ctx, uint32 cell_num)
{
    if (ctx->validate_only)
        return;

    ctx->frame_offset -= cell_num;
    give_back_cells(ctx);
}

static WASM_NOINLINE bool
push_frame_ref_and_offset(WASMLoaderContext *ctx, uint8 type, bool disable_emit,
                          int16 operand_offset, char *error_buf,
                          uint32 error_buf_size)
{
    return wasm_loader_push_frame_offset(ctx, type, disable_emit,
                                         operand_offset, error_buf,
                                         error_buf_size)
           && wasm_loader_push_frame_ref(ctx, type, error_buf, error_buf_size);
}

static WASM_NOINLINE bool
pop_frame_ref_and_offset(WASMLoaderContext *ctx, uint8 type, char *error_buf,
                         uint32 error_buf_size)
{
    uint32 cell_num = number_cell_num(type);

#if WASM_ENABLE_GC != 0
    if (cell_num == 0 && wasm_is_type_reftype(type))
        cell_num = REF_CELL_NUM;
#endif
    /* The block has the value: take its offset as wasm_loader_pop_frame_offset
       does, without looking for a missing one */
    if (cell_num > 0
        && ctx->stack_cell_num
               >= (ctx->frame_csp - 1)->stack_cell_num + cell_num
        && !is_any_type(*(ctx->frame_ref - 1))) {
        take_frame_offset(ctx, cell_num);
        return wasm_loader_pop_frame_ref(ctx, type, error_buf, error_buf_size);
    }

    /* put wasm_loader_pop_frame_offset in front of wasm_loader_pop_frame_ref */
    return wasm_loader_pop_frame_offset(ctx, type, error_buf, error_buf_size)
           && wasm_loader_pop_frame_ref(ctx, type, error_buf, error_buf_size);
}

static bool
wasm_loader_push_frame_ref_offset(WASMLoaderContext *ctx, uint8 type,
                                  bool disable_emit, int16 operand_offset,
                                  char *error_buf, uint32 error_buf_size)
{
    if (ctx->validate_only)
        return wasm_loader_push_frame_ref(ctx, type, error_buf, error_buf_size);
    return push_frame_ref_and_offset(ctx, type, disable_emit, operand_offset,
                                     error_buf, error_buf_size);
}

static bool
wasm_loader_pop_frame_ref_offset(WASMLoaderContext *ctx, uint8 type,
                                 char *error_buf, uint32 error_buf_size)
{
    if (ctx->validate_only)
        return wasm_loader_pop_frame_ref(ctx, type, error_buf, error_buf_size);
    return pop_frame_ref_and_offset(ctx, type, error_buf, error_buf_size);
}

static bool
wasm_loader_push_pop_frame_ref_offset(WASMLoaderContext *ctx, uint8 pop_cnt,
                                      uint8 type_push, uint8 type_pop,
                                      bool disable_emit, int16 operand_offset,
                                      char *error_buf, uint32 error_buf_size)
{
    uint8 i;

    if (ctx->validate_only)
        return wasm_loader_push_pop_frame_ref(ctx, pop_cnt, type_push, type_pop,
                                              error_buf, error_buf_size);

    for (i = 0; i < pop_cnt; i++) {
        if (!pop_frame_ref_and_offset(ctx, type_pop, error_buf, error_buf_size))
            return false;
    }
    return push_frame_ref_and_offset(ctx, type_push, disable_emit,
                                     operand_offset, error_buf, error_buf_size);
}

/* The slot of the constant in the table, or the free one it would take */
static LoaderConst *
find_const(LoaderConst *consts, uint32 table_bits, uint64 value, bool is_64_bit)
{
    /* the high bits of the product depend on all those of the value, also
       when it is a double whose low bits are 0 */
    uint32 i = (uint32)((value * 0x9E3779B97F4A7C15ULL) >> (64 - table_bits));

    while (consts[i].offset != 0
           && (consts[i].value != value || consts[i].is_64_bit != is_64_bit))
        i = (i + 1) & ((1 << table_bits) - 1);
    return consts + i;
}

/* Double the table of constants */
static bool
grow_consts(WASMLoaderContext *ctx, char *error_buf, uint32 error_buf_size)
{
    uint32 bits = ctx->const_table_bits + 1, i;
    LoaderConst *consts, *c;

    if (!(consts = loader_malloc((uint64)sizeof(LoaderConst) << bits, error_buf,
                                 error_buf_size)))
        return false;
    for (i = 0; i < 1u << ctx->const_table_bits; i++) {
        c = ctx->consts + i;
        if (c->offset != 0)
            *find_const(consts, bits, c->value, c->is_64_bit) = *c;
    }
    wasm_runtime_free(ctx->consts);
    ctx->consts = consts;
    ctx->const_table_bits = bits;
    return true;
}

/* Even, and their offsets fit in an int16 */
#define MAX_CONST_CELLS (INT16_MAX - 1)

/* Find the offset of a constant, which gets one when it is first seen, or 0
   if there is none left and the constant has to be emitted. The passes of
   the translation must get the same answer, or their dynamic offsets and the
   size of the code differ: the cells left only decrease, so a constant without
   one in a pass has none in the next. A call copies the constants two
   cells at a time, and a 64-bit one takes such a pair: reading it from two
   stores would wait for both. */
static bool
wasm_loader_get_const_offset(WASMLoaderContext *ctx, uint8 type, void *value,
                             int16 *offset, char *error_buf,
                             uint32 error_buf_size)
{
    /* i64 and f64 are the same, by their raw bytes, and so are i32 and f32 */
    bool is_64_bit = type == VALUE_TYPE_I64 || type == VALUE_TYPE_F64;
    LoaderConst *slot;
    uint64 key;

    bh_assert(!ctx->validate_only);
    bh_assert(is_64_bit || type == VALUE_TYPE_I32 || type == VALUE_TYPE_F32);
    if (ctx->const_num >= (1u << ctx->const_table_bits) / 2
        && !grow_consts(ctx, error_buf, error_buf_size))
        return false;

    key = is_64_bit ? *(uint64 *)value : *(uint32 *)value;
    slot = find_const(ctx->consts, ctx->const_table_bits, key, is_64_bit);
    if (slot->offset == 0) {
        if (!is_64_bit && ctx->free_const_offset != 0) {
            slot->offset = ctx->free_const_offset;
            ctx->free_const_offset = 0;
        }
        else if (ctx->const_cell_num + 2 <= MAX_CONST_CELLS) {
            ctx->const_cell_num += 2;
            slot->offset = (int16)(-(int32)ctx->const_cell_num);
            if (!is_64_bit)
                ctx->free_const_offset = (int16)(slot->offset + 1);
        }
        if (slot->offset != 0) {
            ctx->const_num++;
            slot->value = key;
            slot->is_64_bit = is_64_bit;
        }
    }
    *offset = slot->offset;
    return true;
}

/*
    PUSH(POP)_XXX = push(pop) frame_ref + push(pop) frame_offset
    -- Mostly used for the binary / compare operation
    PUSH(POP)_OFFSET_TYPE only push(pop) the frame_offset stack
    -- Mostly used in block / control instructions

    The POP will always emit the offset on the top of the frame_offset stack
    PUSH can be used in two ways:
    1. directly PUSH:
            PUSH_XXX();
        will allocate a dynamic space and emit
    2. silent PUSH:
            operand_offset = xxx; disable_emit = true;
            PUSH_XXX();
        only push the frame_offset stack, no emit
*/

#define TEMPLATE_PUSH(Type)                                                   \
    do {                                                                      \
        if (!wasm_loader_push_frame_ref_offset(loader_ctx, VALUE_TYPE_##Type, \
                                               disable_emit, operand_offset,  \
                                               error_buf, error_buf_size))    \
            goto fail;                                                        \
    } while (0)

#define TEMPLATE_PUSH_REF(Type)                                                \
    do {                                                                       \
        if (!wasm_loader_push_frame_ref_offset(loader_ctx, Type, disable_emit, \
                                               operand_offset, error_buf,      \
                                               error_buf_size))                \
            goto fail;                                                         \
    } while (0)

#define TEMPLATE_POP(Type)                                                   \
    do {                                                                     \
        if (!wasm_loader_pop_frame_ref_offset(loader_ctx, VALUE_TYPE_##Type, \
                                              error_buf, error_buf_size))    \
            goto fail;                                                       \
    } while (0)

#define TEMPLATE_POP_REF(Type)                                             \
    do {                                                                   \
        if (!wasm_loader_pop_frame_ref_offset(loader_ctx, Type, error_buf, \
                                              error_buf_size))             \
            goto fail;                                                     \
    } while (0)

#define PUSH_OFFSET_TYPE(type)                                                \
    do {                                                                      \
        if (!VALIDATE_ONLY(loader_ctx)                                        \
            && !wasm_loader_push_frame_offset(loader_ctx, type, disable_emit, \
                                              operand_offset, error_buf,      \
                                              error_buf_size))                \
            goto fail;                                                        \
    } while (0)

/* The same for a value that comes right after the one before it */
#define PUSH_FOLLOWING_OFFSET_TYPE(type)                                    \
    do {                                                                    \
        if (!VALIDATE_ONLY(loader_ctx)                                      \
            && !push_following_frame_offset(loader_ctx, type, disable_emit, \
                                            operand_offset, error_buf,      \
                                            error_buf_size))                \
            goto fail;                                                      \
    } while (0)

/* The same for the result i of a call, which writes all of them one after the
   other */
#define PUSH_RESULT_OFFSET(func_type, i)                        \
    do {                                                        \
        uint8 result_type =                                     \
            (func_type)->types[(func_type)->param_count + (i)]; \
        if ((i) == 0)                                           \
            PUSH_OFFSET_TYPE(result_type);                      \
        else                                                    \
            PUSH_FOLLOWING_OFFSET_TYPE(result_type);            \
    } while (0)

#define POP_OFFSET_TYPE(type)                                             \
    do {                                                                  \
        if (!VALIDATE_ONLY(loader_ctx)                                    \
            && !wasm_loader_pop_frame_offset(loader_ctx, type, error_buf, \
                                             error_buf_size))             \
            goto fail;                                                    \
    } while (0)

#define POP_AND_PUSH(type_pop, type_push)                         \
    do {                                                          \
        if (!(wasm_loader_push_pop_frame_ref_offset(              \
                loader_ctx, 1, type_push, type_pop, disable_emit, \
                operand_offset, error_buf, error_buf_size)))      \
            goto fail;                                            \
    } while (0)

/* type of POPs should be the same */
#define POP2_AND_PUSH(type_pop, type_push)                        \
    do {                                                          \
        if (!(wasm_loader_push_pop_frame_ref_offset(              \
                loader_ctx, 2, type_push, type_pop, disable_emit, \
                operand_offset, error_buf, error_buf_size)))      \
            goto fail;                                            \
    } while (0)

#else /* WASM_ENABLE_FAST_INTERP */

#define TEMPLATE_PUSH(Type)                                             \
    do {                                                                \
        if (!(wasm_loader_push_frame_ref(loader_ctx, VALUE_TYPE_##Type, \
                                         error_buf, error_buf_size)))   \
            goto fail;                                                  \
    } while (0)

#define TEMPLATE_PUSH_REF(Type)                                       \
    do {                                                              \
        if (!(wasm_loader_push_frame_ref(loader_ctx, Type, error_buf, \
                                         error_buf_size)))            \
            goto fail;                                                \
    } while (0)

#define TEMPLATE_POP(Type)                                             \
    do {                                                               \
        if (!(wasm_loader_pop_frame_ref(loader_ctx, VALUE_TYPE_##Type, \
                                        error_buf, error_buf_size)))   \
            goto fail;                                                 \
    } while (0)

#define TEMPLATE_POP_REF(Type)                                       \
    do {                                                             \
        if (!(wasm_loader_pop_frame_ref(loader_ctx, Type, error_buf, \
                                        error_buf_size)))            \
            goto fail;                                               \
    } while (0)

#define POP_AND_PUSH(type_pop, type_push)                              \
    do {                                                               \
        if (!(wasm_loader_push_pop_frame_ref(loader_ctx, 1, type_push, \
                                             type_pop, error_buf,      \
                                             error_buf_size)))         \
            goto fail;                                                 \
    } while (0)

/* type of POPs should be the same */
#define POP2_AND_PUSH(type_pop, type_push)                             \
    do {                                                               \
        if (!(wasm_loader_push_pop_frame_ref(loader_ctx, 2, type_push, \
                                             type_pop, error_buf,      \
                                             error_buf_size)))         \
            goto fail;                                                 \
    } while (0)
#endif /* WASM_ENABLE_FAST_INTERP */

#if WASM_ENABLE_FAST_INTERP == 0 || WASM_ENABLE_MULTI_MEMORY == 0
#define SET_MEMORY_BEFORE(memidx, label) (void)0
#define SET_MEMORY_BEFORE_PREFIXED(memidx, prefix, opcode1) (void)0
#define SET_MEMORY_AFTER() (void)0
#define EMIT_MEMIDX(memidx) (void)0
#endif

#define PUSH_I32() TEMPLATE_PUSH(I32)
#define PUSH_F32() TEMPLATE_PUSH(F32)
#define PUSH_I64() TEMPLATE_PUSH(I64)
#define PUSH_F64() TEMPLATE_PUSH(F64)
#define PUSH_V128() TEMPLATE_PUSH(V128)
#define PUSH_FUNCREF() TEMPLATE_PUSH(FUNCREF)
#define PUSH_EXTERNREF() TEMPLATE_PUSH(EXTERNREF)
#define PUSH_REF(Type) TEMPLATE_PUSH_REF(Type)
#define POP_REF(Type) TEMPLATE_POP_REF(Type)
#define PUSH_MEM_OFFSET() TEMPLATE_PUSH_REF(mem_offset_type)
#define PUSH_PAGE_COUNT() PUSH_MEM_OFFSET()
#define PUSH_TBL_ELEM_IDX() TEMPLATE_PUSH_REF(table_elem_idx_type)

#define POP_I32() TEMPLATE_POP(I32)
#define POP_F32() TEMPLATE_POP(F32)
#define POP_I64() TEMPLATE_POP(I64)
#define POP_F64() TEMPLATE_POP(F64)
#define POP_V128() TEMPLATE_POP(V128)
#define POP_FUNCREF() TEMPLATE_POP(FUNCREF)
#define POP_EXTERNREF() TEMPLATE_POP(EXTERNREF)
#define POP_STRINGREF() TEMPLATE_POP(STRINGREF)
#define POP_MEM_OFFSET() TEMPLATE_POP_REF(mem_offset_type)
#define POP_TBL_ELEM_IDX() TEMPLATE_POP_REF(table_elem_idx_type)

#if WASM_ENABLE_FAST_INTERP != 0

static bool
reserve_block_ret(WASMLoaderContext *loader_ctx, uint8 opcode,
                  bool disable_emit, char *error_buf, uint32 error_buf_size)
{
    int16 operand_offset = 0;
    BranchBlock *block = (opcode == WASM_OP_ELSE) ? loader_ctx->frame_csp - 1
                                                  : loader_ctx->frame_csp;
    BlockType *block_type = &block->block_type;
    uint8 *return_types = NULL;
#if WASM_ENABLE_GC != 0
    WASMRefTypeMap *reftype_maps = NULL;
    uint32 reftype_map_count;
#endif
    uint32 return_count = 0, value_count = 0, total_cel_num = 0;
    int32 i = 0;
    int16 dynamic_offset, dynamic_offset_org, *frame_offset = NULL,
                                              *frame_offset_org = NULL;

    bh_assert(!loader_ctx->validate_only);

#if WASM_ENABLE_GC == 0
    return_count = block_type_get_result_types(block_type, &return_types);
#else
    return_count = block_type_get_result_types(
        block_type, &return_types, &reftype_maps, &reftype_map_count);
#endif

    /* Past the block its results are the top of the stack, whatever the code
       in it, or a branch out of it, left as the next cell to use */
    if (opcode != WASM_OP_ELSE)
        loader_ctx->dynamic_offset =
            return_count > 0
                ? block->dynamic_offset
                      + (int16)wasm_get_cell_num(return_types, return_count)
                : block->outer_dynamic_offset;

    /* Copy one result and jump over the else branch at once */
    if (opcode == WASM_OP_ELSE && return_count <= 1)
        return emit_jump(loader_ctx, block,
                         wasm_get_cell_num(return_types, return_count),
                         error_buf, error_buf_size);

    /* If there is only one return value, use EXT_OP_COPY_STACK_TOP/_I64/V128
     * instead of EXT_OP_COPY_STACK_VALUES for interpreter performance. */
    if (return_count == 1) {
        uint8 cell = (uint8)wasm_value_type_cell_num(return_types[0]);
        if (block->dynamic_offset != *(loader_ctx->frame_offset - cell)) {
            uint32 start = get_code_offset(loader_ctx);
            LoaderJump copy = { 0 };

            emit_label(copy_opcode(cell));
            copy.label_end = get_code_offset(loader_ctx);
            copy.src = *(loader_ctx->frame_offset - cell);
            copy.dst = block->dynamic_offset;
            copy.falls_through = true;
            emit_operand(loader_ctx, copy.src);
            emit_operand(loader_ctx, copy.dst);
            if (loader_ctx->p_code_compiled && returns_cells(loader_ctx, cell)
                && !add_exit(loader_ctx, &copy, start,
                             get_code_offset(loader_ctx), error_buf,
                             error_buf_size))
                return false;

            loader_ctx->frame_offset -= cell;
            loader_ctx->dynamic_offset = block->dynamic_offset;
            PUSH_FOLLOWING_OFFSET_TYPE(return_types[0]);
            wasm_loader_emit_backspace(loader_ctx, sizeof(int16));
        }
        return true;
    }

    /* Copy stack top values to block's results which are in dynamic space.
     * The instruction format:
     *   Part a: values count
     *   Part b: all values total cell num
     *   Part c: each value's cell_num, src offset and dst offset
     *   Part d: each value's src offset and dst offset
     *   Part e: each value's dst offset
     */
    frame_offset = frame_offset_org = loader_ctx->frame_offset;
    dynamic_offset = dynamic_offset_org =
        block->dynamic_offset + wasm_get_cell_num(return_types, return_count);

    /* First traversal to get the count of values needed to be copied. */
    for (i = (int32)return_count - 1; i >= 0; i--) {
        uint8 cells = (uint8)wasm_value_type_cell_num(return_types[i]);

        if (frame_offset - cells < loader_ctx->frame_offset_bottom) {
            set_error_buf(error_buf, error_buf_size, "frame offset underflow");
            goto fail;
        }

        frame_offset -= cells;
        dynamic_offset -= cells;
        if (dynamic_offset != *frame_offset) {
            value_count++;
            total_cel_num += cells;
        }
    }

    if (value_count) {
        uint32 j = 0;
        uint8 *emit_data = NULL, *cells = NULL;
        int16 *src_offsets = NULL;
        uint16 *dst_offsets = NULL;
        uint64 size =
            (uint64)value_count
            * (sizeof(*cells) + sizeof(*src_offsets) + sizeof(*dst_offsets));

        /* Allocate memory for the emit data */
        if (!(emit_data = loader_malloc(size, error_buf, error_buf_size)))
            return false;

        /* the offsets come first, as they need an even address */
        src_offsets = (int16 *)emit_data;
        dst_offsets = (uint16 *)(src_offsets + value_count);
        cells = (uint8 *)(dst_offsets + value_count);

        /* insert op_copy before else opcode */
        if (opcode == WASM_OP_ELSE)
            skip_label();
        emit_label(EXT_OP_COPY_STACK_VALUES);
        /* Part a) */
        emit_uint32(loader_ctx, value_count);
        /* Part b) */
        emit_uint32(loader_ctx, total_cel_num);

        /* Second traversal to get each value's cell num,  src offset and dst
         * offset. */
        frame_offset = frame_offset_org;
        dynamic_offset = dynamic_offset_org;
        for (i = (int32)return_count - 1, j = 0; i >= 0; i--) {
            uint8 cell = (uint8)wasm_value_type_cell_num(return_types[i]);

            frame_offset -= cell;
            dynamic_offset -= cell;
            if (dynamic_offset != *frame_offset) {
                cells[j] = cell;
                /* src offset */
                src_offsets[j] = *frame_offset;
                /* dst offset */
                dst_offsets[j] = dynamic_offset;
                j++;
            }

            if (opcode == WASM_OP_ELSE) {
                *frame_offset = dynamic_offset;
            }
            else {
                loader_ctx->frame_offset = frame_offset;
                loader_ctx->dynamic_offset = dynamic_offset;
                if (!(push_following_frame_offset(loader_ctx, return_types[i],
                                                  disable_emit, operand_offset,
                                                  error_buf, error_buf_size))) {
                    wasm_runtime_free(emit_data);
                    goto fail;
                }
                wasm_loader_emit_backspace(loader_ctx, sizeof(int16));
                loader_ctx->frame_offset = frame_offset_org;
                loader_ctx->dynamic_offset = dynamic_offset_org;
            }
        }

        bh_assert(j == value_count);

        /* Emit the cells, src_offsets and dst_offsets */
        for (j = 0; j < value_count; j++)
            emit_byte(loader_ctx, cells[j]);
        for (j = 0; j < value_count; j++)
            emit_operand(loader_ctx, src_offsets[j]);
        for (j = 0; j < value_count; j++)
            emit_operand(loader_ctx, dst_offsets[j]);

        if (opcode == WASM_OP_ELSE)
            emit_label(opcode);

        wasm_runtime_free(emit_data);
    }

    /* the else jumps over its branch */
    return opcode != WASM_OP_ELSE
           || emit_target(loader_ctx, block, PATCH_END, NULL, error_buf,
                          error_buf_size);

fail:
    return false;
}
#endif /* WASM_ENABLE_FAST_INTERP */

#define PUSH_TYPE(type)                                               \
    do {                                                              \
        if (!(wasm_loader_push_frame_ref(loader_ctx, type, error_buf, \
                                         error_buf_size)))            \
            goto fail;                                                \
    } while (0)

#define POP_TYPE(type)                                               \
    do {                                                             \
        if (!(wasm_loader_pop_frame_ref(loader_ctx, type, error_buf, \
                                        error_buf_size)))            \
            goto fail;                                               \
    } while (0)

#if WASM_ENABLE_GC != 0
/* Copies into wasm_ref_type the reference type of a push that comes right
   after it, from ref_type, the module's own copy of it: the push then skips
   the lookup. A type rebuilt or changed (the non
   nullable variant, a new (ref $t)) goes through the lookup instead. */
#define SET_PUSHED_REF_TYPE(type, ref_type)          \
    do {                                             \
        if (wasm_is_type_multi_byte_type(type)) {    \
            wasm_ref_type = *(ref_type);             \
            loader_ctx->ref_type_canon = (ref_type); \
        }                                            \
    } while (0)
#else
#define SET_PUSHED_REF_TYPE(type, ref_type) (void)0
#endif

/* Push parameter i of the type; j counts its reference type maps */
#if WASM_ENABLE_GC != 0
#define PUSH_PARAM_TYPE(func_type, i, j)                                 \
    do {                                                                 \
        if (wasm_is_type_multi_byte_type((func_type)->types[i])) {       \
            bh_assert((func_type)->ref_type_maps[j].index == i);         \
            SET_PUSHED_REF_TYPE((func_type)->types[i],                   \
                                (func_type)->ref_type_maps[j].ref_type); \
            j++;                                                         \
        }                                                                \
        PUSH_TYPE((func_type)->types[i]);                                \
    } while (0)
#else
#define PUSH_PARAM_TYPE(func_type, i, j) PUSH_TYPE((func_type)->types[i])
#endif

#if WASM_ENABLE_GC == 0
#define PUSH_CSP(label_type, block_type, _start_addr)                       \
    do {                                                                    \
        if (!wasm_loader_push_frame_csp(loader_ctx, label_type, block_type, \
                                        _start_addr, error_buf,             \
                                        error_buf_size))                    \
            goto fail;                                                      \
    } while (0)

#define POP_CSP()                                                              \
    do {                                                                       \
        if (!wasm_loader_pop_frame_csp(loader_ctx, error_buf, error_buf_size)) \
            goto fail;                                                         \
    } while (0)
#else
#define PUSH_CSP(label_type, block_type, _start_addr)                          \
    do {                                                                       \
        if (!wasm_loader_push_frame_csp(loader_ctx, label_type, block_type,    \
                                        _start_addr, error_buf,                \
                                        error_buf_size))                       \
            goto fail;                                                         \
        if (mask_count > 0                                                     \
            && !wasm_loader_init_local_use_masks(loader_ctx, mask_count,       \
                                                 error_buf, error_buf_size)) { \
            goto fail;                                                         \
        }                                                                      \
    } while (0)

#define POP_CSP()                                                              \
    do {                                                                       \
        if (mask_count > 0)                                                    \
            wasm_loader_destroy_curr_local_use_masks(loader_ctx);              \
        if (!wasm_loader_pop_frame_csp(loader_ctx, error_buf, error_buf_size)) \
            goto fail;                                                         \
    } while (0)
#endif /* end of WASM_ENABLE_GC == 0 */

#if WASM_ENABLE_GC == 0
#define GET_LOCAL_REFTYPE() (void)0
#else
#define GET_LOCAL_REFTYPE()                                          \
    do {                                                             \
        if (wasm_is_type_multi_byte_type(local_type)) {              \
            local_ref_type = loader_ctx->local_ref_types[local_idx]; \
            bh_assert(local_ref_type);                               \
            wasm_ref_type = *local_ref_type;                         \
        }                                                            \
    } while (0)
#endif /* end of WASM_ENABLE_GC == 0 */

#define GET_LOCAL_INDEX_TYPE_AND_OFFSET()                                  \
    do {                                                                   \
        read_leb_uint32(p, p_end, local_idx);                              \
        if (local_idx >= param_count + local_count) {                      \
            set_error_buf_v(error_buf, error_buf_size, "unknown local %u", \
                            local_idx);                                    \
            goto fail;                                                     \
        }                                                                  \
        local_type = local_idx < param_count                               \
                         ? param_types[local_idx]                          \
                         : local_types[local_idx - param_count];           \
        local_offset = local_offsets[local_idx];                           \
        GET_LOCAL_REFTYPE();                                               \
    } while (0)

static bool
check_memory(WASMModule *module, char *error_buf, uint32 error_buf_size)
{
    if (module->memory_count == 0 && module->import_memory_count == 0) {
        set_error_buf(error_buf, error_buf_size, "unknown memory");
        return false;
    }
    return true;
}

#define CHECK_MEMORY()                                        \
    do {                                                      \
        if (!check_memory(module, error_buf, error_buf_size)) \
            goto fail;                                        \
    } while (0)

static bool
check_memory_access_align(uint8 opcode, uint32 align, char *error_buf,
                          uint32 error_buf_size)
{
    uint8 mem_access_aligns[] = {
        2, 3, 2, 3, 0, 0, 1, 1, 0, 0, 1, 1, 2, 2, /* loads */
        2, 3, 2, 3, 0, 1, 0, 1, 2                 /* stores */
    };
    bh_assert(opcode >= WASM_OP_I32_LOAD && opcode <= WASM_OP_I64_STORE32);
    if (align > mem_access_aligns[opcode - WASM_OP_I32_LOAD]) {
        set_error_buf(error_buf, error_buf_size,
                      "invalid memop flags: alignment must not be larger "
                      "than natural");
        return false;
    }
    return true;
}

#if WASM_ENABLE_SIMD != 0
#if WASM_ENABLE_FAST_INTERP != 0
static bool
check_simd_memory_access_align(uint8 opcode, uint32 align, char *error_buf,
                               uint32 error_buf_size)
{
    uint8 mem_access_aligns[] = {
        4,                /* load */
        3, 3, 3, 3, 3, 3, /* load and extend */
        0, 1, 2, 3,       /* load and splat */
        4,                /* store */
    };

    uint8 mem_access_aligns_load_lane[] = {
        0, 1, 2, 3, /* load lane */
        0, 1, 2, 3, /* store lane */
        2, 3        /* store zero */
    };

    if (!((opcode <= SIMD_v128_store)
          || (SIMD_v128_load8_lane <= opcode
              && opcode <= SIMD_v128_load64_zero))) {
        set_error_buf(error_buf, error_buf_size,
                      "the opcode doesn't include memarg");
        return false;
    }

    if ((opcode <= SIMD_v128_store
         && align > mem_access_aligns[opcode - SIMD_v128_load])
        || (SIMD_v128_load8_lane <= opcode && opcode <= SIMD_v128_load64_zero
            && align > mem_access_aligns_load_lane[opcode
                                                   - SIMD_v128_load8_lane])) {
        set_error_buf(error_buf, error_buf_size,
                      "invalid memop flags: alignment must not be larger "
                      "than natural");
        return false;
    }

    return true;
}

static bool
check_simd_access_lane(uint8 opcode, uint8 lane, char *error_buf,
                       uint32 error_buf_size)
{
    switch (opcode) {
        case SIMD_i8x16_extract_lane_s:
        case SIMD_i8x16_extract_lane_u:
        case SIMD_i8x16_replace_lane:
            if (lane >= 16) {
                goto fail;
            }
            break;
        case SIMD_i16x8_extract_lane_s:
        case SIMD_i16x8_extract_lane_u:
        case SIMD_i16x8_replace_lane:
            if (lane >= 8) {
                goto fail;
            }
            break;
        case SIMD_i32x4_extract_lane:
        case SIMD_i32x4_replace_lane:
        case SIMD_f32x4_extract_lane:
        case SIMD_f32x4_replace_lane:
            if (lane >= 4) {
                goto fail;
            }
            break;
        case SIMD_i64x2_extract_lane:
        case SIMD_i64x2_replace_lane:
        case SIMD_f64x2_extract_lane:
        case SIMD_f64x2_replace_lane:
            if (lane >= 2) {
                goto fail;
            }
            break;

        case SIMD_v128_load8_lane:
        case SIMD_v128_load16_lane:
        case SIMD_v128_load32_lane:
        case SIMD_v128_load64_lane:
        case SIMD_v128_store8_lane:
        case SIMD_v128_store16_lane:
        case SIMD_v128_store32_lane:
        case SIMD_v128_store64_lane:
        case SIMD_v128_load32_zero:
        case SIMD_v128_load64_zero:
        {
            uint8 max_lanes[] = { 16, 8, 4, 2, 16, 8, 4, 2, 4, 2 };
            if (lane >= max_lanes[opcode - SIMD_v128_load8_lane]) {
                goto fail;
            }
            break;
        }
        default:
            goto fail;
    }

    return true;
fail:
    set_error_buf(error_buf, error_buf_size, "invalid lane index");
    return false;
}

static bool
check_simd_shuffle_mask(V128 mask, char *error_buf, uint32 error_buf_size)
{
    uint8 i;
    for (i = 0; i != 16; ++i) {
        if (mask.i8x16[i] < 0 || mask.i8x16[i] >= 32) {
            set_error_buf(error_buf, error_buf_size, "invalid lane index");
            return false;
        }
    }
    return true;
}
#endif
#endif /* end of WASM_ENABLE_SIMD */

#if WASM_ENABLE_SHARED_MEMORY != 0
static bool
check_memory_align_equal(uint8 opcode, uint32 align, char *error_buf,
                         uint32 error_buf_size)
{
    uint8 wait_notify_aligns[] = { 2, 2, 3 };
    uint8 mem_access_aligns[] = {
        2, 3, 0, 1, 0, 1, 2,
    };
    uint8 expect;

    bh_assert((opcode <= WASM_OP_ATOMIC_WAIT64)
              || (opcode >= WASM_OP_ATOMIC_I32_LOAD
                  && opcode <= WASM_OP_ATOMIC_RMW_I64_CMPXCHG32_U));
    if (opcode <= WASM_OP_ATOMIC_WAIT64) {
        expect = wait_notify_aligns[opcode - WASM_OP_ATOMIC_NOTIFY];
    }
    else {
        /* 7 opcodes in every group */
        expect = mem_access_aligns[(opcode - WASM_OP_ATOMIC_I32_LOAD) % 7];
    }
    if (align != expect) {
        set_error_buf(error_buf, error_buf_size,
                      "alignment isn't equal to natural");
        return false;
    }
    return true;
}
#endif /* end of WASM_ENABLE_SHARED_MEMORY */

/* Check that the values on top of the stack, in the current block, match the
   declared types. With set_types they get those types, which a value of a
   subtype doesn't have yet. */
static bool
check_stack_top_types(WASMLoaderContext *ctx, const uint8 *types, uint32 count,
#if WASM_ENABLE_GC != 0
                      const WASMRefTypeMap *reftype_maps,
                      uint32 reftype_map_count, bool set_types,
#endif
                      char *error_buf, uint32 error_buf_size)
{
    BranchBlock *cur_block = ctx->frame_csp - 1;
    uint8 *frame_ref = ctx->frame_ref;
    int32 available_stack_cell =
        (int32)(ctx->stack_cell_num - cur_block->stack_cell_num);
    uint32 i;
#if WASM_ENABLE_GC != 0
    WASMRefTypeMap *frame_reftype_map = ctx->frame_reftype_map;
    int32 available_reftype_map =
        (int32)(ctx->reftype_map_num - cur_block->reftype_map_num);
    uint32 j = reftype_map_count;
    bool is_same = true;
#endif

    for (i = count; i-- > 0;) {
        uint8 type = types[i];
        int32 cell_num = (int32)wasm_value_type_cell_num(type);
#if WASM_ENABLE_GC != 0
        WASMRefType *ref_type = NULL;

        if (wasm_is_type_multi_byte_type(type)) {
            bh_assert(j > 0);
            ref_type = reftype_maps[--j].ref_type;
        }
        /* the pointers are the module's own copies, one for each type */
        if (available_stack_cell < cell_num || *(frame_ref - 1) != type
            || (ref_type && (frame_reftype_map - 1)->ref_type != ref_type))
#endif
        {
            if (!check_stack_top_values(ctx, frame_ref, available_stack_cell,
#if WASM_ENABLE_GC != 0
                                        frame_reftype_map,
                                        available_reftype_map,
#endif
                                        type,
#if WASM_ENABLE_GC != 0
                                        ref_type,
#endif
                                        error_buf, error_buf_size))
                return false;
#if WASM_ENABLE_GC != 0
            is_same = false;
#endif
        }
#if WASM_ENABLE_GC != 0
        /* the value may be of a subtype, so whether its type has a map
           doesn't depend on the expected one's */
        if (wasm_is_type_multi_byte_type(*(frame_ref - 1))) {
            frame_reftype_map--;
            available_reftype_map--;
        }
#endif
        frame_ref -= cell_num;
        available_stack_cell -= cell_num;
    }

#if WASM_ENABLE_GC != 0
    if (is_same || !set_types)
        return true;

    ctx->frame_ref = frame_ref;
    ctx->stack_cell_num = (uint32)(frame_ref - ctx->frame_ref_bottom);
    ctx->frame_reftype_map = frame_reftype_map;
    ctx->reftype_map_num =
        (uint32)(frame_reftype_map - ctx->frame_reftype_map_bottom);
    for (i = 0, j = 0; i < count; i++) {
        if (wasm_is_type_multi_byte_type(types[i])) {
            *ctx->ref_type_tmp = *reftype_maps[j].ref_type;
            ctx->ref_type_canon = reftype_maps[j].ref_type;
            j++;
        }
        if (!wasm_loader_push_frame_ref(ctx, types[i], error_buf,
                                        error_buf_size))
            return false;
    }
#endif
    return true;
}

static bool
wasm_loader_check_br(WASMLoaderContext *loader_ctx, uint32 depth, uint8 opcode,
                     char *error_buf, uint32 error_buf_size)
{
    BranchBlock *target_block, *cur_block;
    BlockType *target_block_type;
    uint8 *types = NULL;
    uint32 arity = 0;
    int32 i;
#if WASM_ENABLE_GC != 0
    WASMRefTypeMap *reftype_maps = NULL;
    uint32 reftype_map_count = 0;
#endif

    uint8 *frame_ref_old = loader_ctx->frame_ref;
    uint8 *frame_ref_after_popped = NULL;
    uint8 frame_ref_tmp[4] = { 0 };
    uint8 *frame_ref_buf = frame_ref_tmp;
    uint32 stack_cell_num_old = loader_ctx->stack_cell_num;
#if WASM_ENABLE_GC != 0
    WASMRefTypeMap *frame_reftype_map_old = loader_ctx->frame_reftype_map;
    WASMRefTypeMap *frame_reftype_map_after_popped = NULL;
    WASMRefTypeMap frame_reftype_map_tmp[4] = { 0 };
    WASMRefTypeMap *frame_reftype_map_buf = frame_reftype_map_tmp;
    uint32 reftype_map_num_old = loader_ctx->reftype_map_num;
    uint32 param_count;
#endif
#if WASM_ENABLE_FAST_INTERP != 0
    int16 *frame_offset_old = loader_ctx->frame_offset;
    int16 *frame_offset_after_popped = NULL;
    int16 frame_offset_tmp[4] = { 0 };
    int16 *frame_offset_buf = frame_offset_tmp;
    int16 dynamic_offset_old = loader_ctx->dynamic_offset;
#endif
    bool ret = false;

    bh_assert(loader_ctx->csp_num > 0);
    if (loader_ctx->csp_num - 1 < depth) {
        set_error_buf(error_buf, error_buf_size,
                      "unknown label, "
                      "unexpected end of section or function");
        return false;
    }

    cur_block = loader_ctx->frame_csp - 1;
    target_block = loader_ctx->frame_csp - (depth + 1);
    target_block_type = &target_block->block_type;

    /* Note: loop's arity is different from if and block. loop's arity is
     * its parameter count while if and block arity is result count.
     */
#if WASM_ENABLE_GC == 0
    if (target_block->label_type == LABEL_TYPE_LOOP)
        arity = block_type_get_param_types(target_block_type, &types);
    else
        arity = block_type_get_result_types(target_block_type, &types);
#else
    if (target_block->label_type == LABEL_TYPE_LOOP)
        arity = block_type_get_param_types(target_block_type, &types,
                                           &reftype_maps, &reftype_map_count);
    else
        arity = block_type_get_result_types(target_block_type, &types,
                                            &reftype_maps, &reftype_map_count);
    /* a function type numbers the maps of its results after its params */
    param_count = target_block->label_type == LABEL_TYPE_LOOP
                          || target_block_type->is_value_type
                      ? 0
                      : target_block_type->u.type->param_count;
    (void)param_count;
#endif

    /* If the stack is in polymorphic state, just clear the stack
     * and then re-push the values to make the stack top values
     * match block type. */
    if (cur_block->is_stack_polymorphic) {
#if WASM_ENABLE_GC != 0
        int32 j = (int32)reftype_map_count - 1;
#endif
        for (i = (int32)arity - 1; i >= 0; i--) {
#if WASM_ENABLE_GC != 0
            if (wasm_is_type_multi_byte_type(types[i])) {
                bh_assert(reftype_maps[j].index == i + param_count);
                *loader_ctx->ref_type_tmp = *reftype_maps[j].ref_type;
                j--;
            }
#endif
#if WASM_ENABLE_FAST_INTERP != 0
            POP_OFFSET_TYPE(types[i]);
#endif
            POP_TYPE(types[i]);
        }

        /* Backup stack data since it may be changed in the below
           push operations, and the stack data may be used when
           checking other target blocks of opcode br_table */
        if (opcode == WASM_OP_BR_TABLE) {
            uint64 total_size;

            frame_ref_after_popped = loader_ctx->frame_ref;
            total_size = (uint64)sizeof(uint8)
                         * (frame_ref_old - frame_ref_after_popped);
            if (total_size > sizeof(frame_ref_tmp)
                && !(frame_ref_buf = loader_malloc(total_size, error_buf,
                                                   error_buf_size))) {
                goto fail;
            }
            bh_memcpy_s(frame_ref_buf, (uint32)total_size,
                        frame_ref_after_popped, (uint32)total_size);

#if WASM_ENABLE_GC != 0
            frame_reftype_map_after_popped = loader_ctx->frame_reftype_map;
            total_size =
                (uint64)sizeof(WASMRefTypeMap)
                * (frame_reftype_map_old - frame_reftype_map_after_popped);
            if (total_size > sizeof(frame_reftype_map_tmp)
                && !(frame_reftype_map_buf = loader_malloc(
                         total_size, error_buf, error_buf_size))) {
                goto fail;
            }
            bh_memcpy_s(frame_reftype_map_buf, (uint32)total_size,
                        frame_reftype_map_after_popped, (uint32)total_size);
#endif

#if WASM_ENABLE_FAST_INTERP != 0
            frame_offset_after_popped = loader_ctx->frame_offset;
            total_size = (uint64)sizeof(int16)
                         * (frame_offset_old - frame_offset_after_popped);
            if (total_size > sizeof(frame_offset_tmp)
                && !(frame_offset_buf = loader_malloc(total_size, error_buf,
                                                      error_buf_size))) {
                goto fail;
            }
            bh_memcpy_s(frame_offset_buf, (uint32)total_size,
                        frame_offset_after_popped, (uint32)total_size);
#endif
        }

#if WASM_ENABLE_GC != 0
        j = 0;
#endif
        for (i = 0; i < (int32)arity; i++) {
#if WASM_ENABLE_GC != 0
            if (wasm_is_type_multi_byte_type(types[i])) {
                bh_assert(reftype_maps[j].index == i + param_count);
                *loader_ctx->ref_type_tmp = *reftype_maps[j].ref_type;
                j++;
            }
#endif
#if WASM_ENABLE_FAST_INTERP != 0
            bool disable_emit = true;
            int16 operand_offset = DEAD_OPERAND_OFFSET;
            PUSH_OFFSET_TYPE(types[i]);
#endif
            PUSH_TYPE(types[i]);
        }

#if WASM_ENABLE_FAST_INTERP != 0
        emit_br_info(target_block, opcode == WASM_OP_BR);
#endif

        /* Restore the stack data, note that frame_ref_bottom,
           frame_reftype_map_bottom, frame_offset_bottom may be
           re-allocated in the above push operations */
        if (opcode == WASM_OP_BR_TABLE) {
            uint32 total_size;

            /* The stack operand num should not be smaller than before
               after pop and push operations */
            bh_assert(loader_ctx->stack_cell_num >= stack_cell_num_old);
            loader_ctx->stack_cell_num = stack_cell_num_old;
            loader_ctx->frame_ref =
                loader_ctx->frame_ref_bottom + stack_cell_num_old;
            total_size = (uint32)(sizeof(uint8)
                                  * (frame_ref_old - frame_ref_after_popped));
            bh_memcpy_s((uint8 *)loader_ctx->frame_ref - total_size, total_size,
                        frame_ref_buf, total_size);

#if WASM_ENABLE_GC != 0
            /* There may be fewer maps than before: a label's type may have
               none where the value's had one */
            loader_ctx->reftype_map_num = reftype_map_num_old;
            loader_ctx->frame_reftype_map =
                loader_ctx->frame_reftype_map_bottom + reftype_map_num_old;
            total_size = (uint32)(sizeof(WASMRefTypeMap)
                                  * (frame_reftype_map_old
                                     - frame_reftype_map_after_popped));
            bh_memcpy_s((uint8 *)loader_ctx->frame_reftype_map - total_size,
                        total_size, frame_reftype_map_buf, total_size);
#endif

#if WASM_ENABLE_FAST_INTERP != 0
            if (!loader_ctx->validate_only) {
                loader_ctx->frame_offset =
                    loader_ctx->frame_offset_bottom + stack_cell_num_old;
                total_size =
                    (uint32)(sizeof(int16)
                             * (frame_offset_old - frame_offset_after_popped));
                bh_memcpy_s((uint8 *)loader_ctx->frame_offset - total_size,
                            total_size, frame_offset_buf, total_size);
            }
            /* each target pops the same operands, whose cells are given
               back once */
            loader_ctx->dynamic_offset = dynamic_offset_old;
#endif
        }

        ret = true;
        goto cleanup_and_return;
    }

    /* Check stack top values match target block type. If the branch isn't
       taken, they have the types of the label; after a br there are none, and
       each label of a br_table is checked against the operands. */
    if (arity > 0
        && !check_stack_top_types(loader_ctx, types, arity,
#if WASM_ENABLE_GC != 0
                                  reftype_maps, reftype_map_count,
                                  opcode != WASM_OP_BR
                                      && opcode != WASM_OP_BR_TABLE,
#endif
                                  error_buf, error_buf_size))
        goto fail;

#if WASM_ENABLE_FAST_INTERP != 0
    emit_br_info(target_block, opcode == WASM_OP_BR);
#endif

    ret = true;

cleanup_and_return:
fail:
    if (frame_ref_buf && frame_ref_buf != frame_ref_tmp)
        wasm_runtime_free(frame_ref_buf);
#if WASM_ENABLE_GC != 0
    if (frame_reftype_map_buf && frame_reftype_map_buf != frame_reftype_map_tmp)
        wasm_runtime_free(frame_reftype_map_buf);
#endif
#if WASM_ENABLE_FAST_INTERP != 0
    if (frame_offset_buf && frame_offset_buf != frame_offset_tmp)
        wasm_runtime_free(frame_offset_buf);
#endif

    return ret;
}

static BranchBlock *
check_branch_block(WASMLoaderContext *loader_ctx, uint8 **p_buf, uint8 *buf_end,
                   uint8 opcode, char *error_buf, uint32 error_buf_size)
{
    uint8 *p = *p_buf, *p_end = buf_end;
    BranchBlock *frame_csp_tmp;
    uint32 depth;

    read_leb_uint32(p, p_end, depth);
    if (!wasm_loader_check_br(loader_ctx, depth, opcode, error_buf,
                              error_buf_size)) {
        goto fail;
    }

    frame_csp_tmp = loader_ctx->frame_csp - depth - 1;

    *p_buf = p;
    return frame_csp_tmp;
fail:
    return NULL;
}

#if WASM_ENABLE_TAIL_CALL != 0 || WASM_ENABLE_GC != 0
/* Check that a function can return what a tail call of the callee returns */
static bool
check_tail_call_results(const WASMModule *module, const WASMFuncType *callee,
                        const WASMFuncType *caller, char *error_buf,
                        uint32 error_buf_size)
{
#if WASM_ENABLE_GC == 0
    uint32 i;

    if (callee->result_count != caller->result_count) {
        set_error_buf_v(error_buf, error_buf_size, "%s%u%s",
                        "type mismatch: expect ", caller->result_count,
                        " return values but got other");
        return false;
    }
    for (i = 0; i < callee->result_count; i++) {
        uint8 type = caller->types[caller->param_count + i];

        if (callee->types[callee->param_count + i] != type) {
            set_error_buf_v(error_buf, error_buf_size, "%s%s%s",
                            "type mismatch: expect ",
                            wasm_loader_type_name(type), " but got other");
            return false;
        }
    }
#else
    if (!wasm_func_type_result_is_subtype_of(callee, caller, module->types,
                                             module->type_count)) {
        set_error_buf(error_buf, error_buf_size,
                      "type mismatch: invalid func result types");
        return false;
    }
#endif
    (void)module;
    return true;
}
#endif

#if WASM_ENABLE_GC != 0
/* Check that a branch to the block hands over a value; that the last one is a
   reference is left to the check of the stack */
static bool
check_label_takes_ref(BranchBlock *block, char *error_buf,
                      uint32 error_buf_size)
{
    if (block_type_get_arity(&block->block_type, block->label_type) == 0) {
        set_error_buf(error_buf, error_buf_size,
                      "type mismatch: expect a label that takes a reference");
        return false;
    }
    return true;
}
#endif

#if WASM_ENABLE_FAST_INTERP == 0 && WASM_ENABLE_GC != 0
/* Rewrite the local.get, local.set or local.tee from p_org to p with an opcode
   that has the offset in one byte, if the local is a reference and its offset
   fits */
static void
use_local_fast_ref(uint8 *p_org, uint8 *p, uint8 fast_opcode, uint8 local_type,
                   uint16 local_offset)
{
    if (local_offset >= 0x100 || !wasm_is_type_reftype(local_type))
        return;

    *p_org++ = fast_opcode;
    *p_org++ = (uint8)local_offset;
    while (p_org < p)
        *p_org++ = WASM_OP_NOP;
}
#endif

#if WASM_ENABLE_EXCE_HANDLING != 0
/* Check that the label of a catch clause takes the values of the tag, none if
   tag_type is NULL, and then (ref exn) if with_exnref. *p_cell_num gets the
   cells that the label takes. */
static bool
check_catch_label_types(const WASMModule *module, const WASMFuncType *tag_type,
                        bool with_exnref, BranchBlock *target_block,
                        uint32 *p_cell_num, char *error_buf,
                        uint32 error_buf_size)
{
    BlockType *block_type = &target_block->block_type;
    uint8 *types = NULL;
    uint32 arity, value_count, j;
#if WASM_ENABLE_GC != 0
    WASMRefTypeMap *reftype_maps = NULL;
    uint32 reftype_map_count = 0, map_idx = 0;
#endif

    /* a loop's label takes its parameters, every other one its results */
#if WASM_ENABLE_GC == 0
    if (target_block->label_type == LABEL_TYPE_LOOP)
        arity = block_type_get_param_types(block_type, &types);
    else
        arity = block_type_get_result_types(block_type, &types);
#else
    if (target_block->label_type == LABEL_TYPE_LOOP) {
        arity = block_type_get_param_types(block_type, &types, &reftype_maps,
                                           &reftype_map_count);
    }
    else {
        arity = block_type_get_result_types(block_type, &types, &reftype_maps,
                                            &reftype_map_count);
    }
#endif

    value_count = tag_type ? tag_type->param_count : 0;
    if (arity != value_count + (with_exnref ? 1 : 0)) {
        set_error_buf(error_buf, error_buf_size,
                      "type mismatch: catch clause label arity "
                      "does not match the tag");
        return false;
    }

    for (j = 0; j < arity; j++) {
        uint8 label_type = types[j];
#if WASM_ENABLE_GC == 0
        if (tag_type->types[j] != label_type)
#else
        uint8 tag_param_type;
        WASMRefType *tag_param_ref_type = NULL, *label_ref_type = NULL;
        WASMRefType exn_ref_type = { 0 };

        if (j < value_count) {
            tag_param_type = tag_type->types[j];
            if (wasm_is_type_multi_byte_type(tag_param_type))
                tag_param_ref_type = wasm_reftype_map_find(
                    tag_type->ref_type_maps, tag_type->ref_type_map_count, j);
        }
        else {
            /* (ref exn) */
            wasm_set_refheaptype_common(&exn_ref_type.ref_ht_common, false,
                                        HEAP_TYPE_EXN);
            tag_param_type = exn_ref_type.ref_type;
            tag_param_ref_type = &exn_ref_type;
        }
        /* the maps are in the order of the types */
        if (wasm_is_type_multi_byte_type(label_type)) {
            bh_assert(map_idx < reftype_map_count);
            label_ref_type = reftype_maps[map_idx++].ref_type;
        }

        if (!wasm_reftype_is_subtype_of(tag_param_type, tag_param_ref_type,
                                        label_type, label_ref_type,
                                        module->types, module->type_count))
#endif
        {
            set_error_buf(error_buf, error_buf_size,
                          "type mismatch: catch clause label does not "
                          "accept the exception's values");
            return false;
        }
    }

    *p_cell_num = wasm_get_cell_num(types, arity);
    return true;
}

#if WASM_ENABLE_FAST_INTERP != 0
/* Record a catch clause for its handler, which takes it the way a br takes its
   label: the values go where wasm_loader_emit_br_info would put them, and the
   target is set when the label's block ends */
static bool
emit_catch_clause(WASMLoaderContext *ctx, BranchBlock *target_block,
                  uint32 tag_index, uint32 cell_num, bool with_exnref,
                  char *error_buf, uint32 error_buf_size)
{
    if (ctx->p_code_compiled) {
        WASMFastEHClause *clause =
            add_eh_clause(ctx, error_buf, error_buf_size);

        if (!clause)
            return false;
        clause->tag_index = tag_index;
        clause->cell_num = cell_num;
        clause->with_exnref = with_exnref;
        clause->dst_offset = label_offset(target_block);
        if (target_block->label_type == LABEL_TYPE_LOOP) {
            clause->u.target = target_block->code_compiled;
        }
        else {
            clause->u.prev_catch = target_block->eh_last_catch;
            target_block->eh_last_catch = ctx->eh_clause_count;
        }
    }
    return cell_num == 0 || ctx->validate_only
           || reserve_dynamic_cells(ctx, label_offset(target_block) + cell_num,
                                    error_buf, error_buf_size);
}
#endif

/**
 * Validate the vector of catch clauses of a try_table and advance *p_buf past
 * it, leaving it at the first instruction of the block body.
 *
 * A clause's label is resolved in the context *outside* the try_table block --
 * the block's own csp entry is pushed only after this returns -- and the types
 * that label expects have to accept the tag's parameters, and then (ref exn) if
 * the clause is catch_ref or catch_all_ref, since those are what a throw hands
 * over to it.
 */
static bool
check_try_table_catch_clauses(WASMModule *module, WASMLoaderContext *loader_ctx,
                              uint8 **p_buf, uint8 *buf_end, char *error_buf,
                              uint32 error_buf_size)
{
    uint8 *p = *p_buf, *p_end = buf_end;
    uint32 clause_count, i;

    read_leb_uint32(p, p_end, clause_count);

    for (i = 0; i < clause_count; i++) {
        uint8 clause_kind;
        uint32 tag_index = 0, label_depth, cell_num;
        /* catch_ref or catch_all_ref: an exnref comes after the values */
        bool with_exnref;
        WASMFuncType *tag_type = NULL;
        BranchBlock *target_block;

        CHECK_BUF(p, p_end, 1);
        clause_kind = read_uint8(p);

        if (clause_kind > CATCH_KIND_CATCH_ALL_REF) {
            set_error_buf(error_buf, error_buf_size, "invalid catch clause");
            goto fail;
        }
        with_exnref = CATCH_KIND_HAS_EXNREF(clause_kind);
#if WASM_ENABLE_GC == 0
        if (with_exnref) {
            /* an exnref refers to an object of the GC heap */
            set_error_buf(error_buf, error_buf_size,
                          "unsupported catch clause: "
                          "catch_ref and catch_all_ref need GC");
            goto fail;
        }
#endif

        if (CATCH_KIND_HAS_TAG(clause_kind)) {
            read_leb_uint32(p, p_end, tag_index);
            if (tag_index >= module->import_tag_count + module->tag_count) {
                set_error_buf_v(error_buf, error_buf_size, "unknown tag %u",
                                tag_index);
                goto fail;
            }
            if (tag_index < module->import_tag_count)
                tag_type = module->import_tags[tag_index].u.tag.tag_type;
            else
                tag_type = module->tags[tag_index - module->import_tag_count]
                               ->tag_type;

            if (tag_type->result_count != 0) {
                set_error_buf(error_buf, error_buf_size,
                              "tag type signature does not return void");
                goto fail;
            }
        }

        read_leb_uint32(p, p_end, label_depth);
        if (label_depth >= loader_ctx->csp_num) {
            set_error_buf(error_buf, error_buf_size,
                          "unknown label, "
                          "unexpected end of section or function");
            goto fail;
        }
        target_block = loader_ctx->frame_csp - (label_depth + 1);

        if (!check_catch_label_types(module, tag_type, with_exnref,
                                     target_block, &cell_num, error_buf,
                                     error_buf_size))
            goto fail;
#if WASM_ENABLE_FAST_INTERP != 0
        if (!emit_catch_clause(loader_ctx, target_block,
                               tag_type ? tag_index : FAST_EH_CATCH_ALL,
                               cell_num, with_exnref, error_buf,
                               error_buf_size))
            goto fail;
#endif
    }

    *p_buf = p;
    return true;
fail:
    return false;
}

static BranchBlock *
check_branch_block_for_delegate(WASMLoaderContext *loader_ctx, uint8 **p_buf,
                                uint8 *buf_end, char *error_buf,
                                uint32 error_buf_size)
{
    uint8 *p = *p_buf, *p_end = buf_end;
    BranchBlock *frame_csp_tmp;
    uint32 depth;

    read_leb_uint32(p, p_end, depth);
    /*
     * Note: "delegate 0" means the surrounding block, not the
     * try-delegate block itself.
     *
     * Note: the caller hasn't popped the try-delegate frame yet.
     */
    bh_assert(loader_ctx->csp_num > 0);
    if (loader_ctx->csp_num - 1 <= depth) {
#if WASM_ENABLE_SPEC_TEST == 0
        set_error_buf(error_buf, error_buf_size, "unknown delegate label");
#else
        set_error_buf(error_buf, error_buf_size, "unknown label");
#endif
        goto fail;
    }
    frame_csp_tmp = loader_ctx->frame_csp - depth - 2;
#if WASM_ENABLE_FAST_INTERP != 0
    emit_br_info(frame_csp_tmp, false);
#endif

    *p_buf = p;
    return frame_csp_tmp;
fail:
    return NULL;
}
#endif /* end of WASM_ENABLE_EXCE_HANDLING != 0 */

static bool
check_block_stack(WASMLoaderContext *loader_ctx, BranchBlock *block,
                  char *error_buf, uint32 error_buf_size)
{
    BlockType *block_type = &block->block_type;
    uint8 *return_types = NULL;
    uint32 return_count = 0;
    int32 available_stack_cell, return_cell_num, i;
#if WASM_ENABLE_GC != 0
    WASMRefTypeMap *return_reftype_maps = NULL;
    uint32 param_count, return_reftype_map_count = 0;
#endif

    available_stack_cell =
        (int32)(loader_ctx->stack_cell_num - block->stack_cell_num);

#if WASM_ENABLE_GC == 0
    return_count = block_type_get_result_types(block_type, &return_types);
#else
    return_count = block_type_get_result_types(block_type, &return_types,
                                               &return_reftype_maps,
                                               &return_reftype_map_count);
    param_count =
        block_type->is_value_type ? 0 : block_type->u.type->param_count;
    (void)param_count;
#endif
    return_cell_num =
        return_count > 0 ? wasm_get_cell_num(return_types, return_count) : 0;

    /* If the stack is in polymorphic state, just clear the stack
     * and then re-push the values to make the stack top values
     * match block type. */
    if (block->is_stack_polymorphic) {
#if WASM_ENABLE_GC != 0
        int32 j = (int32)return_reftype_map_count - 1;
#endif
        for (i = (int32)return_count - 1; i >= 0; i--) {
#if WASM_ENABLE_GC != 0
            if (wasm_is_type_multi_byte_type(return_types[i])) {
                bh_assert(return_reftype_maps[j].index == i + param_count);
                *loader_ctx->ref_type_tmp = *return_reftype_maps[j].ref_type;
                j--;
            }
#endif
#if WASM_ENABLE_FAST_INTERP != 0
            POP_OFFSET_TYPE(return_types[i]);
#endif
            POP_TYPE(return_types[i]);
        }

        /* Check stack is empty */
        if (loader_ctx->stack_cell_num != block->stack_cell_num) {
            set_error_buf(
                error_buf, error_buf_size,
                "type mismatch: stack size does not match block type");
            goto fail;
        }

#if WASM_ENABLE_GC != 0
        j = 0;
#endif
        for (i = 0; i < (int32)return_count; i++) {
#if WASM_ENABLE_GC != 0
            if (wasm_is_type_multi_byte_type(return_types[i])) {
                bh_assert(return_reftype_maps[j].index == i + param_count);
                *loader_ctx->ref_type_tmp = *return_reftype_maps[j].ref_type;
                j++;
            }
#endif
#if WASM_ENABLE_FAST_INTERP != 0
            bool disable_emit = true;
            int16 operand_offset = DEAD_OPERAND_OFFSET;
            PUSH_OFFSET_TYPE(return_types[i]);
#endif
            PUSH_TYPE(return_types[i]);
        }
        return true;
    }

    if (available_stack_cell != return_cell_num) {
#if WASM_ENABLE_EXCE_HANDLING != 0
        /* testspec: this error message format is expected by try_catch.wast */
        snprintf(
            error_buf, error_buf_size, "type mismatch: %s requires [%s]%s[%s]",
            block->label_type == LABEL_TYPE_TRY
                    || (block->label_type == LABEL_TYPE_CATCH
                        && return_cell_num > 0)
                ? "instruction"
                : "block",
            return_cell_num > 0 ? wasm_loader_type_name(return_types[0]) : "",
            " but stack has ",
            available_stack_cell > 0
                ? wasm_loader_type_name(*(loader_ctx->frame_ref - 1))
                : "");
        goto fail;
#else
        set_error_buf(error_buf, error_buf_size,
                      "type mismatch: stack size does not match block type");
        goto fail;
#endif
    }

    /* Check stack values match return types. Past the block they have the
       declared ones, whatever the path that left them. */
    return return_count == 0
           || check_stack_top_types(loader_ctx, return_types, return_count,
#if WASM_ENABLE_GC != 0
                                    return_reftype_maps,
                                    return_reftype_map_count, true,
#endif
                                    error_buf, error_buf_size);

fail:
    return false;
}

#if WASM_ENABLE_FAST_INTERP != 0
/* Copy parameters to dynamic space.
 * 1) POP original parameter out;
 * 2) Push and copy original values to dynamic space.
 * The copy instruction format:
 *   Part a: param count
 *   Part b: all param total cell num
 *   Part c: each param's cell_num, src offset and dst offset
 *   Part d: each param's src offset
 *   Part e: each param's dst offset
 */
static bool
copy_params_to_dynamic_space(WASMLoaderContext *loader_ctx, char *error_buf,
                             uint32 error_buf_size)
{
    bool ret = false;
    int16 *frame_offset = NULL;
    uint8 *cells = NULL, cell;
    int16 *src_offsets = NULL;
    uint8 *emit_data = NULL;
    uint32 i;
    BranchBlock *block = loader_ctx->frame_csp - 1;
    BlockType *block_type = &block->block_type;
    WASMFuncType *wasm_type = block_type->u.type;
    uint32 param_count = block_type->u.type->param_count;
    int16 condition_offset = 0;
    bool disable_emit = false;
    bool is_if_block = (block->label_type == LABEL_TYPE_IF ? true : false);
    int16 operand_offset = 0;

    uint64 size = (uint64)param_count * (sizeof(*cells) + sizeof(*src_offsets));
    bh_assert(size > 0);

    /* For if block, we also need copy the condition operand offset. */
    if (is_if_block)
        size += sizeof(*cells) + sizeof(*src_offsets);

    /* Allocate memory for the emit data */
    if (!(emit_data = loader_malloc(size, error_buf, error_buf_size)))
        return false;

    /* the offsets come first, as they need an even address */
    src_offsets = (int16 *)emit_data;
    cells = (uint8 *)(src_offsets + param_count);

    if (is_if_block)
        condition_offset = *loader_ctx->frame_offset;

    /* POP original parameter out */
    for (i = 0; i < param_count; i++) {
        POP_OFFSET_TYPE(wasm_type->types[param_count - i - 1]);
        wasm_loader_emit_backspace(loader_ctx, sizeof(int16));
    }
    block->outer_dynamic_offset = loader_ctx->dynamic_offset;
    frame_offset = loader_ctx->frame_offset;

    /* Get each param's cell num and src offset */
    for (i = 0; i < param_count; i++) {
        cell = (uint8)wasm_value_type_cell_num(wasm_type->types[i]);
        cells[i] = cell;
        src_offsets[i] = *frame_offset;
        frame_offset += cell;
    }
    /* emit copy instruction */
    emit_label(EXT_OP_COPY_STACK_VALUES);
    /* Part a) */
    emit_uint32(loader_ctx, is_if_block ? param_count + 1 : param_count);
    /* Part b) */
    emit_uint32(loader_ctx, is_if_block ? wasm_type->param_cell_num + 1
                                        : wasm_type->param_cell_num);
    /* Part c) */
    for (i = 0; i < param_count; i++)
        emit_byte(loader_ctx, cells[i]);
    if (is_if_block)
        emit_byte(loader_ctx, 1);

    /* Part d) */
    for (i = 0; i < param_count; i++)
        emit_operand(loader_ctx, src_offsets[i]);
    if (is_if_block)
        emit_operand(loader_ctx, condition_offset);

    /* Since the start offset to save the block's params and
     * the start offset to save the block's results may be
     * different, we remember the dynamic offset for loop block
     * so that we can use it to copy the stack operands to the
     * loop block's params in wasm_loader_emit_br_info. */
    loader_ctx->dynamic_offset =
        next_operand_offset(loader_ctx, wasm_type->types[0]);
    if (block->label_type == LABEL_TYPE_LOOP)
        block->start_dynamic_offset = loader_ctx->dynamic_offset;

    /* Part e) */
    /* Push to dynamic space. The push will emit the dst offset. */
    for (i = 0; i < param_count; i++)
        PUSH_FOLLOWING_OFFSET_TYPE(wasm_type->types[i]);
    if (is_if_block)
        PUSH_FOLLOWING_OFFSET_TYPE(VALUE_TYPE_I32);

    ret = true;

fail:
    /* Free the emit data */
    wasm_runtime_free(emit_data);

    return ret;
}
#endif

#if WASM_ENABLE_GC == 0
#define RESET_REFTYPE_MAP_STACK() (void)0
#else
#define RESET_REFTYPE_MAP_STACK()                                            \
    do {                                                                     \
        loader_ctx->reftype_map_num =                                        \
            (loader_ctx->frame_csp - 1)->reftype_map_num;                    \
        loader_ctx->frame_reftype_map = loader_ctx->frame_reftype_map_bottom \
                                        + loader_ctx->reftype_map_num;       \
    } while (0)
#endif

/* reset the stack to the state of before entering the last block */
#if WASM_ENABLE_FAST_INTERP != 0
#define RESET_STACK()                                                         \
    do {                                                                      \
        loader_ctx->stack_cell_num =                                          \
            (loader_ctx->frame_csp - 1)->stack_cell_num;                      \
        loader_ctx->frame_ref =                                               \
            loader_ctx->frame_ref_bottom + loader_ctx->stack_cell_num;        \
        if (!VALIDATE_ONLY(loader_ctx))                                       \
            loader_ctx->frame_offset =                                        \
                loader_ctx->frame_offset_bottom + loader_ctx->stack_cell_num; \
        RESET_REFTYPE_MAP_STACK();                                            \
    } while (0)
#else
#define RESET_STACK()                                                  \
    do {                                                               \
        loader_ctx->stack_cell_num =                                   \
            (loader_ctx->frame_csp - 1)->stack_cell_num;               \
        loader_ctx->frame_ref =                                        \
            loader_ctx->frame_ref_bottom + loader_ctx->stack_cell_num; \
        RESET_REFTYPE_MAP_STACK();                                     \
    } while (0)
#endif

/* set current block's stack polymorphic state */
#define SET_CUR_BLOCK_STACK_POLYMORPHIC_STATE(flag)          \
    do {                                                     \
        BranchBlock *_cur_block = loader_ctx->frame_csp - 1; \
        _cur_block->is_stack_polymorphic = flag;             \
    } while (0)

#if WASM_ENABLE_GC != 0
#define RESET_LOCAL_USE_MASKS()                                              \
    do {                                                                     \
        if (mask_count > 0                                                   \
            && !wasm_loader_init_local_use_masks(loader_ctx, mask_count,     \
                                                 error_buf, error_buf_size)) \
            goto fail;                                                       \
    } while (0)
#else
#define RESET_LOCAL_USE_MASKS() (void)0
#endif

#if WASM_ENABLE_EXCE_HANDLING != 0
/* End the body of a try, or of the catch before, and start a catch: none of
   its values, of the locals it set or of its dead code goes over */
#define START_CATCH(_label_type)                                 \
    do {                                                         \
        if (!check_block_stack(loader_ctx, cur_block, error_buf, \
                               error_buf_size))                  \
            goto fail;                                           \
        cur_block->label_type = _label_type;                     \
        RESET_LOCAL_USE_MASKS();                                 \
        RESET_STACK();                                           \
        SET_CUR_BLOCK_STACK_POLYMORPHIC_STATE(false);            \
    } while (0)
#endif /* end of WASM_ENABLE_EXCE_HANDLING != 0 */

#define BLOCK_HAS_PARAM(block_type) \
    (!block_type.is_value_type && block_type.u.type->param_count > 0)

#define PRESERVE_LOCAL_FOR_BLOCK(skip_top)                               \
    do {                                                                 \
        /* the validation has no offsets */                              \
        if (!VALIDATE_ONLY(loader_ctx)                                   \
            && !(preserve_local_for_block(loader_ctx, opcode, skip_top,  \
                                          error_buf, error_buf_size))) { \
            goto fail;                                                   \
        }                                                                \
    } while (0)

#if WASM_ENABLE_REF_TYPES != 0 || WASM_ENABLE_GC != 0
static bool
get_table_elem_type(const WASMModule *module, uint32 table_idx,
                    uint8 *p_elem_type, void **p_ref_type, char *error_buf,
                    uint32 error_buf_size)
{
    if (!check_table_index(module, table_idx, error_buf, error_buf_size)) {
        return false;
    }

    if (table_idx < module->import_table_count) {
        if (p_elem_type)
            *p_elem_type =
                module->import_tables[table_idx].u.table.table_type.elem_type;
#if WASM_ENABLE_GC != 0
        if (p_ref_type)
            *((WASMRefType **)p_ref_type) =
                module->import_tables[table_idx]
                    .u.table.table_type.elem_ref_type;
#endif
    }
    else {
        if (p_elem_type)
            *p_elem_type =
                module->tables[table_idx - module->import_table_count]
                    .table_type.elem_type;
#if WASM_ENABLE_GC != 0
        if (p_ref_type)
            *((WASMRefType **)p_ref_type) =
                module->tables[table_idx - module->import_table_count]
                    .table_type.elem_ref_type;
#endif
    }
    return true;
}

static bool
get_table_seg_elem_type(const WASMModule *module, uint32 table_seg_idx,
                        uint8 *p_elem_type, void **p_elem_ref_type,
                        char *error_buf, uint32 error_buf_size)
{
    if (table_seg_idx >= module->table_seg_count) {
        set_error_buf_v(error_buf, error_buf_size, "unknown elem segment %u",
                        table_seg_idx);
        return false;
    }

    if (p_elem_type) {
        *p_elem_type = module->table_segments[table_seg_idx].elem_type;
    }
#if WASM_ENABLE_GC != 0
    if (p_elem_ref_type)
        *((WASMRefType **)p_elem_ref_type) =
            module->table_segments[table_seg_idx].elem_ref_type;
#endif
    return true;
}
#endif

#if WASM_ENABLE_LOAD_CUSTOM_SECTION != 0
const uint8 *
wasm_loader_get_custom_section(WASMModule *module, WASMName name, uint32 *len)
{
    WASMCustomSection *section = module->custom_section_list;

    while (section) {
        if (wasm_name_equal(section->name, name)) {
            if (len) {
                *len = section->content_len;
            }
            return section->content_addr;
        }

        section = section->next;
    }

    return NULL;
}
#endif

#if 0
#define HANDLE_OPCODE(opcode) #opcode
DEFINE_GOTO_TABLE(const char *, op_mnemonics);
#undef HANDLE_OPCODE
#endif

/* The traverse that emits the code checks the format too: it may be the first
   one to read the function (see LoadArgs.lazy_validation) */
#define pb_read_leb_uint32 read_leb_uint32
#define pb_read_leb_int32 read_leb_int32
#define pb_read_leb_int64 read_leb_int64
#define pb_read_leb_memarg read_leb_memarg
#define pb_read_leb_mem_offset read_leb_mem_offset

#if WASM_ENABLE_FAST_INTERP != 0 && WASM_ENABLE_GC != 0
/* The fast interpreter's opcode for struct.get, struct.get_s, struct.get_u
   or struct.set of a field of the type */
static uint32
struct_access_opcode(uint32 opcode, uint8 field_type)
{
    bool set = opcode == WASM_OP_STRUCT_SET;
    bool sign = opcode == WASM_OP_STRUCT_GET_S;

#if WASM_HAS_WIDE_OPCODES != 0
    if (!set && field_type == VALUE_TYPE_F32)
        return EXT_OP_STRUCT_GET_F32;
    if (!set && field_type == VALUE_TYPE_F64)
        return EXT_OP_STRUCT_GET_F64;
#endif
    switch (field_type) {
        case PACKED_TYPE_I8:
            return set ? EXT_OP_STRUCT_SET_I8
                       : (sign ? EXT_OP_STRUCT_GET_S8 : EXT_OP_STRUCT_GET_U8);
        case PACKED_TYPE_I16:
            return set ? EXT_OP_STRUCT_SET_I16
                       : (sign ? EXT_OP_STRUCT_GET_S16 : EXT_OP_STRUCT_GET_U16);
        case VALUE_TYPE_I32:
        case VALUE_TYPE_F32:
            return set ? EXT_OP_STRUCT_SET_I32 : EXT_OP_STRUCT_GET_I32;
        case VALUE_TYPE_I64:
        case VALUE_TYPE_F64:
            return set ? EXT_OP_STRUCT_SET_I64 : EXT_OP_STRUCT_GET_I64;
        case VALUE_TYPE_V128:
            return set ? EXT_OP_STRUCT_SET_V128 : EXT_OP_STRUCT_GET_V128;
        default:
            bh_assert(wasm_is_type_reftype(field_type));
            return set ? EXT_OP_STRUCT_SET_REF : EXT_OP_STRUCT_GET_REF;
    }
}
#endif

#if WASM_HAS_WIDE_OPCODES != 0 && WASM_ENABLE_GC != 0
/* The fast interpreter's opcode for an array.get, array.get_s, array.get_u or
   array.set, which goes without the GC prefix, or WASM_OP_GC_PREFIX if it has
   none */
static uint32
array_access_opcode(uint32 opcode1, uint8 elem_type)
{
    bool set = opcode1 == WASM_OP_ARRAY_SET;
    bool sign = opcode1 == WASM_OP_ARRAY_GET_S;

    if (elem_type == PACKED_TYPE_I8)
        return set    ? EXT_OP_ARRAY_SET_I8
               : sign ? EXT_OP_ARRAY_GET_S8
                      : EXT_OP_ARRAY_GET_U8;
    if (elem_type == PACKED_TYPE_I16)
        return set    ? EXT_OP_ARRAY_SET_I16
               : sign ? EXT_OP_ARRAY_GET_S16
                      : EXT_OP_ARRAY_GET_U16;
    if (!set && elem_type == VALUE_TYPE_F32)
        return EXT_OP_ARRAY_GET_F32;
    if (!set && elem_type == VALUE_TYPE_F64)
        return EXT_OP_ARRAY_GET_F64;
    if (is_32bit_type(elem_type))
        return set ? EXT_OP_ARRAY_SET_I32 : EXT_OP_ARRAY_GET_I32;
    if (is_64bit_type(elem_type))
        return set ? EXT_OP_ARRAY_SET_I64 : EXT_OP_ARRAY_GET_I64;
    return WASM_OP_GC_PREFIX;
}

/* The same for a ref.test or ref.cast */
static uint32
ref_test_opcode(uint32 opcode1, int32 heap_type)
{
    if (opcode1 == WASM_OP_REF_TEST && heap_type == HEAP_TYPE_I31)
        return EXT_OP_REF_TEST_I31;
    if (opcode1 == WASM_OP_REF_CAST && heap_type == HEAP_TYPE_I31)
        return EXT_OP_REF_CAST_I31;
    if (heap_type >= 0) {
        if (opcode1 == WASM_OP_REF_TEST)
            return EXT_OP_REF_TEST;
        if (opcode1 == WASM_OP_REF_TEST_NULLABLE)
            return EXT_OP_REF_TEST_NULL;
        if (opcode1 == WASM_OP_REF_CAST)
            return EXT_OP_REF_CAST;
        if (opcode1 == WASM_OP_REF_CAST_NULLABLE)
            return EXT_OP_REF_CAST_NULL;
    }
    return WASM_OP_GC_PREFIX;
}
#endif

#if WASM_ENABLE_FAST_INTERP != 0
#if WASM_ENABLE_GC != 0
/* Put the opcode in place of the GC prefix and the opcode after it, the last
   ones emitted, unless it is the prefix */
static void
replace_gc_prefix(WASMLoaderContext *loader_ctx, uint32 opcode)
{
    if (opcode != WASM_OP_GC_PREFIX && !loader_ctx->validate_only) {
        wasm_loader_emit_backspace(loader_ctx, sizeof(uint8));
        skip_label();
        emit_label(opcode);
        loader_ctx->instr.label = opcode;
    }
}
#endif

/* The fast interpreter's opcode to return from a function of the type: one
   for no result, one that copies a single result of one cell or two, or the
   general one */
static uint8
return_opcode(const WASMFuncType *type)
{
    if (type->result_count == 0)
        return EXT_OP_RETURN_VOID;
    if (type->result_count == 1 && type->ret_cell_num == 1)
        return EXT_OP_RETURN_I32;
    if (type->result_count == 1 && type->ret_cell_num == 2)
        return EXT_OP_RETURN_I64;
    return WASM_OP_RETURN;
}

/* The function returns here, with the value at offset if it has one: put a
   return in place of each instruction that only leads here, or brings the
   value. Both take the offset of the value first. */
static void
return_at_exits(WASMLoaderContext *ctx, uint8 opcode, int16 offset)
{
    const LoaderJump *exit;

    if (!ctx->p_code_compiled || ctx->exit_target != get_code_offset(ctx))
        return;

    while (ctx->exit_count > 0) {
        exit = ctx->exits + --ctx->exit_count;
        if (opcode == EXT_OP_RETURN_VOID || exit->dst == offset) {
            replace_label(ctx, exit->label_end, opcode);
            if (exit->falls_through)
                /* the exits before it lead to it */
                offset = exit->src;
        }
        else if (exit->falls_through)
            break;
    }
    ctx->exit_count = 0;
}
#endif

#if WASM_ENABLE_FAST_INTERP != 0 && WASM_ENABLE_GC != 0
/* Whether a ref.as_non_null has nothing to do, for its operand can't be null,
   or the instruction at p takes the result and traps if it is. Code past a
   branch may have no operand. */
static bool
is_null_check_redundant(const WASMLoaderContext *ctx, const uint8 *p,
                        const uint8 *p_end)
{
    if ((ctx->frame_csp - 1)->is_stack_polymorphic)
        return false;
    if (ctx->stack_cell_num > (ctx->frame_csp - 1)->stack_cell_num
        && wasm_is_reftype_htref_non_nullable(*(ctx->frame_ref - 1)))
        return true;
    /* not another ref.as_non_null, which takes its operand for non null */
    return p_end - p >= 2 && *p == WASM_OP_GC_PREFIX
           && ((p[1] >= WASM_OP_STRUCT_GET && p[1] <= WASM_OP_STRUCT_GET_U)
               || p[1] == WASM_OP_ARRAY_LEN);
}
#endif

#ifdef PREPARE_SPECIALIZED
#undef VALIDATE_ONLY
#define VALIDATE_ONLY(ctx) validate_only
/* What the body calls that does nothing when it only validates: the code is
   neither emitted nor measured, and no instruction has a result to fuse */
#define wasm_loader_emit_uint8(ctx, ...) \
    (VALIDATE_ONLY(ctx) ? (void)0 : wasm_loader_emit_uint8(ctx, __VA_ARGS__))
#define wasm_loader_emit_int16(ctx, ...) \
    (VALIDATE_ONLY(ctx) ? (void)0 : wasm_loader_emit_int16(ctx, __VA_ARGS__))
#define wasm_loader_emit_uint32(ctx, ...) \
    (VALIDATE_ONLY(ctx) ? (void)0 : wasm_loader_emit_uint32(ctx, __VA_ARGS__))
#define wasm_loader_emit_const(ctx, ...) \
    (VALIDATE_ONLY(ctx) ? (void)0 : wasm_loader_emit_const(ctx, __VA_ARGS__))
#define wasm_loader_emit_ptr(ctx, ...) \
    (VALIDATE_ONLY(ctx) ? (void)0 : wasm_loader_emit_ptr(ctx, __VA_ARGS__))
#define wasm_loader_emit_backspace(ctx, ...) \
    (VALIDATE_ONLY(ctx) ? (void)0            \
                        : wasm_loader_emit_backspace(ctx, __VA_ARGS__))
#define replace_label(ctx, ...) \
    (VALIDATE_ONLY(ctx) ? (void)0 : replace_label(ctx, __VA_ARGS__))
#define emit_copy_label(ctx, ...) \
    (VALIDATE_ONLY(ctx) ? (void)0 : emit_copy_label(ctx, __VA_ARGS__))
#define emit_target(ctx, ...) \
    (VALIDATE_ONLY(ctx) || emit_target(ctx, __VA_ARGS__))
#define wasm_loader_emit_br_info(ctx, ...) \
    (VALIDATE_ONLY(ctx) || wasm_loader_emit_br_info(ctx, __VA_ARGS__))
#define fuse_test_and_branch(ctx, ...) \
    (!VALIDATE_ONLY(ctx) && fuse_test_and_branch(ctx, __VA_ARGS__))
#define fuse_add_and_load(ctx, ...) \
    (!VALIDATE_ONLY(ctx) && fuse_add_and_load(ctx, __VA_ARGS__))
#define fuse_shift_and_and(ctx, ...) \
    (!VALIDATE_ONLY(ctx) && fuse_shift_and_and(ctx, __VA_ARGS__))
#define replace_gc_prefix(ctx, ...) \
    (VALIDATE_ONLY(ctx) ? (void)0 : replace_gc_prefix(ctx, __VA_ARGS__))
/* and the operand stack has no offsets */
#define drop_frame_offset(ctx, ...) \
    (VALIDATE_ONLY(ctx) ? (void)0 : drop_frame_offset(ctx, __VA_ARGS__))
#define wasm_loader_push_frame_ref_offset(ctx, type, disable_emit, offset,   \
                                          ...)                               \
    (VALIDATE_ONLY(ctx) ? wasm_loader_push_frame_ref(ctx, type, __VA_ARGS__) \
                        : wasm_loader_push_frame_ref_offset(                 \
                              ctx, type, disable_emit, offset, __VA_ARGS__))
#define wasm_loader_pop_frame_ref_offset(ctx, type, ...)     \
    (VALIDATE_ONLY(ctx)                                      \
         ? wasm_loader_pop_frame_ref(ctx, type, __VA_ARGS__) \
         : wasm_loader_pop_frame_ref_offset(ctx, type, __VA_ARGS__))
#define wasm_loader_push_pop_frame_ref_offset(                               \
    ctx, pop_cnt, type_push, type_pop, disable_emit, offset, ...)            \
    (VALIDATE_ONLY(ctx)                                                      \
         ? wasm_loader_push_pop_frame_ref(ctx, pop_cnt, type_push, type_pop, \
                                          __VA_ARGS__)                       \
         : wasm_loader_push_pop_frame_ref_offset(ctx, pop_cnt, type_push,    \
                                                 type_pop, disable_emit,     \
                                                 offset, __VA_ARGS__))
/* Expanded twice, with validate_only a constant: in the copy that only
   validates, the compiler drops the tests of the mode and the calls that
   emit (see wasm_loader_prepare_bytecode below) */
static LOADER_ALWAYS_INLINE bool
prepare_bytecode(WASMModule *module, WASMFunction *func, uint32 cur_func_idx,
                 PrepareMode mode, WASMLoaderContext *reused_ctx,
                 char *error_buf, uint32 error_buf_size,
                 const bool validate_only)
#else
static bool
wasm_loader_prepare_bytecode(WASMModule *module, WASMFunction *func,
                             uint32 cur_func_idx, PrepareMode mode,
                             WASMLoaderContext *reused_ctx, char *error_buf,
                             uint32 error_buf_size)
#endif
{
    uint8 *p = func->code, *p_end = func->code + func->code_size, *p_org;
    uint32 param_count, local_count, global_count;
    uint8 *param_types, *local_types, local_type, global_type, mem_offset_type,
        table_elem_idx_type;
    BlockType func_block_type;
    uint16 *local_offsets, local_offset;
    uint32 type_idx, func_idx, local_idx, global_idx, table_idx;
    uint32 table_seg_idx, data_seg_idx, count, align, i;
    mem_offset_t mem_offset;
    int32 i32_const = 0;
    int64 i64_const;
    uint8 opcode;
    bool return_value = false;
    WASMLoaderContext *loader_ctx;
    BranchBlock *frame_csp_tmp;
#if WASM_ENABLE_GC != 0
    int32 heap_type = 0;
    WASMRefType wasm_ref_type = { 0 };
    /* The locals the blocks keep a mask of: none, unless one of them is non
       nullable and has to be set before it is read */
    uint32 mask_count = 0;
    /* the reference type GET_LOCAL_REFTYPE finds */
    WASMRefType *local_ref_type = NULL;
    bool need_ref_type_map;
#endif
#if GC_STACK_MAPS != 0 && WASM_ENABLE_FAST_INTERP == 0
    /* whether the last stack map's instruction is the one before */
    bool gc_stack_map_open = false;
#endif
#if WASM_ENABLE_FAST_INTERP != 0
    int16 operand_offset = 0;
    bool disable_emit, preserve_local = false, if_condition_available = true;
    float32 f32_const;
    float64 f64_const;
    /*
     * It means that the fast interpreter detected an exception while preparing,
     * typically near the block opcode, but it did not immediately trigger
     * the exception. The loader should be capable of identifying it near
     * the end opcode and then raising the exception.
     */
    bool pending_exception = false;
#if WASM_ENABLE_MULTI_MEMORY != 0
    /* whether the access being loaded is wrapped in EXT_OP_SET_MEMORY */
    bool switch_memory = false;
#endif

    LOG_OP("\nProcessing func | [%d] params | [%d] locals | [%d] return\n",
           func->param_cell_num, func->local_cell_num, func->ret_cell_num);
#endif
#if WASM_ENABLE_MEMORY64 != 0
    bool is_memory64 = wasm_loader_has_memory64(module);
    mem_offset_type = is_memory64 ? VALUE_TYPE_I64 : VALUE_TYPE_I32;
#else
    mem_offset_type = VALUE_TYPE_I32;
    table_elem_idx_type = VALUE_TYPE_I32;
#endif
    uint32 memidx;

    global_count = module->import_global_count + module->global_count;

    param_count = func->func_type->param_count;
    param_types = func->func_type->types;

    func_block_type.is_value_type = false;
    func_block_type.u.type = func->func_type;

    local_count = func->local_count;
    local_types = func->local_types;
    local_offsets = func->local_offsets;

    if ((loader_ctx = reused_ctx))
        wasm_loader_ctx_reset(loader_ctx);
    else if (!(loader_ctx = wasm_loader_ctx_create(error_buf, error_buf_size)))
        goto fail;
    if (!wasm_loader_ctx_init(loader_ctx, func, mode, error_buf,
                              error_buf_size))
        goto fail;
#if WASM_ENABLE_GC != 0
    loader_ctx->module = module;
    loader_ctx->ref_type_tmp = &wasm_ref_type;
    if (!init_local_ref_types(loader_ctx, func, &mask_count, error_buf,
                              error_buf_size))
        goto fail;
#endif

#if WASM_ENABLE_FAST_INTERP != 0
    /* The preserved locals are past all the operands from the first traverse
     * on. This is for Issue #1230,
     * https://github.com/bytecodealliance/wasm-micro-runtime/issues/1230, the
     * drop opcodes need to know which slots are preserved, so those slots will
     * not be treated as dynamically allocated slots */
    loader_ctx->preserved_local_offset = loader_ctx->preserved_end = INT16_MAX;

#if WASM_ENABLE_MULTI_MEMORY != 0
    if (!init_memory_access_counts(loader_ctx, module, error_buf,
                                   error_buf_size))
        goto fail;
#endif
    if (mode == PREPARE_TRANSLATE || mode == PREPARE_VALIDATE_AND_TRANSLATE)
        start_one_traverse(loader_ctx, func);

re_scan:
    if (loader_ctx->code_compiled_size > 0 || loader_ctx->redo_traverse) {
        if (!wasm_loader_ctx_reinit(loader_ctx)) {
            set_error_buf(error_buf, error_buf_size, "allocate memory failed");
            goto fail;
        }
        p = func->code;
    }
#endif

    PUSH_CSP(LABEL_TYPE_FUNCTION, func_block_type, p);

    while (p < p_end) {
        opcode = *p++;
#if WASM_ENABLE_FAST_INTERP != 0
        p_org = p;
        disable_emit = false;
        if (!VALIDATE_ONLY(loader_ctx)) {
#if WASM_ENABLE_GC != 0
            if (loader_ctx->p_code_compiled) {
                uint32 code_offset = (uint32)(loader_ctx->p_code_compiled
                                              - loader_ctx->code_compiled);
                gc_stack_map_end(loader_ctx, code_offset);
                /* code past a branch never runs */
                if (!(loader_ctx->frame_csp - 1)->is_stack_polymorphic
                    && is_gc_safepoint(opcode, p, p_end)
                    && !gc_stack_map_begin(loader_ctx, code_offset, error_buf,
                                           error_buf_size))
                    goto fail;
            }
#endif
#if WASM_HAS_ACC != 0
            finish_instr(loader_ctx);
#endif
            emit_label(opcode);
#if WASM_HAS_WIDE_OPCODES != 0
            if (loader_ctx->instr.opcode >= WASM_OP_BLOCK
                && loader_ctx->instr.opcode <= WASM_OP_END)
                forget_last_code(loader_ctx);
#endif
            loader_ctx->last_instr = loader_ctx->instr;
            loader_ctx->instr.opcode = opcode;
            loader_ctx->instr.label = opcode;
            loader_ctx->instr.label_end = get_code_offset(loader_ctx);
            loader_ctx->instr.result_count = 0;
#if WASM_HAS_ACC != 0
            loader_ctx->instr.acc =
                get_acc(loader_ctx, loader_ctx->instr.label_end - LABEL_SIZE);
#endif
        }
#elif GC_STACK_MAPS != 0
        /* the classic interpreter runs func->code. The checks run for each
           opcode, the cheapest first: the map of the instruction before ends
           here only if it has one */
        if (gc_stack_map_open) {
            gc_stack_map_end(loader_ctx, (uint32)(p - 1 - func->code));
            gc_stack_map_open = false;
        }
        /* code past a branch never runs */
        if (is_gc_safepoint(opcode, p, p_end)
            && !(loader_ctx->frame_csp - 1)->is_stack_polymorphic) {
            if (!gc_stack_map_begin(loader_ctx, (uint32)(p - 1 - func->code),
                                    error_buf, error_buf_size))
                goto fail;
            gc_stack_map_open = true;
        }
#endif
        switch (opcode) {
            case WASM_OP_UNREACHABLE:
                RESET_STACK();
                SET_CUR_BLOCK_STACK_POLYMORPHIC_STATE(true);
                break;

            case WASM_OP_NOP:
#if WASM_ENABLE_FAST_INTERP != 0
                skip_label();
#endif
                break;

            case WASM_OP_IF:
            {
#if WASM_ENABLE_FAST_INTERP != 0
                BranchBlock *parent_block = loader_ctx->frame_csp - 1;
                int32 available_stack_cell =
                    (int32)(loader_ctx->stack_cell_num
                            - parent_block->stack_cell_num);

                if (available_stack_cell <= 0
                    && parent_block->is_stack_polymorphic)
                    if_condition_available = false;
                else
                    if_condition_available = true;

                PRESERVE_LOCAL_FOR_BLOCK(if_condition_available);
#endif
#if WASM_ENABLE_GC == 0
                POP_I32();
#endif
                goto handle_op_block_and_loop;
            }
            case WASM_OP_BLOCK:
            case WASM_OP_LOOP:
#if WASM_ENABLE_EXCE_HANDLING != 0
            case WASM_OP_TRY:
                if (opcode == WASM_OP_TRY) {
#if WASM_ENABLE_FAST_INTERP != 0
                    /* catch, catch_all, delegate and rethrow only come
                       inside a try, so refusing it refuses them all */
                    set_error_buf(error_buf, error_buf_size,
                                  "legacy exception handling (try) is not "
                                  "supported in fast-interp, use try_table");
                    goto fail;
#else
                    /*
                     * try is a block
                     * do nothing special, but execution continues to
                     * to handle_op_block_and_loop,
                     * and that be pushes the csp
                     */
#endif
                }

                /* fall through */
            case WASM_OP_TRY_TABLE:
                /* try_table is a block too; what it has in addition is a
                   vector of catch clauses between its block type and its
                   body, validated in handle_op_block_and_loop below */
#endif
#if WASM_ENABLE_FAST_INTERP != 0
                PRESERVE_LOCAL_FOR_BLOCK(false);
#endif
            handle_op_block_and_loop:
            {
                uint8 value_type;
                BlockType block_type;
#if WASM_ENABLE_EXCE_HANDLING != 0 && WASM_ENABLE_FAST_INTERP == 0
                /* the opcode byte itself, rewritten below for try_table */
                uint8 *p_opcode = p - 1;
#endif
#if WASM_ENABLE_FAST_INTERP != 0
                uint32 available_params = 0;
#if WASM_ENABLE_EXCE_HANDLING != 0
                uint32 eh_first_clause = 0;
#endif
#endif
#if WASM_HAS_BLOCK_ENDS != 0
                const uint8 *p_block_type = p;
#endif

                CHECK_BUF(p, p_end, 1);
                value_type = read_uint8(p);
                if (is_byte_a_type(value_type)) {
                    /* If the first byte is one of these special values:
                     * 0x40/0x7F/0x7E/0x7D/0x7C, take it as the type of
                     * the single return value. */
                    block_type.is_value_type = true;
                    block_type.u.value_type.type = value_type;
#if WASM_ENABLE_GC != 0
                    if (value_type != VALUE_TYPE_VOID) {
                        p_org = p;
                        p--;
                        if (!resolve_value_type((const uint8 **)&p, p_end,
                                                module, module->type_count,
                                                &need_ref_type_map,
                                                &wasm_ref_type, false,
                                                error_buf, error_buf_size)) {
                            goto fail;
                        }
                        if (need_ref_type_map) {
                            block_type.u.value_type.ref_type_map.index = 0;
                            if (!(block_type.u.value_type.ref_type_map
                                      .ref_type = reftype_set_insert(
                                      module, &wasm_ref_type, error_buf,
                                      error_buf_size))) {
                                goto fail;
                            }
                        }
                        /* Set again as the type might be changed, e.g.
                           (ref null any) to anyref */
                        block_type.u.value_type.type = wasm_ref_type.ref_type;
#if WASM_ENABLE_FAST_INTERP == 0
                        /* for try_table the bytes after the block type are
                           its catch clauses, not instructions, so they must
                           stay readable rather than become NOPs */
                        if (opcode != WASM_OP_TRY_TABLE)
                            while (p_org < p) {
                                /* Ignore extra bytes for interpreter */
                                *p_org++ = WASM_OP_NOP;
                            }
#endif
                    }
#endif /* end of WASM_ENABLE_GC != 0 */
                }
                else {
                    int32 type_index;

                    /* Resolve the leb128 encoded type index as block type */
                    p--;
                    p_org = p - 1;
                    pb_read_leb_int32(p, p_end, type_index);

                    if (!check_function_type(module, type_index, error_buf,
                                             error_buf_size)) {
                        goto fail;
                    }

                    block_type.is_value_type = false;
                    block_type.u.type =
                        (WASMFuncType *)module->types[type_index];
#if WASM_ENABLE_FAST_INTERP == 0
                    /* If block use type index as block type, change the opcode
                     * to new extended opcode so that interpreter can resolve
                     * the block quickly.
                     */
                    if (opcode != WASM_OP_TRY_TABLE)
                        *p_org = EXT_OP_BLOCK + (opcode - WASM_OP_BLOCK);
#endif
                }

#if WASM_ENABLE_EXCE_HANDLING != 0
                if (opcode == WASM_OP_TRY_TABLE) {
#if WASM_ENABLE_FAST_INTERP != 0
                    eh_first_clause = loader_ctx->eh_clause_count;
#endif
                    if (!check_try_table_catch_clauses(module, loader_ctx, &p,
                                                       p_end, error_buf,
                                                       error_buf_size)) {
                        goto fail;
                    }
#if WASM_ENABLE_FAST_INTERP == 0
                    /* 0x1f is WASM_OP_SET_GLOBAL_AUX_STACK at run time */
                    *p_opcode = EXT_OP_TRY_TABLE;
#endif
                }
#endif

#if WASM_ENABLE_GC != 0
                if (opcode == WASM_OP_IF) {
                    POP_I32();
                }
#endif

                /* Pop block parameters from stack */
                if (BLOCK_HAS_PARAM(block_type)) {
                    WASMFuncType *wasm_type = block_type.u.type;

                    BranchBlock *cur_block = loader_ctx->frame_csp - 1;
#if WASM_ENABLE_GC != 0
                    WASMRefType *ref_type;
                    uint32 j = 0;
#endif
#if WASM_ENABLE_FAST_INTERP != 0
                    uint32 cell_num;
                    available_params = block_type.u.type->param_count;
#endif
#if WASM_ENABLE_GC != 0
                    /* find the index of the last param
                     * in wasm_type->ref_type_maps as j */
                    for (i = 0; i < block_type.u.type->param_count; i++) {
                        if (wasm_is_type_multi_byte_type(wasm_type->types[i])) {
                            j += 1;
                        }
                    }
                    if (j > 0) {
                        j -= 1;
                    }
#endif
                    for (i = 0; i < block_type.u.type->param_count; i++) {

                        int32 available_stack_cell =
                            (int32)(loader_ctx->stack_cell_num
                                    - cur_block->stack_cell_num);
                        if (available_stack_cell <= 0
                            && cur_block->is_stack_polymorphic) {
#if WASM_ENABLE_FAST_INTERP != 0
                            available_params = i;
#endif
                            break;
                        }
#if WASM_ENABLE_GC != 0
                        if (wasm_is_type_multi_byte_type(
                                wasm_type
                                    ->types[wasm_type->param_count - i - 1])) {
                            bh_assert(wasm_type->ref_type_maps[j].index
                                      == wasm_type->param_count - i - 1);
                            ref_type = wasm_type->ref_type_maps[j].ref_type;
                            wasm_ref_type = *ref_type;
                            j--;
                        }
#endif

#if WASM_ENABLE_FAST_INTERP != 0
                        uint8 *frame_ref_before_pop = loader_ctx->frame_ref;
#endif
                        POP_TYPE(
                            wasm_type->types[wasm_type->param_count - i - 1]);
#if WASM_ENABLE_FAST_INTERP != 0
                        /* decrease the frame_offset pointer accordingly to keep
                         * consistent with frame_ref stack. Use the actual
                         * popped cell count instead of
                         * wasm_value_type_cell_num() because when the stack top
                         * is VALUE_TYPE_ANY, wasm_loader_pop_frame_ref always
                         * pops exactly 1 cell regardless of the expected type
                         */
                        cell_num = (uint32)(frame_ref_before_pop
                                            - loader_ctx->frame_ref);
                        if (VALIDATE_ONLY(loader_ctx))
                            continue;
                        loader_ctx->frame_offset -= cell_num;

                        if (loader_ctx->frame_offset
                            < loader_ctx->frame_offset_bottom) {
                            LOG_DEBUG(
                                "frame_offset underflow, roll back and "
                                "let following stack checker report it\n");
                            loader_ctx->frame_offset += cell_num;
                            pending_exception = true;
                            break;
                        }
#endif
                    }
                }
#if WASM_ENABLE_EXCE_HANDLING != 0
                if (opcode == WASM_OP_TRY_TABLE) {
                    PUSH_CSP(LABEL_TYPE_TRY_TABLE, block_type, p);
                }
                else
#endif
                    PUSH_CSP(LABEL_TYPE_BLOCK + (opcode - WASM_OP_BLOCK),
                             block_type, p);
#if WASM_HAS_BLOCK_ENDS != 0
                if (opcode == WASM_OP_BLOCK || opcode == WASM_OP_IF
                    || opcode == WASM_OP_TRY_TABLE) {
                    const uint8 *start = p;

                    /* the key of handle_op_block and handle_op_if in the
                       interpreter: they read one byte of a value type, and
                       run the rest of a multi-byte one, now NOPs */
                    if (block_type.is_value_type && opcode != WASM_OP_TRY_TABLE)
                        start = p_block_type + 1;

                    if (!add_block_end(loader_ctx, (uint32)(start - func->code),
                                       error_buf, error_buf_size))
                        goto fail;
                }
#endif

                /* Pass parameters to block */
                if (BLOCK_HAS_PARAM(block_type)) {
                    WASMFuncType *func_type = block_type.u.type;
#if WASM_ENABLE_GC != 0
                    uint32 j = 0;
#endif
#if WASM_ENABLE_FAST_INTERP != 0
                    /* Room for the offsets of the parameters, and of the
                     * condition of an if above them, whatever was popped */
                    uint32 needed_cells =
                        func_type->param_cell_num + (opcode == WASM_OP_IF);

                    if (!VALIDATE_ONLY(loader_ctx)
                        && loader_ctx->frame_offset + needed_cells
                               > loader_ctx->frame_offset_boundary
                        && !grow_frame_offset(loader_ctx, needed_cells,
                                              error_buf, error_buf_size))
                        goto fail;
#endif
                    for (i = 0; i < func_type->param_count; i++) {
#if WASM_ENABLE_FAST_INTERP != 0
                        uint32 cell_num =
                            wasm_value_type_cell_num(func_type->types[i]);
                        if (VALIDATE_ONLY(loader_ctx)) {
                            /* no offset to keep */
                        }
                        else if (i >= available_params) {
                            /* a param the polymorphic stack doesn't have,
                               in code that never runs */
                            for (uint32 n = 0; n < cell_num; n++) {
                                *loader_ctx->frame_offset++ =
                                    DEAD_OPERAND_OFFSET;
                            }
                        }
                        else {
                            loader_ctx->frame_offset += cell_num;
                        }
#endif
                        PUSH_PARAM_TYPE(func_type, i, j);
                    }
                }

#if WASM_ENABLE_FAST_INTERP != 0
                if (opcode == WASM_OP_BLOCK
                    || opcode == WASM_OP_LOOP
                    /* a try_table runs as a block, and its clauses go to
                       ctx->eh_handlers when it ends */
                    || opcode == WASM_OP_TRY_TABLE) {
                    skip_label();

                    if (BLOCK_HAS_PARAM(block_type)
                        && !VALIDATE_ONLY(loader_ctx)) {
                        /* Make sure params are in dynamic space */
                        if (!copy_params_to_dynamic_space(loader_ctx, error_buf,
                                                          error_buf_size))
                            goto fail;
                    }

                    if (opcode == WASM_OP_LOOP || opcode == WASM_OP_TRY_TABLE) {
                        (loader_ctx->frame_csp - 1)->code_compiled =
                            loader_ctx->p_code_compiled;
                    }
#if WASM_ENABLE_EXCE_HANDLING != 0
                    if (opcode == WASM_OP_TRY_TABLE) {
                        BranchBlock *block = loader_ctx->frame_csp - 1;
                        block->eh_first_clause = eh_first_clause;
                        block->eh_clause_count =
                            loader_ctx->eh_clause_count - eh_first_clause;
                    }
#endif
                }
                else if (opcode == WASM_OP_IF) {
                    BranchBlock *block = loader_ctx->frame_csp - 1;
                    /* If block has parameters, we should make sure they are in
                     * dynamic space. Otherwise, when else branch is missing,
                     * the later opcode may consume incorrect operand offset.
                     * Spec case:
                     *   (func (export "params-id") (param i32) (result i32)
                     *       (i32.const 1)
                     *       (i32.const 2)
                     *       (if (param i32 i32) (result i32 i32) (local.get 0)
                     *       (then)) (i32.add)
                     *   )
                     *
                     * So we should emit a copy instruction before the if.
                     *
                     * And we also need to save the parameter offsets and
                     * recover them before entering else branch.
                     *
                     */
                    if (BLOCK_HAS_PARAM(block_type)
                        && !VALIDATE_ONLY(loader_ctx)) {
                        uint64 size;

                        /* In polymorphic state, there may be no if condition on
                         * the stack, so the offset may not emitted */
                        if (if_condition_available) {
                            /* skip the if condition operand offset */
                            wasm_loader_emit_backspace(loader_ctx,
                                                       sizeof(int16));
                        }
                        /* skip the if label */
                        skip_label();
                        /* Emit a copy instruction */
                        if (!copy_params_to_dynamic_space(loader_ctx, error_buf,
                                                          error_buf_size))
                            goto fail;

                        /* Emit the if instruction */
                        emit_label(opcode);
                        /* Emit the new condition operand offset */
                        POP_OFFSET_TYPE(VALUE_TYPE_I32);

                        /* Save top param_count values of frame_offset stack, so
                         * that we can recover it before executing else branch
                         */
                        size = sizeof(int16)
                               * (uint64)block_type.u.type->param_cell_num;
                        if (!(block->param_frame_offsets = loader_malloc(
                                  size, error_buf, error_buf_size)))
                            goto fail;
                        bh_memcpy_s(block->param_frame_offsets, (uint32)size,
                                    loader_ctx->frame_offset
                                        - size / sizeof(int16),
                                    (uint32)size);
                    }

#if WASM_HAS_WIDE_OPCODES != 0
                    else
                        (void)fuse_test_and_branch(loader_ctx,
                                                   EXT_OP_IF_I32_EQZ);
#endif

                    block->start_dynamic_offset = loader_ctx->dynamic_offset;

                    emit_empty_label_addr_and_frame_ip(PATCH_ELSE);
                }
#endif
                break;
            }
#if WASM_ENABLE_EXCE_HANDLING != 0
            case WASM_OP_THROW:
            {
                uint32 tag_index = 0;
                pb_read_leb_uint32(p, p_end, tag_index);

                /* check validity of tag_index against module->tag_count */
                /* check tag index is within the tag index space */
                if (tag_index >= module->import_tag_count + module->tag_count) {
                    set_error_buf_v(error_buf, error_buf_size, "unknown tag %u",
                                    tag_index);
                    goto fail;
                }

                /* the tag_type is stored in either the WASMTag (section tags)
                 * or WASMTagImport (import tag) */
                WASMFuncType *tag_type = NULL;
                if (tag_index < module->import_tag_count) {
                    tag_type = module->import_tags[tag_index].u.tag.tag_type;
                }
                else {
                    tag_type =
                        module->tags[tag_index - module->import_tag_count]
                            ->tag_type;
                }

                if (tag_type->result_count != 0) {
                    set_error_buf(error_buf, error_buf_size,
                                  "tag type signature does not return void");
                    goto fail;
                }

                int32 tti;
#if WASM_ENABLE_GC != 0
                WASMRefType *ref_type;
#endif

#if WASM_ENABLE_FAST_INTERP != 0
                /* the tag, then where each value is, the last one first */
                emit_uint32(loader_ctx, tag_index);
#endif

                for (tti = (int32)tag_type->param_count - 1; tti >= 0; tti--) {
#if WASM_ENABLE_GC != 0
                    if (wasm_is_type_multi_byte_type(tag_type->types[tti])) {
                        ref_type = wasm_reftype_map_find(
                            tag_type->ref_type_maps,
                            tag_type->ref_type_map_count, tti);
                        bh_assert(ref_type);
                        wasm_ref_type = *ref_type;
                    }
#endif
#if WASM_ENABLE_FAST_INTERP != 0
                    POP_OFFSET_TYPE(tag_type->types[tti]);
#endif
                    if (!wasm_loader_pop_frame_ref(loader_ctx,
                                                   tag_type->types[tti],
                                                   error_buf, error_buf_size)) {
                        /* the message the tests of the exception handling
                           proposal expect */
                        BranchBlock *cur_block = loader_ctx->frame_csp - 1;
                        bool stack_empty = loader_ctx->stack_cell_num
                                           <= cur_block->stack_cell_num;
                        snprintf(error_buf, error_buf_size,
                                 "type mismatch: instruction requires [%s] "
                                 "but stack has [%s]",
                                 wasm_loader_type_name(tag_type->types[tti]),
                                 stack_empty ? ""
                                             : wasm_loader_type_name(*(
                                                   loader_ctx->frame_ref - 1)));
                        goto fail;
                    }
                }

                /* throw is stack polymorphic */
                RESET_STACK();
                SET_CUR_BLOCK_STACK_POLYMORPHIC_STATE(true);

                break;
            }
            case WASM_OP_THROW_REF:
            {
#if WASM_ENABLE_GC != 0
                POP_REF(REF_TYPE_EXNREF);

                /* throw_ref is stack polymorphic */
                RESET_STACK();
                SET_CUR_BLOCK_STACK_POLYMORPHIC_STATE(true);
                break;
#else
                /* an exnref refers to an object of the GC heap */
                set_error_buf(error_buf, error_buf_size,
                              "unsupported opcode: throw_ref needs GC");
                goto fail;
#endif
            }
            case WASM_OP_RETHROW:
            {
                uint32 depth;

                /* check the target catching block:  LABEL_TYPE_CATCH */
                pb_read_leb_uint32(p, p_end, depth);
                if (loader_ctx->csp_num - 1 < depth) {
                    set_error_buf(error_buf, error_buf_size,
                                  "unknown label, "
                                  "unexpected end of section or function");
                    goto fail;
                }
                frame_csp_tmp = loader_ctx->frame_csp - depth - 1;

                if (frame_csp_tmp->label_type != LABEL_TYPE_CATCH
                    && frame_csp_tmp->label_type != LABEL_TYPE_CATCH_ALL) {
                    /* trap according to spectest (rethrow.wast) */
                    set_error_buf(error_buf, error_buf_size,
                                  "invalid rethrow label");
                    goto fail;
                }

                /* rethrow is stack polymorphic */
                RESET_STACK();
                SET_CUR_BLOCK_STACK_POLYMORPHIC_STATE(true);
                break;
            }
            case WASM_OP_DELEGATE:
            {
                /* DELEGATE ends a try, and no other block */
                if ((loader_ctx->frame_csp - 1)->label_type != LABEL_TYPE_TRY) {
                    set_error_buf(error_buf, error_buf_size,
                                  "Unexpected block sequence encountered.");
                    goto fail;
                }

                /* check  target block is valid */
                if (!(frame_csp_tmp = check_branch_block_for_delegate(
                          loader_ctx, &p, p_end, error_buf, error_buf_size))
                    /* and that the stack matches the results of the try */
                    || !check_block_stack(loader_ctx, loader_ctx->frame_csp - 1,
                                          error_buf, error_buf_size))
                    goto fail;

                POP_CSP();
                break;
            }
            case WASM_OP_CATCH:
            {
                BranchBlock *cur_block = loader_ctx->frame_csp - 1;

                uint8 label_type = cur_block->label_type;
                uint32 tag_index = 0;
                pb_read_leb_uint32(p, p_end, tag_index);

                /* check validity of tag_index against module->tag_count */
                /* check tag index is within the tag index space */
                if (tag_index >= module->import_tag_count + module->tag_count) {
                    LOG_VERBOSE("In %s, unknown tag at WASM_OP_CATCH\n",
                                __FUNCTION__);
                    set_error_buf(error_buf, error_buf_size, "unknown tag");
                    goto fail;
                }

                /* the tag_type is stored in either the WASMTag (section tags)
                 * or WASMTagImport (import tag) */
                WASMFuncType *func_type = NULL;
                if (tag_index < module->import_tag_count) {
                    func_type = module->import_tags[tag_index].u.tag.tag_type;
                }
                else {
                    func_type =
                        module->tags[tag_index - module->import_tag_count]
                            ->tag_type;
                }

                if (func_type->result_count != 0) {
                    set_error_buf(error_buf, error_buf_size,
                                  "tag type signature does not return void");
                    goto fail;
                }

                /* check validity of current label (expect LABEL_TYPE_TRY or
                 * LABEL_TYPE_CATCH) */
                if ((LABEL_TYPE_CATCH != label_type)
                    && (LABEL_TYPE_TRY != label_type)) {
                    set_error_buf(error_buf, error_buf_size,
                                  "Unexpected block sequence encountered.");
                    goto fail;
                }

                START_CATCH(LABEL_TYPE_CATCH);

#if WASM_ENABLE_GC != 0
                uint32 j = 0;
#endif

                /* push types on the stack according to caught type */
                for (i = 0; i < func_type->param_count; i++) {
                    PUSH_PARAM_TYPE(func_type, i, j);
                }
                break;
            }
            case WASM_OP_CATCH_ALL:
            {
                BranchBlock *cur_block = loader_ctx->frame_csp - 1;

                /* expecting a TRY or CATCH, anything else will be considered an
                 * error */
                if ((LABEL_TYPE_CATCH != cur_block->label_type)
                    && (LABEL_TYPE_TRY != cur_block->label_type)) {
                    set_error_buf(error_buf, error_buf_size,
                                  "Unexpected block sequence encountered.");
                    goto fail;
                }

                START_CATCH(LABEL_TYPE_CATCH_ALL);

                /* catch_all has no tagtype and therefore no parameters */
                break;
            }
#endif /* end of WASM_ENABLE_EXCE_HANDLING != 0 */
            case WASM_OP_ELSE:
#if WASM_HAS_BLOCK_ENDS != 0
                /* only a real else: an if without one goes on to its end.
                   What is not an if fails below. */
                if (loader_ctx->csp_num >= 2
                    && (loader_ctx->frame_csp - 1)->label_type == LABEL_TYPE_IF)
                    loader_ctx
                        ->block_ends[(loader_ctx->frame_csp - 1)->block_end_idx
                                     - 1]
                        .else_offset = (uint32)(p - 1 - func->code);
#endif
            handle_op_else:
            {
                BranchBlock *block = NULL;
                BlockType block_type;

                if (loader_ctx->csp_num < 2
                    /* the matched if isn't found */
                    || (loader_ctx->frame_csp - 1)->label_type != LABEL_TYPE_IF
                    /* duplicated else is found */
                    || (loader_ctx->frame_csp - 1)->else_addr) {
                    set_error_buf(
                        error_buf, error_buf_size,
                        "opcode else found without matched opcode if");
                    goto fail;
                }
                block = loader_ctx->frame_csp - 1;

                /* check whether if branch's stack matches its result type */
                if (!check_block_stack(loader_ctx, block, error_buf,
                                       error_buf_size))
                    goto fail;

                block->else_addr = p - 1;
                block_type = block->block_type;

                RESET_LOCAL_USE_MASKS();

#if WASM_ENABLE_FAST_INTERP != 0
                /* jump over the else branch, after a copy op if the result of
                 * if branch is in local or const area */
                if (!VALIDATE_ONLY(loader_ctx)
                    && !reserve_block_ret(loader_ctx, opcode, disable_emit,
                                          error_buf, error_buf_size)) {
                    goto fail;
                }

                if (loader_ctx->p_code_compiled
                    && !apply_label_patch(loader_ctx, 1, PATCH_ELSE, error_buf,
                                          error_buf_size))
                    goto fail;
#endif
                RESET_STACK();
                SET_CUR_BLOCK_STACK_POLYMORPHIC_STATE(false);

                /* Pass parameters to if-false branch */
                if (BLOCK_HAS_PARAM(block_type)) {
                    WASMFuncType *func_type = block_type.u.type;
#if WASM_ENABLE_GC != 0
                    uint32 j = 0;
#endif
                    for (i = 0; i < func_type->param_count; i++) {
                        PUSH_PARAM_TYPE(func_type, i, j);
                    }
                }

#if WASM_ENABLE_FAST_INTERP != 0
                /* Recover top param_count values of frame_offset stack */
                if (BLOCK_HAS_PARAM((block_type))
                    && !VALIDATE_ONLY(loader_ctx)) {
                    uint32 size;
                    size = sizeof(int16) * block_type.u.type->param_cell_num;
                    bh_memcpy_s(loader_ctx->frame_offset, size,
                                block->param_frame_offsets, size);
                    loader_ctx->frame_offset += (size / sizeof(int16));
                }
                loader_ctx->dynamic_offset = block->start_dynamic_offset;
#endif

                break;
            }

            case WASM_OP_END:
            {
                BranchBlock *cur_block = loader_ctx->frame_csp - 1;

                /* check whether block stack matches its result type */
                if (!check_block_stack(loader_ctx, cur_block, error_buf,
                                       error_buf_size))
                    goto fail;

                /* if there is no else branch, make a virtual else opcode for
                   easier integrity check and to copy the correct results to
                   the block return address for fast-interp mode:
                   change if block from `if ... end` to `if ... else end` */
                if (cur_block->label_type == LABEL_TYPE_IF
                    && !cur_block->else_addr) {
                    opcode = WASM_OP_ELSE;
                    p--;
#if WASM_ENABLE_FAST_INTERP != 0
                    p_org = p;
                    skip_label();
                    disable_emit = false;
                    emit_label(opcode);
#endif
                    goto handle_op_else;
                }

                POP_CSP();

#if WASM_ENABLE_FAST_INTERP != 0
                skip_label();
                /* copy the result to the block return address */
                if (
#if WASM_ENABLE_EXCE_HANDLING != 0
                    !end_try_table(loader_ctx, loader_ctx->frame_csp, error_buf,
                                   error_buf_size)
                    ||
#endif
                    (!VALIDATE_ONLY(loader_ctx)
                     && !reserve_block_ret(loader_ctx, opcode, disable_emit,
                                           error_buf, error_buf_size))
                    || (loader_ctx->p_code_compiled
                        && !apply_label_patch(loader_ctx, 0, PATCH_END,
                                              error_buf, error_buf_size))) {
                    /* it could be tmp frame_csp allocated from opcode like
                     * OP_BR and not counted in loader_ctx->csp_num, it won't
                     * be freed in wasm_loader_ctx_destroy(loader_ctx) so need
                     * to free the loader_ctx->frame_csp if fails */
                    free_label_patch_list(loader_ctx->frame_csp);
                    goto fail;
                }

#if WASM_ENABLE_EXCE_HANDLING != 0
                set_catch_targets(loader_ctx, loader_ctx->frame_csp);
#endif
                free_label_patch_list(loader_ctx->frame_csp);
                if (loader_ctx->frame_csp->label_type == LABEL_TYPE_FUNCTION) {
                    int32 idx;
                    uint8 ret_type;

                    return_at_exits(loader_ctx, return_opcode(func->func_type),
                                    loader_ctx->frame_csp->dynamic_offset);
                    emit_label(return_opcode(func->func_type));
                    for (idx = (int32)func->func_type->result_count - 1;
                         idx >= 0; idx--) {
                        ret_type = *(func->func_type->types
                                     + func->func_type->param_count + idx);
                        POP_OFFSET_TYPE(ret_type);
                    }
                }
#endif
                if (loader_ctx->csp_num > 0) {
                    loader_ctx->frame_csp->end_addr = p - 1;
#if WASM_HAS_BLOCK_ENDS != 0
                    if (loader_ctx->frame_csp->block_end_idx)
                        set_block_end(loader_ctx, loader_ctx->frame_csp,
                                      (uint32)(p - 1 - func->code));
#endif
                }
                else {
                    /* end of function block, function will return */
                    if (p < p_end) {
                        set_error_buf(error_buf, error_buf_size,
                                      "section size mismatch");
                        goto fail;
                    }
                }

#if WASM_ENABLE_FAST_INTERP != 0
                if (pending_exception) {
                    set_error_buf(
                        error_buf, error_buf_size,
                        "There is a pending exception needs to be handled");
                    goto fail;
                }
#endif

                break;
            }

            case WASM_OP_BR:
            {
                if (!(frame_csp_tmp =
                          check_branch_block(loader_ctx, &p, p_end, opcode,
                                             error_buf, error_buf_size)))
                    goto fail;

                RESET_STACK();
                SET_CUR_BLOCK_STACK_POLYMORPHIC_STATE(true);
                break;
            }

            case WASM_OP_BR_IF:
            {
                POP_I32();
                if (!(frame_csp_tmp =
                          check_branch_block(loader_ctx, &p, p_end, opcode,
                                             error_buf, error_buf_size)))
                    goto fail;

                break;
            }

            case WASM_OP_BR_TABLE:
            {
                uint32 depth = 0, default_arity, arity = 0;
                BranchBlock *target_block;
                BlockType *target_block_type;
#if WASM_ENABLE_FAST_INTERP == 0
                BrTableCache *br_table_cache = NULL;
                uint8 *p_depth_begin, *p_depth, *p_opcode = p - 1;
                uint32 j;
#endif

                pb_read_leb_uint32(p, p_end, count);
#if WASM_ENABLE_FAST_INTERP != 0
                emit_uint32(loader_ctx, count);
#endif
                POP_I32();

                /* Get each depth and check it */
                p_org = p;
                for (i = 0; i <= count; i++) {
                    pb_read_leb_uint32(p, p_end, depth);
                    bh_assert(loader_ctx->csp_num > 0);
                    if (loader_ctx->csp_num - 1 < depth) {
                        set_error_buf(error_buf, error_buf_size,
                                      "unknown label, "
                                      "unexpected end of section or function");
                        goto fail;
                    }
                }
                p = p_org;

                /* Get the default block's arity */
                target_block = loader_ctx->frame_csp - (depth + 1);
                target_block_type = &target_block->block_type;
                default_arity = block_type_get_arity(target_block_type,
                                                     target_block->label_type);

#if WASM_ENABLE_FAST_INTERP == 0
                p_depth_begin = p_depth = p;
#endif
                for (i = 0; i <= count; i++) {
                    p_org = p;
                    pb_read_leb_uint32(p, p_end, depth);
                    p = p_org;

                    /* Get the target block's arity and check it */
                    target_block = loader_ctx->frame_csp - (depth + 1);
                    target_block_type = &target_block->block_type;
                    arity = block_type_get_arity(target_block_type,
                                                 target_block->label_type);
                    if (arity != default_arity) {
                        set_error_buf(error_buf, error_buf_size,
                                      "type mismatch: br_table targets must "
                                      "all use same result type");
                        goto fail;
                    }

                    if (!(frame_csp_tmp =
                              check_branch_block(loader_ctx, &p, p_end, opcode,
                                                 error_buf, error_buf_size))) {
                        goto fail;
                    }

#if WASM_ENABLE_FAST_INTERP == 0
                    if (br_table_cache) {
                        br_table_cache->br_depths[i] = depth;
                    }
                    else {
                        if (depth > 255) {
                            /* The depth cannot be stored in one byte,
                               create br_table cache to store each depth */
                            if (!(br_table_cache = loader_malloc(
                                      offsetof(BrTableCache, br_depths)
                                          + sizeof(uint32)
                                                * (uint64)(count + 1),
                                      error_buf, error_buf_size))) {
                                goto fail;
                            }
                            *p_opcode = EXT_OP_BR_TABLE_CACHE;
                            br_table_cache->br_table_op_addr = p_opcode;
                            br_table_cache->br_count = count;
                            /* Copy previous depths which are one byte */
                            for (j = 0; j < i; j++) {
                                br_table_cache->br_depths[j] = p_depth_begin[j];
                            }
                            br_table_cache->br_depths[i] = depth;
                            bh_list_insert(module->br_table_cache_list,
                                           br_table_cache);
                        }
                        else {
                            /* The depth can be stored in one byte, use the
                               byte of the leb to store it */
                            *p_depth++ = (uint8)depth;
                        }
                    }
#endif
                }

#if WASM_ENABLE_FAST_INTERP == 0
                /* Set the tailing bytes to nop */
                if (br_table_cache)
                    p_depth = p_depth_begin;
                while (p_depth < p)
                    *p_depth++ = WASM_OP_NOP;
#endif

                RESET_STACK();
                SET_CUR_BLOCK_STACK_POLYMORPHIC_STATE(true);
                break;
            }

            case WASM_OP_RETURN:
            {
                WASMFuncType *func_type = func->func_type;
                int32 idx;
                uint8 ret_type;

#if WASM_ENABLE_GC != 0
                uint32 j = func_type->ref_type_map_count - 1;
#endif
#if WASM_ENABLE_FAST_INTERP != 0
                skip_label();
                if (!(loader_ctx->frame_csp - 1)->is_stack_polymorphic
                    && loader_ctx->frame_offset
                               - loader_ctx->frame_offset_bottom
                           >= func_type->ret_cell_num)
                    return_at_exits(loader_ctx, return_opcode(func_type),
                                    func_type->ret_cell_num > 0
                                        ? *(loader_ctx->frame_offset
                                            - func_type->ret_cell_num)
                                        : 0);
                emit_label(return_opcode(func_type));
#endif
                for (idx = (int32)func_type->result_count - 1; idx >= 0;
                     idx--) {
                    ret_type =
                        *(func_type->types + func_type->param_count + idx);
#if WASM_ENABLE_GC != 0
                    if (wasm_is_type_multi_byte_type(ret_type)) {
                        WASMRefType *ref_type =
                            func_type->ref_type_maps[j].ref_type;
                        bh_assert(func_type->ref_type_maps[j].index
                                  == func_type->param_count + idx);
                        wasm_ref_type = *ref_type;
                        j--;
                    }
#endif
#if WASM_ENABLE_FAST_INTERP != 0
                    /* emit the offset after return opcode */
                    POP_OFFSET_TYPE(ret_type);
#endif
                    POP_TYPE(ret_type);
                }

                RESET_STACK();
                SET_CUR_BLOCK_STACK_POLYMORPHIC_STATE(true);

                break;
            }

            case WASM_OP_CALL:
#if WASM_ENABLE_TAIL_CALL != 0
            case WASM_OP_RETURN_CALL:
#endif
#if WASM_ENABLE_GC != 0
            case WASM_OP_CALL_REF:
            case WASM_OP_RETURN_CALL_REF:
#endif
            {
                WASMFuncType *func_type;
                int32 idx;
#if WASM_ENABLE_FAST_INTERP != 0 && WASM_HAS_WIDE_OPCODES != 0
                uint32 call_operand_count;
                bool is_wasm_callee;
#endif
#if WASM_ENABLE_GC != 0
                WASMRefType *ref_type;
                int32 j;
#endif

#if WASM_ENABLE_GC != 0
                if (opcode == WASM_OP_CALL_REF
                    || opcode == WASM_OP_RETURN_CALL_REF) {
                    pb_read_leb_uint32(p, p_end, type_idx);
                    if (!check_function_type(module, type_idx, error_buf,
                                             error_buf_size)) {
                        goto fail;
                    }
                    /* pop a (ref null $type_idx) or a subtype */
                    wasm_set_refheaptype_typeidx(&wasm_ref_type.ref_ht_typeidx,
                                                 true, type_idx);
                    POP_REF(wasm_ref_type.ref_type);
                    func_type = (WASMFuncType *)module->types[type_idx];
#if WASM_ENABLE_FAST_INTERP != 0
                    emit_uint32(loader_ctx, (uint32)func_type->param_count
                                                + func_type->result_count);
#endif
                }
                else
#endif
                {
                    pb_read_leb_uint32(p, p_end, func_idx);

                    if (!check_function_index(module, func_idx, error_buf,
                                              error_buf_size)) {
                        goto fail;
                    }

                    if (func_idx < module->import_function_count)
                        func_type = module->import_functions[func_idx]
                                        .u.function.func_type;
                    else
                        func_type =
                            module
                                ->functions[func_idx
                                            - module->import_function_count]
                                ->func_type;

#if WASM_ENABLE_FAST_INTERP != 0
#if WASM_HAS_WIDE_OPCODES != 0
                    call_operand_count = (uint32)func_type->param_count
                                         + func_type->result_count;
                    is_wasm_callee = func_idx >= module->import_function_count
                                     && call_operand_count <= UINT16_MAX;
                    if (is_wasm_callee) {
                        replace_label(loader_ctx, get_code_offset(loader_ctx),
                                      opcode == WASM_OP_CALL
                                          ? EXT_OP_CALL_WASM
                                          : EXT_OP_RETURN_CALL_WASM);
#if ALIGN_CODE_ADDRESSES != 0
                        add_code_start_cost(loader_ctx->call_costs,
                                            get_code_offset(loader_ctx), 1);
#endif
                        wasm_loader_emit_ptr(
                            loader_ctx,
                            module->functions[func_idx
                                              - module->import_function_count]);
                    }
#endif
#if WASM_ENABLE_LAZY_TRANSLATION != 0
                    /* outside of any block, the call runs if the function
                       does, but for a return, a trap or an endless loop */
                    if (module->start_callees && loader_ctx->csp_num == 1
                        && !loader_ctx->frame_csp[-1].is_stack_polymorphic)
                        add_start_callee(module, func_idx);
#endif
                    /* we need to emit func_idx before arguments */
                    emit_uint32(loader_ctx, func_idx);
#if WASM_HAS_WIDE_OPCODES != 0
                    if (is_wasm_callee)
                        wasm_loader_emit_int16(loader_ctx,
                                               (int16)call_operand_count);
#endif
#endif
                }

                if (func_type->param_count > 0) {
#if WASM_ENABLE_GC != 0
                    j = (int32)(func_type->result_ref_type_maps
                                - func_type->ref_type_maps - 1);
#endif
                    for (idx = (int32)(func_type->param_count - 1); idx >= 0;
                         idx--) {
#if WASM_ENABLE_GC != 0
                        if (wasm_is_type_multi_byte_type(
                                func_type->types[idx])) {
                            ref_type = func_type->ref_type_maps[j].ref_type;
                            wasm_ref_type = *ref_type;
                            j--;
                        }
#endif
#if WASM_ENABLE_FAST_INTERP != 0
                        POP_OFFSET_TYPE(func_type->types[idx]);
#endif
                        POP_TYPE(func_type->types[idx]);
                    }
                }

#if WASM_ENABLE_TAIL_CALL != 0 || WASM_ENABLE_GC != 0
                if (opcode == WASM_OP_CALL || opcode == WASM_OP_CALL_REF) {
#endif
#if WASM_ENABLE_GC != 0
                    j = (int32)(func_type->result_ref_type_maps
                                - func_type->ref_type_maps);
#endif
                    for (i = 0; i < func_type->result_count; i++) {
#if WASM_ENABLE_GC != 0
                        if (wasm_is_type_multi_byte_type(
                                func_type->types[func_type->param_count + i])) {
                            ref_type = func_type->ref_type_maps[j].ref_type;
                            SET_PUSHED_REF_TYPE(
                                func_type->types[func_type->param_count + i],
                                ref_type);
                            j++;
                        }
#endif
                        PUSH_TYPE(func_type->types[func_type->param_count + i]);
#if WASM_ENABLE_FAST_INTERP != 0
                        /* Here we emit each return value's dynamic_offset. But
                         * in fact these offsets are continuous, so interpreter
                         * only need to get the first return value's offset.
                         */
                        PUSH_RESULT_OFFSET(func_type, i);
#endif
                    }
#if WASM_ENABLE_TAIL_CALL != 0 || WASM_ENABLE_GC != 0
                }
                else {
                    if (!check_tail_call_results(module, func_type,
                                                 func->func_type, error_buf,
                                                 error_buf_size)) {
                        goto fail;
                    }
                    RESET_STACK();
                    SET_CUR_BLOCK_STACK_POLYMORPHIC_STATE(true);
                }
#endif

                break;
            }

            /*
             * if disable reference type: call_indirect typeidx, 0x00
             * if enable reference type:  call_indirect typeidx, tableidx
             */
            case WASM_OP_CALL_INDIRECT:
#if WASM_ENABLE_TAIL_CALL != 0
            case WASM_OP_RETURN_CALL_INDIRECT:
#endif
            {
                int32 idx;
                WASMFuncType *func_type;
                uint32 tbl_elem_type;
#if WASM_ENABLE_GC != 0
                WASMRefType *elem_ref_type = NULL, *ref_type;
                int32 j;
#endif

                pb_read_leb_uint32(p, p_end, type_idx);
#if WASM_ENABLE_CALL_INDIRECT_OVERLONG != 0 || WASM_ENABLE_GC != 0
                pb_read_leb_uint32(p, p_end, table_idx);
#else
                CHECK_BUF(p, p_end, 1);
                table_idx = read_uint8(p);
#endif
                if (!check_table_index(module, table_idx, error_buf,
                                       error_buf_size)) {
                    goto fail;
                }
                tbl_elem_type =
                    table_idx < module->import_table_count
                        ? module->import_tables[table_idx]
                              .u.table.table_type.elem_type
                        : module->tables[table_idx - module->import_table_count]
                              .table_type.elem_type;

#if WASM_ENABLE_GC == 0 && WASM_ENABLE_REF_TYPES != 0
                if (tbl_elem_type != VALUE_TYPE_FUNCREF) {
                    set_error_buf_v(error_buf, error_buf_size,
                                    "type mismatch: instruction requires table "
                                    "of functions but table %u has externref",
                                    table_idx);
                    goto fail;
                }
#elif WASM_ENABLE_GC != 0
                /* Table element must match type ref null func */
                elem_ref_type =
                    table_idx < module->import_table_count
                        ? module->import_tables[table_idx]
                              .u.table.table_type.elem_ref_type
                        : module->tables[table_idx - module->import_table_count]
                              .table_type.elem_ref_type;

                if (!wasm_reftype_is_subtype_of(
                        tbl_elem_type, elem_ref_type, REF_TYPE_FUNCREF, NULL,
                        module->types, module->type_count)) {
                    set_error_buf_v(error_buf, error_buf_size,
                                    "type mismatch: instruction requires "
                                    "reference type t match type ref null func"
                                    "in table %u",
                                    table_idx);
                    goto fail;
                }
#else
                (void)tbl_elem_type;
#endif

                if (!check_function_type(module, type_idx, error_buf,
                                         error_buf_size)) {
                    goto fail;
                }

                func_type = (WASMFuncType *)module->types[type_idx];

#if WASM_ENABLE_FAST_INTERP != 0
                /* we need to emit before arguments */
#if WASM_ENABLE_TAIL_CALL != 0
                emit_byte(loader_ctx, opcode);
#endif
                wasm_loader_emit_ptr(loader_ctx, func_type);
                emit_uint32(loader_ctx, table_idx);
                emit_uint32(loader_ctx, (uint32)func_type->param_count
                                            + func_type->result_count);
#endif

#if WASM_ENABLE_MEMORY64 != 0
                table_elem_idx_type = is_table_64bit(module, table_idx)
                                          ? VALUE_TYPE_I64
                                          : VALUE_TYPE_I32;
#endif
                /* skip elem idx */
                POP_TBL_ELEM_IDX();

                if (func_type->param_count > 0) {
#if WASM_ENABLE_GC != 0
                    j = (int32)(func_type->result_ref_type_maps
                                - func_type->ref_type_maps - 1);
#endif
                    for (idx = (int32)(func_type->param_count - 1); idx >= 0;
                         idx--) {
#if WASM_ENABLE_GC != 0
                        if (wasm_is_type_multi_byte_type(
                                func_type->types[idx])) {
                            ref_type = func_type->ref_type_maps[j].ref_type;
                            wasm_ref_type = *ref_type;
                            j--;
                        }
#endif
#if WASM_ENABLE_FAST_INTERP != 0
                        POP_OFFSET_TYPE(func_type->types[idx]);
#endif
                        POP_TYPE(func_type->types[idx]);
                    }
                }

#if WASM_ENABLE_TAIL_CALL != 0
                if (opcode == WASM_OP_CALL_INDIRECT) {
#endif
#if WASM_ENABLE_GC != 0
                    j = (int32)(func_type->result_ref_type_maps
                                - func_type->ref_type_maps);
#endif
                    for (i = 0; i < func_type->result_count; i++) {
#if WASM_ENABLE_GC != 0
                        if (wasm_is_type_multi_byte_type(
                                func_type->types[func_type->param_count + i])) {
                            ref_type = func_type->ref_type_maps[j].ref_type;
                            SET_PUSHED_REF_TYPE(
                                func_type->types[func_type->param_count + i],
                                ref_type);
                            j++;
                        }
#endif
                        PUSH_TYPE(func_type->types[func_type->param_count + i]);
#if WASM_ENABLE_FAST_INTERP != 0
                        PUSH_RESULT_OFFSET(func_type, i);
#endif
                    }
#if WASM_ENABLE_TAIL_CALL != 0
                }
                else {
                    if (!check_tail_call_results(module, func_type,
                                                 func->func_type, error_buf,
                                                 error_buf_size)) {
                        goto fail;
                    }
                    RESET_STACK();
                    SET_CUR_BLOCK_STACK_POLYMORPHIC_STATE(true);
                }
#endif
                break;
            }

            case WASM_OP_DROP:
            {
                BranchBlock *cur_block = loader_ctx->frame_csp - 1;
                int32 available_stack_cell =
                    (int32)(loader_ctx->stack_cell_num
                            - cur_block->stack_cell_num);

                if (available_stack_cell <= 0
                    && !cur_block->is_stack_polymorphic) {
                    set_error_buf(error_buf, error_buf_size,
                                  "type mismatch, opcode drop was found "
                                  "but stack was empty");
                    goto fail;
                }

                if (available_stack_cell > 0) {
#if WASM_ENABLE_GC != 0
                    if (wasm_is_type_multi_byte_type(
                            *(loader_ctx->frame_ref - 1))) {
                        bh_assert((int32)(loader_ctx->reftype_map_num
                                          - cur_block->reftype_map_num)
                                  > 0);
                        loader_ctx->frame_reftype_map--;
                        loader_ctx->reftype_map_num--;
                    }
#endif
                    if (is_32bit_type(*(loader_ctx->frame_ref - 1))) {
                        loader_ctx->frame_ref--;
                        loader_ctx->stack_cell_num--;
#if WASM_ENABLE_FAST_INTERP != 0
                        skip_label();
                        drop_frame_offset(loader_ctx, 1);
#endif
                    }
                    else if (is_64bit_type(*(loader_ctx->frame_ref - 1))) {
                        loader_ctx->frame_ref -= 2;
                        loader_ctx->stack_cell_num -= 2;
#if WASM_ENABLE_FAST_INTERP == 0
                        *(p - 1) = WASM_OP_DROP_64;
#endif
#if WASM_ENABLE_FAST_INTERP != 0
                        skip_label();
                        drop_frame_offset(loader_ctx, 2);
#endif
                    }
#if WASM_ENABLE_SIMD != 0
#if WASM_ENABLE_FAST_INTERP != 0
                    else if (*(loader_ctx->frame_ref - 1) == VALUE_TYPE_V128) {
                        loader_ctx->frame_ref -= 4;
                        loader_ctx->stack_cell_num -= 4;
#if WASM_ENABLE_FAST_INTERP != 0
                        skip_label();
                        drop_frame_offset(loader_ctx, 4);
#endif
                    }
#endif
#endif
                    else {
                        set_error_buf(error_buf, error_buf_size,
                                      "type mismatch");
                        goto fail;
                    }
                }
                else {
#if WASM_ENABLE_FAST_INTERP != 0
                    skip_label();
#endif
                }
                break;
            }

            case WASM_OP_SELECT:
            {
                uint8 ref_type;
                BranchBlock *cur_block = loader_ctx->frame_csp - 1;
                int32 available_stack_cell;

                POP_I32();

                available_stack_cell = (int32)(loader_ctx->stack_cell_num
                                               - cur_block->stack_cell_num);

                if (available_stack_cell <= 0
                    && !cur_block->is_stack_polymorphic) {
                    set_error_buf(error_buf, error_buf_size,
                                  "type mismatch or invalid result arity, "
                                  "opcode select was found "
                                  "but stack was empty");
                    goto fail;
                }

                if (available_stack_cell > 0) {
                    switch (*(loader_ctx->frame_ref - 1)) {
                        case VALUE_TYPE_I32:
                        case VALUE_TYPE_F32:
                        case VALUE_TYPE_ANY:
                            break;
                        case VALUE_TYPE_I64:
                        case VALUE_TYPE_F64:
#if WASM_ENABLE_FAST_INTERP == 0
                            *(p - 1) = WASM_OP_SELECT_64;
#else
                            replace_label(loader_ctx,
                                          loader_ctx->instr.label_end,
                                          WASM_OP_SELECT_64);
#endif /* end of WASM_ENABLE_FAST_INTERP */
                            break;
#if WASM_ENABLE_SIMD != 0
#if WASM_ENABLE_FAST_INTERP != 0
                        case VALUE_TYPE_V128:
#if WASM_ENABLE_SIMDE != 0
                            replace_label(loader_ctx,
                                          loader_ctx->instr.label_end,
                                          WASM_OP_SELECT_128);
#endif /* end of WASM_ENABLE_FAST_INTERP */
                            break;
#endif
#endif /* WASM_ENABLE_SIMD != 0 */
                        default:
                        {
                            set_error_buf(error_buf, error_buf_size,
                                          "type mismatch");
                            goto fail;
                        }
                    }

                    ref_type = *(loader_ctx->frame_ref - 1);
#if WASM_ENABLE_FAST_INTERP != 0
                    POP_OFFSET_TYPE(ref_type);
                    POP_TYPE(ref_type);
                    POP_OFFSET_TYPE(ref_type);
                    POP_TYPE(ref_type);
                    PUSH_OFFSET_TYPE(ref_type);
                    PUSH_TYPE(ref_type);
#else
                    POP2_AND_PUSH(ref_type, ref_type);
#endif
                }
                else {
#if WASM_ENABLE_FAST_INTERP != 0
                    PUSH_OFFSET_TYPE(VALUE_TYPE_ANY);
#endif
                    PUSH_TYPE(VALUE_TYPE_ANY);
                }
                break;
            }

#if WASM_ENABLE_REF_TYPES != 0 || WASM_ENABLE_GC != 0
            case WASM_OP_SELECT_T:
            {
                uint32 vec_len;
                uint8 type;
#if WASM_ENABLE_GC != 0
                WASMRefType *ref_type = NULL;
#endif

                pb_read_leb_uint32(p, p_end, vec_len);
                if (vec_len != 1) {
                    /* typed select must have exactly one result */
                    set_error_buf(error_buf, error_buf_size,
                                  "invalid result arity");
                    goto fail;
                }

#if WASM_ENABLE_GC == 0
                CHECK_BUF(p, p_end, 1);
                type = read_uint8(p);
                if (!is_valid_value_type_for_interpreter(type)) {
                    set_error_buf(error_buf, error_buf_size,
                                  "unknown value type");
                    goto fail;
                }
#else
                p_org = p + 1;
                if (!resolve_value_type((const uint8 **)&p, p_end, module,
                                        module->type_count, &need_ref_type_map,
                                        &wasm_ref_type, false, error_buf,
                                        error_buf_size)) {
                    goto fail;
                }
                type = wasm_ref_type.ref_type;
                if (need_ref_type_map) {
                    if (!(ref_type =
                              reftype_set_insert(module, &wasm_ref_type,
                                                 error_buf, error_buf_size))) {
                        goto fail;
                    }
                }
#if WASM_ENABLE_FAST_INTERP == 0
                while (p_org < p) {
                    /* Ignore extra bytes for interpreter */
                    *p_org++ = WASM_OP_NOP;
                }
#endif
#endif /* end of WASM_ENABLE_GC == 0 */

#if WASM_ENABLE_FAST_INTERP != 0
                skip_label();
                if (type == VALUE_TYPE_V128) {
#if WASM_ENABLE_SIMDE != 0
                    emit_label(WASM_OP_SELECT_128);
#else
                    set_error_buf(error_buf, error_buf_size,
                                  "v128 value type requires simd feature");
                    goto fail;
#endif
                }
                else if (type == VALUE_TYPE_F64 || type == VALUE_TYPE_I64) {
                    emit_label(WASM_OP_SELECT_64);
                }
#if WASM_ENABLE_GC != 0
                else if (wasm_is_type_reftype(type)) {
                    emit_label(WASM_OP_SELECT_T);
                }
#endif
                else {
                    emit_label(WASM_OP_SELECT);
                }
#endif /* WASM_ENABLE_FAST_INTERP != 0 */

                POP_I32();

                POP_REF(type);

#if WASM_ENABLE_GC != 0
                if (need_ref_type_map) {
                    wasm_ref_type = *ref_type;
                }
#endif
                POP_REF(type);

#if WASM_ENABLE_GC != 0
                if (need_ref_type_map) {
                    wasm_ref_type = *ref_type;
                }
#endif
                PUSH_REF(type);

                (void)vec_len;
                break;
            }

            /* table.get x. tables[x]. [it] -> [t] */
            /* table.set x. tables[x]. [it t] -> [] */
            case WASM_OP_TABLE_GET:
            case WASM_OP_TABLE_SET:
            {
                uint8 decl_ref_type;
#if WASM_ENABLE_GC != 0
                WASMRefType *ref_type;
#endif

                pb_read_leb_uint32(p, p_end, table_idx);
                if (!get_table_elem_type(module, table_idx, &decl_ref_type,
#if WASM_ENABLE_GC != 0
                                         (void **)&ref_type,
#else
                                         NULL,
#endif
                                         error_buf, error_buf_size))
                    goto fail;

#if WASM_ENABLE_GC != 0
                if (wasm_is_type_multi_byte_type(decl_ref_type)) {
                    bh_assert(ref_type);
                    wasm_ref_type = *ref_type;
                }
#endif

#if WASM_ENABLE_FAST_INTERP != 0
                emit_uint32(loader_ctx, table_idx);
#endif

#if WASM_ENABLE_MEMORY64 != 0
                table_elem_idx_type = is_table_64bit(module, table_idx)
                                          ? VALUE_TYPE_I64
                                          : VALUE_TYPE_I32;
#endif
                if (opcode == WASM_OP_TABLE_GET) {
                    POP_TBL_ELEM_IDX();
#if WASM_ENABLE_FAST_INTERP != 0
                    PUSH_OFFSET_TYPE(decl_ref_type);
#endif
                    PUSH_TYPE(decl_ref_type);
                }
                else {
#if WASM_ENABLE_FAST_INTERP != 0
                    POP_OFFSET_TYPE(decl_ref_type);
#endif
                    POP_TYPE(decl_ref_type);
                    POP_TBL_ELEM_IDX();
                }

                break;
            }
            case WASM_OP_REF_NULL:
            {
                uint8 ref_type;

#if WASM_ENABLE_GC == 0
                CHECK_BUF(p, p_end, 1);
                ref_type = read_uint8(p);

                if (ref_type != VALUE_TYPE_FUNCREF
                    && ref_type != VALUE_TYPE_EXTERNREF) {
                    set_error_buf(error_buf, error_buf_size, "type mismatch");
                    goto fail;
                }
#else
                pb_read_leb_int32(p, p_end, heap_type);
                if (heap_type >= 0) {
                    if (!check_type_index(module, module->type_count, heap_type,
                                          error_buf, error_buf_size)) {
                        goto fail;
                    }
                    wasm_set_refheaptype_typeidx(&wasm_ref_type.ref_ht_typeidx,
                                                 true, heap_type);
                    ref_type = wasm_ref_type.ref_type;
                }
                else {
                    if (!wasm_is_valid_heap_type(heap_type)) {
                        set_error_buf(error_buf, error_buf_size,
                                      "unknown type");
                        goto fail;
                    }
                    ref_type = (uint8)((int32)0x80 + heap_type);
                }
#endif /* end of WASM_ENABLE_GC == 0 */

#if WASM_ENABLE_FAST_INTERP != 0
                PUSH_OFFSET_TYPE(ref_type);
#endif
                PUSH_TYPE(ref_type);

                break;
            }
            case WASM_OP_REF_IS_NULL:
            {
#if WASM_ENABLE_GC == 0
#if WASM_ENABLE_FAST_INTERP != 0
                BranchBlock *cur_block = loader_ctx->frame_csp - 1;
                int32 block_stack_cell_num =
                    (int32)(loader_ctx->stack_cell_num
                            - cur_block->stack_cell_num);
                if (block_stack_cell_num <= 0) {
                    if (!cur_block->is_stack_polymorphic) {
                        set_error_buf(
                            error_buf, error_buf_size,
                            "type mismatch: expect data but stack was empty");
                        goto fail;
                    }
                }
                else {
                    if (*(loader_ctx->frame_ref - 1) == VALUE_TYPE_FUNCREF
                        || *(loader_ctx->frame_ref - 1) == VALUE_TYPE_EXTERNREF
                        || *(loader_ctx->frame_ref - 1) == VALUE_TYPE_ANY) {
                        if (!wasm_loader_pop_frame_ref_offset(
                                loader_ctx, *(loader_ctx->frame_ref - 1),
                                error_buf, error_buf_size)) {
                            goto fail;
                        }
                    }
                    else {
                        set_error_buf(error_buf, error_buf_size,
                                      "type mismatch");
                        goto fail;
                    }
                }
#else
                if (!wasm_loader_pop_frame_ref(loader_ctx, VALUE_TYPE_FUNCREF,
                                               error_buf, error_buf_size)
                    && !wasm_loader_pop_frame_ref(loader_ctx,
                                                  VALUE_TYPE_EXTERNREF,
                                                  error_buf, error_buf_size)) {
                    goto fail;
                }
#endif
#else /* else of WASM_ENABLE_GC == 0 */
                uint8 type;
                if (!wasm_loader_pop_heap_obj(loader_ctx, &type, &wasm_ref_type,
                                              error_buf, error_buf_size)) {
                    goto fail;
                }
#endif
                PUSH_I32();

                break;
            }
            case WASM_OP_REF_FUNC:
            {
                pb_read_leb_uint32(p, p_end, func_idx);

                if (!check_function_index(module, func_idx, error_buf,
                                          error_buf_size)) {
                    goto fail;
                }

                /* A body can refer only to a function that something outside
                   the bodies refers to, an import too */
                if (!*declared_ref_of(module, func_idx)) {
                    set_error_buf(error_buf, error_buf_size,
                                  "undeclared function reference");
                    goto fail;
                }

#if WASM_ENABLE_FAST_INTERP != 0
                emit_uint32(loader_ctx, func_idx);
#endif
#if WASM_ENABLE_GC == 0
                PUSH_FUNCREF();
#else
                if (func_idx < module->import_function_count)
                    type_idx =
                        module->import_functions[func_idx].u.function.type_idx;
                else
                    type_idx = module
                                   ->functions[func_idx
                                               - module->import_function_count]
                                   ->type_idx;
                wasm_set_refheaptype_typeidx(&wasm_ref_type.ref_ht_typeidx,
                                             false, type_idx);
                PUSH_REF(wasm_ref_type.ref_type);
#endif

                break;
            }
#endif /* end of WASM_ENABLE_REF_TYPES != 0 || WASM_ENABLE_GC != 0 */

#if WASM_ENABLE_GC != 0
            case WASM_OP_REF_AS_NON_NULL:
            case WASM_OP_BR_ON_NULL:
            {
                uint8 type;
                WASMRefType ref_type;
#if WASM_ENABLE_FAST_INTERP != 0
                int16 dynamic_offset = loader_ctx->dynamic_offset;

                disable_emit = !VALIDATE_ONLY(loader_ctx)
                               && opcode == WASM_OP_REF_AS_NON_NULL
                               && is_null_check_redundant(loader_ctx, p, p_end);
#endif

                /* POP (ref null ht) and get the converted (ref ht) */
                if (!wasm_loader_pop_nullable_ht(loader_ctx, &type, &ref_type,
                                                 error_buf, error_buf_size)) {
                    goto fail;
                }

#if WASM_ENABLE_FAST_INTERP != 0
                if (disable_emit) {
                    /* the operand stays where it is, as if there were no
                       instruction here */
                    wasm_loader_emit_backspace(loader_ctx, sizeof(int16));
                    skip_label();
                    operand_offset = *loader_ctx->frame_offset;
                    loader_ctx->dynamic_offset = dynamic_offset;
                    loader_ctx->instr = loader_ctx->last_instr;
                }
#endif

                if (opcode == WASM_OP_BR_ON_NULL) {
                    if (!(frame_csp_tmp =
                              check_branch_block(loader_ctx, &p, p_end, opcode,
                                                 error_buf, error_buf_size))) {
                        goto fail;
                    }
                }

                /* PUSH the converted (ref ht). Unless the check was left out
                   above, the fast interpreter gives it
                   a slot of its own, emitted after the branch info, and
                   copies the operand there: the operand's slot may be a
                   dynamic one the pop above has just released. */
                if (type != VALUE_TYPE_ANY_REF) {
                    bh_memcpy_s(&wasm_ref_type, sizeof(WASMRefType), &ref_type,
                                sizeof(WASMRefType));
                }
                PUSH_REF(type);
                break;
            }

            case WASM_OP_BR_ON_NON_NULL:
            {
                uint8 type;
                WASMRefType ref_type;

                /* POP (ref null ht) and get the converted (ref ht) */
                if (!wasm_loader_pop_nullable_ht(loader_ctx, &type, &ref_type,
                                                 error_buf, error_buf_size)) {
                    goto fail;
                }

                /* Temporarily PUSH back (ref ht), check brach block and
                   then POP it. As for br_on_null, the fast interpreter
                   copies the operand to the slot this push emits, before
                   the branch info, and the branch takes it from there. */
                if (type != VALUE_TYPE_ANY_REF) {
                    bh_memcpy_s(&wasm_ref_type, sizeof(WASMRefType), &ref_type,
                                sizeof(WASMRefType));
                }
                PUSH_REF(type);
                if (!(frame_csp_tmp =
                          check_branch_block(loader_ctx, &p, p_end, opcode,
                                             error_buf, error_buf_size))
                    || !check_label_takes_ref(frame_csp_tmp, error_buf,
                                              error_buf_size)) {
                    goto fail;
                }
                /* In dead code the check leaves the type of the label */
                if (!wasm_loader_pop_heap_obj(loader_ctx, NULL, NULL, error_buf,
                                              error_buf_size)) {
                    goto fail;
                }
#if WASM_ENABLE_FAST_INTERP != 0
                /* Erase the opnd offset the pop emitted */
                wasm_loader_emit_backspace(loader_ctx, sizeof(uint16));
#endif
                break;
            }

            case WASM_OP_REF_EQ:
                POP_REF(REF_TYPE_EQREF);
                POP_REF(REF_TYPE_EQREF);
                PUSH_I32();
                break;
#endif /* end of WASM_ENABLE_GC != 0 */

            case WASM_OP_GET_LOCAL:
            {
                p_org = p - 1;
                GET_LOCAL_INDEX_TYPE_AND_OFFSET();
#if WASM_ENABLE_GC != 0
                /* wasm_ref_type holds a copy of it already */
                if (wasm_is_type_multi_byte_type(local_type))
                    loader_ctx->ref_type_canon = local_ref_type;
#endif
                PUSH_TYPE(local_type);

#if WASM_ENABLE_GC != 0
                /* Cannot get a non-nullable and unset local */
                if (local_idx >= param_count
                    && wasm_is_reftype_htref_non_nullable(local_type)
                    && !wasm_loader_get_local_status(loader_ctx,
                                                     local_idx - param_count)) {
                    set_error_buf(error_buf, error_buf_size,
                                  "uninitialized local");
                    goto fail;
                }
#endif

#if WASM_ENABLE_FAST_INTERP != 0
                skip_label();
                if (loader_ctx->copy_local_gets) {
                    emit_copy_label(loader_ctx,
                                    wasm_value_type_cell_num(local_type));
                    emit_operand(loader_ctx, local_offset);
                }
                else {
                    /* Get Local is optimized out */
                    disable_emit = true;
                    operand_offset = local_offset;
                }
                PUSH_OFFSET_TYPE(local_type);
#else
                if (local_offset < 0x80
#if WASM_ENABLE_GC != 0
                    && !wasm_is_type_reftype(local_type)
#endif
                ) {
                    *p_org++ = EXT_OP_GET_LOCAL_FAST;
                    if (is_32bit_type(local_type)) {
                        *p_org++ = (uint8)local_offset;
                    }
                    else {
                        *p_org++ = (uint8)(local_offset | 0x80);
                    }
                    while (p_org < p) {
                        *p_org++ = WASM_OP_NOP;
                    }
                }
#if WASM_ENABLE_GC != 0
                else {
                    use_local_fast_ref(p_org, p, EXT_OP_GET_LOCAL_FAST_REF,
                                       local_type, local_offset);
                }
#endif
#endif /* end of WASM_ENABLE_FAST_INTERP != 0 */
                break;
            }

            case WASM_OP_SET_LOCAL:
            {
                p_org = p - 1;
                GET_LOCAL_INDEX_TYPE_AND_OFFSET();

#if WASM_ENABLE_FAST_INTERP != 0
                if (!VALIDATE_ONLY(loader_ctx)
                    && !(preserve_referenced_local(
                        loader_ctx, opcode, local_offset, local_type,
                        &preserve_local, error_buf, error_buf_size)))
                    goto fail;

                if (CAN_RETARGET_LAST_RESULT()) {
                    RETARGET_LAST_RESULT();
                    loader_ctx->frame_offset -=
                        wasm_value_type_cell_num(local_type);
                }
                else {
                    skip_label();
                    emit_copy_label(loader_ctx,
                                    wasm_value_type_cell_num(local_type));
                    POP_OFFSET_TYPE(local_type);
                    emit_operand(loader_ctx, local_offset);
                }
#else
                if (local_offset < 0x80
#if WASM_ENABLE_GC != 0
                    && !wasm_is_type_reftype(local_type)
#endif
                ) {
                    *p_org++ = EXT_OP_SET_LOCAL_FAST;
                    if (is_32bit_type(local_type)) {
                        *p_org++ = (uint8)local_offset;
                    }
                    else {
                        *p_org++ = (uint8)(local_offset | 0x80);
                    }
                    while (p_org < p) {
                        *p_org++ = WASM_OP_NOP;
                    }
                }
#if WASM_ENABLE_GC != 0
                else {
                    use_local_fast_ref(p_org, p, EXT_OP_SET_LOCAL_FAST_REF,
                                       local_type, local_offset);
                }
#endif
#endif /* end of WASM_ENABLE_FAST_INTERP != 0 */

#if WASM_ENABLE_GC != 0
                if (local_idx >= param_count
                    && wasm_is_reftype_htref_non_nullable(local_type)) {
                    wasm_loader_mask_local(loader_ctx, local_idx - param_count);
                }
#endif

                POP_TYPE(local_type);
                break;
            }

            case WASM_OP_TEE_LOCAL:
            {
                p_org = p - 1;
                GET_LOCAL_INDEX_TYPE_AND_OFFSET();
#if WASM_ENABLE_FAST_INTERP != 0
                /* If the stack is in polymorphic state, do fake pop and push on
                    offset stack to keep the depth of offset stack to be the
                   same with ref stack */
                BranchBlock *cur_block = loader_ctx->frame_csp - 1;
                if (cur_block->is_stack_polymorphic) {
                    POP_OFFSET_TYPE(local_type);
                    PUSH_OFFSET_TYPE(local_type);
                }
#endif
                POP_TYPE(local_type);
                /* the pop left the type of the operand */
                SET_PUSHED_REF_TYPE(local_type, local_ref_type);
                PUSH_TYPE(local_type);

#if WASM_ENABLE_FAST_INTERP != 0
                if (!VALIDATE_ONLY(loader_ctx)
                    && !(preserve_referenced_local(
                        loader_ctx, opcode, local_offset, local_type,
                        &preserve_local, error_buf, error_buf_size)))
                    goto fail;

                if (!loader_ctx->copy_local_gets
                    && CAN_RETARGET_LAST_RESULT()) {
                    RETARGET_LAST_RESULT();
                    /* the operand is the local, as after a local.get */
                    *(loader_ctx->frame_offset
                      - wasm_value_type_cell_num(local_type)) =
                        (int16)local_offset;
                }
                else {
                    skip_label();
                    emit_copy_label(loader_ctx,
                                    wasm_value_type_cell_num(local_type));
                    if (!VALIDATE_ONLY(loader_ctx))
                        emit_operand(loader_ctx,
                                     *(loader_ctx->frame_offset
                                       - wasm_value_type_cell_num(local_type)));
                    emit_operand(loader_ctx, local_offset);
                }
#else
                if (local_offset < 0x80
#if WASM_ENABLE_GC != 0
                    && !wasm_is_type_reftype(local_type)
#endif
                ) {
                    *p_org++ = EXT_OP_TEE_LOCAL_FAST;
                    if (is_32bit_type(local_type)) {
                        *p_org++ = (uint8)local_offset;
                    }
                    else {
                        *p_org++ = (uint8)(local_offset | 0x80);
                    }
                    while (p_org < p) {
                        *p_org++ = WASM_OP_NOP;
                    }
                }
#if WASM_ENABLE_GC != 0
                else {
                    use_local_fast_ref(p_org, p, EXT_OP_TEE_LOCAL_FAST_REF,
                                       local_type, local_offset);
                }
#endif
#endif /* end of WASM_ENABLE_FAST_INTERP != 0 */

#if WASM_ENABLE_GC != 0
                if (local_idx >= param_count
                    && wasm_is_reftype_htref_non_nullable(local_type)) {
                    wasm_loader_mask_local(loader_ctx, local_idx - param_count);
                }
#endif
                break;
            }

            case WASM_OP_GET_GLOBAL:
            {
#if WASM_ENABLE_GC != 0
                WASMRefType *ref_type;
#endif

                p_org = p - 1;
                pb_read_leb_uint32(p, p_end, global_idx);
                if (global_idx >= global_count) {
                    set_error_buf(error_buf, error_buf_size, "unknown global");
                    goto fail;
                }

                global_type = global_idx < module->import_global_count
                                  ? module->import_globals[global_idx]
                                        .u.global.type.val_type
                                  : module
                                        ->globals[global_idx
                                                  - module->import_global_count]
                                        .type.val_type;
#if WASM_ENABLE_GC != 0
                ref_type =
                    global_idx < module->import_global_count
                        ? module->import_globals[global_idx].u.global.ref_type
                        : module
                              ->globals[global_idx
                                        - module->import_global_count]
                              .ref_type;
                SET_PUSHED_REF_TYPE(global_type, ref_type);
#endif

                PUSH_TYPE(global_type);

#if WASM_ENABLE_FAST_INTERP == 0
                if (global_type == VALUE_TYPE_I64
                    || global_type == VALUE_TYPE_F64) {
                    *p_org = WASM_OP_GET_GLOBAL_64;
                }
#else /* else of WASM_ENABLE_FAST_INTERP */
                if (global_type == VALUE_TYPE_I64
                    || global_type == VALUE_TYPE_F64) {
                    skip_label();
                    emit_label(WASM_OP_GET_GLOBAL_64);
                }
#if WASM_ENABLE_SIMDE != 0
                if (global_type == VALUE_TYPE_V128) {
                    skip_label();
                    emit_label(WASM_OP_GET_GLOBAL_V128);
                }
#endif /* end of WASM_ENABLE_SIMDE */
                emit_uint32(loader_ctx, global_idx);
                PUSH_OFFSET_TYPE(global_type);
#endif /* end of WASM_ENABLE_FAST_INTERP */
                break;
            }

            case WASM_OP_SET_GLOBAL:
            {
                bool is_mutable = false;
#if WASM_ENABLE_GC != 0
                WASMRefType *ref_type;
#endif

                p_org = p - 1;
                pb_read_leb_uint32(p, p_end, global_idx);
                if (global_idx >= global_count) {
                    set_error_buf(error_buf, error_buf_size, "unknown global");
                    goto fail;
                }

                is_mutable = global_idx < module->import_global_count
                                 ? module->import_globals[global_idx]
                                       .u.global.type.is_mutable
                                 : module
                                       ->globals[global_idx
                                                 - module->import_global_count]
                                       .type.is_mutable;
                if (!is_mutable) {
#if WASM_ENABLE_GC == 0
                    set_error_buf(error_buf, error_buf_size,
                                  "global is immutable");
#else
                    set_error_buf(error_buf, error_buf_size,
                                  "immutable global");
#endif
                    goto fail;
                }

                global_type = global_idx < module->import_global_count
                                  ? module->import_globals[global_idx]
                                        .u.global.type.val_type
                                  : module
                                        ->globals[global_idx
                                                  - module->import_global_count]
                                        .type.val_type;
#if WASM_ENABLE_GC != 0
                ref_type =
                    global_idx < module->import_global_count
                        ? module->import_globals[global_idx].u.global.ref_type
                        : module
                              ->globals[global_idx
                                        - module->import_global_count]
                              .ref_type;
                if (wasm_is_type_multi_byte_type(global_type)) {
                    wasm_ref_type = *ref_type;
                }
#endif

#if WASM_ENABLE_FAST_INTERP == 0
                if (global_type == VALUE_TYPE_I64
                    || global_type == VALUE_TYPE_F64) {
                    *p_org = WASM_OP_SET_GLOBAL_64;
                }
                else if (module->aux_stack_size > 0
                         && global_idx == module->aux_stack_top_global_index) {
                    *p_org = WASM_OP_SET_GLOBAL_AUX_STACK;
                }
#else /* else of WASM_ENABLE_FAST_INTERP */
                if (global_type == VALUE_TYPE_I64
                    || global_type == VALUE_TYPE_F64) {
                    skip_label();
                    emit_label(WASM_OP_SET_GLOBAL_64);
                }
                else if (module->aux_stack_size > 0
                         && global_idx == module->aux_stack_top_global_index) {
                    skip_label();
                    emit_label(WASM_OP_SET_GLOBAL_AUX_STACK);
                }
#if WASM_ENABLE_SIMDE != 0
                else if (global_type == VALUE_TYPE_V128) {
                    skip_label();
                    emit_label(WASM_OP_SET_GLOBAL_V128);
                }
#endif /* end of WASM_ENABLE_SIMDE */
                emit_uint32(loader_ctx, global_idx);
                POP_OFFSET_TYPE(global_type);
#endif /* end of WASM_ENABLE_FAST_INTERP */

                POP_TYPE(global_type);

                break;
            }

            /* load */
            case WASM_OP_I32_LOAD:
            case WASM_OP_I32_LOAD8_S:
            case WASM_OP_I32_LOAD8_U:
            case WASM_OP_I32_LOAD16_S:
            case WASM_OP_I32_LOAD16_U:
            case WASM_OP_I64_LOAD:
            case WASM_OP_I64_LOAD8_S:
            case WASM_OP_I64_LOAD8_U:
            case WASM_OP_I64_LOAD16_S:
            case WASM_OP_I64_LOAD16_U:
            case WASM_OP_I64_LOAD32_S:
            case WASM_OP_I64_LOAD32_U:
            case WASM_OP_F32_LOAD:
            case WASM_OP_F64_LOAD:
            /* store */
            case WASM_OP_I32_STORE:
            case WASM_OP_I32_STORE8:
            case WASM_OP_I32_STORE16:
            case WASM_OP_I64_STORE:
            case WASM_OP_I64_STORE8:
            case WASM_OP_I64_STORE16:
            case WASM_OP_I64_STORE32:
            case WASM_OP_F32_STORE:
            case WASM_OP_F64_STORE:
            {
                CHECK_MEMORY();
                pb_read_leb_memarg(p, p_end, align);          /* align */
                pb_read_leb_mem_offset(p, p_end, mem_offset); /* offset */
                if (!check_memory_access_align(opcode, align, error_buf,
                                               error_buf_size)) {
                    goto fail;
                }
#if WASM_ENABLE_FAST_INTERP != 0
                SET_MEMORY_BEFORE(memidx, opcode);
#if WASM_HAS_WIDE_OPCODES != 0
                if (fuse_add_and_load(loader_ctx, opcode)) {
                    emit_uint32(loader_ctx, mem_offset);
                    POP_MEM_OFFSET();
                    /* the operand is the sum, which no cell has */
                    wasm_loader_emit_backspace(loader_ctx, sizeof(int16));
                    if (opcode == WASM_OP_F64_LOAD)
                        PUSH_F64();
                    else if (opcode == WASM_OP_I64_LOAD)
                        PUSH_I64();
                    else if (opcode == WASM_OP_F32_LOAD)
                        PUSH_F32();
                    else
                        PUSH_I32();
                    break;
                }
#endif
                emit_uint32(loader_ctx, mem_offset);
#endif
                switch (opcode) {
                    /* load */
                    case WASM_OP_I32_LOAD:
                    case WASM_OP_I32_LOAD8_S:
                    case WASM_OP_I32_LOAD8_U:
                    case WASM_OP_I32_LOAD16_S:
                    case WASM_OP_I32_LOAD16_U:
                        POP_AND_PUSH(mem_offset_type, VALUE_TYPE_I32);
                        break;
                    case WASM_OP_I64_LOAD:
                    case WASM_OP_I64_LOAD8_S:
                    case WASM_OP_I64_LOAD8_U:
                    case WASM_OP_I64_LOAD16_S:
                    case WASM_OP_I64_LOAD16_U:
                    case WASM_OP_I64_LOAD32_S:
                    case WASM_OP_I64_LOAD32_U:
                        POP_AND_PUSH(mem_offset_type, VALUE_TYPE_I64);
                        break;
                    case WASM_OP_F32_LOAD:
                        POP_AND_PUSH(mem_offset_type, VALUE_TYPE_F32);
                        break;
                    case WASM_OP_F64_LOAD:
                        POP_AND_PUSH(mem_offset_type, VALUE_TYPE_F64);
                        break;
                    /* store */
                    case WASM_OP_I32_STORE:
                    case WASM_OP_I32_STORE8:
                    case WASM_OP_I32_STORE16:
                        POP_I32();
                        POP_MEM_OFFSET();
                        break;
                    case WASM_OP_I64_STORE:
                    case WASM_OP_I64_STORE8:
                    case WASM_OP_I64_STORE16:
                    case WASM_OP_I64_STORE32:
                        POP_I64();
                        POP_MEM_OFFSET();
                        break;
                    case WASM_OP_F32_STORE:
                        POP_F32();
                        POP_MEM_OFFSET();
                        break;
                    case WASM_OP_F64_STORE:
                        POP_F64();
                        POP_MEM_OFFSET();
                        break;
                    default:
                        break;
                }
                SET_MEMORY_AFTER();
                break;
            }

            case WASM_OP_MEMORY_SIZE:
                CHECK_MEMORY();
                read_leb_memidx(p, p_end, memidx);
                SET_MEMORY_BEFORE(memidx, opcode);
                PUSH_PAGE_COUNT();
                SET_MEMORY_AFTER();

                module->possible_memory_grow = true;
                break;

            case WASM_OP_MEMORY_GROW:
                CHECK_MEMORY();
                read_leb_memidx(p, p_end, memidx);
                EMIT_MEMIDX(memidx);
                POP_AND_PUSH(mem_offset_type, mem_offset_type);

                module->possible_memory_grow = true;
                break;

            case WASM_OP_I32_CONST:
                pb_read_leb_int32(p, p_end, i32_const);
#if WASM_ENABLE_FAST_INTERP != 0
                skip_label();
                disable_emit = true;
                GET_CONST_OFFSET(VALUE_TYPE_I32, i32_const);

                if (operand_offset == 0) {
                    disable_emit = false;
                    emit_label(WASM_OP_I32_CONST);
                    emit_uint32(loader_ctx, i32_const);
                }
#else
                (void)i32_const;
#endif
                PUSH_I32();
                break;

            case WASM_OP_I64_CONST:
                pb_read_leb_int64(p, p_end, i64_const);
#if WASM_ENABLE_FAST_INTERP != 0
                skip_label();
                disable_emit = true;
                GET_CONST_OFFSET(VALUE_TYPE_I64, i64_const);

                if (operand_offset == 0) {
                    disable_emit = false;
                    emit_label(WASM_OP_I64_CONST);
                    emit_uint64(loader_ctx, i64_const);
                }
#endif
                PUSH_I64();
                break;

            case WASM_OP_F32_CONST:
                CHECK_BUF(p, p_end, sizeof(float32));
                p += sizeof(float32);
#if WASM_ENABLE_FAST_INTERP != 0
                skip_label();
                disable_emit = true;
                bh_memcpy_s((uint8 *)&f32_const, sizeof(float32), p_org,
                            sizeof(float32));
                GET_CONST_OFFSET(VALUE_TYPE_F32, f32_const);

                if (operand_offset == 0) {
                    disable_emit = false;
                    emit_label(WASM_OP_F32_CONST);
                    emit_float32(loader_ctx, f32_const);
                }
#endif
                PUSH_F32();
                break;

            case WASM_OP_F64_CONST:
                CHECK_BUF(p, p_end, sizeof(float64));
                p += sizeof(float64);
#if WASM_ENABLE_FAST_INTERP != 0
                skip_label();
                disable_emit = true;
                /* Some MCU may require 8-byte align */
                bh_memcpy_s((uint8 *)&f64_const, sizeof(float64), p_org,
                            sizeof(float64));
                GET_CONST_OFFSET(VALUE_TYPE_F64, f64_const);

                if (operand_offset == 0) {
                    disable_emit = false;
                    emit_label(WASM_OP_F64_CONST);
                    emit_float64(loader_ctx, f64_const);
                }
#endif
                PUSH_F64();
                break;

            case WASM_OP_I32_EQZ:
#if WASM_ENABLE_FAST_INTERP != 0 && WASM_HAS_WIDE_OPCODES != 0
                if (is_right_after(loader_ctx, &loader_ctx->last_instr,
                                   WASM_OP_I32_AND)) {
                    join_instr(loader_ctx, &loader_ctx->last_instr,
                               EXT_OP_I32_AND_EQZ);
                    POP_I32();
                    /* no cell has the operand */
                    wasm_loader_emit_backspace(loader_ctx, sizeof(int16));
                    PUSH_I32();
                    break;
                }
#endif
                POP_AND_PUSH(VALUE_TYPE_I32, VALUE_TYPE_I32);
                break;

            case WASM_OP_I32_LT_U:
#if WASM_HAS_WIDE_OPCODES != 0 && WASM_ENABLE_GC != 0
                if (is_right_after(loader_ctx, &loader_ctx->last_instr,
                                   EXT_OP_ARRAY_LEN)) {
                    join_instr(loader_ctx, &loader_ctx->last_instr,
                               EXT_OP_LT_U_ARRAY_LEN);
                    POP_I32();
                    /* no cell has the length */
                    wasm_loader_emit_backspace(loader_ctx, sizeof(int16));
                    POP_I32();
                    PUSH_I32();
                    break;
                }
#endif
                POP2_AND_PUSH(VALUE_TYPE_I32, VALUE_TYPE_I32);
                break;

            case WASM_OP_I32_EQ:
            case WASM_OP_I32_NE:
            case WASM_OP_I32_LT_S:
            case WASM_OP_I32_GT_S:
            case WASM_OP_I32_GT_U:
            case WASM_OP_I32_LE_S:
            case WASM_OP_I32_LE_U:
            case WASM_OP_I32_GE_S:
            case WASM_OP_I32_GE_U:
                POP2_AND_PUSH(VALUE_TYPE_I32, VALUE_TYPE_I32);
                break;

            case WASM_OP_I64_EQZ:
                POP_AND_PUSH(VALUE_TYPE_I64, VALUE_TYPE_I32);
                break;

            case WASM_OP_I64_EQ:
            case WASM_OP_I64_NE:
            case WASM_OP_I64_LT_S:
            case WASM_OP_I64_LT_U:
            case WASM_OP_I64_GT_S:
            case WASM_OP_I64_GT_U:
            case WASM_OP_I64_LE_S:
            case WASM_OP_I64_LE_U:
            case WASM_OP_I64_GE_S:
            case WASM_OP_I64_GE_U:
                POP2_AND_PUSH(VALUE_TYPE_I64, VALUE_TYPE_I32);
                break;

            case WASM_OP_F32_EQ:
            case WASM_OP_F32_NE:
            case WASM_OP_F32_LT:
            case WASM_OP_F32_GT:
            case WASM_OP_F32_LE:
            case WASM_OP_F32_GE:
                POP2_AND_PUSH(VALUE_TYPE_F32, VALUE_TYPE_I32);
                break;

            case WASM_OP_F64_EQ:
            case WASM_OP_F64_NE:
            case WASM_OP_F64_LT:
            case WASM_OP_F64_GT:
            case WASM_OP_F64_LE:
            case WASM_OP_F64_GE:
                POP2_AND_PUSH(VALUE_TYPE_F64, VALUE_TYPE_I32);
                break;

            case WASM_OP_I32_CLZ:
            case WASM_OP_I32_CTZ:
            case WASM_OP_I32_POPCNT:
                POP_AND_PUSH(VALUE_TYPE_I32, VALUE_TYPE_I32);
                break;

            case WASM_OP_I32_ADD:
            case WASM_OP_I32_SUB:
            case WASM_OP_I32_MUL:
            case WASM_OP_I32_DIV_S:
            case WASM_OP_I32_DIV_U:
            case WASM_OP_I32_REM_S:
            case WASM_OP_I32_REM_U:
            case WASM_OP_I32_OR:
            case WASM_OP_I32_XOR:
            case WASM_OP_I32_SHL:
            case WASM_OP_I32_SHR_S:
            case WASM_OP_I32_ROTL:
            case WASM_OP_I32_ROTR:
                POP2_AND_PUSH(VALUE_TYPE_I32, VALUE_TYPE_I32);
                break;

            case WASM_OP_I32_SHR_U:
                POP2_AND_PUSH(VALUE_TYPE_I32, VALUE_TYPE_I32);
#if WASM_ENABLE_FAST_INTERP != 0 && WASM_HAS_WIDE_OPCODES != 0
                if (!VALIDATE_ONLY(loader_ctx)) {
                    loader_ctx->shift = loader_ctx->instr;
                    loader_ctx->shift_result = *(loader_ctx->frame_offset - 1);
                }
#endif
                break;

            case WASM_OP_I32_AND:
            {
#if WASM_ENABLE_FAST_INTERP != 0 && WASM_HAS_WIDE_OPCODES != 0
                int16 other;

                if (fuse_shift_and_and(loader_ctx, &other)) {
                    POP_I32();
                    POP_I32();
                    /* no cell has the result of the shift */
                    wasm_loader_emit_backspace(loader_ctx, 2 * sizeof(int16));
                    emit_operand(loader_ctx, other);
                    PUSH_I32();
                    break;
                }
#endif
                POP2_AND_PUSH(VALUE_TYPE_I32, VALUE_TYPE_I32);
                break;
            }

            case WASM_OP_I64_CLZ:
            case WASM_OP_I64_CTZ:
            case WASM_OP_I64_POPCNT:
                POP_AND_PUSH(VALUE_TYPE_I64, VALUE_TYPE_I64);
                break;

            case WASM_OP_I64_ADD:
            case WASM_OP_I64_SUB:
            case WASM_OP_I64_MUL:
            case WASM_OP_I64_DIV_S:
            case WASM_OP_I64_DIV_U:
            case WASM_OP_I64_REM_S:
            case WASM_OP_I64_REM_U:
            case WASM_OP_I64_AND:
            case WASM_OP_I64_OR:
            case WASM_OP_I64_XOR:
            case WASM_OP_I64_SHL:
            case WASM_OP_I64_SHR_S:
            case WASM_OP_I64_SHR_U:
            case WASM_OP_I64_ROTL:
            case WASM_OP_I64_ROTR:
                POP2_AND_PUSH(VALUE_TYPE_I64, VALUE_TYPE_I64);
                break;

            case WASM_OP_F32_ABS:
            case WASM_OP_F32_NEG:
            case WASM_OP_F32_CEIL:
            case WASM_OP_F32_FLOOR:
            case WASM_OP_F32_TRUNC:
            case WASM_OP_F32_NEAREST:
            case WASM_OP_F32_SQRT:
                POP_AND_PUSH(VALUE_TYPE_F32, VALUE_TYPE_F32);
                break;

            case WASM_OP_F32_ADD:
            case WASM_OP_F32_SUB:
            case WASM_OP_F32_MUL:
            case WASM_OP_F32_DIV:
            case WASM_OP_F32_MIN:
            case WASM_OP_F32_MAX:
            case WASM_OP_F32_COPYSIGN:
                POP2_AND_PUSH(VALUE_TYPE_F32, VALUE_TYPE_F32);
                break;

            case WASM_OP_F64_ABS:
            case WASM_OP_F64_NEG:
            case WASM_OP_F64_CEIL:
            case WASM_OP_F64_FLOOR:
            case WASM_OP_F64_TRUNC:
            case WASM_OP_F64_NEAREST:
            case WASM_OP_F64_SQRT:
                POP_AND_PUSH(VALUE_TYPE_F64, VALUE_TYPE_F64);
                break;

            case WASM_OP_F64_ADD:
            case WASM_OP_F64_SUB:
            case WASM_OP_F64_MUL:
            case WASM_OP_F64_DIV:
            case WASM_OP_F64_MIN:
            case WASM_OP_F64_MAX:
            case WASM_OP_F64_COPYSIGN:
                POP2_AND_PUSH(VALUE_TYPE_F64, VALUE_TYPE_F64);
                break;

            case WASM_OP_I32_WRAP_I64:
                POP_AND_PUSH(VALUE_TYPE_I64, VALUE_TYPE_I32);
                break;

            case WASM_OP_I32_TRUNC_S_F32:
            case WASM_OP_I32_TRUNC_U_F32:
                POP_AND_PUSH(VALUE_TYPE_F32, VALUE_TYPE_I32);
                break;

            case WASM_OP_I32_TRUNC_S_F64:
            case WASM_OP_I32_TRUNC_U_F64:
                POP_AND_PUSH(VALUE_TYPE_F64, VALUE_TYPE_I32);
                break;

            case WASM_OP_I64_EXTEND_S_I32:
            case WASM_OP_I64_EXTEND_U_I32:
                POP_AND_PUSH(VALUE_TYPE_I32, VALUE_TYPE_I64);
                break;

            case WASM_OP_I64_TRUNC_S_F32:
            case WASM_OP_I64_TRUNC_U_F32:
                POP_AND_PUSH(VALUE_TYPE_F32, VALUE_TYPE_I64);
                break;

            case WASM_OP_I64_TRUNC_S_F64:
            case WASM_OP_I64_TRUNC_U_F64:
                POP_AND_PUSH(VALUE_TYPE_F64, VALUE_TYPE_I64);
                break;

            case WASM_OP_F32_CONVERT_S_I32:
            case WASM_OP_F32_CONVERT_U_I32:
                POP_AND_PUSH(VALUE_TYPE_I32, VALUE_TYPE_F32);
                break;

            case WASM_OP_F32_CONVERT_S_I64:
            case WASM_OP_F32_CONVERT_U_I64:
                POP_AND_PUSH(VALUE_TYPE_I64, VALUE_TYPE_F32);
                break;

            case WASM_OP_F32_DEMOTE_F64:
                POP_AND_PUSH(VALUE_TYPE_F64, VALUE_TYPE_F32);
                break;

            case WASM_OP_F64_CONVERT_S_I32:
            case WASM_OP_F64_CONVERT_U_I32:
                POP_AND_PUSH(VALUE_TYPE_I32, VALUE_TYPE_F64);
                break;

            case WASM_OP_F64_CONVERT_S_I64:
            case WASM_OP_F64_CONVERT_U_I64:
                POP_AND_PUSH(VALUE_TYPE_I64, VALUE_TYPE_F64);
                break;

            case WASM_OP_F64_PROMOTE_F32:
                POP_AND_PUSH(VALUE_TYPE_F32, VALUE_TYPE_F64);
                break;

            case WASM_OP_I32_REINTERPRET_F32:
                POP_AND_PUSH(VALUE_TYPE_F32, VALUE_TYPE_I32);
                break;

            case WASM_OP_I64_REINTERPRET_F64:
                POP_AND_PUSH(VALUE_TYPE_F64, VALUE_TYPE_I64);
                break;

            case WASM_OP_F32_REINTERPRET_I32:
                POP_AND_PUSH(VALUE_TYPE_I32, VALUE_TYPE_F32);
                break;

            case WASM_OP_F64_REINTERPRET_I64:
                POP_AND_PUSH(VALUE_TYPE_I64, VALUE_TYPE_F64);
                break;

            case WASM_OP_I32_EXTEND8_S:
            case WASM_OP_I32_EXTEND16_S:
                POP_AND_PUSH(VALUE_TYPE_I32, VALUE_TYPE_I32);
                break;

            case WASM_OP_I64_EXTEND8_S:
            case WASM_OP_I64_EXTEND16_S:
            case WASM_OP_I64_EXTEND32_S:
                POP_AND_PUSH(VALUE_TYPE_I64, VALUE_TYPE_I64);
                break;

#if WASM_ENABLE_GC != 0
            case WASM_OP_GC_PREFIX:
            {
                uint32 opcode1;

                pb_read_leb_uint32(p, p_end, opcode1);
#if WASM_ENABLE_FAST_INTERP != 0
                emit_byte(loader_ctx, ((uint8)opcode1));
                loader_ctx->instr.opcode1 = opcode1;
#endif

                switch (opcode1) {
                    case WASM_OP_STRUCT_NEW:
                    case WASM_OP_STRUCT_NEW_DEFAULT:
                    {
                        pb_read_leb_uint32(p, p_end, type_idx);
                        if (!check_type_index(module, module->type_count,
                                              type_idx, error_buf,
                                              error_buf_size)) {
                            goto fail;
                        }
                        if (module->types[type_idx]->type_flag
                            != WASM_TYPE_STRUCT) {
                            set_error_buf(error_buf, error_buf_size,
                                          "unknown struct type");
                            goto fail;
                        }
                        if (opcode1 == WASM_OP_STRUCT_NEW_DEFAULT
                            && !check_struct_defaultable(
                                (WASMStructType *)module->types[type_idx],
                                error_buf, error_buf_size)) {
                            goto fail;
                        }
#if WASM_HAS_WIDE_OPCODES != 0
                        if (opcode1 == WASM_OP_STRUCT_NEW) {
                            WASMRttType *rtt_type = NULL;

                            if (!VALIDATE_ONLY(loader_ctx)
                                && !(rtt_type = wasm_rtt_type_new(
                                         module->types[type_idx], type_idx,
                                         module->rtt_types, module->type_count,
                                         &module->rtt_type_lock))) {
                                set_error_buf(error_buf, error_buf_size,
                                              "create rtt type failed");
                                goto fail;
                            }
                            replace_gc_prefix(loader_ctx, EXT_OP_STRUCT_NEW);
                            wasm_loader_emit_ptr(loader_ctx, rtt_type);
                        }
                        else
#endif
                        {
#if WASM_ENABLE_FAST_INTERP != 0
                            emit_uint32(loader_ctx, type_idx);
#endif
                        }

                        if (opcode1 == WASM_OP_STRUCT_NEW) {
                            int32 j, k;
                            uint8 value_type;
                            WASMStructType *struct_type =
                                (WASMStructType *)module->types[type_idx];

                            k = struct_type->ref_type_map_count - 1;
                            for (j = struct_type->field_count - 1; j >= 0;
                                 j--) {
                                value_type = struct_type->fields[j].field_type;
                                if (wasm_is_type_reftype(value_type)) {
                                    if (wasm_is_type_multi_byte_type(
                                            value_type)) {
                                        wasm_ref_type =
                                            *struct_type->ref_type_maps[k]
                                                 .ref_type;
                                        k--;
                                    }
                                    POP_REF(value_type);
                                }
                                else {
                                    switch (value_type) {
                                        case VALUE_TYPE_I32:
                                        case PACKED_TYPE_I8:
                                        case PACKED_TYPE_I16:
                                            POP_I32();
                                            break;
                                        case VALUE_TYPE_I64:
                                            POP_I64();
                                            break;
                                        case VALUE_TYPE_F32:
                                            POP_F32();
                                            break;
                                        case VALUE_TYPE_F64:
                                            POP_F64();
                                            break;
#if WASM_ENABLE_SIMD != 0
                                        case VALUE_TYPE_V128:
                                            POP_V128();
                                            break;
#endif
                                        default:
                                            set_error_buf(error_buf,
                                                          error_buf_size,
                                                          "unknown type");
                                            goto fail;
                                    }
                                }
                            }
                        }

                        /* PUSH struct obj, (ref $t) */
                        wasm_set_refheaptype_typeidx(
                            &wasm_ref_type.ref_ht_typeidx, false, type_idx);
                        PUSH_REF(wasm_ref_type.ref_type);
                        break;
                    }

                    case WASM_OP_STRUCT_GET:
                    case WASM_OP_STRUCT_GET_S:
                    case WASM_OP_STRUCT_GET_U:
                    case WASM_OP_STRUCT_SET:
                    {
                        WASMStructType *struct_type;
                        WASMRefType *ref_type = NULL;
                        uint32 field_idx;
                        uint8 field_type;

                        pb_read_leb_uint32(p, p_end, type_idx);
                        if (!check_type_index(module, module->type_count,
                                              type_idx, error_buf,
                                              error_buf_size)) {
                            goto fail;
                        }
                        if (module->types[type_idx]->type_flag
                            != WASM_TYPE_STRUCT) {
                            set_error_buf(error_buf, error_buf_size,
                                          "unknown struct type");
                            goto fail;
                        }
                        struct_type = (WASMStructType *)module->types[type_idx];

                        pb_read_leb_uint32(p, p_end, field_idx);
                        if (field_idx >= struct_type->field_count) {
                            set_error_buf(error_buf, error_buf_size,
                                          "unknown struct field");
                            goto fail;
                        }

                        if (opcode1 == WASM_OP_STRUCT_SET
                            && !(struct_type->fields[field_idx].field_flags
                                 & 1)) {
                            set_error_buf(error_buf, error_buf_size,
                                          "field is immutable");
                            goto fail;
                        }

                        field_type = struct_type->fields[field_idx].field_type;
                        /* get is for the fields that are not packed, and
                           get_s and get_u for the ones that are */
                        if (is_packed_type(field_type)
                                ? opcode1 == WASM_OP_STRUCT_GET
                                : opcode1 == WASM_OP_STRUCT_GET_S
                                      || opcode1 == WASM_OP_STRUCT_GET_U) {
                            set_error_buf(error_buf, error_buf_size,
                                          "type mismatch");
                            goto fail;
                        }
#if WASM_ENABLE_FAST_INTERP != 0
                        /* in place of the prefix: the opcode for the kind of
                           field, then the field's offset in the object */
                        replace_gc_prefix(loader_ctx, struct_access_opcode(
                                                          opcode1, field_type));
                        emit_uint32(
                            loader_ctx,
                            struct_type->fields[field_idx].field_offset);
#endif
                        if (is_packed_type(field_type))
                            field_type = VALUE_TYPE_I32;
                        if (wasm_is_type_multi_byte_type(field_type)) {
                            ref_type = wasm_reftype_map_find(
                                struct_type->ref_type_maps,
                                struct_type->ref_type_map_count, field_idx);
                            bh_assert(ref_type);
                        }
                        if (opcode1 == WASM_OP_STRUCT_SET) {
                            /* POP field */
                            if (wasm_is_type_multi_byte_type(field_type)) {
                                wasm_ref_type = *ref_type;
                            }
                            POP_REF(field_type);
                            /* POP struct obj, (ref null $t) */
                            wasm_set_refheaptype_typeidx(
                                &wasm_ref_type.ref_ht_typeidx, true, type_idx);
                            POP_REF(wasm_ref_type.ref_type);
                        }
                        else {
                            /* POP struct obj, (ref null $t) */
                            wasm_set_refheaptype_typeidx(
                                &wasm_ref_type.ref_ht_typeidx, true, type_idx);
                            POP_REF(wasm_ref_type.ref_type);
                            /* PUSH field */
                            SET_PUSHED_REF_TYPE(field_type, ref_type);
                            PUSH_REF(field_type);
                        }
                        break;
                    }

                    case WASM_OP_ARRAY_NEW:
                    case WASM_OP_ARRAY_NEW_DEFAULT:
                    case WASM_OP_ARRAY_NEW_FIXED:
                    case WASM_OP_ARRAY_NEW_DATA:
                    case WASM_OP_ARRAY_NEW_ELEM:
                    {
                        WASMArrayType *array_type;
                        uint8 elem_type;
                        uint32 u32 = 0;

                        pb_read_leb_uint32(p, p_end, type_idx);
#if WASM_ENABLE_FAST_INTERP != 0
                        emit_uint32(loader_ctx, type_idx);
#endif
                        if (opcode1 == WASM_OP_ARRAY_NEW_FIXED
                            || opcode1 == WASM_OP_ARRAY_NEW_DATA
                            || opcode1 == WASM_OP_ARRAY_NEW_ELEM) {
                            pb_read_leb_uint32(p, p_end, u32);
#if WASM_ENABLE_FAST_INTERP != 0
                            emit_uint32(loader_ctx, u32);
#endif
                        }

                        if (!check_array_type(module, type_idx, error_buf,
                                              error_buf_size)) {
                            goto fail;
                        }

                        if (opcode1 != WASM_OP_ARRAY_NEW_FIXED) {
                            /* length */
                            POP_I32();
                        }

                        array_type = (WASMArrayType *)module->types[type_idx];
                        elem_type = array_type->elem_type;

                        if (opcode1 == WASM_OP_ARRAY_NEW
                            || opcode1 == WASM_OP_ARRAY_NEW_FIXED) {
                            if (wasm_is_type_multi_byte_type(elem_type)) {
                                wasm_ref_type = *array_type->elem_ref_type;
                            }
                            if (is_packed_type(elem_type)) {
                                elem_type = VALUE_TYPE_I32;
                            }

                            if (opcode1 == WASM_OP_ARRAY_NEW_FIXED) {
                                BranchBlock *cur_block =
                                    loader_ctx->frame_csp - 1;
                                uint32 N = u32;

                                for (i = 0; i < N; i++) {
                                    /* In dead code with no operand left, no
                                       pop fails, and N may be anything */
                                    if (cur_block->is_stack_polymorphic
                                        && loader_ctx->stack_cell_num
                                               == cur_block->stack_cell_num)
                                        break;
                                    if (wasm_is_type_multi_byte_type(
                                            elem_type)) {
                                        wasm_ref_type =
                                            *array_type->elem_ref_type;
                                    }
                                    POP_REF(elem_type);
                                }
                            }
                            else
                                POP_REF(elem_type);
                        }
                        else if (opcode1 == WASM_OP_ARRAY_NEW_DEFAULT) {
                            if (!check_array_defaultable(array_type, error_buf,
                                                         error_buf_size)) {
                                goto fail;
                            }
                        }
                        else if (opcode1 == WASM_OP_ARRAY_NEW_DATA) {
                            /* offset of data segment */
                            POP_I32();

                            if (u32 >= module->data_seg_count) {
                                set_error_buf(error_buf, error_buf_size,
                                              "unknown data segment");
                                goto fail;
                            }
#if WASM_ENABLE_BULK_MEMORY != 0
                            if (module->data_seg_count1 == 0)
                                goto fail_data_cnt_sec_require;
#endif

                            if (wasm_is_type_reftype(elem_type)) {
                                set_error_buf(error_buf, error_buf_size,
                                              "array elem type mismatch");
                                goto fail;
                            }
                        }
                        else if (opcode1 == WASM_OP_ARRAY_NEW_ELEM) {
                            WASMTableSeg *table_seg;

                            /* offset of element segment */
                            POP_I32();

                            if (u32 >= module->table_seg_count) {
                                set_error_buf(error_buf, error_buf_size,
                                              "unknown element segment");
                                goto fail;
                            }
                            table_seg = module->table_segments + u32;
                            if (!wasm_reftype_is_subtype_of(
                                    table_seg->elem_type,
                                    table_seg->elem_ref_type, elem_type,
                                    array_type->elem_ref_type, module->types,
                                    module->type_count)) {
                                set_error_buf(error_buf, error_buf_size,
                                              "array elem type mismatch");
                                goto fail;
                            }
                        }

                        /* PUSH array obj, (ref $t) */
                        wasm_set_refheaptype_typeidx(
                            &wasm_ref_type.ref_ht_typeidx, false, type_idx);
                        PUSH_REF(wasm_ref_type.ref_type);
                        break;
                    }

                    case WASM_OP_ARRAY_GET:
                    case WASM_OP_ARRAY_GET_S:
                    case WASM_OP_ARRAY_GET_U:
                    case WASM_OP_ARRAY_SET:
                    {
                        uint8 elem_type;
                        WASMArrayType *array_type;
                        WASMRefType *ref_type = NULL;

                        /* the interpreter reads the element's size from the
                           array, so the type index is not emitted */
                        pb_read_leb_uint32(p, p_end, type_idx);
                        if (!check_array_type(module, type_idx, error_buf,
                                              error_buf_size)) {
                            goto fail;
                        }
                        array_type = (WASMArrayType *)module->types[type_idx];
#if WASM_HAS_WIDE_OPCODES != 0
                        replace_gc_prefix(loader_ctx,
                                          array_access_opcode(
                                              opcode1, array_type->elem_type));
#endif

                        if (opcode1 == WASM_OP_ARRAY_SET
                            && !(array_type->elem_flags & 1)) {
                            set_error_buf(error_buf, error_buf_size,
                                          "array is immutable");
                            goto fail;
                        }

                        elem_type = array_type->elem_type;
                        if (is_packed_type(elem_type)
                                ? opcode1 == WASM_OP_ARRAY_GET
                                : opcode1 == WASM_OP_ARRAY_GET_S
                                      || opcode1 == WASM_OP_ARRAY_GET_U) {
                            set_error_buf(error_buf, error_buf_size,
                                          "type mismatch");
                            goto fail;
                        }
                        if (is_packed_type(elem_type))
                            elem_type = VALUE_TYPE_I32;
                        ref_type = array_type->elem_ref_type;

                        if (opcode1 == WASM_OP_ARRAY_SET) {
                            /* POP elem to set */
                            if (wasm_is_type_multi_byte_type(elem_type)) {
                                wasm_ref_type = *ref_type;
                            }
                            POP_REF(elem_type);
                        }
                        /* elem idx */
                        POP_I32();
                        /* POP array obj, (ref null $t) */
                        wasm_set_refheaptype_typeidx(
                            &wasm_ref_type.ref_ht_typeidx, true, type_idx);
                        POP_REF(wasm_ref_type.ref_type);
                        if (opcode1 != WASM_OP_ARRAY_SET) {
                            /* PUSH elem */
                            SET_PUSHED_REF_TYPE(elem_type, ref_type);
                            PUSH_REF(elem_type);
                        }
                        break;
                    }

                    case WASM_OP_ARRAY_LEN:
                    {
#if WASM_ENABLE_FAST_INTERP != 0
                        replace_gc_prefix(loader_ctx, EXT_OP_ARRAY_LEN);
#endif
                        POP_REF(REF_TYPE_ARRAYREF);
                        /* length */
                        PUSH_I32();
                        break;
                    }

                    case WASM_OP_ARRAY_FILL:
                    {
                        WASMArrayType *array_type;
                        uint8 elem_type;
                        /* typeidx */
                        pb_read_leb_uint32(p, p_end, type_idx);
#if WASM_ENABLE_FAST_INTERP != 0
                        emit_uint32(loader_ctx, type_idx);
#endif
                        if (!check_array_type(module, type_idx, error_buf,
                                              error_buf_size)) {
                            goto fail;
                        }

                        array_type = (WASMArrayType *)module->types[type_idx];
                        if (!(array_type->elem_flags & 1)) {
                            set_error_buf(error_buf, error_buf_size,
                                          "array is immutable");
                            goto fail;
                        }

                        elem_type = array_type->elem_type;
                        if (is_packed_type(elem_type)) {
                            elem_type = VALUE_TYPE_I32;
                        }

                        POP_I32(); /* length */
#if WASM_ENABLE_FAST_INTERP != 0
                        POP_OFFSET_TYPE(elem_type);
#endif
                        if (wasm_is_type_multi_byte_type(elem_type)) {
                            wasm_ref_type = *array_type->elem_ref_type;
                        }
                        POP_TYPE(elem_type);
                        POP_I32(); /* start */
                        /* POP array obj, (ref null $t) */
                        wasm_set_refheaptype_typeidx(
                            &wasm_ref_type.ref_ht_typeidx, true, type_idx);
                        POP_REF(wasm_ref_type.ref_type);

                        break;
                    }

                    case WASM_OP_ARRAY_COPY:
                    {
                        uint32 src_type_idx;
                        uint8 src_elem_type, dst_elem_type;
                        WASMRefType src_ref_type = { 0 },
                                    *src_elem_ref_type = NULL;
                        WASMRefType dst_ref_type = { 0 },
                                    *dst_elem_ref_type = NULL;
                        WASMArrayType *array_type;

                        /* typeidx1 */
                        pb_read_leb_uint32(p, p_end, type_idx);
#if WASM_ENABLE_FAST_INTERP != 0
                        emit_uint32(loader_ctx, type_idx);
#endif
                        /* typeidx2 */
                        pb_read_leb_uint32(p, p_end, src_type_idx);
#if WASM_ENABLE_FAST_INTERP != 0
                        emit_uint32(loader_ctx, src_type_idx);
#endif
                        if (!check_array_type(module, type_idx, error_buf,
                                              error_buf_size)) {
                            goto fail;
                        }

                        if (!check_array_type(module, src_type_idx, error_buf,
                                              error_buf_size)) {
                            goto fail;
                        }

                        POP_I32();
                        POP_I32();
                        /* POP array obj, (ref null $t) */
                        wasm_set_refheaptype_typeidx(
                            &wasm_ref_type.ref_ht_typeidx, true, src_type_idx);
                        POP_REF(wasm_ref_type.ref_type);
                        bh_memcpy_s(&src_ref_type, (uint32)sizeof(WASMRefType),
                                    &wasm_ref_type,
                                    wasm_reftype_struct_size(&wasm_ref_type));
                        POP_I32();
                        /* POP array obj, (ref null $t) */
                        wasm_set_refheaptype_typeidx(
                            &wasm_ref_type.ref_ht_typeidx, true, type_idx);
                        POP_REF(wasm_ref_type.ref_type);
                        bh_memcpy_s(&dst_ref_type, (uint32)sizeof(WASMRefType),
                                    &wasm_ref_type,
                                    wasm_reftype_struct_size(&wasm_ref_type));

                        array_type = (WASMArrayType *)module->types[type_idx];
                        if (!(array_type->elem_flags & 1)) {
                            set_error_buf(error_buf, error_buf_size,
                                          "destination array is immutable");
                            goto fail;
                        }

                        dst_elem_type = array_type->elem_type;
                        if (wasm_is_type_multi_byte_type(dst_elem_type)) {
                            dst_elem_ref_type = array_type->elem_ref_type;
                        }

                        array_type =
                            (WASMArrayType *)module->types[src_type_idx];
                        src_elem_type = array_type->elem_type;
                        if (wasm_is_type_multi_byte_type(src_elem_type)) {
                            src_elem_ref_type = array_type->elem_ref_type;
                        }

                        if (!wasm_reftype_is_subtype_of(
                                src_elem_type, src_elem_ref_type, dst_elem_type,
                                dst_elem_ref_type, module->types,
                                module->type_count)) {
                            set_error_buf(error_buf, error_buf_size,
                                          "array types do not match");
                            goto fail;
                        }

                        break;
                    }

                    case WASM_OP_ARRAY_INIT_DATA:
                    case WASM_OP_ARRAY_INIT_ELEM:
                    {
                        WASMArrayType *array_type;
                        uint8 elem_type;
                        uint32 seg_idx;

                        /* typeidx */
                        pb_read_leb_uint32(p, p_end, type_idx);
#if WASM_ENABLE_FAST_INTERP != 0
                        emit_uint32(loader_ctx, type_idx);
#endif
                        /* dataidx/elemidx */
                        pb_read_leb_uint32(p, p_end, seg_idx);
#if WASM_ENABLE_FAST_INTERP != 0
                        emit_uint32(loader_ctx, seg_idx);
#endif
                        if (!check_array_type(module, type_idx, error_buf,
                                              error_buf_size)) {
                            goto fail;
                        }

                        array_type = (WASMArrayType *)module->types[type_idx];
                        if (!(array_type->elem_flags & 1)) {
                            set_error_buf(error_buf, error_buf_size,
                                          "array is immutable");
                            goto fail;
                        }
                        elem_type = array_type->elem_type;

                        if (opcode1 == WASM_OP_ARRAY_INIT_DATA) {
                            if (seg_idx >= module->data_seg_count) {
                                set_error_buf(error_buf, error_buf_size,
                                              "unknown data segment");
                                goto fail;
                            }
#if WASM_ENABLE_BULK_MEMORY != 0
                            if (module->data_seg_count1 == 0)
                                goto fail_data_cnt_sec_require;
#endif
                            /* a data segment is bytes, and only a numeric or
                               vector element can be read back out of them */
                            if (wasm_is_type_reftype(elem_type)) {
                                set_error_buf(
                                    error_buf, error_buf_size,
                                    "array type is not numeric or vector");
                                goto fail;
                            }
                        }
                        else {
                            WASMTableSeg *table_seg;

                            if (seg_idx >= module->table_seg_count) {
                                set_error_buf(error_buf, error_buf_size,
                                              "unknown element segment");
                                goto fail;
                            }
                            table_seg = module->table_segments + seg_idx;
                            if (!wasm_reftype_is_subtype_of(
                                    table_seg->elem_type,
                                    table_seg->elem_ref_type, elem_type,
                                    array_type->elem_ref_type, module->types,
                                    module->type_count)) {
                                set_error_buf(error_buf, error_buf_size,
                                              "type mismatch");
                                goto fail;
                            }
                        }

                        POP_I32(); /* length */
                        POP_I32(); /* offset into the segment */
                        POP_I32(); /* offset into the array */
                        /* POP array obj, (ref null $t) */
                        wasm_set_refheaptype_typeidx(
                            &wasm_ref_type.ref_ht_typeidx, true, type_idx);
                        POP_REF(wasm_ref_type.ref_type);
                        break;
                    }

                    case WASM_OP_REF_I31:
                    {
#if WASM_HAS_WIDE_OPCODES != 0
                        replace_gc_prefix(loader_ctx, EXT_OP_REF_I31);
#endif
                        POP_I32();
                        wasm_set_refheaptype_common(
                            &wasm_ref_type.ref_ht_common, false, HEAP_TYPE_I31);
                        PUSH_REF(wasm_ref_type.ref_type);
                        break;
                    }

                    case WASM_OP_I31_GET_S:
                    case WASM_OP_I31_GET_U:
                    {
#if WASM_HAS_WIDE_OPCODES != 0
                        replace_gc_prefix(loader_ctx,
                                          opcode1 == WASM_OP_I31_GET_S
                                              ? EXT_OP_I31_GET_S
                                              : EXT_OP_I31_GET_U);
#endif
                        POP_REF(REF_TYPE_I31REF);
                        PUSH_I32();
                        break;
                    }

                    case WASM_OP_REF_TEST:
                    case WASM_OP_REF_CAST:
                    case WASM_OP_REF_TEST_NULLABLE:
                    case WASM_OP_REF_CAST_NULLABLE:
                    {
                        uint8 type;
#if WASM_ENABLE_FAST_INTERP != 0
                        uint32 label = WASM_OP_GC_PREFIX;
#endif

                        pb_read_leb_int32(p, p_end, heap_type);
                        if (heap_type >= 0) {
                            if (!check_type_index(module, module->type_count,
                                                  heap_type, error_buf,
                                                  error_buf_size)) {
                                goto fail;
                            }
                        }
                        else {
                            if (!wasm_is_valid_heap_type(heap_type)) {
                                set_error_buf(error_buf, error_buf_size,
                                              "unknown type");
                                goto fail;
                            }
                        }
#if WASM_HAS_WIDE_OPCODES != 0
                        label = ref_test_opcode(opcode1, heap_type);
                        replace_gc_prefix(loader_ctx, label);
                        /* i31 needs no type */
                        if (heap_type >= 0)
                            wasm_loader_emit_ptr(loader_ctx,
                                                 module->types[heap_type]);
#endif
#if WASM_ENABLE_FAST_INTERP != 0
                        if (label == WASM_OP_GC_PREFIX)
                            emit_uint32(loader_ctx, (uint32)heap_type);
#endif
                        if (!wasm_loader_pop_heap_obj(loader_ctx, &type,
                                                      &wasm_ref_type, error_buf,
                                                      error_buf_size)) {
                            goto fail;
                        }
                        /* a reference is only tested against the types of
                           its hierarchy */
                        if (type != VALUE_TYPE_ANY_REF
                            && !wasm_reftype_is_subtype_of(
                                type, &wasm_ref_type,
                                (uint8)(0x80
                                        + get_top_heap_type(module, heap_type)),
                                NULL, module->types, module->type_count)) {
                            set_error_buf(error_buf, error_buf_size,
                                          "type mismatch");
                            goto fail;
                        }
                        if (opcode1 == WASM_OP_REF_TEST
                            || opcode1 == WASM_OP_REF_TEST_NULLABLE)
                            PUSH_I32();
                        else {
                            bool nullable =
                                (opcode1 == WASM_OP_REF_CAST_NULLABLE) ? true
                                                                       : false;
                            if (heap_type >= 0 || !nullable) {
                                wasm_set_refheaptype_typeidx(
                                    &wasm_ref_type.ref_ht_typeidx, nullable,
                                    heap_type);
                                PUSH_REF(wasm_ref_type.ref_type);
                            }
                            else {
                                PUSH_REF((uint8)((int32)0x80 + heap_type));
                            }
                        }
                        break;
                    }

                    case WASM_OP_BR_ON_CAST:
                    case WASM_OP_BR_ON_CAST_FAIL:
                    {
                        WASMRefType ref_type1 = { 0 }, ref_type2 = { 0 },
                                    ref_type_diff = { 0 };
                        WASMRefType *ref_type_top = NULL;
                        /* the type of the value if it branches, and if not */
                        bool on_cast = opcode1 == WASM_OP_BR_ON_CAST;
                        WASMRefType *taken =
                            on_cast ? &ref_type2 : &ref_type_diff;
                        WASMRefType *left =
                            on_cast ? &ref_type_diff : &ref_type2;
                        uint8 type_tmp, castflags;
                        uint32 depth;
                        int32 heap_type_dst;
                        bool src_nullable, dst_nullable;

                        CHECK_BUF(p, p_end, 1);
                        castflags = read_uint8(p);
                        p_org = p;
                        pb_read_leb_uint32(p, p_end, depth);
                        pb_read_leb_int32(p, p_end, heap_type);
                        pb_read_leb_int32(p, p_end, heap_type_dst);
                        (void)depth;

                        /*
                         * castflags should be 0~3:
                         *  0: (non-null, non-null)
                         *  1: (null, non-null)
                         *  2: (non-null, null)
                         *  3: (null, null)
                         */
                        if (castflags > 3) {
                            set_error_buf(error_buf, error_buf_size,
                                          "invalid castflags");
                            goto fail;
                        }
                        src_nullable =
                            (castflags == 1) || (castflags == 3) ? true : false;
                        dst_nullable =
                            (castflags == 2) || (castflags == 3) ? true : false;

                        /* The reference type rt1 must be valid */
                        if (!init_ref_type(module, &ref_type1, src_nullable,
                                           heap_type, error_buf,
                                           error_buf_size)) {
                            goto fail;
                        }

                        /* The reference type rt2 must be valid. */
                        if (!init_ref_type(module, &ref_type2, dst_nullable,
                                           heap_type_dst, error_buf,
                                           error_buf_size)) {
                            goto fail;
                        }

#if WASM_ENABLE_FAST_INTERP != 0
#if WASM_HAS_WIDE_OPCODES != 0
                        if (heap_type_dst >= 0) {
                            replace_gc_prefix(loader_ctx,
                                              on_cast ? EXT_OP_BR_ON_CAST
                                                      : EXT_OP_BR_ON_CAST_FAIL);
                            wasm_loader_emit_ptr(loader_ctx,
                                                 module->types[heap_type_dst]);
                        }
                        else
#endif
                            emit_uint32(loader_ctx, (uint32)heap_type_dst);
                        emit_byte(loader_ctx, dst_nullable);
#endif

                        calculate_reftype_diff(&ref_type_diff, &ref_type1,
                                               &ref_type2);

                        /* The reference type rt2 must match rt1. */
                        if (!wasm_reftype_is_subtype_of(
                                ref_type2.ref_type, &ref_type2,
                                ref_type1.ref_type, &ref_type1, module->types,
                                module->type_count)) {
                            set_error_buf(error_buf, error_buf_size,
                                          "type mismatch");
                            goto fail;
                        }

                        /* The operand must match rt1 */
                        wasm_ref_type = ref_type1;
                        POP_REF(ref_type1.ref_type);

                        p = p_org;
                        /* What the branch takes must match rt' */
                        wasm_ref_type = *taken;
                        PUSH_REF(taken->ref_type);
                        if (!(frame_csp_tmp = check_branch_block(
                                  loader_ctx, &p, p_end, opcode, error_buf,
                                  error_buf_size))
                            || !check_label_takes_ref(frame_csp_tmp, error_buf,
                                                      error_buf_size)) {
                            goto fail;
                        }
                        /* Ignore heap_types */
                        skip_leb_uint32(p, p_end);
                        skip_leb_uint32(p, p_end);

                        /* Change the stack top to the type it has past the
                           branch. The value stays in the cell the code
                           copies it to, so no offset is popped or pushed.
                           In dead code the top has the type of the label. */
                        if (!wasm_loader_get_frame_ref_top(
                                loader_ctx, &type_tmp, &ref_type_top, error_buf,
                                error_buf_size)) {
                            goto fail;
                        }
                        if (wasm_is_type_multi_byte_type(type_tmp))
                            wasm_ref_type = *ref_type_top;
                        POP_TYPE(type_tmp);
                        wasm_ref_type = *left;
                        PUSH_TYPE(left->ref_type);
                        break;
                    }

                    case WASM_OP_ANY_CONVERT_EXTERN:
                    case WASM_OP_EXTERN_CONVERT_ANY:
                    {
                        bool to_any = opcode1 == WASM_OP_ANY_CONVERT_EXTERN;
                        uint8 type;

                        if (!wasm_loader_pop_heap_obj(loader_ctx, &type,
                                                      &wasm_ref_type, error_buf,
                                                      error_buf_size)) {
                            goto fail;
                        }
                        if (type != VALUE_TYPE_ANY_REF
                            && !wasm_reftype_is_subtype_of(
                                type, &wasm_ref_type,
                                to_any ? REF_TYPE_EXTERNREF : REF_TYPE_ANYREF,
                                NULL, module->types, module->type_count)) {
                            set_error_buf(error_buf, error_buf_size,
                                          "type mismatch");
                            goto fail;
                        }

                        /* The result is nullable if the operand is, and in
                           dead code it may be taken as either */
                        if (type == REF_TYPE_HT_NON_NULLABLE
                            || type == VALUE_TYPE_ANY_REF) {
                            type = REF_TYPE_HT_NON_NULLABLE;
                            wasm_set_refheaptype_common(
                                &wasm_ref_type.ref_ht_common, false,
                                to_any ? HEAP_TYPE_ANY : HEAP_TYPE_EXTERN);
                        }
                        else {
                            type =
                                to_any ? REF_TYPE_ANYREF : REF_TYPE_EXTERNREF;
                        }
                        PUSH_REF(type);
                        break;
                    }

#if WASM_ENABLE_STRINGREF != 0
                    case WASM_OP_STRING_NEW_UTF8:
                    case WASM_OP_STRING_NEW_WTF16:
                    case WASM_OP_STRING_NEW_LOSSY_UTF8:
                    case WASM_OP_STRING_NEW_WTF8:
                    {

                        pb_read_leb_uint32(p, p_end, memidx);
                        check_memidx_in_range(module, memidx);
#if WASM_ENABLE_FAST_INTERP != 0
                        emit_uint32(loader_ctx, (uint32)memidx);
#endif
                        POP_I32();
                        POP_I32();
                        PUSH_REF(REF_TYPE_STRINGREF);
                        break;
                    }
                    case WASM_OP_STRING_CONST:
                    {
                        uint32 contents;

                        pb_read_leb_uint32(p, p_end, contents);
                        if (contents >= module->string_literal_count) {
                            set_error_buf(error_buf, error_buf_size,
                                          "unknown string literal");
                            goto fail;
                        }
#if WASM_ENABLE_FAST_INTERP != 0
                        emit_uint32(loader_ctx, (uint32)contents);
#endif
                        PUSH_REF(REF_TYPE_STRINGREF);
                        break;
                    }
                    case WASM_OP_STRING_MEASURE_UTF8:
                    case WASM_OP_STRING_MEASURE_WTF8:
                    case WASM_OP_STRING_MEASURE_WTF16:
                    {
                        POP_STRINGREF();
                        PUSH_I32();
                        break;
                    }
                    case WASM_OP_STRING_ENCODE_UTF8:
                    case WASM_OP_STRING_ENCODE_WTF16:
                    case WASM_OP_STRING_ENCODE_LOSSY_UTF8:
                    case WASM_OP_STRING_ENCODE_WTF8:
                    {

                        pb_read_leb_uint32(p, p_end, memidx);
                        check_memidx_in_range(module, memidx);
#if WASM_ENABLE_FAST_INTERP != 0
                        emit_uint32(loader_ctx, (uint32)memidx);
#endif
                        POP_I32();
                        POP_STRINGREF();
                        PUSH_I32();
                        break;
                    }
                    case WASM_OP_STRING_CONCAT:
                    {
                        POP_STRINGREF();
                        POP_STRINGREF();
                        PUSH_REF(REF_TYPE_STRINGREF);
                        break;
                    }
                    case WASM_OP_STRING_EQ:
                    {
                        POP_STRINGREF();
                        POP_STRINGREF();
                        PUSH_I32();
                        break;
                    }
                    case WASM_OP_STRING_IS_USV_SEQUENCE:
                    {
                        POP_STRINGREF();
                        PUSH_I32();
                        break;
                    }
                    case WASM_OP_STRING_AS_WTF8:
                    {
                        POP_STRINGREF();
                        PUSH_REF(REF_TYPE_STRINGVIEWWTF8);
                        break;
                    }
                    case WASM_OP_STRINGVIEW_WTF8_ADVANCE:
                    {
                        POP_I32();
                        POP_I32();
                        POP_REF(REF_TYPE_STRINGVIEWWTF8);
                        PUSH_I32();
                        break;
                    }
                    case WASM_OP_STRINGVIEW_WTF8_ENCODE_UTF8:
                    case WASM_OP_STRINGVIEW_WTF8_ENCODE_LOSSY_UTF8:
                    case WASM_OP_STRINGVIEW_WTF8_ENCODE_WTF8:
                    {

                        pb_read_leb_uint32(p, p_end, memidx);
                        check_memidx_in_range(module, memidx);
#if WASM_ENABLE_FAST_INTERP != 0
                        emit_uint32(loader_ctx, (uint32)memidx);
#endif
                        POP_I32();
                        POP_I32();
                        POP_I32();
                        POP_REF(REF_TYPE_STRINGVIEWWTF8);
                        PUSH_I32();
                        PUSH_I32();
                        break;
                    }
                    case WASM_OP_STRINGVIEW_WTF8_SLICE:
                    {
                        POP_I32();
                        POP_I32();
                        POP_REF(REF_TYPE_STRINGVIEWWTF8);
                        PUSH_REF(REF_TYPE_STRINGREF);
                        break;
                    }
                    case WASM_OP_STRING_AS_WTF16:
                    {
                        POP_STRINGREF();
                        PUSH_REF(REF_TYPE_STRINGVIEWWTF16);
                        break;
                    }
                    case WASM_OP_STRINGVIEW_WTF16_LENGTH:
                    {
                        POP_REF(REF_TYPE_STRINGVIEWWTF16);
                        PUSH_I32();
                        break;
                    }
                    case WASM_OP_STRINGVIEW_WTF16_GET_CODEUNIT:
                    {
                        POP_I32();
                        POP_REF(REF_TYPE_STRINGVIEWWTF16);
                        PUSH_I32();
                        break;
                    }
                    case WASM_OP_STRINGVIEW_WTF16_ENCODE:
                    {

                        pb_read_leb_uint32(p, p_end, memidx);
                        check_memidx_in_range(module, memidx);
#if WASM_ENABLE_FAST_INTERP != 0
                        emit_uint32(loader_ctx, (uint32)memidx);
#endif
                        POP_I32();
                        POP_I32();
                        POP_I32();
                        POP_REF(REF_TYPE_STRINGVIEWWTF16);
                        PUSH_I32();
                        break;
                    }
                    case WASM_OP_STRINGVIEW_WTF16_SLICE:
                    {
                        POP_I32();
                        POP_I32();
                        POP_REF(REF_TYPE_STRINGVIEWWTF16);
                        PUSH_REF(REF_TYPE_STRINGREF);
                        break;
                    }
                    case WASM_OP_STRING_AS_ITER:
                    {
                        POP_STRINGREF();
                        PUSH_REF(REF_TYPE_STRINGVIEWITER);
                        break;
                    }
                    case WASM_OP_STRINGVIEW_ITER_NEXT:
                    {
                        POP_REF(REF_TYPE_STRINGVIEWITER);
                        PUSH_I32();
                        break;
                    }
                    case WASM_OP_STRINGVIEW_ITER_ADVANCE:
                    case WASM_OP_STRINGVIEW_ITER_REWIND:
                    {
                        POP_I32();
                        POP_REF(REF_TYPE_STRINGVIEWITER);
                        PUSH_I32();
                        break;
                    }
                    case WASM_OP_STRINGVIEW_ITER_SLICE:
                    {
                        POP_I32();
                        POP_REF(REF_TYPE_STRINGVIEWITER);
                        PUSH_REF(REF_TYPE_STRINGREF);
                        break;
                    }
                    case WASM_OP_STRING_NEW_UTF8_ARRAY:
                    case WASM_OP_STRING_NEW_WTF16_ARRAY:
                    case WASM_OP_STRING_NEW_LOSSY_UTF8_ARRAY:
                    case WASM_OP_STRING_NEW_WTF8_ARRAY:
                    {
                        POP_I32();
                        POP_I32();
                        POP_REF(REF_TYPE_ARRAYREF);
                        PUSH_REF(REF_TYPE_STRINGREF);
                        break;
                    }
                    case WASM_OP_STRING_ENCODE_UTF8_ARRAY:
                    case WASM_OP_STRING_ENCODE_WTF16_ARRAY:
                    case WASM_OP_STRING_ENCODE_LOSSY_UTF8_ARRAY:
                    case WASM_OP_STRING_ENCODE_WTF8_ARRAY:
                    {
                        POP_I32();
                        POP_REF(REF_TYPE_ARRAYREF);
                        POP_STRINGREF();
                        PUSH_I32();
                        break;
                    }
#endif /* end of WASM_ENABLE_STRINGREF != 0 */
                    default:
                        set_error_buf_v(error_buf, error_buf_size,
                                        "%s %02x %02x", "unsupported opcode",
                                        0xfb, opcode1);
                        goto fail;
                }
                break;
            }
#endif /* end of WASM_ENABLE_GC != 0 */

            case WASM_OP_MISC_PREFIX:
            {
                uint32 opcode1;

                pb_read_leb_uint32(p, p_end, opcode1);
#if WASM_ENABLE_FAST_INTERP != 0
                emit_byte(loader_ctx, ((uint8)opcode1));
#endif
                switch (opcode1) {
                    case WASM_OP_I32_TRUNC_SAT_S_F32:
                    case WASM_OP_I32_TRUNC_SAT_U_F32:
                        POP_AND_PUSH(VALUE_TYPE_F32, VALUE_TYPE_I32);
                        break;
                    case WASM_OP_I32_TRUNC_SAT_S_F64:
                    case WASM_OP_I32_TRUNC_SAT_U_F64:
                        POP_AND_PUSH(VALUE_TYPE_F64, VALUE_TYPE_I32);
                        break;
                    case WASM_OP_I64_TRUNC_SAT_S_F32:
                    case WASM_OP_I64_TRUNC_SAT_U_F32:
                        POP_AND_PUSH(VALUE_TYPE_F32, VALUE_TYPE_I64);
                        break;
                    case WASM_OP_I64_TRUNC_SAT_S_F64:
                    case WASM_OP_I64_TRUNC_SAT_U_F64:
                        POP_AND_PUSH(VALUE_TYPE_F64, VALUE_TYPE_I64);
                        break;
#if WASM_ENABLE_BULK_MEMORY != 0
                    case WASM_OP_MEMORY_INIT:
                    {
                        pb_read_leb_uint32(p, p_end, data_seg_idx);
                        if (module->import_memory_count == 0
                            && module->memory_count == 0) {
                            set_error_buf(error_buf, error_buf_size,
                                          "unknown memory 0");
                            goto fail;
                        }

                        read_leb_memidx(p, p_end, memidx);
#if WASM_ENABLE_FAST_INTERP != 0
                        SET_MEMORY_BEFORE_PREFIXED(memidx, opcode, opcode1);
                        emit_uint32(loader_ctx, data_seg_idx);
#endif

                        if (data_seg_idx >= module->data_seg_count) {
                            set_error_buf_v(error_buf, error_buf_size,
                                            "unknown data segment %d",
                                            data_seg_idx);
                            goto fail;
                        }

                        if (module->data_seg_count1 == 0)
                            goto fail_data_cnt_sec_require;

                        POP_I32();
                        POP_I32();
                        POP_MEM_OFFSET();
                        SET_MEMORY_AFTER();
                        break;
                    }
                    case WASM_OP_DATA_DROP:
                    {
                        pb_read_leb_uint32(p, p_end, data_seg_idx);
#if WASM_ENABLE_FAST_INTERP != 0
                        emit_uint32(loader_ctx, data_seg_idx);
#endif
                        if (data_seg_idx >= module->data_seg_count) {
                            set_error_buf(error_buf, error_buf_size,
                                          "unknown data segment");
                            goto fail;
                        }

                        if (module->data_seg_count1 == 0)
                            goto fail_data_cnt_sec_require;

                        break;
                    }
                    fail_data_cnt_sec_require:
                        set_error_buf(error_buf, error_buf_size,
                                      "data count section required");
                        goto fail;
#endif /* WASM_ENABLE_BULK_MEMORY */
#if WASM_ENABLE_BULK_MEMORY_OPT != 0
                    case WASM_OP_MEMORY_COPY:
                    {
                        CHECK_BUF(p, p_end, sizeof(int16));
                        /* check both dst and src memory index */
                        read_leb_memidx(p, p_end, memidx);
                        EMIT_MEMIDX(memidx);
                        read_leb_memidx(p, p_end, memidx);
                        EMIT_MEMIDX(memidx);

                        if (module->import_memory_count == 0
                            && module->memory_count == 0) {
                            set_error_buf(error_buf, error_buf_size,
                                          "unknown memory 0");
                            goto fail;
                        }

                        POP_MEM_OFFSET();
                        POP_MEM_OFFSET();
                        POP_MEM_OFFSET();
                        break;
                    }
                    case WASM_OP_MEMORY_FILL:
                    {
                        read_leb_memidx(p, p_end, memidx);
                        if (module->import_memory_count == 0
                            && module->memory_count == 0) {
                            set_error_buf(error_buf, error_buf_size,
                                          "unknown memory 0");
                            goto fail;
                        }
                        SET_MEMORY_BEFORE_PREFIXED(memidx, opcode, opcode1);
                        POP_MEM_OFFSET();
                        POP_I32();
                        POP_MEM_OFFSET();
                        SET_MEMORY_AFTER();
                        break;
                    }
#endif /* WASM_ENABLE_BULK_MEMORY_OPT */
#if WASM_ENABLE_REF_TYPES != 0 || WASM_ENABLE_GC != 0
                    case WASM_OP_TABLE_INIT:
                    {
                        uint8 seg_type = 0, tbl_type = 0;
#if WASM_ENABLE_GC != 0
                        WASMRefType *seg_ref_type = NULL, *tbl_ref_type = NULL;
#endif

                        pb_read_leb_uint32(p, p_end, table_seg_idx);
                        pb_read_leb_uint32(p, p_end, table_idx);

                        if (!get_table_elem_type(module, table_idx, &tbl_type,
#if WASM_ENABLE_GC != 0
                                                 (void **)&tbl_ref_type,
#else
                                                 NULL,
#endif
                                                 error_buf, error_buf_size))
                            goto fail;

                        if (!get_table_seg_elem_type(module, table_seg_idx,
                                                     &seg_type,
#if WASM_ENABLE_GC != 0
                                                     (void **)&seg_ref_type,
#else
                                                     NULL,
#endif
                                                     error_buf, error_buf_size))
                            goto fail;

#if WASM_ENABLE_GC == 0
                        if (seg_type != tbl_type) {
                            set_error_buf(error_buf, error_buf_size,
                                          "type mismatch");
                            goto fail;
                        }
#else
                        if (!wasm_reftype_is_subtype_of(
                                seg_type, seg_ref_type, tbl_type, tbl_ref_type,
                                module->types, module->type_count)) {
                            set_error_buf(error_buf, error_buf_size,
                                          "type mismatch");
                            goto fail;
                        }
#endif

#if WASM_ENABLE_FAST_INTERP != 0
                        emit_uint32(loader_ctx, table_seg_idx);
                        emit_uint32(loader_ctx, table_idx);
#endif
                        POP_I32();
                        POP_I32();
#if WASM_ENABLE_MEMORY64 != 0
                        table_elem_idx_type = is_table_64bit(module, table_idx)
                                                  ? VALUE_TYPE_I64
                                                  : VALUE_TYPE_I32;
#endif
                        POP_TBL_ELEM_IDX();

                        break;
                    }
                    case WASM_OP_ELEM_DROP:
                    {
                        pb_read_leb_uint32(p, p_end, table_seg_idx);
                        if (!get_table_seg_elem_type(module, table_seg_idx,
                                                     NULL, NULL, error_buf,
                                                     error_buf_size))
                            goto fail;
#if WASM_ENABLE_FAST_INTERP != 0
                        emit_uint32(loader_ctx, table_seg_idx);
#endif

                        break;
                    }
                    case WASM_OP_TABLE_COPY:
                    {
                        uint8 src_type, dst_type, src_tbl_idx_type,
                            dst_tbl_idx_type, min_tbl_idx_type;
#if WASM_ENABLE_GC != 0
                        WASMRefType *src_ref_type = NULL, *dst_ref_type = NULL;
#endif
                        uint32 src_tbl_idx, dst_tbl_idx;

                        pb_read_leb_uint32(p, p_end, dst_tbl_idx);
                        if (!get_table_elem_type(module, dst_tbl_idx, &dst_type,
#if WASM_ENABLE_GC != 0
                                                 (void **)&dst_ref_type,
#else
                                                 NULL,
#endif
                                                 error_buf, error_buf_size))
                            goto fail;

                        pb_read_leb_uint32(p, p_end, src_tbl_idx);
                        if (!get_table_elem_type(module, src_tbl_idx, &src_type,
#if WASM_ENABLE_GC != 0
                                                 (void **)&src_ref_type,
#else
                                                 NULL,
#endif
                                                 error_buf, error_buf_size))
                            goto fail;

#if WASM_ENABLE_GC == 0
                        if (src_type != dst_type) {
                            set_error_buf(error_buf, error_buf_size,
                                          "type mismatch");
                            goto fail;
                        }
#else
                        if (!wasm_reftype_is_subtype_of(
                                src_type, src_ref_type, dst_type, dst_ref_type,
                                module->types, module->type_count)) {
                            set_error_buf(error_buf, error_buf_size,
                                          "type mismatch");
                            goto fail;
                        }
#endif

#if WASM_ENABLE_FAST_INTERP != 0
                        emit_uint32(loader_ctx, dst_tbl_idx);
                        emit_uint32(loader_ctx, src_tbl_idx);
#endif

#if WASM_ENABLE_MEMORY64 != 0
                        src_tbl_idx_type = is_table_64bit(module, src_tbl_idx)
                                               ? VALUE_TYPE_I64
                                               : VALUE_TYPE_I32;
                        dst_tbl_idx_type = is_table_64bit(module, dst_tbl_idx)
                                               ? VALUE_TYPE_I64
                                               : VALUE_TYPE_I32;
                        min_tbl_idx_type =
                            (src_tbl_idx_type == VALUE_TYPE_I32
                             || dst_tbl_idx_type == VALUE_TYPE_I32)
                                ? VALUE_TYPE_I32
                                : VALUE_TYPE_I64;
#else
                        src_tbl_idx_type = VALUE_TYPE_I32;
                        dst_tbl_idx_type = VALUE_TYPE_I32;
                        min_tbl_idx_type = VALUE_TYPE_I32;
#endif

                        table_elem_idx_type = min_tbl_idx_type;
                        POP_TBL_ELEM_IDX();
                        table_elem_idx_type = src_tbl_idx_type;
                        POP_TBL_ELEM_IDX();
                        table_elem_idx_type = dst_tbl_idx_type;
                        POP_TBL_ELEM_IDX();

                        break;
                    }
                    case WASM_OP_TABLE_SIZE:
                    {
                        pb_read_leb_uint32(p, p_end, table_idx);
                        /* TODO: shall we create a new function to check
                                 table idx instead of using below function? */
                        if (!get_table_elem_type(module, table_idx, NULL, NULL,
                                                 error_buf, error_buf_size))
                            goto fail;

#if WASM_ENABLE_FAST_INTERP != 0
                        emit_uint32(loader_ctx, table_idx);
#endif

#if WASM_ENABLE_MEMORY64 != 0
                        table_elem_idx_type = is_table_64bit(module, table_idx)
                                                  ? VALUE_TYPE_I64
                                                  : VALUE_TYPE_I32;
#endif
                        PUSH_TBL_ELEM_IDX();

                        break;
                    }
                    case WASM_OP_TABLE_GROW:
                    case WASM_OP_TABLE_FILL:
                    {
                        uint8 decl_type;
#if WASM_ENABLE_GC != 0
                        WASMRefType *ref_type = NULL;
#endif

                        pb_read_leb_uint32(p, p_end, table_idx);
                        if (!get_table_elem_type(module, table_idx, &decl_type,
#if WASM_ENABLE_GC != 0
                                                 (void **)&ref_type,
#else
                                                 NULL,
#endif
                                                 error_buf, error_buf_size))
                            goto fail;
#if WASM_ENABLE_GC != 0
                        if (wasm_is_type_multi_byte_type(decl_type)) {
                            wasm_ref_type = *ref_type;
                        }
#endif

                        if (opcode1 == WASM_OP_TABLE_GROW) {
                            if (table_idx < module->import_table_count) {
                                module->import_tables[table_idx]
                                    .u.table.table_type.possible_grow = true;
                            }
                            else {
                                module
                                    ->tables[table_idx
                                             - module->import_table_count]
                                    .table_type.possible_grow = true;
                            }
                        }

#if WASM_ENABLE_FAST_INTERP != 0
                        emit_uint32(loader_ctx, table_idx);
#endif

#if WASM_ENABLE_MEMORY64 != 0
                        table_elem_idx_type = is_table_64bit(module, table_idx)
                                                  ? VALUE_TYPE_I64
                                                  : VALUE_TYPE_I32;
#endif
                        POP_TBL_ELEM_IDX();
#if WASM_ENABLE_FAST_INTERP != 0
                        POP_OFFSET_TYPE(decl_type);
#endif
                        POP_TYPE(decl_type);
                        if (opcode1 == WASM_OP_TABLE_GROW)
                            PUSH_TBL_ELEM_IDX();
                        else
                            POP_TBL_ELEM_IDX();

                        break;
                    }
#endif /* end of WASM_ENABLE_REF_TYPES != 0 || WASM_ENABLE_GC != 0 */
                    default:
                        set_error_buf_v(error_buf, error_buf_size,
                                        "%s %02x %02x", "unsupported opcode",
                                        0xfc, opcode1);
                        goto fail;
                }
                break;
            }

#if WASM_ENABLE_SIMD != 0
#if WASM_ENABLE_FAST_INTERP != 0
            case WASM_OP_SIMD_PREFIX:
            {
                uint32 opcode1;

                pb_read_leb_uint32(p, p_end, opcode1);

#if WASM_ENABLE_FAST_INTERP != 0
                emit_byte(loader_ctx, opcode1);
#endif

                /* follow the order of enum WASMSimdEXTOpcode in wasm_opcode.h
                 */
                switch (opcode1) {
                    /* memory instruction */
                    case SIMD_v128_load:
                    case SIMD_v128_load8x8_s:
                    case SIMD_v128_load8x8_u:
                    case SIMD_v128_load16x4_s:
                    case SIMD_v128_load16x4_u:
                    case SIMD_v128_load32x2_s:
                    case SIMD_v128_load32x2_u:
                    case SIMD_v128_load8_splat:
                    case SIMD_v128_load16_splat:
                    case SIMD_v128_load32_splat:
                    case SIMD_v128_load64_splat:
                    {
                        CHECK_MEMORY();

                        pb_read_leb_uint32(p, p_end, align); /* align */
                        if (!check_simd_memory_access_align(
                                opcode1, align, error_buf, error_buf_size)) {
                            goto fail;
                        }

                        pb_read_leb_mem_offset(p, p_end,
                                               mem_offset); /* offset */

#if WASM_ENABLE_FAST_INTERP != 0
                        SET_MEMORY_BEFORE_PREFIXED(0, opcode, opcode1);
                        emit_uint32(loader_ctx, mem_offset);
#endif

                        POP_AND_PUSH(mem_offset_type, VALUE_TYPE_V128);
                        break;
                    }

                    case SIMD_v128_store:
                    {
                        CHECK_MEMORY();

                        pb_read_leb_uint32(p, p_end, align); /* align */
                        if (!check_simd_memory_access_align(
                                opcode1, align, error_buf, error_buf_size)) {
                            goto fail;
                        }

                        pb_read_leb_mem_offset(p, p_end,
                                               mem_offset); /* offset */

#if WASM_ENABLE_FAST_INTERP != 0
                        SET_MEMORY_BEFORE_PREFIXED(0, opcode, opcode1);
                        emit_uint32(loader_ctx, mem_offset);
#endif

                        POP_V128();
                        POP_MEM_OFFSET();
                        break;
                    }

                    /* basic operation */
                    case SIMD_v128_const:
                    {
#if WASM_ENABLE_FAST_INTERP != 0
                        uint64 high, low;
#endif
                        CHECK_BUF1(p, p_end, 16);
#if WASM_ENABLE_FAST_INTERP != 0
                        wasm_runtime_read_v128(p, &high, &low);
                        emit_uint64(loader_ctx, high);
                        emit_uint64(loader_ctx, low);
#endif
                        p += 16;
                        PUSH_V128();
                        break;
                    }

                    case SIMD_v8x16_shuffle:
                    {
                        V128 mask;

                        CHECK_BUF1(p, p_end, 16);
                        mask = read_i8x16(p, error_buf, error_buf_size);
                        if (!check_simd_shuffle_mask(mask, error_buf,
                                                     error_buf_size)) {
                            goto fail;
                        }
#if WASM_ENABLE_FAST_INTERP != 0
                        uint64 high, low;
                        wasm_runtime_read_v128(p, &high, &low);
                        emit_uint64(loader_ctx, high);
                        emit_uint64(loader_ctx, low);
#endif
                        p += 16;
                        POP2_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    case SIMD_v8x16_swizzle:
                    {
                        POP2_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    /* splat operation */
                    case SIMD_i8x16_splat:
                    case SIMD_i16x8_splat:
                    case SIMD_i32x4_splat:
                    case SIMD_i64x2_splat:
                    case SIMD_f32x4_splat:
                    case SIMD_f64x2_splat:
                    {
                        uint8 pop_type[] = { VALUE_TYPE_I32, VALUE_TYPE_I32,
                                             VALUE_TYPE_I32, VALUE_TYPE_I64,
                                             VALUE_TYPE_F32, VALUE_TYPE_F64 };
                        POP_AND_PUSH(pop_type[opcode1 - SIMD_i8x16_splat],
                                     VALUE_TYPE_V128);
                        break;
                    }

                    /* lane operation */
                    case SIMD_i8x16_extract_lane_s:
                    case SIMD_i8x16_extract_lane_u:
                    case SIMD_i8x16_replace_lane:
                    case SIMD_i16x8_extract_lane_s:
                    case SIMD_i16x8_extract_lane_u:
                    case SIMD_i16x8_replace_lane:
                    case SIMD_i32x4_extract_lane:
                    case SIMD_i32x4_replace_lane:
                    case SIMD_i64x2_extract_lane:
                    case SIMD_i64x2_replace_lane:
                    case SIMD_f32x4_extract_lane:
                    case SIMD_f32x4_replace_lane:
                    case SIMD_f64x2_extract_lane:
                    case SIMD_f64x2_replace_lane:
                    {
                        uint8 lane;
                        /* clang-format off */
                        uint8 replace[] = {
                            /*i8x16*/ 0x0, 0x0, VALUE_TYPE_I32,
                            /*i16x8*/ 0x0, 0x0, VALUE_TYPE_I32,
                            /*i32x4*/ 0x0, VALUE_TYPE_I32,
                            /*i64x2*/ 0x0, VALUE_TYPE_I64,
                            /*f32x4*/ 0x0, VALUE_TYPE_F32,
                            /*f64x2*/ 0x0, VALUE_TYPE_F64,
                        };
                        uint8 push_type[] = {
                            /*i8x16*/ VALUE_TYPE_I32, VALUE_TYPE_I32,
                                      VALUE_TYPE_V128,
                            /*i16x8*/ VALUE_TYPE_I32, VALUE_TYPE_I32,
                                      VALUE_TYPE_V128,
                            /*i32x4*/ VALUE_TYPE_I32, VALUE_TYPE_V128,
                            /*i64x2*/ VALUE_TYPE_I64, VALUE_TYPE_V128,
                            /*f32x4*/ VALUE_TYPE_F32, VALUE_TYPE_V128,
                            /*f64x2*/ VALUE_TYPE_F64, VALUE_TYPE_V128,
                        };
                        /* clang-format on */

                        CHECK_BUF(p, p_end, 1);
                        lane = read_uint8(p);
                        if (!check_simd_access_lane(opcode1, lane, error_buf,
                                                    error_buf_size)) {
                            goto fail;
                        }
#if WASM_ENABLE_FAST_INTERP != 0
                        emit_byte(loader_ctx, lane);
#endif
                        if (replace[opcode1 - SIMD_i8x16_extract_lane_s]) {
#if WASM_ENABLE_FAST_INTERP != 0
                            if (!(wasm_loader_pop_frame_ref_offset(
                                    loader_ctx,
                                    replace[opcode1
                                            - SIMD_i8x16_extract_lane_s],
                                    error_buf, error_buf_size)))
                                goto fail;
#else
                            if (!(wasm_loader_pop_frame_ref(
                                    loader_ctx,
                                    replace[opcode1
                                            - SIMD_i8x16_extract_lane_s],
                                    error_buf, error_buf_size)))
                                goto fail;
#endif /* end of WASM_ENABLE_FAST_INTERP != 0 */
                        }

                        POP_AND_PUSH(
                            VALUE_TYPE_V128,
                            push_type[opcode1 - SIMD_i8x16_extract_lane_s]);
                        break;
                    }

                    /* i8x16 compare operation */
                    case SIMD_i8x16_eq:
                    case SIMD_i8x16_ne:
                    case SIMD_i8x16_lt_s:
                    case SIMD_i8x16_lt_u:
                    case SIMD_i8x16_gt_s:
                    case SIMD_i8x16_gt_u:
                    case SIMD_i8x16_le_s:
                    case SIMD_i8x16_le_u:
                    case SIMD_i8x16_ge_s:
                    case SIMD_i8x16_ge_u:
                    /* i16x8 compare operation */
                    case SIMD_i16x8_eq:
                    case SIMD_i16x8_ne:
                    case SIMD_i16x8_lt_s:
                    case SIMD_i16x8_lt_u:
                    case SIMD_i16x8_gt_s:
                    case SIMD_i16x8_gt_u:
                    case SIMD_i16x8_le_s:
                    case SIMD_i16x8_le_u:
                    case SIMD_i16x8_ge_s:
                    case SIMD_i16x8_ge_u:
                    /* i32x4 compare operation */
                    case SIMD_i32x4_eq:
                    case SIMD_i32x4_ne:
                    case SIMD_i32x4_lt_s:
                    case SIMD_i32x4_lt_u:
                    case SIMD_i32x4_gt_s:
                    case SIMD_i32x4_gt_u:
                    case SIMD_i32x4_le_s:
                    case SIMD_i32x4_le_u:
                    case SIMD_i32x4_ge_s:
                    case SIMD_i32x4_ge_u:
                    /* f32x4 compare operation */
                    case SIMD_f32x4_eq:
                    case SIMD_f32x4_ne:
                    case SIMD_f32x4_lt:
                    case SIMD_f32x4_gt:
                    case SIMD_f32x4_le:
                    case SIMD_f32x4_ge:
                    /* f64x2 compare operation */
                    case SIMD_f64x2_eq:
                    case SIMD_f64x2_ne:
                    case SIMD_f64x2_lt:
                    case SIMD_f64x2_gt:
                    case SIMD_f64x2_le:
                    case SIMD_f64x2_ge:
                    {
                        POP2_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    /* v128 operation */
                    case SIMD_v128_not:
                    {
                        POP_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    case SIMD_v128_and:
                    case SIMD_v128_andnot:
                    case SIMD_v128_or:
                    case SIMD_v128_xor:
                    {
                        POP2_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    case SIMD_v128_bitselect:
                    {
                        POP_V128();
                        POP2_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    case SIMD_v128_any_true:
                    {
                        POP_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_I32);
                        break;
                    }

                    /* Load Lane Operation */
                    case SIMD_v128_load8_lane:
                    case SIMD_v128_load16_lane:
                    case SIMD_v128_load32_lane:
                    case SIMD_v128_load64_lane:
                    case SIMD_v128_store8_lane:
                    case SIMD_v128_store16_lane:
                    case SIMD_v128_store32_lane:
                    case SIMD_v128_store64_lane:
                    {
                        uint8 lane;

                        CHECK_MEMORY();

                        pb_read_leb_uint32(p, p_end, align); /* align */
                        if (!check_simd_memory_access_align(
                                opcode1, align, error_buf, error_buf_size)) {
                            goto fail;
                        }

                        pb_read_leb_mem_offset(p, p_end,
                                               mem_offset); /* offset */

                        CHECK_BUF(p, p_end, 1);
                        lane = read_uint8(p);
                        if (!check_simd_access_lane(opcode1, lane, error_buf,
                                                    error_buf_size)) {
                            goto fail;
                        }
#if WASM_ENABLE_FAST_INTERP != 0
                        SET_MEMORY_BEFORE_PREFIXED(0, opcode, opcode1);
                        emit_uint32(loader_ctx, mem_offset);
#endif
                        POP_V128();
                        POP_MEM_OFFSET();
#if WASM_ENABLE_FAST_INTERP != 0
                        emit_byte(loader_ctx, lane);
#endif
                        if (opcode1 < SIMD_v128_store8_lane) {
                            PUSH_V128();
                        }
                        break;
                    }

                    case SIMD_v128_load32_zero:
                    case SIMD_v128_load64_zero:
                    {
                        CHECK_MEMORY();

                        pb_read_leb_uint32(p, p_end, align); /* align */
                        if (!check_simd_memory_access_align(
                                opcode1, align, error_buf, error_buf_size)) {
                            goto fail;
                        }

                        pb_read_leb_mem_offset(p, p_end,
                                               mem_offset); /* offset */
#if WASM_ENABLE_FAST_INTERP != 0
                        SET_MEMORY_BEFORE_PREFIXED(0, opcode, opcode1);
                        emit_uint32(loader_ctx, mem_offset);
#endif
                        POP_AND_PUSH(mem_offset_type, VALUE_TYPE_V128);
                        break;
                    }

                    /* Float conversion */
                    case SIMD_f32x4_demote_f64x2_zero:
                    case SIMD_f64x2_promote_low_f32x4_zero:
                    {
                        POP_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    /* i8x16 Operation */
                    case SIMD_i8x16_abs:
                    case SIMD_i8x16_neg:
                    case SIMD_i8x16_popcnt:
                    {
                        POP_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    case SIMD_i8x16_all_true:
                    case SIMD_i8x16_bitmask:
                    {
                        POP_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_I32);
                        break;
                    }

                    case SIMD_i8x16_narrow_i16x8_s:
                    case SIMD_i8x16_narrow_i16x8_u:
                    {
                        POP2_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    case SIMD_f32x4_ceil:
                    case SIMD_f32x4_floor:
                    case SIMD_f32x4_trunc:
                    case SIMD_f32x4_nearest:
                    {
                        POP_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    case SIMD_i8x16_shl:
                    case SIMD_i8x16_shr_s:
                    case SIMD_i8x16_shr_u:
                    {
                        POP_I32();
                        POP_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    case SIMD_i8x16_add:
                    case SIMD_i8x16_add_sat_s:
                    case SIMD_i8x16_add_sat_u:
                    case SIMD_i8x16_sub:
                    case SIMD_i8x16_sub_sat_s:
                    case SIMD_i8x16_sub_sat_u:
                    {
                        POP2_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    case SIMD_f64x2_ceil:
                    case SIMD_f64x2_floor:
                    {
                        POP_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    case SIMD_i8x16_min_s:
                    case SIMD_i8x16_min_u:
                    case SIMD_i8x16_max_s:
                    case SIMD_i8x16_max_u:
                    {
                        POP2_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    case SIMD_f64x2_trunc:
                    {
                        POP_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    case SIMD_i8x16_avgr_u:
                    {
                        POP2_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    case SIMD_i16x8_extadd_pairwise_i8x16_s:
                    case SIMD_i16x8_extadd_pairwise_i8x16_u:
                    case SIMD_i32x4_extadd_pairwise_i16x8_s:
                    case SIMD_i32x4_extadd_pairwise_i16x8_u:
                    /* i16x8 operation */
                    case SIMD_i16x8_abs:
                    case SIMD_i16x8_neg:
                    {
                        POP_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    case SIMD_i16x8_q15mulr_sat_s:
                    {
                        POP2_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    case SIMD_i16x8_all_true:
                    case SIMD_i16x8_bitmask:
                    {
                        POP_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_I32);
                        break;
                    }

                    case SIMD_i16x8_narrow_i32x4_s:
                    case SIMD_i16x8_narrow_i32x4_u:
                    {
                        POP2_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    case SIMD_i16x8_extend_low_i8x16_s:
                    case SIMD_i16x8_extend_high_i8x16_s:
                    case SIMD_i16x8_extend_low_i8x16_u:
                    case SIMD_i16x8_extend_high_i8x16_u:
                    {
                        POP_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    case SIMD_i16x8_shl:
                    case SIMD_i16x8_shr_s:
                    case SIMD_i16x8_shr_u:
                    {
                        POP_I32();
                        POP_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    case SIMD_i16x8_add:
                    case SIMD_i16x8_add_sat_s:
                    case SIMD_i16x8_add_sat_u:
                    case SIMD_i16x8_sub:
                    case SIMD_i16x8_sub_sat_s:
                    case SIMD_i16x8_sub_sat_u:
                    {
                        POP2_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    case SIMD_f64x2_nearest:
                    {
                        POP_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    case SIMD_i16x8_mul:
                    case SIMD_i16x8_min_s:
                    case SIMD_i16x8_min_u:
                    case SIMD_i16x8_max_s:
                    case SIMD_i16x8_max_u:
                    case SIMD_i16x8_avgr_u:
                    case SIMD_i16x8_extmul_low_i8x16_s:
                    case SIMD_i16x8_extmul_high_i8x16_s:
                    case SIMD_i16x8_extmul_low_i8x16_u:
                    case SIMD_i16x8_extmul_high_i8x16_u:
                    {
                        POP2_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    /* i32x4 operation */
                    case SIMD_i32x4_abs:
                    case SIMD_i32x4_neg:
                    {
                        POP_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    case SIMD_i32x4_all_true:
                    case SIMD_i32x4_bitmask:
                    {
                        POP_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_I32);
                        break;
                    }

                    case SIMD_i32x4_extend_low_i16x8_s:
                    case SIMD_i32x4_extend_high_i16x8_s:
                    case SIMD_i32x4_extend_low_i16x8_u:
                    case SIMD_i32x4_extend_high_i16x8_u:
                    {
                        POP_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    case SIMD_i32x4_shl:
                    case SIMD_i32x4_shr_s:
                    case SIMD_i32x4_shr_u:
                    {
                        POP_I32();
                        POP_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    case SIMD_i32x4_add:
                    case SIMD_i32x4_sub:
                    case SIMD_i32x4_mul:
                    case SIMD_i32x4_min_s:
                    case SIMD_i32x4_min_u:
                    case SIMD_i32x4_max_s:
                    case SIMD_i32x4_max_u:
                    case SIMD_i32x4_dot_i16x8_s:
                    case SIMD_i32x4_extmul_low_i16x8_s:
                    case SIMD_i32x4_extmul_high_i16x8_s:
                    case SIMD_i32x4_extmul_low_i16x8_u:
                    case SIMD_i32x4_extmul_high_i16x8_u:
                    {
                        POP2_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    /* i64x2 operation */
                    case SIMD_i64x2_abs:
                    case SIMD_i64x2_neg:
                    {
                        POP_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    case SIMD_i64x2_all_true:
                    case SIMD_i64x2_bitmask:
                    {
                        POP_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_I32);
                        break;
                    }

                    case SIMD_i64x2_extend_low_i32x4_s:
                    case SIMD_i64x2_extend_high_i32x4_s:
                    case SIMD_i64x2_extend_low_i32x4_u:
                    case SIMD_i64x2_extend_high_i32x4_u:
                    {
                        POP_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    case SIMD_i64x2_shl:
                    case SIMD_i64x2_shr_s:
                    case SIMD_i64x2_shr_u:
                    {
                        POP_I32();
                        POP_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    case SIMD_i64x2_add:
                    case SIMD_i64x2_sub:
                    case SIMD_i64x2_mul:
                    case SIMD_i64x2_eq:
                    case SIMD_i64x2_ne:
                    case SIMD_i64x2_lt_s:
                    case SIMD_i64x2_gt_s:
                    case SIMD_i64x2_le_s:
                    case SIMD_i64x2_ge_s:
                    case SIMD_i64x2_extmul_low_i32x4_s:
                    case SIMD_i64x2_extmul_high_i32x4_s:
                    case SIMD_i64x2_extmul_low_i32x4_u:
                    case SIMD_i64x2_extmul_high_i32x4_u:
                    {
                        POP2_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    /* f32x4 operation */
                    case SIMD_f32x4_abs:
                    case SIMD_f32x4_neg:
                    case SIMD_f32x4_sqrt:
                    {
                        POP_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    case SIMD_f32x4_add:
                    case SIMD_f32x4_sub:
                    case SIMD_f32x4_mul:
                    case SIMD_f32x4_div:
                    case SIMD_f32x4_min:
                    case SIMD_f32x4_max:
                    case SIMD_f32x4_pmin:
                    case SIMD_f32x4_pmax:
                    {
                        POP2_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    /* f64x2 operation */
                    case SIMD_f64x2_abs:
                    case SIMD_f64x2_neg:
                    case SIMD_f64x2_sqrt:
                    {
                        POP_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    case SIMD_f64x2_add:
                    case SIMD_f64x2_sub:
                    case SIMD_f64x2_mul:
                    case SIMD_f64x2_div:
                    case SIMD_f64x2_min:
                    case SIMD_f64x2_max:
                    case SIMD_f64x2_pmin:
                    case SIMD_f64x2_pmax:
                    {
                        POP2_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    case SIMD_i32x4_trunc_sat_f32x4_s:
                    case SIMD_i32x4_trunc_sat_f32x4_u:
                    case SIMD_f32x4_convert_i32x4_s:
                    case SIMD_f32x4_convert_i32x4_u:
                    case SIMD_i32x4_trunc_sat_f64x2_s_zero:
                    case SIMD_i32x4_trunc_sat_f64x2_u_zero:
                    case SIMD_f64x2_convert_low_i32x4_s:
                    case SIMD_f64x2_convert_low_i32x4_u:
                    {
                        POP_AND_PUSH(VALUE_TYPE_V128, VALUE_TYPE_V128);
                        break;
                    }

                    default:
                    {
                        if (error_buf != NULL) {
                            snprintf(error_buf, error_buf_size,
                                     "WASM module load failed: "
                                     "invalid opcode 0xfd %02x.",
                                     opcode1);
                        }
                        goto fail;
                    }
                }
                /* the memory instructions above have no memory index and
                   access memory 0, wrapped if it is not the hot one */
                SET_MEMORY_AFTER();
                break;
            }
#endif
#endif /* end of WASM_ENABLE_SIMD */

#if WASM_ENABLE_SHARED_MEMORY != 0
            case WASM_OP_ATOMIC_PREFIX:
            {
                uint32 opcode1;

                pb_read_leb_uint32(p, p_end, opcode1);

#if WASM_ENABLE_FAST_INTERP != 0
                emit_byte(loader_ctx, opcode1);
#endif
                if (opcode1 != WASM_OP_ATOMIC_FENCE) {
                    CHECK_MEMORY();
                    pb_read_leb_uint32(p, p_end, align);          /* align */
                    pb_read_leb_mem_offset(p, p_end, mem_offset); /* offset */
                    if (!check_memory_align_equal(opcode1, align, error_buf,
                                                  error_buf_size)) {
                        goto fail;
                    }
#if WASM_ENABLE_FAST_INTERP != 0
                    /* no memory index: memory 0 */
                    SET_MEMORY_BEFORE_PREFIXED(0, opcode, opcode1);
                    emit_uint32(loader_ctx, mem_offset);
#endif
                }
                switch (opcode1) {
                    case WASM_OP_ATOMIC_NOTIFY:
                        POP_I32();
                        POP_MEM_OFFSET();
                        PUSH_I32();
                        break;
                    case WASM_OP_ATOMIC_WAIT32:
                        POP_I64();
                        POP_I32();
                        POP_MEM_OFFSET();
                        PUSH_I32();
                        break;
                    case WASM_OP_ATOMIC_WAIT64:
                        POP_I64();
                        POP_I64();
                        POP_MEM_OFFSET();
                        PUSH_I32();
                        break;
                    case WASM_OP_ATOMIC_FENCE:
                        /* reserved byte 0x00 */
                        if (*p++ != 0x00) {
                            set_error_buf(error_buf, error_buf_size,
                                          "zero byte expected");
                            goto fail;
                        }
                        break;
                    case WASM_OP_ATOMIC_I32_LOAD:
                    case WASM_OP_ATOMIC_I32_LOAD8_U:
                    case WASM_OP_ATOMIC_I32_LOAD16_U:
                        POP_AND_PUSH(mem_offset_type, VALUE_TYPE_I32);
                        break;
                    case WASM_OP_ATOMIC_I32_STORE:
                    case WASM_OP_ATOMIC_I32_STORE8:
                    case WASM_OP_ATOMIC_I32_STORE16:
                        POP_I32();
                        POP_MEM_OFFSET();
                        break;
                    case WASM_OP_ATOMIC_I64_LOAD:
                    case WASM_OP_ATOMIC_I64_LOAD8_U:
                    case WASM_OP_ATOMIC_I64_LOAD16_U:
                    case WASM_OP_ATOMIC_I64_LOAD32_U:
                        POP_AND_PUSH(mem_offset_type, VALUE_TYPE_I64);
                        break;
                    case WASM_OP_ATOMIC_I64_STORE:
                    case WASM_OP_ATOMIC_I64_STORE8:
                    case WASM_OP_ATOMIC_I64_STORE16:
                    case WASM_OP_ATOMIC_I64_STORE32:
                        POP_I64();
                        POP_MEM_OFFSET();
                        break;
                    case WASM_OP_ATOMIC_RMW_I32_ADD:
                    case WASM_OP_ATOMIC_RMW_I32_ADD8_U:
                    case WASM_OP_ATOMIC_RMW_I32_ADD16_U:
                    case WASM_OP_ATOMIC_RMW_I32_SUB:
                    case WASM_OP_ATOMIC_RMW_I32_SUB8_U:
                    case WASM_OP_ATOMIC_RMW_I32_SUB16_U:
                    case WASM_OP_ATOMIC_RMW_I32_AND:
                    case WASM_OP_ATOMIC_RMW_I32_AND8_U:
                    case WASM_OP_ATOMIC_RMW_I32_AND16_U:
                    case WASM_OP_ATOMIC_RMW_I32_OR:
                    case WASM_OP_ATOMIC_RMW_I32_OR8_U:
                    case WASM_OP_ATOMIC_RMW_I32_OR16_U:
                    case WASM_OP_ATOMIC_RMW_I32_XOR:
                    case WASM_OP_ATOMIC_RMW_I32_XOR8_U:
                    case WASM_OP_ATOMIC_RMW_I32_XOR16_U:
                    case WASM_OP_ATOMIC_RMW_I32_XCHG:
                    case WASM_OP_ATOMIC_RMW_I32_XCHG8_U:
                    case WASM_OP_ATOMIC_RMW_I32_XCHG16_U:
                        POP_I32();
                        POP_MEM_OFFSET();
                        PUSH_I32();
                        break;
                    case WASM_OP_ATOMIC_RMW_I64_ADD:
                    case WASM_OP_ATOMIC_RMW_I64_ADD8_U:
                    case WASM_OP_ATOMIC_RMW_I64_ADD16_U:
                    case WASM_OP_ATOMIC_RMW_I64_ADD32_U:
                    case WASM_OP_ATOMIC_RMW_I64_SUB:
                    case WASM_OP_ATOMIC_RMW_I64_SUB8_U:
                    case WASM_OP_ATOMIC_RMW_I64_SUB16_U:
                    case WASM_OP_ATOMIC_RMW_I64_SUB32_U:
                    case WASM_OP_ATOMIC_RMW_I64_AND:
                    case WASM_OP_ATOMIC_RMW_I64_AND8_U:
                    case WASM_OP_ATOMIC_RMW_I64_AND16_U:
                    case WASM_OP_ATOMIC_RMW_I64_AND32_U:
                    case WASM_OP_ATOMIC_RMW_I64_OR:
                    case WASM_OP_ATOMIC_RMW_I64_OR8_U:
                    case WASM_OP_ATOMIC_RMW_I64_OR16_U:
                    case WASM_OP_ATOMIC_RMW_I64_OR32_U:
                    case WASM_OP_ATOMIC_RMW_I64_XOR:
                    case WASM_OP_ATOMIC_RMW_I64_XOR8_U:
                    case WASM_OP_ATOMIC_RMW_I64_XOR16_U:
                    case WASM_OP_ATOMIC_RMW_I64_XOR32_U:
                    case WASM_OP_ATOMIC_RMW_I64_XCHG:
                    case WASM_OP_ATOMIC_RMW_I64_XCHG8_U:
                    case WASM_OP_ATOMIC_RMW_I64_XCHG16_U:
                    case WASM_OP_ATOMIC_RMW_I64_XCHG32_U:
                        POP_I64();
                        POP_MEM_OFFSET();
                        PUSH_I64();
                        break;
                    case WASM_OP_ATOMIC_RMW_I32_CMPXCHG:
                    case WASM_OP_ATOMIC_RMW_I32_CMPXCHG8_U:
                    case WASM_OP_ATOMIC_RMW_I32_CMPXCHG16_U:
                        POP_I32();
                        POP_I32();
                        POP_MEM_OFFSET();
                        PUSH_I32();
                        break;
                    case WASM_OP_ATOMIC_RMW_I64_CMPXCHG:
                    case WASM_OP_ATOMIC_RMW_I64_CMPXCHG8_U:
                    case WASM_OP_ATOMIC_RMW_I64_CMPXCHG16_U:
                    case WASM_OP_ATOMIC_RMW_I64_CMPXCHG32_U:
                        POP_I64();
                        POP_I64();
                        POP_MEM_OFFSET();
                        PUSH_I64();
                        break;
                    default:
                        set_error_buf_v(error_buf, error_buf_size,
                                        "%s %02x %02x", "unsupported opcode",
                                        0xfe, opcode1);
                        goto fail;
                }
                SET_MEMORY_AFTER();
                break;
            }
#endif /* end of WASM_ENABLE_SHARED_MEMORY */

            default:
                set_error_buf_v(error_buf, error_buf_size, "%s %02x",
                                "unsupported opcode", opcode);
                goto fail;
        }
    }

    if (loader_ctx->csp_num > 0) {
        /* unmatched end opcodes result from unbalanced control flow structures,
         * for example, br_table with inconsistent target count (1 declared, 2
         * given), or simply superfluous end opcodes */
        set_error_buf(
            error_buf, error_buf_size,
            "unexpected end opcodes from unbalanced control flow structures");
        goto fail;
    }

#if WASM_ENABLE_FAST_INTERP != 0
    /* The validation doesn't count the cells the operands take, which have
       to fit in an int16 offset. They are about as many as the stack is deep
       at most, so a function past half the limit is translated now, and
       refused at load if they don't fit. */
    if (VALIDATE_ONLY(loader_ctx)
        && func->param_cell_num + func->local_cell_num
                   + loader_ctx->max_stack_cell_num
               >= INT16_MAX / 2) {
        if (!reused_ctx)
            wasm_loader_ctx_destroy(loader_ctx);
        return wasm_loader_prepare_bytecode(module, func, cur_func_idx,
                                            PREPARE_VALIDATE_AND_TRANSLATE,
                                            NULL, error_buf, error_buf_size);
    }

#if WASM_ENABLE_MULTI_MEMORY != 0
    /* The load sets the hot memory, which the instantiation reads; the
       translation on the first call uses it. */
    if ((mode == PREPARE_VALIDATE || mode == PREPARE_VALIDATE_AND_TRANSLATE)
        && loader_ctx->memory_access_counts) {
        uint32 hot_memidx = wasm_loader_hot_memidx(
            loader_ctx, module->import_memory_count + module->memory_count);

        /* the code emitted, or measured after the buffer was full, expects
           the other one */
        if (hot_memidx != func->hot_memidx)
            loader_ctx->redo_traverse = true;
        func->hot_memidx = hot_memidx;
    }
#endif

    if (loader_ctx->p_code_compiled == NULL || loader_ctx->redo_traverse) {
        if (mode == PREPARE_VALIDATE) {
            return_value = true;
            goto fail;
        }
        goto re_scan;
    }

    if (!finish_translation(loader_ctx, func, error_buf, error_buf_size))
        goto fail;
#else
    func->max_stack_cell_num = loader_ctx->max_stack_cell_num;
    func->max_block_num = loader_ctx->max_csp_num;
#if GC_STACK_MAPS != 0
    gc_stack_map_end(loader_ctx, func->code_size);
    /* copy the maps to the function: the memory of the context serves the
       next function */
    if (loader_ctx->gc_stack_map_count > 0) {
        uint32 size =
            (uint32)sizeof(WASMGCStackMap) * loader_ctx->gc_stack_map_count;
        uint32 cells_size =
            (uint32)sizeof(uint16) * loader_ctx->gc_stack_map_cell_count;

        if (!(func->gc_stack_maps =
                  loader_malloc(size, error_buf, error_buf_size)))
            goto fail;
        bh_memcpy_s(func->gc_stack_maps, size, loader_ctx->gc_stack_maps, size);
        func->gc_stack_map_count = loader_ctx->gc_stack_map_count;
        if (cells_size > 0) {
            if (!(func->gc_stack_map_cells =
                      loader_malloc(cells_size, error_buf, error_buf_size)))
                goto fail;
            bh_memcpy_s(func->gc_stack_map_cells, cells_size,
                        loader_ctx->gc_stack_map_cells, cells_size);
        }
    }
#endif
#if WASM_HAS_BLOCK_ENDS != 0
    if (loader_ctx->block_end_count > 0) {
        uint32 size =
            (uint32)sizeof(WASMBlockEnd) * loader_ctx->block_end_count;

        if (!(func->block_ends =
                  loader_malloc(size, error_buf, error_buf_size)))
            goto fail;
        bh_memcpy_s(func->block_ends, size, loader_ctx->block_ends, size);
        func->block_end_count = loader_ctx->block_end_count;
    }
#endif
#if WASM_ENABLE_EXCE_HANDLING != 0
    /* a catch clause of a try_table may push the results of the function */
    if (func->max_stack_cell_num < func->ret_cell_num)
        func->max_stack_cell_num = func->ret_cell_num;
#endif
#endif
    return_value = true;

fail:
#if WASM_ENABLE_FAST_INTERP != 0
    /* unless the function is invalid, which fails again, what failed is an
       allocation, which may fit without the buffer of the only traverse, or
       the cells ran out, and may be enough with none left empty */
    if (!return_value && loader_ctx && !VALIDATE_ONLY(loader_ctx)
        && mode != PREPARE_TRANSLATE_MEASURED) {
        wasm_loader_ctx_destroy(loader_ctx);
        return wasm_loader_prepare_bytecode(module, func, cur_func_idx,
                                            PREPARE_TRANSLATE_MEASURED, NULL,
                                            error_buf, error_buf_size);
    }
#endif
    if (!reused_ctx)
        wasm_loader_ctx_destroy(loader_ctx);

    (void)table_idx;
    (void)table_seg_idx;
    (void)data_seg_idx;
    (void)i64_const;
    (void)local_offset;
    (void)p_org;
    (void)mem_offset;
    (void)align;
    (void)mode;
    return return_value;
}

#ifdef PREPARE_SPECIALIZED
#undef VALIDATE_ONLY
#undef wasm_loader_emit_uint8
#undef wasm_loader_emit_int16
#undef wasm_loader_emit_uint32
#undef wasm_loader_emit_const
#undef wasm_loader_emit_ptr
#undef wasm_loader_emit_backspace
#undef replace_label
#undef emit_copy_label
#undef emit_target
#undef wasm_loader_emit_br_info
#undef fuse_test_and_branch
#undef fuse_add_and_load
#undef fuse_shift_and_and
#undef replace_gc_prefix
#undef drop_frame_offset
#undef wasm_loader_push_frame_ref_offset
#undef wasm_loader_pop_frame_ref_offset
#undef wasm_loader_push_pop_frame_ref_offset

static WASM_NOINLINE bool
prepare_bytecode_validate(WASMModule *module, WASMFunction *func,
                          uint32 cur_func_idx, WASMLoaderContext *reused_ctx,
                          char *error_buf, uint32 error_buf_size)
{
    return prepare_bytecode(module, func, cur_func_idx, PREPARE_VALIDATE,
                            reused_ctx, error_buf, error_buf_size, true);
}

static WASM_NOINLINE bool
prepare_bytecode_translate(WASMModule *module, WASMFunction *func,
                           uint32 cur_func_idx, PrepareMode mode,
                           WASMLoaderContext *reused_ctx, char *error_buf,
                           uint32 error_buf_size)
{
    return prepare_bytecode(module, func, cur_func_idx, mode, reused_ctx,
                            error_buf, error_buf_size, false);
}

static bool
wasm_loader_prepare_bytecode(WASMModule *module, WASMFunction *func,
                             uint32 cur_func_idx, PrepareMode mode,
                             WASMLoaderContext *reused_ctx, char *error_buf,
                             uint32 error_buf_size)
{
    if (mode == PREPARE_VALIDATE)
        return prepare_bytecode_validate(module, func, cur_func_idx, reused_ctx,
                                         error_buf, error_buf_size);
    return prepare_bytecode_translate(module, func, cur_func_idx, mode,
                                      reused_ctx, error_buf, error_buf_size);
}
#endif

#if WASM_ENABLE_LAZY_TRANSLATION != 0
bool
wasm_loader_translate_function(WASMModule *module, uint32 func_idx,
                               char *error_buf, uint32 error_buf_size)
{
    WASMFunction *func = module->functions[func_idx];
    bool ret = true;

    os_mutex_lock(&module->translate_lock);
    /* another thread may have translated it since the caller looked. The
       lock also guards module->ref_type_slots, which only the loader uses:
       the first validation of a function inserts its types there. */
    if (!func->code_compiled)
        ret = wasm_loader_prepare_bytecode(module, func, func_idx,
                                           PREPARE_TRANSLATE, NULL, error_buf,
                                           error_buf_size);
    os_mutex_unlock(&module->translate_lock);
    return ret;
}
#endif
