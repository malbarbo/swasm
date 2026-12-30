/*
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* What libFuzzer runs for each input, which is the choices of the generator of
   modules. The module that they make runs in the two interpreters, and what it
   does in each one is compared. A few modules run in wasmtime too, which takes
   longer than all the rest, and all of them if run.py asks for it. */

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "engine.h"
#include "reference.h"

#define WASMTIME_SAMPLE 8

#define MODULE_SIZE ((size_t)1 << 20)

static uint8_t module[MODULE_SIZE];
static char fast_record[RECORD_SIZE], classic_record[RECORD_SIZE];
static char wasmtime_record[RECORD_SIZE];

/* What run.py sets. They are not options, as libFuzzer refuses those that it
   does not know, and not in the input, as it would learn them. */

/* The inputs are modules */
static bool takes_modules;
/* Where to write the module of an input */
static const char *module_path;
/* Compare all with wasmtime, and not one in WASMTIME_SAMPLE */
static bool asks_wasmtime;
/* Print the counts at the end */
static bool prints_counts;

static struct {
    unsigned modules;
    unsigned refused;
    /* What was not compared to its end, for each reason */
    unsigned no_stack;
    unsigned no_memory;
    struct Counts of_calls;
} counts;

static void
print_counts(void)
{
    fprintf(
        stderr,
        "counts: %u modules, %u refused, %u with no stack, %u with no memory, "
        "%u calls, %u ended\n",
        counts.modules, counts.refused, counts.no_stack, counts.no_memory,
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
    /* abort() does not call it */
    if (prints_counts)
        print_counts();
    abort();
}

/* Ends both records before the first line in which one of them has the word:
   what comes after it depends on how much of the call ran. Returns whether
   there is one. */
static bool
end_before(const char *word, char *left, char *right)
{
    while (*left && *right) {
        char *left_end = left + strcspn(left, "\n");
        char *right_end = right + strcspn(right, "\n");
        char *left_word = strstr(left, word), *right_word = strstr(right, word);

        if ((left_word && left_word < left_end)
            || (right_word && right_word < right_end)) {
            *left = *right = '\0';
            return true;
        }
        left = *left_end ? left_end + 1 : left_end;
        right = *right_end ? right_end + 1 : right_end;
    }
    return false;
}

static void
compare(const char *what, const char *left_name, const char *left,
        const char *right_name, const char *right)
{
    if (strcmp(left, right) == 0)
        return;
    fprintf(stderr, "--- %s\n%s--- %s\n%s", left_name, left, right_name, right);
    different(what, left, right);
}

/* The message of a loader that refuses the module, or NULL if it takes it */
static const char *
refusal_of(const char *record)
{
    static const char load[] = "load: ";

    return strncmp(record, load, sizeof(load) - 1) == 0
               ? record + sizeof(load) - 1
               : NULL;
}

/* An array.copy to a place out of bounds, from a null, has two reasons to trap.
   The specification looks at the null first, and wasmtime at the bounds. This
   gives wasmtime's record the trap of ours in the lines with the two. */
static void
allow_order_of_traps(const char *ours, char *wasmtime)
{
    /* After "trap" or "instantiation" */
    static const char null[] = ": null\n";
    static const char bounds[] = ": out of array bounds\n";
    const size_t null_length = sizeof(null) - 1;
    const size_t bounds_length = sizeof(bounds) - 1;

    while (*ours && *ours == *wasmtime) {
        if (strncmp(ours, null, null_length) == 0
            && strncmp(wasmtime, bounds, bounds_length) == 0) {
            char *rest = wasmtime + bounds_length;

            memcpy(wasmtime, null, null_length);
            memmove(wasmtime + null_length, rest, strlen(rest) + 1);
        }
        ours++;
        wasmtime++;
    }
}

static void
compare_with_wasmtime(const uint8_t *bytes, size_t size)
{
    const char *refusal = refusal_of(fast_record);

    run_wasmtime(bytes, size, FUEL, wasmtime_record, sizeof(wasmtime_record));
    if (refusal) {
        struct Answer answer = reference_answer(bytes, size, false);

        /* The line ends the record */
        fast_record[strlen(fast_record) - 1] = '\0';
        if (is_allowed_refusal(refusal, answer.causes))
            return;
    }
    /* Each engine has its own heap, and its own size of an object */
    if (end_before(NO_MEMORY, fast_record, wasmtime_record))
        counts.no_memory++;
    if (end_before(NO_STACK, fast_record, wasmtime_record))
        counts.no_stack++;
    allow_order_of_traps(fast_record, wasmtime_record);
    compare("wasmtime differs", "fast", fast_record, "wasmtime",
            wasmtime_record);
}

/* It depends only on the module, so that an input always does the same */
static bool
is_in_sample(const uint8_t *bytes, size_t size)
{
    uint32_t hash = 0;
    size_t i;

    for (i = 0; i < size; i++)
        hash = hash * 31 + bytes[i];
    return (hash >> 16) % WASMTIME_SAMPLE == 0;
}

static void
run(const uint8_t *bytes, size_t size)
{
    struct Counts same = { 0 };
    bool no_stack;

    run_fast(bytes, (uint32_t)size, fast_record, &counts.of_calls);
    run_classic(bytes, (uint32_t)size, classic_record, &same);
    counts.modules++;
    counts.refused += refusal_of(fast_record) != NULL;
    /* Their frames have other sizes, so only one of them may have an overflow
     */
    no_stack = end_before(NO_STACK, fast_record, classic_record);
    counts.no_stack += no_stack;
    compare("the interpreters differ", "fast", fast_record, "classic",
            classic_record);
    if (!no_stack && (asks_wasmtime || is_in_sample(bytes, size)))
        compare_with_wasmtime(bytes, size);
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
    if (!refusal_of(fast_record)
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
    asks_wasmtime = getenv("FUZZ_ASKS_WASMTIME") != NULL;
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
    module_size = generate_module(input, size, FUEL, module, sizeof(module));
    if (module_size == 0)
        return -1;
    if (module_path)
        write_module(module_size);
    run(module, module_size);
    return 0;
}
