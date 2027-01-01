# Failures by number

Status: draft

On 2026-12-31 the user decided that swasm can not depend on the text of a failure.

## Goal

The kind of a failure is a value, which the place that finds the failure gives and the
compiler checks. No code of the crate or of the C reads the text of an exception or of an
error to choose what to do. The text is only for people, and can change with no other effect.

Not here: new kinds of trap in the public API of the crate, and the exception that is of the
instance while the flags that end the code are of the `ExecEnv` (`PENDING.md`).

## The problem

The C raises an exception with a string, in 303 places with 81 texts, and returns the error of
a load or an instantiation as a string in a buffer. It has the numbers, `EXCE_*` of
`wasm_runtime.h`, with a table of their texts, but two calls use them, and the number is not
kept. So these read the text:

- `TrapKind::of` and `Failure::of` of the crate, which tell a trap from another, and a module
  that did not fit in the memory from one that is not valid.
- `has_uncaught_wasm_exception` and `wasm_take_exception`, to know a wasm exception and one of
  C++, and `execute_main`, to know a `proc_exit`. They look for a part of the text, so a host
  function that raises a text with that part is taken for it.

A text that changes in the C makes the crate give another kind, with no error. Most are seen
by a test, as the tests of the crate raise each kind, but not all, such as "too many linked
functions". By reading, one is wrong today: with no memory for an `rtt` type at load, the C
says "create rtt type failed", and the crate returns `Error::Invalid` and not `Error::Full`.

## Options

1. **A number for each exception, and a kind for each error** (chosen). A place that raises
   an exception names it, and the text is in one table. An error is a struct with its kind and
   its text. It changes many lines, each a small change that the compiler checks.
2. **A kind beside the text**, in each call. The same number of lines, and the same text in
   20 places could have two kinds.
3. **A thread-local with the last kind**, set where the text is. Few lines, but nothing tells
   who forgets to set it or to clear it, which is the defect that this plan ends.
4. **A test that the texts are still in the C.** The user refused it: the crate would still
   depend on them.

## Design

**The exceptions.** A list in a header of its own, `c/include/wasm_exception.h`, has each
exception once, with its number and its text:

    #define WASM_EXCEPTIONS(X)                                  \
        X(WASM_EXCE_UNREACHABLE, "unreachable")                 \
        X(WASM_EXCE_MEMORY_OUT_OF_BOUNDS, "out of bounds memory access") \
        ...

It gives the enum `WASMExceptionId` and the table of the texts, so the two can not differ. 0
is `WASM_EXCE_NONE`. It takes the place of `EXCE_*`. Texts that say the same get one number.

An instance has a `WASMException`, the number and the text, in place of `cur_exception`, and
there is an exception if the number is not 0. What copies the text today copies the struct:
`wasm_exec_env_restore_module_inst`, `spread_exception` of the thread manager, and
`wasm_copy_exception`.

`wasm_set_exception(instance, id)` takes the number, and no text. A text made at run time,
such as the one of an import that is not linked, goes with its number to
`wasm_set_exception_text(instance, id, text)`. A `NULL` no longer clears: that is
`wasm_clear_exception`.

**The functions of the host.** `wasm_runtime_set_exception(instance, text)` stays, and gives
`WASM_EXCE_HOST`, whatever the text. So a text of the host is never one of the runtime.
`wasm_runtime_set_exception_id(instance, id)` is for a host that means one of the list: the
crate for a null function, and `tests/libs` for an exception of C++.
`wasm_runtime_get_exception_id(instance)` gives the number. `wasm_runtime_get_exception` and
`wasm_runtime_copy_exception` give the same text as today, with "Exception: " before it.

**The errors.** In the same header:

    typedef enum WASMErrorKind {
        WASM_ERROR_INVALID,   /* the module is not valid or does not link */
        WASM_ERROR_NO_MEMORY, /* no memory, or a limit of the runtime */
        WASM_ERROR_TRAP       /* its code stopped, or a segment or a constant before it */
    } WASMErrorKind;

    typedef struct WASMError {
        WASMErrorKind kind;
        WASMExceptionId exception; /* of a WASM_ERROR_TRAP, or WASM_EXCE_NONE */
        char text[256];
    } WASMError;

A `WASMError *error` takes the place of each `char *error_buf, uint32 error_buf_size`, in 273
declarations and 932 uses, and can be `NULL`, as the buffer can. `set_error_buf` becomes
`set_error(error, text)`, which is `WASM_ERROR_INVALID`, with `set_error_no_memory(error,
text)` and `set_error_trap(error, id)`. The public functions change too, so that there is one
way to get an error.

**The crate.** `ffi.rs` has the three types, with the numbers as constants. `TrapKind::of`
takes the number, and so does `Failure::of`, whose work is then only to give a name to the
kind. A number that is not known is `TrapKind::Other`. `UNCAUGHT` and the cut of
"Exception: " go away. A test in Rust compares each constant with the C, through a function
that gives the text of a number, so that a number that moves is seen. The public API does not
change, nor does any text.

## Steps

Each step is a commit that passes the checks, with its tests.

1. `classic:`, `fast:` and the rest in one commit, as the type of `wasm_set_exception`
   changes: give each exception its number. No text changes. The tests that compare texts
   stay, and say so. A new test reads the number of each exception that a module can raise, in
   both interpreters, and after a call between instances and in another thread.
2. `gc:` ask for the number, and not for a part of the text, in
   `has_uncaught_wasm_exception`, `wasm_take_exception` and `execute_main`. The tests raise,
   from a host function, a text with each of the parts, which is taken for the other today.
3. `loader:` return the error of a load and of an instantiation in a `WASMError`. The tests
   ask for the kind, with an allocator that fails at each allocation of a load and of an
   instantiation: each failure is `WASM_ERROR_NO_MEMORY`, or a trap of a full heap.
4. `crate:` know a failure by its number. The test of the `rtt` type comes from step 3.
5. `pending:` take the item out.

At the end: `/code-review medium` and `/simplify`, `check.py --slow`, `--coverage` and
`--sanitize`, `accept.py run` on its three interpreters and with `--test-gc 97`, the crate on
Windows and aarch64, and the speed.

## Risks

- **Speed.** The raise of a trap is out of the path of an instruction, but the code of the
  interpreters changes in 229 places, which can move what GCC puts in registers.
  `tests/programs/run.py` measures before and after step 1, as "Conventions in the code" of
  `AGENTS.md` says.
- **A memory failure with the kind of an invalid module.** Nothing but a person says which
  error is which. The test with the allocator that fails finds the ones that a test module
  reaches, and the review reads the others.
- **Who uses the C.** The functions that load and instantiate change. The names and the
  directories of WASI changed in the same way.
- **The builds that no suite makes**, with features such as the debug of the memory: they are
  compiled apart, as plan 006 did.

## Open decisions

1. The public functions of the C that load and instantiate take a `WASMError *` in place of
   the buffer and its size (recommended), or keep them, with functions of another name for who
   wants the kind.
