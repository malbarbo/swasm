/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* The runtime of one input, whose allocations are counted. */

#ifndef FUZZ_RUNTIME_H
#define FUZZ_RUNTIME_H

#include <stdint.h>

/* The allocation that fails, counted from 1, or 0 */
extern unsigned failing;

/* Ends the process. run.py reads what it prints, and the first function of the
   stack that is in c/ */
void
finding(const char *what);

/* The types of the GC and the registered modules are of the process: a runtime
   for each module makes a finding happen again alone. A gc_heap_size of 0 is
   the default. */
void
start_runtime(uint32_t gc_heap_size);

/* A block that is left is a finding */
void
end_runtime(void);

#endif /* end of FUZZ_RUNTIME_H */
