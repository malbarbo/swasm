/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* What reference/ answers. The types are as in reference/src/lib.rs. */

#ifndef FUZZ_REFERENCE_H
#define FUZZ_REFERENCE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum Verdict { REFUSED, ACCEPTED, PAST_LIMIT };

enum Cause {
    ZERO_IN_NAME = 1 << 0,
    SPECTEST = 1 << 1,
    NON_NULL_TABLE = 1 << 2,
    WASI = 1 << 3,
    WASI_WITHOUT_MEMORY = 1 << 4,
    EXACT_FUNC = 1 << 5,
    LARGE_FUNC = 1 << 6,
};

struct Answer {
    enum Verdict verdict;
    uint32_t causes;
    char message[256];
};

/* What wasmparser says of the module */
struct Answer
reference_answer(const uint8_t *module, size_t size, bool classic);

/* Writes the module that the choices make, and returns its size, or 0 if they
   make none */
size_t
generate_module(const uint8_t *choices, size_t size, uint32_t fuel,
                uint8_t *module, size_t capacity);

/* Writes what the module does in wasmtime, as the functions of engine.h */
void
run_wasmtime(const uint8_t *module, size_t size, int32_t fuel, char *record,
             size_t capacity);

/* Whether the loader may refuse a valid module with this message, if it has
   these causes */
bool
is_allowed_refusal(const char *message, uint32_t causes);

#endif /* end of FUZZ_REFERENCE_H */
