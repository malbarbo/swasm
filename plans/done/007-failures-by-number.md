# Failures by number

Status: done, on 2026-12-31, from `bde08d0` to `38467fb`

Reviewed, by a subagent, which checked each claim against the code and ran probes
over the C of the crate, with no prototype of the change. It found that the trap of the C API
and a wasm exception that a host sets again need their number, and that a full memory at the
first call of a function, and not at load, is what the crate gets wrong today. It made the
Rust change with the C in step 3, and added the step of the tests and the second decision. The step of the limits came
with that decision, and no reviewer saw it.

On 2026-12-31 the user decided that swasm can not depend on the text of a failure.

## Goal

The kind of a failure is a value, which the place that finds the failure gives and the
compiler checks. No code of the crate or of the C reads the text of an exception or of an
error to choose what to do. The text is only for people, and can change with no other effect.
The tests that choose by a text change too; those that check the text itself stay.

Not here: new kinds of trap in the public API of the crate, and the exception that is of the
instance while the flags that end the code are of the `ExecEnv` (`PENDING.md`).

## The problem

The C raises an exception with a string, in 303 places with 81 texts, in 7 more that name a
constant, and in 15 with a text made at run time. It returns the error of a load or an
instantiation as a string in a buffer. It has the numbers, `EXCE_*` of `wasm_runtime.h`, with
a table of their texts, but three calls use them, and the number is not kept. So these read
the text:

- `TrapKind::of` and `Failure::of` of the crate, which tell a trap from another, and a module
  that did not fit in the memory from one that is not valid, and `overflow_of`, which looks
  for the text of an exception that nothing caught.
- `has_uncaught_wasm_exception` and `wasm_take_exception`, to know a wasm exception and one of
  C++, and `execute_main`, to know a `proc_exit`. They look for a part of the text, so a host
  function that raises a text with that part is taken for it.
- In the tests, `trap_of` of `tests/fuzz/engine.c`, `wasm_try` of `tests/programs/wasm_try.c`,
  and three helpers of `tests/unit`: `trapping_start.h`, `limit_exceeded` of
  `instruction-metering` and `has_oob_exception` of `wasm-memory`.

Two things work today only because the text is read, and have to go on:

- A host function that calls wasm, keeps the text of the wasm exception that ended the call,
  clears it, and sets the text again: a `catch` still takes it. The tests of
  `exception-handling` do it (`set_exception_again`).
- A host function of the C API that returns the trap of a `wasm_func_call`: the text in the
  trap is set again, and a `catch` takes it. By a run; no test has it.

A text that changes in the C makes the crate give another kind, with no error. The tests of
the crate raise each kind, but not each text, such as most of those of a full heap. One is
wrong today, by a run with the definitions of the crate: a function is translated on its first
call, and with no memory for that the exception is "WASM module load failed: allocate memory
failed", or "... create rtt type failed", which the crate gives as `TrapKind::Other` and not
as `TrapKind::FullHeap`. At load, "create rtt type failed" is only of a build with
`WASM_ENABLE_LAZY_TRANSLATION=0`, which the crate is not, and "too many linked functions" only
of one without the GC.

## Options

1. **A number for each exception, and a kind for each error** (chosen). A place that raises
   an exception names it, and the text is in one table. An error is a struct with its kind and
   its text. It changes many lines, each a small change that the compiler checks, but for the
   ones that "Risks" names.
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

It gives the enum `WASMExceptionId`, and the table of the texts, which is in
`wasm_runtime_common.c`, so the two can not differ. 0 is `WASM_EXCE_NONE`. It takes the place
of `EXCE_*`. Each text gets a number, also when two say the same, such as "create rtt type
failed" and "create rtt object failed", as no text changes. The stop has two, "terminated by
user" and "stopped", and `WASM_STOP_MESSAGE` becomes the one of the build.
`WASM_EXCE_HOST` is for a text of the host.

An instance has a `WASMException`, the number and the text, in place of `cur_exception`, and
there is an exception if the number is not 0. What copies the text today copies the struct,
under the same locks: `wasm_exec_env_restore_module_inst`, `spread_exception` of the thread
manager, and `wasm_copy_exception`. `wasm_cluster_set_exception` and `wasm_clusters_stop` take
the struct, and `WASM_EXCE_NONE` in it clears.

`wasm_set_exception(instance, id)` takes the number, and no text. A text made at run time,
such as the one of an import that is not linked, goes with its number to
`wasm_set_exception_text(instance, id, text)`; each of the 15 gets a number too. A `NULL` no
longer clears: that is `wasm_clear_exception`, and `wasm_clear_exception_local` for the five
places that clear only the instance.

**A translation that fails on the first call.** `translate_function` gives the text of the
loader. Its number is `WASM_EXCE_OUT_OF_MEMORY` if the error is `WASM_ERROR_NO_MEMORY`, and
`WASM_EXCE_INVALID_FUNCTION` if not. Until step 3 gives the kind, it is the second.

**The functions of the host.** `wasm_runtime_set_exception(instance, text)` stays, and gives
`WASM_EXCE_HOST`, whatever the text. So a text of the host is never one of the runtime. With
`NULL` it still clears. The C itself calls it in 39 places with a text, such as
`runtime_malloc`, `execute_main` and `wasi_proc_exit`: they all go to `wasm_set_exception`.
`wasm_runtime_get_exception_id(instance)` gives the number, and
`wasm_runtime_set_exception_id(instance, id)` sets one of the list, with its text. It is for a
host that passes on a wasm exception that it kept, and for `__cxa_throw` of `tests/libs`. The
crate does not need it: a null function is `TrapKind::Other` with any number.
`wasm_runtime_get_exception` gives the same text as today, with "Exception: " before it.
`wasm_runtime_copy_exception`, which is not in `wasm_export.h`, copies the `WASMException`, so
that the number and the text are of the same exception.

**The C API.** A `wasm_trap_t` keeps the number: of the exception, if it comes from
`wasm_func_call` or from an instantiation that trapped, and `WASM_EXCE_HOST` if the host made
it with `wasm_trap_new` or there was no exception. `wasm_runtime_invoke_c_api_native` and the
quick one raise that number, with the text of the trap, as today.

**The errors.** In the same header:

    typedef enum WASMErrorKind {
        WASM_ERROR_INVALID,   /* the module is not valid or does not link, or what
                                 the host gave is wrong, such as a directory */
        WASM_ERROR_NO_MEMORY, /* no memory, or no room for more functions */
        WASM_ERROR_LIMIT,     /* a valid module that passes a limit of the loader */
        WASM_ERROR_TRAP       /* its code stopped, or a segment or a constant before it */
    } WASMErrorKind;

    typedef struct WASMError {
        WASMErrorKind kind;
        WASMExceptionId exception; /* of a WASM_ERROR_TRAP, or WASM_EXCE_NONE */
        WASMLimit limit; /* of a WASM_ERROR_LIMIT, or WASM_LIMIT_NONE */
        uint32_t reason; /* where the text begins after "... failed: " */
        char text[256];
    } WASMError;

A `WASMError *error` takes the place of each `char *error_buf, uint32 error_buf_size`, in 273
declarations and 932 uses of the pair, and can be `NULL`, as the buffer can. `set_error_buf`
becomes `set_error(error, text)`, which is `WASM_ERROR_INVALID`, with
`set_error_no_memory(error, text)` and `set_error_trap(error, id)`. There are eight of
them today, in five files, most with a text before the reason, and the places that write in
the buffer with `snprintf`, in the loader, WASI, the GC and the C API, use them too. The
public functions change too, so that there is one way to get an error.

`reason` is there because the crate gives the text without "WASM module instantiate failed: "
and "Exception: " for a trap and for no memory, and with it for a module that is not valid. It
cuts the text at a " failed: " today, which the path of a directory can have.

Which kind has what is not plain:

- A start function that stops is a trap, with the number of the exception of the instance,
  also "the call ended before its results" of `wasm_explain_failed_call`, and no memory for
  the stack of the start.
- "create struct object failed" and the like, in a constant expression, are a trap, as today.
- "cannot use the stdin", "error inserting preopen fd" and "store address failed" of WASI are
  of a wrong value and of no memory, in one condition: it is split, with the same text.
  "init fd table failed" and the three like it are no memory.
- "failed to register sub module" is no memory.
- `wasm_runtime_load_depended_module` says nothing of a module of another format, and its
  caller then logs a buffer that nothing wrote. It gets a text.

**The limits.** `WASMLimit` has one number for each: the cells of the parameters and those of
the results of a function, the fields of a struct, the references in a type, the types that
are equal, the types of a group, the depth of a type, the cells of the locals, the operand
stack, the nested blocks and the size of the code that the fast interpreter makes. The crate
gives them as `Error::Limit(Limit)`, and `Error::Full` is then only of no memory. What the
specification refuses stays invalid, such as two super types or 2^32 locals, and so does
what swasm does not have, such as an opcode. This is the one change of the public API.

**The crate.** `ffi.rs` has the three types, with the numbers that it uses as constants.
`TrapKind::of` takes the number, and so does `Failure::of`, whose work is then only to give a
name to the kind. A number that is not known is `TrapKind::Other`. Today any "create ...
failed" is `FullHeap`, so each number with such a text is too, with "create singleton exec_env
failed". `UNCAUGHT` goes away. The cut of "Exception: " stays in one place: it only changes
what a person reads.

A test in Rust compares each constant with the C, so that a number that moves is seen. It asks
`wasm_exception_name(id)`, which the list also makes, for the name of the number, such as
`WASM_EXCE_UNREACHABLE`, and not for the text, which would have to stay the same. But for
the limits, the public API does not change, nor does any text. One kind changes: no memory for the first call of a
function is `FullHeap`.

**The tests that stay with the text.** Those of `tests/unit` that expect a text, `runtest.py`,
which compares with the text of the specification, and `accept.py`, which compares an output.
The runner only prints. `is_allowed_refusal` of `tests/fuzz/reference.c` compares the text of
a refusal with its list: one kind has all of them, and a text that changes is a finding, and
not a silence.

## Steps

Each step is a commit that passes the checks, with its tests.

1. `gc:` give each exception its number, in one commit, as the type of `wasm_set_exception`
   changes: the two interpreters, the runtime, the thread manager, WASI and the C API. No text
   changes, and what reads a text still does. The tests that compare texts stay, and say so. A
   new test reads the number of each exception that a module can raise, in both interpreters,
   and after a call between instances and in another thread. It is seen failing with a number
   changed by hand, as the function that it calls is new. `wasm_runtime_copy_exception` still
   gives the text, as the crate calls it: step 4 changes the two together.
2. `gc:` ask for the number, and not for a part of the text, in
   `has_uncaught_wasm_exception`, `wasm_take_exception` and `execute_main`. The trap of the C
   API keeps the number, and `__cxa_throw` and `set_exception_again` set one, in the same
   commit, or a `catch` no longer takes their exceptions. The tests raise, from a host
   function, a text with each of the parts, which is taken for the other today: for the wasm
   exception, after a call that threw. Another passes on the trap of a `wasm_func_call` in the
   C API, and passes today too.
3. `loader:` return the error of a load and of an instantiation in a `WASMError`. The same
   commit changes `ffi.rs`, `process.rs`, `instance.rs` and `run.rs`, as Rust does not see that
   the C has other parameters, and would give it a buffer of another shape; `Failure::of` still
   reads the text there. It also changes the files of the tests that have a buffer, about 45.
   The tests ask for the kind, with an allocator that fails at each allocation of a load and
   of an instantiation, as `load_failing_each_allocation` does: each failure is
   `WASM_ERROR_NO_MEMORY`, or a trap of a full heap. For the first call, it fails at each pair
   of allocations: a translation that fails is tried again, so one failure alone never gives
   "create rtt type failed". The number there is `WASM_EXCE_OUT_OF_MEMORY`.
4. `crate:` know a failure by its number. The tests of `error.rs`, `instance.rs` and `run.rs`
   that give a text give a number. It takes the item out of `PENDING.md`.
5. `loader:` tell each limit from the others, in the C and in the crate. Each has a test with
   a module at the limit, which loads, and one past it, or a reason why no module gets there.
6. `tests:` ask for the number in `engine.c`, `wasm_try.c` and the three helpers of
   `tests/unit`. The fuzzer is built, and run with `--case` on a module that traps, and no
   campaign. `accept.py` runs `wasm_try.c`.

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
- **A call of `wasm_runtime_set_exception` that is left in the C.** It compiles, and gives
  `WASM_EXCE_HOST`, so a full heap would be `TrapKind::Other`. After step 1, `grep` finds none
  in `c/` but the function itself.
- **A text given where a number goes** is an error in GCC 14, of the flake, and in clang, but
  only a warning in an older GCC.
- **Who uses the C.** The functions that load and instantiate change. The names and the
  directories of WASI changed in the same way.
- **The builds that no suite makes**: `SWASM_BUILD_INVOKE_NATIVE_GENERAL`, whose file raises
  an exception, the tracing of the memory and `WASI_TEST`. They are compiled apart, with
  `-fsyntax-only`, as plan 006 did.

## What was tried

On 2026-12-31, on x86-64, with programs over the C of `798dba5` with the definitions of the
crate, and no prototype of the change:

- An allocator that fails at each allocation of a load and of an instantiation, of a module
  with the GC, WASI, segments and a start. Each load that fails says "allocate memory failed".
  An instantiation also says "failed to allocate bitmaps", "create rtt object failed" and
  "cannot use the stdin", and the like of the other two.
- The same at the first call, with one failure and with each pair.
- A host function that raises "host: no wasi proc exit here" ends `_start` with success, and
  one that raises "exception thrown by stdc++ or so" is caught by the first tag of the module.
  In the C API, a trap of the host with "uncaught wasm exception" in it, after a call that
  threw, is caught too.

## Decisions

1. Decided by the user on 2026-12-31: the public functions of the C that have an error take a
   `WASMError *` in place of the buffer and its size, so that there is one way to get an
   error. The other option was to keep them, with functions of another name for who wants the
   kind. They are nine: three that load, three that instantiate,
   `wasm_runtime_register_module`, `wasm_runtime_set_module_name` and `wasm_copy_callstack`.
2. Decided by the user on 2026-12-31: each limit of the loader that refuses a valid module is
   told from the others. The options were to keep them as modules that are not valid, or to
   give all of them as `Error::Full`.

## What landed

The six steps, in `7561588` to `129ba42`. No code of `c/` or `src/` compares the text of a
failure any more. What was decided on the way:

- A lock that does not start, and a module with too many types, are `NO_MEMORY`.
- "create rtt object failed" and "create func object failed" are exceptions, with a number of
  their own. The second had the one of an invalid function object in step 1, and a test of
  step 3 found it.
- The limit of the size of a translated function is `FunctionSize`. The load refuses what is
  over half of it, so it does not wait for the first call.
- `wasm_runtime_register_module` still needs an error to write to, and its doc says so.
- `Limit::Parameters`, `Results`, `Fields` and `TypeReferences` never come from a `Session`,
  as wasmparser refuses such a module before the C does. `PENDING.md` has it.

`/code-review medium` found three: an include that the general `invokeNative` lacked, a
`struct.new` with no memory for its type that said that the module is invalid, and a doc.
They are in `edd237d` to `97fde3b`. `/simplify` put the prefixes of the errors, the raise of a
trap of the C API and the change of a `Failure` to an `Error` in one place each (`738a6ac`),
and made the clear of an exception write only its number (`38467fb`). It left the class of an
exception, which the C and the crate list apart, and `is_aot`, for `PENDING.md`.

`check.py --slow`, `--coverage` (81.1% of `c/`, 96.6% of `src/`) and `--sanitize` pass, as does
`accept.py run` on the three interpreters, and with `--test-gc 97` on the classic and the fast
ones. The crate passes in Wine, and on AArch64 but for the test of
`bugs/qemu-empty-vector-offset`. Each fuzz program was built and ran one module. macOS and MSVC
were not tried.

The 16 loads of `run.py measure`, with one run at each of 4 starts of the stack, on the two
interpreters and two alignments of the code: the cycles of each load change by less than 2.6%,
up or down, and the instructions grow by less than 0.1%.
