/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* What runs a module and says what it did. Each engine writes the same text for
   the same answer, a line for each event, and the words below for what has
   another text in each one. */

#ifndef FUZZ_ENGINE_H
#define FUZZ_ENGINE_H

#include <stddef.h>
#include <stdint.h>

/* The fuel that each call starts with. The generator counts a call and an
   iteration of a loop as one. */
#if GC_IN_EVERY_ALLOCATION != 0
/* Each collection looks at the frames of all the calls */
#define FUEL 100
#else
#define FUEL 1000
#endif

#define RECORD_SIZE ((size_t)1 << 20)

/* An engine has no more stack, or no more memory for an object */
#define NO_STACK "no stack"
#define NO_MEMORY "no memory"

struct Counts {
    unsigned calls;
    /* Those that end with no trap */
    unsigned ended;
};

/* Writes in `record`, of RECORD_SIZE bytes, what the module does. If its last
   export is a mutable i32, that is the fuel. */
void
run_fast(const uint8_t *module, uint32_t size, char *record,
         struct Counts *counts);
void
run_classic(const uint8_t *module, uint32_t size, char *record,
            struct Counts *counts);

#endif /* end of FUZZ_ENGINE_H */
