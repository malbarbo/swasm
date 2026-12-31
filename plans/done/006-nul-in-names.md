# Names with a NUL

Status: done, on 2026-12-31, from `89a53f4` to `3913efd`

Reviewed, by a subagent, which checked the plan against the code and the prototype,
compiled 23 sets of features and ran the new suite with ASan and UBSan, the fuzzers of the
loader on single modules, and `accept.py run`. The change of the type, the end of the 0 after
each name and `wasm_importtype_is_linked` became a step each, `wasm_name_equal` came in, as
the search with `wasm_name_cmp` made a load slower, the copy for `LOAD_CUSTOM_SECTION` went
away, and the count of the wrong formats was corrected.

The first form of this plan kept the names as strings of C, with each NUL as the bytes
`C0 80`. On 2026-12-31 the user asked for a pointer and a size in its place.

## Goal

A valid module with a NUL in a name loads, links and runs, in the crate and in every
build of the C, and two names that differ only in or after a NUL are two names. The name
of an import, of an export, of a custom section and of a function (the name section)
counts.

Not here: the other valid modules that the loader refuses, which
`tests/fuzz/reference.c` lists.

## The problem

The spec lets a name have any character, and U+0000 is one. The runtime keeps the names as
strings of C, which end at the first NUL, so `wasm_check_utf8_str` refuses a name that has
one, with "invalid UTF-8 encoding". wasm-tools accepts these modules.

The crate hides a part of it. `relink.rs` writes the exports again with names of its own,
in which a NUL is another character, and an import of an instance gets the name of that
export. What is left, by a run of each case in the crate of `c65212d`:

| The NUL is in | Today |
|---|---|
| an export, or an import of an instance | right |
| an import that the host does not have | right: `NoImport`, with the name |
| a custom section | refused, "invalid UTF-8 encoding" |
| an import that a `HostFunction` gives | `Session::with_host` fails: "nul byte found" |

With no crate, as in the runner and the C API, a module with a NUL in the name of an
import, of an export or of a custom section is refused. A NUL in the name of a function
does not refuse the module, as an error in a custom section is not one of the module:
the loader ignores the rest of the name section, so the functions after it have no name.
The crate takes the name section out and reads it by itself, with the NUL.

No test showed it. `names.wast` of the spec suites has an export with a NUL, but
`run.py` leaves the file out, with a comment that says that it has no assertion that the
harness reads. It has 482 `assert_return`, one of them on a name with a NUL. `Utf8Test`
expects the refusal, and the fuzzer of the loader allows it (`ZERO_IN_NAME`).

## Options

1. **A type with the bytes and the size of a name** (chosen). A name is what the module
   has, and no rule about it has to be known. The type is a struct, so a `strcmp`, a
   `strlen` or an assignment that is left does not compile. It changes `wasm_export.h`,
   which swasm does not have to keep as WAMR has it, and each program that uses it.
2. **Keep a NUL as the bytes `C0 80`**, which are not UTF-8, so no other name has them. It
   is much smaller, and a prototype of it passed the same tests. But each one that reads or
   gives a name in C has to know the rule, and nothing tells who forgets it.
3. **A size beside each pointer**, with functions that take both. A comparison that is
   forgotten compiles, and gives a wrong answer.
4. **Write the names again in the crate only**, as `relink.rs` does for the exports. It
   leaves the runtime wrong, and the runner, which compares it with the spec, too.

## Design

**The type.** `c/include/wasm_name.h`, which `lib_export.h` and `wasm.h` include:

    typedef struct WASMName {
        const char *bytes; /* NULL if there is no name */
        uint32_t size;
    } WASMName;

No 0 ends it. With it come:

- `wasm_name_of`, the name of a string of C, and `WASM_NAME`, the same for a literal in an
  initializer.
- `wasm_name_equal`, which compares the sizes first, and `wasm_name_is`, the same with a
  string of C. Every search for an equal name uses one of them.
- `wasm_name_cmp`, only for `qsort` and `bsearch`: the order of the bytes and then of the
  sizes, which is that of `strcmp` for names with no NUL. The order has to stay, as a
  function with two exports takes the name of the first one in a call stack.
- `WASM_NAME_ARGS`, the two arguments of a `%.*s`. It cuts the size at `INT32_MAX`: a
  negative precision counts as none, and would read past the name.

No name and the empty name are equal for the three functions, so what tells them apart
looks at `bytes`: the registered modules, `wasm_runtime_register_module`, the frames of a
call stack, and the imports of the C API. The empty name has `bytes` that are not NULL.

**Where it goes.** To every name, with no exception: the structures of the module and of the
instance, `wasm_import_t`, `wasm_export_t`, `wasm_frame_t`, `NativeSymbol`, and each
function of `wasm_export.h` that takes or gives a name, of a module, an import, an export, a
custom section or a function, with the callback that reads a module and
`RuntimeInitArgs.native_module_name`. The bytes that a program gives to
`wasm_runtime_register_natives` live until the end of the registration, as today.

`LoadArgs.name` stays a string of C, in `wasm_export.h` and in the copy of the struct in
`wasm_c_api.h`. The program writes it, and `wasm_module_get_name` gives it back as a string
of C. The one name of a module that goes there is the one of a module that the reader
gives, and `wasm_runtime_set_module_name` sets it again just after the load. So
`wasm_runtime_load_depended_module` gives an empty `LoadArgs.name`. The other functions of
`wasm_c_api.h` that take or give a `const char *` stay too.

**The loader.** `wasm_check_utf8_str` accepts a NUL, as the spec does. A name is a place in
the bytes of the module, or a copy that the module owns when `wasm_binary_freeable` is set,
as today. The loader no longer moves each name one byte back in the bytes of the module to
end it with a 0, so the load leaves the bytes of the names as they were. The copies do end
with one, for `wasm_module_get_name` of the C API, which gives a string of C, and
`wasm_get_module_mem_consumption` still counts it.

With `LOAD_CUSTOM_SECTION` the loader copies the name of each function today, only because
it would write over a section that the program can read. That reason goes away, and the `#if`
with it: the name of a function is a place in the bytes, or, with `wasm_binary_freeable`,
a copy made with no search for an equal one.

**The messages.** A `%.*s` stops at a NUL, so a message of the C shows a name up to there.
The functions that write them take a format, and only `printf` and the like have it checked
by the compiler: a `WASMName` given to a `%s` of `LOG_WARNING` or `set_error_buf_v` compiles
in silence, and is undefined. So these functions first get the attribute `format`, and
`cmake/runtime.cmake` gets `-Werror=format`, as a warning does not fail a build of the tests.
`build.rs` compiles with the warnings off, and no suite builds the profiling, the tracing of
the memory or `WASI_TEST`, so these are compiled apart, with `-fsyntax-only`.

**The C API.** `wasm_name_t` has a size, so `wasm_module_imports` and `wasm_module_exports`
give the name of the module, with its NUL. The size still counts the 0 at the end, as today.
`wasm_importtype_is_linked` goes by the size, without that 0 if it is there. Today it reads
past a name that the program made with `wasm_name_new_from_string`, which has none.

**The crate.** `ffi.rs` has the type, and a `HostFunction` goes to the C with its name as it
is. The public API does not change. `exported` in `relink.rs` stays as it is, with its own
form of a NUL: `Failure::of` finds an import by the names in the text of an error, and a
name with a NUL is cut there, so an import of another type would give the text of the C.
Its comment, "For the C a name ends at a 0", then says this reason.

**The runner.** It reads a module by the name of its file, so it refuses a name with a NUL,
which no file has.

## What was tried

On 2026-12-31, on x86-64 but where it says another, a prototype of the whole change but for
the fuzzer's list. It changes 81 files: 619 lines come and 525 go in `c/` and `src/`, and 664
and 414 in `tests/`, most of them the same small change in a call. The header and the new
suite are two more.

- The unit tests of both interpreters pass, but for `memory_8GB`, which was not run, and so
  do the 22 runs of `tests/spec/run.py`, but for the slow cases, with `names.wast`.
- `accept.py run` passes on its three interpreters.
- The new suite passes in both interpreters with ASan and UBSan, also without
  `LOAD_CUSTOM_SECTION`, and with the name of a function read as the design says. With the
  refusal of the NUL put back, its 12 tests fail.
- The crate passes on x86-64, on Windows (in Wine) and on AArch64 (in qemu), but for a
  probe that asks for what is not right, and for the test that finds the defect of qemu in
  `bugs/qemu-empty-vector-offset`. So the struct goes from Rust to C by value on the three.
- The four programs of the fuzzers build with no change in `tests/fuzz`. Without
  `ZERO_IN_NAME`, those of the loader accept a module with a NUL in the name of an import, of
  an export and of a custom section, and the loader of today is a finding for each.
- With the attribute `format`, also on `os_printf`, GCC and clang read the C with 23 sets
  of features, with `BH_DEBUG` and those that no suite builds, and no `WASMName` goes to a
  `%s`. The only errors are of today: `MEMORY_PROFILING` with the GC does not compile, nor
  does `GC_PERF_PROFILING` without it. It found seven wrong formats of today: six `%u`
  with a `size_t`, in `wasm_native.c`, `wasm_runtime_common.c` and `ems_kfc.c`, in the
  profiling and the tracing of the memory, and a `PRIx64` with an `unsigned long long` in
  `wasm_application.c`, which every build has.
- A load of 5,000 imports and 5,000 exports, whose names begin alike, with the definitions of
  the crate, on a busy machine: 0.27 to 0.30 ms before and 0.33 to 0.35 ms after. With
  `wasm_binary_freeable`, where each name is looked for among the others, 87 to 104 ms
  before and 76 to 95 ms after. With `wasm_name_cmp` in that search it was 132 to 135 ms.
- `examples/speed.rs` showed no difference that its own noise, of up to 40% on a machine
  with other work, does not hide. The path of an instruction does not touch a name.

Not tried: macOS, MSVC, the other suites with the sanitizers, and `accept.py` with
`--test-gc`.

## Steps

Each step is a commit that passes the checks, with its tests.

1. `build:` check the formats of `bh_log`, `set_error_buf_v` (there are three) and
   `os_printf`, with `-Werror=format` in `cmake/runtime.cmake`, and fix the seven that are
   wrong.
2. `loader:` keep the size of each name, in `WASMName`. The loader still ends each name with
   a 0 and refuses a NUL, so nothing that a program can see changes but the types, and a use
   of `bytes` as a string of C is not a defect yet. The tests of today, with their calls
   changed, say so. It is one commit, as a type that changes in a structure changes in all who
   use it: the C, `ffi.rs`, the tests, `tests/libs`, the runner and
   `tests/programs/wasm_try.c`. The fuzzers only use `LoadArgs.name`, and do not change. The
   sets of features of step 1 are compiled again, as they have names in their messages.
3. `capi:` compare the names of `wasm_importtype_is_linked` by their size. The test gives a
   name of 4 bytes with other letters after them, which fails today with no sanitizer, and
   one of `wasm_name_new_from_string`, which ASan finds today.
4. `loader:` leave the names in the module as they are, with no 0, and take out the copy for
   `LOAD_CUSTOM_SECTION`. The review looks at each use of `bytes`. It starts the suite
   `tests/unit/names`, as no suite builds `CUSTOM_NAME_SECTION` or `LOAD_CUSTOM_SECTION`:
   with these two and `MULTI_MODULE`, in both interpreters. Its first test is that a load
   does not change the bytes of a module of exports and a name section, and that the name of
   the function is right.
5. `loader:` accept a NUL in a name. The tests are in the suite of step 4. Each runs with both
   values of `wasm_binary_freeable`, and writes over the bytes of the module after the load if
   `wasm_runtime_is_underlying_binary_freeable` allows it, but not in the test of the custom
   sections, which point to the bytes.
   - An export `a\0b` beside `a\0c`, `a`, `ab`, the empty name, `\0` and `\0\0`, each with
     its own result.
   - `a\0b` twice, refused with "duplicate export name".
   - An import that a native function gives, with a NUL in the module and in the field.
   - A module that the reader gives, whose name and export have a NUL, and that is found
     after as a registered one, and not by the part before the NUL.
   - `wasm_runtime_set_module_name` with a NUL, and with bytes that are not UTF-8, which
     are refused today too.
   - A custom section `a\0b` beside one `a`, each found by its own name.
   - The name of a function, and of the one after it.
   - `C0 80` in the module is still refused, which passes today.

   In `tests/unit/wasm-c-api/base`, the bytes and the size of the names of an import and of
   an export. In the crate, a custom section and a `HostFunction` with a NUL, and an import
   with a NUL that nothing gives, which is `NoImport` today too. `Utf8Test` changes its line
   of the NUL and its comment, which cites `PENDING.md`. The comment of `exported` changes,
   as the design says.
6. `tests:` stop allowing the refusal in the fuzzer: `ZERO_IN_NAME` goes away from
   `reference.c`, `reference.h` and `reference/src/lib.rs`. It is built, and run with
   `--case`, and no campaign, on a module for each kind of name that the crate's build reads:
   of an import, of an export and of a custom section. That build has no
   `CUSTOM_NAME_SECTION`, so the name of a function is only in the suite of step 4.
7. `tests:` run `names.wast`. A command to the runner is one line, split at the spaces, in
   which a backslash is a space, and the harness sends the text of the `.wast` with its
   escapes as they are. `runtest.py` reads the escapes of the text format, and sends each
   byte that is not a visible character of ASCII, and the backslash, as a backslash and two
   hexadecimal digits. The runner reads them back, and refuses a backslash without two digits
   after it, so that it does not read past the end of the line. It holds for every command
   with a name: a call in each kind of assertion, and `__get_global__`. `names` leaves the
   list of `run.py`. The skip of `invoke "~!` goes away: its list is only for an interpreter
   in Python, so it does nothing today.

At the end, the checks that `AGENTS.md` asks of a plan. The item of `PENDING.md` goes away
when the plan is closed.

## Risks

- Every program in C that uses `wasm_export.h` has to change its calls. The ones known are
  the tests, the runner and the libraries of `tests/`.
- A name has no 0 at the end, so a cast of `bytes` to a string of C reads past it, and the
  compiler does not see that. Step 4 is apart from step 2 so that a review of each use of
  `bytes`, also in what a test writes when it fails, has only that to look for.
- A name in the bytes of the module lives as long as they do, as today.

## Decision of the user

Step 7, which changes the harness and not the runtime, is a part of this plan.

## What landed

The seven steps, a commit each. Four things differ from the design:

- `wasm_runtime_set_module_name` with a name that is refused leaves the module with the name
  that it had. Before, the module had none, and `wasm_module_get_name` gave `NULL`.
- `Session::with_host` refuses a name of over 32 bits of size. No test makes one.
- `exported` in `relink.rs` gives a `String`, as do the names of an `Origin` and of an
  `Export`. Its form of a NUL is the same.
- `read_new_name` reads the name of a function, and `read_name` calls it when it finds no
  equal name.

Each new test of the C and of the crate was seen failing before its step, but for two: the
refusal of `C0 80` and the import with a NUL that nothing gives were right before. The one of
the harness fails with the `runtest.py` of before.

`/code-review medium` found nothing important. `/simplify` put the change of a name to a text
in one header of the tests, and took out what was left of `CString` in the names of the crate.

`check.py --slow`, `--coverage` and `--sanitize` pass, as does `accept.py run` on the three
interpreters. It did not run with `--test-gc`, as no root of the GC changed. The crate passes
in Wine, and on AArch64 but for the test of `bugs/qemu-empty-vector-offset`. The fuzzers of the
loader ran on three modules, with a NUL in the name of an import, of an export and of a custom
section, and found nothing. macOS and MSVC were not tried.

The load of 5,000 imports and 5,000 exports, the least time of many, on a busy machine: 0.71 ms
before and 0.75 to 0.77 ms after, and with `wasm_binary_freeable` 99 to 100 ms before and
94 ms after.
