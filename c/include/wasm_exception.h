/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#ifndef _WASM_EXCEPTION_H
#define _WASM_EXCEPTION_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Each exception of the runtime, with its text. The number says what happened,
   and the text is only for who reads it. */
/* clang-format off */
#define WASM_EXCEPTIONS(X) \
    /* The code */ \
    X(WASM_EXCE_UNREACHABLE, "unreachable") \
    X(WASM_EXCE_MEMORY_OUT_OF_BOUNDS, "out of bounds memory access") \
    X(WASM_EXCE_TABLE_OUT_OF_BOUNDS, "out of bounds table access") \
    X(WASM_EXCE_ARRAY_OUT_OF_BOUNDS, "out of bounds array access") \
    X(WASM_EXCE_STRING_OUT_OF_BOUNDS, "string offset out of bounds") \
    X(WASM_EXCE_INTEGER_DIVIDE_BY_ZERO, "integer divide by zero") \
    X(WASM_EXCE_INTEGER_OVERFLOW, "integer overflow") \
    X(WASM_EXCE_INVALID_CONVERSION, "invalid conversion to integer") \
    X(WASM_EXCE_UNDEFINED_ELEMENT, "undefined element") \
    X(WASM_EXCE_UNINITIALIZED_ELEMENT, "uninitialized element") \
    X(WASM_EXCE_CALL_TYPE_MISMATCH, "indirect call type mismatch") \
    X(WASM_EXCE_CAST_FAILURE, "cast failure") \
    X(WASM_EXCE_ARRAY_TYPE_MISMATCH, "array type mismatch") \
    X(WASM_EXCE_ARRAY_TOO_SMALL, "array space is insufficient") \
    X(WASM_EXCE_NULL_FUNCTION, "null function reference") \
    X(WASM_EXCE_NULL_STRUCT, "null structure reference") \
    X(WASM_EXCE_NULL_ARRAY, "null array reference") \
    X(WASM_EXCE_NULL_I31, "null i31 reference") \
    X(WASM_EXCE_NULL_STRING, "null string reference") \
    X(WASM_EXCE_NULL_EXCEPTION, "null exception reference") \
    X(WASM_EXCE_NULL_REFERENCE, "null reference") \
    X(WASM_EXCE_UNALIGNED_ATOMIC, "unaligned atomic") \
    X(WASM_EXCE_UNALIGNED_MEMORY, "unaligned memory access") \
    X(WASM_EXCE_NOT_SHARED_MEMORY, "expected shared memory") \
    X(WASM_EXCE_ISOLATED_SURROGATE, "isolated surrogate is seen") \
    X(WASM_EXCE_ENCODE_FAILED, "encode failed") \
    X(WASM_EXCE_STRINGREF_ENCODE_FAILED, "stringref encode failed") \
    /* An exception of wasm that nothing caught */ \
    X(WASM_EXCE_UNCAUGHT, "uncaught wasm exception") \
    X(WASM_EXCE_THROWN_BY_CXX, "exception thrown by stdc++") \
    X(WASM_EXCE_UNCAUGHT_OF_OTHER_HEAP, "exception of another GC heap") \
    /* The stacks */ \
    X(WASM_EXCE_OPERAND_STACK_OVERFLOW, "wasm operand stack overflow") \
    X(WASM_EXCE_NATIVE_STACK_OVERFLOW, "native stack overflow") \
    X(WASM_EXCE_AUX_STACK_OVERFLOW, "wasm auxiliary stack overflow") \
    X(WASM_EXCE_AUX_STACK_UNDERFLOW, "wasm auxiliary stack underflow") \
    /* No memory, of the runtime or of the heap of the collector */ \
    X(WASM_EXCE_ALLOCATE_MEMORY, "allocate memory failed") \
    X(WASM_EXCE_OUT_OF_MEMORY, "out of memory") \
    X(WASM_EXCE_CREATE_RTT_TYPE, "create rtt type failed") \
    X(WASM_EXCE_CREATE_RTT_OBJECT, "create rtt object failed") \
    X(WASM_EXCE_CREATE_STRUCT, "create struct object failed") \
    X(WASM_EXCE_CREATE_ARRAY, "create array object failed") \
    X(WASM_EXCE_CREATE_FUNC, "create func object failed") \
    X(WASM_EXCE_CREATE_EXTERNREF, "create externref object failed") \
    X(WASM_EXCE_CREATE_EXTERN, "create extern object failed") \
    X(WASM_EXCE_CREATE_ANYREF, "create anyref object failed") \
    X(WASM_EXCE_CREATE_EXCEPTION, "create exception object failed") \
    X(WASM_EXCE_CREATE_STRING, "create string object failed") \
    X(WASM_EXCE_CREATE_STRINGREF, "create stringref failed") \
    X(WASM_EXCE_CREATE_STRINGVIEW_WTF8, "create stringview wtf8 failed") \
    X(WASM_EXCE_CREATE_STRINGVIEW_WTF16, "create stringview wtf16 failed") \
    X(WASM_EXCE_CREATE_STRINGVIEW_ITER, "create stringview iter failed") \
    X(WASM_EXCE_CREATE_EXEC_ENV, "create singleton exec_env failed") \
    X(WASM_EXCE_WAIT_NODE, "failed to create wait node") \
    X(WASM_EXCE_WAIT_COND, "failed to init wait cond") \
    X(WASM_EXCE_WAIT_INFO, "failed to acquire wait_info") \
    /* The end that the host or the program asks for */ \
    X(WASM_EXCE_TERMINATED, "terminated by user") \
    X(WASM_EXCE_STOPPED, "stopped") \
    X(WASM_EXCE_PROC_EXIT, "wasi proc exit") \
    X(WASM_EXCE_PROC_RAISE, "wasi proc raise") \
    X(WASM_EXCE_INSTRUCTION_LIMIT, "instruction limit exceeded") \
    X(WASM_EXCE_CALL_ENDED, "the call ended before its results") \
    /* A function of the host, or the call of one */ \
    X(WASM_EXCE_HOST, "exception of the host") \
    X(WASM_EXCE_HOST_UNKNOWN, "native function throw unknown exception") \
    X(WASM_EXCE_UNLINKED_FUNCTION, "failed to call unlinked import function") \
    X(WASM_EXCE_NATIVE_RESULTS, "native function with several results is not supported") \
    X(WASM_EXCE_NATIVE_ARGUMENTS, "the argument number of native function exceeds maximum") \
    X(WASM_EXCE_NATIVE_V128, "v128 is not supported in a raw native function") \
    X(WASM_EXCE_NATIVE_PARAM_TYPE, "unsupported param type") \
    X(WASM_EXCE_NATIVE_RESULT_TYPE, "unsupported result type") \
    X(WASM_EXCE_CONVERT_ARGUMENTS, "the arguments conversion is failed") \
    X(WASM_EXCE_CONVERT_RESULTS, "the result conversion is failed") \
    X(WASM_EXCE_C_API_RESULTS, "argv_to_results failed") \
    /* A call from the host */ \
    X(WASM_EXCE_UNKNOWN_FUNCTION, "unknown function") \
    X(WASM_EXCE_UNKNOWN_TABLE, "unknown table") \
    X(WASM_EXCE_LOOKUP_FUNCTION, "lookup function failed") \
    X(WASM_EXCE_LOOKUP_GLOBAL, "lookup global failed") \
    X(WASM_EXCE_LOOKUP_MAIN, "lookup main function failed") \
    X(WASM_EXCE_LOOKUP_ENTRY, "lookup the entry point symbol (like main, _main, __main_argc_argv) failed") \
    X(WASM_EXCE_LOOKUP_WASI_ENTRY, "lookup the entry point symbol (like _start, main, _main, __main_argc_argv) failed") \
    X(WASM_EXCE_MAIN_TYPE, "invalid function type of main function") \
    X(WASM_EXCE_ARGUMENT, "invalid input argument") \
    X(WASM_EXCE_INPUT_COUNT, "invalid input argument count") \
    X(WASM_EXCE_ARGUMENT_COUNT, "invalid argument count") \
    X(WASM_EXCE_FUNCTION_OBJECT, "invalid function object") \
    X(WASM_EXCE_EXEC_ENV, "invalid exec env") \
    X(WASM_EXCE_THREAD_SIGNAL, "thread signal env not inited") \
    X(WASM_EXCE_UNINITIALIZED_MEMORY, "uninitialized memory") \
    X(WASM_EXCE_APP_HEAP_CORRUPTED, "app heap corrupted") \
    /* Code that the interpreter does not run */ \
    X(WASM_EXCE_INVALID_FUNCTION, "invalid function") \
    X(WASM_EXCE_UNSUPPORTED_OPCODE, "unsupported opcode") \
    X(WASM_EXCE_UNSUPPORTED_SIMD_OPCODE, "unsupported SIMD opcode") \
    X(WASM_EXCE_BLOCK_ADDRESS, "find block address failed") \
    X(WASM_EXCE_LOCAL_TYPE, "invalid local type") \
    X(WASM_EXCE_THROW_HANDLER, "WASM_OP_THROW found unexpected handler type") \
    X(WASM_EXCE_THROW_LABEL, "unexpected or invalid label in THROW or RETHROW when searching a catch handler")
/* clang-format on */

typedef enum WASMExceptionId {
    /* there is no exception */
    WASM_EXCE_NONE = 0,
#define WASM_EXCEPTION_ID(id, text) id,
    WASM_EXCEPTIONS(WASM_EXCEPTION_ID)
#undef WASM_EXCEPTION_ID
        WASM_EXCE_COUNT
} WASMExceptionId;

typedef enum WASMErrorKind {
    /* the module is not valid or does not link, or what the host gave is wrong,
       such as a directory */
    WASM_ERROR_INVALID = 0,
    /* no memory, or no room for more functions */
    WASM_ERROR_NO_MEMORY,
    /* the code of the module stopped, or a segment or a constant before it */
    WASM_ERROR_TRAP,
    /* a valid module that passes a limit of the loader */
    WASM_ERROR_LIMIT,
    /* there is no value for an import: of wasm_runtime_load_linked */
    WASM_ERROR_NO_IMPORT,
    /* the value of an import is not of its type: of wasm_runtime_load_linked */
    WASM_ERROR_IMPORT_TYPE
} WASMErrorKind;

/* A limit of the loader, which the specification does not have */
typedef enum WASMLimit {
    WASM_LIMIT_NONE = 0,
    /* the cells of 32 bits that the parameters of a function take */
    WASM_LIMIT_PARAMETERS,
    /* and its results */
    WASM_LIMIT_RESULTS,
    /* the fields of a struct */
    WASM_LIMIT_FIELDS,
    /* the parameters and the results of a function with the index of a type */
    WASM_LIMIT_TYPE_REFERENCES,
    /* the types that are equal */
    WASM_LIMIT_EQUAL_TYPES,
    /* the types of a recursive group */
    WASM_LIMIT_GROUP_TYPES,
    /* the types over a type */
    WASM_LIMIT_TYPE_DEPTH,
    /* the cells that the parameters and the locals of a function take */
    WASM_LIMIT_LOCALS,
    /* the cells of the operands of a function at one time */
    WASM_LIMIT_OPERAND_STACK,
    /* the blocks inside one another */
    WASM_LIMIT_BLOCKS,
    /* the cells of a function in the fast interpreter: of its parameters, its
       locals and its operands */
    WASM_LIMIT_FUNCTION_SIZE
} WASMLimit;

/* Why a module was not loaded or instantiated */
typedef struct WASMError {
    WASMErrorKind kind;
    /* of a WASM_ERROR_TRAP, or WASM_EXCE_NONE */
    WASMExceptionId exception;
    /* of a WASM_ERROR_LIMIT, or WASM_LIMIT_NONE */
    WASMLimit limit;
    /* where the reason begins in the text, after what failed */
    uint32_t reason;
    /* only for who reads it, and cut if it does not fit */
    char text[256];
} WASMError;

#ifdef __cplusplus
}
#endif

#endif /* end of _WASM_EXCEPTION_H */
