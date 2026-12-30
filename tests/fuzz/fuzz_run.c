/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* What libFuzzer runs for each input, which is the choices of the generator of
   modules. The module that they make runs in the two interpreters, and what it
   does in each one is compared. */

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "engine.h"

/* As in reference/src/lib.rs */
size_t
generate_module(const uint8_t *choices, size_t size, uint8_t *module,
                size_t capacity);

#define MODULE_SIZE ((size_t)1 << 20)

static uint8_t module[MODULE_SIZE];
static char fast_record[RECORD_SIZE], classic_record[RECORD_SIZE];

/* What run.py sets. They are not options, as libFuzzer refuses those that it
   does not know, and not in the input, as it would learn them. */

/* The inputs are modules */
static bool takes_modules;
/* Where to write the module of an input */
static const char *module_path;
/* Print the counts at the end */
static bool prints_counts;

static struct {
    unsigned modules;
    unsigned refused;
    unsigned no_stack;
    struct Counts of_calls;
} counts;

static void
print_counts(void)
{
    fprintf(stderr,
            "counts: %u modules, %u refused, %u with no stack, %u calls, %u "
            "ended\n",
            counts.modules, counts.refused, counts.no_stack,
            counts.of_calls.calls, counts.of_calls.ended);
}

/* A line of a record without its numbers and values, as one mistake gives many
   of them */
static void
print_event(const char *line)
{
    int length = (int)strcspn(line, "\n"), name = (int)strcspn(line, " :\n");
    const char *trap = strstr(line, ": trap: ");

    if (trap && trap < line + length)
        fprintf(stderr, " | %.*s", (int)(line + length - trap - 2), trap + 2);
    else if (strncmp(line, "function", 8) != 0
             && strncmp(line, "global", 6) != 0
             && strncmp(line, "table", 5) != 0
             && strncmp(line, "memory", 6) != 0)
        fprintf(stderr, " | %.*s", length, line);
    else
        fprintf(stderr, " | a value of a %.*s", name, line);
}

/* A finding, for run.py. The first line that is not the same tells one finding
   from another. */
static void
different(const char *what, const char *left, const char *right)
{
    const char *left_line = left, *right_line = right;

    while (*left && *left == *right) {
        if (*left == '\n') {
            left_line = left + 1;
            right_line = right + 1;
        }
        left++;
        right++;
    }
    fprintf(stderr, "finding: %s", what);
    print_event(left_line);
    print_event(right_line);
    fprintf(stderr, "\n");
    abort();
}

/* Their frames have other sizes, so only one of them may have an overflow */
static bool
has_no_stack(void)
{
    return strstr(fast_record, NO_STACK) || strstr(classic_record, NO_STACK);
}

static void
run(const uint8_t *bytes, size_t size)
{
    struct Counts same = { 0 };

    run_fast(bytes, (uint32_t)size, fast_record, &counts.of_calls);
    run_classic(bytes, (uint32_t)size, classic_record, &same);
    counts.modules++;
    counts.refused += strncmp(fast_record, "load: ", 6) == 0;
    if (strcmp(fast_record, classic_record) == 0)
        return;
    if (has_no_stack()) {
        counts.no_stack++;
        return;
    }
    fprintf(stderr, "--- fast\n%s--- classic\n%s", fast_record, classic_record);
    different("the interpreters differ", fast_record, classic_record);
}

/* Only the classic interpreter takes the legacy exceptions. The same answer
   from both means that the linker gave them the same functions. */
static void
check_that_they_are_two(void)
{
    /* (module (func (export "f") try catch_all end)) */
    static const uint8_t legacy[] = {
        0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, /* the version */
        0x01, 0x04, 0x01, 0x60, 0x00, 0x00,             /* the type */
        0x03, 0x02, 0x01, 0x00,                         /* the function */
        0x07, 0x05, 0x01, 0x01, 0x66, 0x00, 0x00,       /* the export */
        0x0a, 0x08, 0x01, 0x06, 0x00, 0x06, 0x40, 0x19, 0x0b, 0x0b
    };
    struct Counts none = { 0 };

    run_fast(legacy, sizeof(legacy), fast_record, &none);
    run_classic(legacy, sizeof(legacy), classic_record, &none);
    if (strncmp(fast_record, "load: ", 6) != 0
        || strcmp(classic_record, "function 0:\n") != 0) {
        fprintf(stderr, "the two interpreters are one:\n%s%s", fast_record,
                classic_record);
        exit(1);
    }
}

int
LLVMFuzzerInitialize(int *argc, char ***argv)
{
    (void)argc;
    (void)argv;
    takes_modules = getenv("FUZZ_TAKES_MODULES") != NULL;
    module_path = getenv("FUZZ_MODULE_PATH");
    prints_counts = getenv("FUZZ_PRINTS_COUNTS") != NULL;
    check_that_they_are_two();
    if (prints_counts)
        atexit(print_counts);
    return 0;
}

static void
write_module(size_t size)
{
    FILE *file = fopen(module_path, "wb");

    if (!file || fwrite(module, 1, size, file) != size || fclose(file) != 0) {
        perror(module_path);
        exit(1);
    }
}

int
LLVMFuzzerTestOneInput(const uint8_t *input, size_t size)
{
    size_t module_size;

    if (takes_modules) {
        /* libFuzzer runs an empty input first */
        if (size > 0)
            run(input, size);
        return 0;
    }
    module_size = generate_module(input, size, module, sizeof(module));
    if (module_size == 0)
        return -1;
    if (module_path)
        write_module(module_size);
    run(module, module_size);
    return 0;
}
