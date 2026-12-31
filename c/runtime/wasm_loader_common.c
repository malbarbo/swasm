/*
 * Copyright (C) 2024 Amazon Inc.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 * Changed by the authors of swasm from the file of WAMR
 */
#include "runtime/wasm_loader_common.h"
#include "util/bh_leb128.h"
#include "util/bh_log.h"
#if WASM_ENABLE_GC != 0
#include "gc/gc_type.h"
#endif

void
wasm_loader_set_error_buf(char *error_buf, uint32 error_buf_size,
                          const char *string, bool is_aot)
{
    if (error_buf != NULL) {
        snprintf(error_buf, error_buf_size, "%s module load failed: %s",
                 is_aot ? "AOT" : "WASM", string);
    }
}

#if WASM_ENABLE_MEMORY64 != 0
bool
wasm_loader_has_memory64(const WASMModule *module)
{
    /* TODO: multi-memories for now assuming the memory idx type is consistent
     * across multi-memories */
    if (module->import_memory_count > 0)
        return !!(module->import_memories[0].u.memory.mem_type.flags
                  & MEMORY64_FLAG);
    else if (module->memory_count > 0)
        return !!(module->memories[0].flags & MEMORY64_FLAG);

    return false;
}

bool
check_memory64_flags_consistency(WASMModule *module, char *error_buf,
                                 uint32 error_buf_size, bool is_aot)
{
    uint32 i;
    bool wasm64_flag, all_wasm64 = true, none_wasm64 = true;

    for (i = 0; i < module->import_memory_count; ++i) {
        wasm64_flag =
            module->import_memories[i].u.memory.mem_type.flags & MEMORY64_FLAG;
        all_wasm64 &= wasm64_flag;
        none_wasm64 &= !wasm64_flag;
    }

    for (i = 0; i < module->memory_count; ++i) {
        wasm64_flag = module->memories[i].flags & MEMORY64_FLAG;
        all_wasm64 &= wasm64_flag;
        none_wasm64 &= !wasm64_flag;
    }

    if (!(all_wasm64 || none_wasm64)) {
        wasm_loader_set_error_buf(
            error_buf, error_buf_size,
            "inconsistent limits wasm64 flags for memory sections", is_aot);
        return false;
    }
    return true;
}
#endif

bool
wasm_memory_check_flags(const uint8 mem_flag, char *error_buf,
                        uint32 error_buf_size, bool is_aot)
{
    /* Check whether certain features indicated by mem_flag are enabled in
     * runtime */
    if (mem_flag > MAX_PAGE_COUNT_FLAG) {
#if WASM_ENABLE_SHARED_MEMORY == 0
        if (mem_flag & SHARED_MEMORY_FLAG) {
            LOG_VERBOSE("shared memory flag was found, please enable shared "
                        "memory, lib-pthread or lib-wasi-threads");
            wasm_loader_set_error_buf(error_buf, error_buf_size,
                                      "invalid limits flags", is_aot);
            return false;
        }
#endif
#if WASM_ENABLE_MEMORY64 == 0
        if (mem_flag & MEMORY64_FLAG) {
            LOG_VERBOSE("memory64 flag was found, please enable memory64");
            wasm_loader_set_error_buf(error_buf, error_buf_size,
                                      "invalid limits flags", is_aot);
            return false;
        }
#endif
    }

    if (mem_flag > MAX_PAGE_COUNT_FLAG + SHARED_MEMORY_FLAG + MEMORY64_FLAG) {
        wasm_loader_set_error_buf(error_buf, error_buf_size,
                                  "invalid limits flags", is_aot);
        return false;
    }
    else if ((mem_flag & SHARED_MEMORY_FLAG)
             && !(mem_flag & MAX_PAGE_COUNT_FLAG)) {
        wasm_loader_set_error_buf(error_buf, error_buf_size,
                                  "shared memory must have maximum", is_aot);
        return false;
    }

    return true;
}

bool
wasm_table_check_flags(const uint8 table_flag, char *error_buf,
                       uint32 error_buf_size, bool is_aot)
{
    /* Check whether certain features indicated by mem_flag are enabled in
     * runtime */
    if (table_flag > MAX_TABLE_SIZE_FLAG) {
        if (table_flag & SHARED_TABLE_FLAG) {

            wasm_loader_set_error_buf(error_buf, error_buf_size,
                                      "tables cannot be shared", is_aot);
            return false;
        }
#if WASM_ENABLE_MEMORY64 == 0
        if (table_flag & TABLE64_FLAG) {
            wasm_loader_set_error_buf(error_buf, error_buf_size,
                                      "invalid limits flags(table64 flag was "
                                      "found, please enable memory64)",
                                      is_aot);
            return false;
        }
#endif
    }

    if (table_flag > MAX_TABLE_SIZE_FLAG + TABLE64_FLAG) {
        wasm_loader_set_error_buf(error_buf, error_buf_size,
                                  "invalid limits flags", is_aot);
        return false;
    }

    return true;
}

/*
 * compare with a bigger type set in `wasm_value_type_size_internal()`,
 * this function will only cover global value type, function's param
 * value type and function's result value type.
 *
 * please feel free to add more if there are more requirements
 */
bool
is_valid_value_type(uint8 type)
{
    if (/* I32/I64/F32/F64, 0x7C to 0x7F */
        (type >= VALUE_TYPE_F64 && type <= VALUE_TYPE_I32)
#if WASM_ENABLE_GC != 0
        /* reference types, 0x65 to 0x70 */
        || wasm_is_type_reftype(type)
#elif WASM_ENABLE_REF_TYPES != 0
        || (type == VALUE_TYPE_FUNCREF || type == VALUE_TYPE_EXTERNREF)
#endif
#if WASM_ENABLE_SIMD != 0
        || type == VALUE_TYPE_V128 /* 0x7B */
#endif
    )
        return true;
    return false;
}

bool
is_valid_value_type_for_interpreter(uint8 value_type)
{
#if WASM_ENABLE_SIMDE == 0
    /*
     * Note: regardless of WASM_ENABLE_SIMD, our classic interpreters don't
     * have SIMD implemented.
     *
     * WASM_ENABLE_SIMDE is used to control SIMD feaure in fast interpreter
     */
    if (value_type == VALUE_TYPE_V128)
        return false;
#endif
    return is_valid_value_type(value_type);
}

bool
is_valid_func_type(const WASMFuncType *func_type)
{
    unsigned i;
    for (i = 0;
         i < (unsigned)(func_type->param_count + func_type->result_count);
         i++) {
        if (!is_valid_value_type(func_type->types[i]))
            return false;
    }

    return true;
}

bool
is_valid_packed_type(uint8 packed_type)
{
    return packed_type == PACKED_TYPE_I8 || packed_type == PACKED_TYPE_I16;
}

bool
is_valid_field_type(uint8 field_type)
{
    if (is_valid_value_type(field_type) || is_valid_packed_type(field_type))
        return true;
    return false;
}

/*
 * Indices are represented as a u32.
 */
bool
is_indices_overflow(uint32 import, uint32 other, char *error_buf,
                    uint32 error_buf_size)
{
    if (import > UINT32_MAX - other) {
        snprintf(error_buf, error_buf_size,
                 "too many items in the index space(%" PRIu32 "+%" PRIu32 ").",
                 import, other);
        return true;
    }

    return false;
}

static bool
read_leb_reporting(uint8 **p_buf, const uint8 *buf_end, uint32 maxbits,
                   bool sign, uint64 *p_result, const char *end_error,
                   char *error_buf, uint32 error_buf_size)
{
    size_t offset = 0;
    bh_leb_read_status_t status =
        bh_leb_read(*p_buf, buf_end, maxbits, sign, p_result, &offset);

    switch (status) {
        case BH_LEB_READ_SUCCESS:
            *p_buf += offset;
            return true;
        case BH_LEB_READ_TOO_LONG:
            wasm_loader_set_error_buf(error_buf, error_buf_size,
                                      "integer representation too long", false);
            return false;
        case BH_LEB_READ_OVERFLOW:
            wasm_loader_set_error_buf(error_buf, error_buf_size,
                                      "integer too large", false);
            return false;
        case BH_LEB_READ_UNEXPECTED_END:
            wasm_loader_set_error_buf(error_buf, error_buf_size, end_error,
                                      false);
            return false;
        default:
            bh_assert(false);
            return false;
    }
}

/*
 * Running out of bytes has two names, and which one is right depends on what
 * `buf_end` is.  Use this one where the end is the end of the module itself.
 */
bool
read_leb(uint8 **p_buf, const uint8 *buf_end, uint32 maxbits, bool sign,
         uint64 *p_result, char *error_buf, uint32 error_buf_size)
{
    return read_leb_reporting(p_buf, buf_end, maxbits, sign, p_result,
                              "unexpected end", error_buf, error_buf_size);
}

/*
 * What read_leb_in_section leaves: a value of more than a byte, or an error.
 * The end of a section or function has the wording `check_buf` already uses
 * for a plain byte read that runs off the same end.
 */
bool
read_long_leb_in_section(uint8 **p_buf, const uint8 *buf_end, uint32 maxbits,
                         bool sign, uint64 *p_result, char *error_buf,
                         uint32 error_buf_size)
{
    const uint8 *p = *p_buf;

    /* Two and three bytes hold most of what is left, and fit 32 bits: there
       is nothing to check in them but where they end */
    if (maxbits >= 32 && buf_end - p >= 3) {
        uint32 size = p[1] < 0x80 ? 2 : p[2] < 0x80 ? 3 : 0;

        if (size > 0) {
            uint64 result = (p[0] & 0x7f) | ((uint32)(p[1] & 0x7f) << 7);

            if (size == 3)
                result |= (uint32)p[2] << 14;
            if (sign && (p[size - 1] & 0x40))
                result |= ~(uint64)0 << (7 * size);
            *p_result = result;
            *p_buf += size;
            return true;
        }
    }
    return read_leb_reporting(p_buf, buf_end, maxbits, sign, p_result,
                              "unexpected end of section or function",
                              error_buf, error_buf_size);
}

#if WASM_ENABLE_EXTENDED_CONST_EXPR != 0
void
destroy_init_expr_recursive(InitializerExpression *expr)
{
    if (expr == NULL) {
        return;
    }
    if (is_expr_binary_op(expr->init_expr_type)) {
        destroy_init_expr_recursive(expr->u.binary.l_expr);
        destroy_init_expr_recursive(expr->u.binary.r_expr);
    }
    wasm_runtime_free(expr);
}
#endif /* end of WASM_ENABLE_EXTENDED_CONST_EXPR != 0 */

void *
wasm_loader_const_expr_malloc(WASMModule *module, uint64 size, char *error_buf,
                              uint32 error_buf_size)
{
    ConstExprBlock *block;

    size += sizeof(ConstExprBlock);
    if (size >= UINT32_MAX || !(block = wasm_runtime_malloc((uint32)size))) {
        wasm_loader_set_error_buf(error_buf, error_buf_size,
                                  "allocate memory failed", false);
        return NULL;
    }

    memset(block, 0, (uint32)size);
    block->next = module->const_expr_blocks;
    module->const_expr_blocks = block;
    return block + 1;
}

void
wasm_loader_free_const_exprs(WASMModule *module)
{
    ConstExprBlock *block = module->const_expr_blocks, *next;

    while (block) {
        next = block->next;
        wasm_runtime_free(block);
        block = next;
    }
    module->const_expr_blocks = NULL;
}

/* The index of the function that the module defines and exports with the name
   and the type, whose types are those of the params and then of the result, or
   -1 */
static uint32
find_exported_function(const WASMModule *module, const char *name,
                       const uint8 *types, uint16 param_count,
                       uint16 result_count)
{
    uint32 i;

    for (i = 0; i < module->export_count; i++) {
        const WASMExport *export = &module->exports[i];
        const WASMFuncType *type;

        if (export->kind != EXPORT_KIND_FUNC
            || export->index < module->import_function_count
            || !wasm_name_is(export->name, name))
            continue;
        type = module->functions[export->index - module->import_function_count]
                   ->func_type;
        if (type->param_count == param_count
            && type->result_count == result_count
            && !memcmp(type->types, types, param_count + result_count)) {
            LOG_VERBOSE("Found function %s, index: %u", name, export->index);
            return export->index;
        }
    }
    return (uint32)-1;
}

void
wasm_loader_resolve_malloc_free(WASMModule *module)
{
    /* the functions to free with, by the one that allocates */
    static const char *const free_names[3][3] = {
        { "free", "__release", "__unpin" }, /* malloc */
        { "__unpin", "__release", "free" }, /* __pin, or no function */
        { "__release", "__unpin", "free" }, /* __retain */
    };
    uint8 address = VALUE_TYPE_I32;
    uint32 family = 0, i;

#if WASM_ENABLE_MEMORY64 != 0
    if (wasm_loader_has_memory64(module))
        address = VALUE_TYPE_I64;
#endif
    const uint8 unary[] = { address, address };
    const uint8 new_types[] = { address, VALUE_TYPE_I32, address };

    module->retain_function = (uint32)-1;
    module->malloc_function =
        find_exported_function(module, "malloc", unary, 1, 1);
    if (module->malloc_function == (uint32)-1) {
        family = 1;
        module->malloc_function =
            find_exported_function(module, "__new", new_types, 2, 1);
        if (module->malloc_function != (uint32)-1) {
            module->retain_function =
                find_exported_function(module, "__pin", unary, 1, 1);
            if (module->retain_function == (uint32)-1) {
                module->retain_function =
                    find_exported_function(module, "__retain", unary, 1, 1);
                if (module->retain_function != (uint32)-1)
                    family = 2;
                else
                    /* the collector would free what __new allocates */
                    module->malloc_function = (uint32)-1;
            }
        }
    }

    module->free_function = (uint32)-1;
    for (i = 0; i < 3 && module->free_function == (uint32)-1; i++)
        module->free_function =
            find_exported_function(module, free_names[family][i], unary, 1, 0);
}

void
wasm_loader_place_locals(WASMFunction *func, bool align)
{
    const WASMFuncType *func_type = func->func_type;
    uint16 *offsets = func->local_offsets;
    uint32 i, offset = 0;
    /* an odd cell under offset that no local has, or 0 for none */
    uint32 free_cell = 0;

    /* a function whose offsets in the fast interpreter, of 16 bits, are near
       their limit may not fit with one cell more */
    if (func->param_cell_num + func->local_cell_num >= INT16_MAX / 2)
        align = false;

    for (i = 0; i < func_type->param_count; i++) {
        *offsets++ = (uint16)offset;
        offset += wasm_value_type_cell_num(func_type->types[i]);
    }

    for (i = 0; i < func->local_count; i++) {
        uint32 cell_num = wasm_value_type_cell_num(func->local_types[i]);

        if (cell_num == 1 && free_cell != 0) {
            *offsets++ = (uint16)free_cell;
            free_cell = 0;
            continue;
        }
        /* offset stays even while there is a free cell */
        if (cell_num > 1 && align && offset % 2 != 0)
            free_cell = offset++;
        *offsets++ = (uint16)offset;
        offset += cell_num;
    }

    func->local_cell_num = (uint16)(offset - func->param_cell_num);
}

/* Put a block in the cache, in the place of the oldest of its set if it is
   full */
void
wasm_loader_cache_block_addr(BlockAddr *block_addr_cache,
                             const BlockAddr *block_addr)
{
    uint32 i = ((uintptr_t)block_addr->start_addr)
               & (uintptr_t)(BLOCK_ADDR_CACHE_SIZE - 1);
    BlockAddr *block = block_addr_cache + BLOCK_ADDR_CONFLICT_SIZE * i;
    uint32 j;

    for (j = 0; j < BLOCK_ADDR_CONFLICT_SIZE; j++)
        if (!block[j].start_addr)
            break;

    if (j == BLOCK_ADDR_CONFLICT_SIZE) {
        memmove(block + 1, block,
                (BLOCK_ADDR_CONFLICT_SIZE - 1) * sizeof(BlockAddr));
        j = 0;
    }
    block[j] = *block_addr;
}

#if WASM_HAS_BLOCK_ENDS != 0
/* Look for the block that starts at start_addr among the large blocks of
   func */
static const WASMBlockEnd *
find_block_end(const WASMFunction *func, const uint8 *start_addr)
{
    uint32 low = 0, high = func->block_end_count, start;

    if (start_addr < func->code || start_addr >= func->code + func->code_size)
        return NULL;
    start = (uint32)(start_addr - func->code);
    while (low < high) {
        uint32 mid = low + (high - low) / 2;

        if (func->block_ends[mid].start < start)
            low = mid + 1;
        else if (func->block_ends[mid].start > start)
            high = mid;
        else
            return func->block_ends + mid;
    }
    return NULL;
}

bool
wasm_loader_lookup_block_end(BlockAddr *block_addr_cache,
                             const WASMFunction *func, const uint8 *start_addr,
                             uint8 **p_else_addr, uint8 **p_end_addr)
{
    const WASMBlockEnd *entry = find_block_end(func, start_addr);
    BlockAddr found;

    if (!entry)
        return false;
    found.start_addr = start_addr;
    found.else_addr =
        entry->else_offset ? func->code + entry->else_offset : NULL;
    found.end_addr = func->code + entry->end;
    wasm_loader_cache_block_addr(block_addr_cache, &found);
    *p_else_addr = found.else_addr;
    *p_end_addr = found.end_addr;
    return true;
}
#endif
